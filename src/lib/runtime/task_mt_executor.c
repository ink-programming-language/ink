#include "task_internal.h"

#include <string.h>

// ============================================================================
// Production Work-Stealing Cooperative M:N Multi-Threaded Executor
// ============================================================================

enum
{
    INK_MT_DEQUE_CAP = 256U,
    INK_MT_DEQUE_MASK = INK_MT_DEQUE_CAP - 1U,
    INK_MT_LIFO_POLL_LIMIT = 8U,
};

typedef struct InkMtTask
{
        InkMtNode MtNode;
        InkMtExecutor* Exec;
        InkWakeQueue* Queue; // Retained reference so handles outliving executor remain safe.
        InkDriverRecord Driver;
        void* Frame;
        const InkTaskDispatch* Dispatch;
        void* ResultSlot;
        void* BlockOnOut;
        size_t ResultSize;
        size_t ResultAlign;
        void (*ResultDrop)(void*);
        InkAtomicSize RefCount;
        InkAtomicU32 CancelRequested;
        InkOsCond DoneCond;
        InkWakeRecord* WaiterWake;
        uint8_t ResultInitialized;
        uint8_t ReceiverAbandoned;
        uint8_t Succeeded;
        struct InkMtTask* PrevActive;
        struct InkMtTask* NextActive;
} InkMtTask;

struct InkMtWorker
{
        InkAtomicU64 Top;
        uint8_t PadTop[64U - sizeof(InkAtomicU64)];
        InkAtomicU64 Bottom;
        uint8_t PadBottom[64U - sizeof(InkAtomicU64)];
        InkMtExecutor* Exec;
        size_t Index;
        uint32_t RngState;
        uint32_t LifoStreak;
        InkMtNode* LifoSlot;
        InkDriverRecord* DriverFreeList;
        size_t DriverFreeCount;
        InkWakeRecord* WakeFreeList;
        size_t WakeFreeCount;
        InkAtomicPtr Ring[INK_MT_DEQUE_CAP];
};

struct InkMtExecutor
{
        InkWakeQueue* Queue;    // Owns Queue->Lock and Queue->Cond (worker wakeup only).
        InkOsCond TimerCond;    // Dedicated condvar for the single active timer driver.
        InkOsCond ShutdownCond; // Dedicated condvar for shutdown waiters (prevents signal stealing).
        InkOsCond StartupCond;
        InkOsThread* Threads;
        InkMtWorker* Workers;
        size_t WorkerCount;
        size_t StartedWorkers;
        InkAtomicU64 NextGeneration;
        InkAtomicU64 NextTimerDeadlineNs;
        InkAtomicU32 SleepingWorkers;
        InkAtomicU32 GlobalQueuedCount;
        InkMtNode* ReadyHead;
        InkMtNode* ReadyTail;
        InkTimerHeap Timers;
        InkMtTask* ActiveHead;
        size_t ActiveTaskCount;
        uint32_t WorkWaiters;
        bool TimerWaiterActive;
        uint8_t ShuttingDown;
        uint8_t WorkersStop;
        uint8_t Stopped;
        uint8_t ShutdownClaimed;
};

static INK_THREAD_LOCAL InkMtWorker* CurrentMtWorker = NULL;

static bool isMtWorkerThread(const InkMtExecutor* Exec)
{
    return CurrentMtWorker != NULL && CurrentMtWorker->Exec == Exec;
}

InkDriverRecord* inkMtWorkerAllocDriver(InkMtExecutor* MtExec)
{
    InkMtWorker* W = CurrentMtWorker;
    if (W != NULL && W->Exec == MtExec && W->DriverFreeList != NULL)
    {
        InkDriverRecord* Drv = W->DriverFreeList;
        W->DriverFreeList = Drv->NextFree;
        --W->DriverFreeCount;
        memset(Drv, 0, sizeof(*Drv));
        return Drv;
    }
    return NULL;
}

void inkMtWorkerFreeDriver(InkMtExecutor* MtExec, InkDriverRecord* Drv)
{
    InkMtWorker* W = CurrentMtWorker;
    if (W != NULL && W->Exec == MtExec && W->DriverFreeCount < INK_TASK_FREELIST_MAX)
    {
        Drv->NextFree = W->DriverFreeList;
        W->DriverFreeList = Drv;
        ++W->DriverFreeCount;
        return;
    }
    free(Drv);
}

InkWakeRecord* inkMtWorkerAllocWake(InkMtExecutor* MtExec)
{
    InkMtWorker* W = CurrentMtWorker;
    if (W != NULL && W->Exec == MtExec && W->WakeFreeList != NULL)
    {
        InkWakeRecord* Rec = W->WakeFreeList;
        W->WakeFreeList = Rec->NextFree;
        --W->WakeFreeCount;
        memset(Rec, 0, sizeof(*Rec));
        return Rec;
    }
    return NULL;
}

bool inkMtWorkerTryRecycleWake(InkMtExecutor* MtExec, InkWakeRecord* Rec)
{
    InkMtWorker* W = CurrentMtWorker;
    if (W != NULL && W->Exec == MtExec && W->WakeFreeCount < INK_TASK_FREELIST_MAX)
    {
        Rec->Queue = NULL;
        Rec->NextFree = W->WakeFreeList;
        W->WakeFreeList = Rec;
        ++W->WakeFreeCount;
        return true;
    }
    return false;
}

static bool workerDequePushBottom(InkMtWorker* W, InkMtNode* Node)
{
    const uint64_t B = inkAtomicLoadU64Relaxed(&W->Bottom);
    const uint64_t T = inkAtomicLoadU64Acquire(&W->Top);
    if (B - T >= (uint64_t)INK_MT_DEQUE_CAP)
    {
        return false;
    }
    inkAtomicStorePtrRelaxed(&W->Ring[B & INK_MT_DEQUE_MASK], Node);
    inkAtomicStoreU64Release(&W->Bottom, B + 1ULL);
    return true;
}

