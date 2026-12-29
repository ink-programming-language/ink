#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/sem_decl.h"

#include <algorithm>

namespace ink::codegen
{
    bool FunctionEmitter::isTransferReservation(const hir::HirReservation& Reservation) const
    {
        // Constructors and allocation expressions cannot themselves have a
        // handle result signature. Nested calls own separate reservations.
        INK_RETURN_IF(!Reservation.Owner || Reservation.Kind == hir::ReservationKind::Allocation, false);
        const auto* Call = hir::dynCast<hir::HirCallExpr>(Reservation.Owner);
        INK_RETURN_IF(!Call, false);
        const hir::SemFuncSig* Sig = nullptr;
        if (const auto* Direct = Call->directTarget())
        {
            const auto* Detail = Session.findFunctionDetail(Direct->Callee, Direct->Instance);
            INK_RETURN_IF(!Detail, false);
            Sig = &Detail->Signature.CanonicalSig;
        }
        else if (const auto* Indirect = Call->indirectTarget(); Indirect && Indirect->Callee)
        {
            Sig = Session.typeTable().get(Indirect->Callee->type()).FuncSig;
        }
        else if (const auto* Virtual = Call->virtualTarget(); Virtual && Virtual->Receiver)
        {
            if (Virtual->InterfaceType)
            {
                if (const auto* Hier = Session.findNominalHierarchy(*Virtual->InterfaceType))
                {
                    if (const auto It = Hier->InterfaceBindings.find(*Virtual->InterfaceType); It != Hier->InterfaceBindings.end() && Virtual->SlotIndex < It->second.size())
                    {
                        const auto Method = It->second[Virtual->SlotIndex].Requirement.method(Session.typeTable());
                        if (const auto* Detail = Session.findFunctionDetail(Method.MethodDef, Method.InstanceKey))
                        {
                            Sig = &Detail->Signature.CanonicalSig;
                        }
                    }
                }
            }
            else
            {
                const auto RecvElem = Session.typeTable().get(Virtual->Receiver->type()).ElementType;
                if (const auto* VTable = Session.layoutTable().findClassVTable(RecvElem); VTable && Virtual->SlotIndex < VTable->MethodSlots.size())
                {
                    const auto Slot = VTable->MethodSlots[Virtual->SlotIndex];
                    if (const auto* Detail = Session.findFunctionDetail(Slot.MethodDef, Slot.InstanceKey))
                    {
                        Sig = &Detail->Signature.CanonicalSig;
                    }
                }
            }
        }
        INK_RETURN_IF(!Sig, false);
        const auto Layout = (Call->virtualTarget() && Call->virtualTarget()->InterfaceType) ? Abi.lowerInterfaceSlotSignature(*Sig) : Abi.lowerFunctionSignature(*Sig);
        INK_RETURN_IF(!Layout, false);
        if (Reservation.Kind == hir::ReservationKind::Receiver)
        {
            return Layout->ReceiverMapping && Layout->ReceiverMapping->Role == hir::LoweredParamRole::IndirectTransferParamPtr;
        }
        INK_RETURN_IF(!Reservation.EvalIndex, false);
        const auto Map = Call->ParamToEvalOrderMap;
        const auto It = std::ranges::find(Map, *Reservation.EvalIndex);
        const auto Parameter = static_cast<std::size_t>(It - Map.begin());
        return It != Map.end() && Parameter < Layout->ParamMappings.size() && Layout->ParamMappings[Parameter].Role == hir::LoweredParamRole::IndirectTransferParamPtr;
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitCall(const hir::HirCallExpr& Expr, llvm::IRBuilder<>& Builder, ResultAddress Dest)
    {
        if (const auto* Target = Expr.intrinsicTarget())
        {
            using enum hir::HirIntrinsicKind;
            if (Target->Kind == PtrAdd)
            {
                const auto Args = Expr.OrderedEvalArgs;
                const auto& Type = Session.typeTable().get(Expr.type());
                INK_RETURN_IF(Args.size() != 2U || !Args[0] || !Args[1] || Type.Kind != hir::SemTypeKind::Pointer || Type.ElementType != Target->TargetType || Args[0]->type() != Expr.type() || Args[1]->type() != Session.typeTable().builtinSizeInt(hir::Signedness::Signed), failExpression(Expr, "invalid typed pointer offset"));
                auto* Storage = Abi.lowerStorageType(Target->TargetType);
                INK_RETURN_IF(!Storage || !Storage->isSized(), failExpression(Expr, "pointer offset requires a sized element"));
                auto* Base = emitRvalue(Args[0], Builder);
                INK_RETURN_IF(!Base, ExpressionStatus::Failed);
                auto* Delta = emitRvalue(Args[1], Builder);
                INK_RETURN_IF(!Delta, ExpressionStatus::Failed);
                auto* Result = Builder.CreateInBoundsGEP(Storage, Base, Delta, "ptr.add");
                if (Dest.Address)
                {
                    Dest = selectResultAddress(Dest, Builder);
                    Builder.CreateAlignedStore(Result, Dest.Address, Dest.GuaranteedAlign);
                }
                return Result;
            }
            if (Target->Kind == SliceLength)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 1U || Session.typeTable().get(Expr.OrderedEvalArgs.front()->type()).Kind != hir::SemTypeKind::Slice, failExpression(Expr, "slice length requires one slice"));
                auto* Slice = emitRvalue(Expr.OrderedEvalArgs.front(), Builder);
                INK_RETURN_IF(!Slice, ExpressionStatus::Failed);
                auto* Length = Builder.CreateExtractValue(Slice, 1U, "slice.length");
                if (Dest.Address)
                {
                    Builder.CreateAlignedStore(Length, Dest.Address, Dest.GuaranteedAlign);
                }
                return Length;
            }
            if (Target->Kind == SliceFromRawParts || Target->Kind == MutSliceFromRawParts)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "fromRawParts requires data pointer and count"));
                auto* DataPtr = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                auto* Count = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!DataPtr || !Count, ExpressionStatus::Failed);
                auto* SliceTy = Abi.lowerStorageType(Expr.type());
                INK_RETURN_IF(!SliceTy, failExpression(Expr, "failed to lower slice storage type"));
                llvm::Value* SliceVal = llvm::PoisonValue::get(SliceTy);
                SliceVal = Builder.CreateInsertValue(SliceVal, DataPtr, 0U, "slice.data");
                SliceVal = Builder.CreateInsertValue(SliceVal, Count, 1U, "slice.count");
                if (Dest.Address)
                {
                    Dest = selectResultAddress(Dest, Builder);
                    Builder.CreateAlignedStore(SliceVal, Dest.Address, Dest.GuaranteedAlign);
                }
                return SliceVal;
            }
            if (Target->Kind == PtrByteOffset)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "byteOffset requires pointer and offset"));
                auto* Base = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                auto* Offset = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!Base || !Offset, ExpressionStatus::Failed);
                auto* Res = Builder.CreateGEP(Builder.getInt8Ty(), Base, Offset, "ptr.boff");
                if (Dest.Address)
                {
                    Builder.CreateAlignedStore(Res, Dest.Address, Dest.GuaranteedAlign);
                }
                return Res;
            }
            if (Target->Kind == PtrAlignUp)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "alignUp requires pointer and align"));
                auto* Base = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                auto* Align = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!Base || !Align, ExpressionStatus::Failed);
                auto* USizeTy = Abi.pointerSizedIntType();
                auto* Addr = Builder.CreatePtrToInt(Base, USizeTy, "ptr.addr");
                auto* One = llvm::ConstantInt::get(USizeTy, 1U);
                auto* Mask = Builder.CreateSub(Align, One, "align.mask");
                auto* Delta = Builder.CreateAnd(Builder.CreateNeg(Addr), Mask, "align.delta");
                auto* Res = Builder.CreateGEP(Builder.getInt8Ty(), Base, Delta, "ptr.alignup");
                if (Dest.Address)
                {
                    Builder.CreateAlignedStore(Res, Dest.Address, Dest.GuaranteedAlign);
                }
                return Res;
            }
            if (Target->Kind == IndexUnchecked)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "indexUnchecked requires slice and index"));
                auto* SliceVal = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                auto* IdxVal = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!SliceVal || !IdxVal, ExpressionStatus::Failed);
                const auto& SliceInfo = Session.typeTable().get(Expr.OrderedEvalArgs[0]->type());
                auto* ElemTy = Abi.lowerStorageType(SliceInfo.ElementType);
                INK_RETURN_IF(!ElemTy || !ElemTy->isSized(), failExpression(Expr, "unsized element in indexUnchecked"));
                auto* DataPtr = Builder.CreateExtractValue(SliceVal, 0U, "slice.data");
                auto* ElemPtr = Builder.CreateInBoundsGEP(ElemTy, DataPtr, IdxVal, "unchecked.ptr");
                if (Dest.Address)
                {
                    Builder.CreateAlignedStore(ElemPtr, Dest.Address, Dest.GuaranteedAlign);
                }
                return ElemPtr;
            }
            if (Target->Kind == Swap)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "swap requires two references"));
                auto* PtrA = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                auto* PtrB = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!PtrA || !PtrB, ExpressionStatus::Failed);
                const auto* SwapLayout = Session.layoutTable().findLayout(Target->TargetType);
                if (SwapLayout && SwapLayout->ByteSize > 0U)
                {
                    auto* StorageTy = Abi.lowerStorageType(Target->TargetType);
                    INK_RETURN_IF(!StorageTy || !StorageTy->isSized(), failExpression(Expr, "unsized swap target"));
                    const auto Align = alignmentOfType(Target->TargetType);
                    auto* Same = Builder.CreateICmpEQ(PtrA, PtrB, "swap.same");
                    auto* DoSwapBB = llvm::BasicBlock::Create(Abi.llvmContext(), "swap.do", ActiveFunction);
                    auto* DoneBB = llvm::BasicBlock::Create(Abi.llvmContext(), "swap.done", ActiveFunction);
                    Builder.CreateCondBr(Same, DoneBB, DoSwapBB);
                    Builder.SetInsertPoint(DoSwapBB);
                    const auto Tmp = temporaryStorage(Target->TargetType, "swap.tmp");
                    Builder.CreateMemCpy(Tmp.Address, Tmp.GuaranteedAlign, PtrA, Align, SwapLayout->ByteSize);
                    Builder.CreateMemCpy(PtrA, Align, PtrB, Align, SwapLayout->ByteSize);
                    Builder.CreateMemCpy(PtrB, Align, Tmp.Address, Tmp.GuaranteedAlign, SwapLayout->ByteSize);
                    Builder.CreateBr(DoneBB);
                    Builder.SetInsertPoint(DoneBB);
                }
                return ExpressionStatus::Void;
            }
            if (Target->Kind == CharFromU32)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 1U, failExpression(Expr, "charFromU32 requires code point"));
                auto* Code = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                INK_RETURN_IF(!Code, ExpressionStatus::Failed);
                auto& Ctx = Abi.llvmContext();
                auto* I32Ty = llvm::Type::getInt32Ty(Ctx);
                auto* InRange = Builder.CreateICmpULE(Code, llvm::ConstantInt::get(I32Ty, 0x10FFFFU));
                auto* NotSurr = Builder.CreateOr(Builder.CreateICmpULT(Code, llvm::ConstantInt::get(I32Ty, 0xD800U)), Builder.CreateICmpUGT(Code, llvm::ConstantInt::get(I32Ty, 0xDFFFU)));
                auto* Valid = Builder.CreateAnd(InRange, NotSurr, "char.valid");
                return emitOptionalResult(Expr, Code, Valid, Dest, Builder);
            }
            if (Target->Kind == DefaultInitElement)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 1U || !Target->ElementInit, failExpression(Expr, "defaultInitElement requires target ptr and init expr"));
                auto* DstPtr = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                INK_RETURN_IF(!DstPtr, ExpressionStatus::Failed);
                const ResultAddress DstAddr{DstPtr, alignmentOfType(Target->TargetType)};
                INK_RETURN_IF(!emitInto(Target->ElementInit, DstAddr, Builder), ExpressionStatus::Failed);
                return ExpressionStatus::Void;
            }
            if (Target->Kind == CopyInitElement)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "copyInitElement requires target ptr and source ref"));
                auto* DstPtr = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                auto* SrcPtr = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!DstPtr || !SrcPtr, ExpressionStatus::Failed);
                const auto Align = alignmentOfType(Target->TargetType);
                INK_RETURN_IF(!emitCopy(Target->TargetType, {SrcPtr, Align}, {DstPtr, Align}, Builder), ExpressionStatus::Failed);
                return ExpressionStatus::Void;
            }
            if (Target->Kind == FloatToString)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 1U, failExpression(Expr, "floatToString requires one argument"));
                const auto ArgType = Expr.OrderedEvalArgs[0]->type();
                const auto& ArgInfo = Session.typeTable().get(ArgType);
                auto* Val = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                INK_RETURN_IF(!Val, ExpressionStatus::Failed);
                const auto StrAlign = alignmentOfType(Expr.type());
                auto* StrTy = Abi.lowerStorageType(Expr.type());
                INK_RETURN_IF(!StrTy, failExpression(Expr, "failed to lower string storage type"));
                const ResultAddress OutSlot = Dest.Address ? selectResultAddress(Dest, Builder) : temporaryStorage(Expr.type(), "str.fmt");
                if (ArgInfo.Kind == hir::SemTypeKind::Float32 || ArgInfo.Kind == hir::SemTypeKind::Float64)
                {
                    auto* Helper = getOrDeclareRuntime(ArgInfo.Kind == hir::SemTypeKind::Float32 ? hir::runtime::F32ToString : hir::runtime::F64ToString);
                    INK_RETURN_IF(!Helper, ExpressionStatus::Failed);
                    Builder.CreateCall(Helper, {OutSlot.Address, Val});
                }
                else if (ArgInfo.Kind == hir::SemTypeKind::Char)
                {
                    auto& Ctx = Abi.llvmContext();
                    auto* I8Ty = llvm::Type::getInt8Ty(Ctx);
                    auto* I32Ty = llvm::Type::getInt32Ty(Ctx);
                    auto* Width = Abi.pointerSizedIntType();
                    auto* Alloc = getOrDeclareRuntime(hir::runtime::HeapAlloc);
                    INK_RETURN_IF(!Alloc, ExpressionStatus::Failed);
                    auto* Len1 = Builder.CreateICmpULE(Val, llvm::ConstantInt::get(I32Ty, 0x7FU));
                    auto* Len2 = Builder.CreateICmpULE(Val, llvm::ConstantInt::get(I32Ty, 0x7FFU));
                    auto* Len3 = Builder.CreateICmpULE(Val, llvm::ConstantInt::get(I32Ty, 0xFFFFU));
                    auto* ByteLen = Builder.CreateSelect(Len1, llvm::ConstantInt::get(Width, 1U), Builder.CreateSelect(Len2, llvm::ConstantInt::get(Width, 2U), Builder.CreateSelect(Len3, llvm::ConstantInt::get(Width, 3U), llvm::ConstantInt::get(Width, 4U))));
                    auto* AllocBytes = Builder.CreateAdd(ByteLen, llvm::ConstantInt::get(Width, 1U));
                    auto* Buf = Builder.CreateCall(Alloc, {AllocBytes, llvm::ConstantInt::get(Width, 1U)}, "char.utf8");
                    emitTrapIf(Builder.CreateIsNull(Buf), hir::HirTrapKind::OutOfMemory, "char.oom", "char.ready", Builder);
                    auto* B1BB = llvm::BasicBlock::Create(Ctx, "utf8.1", ActiveFunction);
                    auto* Check2BB = llvm::BasicBlock::Create(Ctx, "utf8.chk2", ActiveFunction);
                    auto* B2BB = llvm::BasicBlock::Create(Ctx, "utf8.2", ActiveFunction);
                    auto* Check3BB = llvm::BasicBlock::Create(Ctx, "utf8.chk3", ActiveFunction);
                    auto* B3BB = llvm::BasicBlock::Create(Ctx, "utf8.3", ActiveFunction);
                    auto* B4BB = llvm::BasicBlock::Create(Ctx, "utf8.4", ActiveFunction);
                    auto* DoneBB = llvm::BasicBlock::Create(Ctx, "utf8.done", ActiveFunction);
                    const auto StoreByte = [&](std::uint64_t Offset, llvm::Value* ByteVal)
                    {
                        auto* P = Offset == 0U ? Buf : Builder.CreateConstInBoundsGEP1_64(I8Ty, Buf, Offset);
                        Builder.CreateAlignedStore(ByteVal, P, llvm::Align(1U));
                    };
                    const auto Low6 = [&](unsigned Shift, std::uint8_t Tag)
                    {
                        auto* Sh = Shift == 0U ? Val : Builder.CreateLShr(Val, llvm::ConstantInt::get(I32Ty, Shift));
                        return Builder.CreateOr(Builder.CreateTrunc(Builder.CreateAnd(Sh, llvm::ConstantInt::get(I32Ty, 0x3FU)), I8Ty), llvm::ConstantInt::get(I8Ty, Tag));
                    };
                    Builder.CreateCondBr(Len1, B1BB, Check2BB);
                    Builder.SetInsertPoint(B1BB);
                    StoreByte(0U, Builder.CreateTrunc(Val, I8Ty));
                    StoreByte(1U, llvm::ConstantInt::get(I8Ty, 0U));
                    Builder.CreateBr(DoneBB);
                    Builder.SetInsertPoint(Check2BB);
                    Builder.CreateCondBr(Len2, B2BB, Check3BB);
                    Builder.SetInsertPoint(B2BB);
                    StoreByte(0U, Builder.CreateOr(Builder.CreateTrunc(Builder.CreateLShr(Val, llvm::ConstantInt::get(I32Ty, 6U)), I8Ty), llvm::ConstantInt::get(I8Ty, 0xC0U)));
                    StoreByte(1U, Low6(0U, 0x80U));
                    StoreByte(2U, llvm::ConstantInt::get(I8Ty, 0U));
                    Builder.CreateBr(DoneBB);
                    Builder.SetInsertPoint(Check3BB);
                    Builder.CreateCondBr(Len3, B3BB, B4BB);
                    Builder.SetInsertPoint(B3BB);
                    StoreByte(0U, Builder.CreateOr(Builder.CreateTrunc(Builder.CreateLShr(Val, llvm::ConstantInt::get(I32Ty, 12U)), I8Ty), llvm::ConstantInt::get(I8Ty, 0xE0U)));
                    StoreByte(1U, Low6(6U, 0x80U));
                    StoreByte(2U, Low6(0U, 0x80U));
                    StoreByte(3U, llvm::ConstantInt::get(I8Ty, 0U));
                    Builder.CreateBr(DoneBB);
                    Builder.SetInsertPoint(B4BB);
                    StoreByte(0U, Builder.CreateOr(Builder.CreateTrunc(Builder.CreateLShr(Val, llvm::ConstantInt::get(I32Ty, 18U)), I8Ty), llvm::ConstantInt::get(I8Ty, 0xF0U)));
                    StoreByte(1U, Low6(12U, 0x80U));
                    StoreByte(2U, Low6(6U, 0x80U));
                    StoreByte(3U, Low6(0U, 0x80U));
                    StoreByte(4U, llvm::ConstantInt::get(I8Ty, 0U));
                    Builder.CreateBr(DoneBB);
                    Builder.SetInsertPoint(DoneBB);
                    llvm::Value* StrVal = llvm::PoisonValue::get(StrTy);
                    StrVal = Builder.CreateInsertValue(StrVal, Buf, 0U);
                    StrVal = Builder.CreateInsertValue(StrVal, ByteLen, 1U);
                    Builder.CreateAlignedStore(StrVal, OutSlot.Address, StrAlign);
                }
                else
                {
                    return failExpression(Expr, "unsupported floatToString argument type");
                }
                return Builder.CreateAlignedLoad(StrTy, OutSlot.Address, StrAlign, "str.fmt.val");
            }
            INK_RETURN_IF(Target->Kind == RuntimeReflectOp, emitRuntimeReflectOp(Expr, *Target, Dest, Builder));
            INK_RETURN_IF(Target->Kind == RawAlloc || Target->Kind == RawFree || Target->Kind == RawAllocArray || Target->Kind == RawFreeArray, emitBuffer(Expr, *Target, Dest, Builder));
            if (Target->Kind == TakeBufferElement)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "takeBufferElement requires buffer slice and index"));
                const auto* ElemLayout = Session.layoutTable().findLayout(Target->TargetType);
                auto* ElemTy = Abi.lowerStorageType(Target->TargetType);
                INK_RETURN_IF(!ElemLayout || !ElemTy || !ElemTy->isSized(), failExpression(Expr, "invalid takeBufferElement target type"));
                auto* SliceVal = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                auto* IdxVal = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!SliceVal || !IdxVal, ExpressionStatus::Failed);
                auto* DataPtr = Builder.CreateExtractValue(SliceVal, 0U, "take.buf.data");
                auto* LenVal = Builder.CreateExtractValue(SliceVal, 1U, "take.buf.len");
                emitTrapIf(Builder.CreateICmpUGE(IdxVal, LenVal), hir::HirTrapKind::BoundsCheck, "take.oob", "take.inbounds", Builder);
                auto* Width = Abi.pointerSizedIntType();
                auto* ByteOff = Builder.CreateMul(IdxVal, llvm::ConstantInt::get(Width, ElemLayout->ByteSize), "take.off");
                auto* SrcPtr = Builder.CreateGEP(Builder.getInt8Ty(), DataPtr, ByteOff, "take.src");
                const auto ElemAlign = alignmentOfType(Target->TargetType);
                if (Dest.Address)
                {
                    const ResultAddress DstAddr = selectResultAddress(Dest, Builder);
                    if (ElemLayout->ByteSize > 0U)
                    {
                        Builder.CreateMemCpy(DstAddr.Address, DstAddr.GuaranteedAlign, SrcPtr, ElemAlign, ElemLayout->ByteSize);
                    }
                    return Builder.CreateAlignedLoad(ElemTy, DstAddr.Address, DstAddr.GuaranteedAlign, "take.val");
                }
                return Builder.CreateAlignedLoad(ElemTy, SrcPtr, ElemAlign, "take.val");
            }
            if (Target->Kind == MutexOp)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "mutexOp requires op and raw mutex pointer"));
                auto* OpVal = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                auto* RawPtr = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!OpVal || !RawPtr, ExpressionStatus::Failed);
                auto& Ctx = Abi.llvmContext();
                auto* I8Ty = llvm::Type::getInt8Ty(Ctx);
                auto* InitFn = getOrDeclareRuntime(hir::runtime::MutexInit);
                auto* DestroyFn = getOrDeclareRuntime(hir::runtime::MutexDestroy);
                auto* LockFn = getOrDeclareRuntime(hir::runtime::MutexLock);
                auto* TryLockFn = getOrDeclareRuntime(hir::runtime::MutexTryLock);
                auto* UnlockFn = getOrDeclareRuntime(hir::runtime::MutexUnlock);
                INK_RETURN_IF(!InitFn || !DestroyFn || !LockFn || !TryLockFn || !UnlockFn, ExpressionStatus::Failed);

                auto* DoneBB = llvm::BasicBlock::Create(Ctx, "mutex.done", ActiveFunction);
                auto* BadBB = llvm::BasicBlock::Create(Ctx, "mutex.bad", ActiveFunction);
                auto* InitBB = llvm::BasicBlock::Create(Ctx, "mutex.init", ActiveFunction);
                auto* DestroyBB = llvm::BasicBlock::Create(Ctx, "mutex.destroy", ActiveFunction);
                auto* LockBB = llvm::BasicBlock::Create(Ctx, "mutex.lock", ActiveFunction);
                auto* TryLockBB = llvm::BasicBlock::Create(Ctx, "mutex.trylock", ActiveFunction);
                auto* UnlockBB = llvm::BasicBlock::Create(Ctx, "mutex.unlock", ActiveFunction);
                auto* Sw = Builder.CreateSwitch(OpVal, BadBB, 5U);
                auto* OpTy = llvm::cast<llvm::IntegerType>(OpVal->getType());
                Sw->addCase(llvm::ConstantInt::get(OpTy, 0U), InitBB);
                Sw->addCase(llvm::ConstantInt::get(OpTy, 1U), DestroyBB);
                Sw->addCase(llvm::ConstantInt::get(OpTy, 2U), LockBB);
                Sw->addCase(llvm::ConstantInt::get(OpTy, 3U), TryLockBB);
                Sw->addCase(llvm::ConstantInt::get(OpTy, 4U), UnlockBB);

                Builder.SetInsertPoint(BadBB);
                Builder.CreateUnreachable();

                Builder.SetInsertPoint(InitBB);
                Builder.CreateCall(InitFn, {RawPtr});
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(DestroyBB);
                Builder.CreateCall(DestroyFn, {RawPtr});
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(LockBB);
                Builder.CreateCall(LockFn, {RawPtr});
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(TryLockBB);
                auto* GotLock = Builder.CreateCall(TryLockFn, {RawPtr}, "mutex.got");
                llvm::Value* GotI8 = GotLock->getType()->isIntegerTy(1U) ? Builder.CreateZExt(GotLock, I8Ty) : Builder.CreateTruncOrBitCast(GotLock, I8Ty);
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(UnlockBB);
                Builder.CreateCall(UnlockFn, {RawPtr});
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(DoneBB);
                auto* Phi = Builder.CreatePHI(I8Ty, 5U, "mutex.res");
                auto* FalseVal = llvm::ConstantInt::get(I8Ty, 0U);
                Phi->addIncoming(FalseVal, InitBB);
                Phi->addIncoming(FalseVal, DestroyBB);
                Phi->addIncoming(FalseVal, LockBB);
                Phi->addIncoming(GotI8, TryLockBB);
                Phi->addIncoming(FalseVal, UnlockBB);
                if (Dest.Address)
                {
                    Builder.CreateAlignedStore(Phi, Dest.Address, Dest.GuaranteedAlign);
                }
                return Phi;
            }
            if (Target->Kind == AtomicOp)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 6U, failExpression(Expr, "atomicOp requires 6 arguments"));
                auto* OpVal = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                auto* RawPtr = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                auto* ValA = emitRvalue(Expr.OrderedEvalArgs[2], Builder);
                auto* ValB = emitRvalue(Expr.OrderedEvalArgs[3], Builder);
                auto* Ord1Val = emitRvalue(Expr.OrderedEvalArgs[4], Builder);
                auto* Ord2Val = emitRvalue(Expr.OrderedEvalArgs[5], Builder);
                INK_RETURN_IF(!OpVal || !RawPtr || !ValA || !ValB || !Ord1Val || !Ord2Val, ExpressionStatus::Failed);
                auto& Ctx = Abi.llvmContext();
                auto* I8Ty = llvm::Type::getInt8Ty(Ctx);
                auto* ElemTy = Abi.lowerStorageType(Target->TargetType);
                auto* RetTy = Abi.lowerStorageType(Expr.type());
                INK_RETURN_IF(!ElemTy || !ElemTy->isIntegerTy() || !RetTy, failExpression(Expr, "atomicOp requires integer or bool element type"));
                const auto ElemAlign = alignmentOfType(Target->TargetType);
                const auto ToOrdering = [](std::uint32_t Ord) -> llvm::AtomicOrdering
                {
                    switch (Ord)
                    {
                    case 0U:
                        return llvm::AtomicOrdering::Monotonic;
                    case 1U:
                    case 2U:
                        return llvm::AtomicOrdering::Acquire;
                    case 3U:
                        return llvm::AtomicOrdering::Release;
                    case 4U:
                        return llvm::AtomicOrdering::AcquireRelease;
                    case 5U:
                        return llvm::AtomicOrdering::SequentiallyConsistent;
                    default:
                        return llvm::AtomicOrdering::SequentiallyConsistent;
                    }
                };
                const auto* RetLayout = Session.layoutTable().findLayout(Expr.type());
                INK_RETURN_IF(!RetLayout || RetLayout->Fields.size() != 2U, failExpression(Expr, "atomicOp result must be tuple[bool, T]"));
                const auto StorePair = [&](llvm::Value* OkI8, llvm::Value* ElemVal, const ResultAddress& OutSlot)
                {
                    const auto OkOff = RetLayout->Fields[0].ByteOffset;
                    const auto ValOff = RetLayout->Fields[1].ByteOffset;
                    auto* OkPtr = OkOff == 0U ? OutSlot.Address : Builder.CreateConstInBoundsGEP1_64(I8Ty, OutSlot.Address, OkOff);
                    auto* ValPtr = ValOff == 0U ? OutSlot.Address : Builder.CreateConstInBoundsGEP1_64(I8Ty, OutSlot.Address, ValOff);
                    Builder.CreateAlignedStore(OkI8, OkPtr, llvm::Align(1U));
                    Builder.CreateAlignedStore(ElemVal, ValPtr, ElemAlign);
                };
                auto* ZeroOk = llvm::ConstantInt::get(I8Ty, 0U);
                auto* ZeroElem = llvm::Constant::getNullValue(ElemTy);
                auto* EntryBB = Builder.GetInsertBlock();
                auto* DoneBB = llvm::BasicBlock::Create(Ctx, "atomic.done", ActiveFunction);
                auto* BadBB = llvm::BasicBlock::Create(Ctx, "atomic.bad", ActiveFunction);
                Builder.SetInsertPoint(BadBB);
                Builder.CreateUnreachable();

                // Build dispatch blocks for Load (0), Store (1), Swap (2), CompareExchange (3), Fence (9).
                auto* LoadBB = llvm::BasicBlock::Create(Ctx, "atomic.load", ActiveFunction);
                auto* StoreBB = llvm::BasicBlock::Create(Ctx, "atomic.store", ActiveFunction);
                auto* SwapBB = llvm::BasicBlock::Create(Ctx, "atomic.swap", ActiveFunction);
                auto* CasBB = llvm::BasicBlock::Create(Ctx, "atomic.cas", ActiveFunction);
                auto* FenceBB = llvm::BasicBlock::Create(Ctx, "atomic.fence", ActiveFunction);
                auto* DoneOkPhi = llvm::PHINode::Create(I8Ty, 5U, "atomic.ok", DoneBB);
                auto* DoneValPhi = llvm::PHINode::Create(ElemTy, 5U, "atomic.val", DoneBB);

                auto* OpTy = llvm::cast<llvm::IntegerType>(OpVal->getType());
                auto* OrdTy = llvm::cast<llvm::IntegerType>(Ord1Val->getType());
                Builder.SetInsertPoint(EntryBB);
                auto* Sw = Builder.CreateSwitch(OpVal, BadBB, 5U);
                Sw->addCase(llvm::ConstantInt::get(OpTy, 0U), LoadBB);
                Sw->addCase(llvm::ConstantInt::get(OpTy, 1U), StoreBB);
                Sw->addCase(llvm::ConstantInt::get(OpTy, 2U), SwapBB);
                Sw->addCase(llvm::ConstantInt::get(OpTy, 3U), CasBB);
                Sw->addCase(llvm::ConstantInt::get(OpTy, 9U), FenceBB);

                // Load: legal orderings 0 (Relaxed), 1 (Consume->Acquire), 2 (Acquire), 5 (SeqCst).
                {
                    Builder.SetInsertPoint(LoadBB);
                    auto* LDone = llvm::BasicBlock::Create(Ctx, "atomic.load.done", ActiveFunction);
                    auto* LPhi = llvm::PHINode::Create(ElemTy, 4U, "atomic.load.v", LDone);
                    auto* LSw = Builder.CreateSwitch(Ord1Val, BadBB, 4U);
                    for (const std::uint32_t Code : {0U, 1U, 2U, 5U})
                    {
                        auto* CaseBB = llvm::BasicBlock::Create(Ctx, "atomic.load.o", ActiveFunction);
                        LSw->addCase(llvm::ConstantInt::get(OrdTy, Code), CaseBB);
                        Builder.SetInsertPoint(CaseBB);
                        auto* Ld = Builder.CreateLoad(ElemTy, RawPtr, "atomic.ld");
                        Ld->setAtomic(ToOrdering(Code));
                        Ld->setAlignment(ElemAlign);
                        LPhi->addIncoming(Ld, CaseBB);
                        Builder.CreateBr(LDone);
                    }
                    Builder.SetInsertPoint(LDone);
                    DoneOkPhi->addIncoming(ZeroOk, LDone);
                    DoneValPhi->addIncoming(LPhi, LDone);
                    Builder.CreateBr(DoneBB);
                }
                // Store: legal orderings 0 (Relaxed), 3 (Release), 5 (SeqCst).
                {
                    Builder.SetInsertPoint(StoreBB);
                    auto* SDone = llvm::BasicBlock::Create(Ctx, "atomic.store.done", ActiveFunction);
                    auto* SSw = Builder.CreateSwitch(Ord1Val, BadBB, 3U);
                    for (const std::uint32_t Code : {0U, 3U, 5U})
                    {
                        auto* CaseBB = llvm::BasicBlock::Create(Ctx, "atomic.store.o", ActiveFunction);
                        SSw->addCase(llvm::ConstantInt::get(OrdTy, Code), CaseBB);
                        Builder.SetInsertPoint(CaseBB);
                        auto* St = Builder.CreateStore(ValA, RawPtr);
                        St->setAtomic(ToOrdering(Code));
                        St->setAlignment(ElemAlign);
                        Builder.CreateBr(SDone);
                    }
                    Builder.SetInsertPoint(SDone);
                    DoneOkPhi->addIncoming(ZeroOk, SDone);
                    DoneValPhi->addIncoming(ZeroElem, SDone);
                    Builder.CreateBr(DoneBB);
                }
                // Swap (exchange): all orderings 0..5.
                {
                    Builder.SetInsertPoint(SwapBB);
                    auto* XDone = llvm::BasicBlock::Create(Ctx, "atomic.xchg.done", ActiveFunction);
                    auto* XPhi = llvm::PHINode::Create(ElemTy, 6U, "atomic.xchg.v", XDone);
                    auto* XSw = Builder.CreateSwitch(Ord1Val, BadBB, 6U);
                    for (std::uint32_t Code = 0U; Code <= 5U; ++Code)
                    {
                        auto* CaseBB = llvm::BasicBlock::Create(Ctx, "atomic.xchg.o", ActiveFunction);
                        XSw->addCase(llvm::ConstantInt::get(OrdTy, Code), CaseBB);
                        Builder.SetInsertPoint(CaseBB);
                        auto* Rmw = Builder.CreateAtomicRMW(llvm::AtomicRMWInst::Xchg, RawPtr, ValA, ElemAlign, ToOrdering(Code));
                        XPhi->addIncoming(Rmw, CaseBB);
                        Builder.CreateBr(XDone);
                    }
                    Builder.SetInsertPoint(XDone);
                    DoneOkPhi->addIncoming(ZeroOk, XDone);
                    DoneValPhi->addIncoming(XPhi, XDone);
                    Builder.CreateBr(DoneBB);
                }
                // CompareExchange: success in 0..5, failure in {0, 1, 2, 5}.
                {
                    Builder.SetInsertPoint(CasBB);
                    auto* CDone = llvm::BasicBlock::Create(Ctx, "atomic.cas.done", ActiveFunction);
                    auto* COkPhi = llvm::PHINode::Create(I8Ty, 24U, "atomic.cas.ok", CDone);
                    auto* CValPhi = llvm::PHINode::Create(ElemTy, 24U, "atomic.cas.v", CDone);
                    auto* KeyTy = llvm::Type::getInt32Ty(Ctx);
                    auto* Ord1Ext = Builder.CreateZExt(Ord1Val, KeyTy);
                    auto* Ord2Ext = Builder.CreateZExt(Ord2Val, KeyTy);
                    auto* Combined = Builder.CreateOr(Builder.CreateShl(Ord1Ext, llvm::ConstantInt::get(KeyTy, 4U)), Ord2Ext, "atomic.cas.ord");
                    auto* CSw = Builder.CreateSwitch(Combined, BadBB, 24U);
                    for (std::uint32_t SCode = 0U; SCode <= 5U; ++SCode)
                    {
                        for (const std::uint32_t FCode : {0U, 1U, 2U, 5U})
                        {
                            auto* CaseBB = llvm::BasicBlock::Create(Ctx, "atomic.cas.o", ActiveFunction);
                            CSw->addCase(llvm::ConstantInt::get(KeyTy, (SCode << 4U) | FCode), CaseBB);
                            Builder.SetInsertPoint(CaseBB);
                            auto* Cas = Builder.CreateAtomicCmpXchg(RawPtr, ValA, ValB, ElemAlign, ToOrdering(SCode), ToOrdering(FCode));
                            auto* OldVal = Builder.CreateExtractValue(Cas, 0U);
                            auto* OkBit = Builder.CreateExtractValue(Cas, 1U);
                            COkPhi->addIncoming(Builder.CreateZExt(OkBit, I8Ty), CaseBB);
                            CValPhi->addIncoming(OldVal, CaseBB);
                            Builder.CreateBr(CDone);
                        }
                    }
                    Builder.SetInsertPoint(CDone);
                    DoneOkPhi->addIncoming(COkPhi, CDone);
                    DoneValPhi->addIncoming(CValPhi, CDone);
                    Builder.CreateBr(DoneBB);
                }
                // Fence: 0 (Relaxed -> no instruction), 1..5 -> fence.
                {
                    Builder.SetInsertPoint(FenceBB);
                    auto* FDone = llvm::BasicBlock::Create(Ctx, "atomic.fence.done", ActiveFunction);
                    auto* FSw = Builder.CreateSwitch(Ord1Val, BadBB, 6U);
                    for (std::uint32_t Code = 0U; Code <= 5U; ++Code)
                    {
                        auto* CaseBB = llvm::BasicBlock::Create(Ctx, "atomic.fence.o", ActiveFunction);
                        FSw->addCase(llvm::ConstantInt::get(OrdTy, Code), CaseBB);
                        Builder.SetInsertPoint(CaseBB);
                        if (Code != 0U)
                        {
                            Builder.CreateFence(ToOrdering(Code));
                        }
                        Builder.CreateBr(FDone);
                    }
                    Builder.SetInsertPoint(FDone);
                    DoneOkPhi->addIncoming(ZeroOk, FDone);
                    DoneValPhi->addIncoming(ZeroElem, FDone);
                    Builder.CreateBr(DoneBB);
                }

                Builder.SetInsertPoint(DoneBB);
                const ResultAddress OutSlot = Dest.Address ? selectResultAddress(Dest, Builder) : temporaryStorage(Expr.type(), "atomic.pair");
                StorePair(DoneOkPhi, DoneValPhi, OutSlot);
                return Builder.CreateAlignedLoad(RetTy, OutSlot.Address, OutSlot.GuaranteedAlign, "atomic.pair.val");
            }
        }
        return emitCallPayload(Expr, &Expr, {}, Dest, Builder);
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitCallPayload(const hir::HirCallPayload& Expr, const hir::HirExpr* Site, ResultAddress Receiver, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        const auto Invalid = [&](const char* Reason) -> ExpressionResult
        {
            INK_RETURN_IF(Site, failExpression(*Site, Reason));
            fail(ActiveBody ? ActiveBody->Source : core::SourceId{}, ActiveBody ? ActiveBody->Span : core::SourceRange{}, Reason);
            return ExpressionStatus::Failed;
        };
        llvm::Value* CalleeVal = nullptr;
        hir::SemFuncSig CallSig;
        bool IsNoReturn = Expr.IsNoReturn;

        const auto* Indirect = Expr.indirectTarget();
        const auto* Virtual = Expr.virtualTarget();
        const bool IsInterfaceVirtual = Virtual != nullptr && Virtual->InterfaceType.has_value();
        const bool IsClassVirtual = Virtual != nullptr && !Virtual->InterfaceType.has_value();
        const bool IsIndirectTwoSlot = Indirect != nullptr && !Indirect->isSingleSlot();
        bool IsDirectClosureCall = false;
        llvm::Value* SavedInterfaceDataPtr = nullptr;
        llvm::Value* SavedInterfaceStaticTable = nullptr;
        ResultAddress SavedTwoSlotCalleeAddr;
        llvm::Value* SavedTwoSlotTakeFn = nullptr;
        bool DropTempTwoSlotCallee = false;
        llvm::Value* SavedDirectClosureEnvPtr = nullptr;

        if (const auto* Direct = Expr.directTarget())
        {
            const sema::SemFunctionDetail* FnDetail = Session.findFunctionDetail(Direct->Callee, Direct->Instance);
            INK_RETURN_IF(FnDetail == nullptr, Invalid("missing function detail for direct call target"));
            const auto* CalleeHdr = Session.findLoadedDeclHeader(Direct->Callee);
            IsDirectClosureCall = CalleeHdr && CalleeHdr->Kind == sema::SemDeclKind::Closure;
            CallSig = FnDetail->Signature.CanonicalSig;
            IsNoReturn |= FnDetail->IsNoReturn;
            auto* Target = getOrDeclareFunction(Direct->Callee, Direct->Instance, CallSig, sema::MachineLinkageKind::ExternalDecl, FnDetail->WrapLayerDepth, FnDetail->SynthTag, IsDirectClosureCall);
            INK_RETURN_IF(!Target, Invalid("cannot resolve direct call target declaration"));
            IsNoReturn |= Target->doesNotReturn();
            CalleeVal = Target;
        }
        else if (IsClassVirtual)
        {
            INK_RETURN_IF(!Virtual->Receiver, Invalid("missing virtual call receiver"));
            const auto& RecvTy = Session.typeTable().get(Virtual->Receiver->type());
            const hir::TypeId StaticClass = RecvTy.Kind == hir::SemTypeKind::Reference ? RecvTy.ElementType : Virtual->Receiver->type();
            const auto* VTable = Session.layoutTable().findClassVTable(StaticClass);
            INK_RETURN_IF(!VTable || Virtual->SlotIndex >= VTable->MethodSlots.size(), Invalid("invalid class virtual slot index"));
            const auto SlotMethod = VTable->MethodSlots[Virtual->SlotIndex];
            const auto* FnDetail = Session.findFunctionDetail(SlotMethod.MethodDef, SlotMethod.InstanceKey);
            INK_RETURN_IF(!FnDetail, Invalid("missing function detail for class virtual slot"));
            CallSig = FnDetail->Signature.CanonicalSig;
            IsNoReturn |= FnDetail->IsNoReturn;
        }
        else if (IsInterfaceVirtual)
        {
            INK_RETURN_IF(!Virtual->Receiver, Invalid("missing interface virtual call receiver"));
            const hir::TypeId IfaceType = *Virtual->InterfaceType;
            const auto* Hier = Session.findNominalHierarchy(IfaceType);
            const auto BindIt = Hier ? Hier->InterfaceBindings.find(IfaceType) : decltype(Hier->InterfaceBindings.end()){};
            INK_RETURN_IF(!Hier || BindIt == Hier->InterfaceBindings.end() || Virtual->SlotIndex >= BindIt->second.size(), Invalid("invalid interface virtual slot index"));
            const auto Method = BindIt->second[Virtual->SlotIndex].Requirement.method(Session.typeTable());
            const auto* FnDetail = Session.findFunctionDetail(Method.MethodDef, Method.InstanceKey);
            INK_RETURN_IF(!FnDetail, Invalid("missing function detail for interface virtual slot"));
            CallSig = FnDetail->Signature.CanonicalSig;
            IsNoReturn |= FnDetail->IsNoReturn;
        }
        else if (Indirect && Indirect->isSingleSlot())
        {
            const auto CalleeRes = emitExpression(Indirect->Callee, Builder);
            INK_RETURN_IF(CalleeRes.Status == ExpressionStatus::Terminated, CalleeRes);
            INK_RETURN_IF(!CalleeRes.Value, Invalid("invalid indirect call callee expression"));
            CalleeVal = CalleeRes.Value;
            const hir::SemType& FnTyInfo = Session.typeTable().get(Indirect->Callee->type());
            INK_RETURN_IF(FnTyInfo.Kind != hir::SemTypeKind::Function || FnTyInfo.FuncSig == nullptr || !hir::isSingleSlotFunction(*FnTyInfo.FuncSig) || !CalleeVal->getType()->isPointerTy(), Invalid("indirect call callee must be a single-slot function pointer"));
            CallSig = *FnTyInfo.FuncSig;
        }
        else if (IsIndirectTwoSlot)
        {
            INK_RETURN_IF(!Indirect->Callee, Invalid("missing two-slot function callee"));
            const hir::SemType& FnTyInfo = Session.typeTable().get(Indirect->Callee->type());
            INK_RETURN_IF(FnTyInfo.Kind != hir::SemTypeKind::Function || FnTyInfo.FuncSig == nullptr || hir::isSingleSlotFunction(*FnTyInfo.FuncSig), Invalid("two-slot indirect callee must have Ink func type"));
            CallSig = *FnTyInfo.FuncSig;
        }
        else
        {
            return Invalid("unsupported HIR call dispatch");
        }

        INK_RETURN_IF(Expr.ParamToEvalOrderMap.size() != CallSig.Params.size() || (!CallSig.IsCVariadic && !Expr.VariadicEvalIndices.empty()), Invalid("call argument mapping does not match the target signature"));

        std::vector<hir::TypeId> PromotedVariadicTypes;
        PromotedVariadicTypes.reserve(Expr.VariadicEvalIndices.size());
        for (const std::uint32_t VarIdx : Expr.VariadicEvalIndices)
        {
            INK_RETURN_IF(VarIdx >= Expr.OrderedEvalArgs.size() || !Expr.OrderedEvalArgs[VarIdx], Invalid("variadic argument index out of range"));
            PromotedVariadicTypes.push_back(Expr.OrderedEvalArgs[VarIdx]->type());
        }

        std::optional<LoweredCallAbi> Lowered;
        if (IsInterfaceVirtual)
        {
            if (auto SlotFixed = Abi.lowerInterfaceSlotSignature(CallSig))
            {
                Lowered = LoweredCallAbi{.Fixed = std::move(*SlotFixed)};
            }
        }
        else
        {
            Lowered = Abi.lowerCallSignature(CallSig, IsDirectClosureCall || IsIndirectTwoSlot, PromotedVariadicTypes);
        }
        INK_RETURN_IF(!Lowered, Invalid("cannot lower call site ABI signature"));
        const LoweredCallAbi& CallAbi = *Lowered;
        const auto& Fixed = CallAbi.Fixed;
        const auto& Physical = Fixed.Physical;
        const auto FixedCount = Physical.Params.size();
        std::vector<llvm::Value*> LlvmArgs(FixedCount + CallAbi.VariadicParams.size(), nullptr);
        const auto PhysicalAt = [&](std::size_t Index) -> const hir::PhysicalParam&
        {
            return Index < FixedCount ? Physical.Params[Index] : CallAbi.VariadicParams[Index - FixedCount];
        };
        for (std::size_t I = 0U; I < LlvmArgs.size(); ++I)
        {
            if (PhysicalAt(I).Role == hir::LoweredParamRole::InRegPadding)
            {
                LlvmArgs[I] = llvm::UndefValue::get(Builder.getInt32Ty());
            }
        }

        const bool IntoDestination = Dest.Address != nullptr;
        if (!IntoDestination && !Expr.SretDestination.isNone())
        {
            Dest = resolveDestination(Expr.SretDestination, Builder);
            INK_RETURN_IF(!Dest.Address, Invalid("invalid result destination"));
        }
        ResultAddress Result = Dest;
        const auto ReturnRole = Physical.ReturnRole;
        if (Fixed.HasSretParam || ReturnRole == hir::LoweredReturnRole::DirectAggregate)
        {
            if (!Result.Address)
            {
                Result = temporaryStorage(CallSig.ReturnType, "call.result");
            }
            if (Fixed.HasSretParam)
            {
                if (Result.GuaranteedAlign.value() < Physical.Params[Fixed.SretArgIndex].ExplicitAlign)
                {
                    INK_RETURN_IF(hir::requiresInPlaceStorage(Abi.typeTable(), Abi.layoutTable(), CallSig.ReturnType), Invalid("insufficient destination alignment for address-sensitive result"));
                    Result = temporaryStorage(CallSig.ReturnType, "aligned.result");
                }
                LlvmArgs[Fixed.SretArgIndex] = Result.Address;
            }
            INK_RETURN_IF(!Result.Address, Invalid("missing aggregate result storage"));
        }

        // Resolve the physical destination of every argument first. Initializing an
        // owned aggregate in that destination preserves its address and side effects.
        std::vector<hir::DropFlagId> HandoffFlags;
        const auto Bind = [&](const hir::HirExpr* Value, const LoweredArgMapping& Map, std::optional<std::uint32_t> EvalIndex) -> bool
        {
            INK_RETURN_IF(!Value || Map.FirstLlvmArgIndex >= LlvmArgs.size() || Map.LlvmArgCount > LlvmArgs.size() - Map.FirstLlvmArgIndex, false);
            const auto Kind = EvalIndex ? hir::ReservationKind::Argument : hir::ReservationKind::Receiver;
            const auto* Reservation = ActiveBody ? findReservation(ActiveBody->CoroutinePlan, Site, Kind, EvalIndex) : nullptr;
            ResultAddress Reserved;
            hir::DropFlagId Live;
            if (Reservation)
            {
                INK_RETURN_IF(Reservation->Slot.Index >= ActiveBody->LocalSlots.size(), false);
                Reserved = slotAddress(Reservation->Slot);
                INK_RETURN_IF(!Reserved.Address, false);
                Live = ActiveBody->LocalSlots[Reservation->Slot.Index].DropFlag;
                if (Live.valid())
                {
                    emitDropFlagStore(Live, false, Builder);
                    HandoffFlags.push_back(Live);
                }
            }
            const auto First = Map.FirstLlvmArgIndex;
            if (Map.Role == hir::LoweredParamRole::DirectScalarOrPtr)
            {
                auto* Scalar = emitRvalue(Value, Builder);
                INK_RETURN_IF(!Scalar, false);
                if (Reservation)
                {
                    Builder.CreateAlignedStore(Scalar, Reserved.Address, Reserved.GuaranteedAlign);
                    emitDropFlagStore(Live, true, Builder);
                }
                if (Abi.isBoolCAbiScalar(Value->type(), PhysicalAt(First)))
                {
                    Scalar = convertStorageBoolToI1(Scalar, Builder);
                }
                LlvmArgs[First] = Scalar;
                return Scalar->getType() == Map.CoercedTypes.front();
            }
            if (Map.Role == hir::LoweredParamRole::IndirectTransferParamPtr)
            {
                // A handle may retain this very address after the caller
                // returns. An entry alloca or a post-construction copy would
                // break self-pointers established by the argument constructor.
                const auto* Layout = Session.layoutTable().findLayout(Value->type());
                auto* Allocate = getOrDeclareRuntime(hir::runtime::HeapAlloc);
                INK_RETURN_IF(!Layout || !Allocate || Map.LlvmArgCount != 1U, false);
                auto* Address = allocateHeapStorage(Allocate, Abi.pointerSizedIntType(), *Layout, Builder);
                emitTrapIf(Builder.CreateIsNull(Address), hir::HirTrapKind::OutOfMemory, "transfer.oom", "transfer.ready", Builder);
                if (Reservation)
                {
                    Builder.CreateAlignedStore(Address, Reserved.Address, Reserved.GuaranteedAlign);
                }
                LlvmArgs[First] = Address;
                INK_RETURN_IF(!emitInto(Value, {Address, llvm::Align(Layout->ByteAlign)}, Builder), false);
                emitDropFlagStore(Live, true, Builder);
                return true;
            }
            const auto Storage = Reservation ? Reserved : temporaryStorage(Value->type(), "call.arg");
            INK_RETURN_IF(!emitInto(Value, Storage, Builder), false);
            emitDropFlagStore(Live, true, Builder);
            switch (Map.Role)
            {
            case hir::LoweredParamRole::IndirectOwnedParamPtr:
            case hir::LoweredParamRole::IndirectCallerCopyPtr:
            case hir::LoweredParamRole::IndirectByValPtr:
                LlvmArgs[First] = Storage.Address;
                return true;
            case hir::LoweredParamRole::DirectAggregate:
            case hir::LoweredParamRole::DirectInRegHvaAggregate:
            case hir::LoweredParamRole::ExpandedStackAggregate:
                for (std::uint32_t I = 0U; I < Map.LlvmArgCount; ++I)
                {
                    LlvmArgs[First + I] = packComponent(Storage, PhysicalAt(First + I).Type, Builder);
                    INK_RETURN_IF(!LlvmArgs[First + I], false);
                }
                return true;
            default:
                return false;
            }
        };
        if (Receiver.Address)
        {
            INK_RETURN_IF(!Fixed.ReceiverMapping || Fixed.ReceiverMapping->LlvmArgCount != 1U || Fixed.ReceiverMapping->FirstLlvmArgIndex >= LlvmArgs.size(), Invalid("invalid lifecycle receiver"));
            LlvmArgs[Fixed.ReceiverMapping->FirstLlvmArgIndex] = Receiver.Address;
        }
        else if (IsInterfaceVirtual)
        {
            auto* FatRecv = emitRvalue(Virtual->Receiver, Builder);
            INK_RETURN_IF(!FatRecv || !FatRecv->getType()->isStructTy(), Invalid("invalid interface call receiver"));
            SavedInterfaceDataPtr = Builder.CreateExtractValue(FatRecv, 0U, "icall.data");
            SavedInterfaceStaticTable = Builder.CreateExtractValue(FatRecv, 1U, "icall.static_itable");
            INK_RETURN_IF(!Fixed.ReceiverMapping || Fixed.ReceiverMapping->FirstLlvmArgIndex >= LlvmArgs.size(), Invalid("missing interface slot receiver mapping"));
            LlvmArgs[Fixed.ReceiverMapping->FirstLlvmArgIndex] = SavedInterfaceDataPtr;
        }
        else if (IsDirectClosureCall)
        {
            const auto* Direct = Expr.directTarget();
            INK_RETURN_IF(!Direct || !Direct->Receiver || !Fixed.HasClosureEnvParam, Invalid("missing closure environment receiver"));
            const auto* CalleeHdr = Session.findLoadedDeclHeader(Direct->Callee);
            if (CalleeHdr && CalleeHdr->IsAsync)
            {
                const auto* Reservation = ActiveBody ? findReservation(ActiveBody->CoroutinePlan, Site, hir::ReservationKind::Receiver, {}) : nullptr;
                ResultAddress EnvStorage = Reservation ? slotAddress(Reservation->Slot) : temporaryStorage(Direct->Receiver->type(), "async.closure_env");
                INK_RETURN_IF(!EnvStorage.Address, Invalid("cannot reserve async closure environment storage"));
                if (Reservation && Reservation->Slot.Index < ActiveBody->LocalSlots.size())
                {
                    const auto Live = ActiveBody->LocalSlots[Reservation->Slot.Index].DropFlag;
                    if (Live.valid())
                    {
                        emitDropFlagStore(Live, false, Builder);
                        HandoffFlags.push_back(Live);
                    }
                    INK_RETURN_IF(!emitInto(Direct->Receiver, EnvStorage, Builder), Invalid("cannot materialize async closure environment"));
                    emitDropFlagStore(Live, true, Builder);
                }
                else
                {
                    INK_RETURN_IF(!emitInto(Direct->Receiver, EnvStorage, Builder), Invalid("cannot materialize async closure environment"));
                }
                SavedDirectClosureEnvPtr = EnvStorage.Address;
            }
            else
            {
                SavedDirectClosureEnvPtr = emitRvalue(Direct->Receiver, Builder);
                INK_RETURN_IF(!SavedDirectClosureEnvPtr || !SavedDirectClosureEnvPtr->getType()->isPointerTy(), Invalid("invalid closure environment pointer"));
            }
            LlvmArgs[Fixed.ClosureEnvArgIndex] = SavedDirectClosureEnvPtr;
        }
        else if (IsIndirectTwoSlot)
        {
            // Locate and borrow the two-slot func storage BEFORE evaluating arguments (closure-fn-value),
            // then load the live {storage, vtable} pair AFTER all arguments have been evaluated!
            INK_RETURN_IF(!Fixed.HasClosureEnvParam, Invalid("missing closure env param for two-slot func call"));
            if (Indirect->Callee->category() != hir::PlaceCategory::Rvalue)
            {
                SavedTwoSlotCalleeAddr = emitPlaceAddr(Indirect->Callee, Builder);
            }
            else
            {
                const auto* Reservation = ActiveBody ? findReservation(ActiveBody->CoroutinePlan, Site, hir::ReservationKind::Receiver, {}) : nullptr;
                SavedTwoSlotCalleeAddr = Reservation ? slotAddress(Reservation->Slot) : temporaryStorage(Indirect->Callee->type(), "func.callee");
                INK_RETURN_IF(!SavedTwoSlotCalleeAddr.Address, Invalid("cannot reserve rvalue two-slot callee"));
                if (Reservation && Reservation->Slot.Index < ActiveBody->LocalSlots.size())
                {
                    const auto Live = ActiveBody->LocalSlots[Reservation->Slot.Index].DropFlag;
                    if (Live.valid())
                    {
                        emitDropFlagStore(Live, false, Builder);
                        HandoffFlags.push_back(Live);
                    }
                    INK_RETURN_IF(!emitInto(Indirect->Callee, SavedTwoSlotCalleeAddr, Builder), Invalid("cannot materialize rvalue two-slot callee"));
                    emitDropFlagStore(Live, true, Builder);
                }
                else
                {
                    INK_RETURN_IF(!emitInto(Indirect->Callee, SavedTwoSlotCalleeAddr, Builder), Invalid("cannot materialize rvalue two-slot callee"));
                }
                DropTempTwoSlotCallee = true;
            }
            INK_RETURN_IF(!SavedTwoSlotCalleeAddr.Address, Invalid("invalid two-slot callee address"));
            LlvmArgs[Fixed.ClosureEnvArgIndex] = SavedTwoSlotCalleeAddr.Address;
        }
        else if (Fixed.ReceiverMapping && !Bind(Expr.calleeOrReceiver(), *Fixed.ReceiverMapping, {}))
        {
            INK_RETURN_IF(!canEmit(Builder) && !Failed, ExpressionStatus::Terminated);
            return Invalid("invalid call receiver");
        }
        std::vector<const LoweredArgMapping*> ByEval(Expr.OrderedEvalArgs.size(), nullptr);
        const auto MapArgs = [&](std::span<const std::uint32_t> Indices, std::span<const LoweredArgMapping> Mappings)
        {
            INK_RETURN_IF(Indices.size() != Mappings.size(), false);
            for (std::size_t I = 0U; I < Indices.size(); ++I)
            {
                INK_RETURN_IF(Indices[I] >= ByEval.size() || ByEval[Indices[I]], false);
                ByEval[Indices[I]] = &Mappings[I];
            }
            return true;
        };
        INK_RETURN_IF(!MapArgs(Expr.ParamToEvalOrderMap, Fixed.ParamMappings) || !MapArgs(Expr.VariadicEvalIndices, CallAbi.VariadicMappings), Invalid("inconsistent call argument mapping"));
        for (std::size_t I = 0U; I < ByEval.size(); ++I)
        {
            if (!ByEval[I] || !Bind(Expr.OrderedEvalArgs[I], *ByEval[I], static_cast<std::uint32_t>(I)))
            {
                INK_RETURN_IF(!canEmit(Builder) && !Failed, ExpressionStatus::Terminated);
                return Invalid("call argument LLVM type mismatches parameter type");
            }
        }
        // An explicit move in the arguments may have vacated the target.
        // Select the constructor receiver or sret address at the handoff,
        // after evaluating all ordinary arguments in source order.
        if (Receiver.Pending)
        {
            LlvmArgs[Fixed.ReceiverMapping->FirstLlvmArgIndex] = selectResultAddress(Receiver, Builder).Address;
        }
        if (Dest.Pending)
        {
            Dest = selectResultAddress(Dest, Builder);
            Result = Dest;
            if (Fixed.HasSretParam)
            {
                LlvmArgs[Fixed.SretArgIndex] = Result.Address;
            }
        }
        for (std::size_t I = 0; I < LlvmArgs.size(); ++I)
        {
            INK_RETURN_IF(!LlvmArgs[I] || (I < FixedCount && Fixed.LlvmFuncType->getParamType(static_cast<unsigned>(I)) != LlvmArgs[I]->getType()), Invalid("incomplete physical call argument list"));
            const auto& Param = PhysicalAt(I);
            if (Param.Role == hir::LoweredParamRole::IndirectByValPtr && Param.ExplicitAlign > alignmentOfType(Param.StorageType).value())
            {
                // SysV byval can require a stronger stack alignment than the
                // source layout. Frame reservations retain their own alignment,
                // so make the aligned copy only at the actual handoff.
                const auto Required = llvm::Align(Param.ExplicitAlign);
                if (auto* Slot = llvm::dyn_cast<llvm::AllocaInst>(LlvmArgs[I]))
                {
                    Slot->setAlignment(std::max(Slot->getAlign(), Required));
                }
                else
                {
                    const auto Copy = temporaryStorage(Param.StorageType, "aligned.byval");
                    INK_RETURN_IF(!Copy.Address, Invalid("cannot reserve aligned byval storage"));
                    llvm::cast<llvm::AllocaInst>(Copy.Address)->setAlignment(Required);
                    const auto Size = LlvmMod.getDataLayout().getTypeAllocSize(Abi.lowerStorageType(Param.StorageType)).getFixedValue();
                    Builder.CreateMemCpy(Copy.Address, Required, LlvmArgs[I], alignmentOfType(Param.StorageType), Size);
                    LlvmArgs[I] = Copy.Address;
                }
            }
        }
        // Virtual dispatch reads the live vptr / effective table AFTER all arguments are bound.
        if (IsClassVirtual)
        {
            auto* PtrTy = llvm::PointerType::getUnqual(Abi.llvmContext());
            const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
            const std::uint64_t HeaderBytes = LlvmMod.getDataLayout().getTypeAllocSize(Globals.vtableHeaderType()).getFixedValue();
            const std::uint64_t SlotOffset = HeaderBytes + static_cast<std::uint64_t>(Virtual->SlotIndex) * Session.target().pointerByteWidth();
            llvm::Value* RecvPtr = LlvmArgs[Fixed.ReceiverMapping->FirstLlvmArgIndex];
            auto* LiveVPtr = Builder.CreateAlignedLoad(PtrTy, RecvPtr, PtrAlign, "vcall.vptr");
            auto* SlotAddr = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), LiveVPtr, SlotOffset);
            CalleeVal = Builder.CreateAlignedLoad(PtrTy, SlotAddr, PtrAlign, "vcall.fn");
        }
        else if (IsInterfaceVirtual)
        {
            auto* PtrTy = llvm::PointerType::getUnqual(Abi.llvmContext());
            const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
            auto* EffectiveITable = emitEffectiveInterfaceTable(SavedInterfaceDataPtr, SavedInterfaceStaticTable, *Virtual->InterfaceType, Builder);
            INK_RETURN_IF(!EffectiveITable, Invalid("failed to compute effective interface table"));
            const auto* IfaceInfo = Session.layoutTable().findNominalInfo(*Virtual->InterfaceType);
            const std::uint64_t ParentCount = IfaceInfo ? IfaceInfo->DirectParentInterfaces.size() : 0U;
            const std::uint64_t HeaderBytes = LlvmMod.getDataLayout().getTypeAllocSize(Globals.vtableHeaderType()).getFixedValue();
            const std::uint64_t SlotOffset = HeaderBytes + (ParentCount + static_cast<std::uint64_t>(Virtual->SlotIndex)) * Session.target().pointerByteWidth();
            auto* SlotAddr = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), EffectiveITable, SlotOffset);
            CalleeVal = Builder.CreateAlignedLoad(PtrTy, SlotAddr, PtrAlign, "icall.fn");
        }
        // Two-slot func indirect dispatch reads the LIVE vtable from SavedTwoSlotCalleeAddr AFTER all arguments are bound!
        if (IsIndirectTwoSlot)
        {
            auto* PtrTy = llvm::PointerType::getUnqual(Abi.llvmContext());
            const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
            const std::uint64_t StorageBytes = std::max<std::uint64_t>(Session.target().pointerByteWidth(), Session.target().functionPointerByteWidth());
            auto* VTableSlot = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), SavedTwoSlotCalleeAddr.Address, StorageBytes);
            auto* VTablePtr = Builder.CreateAlignedLoad(PtrTy, VTableSlot, PtrAlign, "fncall.vtable");
            if (Indirect->isExplicitCalleeMove())
            {
                auto* TakeSlot = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), VTablePtr, Session.target().pointerByteWidth() * 2U);
                SavedTwoSlotTakeFn = Builder.CreateAlignedLoad(PtrTy, TakeSlot, PtrAlign, "fncall.take");
                auto* InvokeFn = Builder.CreateAlignedLoad(PtrTy, VTablePtr, PtrAlign, "fncall.invoke");
                CalleeVal = Builder.CreateSelect(Builder.CreateIsNotNull(SavedTwoSlotTakeFn), SavedTwoSlotTakeFn, InvokeFn, "fncall.entry");
            }
            else
            {
                CalleeVal = Builder.CreateAlignedLoad(PtrTy, VTablePtr, PtrAlign, "fncall.invoke");
            }
        }
        // Argument side effects precede the null function pointer trap (single-slot func_ptr only).
        if (Indirect && Indirect->isSingleSlot())
        {
            emitTrapIf(Builder.CreateIsNull(CalleeVal), hir::HirTrapKind::NullFuncCall, "fncall.null", "fncall.ok", Builder);
        }
        for (const auto Flag : HandoffFlags)
        {
            emitDropFlagStore(Flag, false, Builder);
        }
        llvm::CallInst* CallInst = Builder.CreateCall(Fixed.LlvmFuncType, CalleeVal, LlvmArgs);
        Abi.applyCallAttributes(*CallInst, CallAbi);
        if (IsNoReturn)
        {
            CallInst->setDoesNotReturn();
            Builder.CreateUnreachable();
            return ExpressionStatus::Terminated;
        }
        const auto CleanupTempCallee = [&]()
        {
            if (!DropTempTwoSlotCallee || !canEmit(Builder))
            {
                return;
            }
            if (SavedTwoSlotTakeFn != nullptr)
            {
                auto& Ctx = Abi.llvmContext();
                auto* DropBB = llvm::BasicBlock::Create(Ctx, "fncall.drop_tmp", ActiveFunction);
                auto* DoneBB = llvm::BasicBlock::Create(Ctx, "fncall.drop_done", ActiveFunction);
                Builder.CreateCondBr(Builder.CreateIsNull(SavedTwoSlotTakeFn), DropBB, DoneBB);
                Builder.SetInsertPoint(DropBB);
                emitDrop(Indirect->Callee->type(), SavedTwoSlotCalleeAddr, Builder);
                branchIfOpen(DoneBB, Builder);
                Builder.SetInsertPoint(DoneBB);
            }
            else
            {
                emitDrop(Indirect->Callee->type(), SavedTwoSlotCalleeAddr, Builder);
            }
        };

        if (ReturnRole == hir::LoweredReturnRole::Void)
        {
            CleanupTempCallee();
            return ExpressionStatus::Void;
        }
        if (ReturnRole == hir::LoweredReturnRole::DirectScalarOrPtr)
        {
            llvm::Value* Value = Abi.isBoolCAbiReturn(CallSig.ReturnType, Physical) ? convertI1ToStorageBool(CallInst, Builder) : CallInst;
            if (Dest.Address)
            {
                Builder.CreateAlignedStore(Value, Dest.Address, Dest.GuaranteedAlign);
            }
            CleanupTempCallee();
            return Value;
        }
        if (ReturnRole == hir::LoweredReturnRole::DirectAggregate)
        {
            INK_RETURN_IF(!unpackReturn(CallInst, Result, Physical.ReturnType, Builder), Invalid("invalid aggregate return mapping"));
        }
        auto* Type = Abi.lowerStorageType(CallSig.ReturnType);
        if (Dest.Address && Dest.Address != Result.Address)
        {
            const auto Size = LlvmMod.getDataLayout().getTypeAllocSize(Type).getFixedValue();
            Builder.CreateMemCpy(Dest.Address, Dest.GuaranteedAlign, Result.Address, Result.GuaranteedAlign, Size);
        }
        CleanupTempCallee();
        INK_RETURN_IF(IntoDestination, ExpressionStatus::Void);
        return Builder.CreateAlignedLoad(Type, Result.Address, Result.GuaranteedAlign);
    }
} // namespace ink::codegen
