#include "../resolve/builtin_names.h"
#include "ink/sema/expand/decl_expander.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include <array>
#include <unordered_set>

namespace ink::sema
{
    namespace
    {
        bool isKnownDunderProtocolName(std::string_view Name) noexcept
        {
            static constexpr std::array<std::string_view, 33> Known = {
                "__construct__",
                "__init__",
                "__deinit__",
                "__copy__",
                "__assign__",
                "__move_assign__",
                "__add__",
                "__sub__",
                "__mul__",
                "__div__",
                "__mod__",
                "__neg__",
                "__pos__",
                "__bitand__",
                "__bitor__",
                "__bitxor__",
                "__bitnot__",
                "__shl__",
                "__shr__",
                "__eq__",
                "__lt__",
                "__le__",
                "__gt__",
                "__ge__",
                "__call__",
                "__getitem__",
                "__setitem__",
                "__cast_from__",
                "__contains__",
                "__iter__",
                "__iter_ref__",
                "__iter_mut__",
                "__next__",
            };
            for (const std::string_view Candidate : Known)
            {
                if (Candidate == Name)
                {
                    return true;
                }
            }
            return false;
        }

        bool isReservedDunderIdentifier(std::string_view Name) noexcept
        {
            return Name.size() >= 5U && Name.starts_with("__") && Name.ends_with("__");
        }

        std::uint64_t targetBitForDecl(const SemDeclHeader& Header, DeclContainerKind ContainerKind) noexcept
        {
            switch (Header.Kind)
            {
            case SemDeclKind::Function:
                return ContainerKind == DeclContainerKind::LocalBlock ? MetaTargetBit::LocalFunc : MetaTargetBit::TopLevelFunc;
            case SemDeclKind::GlobalVar:
                return MetaTargetBit::TopLevelVar;
            case SemDeclKind::Field:
            case SemDeclKind::StaticField:
                return MetaTargetBit::Field;
            case SemDeclKind::Method:
            case SemDeclKind::Constructor:
            case SemDeclKind::InitHookMethod:
            case SemDeclKind::DeinitMethod:
                return ContainerKind == DeclContainerKind::InterfaceBody ? MetaTargetBit::InterfaceFunc : MetaTargetBit::MemberFunc;
            case SemDeclKind::Struct:
                return MetaTargetBit::Struct;
            case SemDeclKind::Class:
                return MetaTargetBit::Class;
            case SemDeclKind::Union:
                return MetaTargetBit::Union;
            case SemDeclKind::Enum:
                return MetaTargetBit::Enum;
            case SemDeclKind::Interface:
                return MetaTargetBit::Interface;
            case SemDeclKind::TypeAlias:
                return ContainerKind == DeclContainerKind::LocalBlock ? MetaTargetBit::LocalTypeAlias : (ContainerKind == DeclContainerKind::ModuleTopLevel ? MetaTargetBit::TypeAlias : MetaTargetBit::MemberTypeAlias);
            case SemDeclKind::Extend:
                return MetaTargetBit::Extend;
            case SemDeclKind::Attribute:
                return MetaTargetBit::Attribute;
            case SemDeclKind::Decorator:
                return MetaTargetBit::Decorator;
            case SemDeclKind::EnumVariant:
                return MetaTargetBit::EnumCase;
            default:
                return 0U;
            }
        }

        std::uint8_t scopeIndexForContainer(DeclContainerKind Kind) noexcept
        {
            if (Kind == DeclContainerKind::ModuleTopLevel)
            {
                return 0U;
            }
            if (Kind == DeclContainerKind::LocalBlock)
            {
                return 2U;
            }
            return 1U;
        }

