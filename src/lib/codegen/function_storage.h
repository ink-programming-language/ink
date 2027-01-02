#ifndef INK_CODEGEN_FUNCTION_STORAGE_H
#define INK_CODEGEN_FUNCTION_STORAGE_H

#include "ink/codegen/function_emitter.h"

namespace ink::codegen
{
    inline const hir::HirReservation* findReservation(const hir::HirCoroutinePlan* Plan, const hir::HirExpr* Owner, hir::ReservationKind Kind, std::optional<std::uint32_t> Index = {})
    {
        if (Plan && Owner)
        {
            for (const auto& Item : Plan->Reservations)
            {
                if (Item.Owner == Owner && Item.Kind == Kind && Item.EvalIndex == Index)
                {
                    return &Item;
                }
            }
        }
        return nullptr;
    }

    // Borrowed only during emission of one RHS. The first operation needing
    // storage chooses the address. Later moves may change the target's live
    // flag but must never change the selected complete-object address.
    struct AssignmentAddress
    {
            llvm::Value* InPlace = nullptr;
            llvm::Value* TargetLive = nullptr;
            llvm::Value* Selected = nullptr;
    };

    inline ResultAddress selectResultAddress(ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        if (const auto* Choice = Dest.Pending)
        {
            auto* IsLive = Builder.CreateAlignedLoad(Builder.getInt1Ty(), Choice->TargetLive, llvm::Align(1U));
            Dest.Address = Builder.CreateSelect(IsLive, Dest.Address, Choice->InPlace, "assign.destination");
            Builder.CreateStore(Dest.Address, Choice->Selected);
            Dest.Pending = nullptr;
        }
        return Dest;
    }

    inline ResultAddress selectedResultAddress(ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        if (const auto* Choice = Dest.Pending)
        {
            Dest.Address = Builder.CreateLoad(Builder.getPtrTy(), Choice->Selected, "assign.selected");
            Dest.Pending = nullptr;
        }
        return Dest;
    }

    inline void annotateHeapAllocCall(llvm::CallInst* Call)
    {
        if (Call == nullptr)
        {
            return;
        }
        Call->addRetAttr(llvm::Attribute::NoAlias);
        Call->addRetAttr(llvm::Attribute::NonNull);
        Call->addFnAttr(llvm::Attribute::getWithAllocSizeArgs(Call->getContext(), 0U, std::nullopt));
    }

    inline llvm::Value* allocateHeapStorage(llvm::Function* Allocate, llvm::Type* Width, const hir::TypeLayout& Layout, llvm::IRBuilder<>& Builder)
    {
        auto* Call = Builder.CreateCall(Allocate, {llvm::ConstantInt::get(Width, Layout.ByteSize), llvm::ConstantInt::get(Width, Layout.ByteAlign)}, "heap.storage");
        annotateHeapAllocCall(Call);
        return Call;
    }

    inline void freeHeapStorage(llvm::Function* Free, llvm::Type* Width, const hir::TypeLayout& Layout, llvm::Value* Address, llvm::IRBuilder<>& Builder)
    {
        Builder.CreateCall(Free, {Address, llvm::ConstantInt::get(Width, Layout.ByteSize), llvm::ConstantInt::get(Width, Layout.ByteAlign)});
    }

    inline ResultAddress arrayElement(ResultAddress Base, llvm::Value* Index, std::uint64_t Stride, llvm::IRBuilder<>& Builder)
    {
        auto* Offset = Builder.CreateMul(Index, llvm::ConstantInt::get(Index->getType(), Stride));
        return {Builder.CreateInBoundsGEP(Builder.getInt8Ty(), Base.Address, Offset), llvm::commonAlignment(Base.GuaranteedAlign, Stride)};
    }
} // namespace ink::codegen

#endif
