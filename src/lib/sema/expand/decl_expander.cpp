#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include <ranges>

namespace ink::sema
{
    namespace
    {
        std::uint64_t targetBitForDecl(const SemDeclHeader& Header, ScopeKind ContainerKind) noexcept
        {
            const std::uint64_t TypePosition = ContainerKind == ScopeKind::NominalBody ? MetaTargetBit::MemberType : (ContainerKind == ScopeKind::LexicalBlock ? MetaTargetBit::LocalType : 0U);
            switch (Header.Kind)
            {
            case SemDeclKind::Function:
                return ContainerKind == ScopeKind::LexicalBlock ? MetaTargetBit::LocalFunc : MetaTargetBit::TopLevelFunc;
            case SemDeclKind::GlobalVar:
                return MetaTargetBit::TopLevelVar;
            case SemDeclKind::Field:
            case SemDeclKind::StaticField:
                return MetaTargetBit::Field;
            case SemDeclKind::Method:
            case SemDeclKind::ExplicitInterfaceImplMethod:
            case SemDeclKind::Constructor:
            case SemDeclKind::InitHookMethod:
            case SemDeclKind::DeinitMethod:
                return ContainerKind == ScopeKind::InterfaceBody ? MetaTargetBit::InterfaceFunc : MetaTargetBit::MemberFunc;
            case SemDeclKind::Struct:
                return MetaTargetBit::Struct | TypePosition;
            case SemDeclKind::Class:
                return MetaTargetBit::Class | TypePosition;
            case SemDeclKind::Union:
                return MetaTargetBit::Union | TypePosition;
            case SemDeclKind::Enum:
                return MetaTargetBit::Enum | TypePosition;
            case SemDeclKind::Interface:
                return MetaTargetBit::Interface | TypePosition;
            case SemDeclKind::TypeAlias:
                return MetaTargetBit::TypeAlias | (ContainerKind == ScopeKind::LexicalBlock ? MetaTargetBit::LocalTypeAlias : (ContainerKind == ScopeKind::ModuleRoot ? 0U : MetaTargetBit::MemberTypeAlias));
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

        AttributeScope attributeScopeForContainer(ScopeKind Kind) noexcept
        {
            INK_RETURN_IF(Kind == ScopeKind::ModuleRoot, AttributeScope::TopLevel);
            INK_RETURN_IF(Kind == ScopeKind::LexicalBlock, AttributeScope::Local);
            return AttributeScope::Member;
        }

        SemDeclKind methodKind(const frontend::ast::FuncDecl& Fn)
        {
            INK_RETURN_IF(Fn.ExplicitInterfaceQualifier != nullptr, SemDeclKind::ExplicitInterfaceImplMethod);
            const auto Name = core::NamePool::instance().text(Fn.Name.identifier());
            INK_RETURN_IF(Name == protocolName(ProtocolMethod::Construct), SemDeclKind::Constructor);
            INK_RETURN_IF(Name == protocolName(ProtocolMethod::Init), SemDeclKind::InitHookMethod);
            INK_RETURN_IF(Name == protocolName(ProtocolMethod::Deinit), SemDeclKind::DeinitMethod);
            return SemDeclKind::Method;
        }

        std::span<const frontend::ast::Attribute> rawAttributesOfDecl(const frontend::ast::Decl* AstDecl) noexcept
        {
            INK_RETURN_IF(AstDecl == nullptr, {});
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
            if (Session.findLoadedDeclHeader(Def)->Kind != SemDeclKind::ExplicitInterfaceImplMethod && !Session.nameResolver().declareSymbol(Record.ContainerScope, DeclName, Entry, Source, NameSpan))
            {
                AllOk = false;
            }
            Record.OrderedDecls.push_back(Def);
            Record.DeclarationPositions.emplace_back();
            return Def;
        };

        hir::DefId PreviousVariant;
        std::uint32_t NextFieldOrdinal = 0;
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
                Header.Kind = Record.Kind == DeclContainerKind::ModuleTopLevel || Record.Kind == DeclContainerKind::LocalBlock ? SemDeclKind::Function : methodKind(*Fn);
                Header.Name = Fn->Name.identifier();
                Header.Visibility = Fn->modifiers().Visibility;
                if (Record.Kind == DeclContainerKind::InterfaceBody && Header.Visibility == frontend::ast::VisibilityKind::Default)
                {
                    if (const auto* Owner = Session.findLoadedDeclHeader(Record.ContainerDef))
                    {
                        Header.Visibility = Owner->Visibility;
                    }
                }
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
            else if (DeclNode->getKind() == frontend::ast::DeclKind::EnumCase)
            {
                const auto* Case = frontend::ast::cast<frontend::ast::EnumCaseDecl>(DeclNode);
                if (Record.Kind != DeclContainerKind::EnumBody)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaEnumCaseOutsideEnum>(Source, Case->getSourceRange());
                    AllOk = false;
                    continue;
                }
                const auto* Owner = Session.findLoadedDeclHeader(Record.ContainerDef);
                for (const auto& Variant : Case->Variants)
                {
                    if (!Variant.Name.isIdentifier())
                    {
                        continue;
                    }
                    SemDeclHeader Header;
                    Header.Kind = SemDeclKind::EnumVariant;
                    Header.Name = Variant.Name.identifier();
                    Header.Visibility = Owner->Visibility;
                    Header.Origin.Span = Variant.Span;
                    Header.Origin.KeywordTokenOrdinal = Variant.Introducer.PrePruneOrdinal;
                    Header.AstDecl = Case;
                    const auto Def = RegisterDecl(std::move(Header), Variant.Name.Span, ScopeBindingEntry{});
                    Session.storeEnumVariantDetail(Def, SemEnumVariantDetail{.HasExplicitValue = Variant.Discriminant != nullptr, .DiscriminantExprAst = Variant.Discriminant, .PreviousVariant = PreviousVariant});
                    PreviousVariant = Def;
                }
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::Var)
            {
                const auto* Var = frontend::ast::cast<frontend::ast::VarDecl>(DeclNode);
                for (const frontend::ast::VarBinding& Binding : Var->Bindings)
                {
                    if (Binding.Target == nullptr || Binding.Target->isTuple())
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Binding.Span, "top-level tuple binding");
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
                    if (Record.Kind != DeclContainerKind::ModuleTopLevel)
                    {
                        Detail.DirectFieldOrdinal = NextFieldOrdinal++;
                    }
                    Detail.Mutability = Var->Mutability;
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
            else if (DeclNode->getKind() == frontend::ast::DeclKind::Interface)
            {
                const auto* Iface = frontend::ast::cast<frontend::ast::InterfaceDecl>(DeclNode);
                if (!Iface->Name.isIdentifier())
                {
                    continue;
                }
                SemDeclHeader Header;
                Header.Kind = SemDeclKind::Interface;
                Header.Name = Iface->Name.identifier();
                Header.Visibility = Iface->modifiers().Visibility;
                Header.IsTemplate = Iface->modifiers().Template != nullptr;
                Header.Origin.Span = Iface->getSourceRange();
                Header.Origin.KeywordTokenOrdinal = Iface->Introducer.PrePruneOrdinal;
                Header.AstDecl = Iface;
                static_cast<void>(RegisterDecl(std::move(Header), Iface->Name.Span, ScopeBindingEntry{}));
            }
            else if (DeclNode->getKind() == frontend::ast::DeclKind::Extend)
            {
                const auto* Ext = frontend::ast::cast<frontend::ast::ExtendDecl>(DeclNode);
                if (Record.Kind != DeclContainerKind::ModuleTopLevel)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, Ext->getSourceRange(), "nested extend declaration");
                    AllOk = false;
                    continue;
                }
                if (Ext->modifiers().Template != nullptr)
                {
                    for (const auto& Param : Ext->modifiers().Template->Params)
                    {
                        if (const auto* Normal = Param.normal(); Normal != nullptr && Normal->DefaultValue != nullptr)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendDefaultTemplateParam>(Source, Param.Span);
                            AllOk = false;
                        }
                    }
                }
                SemDeclHeader Header;
                Header.OwnerDef = Record.ContainerDef;
                Header.LexicalScope = Record.ContainerScope;
                Header.Kind = SemDeclKind::Extend;
                Header.Name = core::NAME_None;
                Header.Visibility = Ext->modifiers().Visibility;
                Header.IsTemplate = Ext->modifiers().Template != nullptr;
                Header.Hygiene = BaseHygiene;
                Header.BodyHygiene = BaseHygiene;
                Header.Origin.Source = Source;
                Header.Origin.Span = Ext->getSourceRange();
                Header.Origin.KeywordOriginModule = OwnerMod;
                Header.Origin.KeywordTokenOrdinal = Ext->Introducer.PrePruneOrdinal;
                Header.Origin.ExpansionChain = Chain;
                Header.AstDecl = Ext;
                const hir::DefId Def = Session.allocateDefId(OwnerMod, std::move(Header));
                Record.OrderedDecls.push_back(Def);
                Record.DeclarationPositions.emplace_back();
                Session.extendRegistry().registerOwnedExtension(OwnerMod, Def);
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Source, DeclNode->getSourceRange(), frontend::ast::declKindName(DeclNode->getKind()));
                AllOk = false;
            }
        }

        return AllOk;
    }

    const DeclAttrSummary* DeclExpander::decodeSourceAttributes(const SemDeclHeader& Header, SemDeclHeader* Initial) const
    {
        const auto Raw = rawAttributesOfDecl(Header.AstDecl);
        INK_RETURN_IF(Raw.empty() || Header.AttributeEvaluationFailed, AttrDecoder.decodePreSignatureForDecl(Header.Def, nullptr, Header.AppliedAttrs));
        const auto Evaluate = [&]()
        {
            const auto Kind = Session.nameResolver().scope(Header.LexicalScope).Kind;
            const auto Before = Session.diagEmitter().hardErrorCount();
            const auto Attrs = AttrResolver.evalDeclAttributes(InstantiatedDeclKey{Header.Def, nullptr}, Header.LexicalScope, Raw, targetBitForDecl(Header, Kind), attributeScopeForContainer(Kind), Header.IsTemplate);
            if (Initial != nullptr)
            {
                Initial->AppliedAttrs = Attrs;
                Initial->InheritedAllowLintMask |= AttrResolver.collectAllowLintMask(Attrs);
                Initial->AttributeEvaluationFailed = Session.diagEmitter().hardErrorCount() > Before;
            }
            return Attrs;
        };
        return AttrDecoder.decodePreSignatureForDecl(Header.Def, nullptr, {}, Evaluate);
    }

    const DeclAttrSummary* DeclExpander::readDeclarationAttributes(const SemDeclHeader& Header) const
    {
        const auto Key = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, Header.Def);
        if (Header.requiresAttributeDecode() && Session.queryEngine().statusOf(Key) == QueryStatus::NotStarted && Session.findDecodedHeaderAttrs(Header.Def) == nullptr)
        {
            const LintSnapshotGuard Lint(Session.lintScopes(), Header.InheritedAllowLintMask);
            return decodeSourceAttributes(Header, nullptr);
        }
        return Session.readDecodedHeaderAttrs(Header.Def, Header.Origin.Source, Header.Origin.Span);
    }

    std::optional<FuncTypeAttrSummary> DeclExpander::readFunctionTypeAttributes(const frontend::ast::FuncType& Node, ScopeId Scope, core::SourceId Source) const
    {
        FuncTypeAttrSummary Summary;
        INK_RETURN_IF(Node.Attributes.empty(), Summary);
        const auto Before = Session.diagEmitter().hardErrorCount();
        const auto Attrs = AttrResolver.evalSyntaxNodeAttributes({}, Scope, Node.Attributes, MetaTargetBit::FuncType, AttributeScope::TopLevel, false);
        Summary.AllowMask = AttrResolver.collectAllowLintMask(Attrs);
        bool HasExplicitAbi = false;
        INK_RETURN_IF(!AttrDecoder.decodeForFuncType(Attrs, Node.Spelling == frontend::ast::FuncTypeSpelling::FuncPtr, Summary.Abi, HasExplicitAbi, Source, Node.getSourceRange()), std::nullopt);
        INK_RETURN_IF(Session.diagEmitter().hardErrorCount() != Before, std::nullopt);
        return Summary;
    }

    bool DeclExpander::evaluateDeclarationAttributes(const ExpandedContainer& Record)
    {
        bool Ok = true;
        for (const auto Def : Record.OrderedDecls)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            auto* Header = Session.getMutableDeclHeader(Def);
            Header->InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask();
            if (!rawAttributesOfDecl(Header->AstDecl).empty())
            {
                Ok &= decodeSourceAttributes(*Header, Header) != nullptr;
            }
        }
        return Ok;
    }

    bool DeclExpander::expandNominalBody(const SemDeclHeader& Header)
    {
        // Each shell gets its own scope and query. Register siblings before
        // evaluating their attributes so forward references use the same IDs.
        std::vector<const SemDeclHeader*> Pending{&Header};
        bool AllOk = true;
        while (!Pending.empty())
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const auto* Owner = Pending.back();
            Pending.pop_back();
            const bool IsComposite = Owner->AstDecl != nullptr && Owner->AstDecl->getKind() == frontend::ast::DeclKind::CompositeType;
            const bool IsInterface = Owner->AstDecl != nullptr && Owner->AstDecl->getKind() == frontend::ast::DeclKind::Interface;
            if (Owner->IsTemplate || Owner->IsOpaqueFfi || (!IsComposite && !IsInterface))
            {
                continue;
            }
            const auto Key = QueryKey::makeDecl(QueryKind::ExpandDeclScope, Owner->Def);
            if (Session.queryEngine().statusOf(Key) != QueryStatus::NotStarted)
            {
                QueryGuard Guard(Session.queryEngine(), Key, Owner->Origin.Source, Owner->Origin.Span);
                AllOk &= Guard.enterResult() == QueryEnterResult::CacheHitCompleted;
                continue;
            }
            ExpandedContainer Record;
            Record.ContainerDef = Owner->Def;
            std::span<const frontend::ast::BaseItem> RawBases;
            std::span<const frontend::ast::Decl* const> RawMembers;
            hir::TypeFlags NominalFlags = hir::TypeFlags::None;
            if (IsComposite)
            {
                const auto* Composite = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(Owner->AstDecl);
                switch (Composite->TypeKind)
                {
                case frontend::ast::CompositeTypeKind::Struct:
                    Record.Kind = DeclContainerKind::StructBody;
                    break;
                case frontend::ast::CompositeTypeKind::Union:
                    Record.Kind = DeclContainerKind::UnionBody;
                    break;
                case frontend::ast::CompositeTypeKind::Class:
                    Record.Kind = DeclContainerKind::ClassBody;
                    NominalFlags = hir::TypeFlags::IsClass;
                    break;
                case frontend::ast::CompositeTypeKind::Enum:
                    Record.Kind = DeclContainerKind::EnumBody;
                    break;
                }
                RawBases = Composite->Bases;
                RawMembers = *Composite->Members;
            }
            else
            {
                const auto* Iface = frontend::ast::cast<frontend::ast::InterfaceDecl>(Owner->AstDecl);
                Record.Kind = DeclContainerKind::InterfaceBody;
                NominalFlags = hir::TypeFlags::IsInterface;
                RawBases = Iface->Bases;
                RawMembers = Iface->Members;
            }
            auto& Names = Session.nameResolver();
            const auto Mod = Names.scope(Owner->LexicalScope).OwnerModule;
            const ScopeKind ScopeK = IsInterface ? ScopeKind::InterfaceBody : ScopeKind::NominalBody;
            Record.ContainerScope = Names.createScope(Owner->LexicalScope, Mod, ScopeK, Owner->Def);
            Names.scope(Record.ContainerScope).BoundSelfType = Session.typeTable().internNominal(Owner->Def, NominalFlags);
            for (const auto& Base : RawBases)
            {
                if (Base.base() != nullptr)
                {
                    Record.ExpandedBases.push_back({Base.base(), Owner->Hygiene, Owner->Origin.ExpansionChain});
                }
            }
            const LintSnapshotGuard Lint(Session.lintScopes(), Owner->InheritedAllowLintMask);
            bool Ok = preregisterStaticDecls(Record, RawMembers, Owner->Hygiene, Owner->Origin.ExpansionChain);
            QueryGuard Guard(Session.queryEngine(), Key, Owner->Origin.Source, Owner->Origin.Span);
            INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, false);
            Ok &= evaluateDeclarationAttributes(Record);
            for (const auto Def : Record.OrderedDecls)
            {
                Ok &= validateDeclContextRules(Record.Kind, false, Def);
            }
            for (const auto Def : std::views::reverse(Record.OrderedDecls))
            {
                const auto* Member = Session.findLoadedDeclHeader(Def);
                if (Member->AstDecl && (Member->AstDecl->getKind() == frontend::ast::DeclKind::CompositeType || Member->AstDecl->getKind() == frontend::ast::DeclKind::Interface))
                {
                    Pending.push_back(Member);
                }
            }
            assignDeterministicExpandedOrders(Record);
            Record.ExpansionCompleted = Ok;
            if (Ok)
            {
                Session.storeExpandedContainer(Owner->Def, nullptr, std::move(Record));
            }
            AllOk &= Guard.finish(Ok ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
        }
        return AllOk;
    }

    bool DeclExpander::expandExtendBody(const SemDeclHeader& Header)
    {
        if (Header.IsTemplate || Header.AstDecl == nullptr || Header.AstDecl->getKind() != frontend::ast::DeclKind::Extend)
        {
            return true;
        }
        const auto Key = QueryKey::makeDecl(QueryKind::ExpandDeclScope, Header.Def);
        if (Session.queryEngine().statusOf(Key) != QueryStatus::NotStarted)
        {
            QueryGuard Guard(Session.queryEngine(), Key, Header.Origin.Source, Header.Origin.Span);
            return Guard.enterResult() == QueryEnterResult::CacheHitCompleted;
        }
        const auto* Ext = frontend::ast::cast<frontend::ast::ExtendDecl>(Header.AstDecl);
        auto& Names = Session.nameResolver();
        const auto Mod = Names.scope(Header.LexicalScope).OwnerModule;
        ExpandedContainer Record;
        Record.ContainerDef = Header.Def;
        Record.Kind = DeclContainerKind::ExtendBody;
        Record.ContainerScope = Names.createScope(Header.LexicalScope, Mod, ScopeKind::ExtendBody, Header.Def);

        const LintSnapshotGuard Lint(Session.lintScopes(), Header.InheritedAllowLintMask);
        bool Ok = preregisterStaticDecls(Record, Ext->Members, Header.Hygiene, Header.Origin.ExpansionChain);
        QueryGuard Guard(Session.queryEngine(), Key, Header.Origin.Source, Header.Origin.Span);
        INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, false);
        Ok &= evaluateDeclarationAttributes(Record);
        for (const auto Def : Record.OrderedDecls)
        {
            Ok &= validateDeclContextRules(DeclContainerKind::ExtendBody, false, Def);
        }
        assignDeterministicExpandedOrders(Record);
        Record.ExpansionCompleted = Ok;
        if (Ok)
        {
            Session.storeExpandedContainer(Header.Def, nullptr, std::move(Record));
        }
        return Guard.finish(Ok ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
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
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            Entry.ImportOk = Imports.bindModuleImports(Entry.ModId, Entry.SrcMod->astRoot()->Items, SccModules);
        }

        // 3. Evaluate and decode declaration & import attributes across the SCC before resolving same-SCC from-imports.
        for (PendingModule& Entry : Pending)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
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
            Entry.AttrsOk &= evaluateDeclarationAttributes(Entry.Record);
            if (Session.diagEmitter().hardErrorCount() > ErrorsBeforeModuleAttrs)
            {
                Entry.AttrsOk = false;
            }
        }

        // 4. Finalize deferred same-SCC imports (now seeing decoded #[init] hooks) and commit ExpandDeclScope per module.
        for (PendingModule& Entry : Pending)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const hir::DefId ModDef = Entry.SrcMod->moduleDef();
            const bool DeferredImportOk = Imports.rebindDeferredSameSccImports(std::span<const ModuleId>(&Entry.ModId, 1U), true);
            bool ModuleOk = Entry.PreregOk && Entry.ImportOk && Entry.AttrsOk && DeferredImportOk;
            for (const auto Def : Entry.Record.OrderedDecls)
            {
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (Header->AstDecl && (Header->AstDecl->getKind() == frontend::ast::DeclKind::CompositeType || Header->AstDecl->getKind() == frontend::ast::DeclKind::Interface))
                {
                    ModuleOk &= expandNominalBody(*Header);
                }
                else if (Header->Kind == SemDeclKind::Extend)
                {
                    ModuleOk &= expandExtendBody(*Header);
                }
            }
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
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(MemberDef);
        INK_RETURN_IF(Header == nullptr, true);

        bool Ok = true;
        const std::string NameStr = Header->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Header->Name)) : std::string{};

        if (ContainerKind == DeclContainerKind::InterfaceBody && Header->Kind != SemDeclKind::Method)
        {
            const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
            const std::string OwnerName = Owner && Owner->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Owner->Name)) : std::string("<interface>");
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaInterfaceMethodInvalidDecl>(Header->Origin.Source, Header->Origin.Span, OwnerName, NameStr, "interfaces may only declare runtime instance methods");
            return false;
        }
        if (ContainerKind == DeclContainerKind::ExtendBody)
        {
            if (Header->Kind == SemDeclKind::Method)
            {
                const bool ForbiddenLifecycle = NameStr == protocolName(ProtocolMethod::Copy) || NameStr == protocolName(ProtocolMethod::Assign) || NameStr == protocolName(ProtocolMethod::MoveAssign);
                if (ForbiddenLifecycle)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendForbiddenMember>(Header->Origin.Source, Header->Origin.Span, "lifecycle protocol method", NameStr);
                    return false;
                }
                if (Header->DecodedAttrs != nullptr && (Header->DecodedAttrs->IsVirtual || Header->DecodedAttrs->IsOverride || Header->DecodedAttrs->IsFinal))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendForbiddenMember>(Header->Origin.Source, Header->Origin.Span, "virtual/override/final method", NameStr);
                    return false;
                }
            }
            else if (Header->Kind == SemDeclKind::StaticField)
            {
                const SemVarDetail* Var = Session.findVarDetail(MemberDef);
                if (!Header->IsComptime || Var == nullptr || Var->Mutability != frontend::ast::MutabilityKind::Const)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendForbiddenMember>(Header->Origin.Source, Header->Origin.Span, "runtime or mutable static field", NameStr);
                    return false;
                }
            }
            else if (Header->Kind != SemDeclKind::TypeAlias)
            {
                const char* Context = "member";
                if (Header->Kind == SemDeclKind::Field)
                {
                    Context = "instance field";
                }
                else if (Header->Kind == SemDeclKind::Constructor || Header->Kind == SemDeclKind::InitHookMethod || Header->Kind == SemDeclKind::DeinitMethod)
                {
                    Context = "lifecycle method";
                }
                else if (Header->Kind == SemDeclKind::ExplicitInterfaceImplMethod)
                {
                    Context = "explicit interface implementation";
                }
                else if (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface)
                {
                    Context = "nested type";
                }
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendForbiddenMember>(Header->Origin.Source, Header->Origin.Span, Context, NameStr);
                return false;
            }
        }
        if (Header->Kind == SemDeclKind::Function && NameStr == protocolName(ProtocolMethod::CastFrom))
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaCastProtocolInvalid>(Header->Origin.Source, Header->Origin.Span, NameStr, "a conversion must be a static method of its target type");
            return false;
        }
        if (Header->Kind == SemDeclKind::Field && ContainerKind == DeclContainerKind::EnumBody)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaEnumInstanceFieldForbidden>(Header->Origin.Source, Header->Origin.Span, NameStr);
            return false;
        }
        if (Header->Kind == SemDeclKind::StaticField && IsInsideLocalType && !Header->IsComptime)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaLocalStaticOrVisForbidden>(Header->Origin.Source, Header->Origin.Span, NameStr, "local type");
            return false;
        }
        if (Header->Kind == SemDeclKind::GlobalVar || Header->Kind == SemDeclKind::StaticField || Header->Kind == SemDeclKind::Field)
        {
            const SemVarDetail* Var = Session.findVarDetail(MemberDef);
            if (Var != nullptr)
            {
                if (Header->IsComptime && Var->Mutability == frontend::ast::MutabilityKind::Var && ContainerKind != DeclContainerKind::LocalBlock)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeVarInvalidScope>(Header->Origin.Source, Header->Origin.Span);
                    Ok = false;
                }
                if (Header->IsComptime && Var->Mutability == frontend::ast::MutabilityKind::Const && !Var->HasInitializer)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeConstMissingInit>(Header->Origin.Source, Header->Origin.Span, NameStr);
                    Ok = false;
                }
                const bool IsImport = Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsLinkImport;
                const bool LinkageKnown = Header->DecodedAttrs != nullptr || !Header->requiresAttributeDecode();
                if (Header->Kind != SemDeclKind::Field && !Header->IsComptime && LinkageKnown && !IsImport && !Var->HasInitializer)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaRuntimeGlobalMissingInit>(Header->Origin.Source, Header->Origin.Span, NameStr);
                    Ok = false;
                }
            }
        }

        if (ContainerKind == DeclContainerKind::LocalBlock)
        {
            if (Header->IsStatic || Header->Visibility != frontend::ast::VisibilityKind::Default)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaLocalStaticOrVisForbidden>(Header->Origin.Source, Header->Origin.Span, NameStr, "local block");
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
