#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <string>
#include <type_traits>

namespace ink::sema
{
    SlotState FlowState::joinSlot(SlotState Left, SlotState Right) noexcept
    {
        if (Left == Right)
        {
            return Left;
        }
        if (Left == SlotState::MaybeInitialized || Right == SlotState::MaybeInitialized)
        {
            return SlotState::MaybeInitialized;
        }
        if (Left == SlotState::Initialized || Right == SlotState::Initialized)
        {
            return SlotState::MaybeInitialized;
        }
        return SlotState::DeadAfterMaybeInit;
    }

    FlowState FlowState::join(const FlowState& Left, const FlowState& Right)
    {
        if (Left.IsDiverged && Right.IsDiverged)
        {
            return Left;
        }
        if (Left.IsDiverged)
        {
            return Right;
        }
        if (Right.IsDiverged)
        {
            return Left;
        }

        FlowState Out;
        Out.IsDiverged = false;
        Out.LocalSlotStates.resize(Left.LocalSlotStates.size());
        for (std::size_t I = 0; I < Left.LocalSlotStates.size(); ++I)
        {
            Out.LocalSlotStates[I] = joinSlot(Left.LocalSlotStates[I], Right.LocalSlotStates[I]);
        }
        return Out;
    }

    void FlowAnalyzer::JumpTargets::record(std::uint32_t TargetId, const FlowState& State)
    {
        if (State.IsDiverged)
        {
            return;
        }
        const auto [It, Inserted] = States.try_emplace(TargetId, State);
        if (!Inserted)
        {
            It->second = FlowState::join(It->second, State);
        }
    }

    void FlowAnalyzer::JumpTargets::consume(std::uint32_t TargetId, FlowState& State)
    {
        if (const auto It = States.find(TargetId); It != States.end())
        {
            State = FlowState::join(State, It->second);
            States.erase(It);
        }
    }

    void FlowAnalyzer::JumpAccumulator::merge(const JumpAccumulator& Other)
    {
        for (const auto& [Id, State] : Other.Breaks.States)
        {
            Breaks.record(Id, State);
        }
        for (const auto& [Id, State] : Other.Continues.States)
        {
            Continues.record(Id, State);
        }
    }

    FlowAnalyzer::FlowAnalyzer(SemaSession& Session)
        : Session(Session)
    {
    }

