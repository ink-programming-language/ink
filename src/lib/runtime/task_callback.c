#include "task_internal.h"

#include <string.h>

// ============================================================================
// CompletionSource / fromCallback shared record
// ============================================================================

enum InkCompletionStage
{
    INK_COMP_WAITING = 0,
    INK_COMP_PUBLISHING = 1,
    INK_COMP_PUBLISHED = 2,
    INK_COMP_CANCELLING = 3,
    INK_COMP_STOPPED = 4,
    INK_COMP_CLOSED = 5,
};

typedef struct InkCompletionState
{
        InkOsLock Lock;
        size_t RefCount;
        enum InkCompletionStage Stage;
        void* ResultSlot;
        size_t ResultSize;
        size_t ResultAlign;
        void (*ResultDrop)(void*);
        uint8_t ResultInitialized;
        InkWakeRecord* ObserverWake;
} InkCompletionState;

void* __ink_completion_source_retain(void* StateRaw)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    if (S == NULL)
    {
        return NULL;
    }
    osLockAcquire(&S->Lock);
    ++S->RefCount;
    osLockRelease(&S->Lock);
    return S;
}

void __ink_completion_source_release(void* StateRaw)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    if (S == NULL)
    {
        return;
    }
    osLockAcquire(&S->Lock);
    if (S->RefCount == 0U)
    {
        osLockRelease(&S->Lock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    const size_t Left = --S->RefCount;
    osLockRelease(&S->Lock);
    if (Left == 0U)
    {
        inkWakeRelease(&S->ObserverWake);
        inkOwnedSlotDropAndFree(&S->ResultSlot, S->ResultSize, S->ResultAlign, S->ResultDrop, S->ResultInitialized);
        osLockDestroy(&S->Lock);
        free(S);
    }
}

uint8_t __ink_completion_source_try_acquire_publish(void* StateRaw, void** OutSlot)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    if (S == NULL)
    {
        return 0U;
    }
    osLockAcquire(&S->Lock);
    if (S->Stage == INK_COMP_WAITING || S->Stage == INK_COMP_CANCELLING)
    {
        S->Stage = INK_COMP_PUBLISHING;
        if (OutSlot != NULL)
        {
            *OutSlot = S->ResultSlot;
        }
        osLockRelease(&S->Lock);
        return 1U;
    }
    osLockRelease(&S->Lock);
    return 0U;
}

