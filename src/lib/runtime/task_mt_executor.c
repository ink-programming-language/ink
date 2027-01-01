#include "task_internal.h"

#include <string.h>

// ============================================================================
// Production Cooperative M:N Multi-Threaded Executor
// ============================================================================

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
        size_t RefCount;
        InkOsCond DoneCond;
        InkWakeRecord* WaiterWake;
        uint8_t ResultInitialized;
        uint8_t ReceiverAbandoned;
        uint8_t Succeeded;
        uint8_t CancelRequested;
        struct InkMtTask* PrevActive;
        struct InkMtTask* NextActive;
} InkMtTask;

struct InkMtExecutor
{
        InkWakeQueue* Queue; // Owns Queue->Lock and Queue->Cond for scheduler + timers.
        InkOsThread* Threads;
        InkOsThreadId* WorkerIds;
        size_t WorkerCount;
        size_t StartedWorkers;
        InkOsCond StartupCond;
        uint64_t NextGeneration;
        InkMtNode* ReadyHead;
        InkMtNode* ReadyTail;
        InkTimerHeap Timers;
        InkMtTask* ActiveHead;
        size_t ActiveTaskCount;
        uint8_t ShuttingDown;
        uint8_t WorkersStop;
        uint8_t Stopped;
        uint8_t ShutdownClaimed;
};

InkWakeQueue* inkMtExecutorQueue(InkMtExecutor* MtExec)
{
    return MtExec != NULL ? MtExec->Queue : NULL;
}

uint64_t inkMtExecutorNextGeneration(InkMtExecutor* MtExec)
{
    InkWakeQueue* Queue = MtExec->Queue;
    osLockAcquire(&Queue->Lock);
    const uint64_t Gen = ++MtExec->NextGeneration;
    osLockRelease(&Queue->Lock);
    return Gen;
}

void inkMtScheduleNodeLocked(InkMtExecutor* MtExec, InkMtNode* Node)
{
    if (MtExec == NULL || Node == NULL || Node->State == INK_MT_FINISHED)
    {
        return;
    }
    if (Node->State == INK_MT_IDLE)
    {
        Node->State = INK_MT_SCHEDULED;
        Node->NextReady = NULL;
        if (MtExec->ReadyTail == NULL)
        {
            MtExec->ReadyHead = Node;
            MtExec->ReadyTail = Node;
        }
        else
        {
            MtExec->ReadyTail->NextReady = Node;
            MtExec->ReadyTail = Node;
        }
        osCondSignalOne(&MtExec->Queue->Cond);
    }
    else if (Node->State == INK_MT_RUNNING)
    {
        Node->State = INK_MT_RUNNING_NOTIFIED;
    }
}

void inkMtWakeNotifyLocked(InkMtExecutor* MtExec, InkWakeRecord* W)
{
    if (MtExec == NULL || W == NULL || W->Closed || W->MtNode == NULL)
    {
        return;
    }
    InkMtNode* Node = W->MtNode;
    if (Node->State == INK_MT_FINISHED)
    {
        return;
    }
    W->PendingNotify = true;
    if (!W->QueuedInInbox)
    {
        W->QueuedInInbox = true;
        ++W->RefCount;
        W->NextInbox = NULL;
        if (Node->InboxTail == NULL)
        {
            Node->InboxHead = W;
            Node->InboxTail = W;
        }
        else
        {
            Node->InboxTail->NextInbox = W;
            Node->InboxTail = W;
        }
    }
    inkMtScheduleNodeLocked(MtExec, Node);
}

void inkMtTimerPushLocked(InkMtExecutor* MtExec, InkTimerNode* Node)
{
    inkTimerHeapPush(&MtExec->Timers, Node);
    if (Node->HeapIndex == 0U)
    {
        osCondSignalOne(&MtExec->Queue->Cond);
    }
}

void inkMtTimerRemoveLocked(InkMtExecutor* MtExec, InkTimerNode* Node)
{
    if (Node->Active && Node->HeapIndex < MtExec->Timers.Count && MtExec->Timers.Items[Node->HeapIndex] == Node)
    {
        inkTimerHeapRemoveAt(&MtExec->Timers, Node->HeapIndex);
    }
}