        std::span<const frontend::ast::Attribute> rawAttributesOfDecl(const frontend::ast::Decl* AstDecl) noexcept
        {
            if (AstDecl == nullptr)
            {
                return {};
            }
            switch (AstDecl->getKind())
            {
            case frontend::ast::DeclKind::Func:
                return frontend::ast::cast<frontend::ast::FuncDecl>(AstDecl)->modifiers().Attributes;
            case frontend::ast::DeclKind::Var:
                return frontend::ast::cast<frontend::ast::VarDecl>(AstDecl)->modifiers().Attributes;
            case frontend::ast::DeclKind::CompositeType:
                return frontend::ast::cast<frontend::ast::CompositeTypeDecl>(AstDecl)->modifiers().Attributes;
            case frontend::ast::DeclKind::Interface:
                return frontend::ast::cast<frontend::ast::InterfaceDecl>(AstDecl)->modifiers().Attributes;
            case frontend::ast::DeclKind::TypeAlias:
                return frontend::ast::cast<frontend::ast::TypeAliasDecl>(AstDecl)->modifiers().Attributes;
            case frontend::ast::DeclKind::Extend:
                return frontend::ast::cast<frontend::ast::ExtendDecl>(AstDecl)->modifiers().Attributes;
            case frontend::ast::DeclKind::Attribute:
                return frontend::ast::cast<frontend::ast::AttributeDecl>(AstDecl)->modifiers().Attributes;
            case frontend::ast::DeclKind::Decorator:
                return frontend::ast::cast<frontend::ast::DecoratorDecl>(AstDecl)->modifiers().Attributes;
            case frontend::ast::DeclKind::EnumCase:
                return frontend::ast::cast<frontend::ast::EnumCaseDecl>(AstDecl)->Attributes;
            default:
                return {};
            }
        }

        bool isAttrTestTagged(SemaSession& Session, ScopeId Scope, const frontend::ast::FuncDecl& Fn)
        {
            const auto& Names = Session.nameResolver();
            static_cast<void>(Names);
            for (const frontend::ast::Attribute& Group : Fn.modifiers().Attributes)
            {
                for (const frontend::ast::AttrItem& Item : Group.Items)
                {
                    const auto Segments = Item.Path.Segments;
                    if (Segments.empty())
                    {
                        continue;
                    }
                    bool AllIdents = true;
                    std::vector<core::Name> PathSegs;
                    PathSegs.reserve(Segments.size());
                    for (const auto& Seg : Segments)
                    {
                        if (!Seg.isIdentifier())
                        {
                            AllIdents = false;
                            break;
                        }
                        PathSegs.push_back(Seg.identifier());
                    }
                    if (!AllIdents)
                    {
                        continue;
                    }

                    hir::DefId AttrDefId;
                    if (PathSegs.size() == 1U)
                    {
                        const auto Lookup = Session.nameResolver().lookupUnqualified(Scope, PathSegs[0], {}, 0U);
                        if (Lookup.has_value() && Lookup->Kind == LookupOutcomeKind::Decls && Lookup->Decls.size() == 1U)
                        {
                            AttrDefId = Lookup->Decls.front();
                        }
                    }
                    else
                    {
                        const auto Qual = Session.nameResolver().resolveQualifiedPath(Scope, PathSegs, {}, 0U, {}, {});
                        if (Qual.has_value() && Qual->Kind == LookupOutcomeKind::Decls && Qual->Decls.size() == 1U)
                        {
                            AttrDefId = Qual->Decls.front();
                        }
                    }

                    if (AttrDefId.valid())
                    {
                        if (const AttributeDef* AttrDef = Session.findAttributeDef(AttrDefId); AttrDef != nullptr && AttrDef->BuiltinKind == BuiltinAttrKind::Test)
                        {
                            return true;
                        }
                    }
                }
            }
            return false;
        }
    } // namespace

    DeclExpander::DeclExpander(SemaSession& Session, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder)
        : Session(Session),
          AttrResolver(AttrResolver),
          AttrDecoder(AttrDecoder),
          Paths(Session),
          Imports(Session, Paths)
    {
    }

    bool DeclExpander::collectModuleImports(ModuleId Module)
    {
        const auto* Mod = Session.getSourceModule(Module);
        return Mod == nullptr || Mod->astRoot() == nullptr || Imports.collectModuleImports(Module, Mod->astRoot()->Items);
    }

