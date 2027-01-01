#include "task_internal.h"

#include <string.h>

static void timerHeapSwap(InkTimerHeap* Heap, size_t Left, size_t Right)
{
    InkTimerNode* Temp = Heap->Items[Left];
    Heap->Items[Left] = Heap->Items[Right];
    Heap->Items[Right] = Temp;
    Heap->Items[Left]->HeapIndex = Left;
    Heap->Items[Right]->HeapIndex = Right;
}

static void timerHeapSiftUp(InkTimerHeap* Heap, size_t Index)
{
    while (Index > 0U)
    {
        const size_t Parent = (Index - 1U) / 2U;
        if (Heap->Items[Parent]->DeadlineNs <= Heap->Items[Index]->DeadlineNs)
        {
            break;
        }
        timerHeapSwap(Heap, Parent, Index);
        Index = Parent;
    }
}

static void timerHeapSiftDown(InkTimerHeap* Heap, size_t Index)
{
    for (;;)
    {
        const size_t Left = Index * 2U + 1U;
        const size_t Right = Left + 1U;
        size_t Smallest = Index;
        if (Left < Heap->Count && Heap->Items[Left]->DeadlineNs < Heap->Items[Smallest]->DeadlineNs)
        {
            Smallest = Left;
        }
        if (Right < Heap->Count && Heap->Items[Right]->DeadlineNs < Heap->Items[Smallest]->DeadlineNs)
        {
            Smallest = Right;
        }
        if (Smallest == Index)
        {
            break;
        }
        timerHeapSwap(Heap, Index, Smallest);
        Index = Smallest;
    }
}

void inkTimerHeapPush(InkTimerHeap* Heap, InkTimerNode* Node)
{
    if (Heap->Count == Heap->Capacity)
    {
        const size_t NextCap = Heap->Capacity == 0U ? 16U : Heap->Capacity * 2U;
        if (NextCap < Heap->Capacity || NextCap > SIZE_MAX / sizeof(InkTimerNode*))
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        InkTimerNode** Next = (InkTimerNode**)realloc(Heap->Items, NextCap * sizeof(InkTimerNode*));
        if (Next == NULL)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        Heap->Items = Next;
        Heap->Capacity = NextCap;
    }
    const size_t Index = Heap->Count++;
    Heap->Items[Index] = Node;
    Node->HeapIndex = Index;
    Node->Active = true;
    timerHeapSiftUp(Heap, Index);
}

void inkTimerHeapRemoveAt(InkTimerHeap* Heap, size_t Index)
{
    InkTimerNode* Removed = Heap->Items[Index];
    Removed->Active = false;
    Removed->HeapIndex = SIZE_MAX;
    const size_t Last = --Heap->Count;
    if (Index < Last)
    {
        InkTimerNode* Moved = Heap->Items[Last];
        Heap->Items[Index] = Moved;
        Moved->HeapIndex = Index;
        if (Index > 0U && Moved->DeadlineNs < Heap->Items[(Index - 1U) / 2U]->DeadlineNs)
        {
            timerHeapSiftUp(Heap, Index);
        }
        else
        {
            timerHeapSiftDown(Heap, Index);
        }
    }
}

void inkTimerHeapDeactivateAllLocked(InkTimerHeap* Heap)
{
    for (size_t I = 0U; I < Heap->Count; ++I)
    {
        InkTimerNode* Node = Heap->Items[I];
        Node->Active = false;
        Node->HeapIndex = SIZE_MAX;
        Node->LocalExec = NULL;
        if (Node->Wake != NULL)
        {
            InkWakeRecord* W = Node->Wake;
            Node->Wake = NULL;
            __ink_wait_token_release(W);
        }
    }
    Heap->Count = 0U;
}

InkWakeQueue* inkWakeQueueCreate(InkLocalExecutor* LocalExec, InkMtExecutor* MtExec)
{
    InkWakeQueue* Queue = (InkWakeQueue*)inkRtAlloc(sizeof(InkWakeQueue));
    Queue->LocalExec = LocalExec;
    Queue->MtExec = MtExec;
    inkAtomicInitSize(&Queue->RefCount, 1U);
    inkAtomicInitU32(&Queue->Waiting, 0U);
    osLockInit(&Queue->Lock);
    osCondInit(&Queue->Cond);
    return Queue;
}

void inkWakeQueueRetain(InkWakeQueue* Queue)
{
    if (Queue != NULL)
    {
        (void)inkAtomicFetchAddSizeRelaxed(&Queue->RefCount, 1U);
    }
}

