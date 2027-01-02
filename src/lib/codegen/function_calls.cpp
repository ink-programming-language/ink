#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "runtime_layouts.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"

#include <algorithm>
#include <llvm/IR/Intrinsics.h>
#include <span>
#include <string_view>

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
            if (Reservation.Kind == hir::ReservationKind::Receiver)
            {
                const auto* CalleeHdr = Session.findLoadedDeclHeader(Direct->Callee);
                if (CalleeHdr && CalleeHdr->Kind == sema::SemDeclKind::Closure && CalleeHdr->IsAsync && Direct->Receiver && !Session.typeTable().get(Direct->Receiver->type()).ClosureCaptures.empty())
                {
                    return true;
                }
            }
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
                    Dest = selectResultAddress(Dest, Builder);
                    Builder.CreateAlignedStore(Length, Dest.Address, Dest.GuaranteedAlign);
                }
                return Length;
            }
            if (Target->Kind == SliceFromRawParts || Target->Kind == MutSliceFromRawParts)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "fromRawParts requires data pointer and count"));
                std::array<llvm::Value*, 2> EvalVals{
                    emitRvalue(Expr.OrderedEvalArgs[0], Builder),
                    emitRvalue(Expr.OrderedEvalArgs[1], Builder),
                };
                INK_RETURN_IF(!EvalVals[0] || !EvalVals[1], ExpressionStatus::Failed);
                const std::uint32_t PtrEvalIdx = Expr.ParamToEvalOrderMap.size() == 2U ? Expr.ParamToEvalOrderMap[0] : 0U;
                const std::uint32_t LenEvalIdx = Expr.ParamToEvalOrderMap.size() == 2U ? Expr.ParamToEvalOrderMap[1] : 1U;
                INK_RETURN_IF(PtrEvalIdx >= 2U || LenEvalIdx >= 2U || PtrEvalIdx == LenEvalIdx, failExpression(Expr, "invalid fromRawParts argument mapping"));
                auto* DataPtr = EvalVals[PtrEvalIdx];
                auto* Count = EvalVals[LenEvalIdx];
                auto* SliceTy = Abi.lowerStorageType(Expr.type());
                INK_RETURN_IF(!SliceTy, failExpression(Expr, "failed to lower slice storage type"));
                auto& Ctx = Abi.llvmContext();
                auto* USizeTy = Abi.pointerSizedIntType();
                auto* IsEmpty = Builder.CreateICmpEQ(Count, llvm::ConstantInt::get(USizeTy, 0U), "from_raw.empty");
                auto* EmptyBB = llvm::BasicBlock::Create(Ctx, "from_raw.zero", ActiveFunction);
                auto* NonEmptyBB = llvm::BasicBlock::Create(Ctx, "from_raw.nonempty", ActiveFunction);
                auto* DoneBB = llvm::BasicBlock::Create(Ctx, "from_raw.done", ActiveFunction);
                Builder.CreateCondBr(IsEmpty, EmptyBB, NonEmptyBB);

                Builder.SetInsertPoint(EmptyBB);
                auto* EmptySlice = llvm::Constant::getNullValue(SliceTy);
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(NonEmptyBB);
                emitTrapIf(Builder.CreateIsNull(DataPtr), hir::HirTrapKind::FromRawPartsNull, "from_raw.null", "from_raw.ok", Builder);
                llvm::Value* NonEmptySlice = llvm::PoisonValue::get(SliceTy);
                NonEmptySlice = Builder.CreateInsertValue(NonEmptySlice, DataPtr, 0U, "slice.data");
                NonEmptySlice = Builder.CreateInsertValue(NonEmptySlice, Count, 1U, "slice.count");
                auto* NonEmptyEndBB = Builder.GetInsertBlock();
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(DoneBB);
                auto* SliceVal = Builder.CreatePHI(SliceTy, 2U, "from_raw.slice");
                SliceVal->addIncoming(EmptySlice, EmptyBB);
                SliceVal->addIncoming(NonEmptySlice, NonEmptyEndBB);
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
                    Dest = selectResultAddress(Dest, Builder);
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
                    Dest = selectResultAddress(Dest, Builder);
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
                    Dest = selectResultAddress(Dest, Builder);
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
                auto* InRange = Builder.CreateICmpULE(Code, llvm::ConstantInt::get(I32Ty, core::MaxUnicodeScalar));
                auto* NotSurr = Builder.CreateOr(Builder.CreateICmpULT(Code, llvm::ConstantInt::get(I32Ty, core::FirstSurrogate)), Builder.CreateICmpUGT(Code, llvm::ConstantInt::get(I32Ty, core::LastSurrogate)));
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
            if (Target->Kind == StringFromUtf8)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 1U, failExpression(Expr, "stringFromUtf8 requires one slice[u8] argument"));
                auto* SliceVal = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                INK_RETURN_IF(!SliceVal, ExpressionStatus::Failed);
                auto* DataPtr = Builder.CreateExtractValue(SliceVal, 0U, "str.utf8.data");
                auto* LenVal = Builder.CreateExtractValue(SliceVal, 1U, "str.utf8.len");
                const auto StrAlign = alignmentOfType(Expr.type());
                auto* StrTy = Abi.lowerStorageType(Expr.type());
                INK_RETURN_IF(!StrTy, failExpression(Expr, "failed to lower string storage type"));
                const ResultAddress OutSlot = Dest.Address ? selectResultAddress(Dest, Builder) : temporaryStorage(Expr.type(), "str.utf8");
                auto* Helper = getOrDeclareRuntime(hir::runtime::StringFromUtf8);
                INK_RETURN_IF(!Helper, ExpressionStatus::Failed);
                Builder.CreateCall(Helper, {OutSlot.Address, DataPtr, LenVal});
                return Builder.CreateAlignedLoad(StrTy, OutSlot.Address, StrAlign, "str.utf8.val");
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
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 1U, failExpression(Expr, "mutexOp requires a raw mutex pointer"));
                auto* RawPtr = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                INK_RETURN_IF(!RawPtr, ExpressionStatus::Failed);
                const auto KindOpt = Target->mutexOp();
                INK_RETURN_IF(!KindOpt, failExpression(Expr, "unsupported mutex operation"));
                const auto Kind = *KindOpt;
                const hir::RuntimeEntry* Entry = nullptr;
                switch (Kind)
                {
#define INK_HIR_MUTEX_OP(Name, Code)        \
    case hir::HirMutexOpKind::Name:         \
        Entry = &hir::runtime::Mutex##Name; \
        break;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_MUTEX_OP
                }
                INK_RETURN_IF(!Entry, failExpression(Expr, "unsupported mutex operation"));
                auto* Fn = getOrDeclareRuntime(*Entry);
                INK_RETURN_IF(!Fn, ExpressionStatus::Failed);
                auto* Call = Builder.CreateCall(Fn, {RawPtr});
                Call->setCallingConv(Abi.toLlvmCallingConv(Entry->Signature.Abi));
                Abi.applyNativeExtensions(*Call, Entry->Signature, Session.target());
                llvm::Value* Result = Builder.getInt8(0);
                if (Kind == hir::HirMutexOpKind::TryLock)
                {
                    Result = Builder.CreateZExtOrTrunc(Call, Builder.getInt8Ty(), "mutex.got");
                }
                if (Dest.Address)
                {
                    Dest = selectResultAddress(Dest, Builder);
                    Builder.CreateAlignedStore(Result, Dest.Address, Dest.GuaranteedAlign);
                }
                return Result;
            }
            if (Target->Kind == CountOnes || Target->Kind == LeadingZeros || Target->Kind == TrailingZeros || Target->Kind == SwapBytes || Target->Kind == RotateLeft || Target->Kind == RotateRight)
            {
                const bool IsRotate = (Target->Kind == RotateLeft || Target->Kind == RotateRight);
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != (IsRotate ? 2U : 1U), failExpression(Expr, "bit intrinsic argument count mismatch"));
                llvm::Value* Val = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                INK_RETURN_IF(!Val || !Val->getType()->isIntegerTy(), failExpression(Expr, "bit intrinsic requires integer operand"));
                llvm::Value* Result = nullptr;
                auto* ValTy = Val->getType();
                if (Target->Kind == CountOnes)
                {
                    auto* Fn = llvm::Intrinsic::getOrInsertDeclaration(&LlvmMod, llvm::Intrinsic::ctpop, {ValTy});
                    Result = Builder.CreateZExtOrTrunc(Builder.CreateCall(Fn, {Val}), Builder.getInt32Ty(), "ctpop");
                }
                else if (Target->Kind == LeadingZeros || Target->Kind == TrailingZeros)
                {
                    const auto Id = Target->Kind == LeadingZeros ? llvm::Intrinsic::ctlz : llvm::Intrinsic::cttz;
                    auto* Fn = llvm::Intrinsic::getOrInsertDeclaration(&LlvmMod, Id, {ValTy});
                    Result = Builder.CreateZExtOrTrunc(Builder.CreateCall(Fn, {Val, Builder.getFalse()}), Builder.getInt32Ty(), "ctz");
                }
                else if (Target->Kind == SwapBytes)
                {
                    if (ValTy->getIntegerBitWidth() <= 8U)
                    {
                        Result = Val;
                    }
                    else
                    {
                        auto* Fn = llvm::Intrinsic::getOrInsertDeclaration(&LlvmMod, llvm::Intrinsic::bswap, {ValTy});
                        Result = Builder.CreateCall(Fn, {Val}, "bswap");
                    }
                }
                else
                {
                    llvm::Value* Shift = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                    INK_RETURN_IF(!Shift || !Shift->getType()->isIntegerTy(), failExpression(Expr, "rotate intrinsic requires integer shift"));
                    auto* ShiftVal = Builder.CreateZExtOrTrunc(Shift, ValTy, "rot.shift");
                    const auto Id = Target->Kind == RotateLeft ? llvm::Intrinsic::fshl : llvm::Intrinsic::fshr;
                    auto* Fn = llvm::Intrinsic::getOrInsertDeclaration(&LlvmMod, Id, {ValTy});
                    Result = Builder.CreateCall(Fn, {Val, Val, ShiftVal}, "rot");
                }
                if (Dest.Address)
                {
                    Dest = selectResultAddress(Dest, Builder);
                    Builder.CreateAlignedStore(Result, Dest.Address, Dest.GuaranteedAlign);
                }
                return Result;
            }
            if (Target->Kind == IsComptime)
            {
                llvm::Type* RetTy = Abi.lowerStorageType(Expr.type());
                INK_RETURN_IF(!RetTy || !RetTy->isIntegerTy(), failExpression(Expr, "is_comptime intrinsic expects integer/bool result type"));
                llvm::Value* Result = llvm::ConstantInt::get(RetTy, 0U);
                if (Dest.Address)
                {
                    Dest = selectResultAddress(Dest, Builder);
                    Builder.CreateAlignedStore(Result, Dest.Address, Dest.GuaranteedAlign);
                }
                return Result;
            }
            if (Target->Kind == OverflowAdd || Target->Kind == OverflowSub || Target->Kind == OverflowMul)
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "overflow arithmetic intrinsic requires two operands"));
                llvm::Value* Lhs = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                llvm::Value* Rhs = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!Lhs || !Rhs || !Lhs->getType()->isIntegerTy() || Lhs->getType() != Rhs->getType(), failExpression(Expr, "overflow arithmetic requires matching integer operands"));
                const auto& ElemInfo = Session.typeTable().get(Target->TargetType);
                const bool IsSigned = hir::isSignedIntegerType(ElemInfo);
                llvm::Intrinsic::ID IntrId = llvm::Intrinsic::not_intrinsic;
                if (Target->Kind == OverflowAdd)
                {
                    IntrId = IsSigned ? llvm::Intrinsic::sadd_with_overflow : llvm::Intrinsic::uadd_with_overflow;
                }
                else if (Target->Kind == OverflowSub)
                {
                    IntrId = IsSigned ? llvm::Intrinsic::ssub_with_overflow : llvm::Intrinsic::usub_with_overflow;
                }
                else
                {
                    IntrId = IsSigned ? llvm::Intrinsic::smul_with_overflow : llvm::Intrinsic::umul_with_overflow;
                }
                auto* Fn = llvm::Intrinsic::getOrInsertDeclaration(&LlvmMod, IntrId, {Lhs->getType()});
                auto* Pair = Builder.CreateCall(Fn, {Lhs, Rhs}, "ovf");
                auto* ResVal = Builder.CreateExtractValue(Pair, 0U, "ovf.val");
                auto* OvfI8 = Builder.CreateZExt(Builder.CreateExtractValue(Pair, 1U, "ovf.flag"), Builder.getInt8Ty(), "ovf.bool");
                auto* RetTy = Abi.lowerStorageType(Expr.type());
                const auto* RetLayout = Session.layoutTable().findLayout(Expr.type());
                INK_RETURN_IF(!RetTy || !RetLayout || RetLayout->Fields.size() != 2U, failExpression(Expr, "overflow intrinsic result must be tuple[T, bool]"));
                const ResultAddress OutSlot = Dest.Address ? selectResultAddress(Dest, Builder) : temporaryStorage(Expr.type(), "ovf.pair");
                const auto ValOff = RetLayout->Fields[0].ByteOffset;
                const auto OvfOff = RetLayout->Fields[1].ByteOffset;
                auto* I8Ty = Builder.getInt8Ty();
                auto* ValPtr = ValOff == 0U ? OutSlot.Address : Builder.CreateConstInBoundsGEP1_64(I8Ty, OutSlot.Address, ValOff);
                auto* OvfPtr = OvfOff == 0U ? OutSlot.Address : Builder.CreateConstInBoundsGEP1_64(I8Ty, OutSlot.Address, OvfOff);
                Builder.CreateAlignedStore(ResVal, ValPtr, alignmentOfType(Target->TargetType));
                Builder.CreateAlignedStore(OvfI8, OvfPtr, llvm::Align(1U));
                return Builder.CreateAlignedLoad(RetTy, OutSlot.Address, OutSlot.GuaranteedAlign, "ovf.pair.val");
            }
            if (Target->Kind == AtomicOp)
            {
                using Op = hir::HirAtomicOpKind;
                const auto KindOpt = Target->atomicOp();
                INK_RETURN_IF(!KindOpt, failExpression(Expr, "unsupported atomic operation"));
                const auto Kind = *KindOpt;
                const bool IsFence = Kind == Op::Fence;
                const bool IsStore = Kind == Op::Store;
                const bool IsVoid = IsFence || IsStore;
                const bool IsCas = (Kind == Op::CompareExchange || Kind == Op::CompareExchangeWeak);
                const std::size_t ExpectedArgs = IsFence ? 1U : Kind == Op::Load ? 2U
                                                            : IsCas              ? 5U
                                                                                 : 3U;
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != ExpectedArgs, failExpression(Expr, "atomicOp argument count mismatch"));

                llvm::Value* RawPtr = nullptr;
                llvm::Value* ValA = nullptr;
                llvm::Value* ValB = nullptr;
                llvm::Value* Ord1Val = nullptr;
                llvm::Value* Ord2Val = nullptr;
                if (IsFence)
                {
                    Ord1Val = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                    INK_RETURN_IF(!Ord1Val, ExpressionStatus::Failed);
                }
                else if (Kind == Op::Load)
                {
                    RawPtr = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                    Ord1Val = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                    INK_RETURN_IF(!RawPtr || !Ord1Val, ExpressionStatus::Failed);
                }
                else if (IsCas)
                {
                    RawPtr = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                    ValA = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                    ValB = emitRvalue(Expr.OrderedEvalArgs[2], Builder);
                    Ord1Val = emitRvalue(Expr.OrderedEvalArgs[3], Builder);
                    Ord2Val = emitRvalue(Expr.OrderedEvalArgs[4], Builder);
                    INK_RETURN_IF(!RawPtr || !ValA || !ValB || !Ord1Val || !Ord2Val, ExpressionStatus::Failed);
                }
                else
                {
                    RawPtr = emitRvalue(Expr.OrderedEvalArgs[0], Builder);
                    ValA = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                    Ord1Val = emitRvalue(Expr.OrderedEvalArgs[2], Builder);
                    INK_RETURN_IF(!RawPtr || !ValA || !Ord1Val, ExpressionStatus::Failed);
                }

                auto& Ctx = Abi.llvmContext();
                auto* I8Ty = llvm::Type::getInt8Ty(Ctx);
                llvm::Type* ElemTy = nullptr;
                llvm::Align ElemAlign(1U);
                if (!IsFence)
                {
                    ElemTy = Abi.lowerStorageType(Target->TargetType);
                    INK_RETURN_IF(!ElemTy || !ElemTy->isIntegerTy(), failExpression(Expr, "atomicOp requires integer or bool element type"));
                    ElemAlign = alignmentOfType(Target->TargetType);
                }
                llvm::Type* RetTy = IsCas ? Abi.lowerStorageType(Expr.type()) : nullptr;
                const auto* RetLayout = IsCas ? Session.layoutTable().findLayout(Expr.type()) : nullptr;
                if (IsCas)
                {
                    INK_RETURN_IF(!RetTy || !RetLayout || RetLayout->Fields.size() != 2U, failExpression(Expr, "atomicOp compareExchange result must be tuple[bool, T]"));
                }

                // Resolve MemoryOrder discriminants by variant identity from std.concurrency.MemoryOrder
                // rather than assuming fixed 0..5 ordinals. Consume is strengthened to acquire.
                struct Order
                {
                        std::uint64_t Discriminant;
                        llvm::AtomicOrdering Value;
                        bool CanLoad;
                        bool CanStore;
                };
                std::array<Order, 6> Orders = {{
                    {0U, llvm::AtomicOrdering::Monotonic, true, true},
                    {1U, llvm::AtomicOrdering::Acquire, true, false},
                    {2U, llvm::AtomicOrdering::Acquire, true, false},
                    {3U, llvm::AtomicOrdering::Release, false, true},
                    {4U, llvm::AtomicOrdering::AcquireRelease, false, false},
                    {5U, llvm::AtomicOrdering::SequentiallyConsistent, true, true},
                }};
                if (const auto MemOrdDef = Session.wellKnownItems().tryGet(sema::WellKnownItemKind::MemoryOrderEnum))
                {
                    if (const auto* Cont = Session.findExpandedContainer(*MemOrdDef, nullptr))
                    {
                        for (const hir::DefId MDef : Cont->OrderedDecls)
                        {
                            const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                            const auto* VDet = Session.findEnumVariantDetail(MDef);
                            if (!MHdr || !VDet || MHdr->Kind != sema::SemDeclKind::EnumVariant || MHdr->Name == core::NAME_None)
                            {
                                continue;
                            }
                            const auto Disc = VDet->Discriminant.tryGetUInt64();
                            if (!Disc.has_value())
                            {
                                continue;
                            }
                            const std::string_view VName = core::NamePool::instance().text(MHdr->Name);
                            if (VName == "Relaxed")
                            {
                                Orders[0].Discriminant = *Disc;
                            }
                            else if (VName == "Consume")
                            {
                                Orders[1].Discriminant = *Disc;
                            }
                            else if (VName == "Acquire")
                            {
                                Orders[2].Discriminant = *Disc;
                            }
                            else if (VName == "Release")
                            {
                                Orders[3].Discriminant = *Disc;
                            }
                            else if (VName == "AcqRel")
                            {
                                Orders[4].Discriminant = *Disc;
                            }
                            else if (VName == "SeqCst")
                            {
                                Orders[5].Discriminant = *Disc;
                            }
                        }
                    }
                }
                const auto FindOrderIndex = [&](std::uint64_t Disc) noexcept -> std::optional<std::size_t>
                {
                    for (std::size_t I = 0U; I < Orders.size(); ++I)
                    {
                        if (Orders[I].Discriminant == Disc)
                        {
                            return I;
                        }
                    }
                    return std::nullopt;
                };
                const auto FinishResult = [&](llvm::Value* OkI8, llvm::Value* ElemVal) -> ExpressionResult
                {
                    if (IsVoid)
                    {
                        return ExpressionStatus::Void;
                    }
                    if (IsCas)
                    {
                        const ResultAddress OutSlot = Dest.Address ? selectResultAddress(Dest, Builder) : temporaryStorage(Expr.type(), "atomic.pair");
                        const auto OkOff = RetLayout->Fields[0].ByteOffset;
                        const auto ValOff = RetLayout->Fields[1].ByteOffset;
                        auto* OkPtr = OkOff == 0U ? OutSlot.Address : Builder.CreateConstInBoundsGEP1_64(I8Ty, OutSlot.Address, OkOff);
                        auto* ValPtr = ValOff == 0U ? OutSlot.Address : Builder.CreateConstInBoundsGEP1_64(I8Ty, OutSlot.Address, ValOff);
                        Builder.CreateAlignedStore(OkI8, OkPtr, llvm::Align(1U));
                        Builder.CreateAlignedStore(ElemVal, ValPtr, ElemAlign);
                        return Builder.CreateAlignedLoad(RetTy, OutSlot.Address, OutSlot.GuaranteedAlign, "atomic.pair.val");
                    }
                    if (Dest.Address)
                    {
                        Dest = selectResultAddress(Dest, Builder);
                        Builder.CreateAlignedStore(ElemVal, Dest.Address, Dest.GuaranteedAlign);
                    }
                    return ElemVal;
                };
                const auto IsValidPrimaryOrderIdx = [&](std::size_t Idx) noexcept
                {
                    return Idx < Orders.size() && !(Kind == Op::Load && !Orders[Idx].CanLoad) && !(IsStore && !Orders[Idx].CanStore);
                };
                const auto EmitAtomicInst = [&](llvm::AtomicOrdering Primary, llvm::AtomicOrdering FailureOrd) -> std::optional<std::pair<llvm::Value*, llvm::Value*>>
                {
                    switch (Kind)
                    {
                    case Op::Load:
                        {
                            auto* Inst = Builder.CreateAlignedLoad(ElemTy, RawPtr, ElemAlign, "atomic.ld");
                            Inst->setAtomic(Primary);
                            return std::pair<llvm::Value*, llvm::Value*>{nullptr, Inst};
                        }
                    case Op::Store:
                        Builder.CreateAlignedStore(ValA, RawPtr, ElemAlign)->setAtomic(Primary);
                        return std::pair<llvm::Value*, llvm::Value*>{nullptr, nullptr};
                    case Op::Swap:
                        return std::pair<llvm::Value*, llvm::Value*>{nullptr, Builder.CreateAtomicRMW(llvm::AtomicRMWInst::Xchg, RawPtr, ValA, ElemAlign, Primary)};
                    case Op::FetchAdd:
                        return std::pair<llvm::Value*, llvm::Value*>{nullptr, Builder.CreateAtomicRMW(llvm::AtomicRMWInst::Add, RawPtr, ValA, ElemAlign, Primary)};
                    case Op::FetchSub:
                        return std::pair<llvm::Value*, llvm::Value*>{nullptr, Builder.CreateAtomicRMW(llvm::AtomicRMWInst::Sub, RawPtr, ValA, ElemAlign, Primary)};
                    case Op::FetchAnd:
                        return std::pair<llvm::Value*, llvm::Value*>{nullptr, Builder.CreateAtomicRMW(llvm::AtomicRMWInst::And, RawPtr, ValA, ElemAlign, Primary)};
                    case Op::FetchOr:
                        return std::pair<llvm::Value*, llvm::Value*>{nullptr, Builder.CreateAtomicRMW(llvm::AtomicRMWInst::Or, RawPtr, ValA, ElemAlign, Primary)};
                    case Op::FetchXor:
                        return std::pair<llvm::Value*, llvm::Value*>{nullptr, Builder.CreateAtomicRMW(llvm::AtomicRMWInst::Xor, RawPtr, ValA, ElemAlign, Primary)};
                    case Op::FetchMax:
                        {
                            const bool IsSigned = hir::isSignedIntegerType(Session.typeTable().get(Target->TargetType));
                            return std::pair<llvm::Value*, llvm::Value*>{nullptr, Builder.CreateAtomicRMW(IsSigned ? llvm::AtomicRMWInst::Max : llvm::AtomicRMWInst::UMax, RawPtr, ValA, ElemAlign, Primary)};
                        }
                    case Op::FetchMin:
                        {
                            const bool IsSigned = hir::isSignedIntegerType(Session.typeTable().get(Target->TargetType));
                            return std::pair<llvm::Value*, llvm::Value*>{nullptr, Builder.CreateAtomicRMW(IsSigned ? llvm::AtomicRMWInst::Min : llvm::AtomicRMWInst::UMin, RawPtr, ValA, ElemAlign, Primary)};
                        }
                    case Op::CompareExchange:
                    case Op::CompareExchangeWeak:
                        {
                            auto* Cas = Builder.CreateAtomicCmpXchg(RawPtr, ValA, ValB, ElemAlign, Primary, FailureOrd);
                            if (Kind == Op::CompareExchangeWeak)
                            {
                                Cas->setWeak(true);
                            }
                            return std::pair<llvm::Value*, llvm::Value*>{Builder.CreateZExt(Builder.CreateExtractValue(Cas, 1U), I8Ty), Builder.CreateExtractValue(Cas, 0U)};
                        }
                    case Op::Fence:
                        if (Primary != llvm::AtomicOrdering::Monotonic)
                        {
                            Builder.CreateFence(Primary);
                        }
                        return std::pair<llvm::Value*, llvm::Value*>{nullptr, nullptr};
                    default:
                        return std::nullopt;
                    }
                };

                // Constant-fold compile-time-known memory orders directly into a single atomic instruction.
                if (const auto* ConstOrd1 = llvm::dyn_cast<llvm::ConstantInt>(Ord1Val))
                {
                    const auto* ConstOrd2 = IsCas ? llvm::dyn_cast<llvm::ConstantInt>(Ord2Val) : nullptr;
                    if (!IsCas || ConstOrd2 != nullptr)
                    {
                        const auto C1Idx = FindOrderIndex(ConstOrd1->getZExtValue());
                        const auto C2Idx = ConstOrd2 ? FindOrderIndex(ConstOrd2->getZExtValue()) : std::optional<std::size_t>{0U};
                        const bool Ord2Ok = !IsCas || (C2Idx.has_value() && Orders[*C2Idx].CanLoad);
                        if (!C1Idx.has_value() || !IsValidPrimaryOrderIdx(*C1Idx) || !Ord2Ok)
                        {
                            Builder.CreateUnreachable();
                            return ExpressionStatus::Terminated;
                        }
                        const auto Emitted = EmitAtomicInst(Orders[*C1Idx].Value, Orders[*C2Idx].Value);
                        INK_RETURN_IF(!Emitted, failExpression(Expr, "unsupported atomic operation"));
                        return FinishResult(Emitted->first, Emitted->second);
                    }
                }

                auto* DoneBB = llvm::BasicBlock::Create(Ctx, "atomic.done", ActiveFunction);
                auto* BadBB = llvm::BasicBlock::Create(Ctx, "atomic.bad", ActiveFunction);
                llvm::PHINode* DoneOkPhi = IsCas ? llvm::PHINode::Create(I8Ty, std::size(Orders), "atomic.ok", DoneBB) : nullptr;
                llvm::PHINode* DoneValPhi = !IsVoid ? llvm::PHINode::Create(ElemTy, std::size(Orders), "atomic.val", DoneBB) : nullptr;
                auto* Dispatch = Builder.CreateSwitch(Ord1Val, BadBB, std::size(Orders));
                Builder.SetInsertPoint(BadBB);
                Builder.CreateUnreachable();

                const auto BeginOrder = [&](llvm::SwitchInst* Branch, std::uint64_t Discriminant)
                {
                    auto* Block = llvm::BasicBlock::Create(Ctx, "atomic.order", ActiveFunction);
                    auto* OrderTy = llvm::cast<llvm::IntegerType>(Branch->getCondition()->getType());
                    Branch->addCase(llvm::ConstantInt::get(OrderTy, Discriminant), Block);
                    Builder.SetInsertPoint(Block);
                };
                const auto Complete = [&](llvm::Value* Ok, llvm::Value* Value)
                {
                    if (DoneOkPhi)
                    {
                        DoneOkPhi->addIncoming(Ok, Builder.GetInsertBlock());
                    }
                    if (DoneValPhi)
                    {
                        DoneValPhi->addIncoming(Value, Builder.GetInsertBlock());
                    }
                    Builder.CreateBr(DoneBB);
                };
                for (std::size_t Code = 0; Code < Orders.size(); ++Code)
                {
                    if (!IsValidPrimaryOrderIdx(Code))
                    {
                        continue;
                    }
                    BeginOrder(Dispatch, Orders[Code].Discriminant);
                    if (IsCas)
                    {
                        auto* Failure = Builder.CreateSwitch(Ord2Val, BadBB);
                        for (std::size_t F = 0; F < Orders.size(); ++F)
                        {
                            if (!Orders[F].CanLoad)
                            {
                                continue;
                            }
                            BeginOrder(Failure, Orders[F].Discriminant);
                            const auto Emitted = EmitAtomicInst(Orders[Code].Value, Orders[F].Value);
                            INK_RETURN_IF(!Emitted, failExpression(Expr, "unsupported atomic operation"));
                            Complete(Emitted->first, Emitted->second);
                        }
                    }
                    else
                    {
                        const auto Emitted = EmitAtomicInst(Orders[Code].Value, llvm::AtomicOrdering::Monotonic);
                        INK_RETURN_IF(!Emitted, failExpression(Expr, "unsupported atomic operation"));
                        Complete(Emitted->first, Emitted->second);
                    }
                }
                Builder.SetInsertPoint(DoneBB);
                return FinishResult(DoneOkPhi, DoneValPhi);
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
                const hir::TypeId EnvType = Direct->Receiver->type();
                const bool HasCaptures = !Session.typeTable().get(EnvType).ClosureCaptures.empty();
                const auto* Reservation = ActiveBody ? findReservation(ActiveBody->CoroutinePlan, Site, hir::ReservationKind::Receiver, {}) : nullptr;
                if (HasCaptures)
                {
                    // Capturing async closure environments follow IndirectTransferParamPtr:
                    // caller allocates heap storage and transfers ownership into the coroutine frame.
                    const auto* EnvLayout = Session.layoutTable().findLayout(EnvType);
                    auto* Allocate = getOrDeclareRuntime(hir::runtime::HeapAlloc);
                    INK_RETURN_IF(!EnvLayout || !Allocate, Invalid("missing layout or runtime for async closure environment"));
                    auto* HeapEnv = allocateHeapStorage(Allocate, Abi.pointerSizedIntType(), *EnvLayout, Builder);
                    emitTrapIf(Builder.CreateIsNull(HeapEnv), hir::HirTrapKind::OutOfMemory, "async.closure_env.oom", "async.closure_env.ready", Builder);
                    ResultAddress TargetSlot{HeapEnv, llvm::Align(EnvLayout->ByteAlign)};
                    if (Reservation && Reservation->Slot.Index < ActiveBody->LocalSlots.size())
                    {
                        const ResultAddress Reserved = slotAddress(Reservation->Slot);
                        INK_RETURN_IF(!Reserved.Address, Invalid("cannot resolve async closure environment reservation"));
                        Builder.CreateAlignedStore(HeapEnv, Reserved.Address, Reserved.GuaranteedAlign);
                        const auto Live = ActiveBody->LocalSlots[Reservation->Slot.Index].DropFlag;
                        if (Live.valid())
                        {
                            emitDropFlagStore(Live, false, Builder);
                            HandoffFlags.push_back(Live);
                        }
                        INK_RETURN_IF(!emitInto(Direct->Receiver, TargetSlot, Builder), Invalid("cannot materialize async closure environment"));
                        emitDropFlagStore(Live, true, Builder);
                    }
                    else
                    {
                        INK_RETURN_IF(!emitInto(Direct->Receiver, TargetSlot, Builder), Invalid("cannot materialize async closure environment"));
                    }
                    SavedDirectClosureEnvPtr = HeapEnv;
                }
                else
                {
                    ResultAddress EnvStorage = Reservation ? slotAddress(Reservation->Slot) : temporaryStorage(EnvType, "async.closure_env");
                    INK_RETURN_IF(!EnvStorage.Address, Invalid("cannot reserve async closure environment storage"));
                    INK_RETURN_IF(!emitInto(Direct->Receiver, EnvStorage, Builder), Invalid("cannot materialize async closure environment"));
                    SavedDirectClosureEnvPtr = EnvStorage.Address;
                }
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
            const std::uint64_t StorageBytes = funcValueStorageBytes(Session.target());
            auto* VTableSlot = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), SavedTwoSlotCalleeAddr.Address, StorageBytes);
            auto* VTablePtr = Builder.CreateAlignedLoad(PtrTy, VTableSlot, PtrAlign, "fncall.vtable");
            auto* DispatchTy = Globals.funcDispatchTableType();
            if (Indirect->isExplicitCalleeMove())
            {
                auto* TakeSlot = Builder.CreateStructGEP(DispatchTy, VTablePtr, FuncDispatchTableField::TakeInvoke);
                SavedTwoSlotTakeFn = Builder.CreateAlignedLoad(PtrTy, TakeSlot, PtrAlign, "fncall.take");
                auto* InvokeFn = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(DispatchTy, VTablePtr, FuncDispatchTableField::Invoke), PtrAlign, "fncall.invoke");
                CalleeVal = Builder.CreateSelect(Builder.CreateIsNotNull(SavedTwoSlotTakeFn), SavedTwoSlotTakeFn, InvokeFn, "fncall.entry");
            }
            else
            {
                CalleeVal = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(DispatchTy, VTablePtr, FuncDispatchTableField::Invoke), PtrAlign, "fncall.invoke");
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
        llvm::CallInst* CallInst = nullptr;
        if (const auto* DirectFn = llvm::dyn_cast<llvm::Function>(CalleeVal); DirectFn != nullptr && DirectFn->isDeclaration())
        {
            const auto Arch = Session.target().arch();
            const bool HasHardwareSqrt = Arch == target::TargetArch::X86_64 || Arch == target::TargetArch::X86 || Arch == target::TargetArch::AArch64;
            const auto HasFeature = [&](std::string_view Feature)
            {
                return std::ranges::any_of(Session.target().machineFeatures(), [&](const std::string& Item)
                                           {
                                               return Item == Feature;
                                           });
            };
            const bool HasHardwareRound = Arch == target::TargetArch::AArch64 || ((Arch == target::TargetArch::X86_64 || Arch == target::TargetArch::X86) && HasFeature("+sse4.1"));
            const bool HasHardwareFma = Arch == target::TargetArch::AArch64 || ((Arch == target::TargetArch::X86_64 || Arch == target::TargetArch::X86) && HasFeature("+fma"));

            const auto EmitGuardedMemOp = [&](std::string_view Op, llvm::Value* DstPtr, llvm::Value* SecondArg, llvm::Value* LenVal) -> ExpressionResult
            {
                auto& Ctx = Abi.llvmContext();
                auto* NonZero = Builder.CreateICmpNE(LenVal, llvm::ConstantInt::get(LenVal->getType(), 0U), "mem.nz");
                auto* DoMemBB = llvm::BasicBlock::Create(Ctx, "mem.do", ActiveFunction);
                auto* DoneBB = llvm::BasicBlock::Create(Ctx, "mem.done", ActiveFunction);
                Builder.CreateCondBr(NonZero, DoMemBB, DoneBB);
                Builder.SetInsertPoint(DoMemBB);
                if (Op == "copy" || Op == "move")
                {
                    auto* EitherNull = Builder.CreateOr(Builder.CreateIsNull(DstPtr), Builder.CreateIsNull(SecondArg));
                    emitTrapIf(EitherNull, hir::HirTrapKind::NullDeref, "mem.null", "mem.nonnull", Builder);
                    if (Op == "copy")
                    {
                        Builder.CreateMemCpy(DstPtr, llvm::Align(1), SecondArg, llvm::Align(1), LenVal);
                    }
                    else
                    {
                        Builder.CreateMemMove(DstPtr, llvm::Align(1), SecondArg, llvm::Align(1), LenVal);
                    }
                }
                else
                {
                    emitTrapIf(Builder.CreateIsNull(DstPtr), hir::HirTrapKind::NullDeref, "mem.null", "mem.nonnull", Builder);
                    Builder.CreateMemSet(DstPtr, SecondArg, LenVal, llvm::Align(1));
                }
                Builder.CreateBr(DoneBB);
                Builder.SetInsertPoint(DoneBB);
                return ExpressionStatus::Void;
            };

            const auto EmitGuardedMemCmp = [&](llvm::Value* PtrA, llvm::Value* PtrB, llvm::Value* LenVal) -> ExpressionResult
            {
                auto& Ctx = Abi.llvmContext();
                auto* EntryBB = Builder.GetInsertBlock();
                auto* NonZero = Builder.CreateICmpNE(LenVal, llvm::ConstantInt::get(LenVal->getType(), 0U), "memcmp.nz");
                auto* DoCmpBB = llvm::BasicBlock::Create(Ctx, "memcmp.do", ActiveFunction);
                auto* DoneBB = llvm::BasicBlock::Create(Ctx, "memcmp.done", ActiveFunction);
                Builder.CreateCondBr(NonZero, DoCmpBB, DoneBB);
                Builder.SetInsertPoint(DoCmpBB);
                auto* EitherNull = Builder.CreateOr(Builder.CreateIsNull(PtrA), Builder.CreateIsNull(PtrB));
                emitTrapIf(EitherNull, hir::HirTrapKind::NullDeref, "memcmp.null", "memcmp.nonnull", Builder);
                auto* Raw = emitMemcmpCall(Builder, LlvmMod, Session.target(), PtrA, PtrB, LenVal);
                auto* Zero32 = Builder.getInt32(0);
                auto* Pos = Builder.CreateZExt(Builder.CreateICmpSGT(Raw, Zero32), Builder.getInt32Ty());
                auto* Neg = Builder.CreateZExt(Builder.CreateICmpSLT(Raw, Zero32), Builder.getInt32Ty());
                auto* Norm = Builder.CreateSub(Pos, Neg, "memcmp.norm");
                auto* CmpEndBB = Builder.GetInsertBlock();
                Builder.CreateBr(DoneBB);
                Builder.SetInsertPoint(DoneBB);
                auto* Phi = Builder.CreatePHI(Builder.getInt32Ty(), 2U, "memcmp.res");
                Phi->addIncoming(Builder.getInt32(0), EntryBB);
                Phi->addIncoming(Norm, CmpEndBB);
                if (Dest.Address)
                {
                    Builder.CreateAlignedStore(Phi, Dest.Address, Dest.GuaranteedAlign);
                }
                return Phi;
            };

            const auto ResolveMathIntrinsic = [&](std::string_view OpName, std::size_t ValueArgCount) -> llvm::Intrinsic::ID
            {
                if (OpName == "sqrt" && ValueArgCount == 1U && HasHardwareSqrt)
                {
                    return llvm::Intrinsic::sqrt;
                }
                if (OpName == "abs" && ValueArgCount == 1U)
                {
                    return llvm::Intrinsic::fabs;
                }
                if (OpName == "copysign" && ValueArgCount == 2U)
                {
                    return llvm::Intrinsic::copysign;
                }
                if (HasHardwareRound && ValueArgCount == 1U)
                {
                    if (OpName == "floor")
                    {
                        return llvm::Intrinsic::floor;
                    }
                    if (OpName == "ceil")
                    {
                        return llvm::Intrinsic::ceil;
                    }
                    if (OpName == "round")
                    {
                        return llvm::Intrinsic::round;
                    }
                    if (OpName == "trunc")
                    {
                        return llvm::Intrinsic::trunc;
                    }
                }
                if ((OpName == "fma" || OpName == "mulAdd") && ValueArgCount == 3U && HasHardwareFma)
                {
                    return llvm::Intrinsic::fma;
                }
                return llvm::Intrinsic::not_intrinsic;
            };

            const auto MarkPureCall = [&](llvm::CallInst& Call, llvm::Function* Fn, bool ReadsArgMemOnly)
            {
                const auto Effects = ReadsArgMemOnly ? llvm::MemoryEffects::argMemOnly(llvm::ModRefInfo::Ref) : llvm::MemoryEffects::none();
                Call.setMemoryEffects(Effects);
                Call.addFnAttr(llvm::Attribute::NoUnwind);
                Call.addFnAttr(llvm::Attribute::WillReturn);
                if (!ReadsArgMemOnly)
                {
                    Call.addFnAttr(llvm::Attribute::Speculatable);
                }
                if (Fn != nullptr)
                {
                    Fn->setMemoryEffects(Effects);
                    Fn->addFnAttr(llvm::Attribute::NoUnwind);
                    Fn->addFnAttr(llvm::Attribute::WillReturn);
                    if (!ReadsArgMemOnly)
                    {
                        Fn->addFnAttr(llvm::Attribute::Speculatable);
                    }
                }
            };

            std::string_view Sym = stripAotLlvmLiteralPrefix(DirectFn->getName());
            if (Sym.starts_with("___ink_"))
            {
                Sym.remove_prefix(1U);
            }
            if ((Sym == "__ink_mem_copy" || Sym == "__ink_mem_move" || Sym == "__ink_mem_set") && LlvmArgs.size() == 3U && ReturnRole == hir::LoweredReturnRole::Void)
            {
                const std::string_view Op = Sym == "__ink_mem_copy" ? "copy" : (Sym == "__ink_mem_move" ? "move" : "set");
                return EmitGuardedMemOp(Op, LlvmArgs[0], LlvmArgs[1], LlvmArgs[2]);
            }
            if (Sym == "__ink_mem_cmp" && LlvmArgs.size() == 3U && ReturnRole == hir::LoweredReturnRole::DirectScalarOrPtr)
            {
                return EmitGuardedMemCmp(LlvmArgs[0], LlvmArgs[1], LlvmArgs[2]);
            }
            llvm::Intrinsic::ID MathIntr = llvm::Intrinsic::not_intrinsic;
            bool IsPureMathPal = false;
            if ((Sym == "__ink_f32_pow" || Sym == "__ink_f64_pow") && LlvmArgs.size() == 2U && ReturnRole == hir::LoweredReturnRole::DirectScalarOrPtr)
            {
                if (const auto* ExpConst = llvm::dyn_cast<llvm::ConstantFP>(LlvmArgs[1]); ExpConst != nullptr && ExpConst->isExactlyValue(2.0))
                {
                    llvm::Value* Sq = Builder.CreateFMul(LlvmArgs[0], LlvmArgs[0], "pow.sq");
                    if (Dest.Address)
                    {
                        Builder.CreateAlignedStore(Sq, Dest.Address, Dest.GuaranteedAlign);
                    }
                    return Sq;
                }
                IsPureMathPal = true;
            }
            else if ((Sym.starts_with("__ink_f32_") || Sym.starts_with("__ink_f64_")) && Sym != "__ink_f32_to_string" && Sym != "__ink_f64_to_string" && Sym != "__ink_f64_to_fixed_buf")
            {
                const std::string_view OpName = Sym.substr(10U);
                MathIntr = ResolveMathIntrinsic(OpName, LlvmArgs.size());
                IsPureMathPal = (MathIntr == llvm::Intrinsic::not_intrinsic);
            }
            if (MathIntr != llvm::Intrinsic::not_intrinsic && ReturnRole == hir::LoweredReturnRole::DirectScalarOrPtr)
            {
                llvm::Function* IntrFn = llvm::Intrinsic::getOrInsertDeclaration(&LlvmMod, MathIntr, {Fixed.LlvmFuncType->getReturnType()});
                CallInst = Builder.CreateCall(IntrFn, LlvmArgs);
            }
            else if (IsPureMathPal && ReturnRole == hir::LoweredReturnRole::DirectScalarOrPtr)
            {
                CallInst = Builder.CreateCall(Fixed.LlvmFuncType, CalleeVal, LlvmArgs);
                Abi.applyCallAttributes(*CallInst, CallAbi);
                MarkPureCall(*CallInst, llvm::dyn_cast<llvm::Function>(CalleeVal), false);
            }
            else if (const auto* Direct = Expr.directTarget(); Direct != nullptr && Direct->Instance == nullptr && !IsDirectClosureCall)
            {
                const auto* CalleeMod = Session.getModule(sema::ModuleId{Direct->Callee.ModuleIndex});
                const auto* CalleeHdr = Session.findLoadedDeclHeader(Direct->Callee);
                if (CalleeMod != nullptr && CalleeHdr != nullptr && CalleeHdr->Name != core::NAME_None)
                {
                    const std::string_view ModPath = CalleeMod->canonicalPath();
                    const std::string_view FnName = core::NamePool::instance().text(CalleeHdr->Name);
                    if (ModPath == "std.core" && !CallSig.ReceiverType.valid() && LlvmArgs.size() == 3U && LlvmArgs[2]->getType() == Abi.pointerSizedIntType())
                    {
                        if (FnName == "writeBytes" && ReturnRole == hir::LoweredReturnRole::Void && LlvmArgs[0]->getType()->isPointerTy() && LlvmArgs[1]->getType()->isIntegerTy(8U))
                        {
                            return EmitGuardedMemOp("set", LlvmArgs[0], LlvmArgs[1], LlvmArgs[2]);
                        }
                        if (FnName == "compareBytes" && ReturnRole == hir::LoweredReturnRole::DirectScalarOrPtr && Fixed.LlvmFuncType->getReturnType()->isIntegerTy(32U) && LlvmArgs[0]->getType()->isPointerTy() && LlvmArgs[1]->getType()->isPointerTy())
                        {
                            return EmitGuardedMemCmp(LlvmArgs[0], LlvmArgs[1], LlvmArgs[2]);
                        }
                    }
                    else if (ModPath == "std.math" && ReturnRole == hir::LoweredReturnRole::DirectScalarOrPtr)
                    {
                        llvm::Type* RetTy = Fixed.LlvmFuncType->getReturnType();
                        const bool IsScalarFloatRet = RetTy->isFloatTy() || RetTy->isDoubleTy();
                        const bool IsFloatSelfMethod = IsScalarFloatRet && CallSig.ReceiverType.valid() && !LlvmArgs.empty() && LlvmArgs[0]->getType()->isPointerTy() && Session.typeTable().get(CallSig.ReceiverType).Kind == hir::SemTypeKind::Reference && Session.typeTable().get(CallSig.ReceiverType).ElementType == CallSig.ReturnType;
                        const bool IsScalarFloatTopLevel = IsScalarFloatRet && !CallSig.ReceiverType.valid() && !LlvmArgs.empty() && std::ranges::all_of(LlvmArgs, [&](llvm::Value* Arg)
                                                                                                                                                         {
                                                                                                                                                             return Arg->getType() == RetTy;
                                                                                                                                                         });
                        const bool IsFloatMethodArgsOk = IsFloatSelfMethod && std::ranges::all_of(std::span<llvm::Value*>(LlvmArgs).subspan(1U), [&](llvm::Value* Arg)
                                                                                                  {
                                                                                                      return Arg->getType() == RetTy;
                                                                                                  });
                        if (IsScalarFloatTopLevel || IsFloatMethodArgsOk)
                        {
                            const auto LoadSelfAndArgs = [&]() -> llvm::SmallVector<llvm::Value*, 4>
                            {
                                llvm::SmallVector<llvm::Value*, 4> Values;
                                Values.reserve(LlvmArgs.size());
                                if (IsFloatMethodArgsOk)
                                {
                                    Values.push_back(Builder.CreateAlignedLoad(RetTy, LlvmArgs[0], alignmentOfType(CallSig.ReturnType), "math.self"));
                                    for (std::size_t I = 1U; I < LlvmArgs.size(); ++I)
                                    {
                                        Values.push_back(LlvmArgs[I]);
                                    }
                                }
                                else
                                {
                                    Values.append(LlvmArgs.begin(), LlvmArgs.end());
                                }
                                return Values;
                            };
                            if (FnName == "pow" && LlvmArgs.size() == 2U)
                            {
                                if (const auto* ExpConst = llvm::dyn_cast<llvm::ConstantFP>(LlvmArgs[1]); ExpConst != nullptr && ExpConst->isExactlyValue(2.0))
                                {
                                    auto Vals = LoadSelfAndArgs();
                                    llvm::Value* Sq = Builder.CreateFMul(Vals[0], Vals[0], "pow.sq");
                                    if (Dest.Address)
                                    {
                                        Builder.CreateAlignedStore(Sq, Dest.Address, Dest.GuaranteedAlign);
                                    }
                                    return Sq;
                                }
                            }
                            if (const llvm::Intrinsic::ID StdMathIntr = ResolveMathIntrinsic(FnName, LlvmArgs.size()); StdMathIntr != llvm::Intrinsic::not_intrinsic)
                            {
                                auto Vals = LoadSelfAndArgs();
                                llvm::Function* IntrFn = llvm::Intrinsic::getOrInsertDeclaration(&LlvmMod, StdMathIntr, {RetTy});
                                CallInst = Builder.CreateCall(IntrFn, Vals);
                            }
                            else
                            {
                                CallInst = Builder.CreateCall(Fixed.LlvmFuncType, CalleeVal, LlvmArgs);
                                Abi.applyCallAttributes(*CallInst, CallAbi);
                                MarkPureCall(*CallInst, llvm::dyn_cast<llvm::Function>(CalleeVal), IsFloatMethodArgsOk);
                            }
                        }
                    }
                }
            }
        }
        if (CallInst == nullptr)
        {
            CallInst = Builder.CreateCall(Fixed.LlvmFuncType, CalleeVal, LlvmArgs);
            Abi.applyCallAttributes(*CallInst, CallAbi);
        }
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
