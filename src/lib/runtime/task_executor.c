#include "task_internal.h"

#include <string.h>

static INK_THREAD_LOCAL InkDriverRecord* CurrentDriver = NULL;

InkDriverRecord* inkTaskGetCurrentDriver(void)
{
    return CurrentDriver;
}

void inkTaskSetCurrentDriver(InkDriverRecord* Driver)
{
    CurrentDriver = Driver;
}

static void timerHeapSwap(InkLocalExecutor* Exec, size_t Left, size_t Right)
{
    InkTimerNode* Temp = Exec->TimerHeap[Left];
    Exec->TimerHeap[Left] = Exec->TimerHeap[Right];
    Exec->TimerHeap[Right] = Temp;
    Exec->TimerHeap[Left]->HeapIndex = Left;
    Exec->TimerHeap[Right]->HeapIndex = Right;
}

static void timerHeapSiftUp(InkLocalExecutor* Exec, size_t Index)
{
    while (Index > 0U)
    {
        const size_t Parent = (Index - 1U) / 2U;
        if (Exec->TimerHeap[Parent]->DeadlineNs <= Exec->TimerHeap[Index]->DeadlineNs)
        {
            break;
        }
        timerHeapSwap(Exec, Parent, Index);
        Index = Parent;
    }
}

static void timerHeapSiftDown(InkLocalExecutor* Exec, size_t Index)
{
    for (;;)
    {
        const size_t Left = Index * 2U + 1U;
        const size_t Right = Left + 1U;
        size_t Smallest = Index;
        if (Left < Exec->TimerHeapCount && Exec->TimerHeap[Left]->DeadlineNs < Exec->TimerHeap[Smallest]->DeadlineNs)
        {
            Smallest = Left;
        }
        if (Right < Exec->TimerHeapCount && Exec->TimerHeap[Right]->DeadlineNs < Exec->TimerHeap[Smallest]->DeadlineNs)
        {
            Smallest = Right;
        }
        if (Smallest == Index)
        {
            break;
        }
        timerHeapSwap(Exec, Index, Smallest);
        Index = Smallest;
    }
}

static void timerHeapPush(InkLocalExecutor* Exec, InkTimerNode* Node)
{
    if (Exec->TimerHeapCount == Exec->TimerHeapCapacity)
    {
        const size_t NextCap = Exec->TimerHeapCapacity == 0U ? 16U : Exec->TimerHeapCapacity * 2U;
        if (NextCap < Exec->TimerHeapCapacity || NextCap > SIZE_MAX / sizeof(InkTimerNode*))
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        InkTimerNode** Next = (InkTimerNode**)realloc(Exec->TimerHeap, NextCap * sizeof(InkTimerNode*));
        if (Next == NULL)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        Exec->TimerHeap = Next;
        Exec->TimerHeapCapacity = NextCap;
    }
    const size_t Index = Exec->TimerHeapCount++;
    Exec->TimerHeap[Index] = Node;
    Node->HeapIndex = Index;
    Node->Active = true;
    timerHeapSiftUp(Exec, Index);
}

static void timerHeapRemoveAt(InkLocalExecutor* Exec, size_t Index)
{
    InkTimerNode* Removed = Exec->TimerHeap[Index];
    Removed->Active = false;
    Removed->HeapIndex = SIZE_MAX;
    const size_t Last = --Exec->TimerHeapCount;
    if (Index < Last)
    {
        InkTimerNode* Moved = Exec->TimerHeap[Last];
        Exec->TimerHeap[Index] = Moved;
        Moved->HeapIndex = Index;
        if (Index > 0U && Moved->DeadlineNs < Exec->TimerHeap[(Index - 1U) / 2U]->DeadlineNs)
        {
            timerHeapSiftUp(Exec, Index);
        }
        else
        {
            timerHeapSiftDown(Exec, Index);
        }
    }
}