void inkMtDrainNodeInboxLocked(InkMtNode* Node, bool MarkDriversReady)
{
    InkWakeRecord* Inbox = Node->InboxHead;
    Node->InboxHead = NULL;
    Node->InboxTail = NULL;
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

static bool isMtWorkerThread(const InkMtExecutor* Exec)
{
    const InkOsThreadId Self = osCurrentThreadId();
    for (size_t I = 0U; I < Exec->WorkerCount; ++I)
    {
        if (osThreadEq(Exec->WorkerIds[I], Self))
        {
            return true;
        }
    }
    return false;
}

static void mtTaskFreeUnlocked(InkMtTask* T)
{
    InkWakeQueue* Queue = T->Queue;
    inkOwnedSlotDropAndFree(&T->ResultSlot, T->ResultSize, T->ResultAlign, T->ResultDrop, T->ResultInitialized);
    T->ResultInitialized = 0U;
    osCondDestroy(&T->DoneCond);
    free(T);
    if (Queue != NULL)
    {
        osLockAcquire(&Queue->Lock);
        --Queue->RefCount;
        inkWakeQueueUnlockAndCollect(Queue);
    }
}

static void mtTaskRelease(InkMtTask* T)
{
    if (T == NULL)
    {
        return;
    }
    InkWakeQueue* Queue = T->Queue;
    osLockAcquire(&Queue->Lock);
    if (T->RefCount == 0U)
    {
        osLockRelease(&Queue->Lock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    --T->RefCount;
    const bool FreeNow = (T->RefCount == 0U);
    osLockRelease(&Queue->Lock);
    if (FreeNow)
    {
        mtTaskFreeUnlocked(T);
    }
}

static void mtDriveTask(InkMtExecutor* Exec, InkMtTask* T)
{
    InkWakeQueue* Queue = Exec->Queue;
    osLockAcquire(&Queue->Lock);
    if (T->MtNode.State == INK_MT_FINISHED)
    {
        inkMtDrainNodeInboxLocked(&T->MtNode, false);
        osLockRelease(&Queue->Lock);
        return;
    }
    inkMtDrainNodeInboxLocked(&T->MtNode, true);
    const uint8_t Cancel = T->CancelRequested;
    osLockRelease(&Queue->Lock);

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
        osLockAcquire(&Queue->Lock);
        if (T->MtNode.State == INK_MT_RUNNING_NOTIFIED || (Cancel == 0U && T->CancelRequested != 0U))
        {
            T->MtNode.State = INK_MT_IDLE;
            inkMtScheduleNodeLocked(Exec, &T->MtNode);
        }
        else
        {
            T->MtNode.State = INK_MT_IDLE;
        }
        osLockRelease(&Queue->Lock);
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
    bool FreeNow = false;

    osLockAcquire(&Queue->Lock);
    inkMtDrainNodeInboxLocked(&T->MtNode, false);
    T->MtNode.State = INK_MT_FINISHED;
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
        osCondSignalAll(&Queue->Cond);
    }

    const size_t ResultSizeLocal = T->ResultSize;
    const size_t ResultAlignLocal = T->ResultAlign;
    void (*const ResultDropLocal)(void*) = T->ResultDrop;

    WaiterToNotify = T->WaiterWake;
    T->WaiterWake = NULL;
    osCondSignalAll(&T->DoneCond);

    --T->RefCount;
    FreeNow = (T->RefCount == 0U);
    osLockRelease(&Queue->Lock);

    inkOwnedSlotDropAndFree(&DropSlot, ResultSizeLocal, ResultAlignLocal, ResultDropLocal, DropInit);
    if (WaiterToNotify != NULL)
    {
        __ink_wait_token_notify(WaiterToNotify);
        __ink_wait_token_release(WaiterToNotify);
    }
    if (FreeNow)
    {
        mtTaskFreeUnlocked(T);
    }
}

typedef struct InkMtWorkerStart
{
        InkMtExecutor* Exec;
        size_t Index;
} InkMtWorkerStart;

static INK_OS_THREAD_RETURN mtWorkerMain(INK_OS_THREAD_ARG Arg)
{
    InkMtWorkerStart* Start = (InkMtWorkerStart*)Arg;
    InkMtExecutor* Exec = Start->Exec;
    const size_t Idx = Start->Index;
    free(Start);

    InkWakeQueue* Queue = Exec->Queue;
    osLockAcquire(&Queue->Lock);
    Exec->WorkerIds[Idx] = osCurrentThreadId();
    ++Exec->StartedWorkers;
    osCondSignalAll(&Exec->StartupCond);

    for (;;)
    {
        // 1. Fire any expired timers under lock.
        uint64_t NowNs = osMonotonicNowNs();
        while (Exec->Timers.Count > 0U && Exec->Timers.Items[0]->DeadlineNs <= NowNs)
        {
            InkTimerNode* Timer = Exec->Timers.Items[0];
            inkTimerHeapRemoveAt(&Exec->Timers, 0U);
            if (Timer->Wake != NULL)
            {
                inkWakeNotifyLocked(Timer->Wake);
            }
        }

        // 2. Pop next cooperative task or group member.
        if (Exec->ReadyHead != NULL)
        {
            InkMtNode* Node = Exec->ReadyHead;
            Exec->ReadyHead = Node->NextReady;
            if (Exec->ReadyHead == NULL)
            {
                Exec->ReadyTail = NULL;
            }
            Node->NextReady = NULL;
            Node->State = INK_MT_RUNNING;
            osLockRelease(&Queue->Lock);

            if (Node->Kind == INK_MT_NODE_TASK)
            {
                mtDriveTask(Exec, (InkMtTask*)Node->Owner);
            }
            else
            {
                inkDriveMtGroupMember(Exec, (InkGroupMember*)Node->Owner);
            }

            osLockAcquire(&Queue->Lock);
            continue;
        }

        // 3. Exit once shutdown has drained all tasks and stopped workers.
        if (Exec->WorkersStop)
        {
            osLockRelease(&Queue->Lock);
            break;
        }

        // 4. Block until a task becomes runnable or the earliest timer fires.
        if (Exec->Timers.Count == 0U)
        {
            osCondWait(&Queue->Cond, &Queue->Lock);
        }
        else
        {
            const uint64_t Earliest = Exec->Timers.Items[0]->DeadlineNs;
            NowNs = osMonotonicNowNs();
            if (Earliest > NowNs)
            {
                const uint64_t RemNs = Earliest - NowNs;
                const uint64_t WaitMs = RemNs > UINT64_MAX - (INK_NS_PER_MS - 1ULL) ? (UINT64_MAX / INK_NS_PER_MS) : (RemNs + (INK_NS_PER_MS - 1ULL)) / INK_NS_PER_MS;
                (void)osCondWaitMs(&Queue->Cond, &Queue->Lock, WaitMs == 0ULL ? 1ULL : WaitMs);
            }
        }
    }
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
    if (Workers > SIZE_MAX / sizeof(InkOsThread) || Workers > SIZE_MAX / sizeof(InkOsThreadId))
    {
        __ink_trap(INK_TRAP_CAPACITY_OVERFLOW);
    }
    InkMtExecutor* Exec = (InkMtExecutor*)inkRtAlloc(sizeof(InkMtExecutor));
    Exec->Queue = inkWakeQueueCreate(Exec);
    osCondInit(&Exec->StartupCond);
    Exec->WorkerCount = Workers;
    Exec->NextGeneration = 1ULL;
    Exec->Threads = (InkOsThread*)inkRtAlloc(sizeof(InkOsThread) * Workers);
    Exec->WorkerIds = (InkOsThreadId*)inkRtAlloc(sizeof(InkOsThreadId) * Workers);

    for (size_t I = 0U; I < Workers; ++I)
    {
        InkMtWorkerStart* Start = (InkMtWorkerStart*)inkRtAlloc(sizeof(InkMtWorkerStart));
        Start->Exec = Exec;
        Start->Index = I;
        if (osThreadCreate(&Exec->Threads[I], mtWorkerMain, Start) != 0)
        {
            free(Start);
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
            osCondWait(&Queue->Cond, &Queue->Lock);
        }
        osLockRelease(&Queue->Lock);
        return;
    }
    Exec->ShutdownClaimed = 1U;
    Exec->ShuttingDown = 1U;
    for (InkMtTask* T = Exec->ActiveHead; T != NULL; T = T->NextActive)
    {
        T->CancelRequested = 1U;
        inkMtScheduleNodeLocked(Exec, &T->MtNode);
    }
    osCondSignalAll(&Queue->Cond);
    while (Exec->ActiveTaskCount > 0U)
    {
        osCondWait(&Queue->Cond, &Queue->Lock);
    }
    Exec->WorkersStop = 1U;
    osCondSignalAll(&Queue->Cond);
    osLockRelease(&Queue->Lock);

    for (size_t I = 0U; I < Exec->WorkerCount; ++I)
    {
        (void)osThreadJoin(Exec->Threads[I]);
    }

    osLockAcquire(&Queue->Lock);
    Exec->Stopped = 1U;
    osCondSignalAll(&Queue->Cond);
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
    inkTimerHeapDeactivateAllLocked(&Exec->Timers, true);
    Queue->MtExec = NULL;
    --Queue->RefCount;
    inkWakeQueueUnlockAndCollect(Queue);

    osCondDestroy(&Exec->StartupCond);
    free(Exec->Timers.Items);
    free(Exec->Threads);
    free(Exec->WorkerIds);
    free(Exec);
}

static InkMtTask* mtSpawnInternal(InkMtExecutor* Exec, void* Frame, const InkTaskDispatch* Dispatch, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void* BlockOnOut)
{
    InkWakeQueue* Queue = Exec->Queue;
    osLockAcquire(&Queue->Lock);
    if (Exec->ShuttingDown)
    {
        osLockRelease(&Queue->Lock);
        __ink_task_destroy(Frame, Dispatch);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    ++Queue->RefCount;
    const uint64_t Gen = ++Exec->NextGeneration;
    osLockRelease(&Queue->Lock);

    InkMtTask* T = (InkMtTask*)inkRtAlloc(sizeof(InkMtTask));
    T->MtNode.Kind = INK_MT_NODE_TASK;
    T->MtNode.State = INK_MT_IDLE;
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
    T->RefCount = 2U;

    osLockAcquire(&Queue->Lock);
    if (Exec->ShuttingDown)
    {
        osLockRelease(&Queue->Lock);
        inkWakeCloseAndRelease(T->Driver.Wake);
        T->Driver.Wake = NULL;
        __ink_task_destroy(T->Frame, T->Dispatch);
        T->Frame = NULL;
        T->Dispatch = NULL;
        T->RefCount = 0U;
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
    inkMtScheduleNodeLocked(Exec, &T->MtNode);
    osLockRelease(&Queue->Lock);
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
    while (T->MtNode.State != INK_MT_FINISHED)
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
    InkWakeQueue* Queue = T->Queue;
    osLockAcquire(&Queue->Lock);
    if (T->MtNode.State != INK_MT_FINISHED)
    {
        T->CancelRequested = 1U;
        if (Queue->MtExec != NULL)
        {
            inkMtScheduleNodeLocked(Queue->MtExec, &T->MtNode);
        }
    }
    osLockRelease(&Queue->Lock);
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
    if (T->MtNode.State != INK_MT_FINISHED && Queue->MtExec != NULL && isMtWorkerThread(Queue->MtExec))
    {
        osLockRelease(&Queue->Lock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    while (T->MtNode.State != INK_MT_FINISHED)
    {
        osCondWait(&T->DoneCond, &Queue->Lock);
    }
    const uint8_t Succeeded = T->Succeeded;
    if (Succeeded && T->ResultSize > 0U && Out != NULL && T->ResultSlot != NULL && T->ResultInitialized)
    {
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
    if (T->MtNode.State == INK_MT_FINISHED && T->ResultInitialized)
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
    InkWakeRecord* NewWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    InkWakeRecord* OldWake = NULL;

    if (Ctx->cancel)
    {
        if (!F->Started)
        {
            inkWakeRelease(&NewWake);
            return INK_POLL_CANCELLED;
        }
        osLockAcquire(&Queue->Lock);
        if (T->MtNode.State != INK_MT_FINISHED)
        {
            T->CancelRequested = 1U;
            if (Queue->MtExec != NULL)
            {
                inkMtScheduleNodeLocked(Queue->MtExec, &T->MtNode);
            }
            OldWake = T->WaiterWake;
            T->WaiterWake = NewWake;
            NewWake = NULL;
            osLockRelease(&Queue->Lock);
            inkWakeRelease(&OldWake);
            return INK_POLL_PENDING;
        }
        OldWake = T->WaiterWake;
        T->WaiterWake = NULL;
        osLockRelease(&Queue->Lock);
        inkWakeRelease(&NewWake);
        inkWakeRelease(&OldWake);
        return INK_POLL_CANCELLED;
    }

    F->Started = 1U;
    osLockAcquire(&Queue->Lock);
    if (T->MtNode.State == INK_MT_FINISHED)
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
        inkWakeRelease(&NewWake);
        inkWakeRelease(&OldWake);
        return Succeeded ? INK_POLL_READY : INK_POLL_CANCELLED;
    }
    OldWake = T->WaiterWake;
    T->WaiterWake = NewWake;
    NewWake = NULL;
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