void inkWakeQueueRelease(InkWakeQueue* Queue)
{
    if (Queue == NULL)
    {
        return;
    }
    const size_t Prev = inkAtomicFetchSubSizeAcqRel(&Queue->RefCount, 1U);
    if (Prev == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Prev == 1U)
    {
        osCondDestroy(&Queue->Cond);
        osLockDestroy(&Queue->Lock);
        free(Queue);
    }
}

static InkDriverRecord* allocChildDriver(InkLocalExecutor* LocalExec, InkMtExecutor* MtExec)
{
    if (LocalExec != NULL && LocalExec->DriverFreeList != NULL)
    {
        InkDriverRecord* Drv = LocalExec->DriverFreeList;
        LocalExec->DriverFreeList = Drv->NextFree;
        --LocalExec->DriverFreeCount;
        memset(Drv, 0, sizeof(*Drv));
        return Drv;
    }
    if (MtExec != NULL)
    {
        InkDriverRecord* Drv = inkMtWorkerAllocDriver(MtExec);
        if (Drv != NULL)
        {
            return Drv;
        }
    }
    return (InkDriverRecord*)inkRtAlloc(sizeof(InkDriverRecord));
}

static void freeChildDriver(InkLocalExecutor* LocalExec, InkMtExecutor* MtExec, InkDriverRecord* Drv)
{
    if (Drv == NULL)
    {
        return;
    }
    if (LocalExec != NULL && LocalExec->DriverFreeCount < INK_TASK_FREELIST_MAX)
    {
        Drv->NextFree = LocalExec->DriverFreeList;
        LocalExec->DriverFreeList = Drv;
        ++LocalExec->DriverFreeCount;
        return;
    }
    if (MtExec != NULL)
    {
        inkMtWorkerFreeDriver(MtExec, Drv);
        return;
    }
    free(Drv);
}

