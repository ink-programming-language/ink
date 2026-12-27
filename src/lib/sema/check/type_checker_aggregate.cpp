#include "ink/sema/check/type_checker.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/hir/hir_builder.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/arg_binder.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"
#include "candidate_batch.h"
#include "iteration_methods.h"
#include "type_checker_diagnostics.h"

#include <algorithm>
#include <unordered_set>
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

    CheckedExprResult::OverloadSet TypeChecker::lookupInstanceMethods(const CheckedExprResult& Base, core::Name Name, core::SourceRange Span, hir::DefId* HiddenPrivateOut, bool* ExplicitImplHitOut)
    {
        return lookupMethods(Base, Name, Span, false, HiddenPrivateOut, ExplicitImplHitOut);
    }

    CheckedExprResult::OverloadSet TypeChecker::lookupMethods(const CheckedExprResult& Base, core::Name Name, core::SourceRange Span, bool Static, hir::DefId* HiddenPrivateOut, bool* ExplicitImplHitOut)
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

        const auto SameMethodParams = [](const SemFunctionDetail& A, const SemFunctionDetail& B) -> bool
        {
            const auto& SA = A.Signature;
            const auto& SB = B.Signature;
            INK_RETURN_IF(SA.ReceiverIsMutRef != SB.ReceiverIsMutRef || SA.ReceiverIsConstRef != SB.ReceiverIsConstRef || SA.ReceiverIsByValue != SB.ReceiverIsByValue, false);
            INK_RETURN_IF(SA.Params.size() != SB.Params.size(), false);
            for (std::size_t I = 0U; I < SA.Params.size(); ++I)
            {
                INK_RETURN_IF(SA.Params[I].Type != SB.Params[I].Type || SA.Params[I].IsAnonymous != SB.Params[I].IsAnonymous || SA.Params[I].Name != SB.Params[I].Name, false);
            }
            return true;
        };

        auto& Engine = Session.queryEngine();
        Engine.recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Base.Type), Active->Source, Span);

        // Interface receiver: collect non-dominated requirements from InterfaceBindings[Base.Type].
        if (!Static && hir::hasTypeFlag(Table.get(Base.Type).Flags, hir::TypeFlags::IsInterface))
        {
            const auto* Hier = Session.findNominalHierarchy(Base.Type);
            INK_RETURN_IF(!Hier, {});
            const auto BindIt = Hier->InterfaceBindings.find(Base.Type);
            INK_RETURN_IF(BindIt == Hier->InterfaceBindings.end(), {});
            struct IfaceCand
            {
                    hir::TypeId DeclIface;
                    hir::DefId MethodDef;
                    const SemFunctionDetail* Detail = nullptr;
            };
            std::vector<IfaceCand> Matching;
            for (const auto& Slot : BindIt->second)
            {
                const auto* Hdr = Session.findLoadedDeclHeader(Slot.Requirement.MethodDef);
                if (!Hdr || Hdr->Name != Name)
                {
                    continue;
                }
                const auto* Detail = Session.readFunctionSignature(Slot.Requirement.MethodDef, Active->Source, Span);
                if (!Detail)
                {
                    continue;
                }
                Matching.push_back({Slot.Requirement.DeclaringInterface, Slot.Requirement.MethodDef, Detail});
            }
            CheckedExprResult::OverloadSet Candidates;
            for (std::size_t I = 0U; I < Matching.size(); ++I)
            {
                bool Dominated = false;
                for (std::size_t J = 0U; J < Matching.size(); ++J)
                {
                    if (I == J || Matching[I].DeclIface == Matching[J].DeclIface)
                    {
                        continue;
                    }
                    if (ConversionChecker::implementsInterface(Session, Matching[J].DeclIface, Matching[I].DeclIface) && SameMethodParams(*Matching[J].Detail, *Matching[I].Detail))
                    {
                        Dominated = true;
                        break;
                    }
                }
                if (!Dominated && (!Matching[I].Detail->Signature.ReceiverIsMutRef || Base.Category == hir::PlaceCategory::MutablePlace))
                {
                    Candidates.push_back(Matching[I].MethodDef);
                }
            }
            return Candidates;
        }

        VisibilityAccessContext Access{.FromModule = Active->OwnerModule};
        if (const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef))
        {
            Access.AccessHostType = Table.findNominal(Owner->OwnerDef).value_or(hir::TypeId{});
        }
        VisibilityChecker Visibility(Session);
        CheckedExprResult::OverloadSet Candidates;
        std::vector<const SemFunctionDetail*> SeenVirtualOrConcrete;

        // For classes, collect effective virtual declarations from Base.Type's hierarchy first.
        const auto* BaseHier = Session.findNominalHierarchy(Base.Type);
        std::unordered_set<hir::DefId, hir::DefIdHash> SupersededVirtuals;
        if (!Static && BaseHier && !BaseHier->MethodSlots.empty())
        {
            for (const auto& SlotMethod : BaseHier->MethodSlots)
            {
                const auto* Hdr = Session.findLoadedDeclHeader(SlotMethod.MethodDef);
                if (!Hdr || Hdr->Name != Name)
                {
                    continue;
                }
                if (Visibility.canAccess(SlotMethod.MethodDef, Access))
                {
                    const auto* Detail = Session.readFunctionSignature(SlotMethod.MethodDef, Active->Source, Span);
                    if (Detail && (!Detail->Signature.ReceiverIsMutRef || Base.Category == hir::PlaceCategory::MutablePlace))
                    {
                        Candidates.push_back(SlotMethod.MethodDef);
                        SeenVirtualOrConcrete.push_back(Detail);
                    }
                }
                else if (HiddenPrivateOut != nullptr && !HiddenPrivateOut->valid())
                {
                    *HiddenPrivateOut = SlotMethod.MethodDef;
                }
                SupersededVirtuals.insert(SlotMethod.MethodDef);
            }
        }

        hir::TypeId CurType = Base.Type;
        for (std::size_t Depth = 0U; CurType.valid() && Depth < 256U; ++Depth)
        {
            const auto CurDef = Table.get(CurType).NominalDef;
            const auto* Members = CurDef.valid() ? Session.findExpandedContainer(CurDef, nullptr) : nullptr;
            if (!Members)
            {
                break;
            }
            const auto& Symbols = Session.nameResolver().scope(Members->ContainerScope).Symbols;
            const auto Methods = Symbols.find(Name);
            const ModuleId OwnerModule{CurDef.ModuleIndex};
            const auto* Module = Session.getModule(OwnerModule);
            if (Module)
            {
                Engine.recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, CurType), Active->Source, Span);
                LookupProbe Probe{std::string(Module->canonicalPath()), Name, LookupProbeKind::Name, Methods != Symbols.end()};
                if (!Probe.Found)
                {
                    Engine.recordLookupProbe(std::move(Probe));
                    Engine.recordNegativeNameProbe(OwnerModule, Name, Active->Source, Span);
                }
                else
                {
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
                        if (Method->Kind == SemDeclKind::Method && Method->IsStatic == Static && !Method->IsTemplate)
                        {
                            const auto* Detail = Session.readFunctionSignature(Entry.Def, Active->Source, Span);
                            if (!Detail)
                            {
                                continue;
                            }
                            if (Detail->ExplicitInterfaceType.valid())
                            {
                                if (ExplicitImplHitOut != nullptr)
                                {
                                    *ExplicitImplHitOut = true;
                                }
                                continue;
                            }
                            if (SupersededVirtuals.contains(Entry.Def))
                            {
                                continue;
                            }
                            // Skip base virtual methods that have already been represented by Base.Type's effective slot.
                            if (!Static && (Detail->IsVirtual || Detail->IsOverride))
                            {
                                const bool Covered = std::ranges::any_of(SeenVirtualOrConcrete, [&](const SemFunctionDetail* Existing)
                                                                         {
                                                                             return SameMethodParams(*Existing, *Detail);
                                                                         });
                                if (Covered)
                                {
                                    continue;
                                }
                            }
                            // Skip base member shadowed by derived member with identical signature.
                            if (Depth > 0U && std::ranges::any_of(SeenVirtualOrConcrete, [&](const SemFunctionDetail* Existing)
                                                                  {
                                                                      return SameMethodParams(*Existing, *Detail);
                                                                  }))
                            {
                                continue;
                            }
                            if (Visibility.canAccess(Entry.Def, Access))
                            {
                                if (!Detail->Signature.ReceiverIsMutRef || Base.Category == hir::PlaceCategory::MutablePlace)
                                {
                                    Candidates.push_back(Entry.Def);
                                    SeenVirtualOrConcrete.push_back(Detail);
                                }
                            }
                            else if (HiddenPrivateOut != nullptr && !HiddenPrivateOut->valid())
                            {
                                *HiddenPrivateOut = Entry.Def;
                            }
                        }
                    }
                    Engine.recordLookupProbe(std::move(Probe));
                }
            }
            if (!Static && ExplicitImplHitOut != nullptr && !*ExplicitImplHitOut)
            {
                for (const hir::DefId MemberDef : Members->OrderedDecls)
                {
                    const auto* Hdr = Session.findLoadedDeclHeader(MemberDef);
                    if (Hdr && Hdr->Kind == SemDeclKind::ExplicitInterfaceImplMethod && Hdr->Name == Name)
                    {
                        *ExplicitImplHitOut = true;
                        break;
                    }
                }
            }
            const auto* CurInfo = Session.layoutTable().findNominalInfo(CurType);
            CurType = CurInfo ? CurInfo->DirectBaseType : hir::TypeId{};
        }

        // Also include adopted interface default methods (public non-virtual members) not shadowed by concrete methods.
        if (!Static && BaseHier)
        {
            std::unordered_set<hir::DefId, hir::DefIdHash> SeenAdopted;
            for (const hir::TypeId IfaceType : BaseHier->AllInterfaces)
            {
                const auto BindIt = BaseHier->InterfaceBindings.find(IfaceType);
                if (BindIt == BaseHier->InterfaceBindings.end())
                {
                    continue;
                }
                for (const auto& Slot : BindIt->second)
                {
                    if (!Slot.IsAdoptedDefault || !Slot.BoundImpl.valid() || !SeenAdopted.insert(Slot.BoundImpl.MethodDef).second)
                    {
                        continue;
                    }
                    const auto* Hdr = Session.findLoadedDeclHeader(Slot.BoundImpl.MethodDef);
                    if (!Hdr || Hdr->Name != Name)
                    {
                        continue;
                    }
                    const auto* Detail = Session.readFunctionSignature(Slot.BoundImpl.MethodDef, Active->Source, Span);
                    if (!Detail)
                    {
                        continue;
                    }
                    const bool Shadowed = std::ranges::any_of(SeenVirtualOrConcrete, [&](const SemFunctionDetail* Existing)
                                                              {
                                                                  return SameMethodParams(*Existing, *Detail);
                                                              });
                    if (!Shadowed && (!Detail->Signature.ReceiverIsMutRef || Base.Category == hir::PlaceCategory::MutablePlace))
                    {
                        Candidates.push_back(Slot.BoundImpl.MethodDef);
                        SeenVirtualOrConcrete.push_back(Detail);
                    }
                }
            }
        }
        return Candidates;
    }

    std::vector<CheckedExprResult::OverloadSet> TypeChecker::lookupExtendMethodLayers(hir::TypeId StaticType, hir::PlaceCategory RecvCategory, core::Name Name, core::SourceRange Span, bool Static, hir::DefId* HiddenPrivateOut)
    {
        std::vector<CheckedExprResult::OverloadSet> Layers;
        INK_RETURN_IF(!StaticType.valid(), Layers);
        const auto VisibleExt = Session.unwrapModuleLoad(Session.extendRegistry().visibleExtensionsFor(Active->OwnerModule, std::nullopt));
        INK_RETURN_IF(!VisibleExt, Layers);

        auto& Engine = Session.queryEngine();
        if (const auto* OwnerMod = Session.getSourceModule(Active->OwnerModule))
        {
            Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, OwnerMod->moduleDef()), Active->Source, Span);
        }
        for (const ModuleId ActMod : Session.extendRegistry().activatedSourcesOf(Active->OwnerModule))
        {
            if (const auto* SrcAct = Session.getSourceModule(ActMod))
            {
                Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, SrcAct->moduleDef()), Active->Source, Span);
            }
        }

        VisibilityAccessContext Access{.FromModule = Active->OwnerModule};
        if (const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef))
        {
            Access.AccessHostType = Session.typeTable().findNominal(Owner->OwnerDef).value_or(hir::TypeId{});
        }
        VisibilityChecker Visibility(Session);

        // Walk StaticType -> DirectBaseType (classes only; non-classes visit 1 layer).
        // Exact static target match only (no array->slice / mut_slice->slice conversion to activate extend).
        hir::TypeId CurType = StaticType;
        for (std::size_t Depth = 0U; CurType.valid() && Depth < 256U; ++Depth)
        {
            CheckedExprResult::OverloadSet Layer;
            for (const hir::DefId ExtDef : *VisibleExt)
            {
                Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExtendValidate, ExtDef), Active->Source, Span);
                const ValidatedExtend* Valid = Session.findValidatedExtend(ExtDef);
                if (Valid == nullptr || Valid->IsGenericExtend || Valid->ConcreteTargetType != CurType)
                {
                    continue;
                }
                const ExpandedContainer* Members = Session.findExpandedContainer(ExtDef, nullptr);
                if (Members == nullptr)
                {
                    continue;
                }
                Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, ExtDef), Active->Source, Span);
                const auto& Syms = Session.nameResolver().scope(Members->ContainerScope).Symbols;
                const auto It = Syms.find(Name);
                const ModuleId ExtMod{ExtDef.ModuleIndex};
                if (const auto* ModIface = Session.getModule(ExtMod))
                {
                    LookupProbe Probe{std::string(ModIface->canonicalPath()), Name, LookupProbeKind::Name, It != Syms.end()};
                    if (!Probe.Found)
                    {
                        Engine.recordLookupProbe(std::move(Probe));
                        Engine.recordNegativeNameProbe(ExtMod, Name, Active->Source, Span);
                    }
                    else
                    {
                        for (const auto& Entry : It->second)
                        {
                            auto& Observed = Probe.PendingDeclarations.emplace_back();
                            Observed.Def = Entry.Def;
                            const auto* Method = Session.findLoadedDeclHeader(Entry.Def);
                            if (!Method || Method->Kind != SemDeclKind::Method || Method->IsStatic != Static || Method->IsTemplate)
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
                            if (Visibility.canAccess(Entry.Def, Access))
                            {
                                const auto* Detail = Session.readFunctionSignature(Entry.Def, Active->Source, Span);
                                if (Detail && (Static || !Detail->Signature.ReceiverIsMutRef || RecvCategory == hir::PlaceCategory::MutablePlace))
                                {
                                    Layer.push_back(Entry.Def);
                                }
                            }
                            else if (HiddenPrivateOut != nullptr && !HiddenPrivateOut->valid())
                            {
                                *HiddenPrivateOut = Entry.Def;
                            }
                        }
                        Engine.recordLookupProbe(std::move(Probe));
                    }
                }
            }
            if (!Layer.empty())
            {
                Layers.push_back(std::move(Layer));
            }
            const auto* CurInfo = Session.layoutTable().findNominalInfo(CurType);
            CurType = CurInfo ? CurInfo->DirectBaseType : hir::TypeId{};
        }
        return Layers;
    }

    std::vector<hir::DefId> TypeChecker::lookupExtendNonMethod(hir::TypeId StaticType, core::Name Name, core::SourceRange Span, hir::DefId* HiddenPrivateOut)
    {
        std::vector<hir::DefId> Matches;
        INK_RETURN_IF(!StaticType.valid(), Matches);
        const auto VisibleExt = Session.unwrapModuleLoad(Session.extendRegistry().visibleExtensionsFor(Active->OwnerModule, std::nullopt));
        INK_RETURN_IF(!VisibleExt, Matches);

        auto& Engine = Session.queryEngine();
        if (const auto* OwnerMod = Session.getSourceModule(Active->OwnerModule))
        {
            Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, OwnerMod->moduleDef()), Active->Source, Span);
        }
        for (const ModuleId ActMod : Session.extendRegistry().activatedSourcesOf(Active->OwnerModule))
        {
            if (const auto* SrcAct = Session.getSourceModule(ActMod))
            {
                Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, SrcAct->moduleDef()), Active->Source, Span);
            }
        }

        VisibilityAccessContext Access{.FromModule = Active->OwnerModule};
        if (const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef))
        {
            Access.AccessHostType = Session.typeTable().findNominal(Owner->OwnerDef).value_or(hir::TypeId{});
        }
        VisibilityChecker Visibility(Session);

        hir::TypeId CurType = StaticType;
        for (std::size_t Depth = 0U; CurType.valid() && Depth < 256U; ++Depth)
        {
            for (const hir::DefId ExtDef : *VisibleExt)
            {
                Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExtendValidate, ExtDef), Active->Source, Span);
                const ValidatedExtend* Valid = Session.findValidatedExtend(ExtDef);
                if (Valid == nullptr || Valid->IsGenericExtend || Valid->ConcreteTargetType != CurType)
                {
                    continue;
                }
                const ExpandedContainer* Members = Session.findExpandedContainer(ExtDef, nullptr);
                if (Members == nullptr)
                {
                    continue;
                }
                Engine.recordDependency(QueryKey::makeDecl(QueryKind::ExpandDeclScope, ExtDef), Active->Source, Span);
                const auto& Syms = Session.nameResolver().scope(Members->ContainerScope).Symbols;
                if (const auto It = Syms.find(Name); It != Syms.end())
                {
                    for (const auto& Entry : It->second)
                    {
                        const auto* Hdr = Session.findLoadedDeclHeader(Entry.Def);
                        if (!Hdr || (Hdr->Kind != SemDeclKind::StaticField && Hdr->Kind != SemDeclKind::TypeAlias))
                        {
                            continue;
                        }
                        if (Visibility.canAccess(Entry.Def, Access))
                        {
                            Matches.push_back(Entry.Def);
                        }
                        else if (HiddenPrivateOut != nullptr && !HiddenPrivateOut->valid())
                        {
                            *HiddenPrivateOut = Entry.Def;
                        }
                    }
                }
            }
            if (!Matches.empty())
            {
                break;
            }
            const auto* CurInfo = Session.layoutTable().findNominalInfo(CurType);
            CurType = CurInfo ? CurInfo->DirectBaseType : hir::TypeId{};
        }
        return Matches;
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
                auto ExtLayers = lookupExtendMethodLayers(Base.Type, Base.Category, Name, Span, false);
                return {.Type = Base.Type, .Payload = Text == "addr" ? Method::Addr : Method::Add, .Receiver = Base.expression(), .FallbackLayers = std::move(ExtLayers)};
            }
            if (Base.Type == Table.builtinMetaType() && Base.ConstValue && Text == "fromAddr")
            {
                const auto Pointer = Session.constValPool().get(*Base.ConstValue).metaTypeValue();
                if (Table.get(Pointer).Kind == hir::SemTypeKind::Pointer)
                {
                    auto ExtLayers = lookupExtendMethodLayers(Pointer, hir::PlaceCategory::MutablePlace, Name, Span, true);
                    return {.Type = Pointer, .Payload = Method::FromAddr, .FallbackLayers = std::move(ExtLayers)};
                }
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
        VisibilityAccessContext Access{.FromModule = Active->OwnerModule};
        if (const auto* Owner = Session.findLoadedDeclHeader(Active->OwnerDef))
        {
            Access.AccessHostType = Table.findNominal(Owner->OwnerDef).value_or(hir::TypeId{});
        }
        VisibilityChecker Visibility(Session);
        const auto* Info = Session.layoutTable().findNominalInfo(Base.Type);
        if (!Info)
        {
            INK_RETURN_IF(Use != ExprUse::Callee, Missing());
            hir::DefId HiddenPrivate;
            auto ExtLayers = lookupExtendMethodLayers(Base.Type, Base.Category, Name, Span, false, &HiddenPrivate);
            if (ExtLayers.empty())
            {
                if (HiddenPrivate.valid())
                {
                    INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(HiddenPrivate, Access, Active->Source, Expr.Member.Span), Err);
                }
                return Missing();
            }
            CheckedExprResult Method;
            Method.Payload = std::move(ExtLayers.front());
            ExtLayers.erase(ExtLayers.begin());
            Method.FallbackLayers = std::move(ExtLayers);
            Method.Receiver = Base.expression();
            return Method;
        }
        Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Base.Type), Active->Source, Span);
        const auto Field = std::ranges::find(Info->Fields, Name, &hir::FieldMeta::Name);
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
            hir::DefId HiddenPrivate;
            bool ExplicitImplHit = false;
            auto Candidates = lookupInstanceMethods(Base, Name, Span, &HiddenPrivate, &ExplicitImplHit);
            auto ExtLayers = lookupExtendMethodLayers(Base.Type, Base.Category, Name, Span, false, &HiddenPrivate);
            if (Candidates.empty() && ExtLayers.empty() && ExplicitImplHit)
            {
                return errorExpr<core::DiagnosticKind::SemaExplicitIfaceImplDirectCall>(Expr.Member.Span, Text, formatTypeName(Session, Base.Type));
            }
            if (Candidates.empty() && ExtLayers.empty() && HiddenPrivate.valid())
            {
                INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(HiddenPrivate, Access, Active->Source, Expr.Member.Span), Err);
            }
            if (Candidates.empty() && !ExtLayers.empty())
            {
                Candidates = std::move(ExtLayers.front());
                ExtLayers.erase(ExtLayers.begin());
            }
            INK_RETURN_IF(Candidates.empty(), Missing());
            CheckedExprResult Method;
            Method.Payload = std::move(Candidates);
            Method.FallbackLayers = std::move(ExtLayers);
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
        for (std::uint32_t I = Info->DirectFieldStartIndex; I < Info->Fields.size(); ++I)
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

    bool TypeChecker::emitImplicitSuperCall(hir::TypeId DerivedType, hir::TypeId BaseType, core::SourceRange Span, std::vector<const hir::HirStmt*>& Statements)
    {
        const auto* BaseInfo = Session.layoutTable().findNominalInfo(BaseType);
        const auto* BaseOwner = Session.findLoadedDeclHeader(Session.typeTable().get(BaseType).NominalDef);
        if (!BaseInfo || !BaseOwner)
        {
            return false;
        }
        // Check if BaseType has a callable zero-argument constructor (user or synthesized).
        const auto ErrorsBefore = Session.diagEmitter().hardErrorCount();
        CandidateBatch Batch{Session.queryEngine(), {}};
        bool CanDefaultConstruct = false;
        {
            CandidateEffectScope Trial(Session.diagEmitter(), Batch.Pending.emplace_back());
            SfinaeDiagTrap Trap(Session.diagEmitter());
            hir::HirArena ScratchArena;
            hir::HirBuilder ScratchBuilder(ScratchArena, Session.typeTable());
            auto TrialState = *Active;
            TrialState.Builder = &ScratchBuilder;
            TrialState.CurrentCleanup = ScratchBuilder.beginFunction({.OwnerDef = TrialState.OwnerDef, .Signature = {.ReturnType = TrialState.ReturnType}, .IsComptimeOnly = TrialState.IsComptimeOnly, .Source = TrialState.Source, .Span = Span});
            TrialState.ReceiverSlot = ScratchBuilder.allocateSlot({.Kind = hir::LocalSlotKind::ReceiverSelf, .Type = TrialState.ReceiverType, .Span = Span, .DeclarationScope = TrialState.CurrentCleanup});
            const ScopedValue Guard(Active, &TrialState);
            const auto Probe = checkAggregateConstruction(BaseType, {}, {}, Span, false, nullptr, true);
            CanDefaultConstruct = !Probe.isError() && !Trap.encounteredHardError() && !Trap.trappedSfinaeFailure();
        }
        if (!CanDefaultConstruct)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorMissingSuperCall>(Active->Source, Span, formatTypeName(Session, DerivedType), formatTypeName(Session, BaseType));
            return false;
        }
        const auto Built = checkAggregateConstruction(BaseType, {}, {}, Span, false, nullptr, true);
        if (Built.isError() || !Built.expression() || Session.diagEmitter().hardErrorCount() != ErrorsBefore)
        {
            return false;
        }
        Statements.push_back(Active->Builder->buildExprStmt(Built.expression(), statementTemporaries(Built.expression()), Span));
        return true;
    }

    CheckedExprResult TypeChecker::checkAggregateConstruction(hir::TypeId Type, std::span<const frontend::ast::Argument> Args, ScopeId Scope, core::SourceRange Span, bool Delegated, const NewDestination* New, bool IsBaseSubobject)
    {
        const auto Err = CheckedExprResult::error(Session.typeTable().builtinError());
        const auto* Info = Session.layoutTable().findNominalInfo(Type);
        const auto* Owner = Session.findLoadedDeclHeader(Session.typeTable().get(Type).NominalDef);
        INK_RETURN_IF(!Info || !Owner || (Owner->Kind != SemDeclKind::Struct && Owner->Kind != SemDeclKind::Class && Owner->Kind != SemDeclKind::Union), errorExpr<core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref>(Span, formatTypeName(Session, Type), "constructed"));
        Session.queryEngine().recordDependency(QueryKey::makeType(QueryKind::NominalInfoBuild, Type), Active->Source, Span);
        const auto Name = core::NamePool::instance().text(Owner->Name);
        const bool IsClass = Owner->Kind == SemDeclKind::Class;
        hir::ConstructPlan Plan{.ConstructedType = Type, .InstallTargetVptr = IsClass && !Delegated && !IsBaseSubobject, .InitHooksToRun = (Delegated || IsBaseSubobject) ? std::span<const hir::ResolvedMethodRef>{} : Info->CompleteInitHookChain};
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
        if (!Delegated && !IsBaseSubobject && Args.size() == 1U && !Args.front().Label && !Args.front().IsPackExpansion && !(Info->HasUserConstructor && isAggregateLiteral(Args.front().Value)))
        {
            // A single same-type operand takes precedence over all ordinary
            // constructors. Keep the independently checked place, including
            // its source identity, for the eventual argument binding.
            std::optional<hir::TypeId> Expected;
            if (!Info->HasUserConstructor && Owner->Kind == SemDeclKind::Struct)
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
            if (IsClass && !Info->HasUserConstructor && Single->expression() && ConversionChecker::isDerivedClassOf(Session, Single->Type, Type))
            {
                INK_RETURN_IF(!isCopyConstructible(Type, Span), errorExpr<core::DiagnosticKind::SemaNotCopyConstructible>(Span, formatTypeName(Session, Type)));
                auto Sliced = applyConversion(std::move(*Single), Type, hir::HirCastKind::ClassValueSliceCopy, Span);
                INK_RETURN_IF(Sliced.isError() || !Sliced.expression(), Err);
                if (New)
                {
                    Plan.InitKind = hir::ConstructInitKind::DirectValueInit;
                    Plan.InitHooksToRun = {};
                    return buildNewResult(*New, Plan, std::array{Sliced.expression()}, {}, Span);
                }
                return Sliced;
            }
        }
        if (Info->HasUserConstructor)
        {
            const auto* Body = Session.findExpandedContainer(Owner->Def, nullptr);
            INK_RETURN_IF(!Body, Err);
            std::vector<hir::DefId> Candidates;
            hir::DefId FirstPrivateCtor;
            for (auto Def : Body->OrderedDecls)
            {
                const auto* Member = Session.findLoadedDeclHeader(Def);
                if (Member && Member->Kind == SemDeclKind::Constructor && !Member->IsTemplate)
                {
                    if (Visibility.canAccess(Member->Def, Access))
                    {
                        Candidates.push_back(Def);
                    }
                    else if (!FirstPrivateCtor.valid())
                    {
                        FirstPrivateCtor = Def;
                    }
                }
            }
            if (Candidates.empty() && FirstPrivateCtor.valid())
            {
                INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(FirstPrivateCtor, Access, Active->Source, Span), Err);
            }
            BoundCall Call;
            INK_RETURN_IF(!bindCallArguments(Call, Name, Candidates, Args, Scope, Span, nullptr, nullptr, std::move(Single), true), Err);
            Plan.InitKind = hir::ConstructInitKind::UserConstructorCall;
            Plan.SelectedCtorOrCopy = {Call.Desc.directTarget()->Callee};
            Map = std::move(Call.ParamMap);
            Values = std::move(Call.Arguments);
        }
        else if (IsClass)
        {
            // Synthesized default class constructor (init-default-synth): takes zero arguments;
            // all direct fields must have inline defaults, and any base class must be default-constructible.
            INK_RETURN_IF(!Args.empty(), errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, Name, "synthesized class default constructor takes no arguments"));
            // Walk up base chain to find any nearest ancestor with a user constructor and verify all fields below it have defaults.
            hir::TypeId UserCtorAncestor;
            std::uint32_t SynthFieldStart = 0U;
            std::vector<hir::TypeId> AncestorChain;
            for (hir::TypeId Cur = Type; Cur.valid();)
            {
                const auto* CurInfo = Session.layoutTable().findNominalInfo(Cur);
                INK_RETURN_IF(!CurInfo, Err);
                if (CurInfo->HasUserConstructor)
                {
                    UserCtorAncestor = Cur;
                    SynthFieldStart = static_cast<std::uint32_t>(CurInfo->Fields.size());
                    break;
                }
                AncestorChain.push_back(Cur);
                Cur = CurInfo->DirectBaseType;
            }
            if (UserCtorAncestor.valid())
            {
                const auto* AncOwner = Session.findLoadedDeclHeader(Session.typeTable().get(UserCtorAncestor).NominalDef);
                const auto* AncBody = AncOwner ? Session.findExpandedContainer(AncOwner->Def, nullptr) : nullptr;
                INK_RETURN_IF(!AncOwner || !AncBody, Err);
                std::vector<hir::DefId> BaseCtors;
                for (const auto Def : AncBody->OrderedDecls)
                {
                    const auto* Member = Session.findLoadedDeclHeader(Def);
                    if (Member && Member->Kind == SemDeclKind::Constructor && !Member->IsTemplate && Visibility.canAccess(Member->Def, Access))
                    {
                        BaseCtors.push_back(Def);
                    }
                }
                BoundCall BaseCall;
                INK_RETURN_IF(!bindCallArguments(BaseCall, core::NamePool::instance().text(AncOwner->Name), BaseCtors, {}, Scope, Span, nullptr, nullptr, std::nullopt, true), Err);
                Plan.SelectedCtorOrCopy = {BaseCall.Desc.directTarget()->Callee};
                for (const auto ArgIdx : BaseCall.ParamMap)
                {
                    Values.push_back(BaseCall.Arguments[ArgIdx]);
                }
            }
            for (std::uint32_t I = SynthFieldStart; I < Info->Fields.size(); ++I)
            {
                const auto& Field = Info->Fields[I];
                const auto* Detail = Session.findVarDetail(Field.FieldDef);
                if (!Detail || !Detail->HasInitializer || !Detail->DefaultExprAst)
                {
                    return errorExpr<core::DiagnosticKind::SemaNoMatchingOverload>(Span, Name, "class has no synthesized default constructor because field lacks default initializer");
                }
                auto Val = replayFieldDefault(Field.FieldDef);
                INK_RETURN_IF(Val.isError() || !Val.expression(), Err);
                Values.push_back(Val.expression());
            }
            Plan.InitKind = hir::ConstructInitKind::AggregateFieldList;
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
                INK_RETURN_IF(!Visibility.checkAccessOrDiagnose(Chosen->FieldDef, Access, Active->Source, Span), Err);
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
        else if (IsBaseSubobject)
        {
            Plan.TargetKind = hir::ConstructTargetKind::BaseSubobject;
            Plan.InstallTargetVptr = false;
            Plan.InitHooksToRun = {};
            const auto BaseRefType = Session.typeTable().internReference(Type, hir::Qualifier::Mut);
            auto* Slot = Active->Builder->buildSlotRef(Active->ReceiverSlot, Active->ReceiverType, hir::PlaceCategory::ConstPlace, Span);
            auto* UpcastRef = Active->Builder->buildCast(hir::HirCastKind::ClassPtrOrRefUpcast, Slot, BaseRefType, Span);
            Dest = hir::HirDestination::place(Active->Builder->buildDeref(UpcastRef, Type, hir::PlaceCategory::MutablePlace, Span));
        }
        Out.Payload = Active->Builder->buildConstruct(Plan, Dest, Values, Map, Span);
        if (!IsClass && !Info->HasUserConstructor && Info->CompleteInitHookChain.empty() && !Info->HasUserDeinit)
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
