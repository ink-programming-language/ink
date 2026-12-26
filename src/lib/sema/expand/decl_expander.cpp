#include "ink/sema/expand/decl_expander.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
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

namespace ink::sema
{
    namespace
    {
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

        AttributeScope attributeScopeForContainer(DeclContainerKind Kind) noexcept
        {
            if (Kind == DeclContainerKind::ModuleTopLevel)
            {
                return AttributeScope::TopLevel;
            }
            if (Kind == DeclContainerKind::LocalBlock)
            {
                return AttributeScope::Local;
            }
            return AttributeScope::Member;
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
    } // namespace

    DeclExpander::DeclExpander(SemaSession& Session, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder)
        : Session(Session),
          AttrResolver(AttrResolver),
          AttrDecoder(AttrDecoder),
          Paths(Session),
          Imports(Session, Paths)
    {
    }

    void DeclExpander::registerBuiltinAttributes(SemaSession& Session, ModuleId BuiltinModule)
    {
        SourceModuleProvider* BuiltinMod = Session.getSourceModule(BuiltinModule);
        INK_CHECK(BuiltinMod != nullptr);
        if (!BuiltinMod->rootScope().valid())
        {
            const ScopeId PreludeScope = Session.nameResolver().createScope({}, BuiltinModule, ScopeKind::Prelude);
            const ScopeId RootScope = Session.nameResolver().createScope(PreludeScope, BuiltinModule, ScopeKind::ModuleRoot, BuiltinMod->moduleDef());
            BuiltinMod->setRootScope(RootScope);
        }
        const ScopeId RootScope = BuiltinMod->rootScope();
        const HygieneId RootHygiene = Session.hygieneTable().rootHygieneForModule(BuiltinModule);

        for (const auto& AttrDesc : builtinAttributes())
        {
            const core::Name Name = core::NamePool::instance().intern(AttrDesc.Name);
            if (Session.nameResolver().scope(RootScope).Symbols.contains(Name))
            {
                continue;
            }
            SemDeclHeader Header;
            Header.OwnerDef = BuiltinMod->moduleDef();
            Header.LexicalScope = RootScope;
            Header.Kind = SemDeclKind::Attribute;
            Header.Name = Name;
            Header.Visibility = frontend::ast::VisibilityKind::Public;
            Header.Hygiene = RootHygiene;
            Header.Origin.KeywordOriginModule = BuiltinModule;
            const hir::DefId Def = Session.allocateDefId(BuiltinModule, std::move(Header));

            AttributeDef Attr;
            Attr.AttrDefId = Def;
            Attr.BuiltinKind = AttrDesc.Kind;
            Attr.TargetMaskByScope = AttrDesc.Masks;
            Attr.IsRepeatable = AttrDesc.Repeatable;
            Attr.RawIdentifierArgs = AttrDesc.Shape == BuiltinArgShape::LintNames;
            static_cast<void>(Session.registerCustomAttribute(Attr));

            ScopeBindingEntry Entry;
            Entry.Def = Def;
            Entry.Hygiene = RootHygiene;
            Session.nameResolver().scope(RootScope).Symbols[Name].push_back(Entry);
        }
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

        const bool SelectTests = Record.Kind == DeclContainerKind::ModuleTopLevel && !Session.options().IsUnitTestBuild;
        const auto Aliases = SelectTests ? Imports.builtinAliases(OwnerMod) : BuiltinImportAliases{};
        bool AllOk = true;

        const auto RegisterDecl = [&](SemDeclHeader Header, core::SourceRange NameSpan, ScopeBindingEntry Entry) -> hir::DefId
        {
            Header.OwnerDef = Record.ContainerDef;
            Header.LexicalScope = Record.ContainerScope;
            Header.Hygiene = BaseHygiene;
            Header.BodyHygiene = BaseHygiene;
            Header.Origin.Source = Source;
            Header.Origin.KeywordOriginModule = OwnerMod;
            Header.Origin.ExpansionChain = Chain;
            const core::Name DeclName = Header.Name;
            const hir::DefId Def = Session.allocateDefId(OwnerMod, std::move(Header));
            Entry.Def = Def;
            Entry.Hygiene = BaseHygiene;
            if (!Session.nameResolver().declareSymbol(Record.ContainerScope, DeclName, Entry, Source, NameSpan))
            {
                AllOk = false;
            }
            Record.OrderedDecls.push_back(Def);
            Record.DeclarationPositions.emplace_back();
            return Def;
        };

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
                if (SelectTests && AttrResolver.hasBuiltinAttribute(Record.ContainerScope, Fn->modifiers().Attributes, BuiltinAttrKind::Test, Aliases))
                {
                    continue;
                }
                if (!Fn->Name.isIdentifier())
                {
                    continue;
                }

                SemDeclHeader Header;
                Header.Kind = Record.Kind == DeclContainerKind::ModuleTopLevel || Record.Kind == DeclContainerKind::LocalBlock ? SemDeclKind::Function : SemDeclKind::Method;
                Header.Name = Fn->Name.identifier();
                Header.Visibility = Fn->modifiers().Visibility;
                Header.IsStatic = Fn->modifiers().IsStatic;
                Header.IsComptime = Fn->modifiers().IsComptime;
                Header.IsAsync = Fn->modifiers().IsAsync;
                Header.IsGenerator = Fn->modifiers().IsGenerator;
                Header.IsTemplate = Fn->modifiers().Template != nullptr;
                Header.Origin.Span = Fn->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = Fn->Introducer.PrePruneOrdinal;
                Header.AstDecl = Fn;
                static_cast<void>(RegisterDecl(std::move(Header), Fn->Name.Span, ScopeBindingEntry{}));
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
                    Header.Kind = Record.Kind == DeclContainerKind::ModuleTopLevel ? SemDeclKind::GlobalVar : (Var->modifiers().IsStatic ? SemDeclKind::StaticField : SemDeclKind::Field);
                    Header.Name = BName->identifier();
                    Header.Visibility = Var->modifiers().Visibility;
                    Header.IsStatic = Var->modifiers().IsStatic;
                    Header.IsComptime = Var->modifiers().IsComptime;
                    Header.Origin.Span = Binding.Span;
                    Header.Origin.KeywordTokenOrdinal = Var->Introducer.PrePruneOrdinal;
                    Header.AstDecl = Var;

                    ScopeBindingEntry Entry;
                    Entry.IsValueBinding = true;
                    Entry.IsComptimeConst = Var->modifiers().IsComptime && Var->Mutability == frontend::ast::MutabilityKind::Const;
                    Entry.IsComptimeVar = Var->modifiers().IsComptime && Var->Mutability == frontend::ast::MutabilityKind::Var;
                    const hir::DefId Def = RegisterDecl(std::move(Header), BName->Span, Entry);

                    SemVarDetail Detail;
                    Detail.IsMutable = Var->Mutability == frontend::ast::MutabilityKind::Var;
                    Detail.IsConst = Var->Mutability == frontend::ast::MutabilityKind::Const;
                    Detail.HasInitializer = Binding.Init != nullptr;
                    Detail.TypeSyntax = Binding.Type;
                    Detail.DefaultExprAst = Binding.Init;
                    Detail.DefinitionScope = Record.ContainerScope;
                    Session.storeVarDetail(Def, std::move(Detail));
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
                Header.Kind = SemDeclKind::TypeAlias;
                Header.Name = Alias->Name.identifier();
                Header.Visibility = Alias->modifiers().Visibility;
                Header.IsTemplate = Alias->modifiers().Template != nullptr;
                Header.Origin.Span = Alias->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = Alias->Introducer.PrePruneOrdinal;
                Header.AstDecl = Alias;
                static_cast<void>(RegisterDecl(std::move(Header), Alias->Name.Span, ScopeBindingEntry{}));
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::CompositeType)
            {
                const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(DeclNode);
                if (!Comp->Name.isIdentifier())
                {
                    continue;
                }
                SemDeclHeader Header;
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
                Header.Origin.Span = Comp->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = Comp->Introducer.PrePruneOrdinal;
                Header.AstDecl = Comp;
                static_cast<void>(RegisterDecl(std::move(Header), Comp->Name.Span, ScopeBindingEntry{}));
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
                bool AttrsOk = true;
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

        // 2. Bind external and namespace imports first; same-SCC from-imports wait until #[init] attributes are decoded.
        for (PendingModule& Entry : Pending)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            Entry.ImportOk = Imports.bindModuleImports(Entry.ModId, Entry.SrcMod->astRoot()->Items, SccModules);
        }