static InkMtNode* workerDequePopBottom(InkMtWorker* W)
{
    const uint64_t B0 = inkAtomicLoadU64Relaxed(&W->Bottom);
    if (B0 == 0ULL)
    {
        return NULL;
    }
    const uint64_t B = B0 - 1ULL;
    inkAtomicStoreU64Relaxed(&W->Bottom, B);
    inkAtomicFenceSeqCst();
    const uint64_t T = inkAtomicLoadU64Relaxed(&W->Top);
    if (T > B)
    {
        inkAtomicStoreU64Relaxed(&W->Bottom, T);
        return NULL;
    }
    InkMtNode* Node = (InkMtNode*)inkAtomicLoadPtrRelaxed(&W->Ring[B & INK_MT_DEQUE_MASK]);
    if (T == B)
    {
        uint64_t Expected = T;
        const bool Won = inkAtomicCasU64AcqRel(&W->Top, &Expected, T + 1ULL);
        inkAtomicStoreU64Relaxed(&W->Bottom, T + 1ULL);
        return Won ? Node : NULL;
    }
    return Node;
}

static InkMtNode* workerDequeStealTop(InkMtWorker* Victim)
{
    const uint64_t T = inkAtomicLoadU64Acquire(&Victim->Top);
    inkAtomicFenceSeqCst();
    const uint64_t B = inkAtomicLoadU64Acquire(&Victim->Bottom);
    if (T >= B)
    {
        return NULL;
    }
    InkMtNode* Node = (InkMtNode*)inkAtomicLoadPtrRelaxed(&Victim->Ring[T & INK_MT_DEQUE_MASK]);
    uint64_t Expected = T;
    if (inkAtomicCasU64AcqRel(&Victim->Top, &Expected, T + 1ULL))
    {
        return Node;
    }
    return NULL;
}

static void mtSignalOneWorkerLocked(InkMtExecutor* Exec)
{
    if (Exec->WorkWaiters > 0U)
    {
        osCondSignalOne(&Exec->Queue->Cond);
    }
    else if (Exec->TimerWaiterActive)
    {
        osCondSignalOne(&Exec->TimerCond);
    }
}

static void mtPushGlobalLocked(InkMtExecutor* Exec, InkMtNode* Node)
{
    Node->NextReady = NULL;
    if (Exec->ReadyTail == NULL)
    {
        Exec->ReadyHead = Node;
        Exec->ReadyTail = Node;
    }
    else
    {
        Exec->ReadyTail->NextReady = Node;
        Exec->ReadyTail = Node;
    }
    (void)inkAtomicFetchAddU32AcqRel(&Exec->GlobalQueuedCount, 1U);
    mtSignalOneWorkerLocked(Exec);
}

void inkMtEnqueueScheduledNode(InkMtExecutor* Exec, InkMtNode* Node)
{
    InkMtWorker* Self = CurrentMtWorker;
    if (Self != NULL && Self->Exec == Exec)
    {
        // If peer workers are sleeping, publish to the stealable deque instead of hiding the
        // task in a private LIFO slot so idle cores immediately participate in parallel work.
        InkMtNode* ToPush = Node;
        if (Self->LifoSlot == NULL && inkAtomicLoadU32Acquire(&Exec->SleepingWorkers) == 0U)
        {
            Self->LifoSlot = Node;
            ToPush = NULL;
        }
        else if (Self->LifoSlot != NULL)
        {
            InkMtNode* Prev = Self->LifoSlot;
            Self->LifoSlot = Node;
            ToPush = Prev;
        }
        if (ToPush != NULL)
        {
            if (!workerDequePushBottom(Self, ToPush))
            {
                osLockAcquire(&Exec->Queue->Lock);
                mtPushGlobalLocked(Exec, ToPush);
                osLockRelease(&Exec->Queue->Lock);
                return;
            }
            // Only wake a sleeping peer if another worker can steal from our deque.
            inkAtomicFenceSeqCst();
            if (inkAtomicLoadU32Acquire(&Exec->SleepingWorkers) > 0U)
            {
                osLockAcquire(&Exec->Queue->Lock);
                mtSignalOneWorkerLocked(Exec);
                osLockRelease(&Exec->Queue->Lock);
            }
        }
        return;
    }
    osLockAcquire(&Exec->Queue->Lock);
    mtPushGlobalLocked(Exec, Node);
    osLockRelease(&Exec->Queue->Lock);
}

InkWakeQueue* inkMtExecutorQueue(InkMtExecutor* MtExec)
{
    return MtExec != NULL ? MtExec->Queue : NULL;
}

uint64_t inkMtExecutorNextGeneration(InkMtExecutor* MtExec)
{
    return inkAtomicFetchAddU64Relaxed(&MtExec->NextGeneration, 1ULL) + 1ULL;
}

void inkMtScheduleNodeLocked(InkMtExecutor* MtExec, InkMtNode* Node)
{
    if (MtExec == NULL || Node == NULL)
    {
        return;
    }
    uint32_t State = inkAtomicLoadU32Acquire(&Node->State);
    for (;;)
    {
        if (State == INK_MT_FINISHED || State == INK_MT_SCHEDULED || State == INK_MT_RUNNING_NOTIFIED)
        {
            return;
        }
        if (State == INK_MT_IDLE)
        {
            if (inkAtomicCasU32AcqRel(&Node->State, &State, INK_MT_SCHEDULED))
            {
                mtPushGlobalLocked(MtExec, Node);
                return;
            }
            continue;
        }
        if (State == INK_MT_RUNNING)
        {
            if (inkAtomicCasU32AcqRel(&Node->State, &State, INK_MT_RUNNING_NOTIFIED))
            {
                return;
            }
            continue;
        }
        return;
    }
}

void inkMtScheduleNode(InkMtExecutor* MtExec, InkMtNode* Node)
{
    if (MtExec == NULL || Node == NULL)
    {
        return;
    }
    uint32_t State = inkAtomicLoadU32Acquire(&Node->State);
    for (;;)
    {
        if (State == INK_MT_FINISHED || State == INK_MT_SCHEDULED || State == INK_MT_RUNNING_NOTIFIED)
        {
            return;
        }
        if (State == INK_MT_IDLE)
        {
            if (inkAtomicCasU32AcqRel(&Node->State, &State, INK_MT_SCHEDULED))
            {
                inkMtEnqueueScheduledNode(MtExec, Node);
                return;
            }
            continue;
        }
        if (State == INK_MT_RUNNING)
        {
            if (inkAtomicCasU32AcqRel(&Node->State, &State, INK_MT_RUNNING_NOTIFIED))
            {
                return;
            }
            continue;
        }
        return;
    }
}

