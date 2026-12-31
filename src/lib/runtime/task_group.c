#include "task_internal.h"

#include <string.h>

static void memberMaybeDropAbandonedResult(InkGroupMember* M)
{
    if (M != NULL && M->Finished && M->ReceiverAbandoned && M->ResultInitialized)
    {
        inkOwnedSlotDropAndFree(&M->ResultSlot, M->ResultSize, M->ResultAlign, M->ResultDrop, M->ResultInitialized);
        M->ResultInitialized = 0U;
    }
}

static void memberRelease(InkGroupMember* M)
{
    if (M == NULL)
    {
        return;
    }
    if (M->RefCount == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    --M->RefCount;
    if (M->RefCount == 0U)
    {
        inkOwnedSlotDropAndFree(&M->ResultSlot, M->ResultSize, M->ResultAlign, M->ResultDrop, M->ResultInitialized);
        M->ResultInitialized = 0U;
        free(M);
    }
}

void inkGroupCancelInternal(InkTaskGroup* Group)
{
    if (Group == NULL)
    {
        return;
    }
    Group->Closed = 1U;
    Group->CancelRequested = 1U;
    for (InkGroupMember* M = Group->Members; M != NULL; M = M->NextInGroup)
    {
        if (!M->Finished)
        {
            M->CancelRequested = 1U;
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
    const uint8_t Cancel = (M->CancelRequested != 0U || (M->Group != NULL && M->Group->CancelRequested != 0U)) ? 1U : 0U;
    uint8_t Status = INK_POLL_CANCELLED;
    if (Cancel != 0U && M->Driver.Wake == NULL)
    {
        // Unstarted cold member cancelled before first poll: consume directly without entering poll().
        M->Driver.Cancelling = 1U;
    }
    else
    {
        if (M->Driver.Wake == NULL)
        {
            M->Driver.Generation = ++Exec->NextGeneration;
            M->Driver.Wake = inkWakeCreate(Exec, &M->Driver);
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

    // Terminal state: close wake record, destroy task frame, publish result, wake waiter & group.
    if (M->Driver.Wake != NULL)
    {
        inkWakeCloseAndRelease(M->Driver.Wake);
        M->Driver.Wake = NULL;
    }
    __ink_task_destroy(M->Frame, M->Dispatch);
    M->Frame = NULL;
    M->Dispatch = NULL;
    M->Finished = 1U;
    if (Status == INK_POLL_READY)
    {
        M->Succeeded = 1U;
        if (M->ResultSize > 0U)
        {
            M->ResultInitialized = 1U;
        }
        memberMaybeDropAbandonedResult(M);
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

static void checkGroupOwner(const InkTaskGroup* G)
{
    InkDriverRecord* Current = inkTaskGetCurrentDriver();
    if (G == NULL || Current == NULL || Current != G->Owner || Current->Generation != G->OwnerGeneration || Current->Exited)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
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
    G->OwnerGeneration = Current->Generation;
    return G;
}

void* __ink_group_spawn(void* GroupRaw, void* Frame, const void* DispatchRaw, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*))
{
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    checkGroupOwner(G);
    InkDriverRecord* Current = inkTaskGetCurrentDriver();
    if (G->Closed || G->CancelRequested || Current->Cancelling || Frame == NULL || DispatchRaw == NULL)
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
    M->Group = G;
    M->Driver.Executor = G->Owner->Executor;
    M->Driver.Parent = G->Owner;
    M->Driver.GroupMember = M;
    M->Driver.Frame = Frame;
    M->Driver.Dispatch = (const InkTaskDispatch*)DispatchRaw;
    M->Frame = Frame;
    M->Dispatch = (const InkTaskDispatch*)DispatchRaw;
    M->ResultSize = ResultSize;
    M->ResultAlign = ResultAlign == 0U ? 1U : ResultAlign;
    M->ResultDrop = ResultDrop;
    if (ResultSize > 0U)
    {
        M->ResultSlot = __ink_heap_alloc(ResultSize, M->ResultAlign);
    }
    // RefCount = 2: one held by TaskGroup, one held by returned JoinHandle.
    M->RefCount = 2U;
    M->NextInGroup = G->Members;
    G->Members = M;
    ++G->ActiveCount;
    if (G->Owner->Executor != NULL)
    {
        inkEnqueueMemberNextRound(G->Owner->Executor, M);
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
        if (F->Started && G->FinishWake != NULL)
        {
            __ink_wait_token_release(G->FinishWake);
            G->FinishWake = NULL;
        }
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
    if (G->ActiveCount == 0U)
    {
        if (G->FinishWake != NULL)
        {
            __ink_wait_token_release(G->FinishWake);
            G->FinishWake = NULL;
        }
        inkGroupUnlinkFromOwner(G);
        return INK_POLL_READY;
    }
    if (G->FinishWake != NULL)
    {
        __ink_wait_token_release(G->FinishWake);
    }
    G->FinishWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    return INK_POLL_PENDING;
}

static void groupFinishDestroy(void* FrameRaw)
{
    InkGroupFinishFrame* F = (InkGroupFinishFrame*)FrameRaw;
    if (F->Group != NULL && F->Group->FinishWake != NULL && F->Started)
    {
        __ink_wait_token_release(F->Group->FinishWake);
        F->Group->FinishWake = NULL;
    }
    free(F);
}

static const InkTaskDispatch GroupFinishDispatch = {groupFinishPoll, groupFinishDestroy};

void __ink_group_finish_create(void* GroupRaw, void** OutFrame, const void** OutDispatch)
{
    InkTaskGroup* G = (InkTaskGroup*)GroupRaw;
    checkGroupOwner(G);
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
    if (G->Registered || G->ActiveCount > 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkGroupMember* M = G->Members;
    while (M != NULL)
    {
        InkGroupMember* Next = M->NextInGroup;
        M->Group = NULL;
        memberRelease(M);
        M = Next;
    }
    free(G);
}

void __ink_join_handle_request_cancel(void* HandleRaw)
{
    InkGroupMember* M = (InkGroupMember*)HandleRaw;
    if (M == NULL || M->Finished)
    {
        return;
    }
    M->CancelRequested = 1U;
    if (M->Driver.Executor != NULL)
    {
        inkEnqueueMemberNextRound(M->Driver.Executor, M);
    }
}

void __ink_join_handle_destroy(void* HandleRaw)
{
    InkGroupMember* M = (InkGroupMember*)HandleRaw;
    if (M != NULL)
    {
        M->ReceiverAbandoned = 1U;
        memberMaybeDropAbandonedResult(M);
        memberRelease(M);
    }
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
    if (Ctx->cancel)
    {
        if (!F->Started)
        {
            return INK_POLL_CANCELLED;
        }
        if (!M->Finished)
        {
            M->CancelRequested = 1U;
            if (M->Driver.Executor != NULL)
            {
                inkEnqueueMemberNextRound(M->Driver.Executor, M);
            }
            if (M->WaiterWake != NULL)
            {
                __ink_wait_token_release(M->WaiterWake);
            }
            M->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
            return INK_POLL_PENDING;
        }
        return INK_POLL_CANCELLED;
    }
    F->Started = 1U;
    if (M->Finished)
    {
        if (M->Succeeded)
        {
            if (M->ResultSize > 0U && Out != NULL && M->ResultSlot != NULL)
            {
                memcpy(Out, M->ResultSlot, M->ResultSize);
                M->ResultInitialized = 0U;
            }
            return INK_POLL_READY;
        }
        return INK_POLL_CANCELLED;
    }
    if (M->WaiterWake != NULL)
    {
        __ink_wait_token_release(M->WaiterWake);
    }
    M->WaiterWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    return INK_POLL_PENDING;
}

static void waitHandleDestroy(void* FrameRaw)
{
    InkWaitHandleFrame* F = (InkWaitHandleFrame*)FrameRaw;
    if (F->Member != NULL)
    {
        if (F->Member->WaiterWake != NULL)
        {
            __ink_wait_token_release(F->Member->WaiterWake);
            F->Member->WaiterWake = NULL;
        }
        F->Member->ReceiverAbandoned = 1U;
        memberMaybeDropAbandonedResult(F->Member);
        memberRelease(F->Member);
        F->Member = NULL;
    }
    free(F);
}

static const InkTaskDispatch WaitHandleDispatch = {waitHandlePoll, waitHandleDestroy};

void __ink_join_handle_wait_create(void* HandleRaw, void** OutFrame, const void** OutDispatch)
{
    InkWaitHandleFrame* F = (InkWaitHandleFrame*)inkRtAlloc(sizeof(InkWaitHandleFrame));
    F->Member = (InkGroupMember*)HandleRaw;
    *OutFrame = F;
    *OutDispatch = &WaitHandleDispatch;
}