InkWakeRecord* inkWakeCreate(InkLocalExecutor* Exec, InkMtExecutor* MtExec, InkDriverRecord* Driver)
{
    InkWakeQueue* Queue = Exec != NULL ? Exec->Queue : (MtExec != NULL ? inkMtExecutorQueue(MtExec) : NULL);
    if (Queue == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkWakeRecord* W = NULL;
    if (Exec != NULL && Exec->WakeFreeList != NULL)
    {
        W = Exec->WakeFreeList;
        Exec->WakeFreeList = W->NextFree;
        --Exec->WakeFreeCount;
        memset(W, 0, sizeof(*W));
    }
    else if (MtExec != NULL)
    {
        W = inkMtWorkerAllocWake(MtExec);
    }
    if (W == NULL)
    {
        W = (InkWakeRecord*)inkRtAlloc(sizeof(InkWakeRecord));
    }
    W->Queue = Queue;
    inkWakeQueueRetain(Queue);
    W->TargetDriver = Driver;
    W->MtNode = Driver->MtNode;
    W->Generation = Driver->Generation;
    inkAtomicInitSize(&W->RefCount, 1U);
    inkAtomicInitU32(&W->NotifyState, 0U);
    inkAtomicInitU32(&W->PendingNotify, 0U);
    inkAtomicInitU32(&W->QueuedInInbox, 0U);
    return W;
}

static void freeWakeRecord(InkWakeRecord* W, bool TryRecycle)
{
    InkWakeQueue* Queue = W->Queue;
    if (TryRecycle)
    {
        if (Queue->LocalExec != NULL && osThreadEq(Queue->LocalExec->OwnerThread, osCurrentThreadId()) && Queue->LocalExec->WakeFreeCount < INK_TASK_FREELIST_MAX)
        {
            InkLocalExecutor* LocalExec = Queue->LocalExec;
            W->Queue = NULL;
            W->NextFree = LocalExec->WakeFreeList;
            LocalExec->WakeFreeList = W;
            ++LocalExec->WakeFreeCount;
            inkWakeQueueRelease(Queue);
            return;
        }
        if (Queue->MtExec != NULL && inkMtWorkerTryRecycleWake(Queue->MtExec, W))
        {
            inkWakeQueueRelease(Queue);
            return;
        }
    }
    free(W);
    inkWakeQueueRelease(Queue);
}

void inkWakeCloseAndRelease(InkWakeRecord* W)
{
    if (W == NULL)
    {
        return;
    }
    // Atomically mark closed and wait for any in-flight lock-free notifiers to finish (nanoseconds).
    const uint32_t PrevState = inkAtomicFetchOrU32AcqRel(&W->NotifyState, 1U);
    if ((PrevState & ~1U) != 0U)
    {
        while ((inkAtomicLoadU32Acquire(&W->NotifyState) & ~1U) != 0U)
        {
            inkCpuRelax();
        }
    }
    W->TargetDriver = NULL;
    W->MtNode = NULL;
    const size_t PrevRef = inkAtomicFetchSubSizeAcqRel(&W->RefCount, 1U);
    if (PrevRef == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (PrevRef == 1U)
    {
        freeWakeRecord(W, true);
    }
}

void inkEnqueueMemberNextRound(InkLocalExecutor* Exec, InkGroupMember* Member)
{
    if (Exec == NULL || Member == NULL || Member->Finished || Member->QueuedNextRound)
    {
        return;
    }
    Member->QueuedNextRound = 1U;
    Member->NextReady = NULL;
    // Retain a queue reference so the member cannot be freed while queued for polling.
    inkGroupMemberRetain(Member);
    if (Exec->NextRoundMembersTail == NULL)
    {
        Exec->NextRoundMembersHead = Member;
        Exec->NextRoundMembersTail = Member;
    }
    else
    {
        Exec->NextRoundMembersTail->NextReady = Member;
        Exec->NextRoundMembersTail = Member;
    }
}

void inkScheduleRootNextRound(InkLocalExecutor* Exec)
{
    if (Exec != NULL && !Exec->Idle)
    {
        Exec->RootQueuedNextRound = 1U;
    }
}

static void localMarkDriverReady(InkLocalExecutor* Exec, InkDriverRecord* Drv, uint64_t Gen)
{
    if (Drv == NULL || Drv->Generation != Gen)
    {
        return;
    }
    // Propagate readiness through nested combinations up to the independently scheduled group member or root task.
    for (; Drv != NULL; Drv = Drv->Parent)
    {
        Drv->Ready = true;
        if (Drv->GroupMember != NULL)
        {
            inkEnqueueMemberNextRound(Exec, Drv->GroupMember);
            break;
        }
        if (Drv == Exec->RootDriver)
        {
            Exec->RootQueuedNextRound = 1U;
        }
    }
}

static void validateExecutorOwner(const InkLocalExecutor* Exec)
{
    if (Exec == NULL || !osThreadEq(Exec->OwnerThread, osCurrentThreadId()))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void* __ink_wait_token_retain(void* WakeToken)
{
    InkWakeRecord* W = (InkWakeRecord*)WakeToken;
    if (W == NULL)
    {
        return NULL;
    }
    (void)inkAtomicFetchAddSizeRelaxed(&W->RefCount, 1U);
    return W;
}

void __ink_wait_token_notify(void* WakeRef)
{
    InkWakeRecord* W = (InkWakeRecord*)WakeRef;
    if (W == NULL)
    {
        return;
    }
    // Pin NotifyState (+2) so W cannot be closed/freed while we inspect MtNode/Queue.
    uint32_t State = inkAtomicLoadU32Acquire(&W->NotifyState);
    for (;;)
    {
        if ((State & 1U) != 0U)
        {
            return;
        }
        if (inkAtomicCasU32AcqRel(&W->NotifyState, &State, State + 2U))
        {
            break;
        }
    }

    InkWakeQueue* Queue = W->Queue;
    if (Queue->MtExec != NULL)
    {
        inkMtWakeNotifyPinned(Queue->MtExec, W);
        (void)inkAtomicFetchSubU32AcqRel(&W->NotifyState, 2U);
        return;
    }

    InkLocalExecutor* LocalExec = Queue->LocalExec;
    if (LocalExec != NULL && osThreadEq(LocalExec->OwnerThread, osCurrentThreadId()))
    {
        // Zero-lock, zero-syscall fast path for same-thread LocalExecutor wakes (yieldNow, local timers, local groups).
        localMarkDriverReady(LocalExec, W->TargetDriver, W->Generation);
        (void)inkAtomicFetchSubU32AcqRel(&W->NotifyState, 2U);
        return;
    }

    // Cross-thread wake targeting LocalExecutor.
    osLockAcquire(&Queue->Lock);
    inkAtomicStoreU32Release(&W->PendingNotify, 1U);
    if (inkAtomicExchangeU32AcqRel(&W->QueuedInInbox, 1U) == 0U)
    {
        (void)inkAtomicFetchAddSizeRelaxed(&W->RefCount, 1U);
        W->NextInbox = NULL;
        if (Queue->InboxTail == NULL)
        {
            Queue->InboxHead = W;
            Queue->InboxTail = W;
        }
        else
        {
            Queue->InboxTail->NextInbox = W;
            Queue->InboxTail = W;
        }
    }
    if (inkAtomicLoadU32Acquire(&Queue->Waiting) != 0U)
    {
        osCondSignalOne(&Queue->Cond);
    }
    osLockRelease(&Queue->Lock);
    (void)inkAtomicFetchSubU32AcqRel(&W->NotifyState, 2U);
}

void __ink_wait_token_release(void* WakeRef)
{
    InkWakeRecord* W = (InkWakeRecord*)WakeRef;
    if (W == NULL)
    {
        return;
    }
    const size_t Prev = inkAtomicFetchSubSizeAcqRel(&W->RefCount, 1U);
    if (Prev == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Prev == 1U)
    {
        freeWakeRecord(W, false);
    }
}

void* inkTimerRegisterNs(void* WakeToken, uint64_t DeadlineNs)
{
    InkWakeRecord* W = (InkWakeRecord*)__ink_wait_token_retain(WakeToken);
    if (W == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if ((inkAtomicLoadU32Acquire(&W->NotifyState) & 1U) != 0U)
    {
        __ink_wait_token_release(W);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkWakeQueue* Queue = W->Queue;
    InkTimerNode* Node = (InkTimerNode*)inkRtAlloc(sizeof(InkTimerNode));
    Node->Wake = W;
    Node->DeadlineNs = DeadlineNs;
    Node->HeapIndex = SIZE_MAX;

    if (Queue->MtExec != NULL)
    {
        inkWakeQueueRetain(Queue);
        Node->MtQueue = Queue;
        osLockAcquire(&Queue->Lock);
        if (Queue->MtExec != NULL && (inkAtomicLoadU32Acquire(&W->NotifyState) & 1U) == 0U)
        {
            inkMtTimerPushLocked(Queue->MtExec, Node);
            osLockRelease(&Queue->Lock);
            return Node;
        }
        osLockRelease(&Queue->Lock);
        __ink_wait_token_release(W);
        inkWakeQueueRelease(Queue);
        free(Node);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkLocalExecutor* Exec = Queue->LocalExec;
    if (Exec == NULL)
    {
        __ink_wait_token_release(W);
        free(Node);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    validateExecutorOwner(Exec);
    Node->LocalExec = Exec;
    inkTimerHeapPush(&Exec->Timers, Node);
    return Node;
}

void inkTimerUpdateWake(void* TimerHandle, void* WakeToken)
{
    InkTimerNode* Node = (InkTimerNode*)TimerHandle;
    if (Node == NULL || WakeToken == NULL)
    {
        return;
    }
    if (Node->MtQueue != NULL)
    {
        InkWakeQueue* Queue = Node->MtQueue;
        InkWakeRecord* OldWake = NULL;
        osLockAcquire(&Queue->Lock);
        if (Node->Active && Node->Wake != (InkWakeRecord*)WakeToken)
        {
            OldWake = Node->Wake;
            Node->Wake = (InkWakeRecord*)__ink_wait_token_retain(WakeToken);
        }
        osLockRelease(&Queue->Lock);
        inkWakeRelease(&OldWake);
        return;
    }
    if (Node->Active)
    {
        inkWakeReplace(&Node->Wake, WakeToken);
    }
}

void inkTimerUnregister(void* TimerHandle)
{
    InkTimerNode* Node = (InkTimerNode*)TimerHandle;
    if (Node == NULL)
    {
        return;
    }
    if (Node->MtQueue != NULL)
    {
        InkWakeQueue* Queue = Node->MtQueue;
        InkWakeRecord* WakeToDrop = NULL;
        osLockAcquire(&Queue->Lock);
        if (Node->Active && Queue->MtExec != NULL)
        {
            inkMtTimerRemoveLocked(Queue->MtExec, Node);
        }
        WakeToDrop = Node->Wake;
        Node->Wake = NULL;
        osLockRelease(&Queue->Lock);
        inkWakeRelease(&WakeToDrop);
        inkWakeQueueRelease(Queue);
        free(Node);
        return;
    }
    InkLocalExecutor* Exec = Node->LocalExec;
    if (Exec != NULL)
    {
        validateExecutorOwner(Exec);
        if (Node->Active && Node->HeapIndex < Exec->Timers.Count && Exec->Timers.Items[Node->HeapIndex] == Node)
        {
            inkTimerHeapRemoveAt(&Exec->Timers, Node->HeapIndex);
        }
    }
    inkWakeRelease(&Node->Wake);
    free(Node);
}

uint8_t inkTaskPollChildSlot(InkDriverRecord* Parent, InkDriverRecord** Slot, void* Frame, const InkTaskDispatch* Dispatch, uint8_t Cancel, void* Out)
{
    if (Parent != inkTaskGetCurrentDriver() || Parent->Exited || Frame == NULL || Dispatch == NULL || Cancel > 1U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkDriverRecord* Child = *Slot;
    if (Child == NULL)
    {
        Child = allocChildDriver(Parent->Executor, Parent->MtExecutor);
        Child->Executor = Parent->Executor;
        Child->MtExecutor = Parent->MtExecutor;
        Child->MtNode = Parent->MtNode;
        Child->Parent = Parent;
        Child->Frame = Frame;
        Child->Dispatch = Dispatch;
        if (Parent->Executor != NULL)
        {
            Child->Generation = ++Parent->Executor->NextGeneration;
        }
        else if (Parent->MtExecutor != NULL)
        {
            Child->Generation = inkMtExecutorNextGeneration(Parent->MtExecutor);
        }
        else
        {
            Child->Generation = 1ULL;
        }
        Child->Wake = (Parent->Executor != NULL || Parent->MtExecutor != NULL) ? inkWakeCreate(Parent->Executor, Parent->MtExecutor, Child) : NULL;
        Child->NextSibling = Parent->FirstChild;
        Parent->FirstChild = Child;
        *Slot = Child;
    }
    else if (Child->Frame != Frame || Child->Dispatch != Dispatch || Child->Cancelling > Cancel)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    // Cascade cancellation into any child drivers or TaskGroups on the 0 -> 1 transition.
    if (Cancel != 0U && Child->Cancelling == 0U)
    {
        inkPropagateDriverCancel(Child);
    }
    Child->Cancelling = Cancel;
    Child->Ready = false;

    InkDriverRecord* Saved = inkTaskGetCurrentDriver();
    inkTaskSetCurrentDriver(Child);
    const InkPollContext Ctx = {Child->Wake, Child, Cancel};
    const uint8_t Status = Dispatch->poll(Frame, &Ctx, Out);
    inkTaskSetCurrentDriver(Saved);

    if (Status != INK_POLL_PENDING)
    {
        InkDriverRecord** Link = &Parent->FirstChild;
        while (*Link != NULL)
        {
            if (*Link == Child)
            {
                *Link = Child->NextSibling;
                break;
            }
            Link = &(*Link)->NextSibling;
        }
        Child->NextSibling = NULL;
        inkWakeCloseAndRelease(Child->Wake);
        Child->Wake = NULL;
        *Slot = NULL;
        freeChildDriver(Parent->Executor, Parent->MtExecutor, Child);
    }
    return Status;
}

uint8_t __ink_task_poll_child(void* Owner, void* Frame, const InkTaskDispatch* Dispatch, uint8_t Cancel, void* Out)
{
    InkDriverRecord* Parent = (InkDriverRecord*)Owner;
    if (Parent == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    return inkTaskPollChildSlot(Parent, &Parent->ChildSlot, Frame, Dispatch, Cancel, Out);
}

void __ink_groups_pending(void* Owner)
{
    InkDriverRecord* Driver = (InkDriverRecord*)Owner;
    if (Driver == NULL || Driver != inkTaskGetCurrentDriver() || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void __ink_groups_cancel(void* Owner)
{
    InkDriverRecord* Driver = (InkDriverRecord*)Owner;
    if (Driver == NULL || Driver != inkTaskGetCurrentDriver() || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Driver->GroupsCancelRequested = 1U;
    for (InkTaskGroup* G = Driver->RegisteredGroups; G != NULL; G = G->NextOnOwner)
    {
        inkGroupCancelInternal(G);
    }
}

uint8_t __ink_groups_drained(void* Owner)
{
    InkDriverRecord* Driver = (InkDriverRecord*)Owner;
    if (Driver == NULL || Driver != inkTaskGetCurrentDriver() || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!Driver->GroupsCancelRequested)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkMtExecutor* MtExec = Driver->MtExecutor;
    if (MtExec != NULL)
    {
        InkWakeQueue* Queue = inkMtExecutorQueue(MtExec);
        osLockAcquire(&Queue->Lock);
        bool Drained = true;
        for (InkTaskGroup* G = Driver->RegisteredGroups; G != NULL; G = G->NextOnOwner)
        {
            if (G->ActiveCount > 0U)
            {
                Drained = false;
                break;
            }
        }
        osLockRelease(&Queue->Lock);
        if (!Drained)
        {
            return 0U;
        }
    }
    else
    {
        for (InkTaskGroup* G = Driver->RegisteredGroups; G != NULL; G = G->NextOnOwner)
        {
            if (G->ActiveCount > 0U)
            {
                return 0U;
            }
        }
    }
    while (Driver->RegisteredGroups != NULL)
    {
        inkGroupUnlinkFromOwner(Driver->RegisteredGroups);
    }
    return 1U;
}

void __ink_groups_check_exit(void* Owner)
{
    InkDriverRecord* Driver = (InkDriverRecord*)Owner;
    if (Driver == NULL || Driver != inkTaskGetCurrentDriver() || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Driver->ChildSlot != NULL || Driver->RegisteredGroups != NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Driver->Exited = 1U;
}

void __ink_task_destroy(void* Frame, const InkTaskDispatch* Dispatch)
{
    if (Frame == NULL || Dispatch == NULL)
    {
        return;
    }
    if (Dispatch->destroy != NULL)
    {
        inkInvokeOutsideDriver(Dispatch->destroy, Frame);
    }
}

void* __ink_executor_create(void)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)inkRtAlloc(sizeof(InkLocalExecutor));
    Exec->OwnerThread = osCurrentThreadId();
    Exec->Queue = inkWakeQueueCreate(Exec, NULL);
    Exec->Idle = 1U;
    Exec->NextGeneration = 1ULL;
    return Exec;
}

static void mergeReadyBatch(InkLocalExecutor* Exec, uint64_t NowNs)
{
    // 1. Fire expired timers from the min-heap in O(k log n) using the zero-lock same-thread path.
    while (Exec->Timers.Count > 0U && Exec->Timers.Items[0]->DeadlineNs <= NowNs)
    {
        InkTimerNode* T = Exec->Timers.Items[0];
        inkTimerHeapRemoveAt(&Exec->Timers, 0U);
        if (T->Wake != NULL)
        {
            __ink_wait_token_notify(T->Wake);
        }
    }

    // 2. Drain cross-thread inbox only when non-empty.
    osLockAcquire(&Exec->Queue->Lock);
    InkWakeRecord* Inbox = Exec->Queue->InboxHead;
    Exec->Queue->InboxHead = NULL;
    Exec->Queue->InboxTail = NULL;
    osLockRelease(&Exec->Queue->Lock);

    while (Inbox != NULL)
    {
        InkWakeRecord* Next = Inbox->NextInbox;
        Inbox->NextInbox = NULL;
        (void)inkAtomicExchangeU32AcqRel(&Inbox->QueuedInInbox, 0U);
        const bool Active = ((inkAtomicLoadU32Acquire(&Inbox->NotifyState) & 1U) == 0U) && (inkAtomicExchangeU32AcqRel(&Inbox->PendingNotify, 0U) != 0U);
        InkDriverRecord* Drv = Inbox->TargetDriver;
        const uint64_t Gen = Inbox->Generation;
        __ink_wait_token_release(Inbox);
        if (Active)
        {
            localMarkDriverReady(Exec, Drv, Gen);
        }
        Inbox = Next;
    }

    // 3. Freeze current batch from NextRound queues.
    Exec->RootReadyNow = Exec->RootQueuedNextRound;
    Exec->RootQueuedNextRound = 0U;
    Exec->ReadyMembersHead = Exec->NextRoundMembersHead;
    Exec->ReadyMembersTail = Exec->NextRoundMembersTail;
    Exec->NextRoundMembersHead = NULL;
    Exec->NextRoundMembersTail = NULL;
}

void inkPropagateDriverCancel(InkDriverRecord* Driver)
{
    if (Driver == NULL)
    {
        return;
    }
    for (InkDriverRecord* Child = Driver->FirstChild; Child != NULL; Child = Child->NextSibling)
    {
        inkPropagateDriverCancel(Child);
    }
    for (InkTaskGroup* G = Driver->RegisteredGroups; G != NULL; G = G->NextOnOwner)
    {
        inkGroupCancelInternal(G);
    }
}

static void propagateRootCancelToSubtree(InkLocalExecutor* Exec)
{
    if (!Exec->RootCancelRequested || Exec->RootCancelPropagated || Exec->RootDriver == NULL)
    {
        return;
    }
    Exec->RootCancelPropagated = 1U;
    Exec->RootReadyNow = 1U;
    inkPropagateDriverCancel(Exec->RootDriver);
}

static uint8_t executeOneBatch(InkLocalExecutor* Exec, void* OutSlot, bool* OutProgressed)
{
    const uint64_t NowNs = Exec->Timers.Count > 0U ? osMonotonicNowNs() : 0ULL;
    mergeReadyBatch(Exec, NowNs);
    propagateRootCancelToSubtree(Exec);

    bool Progressed = false;
    // If root is cancelling, drive root first so cancellation propagates cleanly before members run.
    if (Exec->RootCancelRequested && Exec->RootReadyNow)
    {
        Exec->RootReadyNow = 0U;
        Progressed = true;
        Exec->RootDriver->Cancelling = 1U;
        InkDriverRecord* Saved = inkTaskGetCurrentDriver();
        inkTaskSetCurrentDriver(Exec->RootDriver);
        const InkPollContext Ctx = {Exec->RootDriver->Wake, Exec->RootDriver, 1U};
        const uint8_t Status = Exec->RootDispatch->poll(Exec->RootFrame, &Ctx, OutSlot);
        inkTaskSetCurrentDriver(Saved);
        if (Status != INK_POLL_PENDING)
        {
            if (OutProgressed != NULL)
            {
                *OutProgressed = true;
            }
            return Status;
        }
    }

    InkGroupMember* Mem = Exec->ReadyMembersHead;
    Exec->ReadyMembersHead = NULL;
    Exec->ReadyMembersTail = NULL;
    while (Mem != NULL)
    {
        InkGroupMember* Next = Mem->NextReady;
        Mem->NextReady = NULL;
        Mem->QueuedNextRound = 0U;
        Progressed = true;
        inkDriveGroupMember(Exec, Mem);
        // Release the queue reference acquired in inkEnqueueMemberNextRound.
        inkGroupMemberRelease(Mem);
        Mem = Next;
    }

    if (!Exec->RootCancelRequested && Exec->RootReadyNow)
    {
        Exec->RootReadyNow = 0U;
        Progressed = true;
        InkDriverRecord* Saved = inkTaskGetCurrentDriver();
        inkTaskSetCurrentDriver(Exec->RootDriver);
        const InkPollContext Ctx = {Exec->RootDriver->Wake, Exec->RootDriver, 0U};
        const uint8_t Status = Exec->RootDispatch->poll(Exec->RootFrame, &Ctx, OutSlot);
        inkTaskSetCurrentDriver(Saved);
        if (Status != INK_POLL_PENDING)
        {
            if (OutProgressed != NULL)
            {
                *OutProgressed = true;
            }
            return Status;
        }
    }

    if (OutProgressed != NULL)
    {
        *OutProgressed = Progressed;
    }
    return INK_POLL_PENDING;
}

static void releasePendingMemberQueue(InkGroupMember** Head, InkGroupMember** Tail)
{
    InkGroupMember* Mem = *Head;
    *Head = NULL;
    *Tail = NULL;
    while (Mem != NULL)
    {
        InkGroupMember* Next = Mem->NextReady;
        Mem->NextReady = NULL;
        Mem->QueuedNextRound = 0U;
        inkGroupMemberRelease(Mem);
        Mem = Next;
    }
}

static void finishExecutorRoot(InkLocalExecutor* Exec)
{
    releasePendingMemberQueue(&Exec->ReadyMembersHead, &Exec->ReadyMembersTail);
    releasePendingMemberQueue(&Exec->NextRoundMembersHead, &Exec->NextRoundMembersTail);
    if (Exec->RootDriver != NULL)
    {
        if (Exec->RootDriver->Wake != NULL)
        {
            inkWakeCloseAndRelease(Exec->RootDriver->Wake);
            Exec->RootDriver->Wake = NULL;
        }
        freeChildDriver(Exec, NULL, Exec->RootDriver);
        Exec->RootDriver = NULL;
    }
    if (Exec->RootFrame != NULL && Exec->RootDispatch != NULL && Exec->RootDispatch->destroy != NULL)
    {
        inkInvokeOutsideDriver(Exec->RootDispatch->destroy, Exec->RootFrame);
    }
    Exec->RootFrame = NULL;
    Exec->RootDispatch = NULL;
    Exec->Idle = 1U;
    Exec->HostMode = 0U;
    Exec->RootCancelRequested = 0U;
    Exec->RootCancelPropagated = 0U;
    Exec->RootQueuedNextRound = 0U;
    Exec->RootReadyNow = 0U;
}

static void waitForEventsOrTimer(InkLocalExecutor* Exec)
{
    const uint64_t Earliest = Exec->Timers.Count > 0U ? Exec->Timers.Items[0]->DeadlineNs : UINT64_MAX;
    osLockAcquire(&Exec->Queue->Lock);
    if (Exec->Queue->InboxHead == NULL)
    {
        inkAtomicStoreU32Release(&Exec->Queue->Waiting, 1U);
        if (Earliest == UINT64_MAX)
        {
            osCondWait(&Exec->Queue->Cond, &Exec->Queue->Lock);
        }
        else
        {
            const uint64_t Now = osMonotonicNowNs();
            if (Earliest > Now)
            {
                (void)osCondWaitNs(&Exec->Queue->Cond, &Exec->Queue->Lock, Earliest - Now);
            }
        }
        inkAtomicStoreU32Release(&Exec->Queue->Waiting, 0U);
    }
    osLockRelease(&Exec->Queue->Lock);
}

static void executorAttachRoot(InkLocalExecutor* Exec, void* Frame, const InkTaskDispatch* Dispatch, uint8_t HostMode)
{
    Exec->Idle = 0U;
    Exec->HostMode = HostMode;
    Exec->RootCancelRequested = 0U;
    Exec->RootCancelPropagated = 0U;
    Exec->RootFrame = Frame;
    Exec->RootDispatch = Dispatch;
    Exec->RootDriver = allocChildDriver(Exec, NULL);
    Exec->RootDriver->Executor = Exec;
    Exec->RootDriver->Frame = Frame;
    Exec->RootDriver->Dispatch = Dispatch;
    Exec->RootDriver->Generation = ++Exec->NextGeneration;
    Exec->RootDriver->Wake = inkWakeCreate(Exec, NULL, Exec->RootDriver);
    Exec->RootQueuedNextRound = 1U;
}

static uint8_t executorDriveUntilDone(InkLocalExecutor* Exec, void* Out)
{
    Exec->Driving = 1U;
    uint8_t FinalStatus = INK_POLL_PENDING;
    while (FinalStatus == INK_POLL_PENDING)
    {
        FinalStatus = executeOneBatch(Exec, Out, NULL);
        if (FinalStatus != INK_POLL_PENDING)
        {
            break;
        }
        if (Exec->RootQueuedNextRound == 0U && Exec->NextRoundMembersHead == NULL)
        {
            waitForEventsOrTimer(Exec);
        }
    }
    finishExecutorRoot(Exec);
    Exec->Driving = 0U;
    return FinalStatus;
}

void __ink_executor_run(void* ExecRaw, void* Frame, const InkTaskDispatch* Dispatch, void* Out)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (!Exec->Idle || Exec->Driving || Frame == NULL || Dispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    executorAttachRoot(Exec, Frame, Dispatch, 0U);
    const uint8_t FinalStatus = executorDriveUntilDone(Exec, Out);
    if (FinalStatus != INK_POLL_READY)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void __ink_executor_start(void* ExecRaw, void* Frame, const InkTaskDispatch* Dispatch)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (!Exec->Idle || Exec->Driving || Frame == NULL || Dispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    executorAttachRoot(Exec, Frame, Dispatch, 1U);
}

uint8_t __ink_executor_tick(void* ExecRaw)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (Exec->Idle || !Exec->HostMode || Exec->Driving)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Exec->Driving = 1U;
    const uint8_t Status = executeOneBatch(Exec, NULL, NULL);
    if (Status != INK_POLL_PENDING)
    {
        finishExecutorRoot(Exec);
    }
    Exec->Driving = 0U;
    if (Status == INK_POLL_READY)
    {
        return INK_RUN_STATE_COMPLETED;
    }
    if (Status == INK_POLL_CANCELLED)
    {
        return INK_RUN_STATE_CANCELLED;
    }
    return INK_RUN_STATE_PENDING;
}

void __ink_executor_request_cancel(void* ExecRaw)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (Exec->Idle || !Exec->HostMode || Exec->Driving)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Exec->RootCancelRequested = 1U;
    Exec->RootQueuedNextRound = 1U;
}

void __ink_executor_destroy(void* ExecRaw)
{
    if (ExecRaw == NULL)
    {
        return;
    }
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (Exec->Driving)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!Exec->Idle)
    {
        Exec->RootCancelRequested = 1U;
        Exec->RootQueuedNextRound = 1U;
        (void)executorDriveUntilDone(Exec, NULL);
    }
    // Deactivate any leaked timers and release their retained wake tokens before freeing TimerHeap.
    inkTimerHeapDeactivateAllLocked(&Exec->Timers);

    // Drain any remaining inbox wakes cleanly.
    osLockAcquire(&Exec->Queue->Lock);
    InkWakeRecord* W = Exec->Queue->InboxHead;
    Exec->Queue->InboxHead = NULL;
    Exec->Queue->InboxTail = NULL;
    Exec->Queue->LocalExec = NULL;
    osLockRelease(&Exec->Queue->Lock);
    while (W != NULL)
    {
        InkWakeRecord* Next = W->NextInbox;
        (void)inkAtomicExchangeU32AcqRel(&W->QueuedInInbox, 0U);
        __ink_wait_token_release(W);
        W = Next;
    }
    while (Exec->DriverFreeList != NULL)
    {
        InkDriverRecord* Drv = Exec->DriverFreeList;
        Exec->DriverFreeList = Drv->NextFree;
        free(Drv);
    }
    while (Exec->WakeFreeList != NULL)
    {
        InkWakeRecord* Rec = Exec->WakeFreeList;
        Exec->WakeFreeList = Rec->NextFree;
        free(Rec);
    }
    inkWakeQueueRelease(Exec->Queue);
    free(Exec->Timers.Items);
    free(Exec);
}