void inkMtWakeNotifyPinned(InkMtExecutor* MtExec, InkWakeRecord* W)
{
    if (MtExec == NULL || W == NULL || W->MtNode == NULL)
    {
        return;
    }
    InkMtNode* Node = W->MtNode;
    if (inkAtomicLoadU32Acquire(&Node->State) == INK_MT_FINISHED)
    {
        return;
    }
    inkAtomicStoreU32Release(&W->PendingNotify, 1U);
    if (inkAtomicExchangeU32AcqRel(&W->QueuedInInbox, 1U) == 0U)
    {
        (void)inkAtomicFetchAddSizeRelaxed(&W->RefCount, 1U);
        void* Head = inkAtomicLoadPtrAcquire(&Node->InboxHead);
        for (;;)
        {
            W->NextInbox = (InkWakeRecord*)Head;
            if (inkAtomicCasPtrAcqRel(&Node->InboxHead, &Head, W))
            {
                break;
            }
        }
    }
    inkMtScheduleNode(MtExec, Node);
}

static void mtUpdateNextTimerDeadlineLocked(InkMtExecutor* MtExec)
{
    const uint64_t NextDeadline = MtExec->Timers.Count > 0U ? MtExec->Timers.Items[0]->DeadlineNs : UINT64_MAX;
    inkAtomicStoreU64Release(&MtExec->NextTimerDeadlineNs, NextDeadline);
}

void inkMtTimerPushLocked(InkMtExecutor* MtExec, InkTimerNode* Node)
{
    inkTimerHeapPush(&MtExec->Timers, Node);
    mtUpdateNextTimerDeadlineLocked(MtExec);
    if (Node->HeapIndex == 0U)
    {
        if (MtExec->TimerWaiterActive)
        {
            osCondSignalOne(&MtExec->TimerCond);
        }
        else if (MtExec->WorkWaiters > 0U)
        {
            osCondSignalOne(&MtExec->Queue->Cond);
        }
    }
}

void inkMtTimerRemoveLocked(InkMtExecutor* MtExec, InkTimerNode* Node)
{
    if (Node->Active && Node->HeapIndex < MtExec->Timers.Count && MtExec->Timers.Items[Node->HeapIndex] == Node)
    {
        inkTimerHeapRemoveAt(&MtExec->Timers, Node->HeapIndex);
        mtUpdateNextTimerDeadlineLocked(MtExec);
    }
}

void inkMtDrainNodeInbox(InkMtNode* Node, bool MarkDriversReady)
{
    InkWakeRecord* Inbox = (InkWakeRecord*)inkAtomicExchangePtrAcqRel(&Node->InboxHead, NULL);
    while (Inbox != NULL)
    {
        InkWakeRecord* Next = Inbox->NextInbox;
        Inbox->NextInbox = NULL;
        (void)inkAtomicExchangeU32AcqRel(&Inbox->QueuedInInbox, 0U);
        const bool Active = ((inkAtomicLoadU32Acquire(&Inbox->NotifyState) & 1U) == 0U) && (inkAtomicExchangeU32AcqRel(&Inbox->PendingNotify, 0U) != 0U);
        InkDriverRecord* Drv = Inbox->TargetDriver;
        const uint64_t Gen = Inbox->Generation;
        __ink_wait_token_release(Inbox);
        if (MarkDriversReady && Active && Drv != NULL && Drv->Generation == Gen)
        {
            for (; Drv != NULL; Drv = Drv->Parent)
            {
                Drv->Ready = true;
            }
        }
        Inbox = Next;
    }
}

static void mtTaskFreeUnlocked(InkMtTask* T)
{
    InkWakeQueue* Queue = T->Queue;
    inkOwnedSlotDropAndFree(&T->ResultSlot, T->ResultSize, T->ResultAlign, T->ResultDrop, T->ResultInitialized);
    T->ResultInitialized = 0U;
    osCondDestroy(&T->DoneCond);
    free(T);
    inkWakeQueueRelease(Queue);
}

static void mtTaskRetain(InkMtTask* T)
{
    if (T != NULL)
    {
        (void)inkAtomicFetchAddSizeRelaxed(&T->RefCount, 1U);
    }
}

static void mtTaskRelease(InkMtTask* T)
{
    if (T == NULL)
    {
        return;
    }
    const size_t Prev = inkAtomicFetchSubSizeAcqRel(&T->RefCount, 1U);
    if (Prev == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Prev == 1U)
    {
        mtTaskFreeUnlocked(T);
    }
}

