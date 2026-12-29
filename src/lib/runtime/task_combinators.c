#include "task_internal.h"

#include <string.h>

// Join and race own independent child driver slots and readiness bits.
typedef struct InkBranch
{
        void* Frame;
        const InkTaskDispatch* Dispatch;
        InkDriverRecord* Driver;
        void* Result;
        size_t Size;
        size_t Align;
        void (*Drop)(void*);
        struct InkBranch* EarlierResult;
} InkBranch;

typedef struct InkCombination
{
        InkBranch* Branches;
        size_t Capacity;
        size_t Count;
        size_t Next;
        size_t RefCount;
        InkBranch* LastResult;
        InkBranch* Winner;
        bool Race;
        bool Cancelled;
} InkCombination;

void __ink_join_release(void* Combination)
{
    InkCombination* F = (InkCombination*)Combination;
    if (--F->RefCount != 0U)
    {
        return;
    }
    InkDriverRecord* Saved = inkTaskGetCurrentDriver();
    inkTaskSetCurrentDriver(NULL);
    for (InkBranch* B = F->LastResult; B != NULL; B = B->EarlierResult)
    {
        if (B->Result != NULL && B->Drop != NULL)
        {
            B->Drop(B->Result);
        }
    }
    for (size_t I = 0; I < F->Count; ++I)
    {
        InkBranch* B = &F->Branches[I];
        __ink_task_destroy(B->Frame, B->Dispatch);
        if (B->Result != NULL)
        {
            __ink_heap_free(B->Result, B->Size, B->Align);
        }
    }
    inkTaskSetCurrentDriver(Saved);
    free(F->Branches);
    free(F);
}

static void* takeBranchResult(InkBranch* B)
{
    void* Result = B->Result;
    B->Result = NULL;
    return Result;
}

void* __ink_join_take_next(void* Combination)
{
    InkCombination* F = (InkCombination*)Combination;
    if (F->Race || F->Next >= F->Count)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    return takeBranchResult(&F->Branches[F->Next++]);
}

static uint8_t driveBranch(InkCombination* F, InkBranch* B, const InkPollContext* Ctx, uint8_t Cancel)
{
    if (Cancel && B->Driver == NULL)
    {
        __ink_task_destroy(B->Frame, B->Dispatch);
        B->Frame = NULL;
        return INK_POLL_CANCELLED;
    }
    if (B->Driver != NULL && B->Driver->Cancelling == Cancel && !B->Driver->Ready)
    {
        return INK_POLL_PENDING;
    }
    if (B->Result == NULL && B->Size != 0U)
    {
        B->Result = __ink_heap_alloc(B->Size, B->Align);
    }
    const uint8_t Status = inkTaskPollChildSlot((InkDriverRecord*)Ctx->owner, &B->Driver, B->Frame, B->Dispatch, Cancel, B->Result);
    if (Status != INK_POLL_PENDING)
    {
        __ink_task_destroy(B->Frame, B->Dispatch);
        B->Frame = NULL;
        if (Status == INK_POLL_READY)
        {
            B->EarlierResult = F->LastResult;
            F->LastResult = B;
        }
    }
    return Status;
}

static uint8_t combinePoll(void* Frame, const InkPollContext* Ctx, void* Out)
{
    InkCombination* F = (InkCombination*)Frame;
    F->Cancelled |= Ctx->cancel != 0U;
    bool Pending = false;
    if (!F->Cancelled && F->Winner == NULL)
    {
        for (size_t I = 0; I < F->Count; ++I)
        {
            InkBranch* B = &F->Branches[I];
            if (B->Frame == NULL)
            {
                continue;
            }
            const uint8_t Status = driveBranch(F, B, Ctx, 0U);
            if (Status == INK_POLL_READY && F->Race)
            {
                F->Winner = B;
                break;
            }
            if (Status == INK_POLL_CANCELLED && !F->Race)
            {
                F->Cancelled = true;
                break;
            }
            Pending |= Status == INK_POLL_PENDING;
        }
    }
    if (F->Cancelled || F->Winner != NULL)
    {
        // Stop every active loser in this same turn, including branches
        // visited before the winner. Never start an unpolled branch here.
        Pending = false;
        for (size_t I = 0; I < F->Count; ++I)
        {
            InkBranch* B = &F->Branches[I];
            if (B->Frame != NULL)
            {
                Pending |= driveBranch(F, B, Ctx, 1U) == INK_POLL_PENDING;
            }
        }
    }
    if (Pending)
    {
        return INK_POLL_PENDING;
    }
    if (F->Cancelled || (F->Race && F->Winner == NULL))
    {
        return INK_POLL_CANCELLED;
    }
    if (Out != NULL)
    {
        if (F->Race)
        {
            // Matches the explicitly C-layout RaceResult in std.task.
            struct RaceResult
            {
                    size_t Index;
                    void* State;
            };
            const struct RaceResult Result = {(size_t)(F->Winner - F->Branches), takeBranchResult(F->Winner)};
            memcpy(Out, &Result, sizeof(Result));
        }
        else
        {
            // Ink builds the typed tuple so the C runtime never computes tuple layout.
            ++F->RefCount;
            memcpy(Out, &F, sizeof(F));
        }
    }
    return INK_POLL_READY;
}

