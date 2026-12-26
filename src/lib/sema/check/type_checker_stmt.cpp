#include "ink/sema/check/type_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/check/binary_op_map.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/check/switch_checker.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "scalar_constant_folder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace ink::sema
{
    namespace
    {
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
        const ScopedCleanup CleanupGuard(Active->CurrentCleanup, Cleanup);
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
        if (Block == nullptr)
        {
            return Active->Builder->buildBlock(ParentCleanup, {}, {});
        }
        const ScopeId BlockScope = CreateNewLexicalScope ? Session.nameResolver().createScope(ParentScope, Active->OwnerModule, ScopeKind::LexicalBlock, Active->OwnerDef) : ParentScope;
        const hir::CleanupScopeId BlockCleanup = Active->Builder->pushCleanupScope(ParentCleanup, ScopeFlags);

        std::vector<const hir::HirStmt*> LoweredStmts;
        for (const frontend::ast::Stmt* Stmt : Block->Statements)
        {
            if (appendStmt(Stmt, BlockScope, BlockCleanup, LoweredStmts) == StmtOutcome::Failed)
            {
                Active->StatementFailed = true;
            }
        }
        return Active->Builder->buildBlock(BlockCleanup, LoweredStmts, Block->getSourceRange(), BreakTargetId);
    }

    const hir::HirStmt* TypeChecker::checkIfChain(const frontend::ast::InitExprHeader& Header, const frontend::ast::BlockStmt* ThenBlock, std::span<const frontend::ast::IfStmtElifBranch> Elifs, const frontend::ast::BlockStmt* ElseBlock, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, core::SourceRange Span)
    {
        const bool HasInit = !Header.Init.empty();
        const ScopeId HeaderScope = HasInit ? Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::HeaderInit, Active->OwnerDef) : CurrentScope;
        const hir::CleanupScopeId HeaderCleanup = HasInit ? Active->Builder->pushCleanupScope(CurrentCleanup) : CurrentCleanup;
        const ScopedCleanup CleanupGuard(Active->CurrentCleanup, HeaderCleanup);

        auto HeaderStmts = checkHeaderInit(Header.Init, HeaderScope, HeaderCleanup);
        const hir::TypeId BoolTy = Session.typeTable().builtinBool();
        CheckedExprResult CondRes = checkExpr(Header.Condition, HeaderScope, BoolTy);
        CondRes = finalizeUntypedOrConvert(std::move(CondRes), BoolTy, Header.Condition != nullptr ? Header.Condition->getSourceRange() : Span);
        const hir::HirExpr* CondHir = CondRes.expression() != nullptr ? CondRes.expression() : Active->Builder->buildConstVal(Session.constValPool().intern(ComptimeValue::makeBool(BoolTy, false)), BoolTy, hir::PlaceCategory::Rvalue, Span);

        const hir::HirBlockStmt* ThenHir = checkBlockStmt(ThenBlock, HeaderScope, HeaderCleanup, true);
        const hir::HirBlockStmt* ElseHir = nullptr;
        if (!Elifs.empty())
        {
            const frontend::ast::IfStmtElifBranch& NextElif = Elifs.front();
            const hir::HirStmt* NestedIf = checkIfChain(NextElif.Header, NextElif.ThenBlock, Elifs.subspan(1U), ElseBlock, HeaderScope, HeaderCleanup, NextElif.Span);
            const hir::CleanupScopeId ElseScope = Active->Builder->pushCleanupScope(HeaderCleanup);
            const std::array<const hir::HirStmt*, 1> Single = {NestedIf};
            ElseHir = Active->Builder->buildBlock(ElseScope, Single, NextElif.Span);
        }
        else if (ElseBlock != nullptr)
        {
            ElseHir = checkBlockStmt(ElseBlock, HeaderScope, HeaderCleanup, true);
        }

        const hir::HirStmt* IfHir = Active->Builder->buildIf(CondHir, {}, ThenHir, ElseHir, Span);
        if (HasInit)
        {
            HeaderStmts.push_back(IfHir);
            return Active->Builder->buildBlock(HeaderCleanup, HeaderStmts, Span);
        }
        return IfHir;
    }

    std::optional<core::SourceRange> TypeChecker::localBorrowOrigin(const hir::HirExpr* Place) const
    {
        if (Place == nullptr)
        {
            return std::nullopt;
        }
        if (Place->kind() == hir::HirExprKind::Conditional)
        {
            const auto* Conditional = static_cast<const hir::HirConditionalExpr*>(Place);
            if (const auto Origin = localBorrowOrigin(Conditional->ThenExpr))
            {
                return Origin;
            }
            return localBorrowOrigin(Conditional->ElseExpr);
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
        if (Value.isError() || Value.IsDivergent)
        {
            return Value.isError() ? nullptr : Value.expression();
        }
        const auto& Ref = Session.typeTable().get(RefType);
        if (!Ref.IsConstQual)
        {
            if (!Conv.checkMutableRefBinding(Value, Ref.ElementType, Active->Source, Span, true))
            {
                return nullptr;
            }
        }
        else if (Value.Type != Ref.ElementType)
        {
            Value = finalizeUntypedOrConvert(std::move(Value), Ref.ElementType, Span);
        }
        if (Value.isError() || Value.expression() == nullptr)
        {
            return nullptr;
        }
        const bool NeedsTemporary = Value.Category == hir::PlaceCategory::Rvalue || Value.expression()->category() == hir::PlaceCategory::Rvalue;
        if (Use == ReferenceUse::Return)
        {
            if (const auto Origin = NeedsTemporary ? std::optional{Value.expression()->span()} : localBorrowOrigin(Value.expression()))
            {
                const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::BorrowedHere, Active->Source, *Origin, {}}};
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDanglingDirectBorrow>(Active->Source, Span, Notes, "returned reference", "function exit"));
                return nullptr;
            }
        }
        if (NeedsTemporary)
        {
            // Keep initialization at this expression's evaluation point, including short-circuit arms.
            auto& Builder = *Active->Builder;
            const auto Kind = Use == ReferenceUse::Local ? hir::LocalSlotKind::ScopeTemporary : hir::LocalSlotKind::StmtTemporary;
            const auto Slot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = Kind, .Type = Ref.ElementType, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span, .DeclarationScope = Active->CurrentCleanup});
            const auto InitScope = Builder.pushCleanupScope(Active->CurrentCleanup);
            const hir::HirStmt* Init = Builder.buildSlotInit(Slot, Value.expression(), {}, Span);
            const auto* Block = Builder.buildBlock(InitScope, {&Init, 1U}, Span);
            const auto* Place = Builder.buildSlotRef(Slot, Ref.ElementType, hir::PlaceCategory::ConstPlace, Span);
            Value.Payload = Builder.buildStmtExpr(Block, Place, Span);
        }
        return Active->Builder->buildBindRef(Value.expression(), Ref.IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut, RefType, Span);
    }

    TypeChecker::StmtOutcome TypeChecker::checkLocalVarDecl(const frontend::ast::VarDecl& Decl, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& OutStmts)
    {
        const auto Start = OutStmts.size();
        bool Failed = false;
        const bool IsMutable = Decl.Mutability == frontend::ast::MutabilityKind::Var;
        const bool IsComptime = Decl.modifiers().IsComptime;
        const std::uint32_t StmtOrder = ++Session.nameResolver().scope(CurrentScope).CurrentOrder;

        std::uint64_t LocalAllowMask = 0U;
        if (!Decl.modifiers().Attributes.empty())
        {
            const std::uint64_t ErrorsBefore = Session.diagEmitter().hardErrorCount();
            const std::span<const AppliedAttribute> EvalAttrs = AttrResolver.evalDeclAttributes(InstantiatedDeclKey{}, CurrentScope, Decl.modifiers().Attributes, MetaTargetBit::LocalVar, AttributeScope::Local, false);
            if (Session.diagEmitter().hardErrorCount() > ErrorsBefore)
            {
                Failed = true;
            }
            LocalAllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
        }
        const AllowScopeGuard LocalLintGuard(Session.lintScopes(), LocalAllowMask);
        const std::uint64_t EffectiveAllowMask = Session.lintScopes().currentEffectiveMask();

        for (const frontend::ast::VarBinding& Binding : Decl.Bindings)
        {
            if (Binding.Target == nullptr || Binding.Target->isTuple())
            {
                unsupportedSyntax(Binding.Span, "tuple binding");
                Failed = true;
                continue;
            }
            const frontend::ast::BindingName* BName = Binding.Target->name();
            if (BName == nullptr)
            {
                unsupportedSyntax(Binding.Span, "binding target");
                Failed = true;
                continue;
            }
            const bool IsDiscard = BName->isDiscard();
            const core::Name VarName = BName->isIdentifier() ? BName->identifier() : core::NAME_None;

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
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUninitializedLocalReference>(Active->Source, Binding.Span, {}, NameStr));
                Failed = true;
                continue;
            }

            if (IsComptime && IsRefType)
            {
                unsupportedSyntax(Binding.Span, "compile-time reference binding");
                Failed = true;
                continue;
            }

            hir::TypeId FinalType = ExplicitType.value_or(hir::TypeId{});
            const hir::HirExpr* InitHir = nullptr;
            std::optional<hir::ConstValId> ComptimeVal;

            if (IsRefType)
            {
                const hir::SemType& RefInfo = Session.typeTable().get(*ExplicitType);
                CheckedExprResult InitRes = checkExpr(Binding.Init, CurrentScope, RefInfo.ElementType);
                InitHir = bindReference(std::move(InitRes), *ExplicitType, ReferenceUse::Local, Binding.Init->getSourceRange());
            }
            else if (Binding.Init)
            {
                CheckedExprResult Init;
                {
                    const ScopedComptimeMode ComptimeGuard(Active->IsComptimeOnly, IsComptime || Active->IsComptimeOnly);
                    Init = checkExpr(Binding.Init, CurrentScope, ExplicitType);
                    Init = finalizeUntypedOrConvert(std::move(Init), ExplicitType, Binding.Init->getSourceRange());
                }
                if (Init.isError() || (IsComptime && !requireConstant(Init, Binding.Init->getSourceRange(), "non-constant local initializer")))
                {
                    FinalType = Session.typeTable().builtinError();
                }
                else if (!ExplicitType && Init.Type == Session.typeTable().builtinVoid())
                {
                    if (IsDiscard)
                    {
                        if (!IsComptime)
                        {
                            OutStmts.push_back(Active->Builder->buildExprStmt(Init.expression(), {}, Binding.Span));
                        }
                        continue;
                    }
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidVoidTypePosition>(Active->Source, Binding.Span, {}, "local variable"));
                    FinalType = Session.typeTable().builtinError();
                }
                else
                {
                    FinalType = ExplicitType.value_or(Init.Type);
                    InitHir = Init.expression();
                    ComptimeVal = Init.ConstValue;
                }
            }
            else if (!FinalType.valid())
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, Binding.Span, {}, "<explicit type>", "<uninitialized binding without type>"));
                FinalType = Session.typeTable().builtinError();
            }

            if (!FinalType.valid() || (Binding.Init != nullptr && InitHir == nullptr))
            {
                FinalType = Session.typeTable().builtinError();
            }
            if (FinalType == Session.typeTable().builtinError() || (!IsComptime && !Layouts.computeLayout(FinalType, Active->Source, Binding.Span)))
            {
                Failed = true;
                FinalType = Session.typeTable().builtinError();
            }

            if (IsDiscard)
            {
                if (!IsComptime && InitHir != nullptr && FinalType != Session.typeTable().builtinError())
                {
                    const hir::LocalSlotId AnonSlot = Active->Builder->allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::LocalVar, .Type = FinalType, .Mutability = IsMutable ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = IsRefType ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = Binding.Span, .DeclarationScope = CurrentCleanup});
                    OutStmts.push_back(Active->Builder->buildSlotInit(AnonSlot, InitHir, {}, Binding.Span));
                }
                continue;
            }

            SemDeclHeader LocalHdr;
            LocalHdr.OwnerDef = Active->OwnerDef;
            LocalHdr.LexicalScope = CurrentScope;
            LocalHdr.Kind = SemDeclKind::LocalVar;
            LocalHdr.Name = VarName;
            LocalHdr.IsComptime = IsComptime;
            LocalHdr.Origin.Source = Active->Source;
            LocalHdr.Origin.Span = Binding.Span;
            const hir::DefId LocalDef = Session.allocateDefId(Active->OwnerModule, std::move(LocalHdr));

            SemVarDetail LocalVar;
            LocalVar.Type = FinalType;
            LocalVar.IsMutable = IsMutable;
            LocalVar.IsConst = !IsMutable;
            LocalVar.HasInitializer = Binding.Init != nullptr;
            Session.storeVarDetail(LocalDef, std::move(LocalVar));

            ScopeBindingEntry Entry;
            Entry.Def = LocalDef;
            Entry.VisibleFromOrder = StmtOrder;
            Entry.IsValueBinding = true;
            Entry.IsComptimeConst = IsComptime && !IsMutable;
            Entry.IsComptimeVar = IsComptime && IsMutable;
            if (!Session.nameResolver().declareSymbol(CurrentScope, VarName, Entry, Active->Source, BName->Span))
            {
                Failed = true;
                continue;
            }

            if (FinalType == Session.typeTable().builtinError())
            {
                continue;
            }
            if (IsComptime)
            {
                Active->ComptimeLocals.emplace(LocalDef, ComptimeLocal{ComptimeVal, Active->ControlDepth});
                continue;
            }
            const hir::LocalSlotId Slot = Active->Builder->allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::LocalVar, .Name = VarName, .Type = FinalType, .Mutability = IsMutable ? hir::Qualifier::Mut : hir::Qualifier::Const, .BindingKind = IsRefType ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value, .Span = Binding.Span, .DeclarationScope = CurrentCleanup, .AllowLintMask = EffectiveAllowMask});
            Active->LocalSlotsByDef[LocalDef] = Slot;
            if (!IsRefType)
            {
                Active->LocalBorrowOrigins.emplace(Slot, Binding.Span);
            }

            if (InitHir != nullptr)
            {
                OutStmts.push_back(Active->Builder->buildSlotInit(Slot, InitHir, {}, Binding.Span));
            }
        }
        if (Failed)
        {
            OutStmts.resize(Start);
            return StmtOutcome::Failed;
        }
        return OutStmts.size() == Start ? StmtOutcome::NoRuntimeEffect : StmtOutcome::Emitted;
    }

    CheckedExprResult TypeChecker::checkAssignmentValue(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope, hir::TypeId TargetType)
    {
        const auto BinaryOp = compoundAssignToBinaryOp(Stmt.Op);
        const bool IsShift = BinaryOp && binaryOpDomain(*BinaryOp) == BinaryOpDomain::Shift;
        auto Value = checkExpr(Stmt.Value, CurrentScope, IsShift ? std::nullopt : std::optional{TargetType});
        if (Value.isError())
        {
            return Value;
        }
        if (IsShift)
        {
            if (!checkShiftOperands(TargetType, Value, Stmt.OpSpan, Stmt.Value->getSourceRange()))
            {
                return CheckedExprResult::error(Session.typeTable().builtinError());
            }
            return Value;
        }
        if (BinaryOp && !checkArithmeticOperand(*BinaryOp, TargetType, Stmt.OpSpan))
        {
            return CheckedExprResult::error(Session.typeTable().builtinError());
        }
        return finalizeUntypedOrConvert(std::move(Value), TargetType, Stmt.Value->getSourceRange());
    }

    std::optional<TypeChecker::StmtOutcome> TypeChecker::tryAssignComptimeLocal(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope)
    {
        const auto* Target = Stmt.Target;
        while (Target && Target->getKind() == frontend::ast::ExprKind::Paren)
        {
            Target = frontend::ast::cast<frontend::ast::ParenExpr>(Target)->Inner;
        }
        if (!Target || Target->getKind() != frontend::ast::ExprKind::Identifier)
        {
            return std::nullopt;
        }
        const auto Name = frontend::ast::cast<frontend::ast::IdentifierExpr>(Target)->Name;
        const auto Order = Session.nameResolver().scope(CurrentScope).CurrentOrder;
        const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(CurrentScope, Name, {}, Order));
        if (!Lookup)
        {
            return StmtOutcome::Failed;
        }
        if (Lookup->Kind != LookupOutcomeKind::Decls || Lookup->Decls.size() != 1U)
        {
            return std::nullopt;
        }
        const auto Def = Lookup->Decls.front();
        const auto It = Active->ComptimeLocals.find(Def);
        if (It == Active->ComptimeLocals.end())
        {
            return std::nullopt;
        }
        auto& Local = It->second;
        const auto& Var = *Session.findVarDetail(Def);
        if (Local.ControlDepth != Active->ControlDepth || (!Var.IsMutable && Local.Value))
        {
            const auto Reason = Local.ControlDepth != Active->ControlDepth ? "cannot write an outer compile-time binding across a runtime control-flow boundary" : "compile-time constant is already initialized";
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Target->getSourceRange(), {}, Reason));
            return StmtOutcome::Failed;
        }
        const auto BinaryOp = compoundAssignToBinaryOp(Stmt.Op);
        if (BinaryOp && !Local.Value)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUseOfUninitializedVar>(Active->Source, Target->getSourceRange(), {}, std::string(core::NamePool::instance().text(Name))));
            return StmtOutcome::Failed;
        }
        const auto Type = Var.Type;
        CheckedExprResult Value;
        {
            const ScopedComptimeMode ComptimeGuard(Active->IsComptimeOnly, true);
            Value = checkAssignmentValue(Stmt, CurrentScope, Type);
        }
        if (Value.isError())
        {
            return StmtOutcome::Failed;
        }
        if (BinaryOp && Value.ConstValue)
        {
            Value.ConstValue = foldBinaryValues(Session, *BinaryOp, *Local.Value, *Value.ConstValue, Type, Stmt.OpSpan, Value.Trap);
        }
        if (!requireConstant(Value, Stmt.Value->getSourceRange(), "non-constant assignment to compile-time binding"))
        {
            return StmtOutcome::Failed;
        }
        Local.Value = Value.ConstValue;
        return StmtOutcome::NoRuntimeEffect;
    }

    const hir::HirStmt* TypeChecker::checkAssignStmt(const frontend::ast::AssignStmt& Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup)
    {
        static_cast<void>(CurrentCleanup);
        // Discard assignment `_ = expr`
        if (Stmt.Target != nullptr && Stmt.Target->getKind() == frontend::ast::ExprKind::Discard)
        {
            if (Stmt.Op != frontend::ast::AssignOpKind::Assign)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Stmt.getSourceRange(), {}, "cannot apply compound assignment to '_'"));
                return nullptr;
            }
            CheckedExprResult Rhs = checkExpr(Stmt.Value, CurrentScope, std::nullopt);
            Rhs = landUntypedToDefault(std::move(Rhs), Stmt.Value != nullptr ? Stmt.Value->getSourceRange() : Stmt.getSourceRange());
            if (Rhs.expression() != nullptr)
            {
                return Active->Builder->buildExprStmt(Rhs.expression(), {}, Stmt.getSourceRange());
            }
            return nullptr;
        }

        CheckedExprResult Target = checkExpr(Stmt.Target, CurrentScope, std::nullopt);
        if (Target.isError() || Target.expression() == nullptr)
        {
            static_cast<void>(checkExpr(Stmt.Value, CurrentScope, std::nullopt));
            return nullptr;
        }

        const bool IsDirectLocalSlot = Target.expression()->kind() == hir::HirExprKind::SlotRef;
        const bool AllowDelayedConstInit = IsDirectLocalSlot && Stmt.Op == frontend::ast::AssignOpKind::Assign && Target.Category == hir::PlaceCategory::ConstPlace;

        if (Target.Category != hir::PlaceCategory::MutablePlace && !AllowDelayedConstInit)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Active->Source, Stmt.Target->getSourceRange(), {}, "assignment target is not mutable"));
            return nullptr;
        }

        auto Value = checkAssignmentValue(Stmt, CurrentScope, Target.Type);
        if (Value.isError() || Value.expression() == nullptr)
        {
            return nullptr;
        }
        const auto BinaryOp = compoundAssignToBinaryOp(Stmt.Op);
        const std::optional<hir::HirBinaryOpKind> LoweredCompoundOp = BinaryOp.has_value() ? std::optional{mapBinaryOp(*BinaryOp)} : std::nullopt;
        return Active->Builder->buildAssign(hir::AssignmentMode::Undetermined, Target.expression(), Value.expression(), Value.Type, hir::AssignmentPlan{}, {}, Stmt.getSourceRange(), LoweredCompoundOp, Value.Category);
    }

    TypeChecker::StmtOutcome TypeChecker::appendStmt(const frontend::ast::Stmt* Stmt, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, std::vector<const hir::HirStmt*>& Output, const frontend::ast::DeclName* Label)
    {
        if (Stmt == nullptr)
        {
            return StmtOutcome::NoRuntimeEffect;
        }
        if (Stmt->getKind() == frontend::ast::StmtKind::Labeled)
        {
            const auto* Labeled = frontend::ast::cast<frontend::ast::LabeledStmt>(Stmt);
            return appendStmt(Labeled->Body, CurrentScope, CurrentCleanup, Output, &Labeled->Label);
        }
        const ScopedCleanup CleanupGuard(Active->CurrentCleanup, CurrentCleanup);
        if (Stmt->getKind() == frontend::ast::StmtKind::Decl)
        {
            // A declaration can legitimately emit zero or more slot initializers.
            const auto* Decl = frontend::ast::cast<frontend::ast::DeclStmt>(Stmt)->Declaration;
            if (Decl && Decl->getKind() == frontend::ast::DeclKind::Var)
            {
                return checkLocalVarDecl(*frontend::ast::cast<frontend::ast::VarDecl>(Decl), CurrentScope, CurrentCleanup, Output);
            }
            unsupportedSyntax(Stmt->getSourceRange(), "local declaration");
            return StmtOutcome::Failed;
        }
        if (Stmt->getKind() == frontend::ast::StmtKind::Assign && !Active->ComptimeLocals.empty())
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
        if (!pushLabelTarget(LabelTargetKind::RuntimeLoop, LoopId, CurrentCleanup, LoopId, CurrentCleanup, Label, W.getSourceRange()))
        {
            return nullptr;
        }
        const ScopedLabelFrame LabelGuard(Active->Labels);

        const hir::TypeId BoolTy = Session.typeTable().builtinBool();
        CheckedExprResult Cond = checkExpr(W.Condition, CurrentScope, BoolTy);
        Cond = finalizeUntypedOrConvert(std::move(Cond), BoolTy, W.Condition->getSourceRange());
        const hir::HirExpr* CondHir = Cond.expression() != nullptr ? Cond.expression() : Active->Builder->buildConstVal(Session.constValPool().intern(ComptimeValue::makeBool(BoolTy, false)), BoolTy, hir::PlaceCategory::Rvalue, W.getSourceRange());
        const hir::HirBlockStmt* BodyHir = checkBlockStmt(W.Body, CurrentScope, CurrentCleanup, true, 0U, hir::CleanupScopeFlags::LoopBody);
        return Active->Builder->buildWhile(CurrentCleanup, CondHir, {}, isLiteralBoolTrue(W.Condition), BodyHir, LoopId, W.getSourceRange());
    }

    const hir::HirStmt* TypeChecker::lowerDoWhileStmt(const frontend::ast::DoWhileStmt& DW, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        const std::uint32_t LoopId = Active->NextTargetId++;
        if (!pushLabelTarget(LabelTargetKind::RuntimeLoop, LoopId, CurrentCleanup, LoopId, CurrentCleanup, Label, DW.getSourceRange()))
        {
            return nullptr;
        }
        const ScopedLabelFrame LabelGuard(Active->Labels);

        const hir::HirBlockStmt* BodyHir = checkBlockStmt(DW.Body, CurrentScope, CurrentCleanup, true, 0U, hir::CleanupScopeFlags::LoopBody);
        const hir::TypeId BoolTy = Session.typeTable().builtinBool();
        CheckedExprResult Cond = checkExpr(DW.Condition, CurrentScope, BoolTy);
        Cond = finalizeUntypedOrConvert(std::move(Cond), BoolTy, DW.Condition->getSourceRange());
        const hir::HirExpr* CondHir = Cond.expression() != nullptr ? Cond.expression() : Active->Builder->buildConstVal(Session.constValPool().intern(ComptimeValue::makeBool(BoolTy, false)), BoolTy, hir::PlaceCategory::Rvalue, DW.getSourceRange());
        return Active->Builder->buildDoWhile(CurrentCleanup, BodyHir, CondHir, {}, isLiteralBoolTrue(DW.Condition), LoopId, DW.getSourceRange());
    }

    const hir::HirStmt* TypeChecker::lowerForStmt(const frontend::ast::ForStmt& F, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        const frontend::ast::ForClassicHeader* Classic = F.Header.classic();
        if (Classic == nullptr)
        {
            unsupportedSyntax(F.getSourceRange(), "for-in");
            return nullptr;
        }
        const std::uint32_t LoopId = Active->NextTargetId++;
        const ScopeId InitScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::HeaderInit, Active->OwnerDef);
        const hir::CleanupScopeId InitCleanup = Active->Builder->pushCleanupScope(CurrentCleanup);
        const ScopedCleanup CleanupGuard(Active->CurrentCleanup, InitCleanup);

        auto InitStmts = checkHeaderInit(Classic->Init, InitScope, InitCleanup);
        const hir::HirExpr* CondHir = nullptr;
        bool CondLiteralTrue = Classic->Condition == nullptr;
        if (Classic->Condition != nullptr)
        {
            const hir::TypeId BoolTy = Session.typeTable().builtinBool();
            CheckedExprResult Cond = checkExpr(Classic->Condition, InitScope, BoolTy);
            Cond = finalizeUntypedOrConvert(std::move(Cond), BoolTy, Classic->Condition->getSourceRange());
            CondHir = Cond.expression();
            CondLiteralTrue = isLiteralBoolTrue(Classic->Condition);
        }

        const hir::HirBlockStmt* BodyHir = nullptr;
        {
            if (!pushLabelTarget(LabelTargetKind::RuntimeLoop, LoopId, InitCleanup, LoopId, InitCleanup, Label, F.getSourceRange()))
            {
                return nullptr;
            }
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

        return Active->Builder->buildForClassic(InitCleanup, InitStmts, CondHir, {}, CondLiteralTrue, BodyHir, StepBlock, LoopId, F.getSourceRange());
    }

    const hir::HirStmt* TypeChecker::lowerSwitchStmt(const frontend::ast::SwitchStmt& Sw, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup, const frontend::ast::DeclName* Label)
    {
        const std::uint32_t SwId = Active->NextTargetId++;
        const ScopeId InitScope = Session.nameResolver().createScope(CurrentScope, Active->OwnerModule, ScopeKind::HeaderInit, Active->OwnerDef);
        const hir::CleanupScopeId InitCleanup = Active->Builder->pushCleanupScope(CurrentCleanup);
        const ScopedCleanup CleanupGuard(Active->CurrentCleanup, InitCleanup);

        auto InitStmts = checkHeaderInit(Sw.Header.Init, InitScope, InitCleanup);
        CheckedExprResult Scrutinee = checkExpr(Sw.Header.Condition, InitScope, std::nullopt);
        Scrutinee = landUntypedToDefault(std::move(Scrutinee), Sw.Header.Condition != nullptr ? Sw.Header.Condition->getSourceRange() : Sw.getSourceRange());
        const hir::CleanupScopeId ScrutineeCleanup = Active->Builder->pushCleanupScope(InitCleanup);

        const CheckedSwitchResult SwRes = Switches.checkSwitchArms(Scrutinee.Type, Sw.Arms, Active->Source, Sw.getSourceRange(), [&](const frontend::ast::Expr* CaseExpr, hir::TypeId ExpectedTy) -> std::optional<hir::ConstValId>
                                                                   {
                                                                       return evalConstantExpr(CaseExpr, ExpectedTy, InitScope, Active->Source, true);
                                                                   });
        if (!SwRes.Succeeded)
        {
            return nullptr;
        }

        if (!pushLabelTarget(LabelTargetKind::RuntimeSwitch, SwId, ScrutineeCleanup, 0U, {}, Label, Sw.getSourceRange()))
        {
            return nullptr;
        }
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
        if (Active->InDeferBody)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaControlFlowCrossesBoundary>(Active->Source, Ret.getSourceRange(), {}, "return"));
            return nullptr;
        }
        if (Active->ReturnType == Session.typeTable().builtinVoid())
        {
            const hir::HirExpr* ReturnValue = nullptr;
            if (Ret.Value != nullptr)
            {
                CheckedExprResult Val = checkExpr(Ret.Value, CurrentScope, std::nullopt);
                if (Val.isError())
                {
                    return nullptr;
                }
                if (!Val.IsDivergent && Val.Type != Session.typeTable().builtinVoid())
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, Ret.Value->getSourceRange(), {}, "void", sema::formatTypeName(Session, Val.Type)));
                    return nullptr;
                }
                ReturnValue = Val.expression();
            }
            return Active->Builder->buildReturn(CurrentCleanup, ReturnValue, {}, Ret.getSourceRange());
        }

        if (Ret.Value == nullptr)
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaTypeMismatch>(Active->Source, Ret.getSourceRange(), {}, sema::formatTypeName(Session, Active->ReturnType), "void"));
            return Active->Builder->buildReturn(CurrentCleanup, nullptr, {}, Ret.getSourceRange());
        }

        const hir::SemType& RetTypeInfo = Session.typeTable().get(Active->ReturnType);
        if (RetTypeInfo.Kind == hir::SemTypeKind::Reference)
        {
            CheckedExprResult Val = checkExpr(Ret.Value, CurrentScope, RetTypeInfo.ElementType);
            const auto* Ref = bindReference(std::move(Val), Active->ReturnType, ReferenceUse::Return, Ret.Value->getSourceRange());
            if (Ref == nullptr)
            {
                return nullptr;
            }
            return Active->Builder->buildReturn(CurrentCleanup, Ref, {}, Ret.getSourceRange());
        }

        CheckedExprResult Val = checkExpr(Ret.Value, CurrentScope, Active->ReturnType);
        Val = finalizeUntypedOrConvert(std::move(Val), Active->ReturnType, Ret.Value->getSourceRange());
        if (Val.isError() || Val.expression() == nullptr)
        {
            return nullptr;
        }
        return Active->Builder->buildReturn(CurrentCleanup, Val.expression(), {}, Ret.getSourceRange());
    }

    const hir::HirStmt* TypeChecker::lowerJumpStmt(const frontend::ast::Stmt& Stmt, hir::CleanupScopeId CurrentCleanup)
    {
        const bool IsContinue = Stmt.getKind() == frontend::ast::StmtKind::Continue;
        const frontend::ast::DeclName& JumpLabel = IsContinue ? frontend::ast::cast<frontend::ast::ContinueStmt>(&Stmt)->Label : frontend::ast::cast<frontend::ast::BreakStmt>(&Stmt)->Label;
        const core::Name OptName = JumpLabel.isIdentifier() ? JumpLabel.identifier() : core::NAME_None;
        const auto Target = Session.diagEmitter().unwrapOrEmitError(Active->Labels.resolveBreakOrContinue(false, IsContinue, OptName, {}, Active->Source, Stmt.getSourceRange(), Session.hygieneTable()));
        if (!Target)
        {
            return nullptr;
        }
        const hir::CleanupScopeId DestScope = IsContinue ? (*Target)->ContinueCleanupScope : (*Target)->TargetCleanupScope;
        const std::uint32_t DestId = IsContinue ? (*Target)->ContinueLoopOrSwitchId : (*Target)->LoopOrSwitchId;
        return Active->Builder->buildJump(IsContinue ? hir::JumpKind::Continue : hir::JumpKind::Break, CurrentCleanup, DestScope, DestId, Stmt.getSourceRange());
    }

    const hir::HirStmt* TypeChecker::lowerDeferStmt(const frontend::ast::DeferStmt& Def, ScopeId CurrentScope, hir::CleanupScopeId CurrentCleanup)
    {
        const hir::CleanupScopeId DeferScope = Active->Builder->pushCleanupScope(CurrentCleanup, hir::CleanupScopeFlags::DeferBoundary);
        const hir::HirBlockStmt* DeferBody = nullptr;
        {
            struct RestoreDeferFlag
            {
                    bool& Slot;
                    bool Previous;
                    ~RestoreDeferFlag()
                    {
                        Slot = Previous;
                    }
            };
            const RestoreDeferFlag FlagGuard{Active->InDeferBody, Active->InDeferBody};
            Active->InDeferBody = true;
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
                if (Res.expression() != nullptr)
                {
                    return Active->Builder->buildExprStmt(Res.expression(), {}, ExprSt->getSourceRange());
                }
                return nullptr;
            }

        case frontend::ast::StmtKind::Assign:
            return checkAssignStmt(*frontend::ast::cast<frontend::ast::AssignStmt>(Stmt), CurrentScope, CurrentCleanup);

        case frontend::ast::StmtKind::If:
            {
                const ScopedControlBoundary Boundary(Active->ControlDepth);
                const auto* IfSt = frontend::ast::cast<frontend::ast::IfStmt>(Stmt);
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
