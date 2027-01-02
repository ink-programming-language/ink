#include "ink/sema/check/type_checker.h"
#include "ink/sema/comptime/comptime_evaluator.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/check/switch_checker.h"
#include "iteration_methods.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "scalar_constant_folder.h"

#include <algorithm>
#include <array>
#include <ranges>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace ink::sema
{
    namespace
    {
        void warnDiscardedLock(SemaSession& Session, const hir::HirExpr* Value, bool Condition = false)
        {
            INK_RETURN_IF(!Value);
            if (Condition)
            {
                if (const auto* Unary = hir::dynCast<hir::HirUnaryArithExpr>(Value); Unary && Unary->Op == hir::HirUnaryOpKind::LogicalNot)
                {
                    Value = Unary->Operand;
                }
                const auto* Test = hir::dynCast<hir::HirCallExpr>(Value);
                const auto* Target = Test ? Test->directTarget() : nullptr;
                INK_RETURN_IF(!Target || !Target->Receiver);
                const auto* Header = Session.findLoadedDeclHeader(Target->Callee);
                INK_RETURN_IF(!Header || Session.wellKnownItems().identify(Header->OwnerDef) != WellKnownItemKind::OptionalType || core::NamePool::instance().text(Header->Name) != "hasValue");
                const auto* Ref = hir::dynCast<hir::HirBindRefExpr>(Target->Receiver);
                const auto* Temp = hir::dynCast<hir::HirStmtExpr>(Ref ? Ref->TargetPlace : Target->Receiver);
                INK_RETURN_IF(!Temp || !Temp->Block || Temp->Block->Statements.size() != 1U);
                const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Temp->Block->Statements.front());
                INK_RETURN_IF(!Init || !Init->InitValue);
                Value = Init->InitValue;
            }
            const auto* Call = hir::dynCast<hir::HirCallExpr>(Value);
            INK_RETURN_IF(!Call || !Call->directTarget());
            const auto Kind = Session.wellKnownItems().identify(Call->directTarget()->Callee);
            const bool IsTryLock = Kind == WellKnownItemKind::RawMutexTryLock || Kind == WellKnownItemKind::MutexTryLock || Kind == WellKnownItemKind::RwLockTryRead || Kind == WellKnownItemKind::RwLockTryWrite || Kind == WellKnownItemKind::AsyncMutexTryLock;
            const bool IsLock = Kind == WellKnownItemKind::RawMutexLock || Kind == WellKnownItemKind::MutexLock || Kind == WellKnownItemKind::RwLockRead || Kind == WellKnownItemKind::RwLockWrite;
            if (IsTryLock || (!Condition && IsLock))
            {
                Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnDiscardedLock>(Value->source(), Value->span(), Condition ? "before entering the controlled block" : "at the end of the statement");
            }
        }

        const hir::HirStmt* discardValue(hir::HirBuilder& Builder, const CheckedExprResult& Value, const hir::SemType& Type, hir::CleanupScopeId Scope, std::vector<hir::StmtTemporaryCleanup> Cleanup, core::SourceRange Span)
        {
            // A discarded place is only read. An owned result still has a lifetime,
            // ending before older argument temporaries of the same expression.
            // Delegation initializes the receiver in place. It never produces
            // an independent temporary, including for a nontrivial receiver.
            const auto* Init = hir::dynCast<hir::HirConstructExpr>(Value.expression());
            if (Value.Category != hir::PlaceCategory::Rvalue || Type.Kind == hir::SemTypeKind::Void || hir::hasTypeFlag(Type.Flags, hir::TypeFlags::HasTrivialDrop) || (Init && (Init->Plan.TargetKind == hir::ConstructTargetKind::DelegatedSelf || Init->Plan.TargetKind == hir::ConstructTargetKind::BaseSubobject)))
            {
                return Builder.buildExprStmt(Value.expression(), Cleanup, Span);
            }
            const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = Value.Type, .Span = Span, .DeclarationScope = Scope});
            const auto Flag = Builder.allocateDropFlagForSlot(Slot);
            Cleanup.insert(Cleanup.begin(), hir::StmtTemporaryCleanup{Slot, Flag, {}});
            return Builder.buildSlotInit(Slot, Value.expression(), Cleanup, Span);
        }

        struct ScopedControlBoundary
        {
                std::uint32_t& Depth;

                explicit ScopedControlBoundary(std::uint32_t& Depth)
                    : Depth(Depth)
                {
                    ++Depth;
                }

                ~ScopedControlBoundary()
                {
                    --Depth;
                }
        };
    } // namespace

    std::vector<const hir::HirStmt*> TypeChecker::checkHeaderInit(const frontend::ast::StmtInit& Init, ScopeId Scope, hir::CleanupScopeId Cleanup)
    {
        const ScopedValue CleanupGuard(Active->CurrentCleanup, Cleanup);
        std::vector<const hir::HirStmt*> Statements;
        if (const frontend::ast::Decl* Decl = Init.decl())
        {
            if (Decl->getKind() == frontend::ast::DeclKind::Var)
            {
                if (checkLocalVarDecl(*frontend::ast::cast<frontend::ast::VarDecl>(Decl), Scope, Cleanup, Statements) == StmtOutcome::Failed)
                {
                    Active->StatementFailed = true;
                }
            }
            else
            {
                unsupportedSyntax(Decl->getSourceRange(), frontend::ast::declKindName(Decl->getKind()));
                Active->StatementFailed = true;
            }
        }
        else
        {
            for (const frontend::ast::Stmt* Item : Init.stmts())
            {
                if (appendStmt(Item, Scope, Cleanup, Statements) == StmtOutcome::Failed)
                {
                    Active->StatementFailed = true;
                }
            }
        }
        return Statements;
    }

    const hir::HirBlockStmt* TypeChecker::checkBlockStmt(const frontend::ast::BlockStmt* Block, ScopeId ParentScope, hir::CleanupScopeId ParentCleanup, bool CreateNewLexicalScope, std::uint32_t BreakTargetId, hir::CleanupScopeFlags ScopeFlags)
    {
        INK_RETURN_IF(Block == nullptr, Active->Builder->buildBlock(ParentCleanup, {}, {}));
        const auto Epoch = Evaluator ? Evaluator->beginLexicalBlockHeapScope() : 0U;
        const ScopeId BlockScope = CreateNewLexicalScope ? Session.nameResolver().createScope(ParentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef) : ParentScope;
        const hir::CleanupScopeId BlockCleanup = Active->Builder->pushCleanupScope(ParentCleanup, ScopeFlags);
        const HygieneId BaseHyg = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
        const HygieneId BlockHyg = CreateNewLexicalScope ? Session.hygieneTable().appendScopeMark(BaseHyg, Session.hygieneTable().allocateScopeMark()) : BaseHyg;
        const ScopedValue BlockHygGuard(Active->CurrentHygiene, BlockHyg);

        std::vector<const hir::HirStmt*> LoweredStmts;
        const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef);
        const bool IsCtorRoot = Owner && Owner->Kind == SemDeclKind::Constructor && !Active->Delegation && frontend::ast::cast<frontend::ast::FuncDecl>(Owner->AstDecl)->Body == Block;
        bool PendingFieldDefaults = false;
        if (IsCtorRoot)
        {
            const ScopedValue CleanupGuard(Active->CurrentCleanup, BlockCleanup);
            const auto SelfType = Session.typeTable().get(Active->ReceiverType).ElementType;
            const auto* Info = Session.layoutTable().findNominalInfo(SelfType);
            const bool HasBaseClass = Info && Info->DirectBaseType.valid();
            if (HasBaseClass && Active->SuperCall != nullptr)
            {
                // Emit direct field defaults right after explicit super(...).
                PendingFieldDefaults = true;
            }
            else
            {
                if (HasBaseClass)
                {
                    Active->StatementFailed |= !emitImplicitSuperCall(SelfType, Info->DirectBaseType, Block->getSourceRange(), LoweredStmts);
                }
                Active->StatementFailed |= !emitFieldDefaults(LoweredStmts);
            }
        }
        std::size_t Index = 0;
        for (const frontend::ast::Stmt* Stmt : Block->Statements)
        {
            if (Active->PendingComptimeJump.has_value())
            {
                break;
            }
            if (Session.pollStatementCancellation(Index++))
            {
                Active->StatementFailed = true;
                break;
            }
            if (appendStmt(Stmt, BlockScope, BlockCleanup, LoweredStmts) == StmtOutcome::Failed)
            {
                Active->StatementFailed = true;
            }
            if (PendingFieldDefaults)
            {
                const auto* ExprStmt = frontend::ast::dynCast<frontend::ast::ExprStmt>(Stmt);
                if (ExprStmt && ExprStmt->Expression == Active->SuperCall)
                {
                    PendingFieldDefaults = false;
                    const ScopedValue CleanupGuard(Active->CurrentCleanup, BlockCleanup);
                    Active->StatementFailed |= !emitFieldDefaults(LoweredStmts);
                }
            }
        }
        if (Evaluator && !closeComptimeScope(CreateNewLexicalScope ? BlockScope : ScopeId{}, Epoch))
        {
            Active->StatementFailed = true;
        }
        return Active->Builder->buildBlock(BlockCleanup, LoweredStmts, Block->getSourceRange(), BreakTargetId);
    }

    const hir::HirExpr* TypeChecker::checkStmtCondition(const frontend::ast::Expr* Condition, ScopeId CurrentScope, core::SourceRange StmtSpan)
    {
        // Check nested statements for independent errors, but never send a
        // fabricated boolean or an invalid loop condition to flow analysis.
        const auto* Value = checkBoolExpr(Condition, CurrentScope, StmtSpan).expression();
        warnDiscardedLock(Session, Value, true);
        return Value;
    }

    const hir::HirStmt* TypeChecker::checkIfChain(const frontend::ast::InitExprHeader& Header, const frontend::ast::BlockStmt* ThenBlock, std::span<const frontend::ast::IfStmtElifBranch> Elifs, const frontend::ast::BlockStmt* ElseBlock, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, core::SourceRange Span)
    {
        const bool HasInit = !Header.Init.empty();
        const ScopeId HeaderScope = HasInit ? Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::HeaderInit, Active->OwnerDef) : CurrentScope;
        const hir::CleanupScopeId HeaderCleanup = HasInit ? Active->Builder->pushCleanupScope(CurrentCleanup) : CurrentCleanup;
        const ScopedValue CleanupGuard(Active->CurrentCleanup, HeaderCleanup);

        auto HeaderStmts = checkHeaderInit(Header.Init, HeaderScope, HeaderCleanup);
        const hir::HirExpr* CondHir = checkStmtCondition(Header.Condition, HeaderScope, Span);

        const hir::HirBlockStmt* ThenHir = checkBlockStmt(ThenBlock, HeaderScope, HeaderCleanup, true);
        const hir::HirBlockStmt* ElseHir = nullptr;
        if (!Elifs.empty())
        {
            const frontend::ast::IfStmtElifBranch& NextElif = Elifs.front();
            const hir::HirStmt* NestedIf = checkIfChain(NextElif.Header, NextElif.ThenBlock, Elifs.subspan(1U), ElseBlock, HeaderScope, HeaderCleanup, NextElif.Span);
            INK_RETURN_IF(NestedIf == nullptr, nullptr);
            const hir::CleanupScopeId ElseScope = Active->Builder->pushCleanupScope(HeaderCleanup);
            const std::array<const hir::HirStmt*, 1> Single = {NestedIf};
            ElseHir = Active->Builder->buildBlock(ElseScope, Single, NextElif.Span);
        }
        else if (ElseBlock != nullptr)
        {
            ElseHir = checkBlockStmt(ElseBlock, HeaderScope, HeaderCleanup, true);
        }

        INK_RETURN_IF(CondHir == nullptr, nullptr);
        const hir::HirStmt* IfHir = Active->Builder->buildIf(CondHir, statementTemporaries(CondHir), ThenHir, ElseHir, Span);
        if (HasInit)
        {
            HeaderStmts.push_back(IfHir);
            return Active->Builder->buildBlock(HeaderCleanup, HeaderStmts, Span);
        }
        return IfHir;
    }

    std::optional<core::SourceRange> TypeChecker::localBorrowOrigin(const hir::HirExpr* Place) const
    {
        INK_RETURN_IF(Place == nullptr, std::nullopt);
        if (Place->kind() == hir::HirExprKind::Conditional)
        {
            const auto* Conditional = static_cast<const hir::HirConditionalExpr*>(Place);
            if (const auto Origin = localBorrowOrigin(Conditional->ThenExpr))
            {
                return Origin;
            }
            return localBorrowOrigin(Conditional->ElseExpr);
        }
        if (const auto* Field = hir::dynCast<hir::HirFieldAccessExpr>(Place))
        {
            return localBorrowOrigin(Field->Base);
        }
        if (const auto* Element = hir::dynCast<hir::HirTupleElementExpr>(Place))
        {
            return localBorrowOrigin(Element->Base);
        }
        if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Place))
        {
            INK_RETURN_IF(Session.typeTable().get(Index->Base->type()).Kind == hir::SemTypeKind::Array, localBorrowOrigin(Index->Base));
        }
        if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Place); Cast && (Cast->CastKind == hir::HirCastKind::ClassPtrOrRefUpcast || Cast->CastKind == hir::HirCastKind::MakeInterfaceFatPtr || Cast->CastKind == hir::HirCastKind::ParentInterfaceUpcast))
        {
            return localBorrowOrigin(Cast->Operand);
        }
        if (const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Place))
        {
            return localBorrowOrigin(Bind->TargetPlace);
        }
        // Indirect pointers, intermediate reference bindings and borrowed call results are not direct origins.
        if (Place->kind() == hir::HirExprKind::SlotRef)
        {
            const auto Slot = hir::cast<hir::HirSlotRefExpr>(Place)->Slot;
            if (const auto It = Active->LocalBorrowOrigins.find(Slot); It != Active->LocalBorrowOrigins.end())
            {
                return It->second;
            }
        }
        return std::nullopt;
    }

    bool TypeChecker::pushLabelTarget(LabelTargetKind Kind, std::uint32_t TargetId, hir::CleanupScopeId TargetCleanup, std::uint32_t ContinueId, hir::CleanupScopeId ContinueCleanup, const frontend::ast::DeclName* Label, core::SourceRange FallbackSpan)
    {
        ActiveLabelFrame Entry;
        Entry.Kind = Kind;
        Entry.LoopOrSwitchId = TargetId;
        Entry.TargetCleanupScope = TargetCleanup;
        Entry.ContinueLoopOrSwitchId = ContinueId;
        Entry.ContinueCleanupScope = ContinueCleanup;
        Entry.Source = Active->Source;
        Entry.Label = Label != nullptr && Label->isIdentifier() ? Label->identifier() : core::NAME_None;
        Entry.Span = Label != nullptr ? Label->Span : FallbackSpan;
        return Active->Labels.pushTarget(Entry, Session.diagEmitter(), Session.hygieneTable());
    }

    const hir::HirExpr* TypeChecker::bindReference(CheckedExprResult Value, hir::TypeId RefType, ReferenceUse Use, core::SourceRange Span)
    {
        INK_RETURN_IF(Value.isError() || Value.IsDivergent, Value.isError() ? nullptr : Value.expression());
        if (Value.expression() && Value.expression()->isUnalignedPacked())
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaPackedUnalignedAccessForbidden>(Active->Source, Span, formatTypeName(Session, Value.Type), "reference binding requires natural alignment");
            return nullptr;
        }
        const auto& Ref = Session.typeTable().get(RefType);
        const std::optional<hir::HirCastKind> PolyUpcast = (Value.untyped() == nullptr && !Value.isNullPtr() && Value.overloads().empty() && Value.Type.valid()) ? ConversionChecker::polymorphicUpcastKind(Session, Value.Type, Ref.ElementType) : std::nullopt;
        if (!Ref.IsConstQual)
        {
            INK_RETURN_IF(Conv.checkRefBinding(Value, RefType, Active->Source, Span, true).Rank == ConversionRank::Inviable, nullptr);
        }
        else if (Value.Type != Ref.ElementType && !PolyUpcast.has_value())
        {
            Value = finalizeUntypedOrConvert(std::move(Value), Ref.ElementType, Span);
        }
        INK_RETURN_IF(Value.isError() || Value.expression() == nullptr, nullptr);
        INK_RETURN_IF(Use != ReferenceUse::Argument && !checkSliceLifetime(Value.expression(), Use == ReferenceUse::Return), nullptr);
        const hir::TypeId BoundElemType = PolyUpcast.has_value() ? Value.Type : Ref.ElementType;
        const bool NeedsTemporary = Value.Category == hir::PlaceCategory::Rvalue || Value.expression()->category() == hir::PlaceCategory::Rvalue;
        if (Use == ReferenceUse::Return)
        {
            if (const auto Origin = NeedsTemporary ? std::optional{Value.expression()->span()} : localBorrowOrigin(Value.expression()))
            {
                const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::BorrowedHere, Active->Source, *Origin, {}}};
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaDanglingDirectBorrow>(Active->Source, Span, Notes, "returned reference", "function exit");
                return nullptr;
            }
        }
        if (NeedsTemporary)
        {
            // Keep initialization at this expression's evaluation point, including short-circuit arms.
            auto& Builder = *Active->Builder;
            const bool Scrutinee = Active->ScrutineeCleanup.valid() && Active->ScrutineeCleanup == Active->CurrentCleanup;
            const auto Kind = Use == ReferenceUse::Local || Scrutinee ? hir::LocalSlotKind::ScopeTemporary : hir::LocalSlotKind::StmtTemporary;
            const auto Slot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = Kind, .Type = BoundElemType, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span, .DeclarationScope = Active->CurrentCleanup});
            const auto InitScope = Builder.pushCleanupScope(Active->CurrentCleanup);
            const hir::HirStmt* Init = Builder.buildSlotInit(Slot, Value.expression(), {}, Span);
            const auto* Block = Builder.buildBlock(InitScope, {&Init, 1U}, Span);
            const auto* Place = Builder.buildSlotRef(Slot, BoundElemType, hir::PlaceCategory::ConstPlace, Span);
            Value.Payload = Builder.buildStmtExpr(Block, Place, Span);
            if (Use == ReferenceUse::Local)
            {
                registerSlotDrop(Slot, BoundElemType, Active->CurrentCleanup, Span);
            }
            else if (!hir::hasTypeFlag(Session.typeTable().get(BoundElemType).Flags, hir::TypeFlags::HasTrivialDrop))
            {
                Active->ExpressionTemporaries.emplace(Value.expression(), hir::StmtTemporaryCleanup{Slot, Builder.allocateDropFlagForSlot(Slot), {}});
            }
        }
        const auto Qual = Ref.IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut;
        if (PolyUpcast.has_value())
        {
            const auto InnerRefType = Session.typeTable().internReference(BoundElemType, Qual);
            const auto* InnerRef = Active->Builder->buildBindRef(Value.expression(), Qual, InnerRefType, Span);
            return Active->Builder->buildCast(*PolyUpcast, InnerRef, RefType, Span);
        }
        return Active->Builder->buildBindRef(Value.expression(), Qual, RefType, Span);
    }

    bool TypeChecker::publishLocal(const frontend::ast::VarDecl& Decl, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::uint32_t StmtOrder, core::Name VarName, core::SourceRange Span, core::SourceRange NameSpan, hir::TypeId FinalType, const hir::HirExpr* InitHir, bool Initialized, std::optional<hir::ConstValId> ComptimeVal, std::vector<const hir::HirStmt*>& OutStmts, bool UseCallSiteHygiene)
    {
        const bool IsMutable = Decl.Mutability == frontend::ast::MutabilityKind::Var;
        const bool IsComptime = Decl.modifiers().IsComptime;
        const bool IsRefType = Session.typeTable().get(FinalType).Kind == hir::SemTypeKind::Reference;
        const bool IsDiscard = VarName == core::NAME_None;
        const auto EffectiveAllowMask = Session.lintScopes().currentEffectiveMask();
        if (IsDiscard)
        {
            if (!IsComptime && InitHir != nullptr && FinalType != Session.typeTable().builtinError())
            {
                const hir::LocalSlotId AnonSlot = Active->Builder->allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::LocalVar, .Type = FinalType, .Mutability = IsMutable ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = IsRefType ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = Span, .DeclarationScope = CurrentCleanup});
                registerSlotDrop(AnonSlot, FinalType, CurrentCleanup, Span);
                OutStmts.push_back(Active->Builder->buildSlotInit(AnonSlot, InitHir, statementTemporaries(InitHir), Span));
            }
            return true;
        }

        const HygieneId BaseHyg = Active->CurrentHygiene.valid() ? Active->CurrentHygiene : Session.hygieneTable().rootHygieneForModule(Active->OwnerModule);
        HygieneId DeclHyg = BaseHyg;
        if (UseCallSiteHygiene && Active->CurrentCallSiteHygiene.valid())
        {
            DeclHyg = Active->CurrentCallSiteHygiene;
        }
        else
        {
            const std::uint32_t SegMark = Session.hygieneTable().allocateScopeMark();
            Session.nameResolver().scope(CurrentScope).CurrentSegmentScopeMark = SegMark;
            DeclHyg = Session.hygieneTable().appendScopeMark(BaseHyg, SegMark);
            Active->CurrentHygiene = DeclHyg;
        }

        SemDeclHeader LocalHdr;
        LocalHdr.OwnerDef = Active->OwnerDef;
        LocalHdr.LexicalScope = CurrentScope;
        LocalHdr.Kind = SemDeclKind::LocalVar;
        LocalHdr.Name = VarName;
        LocalHdr.IsComptime = IsComptime;
        LocalHdr.Hygiene = DeclHyg;
        LocalHdr.Origin.Source = Active->Source;
        LocalHdr.Origin.Span = Span;
        const hir::DefId LocalDef = Session.allocateDefId(Active->OwnerModule, std::move(LocalHdr));

        SemVarDetail LocalVar;
        LocalVar.Type = FinalType;
        LocalVar.Mutability = Decl.Mutability;
        LocalVar.HasInitializer = Initialized;
        Session.storeVarDetail(LocalDef, std::move(LocalVar));

        ScopeBindingEntry Entry;
        Entry.Def = LocalDef;
        Entry.Hygiene = DeclHyg;
        Entry.VisibleFromOrder = StmtOrder;
        Entry.IsValueBinding = true;
        Entry.IsComptimeConst = IsComptime && !IsMutable;
        Entry.IsComptimeVar = IsComptime && IsMutable;
        if (!Session.nameResolver().declareSymbol(CurrentScope, VarName, Entry, Active->Source, NameSpan))
        {
            return false;
        }

        if (FinalType == Session.typeTable().builtinError())
        {
            return true;
        }
        if (IsComptime)
        {
            if (IsRefType && ComptimeVal.has_value())
            {
                ComptimeLocal Local;
                Local.ControlDepth = Active->ControlDepth;
                Local.BorrowedAddress = *ComptimeVal;
                Active->ComptimeLocals.insert_or_assign(LocalDef, Local);
                return true;
            }
            return bindComptimeLocal(LocalDef, FinalType, IsMutable, ComptimeVal, Span);
        }
        const hir::LocalSlotId Slot = Active->Builder->allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::LocalVar, .Name = VarName, .Type = FinalType, .Mutability = IsMutable ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = IsRefType ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = Span, .DeclarationScope = CurrentCleanup, .AllowLintMask = EffectiveAllowMask});
        registerSlotDrop(Slot, FinalType, CurrentCleanup, Span);
        Active->LocalSlotsByDef[LocalDef] = Slot;
        if (!IsRefType)
        {
            Active->LocalBorrowOrigins.emplace(Slot, Span);
        }

        if (InitHir != nullptr)
        {
            OutStmts.push_back(Active->Builder->buildSlotInit(Slot, InitHir, statementTemporaries(InitHir), Span));
        }
        return true;
    }

    TypeChecker::StmtOutcome TypeChecker::checkLocalVarDecl(const frontend::ast::VarDecl& Decl, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& OutStmts)
    {
        const auto Start = OutStmts.size();
        bool Failed = false;
        const bool IsMutable = Decl.Mutability == frontend::ast::MutabilityKind::Var;
        const bool IsComptime = Decl.modifiers().IsComptime;
        const std::uint32_t StmtOrder = ++Session.nameResolver().scope(CurrentScope).CurrentOrder;

        if (!Decl.modifiers().Decorators.empty())
        {
            for (const frontend::ast::Decorator& Deco : Decl.modifiers().Decorators)
            {
                const std::string DName = !Deco.Path.Segments.empty() && Deco.Path.Segments.back().isIdentifier() ? std::string(core::NamePool::instance().text(Deco.Path.Segments.back().identifier())) : std::string("<decorator>");
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorTopLevelBoundary>(Active->Source, Deco.Span, DName, "decorator cannot be applied to a local variable declaration");
                Failed = true;
            }
        }
        std::uint64_t LocalAllowMask = 0U;
        std::span<const AppliedAttribute> EvalAttrs;
        if (!Decl.modifiers().Attributes.empty())
        {
            const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();
            EvalAttrs = AttrResolver.evalDeclAttributes(InstantiatedDeclKey{}, CurrentScope, Decl.modifiers().Attributes, MetaTargetBit::LocalVar, AttributeScope::Local, false);
            if (Session.diagEmitter().hardErrorCount() > ErrorsBefore)
            {
                Failed = true;
            }
            LocalAllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
        }
        const AllowScopeGuard LocalLintGuard(Session.lintScopes(), LocalAllowMask, AttrResolver.collectExtensionAllows(EvalAttrs));
        for (const frontend::ast::VarBinding& Binding : Decl.Bindings)
        {
            if (Binding.Target && Binding.Target->isTuple())
            {
                Failed |= !checkTupleBinding(Decl, Binding, CurrentScope, CurrentCleanup, StmtOrder, OutStmts);
                continue;
            }
            const frontend::ast::BindingName* BName = Binding.Target ? Binding.Target->name() : nullptr;
            if (BName == nullptr)
            {
                unsupportedSyntax(Binding.Span, "binding target");
                Failed = true;
                continue;
            }
            const bool IsDiscard = BName->isDiscard();
            core::Name VarName = core::NAME_None;
            bool IsDynamicLocal = false;
            if (BName->isIdentifier())
            {
                VarName = BName->identifier();
            }
            else if (BName->isDynamicIdent() && BName->dynamicIdent() != nullptr)
            {
                const auto Resolved = resolveDynamicIdent(*BName->dynamicIdent(), false, CurrentScope);
                if (!Resolved)
                {
                    Failed = true;
                    continue;
                }
                VarName = Resolved->Name;
                IsDynamicLocal = true;
            }

            // Resolve the initializer before declaring this binding so a shadowed name stays visible.
            std::optional<hir::TypeId> ExplicitType;
            if (Binding.Type != nullptr)
            {
                const TypePositionKind Pos = IsMutable ? TypePositionKind::LocalVar : TypePositionKind::LocalConst;
                ExplicitType = Types.resolveTypeNode(Binding.Type, CurrentScope, {}, Pos, nullptr, IsComptime || Active->IsComptimeOnly);
            }

            const bool IsRefType = ExplicitType.has_value() && Session.typeTable().get(*ExplicitType).Kind == hir::SemTypeKind::Reference;
            if (IsRefType && Binding.Init == nullptr)
            {
                const std::string NameStr = VarName != core::NAME_None ? std::string(core::NamePool::instance().text(VarName)) : std::string("_");
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUninitializedLocalReference>(Active->Source, Binding.Span, NameStr);
                Failed = true;
                continue;
            }

            hir::TypeId FinalType = ExplicitType.value_or(hir::TypeId{});
            const hir::HirExpr* InitHir = nullptr;
            std::optional<hir::ConstValId> ComptimeVal;

            if (IsComptime && IsRefType)
            {
                const hir::SemType& RefInfo = Session.typeTable().get(*ExplicitType);
                if (Active->IsComptimeOnly && !Active->IsScratchComptimeBuilder)
                {
                    CheckedExprResult InitRes = checkExpr(Binding.Init, CurrentScope, RefInfo.ElementType);
                    InitHir = bindReference(std::move(InitRes), *ExplicitType, ReferenceUse::Local, Binding.Init->getSourceRange());
                    if (InitHir != nullptr && Evaluator != nullptr)
                    {
                        const CheckedExprResult RefExpr{.Type = *ExplicitType, .Category = hir::PlaceCategory::Rvalue, .Payload = InitHir};
                        ComptimeVal = evaluateHirWithComptime(RefExpr, Binding.Init->getSourceRange(), true, false, MaterializeTargetKind::OwnedTargetSlot);
                    }
                }
                else
                {
                    hir::HirArena ScratchArena;
                    hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable(), originRegistrar(Session));
                    const auto ScratchParamScope = ScratchBuilder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Active->OwnerDef, .Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = true, .Source = Active->Source, .Span = Binding.Init->getSourceRange()});
                    const auto ScratchScope = ScratchBuilder.pushCleanupScope(ScratchParamScope);
                    ActiveFuncState ScratchState{.OwnerDef = Active->OwnerDef, .InstanceKey = Active->InstanceKey, .OwnerModule = Active->OwnerModule, .Source = Active->Source, .CurrentHygiene = Active->CurrentHygiene, .CurrentCallSiteHygiene = Active->CurrentCallSiteHygiene, .IsComptimeOnly = true, .IsScratchComptimeBuilder = true, .ComptimeLocals = Active->ComptimeLocals, .CurrentCleanup = ScratchScope, .Builder = &ScratchBuilder};
                    ScratchState.ControlDepth = Active->ControlDepth;
                    const ScopedValue ActiveGuard(Active, &ScratchState);
                    CheckedExprResult InitRes = checkExpr(Binding.Init, CurrentScope, RefInfo.ElementType);
                    const hir::HirExpr* RefBound = bindReference(std::move(InitRes), *ExplicitType, ReferenceUse::Local, Binding.Init->getSourceRange());
                    if (RefBound != nullptr && Evaluator != nullptr)
                    {
                        const CheckedExprResult RefExpr{.Type = *ExplicitType, .Category = hir::PlaceCategory::Rvalue, .Payload = RefBound};
                        ComptimeVal = evaluateHirWithComptime(RefExpr, Binding.Init->getSourceRange(), true, false, MaterializeTargetKind::OwnedTargetSlot);
                        if (ComptimeVal)
                        {
                            InitHir = RefBound;
                        }
                    }
                }
            }
            else if (IsRefType)
            {
                const hir::SemType& RefInfo = Session.typeTable().get(*ExplicitType);
                CheckedExprResult InitRes = checkExpr(Binding.Init, CurrentScope, RefInfo.ElementType);
                InitHir = bindReference(std::move(InitRes), *ExplicitType, ReferenceUse::Local, Binding.Init->getSourceRange());
            }
            else if (Binding.Init && IsComptime)
            {
                const auto Evaluated = evalConstantExpr(Binding.Init, ExplicitType, CurrentScope, Active->Source, true);
                if (!Evaluated)
                {
                    FinalType = Session.typeTable().builtinError();
                }
                else
                {
                    const auto EvalType = Session.constValPool().get(*Evaluated).Type;
                    if (!ExplicitType && EvalType == Session.typeTable().builtinVoid())
                    {
                        if (IsDiscard)
                        {
                            continue;
                        }
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidVoidTypePosition>(Active->Source, Binding.Span, "local variable");
                        FinalType = Session.typeTable().builtinError();
                    }
                    else
                    {
                        FinalType = ExplicitType.value_or(EvalType);
                        ComptimeVal = Evaluated;
                        InitHir = Active->Builder->buildConstVal(*Evaluated, FinalType, hir::PlaceCategory::Rvalue, Binding.Init->getSourceRange());
                    }
                }
            }
            else if (Binding.Init)
            {
                CheckedExprResult Init;
                {
                    const ScopedValue ComptimeGuard(Active->IsComptimeOnly, IsComptime || Active->IsComptimeOnly);
                    Init = checkExpr(Binding.Init, CurrentScope, ExplicitType);
                    Init = finalizeUntypedOrConvert(std::move(Init), ExplicitType, Binding.Init->getSourceRange());
                }
                if (Init.isError() || (IsComptime && !requireConstant(Init, Binding.Init->getSourceRange(), "non-constant local initializer")) || (!IsComptime && !IsDiscard && !checkSliceLifetime(Init.expression(), false)))
                {
                    FinalType = Session.typeTable().builtinError();
                }
                else if (!ExplicitType && Init.Type == Session.typeTable().builtinVoid())
                {
                    if (IsDiscard)
                    {
                        if (!IsComptime)
                        {
                            OutStmts.push_back(Active->Builder->buildExprStmt(Init.expression(), statementTemporaries(Init.expression()), Binding.Span));
                        }
                        continue;
                    }
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidVoidTypePosition>(Active->Source, Binding.Span, "local variable");
                    FinalType = Session.typeTable().builtinError();
                }
                else
                {
                    FinalType = ExplicitType.value_or(Init.Type);
                    InitHir = IsComptime ? Init.expression() : initializeOwnedValue(Init, Binding.Init->getSourceRange());
                    ComptimeVal = Init.ConstValue;
                }
            }
            else if (!FinalType.valid())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, Binding.Span, "<explicit type>", "<uninitialized binding without type>");
                FinalType = Session.typeTable().builtinError();
            }

            if (!FinalType.valid() || (Binding.Init != nullptr && InitHir == nullptr))
            {
                FinalType = Session.typeTable().builtinError();
            }
            if (FinalType == Session.typeTable().builtinError() || (!IsComptime && Session.typeTable().requiresTargetLayout(FinalType) && !Layouts.computeLayout(FinalType, Active->Source, Binding.Span)))
            {
                Failed = true;
                FinalType = Session.typeTable().builtinError();
            }

            Failed |= !publishLocal(Decl, CurrentScope, CurrentCleanup, StmtOrder, VarName, Binding.Span, BName->Span, FinalType, InitHir, Binding.Init != nullptr, ComptimeVal, OutStmts, IsDynamicLocal);
        }
        if (Failed)
        {
            OutStmts.resize(Start);
            return StmtOutcome::Failed;
        }
        if (!EvalAttrs.empty())
        {
            for (std::size_t I = Start; I < OutStmts.size(); ++I)
            {
                if (OutStmts[I] != nullptr)
                {
                    AttrResolver.recordAllowScopes(OutStmts[I], EvalAttrs);
                }
            }
        }
        return OutStmts.size() == Start ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Emitted;
    }

    bool TypeChecker::usesCompoundProtocol(frontend::ast::AssignOpKind Op, hir::TypeId TargetType) const
    {
        INK_RETURN_IF(Op == frontend::ast::AssignOpKind::Assign, false);
        INK_RETURN_IF(TargetType == Session.typeTable().builtinString() && compoundAssignToBinaryOp(Op) == frontend::ast::BinaryOpKind::Add, false);
        return Session.layoutTable().findNominalInfo(TargetType) != nullptr;
    }

    CheckedExprResult TypeChecker::checkAssignmentValue(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope, hir::TypeId TargetType)
    {
        const auto BinaryOp = compoundAssignToBinaryOp(Stmt.Op);
        const bool IsShift = BinaryOp && binaryOpDomain(*BinaryOp) == BinaryOpDomain::Shift;
        const bool StringConcat = TargetType == Session.typeTable().builtinString() && BinaryOp == frontend::ast::BinaryOpKind::Add;
        auto Value = checkExpr(Stmt.Value, CurrentScope, IsShift || StringConcat ? std::nullopt : std::optional{TargetType});
        INK_RETURN_IF(Value.isError(), Value);
        if (IsShift)
        {
            INK_RETURN_IF(!checkShiftOperands(TargetType, Value, Stmt.OpSpan, Stmt.Value->getSourceRange()), CheckedExprResult::error(Session.typeTable().builtinError()));
            return Value;
        }
        INK_RETURN_IF(BinaryOp && !checkArithmeticOperand(*BinaryOp, TargetType, Stmt.OpSpan), CheckedExprResult::error(Session.typeTable().builtinError()));
        return finalizeUntypedOrConvert(std::move(Value), TargetType, Stmt.Value->getSourceRange());
    }

    std::optional<TypeChecker::StmtOutcome> TypeChecker::tryAssignComptimeLocal(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope)
    {
        const auto* Target = Stmt.Target;
        while (Target)
        {
            if (const auto* Paren = frontend::ast::dynCast<frontend::ast::ParenExpr>(Target))
            {
                Target = Paren->Inner;
            }
            else if (const auto* Sub = frontend::ast::dynCast<frontend::ast::SubscriptOrGenericExpr>(Target))
            {
                Target = Sub->Target;
            }
            else if (const auto* Member = frontend::ast::dynCast<frontend::ast::MemberAccessExpr>(Target))
            {
                Target = Member->Base;
            }
            else
            {
                break;
            }
        }
        INK_RETURN_IF(!Target || Target->getKind() != frontend::ast::ExprKind::Identifier, std::nullopt);
        const auto Name = frontend::ast::cast<frontend::ast::IdentifierExpr>(Target)->Name;
        const auto Order = Session.nameResolver().scope(CurrentScope).CurrentOrder;
        const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(CurrentScope, Name, Active->CurrentHygiene, Order));
        INK_RETURN_IF(!Lookup, StmtOutcome::Failed);
        if (Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
        {
            Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, CurrentScope, Name, {}, Active->Source, Target->getSourceRange());
            return StmtOutcome::Failed;
        }
        INK_RETURN_IF(Lookup->Kind != LookupOutcomeKind::Decls || Lookup->Decls.size() != 1U, std::nullopt);
        const auto Def = Lookup->Decls.front();
        const auto It = Active->ComptimeLocals.find(Def);
        INK_RETURN_IF(It == Active->ComptimeLocals.end(), std::nullopt);
        const auto& Local = It->second;
        const auto& Var = *Session.findVarDetail(Def);
        const bool Initialized = Local.Persistent ? Evaluator->persistentBinding(Def.packed()).State == PersistentComptimeVarState::Initialized : Local.Value.has_value();
        if (Local.ControlDepth != Active->ControlDepth || (Var.Mutability == frontend::ast::MutabilityKind::Const && Initialized))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Target->getSourceRange(), "compile-time binding is read-only at this use");
            return StmtOutcome::Failed;
        }
        if (!Initialized && (Stmt.Op != frontend::ast::AssignOpKind::Assign || Stmt.Target != Target))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaUseOfUninitializedVar>(Active->Source, Target->getSourceRange(), core::NamePool::instance().text(Name));
            return StmtOutcome::Failed;
        }
        return executeComptimeSimple(&Stmt, CurrentScope) ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Failed;
    }

    const hir::HirStmt* TypeChecker::checkAssignStmt(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup)
    {
        // Discard assignment `_ = expr`
        if (Stmt.Target != nullptr && Stmt.Target->getKind() == frontend::ast::ExprKind::Discard)
        {
            if (Stmt.Op != frontend::ast::AssignOpKind::Assign)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Stmt.getSourceRange(), "cannot apply compound assignment to '_'");
                return nullptr;
            }
            CheckedExprResult Rhs = checkExpr(Stmt.Value, CurrentScope, std::nullopt);
            Rhs = landUntypedToDefault(std::move(Rhs), Stmt.Value != nullptr ? Stmt.Value->getSourceRange() : Stmt.getSourceRange());
            warnDiscardedLock(Session, Rhs.expression());
            INK_RETURN_IF(Rhs.expression() != nullptr, discardValue(*Active->Builder, Rhs, Session.typeTable().get(Rhs.Type), CurrentCleanup, statementTemporaries(Rhs.expression()), Stmt.getSourceRange()));
            return nullptr;
        }

        CheckedExprResult Target;
        const auto* Syntax = Stmt.Target;
        while (const auto* Group = frontend::ast::dynCast<frontend::ast::ParenExpr>(Syntax))
        {
            Syntax = Group->Inner;
        }
        if (const auto* Tuple = frontend::ast::dynCast<frontend::ast::TupleExpr>(Syntax))
        {
            return checkTupleAssignment(Stmt, *Tuple, CurrentScope, CurrentCleanup);
        }
        if (const auto* Index = frontend::ast::dynCast<frontend::ast::SubscriptOrGenericExpr>(Syntax))
        {
            auto Base = checkExpr(Index->Target, CurrentScope);
            INK_RETURN_IF(Base.isError(), nullptr);
            Base = landUntypedToDefault(std::move(Base), Index->Target->getSourceRange());
            INK_RETURN_IF(Base.isError() || !Base.expression(), nullptr);
            const auto Kind = Session.typeTable().get(Base.Type).Kind;
            INK_RETURN_IF(Kind == hir::SemTypeKind::Nominal || Kind == hir::SemTypeKind::NominalInstance, checkIndexWrite(Stmt, *Index, CurrentScope, std::move(Base)));
            Target = checkBuiltinIndex(*Index, CurrentScope, std::move(Base));
        }
        else
        {
            Target = checkExpr(Stmt.Target, CurrentScope, std::nullopt);
        }
        if (Target.isError())
        {
            static_cast<void>(checkExpr(Stmt.Value, CurrentScope, std::nullopt));
            return nullptr;
        }

        const bool IsDirectLocalSlot = Target.expression() != nullptr && Target.expression()->kind() == hir::HirExprKind::SlotRef;
        const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef);
        const bool Constructor = Owner && Owner->Kind == SemDeclKind::Constructor;
        // Normal member access dereferences a reference field. Its first
        // construction binds the field itself, before a referent exists.
        const auto* Access = Constructor ? hir::dynCast<hir::HirDerefExpr>(Target.expression()) : nullptr;
        const auto* Member = Access && Session.typeTable().get(Access->PtrExpr->type()).Kind == hir::SemTypeKind::Reference ? Access->PtrExpr : Target.expression();
        const auto* Field = Constructor ? hir::dynCast<hir::HirFieldAccessExpr>(Member) : nullptr;
        const auto* Self = Field ? hir::dynCast<hir::HirDerefExpr>(Field->Base) : nullptr;
        const auto* Slot = Self ? hir::dynCast<hir::HirSlotRefExpr>(Self->PtrExpr) : nullptr;
        const bool IsDirectField = Slot && Slot->Slot == Active->ReceiverSlot;
        if (IsDirectField && Access && Stmt.Op == frontend::ast::AssignOpKind::Assign)
        {
            auto Value = checkExpr(Stmt.Value, CurrentScope, Target.Type, ExprUse::Argument);
            const auto* Bound = bindReference(std::move(Value), Field->type(), ReferenceUse::Argument, Stmt.Value->getSourceRange());
            INK_RETURN_IF(!Bound, nullptr);
            return Active->Builder->buildAssign(hir::AssignmentMode::Undetermined, Field, Bound, Field->type(), {}, statementTemporaries(Bound), Stmt.getSourceRange());
        }
        const bool AllowDelayedConstInit = (IsDirectLocalSlot || IsDirectField) && Stmt.Op == frontend::ast::AssignOpKind::Assign && Target.Category == hir::PlaceCategory::ConstPlace;

        if (Target.expression() == nullptr || (Target.Category != hir::PlaceCategory::MutablePlace && !AllowDelayedConstInit))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Stmt.Target->getSourceRange(), "assignment target is not mutable");
            static_cast<void>(checkExpr(Stmt.Value, CurrentScope, std::nullopt));
            return nullptr;
        }

        INK_RETURN_IF(usesCompoundProtocol(Stmt.Op, Target.Type), checkCompoundOperator(Stmt, CurrentScope, Target));
        auto Value = checkAssignmentValue(Stmt, CurrentScope, Target.Type);
        INK_RETURN_IF(Value.isError() || Value.expression() == nullptr, nullptr);
        INK_RETURN_IF(!checkSliceLifetime(Value.expression(), false), nullptr);
        const auto BinaryOp = compoundAssignToBinaryOp(Stmt.Op);
        const std::optional<hir::HirBinaryOpKind> LoweredCompoundOp = BinaryOp.has_value() ? std::optional{mapBinaryOp(*BinaryOp)} : std::nullopt;
        return Active->Builder->buildAssign(hir::AssignmentMode::Undetermined, Target.expression(), Value.expression(), Value.Type, hir::AssignmentPlan{}, statementTemporaries(Target.expression(), Value.expression()), Stmt.getSourceRange(), LoweredCompoundOp, Value.Category);
    }

    TypeChecker::StmtOutcome TypeChecker::appendStmt(const frontend::ast::Stmt* Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output, const frontend::ast::DeclName* Label)
    {
        INK_RETURN_IF(Stmt == nullptr, StmtOutcome::NoRuntimeEffect);
        const auto ResolveLabel = [&](frontend::ast::DeclName& Name)
        {
            INK_RETURN_IF(Name.isIdentifier(), true);
            INK_RETURN_IF(!Name.dynamicIdent(), false);
            const auto Result = resolveDynamicIdent(*Name.dynamicIdent(), false, CurrentScope);
            INK_RETURN_IF(!Result, false);
            Name.Value = Result->Name;
            return true;
        };
        if (Stmt->getKind() == frontend::ast::StmtKind::Labeled)
        {
            const auto* Labeled = frontend::ast::cast<frontend::ast::LabeledStmt>(Stmt);
            auto Name = Labeled->Label;
            INK_RETURN_IF(!ResolveLabel(Name), StmtOutcome::Failed);
            return appendStmt(Labeled->Body, CurrentScope, CurrentCleanup, Output, &Name);
        }
        const ScopedValue CleanupGuard(Active->CurrentCleanup, CurrentCleanup);
        if (Stmt->getKind() == frontend::ast::StmtKind::ComptimeIf)
        {
            return appendComptimeIfStmt(*frontend::ast::cast<frontend::ast::ComptimeIfStmt>(Stmt), CurrentScope, CurrentCleanup, Output);
        }
        if (Stmt->getKind() == frontend::ast::StmtKind::ComptimeFor)
        {
            return appendComptimeForStmt(*frontend::ast::cast<frontend::ast::ComptimeForStmt>(Stmt), CurrentScope, CurrentCleanup, Output, Label);
        }
        if (Stmt->getKind() == frontend::ast::StmtKind::ComptimeBlock)
        {
            return appendComptimeBlockStmt(*frontend::ast::cast<frontend::ast::ComptimeBlockStmt>(Stmt), CurrentScope, CurrentCleanup);
        }
        if (Stmt->getKind() == frontend::ast::StmtKind::ComptimeBreak || Stmt->getKind() == frontend::ast::StmtKind::ComptimeContinue)
        {
            const bool IsContinue = Stmt->getKind() == frontend::ast::StmtKind::ComptimeContinue;
            auto Name = IsContinue ? frontend::ast::cast<frontend::ast::ComptimeContinueStmt>(Stmt)->Label : frontend::ast::cast<frontend::ast::ComptimeBreakStmt>(Stmt)->Label;
            INK_RETURN_IF(!ResolveLabel(Name), StmtOutcome::Failed);
            return appendComptimeJumpStmt(*Stmt, IsContinue, Name);
        }
        if (Stmt->getKind() == frontend::ast::StmtKind::SplicePack)
        {
            const auto* PackStmt = frontend::ast::cast<frontend::ast::SplicePackStmt>(Stmt);
            INK_RETURN_IF(PackStmt->Splice == nullptr, StmtOutcome::Failed);
            return appendSpliceStmtItem(*PackStmt->Splice, true, CurrentScope, CurrentCleanup, Output, PackStmt->getSourceRange());
        }
        if (Stmt->getKind() == frontend::ast::StmtKind::Expr)
        {
            const auto* ExprStmt = frontend::ast::cast<frontend::ast::ExprStmt>(Stmt);
            if (ExprStmt->Expression != nullptr && ExprStmt->Expression->getKind() == frontend::ast::ExprKind::Splice)
            {
                return appendSpliceStmtItem(*frontend::ast::cast<frontend::ast::SpliceExpr>(ExprStmt->Expression), false, CurrentScope, CurrentCleanup, Output, ExprStmt->getSourceRange());
            }
        }
        if (Stmt->getKind() == frontend::ast::StmtKind::Decl)
        {
            // A declaration can legitimately emit zero or more slot initializers.
            const auto* Decl = frontend::ast::cast<frontend::ast::DeclStmt>(Stmt)->Declaration;
            INK_RETURN_IF(Decl && Decl->getKind() == frontend::ast::DeclKind::Var, checkLocalVarDecl(*frontend::ast::cast<frontend::ast::VarDecl>(Decl), CurrentScope, CurrentCleanup, Output));
            if (Decl && Decl->getKind() == frontend::ast::DeclKind::Func && HandleLocalFunction)
            {
                const auto& Function = *frontend::ast::cast<frontend::ast::FuncDecl>(Decl);
                return HandleLocalFunction(Active->OwnerDef, Function, CurrentScope, Active->CurrentHygiene) ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Failed;
            }
            if (Decl && HandleLocalDecl && (Decl->getKind() == frontend::ast::DeclKind::CompositeType || Decl->getKind() == frontend::ast::DeclKind::Interface || Decl->getKind() == frontend::ast::DeclKind::TypeAlias))
            {
                return HandleLocalDecl(Active->OwnerDef, *Decl, CurrentScope, Active->CurrentHygiene, Active->InstanceKey) ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Failed;
            }
            unsupportedSyntax(Stmt->getSourceRange(), "local declaration");
            return StmtOutcome::Failed;
        }
        if (Stmt->getKind() == frontend::ast::StmtKind::Assign && !Active->IsScratchComptimeBuilder && !Active->ComptimeLocals.empty())
        {
            if (const auto Result = tryAssignComptimeLocal(*frontend::ast::cast<frontend::ast::AssignStmt>(Stmt), CurrentScope))
            {
                return *Result;
            }
        }
        if (const auto* Lowered = lowerRuntimeStmt(Stmt, CurrentScope, CurrentCleanup, Label))
        {
            // Recoverable type errors may still produce a complete control-flow node (e.g. a bare
            // return in a noreturn function). Preserve it for flow checks, never for publication.
            Output.push_back(Lowered);
            return StmtOutcome::Emitted;
        }
        return StmtOutcome::Failed;
    }

    const hir::HirStmt* TypeChecker::lowerWhileStmt(const frontend::ast::WhileStmt& W, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        const std::uint32_t LoopId = Active->NextTargetId++;
        INK_RETURN_IF(!pushLabelTarget(LabelTargetKind::RuntimeLoop, LoopId, CurrentCleanup, LoopId, CurrentCleanup, Label, W.getSourceRange()), nullptr);
        const ScopedLabelFrame LabelGuard(Active->Labels);

        const hir::HirExpr* CondHir = checkStmtCondition(W.Condition, CurrentScope, W.getSourceRange());
        const hir::HirBlockStmt* BodyHir = checkBlockStmt(W.Body, CurrentScope, CurrentCleanup, true, 0U, hir::CleanupScopeFlags::LoopBody);
        return CondHir ? Active->Builder->buildWhile(CurrentCleanup, CondHir, statementTemporaries(CondHir), isLiteralBoolTrue(W.Condition), BodyHir, LoopId, W.getSourceRange()) : nullptr;
    }

    const hir::HirStmt* TypeChecker::lowerDoWhileStmt(const frontend::ast::DoWhileStmt& DW, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        const std::uint32_t LoopId = Active->NextTargetId++;
        INK_RETURN_IF(!pushLabelTarget(LabelTargetKind::RuntimeLoop, LoopId, CurrentCleanup, LoopId, CurrentCleanup, Label, DW.getSourceRange()), nullptr);
        const ScopedLabelFrame LabelGuard(Active->Labels);

        const hir::HirBlockStmt* BodyHir = checkBlockStmt(DW.Body, CurrentScope, CurrentCleanup, true, 0U, hir::CleanupScopeFlags::LoopBody);
        const hir::HirExpr* CondHir = checkStmtCondition(DW.Condition, CurrentScope, DW.getSourceRange());
        return CondHir ? Active->Builder->buildDoWhile(CurrentCleanup, BodyHir, CondHir, statementTemporaries(CondHir), isLiteralBoolTrue(DW.Condition), LoopId, DW.getSourceRange()) : nullptr;
    }

    const hir::HirStmt* TypeChecker::lowerForStmt(const frontend::ast::ForStmt& F, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        INK_RETURN_IF(F.Await, lowerForAwaitStmt(F, CurrentScope, CurrentCleanup, Label));
        if (const auto* ForIn = F.Header.forIn())
        {
            return lowerForInStmt(F, *ForIn, CurrentScope, CurrentCleanup, Label);
        }
        const frontend::ast::ForClassicHeader* Classic = F.Header.classic();
        if (Classic == nullptr)
        {
            unsupportedSyntax(F.getSourceRange(), "for");
            return nullptr;
        }
        const std::uint32_t LoopId = Active->NextTargetId++;
        const ScopeId InitScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::HeaderInit, Active->OwnerDef);
        const hir::CleanupScopeId InitCleanup = Active->Builder->pushCleanupScope(CurrentCleanup);
        const ScopedValue CleanupGuard(Active->CurrentCleanup, InitCleanup);

        auto InitStmts = checkHeaderInit(Classic->Init, InitScope, InitCleanup);
        const hir::HirExpr* CondHir = nullptr;
        bool CondLiteralTrue = Classic->Condition == nullptr;
        if (Classic->Condition != nullptr)
        {
            CondHir = checkStmtCondition(Classic->Condition, InitScope, F.getSourceRange());
            CondLiteralTrue = isLiteralBoolTrue(Classic->Condition);
        }

        const hir::HirBlockStmt* BodyHir = nullptr;
        {
            INK_RETURN_IF(!pushLabelTarget(LabelTargetKind::RuntimeLoop, LoopId, InitCleanup, LoopId, InitCleanup, Label, F.getSourceRange()), nullptr);
            const ScopedLabelFrame LabelGuard(Active->Labels);
            BodyHir = checkBlockStmt(F.Body, InitScope, InitCleanup, true, 0U, hir::CleanupScopeFlags::LoopBody);
        }

        const hir::CleanupScopeId StepCleanup = Active->Builder->pushCleanupScope(InitCleanup);
        std::vector<const hir::HirStmt*> StepStmts;
        for (const frontend::ast::Stmt* StepS : Classic->StepStmts)
        {
            if (appendStmt(StepS, InitScope, StepCleanup, StepStmts) == StmtOutcome::Failed)
            {
                Active->StatementFailed = true;
            }
        }
        const hir::HirBlockStmt* StepBlock = StepStmts.empty() ? nullptr : Active->Builder->buildBlock(StepCleanup, StepStmts, F.getSourceRange());

        INK_RETURN_IF(Classic->Condition != nullptr && CondHir == nullptr, nullptr);
        return Active->Builder->buildForClassic(InitCleanup, InitStmts, CondHir, statementTemporaries(CondHir), CondLiteralTrue, BodyHir, StepBlock, LoopId, F.getSourceRange());
    }

    const hir::HirStmt* TypeChecker::lowerForInStmt(const frontend::ast::ForStmt& Stmt, const frontend::ast::ForInHeader& Header, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        namespace ast = frontend::ast;
        auto& Builder = *Active->Builder;
        auto& Table = Session.typeTable();
        auto& Diags = Session.diagEmitter();
        const auto Span = Stmt.getSourceRange();
        const auto HeaderSpan = Header.Span;
        const auto SourceSpan = Header.Iterable ? Header.Iterable->getSourceRange() : HeaderSpan;
        const bool IsRefMode = Header.BindingMode == ast::ForInBindingMode::Ref || Header.BindingMode == ast::ForInBindingMode::ConstRef;
        const bool IsMutRef = Header.BindingMode == ast::ForInBindingMode::Ref;

        std::optional<hir::TypeId> ExpectedElem;
        if (Header.Type != nullptr)
        {
            ExpectedElem = Types.resolveTypeNode(Header.Type, CurrentScope, {}, TypePositionKind::ForInBinding, Active->InstanceKey, Active->IsComptimeOnly);
            INK_RETURN_IF(*ExpectedElem == Table.builtinError(), nullptr);
        }

        const auto Outer = Builder.pushCleanupScope(CurrentCleanup);
        const ScopedValue OuterGuard(Active->CurrentCleanup, Outer);
        std::optional<hir::TypeId> ExpectedIter;
        if (ExpectedElem.has_value() && !IsRefMode)
        {
            ExpectedIter = expectedRangeTypeForElement(Header.Iterable, *ExpectedElem, CurrentScope);
        }
        auto Source = checkExpr(Header.Iterable, CurrentScope, ExpectedIter);
        Source = landUntypedToDefault(std::move(Source), SourceSpan);
        INK_RETURN_IF(Source.isError() || !Source.expression(), nullptr);

        // Keep source temporaries in Outer beneath the source/iterator slots so early exit destroys them in reverse order.
        const auto SourceTemps = statementTemporaries(Source.expression());
        for (const auto& Temp : std::views::reverse(SourceTemps))
        {
            const auto Kind = !Temp.PartialMoveExclusions.empty() ? hir::CleanupActionKind::DropSlotWithPartialExclusion : Temp.ConditionFlag.valid() ? hir::CleanupActionKind::DropSlotIfFlagged
                                                                                                                                                      : hir::CleanupActionKind::DropSlotUnconditional;
            Builder.registerCleanupAction(Outer, {.Kind = Kind, .TargetSlot = Temp.Slot, .ConditionFlag = Temp.ConditionFlag, .PartialMoveExclusions = Temp.PartialMoveExclusions, .Source = Active->Source, .Span = SourceSpan, .Origin = Builder.currentOrigin()});
        }
        // Save source once in Outer cleanup scope (rvalue owned temp with drop; lvalue borrowed ref).
        // Let __iter_mut__ overload resolution enforce &self (requires MutablePlace) vs &const self (accepts const mut_slice and rvalues).
        std::vector<const hir::HirStmt*> OuterStmts;
        const bool IsRvalueSrc = Source.Category == hir::PlaceCategory::Rvalue;
        const hir::PlaceCategory BaseCat = IsRvalueSrc ? hir::PlaceCategory::ConstPlace : Source.Category;
        const hir::TypeId SrcSlotTy = IsRvalueSrc ? Source.Type : Table.internReference(Source.Type, BaseCat == hir::PlaceCategory::MutablePlace ? hir::Qualifier::Mut : hir::Qualifier::Const);
        const hir::LocalSlotId SrcSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = SrcSlotTy, .Mutability = BaseCat == hir::PlaceCategory::MutablePlace ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = IsRvalueSrc ? hir::SlotBindingKind::Value : hir::SlotBindingKind::Reference, .Span = SourceSpan, .DeclarationScope = Outer});
        if (IsRvalueSrc)
        {
            registerSlotDrop(SrcSlot, Source.Type, Outer, SourceSpan);
            const auto* OwnedSrc = initializeOwnedValue(Source, SourceSpan);
            INK_RETURN_IF(!OwnedSrc, nullptr);
            OuterStmts.push_back(Builder.buildSlotInit(SrcSlot, OwnedSrc, {}, SourceSpan));
        }
        else
        {
            const auto* RefSrc = bindReference(Source, SrcSlotTy, ReferenceUse::Local, SourceSpan);
            INK_RETURN_IF(!RefSrc, nullptr);
            OuterStmts.push_back(Builder.buildSlotInit(SrcSlot, RefSrc, {}, SourceSpan));
        }
        const hir::HirExpr* SrcSlotRef = Builder.buildSlotRef(SrcSlot, SrcSlotTy, IsRvalueSrc ? BaseCat : hir::PlaceCategory::ConstPlace, SourceSpan);
        const hir::HirExpr* SrcPlace = IsRvalueSrc ? SrcSlotRef : Builder.buildDeref(SrcSlotRef, Source.Type, BaseCat, SourceSpan);

        // Resolve __iter__ / __iter_ref__ / __iter_mut__ on Source.Type.
        const std::string_view IterMethodNameStr = IsMutRef ? protocolName(ProtocolMethod::IterMut) : (IsRefMode ? protocolName(ProtocolMethod::IterRef) : protocolName(ProtocolMethod::Iter));
        const core::Name IterMethodName = core::NamePool::instance().intern(IterMethodNameStr);
        CheckedExprResult SrcObj;
        SrcObj.Type = Source.Type;
        SrcObj.Category = BaseCat;
        SrcObj.Payload = SrcPlace;
        CandidateHosts IterHosts;
        auto IterCands = lookupInstanceMethods(SrcObj, IterMethodName, SourceSpan, nullptr, nullptr, &IterHosts);
        auto IterExtLayers = lookupExtendMethodLayers(Source.Type, BaseCat, IterMethodName, SourceSpan, false, nullptr, &IterHosts);
        std::vector<std::vector<hir::DefId>> IterLayers;
        if (!IterCands.empty())
        {
            IterLayers.push_back(std::move(IterCands));
        }
        for (auto& L : IterExtLayers)
        {
            IterLayers.push_back(std::move(L));
        }
        if (IterLayers.empty())
        {
            Diags.reportError<core::DiagnosticKind::SemaIterOrCollectionProtocolInvalid>(Active->Source, SourceSpan, IterMethodNameStr, "source type does not implement iteration protocol");
            return nullptr;
        }
        const GenericCallContext IterGenCtx{.CallScope = CurrentScope, .DefaultHostInstance = Table.get(Source.Type).InstanceKey, .HostInstances = &IterHosts};
        const auto IterPlan = Overloads.resolveLayeredCall(IterMethodNameStr, IterLayers, {}, {}, Active->IsComptimeOnly, Active->Source, SourceSpan, true, SrcPlace, {}, {}, &IterGenCtx);
        INK_RETURN_IF(!IterPlan, nullptr);
        const CheckedExprResult IterCall = buildProtocolCall(*IterPlan, SrcObj, {}, {}, SourceSpan, false);
        INK_RETURN_IF(IterCall.isError() || !IterCall.expression(), nullptr);

        const hir::TypeId IterType = IterCall.Type;
        if (Table.requiresTargetLayout(IterType))
        {
            INK_RETURN_IF(!Layouts.computeLayout(IterType, Active->Source, SourceSpan), nullptr);
        }
        const hir::LocalSlotId IterSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = IterType, .Mutability = hir::Qualifier::Mut, .Span = SourceSpan, .DeclarationScope = Outer});
        registerSlotDrop(IterSlot, IterType, Outer, SourceSpan);
        OuterStmts.push_back(Builder.buildSlotInit(IterSlot, IterCall.expression(), statementTemporaries(IterCall.expression()), SourceSpan));

        // Resolve __next__(&self) on IterType.
        const hir::HirExpr* IterPlace = Builder.buildSlotRef(IterSlot, IterType, hir::PlaceCategory::MutablePlace, SourceSpan);
        CheckedExprResult IterObj;
        IterObj.Type = IterType;
        IterObj.Category = hir::PlaceCategory::MutablePlace;
        IterObj.Payload = IterPlace;
        const std::string_view NextName = protocolName(ProtocolMethod::Next);
        const core::Name NextMethodName = core::NamePool::instance().intern(NextName);
        CandidateHosts NextHosts;
        auto NextCands = lookupInstanceMethods(IterObj, NextMethodName, SourceSpan, nullptr, nullptr, &NextHosts);
        auto NextExtLayers = lookupExtendMethodLayers(IterType, hir::PlaceCategory::MutablePlace, NextMethodName, SourceSpan, false, nullptr, &NextHosts);
        std::vector<std::vector<hir::DefId>> NextLayers;
        if (!NextCands.empty())
        {
            NextLayers.push_back(std::move(NextCands));
        }
        for (auto& L : NextExtLayers)
        {
            NextLayers.push_back(std::move(L));
        }
        if (NextLayers.empty())
        {
            Diags.reportError<core::DiagnosticKind::SemaIterOrCollectionProtocolInvalid>(Active->Source, SourceSpan, NextName, "iterator type does not provide '__next__(&self)'");
            return nullptr;
        }
        const GenericCallContext NextGenCtx{.CallScope = CurrentScope, .DefaultHostInstance = Table.get(IterType).InstanceKey, .HostInstances = &NextHosts};
        const auto NextPlan = Overloads.resolveLayeredCall(NextName, NextLayers, {}, {}, Active->IsComptimeOnly, Active->Source, SourceSpan, true, IterPlace, {}, {}, &NextGenCtx);
        INK_RETURN_IF(!NextPlan, nullptr);
        const hir::TypeId NextRetType = NextPlan->Detail->Signature.CanonicalSig.ReturnType;

        const auto LoopId = Active->NextTargetId++;
        INK_RETURN_IF(!pushLabelTarget(LabelTargetKind::RuntimeLoop, LoopId, Outer, LoopId, Outer, Label, Span), nullptr);
        const ScopedLabelFrame LabelGuard(Active->Labels);
        const auto Iteration = Builder.pushCleanupScope(Outer, hir::CleanupScopeFlags::LoopBody);
        const ScopedValue IterationGuard(Active->CurrentCleanup, Iteration);
        const auto BindingScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
        const auto Fetch = Builder.pushCleanupScope(Iteration);
        std::vector<const hir::HirStmt*> FetchStatements;

        const CheckedExprResult NextCall = buildProtocolCall(*NextPlan, IterObj, {}, {}, HeaderSpan, false);
        INK_RETURN_IF(NextCall.isError() || !NextCall.expression(), nullptr);
        const auto ResultSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = NextRetType, .Mutability = hir::Qualifier::Mut, .Span = HeaderSpan, .DeclarationScope = Fetch});
        registerSlotDrop(ResultSlot, NextRetType, Fetch, HeaderSpan);
        FetchStatements.push_back(Builder.buildSlotInit(ResultSlot, NextCall.expression(), statementTemporaries(NextCall.expression()), HeaderSpan));

        CheckedExprResult Item;
        if (IsRefMode)
        {
            const auto& PtrTy = Table.get(NextRetType);
            if (PtrTy.Kind != hir::SemTypeKind::Pointer || (IsMutRef && PtrTy.IsConstQual))
            {
                Diags.reportError<core::DiagnosticKind::SemaIterOrCollectionProtocolInvalid>(Active->Source, HeaderSpan, NextName, IsMutRef ? "mutable reference iteration requires '__next__' returning '*T'" : "const reference iteration requires '__next__' returning '*const T'");
                return nullptr;
            }
            const auto* PtrRef = Builder.buildSlotRef(ResultSlot, NextRetType, hir::PlaceCategory::ConstPlace, HeaderSpan);
            const auto NullId = Session.constValPool().intern(ComptimeValue::makeNullPtr(NextRetType));
            const auto* IsNull = Builder.buildBinaryArith(hir::HirBinaryOpKind::Eq, PtrRef, Builder.buildConstVal(NullId, NextRetType, hir::PlaceCategory::Rvalue, HeaderSpan), Table.builtinBool(), HeaderSpan);
            const auto Exit = Builder.pushCleanupScope(Fetch);
            const std::array Break{Builder.buildJump(hir::JumpKind::Break, Exit, Outer, LoopId, HeaderSpan)};
            FetchStatements.push_back(Builder.buildIf(IsNull, {}, Builder.buildBlock(Exit, Break, HeaderSpan), nullptr, HeaderSpan));

            const hir::TypeId ElemTy = PtrTy.ElementType;
            const auto DerefCat = IsMutRef ? hir::PlaceCategory::MutablePlace : hir::PlaceCategory::ConstPlace;
            const auto* ElemPlace = Builder.buildDeref(PtrRef, ElemTy, DerefCat, HeaderSpan);
            const hir::TypeId BoundElemTy = ExpectedElem.value_or(ElemTy);
            const hir::TypeId RefBindTy = Table.internReference(BoundElemTy, IsMutRef ? hir::Qualifier::Mut : hir::Qualifier::Const);
            CheckedExprResult ElemRes;
            ElemRes.Type = ElemTy;
            ElemRes.Category = DerefCat;
            ElemRes.Payload = ElemPlace;
            const auto* BoundRef = bindReference(std::move(ElemRes), RefBindTy, ReferenceUse::Local, HeaderSpan);
            INK_RETURN_IF(!BoundRef, nullptr);
            Item.Type = RefBindTy;
            Item.Category = hir::PlaceCategory::Rvalue;
            Item.Payload = BoundRef;
        }
        else
        {
            const auto Methods = findIterationMethods(Session, NextRetType, Active->Source, HeaderSpan);
            if (!Methods.HasValue.valid())
            {
                Diags.reportError<core::DiagnosticKind::SemaIterOrCollectionProtocolInvalid>(Active->Source, HeaderSpan, NextName, "by-value iteration requires '__next__' returning 'optional[T]'");
                return nullptr;
            }
            const hir::TypeId ElemTy = Table.get(NextRetType).InstanceKey->CanonicalArgs.front().typeArg();
            const bool ElemMovable = hir::isMovableType(Table.get(ElemTy));
            const hir::ResolvedMethodRef ExtractMethod = ElemMovable ? Methods.Take : Methods.Borrow;
            if (!ExtractMethod.valid())
            {
                Diags.reportError<core::DiagnosticKind::SemaIterOrCollectionProtocolInvalid>(Active->Source, HeaderSpan, NextName, ElemMovable ? "by-value iteration requires '__next__' returning 'optional[T]'" : "by-value iteration over non-movable elements requires 'optional[T].value(&const self) -> &const T'");
                return nullptr;
            }
            for (const auto OptMethod : {Methods.HasValue, ExtractMethod})
            {
                if (OptMethod.InstanceKey != nullptr)
                {
                    if (const auto* OptHdr = Session.findLoadedDeclHeader(OptMethod.MethodDef); OptHdr != nullptr && !OptHdr->IsSynthesized)
                    {
                        static_cast<void>(Types.resolveFuncSignature(OptMethod.MethodDef, OptMethod.InstanceKey));
                        enqueueIfInstantiated(OptMethod.MethodDef, OptMethod.InstanceKey, HeaderSpan);
                    }
                }
            }
            const auto InvokeOpt = [&](hir::ResolvedMethodRef Method, hir::TypeId Return, hir::Qualifier Access)
            {
                const auto* Place = Builder.buildSlotRef(ResultSlot, NextRetType, hir::PlaceCategory::MutablePlace, HeaderSpan);
                const auto* Receiver = Builder.buildBindRef(Place, Access, Table.internReference(NextRetType, Access), HeaderSpan);
                hir::HirCallDesc Call;
                Call.Target = hir::HirDirectCallTarget{Method.MethodDef, Method.InstanceKey, Receiver};
                Call.ResultType = Return;
                Call.Span = HeaderSpan;
                return callResult(Call);
            };
            const auto HasValue = InvokeOpt(Methods.HasValue, Table.builtinBool(), hir::Qualifier::Const);
            const auto* Empty = Builder.buildUnaryArith(hir::HirUnaryOpKind::LogicalNot, HasValue.expression(), Table.builtinBool(), HeaderSpan);
            const auto Exit = Builder.pushCleanupScope(Fetch);
            const std::array Break{Builder.buildJump(hir::JumpKind::Break, Exit, Outer, LoopId, HeaderSpan)};
            FetchStatements.push_back(Builder.buildIf(Empty, {}, Builder.buildBlock(Exit, Break, HeaderSpan), nullptr, HeaderSpan));
            if (ElemMovable)
            {
                Item = InvokeOpt(Methods.Take, ElemTy, hir::Qualifier::Mut);
            }
            else
            {
                const hir::TypeId ConstElemRef = Table.internReference(ElemTy, hir::Qualifier::Const);
                auto Borrowed = InvokeOpt(Methods.Borrow, ConstElemRef, hir::Qualifier::Const);
                const auto* Copied = initializeOwnedValue(Borrowed, HeaderSpan);
                INK_RETURN_IF(!Copied, nullptr);
                Item.Type = ElemTy;
                Item.Category = hir::PlaceCategory::Rvalue;
                Item.Payload = Copied;
            }
        }

        const auto MutKind = Header.BindingMode == ast::ForInBindingMode::Var ? ast::MutabilityKind::Var : ast::MutabilityKind::Const;
        const ast::VarBinding Binding{.Target = Header.Target, .Type = Header.Type, .Span = HeaderSpan};
        const ast::VarDecl Decl(ast::DeclSlotKind::Local, nullptr, MutKind, {&Binding, 1U}, ast::TokenOrigin{}, HeaderSpan);
        const auto Order = ++Session.nameResolver().scope(BindingScope).CurrentOrder;
        if (Header.Target && Header.Target->isTuple())
        {
            const ScopedValue FetchGuard(Active->CurrentCleanup, Fetch);
            INK_RETURN_IF(!checkTupleBinding(Decl, Binding, BindingScope, Iteration, Order, FetchStatements, &Item), nullptr);
        }
        else if (Header.Target && Header.Target->name())
        {
            const auto* Name = Header.Target->name();
            if (!IsRefMode && ExpectedElem.has_value())
            {
                if (Item.Category == hir::PlaceCategory::Rvalue && Table.get(Item.Type).Kind == hir::SemTypeKind::Array && Table.get(*ExpectedElem).Kind == hir::SemTypeKind::Slice && Item.expression() != nullptr)
                {
                    const auto HostSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = Item.Type, .Mutability = Table.get(*ExpectedElem).IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut, .Span = HeaderSpan, .DeclarationScope = Iteration});
                    registerSlotDrop(HostSlot, Item.Type, Iteration, HeaderSpan);
                    FetchStatements.push_back(Builder.buildSlotInit(HostSlot, Item.expression(), statementTemporaries(Item.expression()), HeaderSpan));
                    Item.Category = Table.get(*ExpectedElem).IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                    Item.Payload = Builder.buildSlotRef(HostSlot, Item.Type, Item.Category, HeaderSpan);
                }
                Item = finalizeUntypedOrConvert(std::move(Item), ExpectedElem, HeaderSpan);
                INK_RETURN_IF(Item.isError() || !Item.expression(), nullptr);
            }
            if (!Name->isDiscard())
            {
                INK_RETURN_IF(!publishLocal(Decl, BindingScope, Iteration, Order, Name->identifier(), HeaderSpan, Name->Span, Item.Type, Item.expression(), true, std::nullopt, FetchStatements), nullptr);
            }
            else if (Item.expression() != nullptr)
            {
                if (!IsRefMode && Item.Type != Table.builtinVoid())
                {
                    const auto DiscardSlot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = Item.Type, .Mutability = hir::Qualifier::Const, .Span = HeaderSpan, .DeclarationScope = Fetch});
                    registerSlotDrop(DiscardSlot, Item.Type, Fetch, HeaderSpan);
                    FetchStatements.push_back(Builder.buildSlotInit(DiscardSlot, Item.expression(), statementTemporaries(Item.expression()), HeaderSpan));
                }
                else
                {
                    FetchStatements.push_back(Builder.buildExprStmt(Item.expression(), statementTemporaries(Item.expression()), HeaderSpan));
                }
            }
        }

        const auto* UserBody = checkBlockStmt(Stmt.Body, BindingScope, Iteration, true);
        INK_RETURN_IF(!UserBody, nullptr);
        const std::array<const hir::HirStmt*, 2> Body{Builder.buildBlock(Fetch, FetchStatements, HeaderSpan), UserBody};
        const auto TrueId = Session.constValPool().intern(ComptimeValue::makeBool(Table.builtinBool(), true));
        const auto* Cond = Builder.buildConstVal(TrueId, Table.builtinBool(), hir::PlaceCategory::Rvalue, HeaderSpan);
        const auto* Loop = Builder.buildWhile(Outer, Cond, {}, true, Builder.buildBlock(Iteration, Body, Span), LoopId, Span);
        OuterStmts.push_back(Loop);
        return Builder.buildBlock(Outer, OuterStmts, Span);
    }

    const hir::HirStmt* TypeChecker::lowerSwitchStmt(const frontend::ast::SwitchStmt& Sw, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        const std::uint32_t SwId = Active->NextTargetId++;
        const ScopeId InitScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::HeaderInit, Active->OwnerDef);
        const hir::CleanupScopeId InitCleanup = Active->Builder->pushCleanupScope(CurrentCleanup);
        const ScopedValue CleanupGuard(Active->CurrentCleanup, InitCleanup);

        auto InitStmts = checkHeaderInit(Sw.Header.Init, InitScope, InitCleanup);
        const hir::CleanupScopeId ScrutineeCleanup = Active->Builder->pushCleanupScope(InitCleanup);
        const auto Span = Sw.Header.Condition != nullptr ? Sw.Header.Condition->getSourceRange() : Sw.getSourceRange();
        CheckedExprResult Scrutinee;
        {
            const ScopedValue ScopeGuard(Active->CurrentCleanup, ScrutineeCleanup);
            const ScopedValue LifetimeGuard(Active->ScrutineeCleanup, ScrutineeCleanup);
            Scrutinee = checkExpr(Sw.Header.Condition, InitScope, std::nullopt);
            Scrutinee = landUntypedToDefault(std::move(Scrutinee), Span);
        }

        const CheckedSwitchResult SwRes = Switches.checkSwitchArms(Scrutinee.Type, Sw.Arms, Active->Source, Sw.getSourceRange(), [&](const frontend::ast::Expr* CaseExpr, hir::TypeId ExpectedTy) -> std::optional<hir::ConstValId>
                                                                   {
                                                                       return evalConstantExpr(CaseExpr, ExpectedTy, InitScope, Active->Source, true);
                                                                   });
        INK_RETURN_IF(!SwRes.Succeeded, nullptr);

        // Scope actions are registered in construction order. Only the selected
        // expression's slots participate and their flags still guard short circuits.
        auto& Builder = *Active->Builder;
        const auto Temporaries = statementTemporaries(Scrutinee.expression());
        for (auto It = Temporaries.rbegin(); It != Temporaries.rend(); ++It)
        {
            const auto Kind = It->PartialMoveExclusions.empty() ? hir::CleanupActionKind::DropSlotIfFlagged : hir::CleanupActionKind::DropSlotWithPartialExclusion;
            Builder.registerCleanupAction(ScrutineeCleanup, {.Kind = Kind, .TargetSlot = It->Slot, .ConditionFlag = It->ConditionFlag, .PartialMoveExclusions = It->PartialMoveExclusions, .Source = Active->Source, .Span = Span, .Origin = Builder.currentOrigin()});
        }
        if (SwRes.IsStringSwitch && Scrutinee.expression() && Scrutinee.expression()->category() == hir::PlaceCategory::Rvalue && !hir::isa<hir::HirConstValExpr>(Scrutinee.expression()))
        {
            // Dispatch borrows the bytes. A computed string needs an owning
            // slot until after the selected arm has run its own cleanups.
            const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::ScopeTemporary, .Type = Scrutinee.Type, .Mutability = hir::Qualifier::Const, .Span = Span, .DeclarationScope = ScrutineeCleanup});
            registerSlotDrop(Slot, Scrutinee.Type, ScrutineeCleanup, Span);
            const auto* Init = Builder.buildSlotInit(Slot, Scrutinee.expression(), {}, Span);
            const auto* Block = Builder.buildBlock(Builder.pushCleanupScope(ScrutineeCleanup), {&Init, 1U}, Span);
            Scrutinee.Payload = Builder.buildStmtExpr(Block, Builder.buildSlotRef(Slot, Scrutinee.Type, hir::PlaceCategory::ConstPlace, Span), Span);
        }

        INK_RETURN_IF(!pushLabelTarget(LabelTargetKind::RuntimeSwitch, SwId, ScrutineeCleanup, 0U, {}, Label, Sw.getSourceRange()), nullptr);
        const ScopedLabelFrame LabelGuard(Active->Labels);

        std::vector<hir::HirSwitchArm> HirArms;
        const hir::HirBlockStmt* DefaultBlock = nullptr;
        for (std::size_t I = 0; I < Sw.Arms.size(); ++I)
        {
            const hir::HirBlockStmt* ArmBody = checkBlockStmt(Sw.Arms[I].Body, InitScope, ScrutineeCleanup, true);
            if (Sw.Arms[I].IsDefault)
            {
                DefaultBlock = ArmBody;
            }
            else
            {
                hir::HirSwitchArm Arm;
                Arm.Patterns = SwRes.ArmPatterns[I];
                Arm.Body = ArmBody;
                HirArms.push_back(Arm);
            }
        }

        return Active->Builder->buildSwitch(InitCleanup, InitStmts, ScrutineeCleanup, Scrutinee.expression(), SwRes.IsStringSwitch ? hir::SwitchDomainKind::String : hir::SwitchDomainKind::Scalar, SwRes.CasesCoverFullDomain ? hir::SwitchExhaustiveness::FullDomain : hir::SwitchExhaustiveness::Partial, HirArms, DefaultBlock, SwId, Sw.getSourceRange());
    }

    const hir::HirStmt* TypeChecker::lowerReturnStmt(const frontend::ast::ReturnStmt& Ret, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup)
    {
        if (Ret.Value && Active->Coroutine && Active->Coroutine->isGenerator())
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidGeneratorStatement>(Active->Source, Ret.getSourceRange(), "return", "a generator only permits a bare return");
            return nullptr;
        }
        if (Active->InDeferBody)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaControlFlowCrossesBoundary>(Active->Source, Ret.getSourceRange(), "return");
            return nullptr;
        }
        if (Active->InferReturnCollector != nullptr)
        {
            if (Ret.Value == nullptr)
            {
                Active->InferReturnCollector->HasVoidReturn = true;
                return Active->Builder->buildReturn(CurrentCleanup, nullptr, {}, Ret.getSourceRange());
            }
            CheckedExprResult Val = checkExpr(Ret.Value, CurrentScope, std::nullopt);
            INK_RETURN_IF(Val.isError(), nullptr);
            if (!Val.IsDivergent)
            {
                if (Val.Type == Session.typeTable().builtinVoid())
                {
                    Active->InferReturnCollector->HasVoidReturn = true;
                }
                else
                {
                    Active->InferReturnCollector->NonVoidReturns.push_back(std::move(Val));
                }
            }
            return Active->Builder->buildReturn(CurrentCleanup, nullptr, {}, Ret.getSourceRange());
        }
        if (Active->ReturnType == Session.typeTable().builtinVoid())
        {
            const hir::HirExpr* ReturnValue = nullptr;
            if (Ret.Value != nullptr)
            {
                CheckedExprResult Val = checkExpr(Ret.Value, CurrentScope, std::nullopt);
                INK_RETURN_IF(Val.isError(), nullptr);
                if (!Val.IsDivergent && Val.Type != Session.typeTable().builtinVoid())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, Ret.Value->getSourceRange(), "void", sema::formatTypeName(Session, Val.Type));
                    return nullptr;
                }
                ReturnValue = Val.expression();
            }
            return Active->Builder->buildReturn(CurrentCleanup, ReturnValue, statementTemporaries(ReturnValue), Ret.getSourceRange());
        }

        if (Ret.Value == nullptr)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, Ret.getSourceRange(), sema::formatTypeName(Session, Active->ReturnType), "void");
            return Active->Builder->buildReturn(CurrentCleanup, nullptr, {}, Ret.getSourceRange());
        }

        const hir::SemType& RetTypeInfo = Session.typeTable().get(Active->ReturnType);
        if (RetTypeInfo.Kind == hir::SemTypeKind::Reference)
        {
            CheckedExprResult Val = checkExpr(Ret.Value, CurrentScope, RetTypeInfo.ElementType);
            const auto* Ref = bindReference(std::move(Val), Active->ReturnType, ReferenceUse::Return, Ret.Value->getSourceRange());
            INK_RETURN_IF(Ref == nullptr, nullptr);
            return Active->Builder->buildReturn(CurrentCleanup, Ref, statementTemporaries(Ref), Ret.getSourceRange());
        }

        CheckedExprResult Val = checkExpr(Ret.Value, CurrentScope, Active->ReturnType);
        Val = finalizeUntypedOrConvert(std::move(Val), Active->ReturnType, Ret.Value->getSourceRange());
        INK_RETURN_IF(Val.isError() || Val.expression() == nullptr, nullptr);
        INK_RETURN_IF(!checkSliceLifetime(Val.expression(), true), nullptr);
        const bool DirectSlot = Val.expression()->kind() == hir::HirExprKind::SlotRef;
        const auto* Result = DirectSlot ? Val.expression() : initializeOwnedValue(Val, Ret.Value->getSourceRange());
        INK_RETURN_IF(!Result, nullptr);
        return Active->Builder->buildReturn(CurrentCleanup, Result, statementTemporaries(Result), Ret.getSourceRange());
    }

    const hir::HirStmt* TypeChecker::lowerJumpStmt(const frontend::ast::Stmt& Stmt, hir::CleanupScopeId CurrentCleanup)
    {
        const bool IsContinue = Stmt.getKind() == frontend::ast::StmtKind::Continue;
        const frontend::ast::DeclName& JumpLabel = IsContinue ? frontend::ast::cast<frontend::ast::ContinueStmt>(&Stmt)->Label : frontend::ast::cast<frontend::ast::BreakStmt>(&Stmt)->Label;
        const core::Name OptName = JumpLabel.isIdentifier() ? JumpLabel.identifier() : core::NAME_None;
        const auto Target = Session.diagEmitter().unwrapOrEmitError(Active->Labels.resolveBreakOrContinue(false, IsContinue, OptName, {}, Active->Source, Stmt.getSourceRange(), Session.hygieneTable()));
        INK_RETURN_IF(!Target, nullptr);
        const hir::CleanupScopeId DestScope = IsContinue ? (*Target)->ContinueCleanupScope : (*Target)->TargetCleanupScope;
        const std::uint32_t DestId = IsContinue ? (*Target)->ContinueLoopOrSwitchId : (*Target)->LoopOrSwitchId;
        const hir::JumpKind LoweredKind = (IsContinue && (*Target)->Kind != LabelTargetKind::ComptimeForBlock) ? hir::JumpKind::Continue : hir::JumpKind::Break;
        return Active->Builder->buildJump(LoweredKind, CurrentCleanup, DestScope, DestId, Stmt.getSourceRange());
    }

    const hir::HirStmt* TypeChecker::lowerDeferStmt(const frontend::ast::DeferStmt& Def, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup)
    {
        const hir::CleanupScopeId DeferScope = Active->Builder->pushCleanupScope(CurrentCleanup, hir::CleanupScopeFlags::DeferBoundary);
        const hir::HirBlockStmt* DeferBody = nullptr;
        {
            const ScopedValue FlagGuard(Active->InDeferBody, true);
            Active->Labels.pushJumpOnlyBarrier(Active->Source, Def.getSourceRange());
            const ScopedLabelFrame BarrierGuard(Active->Labels);

            if (Def.Body != nullptr && Def.Body->getKind() == frontend::ast::StmtKind::Block)
            {
                DeferBody = checkBlockStmt(frontend::ast::cast<frontend::ast::BlockStmt>(Def.Body), CurrentScope, DeferScope, true);
            }
            else if (Def.Body != nullptr)
            {
                const ScopeId SingleDeferLexScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef);
                std::vector<const hir::HirStmt*> DeferStmts;
                if (appendStmt(Def.Body, SingleDeferLexScope, DeferScope, DeferStmts) == StmtOutcome::Failed)
                {
                    Active->StatementFailed = true;
                }
                DeferBody = Active->Builder->buildBlock(DeferScope, DeferStmts, Def.Body->getSourceRange());
            }
        }

        hir::HirCleanupAction Action;
        Action.Kind = hir::CleanupActionKind::DeferStmtBlock;
        Action.DeferBody = DeferBody;
        const std::uint32_t ActionIdx = Active->Builder->registerCleanupAction(CurrentCleanup, Action);
        const auto* Registration = Active->Builder->buildDeferReg(CurrentCleanup, ActionIdx, Def.getSourceRange());
        Action.Source = Registration->source();
        Action.Span = Registration->span();
        Action.Origin = Registration->origin();
        Active->Builder->replaceCleanupAction(CurrentCleanup, ActionIdx, Action);
        return Registration;
    }

    const hir::HirStmt* TypeChecker::lowerRuntimeStmt(const frontend::ast::Stmt* Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        switch (Stmt->getKind())
        {
        case frontend::ast::StmtKind::Block:
            return checkBlockStmt(frontend::ast::cast<frontend::ast::BlockStmt>(Stmt), CurrentScope, CurrentCleanup, true);

        case frontend::ast::StmtKind::Expr:
            {
                const auto* ExprSt = frontend::ast::cast<frontend::ast::ExprStmt>(Stmt);
                CheckedExprResult Res = checkExpr(ExprSt->Expression, CurrentScope, std::nullopt);
                Res = landUntypedToDefault(std::move(Res), ExprSt->getSourceRange());
                warnDiscardedLock(Session, Res.expression());
                // Ignore explicit discards and user methods with the same
                // spelling. Only a resolved builtin operation qualifies.
                if (const auto* Value = Res.expression())
                {
                    const auto* Call = hir::dynCast<hir::HirCallExpr>(Value);
                    const auto* Cast = hir::dynCast<hir::HirCastExpr>(Value);
                    const auto* Syntax = frontend::ast::dynCast<frontend::ast::CallExpr>(ExprSt->Expression);
                    const bool Member = Syntax && frontend::ast::dynCast<frontend::ast::MemberAccessExpr>(Syntax->Callee);
                    const bool Offset = Call && Call->intrinsicTarget() && Call->intrinsicTarget()->Kind == hir::HirIntrinsicKind::PtrAdd;
                    if (Offset || (Member && Cast && (Cast->CastKind == hir::HirCastKind::PtrToAddr || Cast->CastKind == hir::HirCastKind::AddrToPtr)))
                    {
                        const auto Name = Offset ? "add" : Cast->CastKind == hir::HirCastKind::PtrToAddr ? "addr"
                                                                                                         : "fromAddr";
                        Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnUnusedPointerResult>(Active->Source, Value->span(), Name);
                    }
                }
                if (Res.expression() && Res.Category == hir::PlaceCategory::Rvalue && Session.typeTable().isTaskInstance(Res.Type))
                {
                    Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnUnusedTask>(Active->Source, ExprSt->Expression->getSourceRange(), formatTypeName(Session, Res.Type));
                }
                INK_RETURN_IF(Res.expression() != nullptr, discardValue(*Active->Builder, Res, Session.typeTable().get(Res.Type), CurrentCleanup, statementTemporaries(Res.expression()), ExprSt->getSourceRange()));
                return nullptr;
            }

        case frontend::ast::StmtKind::Yield:
            return checkYieldStmt(*frontend::ast::cast<frontend::ast::YieldStmt>(Stmt), CurrentScope);

        case frontend::ast::StmtKind::Assign:
            return checkAssignStmt(*frontend::ast::cast<frontend::ast::AssignStmt>(Stmt), CurrentScope, CurrentCleanup);

        case frontend::ast::StmtKind::If:
            {
                const ScopedControlBoundary Boundary(Active->ControlDepth);
                const auto* IfSt = frontend::ast::cast<frontend::ast::IfStmt>(Stmt);
                Active->Labels.pushRuntimeBranch(Active->Source, IfSt->getSourceRange());
                const ScopedLabelFrame BranchGuard(Active->Labels);
                return checkIfChain(IfSt->Header, IfSt->ThenBlock, IfSt->ElifBranches, IfSt->ElseBlock, CurrentScope, CurrentCleanup, IfSt->getSourceRange());
            }

        case frontend::ast::StmtKind::While:
            {
                const ScopedControlBoundary Boundary(Active->ControlDepth);
                return lowerWhileStmt(*frontend::ast::cast<frontend::ast::WhileStmt>(Stmt), CurrentScope, CurrentCleanup, Label);
            }

        case frontend::ast::StmtKind::DoWhile:
            {
                const ScopedControlBoundary Boundary(Active->ControlDepth);
                return lowerDoWhileStmt(*frontend::ast::cast<frontend::ast::DoWhileStmt>(Stmt), CurrentScope, CurrentCleanup, Label);
            }

        case frontend::ast::StmtKind::For:
            {
                const ScopedControlBoundary Boundary(Active->ControlDepth);
                return lowerForStmt(*frontend::ast::cast<frontend::ast::ForStmt>(Stmt), CurrentScope, CurrentCleanup, Label);
            }

        case frontend::ast::StmtKind::Switch:
            {
                const ScopedControlBoundary Boundary(Active->ControlDepth);
                return lowerSwitchStmt(*frontend::ast::cast<frontend::ast::SwitchStmt>(Stmt), CurrentScope, CurrentCleanup, Label);
            }

        case frontend::ast::StmtKind::Return:
            return lowerReturnStmt(*frontend::ast::cast<frontend::ast::ReturnStmt>(Stmt), CurrentScope, CurrentCleanup);

        case frontend::ast::StmtKind::Break:
        case frontend::ast::StmtKind::Continue:
            return lowerJumpStmt(*Stmt, CurrentCleanup);

        case frontend::ast::StmtKind::Defer:
            {
                const ScopedControlBoundary Boundary(Active->ControlDepth);
                return lowerDeferStmt(*frontend::ast::cast<frontend::ast::DeferStmt>(Stmt), CurrentScope, CurrentCleanup);
            }

        default:
            unsupportedSyntax(Stmt->getSourceRange(), frontend::ast::stmtKindName(Stmt->getKind()));
            return nullptr;
        }
    }
} // namespace ink::sema