static const InkTaskDispatch CombineDispatch = {combinePoll, __ink_join_release};

void __ink_combine_create(uint8_t Race, size_t Capacity, void** OutFrame, const void** OutDispatch)
{
    if (Capacity > SIZE_MAX / sizeof(InkBranch))
    {
        __ink_trap(INK_TRAP_CAPACITY_OVERFLOW);
    }
    InkCombination* F = (InkCombination*)inkRtAlloc(sizeof(InkCombination));
    F->Branches = (InkBranch*)inkRtAlloc(Capacity * sizeof(InkBranch));
    F->Capacity = Capacity;
    F->Race = Race != 0U;
    F->RefCount = 1U;
    *OutFrame = F;
    *OutDispatch = &CombineDispatch;
}

void __ink_combine_add(void* Combination, void* Frame, const void* Dispatch, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*))
{
    InkCombination* F = (InkCombination*)Combination;
    if (F == NULL || F->Count >= F->Capacity || Frame == NULL || Dispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkBranch* B = &F->Branches[F->Count++];
    B->Frame = Frame;
    B->Dispatch = (const InkTaskDispatch*)Dispatch;
    B->Size = ResultSize;
    B->Align = ResultAlign == 0U ? 1U : ResultAlign;
    B->Drop = ResultDrop;
}

// ============================================================================
// Timeout adapter (dual-branch business + monotonic timer)
// ============================================================================

typedef struct InkTimeoutFrame
{
        void* ChildFrame;
        const InkTaskDispatch* ChildDispatch;
        uint64_t DelayMs;
        uint64_t StartNs;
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
    if (F->CapturedResult != NULL)
    {
        if (F->ChildSucceeded && F->ResultDrop != NULL)
        {
            InkDriverRecord* Saved = inkTaskGetCurrentDriver();
            inkTaskSetCurrentDriver(NULL);
            F->ResultDrop(F->CapturedResult);
            inkTaskSetCurrentDriver(Saved);
        }
        if (F->ResultSize > 0U)
        {
            __ink_heap_free(F->CapturedResult, F->ResultSize, F->ResultAlign == 0U ? 1U : F->ResultAlign);
        }
        F->CapturedResult = NULL;
        F->ChildSucceeded = 0U;
    }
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
        // Reuse the pre-allocated CapturedResult slot rather than heap-allocating on each cancel poll.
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
    if (!F->ChildStarted)
    {
        F->ChildStarted = 1U;
        F->StartNs = Now;
        if (F->ResultSize > 0U)
        {
            F->CapturedResult = __ink_heap_alloc(F->ResultSize, F->ResultAlign);
        }
    }

    if (!F->TimedOutWon && !F->ChildDone)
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
            // Deliver CapturedResult pointer into TimeoutResult.state (Out is void**).
            if (Out != NULL)
            {
                void* Token = F->CapturedResult != NULL ? F->CapturedResult : (void*)(uintptr_t)1U;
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

    // Check timer expiration.
    const uint64_t ElapsedNs = Now >= F->StartNs ? (Now - F->StartNs) : 0ULL;
    if (!F->TimedOutWon && (F->DelayMs == 0ULL || ElapsedNs / 1000000ULL >= F->DelayMs))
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
        F->TimerHandle = __ink_timer_register(Ctx->wake_token, F->StartNs, F->DelayMs);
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

void __ink_timeout_create(void* Frame, const void* DispatchRaw, uint64_t Milliseconds, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*), void** OutFrame, const void** OutDispatch)
{
    InkTimeoutFrame* F = (InkTimeoutFrame*)inkRtAlloc(sizeof(InkTimeoutFrame));
    F->ChildFrame = Frame;
    F->ChildDispatch = (const InkTaskDispatch*)DispatchRaw;
    F->DelayMs = Milliseconds;
    F->ResultSize = ResultSize;
    F->ResultAlign = ResultAlign == 0U ? 1U : ResultAlign;
    F->ResultDrop = ResultDrop;
    *OutFrame = F;
    *OutDispatch = &TimeoutDispatch;
}
