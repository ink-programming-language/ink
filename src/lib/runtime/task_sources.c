#include "task_internal.h"

#include <string.h>

// ============================================================================
// Built-in wait sources: yieldNow, sleep (ms / ns / deadline), timeout (ms / ns)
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

void __ink_yield_now_create(void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    if (OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    *OutFrame = inkRtAlloc(sizeof(InkYieldFrame));
    *OutDispatch = &YieldDispatch;
}

// ============================================================================
// Sleep (relative nanoseconds or absolute monotonic deadline)
// ============================================================================

typedef struct InkSleepFrame
{
        uint64_t DelayNs;
        uint64_t DeadlineNs;
        void* TimerHandle;
        uint8_t HasAbsoluteDeadline;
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
    if (!F->HasAbsoluteDeadline && F->DelayNs == 0ULL)
    {
        return INK_POLL_READY;
    }
    const uint64_t Now = osMonotonicNowNs();
    if (!F->Started)
    {
        F->Started = 1U;
        if (!F->HasAbsoluteDeadline)
        {
            F->DeadlineNs = F->DelayNs > UINT64_MAX - Now ? UINT64_MAX : (Now + F->DelayNs);
        }
        if (Now >= F->DeadlineNs)
        {
            return INK_POLL_READY;
        }
        F->TimerHandle = __ink_timer_register_ns(Ctx->wake_token, F->DeadlineNs);
        return INK_POLL_PENDING;
    }
    if (Now >= F->DeadlineNs)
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

void __ink_sleep_ns_create(uint64_t Nanoseconds, void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    if (OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkSleepFrame* F = (InkSleepFrame*)inkRtAlloc(sizeof(InkSleepFrame));
    F->DelayNs = Nanoseconds;
    *OutFrame = F;
    *OutDispatch = &SleepDispatch;
}

void __ink_sleep_create(uint64_t Milliseconds, void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    const uint64_t Ns = Milliseconds > UINT64_MAX / INK_NS_PER_MS ? UINT64_MAX : (Milliseconds * INK_NS_PER_MS);
    __ink_sleep_ns_create(Ns, OutFrame, OutDispatch);
}

void __ink_sleep_until_ns_create(uint64_t DeadlineNs, void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    if (OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkSleepFrame* F = (InkSleepFrame*)inkRtAlloc(sizeof(InkSleepFrame));
    F->DeadlineNs = DeadlineNs;
    F->HasAbsoluteDeadline = 1U;
    *OutFrame = F;
    *OutDispatch = &SleepDispatch;
}

// ============================================================================
// Timeout adapter (dual-branch child task + nanosecond monotonic timer)
// ============================================================================

typedef struct InkTimeoutFrame
{
        void* ChildFrame;
        const InkTaskDispatch* ChildDispatch;
        uint64_t DelayNs;
        uint64_t DeadlineNs;
        void* TimerHandle;
        size_t ResultSize;
        size_t ResultAlign;
        void (*ResultDrop)(void*);
        void* CapturedResult;
        uint8_t ChildStarted;
        uint8_t ChildDone;
        uint8_t ChildSucceeded;
        uint8_t TimedOutWon;
} InkTimeoutFrame;

static void timeoutCleanupChildAndResult(InkTimeoutFrame* F)
{
    if (F->TimerHandle != NULL)
    {
        __ink_timer_unregister(F->TimerHandle);
        F->TimerHandle = NULL;
    }
    if (F->ChildFrame != NULL && F->ChildDispatch != NULL)
    {
        __ink_task_destroy(F->ChildFrame, F->ChildDispatch);
        F->ChildFrame = NULL;
        F->ChildDispatch = NULL;
    }
    inkOwnedSlotDropAndFree(&F->CapturedResult, F->ResultSize, F->ResultAlign, F->ResultDrop, F->ChildSucceeded);
    F->ChildSucceeded = 0U;
}

static uint8_t timeoutPoll(void* FrameRaw, const InkPollContext* Ctx, void* Out)
{
    InkTimeoutFrame* F = (InkTimeoutFrame*)FrameRaw;
    if (Ctx->cancel)
    {
        if (F->TimerHandle != NULL)
        {
            __ink_timer_unregister(F->TimerHandle);
            F->TimerHandle = NULL;
        }
        if (!F->ChildStarted || F->ChildDone)
        {
            timeoutCleanupChildAndResult(F);
            return INK_POLL_CANCELLED;
        }
        if (F->CapturedResult == NULL && F->ResultSize > 0U)
        {
            F->CapturedResult = __ink_heap_alloc(F->ResultSize, F->ResultAlign);
        }
        const uint8_t S = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, 1U, F->CapturedResult);
        if (S == INK_POLL_PENDING)
        {
            return INK_POLL_PENDING;
        }
        F->ChildDone = 1U;
        F->ChildSucceeded = (S == INK_POLL_READY) ? 1U : 0U;
        timeoutCleanupChildAndResult(F);
        return INK_POLL_CANCELLED;
    }

    const uint64_t Now = osMonotonicNowNs();
    const bool FirstPoll = !F->ChildStarted;
    if (FirstPoll)
    {
        F->ChildStarted = 1U;
        F->DeadlineNs = F->DelayNs > UINT64_MAX - Now ? UINT64_MAX : (Now + F->DelayNs);
        if (F->ResultSize > 0U)
        {
            F->CapturedResult = __ink_heap_alloc(F->ResultSize, F->ResultAlign);
        }
    }

    const InkDriverRecord* ParentDrv = (const InkDriverRecord*)Ctx->owner;
    const bool ShouldPollChild = FirstPoll || ParentDrv == NULL || ParentDrv->ChildSlot == NULL || ParentDrv->ChildSlot->Ready;
    if (!F->TimedOutWon && !F->ChildDone && ShouldPollChild)
    {
        const uint8_t S = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, 0U, F->CapturedResult);
        if (S == INK_POLL_READY)
        {
            F->ChildDone = 1U;
            F->ChildSucceeded = 1U;
            if (F->TimerHandle != NULL)
            {
                __ink_timer_unregister(F->TimerHandle);
                F->TimerHandle = NULL;
            }
            if (Out != NULL)
            {
                void* Token = F->CapturedResult != NULL ? F->CapturedResult : INK_TIMEOUT_VOID_READY_TOKEN;
                memcpy(Out, &Token, sizeof(void*));
                F->CapturedResult = NULL;
                F->ChildSucceeded = 0U;
            }
            return INK_POLL_READY;
        }
        if (S == INK_POLL_CANCELLED)
        {
            F->ChildDone = 1U;
            timeoutCleanupChildAndResult(F);
            return INK_POLL_CANCELLED;
        }
    }

    // Check nanosecond deadline expiration.
    if (!F->TimedOutWon && (F->DelayNs == 0ULL || Now >= F->DeadlineNs))
    {
        F->TimedOutWon = 1U;
        if (F->TimerHandle != NULL)
        {
            __ink_timer_unregister(F->TimerHandle);
            F->TimerHandle = NULL;
        }
    }
    else if (!F->TimedOutWon && F->TimerHandle == NULL)
    {
        F->TimerHandle = __ink_timer_register_ns(Ctx->wake_token, F->DeadlineNs);
    }

    if (F->TimedOutWon)
    {
        if (!F->ChildDone)
        {
            const uint8_t S = __ink_task_poll_child(Ctx->owner, F->ChildFrame, F->ChildDispatch, 1U, F->CapturedResult);
            if (S == INK_POLL_PENDING)
            {
                return INK_POLL_PENDING;
            }
            F->ChildDone = 1U;
            F->ChildSucceeded = (S == INK_POLL_READY) ? 1U : 0U;
        }
        timeoutCleanupChildAndResult(F);
        if (Out != NULL)
        {
            void* NullState = NULL;
            memcpy(Out, &NullState, sizeof(void*));
        }
        return INK_POLL_READY;
    }

    return INK_POLL_PENDING;
}

static void timeoutDestroy(void* FrameRaw)
{
    InkTimeoutFrame* F = (InkTimeoutFrame*)FrameRaw;
    timeoutCleanupChildAndResult(F);
    free(F);
}

static const InkTaskDispatch TimeoutDispatch = {timeoutPoll, timeoutDestroy};

void __ink_timeout_ns_create(void* Frame, const InkTaskDispatch* Dispatch, uint64_t Nanoseconds, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    if (Frame == NULL || Dispatch == NULL || OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkTimeoutFrame* F = (InkTimeoutFrame*)inkRtAlloc(sizeof(InkTimeoutFrame));
    F->ChildFrame = Frame;
    F->ChildDispatch = Dispatch;
    F->DelayNs = Nanoseconds;
    F->ResultSize = ResultSize;
    F->ResultAlign = inkNormalizeAlign(ResultAlign);
    F->ResultDrop = ResultDrop;
    *OutFrame = F;
    *OutDispatch = &TimeoutDispatch;
}

void __ink_timeout_create(void* Frame, const InkTaskDispatch* Dispatch, uint64_t Milliseconds, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    const uint64_t Ns = Milliseconds > UINT64_MAX / INK_NS_PER_MS ? UINT64_MAX : (Milliseconds * INK_NS_PER_MS);
    __ink_timeout_ns_create(Frame, Dispatch, Ns, ResultSize, ResultAlign, ResultDrop, OutFrame, OutDispatch);
}