        // 3. Evaluate and decode declaration & import attributes across the SCC before resolving same-SCC from-imports.
        for (PendingModule& Entry : Pending)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
            const std::uint64_t ErrorsBeforeModuleAttrs = Session.diagEmitter().hardErrorCount();
            for (const frontend::ast::Decl* ItemDecl : Entry.SrcMod->astRoot()->Items)
            {
                if (ItemDecl == nullptr)
                {
                    continue;
                }
                std::span<const frontend::ast::Attribute> ImportAttrs;
                if (const auto* Direct = frontend::ast::dynCast<frontend::ast::DirectImportDecl>(ItemDecl))
                {
                    ImportAttrs = Direct->Attributes;
                }
                else if (const auto* From = frontend::ast::dynCast<frontend::ast::FromImportDecl>(ItemDecl))
                {
                    ImportAttrs = From->Attributes;
                }
                if (!ImportAttrs.empty())
                {
                    SyntaxMountTarget Mount;
                    const auto EvalAttrs = AttrResolver.evalSyntaxNodeAttributes(Mount, Entry.Record.ContainerScope, ImportAttrs, MetaTargetBit::Import, AttributeScope::TopLevel, false);
                    static_cast<void>(AttrResolver.collectAllowLintMask(EvalAttrs));
                }
            }
            for (const hir::DefId MemberDef : Entry.Record.OrderedDecls)
            {
                if (Session.options().Cancel.isCancelled())
                {
                    return false;
                }
                SemDeclHeader* Header = Session.getMutableDeclHeader(MemberDef);
                if (Header == nullptr)
                {
                    continue;
                }

                const std::span<const frontend::ast::Attribute> RawAttrs = rawAttributesOfDecl(Header->AstDecl);
                if (!RawAttrs.empty())
                {
                    const std::uint64_t TargetBit = targetBitForDecl(*Header, Entry.Record.Kind);
                    const std::uint64_t ErrorsBeforeEval = Session.diagEmitter().hardErrorCount();
                    const std::span<const AppliedAttribute> EvalAttrs = AttrResolver.evalDeclAttributes(InstantiatedDeclKey{MemberDef, nullptr}, Entry.Record.ContainerScope, RawAttrs, TargetBit, attributeScopeForContainer(Entry.Record.Kind), Header->IsTemplate);
                    if (Session.diagEmitter().hardErrorCount() > ErrorsBeforeEval)
                    {
                        Entry.AttrsOk = false;
                    }
                    Header->AppliedAttrs = EvalAttrs;
                    const std::uint64_t AllowMask = AttrResolver.collectAllowLintMask(EvalAttrs);
                    Header->InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask() | AllowMask;
                    DeclAttrSummary Summary;
                    if (!AttrDecoder.decodePreSignatureForDecl(MemberDef, nullptr, EvalAttrs, Summary))
                    {
                        Entry.AttrsOk = false;
                    }
                }
                else
                {
                    Header->InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask();
                }
            }
            if (Session.diagEmitter().hardErrorCount() > ErrorsBeforeModuleAttrs)
            {
                Entry.AttrsOk = false;
            }
        }

