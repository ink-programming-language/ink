#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/Constants.h>

#include <algorithm>
#include <utility>

namespace ink::codegen
{
    LexicalCleanupStack::LexicalCleanupStack(const hir::HirFuncBody& Body)
        : Body(Body),
          DeferPrefixEnds(Body.CleanupScopes.size(), 0U)
    {
    }

    void LexicalCleanupStack::enterScope(hir::CleanupScopeId Scope)
    {
        if (Scope.valid() && Scope.Index < DeferPrefixEnds.size())
        {
            DeferPrefixEnds[Scope.Index] = 0U;
        }
    }

    void LexicalCleanupStack::recordDefer(hir::CleanupScopeId Scope, std::uint32_t ActionIndex)
    {
        if (Scope.valid() && Scope.Index < DeferPrefixEnds.size())
        {
            const std::size_t NextEnd = static_cast<std::size_t>(ActionIndex) + 1U;
            if (NextEnd > DeferPrefixEnds[Scope.Index])
            {
                DeferPrefixEnds[Scope.Index] = NextEnd;
            }
        }
    }

    void LexicalCleanupStack::leaveScope(hir::CleanupScopeId Scope)
    {
        if (Scope.valid() && Scope.Index < DeferPrefixEnds.size())
        {
            DeferPrefixEnds[Scope.Index] = 0U;
        }
    }

    void LexicalCleanupStack::emitCleanupChain(FunctionEmitter& Emitter, llvm::IRBuilder<>& IrBuilder, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope)
    {
        hir::CleanupScopeId Cursor = FromScope;
        while (Cursor.valid() && Cursor != StopBeforeScope && Cursor.Index < Body.CleanupScopes.size())
        {
            const hir::HirCleanupScope& ScopeMeta = Body.CleanupScopes[Cursor.Index];
            const std::size_t Limit = std::min(DeferPrefixEnds[Cursor.Index], ScopeMeta.Actions.size());
            for (std::size_t I = ScopeMeta.Actions.size(); I > 0U; --I)
            {
                const hir::HirCleanupAction& Action = ScopeMeta.Actions[I - 1U];
                if (Action.Kind == hir::CleanupActionKind::Inactive || (Action.Kind == hir::CleanupActionKind::DeferStmtBlock && I > Limit))
                {
                    continue;
                }
                if (Action.Kind == hir::CleanupActionKind::DeferStmtBlock && Action.DeferBody != nullptr)
                {
                    if (IrBuilder.GetInsertBlock()->getTerminator() != nullptr)
                    {
                        break;
                    }
                    Emitter.emitBlock(Action.DeferBody, IrBuilder);
                    INK_RETURN_IF(Emitter.Failed);
                    continue;
                }
                if (Action.Kind != hir::CleanupActionKind::DeferStmtBlock)
                {
                    Emitter.emitSlotCleanup(Action.TargetSlot, Action.ConditionFlag, Action.PartialMoveExclusions, IrBuilder);
                    INK_RETURN_IF(!Emitter.canEmit(IrBuilder));
                    continue;
                }
                Emitter.fail(Body.Source, Body.Span, "missing deferred block");
                return;
            }
            if (Cursor == Body.ParamCleanupScope && !Body.CoroutinePlan && Emitter.canEmit(IrBuilder))
            {
                // Ordinary functions returning a coroutine handle share the
                // transfer ABI with factories. The former release storage
                // here even for moved or trivially destructible parameters.
                const auto& Params = Emitter.ActiveAbi.Physical.Params;
                for (std::size_t I = Params.size(); I > 0U; --I)
                {
                    const auto& Param = Params[I - 1U];
                    if (Param.Role != hir::LoweredParamRole::IndirectTransferParamPtr)
                    {
                        continue;
                    }
                    const auto* Layout = Emitter.Session.layoutTable().findLayout(Param.StorageType);
                    auto* Free = Emitter.getOrDeclareRuntime(hir::runtime::HeapFree);
                    if (!Layout || !Free)
                    {
                        Emitter.fail(Body.Source, Body.Span, "missing layout or runtime for transferred argument");
                        return;
                    }
                    auto* Address = Emitter.ActiveFunction->getArg(static_cast<unsigned>(I - 1U));
                    freeHeapStorage(Free, Emitter.Abi.pointerSizedIntType(), *Layout, Address, IrBuilder);
                }
            }
            Cursor = ScopeMeta.Parent;
        }
    }