void __ink_completion_source_finish_publish(void* StateRaw)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    if (S == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    osLockAcquire(&S->Lock);
    if (S->Stage != INK_COMP_PUBLISHING)
    {
        osLockRelease(&S->Lock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (S->ResultSize > 0U)
    {
        S->ResultInitialized = 1U;
    }
    S->Stage = INK_COMP_PUBLISHED;
    InkWakeRecord* W = S->ObserverWake;
    if (W != NULL)
    {
        W = (InkWakeRecord*)__ink_wait_token_retain(W);
    }
    osLockRelease(&S->Lock);
    if (W != NULL)
    {
        __ink_wait_token_notify(W);
        __ink_wait_token_release(W);
    }
}

void __ink_completion_source_confirm_stopped(void* StateRaw)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
    if (S == NULL)
    {
        return;
    }
    osLockAcquire(&S->Lock);
    InkWakeRecord* W = NULL;
    if (S->Stage == INK_COMP_CANCELLING)
    {
        S->Stage = INK_COMP_STOPPED;
        if (S->ObserverWake != NULL)
        {
            W = (InkWakeRecord*)__ink_wait_token_retain(S->ObserverWake);
        }
    }
    osLockRelease(&S->Lock);
    if (W != NULL)
    {
        __ink_wait_token_notify(W);
        __ink_wait_token_release(W);
    }
}

typedef struct InkCallbackFrame
{
        void* StartCtx;
        void (*StartTrampoline)(void*, void*, void**, void (**)(void*), void (**)(void*));
        void (*StartDrop)(void*);
        void* CancelCtx;
        void (*CancelFn)(void*);
        void (*CancelDrop)(void*);
        InkCompletionState* Shared;
        uint8_t Started;
        uint8_t CancelInvoked;
} InkCallbackFrame;

static void replaceObserverWakeLocked(InkCompletionState* S, void* NewWakeToken, InkWakeRecord** OutOldWake)
{
    *OutOldWake = S->ObserverWake;
    S->ObserverWake = (InkWakeRecord*)NewWakeToken;
}

static uint8_t callbackPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    InkCallbackFrame* F = (InkCallbackFrame*)FrameRaw;
    InkCompletionState* S = F->Shared;
    if (!F->Started)
    {
        if (Ctx->cancel)
        {
            return INK_POLL_CANCELLED;
        }
        F->Started = 1U;
        void* NewWake = __ink_wait_token_retain(Ctx->wake_token);
        InkWakeRecord* OldWake = NULL;
        osLockAcquire(&S->Lock);
        replaceObserverWakeLocked(S, NewWake, &OldWake);
        osLockRelease(&S->Lock);
        inkWakeRelease(&OldWake);

        void* SrcRef = __ink_completion_source_retain(S);
        InkDriverRecord* Saved = inkTaskGetCurrentDriver();
        inkTaskSetCurrentDriver(NULL);
        F->StartTrampoline(F->StartCtx, SrcRef, &F->CancelCtx, &F->CancelFn, &F->CancelDrop);
        inkTaskSetCurrentDriver(Saved);
    }

    if (Ctx->cancel)
    {
        bool NeedCancelCall = false;
        void (*CancelFnLocal)(void*) = NULL;
        void* CancelCtxLocal = NULL;
        void* NewWake = __ink_wait_token_retain(Ctx->wake_token);
        InkWakeRecord* OldWake = NULL;

        osLockAcquire(&S->Lock);
        if (S->Stage == INK_COMP_WAITING)
        {
            S->Stage = INK_COMP_CANCELLING;
            if (!F->CancelInvoked && F->CancelFn != NULL)
            {
                F->CancelInvoked = 1U;
                NeedCancelCall = true;
                CancelFnLocal = F->CancelFn;
                CancelCtxLocal = F->CancelCtx;
            }
        }
        replaceObserverWakeLocked(S, NewWake, &OldWake);
        osLockRelease(&S->Lock);
        inkWakeRelease(&OldWake);

        if (NeedCancelCall)
        {
            inkInvokeOutsideDriver(CancelFnLocal, CancelCtxLocal);
        }

        osLockAcquire(&S->Lock);
        const enum InkCompletionStage After = S->Stage;
        if (After == INK_COMP_PUBLISHED || After == INK_COMP_STOPPED)
        {
            S->Stage = INK_COMP_CLOSED;
            OldWake = S->ObserverWake;
            S->ObserverWake = NULL;
            const bool DropVal = (S->ResultInitialized != 0U);
            S->ResultInitialized = 0U;
            osLockRelease(&S->Lock);
            inkWakeRelease(&OldWake);
            if (DropVal && S->ResultDrop != NULL && S->ResultSlot != NULL)
            {
                inkInvokeOutsideDriver(S->ResultDrop, S->ResultSlot);
            }
            return INK_POLL_CANCELLED;
        }
        osLockRelease(&S->Lock);
        return INK_POLL_PENDING;
    }

    void* NewWake = __ink_wait_token_retain(Ctx->wake_token);
    InkWakeRecord* OldWake = NULL;
    osLockAcquire(&S->Lock);
    if (S->Stage == INK_COMP_PUBLISHED)
    {
        S->Stage = INK_COMP_CLOSED;
        OldWake = S->ObserverWake;
        S->ObserverWake = NULL;
        if (S->ResultSize > 0U && Out != NULL && S->ResultSlot != NULL)
        {
            memcpy(Out, S->ResultSlot, S->ResultSize);
            S->ResultInitialized = 0U;
        }
        osLockRelease(&S->Lock);
        inkWakeRelease(&OldWake);
        if (NewWake != NULL)
        {
            __ink_wait_token_release(NewWake);
        }
        return INK_POLL_READY;
    }
    replaceObserverWakeLocked(S, NewWake, &OldWake);
    osLockRelease(&S->Lock);
    inkWakeRelease(&OldWake);
    return INK_POLL_PENDING;
}

static void callbackDestroy(void* FrameRaw)
{
    InkCallbackFrame* F = (InkCallbackFrame*)FrameRaw;
    if (F->CancelDrop != NULL && F->CancelCtx != NULL)
    {
        inkInvokeOutsideDriver(F->CancelDrop, F->CancelCtx);
    }
    if (F->StartDrop != NULL && F->StartCtx != NULL)
    {
        inkInvokeOutsideDriver(F->StartDrop, F->StartCtx);
    }
    if (F->Shared != NULL)
    {
        __ink_completion_source_release(F->Shared);
    }
    free(F);
}

static const InkTaskDispatch CallbackDispatch = {callbackPoll, callbackDestroy};

void __ink_callback_task_create(void* StartCtx, void (*StartTrampoline)(void*, void*, void**, void (**)(void*), void (**)(void*)), void (*StartDrop)(void*), size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    if (StartTrampoline == NULL || OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkCompletionState* S = (InkCompletionState*)inkRtAlloc(sizeof(InkCompletionState));
    osLockInit(&S->Lock);
    S->RefCount = 1U;
    S->Stage = INK_COMP_WAITING;
    S->ResultSize = ResultSize;
    S->ResultAlign = inkNormalizeAlign(ResultAlign);
    S->ResultDrop = ResultDrop;
    if (ResultSize > 0U)
    {
        S->ResultSlot = __ink_heap_alloc(ResultSize, S->ResultAlign);
    }

    InkCallbackFrame* F = (InkCallbackFrame*)inkRtAlloc(sizeof(InkCallbackFrame));
    F->StartCtx = StartCtx;
    F->StartTrampoline = StartTrampoline;
    F->StartDrop = StartDrop;
    F->Shared = S;
    *OutFrame = F;
    *OutDispatch = &CallbackDispatch;
}
