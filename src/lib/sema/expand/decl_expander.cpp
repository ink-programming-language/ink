#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/resolve/operator_protocol.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_services.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/decorator_engine.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/label_scope_stack.h"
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
        AttributeScope attributeScopeForContainer(ScopeKind Kind) noexcept
        {
            INK_RETURN_IF(Kind == ScopeKind::ModuleRoot || Kind == ScopeKind::InstanceAuxiliary, AttributeScope::TopLevel);
            INK_RETURN_IF(Kind == ScopeKind::LexicalBlock, AttributeScope::Local);
            return AttributeScope::Member;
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

        std::span<const frontend::ast::Decorator> rawDecoratorsOfDecl(const frontend::ast::Decl* AstDecl) noexcept
        {
            INK_RETURN_IF(AstDecl == nullptr, {});
            switch (AstDecl->getKind())
            {
            case frontend::ast::DeclKind::Func:
                return frontend::ast::cast<frontend::ast::FuncDecl>(AstDecl)->modifiers().Decorators;
            case frontend::ast::DeclKind::Var:
                return frontend::ast::cast<frontend::ast::VarDecl>(AstDecl)->modifiers().Decorators;
            case frontend::ast::DeclKind::CompositeType:
                return frontend::ast::cast<frontend::ast::CompositeTypeDecl>(AstDecl)->modifiers().Decorators;
            case frontend::ast::DeclKind::Interface:
                return frontend::ast::cast<frontend::ast::InterfaceDecl>(AstDecl)->modifiers().Decorators;
            case frontend::ast::DeclKind::TypeAlias:
                return frontend::ast::cast<frontend::ast::TypeAliasDecl>(AstDecl)->modifiers().Decorators;
            case frontend::ast::DeclKind::Extend:
                return frontend::ast::cast<frontend::ast::ExtendDecl>(AstDecl)->modifiers().Decorators;
            case frontend::ast::DeclKind::Attribute:
                return frontend::ast::cast<frontend::ast::AttributeDecl>(AstDecl)->modifiers().Decorators;
            case frontend::ast::DeclKind::Decorator:
                return frontend::ast::cast<frontend::ast::DecoratorDecl>(AstDecl)->modifiers().Decorators;
            default:
                return {};
            }
        }
    } // namespace

    SemDeclKind DeclExpander::methodKind(const frontend::ast::FuncDecl& Fn, core::Name ResolvedName)
    {
        INK_RETURN_IF(Fn.ExplicitInterfaceQualifier != nullptr, SemDeclKind::ExplicitInterfaceImplMethod);
        const auto Name = core::NamePool::instance().text(ResolvedName);
        INK_RETURN_IF(Name == protocolName(ProtocolMethod::Construct), SemDeclKind::Constructor);
        INK_RETURN_IF(Name == protocolName(ProtocolMethod::Init), SemDeclKind::InitHookMethod);
        INK_RETURN_IF(Name == protocolName(ProtocolMethod::Deinit), SemDeclKind::DeinitMethod);
        return SemDeclKind::Method;
    }

    DeclExpander::DeclExpander(SemaSession& Session, ExpansionBudget& Evaluator, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder)
        : Session(Session),
          Evaluator(Evaluator),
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

    ExpandControlFlow DeclExpander::registerOrdinaryDecl(const OrdinaryDeclRegistrationContext& Context, const frontend::ast::Decl* DeclNode)
    {
        auto& Record = Context.Record;
        auto& Names = Session.nameResolver();
        bool AnyError = false;

        const auto CommitDecl = [&](SemDeclHeader Header, core::SourceRange NameSpan, ScopeBindingEntry Entry, bool IsDynamicName) -> hir::DefId
        {
            const std::string_view NameView = Header.Name != core::NAME_None ? core::NamePool::instance().text(Header.Name) : std::string_view{};
            const bool UseCallSite = Context.CallSiteHygiene.valid() && (IsDynamicName || Header.Visibility == frontend::ast::VisibilityKind::Public || Record.Kind == DeclContainerKind::InterfaceBody || Header.Kind == SemDeclKind::EnumVariant || Header.Kind == SemDeclKind::Extend || isReservedProtocolName(NameView));
            const HygieneId EffectiveDeclHygiene = UseCallSite ? Context.CallSiteHygiene : Context.BaseHygiene;
            Header.OwnerDef = Record.ContainerDef;
            Header.LexicalScope = Context.EvalScope;
            Header.Hygiene = EffectiveDeclHygiene;
            Header.BodyHygiene = Context.BaseHygiene;
            Header.Origin.Source = Context.Source;
            Header.Origin.KeywordOriginModule = Context.OwnerMod;
            Header.Origin.ExpansionChain = Context.Chain;
            if (Record.InstanceKey != nullptr)
            {
                Header.Origin.HostDefModule = Context.OwnerMod;
                Header.Origin.HostDeclDef = Record.ContainerDef;
                Header.Origin.HostInstanceKey = Record.InstanceKey;
            }
            const core::Name DeclName = Header.Name;
            const hir::DefId Def = Session.allocateDefId(Context.OwnerMod, std::move(Header));
            Entry.Def = Def;
            Entry.Hygiene = EffectiveDeclHygiene;
            if (Session.findLoadedDeclHeader(Def)->Kind != SemDeclKind::ExplicitInterfaceImplMethod && !Names.declareSymbol(Record.ContainerScope, DeclName, Entry, Context.Source, NameSpan))
            {
                AnyError = true;
            }
            Record.OrderedDecls.push_back(Def);
            Record.DeclarationPositions.emplace_back();
            return Def;
        };

        const auto ResolveOrDeferName = [&](const auto& NameNode, const auto& MakeDeferredNode) -> std::optional<core::Name>
        {
            if (NameNode.isIdentifier())
            {
                return NameNode.identifier();
            }
            if (Context.DeferDynamicNames)
            {
                if (NameNode.isDynamicIdent())
                {
                    Record.DeferredPendingDecls.push_back({MakeDeferredNode(), Record.OrderedDecls.size()});
                }
                return std::nullopt;
            }
            if (NameNode.isDynamicIdent() && Context.ResolveDynamicName)
            {
                if (const auto Resolved = Context.ResolveDynamicName(NameNode.dynamicIdent()))
                {
                    return *Resolved;
                }
                AnyError = true;
            }
            return std::nullopt;
        };

        if (DeclNode->getKind() == frontend::ast::DeclKind::Func)
        {
            const auto* Fn = frontend::ast::cast<frontend::ast::FuncDecl>(DeclNode);
            if (Context.SelectTests && Context.Aliases != nullptr && AttrResolver.hasBuiltinAttribute(Record.ContainerScope, Fn->modifiers().Attributes, BuiltinAttrKind::Test, *Context.Aliases))
            {
                return ExpandControlFlow::Normal;
            }
            const auto ResolvedName = ResolveOrDeferName(Fn->Name, [&]()
                                                         {
                                                             return DeclNode;
                                                         });
            INK_RETURN_IF(!Context.DeferDynamicNames && Session.queryEngine().hasPendingExpansionWait(), ExpandControlFlow::Deferred);
            if (!ResolvedName.has_value())
            {
                return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
            }
            SemDeclHeader Header;
            Header.Kind = Record.Kind == DeclContainerKind::ModuleTopLevel || Record.Kind == DeclContainerKind::LocalBlock ? SemDeclKind::Function : methodKind(*Fn, *ResolvedName);
            Header.Name = *ResolvedName;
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
            static_cast<void>(CommitDecl(std::move(Header), Fn->Name.Span, ScopeBindingEntry{}, Fn->Name.isDynamicIdent()));
            return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
        }
        if (DeclNode->getKind() == frontend::ast::DeclKind::EnumCase)
        {
            const auto* Case = frontend::ast::cast<frontend::ast::EnumCaseDecl>(DeclNode);
            if (Record.Kind != DeclContainerKind::EnumBody)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaEnumCaseOutsideEnum>(Context.Source, Case->getSourceRange());
                return ExpandControlFlow::Error;
            }
            const auto* Owner = Session.findLoadedDeclHeader(Record.ContainerDef);
            if (Owner == nullptr && Context.DeferDynamicNames)
            {
                return ExpandControlFlow::Error;
            }
            for (const auto& Variant : Case->Variants)
            {
                const auto ResolvedName = ResolveOrDeferName(Variant.Name, [&]() -> const frontend::ast::Decl*
                                                             {
                                                                 return Session.syntheticAstContext().make<frontend::ast::EnumCaseDecl>(Case->Attributes, std::span(&Variant, 1U), Case->Introducer, Case->getSourceRange());
                                                             });
                INK_RETURN_IF(!Context.DeferDynamicNames && Session.queryEngine().hasPendingExpansionWait(), ExpandControlFlow::Deferred);
                if (!ResolvedName.has_value())
                {
                    continue;
                }
                SemDeclHeader Header;
                Header.Kind = SemDeclKind::EnumVariant;
                Header.Name = *ResolvedName;
                Header.Visibility = Owner != nullptr ? Owner->Visibility : frontend::ast::VisibilityKind::Default;
                Header.Origin.Span = Variant.Span;
                Header.Origin.KeywordTokenOrdinal = Variant.Introducer.PrePruneOrdinal;
                Header.AstDecl = Case;
                const hir::DefId Def = CommitDecl(std::move(Header), Variant.Name.Span, ScopeBindingEntry{}, Variant.Name.isDynamicIdent());
                Session.storeEnumVariantDetail(Def, SemEnumVariantDetail{.HasExplicitValue = Variant.Discriminant != nullptr, .DiscriminantExprAst = Variant.Discriminant});
            }
            return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
        }
        if (DeclNode->getKind() == frontend::ast::DeclKind::Var)
        {
            const auto* Var = frontend::ast::cast<frontend::ast::VarDecl>(DeclNode);
            for (const frontend::ast::VarBinding& Binding : Var->Bindings)
            {
                if (Binding.Target == nullptr || Binding.Target->isTuple())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Context.Source, Binding.Span, "top-level tuple binding");
                    AnyError = true;
                    continue;
                }
                const frontend::ast::BindingName* BName = Binding.Target->name();
                if (BName == nullptr)
                {
                    continue;
                }
                const auto ResolvedVarName = ResolveOrDeferName(*BName, [&]() -> const frontend::ast::Decl*
                                                                {
                                                                    return Session.syntheticAstContext().make<frontend::ast::VarDecl>(Var->Slot, Var->ModifiersPtr, Var->Mutability, std::span(&Binding, 1U), Var->Introducer, Var->getSourceRange());
                                                                });
                INK_RETURN_IF(!Context.DeferDynamicNames && Session.queryEngine().hasPendingExpansionWait(), ExpandControlFlow::Deferred);
                if (!ResolvedVarName.has_value())
                {
                    continue;
                }

                SemDeclHeader Header;
                Header.Kind = Record.Kind == DeclContainerKind::ModuleTopLevel ? SemDeclKind::GlobalVar : (Var->modifiers().IsStatic ? SemDeclKind::StaticField : SemDeclKind::Field);
                Header.Name = *ResolvedVarName;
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
                const hir::DefId Def = CommitDecl(std::move(Header), BName->Span, Entry, BName->isDynamicIdent());

                SemVarDetail Detail;
                Detail.Mutability = Var->Mutability;
                Detail.HasInitializer = Binding.Init != nullptr;
                Detail.TypeSyntax = Binding.Type;
                Detail.DefaultExprAst = Binding.Init;
                Detail.DefinitionScope = Context.EvalScope;
                Session.registerVarSyntax(Def, std::move(Detail));
            }
            return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
        }
        if (DeclNode->getKind() == frontend::ast::DeclKind::TypeAlias)
        {
            const auto* Alias = frontend::ast::cast<frontend::ast::TypeAliasDecl>(DeclNode);
            const auto ResolvedName = ResolveOrDeferName(Alias->Name, [&]()
                                                         {
                                                             return DeclNode;
                                                         });
            INK_RETURN_IF(!Context.DeferDynamicNames && Session.queryEngine().hasPendingExpansionWait(), ExpandControlFlow::Deferred);
            if (!ResolvedName.has_value())
            {
                return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
            }
            SemDeclHeader Header;
            Header.Kind = SemDeclKind::TypeAlias;
            Header.Name = *ResolvedName;
            Header.Visibility = Alias->modifiers().Visibility;
            Header.IsTemplate = Alias->modifiers().Template != nullptr;
            Header.Origin.Span = Alias->getSourceRange();
            Header.Origin.KeywordTokenOrdinal = Alias->Introducer.PrePruneOrdinal;
            Header.AstDecl = Alias;
            static_cast<void>(CommitDecl(std::move(Header), Alias->Name.Span, ScopeBindingEntry{}, Alias->Name.isDynamicIdent()));
            return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
        }
        if (DeclNode->getKind() == frontend::ast::DeclKind::CompositeType)
        {
            const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(DeclNode);
            const auto ResolvedName = ResolveOrDeferName(Comp->Name, [&]()
                                                         {
                                                             return DeclNode;
                                                         });
            INK_RETURN_IF(!Context.DeferDynamicNames && Session.queryEngine().hasPendingExpansionWait(), ExpandControlFlow::Deferred);
            if (!ResolvedName.has_value())
            {
                return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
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
            Header.Name = *ResolvedName;
            Header.Visibility = Comp->modifiers().Visibility;
            Header.IsTemplate = Comp->modifiers().Template != nullptr;
            Header.IsOpaqueFfi = !Comp->Members.has_value();
            Header.Origin.Span = Comp->getSourceRange();
            Header.Origin.KeywordTokenOrdinal = Comp->Introducer.PrePruneOrdinal;
            Header.AstDecl = Comp;
            static_cast<void>(CommitDecl(std::move(Header), Comp->Name.Span, ScopeBindingEntry{}, Comp->Name.isDynamicIdent()));
            return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
        }
        if (DeclNode->getKind() == frontend::ast::DeclKind::Interface)
        {
            const auto* Iface = frontend::ast::cast<frontend::ast::InterfaceDecl>(DeclNode);
            const auto ResolvedName = ResolveOrDeferName(Iface->Name, [&]()
                                                         {
                                                             return DeclNode;
                                                         });
            INK_RETURN_IF(!Context.DeferDynamicNames && Session.queryEngine().hasPendingExpansionWait(), ExpandControlFlow::Deferred);
            if (!ResolvedName.has_value())
            {
                return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
            }
            SemDeclHeader Header;
            Header.Kind = SemDeclKind::Interface;
            Header.Name = *ResolvedName;
            Header.Visibility = Iface->modifiers().Visibility;
            Header.IsTemplate = Iface->modifiers().Template != nullptr;
            Header.Origin.Span = Iface->getSourceRange();
            Header.Origin.KeywordTokenOrdinal = Iface->Introducer.PrePruneOrdinal;
            Header.AstDecl = Iface;
            static_cast<void>(CommitDecl(std::move(Header), Iface->Name.Span, ScopeBindingEntry{}, Iface->Name.isDynamicIdent()));
            return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
        }
        if (DeclNode->getKind() == frontend::ast::DeclKind::Attribute)
        {
            const auto* AttrAst = frontend::ast::cast<frontend::ast::AttributeDecl>(DeclNode);
            if (Record.Kind != DeclContainerKind::ModuleTopLevel)
            {
                const std::string AName = AttrAst->Name.isIdentifier() ? std::string(core::NamePool::instance().text(AttrAst->Name.identifier())) : std::string("<attribute>");
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaAttributeDeclInvalidContext>(Context.Source, AttrAst->getSourceRange(), AName, "attribute declarations are only allowed at module top level");
                return ExpandControlFlow::Error;
            }
            const auto ResolvedName = ResolveOrDeferName(AttrAst->Name, [&]()
                                                         {
                                                             return DeclNode;
                                                         });
            INK_RETURN_IF(!Context.DeferDynamicNames && Session.queryEngine().hasPendingExpansionWait(), ExpandControlFlow::Deferred);
            if (!ResolvedName.has_value())
            {
                return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
            }
            SemDeclHeader Header;
            Header.Kind = SemDeclKind::Attribute;
            Header.Name = *ResolvedName;
            Header.Visibility = AttrAst->modifiers().Visibility;
            Header.IsComptime = AttrAst->modifiers().IsComptime;
            Header.IsTemplate = AttrAst->modifiers().Template != nullptr;
            Header.Origin.Span = AttrAst->getSourceRange();
            Header.Origin.KeywordTokenOrdinal = AttrAst->Introducer.PrePruneOrdinal;
            Header.AstDecl = AttrAst;
            static_cast<void>(CommitDecl(std::move(Header), AttrAst->Name.Span, ScopeBindingEntry{}, AttrAst->Name.isDynamicIdent()));
            return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
        }
        if (DeclNode->getKind() == frontend::ast::DeclKind::Decorator)
        {
            const auto* DecoAst = frontend::ast::cast<frontend::ast::DecoratorDecl>(DeclNode);
            if (Record.Kind != DeclContainerKind::ModuleTopLevel)
            {
                const std::string DName = DecoAst->Name.isIdentifier() ? std::string(core::NamePool::instance().text(DecoAst->Name.identifier())) : std::string("<decorator>");
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Context.Source, DecoAst->getSourceRange(), DName, "decorator", "decorator declarations are only allowed at module top level");
                return ExpandControlFlow::Error;
            }
            const auto ResolvedName = ResolveOrDeferName(DecoAst->Name, [&]()
                                                         {
                                                             return DeclNode;
                                                         });
            INK_RETURN_IF(!Context.DeferDynamicNames && Session.queryEngine().hasPendingExpansionWait(), ExpandControlFlow::Deferred);
            if (!ResolvedName.has_value())
            {
                return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
            }
            SemDeclHeader Header;
            Header.Kind = SemDeclKind::Decorator;
            Header.Name = *ResolvedName;
            Header.Visibility = DecoAst->modifiers().Visibility;
            Header.IsComptime = true;
            Header.IsTemplate = DecoAst->modifiers().Template != nullptr;
            Header.Origin.Span = DecoAst->getSourceRange();
            Header.Origin.KeywordTokenOrdinal = DecoAst->Introducer.PrePruneOrdinal;
            Header.AstDecl = DecoAst;
            static_cast<void>(CommitDecl(std::move(Header), DecoAst->Name.Span, ScopeBindingEntry{}, DecoAst->Name.isDynamicIdent()));
            return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
        }
        if (DeclNode->getKind() == frontend::ast::DeclKind::Extend)
        {
            const auto* Ext = frontend::ast::cast<frontend::ast::ExtendDecl>(DeclNode);
            if (Record.Kind != DeclContainerKind::ModuleTopLevel)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Context.Source, Ext->getSourceRange(), "nested extend declaration");
                return ExpandControlFlow::Error;
            }
            if (Ext->modifiers().Template != nullptr)
            {
                for (const auto& Param : Ext->modifiers().Template->Params)
                {
                    if (const auto* Normal = Param.normal(); Normal != nullptr && Normal->DefaultValue != nullptr)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendDefaultTemplateParam>(Context.Source, Param.Span);
                        AnyError = true;
                    }
                }
            }
            SemDeclHeader Header;
            Header.OwnerDef = Record.ContainerDef;
            Header.LexicalScope = Context.EvalScope;
            Header.Kind = SemDeclKind::Extend;
            Header.Name = core::NAME_None;
            Header.Visibility = Ext->modifiers().Visibility;
            Header.IsTemplate = Ext->modifiers().Template != nullptr;
            Header.Hygiene = Context.BaseHygiene;
            Header.BodyHygiene = Context.BaseHygiene;
            Header.Origin.Source = Context.Source;
            Header.Origin.Span = Ext->getSourceRange();
            Header.Origin.KeywordOriginModule = Context.OwnerMod;
            Header.Origin.KeywordTokenOrdinal = Ext->Introducer.PrePruneOrdinal;
            Header.Origin.ExpansionChain = Context.Chain;
            if (Record.InstanceKey != nullptr)
            {
                Header.Origin.HostDefModule = Context.OwnerMod;
                Header.Origin.HostDeclDef = Record.ContainerDef;
                Header.Origin.HostInstanceKey = Record.InstanceKey;
            }
            Header.AstDecl = Ext;
            const hir::DefId Def = Session.allocateDefId(Context.OwnerMod, std::move(Header));
            Record.OrderedDecls.push_back(Def);
            Record.DeclarationPositions.emplace_back();
            Session.extendRegistry().registerOwnedExtension(Context.OwnerMod, Def);
            return AnyError ? ExpandControlFlow::Error : ExpandControlFlow::Normal;
        }
        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedSyntax>(Context.Source, DeclNode->getSourceRange(), frontend::ast::declKindName(DeclNode->getKind()));
        return ExpandControlFlow::Error;
    }

    bool DeclExpander::preregisterStaticDecls(ExpandedContainer& Record, std::span<const frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain)
    {
        const ModuleId OwnerMod = Session.nameResolver().scope(Record.ContainerScope).OwnerModule;
        core::SourceId Source;
        if (const SourceModuleProvider* SrcMod = Session.getSourceModule(OwnerMod))
        {
            Source = SrcMod->sourceId();
        }
        else if (const SemDeclHeader* OwnerHdr = Session.findLoadedDeclHeader(Record.ContainerDef))
        {
            Source = OwnerHdr->Origin.Source;
        }

        const bool SelectTests = Record.Kind == DeclContainerKind::ModuleTopLevel && !Session.options().IsUnitTestBuild;
        const auto Aliases = SelectTests ? Imports.builtinAliases(OwnerMod) : BuiltinImportAliases{};
        const OrdinaryDeclRegistrationContext RegCtx{
            .Record = Record,
            .OwnerMod = OwnerMod,
            .Source = Source,
            .EvalScope = Record.ContainerScope,
            .BaseHygiene = BaseHygiene,
            .CallSiteHygiene = {},
            .Chain = Chain,
            .SelectTests = SelectTests,
            .Aliases = &Aliases,
            .DeferDynamicNames = true,
            .ResolveDynamicName = {},
        };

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
            if (DeclNode->getKind() == frontend::ast::DeclKind::ComptimeIf || DeclNode->getKind() == frontend::ast::DeclKind::ComptimeFor || DeclNode->getKind() == frontend::ast::DeclKind::ComptimeBlock || DeclNode->getKind() == frontend::ast::DeclKind::Splice)
            {
                Record.DeferredPendingDecls.push_back({DeclNode, Record.OrderedDecls.size()});
                continue;
            }
            if (registerOrdinaryDecl(RegCtx, DeclNode) == ExpandControlFlow::Error)
            {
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
            ScopeId AttributeScope = Header.LexicalScope;
            if (Header.IsTemplate)
            {
                if (const auto Loaded = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Header.Def)); Loaded && *Loaded)
                {
                    AttributeScope = (*Loaded)->TemplateParamScope;
                }
            }
            const auto* Owner = Session.findLoadedDeclHeader(Header.OwnerDef);
            const bool CanDefer = Header.IsTemplate || (Owner && Owner->IsTemplate && !Header.Origin.HostInstanceKey);
            const auto Attrs = AttrResolver.evalDeclAttributes(InstantiatedDeclKey{Header.Def, nullptr}, AttributeScope, Raw, targetBitForDecl(Header, Kind), attributeScopeForContainer(Kind), CanDefer);
            if (Initial != nullptr)
            {
                Initial->AppliedAttrs = Attrs;
                Initial->InheritedAllowLintMask |= AttrResolver.collectAllowLintMask(Attrs);
                AttrResolver.recordAllowScopes(InstantiatedDeclKey{Header.Def, nullptr}, Attrs);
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
            const LintSnapshotGuard Lint(Session.lintScopes(), Header.InheritedAllowLintMask, Session.findExtensionLintScope(InstantiatedDeclKey{Header.Def, nullptr}));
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

    bool DeclExpander::evaluateDeclarationAttributes(const ExpandedContainer& Record, std::size_t StartIndex)
    {
        bool Ok = true;
        for (std::size_t I = StartIndex; I < Record.OrderedDecls.size(); ++I)
        {
            const auto Def = Record.OrderedDecls[I];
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

    bool DeclExpander::expandGeneratedDecls(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::Decl* const> Decls, HygieneId BatchHygiene, std::span<const ExpansionPoint> Chain)
    {
        INK_RETURN_IF(Decls.empty(), true);
        const std::size_t Before = Record.OrderedDecls.size();
        LabelScopeStack Labels;
        std::uint32_t NextLoopId = 0U;
        const auto Ctrl = expandDeclList(Record, EvalScope, Decls, BatchHygiene, Chain, false, Labels, NextLoopId, Session.hygieneTable().rootHygieneForModule(ModuleId{Record.ContainerDef.ModuleIndex}));
        bool Ok = Ctrl.Flow != ExpandControlFlow::Error;
        if (Record.OrderedDecls.size() > Before)
        {
            Ok &= evaluateDeclarationAttributes(Record, Before);
        }
        return Ok;
    }

    bool DeclExpander::applyDeclDecorators(hir::DefId TargetDecl, ScopeId LookupScope, DeclContainerKind OwnerContainerKind, bool TargetIsInsideLocalType, const hir::MonomorphKey* ActiveHostInstance, ModuleId RequestorModule, ExpandedContainer& OwnerContainer, ExpandedContainer* SelfBodyContainer, ExpandedContainer* OwningModuleRecord)
    {
        INK_RETURN_IF(Decorators == nullptr, true);
        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(TargetDecl);
        INK_RETURN_IF(Hdr == nullptr || Hdr->AstDecl == nullptr, true);
        const auto RawDecos = rawDecoratorsOfDecl(Hdr->AstDecl);
        INK_RETURN_IF(RawDecos.empty(), true);
        // The first generating token identifies the root through nested
        // batches. Different instantiations and independent roots stay separate.
        const auto Chain = Hdr->Origin.ExpansionChain;
        const auto Root = Chain.empty() ? ExpansionPoint{ExpansionPointKind::DecoratorGen, ModuleId{TargetDecl.ModuleIndex}, RawDecos.front().AtTokenOrdinal, 0} : Chain.front();
        auto& Steps = ChainSteps[{Root.OriginModule.Index, Root.PrePruneTokenOrdinal, ActiveHostInstance}];
        Evaluator.beginExpansionBudgetScope(Steps);
        DecoratorExpansionOutput Out;
        bool Ok = Decorators->applyExpansionDecorators(TargetDecl, LookupScope, RawDecos, Hdr->IsTemplate, TargetIsInsideLocalType, OwnerContainerKind, ActiveHostInstance, RequestorModule, OwnerContainer, SelfBodyContainer, Out);
        ExpandedContainer* TopDest = OwningModuleRecord != nullptr ? OwningModuleRecord : (OwnerContainerKind == DeclContainerKind::ModuleTopLevel ? &OwnerContainer : nullptr);
        if (TopDest != nullptr)
        {
            for (const DecoratorGeneratedBatch& Batch : Out.Batches)
            {
                if (!Batch.AddedTopLevelDecls.empty())
                {
                    std::vector<ExpansionPoint> FullChain(Batch.ParentExpansionChain.begin(), Batch.ParentExpansionChain.end());
                    FullChain.push_back(Batch.OriginPoint);
                    const auto Interned = Session.hirArena().copySlice(std::span<const ExpansionPoint>(FullChain));
                    Ok &= expandGeneratedDecls(*TopDest, TopDest->ContainerScope, Batch.AddedTopLevelDecls, Batch.BatchHygiene, Interned);
                }
            }
        }
        const auto Used = Evaluator.endExpansionBudgetScope();
        if (Ok && !Session.queryEngine().hasPendingExpansionWait())
        {
            Steps = Used;
            for (const auto& Batch : Out.Batches)
            {
                const auto& Point = Batch.OriginPoint;
                ChainSteps[{Point.OriginModule.Index, Point.PrePruneTokenOrdinal, ActiveHostInstance}] = Used;
            }
        }
        return Ok;
    }

    bool DeclExpander::expandLocalFunction(ExpandedContainer& Record, const frontend::ast::FuncDecl& Function, HygieneId Hygiene)
    {
        const frontend::ast::Decl* Decl = &Function;
        Record.Kind = DeclContainerKind::LocalBlock;
        INK_RETURN_IF(!expandGeneratedDecls(Record, Record.ContainerScope, std::span(&Decl, 1U), Hygiene, {}) || Record.OrderedDecls.empty(), false);
        const auto Def = Record.OrderedDecls.front();
        INK_RETURN_IF(!validateDeclContextRules(Record.Kind, false, Def), false);
        const auto* Header = Session.findLoadedDeclHeader(Def);
        const ModuleId Module{Def.ModuleIndex};
        if (Header->IsTemplate)
        {
            const auto Skeleton = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Def));
            INK_RETURN_IF(!Skeleton || !*Skeleton, false);
        }
        return applyDeclDecorators(Def, Record.ContainerScope, Record.Kind, false, nullptr, Module, Record, nullptr, nullptr);
    }

    bool DeclExpander::expandLocalDecl(ExpandedContainer& Record, const frontend::ast::Decl& Decl, HygieneId Hygiene, const hir::MonomorphKey* HostInstance)
    {
        const frontend::ast::Decl* DeclPtr = &Decl;
        Record.Kind = DeclContainerKind::LocalBlock;
        Record.InstanceKey = HostInstance;
        INK_RETURN_IF(!expandGeneratedDecls(Record, Record.ContainerScope, std::span(&DeclPtr, 1U), Hygiene, {}) || Record.OrderedDecls.empty(), false);
        const auto Def = Record.OrderedDecls.front();
        if (HostInstance != nullptr)
        {
            if (auto* MutHdr = Session.getMutableDeclHeader(Def))
            {
                MutHdr->Origin.HostInstanceKey = HostInstance;
            }
        }
        INK_RETURN_IF(!validateDeclContextRules(Record.Kind, false, Def), false);
        const auto* Header = Session.findLoadedDeclHeader(Def);
        const ModuleId Module{Def.ModuleIndex};
        if (Header->IsTemplate)
        {
            const auto Skeleton = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Def));
            INK_RETURN_IF(!Skeleton || !*Skeleton, false);
            return applyDeclDecorators(Def, Record.ContainerScope, Record.Kind, false, HostInstance, Module, Record, nullptr, nullptr);
        }
        INK_RETURN_IF(!applyDeclDecorators(Def, Record.ContainerScope, Record.Kind, false, HostInstance, Module, Record, nullptr, nullptr), false);
        if (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface)
        {
            return expandNominalBody(*Header, nullptr);
        }
        return true;
    }

    bool DeclExpander::expandInstanceAuxiliaryPlan(InstanceOutputPlan& Plan)
    {
        INK_RETURN_IF(!Plan.AuxiliaryScope.valid(), true);
        ExpandedContainer& AuxRecord = Plan.Declarations;
        INK_RETURN_IF(Plan.ExpandedBatches == Plan.OrderedBatches.size(), AuxRecord.ExpansionCompleted);
        AuxRecord.ContainerDef = Plan.HostDeclDef;
        AuxRecord.InstanceKey = Plan.HostKey;
        AuxRecord.Kind = DeclContainerKind::ModuleTopLevel;
        AuxRecord.ContainerScope = Plan.AuxiliaryScope;

        bool AllOk = true;
        // An auxiliary decorator can enqueue further batches for the same host.
        // Register the whole available batch before inspecting its declarations.
        std::size_t I = AuxRecord.OrderedDecls.size();
        while (Plan.ExpandedBatches < Plan.OrderedBatches.size() || I < AuxRecord.OrderedDecls.size())
        {
            while (Plan.ExpandedBatches < Plan.OrderedBatches.size())
            {
                const auto Batch = Plan.OrderedBatches[Plan.ExpandedBatches++];
                std::vector<ExpansionPoint> FullChain(Batch.ParentExpansionChain.begin(), Batch.ParentExpansionChain.end());
                FullChain.push_back(Batch.OriginPoint);
                const auto Interned = Session.hirArena().copySlice(std::span<const ExpansionPoint>(FullChain));
                AllOk &= expandGeneratedDecls(AuxRecord, AuxRecord.ContainerScope, Batch.AddedTopLevelDecls, Batch.BatchHygiene, Interned);
            }
            if (I == AuxRecord.OrderedDecls.size())
            {
                break;
            }
            const hir::DefId AuxDef = AuxRecord.OrderedDecls[I++];
            SemDeclHeader* Hdr = Session.getMutableDeclHeader(AuxDef);
            if (Hdr == nullptr)
            {
                continue;
            }

            const std::string SymName = Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string("<extend>");
            bool UsesDynamicIdent = false;
            if (Hdr->AstDecl != nullptr)
            {
                switch (Hdr->AstDecl->getKind())
                {
                case frontend::ast::DeclKind::Func:
                    UsesDynamicIdent = frontend::ast::cast<frontend::ast::FuncDecl>(Hdr->AstDecl)->Name.isDynamicIdent();
                    break;
                case frontend::ast::DeclKind::CompositeType:
                    UsesDynamicIdent = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(Hdr->AstDecl)->Name.isDynamicIdent();
                    break;
                case frontend::ast::DeclKind::Interface:
                    UsesDynamicIdent = frontend::ast::cast<frontend::ast::InterfaceDecl>(Hdr->AstDecl)->Name.isDynamicIdent();
                    break;
                case frontend::ast::DeclKind::TypeAlias:
                    UsesDynamicIdent = frontend::ast::cast<frontend::ast::TypeAliasDecl>(Hdr->AstDecl)->Name.isDynamicIdent();
                    break;
                case frontend::ast::DeclKind::Var:
                    for (const auto& B : frontend::ast::cast<frontend::ast::VarDecl>(Hdr->AstDecl)->Bindings)
                    {
                        if (B.Target != nullptr && B.Target->name() != nullptr && B.Target->name()->isDynamicIdent())
                        {
                            UsesDynamicIdent = true;
                            break;
                        }
                    }
                    break;
                default:
                    break;
                }
            }
            const bool IsCallSiteVis = UsesDynamicIdent || (Hdr->Hygiene.valid() && Session.hygieneTable().get(Hdr->Hygiene).IsCallSite);
            const bool IsForbiddenExt = Hdr->Kind == SemDeclKind::Extend;
            const bool IsPublicVis = Hdr->Visibility == frontend::ast::VisibilityKind::Public;
            const bool IsForbiddenLink = Hdr->DecodedAttrs != nullptr && (Hdr->DecodedAttrs->IsLinkExport || Hdr->DecodedAttrs->IsGlobalAllocator);
            if (IsForbiddenExt || IsPublicVis || IsCallSiteVis || IsForbiddenLink)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaVisibleInstantiationOutput>(Hdr->Origin.Source, Hdr->Origin.Span, SymName);
                AllOk = false;
                continue;
            }
            AllOk &= validateDeclContextRules(DeclContainerKind::ModuleTopLevel, false, AuxDef);
            if (Hdr->AstDecl && (Hdr->AstDecl->getKind() == frontend::ast::DeclKind::CompositeType || Hdr->AstDecl->getKind() == frontend::ast::DeclKind::Interface) && !Hdr->IsTemplate)
            {
                AllOk &= expandNominalBody(*Hdr, &AuxRecord);
            }
            else if (Decorators != nullptr && !rawDecoratorsOfDecl(Hdr->AstDecl).empty())
            {
                AllOk &= applyDeclDecorators(AuxDef, AuxRecord.ContainerScope, DeclContainerKind::ModuleTopLevel, false, Plan.HostKey, Plan.HostDefModule, AuxRecord, nullptr, &AuxRecord);
            }
        }
        assignDeterministicExpandedOrders(AuxRecord);
        AuxRecord.ExpansionCompleted = AllOk;
        return AllOk;
    }

    bool DeclExpander::expandNominalBody(const SemDeclHeader& Header, ExpandedContainer* OwningModuleRecord)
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
            QueryGuard Guard(Session.queryEngine(), Key, Owner->Origin.Source, Owner->Origin.Span);
            INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, false);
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
            const auto OwnerWK = Session.wellKnownItems().identify(Owner->Def);
            Names.scope(Record.ContainerScope).BoundSelfType = OwnerWK == WellKnownItemKind::StringType ? Session.typeTable().builtinString() : Session.typeTable().internNominal(Owner->Def, NominalFlags);
            const LintSnapshotGuard Lint(Session.lintScopes(), Owner->InheritedAllowLintMask);
            bool Ok = expandBaseItems(Record, Owner->LexicalScope, RawBases, Owner->Hygiene, Owner->Origin.ExpansionChain, Owner->Origin.Source);
            Ok &= preregisterStaticDecls(Record, RawMembers, Owner->Hygiene, Owner->Origin.ExpansionChain);
            Ok &= evaluateDeclarationAttributes(Record);
            if (!Record.DeferredPendingDecls.empty())
            {
                PendingContainerEntry ContEntry{Mod, Session.getSourceModule(Mod), &Record, Owner->Hygiene, Owner->Origin.ExpansionChain};
                Ok &= expandWorkItemsToFixedPoint(std::span(&ContEntry, 1U), {});
            }
            // Apply member decorators first (in declaration order) before the host type's own decorators.
            std::size_t MIdx = 0;
            for (; MIdx < Record.OrderedDecls.size(); ++MIdx)
            {
                const hir::DefId MemberDef = Record.OrderedDecls[MIdx];
                const auto* MemberHdr = Session.findLoadedDeclHeader(MemberDef);
                if (MemberHdr == nullptr || MemberHdr->AstDecl == nullptr)
                {
                    continue;
                }
                const bool IsNestedType = MemberHdr->AstDecl->getKind() == frontend::ast::DeclKind::CompositeType || MemberHdr->AstDecl->getKind() == frontend::ast::DeclKind::Interface;
                if (!IsNestedType && !rawDecoratorsOfDecl(MemberHdr->AstDecl).empty())
                {
                    Ok &= applyDeclDecorators(MemberDef, Record.ContainerScope, Record.Kind, false, nullptr, Mod, Record, nullptr, OwningModuleRecord);
                }
            }
            // Apply the host type's own decorators (Member / Augment / TopLevel / StaticValidate).
            if (!rawDecoratorsOfDecl(Owner->AstDecl).empty())
            {
                const ScopeKind OwnerParentKind = Session.nameResolver().scope(Owner->LexicalScope).Kind;
                const DeclContainerKind OwnerParentCont = OwnerParentKind == ScopeKind::ModuleRoot ? DeclContainerKind::ModuleTopLevel : (OwnerParentKind == ScopeKind::InterfaceBody ? DeclContainerKind::InterfaceBody : (OwnerParentKind == ScopeKind::ExtendBody ? DeclContainerKind::ExtendBody : DeclContainerKind::StructBody));
                Ok &= applyDeclDecorators(Owner->Def, Owner->LexicalScope, OwnerParentCont, false, nullptr, Mod, OwningModuleRecord != nullptr ? *OwningModuleRecord : Record, &Record, OwningModuleRecord);
            }
            // The host may itself have appended decorated members. Visit their products too.
            for (; MIdx < Record.OrderedDecls.size(); ++MIdx)
            {
                const auto Def = Record.OrderedDecls[MIdx];
                const auto* Member = Session.findLoadedDeclHeader(Def);
                if (Member && Member->AstDecl && Member->AstDecl->getKind() != frontend::ast::DeclKind::CompositeType && Member->AstDecl->getKind() != frontend::ast::DeclKind::Interface)
                {
                    Ok &= applyDeclDecorators(Def, Record.ContainerScope, Record.Kind, false, nullptr, Mod, Record, nullptr, OwningModuleRecord);
                }
            }
            for (const auto Def : Record.OrderedDecls)
            {
                if (Owner->Origin.HostInstanceKey)
                {
                    auto* Member = Session.getMutableDeclHeader(Def);
                    Member->Origin.HostDefModule = Owner->Origin.HostDefModule;
                    Member->Origin.HostDeclDef = Owner->Origin.HostDeclDef;
                    Member->Origin.HostInstanceKey = Owner->Origin.HostInstanceKey;
                }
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

    bool DeclExpander::expandExtendBody(const SemDeclHeader& Header, ExpandedContainer* OwningModuleRecord)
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
        QueryGuard Guard(Session.queryEngine(), Key, Header.Origin.Source, Header.Origin.Span);
        INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, false);
        ExpandedContainer Record;
        Record.ContainerDef = Header.Def;
        Record.Kind = DeclContainerKind::ExtendBody;
        Record.ContainerScope = Names.createScope(Header.LexicalScope, Mod, ScopeKind::ExtendBody, Header.Def);

        const LintSnapshotGuard Lint(Session.lintScopes(), Header.InheritedAllowLintMask);
        bool Ok = preregisterStaticDecls(Record, Ext->Members, Header.Hygiene, Header.Origin.ExpansionChain);
        Ok &= evaluateDeclarationAttributes(Record);
        if (!Record.DeferredPendingDecls.empty())
        {
            PendingContainerEntry ContEntry{Mod, Session.getSourceModule(Mod), &Record, Header.Hygiene, Header.Origin.ExpansionChain};
            Ok &= expandWorkItemsToFixedPoint(std::span(&ContEntry, 1U), {});
        }
        for (std::size_t MIdx = 0U; MIdx < Record.OrderedDecls.size(); ++MIdx)
        {
            const hir::DefId MemberDef = Record.OrderedDecls[MIdx];
            const auto* MemberHdr = Session.findLoadedDeclHeader(MemberDef);
            if (MemberHdr != nullptr && !rawDecoratorsOfDecl(MemberHdr->AstDecl).empty())
            {
                Ok &= applyDeclDecorators(MemberDef, Record.ContainerScope, DeclContainerKind::ExtendBody, false, nullptr, Mod, Record, nullptr, OwningModuleRecord);
            }
        }
        if (!rawDecoratorsOfDecl(Header.AstDecl).empty())
        {
            Ok &= applyDeclDecorators(Header.Def, Header.LexicalScope, DeclContainerKind::ModuleTopLevel, false, nullptr, Mod, OwningModuleRecord != nullptr ? *OwningModuleRecord : Record, &Record, OwningModuleRecord);
        }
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
                std::unique_ptr<ExpansionQuery> Query;
                bool PreregOk = true;
                bool ImportOk = true;
                bool AttrsOk = true;
                std::unordered_set<hir::DefId, hir::DefIdHash> Expanded;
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
            Entry.Query = std::make_unique<ExpansionQuery>(Session.queryEngine(), Key, SrcMod->sourceId());
            INK_RETURN_IF(Entry.Query->enterResult() != QueryEnterResult::Entered, false);
            const ExpansionQueryScope Active(Entry.Query.get());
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
            const ExpansionQueryScope Active(Entry.Query.get());
            Entry.ImportOk = Imports.bindModuleImports(Entry.ModId, Entry.SrcMod->astRoot()->Items, SccModules);
        }

        // Bind dynamic attribute and decorator names before decoding mounts.
        for (auto& Entry : Pending)
        {
            if (std::ranges::any_of(Entry.Record.DeferredPendingDecls, [](const DeferredDecl& Item)
                                    {
                                        return Item.Syntax->getKind() == frontend::ast::DeclKind::Attribute || Item.Syntax->getKind() == frontend::ast::DeclKind::Decorator;
                                    }))
            {
                PendingContainerEntry Container{Entry.ModId, Entry.SrcMod, &Entry.Record, Session.hygieneTable().rootHygieneForModule(Entry.ModId), {}, Entry.Query.get()};
                Entry.PreregOk &= expandWorkItemsToFixedPoint(std::span(&Container, 1U), SccModules, ExpansionPass::MetaDeclarations);
            }
        }

        // 3. Evaluate and decode declaration & import attributes across the SCC before resolving same-SCC from-imports.
        for (PendingModule& Entry : Pending)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const ExpansionQueryScope Active(Entry.Query.get());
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

        // Pre-register DecoratorDecl definitions across the SCC so decorators can be applied to sibling/earlier declarations.
        const auto RegisterDecorators = [&]()
        {
            if (!Decorators)
            {
                return;
            }
            for (PendingModule& Entry : Pending)
            {
                const ExpansionQueryScope Active(Entry.Query.get());
                for (const hir::DefId Def : Entry.Record.OrderedDecls)
                {
                    const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Def);
                    if (Hdr != nullptr && Hdr->Kind == SemDeclKind::Decorator && Entry.Expanded.insert(Def).second && Hdr->AstDecl != nullptr && Hdr->AstDecl->getKind() == frontend::ast::DeclKind::Decorator)
                    {
                        Entry.AttrsOk &= Decorators->registerDecoratorDecl(Def, *frontend::ast::cast<frontend::ast::DecoratorDecl>(Hdr->AstDecl), Entry.Record.ContainerScope);
                    }
                }
            }
        };
        const auto ExpandDeclarations = [&](PendingModule& Entry, bool MountedOnly)
        {
            bool ModuleOk = true;
            for (std::size_t DeclIdx = 0U; DeclIdx < Entry.Record.OrderedDecls.size(); ++DeclIdx)
            {
                const hir::DefId Def = Entry.Record.OrderedDecls[DeclIdx];
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (Header == nullptr || Entry.Expanded.contains(Def) || (MountedOnly && rawDecoratorsOfDecl(Header->AstDecl).empty()))
                {
                    continue;
                }
                Entry.Expanded.insert(Def);
                if (Header->IsTemplate && Header->AstDecl && (Header->AstDecl->getKind() == frontend::ast::DeclKind::CompositeType || Header->AstDecl->getKind() == frontend::ast::DeclKind::Interface || Header->AstDecl->getKind() == frontend::ast::DeclKind::Extend))
                {
                    ModuleOk &= preregisterTemplateContainerMembers(*Header, Entry.Record);
                    if (!rawDecoratorsOfDecl(Header->AstDecl).empty())
                    {
                        if (const ExpandedContainer* TCont = Session.findExpandedContainer(Def, nullptr))
                        {
                            ExpandedContainer MutableCopy = *TCont;
                            ScopeId DecoScope = Header->LexicalScope;
                            if (const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Def)); LoadedSkel && *LoadedSkel != nullptr)
                            {
                                DecoScope = (*LoadedSkel)->TemplateParamScope;
                            }
                            ModuleOk &= applyDeclDecorators(Def, DecoScope, DeclContainerKind::ModuleTopLevel, false, nullptr, Entry.ModId, Entry.Record, &MutableCopy, &Entry.Record);
                            assignDeterministicExpandedOrders(MutableCopy);
                            Session.storeExpandedContainer(Def, nullptr, std::move(MutableCopy));
                        }
                    }
                }
                else if (Header->AstDecl && (Header->AstDecl->getKind() == frontend::ast::DeclKind::CompositeType || Header->AstDecl->getKind() == frontend::ast::DeclKind::Interface))
                {
                    if (Header->IsOpaqueFfi && !rawDecoratorsOfDecl(Header->AstDecl).empty())
                    {
                        ModuleOk &= applyDeclDecorators(Def, Entry.Record.ContainerScope, DeclContainerKind::ModuleTopLevel, false, nullptr, Entry.ModId, Entry.Record, nullptr, &Entry.Record);
                    }
                    else
                    {
                        ModuleOk &= expandNominalBody(*Header, &Entry.Record);
                    }
                }
                else if (Header->Kind == SemDeclKind::Extend)
                {
                    ModuleOk &= expandExtendBody(*Header, &Entry.Record);
                }
                else if (!rawDecoratorsOfDecl(Header->AstDecl).empty())
                {
                    ScopeId DecoScope = Entry.Record.ContainerScope;
                    if (Header->IsTemplate)
                    {
                        if (const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Def)); LoadedSkel && *LoadedSkel != nullptr)
                        {
                            DecoScope = (*LoadedSkel)->TemplateParamScope;
                        }
                    }
                    ModuleOk &= applyDeclDecorators(Def, DecoScope, DeclContainerKind::ModuleTopLevel, false, nullptr, Entry.ModId, Entry.Record, nullptr, &Entry.Record);
                }
            }
            return ModuleOk;
        };

        // 4. Expand deferred top-level items across the SCC to a deterministic fixed point with atomic same-SCC import rebinding and speculative recheck.
        std::vector<ModuleId> ActiveSccMods;
        ActiveSccMods.reserve(Pending.size());
        bool HasAnyDeferredItems = false;
        if (!Pending.empty())
        {
            std::vector<PendingContainerEntry> SccContainers;
            SccContainers.reserve(Pending.size());
            for (PendingModule& Entry : Pending)
            {
                HasAnyDeferredItems |= !Entry.Record.DeferredPendingDecls.empty();
                SccContainers.push_back(PendingContainerEntry{Entry.ModId, Entry.SrcMod, &Entry.Record, Session.hygieneTable().rootHygieneForModule(Entry.ModId), {}, Entry.Query.get()});
                ActiveSccMods.push_back(Entry.ModId);
            }
            if (HasAnyDeferredItems)
            {
                static_cast<void>(Imports.rebindModuleSccImports(ActiveSccMods, false));
                RegisterDecorators();
                for (auto& Entry : Pending)
                {
                    const ExpansionQueryScope Active(Entry.Query.get());
                    Entry.AttrsOk &= ExpandDeclarations(Entry, true);
                }
                AllOk &= expandWorkItemsToFixedPoint(SccContainers, ActiveSccMods);
                for (std::size_t I = 0; I < Pending.size(); ++I)
                {
                    Pending[I].AttrsOk &= !SccContainers[I].Failed;
                }
            }
        }

        // 5. Finalize deferred same-SCC imports (now seeing all expanded declarations and decoded #[init] hooks), expand nested containers & decorators, and commit ExpandDeclScope per module.
        const bool DeferredImportsOk = ActiveSccMods.empty() ? true : (HasAnyDeferredItems ? Imports.rebindModuleSccImports(ActiveSccMods, true) : Imports.rebindDeferredSameSccImports(ActiveSccMods, true));
        RegisterDecorators();
        for (PendingModule& Entry : Pending)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            bool ModuleOk = Entry.PreregOk && Entry.ImportOk && Entry.AttrsOk && DeferredImportsOk;
            const auto ModDef = Entry.Record.ContainerDef;
            {
                const ExpansionQueryScope Active(Entry.Query.get());
                ModuleOk &= ExpandDeclarations(Entry, false);
                for (const hir::DefId MemberDef : Entry.Record.OrderedDecls)
                {
                    ModuleOk &= validateDeclContextRules(Entry.Record.Kind, false, MemberDef);
                }

                assignDeterministicExpandedOrders(Entry.Record);
                Entry.Record.ExpansionCompleted = ModuleOk;
                if (ModuleOk)
                {
                    Session.storeExpandedContainer(ModDef, nullptr, std::move(Entry.Record));
                }
            }
            if (Entry.Query->finish(ModuleOk) != QueryStatus::Completed)
            {
                if (!ModuleOk && !Session.options().Cancel.isCancelled())
                {
                    Session.storeExpandedContainer(ModDef, nullptr, std::move(Entry.Record));
                }
                AllOk = false;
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

    bool DeclExpander::preregisterTemplateContainerMembers(const SemDeclHeader& Header, ExpandedContainer& Module)
    {
        if (Session.findExpandedContainer(Header.Def, nullptr) != nullptr)
        {
            return true;
        }
        ExpandedContainer Record;
        Record.ContainerDef = Header.Def;
        std::span<const frontend::ast::Decl* const> RawMembers;
        ScopeKind ScopeK = ScopeKind::NominalBody;
        if (Header.AstDecl->getKind() == frontend::ast::DeclKind::CompositeType)
        {
            const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(Header.AstDecl);
            if (!Comp->Members)
            {
                return true;
            }
            switch (Comp->TypeKind)
            {
            case frontend::ast::CompositeTypeKind::Struct:
                Record.Kind = DeclContainerKind::StructBody;
                break;
            case frontend::ast::CompositeTypeKind::Class:
                Record.Kind = DeclContainerKind::ClassBody;
                break;
            case frontend::ast::CompositeTypeKind::Union:
                Record.Kind = DeclContainerKind::UnionBody;
                break;
            case frontend::ast::CompositeTypeKind::Enum:
                Record.Kind = DeclContainerKind::EnumBody;
                break;
            }
            RawMembers = *Comp->Members;
        }
        else if (Header.AstDecl->getKind() == frontend::ast::DeclKind::Interface)
        {
            const auto* Iface = frontend::ast::cast<frontend::ast::InterfaceDecl>(Header.AstDecl);
            Record.Kind = DeclContainerKind::InterfaceBody;
            ScopeK = ScopeKind::InterfaceBody;
            RawMembers = Iface->Members;
        }
        else if (Header.AstDecl->getKind() == frontend::ast::DeclKind::Extend)
        {
            const auto* Ext = frontend::ast::cast<frontend::ast::ExtendDecl>(Header.AstDecl);
            Record.Kind = DeclContainerKind::ExtendBody;
            ScopeK = ScopeKind::ExtendBody;
            RawMembers = Ext->Members;
        }
        else
        {
            return true;
        }

        const ModuleId Mod = Session.nameResolver().scope(Header.LexicalScope).OwnerModule;
        Record.ContainerScope = Session.nameResolver().createScope(Header.LexicalScope, Mod, ScopeK, Header.Def);
        bool Ok = preregisterStaticDecls(Record, RawMembers, Header.Hygiene, Header.Origin.ExpansionChain);
        const bool HasMounts = std::ranges::any_of(Record.OrderedDecls, [&](hir::DefId Def)
                                                   {
                                                       const auto* Member = Session.findLoadedDeclHeader(Def);
                                                       return Member && (!rawAttributesOfDecl(Member->AstDecl).empty() || !rawDecoratorsOfDecl(Member->AstDecl).empty());
                                                   });
        if (HasMounts || !Record.DeferredPendingDecls.empty())
        {
            if (const auto Loaded = Session.unwrapModuleLoad(Session.getTemplateSkeleton(Header.Def)); Loaded && *Loaded)
            {
                Session.nameResolver().scope(Record.ContainerScope).Parent = (*Loaded)->TemplateParamScope;
            }
            Ok &= evaluateDeclarationAttributes(Record);
            if (!Record.DeferredPendingDecls.empty())
            {
                PendingContainerEntry Entry{Mod, Session.getSourceModule(Mod), &Record, Header.Hygiene, Header.Origin.ExpansionChain};
                Ok &= expandWorkItemsToFixedPoint(std::span(&Entry, 1U), {}, ExpansionPass::TemplateDefinition);
            }
            for (std::size_t I = 0; I < Record.OrderedDecls.size(); ++I)
            {
                Ok &= applyDeclDecorators(Record.OrderedDecls[I], Record.ContainerScope, Record.Kind, false, nullptr, Mod, Record, nullptr, &Module);
            }
        }
        assignDeterministicExpandedOrders(Record);
        Record.ExpansionCompleted = false;
        Session.storeExpandedContainer(Header.Def, nullptr, std::move(Record));
        return Ok;
    }

    bool DeclExpander::expandInstantiatedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey, ScopeId SubstScope, const TemplateSkeleton& Skeleton)
    {
        const SemDeclHeader* Owner = Session.findLoadedDeclHeader(ContainerDef);
        INK_RETURN_IF(Owner == nullptr || Owner->AstDecl == nullptr, false);

        const QueryKey Key = QueryKey::makeDecl(QueryKind::ExpandDeclScope, ContainerDef, InstanceKey);
        QueryGuard Guard(Session.queryEngine(), Key, Owner->Origin.Source, Owner->Origin.Span);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            return true;
        }
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return false;
        }

        ExpandedContainer Record;
        Record.ContainerDef = ContainerDef;
        Record.InstanceKey = InstanceKey;
        std::span<const frontend::ast::BaseItem> RawBases;
        ScopeKind ScopeK = ScopeKind::NominalBody;
        if (Owner->AstDecl->getKind() == frontend::ast::DeclKind::CompositeType)
        {
            const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(Owner->AstDecl);
            switch (Comp->TypeKind)
            {
            case frontend::ast::CompositeTypeKind::Struct:
                Record.Kind = DeclContainerKind::StructBody;
                break;
            case frontend::ast::CompositeTypeKind::Class:
                Record.Kind = DeclContainerKind::ClassBody;
                break;
            case frontend::ast::CompositeTypeKind::Union:
                Record.Kind = DeclContainerKind::UnionBody;
                break;
            case frontend::ast::CompositeTypeKind::Enum:
                Record.Kind = DeclContainerKind::EnumBody;
                break;
            }
            RawBases = Comp->Bases;
        }
        else if (Owner->AstDecl->getKind() == frontend::ast::DeclKind::Interface)
        {
            const auto* Iface = frontend::ast::cast<frontend::ast::InterfaceDecl>(Owner->AstDecl);
            Record.Kind = DeclContainerKind::InterfaceBody;
            ScopeK = ScopeKind::InterfaceBody;
            RawBases = Iface->Bases;
        }
        else if (Owner->AstDecl->getKind() == frontend::ast::DeclKind::Extend)
        {
            Record.Kind = DeclContainerKind::ExtendBody;
            ScopeK = ScopeKind::ExtendBody;
        }
        else if (Owner->AstDecl->getKind() == frontend::ast::DeclKind::Attribute)
        {
            Record.Kind = DeclContainerKind::StructBody;
            ScopeK = ScopeKind::NominalBody;
        }
        else
        {
            return Guard.finish(QueryOutcome::Failure) == QueryStatus::Completed;
        }

        auto& Names = Session.nameResolver();
        const ModuleId Mod{ContainerDef.ModuleIndex};
        Record.ContainerScope = Names.createScope(SubstScope, Mod, ScopeK, ContainerDef);
        auto& ScopeNode = Names.scope(Record.ContainerScope);
        ScopeNode.ActiveInstance = InstanceKey;
        ScopeNode.ActiveSkeleton = &Skeleton;
        ScopeNode.ActiveSyntaxRoot = SyntaxRootId{0U};
        if (const auto InstType = Session.typeTable().findNominal(ContainerDef, InstanceKey))
        {
            ScopeNode.BoundSelfType = *InstType;
        }

        bool Ok = expandBaseItems(Record, Record.ContainerScope, RawBases, Owner->Hygiene, Owner->Origin.ExpansionChain, Owner->Origin.Source);

        const auto EvaluateDependentAttributes = [&](const SemDeclHeader& Header)
        {
            const bool Deferred = std::ranges::any_of(Header.AppliedAttrs, [](const AppliedAttribute& Attr)
                                                      {
                                                          return !Attr.IsEvaluated && Attr.RawAstItem;
                                                      });
            INK_RETURN_IF(!Deferred, true);
            const auto Before = Session.diagEmitter().hardErrorCount();
            const auto Attributes = AttrResolver.evaluateDeferredAttributes(Header.Def, InstanceKey, Header.AppliedAttrs, Record.ContainerScope);
            const auto* Decoded = AttrDecoder.decodePreSignatureForDecl(Header.Def, InstanceKey, Attributes);
            AttrResolver.recordAllowScopes(InstantiatedDeclKey{Header.Def, InstanceKey}, Attributes);
            Session.storeInstantiatedAttrs(Header.Def, InstanceKey, Attributes, Decoded);
            return Session.diagEmitter().hardErrorCount() == Before;
        };
        if (InstanceKey)
        {
            Ok &= EvaluateDependentAttributes(*Owner);
        }

        const auto TemplateStaticRes = Session.unwrapModuleLoad(Session.getExpandedContainer(ContainerDef, nullptr));
        if (const ExpandedContainer* TemplateStatic = TemplateStaticRes ? *TemplateStaticRes : nullptr)
        {
            const auto& StaticSyms = Names.scope(TemplateStatic->ContainerScope).Symbols;
            for (const auto& [SymName, Entries] : StaticSyms)
            {
                Names.scope(Record.ContainerScope).Symbols[SymName] = Entries;
            }
            Record.OrderedDecls = TemplateStatic->OrderedDecls;
            Record.DeclarationPositions.resize(Record.OrderedDecls.size());
            Record.DeferredPendingDecls = TemplateStatic->DeferredPendingDecls;
            Record.ExpandedBases.insert(Record.ExpandedBases.end(), TemplateStatic->ExpandedBases.begin(), TemplateStatic->ExpandedBases.end());
            Record.ValidationItems = TemplateStatic->ValidationItems;
        }

        const std::unordered_set<hir::DefId, hir::DefIdHash> Shared(Record.OrderedDecls.begin(), Record.OrderedDecls.end());
        if (InstanceKey != nullptr)
        {
            for (const hir::DefId MDef : Record.OrderedDecls)
            {
                const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MDef);
                if (MHdr == nullptr)
                {
                    continue;
                }
                Ok &= EvaluateDependentAttributes(*MHdr);
            }
        }
        else
        {
            Ok &= evaluateDeclarationAttributes(Record);
        }
        if (!Record.DeferredPendingDecls.empty())
        {
            PendingContainerEntry ContEntry{Mod, Session.getSourceModule(Mod), &Record, Owner->Hygiene, Owner->Origin.ExpansionChain};
            Ok &= expandWorkItemsToFixedPoint(std::span(&ContEntry, 1U), {});
        }
        // Apply decorators on newly instantiated/expanded members (routing TopLevel outputs to InstanceOutputRegistry!).
        for (std::size_t I = 0; I < Record.OrderedDecls.size(); ++I)
        {
            const hir::DefId MemberDef = Record.OrderedDecls[I];
            if (Shared.contains(MemberDef))
            {
                continue;
            }
            const auto* MemberHdr = Session.findLoadedDeclHeader(MemberDef);
            if (MemberHdr != nullptr && !rawDecoratorsOfDecl(MemberHdr->AstDecl).empty())
            {
                Ok &= applyDeclDecorators(MemberDef, Record.ContainerScope, Record.Kind, false, InstanceKey, Mod, Record, nullptr, nullptr);
            }
        }
        if (auto* Plan = Session.instanceOutputRegistry().findMutablePlan(InstanceKey))
        {
            // Keep the auxiliary namespace private to this instance. Hygiene still
            // selects declarations introduced by the same decorator application.
            Names.scope(Plan->AuxiliaryScope).Parent = SubstScope;
            Names.scope(Plan->AuxiliaryScope).ActiveInstance = InstanceKey;
            Names.scope(Record.ContainerScope).Parent = Plan->AuxiliaryScope;
            Ok &= expandInstanceAuxiliaryPlan(*Plan);
        }
        assignDeterministicExpandedOrders(Record);
        for (const hir::DefId MemberDef : Record.OrderedDecls)
        {
            Ok &= validateDeclContextRules(Record.Kind, false, MemberDef);
        }
        Record.ExpansionCompleted = Ok;
        if (Ok)
        {
            Session.storeExpandedContainer(ContainerDef, InstanceKey, std::move(Record));
        }
        return Guard.finish(Ok ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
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
        const bool InInstance = Record.InstanceKey != nullptr;
        const auto* Host = Session.findLoadedDeclHeader(Record.ContainerDef);
        const auto* Parent = Host && Host->Kind != SemDeclKind::Module ? &Host->Position : nullptr;
        hir::DefId PreviousVariant;
        std::uint32_t NextField = 0;
        std::uint32_t Order = 0;
        auto Block = Record.ValidationItems.begin();
        std::unordered_map<hir::DefId, const ExpandedDeclPosition*, hir::DefIdHash> Positions;
        Record.DeclarationPositions.resize(Record.OrderedDecls.size());
        for (std::size_t I = 0; I < Record.OrderedDecls.size(); ++I)
        {
            while (Block != Record.ValidationItems.end())
            {
                if ((*Block)->BlockAst && (*Block)->Position && (*Block)->Position->ExpandedOrder != Order)
                {
                    break;
                }
                Order += (*Block)->BlockAst != nullptr;
                ++Block;
            }
            const auto Def = Record.OrderedDecls[I];
            auto& Position = Record.DeclarationPositions[I];
            Position.Parent = Parent;
            Position.ExpandedOrder = Order++;
            if (!Record.ValidationItems.empty())
            {
                Positions.emplace(Def, &Position);
            }
            auto* Header = Session.getMutableDeclHeader(Def);
            if (!Header)
            {
                continue;
            }
            const bool Shared = InInstance && Header->Origin.HostInstanceKey != Record.InstanceKey;
            if (!Shared)
            {
                Header->ExpandedOrder = *Position.ExpandedOrder;
                Header->Position = Position;
            }
            if (Header->Kind == SemDeclKind::EnumVariant)
            {
                if (const auto* Variant = Session.findEnumVariantDetail(Def); Variant && Variant->PreviousVariant != PreviousVariant)
                {
                    auto Updated = *Variant;
                    Updated.PreviousVariant = PreviousVariant;
                    Session.storeEnumVariantDetail(Def, std::move(Updated), Shared ? Record.InstanceKey : nullptr);
                }
                PreviousVariant = Def;
            }
            if (Header->Kind == SemDeclKind::Field || Header->Kind == SemDeclKind::StaticField)
            {
                if (const auto* Field = Session.findVarDetail(Def); Field && Field->DirectFieldOrdinal != NextField)
                {
                    auto Updated = *Field;
                    Updated.DirectFieldOrdinal = NextField;
                    Session.storeVarDetail(Def, std::move(Updated), Shared ? Record.InstanceKey : nullptr);
                }
                ++NextField;
            }
        }
        for (auto*& Item : Record.ValidationItems)
        {
            if (!Item->DecoratorAst)
            {
                if (Item->Position && Item->Position->Parent != Parent)
                {
                    auto Copy = *Item;
                    Copy.Position = Session.allocateDeclPosition({Parent, Item->Position->ExpandedOrder});
                    Item = Session.allocateValidationItem(std::move(Copy));
                }
                continue;
            }
            if (const auto Found = Positions.find(Item->TargetDeclDef); Found != Positions.end())
            {
                auto Copy = *Item;
                Copy.Position = Found->second;
                Item = Session.allocateValidationItem(std::move(Copy));
            }
        }
        std::ranges::stable_sort(Record.ValidationItems, {}, [](const StaticValidationItem* Item)
                                 {
                                     return Item->Position && Item->Position->ExpandedOrder ? *Item->Position->ExpandedOrder : UINT32_MAX;
                                 });
    }
} // namespace ink::sema
