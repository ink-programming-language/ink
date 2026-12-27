#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "ink/core/support/macro_utils.h"

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>

namespace ink::codegen
{
    FunctionEmitter::ExpressionResult FunctionEmitter::emitNew(const hir::HirExpr& Expr, const hir::ConstructPlan& Plan, const hir::HirExpr* Placement, std::span<const hir::HirExpr* const> Args, std::span<const std::uint32_t> Map, llvm::IRBuilder<>& Builder)
    {
        const auto& Pointer = Session.typeTable().get(Expr.type());
        const auto Type = Plan.ConstructedType;
        const auto* Layout = Session.layoutTable().findLayout(Type);
        INK_RETURN_IF(!Layout || Pointer.Kind != hir::SemTypeKind::Pointer || Pointer.IsConstQual || Pointer.ElementType != Type, failExpression(Expr, "invalid allocation type or layout"));
        llvm::Value* Address = nullptr;
        if (Placement)
        {
            INK_RETURN_IF(Placement->type() != Expr.type(), failExpression(Expr, "inconsistent placement address type"));
            Address = emitRvalue(Placement, Builder);
            INK_RETURN_IF(!Address || !canEmit(Builder), ExpressionStatus::Failed);
            emitTrapIf(Builder.CreateIsNull(Address), hir::HirTrapKind::NullDeref, "placement.null", "placement.ready", Builder);
        }
        else
        {
            auto* Allocate = getOrDeclareRuntime(hir::runtime::HeapAlloc);
            INK_RETURN_IF(!Allocate, ExpressionStatus::Failed);
            Address = allocateHeapStorage(Allocate, Abi.pointerSizedIntType(), *Layout, Builder);
            emitTrapIf(Builder.CreateIsNull(Address), hir::HirTrapKind::OutOfMemory, "heap.oom", "heap.ready", Builder);
            if (const auto* Reserved = findReservation(ActiveBody->CoroutinePlan, &Expr, hir::ReservationKind::Allocation))
            {
                const auto Slot = slotAddress(Reserved->Slot);
                INK_RETURN_IF(!Slot.Address, failExpression(Expr, "invalid heap allocation reservation"));
                Builder.CreateAlignedStore(Address, Slot.Address, Slot.GuaranteedAlign);
            }
        }
        // Evaluate arguments directly into the final object only after its
        // destination is ready. Neither branch needs a second owning slot.
        const ResultAddress Dest{Address, alignmentOfType(Type)};
        INK_RETURN_IF(!emitConstructPlan(Expr, Plan, Args, Map, Dest, Builder), ExpressionStatus::Failed);
        return Address;
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitBuffer(const hir::HirCallExpr& Expr, const hir::HirIntrinsicCallTarget& Target, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        const bool Allocate = Target.Kind == hir::HirIntrinsicKind::RawAlloc || Target.Kind == hir::HirIntrinsicKind::RawAllocArray;
        const auto* Layout = Session.layoutTable().findLayout(Target.TargetType);
        INK_RETURN_IF(!Layout || !Layout->ByteSize || Expr.OrderedEvalArgs.size() != 1U || !Expr.OrderedEvalArgs.front(), failExpression(Expr, "invalid raw buffer operand or layout"));
        const auto* Argument = Expr.OrderedEvalArgs.front();
        const auto Slice = Allocate ? Expr.type() : Argument->type();
        const auto& Info = Session.typeTable().get(Slice);
        INK_RETURN_IF(Info.Kind != hir::SemTypeKind::Slice || Info.IsConstQual || Info.ElementType != Target.TargetType, failExpression(Expr, "raw buffer requires the matching mutable slice"));
        auto* Operand = emitRvalue(Argument, Builder);
        INK_RETURN_IF(!Operand || !canEmit(Builder), ExpressionStatus::Failed);
        auto* Width = Abi.pointerSizedIntType();
        auto* Storage = Abi.lowerStorageType(Slice);
        INK_RETURN_IF(!Storage || Operand->getType() != (Allocate ? Width : Storage), failExpression(Expr, "invalid raw buffer operand representation"));
        auto* Count = Allocate ? Operand : Builder.CreateExtractValue(Operand, 1U);
        auto* Empty = Builder.GetInsertBlock();
        auto* Nonempty = llvm::BasicBlock::Create(Builder.getContext(), "buffer.nonempty", ActiveFunction);
        auto* Done = llvm::BasicBlock::Create(Builder.getContext(), "buffer.done", ActiveFunction);
        Builder.CreateCondBr(Builder.CreateIsNull(Count), Done, Nonempty);
        Builder.SetInsertPoint(Nonempty);
        if (Allocate)
        {
            // Check at target pointer width before forming the byte count.
            const auto Limit = (Session.target().maximumPointerSizeValue() >> 1U) / Layout->ByteSize;
            emitTrapIf(Builder.CreateICmpUGT(Count, llvm::ConstantInt::get(Width, Limit)), hir::HirTrapKind::OutOfMemory, "buffer.overflow", "buffer.allocate", Builder);
        }
        auto* Bytes = Builder.CreateMul(Count, llvm::ConstantInt::get(Width, Layout->ByteSize));
        auto* Align = llvm::ConstantInt::get(Width, Layout->ByteAlign);
        if (!Allocate)
        {
            auto* Free = getOrDeclareRuntime(hir::runtime::HeapFree);
            INK_RETURN_IF(!Free, ExpressionStatus::Failed);
            Builder.CreateCall(Free, {Builder.CreateExtractValue(Operand, 0U), Bytes, Align});
            Builder.CreateBr(Done);
            Builder.SetInsertPoint(Done);
            return ExpressionStatus::Void;
        }
        auto* Alloc = getOrDeclareRuntime(hir::runtime::HeapAlloc);
        INK_RETURN_IF(!Alloc, ExpressionStatus::Failed);
        auto* Address = Builder.CreateCall(Alloc, {Bytes, Align}, "buffer.storage");
        emitTrapIf(Builder.CreateIsNull(Address), hir::HirTrapKind::OutOfMemory, "buffer.oom", "buffer.ready", Builder);
        auto* Data = Builder.CreateInsertValue(llvm::PoisonValue::get(Storage), Address, 0U);
        auto* View = Builder.CreateInsertValue(Data, Count, 1U);
        auto* Ready = Builder.GetInsertBlock();
        Builder.CreateBr(Done);
        Builder.SetInsertPoint(Done);
        auto* Result = Builder.CreatePHI(Storage, 2U);
        Result->addIncoming(llvm::Constant::getNullValue(Storage), Empty);
        Result->addIncoming(View, Ready);
        if (Dest.Address)
        {
            Builder.CreateAlignedStore(Result, Dest.Address, Dest.GuaranteedAlign);
        }
        return Result;
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitDelete(const hir::HirHeapDeleteExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Expr.PtrExpr || !Session.typeTable().contains(Expr.PtrExpr->type()), failExpression(Expr, "missing delete operand"));
        const auto& Pointer = Session.typeTable().get(Expr.PtrExpr->type());
        INK_RETURN_IF(Pointer.Kind != hir::SemTypeKind::Pointer || Pointer.IsConstQual, failExpression(Expr, "invalid delete operand"));
        const auto Type = Pointer.ElementType;
        const auto* Layout = Session.layoutTable().findLayout(Type);
        INK_RETURN_IF(!Layout, failExpression(Expr, "missing delete layout"));
        auto* Address = emitRvalue(Expr.PtrExpr, Builder);
        INK_RETURN_IF(!Address || !canEmit(Builder), ExpressionStatus::Failed);
        auto* Destroy = llvm::BasicBlock::Create(Builder.getContext(), "delete.destroy", ActiveFunction);
        auto* Done = llvm::BasicBlock::Create(Builder.getContext(), "delete.done", ActiveFunction);
        Builder.CreateCondBr(Builder.CreateIsNull(Address), Done, Destroy);
        Builder.SetInsertPoint(Destroy);
        emitDrop(Type, {Address, alignmentOfType(Type)}, Builder);
        if (canEmit(Builder))
        {
            auto* Free = getOrDeclareRuntime(hir::runtime::HeapFree);
            INK_RETURN_IF(!Free, ExpressionStatus::Failed);
            freeHeapStorage(Free, Abi.pointerSizedIntType(), *Layout, Address, Builder);
            Builder.CreateBr(Done);
        }
        Builder.SetInsertPoint(Done);
        return ExpressionStatus::Void;
    }
} // namespace ink::codegen