    bool FlowAnalyzer::analyzeFunction(hir::MutableHirFuncBody& MutableBody)
    {
        Body = &MutableBody;
        HadError = false;
        ActiveLoopDepth = 0U;
        DeferBoundaries.clear();
        BoundSlots.clear();
        ActiveCallBorrows.clear();
        LoopSummaries.clear();
        SlotsByScope.assign(MutableBody.scopeCount(), {});
        ReachedAssigns.clear();

        const std::uint32_t SlotCount = MutableBody.slotCount();
        Slots.assign(SlotCount, SlotMetaState{});

        LintSnapshotGuard LintGuard(Session.lintScopes(), MutableBody.header().InheritedAllowLintMask);

        FlowState Entry;
        Entry.LocalSlotStates.assign(SlotCount, SlotState::Uninitialized);
        for (std::uint32_t I = 0; I < SlotCount; ++I)
        {
            const hir::LocalSlotId SlotId{I};
            const hir::HirLocalSlot& Slot = MutableBody.slot(SlotId);
            if (Slot.DeclarationScope.valid() && Slot.DeclarationScope.Index < SlotsByScope.size())
            {
                SlotsByScope[Slot.DeclarationScope.Index].push_back(SlotId);
            }
            if (Slot.Kind == hir::LocalSlotKind::Param || Slot.Kind == hir::LocalSlotKind::ReceiverSelf || Slot.Kind == hir::LocalSlotKind::ClosureEnv)
            {
                Entry.LocalSlotStates[I] = SlotState::Initialized;
                Slots[I].ReadOrBorrowed = true;
            }
            else if (Slot.Kind == hir::LocalSlotKind::SretTarget)
            {
                Slots[I].ReadOrBorrowed = true;
            }
        }

        JumpAccumulator Jumps;
        FlowState ExitState = Entry;
        if (const hir::HirBlockStmt* Root = MutableBody.rootBlock())
        {
            analyzeBlock(Root, ExitState, Jumps, true);
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
        }

        // Patch all unreachable assignments explicitly to AssignmentMode::Unreachable.
        for (const hir::HirAssignStmt* Assign : MutableBody.assignStmts())
        {
            if (Assign != nullptr && !ReachedAssigns.contains(Assign))
            {
                MutableBody.patchAssignStmt(Assign, hir::AssignmentMode::Unreachable, hir::AssignmentPlan{}, Assign->StmtTemporaries);
            }
        }

        // Prepend drop-flag reset statements for loop-declared slots that received a drop flag.
        for (std::uint32_t I = 0; I < SlotCount; ++I)
        {
            const SlotMetaState& SlotStateMeta = Slots[I];
            if (SlotStateMeta.AllocatedDropFlag.valid() && SlotStateMeta.LoopDepth != 0U && !std::holds_alternative<std::monostate>(SlotStateMeta.Host))
            {
                const hir::HirLocalSlot& Slot = MutableBody.slot(hir::LocalSlotId{I});
                const hir::HirStmt* ResetStmt = MutableBody.buildSetDropFlag(SlotStateMeta.AllocatedDropFlag, false, Slot.Source, Slot.Span, Slot.Origin);
                if (const auto* BlockHost = std::get_if<const hir::HirBlockStmt*>(&SlotStateMeta.Host); BlockHost != nullptr && *BlockHost != nullptr)
                {
                    MutableBody.prependStmtToBlock(*BlockHost, ResetStmt);
                }
                else if (const auto* ForHost = std::get_if<const hir::HirForClassicStmt*>(&SlotStateMeta.Host); ForHost != nullptr && *ForHost != nullptr)
                {
                    MutableBody.prependStmtToForInit(*ForHost, ResetStmt);
                }
                else if (const auto* SwHost = std::get_if<const hir::HirSwitchStmt*>(&SlotStateMeta.Host); SwHost != nullptr && *SwHost != nullptr)
                {
                    MutableBody.prependStmtToSwitchInit(*SwHost, ResetStmt);
                }
            }
        }

        // Check function fallthrough & #[noreturn].
        const std::string FuncName = [&]() -> std::string
        {
            if (const SemDeclHeader* H = Session.findLoadedDeclHeader(MutableBody.header().OwnerDef); H != nullptr && H->Name != core::NAME_None)
            {
                return std::string(core::NamePool::instance().text(H->Name));
            }
            return "<function>";
        }();

        if (!ExitState.IsDiverged)
        {
            if (MutableBody.header().IsNoReturn)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoreturnFunctionFallsThrough>(MutableBody.header().Source, MutableBody.header().Span, FuncName);
                HadError = true;
            }
            else if (MutableBody.header().Signature.ReturnType != Session.typeTable().builtinVoid() && MutableBody.header().Signature.ReturnType != Session.typeTable().builtinError())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNonVoidFunctionMissingReturn>(MutableBody.header().Source, MutableBody.header().Span, FuncName);
                HadError = true;
            }
        }

        // Emit INK-S9001 unused variable warnings for reachable named local variables never read or borrowed.
        for (std::uint32_t I = 0; I < SlotCount; ++I)
        {
            const hir::HirLocalSlot& Slot = MutableBody.slot(hir::LocalSlotId{I});
            const SlotMetaState& Meta = Slots[I];
            if (Slot.Kind == hir::LocalSlotKind::LocalVar && Slot.Name != core::NAME_None && !Meta.ReadOrBorrowed && Meta.ScopeEntered && !Meta.UnreachableInit)
            {
                const AllowScopeGuard SlotAllowGuard(Session.lintScopes(), Slot.AllowLintMask);
                const std::string NameStr(core::NamePool::instance().text(Slot.Name));
                Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnUnusedVariable>(Slot.Source, Slot.Span, NameStr);
            }
        }

        Body = nullptr;
        return !HadError;
    }

    hir::DropFlagId FlowAnalyzer::ensureDropFlag(hir::LocalSlotId Slot)
    {
        if (!Slots[Slot.Index].AllocatedDropFlag.valid())
        {
            Slots[Slot.Index].AllocatedDropFlag = Body->allocateDropFlagForSlot(Slot);
        }
        return Slots[Slot.Index].AllocatedDropFlag;
    }

    bool FlowAnalyzer::isDeclaredWithin(hir::LocalSlotId Slot, hir::CleanupScopeId Boundary) const
    {
        for (auto Scope = Body->slot(Slot).DeclarationScope; Scope.valid(); Scope = Body->scope(Scope).Parent)
        {
            if (Scope == Boundary)
            {
                return true;
            }
        }
        return false;
    }

    bool FlowAnalyzer::recordDeferOuterCapture(hir::LocalSlotId Slot)
    {
        bool ReportedError = false;
        for (DeferBoundary& Boundary : DeferBoundaries)
        {
            if (isDeclaredWithin(Slot, Boundary.Scope))
            {
                continue;
            }
            if (Boundary.RegistrationSnapshot != nullptr && Slot.Index < Boundary.RegistrationSnapshot->LocalSlotStates.size() && Boundary.RegistrationSnapshot->LocalSlotStates[Slot.Index] != SlotState::Initialized)
            {
                if (Boundary.ReportedUninitCaptures.insert(Slot.Index).second && Boundary.Registration != nullptr)
                {
                    const auto& SlotMeta = Body->slot(Slot);
                    const std::string Name = SlotMeta.Name != core::NAME_None ? std::string(core::NamePool::instance().text(SlotMeta.Name)) : std::string("<slot>");
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDeferBindsUninitializedVar>(Boundary.Registration->source(), Boundary.Registration->span(), Name);
                    HadError = true;
                }
                ReportedError = true;
            }
            else if (Boundary.Registration != nullptr)
            {
                Boundary.CapturedOuterSlots.push_back(Slot);
            }
        }
        return ReportedError;
    }

    void FlowAnalyzer::analyzeSlotUse(const hir::HirExpr& Expr, hir::LocalSlotId Slot, FlowState& State, bool EmitDiags)
    {
        if (!Slot.valid() || Slot.Index >= State.LocalSlotStates.size())
        {
            return;
        }
        const bool IsMove = Expr.kind() == hir::HirExprKind::MoveSlot;
        auto& Current = State.LocalSlotStates[Slot.Index];
        if (EmitDiags)
        {
            Slots[Slot.Index].ReadOrBorrowed = true;
            const bool ReportedDeferCaptureError = !DeferBoundaries.empty() && recordDeferOuterCapture(Slot);
            if (ReportedDeferCaptureError)
            {
                // Already diagnosed as defer capturing an uninitialized outer binding.
            }
            else if (Current != SlotState::Initialized)
            {
                diagnoseSlotReadState(Slot, Current, Expr.source(), Expr.span());
            }
            else if (IsMove && std::ranges::contains(ActiveCallBorrows, Slot))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCallArgBorrowMoveConflict>(Expr.source(), Expr.span(), core::NamePool::instance().text(Body->slot(Slot).Name));
                HadError = true;
            }
            else if (IsMove && !DeferBoundaries.empty() && !isDeclaredWithin(Slot, DeferBoundaries.back().Scope))
            {
                const std::string Name(core::NamePool::instance().text(Body->slot(Slot).Name));
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDeferMovesOuterVar>(Expr.source(), Expr.span(), Name);
                HadError = true;
            }
            else if (IsMove && Slots[Slot.Index].ActiveDefer != nullptr)
            {
                const auto* Binding = Slots[Slot.Index].ActiveDefer;
                const core::DiagnosticRelatedInformation Note{core::DiagnosticRelatedKind::DeferBoundHere, Binding->source(), Binding->span(), {}};
                const std::string Name(core::NamePool::instance().text(Body->slot(Slot).Name));
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaMoveDeferBoundVar>(Expr.source(), Expr.span(), {&Note, 1U}, Name);
                HadError = true;
            }
        }
        if (IsMove)
        {
            Current = SlotState::MovedFrom;
        }
    }

    void FlowAnalyzer::diagnoseSlotReadState(hir::LocalSlotId Slot, SlotState State, core::SourceId Source, core::SourceRange Span)
    {
        const hir::HirLocalSlot& SlotMeta = Body->slot(Slot);
        const std::string NameStr = SlotMeta.Name != core::NAME_None ? std::string(core::NamePool::instance().text(SlotMeta.Name)) : std::string("<slot>");
        if (State == SlotState::Uninitialized)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUseOfUninitializedVar>(Source, Span, NameStr);
        }
        else if (State == SlotState::MovedFrom || State == SlotState::DeadAfterMaybeInit)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUseAfterMove>(Source, Span, NameStr);
        }
        else
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUseOfMaybeInitializedVar>(Source, Span, NameStr);
        }
        HadError = true;
    }

    void FlowAnalyzer::analyzeBlock(const hir::HirBlockStmt* Block, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        if (Block == nullptr)
        {
            return;
        }
        enterScope(Block->Scope, State, Block);
        const auto BindingBase = BoundSlots.size();
        bool ReportedUnreachableInBlock = false;
        const hir::HirStmt* DivergedAtStmt = nullptr;
        for (const hir::HirStmt* Stmt : Body->blockStatements(Block))
        {
            if (Stmt == nullptr)
            {
                continue;
            }
            if (State.IsDiverged)
            {
                if (EmitDiags)
                {
                    if (Stmt->kind() == hir::HirStmtKind::SlotInit)
                    {
                        const auto* Init = static_cast<const hir::HirSlotInitStmt*>(Stmt);
                        if (Init->Slot.valid() && Init->Slot.Index < Slots.size())
                        {
                            Slots[Init->Slot.Index].UnreachableInit = true;
                        }
                    }
                    if (!ReportedUnreachableInBlock)
                    {
                        Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnUnreachableCode>(Stmt->source(), Stmt->span());
                        ReportedUnreachableInBlock = true;
                    }
                }
                continue;
            }
            analyzeStmt(Stmt, State, Jumps, EmitDiags);
            if (State.IsDiverged && DivergedAtStmt == nullptr)
            {
                DivergedAtStmt = Stmt;
            }
        }
        if (EmitDiags && DivergedAtStmt != nullptr && DivergedAtStmt->span().isValid() && Block->Scope.valid() && Block->Scope.Index < SlotsByScope.size())
        {
            const std::size_t DivergedEnd = DivergedAtStmt->span().getEnd().getByteOffset();
            for (const hir::LocalSlotId Slot : SlotsByScope[Block->Scope.Index])
            {
                const hir::HirLocalSlot& SlotMeta = Body->slot(Slot);
                if (SlotMeta.Kind == hir::LocalSlotKind::LocalVar && SlotMeta.Source == DivergedAtStmt->source() && SlotMeta.Span.isValid() && SlotMeta.Span.getBegin().getByteOffset() >= DivergedEnd)
                {
                    Slots[Slot.Index].UnreachableInit = true;
                }
            }
        }

        // Each defer only adds bindings not already protected by an enclosing scope.
        while (BoundSlots.size() > BindingBase)
        {
            Slots[BoundSlots.back().Index].ActiveDefer = nullptr;
            BoundSlots.pop_back();
        }
        if (Block->BreakTargetId != 0U)
        {
            Jumps.Breaks.consume(Block->BreakTargetId, State);
        }
    }

    void FlowAnalyzer::enterScope(hir::CleanupScopeId Scope, FlowState& State, DeclaringHost Host)
    {
        if (Scope.valid() && Scope.Index < SlotsByScope.size())
        {
            for (const hir::LocalSlotId Slot : SlotsByScope[Scope.Index])
            {
                State.LocalSlotStates[Slot.Index] = SlotState::Uninitialized;
                SlotMetaState& Meta = Slots[Slot.Index];
                Meta.ScopeEntered = true;
                Meta.LoopDepth = ActiveLoopDepth;
                Meta.Host = Host;
            }
        }
    }

    void FlowAnalyzer::analyzeLoop(const hir::HirStmt* Loop, std::uint32_t Target, const hir::HirExpr* Cond, bool AlwaysTrue, const hir::HirBlockStmt* LoopBody, const hir::HirBlockStmt* Step, bool PostTest, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        LoopSummary& Summary = LoopSummaries[Loop];
        const auto Apply = [&]()
        {
            State = Summary.Exit;
            Jumps.merge(Summary.Jumps);
        };
        const bool Cached = Summary.Valid && Summary.Entry == State;
        if (Cached && !EmitDiags)
        {
            Apply();
            return;
        }

        ++ActiveLoopDepth;
        const bool AddedDeferTarget = !DeferBoundaries.empty() && DeferBoundaries.back().LocalTargets.insert(Target).second;
        if (!Cached)
        {
            Summary.Entry = State;
            Summary.Head = State;
        }
        // Each strict join raises at least one slot by one level. There are at most two rises per slot.
        std::size_t Budget = State.LocalSlotStates.size() * 2U + 1U;
        bool Formal = Cached;
        while (!Session.options().Cancel.isCancelled())
        {
            JumpAccumulator Local;
            FlowState BodyState = Summary.Head;
            if (!PostTest)
            {
                analyzeExpr(Cond, BodyState, Formal);
            }
            FlowState Exit = BodyState;
            if (!BodyState.IsDiverged)
            {
                analyzeBlock(LoopBody, BodyState, Local, Formal);
            }
            Local.Continues.consume(Target, BodyState);
            if (PostTest)
            {
                analyzeExpr(Cond, BodyState, Formal);
                Exit = BodyState;
            }
            else if (Step != nullptr && !BodyState.IsDiverged)
            {
                analyzeBlock(Step, BodyState, Local, Formal);
            }
            if (!Formal)
            {
                FlowState Next = FlowState::join(Summary.Head, BodyState);
                if (Next != Summary.Head)
                {
                    INK_PANIC_IF(--Budget == 0U, "loop flow lattice failed to converge");
                    Summary.Head = std::move(Next);
                    continue;
                }
                if (EmitDiags)
                {
                    Formal = true;
                    continue;
                }
            }
            if (AlwaysTrue)
            {
                Exit.IsDiverged = true;
            }
            Local.Breaks.consume(Target, Exit);
            Summary.Exit = std::move(Exit);
            Summary.Jumps = std::move(Local);
            Summary.Valid = true;
            Apply();
            break;
        }
        if (AddedDeferTarget)
        {
            DeferBoundaries.back().LocalTargets.erase(Target);
        }
        --ActiveLoopDepth;
    }

    void FlowAnalyzer::analyzeStmt(const hir::HirStmt* Stmt, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        if (Stmt == nullptr || State.IsDiverged)
        {
            return;
        }

        switch (Stmt->kind())
        {
        case hir::HirStmtKind::Block:
            analyzeBlock(static_cast<const hir::HirBlockStmt*>(Stmt), State, Jumps, EmitDiags);
            break;

        case hir::HirStmtKind::SlotInit:
            {
                const auto* Init = static_cast<const hir::HirSlotInitStmt*>(Stmt);
                if (Init->InitValue != nullptr)
                {
                    analyzeExpr(Init->InitValue, State, EmitDiags);
                    if (!State.IsDiverged && Init->Slot.valid())
                    {
                        State.LocalSlotStates[Init->Slot.Index] = SlotState::Initialized;
                    }
                }
                break;
            }

        case hir::HirStmtKind::Assign:
            analyzeAssignment(static_cast<const hir::HirAssignStmt&>(*Stmt), State, EmitDiags);
            break;

        case hir::HirStmtKind::Expr:
            analyzeExpr(static_cast<const hir::HirExprStmt*>(Stmt)->Expr, State, EmitDiags);
            break;

        case hir::HirStmtKind::If:
            {
                const auto* If = static_cast<const hir::HirIfStmt*>(Stmt);
                analyzeExpr(If->Cond, State, EmitDiags);
                if (State.IsDiverged)
                {
                    break;
                }
                FlowState ThenState = State;
                FlowState ElseState = State;
                analyzeBlock(If->ThenBlock, ThenState, Jumps, EmitDiags);
                if (If->ElseBlock != nullptr)
                {
                    analyzeBlock(If->ElseBlock, ElseState, Jumps, EmitDiags);
                }
                State = FlowState::join(ThenState, ElseState);
                break;
            }

        case hir::HirStmtKind::While:
            {
                const auto* While = static_cast<const hir::HirWhileStmt*>(Stmt);
                analyzeLoop(Stmt, While->LoopTargetId, While->Cond, While->CondIsLiteralTrue, While->BodyBlock, nullptr, false, State, Jumps, EmitDiags);
                break;
            }
        case hir::HirStmtKind::DoWhile:
            {
                const auto* DoW = static_cast<const hir::HirDoWhileStmt*>(Stmt);
                analyzeLoop(Stmt, DoW->LoopTargetId, DoW->Cond, DoW->CondIsLiteralTrue, DoW->BodyBlock, nullptr, true, State, Jumps, EmitDiags);
                break;
            }
        case hir::HirStmtKind::ForClassic:
            {
                const auto* For = hir::cast<hir::HirForClassicStmt>(Stmt);
                if (analyzeInitializers(For->InitScope, For->InitStmts, For, State, Jumps, EmitDiags))
                {
                    analyzeLoop(Stmt, For->LoopTargetId, For->Cond, For->Cond == nullptr || For->CondIsLiteralTrue, For->BodyBlock, For->StepBlock, false, State, Jumps, EmitDiags);
                }
                break;
            }
        case hir::HirStmtKind::Switch:
            analyzeSwitch(static_cast<const hir::HirSwitchStmt&>(*Stmt), State, Jumps, EmitDiags);
            break;

        case hir::HirStmtKind::Return:
            analyzeReturn(static_cast<const hir::HirReturnStmt&>(*Stmt), State, EmitDiags);
            break;

        case hir::HirStmtKind::Break:
        case hir::HirStmtKind::Continue:
            analyzeJump(static_cast<const hir::HirJumpStmt&>(*Stmt), State, Jumps, EmitDiags);
            break;

        case hir::HirStmtKind::DeferReg:
            if (EmitDiags)
            {
                analyzeDeferRegistration(static_cast<const hir::HirDeferRegStmt&>(*Stmt), State);
            }
            break;

        case hir::HirStmtKind::Unreachable:
            State.IsDiverged = true;
            break;

        default:
            break;
        }
    }

    void FlowAnalyzer::analyzeAssignment(const hir::HirAssignStmt& Assign, FlowState& State, bool EmitDiags)
    {
        // Resolve an indirect destination once, before the value. A compound
        // assignment to a slot instead reads that slot after the value.
        const bool IsSlot = Assign.Target != nullptr && Assign.Target->kind() == hir::HirExprKind::SlotRef;
        if (!IsSlot)
        {
            analyzeExpr(Assign.Target, State, EmitDiags);
        }
        analyzeExpr(Assign.Value, State, EmitDiags);
        if (IsSlot && Assign.isCompoundAssign())
        {
            analyzeExpr(Assign.Target, State, EmitDiags);
        }
        if (State.IsDiverged)
        {
            return;
        }

        if (EmitDiags)
        {
            ReachedAssigns.insert(&Assign);
        }
        if (IsSlot && !Assign.isCompoundAssign())
        {
            const auto Slot = static_cast<const hir::HirSlotRefExpr*>(Assign.Target)->Slot;
            if (EmitDiags && !DeferBoundaries.empty())
            {
                static_cast<void>(recordDeferOuterCapture(Slot));
            }
            auto& Current = State.LocalSlotStates[Slot.Index];
            if (EmitDiags)
            {
                patchSlotAssignment(Assign, Slot, Current);
            }
            Current = SlotState::Initialized;
        }
        else if (EmitDiags)
        {
            hir::AssignmentPlan Plan;
            Plan.Update.Kind = hir::AssignmentUpdateKind::TrivialBitwiseStore;
            Body->patchAssignStmt(&Assign, hir::AssignmentMode::Update, Plan, Assign.StmtTemporaries);
        }
    }

    void FlowAnalyzer::patchSlotAssignment(const hir::HirAssignStmt& Assign, hir::LocalSlotId Slot, SlotState Before)
    {
        const auto& Meta = Body->slot(Slot);
        if (!Meta.IsMutable && (Before != SlotState::Uninitialized || Slots[Slot.Index].LoopDepth < ActiveLoopDepth))
        {
            const std::string Name(core::NamePool::instance().text(Meta.Name));
            std::string Reason;
            if (Slots[Slot.Index].LoopDepth < ActiveLoopDepth)
            {
                Reason = "loop may write the same binding repeatedly";
            }
            else if (Before == SlotState::Initialized)
            {
                Reason = "already initialized";
            }
            else if (Before == SlotState::MovedFrom)
            {
                Reason = "cannot reinitialize a moved const binding";
            }
            else
            {
                Reason = "already initialized on some control-flow paths";
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaConstDelayedInitInLoop>(Assign.source(), Assign.span(), Name, Reason);
            HadError = true;
            return;
        }

        hir::AssignmentPlan Plan;
        hir::AssignmentMode Mode = hir::AssignmentMode::Undetermined;
        switch (Before)
        {
        case SlotState::Uninitialized:
        case SlotState::MovedFrom:
        case SlotState::DeadAfterMaybeInit:
            Mode = hir::AssignmentMode::FirstOrRebuildInit;
            Plan.Init = hir::AssignmentInitKind::Direct;
            break;
        case SlotState::Initialized:
            Mode = hir::AssignmentMode::Update;
            Plan.Update.Kind = hir::AssignmentUpdateKind::TrivialBitwiseStore;
            break;
        case SlotState::MaybeInitialized:
            Mode = hir::AssignmentMode::ConditionalInitOrUpdate;
            Plan.Init = hir::AssignmentInitKind::Direct;
            Plan.Update.Kind = hir::AssignmentUpdateKind::TrivialBitwiseStore;
            Plan.TargetDropFlag = ensureDropFlag(Slot);
            break;
        }
        Body->patchAssignStmt(&Assign, Mode, Plan, Assign.StmtTemporaries);
    }

    bool FlowAnalyzer::analyzeInitializers(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements, DeclaringHost Host, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        enterScope(Scope, State, Host);
        for (const auto* Init : Statements)
        {
            analyzeStmt(Init, State, Jumps, EmitDiags);
            if (State.IsDiverged)
            {
                return false;
            }
        }
        return true;
    }

    void FlowAnalyzer::analyzeSwitch(const hir::HirSwitchStmt& Switch, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        if (!analyzeInitializers(Switch.InitScope, Switch.InitStmts, &Switch, State, Jumps, EmitDiags))
        {
            return;
        }
        analyzeExpr(Switch.Scrutinee, State, EmitDiags);
        if (State.IsDiverged)
        {
            return;
        }

        const bool AddedDeferTarget = !DeferBoundaries.empty() && DeferBoundaries.back().LocalTargets.insert(Switch.SwitchTargetId).second;

        FlowState Exit = State;
        Exit.IsDiverged = true;
        JumpAccumulator Local;
        const auto AnalyzeArm = [&](const hir::HirBlockStmt* Block)
        {
            FlowState ArmState = State;
            analyzeBlock(Block, ArmState, Local, EmitDiags);
            Exit = FlowState::join(Exit, ArmState);
        };
        for (const auto& Arm : Switch.Arms)
        {
            AnalyzeArm(Arm.Body);
        }
        // SwitchChecker already checked and warned about an unreachable default.
        // Only reachable arms may contribute reads, assignments or returns.
        if (!Switch.CasesCoverFullDomain)
        {
            // A missing default leaves the unmatched path unchanged.
            AnalyzeArm(Switch.DefaultBlock);
        }

        if (AddedDeferTarget)
        {
            DeferBoundaries.back().LocalTargets.erase(Switch.SwitchTargetId);
        }

        Local.Breaks.consume(Switch.SwitchTargetId, Exit);
        Jumps.merge(Local);
        State = std::move(Exit);
    }

    void FlowAnalyzer::analyzeReturn(const hir::HirReturnStmt& Return, FlowState& State, bool EmitDiags)
    {
        // Enforce defer boundary invariants at the HIR level as well (guards manually constructed HIR in addition to AST lowering).
        if (!DeferBoundaries.empty())
        {
            if (EmitDiags)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaControlFlowCrossesBoundary>(Return.source(), Return.span(), "return");
                HadError = true;
            }
            State.IsDiverged = true;
            return;
        }
        if (Body->header().IsNoReturn && EmitDiags)
        {
            std::string FuncName = "<function>";
            if (const SemDeclHeader* H = Session.findLoadedDeclHeader(Body->header().OwnerDef); H != nullptr && H->Name != core::NAME_None)
            {
                FuncName = std::string(core::NamePool::instance().text(H->Name));
            }
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoreturnFunctionReturns>(Return.source(), Return.span(), FuncName);
            HadError = true;
        }
        analyzeExpr(Return.Value, State, EmitDiags);
        State.IsDiverged = true;
    }

    void FlowAnalyzer::analyzeJump(const hir::HirJumpStmt& Jump, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags)
    {
        const bool IsBreak = Jump.kind() == hir::HirStmtKind::Break;
        if (!DeferBoundaries.empty() && !DeferBoundaries.back().LocalTargets.contains(Jump.TargetLoopOrSwitchId))
        {
            if (EmitDiags)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaControlFlowCrossesBoundary>(Jump.source(), Jump.span(), IsBreak ? "break" : "continue");
                HadError = true;
            }
        }
        else
        {
            auto& Targets = IsBreak ? Jumps.Breaks : Jumps.Continues;
            Targets.record(Jump.TargetLoopOrSwitchId, State);
        }
        State.IsDiverged = true;
    }

    void FlowAnalyzer::analyzeDeferRegistration(const hir::HirDeferRegStmt& Registration, const FlowState& Snapshot)
    {
        const auto Actions = Body->scopeActions(Registration.Scope);
        if (Registration.ActionIndex >= Actions.size())
        {
            return;
        }
        const auto& Action = Actions[Registration.ActionIndex];
        if (Action.Kind != hir::CleanupActionKind::DeferStmtBlock || Action.DeferBody == nullptr)
        {
            return;
        }

        // Single-pass analysis of the deferred block: outer captures are checked against Snapshot inside analyzeSlotUse/analyzeAssignment.
        FlowState DeferState = Snapshot;
        JumpAccumulator DeferJumps;
        DeferBoundaries.push_back(DeferBoundary{Action.DeferBody->Scope, &Registration, &Snapshot, {}, {}, {}});
        analyzeBlock(Action.DeferBody, DeferState, DeferJumps, true);
        std::vector<hir::LocalSlotId> CapturedOuterSlots = std::move(DeferBoundaries.back().CapturedOuterSlots);
        DeferBoundaries.pop_back();

        for (const hir::LocalSlotId Slot : CapturedOuterSlots)
        {
            if (Slots[Slot.Index].ActiveDefer == nullptr)
            {
                Slots[Slot.Index].ActiveDefer = &Registration;
                BoundSlots.push_back(Slot);
            }
        }
    }

    void FlowAnalyzer::retainCallBorrow(const hir::HirExpr* Place)
    {
        // Only direct places participate. Dereferences and materialized conversions
        // do not extend a borrow of the source binding.
        if (const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(Place))
        {
            ActiveCallBorrows.push_back(Ref->Slot);
        }
        else if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Place))
        {
            retainCallBorrow(Choice->ThenExpr);
            retainCallBorrow(Choice->ElseExpr);
        }
    }

    void FlowAnalyzer::analyzeExpr(const hir::HirExpr* Expr, FlowState& State, bool EmitDiags)
    {
        if (Expr == nullptr || State.IsDiverged)
        {
            return;
        }

        const auto AnalyzeChild = [&](const hir::HirExpr& Child)
        {
            analyzeExpr(&Child, State, EmitDiags);
        };
        const auto IgnoreStmt = [](const hir::HirStmt&)
        {
        };

        switch (Expr->kind())
        {
        case hir::HirExprKind::SlotRef:
            analyzeSlotUse(*Expr, hir::cast<hir::HirSlotRefExpr>(Expr)->Slot, State, EmitDiags);
            break;

        case hir::HirExprKind::MoveSlot:
            analyzeSlotUse(*Expr, hir::cast<hir::HirMoveSlotExpr>(Expr)->Slot, State, EmitDiags);
            break;

        case hir::HirExprKind::ShortCircuitLogical:
            {
                const auto* L = static_cast<const hir::HirShortCircuitLogicalExpr*>(Expr);
                analyzeExpr(L->Lhs, State, EmitDiags);
                if (!State.IsDiverged)
                {
                    FlowState RhsState = State;
                    analyzeExpr(L->Rhs, RhsState, EmitDiags);
                    State = FlowState::join(State, RhsState);
                }
                break;
            }

        case hir::HirExprKind::Call:
            {
                const auto* C = hir::cast<hir::HirCallExpr>(Expr);
                const auto Previous = ActiveCallBorrows.size();
                const auto AnalyzeArgument = [&](const hir::HirExpr& Child)
                {
                    AnalyzeChild(Child);
                    if (!EmitDiags || State.IsDiverged)
                    {
                        return;
                    }
                    if (const auto* Ref = hir::dynCast<hir::HirBindRefExpr>(&Child))
                    {
                        retainCallBorrow(Ref->TargetPlace);
                    }
                    else if (const auto* Target = C->indirectTarget(); Target && Target->Callee == &Child && !Target->isSingleSlot() && !Target->isExplicitCalleeMove() && Child.category() != hir::PlaceCategory::Rvalue)
                    {
                        retainCallBorrow(&Child);
                    }
                };
                hir::forEachChild(*C, AnalyzeArgument, IgnoreStmt);
                ActiveCallBorrows.resize(Previous);
                if (C->IsNoReturn)
                {
                    State.IsDiverged = true;
                }
                break;
            }

        case hir::HirExprKind::Conditional:
            {
                const auto* Cond = static_cast<const hir::HirConditionalExpr*>(Expr);
                analyzeExpr(Cond->Cond, State, EmitDiags);
                if (!State.IsDiverged)
                {
                    FlowState ThenState = State;
                    FlowState ElseState = State;
                    analyzeExpr(Cond->ThenExpr, ThenState, EmitDiags);
                    analyzeExpr(Cond->ElseExpr, ElseState, EmitDiags);
                    State = FlowState::join(ThenState, ElseState);
                }
                break;
            }

        case hir::HirExprKind::StmtExpr:
            {
                const auto* SE = static_cast<const hir::HirStmtExpr*>(Expr);
                JumpAccumulator LocalJumps;
                analyzeBlock(SE->Block, State, LocalJumps, EmitDiags);
                if (!State.IsDiverged)
                {
                    analyzeExpr(SE->ResultExpr, State, EmitDiags);
                }
                break;
            }

        case hir::HirExprKind::Trap:
            State.IsDiverged = true;
            break;

        default:
            hir::forEachChild(*Expr, AnalyzeChild, IgnoreStmt);
            break;
        }
    }
} // namespace ink::sema
