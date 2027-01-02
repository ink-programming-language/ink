#include "task_internal.h"

#include <string.h>

static void memberMaybeDropAbandonedResultLocked(InkGroupMember* M, void** OutDropSlot, uint8_t* OutDropInit)
{
    *OutDropSlot = NULL;
    *OutDropInit = 0U;
    if (M != NULL && M->Finished && M->ReceiverAbandoned && M->ResultInitialized)
    {
        *OutDropSlot = M->ResultSlot;
        *OutDropInit = M->ResultInitialized;
        M->ResultSlot = NULL;
        M->ResultInitialized = 0U;
    }
}

void inkGroupMemberRetain(InkGroupMember* M)
{
    if (M == NULL)
    {
        return;
    }
    (void)inkAtomicFetchAddSizeRelaxed(&M->RefCount, 1U);
}

void inkGroupMemberRelease(InkGroupMember* M)
{
    if (M == NULL)
    {
        return;
    }
    const size_t Prev = inkAtomicFetchSubSizeAcqRel(&M->RefCount, 1U);
    if (Prev == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (Prev == 1U)
    {
        InkWakeQueue* MtQueue = M->MtQueue;
        inkOwnedSlotDropAndFree(&M->ResultSlot, M->ResultSize, M->ResultAlign, M->ResultDrop, M->ResultInitialized);
        M->ResultInitialized = 0U;
        free(M);
        inkWakeQueueRelease(MtQueue);
    }
}

void inkGroupCancelInternal(InkTaskGroup* Group)
{
    if (Group == NULL)
    {
        return;
    }
    if (Group->MtExec != NULL)
    {
        InkWakeQueue* Queue = inkMtExecutorQueue(Group->MtExec);
        osLockAcquire(&Queue->Lock);
        Group->Closed = 1U;
        inkAtomicStoreU32Release(&Group->CancelRequested, 1U);
        for (InkGroupMember* M = Group->Members; M != NULL; M = M->NextInGroup)
        {
            if (!M->Finished)
            {
                inkAtomicStoreU32Release(&M->CancelRequested, 1U);
                inkMtScheduleNodeLocked(Group->MtExec, &M->MtNode);
            }
        }
        osLockRelease(&Queue->Lock);
        return;
    }
    Group->Closed = 1U;
    inkAtomicStoreU32Release(&Group->CancelRequested, 1U);
    for (InkGroupMember* M = Group->Members; M != NULL; M = M->NextInGroup)
    {
        if (!M->Finished)
        {
            inkAtomicStoreU32Release(&M->CancelRequested, 1U);
            if (Group->Owner != NULL && Group->Owner->Executor != NULL)
            {
                inkEnqueueMemberNextRound(Group->Owner->Executor, M);
            }
            inkPropagateDriverCancel(&M->Driver);
        }
    }
}

void inkGroupUnlinkFromOwner(InkTaskGroup* Group)
{
    if (Group == NULL || !Group->Registered || Group->Owner == NULL)
    {
        return;
    }
    InkTaskGroup** Cursor = &Group->Owner->RegisteredGroups;
    while (*Cursor != NULL)
    {
        if (*Cursor == Group)
        {
            *Cursor = Group->NextOnOwner;
            break;
        }
        Cursor = &(*Cursor)->NextOnOwner;
    }
    Group->NextOnOwner = NULL;
    Group->Registered = 0U;
}

void inkDriveGroupMember(InkLocalExecutor* Exec, InkGroupMember* M)
{
    if (M->Finished)
    {
        return;
    }
    const uint8_t Cancel = (inkAtomicLoadU32Acquire(&M->CancelRequested) != 0U || (M->Group != NULL && inkAtomicLoadU32Acquire(&M->Group->CancelRequested) != 0U)) ? 1U : 0U;
    uint8_t Status = INK_POLL_CANCELLED;
    if (Cancel != 0U && M->Driver.Wake == NULL)
    {
        M->Driver.Cancelling = 1U;
    }
    else
    {
        if (M->Driver.Wake == NULL)
        {
            M->Driver.Generation = ++Exec->NextGeneration;
            M->Driver.Wake = inkWakeCreate(Exec, NULL, &M->Driver);
        }
        M->Driver.Cancelling = Cancel;

        InkDriverRecord* Saved = inkTaskGetCurrentDriver();
        inkTaskSetCurrentDriver(&M->Driver);
        const InkPollContext Ctx = {M->Driver.Wake, &M->Driver, Cancel};
        Status = M->Dispatch->poll(M->Frame, &Ctx, M->ResultSlot);
        inkTaskSetCurrentDriver(Saved);

        if (Status == INK_POLL_PENDING)
        {
            return;
        }
    }

    // Mark finished BEFORE destroying frame so re-entrant destructors cannot re-enqueue M.
    M->Finished = 1U;
    if (M->Driver.Wake != NULL)
    {
        inkWakeCloseAndRelease(M->Driver.Wake);
        M->Driver.Wake = NULL;
    }
    void* FrameToDestroy = M->Frame;
    const InkTaskDispatch* DispatchToDestroy = M->Dispatch;
    M->Frame = NULL;
    M->Dispatch = NULL;
    __ink_task_destroy(FrameToDestroy, DispatchToDestroy);

    if (Status == INK_POLL_READY)
    {
        M->Succeeded = 1U;
        if (M->ResultSize > 0U)
        {
            M->ResultInitialized = 1U;
        }
        void* DropSlot = NULL;
        uint8_t DropInit = 0U;
        memberMaybeDropAbandonedResultLocked(M, &DropSlot, &DropInit);
        inkOwnedSlotDropAndFree(&DropSlot, M->ResultSize, M->ResultAlign, M->ResultDrop, DropInit);
    }
    else
    {
        M->Succeeded = 0U;
    }
    inkWakeNotifyAndRelease(&M->WaiterWake);
    if (M->Group != NULL)
    {
        InkTaskGroup* G = M->Group;
        if (G->ActiveCount > 0U)
        {
            --G->ActiveCount;
        }
        if (G->ActiveCount == 0U)
        {
            inkWakeNotifyAndRelease(&G->FinishWake);
            if (G->Owner != NULL && G->Owner->Wake != NULL)
            {
                __ink_wait_token_notify(G->Owner->Wake);
            }
            inkScheduleRootNextRound(Exec);
        }
    }
}

void inkDriveMtGroupMember(InkMtExecutor* MtExec, InkGroupMember* M)
{
    InkWakeQueue* Queue = inkMtExecutorQueue(MtExec);

    if (inkAtomicLoadU32Acquire(&M->MtNode.State) == INK_MT_FINISHED)
    {
        inkMtDrainNodeInbox(&M->MtNode, false);
        return;
    }
    (void)inkAtomicExchangeU32AcqRel(&M->MtNode.State, INK_MT_RUNNING);
    inkMtDrainNodeInbox(&M->MtNode, true);
    const uint8_t Cancel = (inkAtomicLoadU32Acquire(&M->CancelRequested) != 0U || (M->Group != NULL && inkAtomicLoadU32Acquire(&M->Group->CancelRequested) != 0U)) ? 1U : 0U;

    uint8_t Status = INK_POLL_CANCELLED;
    if (Cancel != 0U && M->Driver.Wake == NULL)
    {
        M->Driver.Cancelling = 1U;
    }
    else
    {
        if (M->Driver.Wake == NULL)
        {
            M->Driver.Generation = inkMtExecutorNextGeneration(MtExec);
            M->Driver.Wake = inkWakeCreate(NULL, MtExec, &M->Driver);
        }
        if (Cancel != 0U && !M->Driver.Cancelling)
        {
            // Propagate cancellation to child drivers/subgroups exclusively on the worker owning M.
            inkPropagateDriverCancel(&M->Driver);
        }
        M->Driver.Cancelling = Cancel;

        InkDriverRecord* Saved = inkTaskGetCurrentDriver();
        inkTaskSetCurrentDriver(&M->Driver);
        const InkPollContext Ctx = {M->Driver.Wake, &M->Driver, Cancel};
        Status = M->Dispatch->poll(M->Frame, &Ctx, M->ResultSlot);
        inkTaskSetCurrentDriver(Saved);

        if (Status == INK_POLL_PENDING)
        {
            if (Cancel == 0U && (inkAtomicLoadU32Acquire(&M->CancelRequested) != 0U || (M->Group != NULL && inkAtomicLoadU32Acquire(&M->Group->CancelRequested) != 0U)))
            {
                inkAtomicStoreU32Release(&M->MtNode.State, INK_MT_SCHEDULED);
                inkMtEnqueueScheduledNode(MtExec, &M->MtNode);
                return;
            }
            // Retain a temporary reference BEFORE releasing RUNNING -> IDLE so another worker
            // finishing and freeing M cannot cause UAF during the post-IDLE cancellation check.
            // Never dereference M->Group after releasing RUNNING -> IDLE (inkGroupCancelInternal
            // already propagates CancelRequested onto every member M directly).
            inkGroupMemberRetain(M);
            uint32_t Expected = INK_MT_RUNNING;
            if (!inkAtomicCasU32AcqRel(&M->MtNode.State, &Expected, INK_MT_IDLE))
            {
                // Re-notified while running (INK_MT_RUNNING_NOTIFIED): transition directly back
                // to SCHEDULED without passing through IDLE (prevents double-poll and UAF).
                inkAtomicStoreU32Release(&M->MtNode.State, INK_MT_SCHEDULED);
                inkMtEnqueueScheduledNode(MtExec, &M->MtNode);
                inkGroupMemberRelease(M);
                return;
            }
            if (Cancel == 0U && inkAtomicLoadU32Acquire(&M->CancelRequested) != 0U)
            {
                inkMtScheduleNode(MtExec, &M->MtNode);
            }
            inkGroupMemberRelease(M);
            return;
        }
    }

    if (M->Driver.Wake != NULL)
    {
        inkWakeCloseAndRelease(M->Driver.Wake);
        M->Driver.Wake = NULL;
    }
    void* FrameToDestroy = M->Frame;
    const InkTaskDispatch* DispatchToDestroy = M->Dispatch;
    M->Frame = NULL;
    M->Dispatch = NULL;
    __ink_task_destroy(FrameToDestroy, DispatchToDestroy);

    void* DropSlot = NULL;
    uint8_t DropInit = 0U;
    InkWakeRecord* WaiterToNotify = NULL;
    InkWakeRecord* GroupFinishWake = NULL;
    InkWakeRecord* OwnerWakeToNotify = NULL;

    osLockAcquire(&Queue->Lock);
    inkAtomicStoreU32Release(&M->MtNode.State, INK_MT_FINISHED);
    inkMtDrainNodeInbox(&M->MtNode, false);
    M->Finished = 1U;
    if (Status == INK_POLL_READY)
    {
        M->Succeeded = 1U;
        if (M->ResultSize > 0U)
        {
            M->ResultInitialized = 1U;
        }
        memberMaybeDropAbandonedResultLocked(M, &DropSlot, &DropInit);
    }
    else
    {
        M->Succeeded = 0U;
    }
    WaiterToNotify = M->WaiterWake;
    M->WaiterWake = NULL;
    if (M->Group != NULL)
    {
        InkTaskGroup* G = M->Group;
        if (G->ActiveCount > 0U)
        {
            --G->ActiveCount;
        }
        if (G->ActiveCount == 0U)
        {
            GroupFinishWake = G->FinishWake;
            G->FinishWake = NULL;
            if (G->Owner != NULL && G->Owner->Wake != NULL)
            {
                OwnerWakeToNotify = (InkWakeRecord*)__ink_wait_token_retain(G->Owner->Wake);
            }
        }
    }
    osLockRelease(&Queue->Lock);

    inkOwnedSlotDropAndFree(&DropSlot, M->ResultSize, M->ResultAlign, M->ResultDrop, DropInit);
    if (WaiterToNotify != NULL)
    {
        __ink_wait_token_notify(WaiterToNotify);
        __ink_wait_token_release(WaiterToNotify);
    }
    if (GroupFinishWake != NULL)
    {
        __ink_wait_token_notify(GroupFinishWake);
        __ink_wait_token_release(GroupFinishWake);
    }
    if (OwnerWakeToNotify != NULL)
    {
        __ink_wait_token_notify(OwnerWakeToNotify);
        __ink_wait_token_release(OwnerWakeToNotify);
    }
    // Release the MtExecutor active reference acquired on spawn.
    inkGroupMemberRelease(M);
}

static void checkGroupOwner(const InkTaskGroup* G)
{
    InkDriverRecord* Current = inkTaskGetCurrentDriver();
    if (G == NULL || Current == NULL || G->Owner == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    // Allow either the direct owning coroutine or a strict synchronous await-chain descendant
    // (such as `withTaskGroup`'s body or an awaited helper taking `&TaskGroup`), while never
    // crossing a spawned `GroupMember` boundary.
    const InkDriverRecord* Cur = Current;
    while (Cur != NULL)
    {
        if (Cur == G->Owner)
        {
            if (Cur->Generation == G->OwnerGeneration && !Cur->Exited)
            {
                return;
            }
            break;
        }
        if (Cur->GroupMember != NULL)
        {
            break;
        }
        Cur = Cur->Parent;
    }
    __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
}

void* __ink_group_create(void)
{
    InkDriverRecord* Current = inkTaskGetCurrentDriver();
    if (Current == NULL || Current->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkTaskGroup* G = (InkTaskGroup*)inkRtAlloc(sizeof(InkTaskGroup));
    G->Owner = Current;
    G->MtExec = Current->MtExecutor;
    G->OwnerGeneration = Current->Generation;
    inkAtomicInitU32(&G->CancelRequested, 0U);
    return G;
}

void* __ink_group_spawn(void* GroupRaw, void* Frame, const InkTaskDispatch* Dispatch, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*))
{
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    checkGroupOwner(G);
    InkDriverRecord* Current = inkTaskGetCurrentDriver();
    if (G->Closed || inkAtomicLoadU32Acquire(&G->CancelRequested) != 0U || Current->Cancelling || G->Owner->Cancelling || Frame == NULL || Dispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!G->Registered)
    {
        G->Registered = 1U;
        G->NextOnOwner = G->Owner->RegisteredGroups;
        G->Owner->RegisteredGroups = G;
    }
    InkGroupMember* M = (InkGroupMember*)inkRtAlloc(sizeof(InkGroupMember));
    M->MtNode.Kind = INK_MT_NODE_GROUP_MEMBER;
    inkAtomicInitU32(&M->MtNode.State, INK_MT_IDLE);
    inkAtomicInitPtr(&M->MtNode.InboxHead, NULL);
    M->MtNode.Owner = M;
    M->Group = G;
    M->Driver.Executor = G->Owner->Executor;
    M->Driver.MtExecutor = G->MtExec;
    M->Driver.MtNode = G->MtExec != NULL ? &M->MtNode : NULL;
    M->Driver.Parent = G->MtExec != NULL ? NULL : G->Owner;
    M->Driver.GroupMember = M;
    M->Driver.Frame = Frame;
    M->Driver.Dispatch = Dispatch;
    M->Frame = Frame;
    M->Dispatch = Dispatch;
    M->ResultSize = ResultSize;
    M->ResultAlign = inkNormalizeAlign(ResultAlign);
    M->ResultDrop = ResultDrop;
    if (ResultSize > 0U)
    {
        M->ResultSlot = __ink_heap_alloc(ResultSize, M->ResultAlign);
    }
    // RefCount = 2: one held by TaskGroup, one held by returned JoinHandle.
    // On MtExecutor, add +1 reference held by the worker pool until finished.
    inkAtomicInitSize(&M->RefCount, G->MtExec != NULL ? 3U : 2U);
    inkAtomicInitU32(&M->CancelRequested, 0U);
    M->NextInGroup = G->Members;
    G->Members = M;

    if (G->MtExec != NULL)
    {
        InkWakeQueue* Queue = inkMtExecutorQueue(G->MtExec);
        M->MtQueue = Queue;
        inkWakeQueueRetain(Queue);
        osLockAcquire(&Queue->Lock);
        ++G->ActiveCount;
        osLockRelease(&Queue->Lock);
        inkMtScheduleNode(G->MtExec, &M->MtNode);
    }
    else
    {
        ++G->ActiveCount;
        if (G->Owner->Executor != NULL)
        {
            inkEnqueueMemberNextRound(G->Owner->Executor, M);
        }
    }
    return M;
}

void __ink_group_request_cancel(void* GroupRaw)
{
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    checkGroupOwner(G);
    inkGroupCancelInternal(G);
}

typedef struct InkGroupFinishFrame
{
        InkTaskGroup* Group;
        uint8_t Started;
} InkGroupFinishFrame;

static uint8_t groupFinishPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    (void)Out;
    InkGroupFinishFrame* F = (InkGroupFinishFrame*)FrameRaw;
    InkTaskGroup* G = F->Group;
    if (Ctx->cancel)
    {
        if (F->Started && G != NULL)
        {
            InkWakeRecord* OldWake = NULL;
            if (G->MtExec != NULL)
            {
                InkWakeQueue* Queue = inkMtExecutorQueue(G->MtExec);
                osLockAcquire(&Queue->Lock);
                OldWake = G->FinishWake;
                G->FinishWake = NULL;
                osLockRelease(&Queue->Lock);
            }
            else
            {
                OldWake = G->FinishWake;
                G->FinishWake = NULL;
            }
            inkWakeRelease(&OldWake);
        }
        F->Group = NULL;
        return INK_POLL_CANCELLED;
    }
    const InkDriverRecord* PollDriver = (const InkDriverRecord*)Ctx->owner;
    if (G == NULL || G->Owner == NULL || PollDriver == NULL || PollDriver->Parent != G->Owner || G->Owner->Generation != G->OwnerGeneration || G->Owner->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!F->Started)
    {
        if (G->FinishStarted || G->Owner->Cancelling)
        {
            __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
        }
        F->Started = 1U;
        G->FinishStarted = 1U;
        G->Closed = 1U;
    }

    if (G->MtExec != NULL)
    {
        InkWakeQueue* Queue = inkMtExecutorQueue(G->MtExec);
        InkWakeRecord* PrevWake = NULL;
        osLockAcquire(&Queue->Lock);
        if (G->ActiveCount == 0U)
        {
            PrevWake = G->FinishWake;
            G->FinishWake = NULL;
            osLockRelease(&Queue->Lock);
            inkWakeRelease(&PrevWake);
            inkGroupUnlinkFromOwner(G);
            F->Group = NULL;
            return INK_POLL_READY;
        }
        if (G->FinishWake != (InkWakeRecord*)Ctx->wake_token)
        {
            PrevWake = G->FinishWake;
            G->FinishWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
        }
        osLockRelease(&Queue->Lock);
        inkWakeRelease(&PrevWake);
        return INK_POLL_PENDING;
    }

    if (G->ActiveCount == 0U)
    {
        inkWakeRelease(&G->FinishWake);
        inkGroupUnlinkFromOwner(G);
        F->Group = NULL;
        return INK_POLL_READY;
    }
    inkWakeReplace(&G->FinishWake, Ctx->wake_token);
    return INK_POLL_PENDING;
}

static void groupFinishDestroy(void* FrameRaw)
{
    InkGroupFinishFrame* F = (InkGroupFinishFrame*)FrameRaw;
    if (F->Started && F->Group != NULL)
    {
        InkWakeRecord* OldWake = NULL;
        if (F->Group->MtExec != NULL)
        {
            InkWakeQueue* Queue = inkMtExecutorQueue(F->Group->MtExec);
            osLockAcquire(&Queue->Lock);
            OldWake = F->Group->FinishWake;
            F->Group->FinishWake = NULL;
            osLockRelease(&Queue->Lock);
        }
        else
        {
            OldWake = F->Group->FinishWake;
            F->Group->FinishWake = NULL;
        }
        inkWakeRelease(&OldWake);
    }
    free(F);
}

static const InkTaskDispatch GroupFinishDispatch = {groupFinishPoll, groupFinishDestroy};

void __ink_group_finish_create(void* GroupRaw, void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    checkGroupOwner(G);
    if (OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkGroupFinishFrame* F = (InkGroupFinishFrame*)inkRtAlloc(sizeof(InkGroupFinishFrame));
    F->Group = G;
    *OutFrame = F;
    *OutDispatch = &GroupFinishDispatch;
}

void __ink_group_destroy(void* GroupRaw)
{
    if (GroupRaw == NULL)
    {
        return;
    }
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    size_t Active = 0U;
    if (G->MtExec != NULL)
    {
        InkWakeQueue* Queue = inkMtExecutorQueue(G->MtExec);
        osLockAcquire(&Queue->Lock);
        Active = G->ActiveCount;
        osLockRelease(&Queue->Lock);
    }
    else
    {
        Active = G->ActiveCount;
    }
    if (G->Registered || Active > 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkGroupMember* M = G->Members;
    while (M != NULL)
    {
        InkGroupMember* Next = M->NextInGroup;
        M->Group = NULL;
        inkGroupMemberRelease(M);
        M = Next;
    }
    free(G);
}

static void memberRequestCancel(InkGroupMember* M)
{
    if (M == NULL)
    {
        return;
    }
    if (M->MtQueue != NULL)
    {
        inkAtomicStoreU32Release(&M->CancelRequested, 1U);
        InkWakeQueue* Queue = M->MtQueue;
        osLockAcquire(&Queue->Lock);
        if (!M->Finished && Queue->MtExec != NULL)
        {
            inkMtScheduleNodeLocked(Queue->MtExec, &M->MtNode);
        }
        osLockRelease(&Queue->Lock);
        return;
    }
    if (M->Finished)
    {
        return;
    }
    if (M->Driver.Executor != NULL && !osThreadEq(M->Driver.Executor->OwnerThread, osCurrentThreadId()))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    inkAtomicStoreU32Release(&M->CancelRequested, 1U);
    if (M->Driver.Executor != NULL)
    {
        inkEnqueueMemberNextRound(M->Driver.Executor, M);
    }
    inkPropagateDriverCancel(&M->Driver);
}

void __ink_join_handle_request_cancel(void* HandleRaw)
{
    memberRequestCancel((InkGroupMember*)HandleRaw);
}

void __ink_join_handle_destroy(void* HandleRaw)
{
    InkGroupMember* M = (InkGroupMember*)HandleRaw;
    if (M == NULL)
    {
        return;
    }
    void* DropSlot = NULL;
    uint8_t DropInit = 0U;
    if (M->MtQueue != NULL)
    {
        InkWakeQueue* Queue = M->MtQueue;
        osLockAcquire(&Queue->Lock);
        M->ReceiverAbandoned = 1U;
        memberMaybeDropAbandonedResultLocked(M, &DropSlot, &DropInit);
        osLockRelease(&Queue->Lock);
    }
    else
    {
        M->ReceiverAbandoned = 1U;
        memberMaybeDropAbandonedResultLocked(M, &DropSlot, &DropInit);
    }
    inkOwnedSlotDropAndFree(&DropSlot, M->ResultSize, M->ResultAlign, M->ResultDrop, DropInit);
    inkGroupMemberRelease(M);
}

typedef struct InkWaitHandleFrame
{
        InkGroupMember* Member;
        uint8_t Started;
} InkWaitHandleFrame;

static uint8_t waitHandlePoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    InkWaitHandleFrame* F = (InkWaitHandleFrame*)FrameRaw;
    InkGroupMember* M = F->Member;
    if (M == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (M->MtQueue != NULL)
    {
        InkWakeQueue* Queue = M->MtQueue;
        InkWakeRecord* PrevWake = NULL;
        if (Ctx->cancel)
        {
            if (!F->Started)
            {
                return INK_POLL_CANCELLED;
            }
            inkAtomicStoreU32Release(&M->CancelRequested, 1U);
            osLockAcquire(&Queue->Lock);
            if (!M->Finished && Queue->MtExec != NULL)
            {
                inkMtScheduleNodeLocked(Queue->MtExec, &M->MtNode);
                if (M->WaiterWake != (InkWakeRecord*)Ctx->wake_token)
                {
                    PrevWake = M->WaiterWake;
                    M->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
                }
                osLockRelease(&Queue->Lock);
                inkWakeRelease(&PrevWake);
                return INK_POLL_PENDING;
            }
            osLockRelease(&Queue->Lock);
            return INK_POLL_CANCELLED;
        }
        F->Started = 1U;
        osLockAcquire(&Queue->Lock);
        if (M->Finished)
        {
            const uint8_t Succeeded = M->Succeeded;
            if (Succeeded && M->ResultSize > 0U && Out != NULL && M->ResultSlot != NULL && M->ResultInitialized)
            {
                memcpy(Out, M->ResultSlot, M->ResultSize);
                M->ResultInitialized = 0U;
            }
            osLockRelease(&Queue->Lock);
            return Succeeded ? INK_POLL_READY : INK_POLL_CANCELLED;
        }
        if (M->WaiterWake != (InkWakeRecord*)Ctx->wake_token)
        {
            PrevWake = M->WaiterWake;
            M->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
        }
        osLockRelease(&Queue->Lock);
        inkWakeRelease(&PrevWake);
        return INK_POLL_PENDING;
    }

    if (Ctx->cancel)
    {
        if (!F->Started)
        {
            return INK_POLL_CANCELLED;
        }
        if (!M->Finished)
        {
            memberRequestCancel(M);
            inkWakeReplace(&M->WaiterWake, Ctx->wake_token);
            return INK_POLL_PENDING;
        }
        return INK_POLL_CANCELLED;
    }
    F->Started = 1U;
    if (M->Finished)
    {
        if (M->Succeeded)
        {
            if (M->ResultSize > 0U && Out != NULL && M->ResultSlot != NULL && M->ResultInitialized)
            {
                memcpy(Out, M->ResultSlot, M->ResultSize);
                M->ResultInitialized = 0U;
            }
            return INK_POLL_READY;
        }
        return INK_POLL_CANCELLED;
    }
    inkWakeReplace(&M->WaiterWake, Ctx->wake_token);
    return INK_POLL_PENDING;
}

static void waitHandleDestroy(void* FrameRaw)
{
    InkWaitHandleFrame* F = (InkWaitHandleFrame*)FrameRaw;
    if (F->Member != NULL)
    {
        InkGroupMember* M = F->Member;
        F->Member = NULL;
        InkWakeRecord* OldWake = NULL;
        void* DropSlot = NULL;
        uint8_t DropInit = 0U;
        if (M->MtQueue != NULL)
        {
            InkWakeQueue* Queue = M->MtQueue;
            osLockAcquire(&Queue->Lock);
            OldWake = M->WaiterWake;
            M->WaiterWake = NULL;
            M->ReceiverAbandoned = 1U;
            memberMaybeDropAbandonedResultLocked(M, &DropSlot, &DropInit);
            osLockRelease(&Queue->Lock);
        }
        else
        {
            OldWake = M->WaiterWake;
            M->WaiterWake = NULL;
            M->ReceiverAbandoned = 1U;
            memberMaybeDropAbandonedResultLocked(M, &DropSlot, &DropInit);
        }
        inkWakeRelease(&OldWake);
        inkOwnedSlotDropAndFree(&DropSlot, M->ResultSize, M->ResultAlign, M->ResultDrop, DropInit);
        inkGroupMemberRelease(M);
    }
    free(F);
}

static const InkTaskDispatch WaitHandleDispatch = {waitHandlePoll, waitHandleDestroy};

void __ink_join_handle_wait_create(void* HandleRaw, void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    if (HandleRaw == NULL || OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkWaitHandleFrame* F = (InkWaitHandleFrame*)inkRtAlloc(sizeof(InkWaitHandleFrame));
    F->Member = (InkGroupMember*)HandleRaw;
    *OutFrame = F;
    *OutDispatch = &WaitHandleDispatch;
}
