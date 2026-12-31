#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "runtime_layouts.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/Constants.h>

#include <algorithm>
#include <vector>

namespace ink::codegen
{
    bool FunctionEmitter::emitMakeClosure(const hir::HirMakeClosureExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Dest.Address || !canEmit(Builder), false);
        Dest = selectResultAddress(Dest, Builder);
        const auto* Layout = Session.layoutTable().findLayout(Expr.type());
        INK_RETURN_IF(!Layout, false);
        if (Expr.CaptureInits.empty())
        {
            Builder.CreateMemSet(Dest.Address, Builder.getInt8(0), Layout->ByteSize, Dest.GuaranteedAlign);
            return true;
        }
        INK_RETURN_IF(Expr.CaptureInits.size() != Layout->Fields.size(), false);
        for (std::size_t I = 0U; I < Expr.CaptureInits.size(); ++I)
        {
            const auto Field = fieldAddress(Expr.type(), Dest, I, Builder);
            INK_RETURN_IF(!emitInto(Expr.CaptureInits[I], Field, Builder), false);
        }
        return true;
    }

    llvm::Value* FunctionEmitter::emitClosureToFuncPtr(const hir::HirCastExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Expr.Operand, nullptr);
        if (Expr.Operand->kind() != hir::HirExprKind::MakeClosure && Expr.Operand->kind() != hir::HirExprKind::SlotRef && Expr.Operand->kind() != hir::HirExprKind::ConstVal)
        {
            // Preserve any side effects in the operand expression before yielding the forwarding stub.
            if (emitExpression(Expr.Operand, Builder).stopsControlFlow())
            {
                return nullptr;
            }
        }
        const sema::ClosureEntryKey Key{Expr.Operand->type(), Expr.type()};
        auto* Stub = Globals.getOrDeclareClosureEntry(Key);
        if (!Stub)
        {
            fail(Expr, "cannot declare single-slot closure forwarding stub");
            return nullptr;
        }
        return Stub;
    }

    bool FunctionEmitter::emitFuncNameToFuncValue(const hir::HirCastExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Dest.Address || !Expr.Operand || !canEmit(Builder), false);
        const auto* FRef = hir::dynCast<hir::HirFuncRefExpr>(Expr.Operand);
        INK_RETURN_IF(!FRef, false);
        const auto& DstInfo = Session.typeTable().get(Expr.type());
        INK_RETURN_IF(DstInfo.Kind != hir::SemTypeKind::Function || !DstInfo.FuncSig, false);
        const auto* Detail = Session.findFunctionDetail(FRef->FuncDef, FRef->InstanceKey);
        INK_RETURN_IF(!Detail, false);
        auto* TargetFn = getOrDeclareFunction(FRef->FuncDef, FRef->InstanceKey, Detail->Signature.CanonicalSig, sema::MachineLinkageKind::ExternalDecl);
        INK_RETURN_IF(!TargetFn, false);
        auto* VTable = Globals.getOrEmitFuncDispatchTable(sema::FuncDispatchTargetKind::NamedFunc, FRef->FuncDef, FRef->InstanceKey, Expr.type(), *DstInfo.FuncSig);
        INK_RETURN_IF(!VTable, false);

        Dest = selectResultAddress(Dest, Builder);
        const std::uint64_t StorageBytes = funcValueStorageBytes(Session.target());
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
        Builder.CreateMemSet(Dest.Address, Builder.getInt8(0), StorageBytes, Dest.GuaranteedAlign);
        auto* VTableSlot = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), Dest.Address, StorageBytes);
        Builder.CreateAlignedStore(VTable, VTableSlot, PtrAlign);
        return true;
    }

    bool FunctionEmitter::emitFuncPtrToFuncValue(const hir::HirCastExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Dest.Address || !Expr.Operand || !canEmit(Builder), false);
        const auto& DstInfo = Session.typeTable().get(Expr.type());
        INK_RETURN_IF(DstInfo.Kind != hir::SemTypeKind::Function || !DstInfo.FuncSig, false);
        auto* FnPtr = emitRvalue(Expr.Operand, Builder);
        INK_RETURN_IF(!FnPtr || !FnPtr->getType()->isPointerTy(), false);

        // Converting a null func_ptr to two-slot Ink func traps immediately at the conversion site!
        emitTrapIf(Builder.CreateIsNull(FnPtr), hir::HirTrapKind::NullFuncPtrToFunc, "fnptr.null", "fnptr.ok", Builder);
        INK_RETURN_IF(!canEmit(Builder), false);

        auto* VTable = Globals.getOrEmitFuncDispatchTable(sema::FuncDispatchTargetKind::FuncPtrAdapter, {}, nullptr, Expr.type(), *DstInfo.FuncSig);
        INK_RETURN_IF(!VTable, false);

        Dest = selectResultAddress(Dest, Builder);
        const std::uint64_t StorageBytes = funcValueStorageBytes(Session.target());
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
        Builder.CreateAlignedStore(FnPtr, Dest.Address, Dest.GuaranteedAlign);
        auto* VTableSlot = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), Dest.Address, StorageBytes);
        Builder.CreateAlignedStore(VTable, VTableSlot, PtrAlign);
        return true;
    }

    bool FunctionEmitter::emitEraseClosureToFuncValue(const hir::HirCastExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Dest.Address || !Expr.Operand || !canEmit(Builder), false);
        const hir::TypeId ClosureTy = Expr.Operand->type();
        const auto& ClosureInfo = Session.typeTable().get(ClosureTy);
        const auto& DstInfo = Session.typeTable().get(Expr.type());
        INK_RETURN_IF(ClosureInfo.Kind != hir::SemTypeKind::Closure || !ClosureInfo.NominalDef.valid() || DstInfo.Kind != hir::SemTypeKind::Function || !DstInfo.FuncSig, false);

        const auto* Layout = Session.layoutTable().findLayout(ClosureTy);
        INK_RETURN_IF(!Layout, false);

        Dest = selectResultAddress(Dest, Builder);
        const std::uint64_t StorageBytes = funcValueStorageBytes(Session.target());
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
        const ClosureStorageMode Mode = Session.layoutTable().closureStorageMode(ClosureTy);

        const auto WriteClosureInto = [&](ResultAddress TargetAddr) -> bool
        {
            if (Expr.Operand->category() != hir::PlaceCategory::Rvalue)
            {
                const auto SrcAddr = emitPlaceAddr(Expr.Operand, Builder);
                return SrcAddr.Address && emitCopy(ClosureTy, SrcAddr, TargetAddr, Builder);
            }
            return emitInto(Expr.Operand, TargetAddr, Builder);
        };

        if (Mode == ClosureStorageMode::ZeroCapture)
        {
            if (Expr.Operand->kind() != hir::HirExprKind::MakeClosure && Expr.Operand->kind() != hir::HirExprKind::SlotRef)
            {
                if (emitExpression(Expr.Operand, Builder).stopsControlFlow())
                {
                    return false;
                }
            }
            Builder.CreateMemSet(Dest.Address, Builder.getInt8(0), StorageBytes, Dest.GuaranteedAlign);
        }
        else if (Mode == ClosureStorageMode::Inline)
        {
            Builder.CreateMemSet(Dest.Address, Builder.getInt8(0), StorageBytes, Dest.GuaranteedAlign);
            const ResultAddress InlineDest{Dest.Address, std::max(Dest.GuaranteedAlign, llvm::Align(Layout->ByteAlign))};
            INK_RETURN_IF(!WriteClosureInto(InlineDest), false);
        }
        else
        {
            auto* AllocFn = getOrDeclareRuntime(hir::runtime::HeapAlloc);
            INK_RETURN_IF(!AllocFn, false);
            auto* HeapPtr = allocateHeapStorage(AllocFn, Abi.pointerSizedIntType(), *Layout, Builder);
            emitTrapIf(Builder.CreateIsNull(HeapPtr), hir::HirTrapKind::OutOfMemory, "closure.oom", "closure.alloc_ok", Builder);
            INK_RETURN_IF(!canEmit(Builder), false);
            INK_RETURN_IF(!WriteClosureInto({HeapPtr, llvm::Align(Layout->ByteAlign)}), false);
            Builder.CreateAlignedStore(HeapPtr, Dest.Address, Dest.GuaranteedAlign);
        }

        auto* VTable = Globals.getOrEmitFuncDispatchTable(sema::FuncDispatchTargetKind::Closure, ClosureInfo.NominalDef, ClosureInfo.InstanceKey, ClosureTy, *DstInfo.FuncSig);
        INK_RETURN_IF(!VTable, false);
        auto* VTableSlot = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), Dest.Address, StorageBytes);
        Builder.CreateAlignedStore(VTable, VTableSlot, PtrAlign);
        return true;
    }

    bool FunctionEmitter::emitForwardingCall(llvm::Function& WrapperFn, const LoweredFuncAbi& WrapperAbi, llvm::Value* TargetCallee, const hir::SemFuncSig& TargetSig, bool TargetHasClosureEnv, llvm::Value* EnvPtr, llvm::IRBuilder<>& Builder, llvm::function_ref<void(llvm::IRBuilder<>&)> AfterCallBeforeRet)
    {
        const auto TargetAbi = Abi.lowerFunctionSignature(TargetSig, TargetHasClosureEnv);
        INK_RETURN_IF(!TargetAbi || WrapperAbi.ParamMappings.size() != TargetAbi->ParamMappings.size(), false);

        const auto& TargetPhys = TargetAbi->Physical;
        std::vector<llvm::Value*> TargetArgs(TargetPhys.Params.size(), nullptr);
        for (std::size_t I = 0U; I < TargetArgs.size(); ++I)
        {
            if (TargetPhys.Params[I].Role == hir::LoweredParamRole::InRegPadding)
            {
                TargetArgs[I] = llvm::UndefValue::get(Builder.getInt32Ty());
            }
        }

        // 1. Return slot setup.
        ResultAddress TempRetSlot;
        bool ReuseCallerSret = false;
        if (TargetAbi->HasSretParam)
        {
            if (WrapperAbi.HasSretParam)
            {
                TargetArgs[TargetAbi->SretArgIndex] = WrapperFn.getArg(WrapperAbi.SretArgIndex);
                ReuseCallerSret = true;
            }
            else
            {
                TempRetSlot = temporaryStorage(TargetSig.ReturnType, "fwd.ret");
                INK_RETURN_IF(!TempRetSlot.Address, false);
                TargetArgs[TargetAbi->SretArgIndex] = TempRetSlot.Address;
            }
        }
        else if (WrapperAbi.HasSretParam && TargetPhys.ReturnRole == hir::LoweredReturnRole::DirectAggregate)
        {
            TempRetSlot = {WrapperFn.getArg(WrapperAbi.SretArgIndex), alignmentOfType(TargetSig.ReturnType)};
        }

        // 2. Closure environment pointer (if target takes one).
        if (TargetAbi->HasClosureEnvParam)
        {
            TargetArgs[TargetAbi->ClosureEnvArgIndex] = EnvPtr ? EnvPtr : llvm::ConstantPointerNull::get(Builder.getPtrTy());
        }

        // 3. Marshal each logical parameter from WrapperAbi to TargetAbi.
        for (std::size_t P = 0U; P < TargetSig.Params.size(); ++P)
        {
            const auto& SrcMap = WrapperAbi.ParamMappings[P];
            const auto& DstMap = TargetAbi->ParamMappings[P];
            const hir::TypeId ParamTy = TargetSig.Params[P].Type;
            const bool Identical = SrcMap.Role == DstMap.Role && SrcMap.LlvmArgCount == DstMap.LlvmArgCount && SrcMap.CoercedTypes == DstMap.CoercedTypes;
            if (Identical)
            {
                for (std::uint32_t K = 0U; K < DstMap.LlvmArgCount; ++K)
                {
                    TargetArgs[DstMap.FirstLlvmArgIndex + K] = WrapperFn.getArg(SrcMap.FirstLlvmArgIndex + K);
                }
                continue;
            }

            // Re-marshal across differing physical conventions (e.g., C ABI -> Ink ABI forwarding stub).
            ResultAddress ParamSlot;
            if (SrcMap.Role == hir::LoweredParamRole::IndirectOwnedParamPtr || SrcMap.Role == hir::LoweredParamRole::IndirectCallerCopyPtr || SrcMap.Role == hir::LoweredParamRole::IndirectByValPtr || SrcMap.Role == hir::LoweredParamRole::IndirectTransferParamPtr)
            {
                const std::uint64_t SrcAlign = WrapperAbi.Physical.Params[SrcMap.FirstLlvmArgIndex].ExplicitAlign;
                ParamSlot = {WrapperFn.getArg(SrcMap.FirstLlvmArgIndex), SrcAlign > 0U ? llvm::Align(SrcAlign) : alignmentOfType(ParamTy)};
            }
            else
            {
                ParamSlot = temporaryStorage(ParamTy, "fwd.param");
                INK_RETURN_IF(!ParamSlot.Address, false);
                if (SrcMap.Role == hir::LoweredParamRole::DirectScalarOrPtr)
                {
                    llvm::Value* ArgVal = WrapperFn.getArg(SrcMap.FirstLlvmArgIndex);
                    if (Abi.isBoolCAbiScalar(ParamTy, WrapperAbi.Physical.Params[SrcMap.FirstLlvmArgIndex]))
                    {
                        ArgVal = convertI1ToStorageBool(ArgVal, Builder);
                    }
                    Builder.CreateAlignedStore(ArgVal, ParamSlot.Address, ParamSlot.GuaranteedAlign);
                }
                else
                {
                    for (std::uint32_t K = 0U; K < SrcMap.LlvmArgCount; ++K)
                    {
                        INK_RETURN_IF(!unpackComponent(WrapperFn.getArg(SrcMap.FirstLlvmArgIndex + K), ParamSlot, WrapperAbi.Physical.Params[SrcMap.FirstLlvmArgIndex + K].Type, Builder), false);
                    }
                }
            }

            if (DstMap.Role == hir::LoweredParamRole::DirectScalarOrPtr)
            {
                llvm::Value* Loaded = Builder.CreateAlignedLoad(Abi.lowerStorageType(ParamTy), ParamSlot.Address, ParamSlot.GuaranteedAlign);
                if (Abi.isBoolCAbiScalar(ParamTy, TargetPhys.Params[DstMap.FirstLlvmArgIndex]))
                {
                    Loaded = convertStorageBoolToI1(Loaded, Builder);
                }
                TargetArgs[DstMap.FirstLlvmArgIndex] = Loaded;
            }
            else if (DstMap.Role == hir::LoweredParamRole::IndirectOwnedParamPtr || DstMap.Role == hir::LoweredParamRole::IndirectCallerCopyPtr || DstMap.Role == hir::LoweredParamRole::IndirectByValPtr || DstMap.Role == hir::LoweredParamRole::IndirectTransferParamPtr)
            {
                TargetArgs[DstMap.FirstLlvmArgIndex] = ParamSlot.Address;
            }
            else
            {
                for (std::uint32_t K = 0U; K < DstMap.LlvmArgCount; ++K)
                {
                    TargetArgs[DstMap.FirstLlvmArgIndex + K] = packComponent(ParamSlot, TargetPhys.Params[DstMap.FirstLlvmArgIndex + K].Type, Builder);
                    INK_RETURN_IF(!TargetArgs[DstMap.FirstLlvmArgIndex + K], false);
                }
            }
        }

        // 4. Invoke target and marshal return value.
        auto* Call = Builder.CreateCall(TargetAbi->LlvmFuncType, TargetCallee, TargetArgs);
        Call->setCallingConv(TargetAbi->CallingConv);
        Abi.applyCallAttributes(*Call, LoweredCallAbi{.Fixed = *TargetAbi});

        const auto FinishWithCleanup = [&]()
        {
            if (AfterCallBeforeRet)
            {
                AfterCallBeforeRet(Builder);
            }
        };

        const auto WrapRet = WrapperAbi.Physical.ReturnRole;
        const auto TgtRet = TargetPhys.ReturnRole;
        if (WrapRet == hir::LoweredReturnRole::Void)
        {
            FinishWithCleanup();
            Builder.CreateRetVoid();
            return true;
        }
        if (ReuseCallerSret)
        {
            FinishWithCleanup();
            Builder.CreateRetVoid();
            return true;
        }
        if (WrapRet == hir::LoweredReturnRole::DirectScalarOrPtr && TgtRet == hir::LoweredReturnRole::DirectScalarOrPtr)
        {
            llvm::Value* RetVal = Call;
            const bool TgtBool = Abi.isBoolCAbiReturn(TargetSig.ReturnType, TargetPhys);
            const bool WrapBool = Abi.isBoolCAbiReturn(TargetSig.ReturnType, WrapperAbi.Physical);
            if (TgtBool && !WrapBool)
            {
                RetVal = convertI1ToStorageBool(RetVal, Builder);
            }
            else if (!TgtBool && WrapBool)
            {
                RetVal = convertStorageBoolToI1(RetVal, Builder);
            }
            FinishWithCleanup();
            Builder.CreateRet(RetVal);
            return true;
        }
        if (WrapRet == hir::LoweredReturnRole::DirectAggregate && TgtRet == hir::LoweredReturnRole::DirectAggregate && WrapperAbi.LlvmFuncType->getReturnType() == TargetAbi->LlvmFuncType->getReturnType())
        {
            FinishWithCleanup();
            Builder.CreateRet(Call);
            return true;
        }

        // Cross-role aggregate return marshaling (DirectAggregate <-> Sret).
        if (!TempRetSlot.Address)
        {
            TempRetSlot = temporaryStorage(TargetSig.ReturnType, "fwd.ret");
            INK_RETURN_IF(!TempRetSlot.Address, false);
        }
        if (TgtRet == hir::LoweredReturnRole::DirectAggregate)
        {
            INK_RETURN_IF(!unpackReturn(Call, TempRetSlot, TargetPhys.ReturnType, Builder), false);
        }
        else if (TgtRet == hir::LoweredReturnRole::DirectScalarOrPtr)
        {
            llvm::Value* Val = Abi.isBoolCAbiReturn(TargetSig.ReturnType, TargetPhys) ? convertI1ToStorageBool(Call, Builder) : static_cast<llvm::Value*>(Call);
            Builder.CreateAlignedStore(Val, TempRetSlot.Address, TempRetSlot.GuaranteedAlign);
        }

        if (WrapperAbi.HasSretParam)
        {
            if (TempRetSlot.Address != WrapperFn.getArg(WrapperAbi.SretArgIndex))
            {
                auto* RetTy = Abi.lowerStorageType(TargetSig.ReturnType);
                const auto Size = LlvmMod.getDataLayout().getTypeAllocSize(RetTy).getFixedValue();
                Builder.CreateMemCpy(WrapperFn.getArg(WrapperAbi.SretArgIndex), alignmentOfType(TargetSig.ReturnType), TempRetSlot.Address, TempRetSlot.GuaranteedAlign, Size);
            }
            FinishWithCleanup();
            Builder.CreateRetVoid();
            return true;
        }
        if (WrapRet == hir::LoweredReturnRole::DirectScalarOrPtr)
        {
            llvm::Value* Val = Builder.CreateAlignedLoad(Abi.lowerStorageType(TargetSig.ReturnType), TempRetSlot.Address, TempRetSlot.GuaranteedAlign);
            if (Abi.isBoolCAbiReturn(TargetSig.ReturnType, WrapperAbi.Physical))
            {
                Val = convertStorageBoolToI1(Val, Builder);
            }
            FinishWithCleanup();
            Builder.CreateRet(Val);
            return true;
        }
        ActiveAbi = WrapperAbi;
        auto* Packed = packReturn(TempRetSlot, Builder);
        INK_RETURN_IF(!Packed, false);
        FinishWithCleanup();
        Builder.CreateRet(Packed);
        return true;
    }

    bool FunctionEmitter::emitPendingClosureAndFuncThunks()
    {
        std::size_t EntryCursor = 0U;
        std::size_t ThunkCursor = 0U;
        while (EntryCursor < Globals.pendingClosureEntries().size() || ThunkCursor < Globals.pendingFuncDispatchThunks().size())
        {
            while (EntryCursor < Globals.pendingClosureEntries().size())
            {
                const auto Item = Globals.pendingClosureEntries()[EntryCursor++];
                if (!Item.Fn || !Item.Fn->empty())
                {
                    continue;
                }
                const auto& ClosureInfo = Session.typeTable().get(Item.Key.ClosureType);
                const auto& TargetInfo = Session.typeTable().get(Item.Key.TargetFuncType);
                INK_RETURN_IF(ClosureInfo.Kind != hir::SemTypeKind::Closure || !ClosureInfo.NominalDef.valid() || !ClosureInfo.FuncSig || !TargetInfo.FuncSig, false);
                auto* TargetBodyFn = getOrDeclareFunction(ClosureInfo.NominalDef, ClosureInfo.InstanceKey, *ClosureInfo.FuncSig, sema::MachineLinkageKind::ExternalDecl, 0U, hir::SynthLifecycleTag::None, true);
                const auto WrapperAbi = Abi.lowerFunctionSignature(*TargetInfo.FuncSig, false);
                INK_RETURN_IF(!TargetBodyFn || !WrapperAbi, false);

                ActiveFunction = Item.Fn;
                ActiveBody = nullptr;
                ActiveAbi = *WrapperAbi;
                llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Abi.llvmContext(), "entry", Item.Fn));
                const bool Ok = emitForwardingCall(*Item.Fn, *WrapperAbi, TargetBodyFn, *ClosureInfo.FuncSig, true, llvm::ConstantPointerNull::get(Builder.getPtrTy()), Builder);
                ActiveFunction = nullptr;
                INK_RETURN_IF(!Ok || Failed, false);
            }

            while (ThunkCursor < Globals.pendingFuncDispatchThunks().size())
            {
                const auto Item = Globals.pendingFuncDispatchThunks()[ThunkCursor++];
                const auto InvokeAbi = Abi.lowerFunctionSignature(Item.Sig, true);
                INK_RETURN_IF(!InvokeAbi, false);

                // 1. Emit invoker_fn
                if (Item.InvokeFn && Item.InvokeFn->empty())
                {
                    ActiveFunction = Item.InvokeFn;
                    ActiveBody = nullptr;
                    ActiveAbi = *InvokeAbi;
                    llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Abi.llvmContext(), "entry", Item.InvokeFn));
                    llvm::Value* StoragePtr = Item.InvokeFn->getArg(InvokeAbi->ClosureEnvArgIndex);
                    bool Ok = false;
                    if (Item.TargetKind == sema::FuncDispatchTargetKind::NamedFunc)
                    {
                        const auto* Detail = Session.findFunctionDetail(Item.TargetDef, Item.InstanceKey);
                        auto* TargetFn = Detail ? getOrDeclareFunction(Item.TargetDef, Item.InstanceKey, Detail->Signature.CanonicalSig, sema::MachineLinkageKind::ExternalDecl) : nullptr;
                        Ok = TargetFn != nullptr && emitForwardingCall(*Item.InvokeFn, *InvokeAbi, TargetFn, Detail->Signature.CanonicalSig, false, nullptr, Builder);
                    }
                    else if (Item.TargetKind == sema::FuncDispatchTargetKind::FuncPtrAdapter)
                    {
                        auto* FnPtr = Builder.CreateAlignedLoad(Builder.getPtrTy(), StoragePtr, llvm::Align(Session.target().pointerAlignment()), "fnptr.load");
                        Ok = emitForwardingCall(*Item.InvokeFn, *InvokeAbi, FnPtr, Item.Sig, false, nullptr, Builder);
                    }
                    else if (Item.TargetKind == sema::FuncDispatchTargetKind::Closure)
                    {
                        const auto& ClosureInfo = Session.typeTable().get(Item.ClosureOrFuncType);
                        auto* ClosureBodyFn = ClosureInfo.FuncSig ? getOrDeclareFunction(Item.TargetDef, Item.InstanceKey, *ClosureInfo.FuncSig, sema::MachineLinkageKind::ExternalDecl, 0U, hir::SynthLifecycleTag::None, true) : nullptr;
                        if (ClosureBodyFn)
                        {
                            llvm::Value* EnvPtr = llvm::ConstantPointerNull::get(Builder.getPtrTy());
                            if (Item.StorageMode == ClosureStorageMode::Inline)
                            {
                                EnvPtr = StoragePtr;
                            }
                            else if (Item.StorageMode == ClosureStorageMode::Heap)
                            {
                                EnvPtr = Builder.CreateAlignedLoad(Builder.getPtrTy(), StoragePtr, llvm::Align(Session.target().pointerAlignment()), "closure.heap_env");
                            }
                            const auto* ClosureHdr = Session.findLoadedDeclHeader(Item.TargetDef);
                            if (ClosureHdr && ClosureHdr->IsAsync && Item.StorageMode != ClosureStorageMode::ZeroCapture)
                            {
                                // For an async capturing closure called normally (non-move), allocate a heap transfer slot
                                // and copy the environment into it; the coroutine factory adopts ownership and frees it at terminal state.
                                const auto* Layout = Session.layoutTable().findLayout(Item.ClosureOrFuncType);
                                auto* Allocate = getOrDeclareRuntime(hir::runtime::HeapAlloc);
                                if (Layout && Allocate)
                                {
                                    auto* HeapEnv = allocateHeapStorage(Allocate, Abi.pointerSizedIntType(), *Layout, Builder);
                                    emitTrapIf(Builder.CreateIsNull(HeapEnv), hir::HirTrapKind::OutOfMemory, "async.env_copy.oom", "async.env_copy.ready", Builder);
                                    const ResultAddress HeapDest{HeapEnv, llvm::Align(Layout->ByteAlign)};
                                    if (emitCopy(Item.ClosureOrFuncType, {EnvPtr, alignmentOfType(Item.ClosureOrFuncType)}, HeapDest, Builder))
                                    {
                                        Ok = emitForwardingCall(*Item.InvokeFn, *InvokeAbi, ClosureBodyFn, *ClosureInfo.FuncSig, true, HeapEnv, Builder);
                                    }
                                }
                            }
                            else
                            {
                                Ok = emitForwardingCall(*Item.InvokeFn, *InvokeAbi, ClosureBodyFn, *ClosureInfo.FuncSig, true, EnvPtr, Builder);
                            }
                        }
                    }
                    ActiveFunction = nullptr;
                    INK_RETURN_IF(!Ok || Failed, false);
                }

                // 2. Emit destroy_fn
                if (Item.DestroyFn && Item.DestroyFn->empty())
                {
                    ActiveFunction = Item.DestroyFn;
                    ActiveBody = nullptr;
                    llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Abi.llvmContext(), "entry", Item.DestroyFn));
                    llvm::Value* StoragePtr = Item.DestroyFn->getArg(0U);
                    const auto* Layout = Session.layoutTable().findLayout(Item.ClosureOrFuncType);
                    INK_RETURN_IF(!Layout, false);
                    if (Item.StorageMode == ClosureStorageMode::Inline)
                    {
                        emitDrop(Item.ClosureOrFuncType, {StoragePtr, llvm::Align(Layout->ByteAlign)}, Builder);
                    }
                    else if (Item.StorageMode == ClosureStorageMode::Heap)
                    {
                        auto* HeapPtr = Builder.CreateAlignedLoad(Builder.getPtrTy(), StoragePtr, llvm::Align(Session.target().pointerAlignment()), "closure.heap");
                        if (!hir::hasTypeFlag(Session.typeTable().get(Item.ClosureOrFuncType).Flags, hir::TypeFlags::HasTrivialDrop))
                        {
                            emitDrop(Item.ClosureOrFuncType, {HeapPtr, llvm::Align(Layout->ByteAlign)}, Builder);
                        }
                        auto* FreeFn = getOrDeclareRuntime(hir::runtime::HeapFree);
                        INK_RETURN_IF(!FreeFn, false);
                        freeHeapStorage(FreeFn, Abi.pointerSizedIntType(), *Layout, HeapPtr, Builder);
                    }
                    if (canEmit(Builder))
                    {
                        Builder.CreateRetVoid();
                    }
                    ActiveFunction = nullptr;
                    INK_RETURN_IF(Failed, false);
                }

                // 3. Emit take_invoker_fn (for explicit move call on capturing async closures).
                if (Item.TakeInvokeFn && Item.TakeInvokeFn->empty())
                {
                    ActiveFunction = Item.TakeInvokeFn;
                    ActiveBody = nullptr;
                    ActiveAbi = *InvokeAbi;
                    llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Abi.llvmContext(), "entry", Item.TakeInvokeFn));
                    llvm::Value* StoragePtr = Item.TakeInvokeFn->getArg(InvokeAbi->ClosureEnvArgIndex);
                    const auto& ClosureInfo = Session.typeTable().get(Item.ClosureOrFuncType);
                    auto* ClosureBodyFn = ClosureInfo.FuncSig ? getOrDeclareFunction(Item.TargetDef, Item.InstanceKey, *ClosureInfo.FuncSig, sema::MachineLinkageKind::ExternalDecl, 0U, hir::SynthLifecycleTag::None, true) : nullptr;
                    const auto* Layout = Session.layoutTable().findLayout(Item.ClosureOrFuncType);
                    llvm::Value* TransferEnvPtr = nullptr;
                    if (Item.StorageMode == ClosureStorageMode::Heap)
                    {
                        // Heap-backed closure storage is transferred directly to the coroutine factory without freeing here.
                        TransferEnvPtr = Builder.CreateAlignedLoad(Builder.getPtrTy(), StoragePtr, llvm::Align(Session.target().pointerAlignment()), "closure.take_env");
                    }
                    else if (Item.StorageMode == ClosureStorageMode::Inline && Layout)
                    {
                        if (auto* Allocate = getOrDeclareRuntime(hir::runtime::HeapAlloc))
                        {
                            TransferEnvPtr = allocateHeapStorage(Allocate, Abi.pointerSizedIntType(), *Layout, Builder);
                            emitTrapIf(Builder.CreateIsNull(TransferEnvPtr), hir::HirTrapKind::OutOfMemory, "closure.take_env.oom", "closure.take_env.ready", Builder);
                            Builder.CreateMemCpy(TransferEnvPtr, llvm::Align(Layout->ByteAlign), StoragePtr, llvm::Align(Layout->ByteAlign), Layout->ByteSize);
                        }
                    }
                    const bool Ok = ClosureBodyFn != nullptr && TransferEnvPtr != nullptr && emitForwardingCall(*Item.TakeInvokeFn, *InvokeAbi, ClosureBodyFn, *ClosureInfo.FuncSig, true, TransferEnvPtr, Builder);
                    ActiveFunction = nullptr;
                    INK_RETURN_IF(!Ok || Failed, false);
                }
            }
        }
        return true;
    }
} // namespace ink::codegen
