#include "ink/codegen/function_emitter.h"

#include "ink/core/support/macro_utils.h"

#include <llvm/IR/Constants.h>

#include <algorithm>

namespace ink::codegen
{
    namespace
    {
        llvm::Value* buildView(llvm::Type* Slice, llvm::Value* Base, std::uint64_t Length, llvm::IRBuilder<>& Builder)
        {
            INK_RETURN_IF(!Slice || !Slice->isStructTy() || Slice->getStructNumElements() != 2U, nullptr);
            INK_RETURN_IF(Length == 0U, llvm::Constant::getNullValue(Slice));
            auto* View = Builder.CreateInsertValue(llvm::PoisonValue::get(Slice), Base, 0U);
            return Builder.CreateInsertValue(View, llvm::ConstantInt::get(Slice->getStructElementType(1U), Length), 1U);
        }

    } // namespace

    // Even very large array repetitions use bounded IR. The loop body can
    // itself lower a constructor, a conditional, or another repetition.
    bool FunctionEmitter::emitRange(std::uint64_t Count, llvm::Type* IndexType, llvm::IRBuilder<>& Builder, llvm::function_ref<bool(llvm::Value*)> EmitElement)
    {
        INK_RETURN_IF(Count == 0U, true);
        auto* Zero = llvm::ConstantInt::get(IndexType, 0U);
        INK_RETURN_IF(Count == 1U, EmitElement(Zero));
        auto* Entry = Builder.GetInsertBlock();
        auto* Body = llvm::BasicBlock::Create(Builder.getContext(), "array.loop", Entry->getParent());
        Builder.CreateBr(Body);
        Builder.SetInsertPoint(Body);
        auto* Index = Builder.CreatePHI(IndexType, 2U, "array.index");
        Index->addIncoming(Zero, Entry);
        INK_RETURN_IF(!EmitElement(Index), false);
        auto* Next = Builder.CreateAdd(Index, llvm::ConstantInt::get(IndexType, 1U));
        Index->addIncoming(Next, Builder.GetInsertBlock());
        auto* Exit = llvm::BasicBlock::Create(Builder.getContext(), "array.done", Entry->getParent());
        Builder.CreateCondBr(Builder.CreateICmpULT(Next, llvm::ConstantInt::get(IndexType, Count)), Body, Exit);
        Builder.SetInsertPoint(Exit);
        return true;
    }
    ResultAddress FunctionEmitter::emitAggregateSource(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Expr || !canEmit(Builder), {});
        INK_RETURN_IF(Expr->category() != hir::PlaceCategory::Rvalue, emitPlaceAddr(Expr, Builder));
        const auto Source = temporaryStorage(Expr->type(), "aggregate.source");
        return emitInto(Expr, Source, Builder) ? Source : ResultAddress{};
    }

    llvm::Value* FunctionEmitter::emitArrayView(const hir::HirCastExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        const auto& Array = Session.typeTable().get(Expr.Operand->type());
        INK_RETURN_IF(Array.Kind != hir::SemTypeKind::Array, nullptr);
        const auto Base = emitAggregateSource(Expr.Operand, Builder);
        INK_RETURN_IF(!Base.Address, nullptr);
        return buildView(Abi.lowerStorageType(Expr.type()), Base.Address, Array.ArrayCount, Builder);
    }

    ResultAddress FunctionEmitter::emitArrayIndex(const hir::HirArrayOrSliceIndexExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        const auto& BaseType = Session.typeTable().get(Expr.Base->type());
        auto* Element = Abi.lowerStorageType(Expr.type());
        INK_RETURN_IF(!Element || BaseType.ElementType != Expr.type(), {});
        llvm::Value* Length = nullptr;
        ResultAddress Data;
        if (BaseType.Kind == hir::SemTypeKind::Array)
        {
            Data = emitAggregateSource(Expr.Base, Builder);
            Length = llvm::ConstantInt::get(Abi.pointerSizedIntType(), BaseType.ArrayCount);
        }
        else if (BaseType.Kind == hir::SemTypeKind::Slice)
        {
            // Snapshot both fields before the index and before a possible RHS
            // rebinds the slice. The projected address is the writeback target.
            auto* View = emitRvalue(Expr.Base, Builder);
            INK_RETURN_IF(!View, {});
            Data = {Builder.CreateExtractValue(View, 0U), alignmentOfType(Expr.type())};
            Length = Builder.CreateExtractValue(View, 1U);
        }
        INK_RETURN_IF(!Data.Address || !canEmit(Builder), {});
        auto* Index = emitRvalue(Expr.IndexExpr, Builder);
        INK_RETURN_IF(!Index || Index->getType() != Length->getType(), {});
        if (!Expr.Unchecked)
        {
            emitTrapIf(Builder.CreateICmpUGE(Index, Length), hir::HirTrapKind::BoundsCheck, "index.fail", "index.ok", Builder);
        }
        auto* Address = Builder.CreateInBoundsGEP(Element, Data.Address, Index, "element");
        return {Address, std::min(Data.GuaranteedAlign, alignmentOfType(Expr.type()))};
    }

    bool FunctionEmitter::emitArrayConstruct(const hir::HirConstructExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        const auto& Array = Session.typeTable().get(Expr.type());
        INK_RETURN_IF(!Dest.Address || Array.Kind != hir::SemTypeKind::Array || !canEmit(Builder), false);
        const auto Element = Array.ElementType;
        auto* Storage = Abi.lowerStorageType(Element);
        auto* SizeType = Abi.pointerSizedIntType();
        INK_RETURN_IF(!Storage || !Storage->isSized(), false);
        const auto Target = [&](llvm::Value* Index) -> ResultAddress
        {
            return {Builder.CreateGEP(Storage, Dest.Address, Index), std::min(Dest.GuaranteedAlign, alignmentOfType(Element))};
        };
        const auto Initialize = [&](const hir::HirExpr* Value, ResultAddress Address)
        {
            INK_RETURN_IF(!Value || Value->type() != Element, false);
            INK_RETURN_IF(Value->category() == hir::PlaceCategory::Rvalue, emitInto(Value, Address, Builder));
            const auto Source = emitPlaceAddr(Value, Builder);
            return Source.Address && emitCopy(Element, Source, Address, Builder);
        };
        const auto Args = Expr.OrderedEvalArgs;
        if (Expr.ArrayMode != hir::ConstructArrayMode::Elements)
        {
            INK_RETURN_IF(Args.size() != 1U || !Args.front() || Args.front()->type() != Element, false);
            const auto* Operand = Args.front();
            if (Expr.ArrayMode == hir::ConstructArrayMode::ElementDefault || Array.ArrayCount == 1U)
            {
                const auto InitializeAt = [&](llvm::Value* Index)
                {
                    return Initialize(Operand, Target(Index));
                };
                return emitRange(Array.ArrayCount, SizeType, Builder, InitializeAt);
            }
            // A repeat, including [sideEffect(); 0], evaluates its source once.
            // Every copy uses the same address; the first target is never a source.
            const auto Source = emitAggregateSource(Operand, Builder);
            INK_RETURN_IF(!Source.Address, false);
            const auto CopyAt = [&](llvm::Value* Index)
            {
                return emitCopy(Element, Source, Target(Index), Builder);
            };
            INK_RETURN_IF(!emitRange(Array.ArrayCount, SizeType, Builder, CopyAt), false);
            if (Operand->category() == hir::PlaceCategory::Rvalue)
            {
                emitDrop(Element, Source, Builder);
            }
            return canEmit(Builder);
        }

        const auto Projection = Expr.ArrayProjections;
        INK_RETURN_IF(!Projection.empty() && Projection.size() != Args.size(), false);
        std::uint64_t Offset = 0U;
        for (std::size_t I = 0U; I < Args.size(); ++I)
        {
            const auto* Operand = Args[I];
            const auto Part = Projection.empty() ? hir::HirArrayProjection{Offset, 1U, false, std::nullopt} : Projection[I];
            INK_RETURN_IF(!Operand || Part.FirstElement != Offset || Part.Length > Array.ArrayCount - Offset, false);
            auto* First = llvm::ConstantInt::get(SizeType, Offset);
            Offset += Part.Length;
            if (!Part.IsSpread)
            {
                INK_RETURN_IF(Part.Length != 1U || !Initialize(Operand, Target(First)), false);
                continue;
            }
            const auto& SourceArray = Session.typeTable().get(Operand->type());
            INK_RETURN_IF(SourceArray.Kind != hir::SemTypeKind::Array || SourceArray.ArrayCount != Part.Length, false);
            const auto Source = emitAggregateSource(Operand, Builder);
            auto* SourceStorage = Abi.lowerStorageType(SourceArray.ElementType);
            INK_RETURN_IF(!Source.Address || !SourceStorage || !SourceStorage->isSized(), false);
            const auto Project = [&](llvm::Value* Index)
            {
                const ResultAddress Item{Builder.CreateGEP(SourceStorage, Source.Address, Index), std::min(Source.GuaranteedAlign, alignmentOfType(SourceArray.ElementType))};
                const auto Address = Target(Builder.CreateAdd(First, Index));
                if (Part.ElementCast == hir::HirCastKind::ArrayToSliceView)
                {
                    auto* View = buildView(Storage, Item.Address, Session.typeTable().get(SourceArray.ElementType).ArrayCount, Builder);
                    INK_RETURN_IF(!View, false);
                    Builder.CreateAlignedStore(View, Address.Address, Address.GuaranteedAlign);
                    return true;
                }
                INK_RETURN_IF(SourceStorage != Storage, false);
                if (Operand->category() != hir::PlaceCategory::Rvalue && !Part.ElementCast)
                {
                    return emitCopy(Element, Item, Address, Builder);
                }
                // Owning spreads transfer each element once, leaving no active
                // element for a second whole-array drop.
                auto* Value = Builder.CreateAlignedLoad(Storage, Item.Address, Item.GuaranteedAlign);
                Builder.CreateAlignedStore(Value, Address.Address, Address.GuaranteedAlign);
                return true;
            };
            INK_RETURN_IF(!emitRange(Part.Length, SizeType, Builder, Project), false);
        }
        return Offset == Array.ArrayCount;
    }
} // namespace ink::codegen