InkWakeRecord* inkWakeCreate(InkLocalExecutor* Exec, InkDriverRecord* Driver)
{
    InkWakeRecord* W = (InkWakeRecord*)inkRtAlloc(sizeof(InkWakeRecord));
    W->Queue = Exec->Queue;
    osLockAcquire(&W->Queue->Lock);
    ++W->Queue->RefCount;
    osLockRelease(&W->Queue->Lock);
    W->TargetDriver = Driver;
    W->Generation = Driver->Generation;
    W->RefCount = 1U;
    return W;
}

static void wakeReleaseLocked(InkWakeRecord* W)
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

static void wakeQueueUnlockAndCollect(InkWakeQueue* Queue)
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
    // A queued record has a separate reference until its inbox is drained.
    wakeReleaseLocked(W);
    wakeQueueUnlockAndCollect(Queue);
}

void inkEnqueueMemberNextRound(InkLocalExecutor* Exec, InkGroupMember* Member)
{
    if (Member->Finished || Member->QueuedNextRound)
    {
        return;
    }
    Member->QueuedNextRound = 1U;
    Member->NextReady = NULL;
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
    if (!W->Closed)
    {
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
    wakeReleaseLocked(W);
    wakeQueueUnlockAndCollect(Queue);
}

uint64_t __ink_clock_now_ns(void)
{
    return osMonotonicNowNs();
}

void* __ink_timer_register(void* WakeToken, uint64_t StartNs, uint64_t DelayMs)
{
    InkWakeRecord* W = (InkWakeRecord*)__ink_wait_token_retain(WakeToken);
    if (W == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkLocalExecutor* Exec = NULL;
    osLockAcquire(&W->Queue->Lock);
    if (!W->Closed && W->TargetDriver != NULL)
    {
        Exec = W->TargetDriver->Executor;
    }
    osLockRelease(&W->Queue->Lock);
    if (Exec == NULL)
    {
        __ink_wait_token_release(W);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    uint64_t Deadline = UINT64_MAX;
    if (DelayMs <= (UINT64_MAX - StartNs) / 1000000ULL)
    {
        Deadline = StartNs + DelayMs * 1000000ULL;
    }
    InkTimerNode* Node = (InkTimerNode*)inkRtAlloc(sizeof(InkTimerNode));
    Node->Executor = Exec;
    Node->Wake = W;
    Node->DeadlineNs = Deadline;
    Node->HeapIndex = SIZE_MAX;
    timerHeapPush(Exec, Node);
    return Node;
}

void __ink_timer_unregister(void* TimerHandle)
{
    InkTimerNode* Node = (InkTimerNode*)TimerHandle;
    if (Node == NULL)
    {
        return;
    }
    InkLocalExecutor* Exec = Node->Executor;
    if (Node->Active && Exec != NULL && Node->HeapIndex < Exec->TimerHeapCount && Exec->TimerHeap[Node->HeapIndex] == Node)
    {
        timerHeapRemoveAt(Exec, Node->HeapIndex);
    }
    if (Node->Wake != NULL)
    {
        __ink_wait_token_release(Node->Wake);
        Node->Wake = NULL;
    }
    free(Node);
}

void* __ink_current_driver(void)
{
    return CurrentDriver;
}

uint8_t inkTaskPollChildSlot(InkDriverRecord* Parent, InkDriverRecord** Slot, void* Frame, const InkTaskDispatch* Dispatch, uint8_t Cancel, void* Out)
{
    if (Parent != CurrentDriver || Parent->Exited || Frame == NULL || Dispatch == NULL || Cancel > 1U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkDriverRecord* Child = *Slot;
    if (Child == NULL)
    {
        Child = (InkDriverRecord*)inkRtAlloc(sizeof(InkDriverRecord));
        Child->Executor = Parent->Executor;
        Child->Parent = Parent;
        Child->Frame = Frame;
        Child->Dispatch = Dispatch;
        Child->Generation = Parent->Executor != NULL ? ++Parent->Executor->NextGeneration : 1ULL;
        Child->Wake = Parent->Executor != NULL ? inkWakeCreate(Parent->Executor, Child) : NULL;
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

    InkDriverRecord* Saved = CurrentDriver;
    CurrentDriver = Child;
    const InkPollContext Ctx = {Child->Wake, Child, Cancel};
    const uint8_t Status = Dispatch->poll(Frame, &Ctx, Out);
    CurrentDriver = Saved;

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
    if (Driver == NULL || Driver != CurrentDriver || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void __ink_groups_cancel(void* Owner)
{
    InkDriverRecord* Driver = (InkDriverRecord*)Owner;
    if (Driver == NULL || Driver != CurrentDriver || Driver->Exited)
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
    if (Driver == NULL || Driver != CurrentDriver || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!Driver->GroupsCancelRequested)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    for (InkTaskGroup* G = Driver->RegisteredGroups; G != NULL; G = G->NextOnOwner)
    {
        if (G->ActiveCount > 0U)
        {
            return 0U;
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
    if (Driver == NULL || Driver != CurrentDriver || Driver->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Driver->ChildSlot != NULL || Driver->RegisteredGroups != NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Driver->Exited = 1U;
}

void __ink_task_destroy(void* Frame, const void* DispatchRaw)
{
    if (Frame == NULL || DispatchRaw == NULL)
    {
        return;
    }
    const InkTaskDispatch* Dispatch = (const InkTaskDispatch*)DispatchRaw;
    if (Dispatch->destroy != NULL)
    {
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = NULL;
        Dispatch->destroy(Frame);
        CurrentDriver = Saved;
    }
}

void* __ink_executor_create(void)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)inkRtAlloc(sizeof(InkLocalExecutor));
    Exec->OwnerThread = osCurrentThreadId();
    Exec->Queue = (InkWakeQueue*)inkRtAlloc(sizeof(InkWakeQueue));
    Exec->Queue->RefCount = 1U;
    osLockInit(&Exec->Queue->Lock);
    osCondInit(&Exec->Queue->Cond);
    Exec->Idle = 1U;
    Exec->NextGeneration = 1ULL;
    return Exec;
}

static void mergeReadyBatch(InkLocalExecutor* Exec, uint64_t NowNs)
{
    _Static_assert(offsetof(InkPollContext, wake_token) == 0U, "InkPollContext.wake_token offset mismatch");
    _Static_assert(offsetof(InkPollContext, owner) == sizeof(void*), "InkPollContext.owner offset mismatch");
    _Static_assert(offsetof(InkPollContext, cancel) == sizeof(void*) * 2U, "InkPollContext.cancel offset mismatch");
    // 1. Fire expired timers from the min-heap in O(k log n).
    while (Exec->TimerHeapCount > 0U && Exec->TimerHeap[0]->DeadlineNs <= NowNs)
    {
        InkTimerNode* T = Exec->TimerHeap[0];
        timerHeapRemoveAt(Exec, 0U);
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
        wakeReleaseLocked(Inbox);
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
    if (!Exec->RootCancelRequested || Exec->RootDriver == NULL)
    {
        return;
    }
    Exec->RootReadyNow = 1U;
    inkPropagateDriverCancel(Exec->RootDriver);
}

static uint8_t executeOneBatch(InkLocalExecutor* Exec, void* OutSlot, bool* OutProgressed)
{
    const uint64_t NowNs = osMonotonicNowNs();
    mergeReadyBatch(Exec, NowNs);
    propagateRootCancelToSubtree(Exec);

    bool Progressed = false;
    // Drive ready group members first if root isn't cancelling; if root IS cancelling, drive root first so cancellation propagates cleanly.
    if (Exec->RootCancelRequested && Exec->RootReadyNow)
    {
        Exec->RootReadyNow = 0U;
        Progressed = true;
        Exec->RootDriver->Cancelling = 1U;
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = Exec->RootDriver;
        const InkPollContext Ctx = {Exec->RootDriver->Wake, Exec->RootDriver, 1U};
        const uint8_t Status = Exec->RootDispatch->poll(Exec->RootFrame, &Ctx, OutSlot);
        CurrentDriver = Saved;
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
        Mem = Next;
    }

    if (!Exec->RootCancelRequested && Exec->RootReadyNow)
    {
        Exec->RootReadyNow = 0U;
        Progressed = true;
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = Exec->RootDriver;
        const InkPollContext Ctx = {Exec->RootDriver->Wake, Exec->RootDriver, 0U};
        const uint8_t Status = Exec->RootDispatch->poll(Exec->RootFrame, &Ctx, OutSlot);
        CurrentDriver = Saved;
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

static void finishExecutorRoot(InkLocalExecutor* Exec)
{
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
        InkDriverRecord* Saved = CurrentDriver;
        CurrentDriver = NULL;
        Exec->RootDispatch->destroy(Exec->RootFrame);
        CurrentDriver = Saved;
    }
    Exec->RootFrame = NULL;
    Exec->RootDispatch = NULL;
    Exec->Idle = 1U;
    Exec->HostMode = 0U;
    Exec->RootCancelRequested = 0U;
    Exec->RootQueuedNextRound = 0U;
    Exec->RootReadyNow = 0U;
}

static void waitForEventsOrTimer(InkLocalExecutor* Exec)
{
    const uint64_t Earliest = Exec->TimerHeapCount > 0U ? Exec->TimerHeap[0]->DeadlineNs : UINT64_MAX;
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
                const uint64_t WaitMs = (RemNs + 999999ULL) / 1000000ULL;
                osCondWaitMs(&Exec->Queue->Cond, &Exec->Queue->Lock, WaitMs == 0ULL ? 1ULL : WaitMs);
            }
        }
    }
    osLockRelease(&Exec->Queue->Lock);
}

static void validateExecutorOwner(const InkLocalExecutor* Exec)
{
    if (Exec == NULL || !osThreadEq(Exec->OwnerThread, osCurrentThreadId()))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void __ink_executor_run(void* ExecRaw, void* Frame, const void* DispatchRaw, void* Out)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (!Exec->Idle || Exec->Driving || Frame == NULL || DispatchRaw == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Exec->Idle = 0U;
    Exec->Driving = 1U;
    Exec->HostMode = 0U;
    Exec->RootCancelRequested = 0U;
    Exec->RootFrame = Frame;
    Exec->RootDispatch = (const InkTaskDispatch*)DispatchRaw;
    Exec->RootDriver = (InkDriverRecord*)inkRtAlloc(sizeof(InkDriverRecord));
    Exec->RootDriver->Executor = Exec;
    Exec->RootDriver->Frame = Frame;
    Exec->RootDriver->Dispatch = Exec->RootDispatch;
    Exec->RootDriver->Generation = ++Exec->NextGeneration;
    Exec->RootDriver->Wake = inkWakeCreate(Exec, Exec->RootDriver);
    Exec->RootQueuedNextRound = 1U;

    uint8_t FinalStatus = INK_POLL_PENDING;
    while (FinalStatus == INK_POLL_PENDING)
    {
        bool Progressed = false;
        FinalStatus = executeOneBatch(Exec, Out, &Progressed);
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
    if (FinalStatus != INK_POLL_READY)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void __ink_executor_start(void* ExecRaw, void* Frame, const void* DispatchRaw)
{
    InkLocalExecutor* Exec = (InkLocalExecutor*)ExecRaw;
    validateExecutorOwner(Exec);
    if (!Exec->Idle || Exec->Driving || Frame == NULL || DispatchRaw == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    Exec->Idle = 0U;
    Exec->HostMode = 1U;
    Exec->RootCancelRequested = 0U;
    Exec->RootFrame = Frame;
    Exec->RootDispatch = (const InkTaskDispatch*)DispatchRaw;
    Exec->RootDriver = (InkDriverRecord*)inkRtAlloc(sizeof(InkDriverRecord));
    Exec->RootDriver->Executor = Exec;
    Exec->RootDriver->Frame = Frame;
    Exec->RootDriver->Dispatch = Exec->RootDispatch;
    Exec->RootDriver->Generation = ++Exec->NextGeneration;
    Exec->RootDriver->Wake = inkWakeCreate(Exec, Exec->RootDriver);
    Exec->RootQueuedNextRound = 1U;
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
        Exec->Driving = 1U;
        uint8_t Status = INK_POLL_PENDING;
        while (Status == INK_POLL_PENDING)
        {
            Status = executeOneBatch(Exec, NULL, NULL);
            if (Status == INK_POLL_PENDING && Exec->RootQueuedNextRound == 0U && Exec->NextRoundMembersHead == NULL)
            {
                waitForEventsOrTimer(Exec);
            }
        }
        finishExecutorRoot(Exec);
        Exec->Driving = 0U;
    }
    // Drain any remaining inbox wakes cleanly.
    osLockAcquire(&Exec->Queue->Lock);
    InkWakeRecord* W = Exec->Queue->InboxHead;
    Exec->Queue->InboxHead = NULL;
    Exec->Queue->InboxTail = NULL;
    while (W != NULL)
    {
        InkWakeRecord* Next = W->NextInbox;
        W->QueuedInInbox = false;
        wakeReleaseLocked(W);
        W = Next;
    }
    --Exec->Queue->RefCount;
    wakeQueueUnlockAndCollect(Exec->Queue);
    free(Exec->TimerHeap);
    free(Exec);
}

// ============================================================================
// Built-in wait sources: yieldNow & sleep
// ============================================================================

typedef struct InkYieldFrame
{
        uint8_t Yielded;
} InkYieldFrame;

static uint8_t yieldPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    (void)Out;
    InkYieldFrame* F = (InkYieldFrame*)FrameRaw;
    if (Ctx->cancel)
    {
        return INK_POLL_CANCELLED;
    }
    if (!F->Yielded)
    {
        F->Yielded = 1U;
        __ink_wait_token_notify(Ctx->wake_token);
        return INK_POLL_PENDING;
    }
    return INK_POLL_READY;
}

static void yieldDestroy(void* FrameRaw)
{
    free(FrameRaw);
}

static const InkTaskDispatch YieldDispatch = {yieldPoll, yieldDestroy};

void __ink_yield_now_create(void** OutFrame, const void** OutDispatch)
{
    *OutFrame = inkRtAlloc(sizeof(InkYieldFrame));
    *OutDispatch = &YieldDispatch;
}

typedef struct InkSleepFrame
{
        uint64_t DelayMs;
        uint64_t StartNs;
        void* TimerHandle;
        uint8_t Started;
} InkSleepFrame;

static uint8_t sleepPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    (void)Out;
    InkSleepFrame* F = (InkSleepFrame*)FrameRaw;
    if (Ctx->cancel)
    {
        if (F->TimerHandle != NULL)
        {
            __ink_timer_unregister(F->TimerHandle);
            F->TimerHandle = NULL;
        }
        return INK_POLL_CANCELLED;
    }
    if (F->DelayMs == 0ULL)
    {
        return INK_POLL_READY;
    }
    const uint64_t Now = osMonotonicNowNs();
    if (!F->Started)
    {
        F->Started = 1U;
        F->StartNs = Now;
        F->TimerHandle = __ink_timer_register(Ctx->wake_token, Now, F->DelayMs);
        return INK_POLL_PENDING;
    }
    const uint64_t ElapsedNs = Now >= F->StartNs ? (Now - F->StartNs) : 0ULL;
    if (ElapsedNs / 1000000ULL >= F->DelayMs)
    {
        if (F->TimerHandle != NULL)
        {
            __ink_timer_unregister(F->TimerHandle);
            F->TimerHandle = NULL;
        }
        return INK_POLL_READY;
    }
    return INK_POLL_PENDING;
}

static void sleepDestroy(void* FrameRaw)
{
    InkSleepFrame* F = (InkSleepFrame*)FrameRaw;
    if (F->TimerHandle != NULL)
    {
        __ink_timer_unregister(F->TimerHandle);
        F->TimerHandle = NULL;
    }
    free(F);
}

static const InkTaskDispatch SleepDispatch = {sleepPoll, sleepDestroy};

void __ink_sleep_create(uint64_t Milliseconds, void** OutFrame, const void** OutDispatch)
{
    InkSleepFrame* F = (InkSleepFrame*)inkRtAlloc(sizeof(InkSleepFrame));
    F->DelayMs = Milliseconds;
    *OutFrame = F;
    *OutDispatch = &SleepDispatch;
}
