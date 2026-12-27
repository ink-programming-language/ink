#include "ink/sema/check/type_checker.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/arg_binder.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "iteration_methods.h"
#include "type_checker_diagnostics.h"

#include <algorithm>
#include <vector>

namespace ink::sema
{
    void TypeChecker::registerSlotDrop(hir::LocalSlotId Slot, hir::TypeId Type, hir::CleanupScopeId Scope, core::SourceRange Span)
    {
        INK_RETURN_IF(hir::hasTypeFlag(Session.typeTable().get(Type).Flags, hir::TypeFlags::HasTrivialDrop));
        // The registration is lexical. The flag represents runtime ownership
        // on early return, after move, and on each re-entry into the scope.
        const auto Flag = Active->Builder->allocateDropFlagForSlot(Slot);
        Active->Builder->registerCleanupAction(Scope, {.Kind = hir::CleanupActionKind::DropSlotIfFlagged, .TargetSlot = Slot, .ConditionFlag = Flag, .Source = Active->Source, .Span = Span, .Origin = Active->Builder->currentOrigin()});
    }

    CheckedExprResult::OverloadSet TypeChecker::lookupInstanceMethods(const CheckedExprResult& Base, core::Name Name, core::SourceRange Span)
    {
        return lookupMethods(Base, Name, Span, false);
    }

