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
            auto* DataPtr = Builder.CreateExtractValue(Operand, 0U, "buffer.data");
            if (Target.Kind == hir::HirIntrinsicKind::RawFreeArray && !hir::hasTypeFlag(Session.typeTable().get(Target.TargetType).Flags, hir::TypeFlags::HasTrivialDrop))
            {
                auto* ElemStorage = Abi.lowerStorageType(Target.TargetType);
                INK_RETURN_IF(!ElemStorage || !ElemStorage->isSized(), failExpression(Expr, "unsized element in freeArray"));
                const auto ElemAlign = alignmentOfType(Target.TargetType);
                auto* EntryBB = Builder.GetInsertBlock();
                auto* CondBB = llvm::BasicBlock::Create(Builder.getContext(), "freearray.cond", ActiveFunction);
                auto* DropBB = llvm::BasicBlock::Create(Builder.getContext(), "freearray.drop", ActiveFunction);
                auto* FreeBB = llvm::BasicBlock::Create(Builder.getContext(), "freearray.free", ActiveFunction);
                Builder.CreateBr(CondBB);
                Builder.SetInsertPoint(CondBB);
                auto* CurIdx = Builder.CreatePHI(Width, 2U, "freearray.cur");
                CurIdx->addIncoming(Count, EntryBB);
                auto* HasMore = Builder.CreateICmpUGT(CurIdx, llvm::ConstantInt::get(Width, 0U), "freearray.more");
                Builder.CreateCondBr(HasMore, DropBB, FreeBB);
                Builder.SetInsertPoint(DropBB);
                auto* NextIdx = Builder.CreateSub(CurIdx, llvm::ConstantInt::get(Width, 1U), "freearray.next");
                auto* ElemPtr = Builder.CreateInBoundsGEP(ElemStorage, DataPtr, NextIdx, "freearray.elem");
                emitDrop(Target.TargetType, {ElemPtr, ElemAlign}, Builder);
                if (canEmit(Builder))
                {
                    CurIdx->addIncoming(NextIdx, Builder.GetInsertBlock());
                    Builder.CreateBr(CondBB);
                }
                Builder.SetInsertPoint(FreeBB);
            }
            auto* Free = getOrDeclareRuntime(hir::runtime::HeapFree);
            INK_RETURN_IF(!Free, ExpressionStatus::Failed);
            Builder.CreateCall(Free, {DataPtr, Bytes, Align});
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
        const auto& ElemInfo = Session.typeTable().get(Type);
        const bool IsClass = hir::hasTypeFlag(ElemInfo.Flags, hir::TypeFlags::IsClass);
        const bool IsInterface = hir::hasTypeFlag(ElemInfo.Flags, hir::TypeFlags::IsInterface);
        const auto* Layout = IsInterface ? nullptr : Session.layoutTable().findLayout(Type);
        INK_RETURN_IF(!IsInterface && !Layout, failExpression(Expr, "missing delete layout"));
        auto* RawVal = emitRvalue(Expr.PtrExpr, Builder);
        INK_RETURN_IF(!RawVal || !canEmit(Builder), ExpressionStatus::Failed);

        llvm::Value* DataPtr = IsInterface ? Builder.CreateExtractValue(RawVal, 0U, "del.iface.data") : RawVal;
        llvm::Value* StaticITable = IsInterface ? Builder.CreateExtractValue(RawVal, 1U, "del.iface.itable") : nullptr;
        auto* Destroy = llvm::BasicBlock::Create(Builder.getContext(), "delete.destroy", ActiveFunction);
        auto* Done = llvm::BasicBlock::Create(Builder.getContext(), "delete.done", ActiveFunction);
        Builder.CreateCondBr(Builder.CreateIsNull(DataPtr), Done, Destroy);
        Builder.SetInsertPoint(Destroy);
        if (IsClass || IsInterface)
        {
            auto& Ctx = Abi.llvmContext();
            auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
            auto* HeaderTy = Globals.vtableHeaderType();
            const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
            llvm::Value* TablePtr = IsInterface ? emitEffectiveInterfaceTable(DataPtr, StaticITable, Type, Builder) : Builder.CreateAlignedLoad(PtrTy, DataPtr, PtrAlign, "del.vptr");
            INK_RETURN_IF(!TablePtr, ExpressionStatus::Failed);
            auto* DeleteThunkPtr = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, TablePtr, 6U), PtrAlign, "del.thunk");
            auto* DeleteThunkTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), {PtrTy}, false);
            Builder.CreateCall(DeleteThunkTy, DeleteThunkPtr, {DataPtr});
            Builder.CreateBr(Done);
        }
        else
        {
            emitDrop(Type, {DataPtr, alignmentOfType(Type)}, Builder);
            if (canEmit(Builder))
            {
                auto* Free = getOrDeclareRuntime(hir::runtime::HeapFree);
                INK_RETURN_IF(!Free, ExpressionStatus::Failed);
                freeHeapStorage(Free, Abi.pointerSizedIntType(), *Layout, DataPtr, Builder);
                Builder.CreateBr(Done);
            }
        }
        Builder.SetInsertPoint(Done);
        return ExpressionStatus::Void;
    }
} // namespace ink::codegen