static void mtDriveTask(InkMtExecutor* Exec, InkMtTask* T)
{
    // Transition SCHEDULED -> RUNNING with full barrier before draining inbox and reading CancelRequested.
    if (inkAtomicLoadU32Acquire(&T->MtNode.State) == INK_MT_FINISHED)
    {
        inkMtDrainNodeInbox(&T->MtNode, false);
        return;
    }
    (void)inkAtomicExchangeU32AcqRel(&T->MtNode.State, INK_MT_RUNNING);
    inkMtDrainNodeInbox(&T->MtNode, true);
    const uint8_t Cancel = inkAtomicLoadU32Acquire(&T->CancelRequested) != 0U ? 1U : 0U;

    if (Cancel != 0U && !T->Driver.Cancelling)
    {
        inkPropagateDriverCancel(&T->Driver);
    }
    T->Driver.Cancelling = Cancel;

    void* OutSlot = T->BlockOnOut != NULL ? T->BlockOnOut : T->ResultSlot;
    InkDriverRecord* Saved = inkTaskGetCurrentDriver();
    inkTaskSetCurrentDriver(&T->Driver);
    const InkPollContext Ctx = {T->Driver.Wake, &T->Driver, Cancel};
    const uint8_t Status = T->Dispatch->poll(T->Frame, &Ctx, OutSlot);
    inkTaskSetCurrentDriver(Saved);

    if (Status == INK_POLL_PENDING)
    {
        if (Cancel == 0U && inkAtomicLoadU32Acquire(&T->CancelRequested) != 0U)
        {
            inkAtomicStoreU32Release(&T->MtNode.State, INK_MT_SCHEDULED);
            inkMtEnqueueScheduledNode(Exec, &T->MtNode);
            return;
        }
        // Retain a temporary reference BEFORE releasing RUNNING -> IDLE so another worker
        // completing and freeing T cannot cause UAF during the post-IDLE cancellation check.
        mtTaskRetain(T);
        uint32_t Expected = INK_MT_RUNNING;
        if (!inkAtomicCasU32AcqRel(&T->MtNode.State, &Expected, INK_MT_IDLE))
        {
            // Notified while running (INK_MT_RUNNING_NOTIFIED): reschedule directly without locks.
            inkAtomicStoreU32Release(&T->MtNode.State, INK_MT_SCHEDULED);
            inkMtEnqueueScheduledNode(Exec, &T->MtNode);
            mtTaskRelease(T);
            return;
        }
        // Check if cancellation arrived concurrently between our pre-CAS check and RUNNING -> IDLE.
        if (Cancel == 0U && inkAtomicLoadU32Acquire(&T->CancelRequested) != 0U)
        {
            inkMtScheduleNode(Exec, &T->MtNode);
        }
        mtTaskRelease(T);
        return;
    }

    // Terminal state: close wake and destroy frame before taking scheduler lock.
    if (T->Driver.Wake != NULL)
    {
        inkWakeCloseAndRelease(T->Driver.Wake);
        T->Driver.Wake = NULL;
    }
    void* FrameToDestroy = T->Frame;
    const InkTaskDispatch* DispatchToDestroy = T->Dispatch;
    T->Frame = NULL;
    T->Dispatch = NULL;
    __ink_task_destroy(FrameToDestroy, DispatchToDestroy);

    void* DropSlot = NULL;
    uint8_t DropInit = 0U;
    InkWakeRecord* WaiterToNotify = NULL;

    InkWakeQueue* Queue = Exec->Queue;
    osLockAcquire(&Queue->Lock);
    inkAtomicStoreU32Release(&T->MtNode.State, INK_MT_FINISHED);
    inkMtDrainNodeInbox(&T->MtNode, false);
    if (Status == INK_POLL_READY)
    {
        T->Succeeded = 1U;
        if (T->BlockOnOut == NULL && T->ResultSize > 0U)
        {
            T->ResultInitialized = 1U;
            if (T->ReceiverAbandoned)
            {
                DropSlot = T->ResultSlot;
                DropInit = T->ResultInitialized;
                T->ResultSlot = NULL;
                T->ResultInitialized = 0U;
            }
        }
    }
    else
    {
        T->Succeeded = 0U;
    }

    if (T->PrevActive != NULL)
    {
        T->PrevActive->NextActive = T->NextActive;
    }
    else if (Exec->ActiveHead == T)
    {
        Exec->ActiveHead = T->NextActive;
    }
    if (T->NextActive != NULL)
    {
        T->NextActive->PrevActive = T->PrevActive;
    }
    T->PrevActive = NULL;
    T->NextActive = NULL;
    if (Exec->ActiveTaskCount > 0U)
    {
        --Exec->ActiveTaskCount;
    }
    if (Exec->ShuttingDown && Exec->ActiveTaskCount == 0U)
    {
        osCondSignalAll(&Exec->ShutdownCond);
    }

    const size_t ResultSizeLocal = T->ResultSize;
    const size_t ResultAlignLocal = T->ResultAlign;
    void (*const ResultDropLocal)(void*) = T->ResultDrop;

    WaiterToNotify = T->WaiterWake;
    T->WaiterWake = NULL;
    osCondSignalAll(&T->DoneCond);
    osLockRelease(&Queue->Lock);

    inkOwnedSlotDropAndFree(&DropSlot, ResultSizeLocal, ResultAlignLocal, ResultDropLocal, DropInit);
    if (WaiterToNotify != NULL)
    {
        __ink_wait_token_notify(WaiterToNotify);
        __ink_wait_token_release(WaiterToNotify);
    }
    mtTaskRelease(T);
}

static uint32_t workerNextRand(InkMtWorker* W)
{
    uint32_t X = W->RngState;
    X ^= X << 13U;
    X ^= X >> 17U;
    X ^= X << 5U;
    W->RngState = X != 0U ? X : 0x9E3779B9U;
    return W->RngState;
}

static InkMtNode* workerPopGlobalLocked(InkMtExecutor* Exec)
{
    InkMtNode* Node = Exec->ReadyHead;
    if (Node != NULL)
    {
        Exec->ReadyHead = Node->NextReady;
        if (Exec->ReadyHead == NULL)
        {
            Exec->ReadyTail = NULL;
        }
        Node->NextReady = NULL;
        (void)inkAtomicFetchSubU32AcqRel(&Exec->GlobalQueuedCount, 1U);
    }
    return Node;
}

