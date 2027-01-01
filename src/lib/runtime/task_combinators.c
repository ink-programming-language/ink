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
    if (Combination == NULL)
    {
        return;
    }
    InkCombination* F = (InkCombination*)Combination;
    if (F->RefCount == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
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
    for (size_t I = 0U; I < F->Count; ++I)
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
    if (F == NULL || F->Race || F->Next >= F->Count)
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
        for (size_t I = 0U; I < F->Count; ++I)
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
        for (size_t I = 0U; I < F->Count; ++I)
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
            const InkRaceResult Result = {(size_t)(F->Winner - F->Branches), takeBranchResult(F->Winner)};
            memcpy(Out, &Result, sizeof(Result));
        }
        else
        {
            ++F->RefCount;
            memcpy(Out, &F, sizeof(F));
        }
    }
    return INK_POLL_READY;
}

static const InkTaskDispatch CombineDispatch = {combinePoll, __ink_join_release};

void __ink_combine_create(uint8_t Race, size_t Capacity, void** OutFrame, const InkTaskDispatch** OutDispatch)
{
    if (OutFrame == NULL || OutDispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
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

void __ink_combine_add(void* Combination, void* Frame, const InkTaskDispatch* Dispatch, size_t ResultSize, size_t ResultAlign, void (*ResultDrop)(void*))
{
    InkCombination* F = (InkCombination*)Combination;
    if (F == NULL || F->Count >= F->Capacity || Frame == NULL || Dispatch == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkBranch* B = &F->Branches[F->Count++];
    B->Frame = Frame;
    B->Dispatch = Dispatch;
    B->Size = ResultSize;
    B->Align = inkNormalizeAlign(ResultAlign);
    B->Drop = ResultDrop;
}