    FunctionEmitter::FunctionEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, AbiLowering& Abi, GlobalDataEmitter& Globals)
        : LlvmMod(LlvmMod),
          Session(Session),
          Mangler(Mangler),
          Abi(Abi),
          Globals(Globals)
    {
    }

    void FunctionEmitter::fail(core::SourceId Source, core::SourceRange Span, std::string Reason)
    {
        Failed = true;
        if (!Error)
        {
            Error = core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(Span, LlvmMod.getTargetTriple().str(), std::move(Reason)).source(Source).build();
        }
    }

    void FunctionEmitter::fail(const hir::HirExpr& Expr, std::string Reason)
    {
        fail(Expr.source(), Expr.span(), std::move(Reason));
    }

    void FunctionEmitter::fail(const hir::HirStmt& Stmt, std::string Reason)
    {
        fail(Stmt.source(), Stmt.span(), std::move(Reason));
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::failExpression(const hir::HirExpr& Expr, std::string Reason)
    {
        fail(Expr, std::move(Reason));
        return ExpressionStatus::Failed;
    }

    bool FunctionEmitter::canEmit(const llvm::IRBuilder<>& Builder) const
    {
        return !Failed && Builder.GetInsertBlock()->getTerminator() == nullptr;
    }

    llvm::Align FunctionEmitter::alignmentOfType(hir::TypeId Type) const noexcept
    {
        if (const auto* Layout = Session.layoutTable().findLayout(Type); Layout && Layout->ByteAlign != 0U)
        {
            return llvm::Align(Layout->ByteAlign);
        }
        auto* Storage = Abi.lowerStorageType(Type);
        return Storage && Storage->isSized() ? LlvmMod.getDataLayout().getABITypeAlign(Storage) : llvm::Align(1U);
    }

    llvm::Function* FunctionEmitter::getOrDeclareTrapFunction()
    {
        auto* Trap = getOrDeclareRuntime(hir::runtime::Trap);
        if (Trap)
        {
            Trap->addFnAttr(llvm::Attribute::Cold);
        }
        return Trap;
    }

    llvm::Function* FunctionEmitter::getOrDeclareRuntime(const hir::RuntimeEntry& Entry)
    {
        const auto Decorated = Session.target().decorateExternalSymbol(Entry.SymbolName, hir::toCallingConvention(Entry.Signature.Abi), true);
        const auto LlvmName = formatAotLlvmGlobalName(Decorated, true);
        const unsigned PointerBits = static_cast<unsigned>(Session.target().pointerWidth());
        auto* Existing = LlvmMod.getNamedValue(LlvmName);
        if (Existing && (!Existing->isDeclaration() || !Abi.matchesNativeSignature(*Existing, Entry.Signature, Session.target())))
        {
            Failed = true;
            Error = core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Decorated, "incompatible runtime entry");
            return nullptr;
        }
        auto* Signature = Abi.nativeFunctionType(Abi.llvmContext(), Entry.Signature, PointerBits);
        auto* Fn = Existing ? llvm::cast<llvm::Function>(Existing) : llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage, LlvmName, &LlvmMod);
        Fn->setCallingConv(Abi.toLlvmCallingConv(Entry.Signature.Abi));
        if (!Existing)
        {
            Abi.applyNativeExtensions(*Fn, Entry.Signature, Session.target());
        }
        if (Entry.NoReturn)
        {
            Fn->addFnAttr(llvm::Attribute::NoReturn);
        }
        Fn->addFnAttr(llvm::Attribute::NoUnwind);
        return Fn;
    }

    llvm::Function* FunctionEmitter::getOrDeclareFunction(hir::DefId FuncDef, const hir::MonomorphKey* Instance, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage, std::uint32_t WrapLayerDepth, hir::SynthLifecycleTag SynthTag, bool HasClosureEnvParam, frontend::ast::VisibilityKind SourceVisibility)
    {
        const sema::MangledSymbol Mangled = Mangler.mangleFunctionSymbol(FuncDef, Instance, WrapLayerDepth, SynthTag);
        INK_RETURN_IF(Mangled.empty(), nullptr);
        const std::string LlvmName = formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi);

        const auto LoweredAbi = Abi.lowerFunctionSignature(Sig, HasClosureEnvParam);
        INK_RETURN_IF(!LoweredAbi, nullptr);
        const auto* Runtime = Mangled.IsExplicitFfi ? hir::runtime::findEntry(Session.target(), Mangled.Name) : nullptr;
        if (Runtime && (Linkage != sema::MachineLinkageKind::ExternalDecl || !Runtime->Signature.matches(LoweredAbi->Physical, Session.target())))
        {
            const auto* Header = Session.findLoadedDeclHeader(FuncDef);
            const core::SourceId ErrSource = Header != nullptr ? Header->Origin.Source : core::SourceId{};
            const core::SourceRange ErrSpan = Header != nullptr ? Header->Origin.Span : core::SourceRange{};
            Error = core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenProgramLinkConflict>(ErrSpan, Mangled.Name, "reserved runtime entry has incompatible linkage or ABI signature").source(ErrSource).build();
            Failed = true;
            return nullptr;
        }
        if (auto* Existing = LlvmMod.getNamedValue(LlvmName))
        {
            auto* Fn = llvm::dyn_cast<llvm::Function>(Existing);
            return Fn && Fn->getFunctionType() == LoweredAbi->LlvmFuncType && Fn->getCallingConv() == LoweredAbi->CallingConv && (!Runtime || Abi.matchesNativeSignature(*Fn, Runtime->Signature, Session.target())) ? Fn : nullptr;
        }

        if (ActiveBody != nullptr)
        {
            // All runtime edges must resolve to the declarations installed by the sealed emission plan.
            fail(ActiveBody->Source, ActiveBody->Span, "undeclared function reference outside sealed emission plan");
            return nullptr;
        }
        llvm::Function* Fn = llvm::Function::Create(LoweredAbi->LlvmFuncType, GlobalDataEmitter::toLlvmLinkage(Linkage), LlvmName, &LlvmMod);
        GlobalDataEmitter::applyVisibilityAndComdat(LlvmMod, *Fn, Linkage, Mangled.IsExplicitFfi, SourceVisibility);
        Abi.applyFunctionAttributes(*Fn, *LoweredAbi);
        if (Runtime && Runtime->NoReturn)
        {
            Fn->addFnAttr(llvm::Attribute::NoReturn);
        }
        return Fn;
    }

    llvm::Value* FunctionEmitter::convertStorageBoolToI1(llvm::Value* Val, llvm::IRBuilder<>& Builder) const
    {
        INK_RETURN_IF(Val->getType() == Builder.getInt1Ty(), Val);
        return Builder.CreateIsNotNull(Val, "bool.i1");
    }

    llvm::Value* FunctionEmitter::convertI1ToStorageBool(llvm::Value* Val, llvm::IRBuilder<>& Builder) const
    {
        llvm::Type* Storage = Builder.getIntNTy(hir::BoolStorageBits);
        INK_RETURN_IF(Val->getType() == Storage, Val);
        return Builder.CreateZExt(Val, Storage, "bool.i8");
    }

    void FunctionEmitter::emitTrap(hir::HirTrapKind TrapKind, llvm::IRBuilder<>& Builder)
    {
        llvm::Function* TrapFn = getOrDeclareTrapFunction();
        if (!TrapFn)
        {
            Builder.CreateUnreachable();
            return;
        }
        llvm::Value* Code = Builder.getInt32(static_cast<std::uint32_t>(TrapKind));
        llvm::CallInst* Call = Builder.CreateCall(TrapFn, {Code});
        Call->setDoesNotReturn();
        Builder.CreateUnreachable();
    }

    void FunctionEmitter::emitTrapIf(llvm::Value* Condition, hir::HirTrapKind TrapKind, llvm::StringRef TrapName, llvm::StringRef ContinueName, llvm::IRBuilder<>& Builder)
    {
        auto* TrapBB = llvm::BasicBlock::Create(Builder.getContext(), TrapName, ActiveFunction);
        auto* ContinueBB = llvm::BasicBlock::Create(Builder.getContext(), ContinueName, ActiveFunction);
        Builder.CreateCondBr(Condition, TrapBB, ContinueBB);
        Builder.SetInsertPoint(TrapBB);
        emitTrap(TrapKind, Builder);
        Builder.SetInsertPoint(ContinueBB);
    }

    ResultAddress FunctionEmitter::slotAddress(hir::LocalSlotId Slot) const noexcept
    {
        return Slot.valid() && Slot.Index < CurrentSlots.size() ? CurrentSlots[Slot.Index] : ResultAddress{};
    }

    void FunctionEmitter::allocateEntryFrameSlots(const hir::HirFuncBody& Body, const LoweredFuncAbi& LoweredAbi, llvm::Function& Fn, llvm::IRBuilder<>& EntryBuilder)
    {
        CurrentSlots.assign(Body.LocalSlots.size(), ResultAddress{});
        CurrentDropFlagAllocas.assign(Body.DropFlagCount, nullptr);

        std::uint32_t ParamOrdinal = 0U;
        for (std::size_t I = 0U; I < Body.LocalSlots.size(); ++I)
        {
            const hir::HirLocalSlot& Slot = Body.LocalSlots[I];
            if (Body.CoroutinePlan && Slot.Kind != hir::LocalSlotKind::Param && Slot.Kind != hir::LocalSlotKind::ReceiverSelf)
            {
                // Only factory inputs are copied or transferred to the frame.
                continue;
            }
            if (Slot.Kind == hir::LocalSlotKind::SretTarget)
            {
                if (LoweredAbi.HasSretParam)
                {
                    CurrentSlots[I] = {Fn.getArg(LoweredAbi.SretArgIndex), alignmentOfType(Slot.Type)};
                }
                else if (LoweredAbi.Physical.ReturnRole == hir::LoweredReturnRole::DirectAggregate)
                {
                    CurrentSlots[I] = temporaryStorage(Slot.Type, "result");
                }
                continue;
            }
            if (Slot.Kind == hir::LocalSlotKind::ClosureEnv)
            {
                if (LoweredAbi.HasClosureEnvParam)
                {
                    CurrentSlots[I] = {Fn.getArg(LoweredAbi.ClosureEnvArgIndex), llvm::Align(Session.target().pointerAlignment())};
                }
                continue;
            }

            const LoweredArgMapping* Map = nullptr;
            if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
            {
                if (!LoweredAbi.ReceiverMapping)
                {
                    fail(Body.Source, Body.Span, "missing ABI receiver mapping");
                    return;
                }
                Map = &*LoweredAbi.ReceiverMapping;
            }
            else if (Slot.Kind == hir::LocalSlotKind::Param)
            {
                if (ParamOrdinal >= LoweredAbi.ParamMappings.size())
                {
                    fail(Body.Source, Body.Span, "parameter slot count exceeds ABI mapping");
                    return;
                }
                Map = &LoweredAbi.ParamMappings[ParamOrdinal++];
            }

            llvm::Type* SlotTy = Abi.lowerStorageType(Slot.Type);
            if (!SlotTy)
            {
                fail(Body.Source, Body.Span, "missing storage layout for a local slot");
                return;
            }
            if (SlotTy->isVoidTy())
            {
                continue;
            }
            const llvm::Align SlotAlign = alignmentOfType(Slot.Type);
            if (Map && (Map->Role == hir::LoweredParamRole::IndirectOwnedParamPtr || Map->Role == hir::LoweredParamRole::IndirectTransferParamPtr))
            {
                CurrentSlots[I] = {Fn.getArg(Map->FirstLlvmArgIndex), SlotAlign};
                continue;
            }
            const std::string SlotName = Slot.Name != core::NAME_None ? std::string(core::NamePool::instance().text(Slot.Name)) : ("slot." + std::to_string(I));
            llvm::AllocaInst* Alloca = EntryBuilder.CreateAlloca(SlotTy, nullptr, SlotName);
            Alloca->setAlignment(SlotAlign);
            CurrentSlots[I] = {Alloca, SlotAlign};
            if (!Map)
            {
                continue;
            }
            const auto& First = LoweredAbi.Physical.Params[Map->FirstLlvmArgIndex];
            llvm::Value* Incoming = Fn.getArg(Map->FirstLlvmArgIndex);
            if (Map->Role == hir::LoweredParamRole::IndirectByValPtr || Map->Role == hir::LoweredParamRole::IndirectCallerCopyPtr)
            {
                const auto Size = LlvmMod.getDataLayout().getTypeAllocSize(SlotTy).getFixedValue();
                EntryBuilder.CreateMemCpy(Alloca, SlotAlign, Incoming, llvm::Align(First.ExplicitAlign), Size);
                continue;
            }
            if (Map->Role != hir::LoweredParamRole::DirectScalarOrPtr)
            {
                for (std::uint32_t Part = 0; Part < Map->LlvmArgCount; ++Part)
                {
                    const auto Index = Map->FirstLlvmArgIndex + Part;
                    if (!unpackComponent(Fn.getArg(Index), CurrentSlots[I], LoweredAbi.Physical.Params[Index].Type, EntryBuilder))
                    {
                        fail(Body.Source, Body.Span, "invalid aggregate parameter mapping");
                        return;
                    }
                }
                continue;
            }
            if (Abi.isBoolCAbiScalar(Slot.Type, First))
            {
                Incoming = convertI1ToStorageBool(Incoming, EntryBuilder);
            }
            if (Incoming->getType() != SlotTy)
            {
                fail(Body.Source, Body.Span, "unsupported parameter storage coercion");
                return;
            }
            EntryBuilder.CreateAlignedStore(Incoming, Alloca, SlotAlign);
        }
        if (ParamOrdinal != LoweredAbi.ParamMappings.size())
        {
            fail(Body.Source, Body.Span, "parameter slot count mismatches ABI mapping");
            return;
        }

        INK_RETURN_IF(Body.CoroutinePlan);
        for (std::uint32_t I = 0U; I < Body.DropFlagCount; ++I)
        {
            llvm::AllocaInst* Flag = EntryBuilder.CreateAlloca(EntryBuilder.getInt1Ty(), nullptr, "dropflag." + std::to_string(I));
            Flag->setAlignment(llvm::Align(1U));
            EntryBuilder.CreateAlignedStore(EntryBuilder.getFalse(), Flag, llvm::Align(1U));
            CurrentDropFlagAllocas[I] = Flag;
        }
        for (const auto& Slot : Body.LocalSlots)
        {
            if (Slot.Kind == hir::LocalSlotKind::Param || Slot.Kind == hir::LocalSlotKind::ReceiverSelf || Slot.Kind == hir::LocalSlotKind::ClosureEnv)
            {
                emitDropFlagStore(Slot.DropFlag, true, EntryBuilder);
            }
        }
    }

    bool FunctionEmitter::checkFunctionBody(const hir::HirFuncBody& Body)
    {
        if (!Body.IsFinalized || !Body.RootBlock)
        {
            fail(Body.Source, Body.Span, "missing finalized HIR body or root block");
            return false;
        }
        if (!Body.IsComptimeOnly && Body.CoroutinePlan && (!Body.CoroutinePlan->HandleCtor.valid() || !Session.layoutTable().findNominalInfo(Body.Signature.ReturnType)))
        {
            fail(Body.Source, Body.Span, "coroutine requires a concrete handle and constructor");
            return false;
        }
        return true;
    }

    bool FunctionEmitter::emitFunctionBody(const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility)
    {
        Error.reset();
        Failed = false;
        INK_RETURN_IF(!checkFunctionBody(Body), false);
        INK_RETURN_IF(Body.IsComptimeOnly, true);

        llvm::Function* Fn = getOrDeclareFunction(Body.OwnerDef, Body.InstanceKey, Body.Signature, Linkage, Body.WrapLayerDepth, Body.SynthTag, Body.HasClosureEnvParam, SourceVisibility);
        if (Fn == nullptr)
        {
            fail(Body.Source, Body.Span, "cannot declare function for body emission");
            return false;
        }
        return emitDeclaredBody(*Fn, Body, Linkage);
    }

    bool FunctionEmitter::emitDeclaredBody(llvm::Function& Fn, const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage)
    {
        auto Lowered = Abi.lowerFunctionSignature(Body.Signature, Body.HasClosureEnvParam);
        if (!Lowered || !Fn.empty() || Fn.getFunctionType() != Lowered->LlvmFuncType || Fn.getCallingConv() != Lowered->CallingConv)
        {
            fail(Body.Source, Body.Span, "function declaration mismatch or duplicate definition");
            return false;
        }
        Fn.setLinkage(GlobalDataEmitter::toLlvmLinkage(Linkage));

        switch (Body.InlineHint)
        {
        case hir::InlineHintKind::Always:
            Fn.addFnAttr(llvm::Attribute::AlwaysInline);
            break;
        case hir::InlineHintKind::Hint:
            Fn.addFnAttr(llvm::Attribute::InlineHint);
            break;
        case hir::InlineHintKind::Never:
            Fn.addFnAttr(llvm::Attribute::NoInline);
            break;
        case hir::InlineHintKind::None:
            break;
        }
        if (Body.IsCold)
        {
            Fn.addFnAttr(llvm::Attribute::Cold);
        }
        if (Body.IsNoReturn)
        {
            Fn.addFnAttr(llvm::Attribute::NoReturn);
        }

        // Strict Ink AOT optimization guardrails: NEVER emit mustprogress or unnamed_addr!
        Fn.removeFnAttr(llvm::Attribute::MustProgress);
        Fn.setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::None);
        ActiveBody = &Body;
        ActiveAbi = std::move(*Lowered);
        ActiveFunction = &Fn;
        JumpTargetsById.clear();
        if (Body.CoroutinePlan)
        {
            const bool Ok = emitCoroutineBody(Fn, Body);
            Coroutine = nullptr;
            Cleanups.reset();
            ActiveBody = nullptr;
            ActiveFunction = nullptr;
            CurrentSlots.clear();
            CurrentDropFlagAllocas.clear();
            JumpTargetsById.clear();
            return Ok && !Failed;
        }

        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::BasicBlock* EntryBB = llvm::BasicBlock::Create(Ctx, "entry", &Fn);
        llvm::IRBuilder<> Builder(EntryBB);

        // Strict IEEE 754 floating-point: disable FMA contraction and all fast-math flags.
        llvm::FastMathFlags StrictFmf;
        StrictFmf.clear();
        Builder.setFastMathFlags(StrictFmf);

        allocateEntryFrameSlots(Body, ActiveAbi, Fn, Builder);

        Cleanups.emplace(Body);
        if (Body.ParamCleanupScope.valid())
        {
            Cleanups->enterScope(Body.ParamCleanupScope);
        }
        if (!Failed)
        {
            emitBlock(Body.RootBlock, Builder);
        }

        if (canEmit(Builder) && Body.ParamCleanupScope.valid())
        {
            Cleanups->emitCleanupChain(*this, Builder, Body.ParamCleanupScope, {});
        }
        if (canEmit(Builder))
        {
            if (Body.IsNoReturn)
            {
                emitTrap(hir::HirTrapKind::Unreachable, Builder);
            }
            else if (Fn.getReturnType()->isVoidTy())
            {
                Builder.CreateRetVoid();
            }
            else
            {
                Builder.CreateUnreachable();
            }
        }

        Cleanups.reset();
        ActiveBody = nullptr;
        ActiveFunction = nullptr;
        CurrentSlots.clear();
        CurrentDropFlagAllocas.clear();
        JumpTargetsById.clear();
        return !Failed;
    }
} // namespace ink::codegen
