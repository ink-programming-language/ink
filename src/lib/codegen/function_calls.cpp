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
                        if (const auto* Detail = Session.findFunctionDetail(It->second[Virtual->SlotIndex].Requirement.MethodDef))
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
            INK_RETURN_IF(Target->Kind == RawAlloc || Target->Kind == RawFree || Target->Kind == RawAllocArray || Target->Kind == RawFreeArray, emitBuffer(Expr, *Target, Dest, Builder));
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
            auto* Target = getOrDeclareFunction(Direct->Callee, Direct->Instance, CallSig, sema::MachineLinkageKind::ExternalDecl, 0U, hir::SynthLifecycleTag::None, IsDirectClosureCall);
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
            const auto* FnDetail = Session.findFunctionDetail(BindIt->second[Virtual->SlotIndex].Requirement.MethodDef);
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