static InkMtNode* workerTryPopWork(InkMtExecutor* Exec, InkMtWorker* Self, bool CheckGlobalFirst)
{
    // Periodically check the global injection queue first so continuously yielding local tasks
    // cannot starve newly spawned tasks, blockOn roots, reactor wakes, or timer wakes.
    if (CheckGlobalFirst && inkAtomicLoadU32Acquire(&Exec->GlobalQueuedCount) > 0U)
    {
        osLockAcquire(&Exec->Queue->Lock);
        InkMtNode* Global = workerPopGlobalLocked(Exec);
        osLockRelease(&Exec->Queue->Lock);
        if (Global != NULL)
        {
            return Global;
        }
    }

    // 1. LIFO slot (capped streak so global/FIFO work cannot starve).
    if (Self->LifoSlot != NULL)
    {
        if (Self->LifoStreak < INK_MT_LIFO_POLL_LIMIT)
        {
            InkMtNode* Node = Self->LifoSlot;
            Self->LifoSlot = NULL;
            ++Self->LifoStreak;
            return Node;
        }
        // Flush LIFO slot to deque periodically for fairness.
        InkMtNode* Flushed = Self->LifoSlot;
        Self->LifoSlot = NULL;
        Self->LifoStreak = 0U;
        if (!workerDequePushBottom(Self, Flushed))
        {
            return Flushed;
        }
    }
    else
    {
        Self->LifoStreak = 0U;
    }

    // 2. Local Chase-Lev deque (lock-free).
    InkMtNode* Local = workerDequePopBottom(Self);
    if (Local != NULL)
    {
        return Local;
    }

    // 3. Global injection queue (check atomic count before taking lock).
    if (inkAtomicLoadU32Acquire(&Exec->GlobalQueuedCount) > 0U)
    {
        osLockAcquire(&Exec->Queue->Lock);
        InkMtNode* Global = workerPopGlobalLocked(Exec);
        osLockRelease(&Exec->Queue->Lock);
        if (Global != NULL)
        {
            return Global;
        }
    }

    // 4. Steal from peer workers starting at a random victim index.
    const size_t Count = Exec->WorkerCount;
    if (Count > 1U)
    {
        const size_t Start = (size_t)(workerNextRand(Self) % (uint32_t)Count);
        for (size_t Step = 0U; Step < Count; ++Step)
        {
            const size_t VictimIdx = (Start + Step) % Count;
            if (VictimIdx == Self->Index)
            {
                continue;
            }
            InkMtNode* Stolen = workerDequeStealTop(&Exec->Workers[VictimIdx]);
            if (Stolen != NULL)
            {
                return Stolen;
            }
        }
    }
    return NULL;
}

static size_t mtCollectExpiredTimersLocked(InkMtExecutor* Exec, uint64_t NowNs, InkWakeRecord** OutWakes, size_t MaxWakes)
{
    size_t Count = 0U;
    while (Count < MaxWakes && Exec->Timers.Count > 0U && Exec->Timers.Items[0]->DeadlineNs <= NowNs)
    {
        InkTimerNode* Timer = Exec->Timers.Items[0];
        inkTimerHeapRemoveAt(&Exec->Timers, 0U);
        if (Timer->Wake != NULL)
        {
            OutWakes[Count++] = (InkWakeRecord*)__ink_wait_token_retain(Timer->Wake);
        }
    }
    mtUpdateNextTimerDeadlineLocked(Exec);
    return Count;
}

static void mtPollExpiredTimersIfDue(InkMtExecutor* Exec)
{
    const uint64_t NextDeadline = inkAtomicLoadU64Acquire(&Exec->NextTimerDeadlineNs);
    if (NextDeadline == UINT64_MAX)
    {
        return;
    }
    const uint64_t NowNs = osMonotonicNowNs();
    if (NowNs < NextDeadline)
    {
        return;
    }
    InkWakeQueue* Queue = Exec->Queue;
    InkWakeRecord* Expired[32];
    size_t ExpiredCount = 0U;
    osLockAcquire(&Queue->Lock);
    if (Exec->Timers.Count > 0U && Exec->Timers.Items[0]->DeadlineNs <= NowNs)
    {
        ExpiredCount = mtCollectExpiredTimersLocked(Exec, NowNs, Expired, 32U);
    }
    osLockRelease(&Queue->Lock);
    for (size_t I = 0U; I < ExpiredCount; ++I)
    {
        __ink_wait_token_notify(Expired[I]);
        __ink_wait_token_release(Expired[I]);
    }
}

