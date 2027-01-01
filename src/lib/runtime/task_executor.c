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

void inkTimerHeapDeactivateAllLocked(InkTimerHeap* Heap, bool ReleaseWakesLocked)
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
            if (ReleaseWakesLocked)
            {
                inkWakeReleaseLocked(W);
            }
            else
            {
                __ink_wait_token_release(W);
            }
        }
    }
    Heap->Count = 0U;
}

InkWakeQueue* inkWakeQueueCreate(InkMtExecutor* MtExec)
{
    InkWakeQueue* Queue = (InkWakeQueue*)inkRtAlloc(sizeof(InkWakeQueue));
    Queue->MtExec = MtExec;
    Queue->RefCount = 1U;
    osLockInit(&Queue->Lock);
    osCondInit(&Queue->Cond);
    return Queue;
}

void inkWakeReleaseLocked(InkWakeRecord* W)
{
    if (W == NULL)
    {
        return;
    }
    if (W->RefCount == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    --W->RefCount;
    if (W->RefCount == 0U)
    {
        --W->Queue->RefCount;
        free(W);
    }
}

void inkWakeQueueUnlockAndCollect(InkWakeQueue* Queue)
{
    const bool Last = Queue->RefCount == 0U;
    osLockRelease(&Queue->Lock);
    if (Last)
    {
        osCondDestroy(&Queue->Cond);
        osLockDestroy(&Queue->Lock);
        free(Queue);
    }
}

void inkWakeNotifyLocked(InkWakeRecord* W)
{
    if (W == NULL || W->Closed)
    {
        return;
    }
    InkWakeQueue* Queue = W->Queue;
    if (Queue->MtExec != NULL)
    {
        inkMtWakeNotifyLocked(Queue->MtExec, W);
        return;
    }
    W->PendingNotify = true;
    if (!W->QueuedInInbox)
    {
        W->QueuedInInbox = true;
        ++W->RefCount;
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
    osCondSignalAll(&Queue->Cond);
}

InkWakeRecord* inkWakeCreate(InkLocalExecutor* Exec, InkMtExecutor* MtExec, InkDriverRecord* Driver)
{
    InkWakeQueue* Queue = Exec != NULL ? Exec->Queue : (MtExec != NULL ? inkMtExecutorQueue(MtExec) : NULL);
    if (Queue == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkWakeRecord* W = (InkWakeRecord*)inkRtAlloc(sizeof(InkWakeRecord));
    W->Queue = Queue;
    osLockAcquire(&Queue->Lock);
    ++Queue->RefCount;
    osLockRelease(&Queue->Lock);
    W->TargetDriver = Driver;
    W->MtNode = Driver->MtNode;
    W->Generation = Driver->Generation;
    W->RefCount = 1U;
    return W;
}

void inkWakeCloseAndRelease(InkWakeRecord* W)
{
    if (W == NULL)
    {
        return;
    }
    InkWakeQueue* Queue = W->Queue;
    osLockAcquire(&Queue->Lock);
    W->Closed = true;
    W->TargetDriver = NULL;
    // A queued record holds a separate reference until its inbox is drained.
    inkWakeReleaseLocked(W);
    inkWakeQueueUnlockAndCollect(Queue);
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
    osLockAcquire(&W->Queue->Lock);
    ++W->RefCount;
    osLockRelease(&W->Queue->Lock);
    return W;
}

void __ink_wait_token_notify(void* WakeRef)
{
    InkWakeRecord* W = (InkWakeRecord*)WakeRef;
    if (W == NULL)
    {
        return;
    }
    InkWakeQueue* Queue = W->Queue;
    osLockAcquire(&Queue->Lock);
    inkWakeNotifyLocked(W);
    osLockRelease(&Queue->Lock);
}

void __ink_wait_token_release(void* WakeRef)
{
    InkWakeRecord* W = (InkWakeRecord*)WakeRef;
    if (W == NULL)
    {
        return;
    }
    InkWakeQueue* Queue = W->Queue;
    osLockAcquire(&Queue->Lock);
    inkWakeReleaseLocked(W);
    inkWakeQueueUnlockAndCollect(Queue);
}

void* __ink_timer_register_ns(void* WakeToken, uint64_t DeadlineNs)
{
    InkWakeRecord* W = (InkWakeRecord*)__ink_wait_token_retain(WakeToken);
    if (W == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkWakeQueue* Queue = W->Queue;
    InkTimerNode* Node = (InkTimerNode*)inkRtAlloc(sizeof(InkTimerNode));
    Node->Wake = W;
    Node->DeadlineNs = DeadlineNs;
    Node->HeapIndex = SIZE_MAX;

    osLockAcquire(&Queue->Lock);
    if (W->Closed)
    {
        inkWakeReleaseLocked(W);
        inkWakeQueueUnlockAndCollect(Queue);
        free(Node);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Queue->MtExec != NULL)
    {
        ++Queue->RefCount;
        Node->MtQueue = Queue;
        inkMtTimerPushLocked(Queue->MtExec, Node);
        osLockRelease(&Queue->Lock);
        return Node;
    }
    InkLocalExecutor* Exec = W->TargetDriver != NULL ? W->TargetDriver->Executor : NULL;
    osLockRelease(&Queue->Lock);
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

void* __ink_timer_register(void* WakeToken, uint64_t StartNs, uint64_t DelayMs)
{
    uint64_t Deadline = UINT64_MAX;
    if (DelayMs <= (UINT64_MAX - StartNs) / INK_NS_PER_MS)
    {
        Deadline = StartNs + DelayMs * INK_NS_PER_MS;
    }
    return __ink_timer_register_ns(WakeToken, Deadline);
}

void __ink_timer_unregister(void* TimerHandle)
{
    InkTimerNode* Node = (InkTimerNode*)TimerHandle;
    if (Node == NULL)
    {
        return;
    }
    if (Node->MtQueue != NULL)
    {
        InkWakeQueue* Queue = Node->MtQueue;
        osLockAcquire(&Queue->Lock);
        if (Node->Active && Queue->MtExec != NULL)
        {
            inkMtTimerRemoveLocked(Queue->MtExec, Node);
        }
        if (Node->Wake != NULL)
        {
            inkWakeReleaseLocked(Node->Wake);
            Node->Wake = NULL;
        }
        --Queue->RefCount;
        inkWakeQueueUnlockAndCollect(Queue);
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
        Child = (InkDriverRecord*)inkRtAlloc(sizeof(InkDriverRecord));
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
        *Slot = NULL;
        free(Child);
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
    Exec->Queue = inkWakeQueueCreate(NULL);
    Exec->Idle = 1U;
    Exec->NextGeneration = 1ULL;
    return Exec;
}

static void mergeReadyBatch(InkLocalExecutor* Exec, uint64_t NowNs)
{
    // 1. Fire expired timers from the min-heap in O(k log n).
    while (Exec->Timers.Count > 0U && Exec->Timers.Items[0]->DeadlineNs <= NowNs)
    {
        InkTimerNode* T = Exec->Timers.Items[0];
        inkTimerHeapRemoveAt(&Exec->Timers, 0U);
        if (T->Wake != NULL)
        {
            __ink_wait_token_notify(T->Wake);
        }
    }

    // 2. Drain cross-thread inbox under lock.
    osLockAcquire(&Exec->Queue->Lock);
    InkWakeRecord* Inbox = Exec->Queue->InboxHead;
    Exec->Queue->InboxHead = NULL;
    Exec->Queue->InboxTail = NULL;
    while (Inbox != NULL)
    {
        InkWakeRecord* Next = Inbox->NextInbox;
        Inbox->NextInbox = NULL;
        Inbox->QueuedInInbox = false;
        const bool Active = !Inbox->Closed && Inbox->PendingNotify;
        Inbox->PendingNotify = false;
        InkDriverRecord* Drv = Inbox->TargetDriver;
        const uint64_t Gen = Inbox->Generation;
        inkWakeReleaseLocked(Inbox);
        if (Active && Drv != NULL && Drv->Generation == Gen)
        {
            // Propagate readiness through nested combinations up to the
            // independently scheduled group member or root task.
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
        Inbox = Next;
    }
    osLockRelease(&Exec->Queue->Lock);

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
    const uint64_t NowNs = osMonotonicNowNs();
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
        free(Exec->RootDriver);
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
        if (Earliest == UINT64_MAX)
        {
            osCondWait(&Exec->Queue->Cond, &Exec->Queue->Lock);
        }
        else
        {
            const uint64_t Now = osMonotonicNowNs();
            if (Earliest > Now)
            {
                const uint64_t RemNs = Earliest - Now;
                const uint64_t WaitMs = RemNs > UINT64_MAX - (INK_NS_PER_MS - 1ULL) ? (UINT64_MAX / INK_NS_PER_MS) : (RemNs + (INK_NS_PER_MS - 1ULL)) / INK_NS_PER_MS;
                (void)osCondWaitMs(&Exec->Queue->Cond, &Exec->Queue->Lock, WaitMs == 0ULL ? 1ULL : WaitMs);
            }
        }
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
    Exec->RootDriver = (InkDriverRecord*)inkRtAlloc(sizeof(InkDriverRecord));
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
    inkTimerHeapDeactivateAllLocked(&Exec->Timers, false);

    // Drain any remaining inbox wakes cleanly.
    osLockAcquire(&Exec->Queue->Lock);
    InkWakeRecord* W = Exec->Queue->InboxHead;
    Exec->Queue->InboxHead = NULL;
    Exec->Queue->InboxTail = NULL;
    while (W != NULL)
    {
        InkWakeRecord* Next = W->NextInbox;
        W->QueuedInInbox = false;
        inkWakeReleaseLocked(W);
        W = Next;
    }
    --Exec->Queue->RefCount;
    inkWakeQueueUnlockAndCollect(Exec->Queue);
    free(Exec->Timers.Items);
    free(Exec);
}
