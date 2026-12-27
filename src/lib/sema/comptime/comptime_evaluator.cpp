#include "ink/sema/comptime/comptime_evaluator.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <utility>

namespace ink::sema
{
    namespace
    {
        template <core::DiagnosticKind Kind, typename... Args>
        core::Diagnostic makeDiag(core::SourceId Source, core::SourceRange Span, Args&&... Arguments)
        {
            return core::makeDiagnosticBuilder<Kind>(Span, std::forward<Args>(Arguments)...).source(Source).build();
        }

        template <typename T>
        ExpansionResult<T> failDiag(core::Diagnostic Diag)
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{std::move(Diag)});
        }

        template <typename T>
        ExpansionResult<T> propagateError(std::variant<core::Diagnostic, PendingExpansionWait> Err)
        {
            return std::unexpected(std::move(Err));
        }

        std::string declNameText(const SemaSession& Session, hir::DefId Def)
        {
            if (const auto* Hdr = Session.findLoadedDeclHeader(Def); Hdr && Hdr->Name != core::NAME_None)
            {
                return std::string(core::NamePool::instance().text(Hdr->Name));
            }
            return "<function>";
        }

        bool isPrefixPath(const ConstPtrVal& Ancestor, const ConstPtrVal& Descendant) noexcept
        {
            if (Ancestor.Origin != Descendant.Origin || Ancestor.AllocOrBlobId != Descendant.AllocOrBlobId || Ancestor.Position.SlotIndex != Descendant.Position.SlotIndex)
            {
                return false;
            }
            const auto& A = Ancestor.Position.SubobjectPath;
            const auto& D = Descendant.Position.SubobjectPath;
            return A.size() <= D.size() && std::equal(A.begin(), A.end(), D.begin());
        }

        bool ptrsOverlap(const ConstPtrVal& A, const ConstPtrVal& B) noexcept
        {
            return isPrefixPath(A, B) || isPrefixPath(B, A);
        }

        void populateFrameLocals(ComptimeFrame& Frame, const hir::HirFuncBody* Body)
        {
            Frame.Function = Body;
            const std::size_t SlotCount = Body ? Body->LocalSlots.size() : 0U;
            Frame.LocalSlotAllocIds.assign(SlotCount, ComptimeValue::InvalidIndex);
            Frame.OwnsLocalAllocation.assign(SlotCount, false);
            Frame.CleanupObligations.assign(SlotCount, 0U);
            Frame.DropFlags.assign(Body ? Body->DropFlagCount : 0U, 0U);
            Frame.DeferPrefixEnds.assign(Body ? Body->CleanupScopes.size() : 0U, 0U);
        }
    } // namespace

    ComptimeEvaluator::ComptimeEvaluator(SemaSession& Session, ComptimeEvalHooks Hooks)
        : Session(Session),
          Hooks(std::move(Hooks)),
          Ledger(Session.typeTable(), Session.layoutTable(), Session.context().limits().ComptimeMaxHeapBytes, Session.context().limits().ComptimeMaxHeapSlots),
          Materializer(Session, this->Hooks.IsStaticGlobalSource)
    {
    }

    void ComptimeEvaluator::setHooks(ComptimeEvalHooks NewHooks)
    {
        Hooks = std::move(NewHooks);
        Materializer.setStaticSourceCheck(Hooks.IsStaticGlobalSource);
    }

    const SandboxFileReader& ComptimeEvaluator::fileReader() const noexcept
    {
        return Session.sandboxFileReader();
    }

    void ComptimeEvaluator::beginExpansionBudgetScope() noexcept
    {
        if (ExpansionScopeDepth == 0U)
        {
            ExpansionSteps = 0U;
        }
        ++ExpansionScopeDepth;
    }

    void ComptimeEvaluator::endExpansionBudgetScope() noexcept
    {
        if (ExpansionScopeDepth > 0U)
        {
            --ExpansionScopeDepth;
            if (ExpansionScopeDepth == 0U)
            {
                ExpansionSteps = 0U;
            }
        }
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::consumeExpansionStep(core::SourceId Source, core::SourceRange Span)
    {
        const auto Limit = Session.context().limits().ComptimeMaxSteps;
        if (ExpansionScopeDepth > 0U)
        {
            if (ExpansionSteps >= Limit)
            {
                return makeDiag<core::DiagnosticKind::SemaComptimeStepLimitExceeded>(Source, Span, Limit);
            }
            ++ExpansionSteps;
        }
        return std::nullopt;
    }

    EvalBudgetCheckpoint ComptimeEvaluator::saveBudget() const
    {
        return EvalBudgetCheckpoint{BudgetStack, ExpansionSteps, ExpansionScopeDepth};
    }

    void ComptimeEvaluator::restoreBudget(const EvalBudgetCheckpoint& Checkpoint)
    {
        BudgetStack = Checkpoint.Frames;
        ExpansionSteps = Checkpoint.ExpansionSteps;
        ExpansionScopeDepth = Checkpoint.ExpansionScopeDepth;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::stepAndCheckBudget(core::SourceId Source, core::SourceRange Span, std::uint64_t Count)
    {
        if (Session.options().Cancel.isCancelled())
        {
            return makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Source, Span, "cancelled");
        }
        const auto Limit = Session.context().limits().ComptimeMaxSteps;
        if (!BudgetStack.empty())
        {
            auto& ActiveBudget = BudgetStack.back();
            if (Count > Limit || ActiveBudget.ExecutedSteps > Limit - Count)
            {
                return makeDiag<core::DiagnosticKind::SemaComptimeStepLimitExceeded>(Source, Span, Limit);
            }
            ActiveBudget.ExecutedSteps += Count;
        }
        if (ExpansionScopeDepth > 0U)
        {
            if (Count > Limit || ExpansionSteps > Limit - Count)
            {
                return makeDiag<core::DiagnosticKind::SemaComptimeStepLimitExceeded>(Source, Span, Limit);
            }
            ExpansionSteps += Count;
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::checkCallableEligibility(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId CallSource, core::SourceRange CallSpan, bool EmitDiag) const
    {
        const auto Report = [&](core::Diagnostic Diag) -> std::optional<core::Diagnostic>
        {
            if (EmitDiag)
            {
                static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(Diag));
            }
            return Diag;
        };
        const auto* Header = Session.findLoadedDeclHeader(FuncDef);
        if (!Header)
        {
            return Report(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(CallSource, CallSpan, declNameText(Session, FuncDef)));
        }
        const auto* Attrs = Session.readDecodedHeaderAttrs(FuncDef, CallSource, CallSpan);
        if (Attrs && Attrs->IsLinkImport)
        {
            return Report(makeDiag<core::DiagnosticKind::SemaComptimeLinkImportAccess>(CallSource, CallSpan, declNameText(Session, FuncDef)));
        }
        const auto* Detail = Session.findFunctionDetail(FuncDef, InstanceKey) != nullptr ? Session.readFunctionSignature(FuncDef, CallSource, CallSpan, InstanceKey) : nullptr;
        if (Detail && Detail->Signature.CanonicalSig.Abi != hir::AbiKind::Ink)
        {
            return Report(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(CallSource, CallSpan, declNameText(Session, FuncDef)));
        }
        if (Header->IsAsync || Header->IsGenerator || Session.wellKnownItems().identify(FuncDef) == WellKnownItemKind::AsyncGeneratorNext)
        {
            return Report(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(CallSource, CallSpan, declNameText(Session, FuncDef)));
        }
        return std::nullopt;
    }

    const hir::HirFuncBody* ComptimeEvaluator::resolveAndCheckBody(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId CallSource, core::SourceRange CallSpan, std::optional<core::Diagnostic>& OutError)
    {
        if (auto Diag = checkCallableEligibility(FuncDef, InstanceKey, CallSource, CallSpan, false))
        {
            OutError = std::move(Diag);
            return nullptr;
        }
        const BodyLookupKey Key{FuncDef, InstanceKey, 0U, hir::SynthLifecycleTag::None};
        if (Session.findLoweredBody(Key) == nullptr && Hooks.DemandFunctionBody)
        {
            static_cast<void>(Hooks.DemandFunctionBody(FuncDef, InstanceKey, CallSource, CallSpan));
        }
        if (const auto* Body = Session.readFunctionBody({FuncDef, InstanceKey}, CallSource, CallSpan))
        {
            return Body;
        }
        OutError = makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(CallSource, CallSpan, declNameText(Session, FuncDef));
        return nullptr;
    }

    std::uint32_t ComptimeEvaluator::beginLexicalBlockHeapScope() noexcept
    {
        const auto Epoch = Ledger.markEvaluationEpoch();
        LexicalBlockScopes.push_back(LexicalBlockComptimeScope{Epoch, {}});
        return Epoch;
    }

    std::uint32_t ComptimeEvaluator::registerPersistentComptimeVar(std::uint64_t OuterComptimeVarKey, std::uint64_t ExpansionBoundary, hir::TypeId VarType, bool IsConst, core::SourceId Source, core::SourceRange Span)
    {
        const auto AllocId = Ledger.allocateLocalSlot(VarType, false, Source, Span);
        PersistentComptimeVarEntry Entry;
        Entry.OuterComptimeVarKey = OuterComptimeVarKey;
        Entry.AllocId = AllocId;
        Entry.VarType = VarType;
        Entry.ExpansionBoundary = ExpansionBoundary;
        Entry.IsConst = IsConst;
        Entry.State = PersistentComptimeVarState::Uninitialized;
        if (LexicalBlockScopes.empty())
        {
            LexicalBlockScopes.push_back(LexicalBlockComptimeScope{AllocId, {}});
        }
        LexicalBlockScopes.back().VarsInDeclOrder.push_back(Entry);
        PersistentComptimeVarAllocIds[OuterComptimeVarKey] = AllocId;
        return AllocId;
    }

    PersistentComptimeVarEntry ComptimeEvaluator::persistentBinding(std::uint64_t OuterComptimeVarKey) const
    {
        for (auto It = LexicalBlockScopes.rbegin(); It != LexicalBlockScopes.rend(); ++It)
        {
            for (const auto& Entry : It->VarsInDeclOrder)
            {
                if (Entry.OuterComptimeVarKey == OuterComptimeVarKey)
                {
                    return Entry;
                }
            }
        }
        return {};
    }

    std::expected<ComptimeValue, core::Diagnostic> ComptimeEvaluator::readPersistentComptimeVarSnapshot(std::uint64_t OuterComptimeVarKey, core::SourceId Source, core::SourceRange Span) const
    {
        const auto Binding = persistentBinding(OuterComptimeVarKey);
        if (Binding.OuterComptimeVarKey != OuterComptimeVarKey || Binding.State != PersistentComptimeVarState::Initialized)
        {
            return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span));
        }
        ConstPtrVal Ptr;
        Ptr.Origin = PtrOriginKind::ComptimeLocal;
        Ptr.AllocOrBlobId = Binding.AllocId;
        Ptr.IsReadonly = true;
        if (const auto* Block = Ledger.findBlock(Binding.AllocId))
        {
            Ptr.BorrowChain.push_back(BorrowGenerationHop{Binding.AllocId, 0U, Block->RootGeneration});
        }
        return Ledger.readAt(Ptr, Binding.VarType, Session.constValPool(), Source, Span);
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::commitPersistentWrite(std::uint64_t OuterComptimeVarKey, const InitializedDestination& Written, core::SourceId Source, core::SourceRange Span)
    {
        for (auto It = LexicalBlockScopes.rbegin(); It != LexicalBlockScopes.rend(); ++It)
        {
            for (auto& Entry : It->VarsInDeclOrder)
            {
                if (Entry.OuterComptimeVarKey == OuterComptimeVarKey)
                {
                    Entry.State = PersistentComptimeVarState::Initialized;
                    Entry.HasCleanupObligation = true;
                    ++Entry.ValueVersion;
                    if (Entry.IsConst)
                    {
                        return Ledger.setNodeReadonly(Written.Address, true, Source, Span);
                    }
                    return std::nullopt;
                }
            }
        }
        return makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeEvaluator::commitPersistentWrite", "unknown persistent comptime variable");
    }

    std::vector<std::uint32_t> ComptimeEvaluator::collectLivePersistentRoots() const
    {
        std::vector<std::uint32_t> Roots;
        for (const auto& Scope : LexicalBlockScopes)
        {
            for (const auto& Entry : Scope.VarsInDeclOrder)
            {
                if (Entry.State == PersistentComptimeVarState::Initialized)
                {
                    Roots.push_back(Entry.AllocId);
                }
            }
        }
        return Roots;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::endLexicalBlockHeapScopeAndVerify(std::uint32_t BlockEpoch)
    {
        if (LexicalBlockScopes.empty())
        {
            return std::nullopt;
        }
        LexicalBlockComptimeScope Closing = std::move(LexicalBlockScopes.back());
        LexicalBlockScopes.pop_back();
        std::optional<core::Diagnostic> FirstError;
        // Destroy persistent variables in reverse declaration order, then retire their slots.
        for (auto It = Closing.VarsInDeclOrder.rbegin(); It != Closing.VarsInDeclOrder.rend(); ++It)
        {
            PersistentComptimeVarAllocIds.erase(It->OuterComptimeVarKey);
            const auto* Block = Ledger.findBlock(It->AllocId);
            if (!Block || Block->IsFreed)
            {
                continue;
            }
            const core::SourceId Src = Block->AllocSource;
            const core::SourceRange Spn = Block->AllocSpan;
            if (It->HasCleanupObligation)
            {
                ConstPtrVal RootPtr = Ledger.makeRootPtr(It->AllocId, false);
                if (It->IsConst)
                {
                    static_cast<void>(Ledger.setNodeReadonly(RootPtr, false, Src, Spn));
                }
                if (!Ledger.isSlotInitialized(RootPtr))
                {
                    if (!FirstError)
                    {
                        FirstError = makeDiag<core::DiagnosticKind::SemaComptimeInvalidDrop>(Src, Spn);
                    }
                }
                else
                {
                    BudgetStack.push_back(EvalBudgetFrame{0U, CallStack.size()});
                    if (auto Err = runDropInPlace(CallStack.size(), RootPtr, It->VarType, true, Src, Spn); Err && !FirstError)
                    {
                        FirstError = std::move(Err);
                    }
                    BudgetStack.pop_back();
                }
            }
            if (auto Err = Ledger.releaseLocalSlot(It->AllocId, Src, Spn); Err && !FirstError)
            {
                FirstError = std::move(Err);
            }
        }
        const auto RemainingRoots = collectLivePersistentRoots();
        if (auto Leak = Ledger.verifyNoUnfreedHeapBlocks(BlockEpoch, RemainingRoots); Leak && !FirstError)
        {
            FirstError = std::move(Leak);
        }
        return FirstError;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::checkOriginalSlotAccess(const ComptimeFrame& Frame, const ConstPtrVal& Address, core::SourceId Source, core::SourceRange Span) const
    {
        if (Address.Origin != PtrOriginKind::ComptimeLocal)
        {
            return std::nullopt;
        }
        for (const auto& Scope : LexicalBlockScopes)
        {
            for (const auto& Entry : Scope.VarsInDeclOrder)
            {
                if (Entry.AllocId == Address.AllocOrBlobId)
                {
                    if (Entry.IsConst && Entry.State == PersistentComptimeVarState::Initialized)
                    {
                        return makeDiag<core::DiagnosticKind::SemaComptimeReadonlyMutation>(Source, Span);
                    }
                    if (!std::ranges::contains(Frame.WritableOriginalSlots, Entry.AllocId))
                    {
                        return makeDiag<core::DiagnosticKind::SemaComptimeReadonlyMutation>(Source, Span);
                    }
                }
            }
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::checkProtectedAssignmentTargets(const ConstPtrVal& Address, core::SourceId Source, core::SourceRange Span) const
    {
        for (const auto& Frame : CallStack)
        {
            for (const auto& Protected : Frame.ProtectedAssignmentTargets)
            {
                if (isPrefixPath(Address, Protected))
                {
                    return makeDiag<core::DiagnosticKind::SemaAssignmentLifetimeViolation>(Source, Span);
                }
            }
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::materializeStringBytes(const ComptimeValue& Val, std::string& Out, core::SourceId Source, core::SourceRange Span) const
    {
        if (Val.Kind != ComptimeValueKind::String)
        {
            return makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeEvaluator::materializeStringBytes", "expected string value");
        }
        if (Val.IsDynamicStringHeap && Val.DynamicStringAllocId != ComptimeValue::InvalidIndex)
        {
            const auto Bytes = Ledger.readDynamicStringBytes(Val.DynamicStringAllocId);
            if (!Bytes)
            {
                return makeDiag<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
            }
            Out = *Bytes;
            return std::nullopt;
        }
        Out = Val.stringValue();
        return std::nullopt;
    }

    void ComptimeEvaluator::cleanupUncommittedArgs(std::vector<PreparedArgument>& Args)
    {
        for (auto It = Args.rbegin(); It != Args.rend(); ++It)
        {
            if (It->TakesAllocationOwnership && It->OwnedAllocId != ComptimeValue::InvalidIndex)
            {
                const auto* Block = Ledger.findBlock(It->OwnedAllocId);
                if (Block && !Block->IsFreed)
                {
                    const auto Src = Block->AllocSource;
                    const auto Spn = Block->AllocSpan;
                    ConstPtrVal Root = Ledger.makeRootPtr(It->OwnedAllocId, false);
                    if (Ledger.isSlotInitialized(Root))
                    {
                        static_cast<void>(runDropInPlace(CallStack.size(), Root, Block->ElementType, true, Src, Spn));
                    }
                    static_cast<void>(Ledger.releaseLocalSlot(It->OwnedAllocId, Src, Spn));
                }
                It->TakesAllocationOwnership = false;
            }
        }
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evaluateExpr(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, EvalDestination Destination, std::span<const hir::StmtTemporaryCleanup> StmtTemps)
    {
        if (!Expr)
        {
            return EvalResult{std::monostate{}};
        }
        LintSnapshotGuard LintGuard(Session.lintScopes(), OwningBody ? OwningBody->InheritedAllowLintMask : 0U);
        const bool TopLevel = BudgetStack.empty();
        const std::size_t FrameIdx = CallStack.size();
        ComptimeFrame Frame;
        populateFrameLocals(Frame, OwningBody);
        for (const auto& Scope : LexicalBlockScopes)
        {
            for (const auto& Entry : Scope.VarsInDeclOrder)
            {
                if (!Entry.IsConst || Entry.State == PersistentComptimeVarState::Uninitialized)
                {
                    Frame.WritableOriginalSlots.push_back(Entry.AllocId);
                }
            }
        }
        if (OwningBody)
        {
            for (const auto& Slot : OwningBody->LocalSlots)
            {
                if (Slot.Kind == hir::LocalSlotKind::OuterComptimeVar)
                {
                    if (const auto It = PersistentComptimeVarAllocIds.find(Slot.OuterComptimeVarKey); It != PersistentComptimeVarAllocIds.end())
                    {
                        Frame.LocalSlotAllocIds[Slot.Id.Index] = It->second;
                        Frame.OwnsLocalAllocation[Slot.Id.Index] = false;
                    }
                }
            }
        }
        Frame.CallSource = Expr->source();
        Frame.CallSpan = Expr->span();
        CallStack.push_back(std::move(Frame));
        if (TopLevel)
        {
            BudgetStack.push_back(EvalBudgetFrame{0U, CallStack.size()});
        }

        auto Result = evalExprInFrame(FrameIdx, Expr, std::move(Destination));

        if (!StmtTemps.empty())
        {
            const auto TempErr = cleanupStmtTemporaries(FrameIdx, StmtTemps, Expr->source(), Expr->span());
            if (Result && TempErr)
            {
                Result = failDiag<EvalResult>(*TempErr);
            }
        }
        // Clean up any expression-owned locals created in this synthetic frame.
        if (OwningBody && !OwningBody->CleanupScopes.empty())
        {
            const auto UnwindErr = unwindScopes(FrameIdx, OwningBody->ParamCleanupScope, {}, true, Expr->source(), Expr->span());
            if (Result && UnwindErr)
            {
                Result = failDiag<EvalResult>(*UnwindErr);
            }
        }
        // Release any remaining owned local allocations of this frame.
        for (std::size_t I = CallStack[FrameIdx].LocalSlotAllocIds.size(); I-- > 0U;)
        {
            if (CallStack[FrameIdx].OwnsLocalAllocation[I] && CallStack[FrameIdx].LocalSlotAllocIds[I] != ComptimeValue::InvalidIndex)
            {
                static_cast<void>(Ledger.releaseLocalSlot(CallStack[FrameIdx].LocalSlotAllocIds[I], Expr->source(), Expr->span()));
            }
        }
        CallStack.pop_back();
        if (TopLevel)
        {
            BudgetStack.pop_back();
        }
        return Result;
    }

    ExpansionResult<hir::ConstValId> ComptimeEvaluator::evaluateExprToConstVal(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, hir::TypeId ExpectedType, core::SourceId Source, core::SourceRange Span, std::span<const hir::StmtTemporaryCleanup> StmtTemps)
    {
        if (!Expr)
        {
            return failDiag<hir::ConstValId>(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeEvaluator::evaluateExprToConstVal", "null expression"));
        }
        const std::uint32_t EpochMark = Ledger.markEvaluationEpoch();
        LintSnapshotGuard LintGuard(Session.lintScopes(), OwningBody ? OwningBody->InheritedAllowLintMask : 0U);

        const std::size_t FrameIdx = CallStack.size();
        ComptimeFrame Frame;
        populateFrameLocals(Frame, OwningBody);
        for (const auto& Scope : LexicalBlockScopes)
        {
            for (const auto& Entry : Scope.VarsInDeclOrder)
            {
                if (!Entry.IsConst || Entry.State == PersistentComptimeVarState::Uninitialized)
                {
                    Frame.WritableOriginalSlots.push_back(Entry.AllocId);
                }
            }
        }
        if (OwningBody)
        {
            for (const auto& Slot : OwningBody->LocalSlots)
            {
                if (Slot.Kind == hir::LocalSlotKind::OuterComptimeVar)
                {
                    if (const auto It = PersistentComptimeVarAllocIds.find(Slot.OuterComptimeVarKey); It != PersistentComptimeVarAllocIds.end())
                    {
                        Frame.LocalSlotAllocIds[Slot.Id.Index] = It->second;
                        Frame.OwnsLocalAllocation[Slot.Id.Index] = false;
                    }
                }
            }
        }
        Frame.CallSource = Source;
        Frame.CallSpan = Span;
        CallStack.push_back(std::move(Frame));
        BudgetStack.push_back(EvalBudgetFrame{0U, CallStack.size()});

        std::optional<std::uint32_t> ResultSlotAlloc;
        EvalDestination Dest = std::monostate{};
        const bool IsVoid = ExpectedType == Session.typeTable().builtinVoid();
        if (!IsVoid && hir::requiresInPlaceStorage(Session.typeTable(), Session.layoutTable(), ExpectedType))
        {
            ResultSlotAlloc = Ledger.allocateLocalSlot(ExpectedType, false, Source, Span);
            Dest = Ledger.makeRootPtr(*ResultSlotAlloc, false);
        }

        auto Evaluated = evalExprInFrame(FrameIdx, Expr, std::move(Dest));
        std::optional<hir::ConstValId> OutputId;
        std::optional<core::Diagnostic> EvalFailure;
        std::optional<PendingExpansionWait> PendingWait;

        if (!Evaluated)
        {
            if (auto* Diag = std::get_if<core::Diagnostic>(&Evaluated.error()))
            {
                EvalFailure = std::move(*Diag);
            }
            else
            {
                PendingWait = std::get<PendingExpansionWait>(std::move(Evaluated.error()));
            }
        }
        else if (IsVoid)
        {
            OutputId = Session.constValPool().intern(ComptimeValue::makeVoid(ExpectedType));
        }
        else
        {
            ComptimeValue FinalVal;
            if (const auto* Direct = std::get_if<ComptimeValue>(&*Evaluated))
            {
                FinalVal = *Direct;
            }
            else if (const auto* InitDest = std::get_if<InitializedDestination>(&*Evaluated))
            {
                auto ReadRes = Ledger.readAt(InitDest->Address, ExpectedType, Session.constValPool(), Source, Span);
                if (!ReadRes)
                {
                    EvalFailure = std::move(ReadRes.error());
                }
                else
                {
                    FinalVal = std::move(*ReadRes);
                }
            }
            else
            {
                FinalVal = ComptimeValue::makeVoid(ExpectedType);
            }
            if (!EvalFailure)
            {
                // Seal any dynamic strings inside the comptime value so the constant pool owns detached bytes.
                std::function<std::optional<core::Diagnostic>(ComptimeValue&)> SealStrings = [&](ComptimeValue& Node) -> std::optional<core::Diagnostic>
                {
                    if (Node.Kind == ComptimeValueKind::String && Node.IsDynamicStringHeap)
                    {
                        std::string Bytes;
                        if (auto Err = materializeStringBytes(Node, Bytes, Source, Span))
                        {
                            return Err;
                        }
                        const auto OldAlloc = Node.DynamicStringAllocId;
                        Node = ComptimeValue::makeString(Node.Type, std::move(Bytes));
                        if (OldAlloc != ComptimeValue::InvalidIndex)
                        {
                            static_cast<void>(Ledger.freeHeapBlock(OldAlloc, ComptimeAllocKind::DynamicString, Source, Span));
                        }
                    }
                    for (auto& Child : Node.Elements)
                    {
                        if (auto Err = SealStrings(Child))
                        {
                            return Err;
                        }
                    }
                    return std::nullopt;
                };
                if (auto SealErr = SealStrings(FinalVal))
                {
                    EvalFailure = std::move(SealErr);
                }
                else
                {
                    OutputId = Session.constValPool().intern(std::move(FinalVal));
                }
            }
        }

        if (!StmtTemps.empty())
        {
            if (auto TempErr = cleanupStmtTemporaries(FrameIdx, StmtTemps, Source, Span); TempErr && !EvalFailure && !PendingWait)
            {
                EvalFailure = std::move(TempErr);
            }
        }
        if (ResultSlotAlloc)
        {
            ConstPtrVal ResPtr = Ledger.makeRootPtr(*ResultSlotAlloc, false);
            if (Ledger.isSlotInitialized(ResPtr))
            {
                if (auto DropErr = runDropInPlace(FrameIdx, ResPtr, ExpectedType, true, Source, Span); DropErr && !EvalFailure && !PendingWait)
                {
                    EvalFailure = std::move(DropErr);
                }
            }
            static_cast<void>(Ledger.releaseLocalSlot(*ResultSlotAlloc, Source, Span));
        }
        if (OwningBody && !OwningBody->CleanupScopes.empty())
        {
            if (auto UnwindErr = unwindScopes(FrameIdx, OwningBody->ParamCleanupScope, {}, true, Source, Span); UnwindErr && !EvalFailure && !PendingWait)
            {
                EvalFailure = std::move(UnwindErr);
            }
        }
        for (std::size_t I = CallStack[FrameIdx].LocalSlotAllocIds.size(); I-- > 0U;)
        {
            if (CallStack[FrameIdx].OwnsLocalAllocation[I] && CallStack[FrameIdx].LocalSlotAllocIds[I] != ComptimeValue::InvalidIndex)
            {
                static_cast<void>(Ledger.releaseLocalSlot(CallStack[FrameIdx].LocalSlotAllocIds[I], Source, Span));
            }
        }
        CallStack.pop_back();
        BudgetStack.pop_back();

        if (!EvalFailure && !PendingWait)
        {
            if (auto LeakErr = verifyNoLeakedFrameResources(EpochMark))
            {
                EvalFailure = std::move(LeakErr);
            }
        }
        if (PendingWait)
        {
            return propagateError<hir::ConstValId>(std::move(*PendingWait));
        }
        if (EvalFailure)
        {
            return failDiag<hir::ConstValId>(std::move(*EvalFailure));
        }
        return *OutputId;
    }

    ExpansionResult<hir::ConstValId> ComptimeEvaluator::evaluateAndMaterialize(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, hir::TypeId ExpectedType, MaterializeTargetKind TargetKind, core::SourceId Source, core::SourceRange Span, std::span<const hir::StmtTemporaryCleanup> StmtTemps, bool* OutAlreadyDiagnosed)
    {
        if (OutAlreadyDiagnosed)
        {
            *OutAlreadyDiagnosed = false;
        }
        if (!Expr)
        {
            return failDiag<hir::ConstValId>(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeEvaluator::evaluateAndMaterialize", "null expression"));
        }
        const std::uint32_t EpochMark = Ledger.markEvaluationEpoch();
        LintSnapshotGuard LintGuard(Session.lintScopes(), OwningBody ? OwningBody->InheritedAllowLintMask : 0U);

        const std::size_t FrameIdx = CallStack.size();
        ComptimeFrame Frame;
        populateFrameLocals(Frame, OwningBody);
        for (const auto& Scope : LexicalBlockScopes)
        {
            for (const auto& Entry : Scope.VarsInDeclOrder)
            {
                if (!Entry.IsConst || Entry.State == PersistentComptimeVarState::Uninitialized)
                {
                    Frame.WritableOriginalSlots.push_back(Entry.AllocId);
                }
            }
        }
        if (OwningBody)
        {
            for (const auto& Slot : OwningBody->LocalSlots)
            {
                if (Slot.Kind == hir::LocalSlotKind::OuterComptimeVar)
                {
                    if (const auto It = PersistentComptimeVarAllocIds.find(Slot.OuterComptimeVarKey); It != PersistentComptimeVarAllocIds.end())
                    {
                        Frame.LocalSlotAllocIds[Slot.Id.Index] = It->second;
                        Frame.OwnsLocalAllocation[Slot.Id.Index] = false;
                    }
                }
            }
        }
        Frame.CallSource = Source;
        Frame.CallSpan = Span;
        CallStack.push_back(std::move(Frame));
        BudgetStack.push_back(EvalBudgetFrame{0U, CallStack.size()});

        std::optional<std::uint32_t> ResultSlotAlloc;
        EvalDestination Dest = std::monostate{};
        const bool IsVoid = ExpectedType == Session.typeTable().builtinVoid();
        if (!IsVoid && hir::requiresInPlaceStorage(Session.typeTable(), Session.layoutTable(), ExpectedType))
        {
            ResultSlotAlloc = Ledger.allocateLocalSlot(ExpectedType, false, Source, Span);
            Dest = Ledger.makeRootPtr(*ResultSlotAlloc, false);
        }

        auto Evaluated = evalExprInFrame(FrameIdx, Expr, std::move(Dest));
        std::optional<hir::ConstValId> Materialized;
        std::optional<core::Diagnostic> EvalFailure;
        std::optional<PendingExpansionWait> PendingWait;

        if (!Evaluated)
        {
            if (auto* Diag = std::get_if<core::Diagnostic>(&Evaluated.error()))
            {
                EvalFailure = std::move(*Diag);
            }
            else
            {
                PendingWait = std::get<PendingExpansionWait>(std::move(Evaluated.error()));
            }
        }
        else if (IsVoid)
        {
            Materialized = Session.constValPool().intern(ComptimeValue::makeVoid(ExpectedType));
        }
        else
        {
            ComptimeValue FinalVal;
            if (const auto* Direct = std::get_if<ComptimeValue>(&*Evaluated))
            {
                FinalVal = *Direct;
            }
            else if (const auto* InitDest = std::get_if<InitializedDestination>(&*Evaluated))
            {
                auto ReadRes = Ledger.readAt(InitDest->Address, ExpectedType, Session.constValPool(), Source, Span);
                if (!ReadRes)
                {
                    EvalFailure = std::move(ReadRes.error());
                }
                else
                {
                    FinalVal = std::move(*ReadRes);
                }
            }
            else
            {
                FinalVal = ComptimeValue::makeVoid(ExpectedType);
            }

            if (!EvalFailure)
            {
                Materialized = Materializer.materializeToRuntimeConst(FinalVal, ExpectedType, TargetKind, &Ledger, Source, Span);
                if (!Materialized)
                {
                    if (OutAlreadyDiagnosed)
                    {
                        *OutAlreadyDiagnosed = true;
                    }
                    // ValueMaterializer already emitted the diagnostic on Session.diagEmitter().
                    EvalFailure = makeDiag<core::DiagnosticKind::SemaMaterializeTypeInadmissible>(Source, Span, formatTypeName(Session, ExpectedType), "materialization failed");
                }
            }
        }

        // Step 3: Logical cleanup of temporaries, local retirement, and heap leak check.
        if (!StmtTemps.empty())
        {
            if (auto TempErr = cleanupStmtTemporaries(FrameIdx, StmtTemps, Source, Span); TempErr && !EvalFailure && !PendingWait)
            {
                EvalFailure = std::move(TempErr);
            }
        }
        if (ResultSlotAlloc)
        {
            ConstPtrVal ResPtr = Ledger.makeRootPtr(*ResultSlotAlloc, false);
            if (Ledger.isSlotInitialized(ResPtr))
            {
                if (auto DropErr = runDropInPlace(FrameIdx, ResPtr, ExpectedType, true, Source, Span); DropErr && !EvalFailure && !PendingWait)
                {
                    EvalFailure = std::move(DropErr);
                }
            }
            static_cast<void>(Ledger.releaseLocalSlot(*ResultSlotAlloc, Source, Span));
        }
        if (OwningBody && !OwningBody->CleanupScopes.empty())
        {
            if (auto UnwindErr = unwindScopes(FrameIdx, OwningBody->ParamCleanupScope, {}, true, Source, Span); UnwindErr && !EvalFailure && !PendingWait)
            {
                EvalFailure = std::move(UnwindErr);
            }
        }
        for (std::size_t I = CallStack[FrameIdx].LocalSlotAllocIds.size(); I-- > 0U;)
        {
            if (CallStack[FrameIdx].OwnsLocalAllocation[I] && CallStack[FrameIdx].LocalSlotAllocIds[I] != ComptimeValue::InvalidIndex)
            {
                static_cast<void>(Ledger.releaseLocalSlot(CallStack[FrameIdx].LocalSlotAllocIds[I], Source, Span));
            }
        }
        CallStack.pop_back();
        BudgetStack.pop_back();

        if (!EvalFailure && !PendingWait)
        {
            if (auto LeakErr = verifyNoLeakedFrameResources(EpochMark))
            {
                EvalFailure = std::move(LeakErr);
            }
        }
        if (PendingWait)
        {
            return propagateError<hir::ConstValId>(std::move(*PendingWait));
        }
        if (EvalFailure)
        {
            return failDiag<hir::ConstValId>(std::move(*EvalFailure));
        }
        return *Materialized;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::verifyNoLeakedFrameResources(std::uint32_t EpochMark)
    {
        return Ledger.verifyNoUnfreedHeapBlocks(EpochMark, collectLivePersistentRoots());
    }

    std::optional<ComptimeValue> ComptimeEvaluator::invokeDecoratorFunction(const hir::HirFuncBody* Body, std::span<const ComptimeValue> Args, core::SourceId CallSource, core::SourceRange CallSpan)
    {
        INK_RETURN_IF(Body == nullptr, std::nullopt);
        const std::uint32_t EpochMark = Ledger.markEvaluationEpoch();
        BudgetStack.push_back(EvalBudgetFrame{0U, CallStack.size()});
        LintSnapshotGuard LintGuard(Session.lintScopes(), Body->InheritedAllowLintMask);

        std::vector<PreparedArgument> PrepArgs;
        std::size_t ArgIdx = 0U;
        for (const auto& Slot : Body->LocalSlots)
        {
            if (Slot.Kind != hir::LocalSlotKind::Param)
            {
                continue;
            }
            if (ArgIdx >= Args.size())
            {
                break;
            }
            const std::uint32_t ArgAlloc = Ledger.allocateLocalSlot(Slot.Type, false, CallSource, CallSpan);
            ConstPtrVal ArgPtr = Ledger.makeRootPtr(ArgAlloc, false);
            if (auto Err = Ledger.writeAt(ArgPtr, Args[ArgIdx], false, CallSource, CallSpan))
            {
                static_cast<void>(Ledger.releaseLocalSlot(ArgAlloc, CallSource, CallSpan));
                cleanupUncommittedArgs(PrepArgs);
                BudgetStack.pop_back();
                Session.diagEmitter().emitErrorDiagnostic(std::move(*Err));
                return std::nullopt;
            }
            PrepArgs.push_back(PreparedArgument{Slot.Id, InitializedDestination{ArgPtr}, true, ArgAlloc});
            ++ArgIdx;
        }

        const hir::TypeId RetTy = Body->Signature.ReturnType;
        std::optional<std::uint32_t> RetAlloc;
        std::optional<ConstPtrVal> RetDest;
        if (RetTy.valid() && RetTy != Session.typeTable().builtinVoid())
        {
            RetAlloc = Ledger.allocateLocalSlot(RetTy, false, CallSource, CallSpan);
            RetDest = Ledger.makeRootPtr(*RetAlloc, false);
        }

        auto Res = invokeFunction(Body, std::move(PrepArgs), CallSource, CallSpan, RetDest);
        BudgetStack.pop_back();

        std::optional<ComptimeValue> OutVal;
        if (Res)
        {
            if (RetTy == Session.typeTable().builtinVoid())
            {
                OutVal = ComptimeValue::makeVoid(RetTy);
            }
            else if (auto* Direct = std::get_if<ComptimeValue>(&*Res))
            {
                OutVal = std::move(*Direct);
            }
            else if (RetDest)
            {
                if (auto Read = Ledger.readAt(*RetDest, RetTy, Session.constValPool(), CallSource, CallSpan))
                {
                    OutVal = std::move(*Read);
                }
                else
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Read.error()));
                }
            }
        }
        else if (auto* D = std::get_if<core::Diagnostic>(&Res.error()))
        {
            Session.diagEmitter().emitErrorDiagnostic(std::move(*D));
        }
        else if (auto* Wait = std::get_if<PendingExpansionWait>(&Res.error()))
        {
            Session.queryEngine().recordExpansionWait(Wait->PendingProducers, ScopeId{}, core::NAME_None, HygieneId{}, CallSource, CallSpan);
        }

        if (RetAlloc)
        {
            static_cast<void>(Ledger.releaseLocalSlot(*RetAlloc, CallSource, CallSpan));
        }
        if (OutVal.has_value())
        {
            if (auto Leak = Ledger.verifyNoUnfreedHeapBlocks(EpochMark, collectLivePersistentRoots()))
            {
                Session.diagEmitter().emitErrorDiagnostic(std::move(*Leak));
                return std::nullopt;
            }
        }
        return OutVal;
    }

    bool ComptimeEvaluator::executeExpansionComptimeBlock(const hir::HirFuncBody* OwningBody, const hir::HirBlockStmt* Block, core::SourceId Source, core::SourceRange Span)
    {
        if (!OwningBody || !Block)
        {
            return true;
        }
        const std::uint32_t EpochMark = Ledger.markEvaluationEpoch();
        BudgetStack.push_back(EvalBudgetFrame{0U, CallStack.size()});
        LintSnapshotGuard LintGuard(Session.lintScopes(), OwningBody->InheritedAllowLintMask);

        const std::size_t FrameIdx = CallStack.size();
        ComptimeFrame Frame;
        populateFrameLocals(Frame, OwningBody);
        for (const auto& Scope : LexicalBlockScopes)
        {
            for (const auto& Entry : Scope.VarsInDeclOrder)
            {
                if (!Entry.IsConst || Entry.State == PersistentComptimeVarState::Uninitialized)
                {
                    Frame.WritableOriginalSlots.push_back(Entry.AllocId);
                }
            }
        }
        for (const auto& Slot : OwningBody->LocalSlots)
        {
            if (Slot.Kind == hir::LocalSlotKind::OuterComptimeVar)
            {
                if (const auto It = PersistentComptimeVarAllocIds.find(Slot.OuterComptimeVarKey); It != PersistentComptimeVarAllocIds.end())
                {
                    Frame.LocalSlotAllocIds[Slot.Id.Index] = It->second;
                    Frame.OwnsLocalAllocation[Slot.Id.Index] = false;
                }
            }
        }
        Frame.CallSource = Source;
        Frame.CallSpan = Span;
        CallStack.push_back(std::move(Frame));

        auto Sig = executeBlock(FrameIdx, Block);
        std::optional<core::Diagnostic> Error;
        if (!Sig)
        {
            if (auto* Diag = std::get_if<core::Diagnostic>(&Sig.error()))
            {
                Error = std::move(*Diag);
            }
        }
        for (std::size_t I = CallStack[FrameIdx].LocalSlotAllocIds.size(); I-- > 0U;)
        {
            if (CallStack[FrameIdx].OwnsLocalAllocation[I] && CallStack[FrameIdx].LocalSlotAllocIds[I] != ComptimeValue::InvalidIndex)
            {
                static_cast<void>(Ledger.releaseLocalSlot(CallStack[FrameIdx].LocalSlotAllocIds[I], Source, Span));
            }
        }
        CallStack.pop_back();
        BudgetStack.pop_back();

        if (!Error)
        {
            Error = verifyNoLeakedFrameResources(EpochMark);
        }
        if (Error)
        {
            static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(*Error));
            return false;
        }
        return true;
    }

    ExpansionResult<std::vector<ComptimeValue>> ComptimeEvaluator::evaluateIterableElements(const hir::HirFuncBody* SetupBody, const hir::HirExpr* SourceExpr, hir::ResolvedMethodRef IterMethod, hir::TypeId IterType, hir::ResolvedMethodRef NextMethod, hir::TypeId OptionalType, hir::ResolvedMethodRef HasValueMethod, hir::ResolvedMethodRef TakeMethod, hir::TypeId ElementType, core::SourceId Source, core::SourceRange Span)
    {
        if (!SetupBody || !SourceExpr || !IterMethod.valid() || !NextMethod.valid() || !HasValueMethod.valid() || !TakeMethod.valid())
        {
            return failDiag<std::vector<ComptimeValue>>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Source, Span, "comptime for iterable"));
        }

        const bool PushedBudget = BudgetStack.empty();
        if (PushedBudget)
        {
            BudgetStack.push_back(EvalBudgetFrame{0U, CallStack.size()});
        }
        const std::uint32_t EpochMark = Ledger.markEvaluationEpoch();

        ComptimeFrame SetupFrame;
        populateFrameLocals(SetupFrame, SetupBody);
        SetupFrame.CallSource = Source;
        SetupFrame.CallSpan = Span;
        const std::size_t FrameIdx = CallStack.size();
        CallStack.push_back(std::move(SetupFrame));

        std::optional<std::uint32_t> SrcAlloc;
        std::optional<std::uint32_t> IterAlloc;
        const auto CleanupFrame = [&]() -> std::optional<core::Diagnostic>
        {
            std::optional<core::Diagnostic> FirstErr;
            if (IterAlloc)
            {
                const ConstPtrVal IterPtr = Ledger.makeRootPtr(*IterAlloc, false);
                if (Ledger.isSlotInitialized(IterPtr))
                {
                    if (auto E = runDropInPlace(FrameIdx, IterPtr, IterType, true, Source, Span); E && !FirstErr)
                    {
                        FirstErr = std::move(*E);
                    }
                }
                static_cast<void>(Ledger.releaseLocalSlot(*IterAlloc, Source, Span));
                IterAlloc.reset();
            }
            if (SrcAlloc)
            {
                const ConstPtrVal SrcPtr = Ledger.makeRootPtr(*SrcAlloc, false);
                if (Ledger.isSlotInitialized(SrcPtr))
                {
                    if (auto E = runDropInPlace(FrameIdx, SrcPtr, SourceExpr->type(), true, Source, Span); E && !FirstErr)
                    {
                        FirstErr = std::move(*E);
                    }
                }
                static_cast<void>(Ledger.releaseLocalSlot(*SrcAlloc, Source, Span));
                SrcAlloc.reset();
            }
            if (!SetupBody->CleanupScopes.empty())
            {
                static_cast<void>(unwindScopes(FrameIdx, SetupBody->ParamCleanupScope, {}, true, Source, Span));
            }
            for (std::size_t I = CallStack[FrameIdx].LocalSlotAllocIds.size(); I-- > 0U;)
            {
                if (CallStack[FrameIdx].OwnsLocalAllocation[I] && CallStack[FrameIdx].LocalSlotAllocIds[I] != ComptimeValue::InvalidIndex)
                {
                    static_cast<void>(Ledger.releaseLocalSlot(CallStack[FrameIdx].LocalSlotAllocIds[I], Source, Span));
                }
            }
            CallStack.pop_back();
            if (PushedBudget)
            {
                BudgetStack.pop_back();
            }
            return FirstErr;
        };

        const auto InvokeMethod = [&](hir::ResolvedMethodRef Method, const ConstPtrVal& RecvPtr, std::optional<ConstPtrVal> DestPtr) -> ExpansionResult<EvalResult>
        {
            std::optional<core::Diagnostic> BodyErr;
            const auto* Body = resolveAndCheckBody(Method.MethodDef, Method.InstanceKey, Source, Span, BodyErr);
            if (!Body)
            {
                return failDiag<EvalResult>(BodyErr.value_or(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Source, Span, declNameText(Session, Method.MethodDef))));
            }
            hir::LocalSlotId RecvSlot;
            for (const auto& Slot : Body->LocalSlots)
            {
                if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                {
                    RecvSlot = Slot.Id;
                    break;
                }
            }
            std::vector<PreparedArgument> Args;
            if (RecvSlot.valid())
            {
                Args.push_back(PreparedArgument{RecvSlot, RecvPtr, false, ComptimeValue::InvalidIndex});
            }
            return invokeFunction(Body, std::move(Args), Source, Span, DestPtr);
        };

        SrcAlloc = Ledger.allocateLocalSlot(SourceExpr->type(), false, Source, Span);
        ConstPtrVal SrcPtr = Ledger.makeRootPtr(*SrcAlloc, false);
        auto SrcRes = evalExprInFrame(FrameIdx, SourceExpr, SrcPtr);
        if (!SrcRes)
        {
            auto Err = std::move(SrcRes.error());
            static_cast<void>(CleanupFrame());
            return propagateError<std::vector<ComptimeValue>>(std::move(Err));
        }
        if (auto* Direct = std::get_if<ComptimeValue>(&*SrcRes))
        {
            if (auto Err = Ledger.writeAt(SrcPtr, std::move(*Direct), false, Source, Span))
            {
                static_cast<void>(CleanupFrame());
                return failDiag<std::vector<ComptimeValue>>(std::move(*Err));
            }
        }

        IterAlloc = Ledger.allocateLocalSlot(IterType, false, Source, Span);
        ConstPtrVal IterPtr = Ledger.makeRootPtr(*IterAlloc, false);
        ConstPtrVal ConstSrcPtr = SrcPtr;
        ConstSrcPtr.IsReadonly = true;
        auto IterRes = InvokeMethod(IterMethod, ConstSrcPtr, IterPtr);
        if (!IterRes)
        {
            auto Err = std::move(IterRes.error());
            static_cast<void>(CleanupFrame());
            return propagateError<std::vector<ComptimeValue>>(std::move(Err));
        }
        if (auto* Direct = std::get_if<ComptimeValue>(&*IterRes))
        {
            if (auto Err = Ledger.writeAt(IterPtr, std::move(*Direct), false, Source, Span))
            {
                static_cast<void>(CleanupFrame());
                return failDiag<std::vector<ComptimeValue>>(std::move(*Err));
            }
        }

        std::vector<ComptimeValue> Elements;
        while (true)
        {
            if (auto StepErr = stepAndCheckBudget(Source, Span))
            {
                static_cast<void>(CleanupFrame());
                return failDiag<std::vector<ComptimeValue>>(std::move(*StepErr));
            }
            const std::uint32_t OptAlloc = Ledger.allocateLocalSlot(OptionalType, false, Source, Span);
            ConstPtrVal OptPtr = Ledger.makeRootPtr(OptAlloc, false);
            const auto DropOpt = [&]() -> std::optional<core::Diagnostic>
            {
                std::optional<core::Diagnostic> E;
                if (Ledger.isSlotInitialized(OptPtr))
                {
                    E = runDropInPlace(FrameIdx, OptPtr, OptionalType, true, Source, Span);
                }
                static_cast<void>(Ledger.releaseLocalSlot(OptAlloc, Source, Span));
                return E;
            };

            auto NextRes = InvokeMethod(NextMethod, IterPtr, OptPtr);
            if (!NextRes)
            {
                auto Err = std::move(NextRes.error());
                static_cast<void>(DropOpt());
                static_cast<void>(CleanupFrame());
                return propagateError<std::vector<ComptimeValue>>(std::move(Err));
            }
            if (auto* Direct = std::get_if<ComptimeValue>(&*NextRes))
            {
                if (auto Err = Ledger.writeAt(OptPtr, std::move(*Direct), false, Source, Span))
                {
                    static_cast<void>(DropOpt());
                    static_cast<void>(CleanupFrame());
                    return failDiag<std::vector<ComptimeValue>>(std::move(*Err));
                }
            }

            ConstPtrVal ConstOptPtr = OptPtr;
            ConstOptPtr.IsReadonly = true;
            auto HasRes = InvokeMethod(HasValueMethod, ConstOptPtr, std::nullopt);
            if (!HasRes)
            {
                auto Err = std::move(HasRes.error());
                static_cast<void>(DropOpt());
                static_cast<void>(CleanupFrame());
                return propagateError<std::vector<ComptimeValue>>(std::move(Err));
            }
            const auto* HasVal = std::get_if<ComptimeValue>(&*HasRes);
            if (!HasVal || !HasVal->boolValue())
            {
                if (auto DropErr = DropOpt())
                {
                    static_cast<void>(CleanupFrame());
                    return failDiag<std::vector<ComptimeValue>>(std::move(*DropErr));
                }
                break;
            }

            const std::uint32_t ElemAlloc = Ledger.allocateLocalSlot(ElementType, false, Source, Span);
            ConstPtrVal ElemPtr = Ledger.makeRootPtr(ElemAlloc, false);
            auto TakeRes = InvokeMethod(TakeMethod, OptPtr, ElemPtr);
            if (!TakeRes)
            {
                auto Err = std::move(TakeRes.error());
                static_cast<void>(Ledger.releaseLocalSlot(ElemAlloc, Source, Span));
                static_cast<void>(DropOpt());
                static_cast<void>(CleanupFrame());
                return propagateError<std::vector<ComptimeValue>>(std::move(Err));
            }
            ComptimeValue ElemVal;
            if (auto* Direct = std::get_if<ComptimeValue>(&*TakeRes))
            {
                ElemVal = std::move(*Direct);
            }
            else
            {
                auto Read = Ledger.readAt(ElemPtr, ElementType, Session.constValPool(), Source, Span);
                if (!Read)
                {
                    static_cast<void>(Ledger.releaseLocalSlot(ElemAlloc, Source, Span));
                    static_cast<void>(DropOpt());
                    static_cast<void>(CleanupFrame());
                    return failDiag<std::vector<ComptimeValue>>(Read.error());
                }
                ElemVal = std::move(*Read);
            }
            static_cast<void>(Ledger.releaseLocalSlot(ElemAlloc, Source, Span));
            if (auto DropErr = DropOpt())
            {
                static_cast<void>(CleanupFrame());
                return failDiag<std::vector<ComptimeValue>>(std::move(*DropErr));
            }
            Elements.push_back(std::move(ElemVal));
        }

        if (auto CleanupErr = CleanupFrame())
        {
            return failDiag<std::vector<ComptimeValue>>(std::move(*CleanupErr));
        }
        if (auto LeakErr = verifyNoLeakedFrameResources(EpochMark))
        {
            return failDiag<std::vector<ComptimeValue>>(std::move(*LeakErr));
        }
        return Elements;
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::invokeFunction(const hir::HirFuncBody* Body, std::vector<PreparedArgument>&& Args, core::SourceId CallSource, core::SourceRange CallSpan, std::optional<ConstPtrVal> Destination)
    {
        if (!Body || !Body->RootBlock)
        {
            cleanupUncommittedArgs(Args);
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(CallSource, CallSpan, Body ? declNameText(Session, Body->OwnerDef) : "<null>"));
        }

        const bool PushedBudget = BudgetStack.empty();
        if (PushedBudget)
        {
            BudgetStack.push_back(EvalBudgetFrame{0U, CallStack.size()});
        }
        const auto MaxDepth = Session.context().limits().ComptimeMaxCallDepth;
        const std::size_t CurrentDepth = CallStack.size() - BudgetStack.back().CallDepthBase;
        if (CurrentDepth >= MaxDepth)
        {
            cleanupUncommittedArgs(Args);
            if (PushedBudget)
            {
                BudgetStack.pop_back();
            }
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeCallDepthExceeded>(CallSource, CallSpan, MaxDepth));
        }

        LintSnapshotGuard LintGuard(Session.lintScopes(), Body->InheritedAllowLintMask);
        const std::size_t FrameIdx = CallStack.size();
        ComptimeFrame Frame;
        populateFrameLocals(Frame, Body);
        if (!CallStack.empty())
        {
            Frame.WritableOriginalSlots = CallStack.back().WritableOriginalSlots;
        }
        Frame.SretDestination = Destination;
        Frame.CallSource = CallSource;
        Frame.CallSpan = CallSpan;

        // Transfer prepared arguments atomically into the callee's parameter slots.
        for (auto& Arg : Args)
        {
            const std::uint32_t Idx = Arg.Parameter.Index;
            if (Idx >= Body->LocalSlots.size())
            {
                continue;
            }
            const auto& Slot = Body->LocalSlots[Idx];
            if (Arg.TakesAllocationOwnership && Arg.OwnedAllocId != ComptimeValue::InvalidIndex)
            {
                Frame.LocalSlotAllocIds[Idx] = Arg.OwnedAllocId;
                Frame.OwnsLocalAllocation[Idx] = true;
                Frame.CleanupObligations[Idx] = 1U;
                if (Slot.DropFlag.valid() && Slot.DropFlag.Index < Frame.DropFlags.size())
                {
                    Frame.DropFlags[Slot.DropFlag.Index] = 1U;
                }
                Arg.TakesAllocationOwnership = false;
            }
            else if (auto* Ptr = std::get_if<ConstPtrVal>(&Arg.Payload))
            {
                const auto AllocId = Ledger.allocateLocalSlot(Slot.Type, false, CallSource, CallSpan);
                Frame.LocalSlotAllocIds[Idx] = AllocId;
                Frame.OwnsLocalAllocation[Idx] = true;
                const auto WriteErr = Ledger.writeAt(Ledger.makeRootPtr(AllocId, false), ComptimeValue::makePointer(Slot.Type, std::move(*Ptr)), false, CallSource, CallSpan);
                if (WriteErr)
                {
                    cleanupUncommittedArgs(Args);
                    if (PushedBudget)
                    {
                        BudgetStack.pop_back();
                    }
                    return failDiag<EvalResult>(*WriteErr);
                }
            }
            else if (auto* Val = std::get_if<ComptimeValue>(&Arg.Payload))
            {
                const auto AllocId = Ledger.allocateLocalSlot(Slot.Type, false, CallSource, CallSpan);
                Frame.LocalSlotAllocIds[Idx] = AllocId;
                Frame.OwnsLocalAllocation[Idx] = true;
                const auto WriteErr = Ledger.writeAt(Ledger.makeRootPtr(AllocId, false), std::move(*Val), false, CallSource, CallSpan);
                if (WriteErr)
                {
                    cleanupUncommittedArgs(Args);
                    if (PushedBudget)
                    {
                        BudgetStack.pop_back();
                    }
                    return failDiag<EvalResult>(*WriteErr);
                }
                Frame.CleanupObligations[Idx] = 1U;
                if (Slot.DropFlag.valid() && Slot.DropFlag.Index < Frame.DropFlags.size())
                {
                    Frame.DropFlags[Slot.DropFlag.Index] = 1U;
                }
            }
            else if (auto* InitDest = std::get_if<InitializedDestination>(&Arg.Payload))
            {
                Frame.LocalSlotAllocIds[Idx] = InitDest->Address.AllocOrBlobId;
                Frame.OwnsLocalAllocation[Idx] = false;
            }
        }

        // Track move-assignment contract if invoking a user __move_assign__.
        if (const auto* Hdr = Session.findLoadedDeclHeader(Body->OwnerDef); Hdr && Hdr->Kind == SemDeclKind::Method && Hdr->Name == core::NamePool::instance().intern("__move_assign__"))
        {
            Frame.CheckMoveAssignContract = true;
            for (const auto& Slot : Body->LocalSlots)
            {
                if (Slot.Kind == hir::LocalSlotKind::Param && Frame.LocalSlotAllocIds[Slot.Id.Index] != ComptimeValue::InvalidIndex)
                {
                    auto RefVal = Ledger.readAt(Ledger.makeRootPtr(Frame.LocalSlotAllocIds[Slot.Id.Index], true), Slot.Type, Session.constValPool(), CallSource, CallSpan);
                    if (RefVal && RefVal->Kind == ComptimeValueKind::Pointer)
                    {
                        Frame.MoveAssignSource = RefVal->PtrPayload;
                    }
                    break;
                }
            }
        }

        CallStack.push_back(std::move(Frame));

        auto BodyResult = executeBlock(FrameIdx, Body->RootBlock);
        EvalResult OutVal = std::monostate{};
        std::optional<core::Diagnostic> Failure;
        std::optional<PendingExpansionWait> Wait;

        if (!BodyResult)
        {
            if (auto* Diag = std::get_if<core::Diagnostic>(&BodyResult.error()))
            {
                Failure = std::move(*Diag);
            }
            else
            {
                Wait = std::get<PendingExpansionWait>(std::move(BodyResult.error()));
            }
        }
        else if (BodyResult->Kind == ControlFlowKind::Return)
        {
            OutVal = std::move(BodyResult->ReturnValue);
        }

        // Unwind parameter cleanup scope (if Return already unwound it, DeferPrefixEnds and obligations are already cleared).
        if (!BodyResult || BodyResult->Kind != ControlFlowKind::Return)
        {
            if (Body->ParamCleanupScope.valid())
            {
                if (auto Err = unwindScopes(FrameIdx, Body->ParamCleanupScope, {}, true, CallSource, CallSpan); Err && !Failure && !Wait)
                {
                    Failure = std::move(Err);
                }
            }
        }

        // Check __move_assign__ contract: target and source slots must remain initialized upon normal return.
        if (!Failure && !Wait && CallStack[FrameIdx].CheckMoveAssignContract && CallStack[FrameIdx].MoveAssignSource)
        {
            if (!Ledger.isSlotInitialized(*CallStack[FrameIdx].MoveAssignSource))
            {
                Failure = makeDiag<core::DiagnosticKind::SemaMoveAssignContractViolation>(CallSource, CallSpan, "source object left uninitialized after '__move_assign__'");
            }
        }

        // Retire every remaining owned local allocation in this frame.
        for (std::size_t I = CallStack[FrameIdx].LocalSlotAllocIds.size(); I-- > 0U;)
        {
            if (CallStack[FrameIdx].OwnsLocalAllocation[I] && CallStack[FrameIdx].LocalSlotAllocIds[I] != ComptimeValue::InvalidIndex)
            {
                static_cast<void>(Ledger.releaseLocalSlot(CallStack[FrameIdx].LocalSlotAllocIds[I], CallSource, CallSpan));
                CallStack[FrameIdx].OwnsLocalAllocation[I] = false;
            }
        }

        CallStack.pop_back();
        if (PushedBudget)
        {
            BudgetStack.pop_back();
        }
        if (Wait)
        {
            return propagateError<EvalResult>(std::move(*Wait));
        }
        if (Failure)
        {
            return failDiag<EvalResult>(std::move(*Failure));
        }
        return OutVal;
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeBlock(std::size_t FrameIdx, const hir::HirBlockStmt* Block, const std::function<std::optional<std::variant<core::Diagnostic, PendingExpansionWait>>()>& BeforeUnwind)
    {
        if (!Block)
        {
            if (BeforeUnwind)
            {
                if (auto TailErr = BeforeUnwind())
                {
                    return propagateError<ControlSignal>(std::move(*TailErr));
                }
            }
            return ControlSignal{};
        }
        const auto Scope = Block->Scope;
        std::size_t PrevDeferEnd = 0U;
        if (Scope.valid() && Scope.Index < CallStack[FrameIdx].DeferPrefixEnds.size())
        {
            PrevDeferEnd = CallStack[FrameIdx].DeferPrefixEnds[Scope.Index];
            CallStack[FrameIdx].DeferPrefixEnds[Scope.Index] = 0U;
        }

        ControlSignal Signal;
        for (const hir::HirStmt* Stmt : Block->Statements)
        {
            auto Res = executeStmt(FrameIdx, Stmt);
            if (!Res)
            {
                if (Scope.valid())
                {
                    static_cast<void>(retireScopeLocals(FrameIdx, Scope, Block->source(), Block->span()));
                    if (Scope.Index < CallStack[FrameIdx].DeferPrefixEnds.size())
                    {
                        CallStack[FrameIdx].DeferPrefixEnds[Scope.Index] = PrevDeferEnd;
                    }
                }
                return propagateError<ControlSignal>(std::move(Res.error()));
            }
            if (Res->Kind != ControlFlowKind::Normal)
            {
                Signal = std::move(*Res);
                break;
            }
        }

        if (Signal.Kind == ControlFlowKind::Normal)
        {
            if (BeforeUnwind)
            {
                if (auto TailErr = BeforeUnwind())
                {
                    if (Scope.valid())
                    {
                        static_cast<void>(retireScopeLocals(FrameIdx, Scope, Block->source(), Block->span()));
                        if (Scope.Index < CallStack[FrameIdx].DeferPrefixEnds.size())
                        {
                            CallStack[FrameIdx].DeferPrefixEnds[Scope.Index] = PrevDeferEnd;
                        }
                    }
                    return propagateError<ControlSignal>(std::move(*TailErr));
                }
            }
            if (Scope.valid())
            {
                if (auto Err = unwindScopes(FrameIdx, Scope, Scope, true, Block->source(), Block->span()))
                {
                    if (Scope.Index < CallStack[FrameIdx].DeferPrefixEnds.size())
                    {
                        CallStack[FrameIdx].DeferPrefixEnds[Scope.Index] = PrevDeferEnd;
                    }
                    return failDiag<ControlSignal>(*Err);
                }
            }
        }
        else if (Signal.Kind == ControlFlowKind::Break && Block->BreakTargetId != 0U && Signal.JumpTargetId == Block->BreakTargetId)
        {
            Signal = ControlSignal{};
        }

        if (Scope.valid() && Scope.Index < CallStack[FrameIdx].DeferPrefixEnds.size())
        {
            CallStack[FrameIdx].DeferPrefixEnds[Scope.Index] = PrevDeferEnd;
        }
        return Signal;
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeStmt(std::size_t FrameIdx, const hir::HirStmt* Stmt)
    {
        if (!Stmt)
        {
            return ControlSignal{};
        }
        const auto Src = Stmt->source();
        const auto Spn = Stmt->span();

        // Synthetic drop-flag / defer registration statements do not consume semantic steps.
        const bool IsSynthetic = Stmt->kind() == hir::HirStmtKind::SetDropFlag || Stmt->kind() == hir::HirStmtKind::DeferReg || Stmt->kind() == hir::HirStmtKind::RollbackClassVptr;
        if (!IsSynthetic)
        {
            if (auto Err = stepAndCheckBudget(Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
        }

        switch (Stmt->kind())
        {
        case hir::HirStmtKind::Block:
            return executeBlock(FrameIdx, hir::cast<hir::HirBlockStmt>(Stmt));

        case hir::HirStmtKind::SlotInit:
            return executeSlotInitStmt(FrameIdx, *hir::cast<hir::HirSlotInitStmt>(Stmt));

        case hir::HirStmtKind::Assign:
            return executeAssignStmt(FrameIdx, *hir::cast<hir::HirAssignStmt>(Stmt));

        case hir::HirStmtKind::Expr:
            return executeExprStmt(FrameIdx, *hir::cast<hir::HirExprStmt>(Stmt));

        case hir::HirStmtKind::SetDropFlag:
            {
                const auto& Set = *hir::cast<hir::HirSetDropFlagStmt>(Stmt);
                if (Set.Flag.valid() && Set.Flag.Index < CallStack[FrameIdx].DropFlags.size())
                {
                    CallStack[FrameIdx].DropFlags[Set.Flag.Index] = Set.Value ? 1U : 0U;
                }
                return ControlSignal{};
            }

        case hir::HirStmtKind::If:
            return executeIfStmt(FrameIdx, *hir::cast<hir::HirIfStmt>(Stmt));

        case hir::HirStmtKind::While:
            return executeWhileStmt(FrameIdx, *hir::cast<hir::HirWhileStmt>(Stmt));

        case hir::HirStmtKind::DoWhile:
            return executeDoWhileStmt(FrameIdx, *hir::cast<hir::HirDoWhileStmt>(Stmt));

        case hir::HirStmtKind::ForClassic:
            return executeForClassicStmt(FrameIdx, *hir::cast<hir::HirForClassicStmt>(Stmt));

        case hir::HirStmtKind::Switch:
            return executeSwitchStmt(FrameIdx, *hir::cast<hir::HirSwitchStmt>(Stmt));

        case hir::HirStmtKind::Return:
            return executeReturnStmt(FrameIdx, *hir::cast<hir::HirReturnStmt>(Stmt));

        case hir::HirStmtKind::Break:
        case hir::HirStmtKind::Continue:
            {
                const auto& Jump = *hir::cast<hir::HirJumpStmt>(Stmt);
                if (Jump.FromScope.valid() && Jump.FromScope != Jump.TargetScope)
                {
                    if (auto Err = unwindScopes(FrameIdx, Jump.FromScope, Jump.TargetScope, false, Src, Spn))
                    {
                        return failDiag<ControlSignal>(*Err);
                    }
                }
                ControlSignal Sig;
                Sig.Kind = Stmt->kind() == hir::HirStmtKind::Continue ? ControlFlowKind::Continue : ControlFlowKind::Break;
                Sig.JumpTargetId = Jump.TargetLoopOrSwitchId;
                return Sig;
            }

        case hir::HirStmtKind::DeferReg:
            {
                const auto& Defer = *hir::cast<hir::HirDeferRegStmt>(Stmt);
                if (Defer.Scope.valid() && Defer.Scope.Index < CallStack[FrameIdx].DeferPrefixEnds.size())
                {
                    CallStack[FrameIdx].DeferPrefixEnds[Defer.Scope.Index] = std::max(CallStack[FrameIdx].DeferPrefixEnds[Defer.Scope.Index], static_cast<std::size_t>(Defer.ActionIndex) + 1U);
                }
                return ControlSignal{};
            }

        case hir::HirStmtKind::RollbackClassVptr:
            {
                const auto& Rollback = *hir::cast<hir::HirRollbackClassVptrStmt>(Stmt);
                if (Rollback.SelfSlot.valid() && Rollback.SelfSlot.Index < CallStack[FrameIdx].LocalSlotAllocIds.size())
                {
                    const auto SelfAlloc = CallStack[FrameIdx].LocalSlotAllocIds[Rollback.SelfSlot.Index];
                    if (SelfAlloc != ComptimeValue::InvalidIndex)
                    {
                        const auto& SlotMeta = CallStack[FrameIdx].Function->LocalSlots[Rollback.SelfSlot.Index];
                        ConstPtrVal Target = Ledger.makeRootPtr(SelfAlloc, false);
                        if (SlotMeta.IsReferenceBinding)
                        {
                            auto RefVal = Ledger.readAt(Target, SlotMeta.Type, Session.constValPool(), Src, Spn);
                            if (RefVal && RefVal->Kind == ComptimeValueKind::Pointer)
                            {
                                Target = RefVal->PtrPayload;
                            }
                        }
                        static_cast<void>(Ledger.rollbackClassVptr(Target, Rollback.TargetBaseClass, Src, Spn));
                    }
                }
                return ControlSignal{};
            }

        case hir::HirStmtKind::Yield:
            return failDiag<ControlSignal>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "yield"));

        case hir::HirStmtKind::Unreachable:
            return failDiag<ControlSignal>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "unreachable"));
        }
        return ControlSignal{};
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeSlotInitStmt(std::size_t FrameIdx, const hir::HirSlotInitStmt& Init)
    {
        const auto Src = Init.source();
        const auto Spn = Init.span();
        const auto* Body = CallStack[FrameIdx].Function;
        const auto& Slot = Body->LocalSlots[Init.Slot.Index];

        // Ensure local allocation exists (handles loop re-entry cleanly by issuing fresh AllocId).
        std::uint32_t AllocId = CallStack[FrameIdx].LocalSlotAllocIds[Init.Slot.Index];
        if (AllocId == ComptimeValue::InvalidIndex)
        {
            AllocId = Ledger.allocateLocalSlot(Slot.Type, false, Src, Spn);
            CallStack[FrameIdx].LocalSlotAllocIds[Init.Slot.Index] = AllocId;
            CallStack[FrameIdx].OwnsLocalAllocation[Init.Slot.Index] = true;
        }
        ConstPtrVal SlotPtr = Ledger.makeRootPtr(AllocId, false);
        if (Init.InitValue)
        {
            EvalDestination Dest = Slot.IsReferenceBinding ? EvalDestination{std::monostate{}} : EvalDestination{SlotPtr};
            auto ValRes = evalExprInFrame(FrameIdx, Init.InitValue, std::move(Dest));
            if (!ValRes)
            {
                static_cast<void>(cleanupStmtTemporaries(FrameIdx, Init.StmtTemporaries, Src, Spn));
                return propagateError<ControlSignal>(std::move(ValRes.error()));
            }
            if (auto* Direct = std::get_if<ComptimeValue>(&*ValRes))
            {
                if (auto Err = Ledger.writeAt(SlotPtr, std::move(*Direct), false, Src, Spn))
                {
                    return failDiag<ControlSignal>(*Err);
                }
            }
            if (!Slot.IsMutable && !Slot.IsReferenceBinding)
            {
                static_cast<void>(Ledger.setNodeReadonly(SlotPtr, true, Src, Spn));
            }
            if (!Slot.IsReferenceBinding)
            {
                CallStack[FrameIdx].CleanupObligations[Init.Slot.Index] = 1U;
            }
            if (Slot.DropFlag.valid() && Slot.DropFlag.Index < CallStack[FrameIdx].DropFlags.size())
            {
                CallStack[FrameIdx].DropFlags[Slot.DropFlag.Index] = 1U;
            }
        }
        if (auto Err = cleanupStmtTemporaries(FrameIdx, Init.StmtTemporaries, Src, Spn))
        {
            return failDiag<ControlSignal>(*Err);
        }
        return ControlSignal{};
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeAssignStmt(std::size_t FrameIdx, const hir::HirAssignStmt& Assign)
    {
        const auto Src = Assign.source();
        const auto Spn = Assign.span();
        auto TargetPtr = evalPlace(FrameIdx, Assign.Target, false);
        if (!TargetPtr)
        {
            return failDiag<ControlSignal>(TargetPtr.error());
        }
        if (TargetPtr->Origin == PtrOriginKind::StaticGlobal)
        {
            const auto* GlobalRef = hir::dynCast<hir::HirGlobalRefExpr>(Assign.Target);
            const std::string Name = GlobalRef ? declNameText(Session, GlobalRef->GlobalDef) : "<global>";
            return failDiag<ControlSignal>(makeDiag<core::DiagnosticKind::SemaComptimeWriteRuntimeStatic>(Src, Spn, Name));
        }
        if (auto Err = checkOriginalSlotAccess(CallStack[FrameIdx], *TargetPtr, Src, Spn))
        {
            return failDiag<ControlSignal>(*Err);
        }

        // Compound assignment: evaluate target once, evaluate RHS, apply binary op, write back.
        if (Assign.isCompoundAssign())
        {
            auto LhsVal = Ledger.readAt(*TargetPtr, Assign.Target->type(), Session.constValPool(), Src, Spn);
            if (!LhsVal)
            {
                return failDiag<ControlSignal>(LhsVal.error());
            }
            auto RhsVal = evalValueInFrame(FrameIdx, Assign.Value);
            if (!RhsVal)
            {
                return propagateError<ControlSignal>(std::move(RhsVal.error()));
            }
            ComptimeValue Updated;
            const auto& LInfo = Session.typeTable().get(Assign.Target->type());
            if (Assign.Target->type() == Session.typeTable().builtinString() && *Assign.CompoundOp == hir::HirBinaryOpKind::Add)
            {
                std::string LStr;
                std::string RStr;
                if (auto Err = materializeStringBytes(*LhsVal, LStr, Src, Spn))
                {
                    return failDiag<ControlSignal>(*Err);
                }
                if (auto Err = materializeStringBytes(*RhsVal, RStr, Src, Spn))
                {
                    return failDiag<ControlSignal>(*Err);
                }
                const std::string Combined = LStr + RStr;
                if (Combined.empty())
                {
                    Updated = ComptimeValue::makeString(Assign.Target->type(), "");
                }
                else
                {
                    auto Alloc = Ledger.allocateDynamicString(Combined, Src, Spn);
                    if (!Alloc)
                    {
                        return failDiag<ControlSignal>(Alloc.error());
                    }
                    Updated = ComptimeValue::makeDynamicString(Assign.Target->type(), *Alloc);
                }
            }
            else if (hir::isIntegerType(LInfo))
            {
                const bool Signed = hir::isSignedIntegerType(LInfo);
                const auto& LBits = LhsVal->intValue();
                const auto& RBits = RhsVal->intValue();
                std::optional<core::IntegerBits> Res;
                switch (*Assign.CompoundOp)
                {
                case hir::HirBinaryOpKind::Add:
                    Res = LBits.wrappingAdd(RBits);
                    break;
                case hir::HirBinaryOpKind::Sub:
                    Res = LBits.wrappingSub(RBits);
                    break;
                case hir::HirBinaryOpKind::Mul:
                    Res = LBits.wrappingMul(RBits);
                    break;
                case hir::HirBinaryOpKind::Div:
                    if (RBits.isZero())
                    {
                        return failDiag<ControlSignal>(makeDiag<core::DiagnosticKind::SemaComptimeIntDivByZero>(Src, Spn));
                    }
                    Res = Signed ? LBits.wrappingDivSigned(RBits) : LBits.wrappingDivUnsigned(RBits);
                    break;
                case hir::HirBinaryOpKind::Mod:
                    if (RBits.isZero())
                    {
                        return failDiag<ControlSignal>(makeDiag<core::DiagnosticKind::SemaComptimeIntDivByZero>(Src, Spn));
                    }
                    Res = Signed ? LBits.wrappingRemSigned(RBits) : LBits.wrappingRemUnsigned(RBits);
                    break;
                case hir::HirBinaryOpKind::BitAnd:
                    Res = LBits.bitwiseAnd(RBits);
                    break;
                case hir::HirBinaryOpKind::BitOr:
                    Res = LBits.bitwiseOr(RBits);
                    break;
                case hir::HirBinaryOpKind::BitXor:
                    Res = LBits.bitwiseXor(RBits);
                    break;
                case hir::HirBinaryOpKind::Shl:
                case hir::HirBinaryOpKind::Shr:
                    {
                        const bool RSigned = hir::isSignedIntegerType(Session.typeTable().get(Assign.Value->type()));
                        if (RSigned && RBits.isNegative())
                        {
                            return failDiag<ControlSignal>(makeDiag<core::DiagnosticKind::SemaNegativeShift>(Src, Spn, RBits.toDecimalString(true), formatTypeName(Session, Assign.Target->type())));
                        }
                        const auto Amt = RBits.tryGetUInt64().value_or(UINT64_MAX);
                        if (*Assign.CompoundOp == hir::HirBinaryOpKind::Shl)
                        {
                            Res = Amt >= LBits.bitWidth() ? core::IntegerBits::fromUnsigned(LBits.bitWidth(), 0U) : LBits.shiftLeftWrapping(Amt);
                        }
                        else
                        {
                            Res = Signed ? LBits.shiftRightArithmetic(Amt) : LBits.shiftRightLogical(Amt);
                        }
                        break;
                    }
                default:
                    break;
                }
                if (!Res)
                {
                    return failDiag<ControlSignal>(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Src, Spn, "compound assign", "integer op failed"));
                }
                Updated = Signed ? ComptimeValue::makeSignedInt(Assign.Target->type(), std::move(*Res)) : ComptimeValue::makeUnsignedInt(Assign.Target->type(), std::move(*Res));
            }
            else
            {
                // Reuse evalBinaryOp for float compound ops.
                const auto IdL = Session.constValPool().intern(*LhsVal);
                const auto IdR = Session.constValPool().intern(*RhsVal);
                hir::HirArena ScratchArena;
                hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable());
                static_cast<void>(ScratchBuilder.beginFunction(hir::HirFunctionHeader{.Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .Source = Src, .Span = Spn}));
                const auto* EL = ScratchBuilder.buildConstVal(IdL, LhsVal->Type, hir::PlaceCategory::Rvalue, Spn);
                const auto* ER = ScratchBuilder.buildConstVal(IdR, RhsVal->Type, hir::PlaceCategory::Rvalue, Spn);
                const auto* BinExpr = ScratchBuilder.buildBinaryArith(*Assign.CompoundOp, EL, ER, Assign.Target->type(), Spn);
                auto BinRes = evalBinaryOp(FrameIdx, *hir::cast<hir::HirBinaryArithExpr>(BinExpr));
                if (!BinRes)
                {
                    return propagateError<ControlSignal>(std::move(BinRes.error()));
                }
                Updated = std::move(*BinRes);
            }
            if (auto Err = Ledger.writeAt(*TargetPtr, std::move(Updated), false, Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
            if (auto Err = cleanupStmtTemporaries(FrameIdx, Assign.StmtTemporaries, Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
            return ControlSignal{};
        }

        // Determine whether this assignment is Init or Update.
        bool IsInit = Assign.Mode == hir::AssignmentMode::FirstOrRebuildInit;
        if (Assign.Mode == hir::AssignmentMode::ConditionalInitOrUpdate)
        {
            const auto Flag = Assign.Plan.TargetDropFlag;
            const bool Live = Flag.valid() && Flag.Index < CallStack[FrameIdx].DropFlags.size() ? CallStack[FrameIdx].DropFlags[Flag.Index] != 0U : Ledger.isSlotInitialized(*TargetPtr);
            IsInit = !Live;
        }
        else if (Assign.Mode == hir::AssignmentMode::Undetermined)
        {
            IsInit = !Ledger.isSlotInitialized(*TargetPtr);
        }

        if (IsInit)
        {
            EvalDestination Dest = *TargetPtr;
            auto ValRes = evalExprInFrame(FrameIdx, Assign.Value, std::move(Dest));
            if (!ValRes)
            {
                static_cast<void>(cleanupStmtTemporaries(FrameIdx, Assign.StmtTemporaries, Src, Spn));
                return propagateError<ControlSignal>(std::move(ValRes.error()));
            }
            if (auto* Direct = std::get_if<ComptimeValue>(&*ValRes))
            {
                if (auto Err = Ledger.writeAt(*TargetPtr, std::move(*Direct), false, Src, Spn))
                {
                    return failDiag<ControlSignal>(*Err);
                }
            }
            if (const auto* SlotRef = hir::dynCast<hir::HirSlotRefExpr>(Assign.Target))
            {
                CallStack[FrameIdx].CleanupObligations[SlotRef->Slot.Index] = 1U;
                const auto& Slot = CallStack[FrameIdx].Function->LocalSlots[SlotRef->Slot.Index];
                if (Slot.Kind == hir::LocalSlotKind::OuterComptimeVar)
                {
                    static_cast<void>(commitPersistentWrite(Slot.OuterComptimeVarKey, InitializedDestination{*TargetPtr}, Src, Spn));
                }
                if (!Slot.IsMutable && !Slot.IsReferenceBinding)
                {
                    static_cast<void>(Ledger.setNodeReadonly(*TargetPtr, true, Src, Spn));
                }
                if (Slot.DropFlag.valid() && Slot.DropFlag.Index < CallStack[FrameIdx].DropFlags.size())
                {
                    CallStack[FrameIdx].DropFlags[Slot.DropFlag.Index] = 1U;
                }
            }
            if (auto Err = cleanupStmtTemporaries(FrameIdx, Assign.StmtTemporaries, Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
            return ControlSignal{};
        }

        // Update of an already live target.
        std::optional<ConstPtrVal> RhsPlace;
        EvalResult RhsResult = std::monostate{};
        if (Assign.Value->category() != hir::PlaceCategory::Rvalue)
        {
            auto Place = evalPlace(FrameIdx, Assign.Value, false);
            if (!Place)
            {
                return failDiag<ControlSignal>(Place.error());
            }
            RhsPlace = std::move(*Place);
        }
        else
        {
            auto ValRes = evalExprInFrame(FrameIdx, Assign.Value, std::monostate{});
            if (!ValRes)
            {
                static_cast<void>(cleanupStmtTemporaries(FrameIdx, Assign.StmtTemporaries, Src, Spn));
                return propagateError<ControlSignal>(std::move(ValRes.error()));
            }
            RhsResult = std::move(*ValRes);
        }

        if (auto Err = executeAssignUpdate(FrameIdx, *TargetPtr, Assign.Plan.Update, RhsResult, RhsPlace, Assign.Target->type(), Src, Spn))
        {
            return failDiag<ControlSignal>(*Err);
        }
        if (auto Err = cleanupStmtTemporaries(FrameIdx, Assign.StmtTemporaries, Src, Spn))
        {
            return failDiag<ControlSignal>(*Err);
        }
        return ControlSignal{};
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeExprStmt(std::size_t FrameIdx, const hir::HirExprStmt& ExprStmt)
    {
        const auto Src = ExprStmt.source();
        const auto Spn = ExprStmt.span();
        if (ExprStmt.Expr)
        {
            auto Res = evalExprInFrame(FrameIdx, ExprStmt.Expr, std::monostate{});
            if (!Res)
            {
                static_cast<void>(cleanupStmtTemporaries(FrameIdx, ExprStmt.StmtTemporaries, Src, Spn));
                return propagateError<ControlSignal>(std::move(Res.error()));
            }
            // If an unconsumed rvalue expression initialized a temporary slot directly, drop and release it.
            // Never drop or release an existing target initialized in place (e.g. super(...), delegated self(...), placement new, or explicit destination).
            bool OwnsFreshTemporary = true;
            if (const auto* Ctor = hir::dynCast<hir::HirConstructExpr>(ExprStmt.Expr))
            {
                if (Ctor->Plan.TargetKind == hir::ConstructTargetKind::BaseSubobject || Ctor->Plan.TargetKind == hir::ConstructTargetKind::DelegatedSelf || !Ctor->Destination.isNone())
                {
                    OwnsFreshTemporary = false;
                }
            }
            else if (ExprStmt.Expr->kind() == hir::HirExprKind::PlacementNew)
            {
                OwnsFreshTemporary = false;
            }
            else if (const auto* Call = hir::dynCast<hir::HirCallExpr>(ExprStmt.Expr); Call && !Call->SretDestination.isNone())
            {
                OwnsFreshTemporary = false;
            }
            else if (const auto* Closure = hir::dynCast<hir::HirMakeClosureExpr>(ExprStmt.Expr); Closure && !Closure->Destination.isNone())
            {
                OwnsFreshTemporary = false;
            }
            if (OwnsFreshTemporary)
            {
                if (auto* InitDest = std::get_if<InitializedDestination>(&*Res))
                {
                    if (InitDest->Address.Origin == PtrOriginKind::ComptimeLocal)
                    {
                        bool OwnedByFrameSlot = false;
                        for (const auto& Frame : CallStack)
                        {
                            if (std::ranges::contains(Frame.LocalSlotAllocIds, InitDest->Address.AllocOrBlobId))
                            {
                                OwnedByFrameSlot = true;
                                break;
                            }
                        }
                        if (!OwnedByFrameSlot)
                        {
                            if (const auto* Blk = Ledger.findBlock(InitDest->Address.AllocOrBlobId); Blk && !Blk->IsFreed)
                            {
                                if (Ledger.isSlotInitialized(InitDest->Address))
                                {
                                    if (auto Err = runDropInPlace(FrameIdx, InitDest->Address, ExprStmt.Expr->type(), true, Src, Spn))
                                    {
                                        return failDiag<ControlSignal>(*Err);
                                    }
                                }
                                static_cast<void>(Ledger.releaseLocalSlot(InitDest->Address.AllocOrBlobId, Src, Spn));
                            }
                        }
                    }
                }
            }
        }
        if (auto Err = cleanupStmtTemporaries(FrameIdx, ExprStmt.StmtTemporaries, Src, Spn))
        {
            return failDiag<ControlSignal>(*Err);
        }
        return ControlSignal{};
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeIfStmt(std::size_t FrameIdx, const hir::HirIfStmt& If)
    {
        const auto Src = If.source();
        const auto Spn = If.span();
        auto Cond = evalValueInFrame(FrameIdx, If.Cond);
        if (!Cond)
        {
            static_cast<void>(cleanupStmtTemporaries(FrameIdx, If.CondTemporaries, Src, Spn));
            return propagateError<ControlSignal>(std::move(Cond.error()));
        }
        if (auto Err = cleanupStmtTemporaries(FrameIdx, If.CondTemporaries, Src, Spn))
        {
            return failDiag<ControlSignal>(*Err);
        }
        if (Cond->boolValue())
        {
            return executeBlock(FrameIdx, If.ThenBlock);
        }
        return If.ElseBlock ? executeBlock(FrameIdx, If.ElseBlock) : ControlSignal{};
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeWhileStmt(std::size_t FrameIdx, const hir::HirWhileStmt& W)
    {
        const auto Src = W.source();
        const auto Spn = W.span();
        while (true)
        {
            if (!W.CondIsLiteralTrue)
            {
                auto Cond = evalValueInFrame(FrameIdx, W.Cond);
                if (!Cond)
                {
                    static_cast<void>(cleanupStmtTemporaries(FrameIdx, W.CondTemporaries, Src, Spn));
                    return propagateError<ControlSignal>(std::move(Cond.error()));
                }
                if (auto Err = cleanupStmtTemporaries(FrameIdx, W.CondTemporaries, Src, Spn))
                {
                    return failDiag<ControlSignal>(*Err);
                }
                if (!Cond->boolValue())
                {
                    break;
                }
            }
            else if (auto Err = stepAndCheckBudget(Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
            auto Sig = executeBlock(FrameIdx, W.BodyBlock);
            if (!Sig)
            {
                return Sig;
            }
            if (Sig->Kind == ControlFlowKind::Break && Sig->JumpTargetId == W.LoopTargetId)
            {
                break;
            }
            if (Sig->Kind == ControlFlowKind::Continue && Sig->JumpTargetId == W.LoopTargetId)
            {
                continue;
            }
            if (Sig->Kind != ControlFlowKind::Normal)
            {
                return Sig;
            }
        }
        return ControlSignal{};
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeDoWhileStmt(std::size_t FrameIdx, const hir::HirDoWhileStmt& DW)
    {
        const auto Src = DW.source();
        const auto Spn = DW.span();
        while (true)
        {
            auto Sig = executeBlock(FrameIdx, DW.BodyBlock);
            if (!Sig)
            {
                return Sig;
            }
            if (Sig->Kind == ControlFlowKind::Break && Sig->JumpTargetId == DW.LoopTargetId)
            {
                break;
            }
            if (Sig->Kind != ControlFlowKind::Normal && !(Sig->Kind == ControlFlowKind::Continue && Sig->JumpTargetId == DW.LoopTargetId))
            {
                return Sig;
            }
            if (!DW.CondIsLiteralTrue)
            {
                auto Cond = evalValueInFrame(FrameIdx, DW.Cond);
                if (!Cond)
                {
                    static_cast<void>(cleanupStmtTemporaries(FrameIdx, DW.CondTemporaries, Src, Spn));
                    return propagateError<ControlSignal>(std::move(Cond.error()));
                }
                if (auto Err = cleanupStmtTemporaries(FrameIdx, DW.CondTemporaries, Src, Spn))
                {
                    return failDiag<ControlSignal>(*Err);
                }
                if (!Cond->boolValue())
                {
                    break;
                }
            }
            else if (auto Err = stepAndCheckBudget(Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
        }
        return ControlSignal{};
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeForClassicStmt(std::size_t FrameIdx, const hir::HirForClassicStmt& For)
    {
        const auto Src = For.source();
        const auto Spn = For.span();
        std::size_t PrevInitDefer = 0U;
        if (For.InitScope.valid() && For.InitScope.Index < CallStack[FrameIdx].DeferPrefixEnds.size())
        {
            PrevInitDefer = CallStack[FrameIdx].DeferPrefixEnds[For.InitScope.Index];
            CallStack[FrameIdx].DeferPrefixEnds[For.InitScope.Index] = 0U;
        }
        for (const hir::HirStmt* InitStmt : For.InitStmts)
        {
            auto Res = executeStmt(FrameIdx, InitStmt);
            if (!Res)
            {
                return Res;
            }
        }
        ControlSignal LoopSignal;
        while (true)
        {
            if (For.Cond && !For.CondIsLiteralTrue)
            {
                auto Cond = evalValueInFrame(FrameIdx, For.Cond);
                if (!Cond)
                {
                    static_cast<void>(cleanupStmtTemporaries(FrameIdx, For.CondTemporaries, Src, Spn));
                    return propagateError<ControlSignal>(std::move(Cond.error()));
                }
                if (auto Err = cleanupStmtTemporaries(FrameIdx, For.CondTemporaries, Src, Spn))
                {
                    return failDiag<ControlSignal>(*Err);
                }
                if (!Cond->boolValue())
                {
                    break;
                }
            }
            else if (auto Err = stepAndCheckBudget(Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
            auto Sig = executeBlock(FrameIdx, For.BodyBlock);
            if (!Sig)
            {
                return Sig;
            }
            if (Sig->Kind == ControlFlowKind::Break && Sig->JumpTargetId == For.LoopTargetId)
            {
                break;
            }
            if (Sig->Kind != ControlFlowKind::Normal && !(Sig->Kind == ControlFlowKind::Continue && Sig->JumpTargetId == For.LoopTargetId))
            {
                LoopSignal = std::move(*Sig);
                break;
            }
            if (For.StepBlock)
            {
                auto StepSig = executeBlock(FrameIdx, For.StepBlock);
                if (!StepSig)
                {
                    return StepSig;
                }
            }
        }
        if (LoopSignal.Kind == ControlFlowKind::Normal && For.InitScope.valid())
        {
            if (auto Err = unwindScopes(FrameIdx, For.InitScope, For.InitScope, true, Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
        }
        if (For.InitScope.valid() && For.InitScope.Index < CallStack[FrameIdx].DeferPrefixEnds.size())
        {
            CallStack[FrameIdx].DeferPrefixEnds[For.InitScope.Index] = PrevInitDefer;
        }
        return LoopSignal;
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeSwitchStmt(std::size_t FrameIdx, const hir::HirSwitchStmt& Sw)
    {
        const auto Src = Sw.source();
        const auto Spn = Sw.span();
        for (const hir::HirStmt* InitStmt : Sw.InitStmts)
        {
            auto Res = executeStmt(FrameIdx, InitStmt);
            if (!Res)
            {
                return Res;
            }
        }
        auto Scrutinee = evalValueInFrame(FrameIdx, Sw.Scrutinee);
        if (!Scrutinee)
        {
            return propagateError<ControlSignal>(std::move(Scrutinee.error()));
        }
        const hir::HirBlockStmt* MatchedArm = Sw.DefaultBlock;
        for (const auto& Arm : Sw.Arms)
        {
            bool Hit = false;
            for (const auto& Pat : Arm.Patterns)
            {
                const auto& LowVal = Session.constValPool().get(Pat.LowOrSingle);
                if (Pat.Kind == hir::SwitchPatternKind::SingleValue)
                {
                    auto Eq = compareValuesEqual(*Scrutinee, LowVal, Src, Spn);
                    if (Eq && *Eq)
                    {
                        Hit = true;
                        break;
                    }
                }
                else
                {
                    const auto& HighVal = Session.constValPool().get(Pat.HighBound);
                    if (Scrutinee->Kind == ComptimeValueKind::Char && LowVal.Kind == ComptimeValueKind::Char && HighVal.Kind == ComptimeValueKind::Char)
                    {
                        Hit = Scrutinee->charValue() >= LowVal.charValue() && Scrutinee->charValue() <= HighVal.charValue();
                    }
                    else if ((Scrutinee->Kind == ComptimeValueKind::SignedInt || Scrutinee->Kind == ComptimeValueKind::UnsignedInt) && (LowVal.Kind == Scrutinee->Kind) && (HighVal.Kind == Scrutinee->Kind))
                    {
                        const bool Signed = Scrutinee->Kind == ComptimeValueKind::SignedInt;
                        const auto LoOrd = Signed ? Scrutinee->intValue().compareSigned(LowVal.intValue()) : Scrutinee->intValue().compareUnsigned(LowVal.intValue());
                        const auto HiOrd = Signed ? Scrutinee->intValue().compareSigned(HighVal.intValue()) : Scrutinee->intValue().compareUnsigned(HighVal.intValue());
                        Hit = LoOrd && HiOrd && (*LoOrd >= 0) && (*HiOrd <= 0);
                    }
                    if (Hit)
                    {
                        break;
                    }
                }
            }
            if (Hit)
            {
                MatchedArm = Arm.Body;
                break;
            }
        }
        ControlSignal Sig;
        if (MatchedArm)
        {
            auto ArmRes = executeBlock(FrameIdx, MatchedArm);
            if (!ArmRes)
            {
                return ArmRes;
            }
            Sig = std::move(*ArmRes);
            if (Sig.Kind == ControlFlowKind::Break && Sig.JumpTargetId == Sw.SwitchTargetId)
            {
                Sig = ControlSignal{};
            }
        }
        if (Sig.Kind == ControlFlowKind::Normal && Sw.InitScope.valid())
        {
            if (auto Err = unwindScopes(FrameIdx, Sw.ScrutineeScope.valid() ? Sw.ScrutineeScope : Sw.InitScope, Sw.InitScope, true, Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
        }
        return Sig;
    }

    ExpansionResult<ComptimeEvaluator::ControlSignal> ComptimeEvaluator::executeReturnStmt(std::size_t FrameIdx, const hir::HirReturnStmt& Ret)
    {
        const auto Src = Ret.source();
        const auto Spn = Ret.span();
        EvalResult ReturnVal = std::monostate{};
        if (Ret.Value)
        {
            EvalDestination Dest = CallStack[FrameIdx].SretDestination ? EvalDestination{*CallStack[FrameIdx].SretDestination} : EvalDestination{std::monostate{}};
            if (Ret.TransferKind == hir::ReturnTransferKind::ImplicitMove && hir::isa<hir::HirSlotRefExpr>(Ret.Value))
            {
                const auto SlotId = hir::cast<hir::HirSlotRefExpr>(Ret.Value)->Slot;
                const auto AllocId = CallStack[FrameIdx].LocalSlotAllocIds[SlotId.Index];
                ConstPtrVal SrcPtr = Ledger.makeRootPtr(AllocId, false);
                auto Val = Ledger.readAt(SrcPtr, Ret.Value->type(), Session.constValPool(), Src, Spn);
                if (!Val)
                {
                    return failDiag<ControlSignal>(Val.error());
                }
                if (auto Err = Ledger.markSlotDeinited(SrcPtr, SlotEndKind::MoveSlot, Src, Spn))
                {
                    return failDiag<ControlSignal>(*Err);
                }
                CallStack[FrameIdx].CleanupObligations[SlotId.Index] = 0U;
                const auto& SlotMeta = CallStack[FrameIdx].Function->LocalSlots[SlotId.Index];
                if (SlotMeta.DropFlag.valid() && SlotMeta.DropFlag.Index < CallStack[FrameIdx].DropFlags.size())
                {
                    CallStack[FrameIdx].DropFlags[SlotMeta.DropFlag.Index] = 0U;
                }
                if (CallStack[FrameIdx].SretDestination)
                {
                    if (auto Err = Ledger.writeAt(*CallStack[FrameIdx].SretDestination, std::move(*Val), false, Src, Spn))
                    {
                        return failDiag<ControlSignal>(*Err);
                    }
                    ReturnVal = InitializedDestination{*CallStack[FrameIdx].SretDestination};
                }
                else
                {
                    ReturnVal = std::move(*Val);
                }
            }
            else
            {
                auto ValRes = evalExprInFrame(FrameIdx, Ret.Value, std::move(Dest));
                if (!ValRes)
                {
                    static_cast<void>(cleanupStmtTemporaries(FrameIdx, Ret.StmtTemporaries, Src, Spn));
                    return propagateError<ControlSignal>(std::move(ValRes.error()));
                }
                if (CallStack[FrameIdx].SretDestination && std::holds_alternative<ComptimeValue>(*ValRes))
                {
                    if (auto Err = Ledger.writeAt(*CallStack[FrameIdx].SretDestination, std::move(std::get<ComptimeValue>(*ValRes)), false, Src, Spn))
                    {
                        return failDiag<ControlSignal>(*Err);
                    }
                    ReturnVal = InitializedDestination{*CallStack[FrameIdx].SretDestination};
                }
                else
                {
                    ReturnVal = std::move(*ValRes);
                }
            }
        }
        if (auto Err = cleanupStmtTemporaries(FrameIdx, Ret.StmtTemporaries, Src, Spn))
        {
            return failDiag<ControlSignal>(*Err);
        }
        if (Ret.FromScope.valid())
        {
            if (auto Err = unwindScopes(FrameIdx, Ret.FromScope, {}, true, Src, Spn))
            {
                return failDiag<ControlSignal>(*Err);
            }
        }
        ControlSignal Sig;
        Sig.Kind = ControlFlowKind::Return;
        Sig.ReturnValue = std::move(ReturnVal);
        return Sig;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::cleanupStmtTemporaries(std::size_t FrameIdx, std::span<const hir::StmtTemporaryCleanup> Temps, core::SourceId Source, core::SourceRange Span)
    {
        for (const auto& Temp : Temps)
        {
            if (!Temp.Slot.valid() || Temp.Slot.Index >= CallStack[FrameIdx].LocalSlotAllocIds.size())
            {
                continue;
            }
            const bool ActiveFlag = !Temp.ConditionFlag.valid() || (Temp.ConditionFlag.Index < CallStack[FrameIdx].DropFlags.size() && CallStack[FrameIdx].DropFlags[Temp.ConditionFlag.Index] != 0U);
            const auto AllocId = CallStack[FrameIdx].LocalSlotAllocIds[Temp.Slot.Index];
            if (AllocId == ComptimeValue::InvalidIndex)
            {
                continue;
            }
            if (ActiveFlag && CallStack[FrameIdx].CleanupObligations[Temp.Slot.Index] != 0U)
            {
                if (auto Err = verifySlotCleanupObligation(FrameIdx, Temp.Slot, Temp.PartialMoveExclusions, Source, Span))
                {
                    return Err;
                }
                CallStack[FrameIdx].CleanupObligations[Temp.Slot.Index] = 0U;
                if (Temp.ConditionFlag.valid() && Temp.ConditionFlag.Index < CallStack[FrameIdx].DropFlags.size())
                {
                    CallStack[FrameIdx].DropFlags[Temp.ConditionFlag.Index] = 0U;
                }
            }
            if (CallStack[FrameIdx].OwnsLocalAllocation[Temp.Slot.Index])
            {
                static_cast<void>(Ledger.releaseLocalSlot(AllocId, Source, Span));
                CallStack[FrameIdx].OwnsLocalAllocation[Temp.Slot.Index] = false;
                CallStack[FrameIdx].LocalSlotAllocIds[Temp.Slot.Index] = ComptimeValue::InvalidIndex;
            }
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::verifySlotCleanupObligation(std::size_t FrameIdx, hir::LocalSlotId Slot, std::span<const hir::PartialMovePath> Exclusions, core::SourceId Source, core::SourceRange Span)
    {
        const auto* Body = CallStack[FrameIdx].Function;
        if (!Body || Slot.Index >= Body->LocalSlots.size())
        {
            return std::nullopt;
        }
        const auto& SlotMeta = Body->LocalSlots[Slot.Index];
        const auto AllocId = CallStack[FrameIdx].LocalSlotAllocIds[Slot.Index];
        if (AllocId == ComptimeValue::InvalidIndex)
        {
            return std::nullopt;
        }
        ConstPtrVal RootPtr = Ledger.makeRootPtr(AllocId, false);
        if (!SlotMeta.IsMutable && !SlotMeta.IsReferenceBinding)
        {
            static_cast<void>(Ledger.setNodeReadonly(RootPtr, false, Source, Span));
        }
        if (Exclusions.empty())
        {
            if (!Ledger.isSlotInitialized(RootPtr))
            {
                return makeDiag<core::DiagnosticKind::SemaComptimeInvalidDrop>(Source, Span);
            }
            return runDropInPlace(FrameIdx, RootPtr, SlotMeta.Type, true, Source, Span);
        }

        // Partial move exclusions: drop non-excluded direct fields in reverse order.
        const auto* Info = Session.layoutTable().findNominalInfo(SlotMeta.Type);
        const auto& Ty = Session.typeTable().get(SlotMeta.Type);
        if (Info)
        {
            for (std::size_t I = Info->Fields.size(); I-- > 0U;)
            {
                bool Excluded = false;
                for (const auto& Path : Exclusions)
                {
                    if (!Path.Steps.empty() && Path.Steps.front().Kind == hir::PartialMoveStepKind::FieldOrTuple && Path.Steps.front().FieldOrTupleOrdinal == I)
                    {
                        Excluded = true;
                        break;
                    }
                }
                if (Excluded)
                {
                    continue;
                }
                auto FieldPtr = Ledger.projectField(RootPtr, SlotMeta.Type, static_cast<std::uint32_t>(I), Info->Fields[I].FieldType, false, false, Source, Span);
                if (FieldPtr && Ledger.isSlotInitialized(*FieldPtr))
                {
                    if (auto Err = runDropInPlace(FrameIdx, *FieldPtr, Info->Fields[I].FieldType, true, Source, Span))
                    {
                        return Err;
                    }
                }
            }
        }
        else if (Ty.Kind == hir::SemTypeKind::Tuple)
        {
            for (std::size_t I = Ty.TupleElements.size(); I-- > 0U;)
            {
                bool Excluded = false;
                for (const auto& Path : Exclusions)
                {
                    if (!Path.Steps.empty() && Path.Steps.front().Kind == hir::PartialMoveStepKind::FieldOrTuple && Path.Steps.front().FieldOrTupleOrdinal == I)
                    {
                        Excluded = true;
                        break;
                    }
                }
                if (Excluded)
                {
                    continue;
                }
                auto ElemPtr = Ledger.projectTupleElement(RootPtr, SlotMeta.Type, static_cast<std::uint32_t>(I), Ty.TupleElements[I], false, Source, Span);
                if (ElemPtr && Ledger.isSlotInitialized(*ElemPtr))
                {
                    if (auto Err = runDropInPlace(FrameIdx, *ElemPtr, Ty.TupleElements[I], true, Source, Span))
                    {
                        return Err;
                    }
                }
            }
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::unwindScopes(std::size_t FrameIdx, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope, bool IncludeStopScope, core::SourceId Source, core::SourceRange Span)
    {
        const auto* Body = CallStack[FrameIdx].Function;
        if (!Body)
        {
            return std::nullopt;
        }
        hir::CleanupScopeId Cur = FromScope;
        while (Cur.valid() && Cur.Index < Body->CleanupScopes.size())
        {
            if (!IncludeStopScope && Cur == StopBeforeScope)
            {
                break;
            }
            const auto& Scope = Body->CleanupScopes[Cur.Index];
            const std::size_t ActiveDeferLimit = Cur.Index < CallStack[FrameIdx].DeferPrefixEnds.size() ? CallStack[FrameIdx].DeferPrefixEnds[Cur.Index] : 0U;
            // Execute cleanup actions in reverse order.
            for (std::size_t I = Scope.Actions.size(); I-- > 0U;)
            {
                const auto& Action = Scope.Actions[I];
                const core::SourceId ActSrc = Action.Source.valid() ? Action.Source : Source;
                const core::SourceRange ActSpn = Action.Span.isValid() ? Action.Span : Span;
                switch (Action.Kind)
                {
                case hir::CleanupActionKind::DeferStmtBlock:
                    if (I < ActiveDeferLimit && Action.DeferBody)
                    {
                        if (auto Err = stepAndCheckBudget(ActSrc, ActSpn))
                        {
                            return Err;
                        }
                        auto DeferRes = executeBlock(FrameIdx, Action.DeferBody);
                        if (!DeferRes)
                        {
                            if (auto* Diag = std::get_if<core::Diagnostic>(&DeferRes.error()))
                            {
                                return *Diag;
                            }
                            return makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(ActSrc, ActSpn, "pending defer");
                        }
                    }
                    break;
                case hir::CleanupActionKind::DropSlotUnconditional:
                case hir::CleanupActionKind::DropSlotIfFlagged:
                case hir::CleanupActionKind::DropSlotWithPartialExclusion:
                    {
                        if (!Action.TargetSlot.valid() || Action.TargetSlot.Index >= CallStack[FrameIdx].CleanupObligations.size())
                        {
                            break;
                        }
                        if (Action.Kind == hir::CleanupActionKind::DropSlotIfFlagged && Action.ConditionFlag.valid() && Action.ConditionFlag.Index < CallStack[FrameIdx].DropFlags.size() && CallStack[FrameIdx].DropFlags[Action.ConditionFlag.Index] == 0U)
                        {
                            break;
                        }
                        if (CallStack[FrameIdx].CleanupObligations[Action.TargetSlot.Index] == 0U)
                        {
                            break;
                        }
                        if (auto Err = verifySlotCleanupObligation(FrameIdx, Action.TargetSlot, Action.PartialMoveExclusions, ActSrc, ActSpn))
                        {
                            return Err;
                        }
                        CallStack[FrameIdx].CleanupObligations[Action.TargetSlot.Index] = 0U;
                        if (Action.ConditionFlag.valid() && Action.ConditionFlag.Index < CallStack[FrameIdx].DropFlags.size())
                        {
                            CallStack[FrameIdx].DropFlags[Action.ConditionFlag.Index] = 0U;
                        }
                        break;
                    }
                case hir::CleanupActionKind::Inactive:
                    // Even when an action is Inactive (e.g. trivial drop), still verify restoration of any obligated slot.
                    if (Action.TargetSlot.valid() && Action.TargetSlot.Index < CallStack[FrameIdx].CleanupObligations.size() && CallStack[FrameIdx].CleanupObligations[Action.TargetSlot.Index] != 0U)
                    {
                        if (auto Err = verifySlotCleanupObligation(FrameIdx, Action.TargetSlot, Action.PartialMoveExclusions, ActSrc, ActSpn))
                        {
                            return Err;
                        }
                        CallStack[FrameIdx].CleanupObligations[Action.TargetSlot.Index] = 0U;
                    }
                    break;
                }
            }
            if (Cur.Index < CallStack[FrameIdx].DeferPrefixEnds.size())
            {
                CallStack[FrameIdx].DeferPrefixEnds[Cur.Index] = 0U;
            }
            if (auto Err = retireScopeLocals(FrameIdx, Cur, Source, Span))
            {
                return Err;
            }
            if (IncludeStopScope && Cur == StopBeforeScope)
            {
                break;
            }
            Cur = Scope.Parent;
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::retireScopeLocals(std::size_t FrameIdx, hir::CleanupScopeId Scope, core::SourceId Source, core::SourceRange Span)
    {
        const auto* Body = CallStack[FrameIdx].Function;
        if (!Body)
        {
            return std::nullopt;
        }
        for (std::size_t I = Body->LocalSlots.size(); I-- > 0U;)
        {
            const auto& Slot = Body->LocalSlots[I];
            if (Slot.DeclarationScope != Scope || Slot.Kind == hir::LocalSlotKind::OuterComptimeVar || Slot.Kind == hir::LocalSlotKind::SretTarget)
            {
                continue;
            }
            if (CallStack[FrameIdx].OwnsLocalAllocation[I] && CallStack[FrameIdx].LocalSlotAllocIds[I] != ComptimeValue::InvalidIndex)
            {
                if (auto Err = Ledger.releaseLocalSlot(CallStack[FrameIdx].LocalSlotAllocIds[I], Source, Span))
                {
                    return Err;
                }
                CallStack[FrameIdx].OwnsLocalAllocation[I] = false;
                CallStack[FrameIdx].LocalSlotAllocIds[I] = ComptimeValue::InvalidIndex;
            }
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::runDropInPlace(std::size_t FrameIdx, const ConstPtrVal& TargetPtr, hir::TypeId Type, bool CheckUnionNontrivial, core::SourceId Source, core::SourceRange Span)
    {
        if (auto Err = checkProtectedAssignmentTargets(TargetPtr, Source, Span))
        {
            return Err;
        }
        if (auto Err = stepAndCheckBudget(Source, Span))
        {
            return Err;
        }
        if (!Ledger.isSlotInitialized(TargetPtr))
        {
            return makeDiag<core::DiagnosticKind::SemaComptimeInvalidDrop>(Source, Span);
        }
        const auto& TypeInfo = Session.typeTable().get(Type);

        // Dynamic strings release their backing heap block on drop.
        if (TypeInfo.Kind == hir::SemTypeKind::String)
        {
            auto Val = Ledger.readAt(TargetPtr, Type, Session.constValPool(), Source, Span);
            if (Val && Val->Kind == ComptimeValueKind::String && Val->IsDynamicStringHeap && Val->DynamicStringAllocId != ComptimeValue::InvalidIndex)
            {
                static_cast<void>(Ledger.freeHeapBlock(Val->DynamicStringAllocId, ComptimeAllocKind::DynamicString, Source, Span));
            }
            return Ledger.markSlotDeinited(TargetPtr, SlotEndKind::ExplicitDrop, Source, Span);
        }

        // Two-slot erased function values holding a heap ClosureEnv drop and free the env.
        if (TypeInfo.Kind == hir::SemTypeKind::Function && TypeInfo.FuncSig && !hir::isSingleSlotFunction(*TypeInfo.FuncSig))
        {
            auto Val = Ledger.readAt(TargetPtr, Type, Session.constValPool(), Source, Span);
            if (Val && Val->Kind == ComptimeValueKind::FuncValue && Val->ClosureEnvPtr.Origin == PtrOriginKind::ComptimeHeap)
            {
                if (const auto* EnvBlk = Ledger.findBlock(Val->ClosureEnvPtr.AllocOrBlobId); EnvBlk && !EnvBlk->IsFreed)
                {
                    static_cast<void>(runDropInPlace(FrameIdx, Val->ClosureEnvPtr, EnvBlk->ElementType, true, Source, Span));
                    static_cast<void>(Ledger.freeHeapBlock(EnvBlk->AllocId, ComptimeAllocKind::ClosureEnv, Source, Span));
                }
            }
            return Ledger.markSlotDeinited(TargetPtr, SlotEndKind::ExplicitDrop, Source, Span);
        }

        if (TypeInfo.Kind == hir::SemTypeKind::Array)
        {
            for (std::uint64_t I = TypeInfo.ArrayCount; I-- > 0U;)
            {
                auto ElemPtr = Ledger.projectIndex(TargetPtr, Type, I, TypeInfo.ArrayCount, false, false, Source, Span);
                if (ElemPtr && Ledger.isSlotInitialized(*ElemPtr))
                {
                    if (auto Err = runDropInPlace(FrameIdx, *ElemPtr, TypeInfo.ElementType, CheckUnionNontrivial, Source, Span))
                    {
                        return Err;
                    }
                }
            }
            return Ledger.markSlotDeinited(TargetPtr, SlotEndKind::ExplicitDrop, Source, Span);
        }

        if (TypeInfo.Kind == hir::SemTypeKind::Tuple)
        {
            for (std::size_t I = TypeInfo.TupleElements.size(); I-- > 0U;)
            {
                auto ElemPtr = Ledger.projectTupleElement(TargetPtr, Type, static_cast<std::uint32_t>(I), TypeInfo.TupleElements[I], false, Source, Span);
                if (ElemPtr && Ledger.isSlotInitialized(*ElemPtr))
                {
                    if (auto Err = runDropInPlace(FrameIdx, *ElemPtr, TypeInfo.TupleElements[I], CheckUnionNontrivial, Source, Span))
                    {
                        return Err;
                    }
                }
            }
            return Ledger.markSlotDeinited(TargetPtr, SlotEndKind::ExplicitDrop, Source, Span);
        }

        if (TypeInfo.Kind == hir::SemTypeKind::Closure)
        {
            for (std::size_t I = TypeInfo.ClosureCaptures.size(); I-- > 0U;)
            {
                if (!TypeInfo.ClosureCaptures[I].IsRef)
                {
                    auto CapPtr = Ledger.projectField(TargetPtr, Type, static_cast<std::uint32_t>(I), TypeInfo.ClosureCaptures[I].FieldType, false, false, Source, Span);
                    if (CapPtr && Ledger.isSlotInitialized(*CapPtr))
                    {
                        if (auto Err = runDropInPlace(FrameIdx, *CapPtr, TypeInfo.ClosureCaptures[I].FieldType, CheckUnionNontrivial, Source, Span))
                        {
                            return Err;
                        }
                    }
                }
            }
            return Ledger.markSlotDeinited(TargetPtr, SlotEndKind::ExplicitDrop, Source, Span);
        }

        if (TypeInfo.Kind == hir::SemTypeKind::Nominal || TypeInfo.Kind == hir::SemTypeKind::NominalInstance)
        {
            const hir::TypeId ConcreteType = Ledger.dynamicClassTypeAt(TargetPtr).value_or(Type);
            const auto* Layout = Session.layoutTable().findLayout(ConcreteType);
            const auto* Info = Session.layoutTable().findNominalInfo(ConcreteType);
            if ((Info && Info->IsUnion) || (Layout && Layout->IsUnion))
            {
                if (CheckUnionNontrivial && Info)
                {
                    if (const auto ActiveIdx = Ledger.activeUnionFieldAt(TargetPtr); ActiveIdx && *ActiveIdx < Info->Fields.size())
                    {
                        const auto FieldType = Info->Fields[*ActiveIdx].FieldType;
                        if (!hir::hasTypeFlag(Session.typeTable().get(FieldType).Flags, hir::TypeFlags::HasTrivialDrop))
                        {
                            return makeDiag<core::DiagnosticKind::SemaComptimeInvalidDrop>(Source, Span);
                        }
                    }
                }
                return Ledger.markSlotDeinited(TargetPtr, SlotEndKind::ExplicitDrop, Source, Span);
            }

            if (Info)
            {
                // Run user __deinit__ layers from most-derived to base, dropping direct fields in reverse order per layer.
                for (hir::TypeId Layer = ConcreteType; Layer.valid();)
                {
                    const auto* LayerInfo = Session.layoutTable().findNominalInfo(Layer);
                    if (!LayerInfo)
                    {
                        break;
                    }
                    static_cast<void>(Ledger.rollbackClassVptr(TargetPtr, Layer, Source, Span));
                    if (LayerInfo->LayerDeinit.valid())
                    {
                        std::optional<core::Diagnostic> BodyErr;
                        const auto* Body = resolveAndCheckBody(LayerInfo->LayerDeinit.MethodDef, LayerInfo->LayerDeinit.InstanceKey, Source, Span, BodyErr);
                        if (!Body)
                        {
                            return BodyErr.value_or(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Source, Span, "__deinit__"));
                        }
                        std::vector<PreparedArgument> DeinitArgs;
                        for (const auto& Slot : Body->LocalSlots)
                        {
                            if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                            {
                                ConstPtrVal SelfRef = TargetPtr;
                                SelfRef.IsReadonly = false;
                                DeinitArgs.push_back(PreparedArgument{Slot.Id, SelfRef, false, ComptimeValue::InvalidIndex});
                                break;
                            }
                        }
                        auto Res = invokeFunction(Body, std::move(DeinitArgs), Source, Span, std::nullopt);
                        if (!Res)
                        {
                            if (auto* Diag = std::get_if<core::Diagnostic>(&Res.error()))
                            {
                                return *Diag;
                            }
                            return makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Source, Span, "__deinit__");
                        }
                    }
                    const std::size_t StartField = LayerInfo->DirectFieldStartIndex;
                    for (std::size_t I = LayerInfo->Fields.size(); I-- > StartField;)
                    {
                        if (LayerInfo->Fields[I].IsRef)
                        {
                            continue;
                        }
                        auto FieldPtr = Ledger.projectField(TargetPtr, Layer, static_cast<std::uint32_t>(I), LayerInfo->Fields[I].FieldType, false, false, Source, Span);
                        if (FieldPtr && Ledger.isSlotInitialized(*FieldPtr))
                        {
                            static_cast<void>(Ledger.setNodeReadonly(*FieldPtr, false, Source, Span));
                            if (auto Err = runDropInPlace(FrameIdx, *FieldPtr, LayerInfo->Fields[I].FieldType, CheckUnionNontrivial, Source, Span))
                            {
                                return Err;
                            }
                        }
                    }
                    Layer = LayerInfo->DirectBaseType;
                }
            }
        }
        return Ledger.markSlotDeinited(TargetPtr, SlotEndKind::ExplicitDrop, Source, Span);
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::runCopyValue(std::size_t FrameIdx, const ConstPtrVal& SrcPtr, const ConstPtrVal& DstPtr, hir::TypeId Type, bool IsBaseSubobject, std::uint32_t OuterTargetAllocId, core::SourceId Source, core::SourceRange Span)
    {
        if (auto Err = stepAndCheckBudget(Source, Span))
        {
            return Err;
        }
        const auto& TypeInfo = Session.typeTable().get(Type);
        if (TypeInfo.Kind == hir::SemTypeKind::String)
        {
            auto Val = Ledger.readAt(SrcPtr, Type, Session.constValPool(), Source, Span);
            if (!Val)
            {
                return Val.error();
            }
            if (Val->IsDynamicStringHeap)
            {
                std::string Text;
                if (auto Err = materializeStringBytes(*Val, Text, Source, Span))
                {
                    return Err;
                }
                auto Alloc = Ledger.allocateDynamicString(Text, Source, Span);
                if (!Alloc)
                {
                    return Alloc.error();
                }
                return Ledger.writeAt(DstPtr, ComptimeValue::makeDynamicString(Type, *Alloc), false, Source, Span);
            }
            return Ledger.writeAt(DstPtr, std::move(*Val), false, Source, Span);
        }

        if (TypeInfo.Kind == hir::SemTypeKind::Nominal || TypeInfo.Kind == hir::SemTypeKind::NominalInstance)
        {
            const auto* Info = Session.layoutTable().findNominalInfo(Type);
            if (Info && Info->HasUserCopyCtor && Info->CopyCtor.valid())
            {
                std::optional<core::Diagnostic> BodyErr;
                const auto* Body = resolveAndCheckBody(Info->CopyCtor.MethodDef, Info->CopyCtor.InstanceKey, Source, Span, BodyErr);
                if (!Body)
                {
                    return BodyErr;
                }
                std::vector<PreparedArgument> CopyArgs;
                for (const auto& Slot : Body->LocalSlots)
                {
                    if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                    {
                        ConstPtrVal SelfRef = SrcPtr;
                        SelfRef.IsReadonly = true;
                        CopyArgs.push_back(PreparedArgument{Slot.Id, SelfRef, false, ComptimeValue::InvalidIndex});
                        break;
                    }
                }
                auto Res = invokeFunction(Body, std::move(CopyArgs), Source, Span, DstPtr);
                if (!Res)
                {
                    if (auto* Diag = std::get_if<core::Diagnostic>(&Res.error()))
                    {
                        return *Diag;
                    }
                    return makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Source, Span, "__copy__");
                }
                if (IsBaseSubobject && OuterTargetAllocId != ComptimeValue::InvalidIndex)
                {
                    static_cast<void>(Ledger.setPendingOuterReady(DstPtr, OuterTargetAllocId, Source, Span));
                }
                return std::nullopt;
            }
            const auto* CopyLayout = Session.layoutTable().findLayout(Type);
            if (Info && !Info->IsUnion && !(CopyLayout && CopyLayout->IsUnion))
            {
                // Synthesized memberwise copy: preserves hidden reflection/stage-view/attr-slot bindings.
                auto SrcSnap = Ledger.readAt(SrcPtr, Type, Session.constValPool(), Source, Span);
                if (!SrcSnap)
                {
                    return SrcSnap.error();
                }
                std::vector<ComptimeValue> CopiedFields;
                CopiedFields.reserve(Info->Fields.size());
                for (std::size_t I = 0U; I < Info->Fields.size(); ++I)
                {
                    auto SrcField = Ledger.projectField(SrcPtr, Type, static_cast<std::uint32_t>(I), Info->Fields[I].FieldType, true, false, Source, Span);
                    if (!SrcField)
                    {
                        return SrcField.error();
                    }
                    const auto TempAlloc = Ledger.allocateLocalSlot(Info->Fields[I].FieldType, false, Source, Span);
                    ConstPtrVal TempPtr = Ledger.makeRootPtr(TempAlloc, false);
                    if (auto Err = runCopyValue(FrameIdx, *SrcField, TempPtr, Info->Fields[I].FieldType, false, OuterTargetAllocId, Source, Span))
                    {
                        static_cast<void>(Ledger.releaseLocalSlot(TempAlloc, Source, Span));
                        return Err;
                    }
                    auto FieldVal = Ledger.readAt(TempPtr, Info->Fields[I].FieldType, Session.constValPool(), Source, Span);
                    static_cast<void>(Ledger.releaseLocalSlot(TempAlloc, Source, Span));
                    if (!FieldVal)
                    {
                        return FieldVal.error();
                    }
                    CopiedFields.push_back(std::move(*FieldVal));
                }
                ComptimeValue Result = ComptimeValue::makeAggregate(Type, std::move(CopiedFields));
                Result.HiddenStageViewIndex = SrcSnap->HiddenStageViewIndex;
                Result.HiddenAttrRecordSlotId = SrcSnap->HiddenAttrRecordSlotId;
                Result.HiddenBoundMemberDef = SrcSnap->HiddenBoundMemberDef;
                Result.HiddenBoundOwnerType = SrcSnap->HiddenBoundOwnerType;
                Result.HiddenBoundMemberInstance = SrcSnap->HiddenBoundMemberInstance;
                if (hir::hasTypeFlag(TypeInfo.Flags, hir::TypeFlags::IsClass))
                {
                    Result.DynamicClassType = Type;
                }
                return Ledger.writeAt(DstPtr, std::move(Result), false, Source, Span);
            }
        }

        if (TypeInfo.Kind == hir::SemTypeKind::Array)
        {
            std::vector<ComptimeValue> Copied;
            if (TypeInfo.ArrayCount <= 1024ULL * 1024ULL)
            {
                Copied.reserve(static_cast<std::size_t>(TypeInfo.ArrayCount));
            }
            for (std::uint64_t I = 0U; I < TypeInfo.ArrayCount; ++I)
            {
                auto SrcElem = Ledger.projectIndex(SrcPtr, Type, I, TypeInfo.ArrayCount, false, true, Source, Span);
                if (!SrcElem)
                {
                    return SrcElem.error();
                }
                auto DstElem = Ledger.projectIndex(DstPtr, Type, I, TypeInfo.ArrayCount, false, false, Source, Span);
                if (!DstElem)
                {
                    return DstElem.error();
                }
                if (auto Err = runCopyValue(FrameIdx, *SrcElem, *DstElem, TypeInfo.ElementType, false, OuterTargetAllocId, Source, Span))
                {
                    return Err;
                }
            }
            return std::nullopt;
        }

        auto Val = Ledger.readAt(SrcPtr, Type, Session.constValPool(), Source, Span);
        if (!Val)
        {
            return Val.error();
        }
        return Ledger.writeAt(DstPtr, std::move(*Val), false, Source, Span);
    }

    std::optional<core::Diagnostic> ComptimeEvaluator::executeAssignUpdate(std::size_t FrameIdx, const ConstPtrVal& TargetPtr, const hir::AssignmentUpdate& Update, EvalResult& RhsVal, const std::optional<ConstPtrVal>& RhsPlace, hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span)
    {
        if (auto Err = Ledger.checkMutableAccess(TargetPtr, Source, Span))
        {
            return Err;
        }
        if (Update.Kind == hir::AssignmentUpdateKind::CopyAssign || Update.Kind == hir::AssignmentUpdateKind::MoveAssign)
        {
            if (Update.Method.valid())
            {
                std::optional<core::Diagnostic> BodyErr;
                const auto* Body = resolveAndCheckBody(Update.Method.MethodDef, Update.Method.InstanceKey, Source, Span, BodyErr);
                if (!Body)
                {
                    return BodyErr;
                }
                CallStack[FrameIdx].ProtectedAssignmentTargets.push_back(TargetPtr);
                std::optional<std::uint32_t> TempSrcAlloc;
                ConstPtrVal SrcRef;
                if (RhsPlace)
                {
                    SrcRef = *RhsPlace;
                }
                else if (auto* InitDest = std::get_if<InitializedDestination>(&RhsVal))
                {
                    SrcRef = InitDest->Address;
                }
                else if (auto* Val = std::get_if<ComptimeValue>(&RhsVal))
                {
                    TempSrcAlloc = Ledger.allocateLocalSlot(TargetType, false, Source, Span);
                    SrcRef = Ledger.makeRootPtr(*TempSrcAlloc, false);
                    static_cast<void>(Ledger.writeAt(SrcRef, std::move(*Val), false, Source, Span));
                }
                SrcRef.IsReadonly = Update.Kind == hir::AssignmentUpdateKind::CopyAssign;
                std::vector<PreparedArgument> AssignArgs;
                for (const auto& Slot : Body->LocalSlots)
                {
                    if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                    {
                        ConstPtrVal SelfRef = TargetPtr;
                        SelfRef.IsReadonly = false;
                        AssignArgs.push_back(PreparedArgument{Slot.Id, SelfRef, false, ComptimeValue::InvalidIndex});
                    }
                    else if (Slot.Kind == hir::LocalSlotKind::Param)
                    {
                        AssignArgs.push_back(PreparedArgument{Slot.Id, SrcRef, false, ComptimeValue::InvalidIndex});
                    }
                }
                auto Res = invokeFunction(Body, std::move(AssignArgs), Source, Span, std::nullopt);
                CallStack[FrameIdx].ProtectedAssignmentTargets.pop_back();
                if (TempSrcAlloc)
                {
                    ConstPtrVal TempPtr = Ledger.makeRootPtr(*TempSrcAlloc, false);
                    if (Ledger.isSlotInitialized(TempPtr))
                    {
                        static_cast<void>(runDropInPlace(FrameIdx, TempPtr, TargetType, true, Source, Span));
                    }
                    static_cast<void>(Ledger.releaseLocalSlot(*TempSrcAlloc, Source, Span));
                }
                if (!Res)
                {
                    if (auto* Diag = std::get_if<core::Diagnostic>(&Res.error()))
                    {
                        return *Diag;
                    }
                    return makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Source, Span, "assignment");
                }
                return std::nullopt;
            }
        }

        // Anonymous closure whole-value update: capture new env, drop old captures in reverse, write new.
        const auto& TargetInfo = Session.typeTable().get(TargetType);
        if (TargetInfo.Kind == hir::SemTypeKind::Closure)
        {
            ComptimeValue NewClosure;
            if (RhsPlace)
            {
                auto Snap = Ledger.readAt(*RhsPlace, TargetType, Session.constValPool(), Source, Span);
                if (!Snap)
                {
                    return Snap.error();
                }
                NewClosure = std::move(*Snap);
            }
            else if (auto* Direct = std::get_if<ComptimeValue>(&RhsVal))
            {
                NewClosure = std::move(*Direct);
            }
            else if (auto* InitDest = std::get_if<InitializedDestination>(&RhsVal))
            {
                auto Snap = Ledger.readAt(InitDest->Address, TargetType, Session.constValPool(), Source, Span);
                if (!Snap)
                {
                    return Snap.error();
                }
                NewClosure = std::move(*Snap);
            }
            if (auto Err = runDropInPlace(FrameIdx, TargetPtr, TargetType, true, Source, Span))
            {
                return Err;
            }
            return Ledger.writeAt(TargetPtr, std::move(NewClosure), false, Source, Span);
        }

        // Elementwise or BuiltinCopy / BuiltinMove / TrivialBitwiseStore.
        if (Update.Kind == hir::AssignmentUpdateKind::BuiltinCopy && RhsPlace)
        {
            const auto TempAlloc = Ledger.allocateLocalSlot(TargetType, false, Source, Span);
            ConstPtrVal TempPtr = Ledger.makeRootPtr(TempAlloc, false);
            if (auto Err = runCopyValue(FrameIdx, *RhsPlace, TempPtr, TargetType, false, ComptimeValue::InvalidIndex, Source, Span))
            {
                static_cast<void>(Ledger.releaseLocalSlot(TempAlloc, Source, Span));
                return Err;
            }
            auto NewVal = Ledger.readAt(TempPtr, TargetType, Session.constValPool(), Source, Span);
            static_cast<void>(Ledger.releaseLocalSlot(TempAlloc, Source, Span));
            if (!NewVal)
            {
                return NewVal.error();
            }
            if (Ledger.isSlotInitialized(TargetPtr) && !hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::HasTrivialDrop))
            {
                if (auto Err = runDropInPlace(FrameIdx, TargetPtr, TargetType, true, Source, Span))
                {
                    return Err;
                }
            }
            return Ledger.writeAt(TargetPtr, std::move(*NewVal), false, Source, Span);
        }

        ComptimeValue NewVal;
        if (RhsPlace)
        {
            auto ReadRes = Ledger.readAt(*RhsPlace, TargetType, Session.constValPool(), Source, Span);
            if (!ReadRes)
            {
                return ReadRes.error();
            }
            NewVal = std::move(*ReadRes);
        }
        else if (auto* Direct = std::get_if<ComptimeValue>(&RhsVal))
        {
            NewVal = std::move(*Direct);
        }
        else if (auto* InitDest = std::get_if<InitializedDestination>(&RhsVal))
        {
            auto ReadRes = Ledger.readAt(InitDest->Address, TargetType, Session.constValPool(), Source, Span);
            if (!ReadRes)
            {
                return ReadRes.error();
            }
            NewVal = std::move(*ReadRes);
        }
        if (Ledger.isSlotInitialized(TargetPtr) && !hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::HasTrivialDrop))
        {
            if (auto Err = runDropInPlace(FrameIdx, TargetPtr, TargetType, true, Source, Span))
            {
                return Err;
            }
        }
        return Ledger.writeAt(TargetPtr, std::move(NewVal), false, Source, Span);
    }
} // namespace ink::sema