static INK_OS_THREAD_RETURN mtWorkerMain(INK_OS_THREAD_ARG Arg)
{
    InkMtWorker* Self = (InkMtWorker*)Arg;
    InkMtExecutor* Exec = Self->Exec;
    CurrentMtWorker = Self;

    InkWakeQueue* Queue = Exec->Queue;
    osLockAcquire(&Queue->Lock);
    ++Exec->StartedWorkers;
    osCondSignalAll(&Exec->StartupCond);
    osLockRelease(&Queue->Lock);

    uint32_t PollStreak = 0U;
    for (;;)
    {
        const bool CheckGlobalFirst = (PollStreak != 0U) && ((PollStreak & 31U) == 0U);
        if (CheckGlobalFirst)
        {
            mtPollExpiredTimersIfDue(Exec);
        }
        InkMtNode* Node = workerTryPopWork(Exec, Self, CheckGlobalFirst);
        if (Node != NULL)
        {
            if (Node->Kind == INK_MT_NODE_TASK)
            {
                mtDriveTask(Exec, (InkMtTask*)Node->Owner);
            }
            else
            {
                inkDriveMtGroupMember(Exec, (InkGroupMember*)Node->Owner);
            }
            ++PollStreak;
            continue;
        }
        PollStreak = 0U;

        // No immediately visible work: enter sleep check under Queue->Lock.
        osLockAcquire(&Queue->Lock);
        if (Exec->Timers.Count > 0U)
        {
            const uint64_t NowNs = osMonotonicNowNs();
            if (Exec->Timers.Items[0]->DeadlineNs <= NowNs)
            {
                InkWakeRecord* Expired[32];
                const size_t ExpiredCount = mtCollectExpiredTimersLocked(Exec, NowNs, Expired, 32U);
                osLockRelease(&Queue->Lock);
                for (size_t I = 0U; I < ExpiredCount; ++I)
                {
                    __ink_wait_token_notify(Expired[I]);
                    __ink_wait_token_release(Expired[I]);
                }
                continue;
            }
        }

        if (Exec->ReadyHead != NULL)
        {
            InkMtNode* Global = workerPopGlobalLocked(Exec);
            osLockRelease(&Queue->Lock);
            if (Global != NULL)
            {
                if (Global->Kind == INK_MT_NODE_TASK)
                {
                    mtDriveTask(Exec, (InkMtTask*)Global->Owner);
                }
                else
                {
                    inkDriveMtGroupMember(Exec, (InkGroupMember*)Global->Owner);
                }
            }
            continue;
        }

        if (Exec->WorkersStop)
        {
            osLockRelease(&Queue->Lock);
            break;
        }

        // Publish sleep status with SeqCst fence, then re-probe peer deques once to avoid missed wakes.
        (void)inkAtomicFetchAddU32SeqCst(&Exec->SleepingWorkers, 1U);
        bool PeerHasWork = false;
        if (Exec->WorkerCount > 1U)
        {
            for (size_t I = 0U; I < Exec->WorkerCount; ++I)
            {
                if (I == Self->Index)
                {
                    continue;
                }
                const uint64_t T = inkAtomicLoadU64Acquire(&Exec->Workers[I].Top);
                const uint64_t B = inkAtomicLoadU64Acquire(&Exec->Workers[I].Bottom);
                if (T < B)
                {
                    PeerHasWork = true;
                    break;
                }
            }
        }
        if (PeerHasWork || Exec->ReadyHead != NULL || Exec->WorkersStop)
        {
            (void)inkAtomicFetchSubU32AcqRel(&Exec->SleepingWorkers, 1U);
            osLockRelease(&Queue->Lock);
            continue;
        }

        // Designate at most ONE worker to drive the timer heap (eliminates timer thundering herd).
        if (!Exec->TimerWaiterActive && Exec->Timers.Count > 0U)
        {
            const uint64_t Earliest = Exec->Timers.Items[0]->DeadlineNs;
            const uint64_t NowNs = osMonotonicNowNs();
            if (Earliest > NowNs)
            {
                Exec->TimerWaiterActive = true;
                (void)osCondWaitNs(&Exec->TimerCond, &Queue->Lock, Earliest - NowNs);
                Exec->TimerWaiterActive = false;
            }
        }
        else
        {
            ++Exec->WorkWaiters;
            osCondWait(&Queue->Cond, &Queue->Lock);
            --Exec->WorkWaiters;
        }
        (void)inkAtomicFetchSubU32AcqRel(&Exec->SleepingWorkers, 1U);
        osLockRelease(&Queue->Lock);
    }

    // Drain per-worker freelists cleanly before thread exit.
    while (Self->DriverFreeList != NULL)
    {
        InkDriverRecord* Drv = Self->DriverFreeList;
        Self->DriverFreeList = Drv->NextFree;
        free(Drv);
    }
    while (Self->WakeFreeList != NULL)
    {
        InkWakeRecord* Rec = Self->WakeFreeList;
        Self->WakeFreeList = Rec->NextFree;
        free(Rec);
    }
    CurrentMtWorker = NULL;
    return INK_OS_THREAD_RETVAL;
}

void* __ink_mt_executor_create(size_t Workers)
{
    if (Workers == 0U)
    {
        Workers = __ink_os_cpu_count();
        if (Workers == 0U)
        {
            Workers = 1U;
        }
    }
    if (Workers > SIZE_MAX / sizeof(InkOsThread) || Workers > SIZE_MAX / sizeof(InkMtWorker))
    {
        __ink_trap(INK_TRAP_CAPACITY_OVERFLOW);
    }
    InkMtExecutor* Exec = (InkMtExecutor*)inkRtAlloc(sizeof(InkMtExecutor));
    Exec->Queue = inkWakeQueueCreate(NULL, Exec);
    osCondInit(&Exec->TimerCond);
    osCondInit(&Exec->ShutdownCond);
    osCondInit(&Exec->StartupCond);
    Exec->WorkerCount = Workers;
    inkAtomicInitU64(&Exec->NextGeneration, 1ULL);
    inkAtomicInitU64(&Exec->NextTimerDeadlineNs, UINT64_MAX);
    inkAtomicInitU32(&Exec->SleepingWorkers, 0U);
    inkAtomicInitU32(&Exec->GlobalQueuedCount, 0U);
    Exec->Threads = (InkOsThread*)inkRtAlloc(sizeof(InkOsThread) * Workers);
    // Allocate cache-line aligned per-worker state to eliminate false sharing across cores.
    Exec->Workers = (InkMtWorker*)__ink_heap_alloc(sizeof(InkMtWorker) * Workers, 64U);
    memset(Exec->Workers, 0, sizeof(InkMtWorker) * Workers);

    for (size_t I = 0U; I < Workers; ++I)
    {
        InkMtWorker* W = &Exec->Workers[I];
        inkAtomicInitU64(&W->Top, 1ULL);
        inkAtomicInitU64(&W->Bottom, 1ULL);
        W->Exec = Exec;
        W->Index = I;
        W->RngState = (uint32_t)(I * 2654435761U + 0x9E3779B9U);
        if (osThreadCreate(&Exec->Threads[I], mtWorkerMain, W) != 0)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
    }

    osLockAcquire(&Exec->Queue->Lock);
    while (Exec->StartedWorkers < Workers)
    {
        osCondWait(&Exec->StartupCond, &Exec->Queue->Lock);
    }
    osLockRelease(&Exec->Queue->Lock);
    return Exec;
}

void __ink_mt_executor_shutdown(void* ExecRaw)
{
    if (ExecRaw == NULL)
    {
        return;
    }
    InkMtExecutor* Exec = (InkMtExecutor*)ExecRaw;
    if (isMtWorkerThread(Exec))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkWakeQueue* Queue = Exec->Queue;
    osLockAcquire(&Queue->Lock);
    if (Exec->Stopped)
    {
        osLockRelease(&Queue->Lock);
        return;
    }
    if (Exec->ShutdownClaimed)
    {
        while (!Exec->Stopped)
        {
            osCondWait(&Exec->ShutdownCond, &Queue->Lock);
        }
        osLockRelease(&Queue->Lock);
        return;
    }
    Exec->ShutdownClaimed = 1U;
    Exec->ShuttingDown = 1U;
    for (InkMtTask* T = Exec->ActiveHead; T != NULL; T = T->NextActive)
    {
        inkAtomicStoreU32Release(&T->CancelRequested, 1U);
        inkMtScheduleNodeLocked(Exec, &T->MtNode);
    }
    osCondSignalAll(&Queue->Cond);
    osCondSignalAll(&Exec->TimerCond);
    while (Exec->ActiveTaskCount > 0U)
    {
        osCondWait(&Exec->ShutdownCond, &Queue->Lock);
    }
    Exec->WorkersStop = 1U;
    osCondSignalAll(&Queue->Cond);
    osCondSignalAll(&Exec->TimerCond);
    osLockRelease(&Queue->Lock);

    for (size_t I = 0U; I < Exec->WorkerCount; ++I)
    {
        (void)osThreadJoin(Exec->Threads[I]);
    }

    osLockAcquire(&Queue->Lock);
    Exec->Stopped = 1U;
    osCondSignalAll(&Exec->ShutdownCond);
    osLockRelease(&Queue->Lock);
}