    CheckedExprResult::OverloadSet TypeChecker::lookupMethods(const CheckedExprResult& Base, core::Name Name, core::SourceRange Span, bool Static)
    {
        const auto& Table = Session.typeTable();
        const auto Host = Table.get(Base.Type).NominalDef;
        if (!Static && Table.isGeneratorInstance(Base.Type, hir::GeneratorKind::Async))
        {
            const auto Next = Session.wellKnownItems().tryGet(WellKnownItemKind::AsyncGeneratorNext);
            const auto* Header = Next ? Session.findLoadedDeclHeader(*Next) : nullptr;
            if (Header && Header->OwnerDef == Host && Header->Name == Name)
            {
                return {*Next};
            }
        }
        if (!Static && Session.wellKnownItems().identify(Host) == WellKnownItemKind::OptionalType)
        {
            const auto Iteration = findIterationMethods(Session, Base.Type, Active->Source, Span);
            for (const auto Method : {Iteration.HasValue, Iteration.Take})
            {
                if (Method.valid() && Session.findLoadedDeclHeader(Method.MethodDef)->Name == Name)
                {
                    return {Method.MethodDef};
                }
            }
        }
        const auto* Members = Session.findExpandedContainer(Host, nullptr);
        INK_RETURN_IF(!Members, {});
        const auto& Symbols = Session.nameResolver().scope(Members->ContainerScope).Symbols;
        const auto Methods = Symbols.find(Name);
        const ModuleId OwnerModule{Host.ModuleIndex};
        const auto* Module = Session.getModule(OwnerModule);
        INK_RETURN_IF(!Module, {});
        auto& Engine = Session.queryEngine();
        Engine.recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Base.Type), Active->Source, Span);
        LookupProbe Probe{std::string(Module->canonicalPath()), Name, LookupProbeKind::Name, Methods != Symbols.end()};
        if (!Probe.Found)
        {
            Engine.recordLookupProbe(std::move(Probe));
            Engine.recordNegativeNameProbe(OwnerModule, Name, Active->Source, Span);
            return {};
        }
        VisibilityAccessContext Access{.FromModule = Active->OwnerModule};
        if (const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef))
        {
            Access.AccessHostType = Table.findNominal(Owner->OwnerDef).value_or(hir::TypeId{});
        }
        VisibilityChecker Visibility(Session);
        CheckedExprResult::OverloadSet Candidates;
        // Record the pre-visibility set. Changing a hidden declaration or an
        // unsuccessful overload still invalidates the selected path.
        Probe.PendingDeclarations.reserve(Methods->second.size());
        for (const auto& Entry : Methods->second)
        {
            auto& Observed = Probe.PendingDeclarations.emplace_back();
            Observed.Def = Entry.Def;
            const auto* Method = Session.findLoadedDeclHeader(Entry.Def);
            if (!Method)
            {
                continue;
            }
            const auto Buffer = Session.context().sourceManager().findSource(Method->Origin.Source);
            if (Buffer && Method->AstDecl)
            {
                const auto Text = core::sourceTextInRange(Buffer->text(), Method->AstDecl->getSourceRange());
                if (!Text.empty())
                {
                    Observed.ContentVersion = TypeKeyEncoder::computeFnv1a64({reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()});
                }
            }
            if (Method->Kind == SemDeclKind::Method && Method->IsStatic == Static && !Method->IsTemplate && Visibility.canAccess(Entry.Def, Access))
            {
                const auto* Detail = Session.readFunctionSignature(Entry.Def, Active->Source, Span);
                if (Detail && (!Detail->Signature.ReceiverIsMutRef || Base.Category == hir::PlaceCategory::MutablePlace))
                {
                    Candidates.push_back(Entry.Def);
                }
            }
        }
        Engine.recordLookupProbe(std::move(Probe));
        return Candidates;
    }

    CheckedExprResult TypeChecker::checkFieldOrMethod(CheckedExprResult Base, const frontend::ast::MemberAccessExpr& Expr, ExprUse Use)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        INK_RETURN_IF(Base.isError(), Err);
        const auto Name = Expr.Member.isIdentifier() ? Expr.Member.identifier() : core::NAME_None;
        const auto Text = core::NamePool::instance().text(Name);
        const auto Span = Expr.getSourceRange();
        const auto Missing = [&]()
        {
            return errorExpr<core::DiagnosticKind::SemaMemberNotFound>(Span, formatTypeName(Session, Base.Type), Text);
        };
        INK_RETURN_IF(!Base.expression() || !Base.Type.valid(), Missing());
        const auto& Table = Session.typeTable();
        if (Expr.AccessKind == frontend::ast::MemberAccessKind::Arrow)
        {
            const auto& Ptr = Table.get(Base.Type);
            if (Session.layoutTable().findNominalInfo(Base.Type))
            {
                Base = checkUnaryProtocol(frontend::ast::UnaryOpKind::Deref, Base, Expr.Base->getSourceRange());
                INK_RETURN_IF(Base.isError(), Err);
            }
            else
            {
                INK_RETURN_IF(Ptr.Kind != hir::SemTypeKind::Pointer, Missing());
                Base.Type = Ptr.ElementType;
                Base.Category = Ptr.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
                Base.Payload = Active->Builder->buildDeref(Base.expression(), Base.Type, Base.Category, Expr.Base->getSourceRange());
            }
        }
        INK_RETURN_IF(Expr.AccessKind == frontend::ast::MemberAccessKind::QuestionDot, Missing());
        if (Use == ExprUse::Callee)
        {
            using Method = CheckedExprResult::PointerMethod;
            if (Table.get(Base.Type).Kind == hir::SemTypeKind::Pointer && (Text == "addr" || Text == "add"))
            {
                return {.Type = Base.Type, .Payload = Text == "addr" ? Method::Addr : Method::Add, .Receiver = Base.expression()};
            }
            if (Base.Type == Table.builtinMetaType() && Base.ConstValue && Text == "fromAddr")
            {
                const auto Pointer = Session.constValPool().get(*Base.ConstValue).metaTypeValue();
                INK_RETURN_IF(Table.get(Pointer).Kind == hir::SemTypeKind::Pointer, (CheckedExprResult{.Type = Pointer, .Payload = Method::FromAddr}));
            }
        }
        // Explicit destruction is a language operation even for scalars.
        // Keep the place intact so flow and codegen observe the same object.
        if (Text == protocolName(ProtocolMethod::Deinit) && Use == ExprUse::Callee)
        {
            INK_RETURN_IF(Base.Category != hir::PlaceCategory::MutablePlace, errorExpr<core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow>(Span, "explicit destruction requires a mutable place"));
            INK_RETURN_IF(Base.expression()->isUnalignedPacked(), errorExpr<core::DiagnosticKind::SemaPackedUnalignedAccessForbidden>(Span, Text, "explicit destruction requires natural alignment"));
            CheckedExprResult Result;
            Result.Type = Table.builtinVoid();
            Result.Payload = Active->Builder->buildExplicitDeinit(Base.expression(), Span);
            return Result;
        }
        const auto* Info = Session.layoutTable().findNominalInfo(Base.Type);
        INK_RETURN_IF(!Info, Missing());
        Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Base.Type), Active->Source, Span);
        const auto Field = std::ranges::find(Info->Fields, Name, &hir::FieldMeta::Name);
        VisibilityAccessContext Access{.FromModule = Active->OwnerModule};
        if (const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef))
        {
            Access.AccessHostType = Table.findNominal(Owner->OwnerDef).value_or(hir::TypeId{});
        }
        VisibilityChecker Visibility(Session);
        if (Field == Info->Fields.end())
        {
            if (Info->MoveAssign.valid())
            {
                const auto* Method = Session.findLoadedDeclHeader(Info->MoveAssign.MethodDef);
                INK_RETURN_IF(Method && Method->Name == Name, errorExpr<core::DiagnosticKind::SemaExplicitMoveAssignCall>(Expr.Member.Span));
            }
            if (Info->CopyAssign.valid() && hir::hasTypeFlag(Table.get(Base.Type).Flags, hir::TypeFlags::IsNonMovable))
            {
                const auto* Method = Session.findLoadedDeclHeader(Info->CopyAssign.MethodDef);
                INK_RETURN_IF(Method && Method->Name == Name, errorExpr<core::DiagnosticKind::SemaNotCopyAssignable>(Expr.Member.Span, formatTypeName(Session, Base.Type)));
            }
            INK_RETURN_IF(Use != ExprUse::Callee, Missing());
            auto Candidates = lookupInstanceMethods(Base, Name, Span);
            INK_RETURN_IF(Candidates.empty(), Missing());
            CheckedExprResult Method;
            Method.Payload = std::move(Candidates);
            Method.Receiver = Base.expression();
            return Method;
        }
        INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(Field->FieldDef, Access, Active->Source, Expr.Member.Span), Err);
        const auto Index = static_cast<std::uint32_t>(Field - Info->Fields.begin());
        const auto* Layout = Layouts.computeLayout(Base.Type, Active->Source, Span);
        INK_RETURN_IF(!Layout || Index >= Layout->Fields.size(), Err);
        const auto* Storage = Session.findComputedLayout(Field->FieldType);
        const bool Packed = Storage && Storage->ByteAlign > 1U && (Base.expression()->isUnalignedPacked() || Layout->Fields[Index].EffectiveAlign < Storage->ByteAlign);
        INK_RETURN_IF(Packed && !Field->IsRef && Use == ExprUse::AddressOf, errorExpr<core::DiagnosticKind::SemaPackedUnalignedAccessForbidden>(Span, Text, "taking the address requires natural alignment"));
        CheckedExprResult Out;
        Out.Type = Field->FieldType;
        Out.Category = Base.Category;
        if (Field->IsConst || (Base.Category == hir::PlaceCategory::ConstPlace && !Field->IsMutableAttr))
        {
            Out.Category = hir::PlaceCategory::ConstPlace;
        }
        else if (Field->IsMutableAttr)
        {
            Out.Category = hir::PlaceCategory::MutablePlace;
        }
        Out.Payload = Active->Builder->buildFieldAccess(Base.expression(), Index, Out.Type, Out.Category, Packed ? hir::PackedAccess::UnalignedPacked : hir::PackedAccess::Aligned, Span);
        if (Field->IsRef)
        {
            const auto& Ref = Table.get(Out.Type);
            Out.Type = Ref.ElementType;
            Out.Category = Ref.IsConstQual ? hir::PlaceCategory::ConstPlace : hir::PlaceCategory::MutablePlace;
            Out.Payload = Active->Builder->buildDeref(Out.expression(), Out.Type, Out.Category, Span);
        }
        else if (Base.ConstValue)
        {
            const auto& Constant = Session.constValPool().get(*Base.ConstValue);
            if (Constant.Kind == ComptimeValueKind::Aggregate && Index < Constant.Elements.size())
            {
                Out.ConstValue = Session.constValPool().intern(Constant.Elements[Index]);
            }
            else if (Constant.Kind == ComptimeValueKind::Union)
            {
                if (Index == Constant.ActiveUnionFieldIndex && Constant.Elements.size() == 1U)
                {
                    Out.ConstValue = Session.constValPool().intern(Constant.Elements.front());
                }
                else if (Active->IsComptimeOnly && !(Active->Progress && Active->Progress->TypeOnly))
                {
                    return errorExpr<core::DiagnosticKind::SemaComptimeInactiveUnionField>(Expr.Member.Span, Text);
                }
            }
        }
        return Out;
    }

    const hir::HirExpr* TypeChecker::initializeOwnedValue(const CheckedExprResult& Value, core::SourceRange Span)
    {
        const auto* Source = Value.expression();
        INK_RETURN_IF(!Source, nullptr);
        if (Value.RedundantMove && Source->kind() == hir::HirExprKind::Call && Source->type() == Value.Type)
        {
            Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnRedundantMove>(Active->Source, *Value.RedundantMove);
        }
        if (!Active->IsComptimeOnly && (Source->kind() == hir::HirExprKind::FieldAccess || Source->kind() == hir::HirExprKind::TupleElement || Source->kind() == hir::HirExprKind::ArrayOrSliceIndex))
        {
            const auto* Result = initializeProjection(Source, Span);
            INK_RETURN_IF(Result != Source, Result);
        }
        INK_RETURN_IF(Value.Category == hir::PlaceCategory::Rvalue, Source);
        const auto& Type = Session.typeTable().get(Value.Type);
        INK_RETURN_IF(hir::hasTypeFlag(Type.Flags, hir::TypeFlags::IsUnmanaged) || Active->IsComptimeOnly, Source);
        if (!isCopyConstructible(Value.Type, Span))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaNotCopyConstructible>(Active->Source, Span, formatTypeName(Session, Value.Type));
            return nullptr;
        }
        const auto* Info = Session.layoutTable().findNominalInfo(Value.Type);
        hir::ConstructPlan Plan{.InitKind = hir::ConstructInitKind::SynthesizedMemberwiseCopy, .ConstructedType = Value.Type};
        if (Info && Info->CopyCtor.valid())
        {
            Plan.InitKind = hir::ConstructInitKind::UserCopyCtorCall;
            Plan.SelectedCtorOrCopy = Info->CopyCtor;
        }
        constexpr std::uint32_t First = 0U;
        return Active->Builder->buildConstruct(Plan, {}, {&Source, 1U}, {&First, 1U}, Span);
    }

    CheckedExprResult TypeChecker::evaluateFieldDefault(const SemDeclHeader& Header, const SemVarDetail& Detail)
    {
        const ScopedSourceAndModule Source(*Active, Header.Origin.Source, ModuleId{Header.Def.ModuleIndex}, registerDeclOrigin(Header));
        const ScopedValue Owner(Active->OwnerDef, Header.Def);
        const ScopedValue HideReceiver(Active->ReceiverSlot, hir::LocalSlotId{});
        const ScopedValue HideReceiverType(Active->ReceiverType, hir::TypeId{});
        const ScopedValue NoSuspend(Active->Coroutine, std::optional<hir::HirCoroutineInfo>{});
        const auto& Type = Session.typeTable().get(Detail.Type);
        const auto Span = Detail.DefaultExprAst->getSourceRange();
        const bool Ref = Type.Kind == hir::SemTypeKind::Reference;
        auto Value = checkExpr(Detail.DefaultExprAst, Detail.DefinitionScope, Ref ? Type.ElementType : Detail.Type, ExprUse::Argument);
        INK_RETURN_IF(Value.isError(), Value);
        if (Ref)
        {
            CheckedExprResult Bound;
            Bound.Type = Detail.Type;
            Bound.Payload = bindReference(std::move(Value), Detail.Type, ReferenceUse::Argument, Span);
            return Bound;
        }
        Value = finalizeUntypedOrConvert(std::move(Value), Detail.Type, Span);
        INK_RETURN_IF(Value.isError(), Value);
        Value.Payload = initializeOwnedValue(Value, Span);
        Value.Category = hir::PlaceCategory::Rvalue;
        return Value;
    }

    bool TypeChecker::checkFieldDefault(hir::DefId FieldDef)
    {
        const auto* Detail = Session.findVarDetail(FieldDef);
        INK_RETURN_IF(!Detail || !Detail->DefaultExprAst, true);
        const auto* Header = Session.findLoadedDeclHeader(FieldDef);
        INK_RETURN_IF(!Header || !Detail->Type.valid() || Detail->Type == Session.typeTable().builtinError(), false);
        // A field has one default. Its own declaration, not the constructor,
        // identifies both the cached check and any recursive use.
        const auto Evaluate = [&]()
        {
            return evaluateFieldDefault(*Header, *Detail).expression();
        };
        const bool Comptime = hir::hasTypeFlag(Session.typeTable().get(Detail->Type).Flags, hir::TypeFlags::IsComptimeOnly);
        return checkDefaultInDraft(*Header, 0U, Detail->DefaultExprAst->getSourceRange(), {.Signature = {.ReturnType = Session.typeTable().builtinVoid()}, .IsComptimeOnly = Comptime}, Evaluate);
    }

    CheckedExprResult TypeChecker::replayFieldDefault(hir::DefId FieldDef)
    {
        INK_RETURN_IF(!checkFieldDefault(FieldDef), CheckedExprResult::error(Session.typeTable().builtinError()));
        // Replay in the caller's builder: declaration drafts cannot supply local slots.
        const LintSnapshotGuard Replay(Session.lintScopes(), Session.context().lintRegistry().allActiveBitsMask());
        return evaluateFieldDefault(*Session.findLoadedDeclHeader(FieldDef), *Session.findVarDetail(FieldDef));
    }

    bool TypeChecker::emitFieldDefaults(std::vector<const hir::HirStmt*>& Statements)
    {
        const auto Type = Session.typeTable().get(Active->ReceiverType).ElementType;
        const auto* Info = Session.layoutTable().findNominalInfo(Type);
        INK_RETURN_IF(!Info, false);
        for (std::uint32_t I = 0; I < Info->Fields.size(); ++I)
        {
            const auto& Field = Info->Fields[I];
            const auto* Detail = Session.findVarDetail(Field.FieldDef);
            if (!Detail || !Detail->DefaultExprAst)
            {
                continue;
            }
            const auto* Syntax = Detail->DefaultExprAst;
            const auto Span = Syntax->getSourceRange();
            const auto* Slot = Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, hir::PlaceCategory::ConstPlace, Span);
            const auto* Self = Active->Builder->buildDeref(Slot, Type, hir::PlaceCategory::MutablePlace, Span);
            const auto* Target = Active->Builder->buildFieldAccess(Self, I, Field.FieldType, hir::PlaceCategory::MutablePlace, hir::PackedAccess::Aligned, Span);
            const auto* Initializer = replayFieldDefault(Field.FieldDef).expression();
            INK_RETURN_IF(!Initializer, false);
            Statements.push_back(Active->Builder->buildAssign(hir::AssignmentMode::Undetermined, Target, Initializer, Field.FieldType, {}, {}, Span));
        }
        return true;
    }

    CheckedExprResult TypeChecker::checkAggregateConstruction(hir::TypeId Type, std::span<const frontend::ast::Argument> Args, ScopeId Scope, core::SourceRange Span, bool Delegated, const NewDestination* New)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const auto* Info = Session.layoutTable().findNominalInfo(Type);
        const auto* Owner = Session.findLoadedDeclHeader(Session.typeTable().get(Type).NominalDef);
        INK_RETURN_IF(!Info || !Owner || (Owner->Kind != SemDeclKind::Struct && Owner->Kind != SemDeclKind::Union), errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Span, formatTypeName(Session, Type), "constructed"));
        Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Type), Active->Source, Span);
        const auto Name = core::NamePool::instance().text(Owner->Name);
        hir::ConstructPlan Plan{.ConstructedType = Type, .InitHooksToRun = Info->CompleteInitHookChain};
        std::vector<const hir::HirExpr*> Values;
        std::vector<std::uint32_t> Map;
        std::vector<std::optional<hir::ConstValId>> Constants;
        VisibilityAccessContext Access{.FromModule = Active->OwnerModule};
        if (const auto* Context = Session.findLoadedDeclHeader(Active->OwnerDef))
        {
            Access.AccessHostType = Session.typeTable().findNominal(Context->OwnerDef).value_or(hir::TypeId{});
        }
        VisibilityChecker Visibility(Session);
        std::optional<CheckedExprResult> Single;
        if (!Delegated && Args.size() == 1U && !Args.front().Label && !Args.front().IsPackExpansion && !(Info->HasUserConstructor && isAggregateLiteral(Args.front().Value)))
        {
            // A single same-type operand takes precedence over all ordinary
            // constructors. Keep the independently checked place, including
            // its source identity, for the eventual argument binding.
            std::optional<hir::TypeId> Expected;
            if (!Info->HasUserConstructor && Owner->Kind != SemDeclKind::Union)
            {
                for (const auto& Field : Info->Fields)
                {
                    const auto* Detail = Session.findVarDetail(Field.FieldDef);
                    if (!Field.IsConst || !Detail || !Detail->HasInitializer)
                    {
                        Expected = Field.IsRef ? Session.typeTable().get(Field.FieldType).ElementType : Field.FieldType;
                        break;
                    }
                }
            }
            Single = checkExpr(Args.front().Value, Scope, Expected, ExprUse::Argument);
            INK_RETURN_IF(Single->isError(), Err);
            if (Single->Type == Type && Single->expression())
            {
                Plan.InitKind = hir::ConstructInitKind::DirectValueInit;
                Plan.InitHooksToRun = {};
                if (Single->Category != hir::PlaceCategory::Rvalue)
                {
                    INK_RETURN_IF(!isCopyConstructible(Type, Span), errorExpr<core::DiagnosticKind::SemaNotCopyConstructible>(Span, formatTypeName(Session, Type)));
                    Plan.InitKind = Info->CopyCtor.valid() ? hir::ConstructInitKind::UserCopyCtorCall : hir::ConstructInitKind::SynthesizedMemberwiseCopy;
                    Plan.SelectedCtorOrCopy = Info->CopyCtor;
                }
                Values.push_back(Single->expression());
                Map.push_back(0U);
                INK_RETURN_IF(New, buildNewResult(*New, Plan, Values, Map, Span));
                CheckedExprResult Out;
                Out.Type = Type;
                Out.Payload = Active->Builder->buildConstruct(Plan, {}, Values, Map, Span);
                if (!Plan.SelectedCtorOrCopy.valid() && Plan.InitHooksToRun.empty())
                {
                    Out.ConstValue = Single->ConstValue;
                }
                return Out;
            }
        }
        if (Info->HasUserConstructor)
        {
            const auto* Body = Session.findExpandedContainer(Owner->Def, nullptr);
            INK_RETURN_IF(!Body, Err);
            std::vector<hir::DefId> Candidates;
            for (auto Def : Body->OrderedDecls)
            {
                const auto* Member = Session.findLoadedDeclHeader(Def);
                if (Member && Member->Kind == SemDeclKind::Constructor && !Member->IsTemplate && Visibility.canAccess(Member->Def, Access))
                {
                    Candidates.push_back(Def);
                }
            }
            BoundCall Call;
            INK_RETURN_IF(!bindCallArguments(Call, Name, Candidates, Args, Scope, Span, nullptr, nullptr, std::move(Single)), Err);
            Plan.InitKind = hir::ConstructInitKind::UserConstructorCall;
            Plan.SelectedCtorOrCopy = {Call.Desc.directTarget()->Callee};
            Map = std::move(Call.ParamMap);
            Values = std::move(Call.Arguments);
        }
        else
        {
            const bool Union = Owner->Kind == SemDeclKind::Union;
            std::vector<ParamBindSpec> Params;
            std::vector<std::uint32_t> ParamFields;
            std::vector<std::uint32_t> ConstDefaults;
            for (std::uint32_t I = 0; I < Info->Fields.size(); ++I)
            {
                const auto& Field = Info->Fields[I];
                const auto* Detail = Session.findVarDetail(Field.FieldDef);
                INK_RETURN_IF(!Detail, Err);
                if (Field.IsConst && Detail->HasInitializer)
                {
                    ConstDefaults.push_back(I);
                    continue;
                }
                INK_RETURN_IF(!Union && !Visibility.checkAccessOrDiagnose(Field.FieldDef, Access, Active->Source, Span), Err);
                ParamFields.push_back(I);
                Params.push_back({Field.Name, false, Union || Detail->HasInitializer});
            }
            auto Bound = bindArgumentsToParams(Params, Args);
            if (!Bound.ok())
            {
                const auto Failure = formatArgBindError(Bound, Params, Args, Span);
                return errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Failure.Span, Name, Failure.Message);
            }
            Map.assign(Info->Fields.size(), ArgBindResult::Unbound);
            for (std::size_t P = 0; P < ParamFields.size(); ++P)
            {
                Map[ParamFields[P]] = Bound.ParamToArgIndex[P];
            }
            if (Union)
            {
                INK_RETURN_IF(Args.size() > 1U || (!Args.empty() && !Args.front().Label), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, Name, "union construction requires one named field"));
                const auto Chosen = std::ranges::find_if(Info->Fields, [&](const hir::FieldMeta& Field)
                                                         {
                                                             return Args.empty() ? Session.findVarDetail(Field.FieldDef)->HasInitializer : Field.Name == Args.front().Label->identifier();
                                                         });
                INK_RETURN_IF(Chosen == Info->Fields.end(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, Name, "no default union field"));
                Plan.InitKind = hir::ConstructInitKind::ActiveUnionField;
                Plan.ActiveUnionFieldIndex = static_cast<std::uint32_t>(Chosen - Info->Fields.begin());
            }
            // Parameter order describes physical destinations. Evaluation order
            // preserves explicit arguments first and then defaults by field.
            std::vector<std::uint32_t> FieldOrder(Args.size());
            for (const auto I : ParamFields)
            {
                if (Map[I] != ArgBindResult::Unbound)
                {
                    FieldOrder[Map[I]] = I;
                }
                else if (!Union || I == Plan.ActiveUnionFieldIndex)
                {
                    if (!ConstDefaults.empty() && ConstDefaults.front() < I)
                    {
                        const auto& Names = core::NamePool::instance();
                        Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaWarnMixedFieldDefaults>(Active->Source, Span, Names.text(Info->Fields[ConstDefaults.front()].Name), Names.text(Info->Fields[I].Name));
                    }
                    Map[I] = static_cast<std::uint32_t>(FieldOrder.size());
                    FieldOrder.push_back(I);
                }
            }
            for (const auto I : ConstDefaults)
            {
                Map[I] = static_cast<std::uint32_t>(FieldOrder.size());
                FieldOrder.push_back(I);
            }
            Values.resize(FieldOrder.size());
            Constants.resize(FieldOrder.size());
            for (std::size_t I = 0; I < Values.size(); ++I)
            {
                const auto& Field = Info->Fields[FieldOrder[I]];
                const auto* Detail = Session.findVarDetail(Field.FieldDef);
                const bool Default = I >= Args.size();
                const auto* Syntax = Default ? Detail->DefaultExprAst : Args[I].Value;
                INK_RETURN_IF(!Syntax, Err);
                CheckedExprResult Value;
                if (Default)
                {
                    Value = replayFieldDefault(Field.FieldDef);
                }
                else
                {
                    const auto Expected = Field.IsRef ? Session.typeTable().get(Field.FieldType).ElementType : Field.FieldType;
                    auto Arg = Single ? std::move(*Single) : checkExpr(Syntax, Scope, Expected, ExprUse::Argument);
                    if (Field.IsRef)
                    {
                        Value.Payload = bindReference(std::move(Arg), Field.FieldType, ReferenceUse::Argument, Syntax->getSourceRange());
                    }
                    else
                    {
                        Value = finalizeUntypedOrConvert(std::move(Arg), Expected, Syntax->getSourceRange());
                    }
                }
                Constants[I] = Value.ConstValue;
                Values[I] = Default || Field.IsRef ? Value.expression() : initializeOwnedValue(Value, Syntax->getSourceRange());
                INK_RETURN_IF(!Values[I], Err);
            }
            if (Union)
            {
                Map.assign(1U, 0U);
            }
        }
        CheckedExprResult Out;
        Out.Type = Type;
        INK_RETURN_IF(New, buildNewResult(*New, Plan, Values, Map, Span));
        hir::HirDestination Dest;
        if (Delegated)
        {
            // Cache the selected edge while lowering the first executable
            // statement. Its HIR position can change when temporaries or
            // declaration statements are lowered ahead of the call.
            const auto* Instance = Session.typeTable().get(Type).InstanceKey;
            QueryGuard Edge(Session.queryEngine(), QueryKey::makeDecl(QueryKind::CtorDelegationTarget, Active->OwnerDef, Instance), Active->Source, Span);
            if (Edge.enterResult() == QueryEnterResult::Entered)
            {
                const auto Method = Plan.SelectedCtorOrCopy;
                Session.queryEngine().recordDependency(QueryKey::makeDecl(QueryKind::DeclSignature, Method.MethodDef, Method.InstanceKey), Active->Source, Span);
                Session.storeCtorDelegationTarget({Active->OwnerDef, Instance}, InstantiatedDeclKey{Method.MethodDef, Method.InstanceKey});
                INK_RETURN_IF(Edge.finish(QueryOutcome::Success) != QueryStatus::Completed, Err);
            }
            Plan.TargetKind = hir::ConstructTargetKind::DelegatedSelf;
            Plan.InitHooksToRun = {};
            auto* Slot = Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, hir::PlaceCategory::ConstPlace, Span);
            Dest = hir::HirDestination::place(Active->Builder->buildDeref(Slot, Type, hir::PlaceCategory::MutablePlace, Span));
        }
        Out.Payload = Active->Builder->buildConstruct(Plan, Dest, Values, Map, Span);
        if (!Info->HasUserConstructor && Info->CompleteInitHookChain.empty() && !Info->HasUserDeinit)
        {
            std::vector<ComptimeValue> Elements;
            for (const auto I : Map)
            {
                if (!Constants[I])
                {
                    const auto* Constant = hir::dynCast<hir::HirConstValExpr>(Values[I]);
                    INK_RETURN_IF(!Constant, Out);
                    Constants[I] = Constant->Value;
                }
                Elements.push_back(Session.constValPool().get(*Constants[I]));
            }
            auto Value = Owner->Kind == SemDeclKind::Union ? ComptimeValue::makeUnion(Type, Plan.ActiveUnionFieldIndex, std::move(Elements.front())) : ComptimeValue::makeAggregate(Type, std::move(Elements));
            Out.ConstValue = Session.constValPool().intern(std::move(Value));
        }
        return Out;
    }
} // namespace ink::sema