    bool DeclExpander::preregisterStaticDecls(ExpandedContainer& Record, std::span<const frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain)
    {
        const ModuleId OwnerMod = Session.nameResolver().scope(Record.ContainerScope).OwnerModule;
        core::SourceId Source;
        if (const SourceModuleProvider* SrcMod = Session.getSourceModule(OwnerMod))
        {
            Source = SrcMod->sourceId();
        }

        bool AllOk = true;
        for (const frontend::ast::Decl* DeclNode : RawDecls)
        {
            if (DeclNode == nullptr)
            {
                continue;
            }
            if (DeclNode->getKind() == frontend::ast::DeclKind::DirectImport || DeclNode->getKind() == frontend::ast::DeclKind::FromImport || DeclNode->getKind() == frontend::ast::DeclKind::Error)
            {
                continue;
            }

            if (DeclNode->getKind() == frontend::ast::DeclKind::Func)
            {
                const auto* Fn = frontend::ast::cast<frontend::ast::FuncDecl>(DeclNode);
                if (Record.Kind == DeclContainerKind::ModuleTopLevel && !Session.options().IsUnitTestBuild && isAttrTestTagged(Session, Record.ContainerScope, *Fn))
                {
                    continue;
                }
                if (!Fn->Name.isIdentifier())
                {
                    continue;
                }

                SemDeclHeader Header;
                Header.OwnerDef = Record.ContainerDef;
                Header.LexicalScope = Record.ContainerScope;
                Header.Kind = Record.Kind == DeclContainerKind::ModuleTopLevel || Record.Kind == DeclContainerKind::LocalBlock ? SemDeclKind::Function : SemDeclKind::Method;
                Header.Name = Fn->Name.identifier();
                Header.Visibility = Fn->modifiers().Visibility;
                Header.IsStatic = Fn->modifiers().IsStatic;
                Header.IsComptime = Fn->modifiers().IsComptime;
                Header.IsAsync = Fn->modifiers().IsAsync;
                Header.IsGenerator = Fn->modifiers().IsGenerator;
                Header.IsTemplate = Fn->modifiers().Template != nullptr;
                Header.Hygiene = BaseHygiene;
                Header.BodyHygiene = BaseHygiene;
                Header.Origin.Source = Source;
                Header.Origin.Span = Fn->getSourceRange();
                Header.Origin.KeywordOriginModule = OwnerMod;
                Header.Origin.KeywordTokenOrdinal = Fn->Introducer.PrePruneOrdinal;
                Header.Origin.ExpansionChain = Chain;
                Header.AstDecl = Fn;

                const hir::DefId Def = Session.allocateDefId(OwnerMod, std::move(Header));
                ScopeBindingEntry Entry;
                Entry.Def = Def;
                Entry.Hygiene = BaseHygiene;
                if (!Session.nameResolver().declareSymbol(Record.ContainerScope, Fn->Name.identifier(), Entry, Source, Fn->Name.Span))
                {
                    AllOk = false;
                }
                Record.OrderedDecls.push_back(Def);
                Record.DeclarationPositions.emplace_back();
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::Var)
            {
                const auto* Var = frontend::ast::cast<frontend::ast::VarDecl>(DeclNode);
                for (const frontend::ast::VarBinding& Binding : Var->Bindings)
                {
                    if (Binding.Target == nullptr || Binding.Target->isTuple())
                    {
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Binding.Span, {}, "top-level tuple binding"));
                        AllOk = false;
                        continue;
                    }
                    const frontend::ast::BindingName* BName = Binding.Target->name();
                    if (BName == nullptr || !BName->isIdentifier())
                    {
                        continue;
                    }

                    SemDeclHeader Header;
                    Header.OwnerDef = Record.ContainerDef;
                    Header.LexicalScope = Record.ContainerScope;
                    Header.Kind = Record.Kind == DeclContainerKind::ModuleTopLevel ? SemDeclKind::GlobalVar : (Var->modifiers().IsStatic ? SemDeclKind::StaticField : SemDeclKind::Field);
                    Header.Name = BName->identifier();
                    Header.Visibility = Var->modifiers().Visibility;
                    Header.IsStatic = Var->modifiers().IsStatic;
                    Header.IsComptime = Var->modifiers().IsComptime;
                    Header.Hygiene = BaseHygiene;
                    Header.BodyHygiene = BaseHygiene;
                    Header.Origin.Source = Source;
                    Header.Origin.Span = Binding.Span;
                    Header.Origin.KeywordOriginModule = OwnerMod;
                    Header.Origin.KeywordTokenOrdinal = Var->Introducer.PrePruneOrdinal;
                    Header.Origin.ExpansionChain = Chain;
                    Header.AstDecl = Var;

                    const hir::DefId Def = Session.allocateDefId(OwnerMod, std::move(Header));
                    SemVarDetail Detail;
                    Detail.IsMutable = Var->Mutability == frontend::ast::MutabilityKind::Var;
                    Detail.IsConst = Var->Mutability == frontend::ast::MutabilityKind::Const;
                    Detail.HasInitializer = Binding.Init != nullptr;
                    Detail.TypeSyntax = Binding.Type;
                    Detail.DefaultExprAst = Binding.Init;
                    Detail.DefinitionScope = Record.ContainerScope;
                    Session.storeVarDetail(Def, std::move(Detail));

                    ScopeBindingEntry Entry;
                    Entry.Def = Def;
                    Entry.Hygiene = BaseHygiene;
                    Entry.IsValueBinding = true;
                    Entry.IsComptimeConst = Var->modifiers().IsComptime && Var->Mutability == frontend::ast::MutabilityKind::Const;
                    Entry.IsComptimeVar = Var->modifiers().IsComptime && Var->Mutability == frontend::ast::MutabilityKind::Var;
                    if (!Session.nameResolver().declareSymbol(Record.ContainerScope, BName->identifier(), Entry, Source, BName->Span))
                    {
                        AllOk = false;
                    }
                    Record.OrderedDecls.push_back(Def);
                    Record.DeclarationPositions.emplace_back();
                }
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::TypeAlias)
            {
                const auto* Alias = frontend::ast::cast<frontend::ast::TypeAliasDecl>(DeclNode);
                if (!Alias->Name.isIdentifier())
                {
                    continue;
                }
                SemDeclHeader Header;
                Header.OwnerDef = Record.ContainerDef;
                Header.LexicalScope = Record.ContainerScope;
                Header.Kind = SemDeclKind::TypeAlias;
                Header.Name = Alias->Name.identifier();
                Header.Visibility = Alias->modifiers().Visibility;
                Header.IsTemplate = Alias->modifiers().Template != nullptr;
                Header.Hygiene = BaseHygiene;
                Header.BodyHygiene = BaseHygiene;
                Header.Origin.Source = Source;
                Header.Origin.Span = Alias->getSourceRange();
                Header.Origin.KeywordOriginModule = OwnerMod;
                Header.Origin.KeywordTokenOrdinal = Alias->Introducer.PrePruneOrdinal;
                Header.Origin.ExpansionChain = Chain;
                Header.AstDecl = Alias;

                const hir::DefId Def = Session.allocateDefId(OwnerMod, std::move(Header));
                ScopeBindingEntry Entry;
                Entry.Def = Def;
                Entry.Hygiene = BaseHygiene;
                if (!Session.nameResolver().declareSymbol(Record.ContainerScope, Alias->Name.identifier(), Entry, Source, Alias->Name.Span))
                {
                    AllOk = false;
                }
                Record.OrderedDecls.push_back(Def);
                Record.DeclarationPositions.emplace_back();
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::CompositeType)
            {
                const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(DeclNode);
                if (!Comp->Name.isIdentifier())
                {
                    continue;
                }
                SemDeclHeader Header;
                Header.OwnerDef = Record.ContainerDef;
                Header.LexicalScope = Record.ContainerScope;
                switch (Comp->TypeKind)
                {
                case frontend::ast::CompositeTypeKind::Struct:
                    Header.Kind = SemDeclKind::Struct;
                    break;
                case frontend::ast::CompositeTypeKind::Class:
                    Header.Kind = SemDeclKind::Class;
                    break;
                case frontend::ast::CompositeTypeKind::Union:
                    Header.Kind = SemDeclKind::Union;
                    break;
                case frontend::ast::CompositeTypeKind::Enum:
                    Header.Kind = SemDeclKind::Enum;
                    break;
                }
                Header.Name = Comp->Name.identifier();
                Header.Visibility = Comp->modifiers().Visibility;
                Header.IsTemplate = Comp->modifiers().Template != nullptr;
                Header.IsOpaqueFfi = !Comp->Members.has_value();
                Header.Hygiene = BaseHygiene;
                Header.BodyHygiene = BaseHygiene;
                Header.Origin.Source = Source;
                Header.Origin.Span = Comp->getSourceRange();
                Header.Origin.KeywordOriginModule = OwnerMod;
                Header.Origin.KeywordTokenOrdinal = Comp->Introducer.PrePruneOrdinal;
                Header.Origin.ExpansionChain = Chain;
                Header.AstDecl = Comp;

                const hir::DefId Def = Session.allocateDefId(OwnerMod, std::move(Header));
                ScopeBindingEntry Entry;
                Entry.Def = Def;
                Entry.Hygiene = BaseHygiene;
                if (!Session.nameResolver().declareSymbol(Record.ContainerScope, Comp->Name.identifier(), Entry, Source, Comp->Name.Span))
                {
                    AllOk = false;
                }
                Record.OrderedDecls.push_back(Def);
                Record.DeclarationPositions.emplace_back();
            }
            else
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, DeclNode->getSourceRange(), {}, std::string(frontend::ast::declKindName(DeclNode->getKind()))));
                AllOk = false;
            }
        }

        return AllOk;
    }

    bool DeclExpander::expandModuleScc(std::span<const ModuleId> SccModules)
    {
        struct PendingModule
        {
                ModuleId ModId;
                SourceModuleProvider* SrcMod = nullptr;
                ExpandedContainer Record;
                bool PreregOk = true;
                bool ImportOk = true;
        };

        bool AllOk = true;
        std::vector<PendingModule> Pending;
        Pending.reserve(SccModules.size());

        // 1. Preregister all static declarations across every module in the SCC.
        for (const ModuleId ModId : SccModules)
        {
            SourceModuleProvider* SrcMod = Session.getSourceModule(ModId);
            if (SrcMod == nullptr || SrcMod->astRoot() == nullptr)
            {
                continue;
            }
            const hir::DefId ModDef = SrcMod->moduleDef();
            const QueryKey Key = QueryKey::makeDecl(QueryKind::ExpandDeclScope, ModDef, nullptr);
            const QueryStatus ExistingStatus = Session.queryEngine().statusOf(Key);
            if (ExistingStatus == QueryStatus::Completed)
            {
                continue;
            }
            if (ExistingStatus == QueryStatus::Failed)
            {
                AllOk = false;
                continue;
            }

            PendingModule Entry;
            Entry.ModId = ModId;
            Entry.SrcMod = SrcMod;
            Entry.Record.ContainerDef = ModDef;
            Entry.Record.Kind = DeclContainerKind::ModuleTopLevel;
            Entry.Record.ContainerScope = SrcMod->rootScope();

            const HygieneId RootHygiene = Session.hygieneTable().rootHygieneForModule(ModId);
            Entry.PreregOk = preregisterStaticDecls(Entry.Record, SrcMod->astRoot()->Items, RootHygiene);
            Pending.push_back(std::move(Entry));
        }

        // 2. Bind direct imports and from-imports across the SCC before attribute evaluation.
        for (PendingModule& Entry : Pending)
        {
            Entry.ImportOk = Imports.bindModuleImports(Entry.ModId, Entry.SrcMod->astRoot()->Items, SccModules);
        }
        AllOk = Imports.rebindDeferredSameSccImports(SccModules, true) && AllOk;

        // 3. Evaluate attributes and context rules per module under isolated ExpandDeclScope queries.
        for (PendingModule& Entry : Pending)
        {
            const hir::DefId ModDef = Entry.SrcMod->moduleDef();
            const QueryKey Key = QueryKey::makeDecl(QueryKind::ExpandDeclScope, ModDef, nullptr);
            QueryGuard Guard(Session.queryEngine(), Key, Entry.SrcMod->sourceId(), core::SourceRange{});
            if (Guard.enterResult() != QueryEnterResult::Entered)
            {
                if (Guard.enterResult() != QueryEnterResult::CacheHitCompleted)
                {
                    AllOk = false;
                }
                continue;
            }

            bool ModuleOk = Entry.PreregOk && Entry.ImportOk;
            for (const hir::DefId MemberDef : Entry.Record.OrderedDecls)
            {
                SemDeclHeader* Header = Session.getMutableDeclHeader(MemberDef);
                if (Header == nullptr)
                {
                    continue;
                }

                const std::span<const frontend::ast::Attribute> RawAttrs = rawAttributesOfDecl(Header->AstDecl);
                if (!RawAttrs.empty())
                {
                    const std::uint64_t TargetBit = targetBitForDecl(*Header, Entry.Record.Kind);
                    const std::span<const AppliedAttribute> EvalAttrs = AttrResolver.evalDeclAttributes(InstantiatedDeclKey{MemberDef, nullptr}, Entry.Record.ContainerScope, RawAttrs, TargetBit, scopeIndexForContainer(Entry.Record.Kind), Header->IsTemplate);
                    Header->AppliedAttrs = EvalAttrs;
                    const std::uint64_t AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                    Header->InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask() | AllowMask;
                    DeclAttrSummary Summary;
                    if (!AttrDecoder.decodePreSignatureForDecl(MemberDef, nullptr, EvalAttrs, Summary))
                    {
                        ModuleOk = false;
                    }
                }
                else
                {
                    Header->InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask();
                }

                if (!validateDeclContextRules(Entry.Record.Kind, false, MemberDef))
                {
                    ModuleOk = false;
                }
            }

            assignDeterministicExpandedOrders(Entry.Record);
            const auto Status = Guard.finish(ModuleOk ? QueryOutcome::Success : QueryOutcome::Failure);
            if (Status == QueryStatus::NotStarted || Session.options().Cancel.isCancelled())
            {
                AllOk = false;
                continue;
            }
            Entry.Record.ExpansionCompleted = Status == QueryStatus::Completed;
            AllOk = Entry.Record.ExpansionCompleted && AllOk;
            Session.storeExpandedContainer(ModDef, nullptr, std::move(Entry.Record));
        }

        return AllOk;
    }

    const ExpandedContainer* DeclExpander::expandContainerOnDemand(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        static_cast<void>(TriggerSource);
        static_cast<void>(TriggerSpan);
        return findExpandedContainer(ContainerDef, InstanceKey);
    }

    bool DeclExpander::validateDeclContextRules(DeclContainerKind ContainerKind, bool IsInsideLocalType, hir::DefId MemberDef)
    {
        static_cast<void>(IsInsideLocalType);
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(MemberDef);
        if (Header == nullptr)
        {
            return true;
        }

        bool Ok = true;
        const std::string NameStr = Header->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header->Name)) : std::string{};

        if (isReservedDunderIdentifier(NameStr) && !isKnownDunderProtocolName(NameStr))
        {
            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaUnknownReservedDunderName>(Header->Origin.Source, Header->Origin.Span, {}, NameStr));
            Ok = false;
        }

        if (Header->Kind == SemDeclKind::GlobalVar)
        {
            const SemVarDetail* Var = Session.findVarDetail(MemberDef);
            if (Var != nullptr)
            {
                if (Header->IsComptime && Var->IsMutable && ContainerKind != DeclContainerKind::LocalBlock)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeVarInvalidScope>(Header->Origin.Source, Header->Origin.Span, {}));
                    Ok = false;
                }
                if (Header->IsComptime && Var->IsConst && !Var->HasInitializer)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaComptimeConstMissingInit>(Header->Origin.Source, Header->Origin.Span, {}, NameStr));
                    Ok = false;
                }
                const bool IsImport = Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsLinkImport;
                if (!Header->IsComptime && !IsImport && !Var->HasInitializer)
                {
                    static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaRuntimeGlobalMissingInit>(Header->Origin.Source, Header->Origin.Span, {}, NameStr));
                    Ok = false;
                }
            }
        }

        if (ContainerKind == DeclContainerKind::LocalBlock)
        {
            if (Header->IsStatic || Header->Visibility != frontend::ast::VisibilityKind::Default)
            {
                static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaLocalStaticOrVisForbidden>(Header->Origin.Source, Header->Origin.Span, {}, NameStr, "local block"));
                Ok = false;
            }
        }

        return Ok;
    }

    const ExpandedContainer* DeclExpander::findExpandedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey) const noexcept
    {
        return Session.findExpandedContainer(ContainerDef, InstanceKey);
    }

    std::expected<const ExpandedContainer*, ModuleLoadError> DeclExpander::getExpandedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey)
    {
        return Session.getExpandedContainer(ContainerDef, InstanceKey);
    }

    void DeclExpander::assignDeterministicExpandedOrders(ExpandedContainer& Record)
    {
        for (std::uint32_t Index = 0; Index < Record.OrderedDecls.size(); ++Index)
        {
            if (SemDeclHeader* Header = Session.getMutableDeclHeader(Record.OrderedDecls[Index]))
            {
                Header->ExpandedOrder = Index;
            }
            if (Index < Record.DeclarationPositions.size())
            {
                Record.DeclarationPositions[Index].ExpandedOrder = Index;
            }
        }
    }
} // namespace ink::sema