void __ink_mt_executor_destroy(void* ExecRaw)
{
    if (ExecRaw == NULL)
    {
        return;
    }
    InkMtExecutor* Exec = (InkMtExecutor*)ExecRaw;
    __ink_mt_executor_shutdown(Exec);

    InkWakeQueue* Queue = Exec->Queue;
    osLockAcquire(&Queue->Lock);
    inkTimerHeapDeactivateAllLocked(&Exec->Timers);
    mtUpdateNextTimerDeadlineLocked(Exec);
    Queue->MtExec = NULL;
    osLockRelease(&Queue->Lock);
    inkWakeQueueRelease(Queue);

    osCondDestroy(&Exec->TimerCond);
    osCondDestroy(&Exec->ShutdownCond);
    osCondDestroy(&Exec->StartupCond);
    free(Exec->Timers.Items);
    free(Exec->Threads);
    __ink_heap_free(Exec->Workers, sizeof(InkMtWorker) * Exec->WorkerCount, 64U);
    free(Exec);
}

static InkMtTask* mtSpawnInternal(InkMtExecutor* Exec, void* Frame, const InkTaskDispatch* Dispatch, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void* BlockOnOut)
{
    InkWakeQueue* Queue = Exec->Queue;
    const uint64_t Gen = inkMtExecutorNextGeneration(Exec);
    inkWakeQueueRetain(Queue);

    InkMtTask* T = (InkMtTask*)inkRtAlloc(sizeof(InkMtTask));
    T->MtNode.Kind = INK_MT_NODE_TASK;
    inkAtomicInitU32(&T->MtNode.State, INK_MT_IDLE);
    inkAtomicInitPtr(&T->MtNode.InboxHead, NULL);
    T->MtNode.Owner = T;
    T->Exec = Exec;
    T->Queue = Queue;
    T->Frame = Frame;
    T->Dispatch = Dispatch;
    T->BlockOnOut = BlockOnOut;
    T->ResultSize = ResultSize;
    T->ResultAlign = inkNormalizeAlign(ResultAlign);
    T->ResultDrop = ResultDrop;
    if (BlockOnOut == NULL && ResultSize > 0U)
    {
        T->ResultSlot = __ink_heap_alloc(ResultSize, T->ResultAlign);
    }
    osCondInit(&T->DoneCond);
    T->Driver.MtExecutor = Exec;
    T->Driver.MtNode = &T->MtNode;
    T->Driver.Frame = Frame;
    T->Driver.Dispatch = Dispatch;
    T->Driver.Generation = Gen;
    T->Driver.Wake = inkWakeCreate(NULL, Exec, &T->Driver);
    // RefCount = 2: one held by executor active list, one held by caller handle.
    inkAtomicInitSize(&T->RefCount, 2U);
    inkAtomicInitU32(&T->CancelRequested, 0U);

    osLockAcquire(&Queue->Lock);
    if (Exec->ShuttingDown)
    {
        osLockRelease(&Queue->Lock);
        inkWakeCloseAndRelease(T->Driver.Wake);
        T->Driver.Wake = NULL;
        __ink_task_destroy(T->Frame, T->Dispatch);
        T->Frame = NULL;
        T->Dispatch = NULL;
        inkAtomicInitSize(&T->RefCount, 0U);
        mtTaskFreeUnlocked(T);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    T->NextActive = Exec->ActiveHead;
    if (Exec->ActiveHead != NULL)
    {
        Exec->ActiveHead->PrevActive = T;
    }
    Exec->ActiveHead = T;
    ++Exec->ActiveTaskCount;
    osLockRelease(&Queue->Lock);

    inkMtScheduleNode(Exec, &T->MtNode);
    return T;
}

void* __ink_mt_executor_spawn(void* ExecRaw, void* Frame, const InkTaskDispatch* Dispatch, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*))
{
    InkMtExecutor* Exec = (InkMtExecutor*)ExecRaw;
    if (Exec == NULL || Frame == NULL || Dispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    return mtSpawnInternal(Exec, Frame, Dispatch, ResultSize, ResultAlign, ResultDrop, NULL);
}

void __ink_mt_executor_block_on(void* ExecRaw, void* Frame, const InkTaskDispatch* Dispatch, void* Out)
{
    InkMtExecutor* Exec = (InkMtExecutor*)ExecRaw;
    if (Exec == NULL || Frame == NULL || Dispatch == NULL || isMtWorkerThread(Exec))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkMtTask* T = mtSpawnInternal(Exec, Frame, Dispatch, 0U, 1U, NULL, Out);
    InkWakeQueue* Queue = T->Queue;
    osLockAcquire(&Queue->Lock);
    while (inkAtomicLoadU32Acquire(&T->MtNode.State) != INK_MT_FINISHED)
    {
        osCondWait(&T->DoneCond, &Queue->Lock);
    }
    const uint8_t Succeeded = T->Succeeded;
    osLockRelease(&Queue->Lock);
    mtTaskRelease(T);
    if (!Succeeded)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
}

void __ink_mt_handle_request_cancel(void* HandleRaw)
{
    InkMtTask* T = (InkMtTask*)HandleRaw;
    if (T == NULL)
    {
        return;
    }
    inkAtomicStoreU32Release(&T->CancelRequested, 1U);
    if (inkAtomicLoadU32Acquire(&T->MtNode.State) != INK_MT_FINISHED)
    {
        InkWakeQueue* Queue = T->Queue;
        osLockAcquire(&Queue->Lock);
        InkMtExecutor* Exec = Queue->MtExec;
        if (Exec != NULL && inkAtomicLoadU32Acquire(&T->MtNode.State) != INK_MT_FINISHED)
        {
            inkMtScheduleNodeLocked(Exec, &T->MtNode);
        }
        osLockRelease(&Queue->Lock);
    }
}

uint8_t __ink_mt_handle_join(void* HandleRaw, void* Out)
{
    InkMtTask* T = (InkMtTask*)HandleRaw;
    if (T == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkWakeQueue* Queue = T->Queue;
    osLockAcquire(&Queue->Lock);
    if (inkAtomicLoadU32Acquire(&T->MtNode.State) != INK_MT_FINISHED && Queue->MtExec != NULL && isMtWorkerThread(Queue->MtExec))
    {
        osLockRelease(&Queue->Lock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    while (inkAtomicLoadU32Acquire(&T->MtNode.State) != INK_MT_FINISHED)
    {
        osCondWait(&T->DoneCond, &Queue->Lock);
    }
    const uint8_t Succeeded = T->Succeeded;
    if (Succeeded && T->ResultSize > 0U && Out != NULL && T->ResultSlot != NULL)
    {
        if (!T->ResultInitialized)
        {
            osLockRelease(&Queue->Lock);
            __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
        }
        memcpy(Out, T->ResultSlot, T->ResultSize);
        T->ResultInitialized = 0U;
    }
    osLockRelease(&Queue->Lock);
    return Succeeded;
}

void __ink_mt_handle_destroy(void* HandleRaw)
{
    InkMtTask* T = (InkMtTask*)HandleRaw;
    if (T == NULL)
    {
        return;
    }
    void* DropSlot = NULL;
    uint8_t DropInit = 0U;
    InkWakeQueue* Queue = T->Queue;
    osLockAcquire(&Queue->Lock);
    T->ReceiverAbandoned = 1U;
    if (inkAtomicLoadU32Acquire(&T->MtNode.State) == INK_MT_FINISHED && T->ResultInitialized)
    {
        DropSlot = T->ResultSlot;
        DropInit = T->ResultInitialized;
        T->ResultSlot = NULL;
        T->ResultInitialized = 0U;
    }
    osLockRelease(&Queue->Lock);
    inkOwnedSlotDropAndFree(&DropSlot, T->ResultSize, T->ResultAlign, T->ResultDrop, DropInit);
    mtTaskRelease(T);
}

typedef struct InkMtWaitHandleFrame
{
        InkMtTask* Task;
        uint8_t Started;
} InkMtWaitHandleFrame;

static uint8_t mtWaitHandlePoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    InkMtWaitHandleFrame* F = (InkMtWaitHandleFrame*)FrameRaw;
    InkMtTask* T = F->Task;
    if (T == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkWakeQueue* Queue = T->Queue;
    InkWakeRecord* OldWake = NULL;

    if (Ctx->cancel)
    {
        if (!F->Started)
        {
            return INK_POLL_CANCELLED;
        }
        osLockAcquire(&Queue->Lock);
        if (inkAtomicLoadU32Acquire(&T->MtNode.State) != INK_MT_FINISHED)
        {
            inkAtomicStoreU32Release(&T->CancelRequested, 1U);
            if (Queue->MtExec != NULL)
            {
                inkMtScheduleNodeLocked(Queue->MtExec, &T->MtNode);
            }
            if (T->WaiterWake != (InkWakeRecord*)Ctx->wake_token)
            {
                OldWake = T->WaiterWake;
                T->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
            }
            osLockRelease(&Queue->Lock);
            inkWakeRelease(&OldWake);
            return INK_POLL_PENDING;
        }
        OldWake = T->WaiterWake;
        T->WaiterWake = NULL;
        osLockRelease(&Queue->Lock);
        inkWakeRelease(&OldWake);
        return INK_POLL_CANCELLED;
    }

    F->Started = 1U;
    osLockAcquire(&Queue->Lock);
    if (inkAtomicLoadU32Acquire(&T->MtNode.State) == INK_MT_FINISHED)
    {
        OldWake = T->WaiterWake;
        T->WaiterWake = NULL;
        const uint8_t Succeeded = T->Succeeded;
        if (Succeeded && T->ResultSize > 0U && Out != NULL && T->ResultSlot != NULL && T->ResultInitialized)
        {
            memcpy(Out, T->ResultSlot, T->ResultSize);
            T->ResultInitialized = 0U;
        }
        osLockRelease(&Queue->Lock);
        inkWakeRelease(&OldWake);
        return Succeeded ? INK_POLL_READY : INK_POLL_CANCELLED;
    }
    if (T->WaiterWake != (InkWakeRecord*)Ctx->wake_token)
    {
        OldWake = T->WaiterWake;
        T->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    }
    osLockRelease(&Queue->Lock);
    inkWakeRelease(&OldWake);
    return INK_POLL_PENDING;
}

static void mtWaitHandleDestroy(void* FrameRaw)
{
    InkMtWaitHandleFrame* F = (InkMtWaitHandleFrame*)FrameRaw;
    if (F->Task != NULL)
    {
        InkMtTask* T = F->Task;
        F->Task = NULL;
        InkWakeRecord* OldWake = NULL;
        osLockAcquire(&T->Queue->Lock);
        OldWake = T->WaiterWake;
        T->WaiterWake = NULL;
        osLockRelease(&T->Queue->Lock);
        inkWakeRelease(&OldWake);
        __ink_mt_handle_destroy(T);
    }
    free(F);
}

static const InkTaskDispatch MtWaitHandleDispatch = {mtWaitHandlePoll, mtWaitHandleDestroy};

void __ink_mt_handle_wait_create(void* HandleRaw, void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    if (HandleRaw == NULL || OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkMtWaitHandleFrame* F = (InkMtWaitHandleFrame*)inkRtAlloc(sizeof(InkMtWaitHandleFrame));
    F->Task = (InkMtTask*)HandleRaw;
    *OutFrame = F;
    *OutDispatch = &MtWaitHandleDispatch;
}
