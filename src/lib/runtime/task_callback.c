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
    const size_t Left = --S->RefCount;
    osLockRelease(&S->Lock);
    if (Left == 0U)
    {
        if (S->ObserverWake != NULL)
        {
            __ink_wait_token_release(S->ObserverWake);
            S->ObserverWake = NULL;
        }
        if (S->ResultSlot != NULL)
        {
            if (S->ResultInitialized && S->ResultDrop != NULL)
            {
                InkDriverRecord* Saved = inkTaskGetCurrentDriver();
                inkTaskSetCurrentDriver(NULL);
                S->ResultDrop(S->ResultSlot);
                inkTaskSetCurrentDriver(Saved);
            }
            if (S->ResultSize > 0U)
            {
                __ink_heap_free(S->ResultSlot, S->ResultSize, S->ResultAlign);
            }
        }
        osLockDestroy(&S->Lock);
        free(S);
    }
}

uint8_t __ink_completion_source_try_acquire_publish(void* StateRaw, void** OutSlot)
{
    InkCompletionState* S = (InkCompletionState*)StateRaw;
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
    osLockAcquire(&S->Lock);
    if (S->ResultSize > 0U)
    {
        S->ResultInitialized = 1U;
    }
    S->Stage = INK_COMP_PUBLISHED;
    InkWakeRecord* W = S->ObserverWake;
    if (W != NULL)
    {
        __ink_wait_token_retain(W);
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
    osLockAcquire(&S->Lock);
    InkWakeRecord* W = NULL;
    if (S->Stage == INK_COMP_CANCELLING)
    {
        S->Stage = INK_COMP_STOPPED;
        W = S->ObserverWake;
        if (W != NULL)
        {
            __ink_wait_token_retain(W);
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
        osLockAcquire(&S->Lock);
        S->ObserverWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
        osLockRelease(&S->Lock);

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
        if (S->ObserverWake != NULL)
        {
            __ink_wait_token_release(S->ObserverWake);
        }
        S->ObserverWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
        osLockRelease(&S->Lock);

        if (NeedCancelCall)
        {
            InkDriverRecord* Saved = inkTaskGetCurrentDriver();
            inkTaskSetCurrentDriver(NULL);
            CancelFnLocal(CancelCtxLocal);
            inkTaskSetCurrentDriver(Saved);
        }

        osLockAcquire(&S->Lock);
        const enum InkCompletionStage After = S->Stage;
        if (After == INK_COMP_PUBLISHED || After == INK_COMP_STOPPED)
        {
            S->Stage = INK_COMP_CLOSED;
            if (S->ObserverWake != NULL)
            {
                __ink_wait_token_release(S->ObserverWake);
                S->ObserverWake = NULL;
            }
            const bool DropVal = (S->ResultInitialized != 0U);
            S->ResultInitialized = 0U;
            osLockRelease(&S->Lock);
            if (DropVal && S->ResultDrop != NULL && S->ResultSlot != NULL)
            {
                InkDriverRecord* Saved = inkTaskGetCurrentDriver();
                inkTaskSetCurrentDriver(NULL);
                S->ResultDrop(S->ResultSlot);
                inkTaskSetCurrentDriver(Saved);
            }
            return INK_POLL_CANCELLED;
        }
        osLockRelease(&S->Lock);
        return INK_POLL_PENDING;
    }

    osLockAcquire(&S->Lock);
    if (S->Stage == INK_COMP_PUBLISHED)
    {
        S->Stage = INK_COMP_CLOSED;
        if (S->ObserverWake != NULL)
        {
            __ink_wait_token_release(S->ObserverWake);
            S->ObserverWake = NULL;
        }
        if (S->ResultSize > 0U && Out != NULL && S->ResultSlot != NULL)
        {
            memcpy(Out, S->ResultSlot, S->ResultSize);
            S->ResultInitialized = 0U;
        }
        osLockRelease(&S->Lock);
        return INK_POLL_READY;
    }
    if (S->ObserverWake != NULL)
    {
        __ink_wait_token_release(S->ObserverWake);
    }
    S->ObserverWake = (InkWakeRecord*)__ink_wait_token_retain(Ctx->wake_token);
    osLockRelease(&S->Lock);
    return INK_POLL_PENDING;
}

static void callbackDestroy(void* FrameRaw)
{
    InkCallbackFrame* F = (InkCallbackFrame*)FrameRaw;
    if (F->CancelDrop != NULL && F->CancelCtx != NULL)
    {
        InkDriverRecord* Saved = inkTaskGetCurrentDriver();
        inkTaskSetCurrentDriver(NULL);
        F->CancelDrop(F->CancelCtx);
        inkTaskSetCurrentDriver(Saved);
    }
    if (F->StartDrop != NULL && F->StartCtx != NULL)
    {
        InkDriverRecord* Saved = inkTaskGetCurrentDriver();
        inkTaskSetCurrentDriver(NULL);
        F->StartDrop(F->StartCtx);
        inkTaskSetCurrentDriver(Saved);
    }
    if (F->Shared != NULL)
    {
        __ink_completion_source_release(F->Shared);
    }
    free(F);
}

static const InkTaskDispatch CallbackDispatch = {callbackPoll, callbackDestroy};

void __ink_callback_task_create(void* StartCtx, void (*StartTrampoline)(void*, void*, void**, void (**)(void*), void (**)(void*)), void (*StartDrop)(void*), size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void** OutFrame, const void** OutDispatch)
{
    InkCompletionState* S = (InkCompletionState*)inkRtAlloc(sizeof(InkCompletionState));
    osLockInit(&S->Lock);
    S->RefCount = 1U;
    S->Stage = INK_COMP_WAITING;
    S->ResultSize = ResultSize;
    S->ResultAlign = ResultAlign == 0U ? 1U : ResultAlign;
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