        // 4. Finalize deferred same-SCC imports (now seeing decoded #[init] hooks) and commit ExpandDeclScope per module.
        for (PendingModule& Entry : Pending)
        {
            if (Session.options().Cancel.isCancelled())
            {
                return false;
            }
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

            const std::uint64_t HardErrorsBefore = Session.diagEmitter().hardErrorCount();
            const bool DeferredImportOk = Imports.rebindDeferredSameSccImports(std::span<const ModuleId>(&Entry.ModId, 1U), true);
            bool ModuleOk = Entry.PreregOk && Entry.ImportOk && Entry.AttrsOk && DeferredImportOk;
            for (const hir::DefId MemberDef : Entry.Record.OrderedDecls)
            {
                if (!validateDeclContextRules(Entry.Record.Kind, false, MemberDef))
                {
                    ModuleOk = false;
                }
            }

            assignDeterministicExpandedOrders(Entry.Record);
            const bool SucceededWithoutErrors = ModuleOk && Session.diagEmitter().hardErrorCount() == HardErrorsBefore;
            if (SucceededWithoutErrors)
            {
                Entry.Record.ExpansionCompleted = true;
                Session.storeExpandedContainer(ModDef, nullptr, std::move(Entry.Record));
                const auto Status = Guard.finish(QueryOutcome::Success);
                if (Status != QueryStatus::Completed)
                {
                    AllOk = false;
                }
            }
            else
            {
                const auto Status = Guard.finish(QueryOutcome::Failure);
                AllOk = false;
                if (Status == QueryStatus::Failed && !Session.options().Cancel.isCancelled())
                {
                    Entry.Record.ExpansionCompleted = false;
                    Session.storeExpandedContainer(ModDef, nullptr, std::move(Entry.Record));
                }
            }
        }

        return AllOk;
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
