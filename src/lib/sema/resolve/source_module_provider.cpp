#include "ink/sema/session/module_interface.h"

#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_session.h"

#include <span>
#include <utility>

namespace ink::sema
{
    namespace
    {
        std::span<const ScopeBindingEntry> rootBindings(const SemaSession& Session, ScopeId RootScope, core::Name Name)
        {
            INK_RETURN_IF(!RootScope.valid(), {});
            const auto& Symbols = Session.nameResolver().scope(RootScope).Symbols;
            const auto Found = Symbols.find(Name);
            INK_RETURN_IF(Found == Symbols.end(), {});
            return Found->second;
        }
    } // namespace

    SourceModuleProvider::SourceModuleProvider(SemaSession& Session, ModuleId Id, std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot)
        : Session(Session),
          Id(Id),
          Package(std::move(PackageName)),
          CanonicalModulePath(std::move(CanonicalPath)),
          PhysicalKey(std::move(PhysicalFileKey)),
          DirectoryModule(IsDirectoryMod),
          Source(Source),
          Root(AstRoot)
    {
    }

    ModuleId SourceModuleProvider::moduleId() const noexcept
    {
        return Id;
    }

    std::string_view SourceModuleProvider::packageName() const noexcept
    {
        return Package;
    }

    std::string_view SourceModuleProvider::canonicalPath() const noexcept
    {
        return CanonicalModulePath;
    }

    bool SourceModuleProvider::isConcreteModule() const noexcept
    {
        return true;
    }

    bool SourceModuleProvider::isDirectoryModule() const noexcept
    {
        return DirectoryModule;
    }

    bool SourceModuleProvider::isLoadedFromMetadata() const noexcept
    {
        return false;
    }

    std::expected<std::vector<hir::DefId>, ModuleLoadError> SourceModuleProvider::lookupExportedDecls(core::Name SymbolName)
    {
        std::vector<hir::DefId> Exported;
        for (const auto& Entry : rootBindings(Session, RootScope, SymbolName))
        {
            if (Entry.IsImported)
            {
                continue;
            }
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(Entry.Def);
            if (Header && !Header->isInitHook() && Header->Visibility == frontend::ast::VisibilityKind::Public)
            {
                Exported.push_back(Entry.Def);
            }
        }
        return Exported;
    }

    std::expected<ModuleRootLookupResult, ModuleLoadError> SourceModuleProvider::lookupInModuleRootScope(core::Name SymbolName, ModuleRootLookupMode Mode)
    {
        ModuleRootLookupResult Result;
        for (const auto& Entry : rootBindings(Session, RootScope, SymbolName))
        {
            if (Mode == ModuleRootLookupMode::Qualified)
            {
                const auto* Header = Session.findLoadedDeclHeader(Entry.Def);
                if (Entry.IsImported || (Header && Header->isInitHook()))
                {
                    continue;
                }
            }
            Result.Decls.push_back(Entry.Def);
        }
        if (const NamespaceTreeNode* Tree = Session.nameResolver().moduleNamespaceTree(Id))
        {
            if (const auto Child = Tree->Children.find(SymbolName); Child != Tree->Children.end())
            {
                Result.NamespaceNode = Child->second.get();
                if (Child->second->IsAlias)
                {
                    Result.AliasTargetModule = Child->second->BoundModule;
                }
            }
        }
        return Result;
    }

    std::expected<std::vector<hir::DefId>, ModuleLoadError> SourceModuleProvider::allExportedDecls()
    {
        std::vector<hir::DefId> Exported;
        INK_RETURN_IF(!RootScope.valid(), Exported);
        const auto& RootSyms = Session.nameResolver().scope(RootScope).Symbols;
        for (const SemDeclHeader& Header : Session.declHeadersInModule(Id))
        {
            if (Header.OwnerDef.valid() && Header.OwnerDef != moduleDef())
            {
                continue;
            }
            if (Header.Kind == SemDeclKind::Module || Header.Kind == SemDeclKind::Extend)
            {
                continue;
            }
            if (Header.isInitHook() || Header.Visibility != frontend::ast::VisibilityKind::Public)
            {
                continue;
            }
            const auto It = RootSyms.find(Header.Name);
            if (It == RootSyms.end())
            {
                continue;
            }
            const bool InRoot = std::ranges::any_of(It->second, [&](const ScopeBindingEntry& Entry)
                                                    {
                                                        return !Entry.IsImported && Entry.Def == Header.Def;
                                                    });
            if (InRoot)
            {
                Exported.push_back(Header.Def);
            }
        }
        return Exported;
    }

    std::expected<HiddenDeclPresence, ModuleLoadError> SourceModuleProvider::probeHiddenDeclPresence(core::Name SymbolName)
    {
        HiddenDeclPresence Presence = HiddenDeclPresence::None;
        for (const auto& Entry : rootBindings(Session, RootScope, SymbolName))
        {
            if (Entry.IsImported)
            {
                continue;
            }
            const SemDeclHeader* Header = Session.findLoadedDeclHeader(Entry.Def);
            if (Header == nullptr)
            {
                continue;
            }
            if (Header->isInitHook())
            {
                Presence = Presence | HiddenDeclPresence::HasInitHook;
            }
            else if (Header->Visibility != frontend::ast::VisibilityKind::Public)
            {
                Presence = Presence | HiddenDeclPresence::HasPrivateDecl;
            }
        }
        return Presence;
    }

    std::expected<std::optional<ModuleId>, ModuleLoadError> SourceModuleProvider::probeChildModule(core::Name Segment)
    {
        const std::string_view SegText = core::NamePool::instance().text(Segment);
        INK_RETURN_IF(SegText.empty() || SegText == core::DirectoryModuleName || !DirectoryModule, std::nullopt);
        std::string ChildPath = CanonicalModulePath;
        ChildPath.push_back('.');
        ChildPath.append(SegText);
        return Session.findModuleByPath(ChildPath);
    }

    std::expected<std::vector<hir::DefId>, ModuleLoadError> SourceModuleProvider::ownedPublicExtensions()
    {
        std::vector<hir::DefId> PublicExtends;
        for (hir::DefId Def : Session.extendRegistry().ownedExtensionsOf(Id))
        {
            const auto* Header = Session.findLoadedDeclHeader(Def);
            if (!Header)
            {
                continue;
            }
            if (Header->Visibility == frontend::ast::VisibilityKind::Public)
            {
                PublicExtends.push_back(Def);
                continue;
            }
            bool HasPublicMember = false;
            if (const ExpandedContainer* Members = Session.findExpandedContainer(Def, nullptr))
            {
                for (const hir::DefId MemberDef : Members->OrderedDecls)
                {
                    if (const auto* MemberHdr = Session.findLoadedDeclHeader(MemberDef); MemberHdr && MemberHdr->Visibility == frontend::ast::VisibilityKind::Public)
                    {
                        HasPublicMember = true;
                        break;
                    }
                }
                if (!HasPublicMember && Header->IsTemplate && !Members->DeferredPendingDecls.empty())
                {
                    HasPublicMember = true;
                }
            }
            else if (Header->AstDecl && Header->AstDecl->getKind() == frontend::ast::DeclKind::Extend)
            {
                const auto* ExtAst = frontend::ast::cast<frontend::ast::ExtendDecl>(Header->AstDecl);
                for (const frontend::ast::Decl* RawMember : ExtAst->Members)
                {
                    if (!RawMember)
                    {
                        continue;
                    }
                    if ((RawMember->getKind() == frontend::ast::DeclKind::Func && frontend::ast::cast<frontend::ast::FuncDecl>(RawMember)->modifiers().Visibility == frontend::ast::VisibilityKind::Public) || (RawMember->getKind() == frontend::ast::DeclKind::Var && frontend::ast::cast<frontend::ast::VarDecl>(RawMember)->modifiers().Visibility == frontend::ast::VisibilityKind::Public) || (RawMember->getKind() == frontend::ast::DeclKind::TypeAlias && frontend::ast::cast<frontend::ast::TypeAliasDecl>(RawMember)->modifiers().Visibility == frontend::ast::VisibilityKind::Public) || (Header->IsTemplate && (RawMember->getKind() == frontend::ast::DeclKind::ComptimeIf || RawMember->getKind() == frontend::ast::DeclKind::ComptimeFor || RawMember->getKind() == frontend::ast::DeclKind::Splice)))
                    {
                        HasPublicMember = true;
                        break;
                    }
                }
            }
            if (HasPublicMember)
            {
                PublicExtends.push_back(Def);
            }
        }
        return PublicExtends;
    }

    std::expected<std::vector<ModuleImportEdgeSummary>, ModuleLoadError> SourceModuleProvider::moduleImportEdges()
    {
        std::vector<ModuleImportEdgeSummary> Summary;
        for (const ModuleDepEdge& Edge : Session.moduleGraph().dependenciesOf(Id))
        {
            if (Edge.Kind == ModuleDepKind::ConservativeCandidate)
            {
                continue;
            }
            Summary.push_back(ModuleImportEdgeSummary{Edge.Target, Edge.Kind == ModuleDepKind::DisambiguationProbe});
        }
        return Summary;
    }

    std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError> SourceModuleProvider::globalAllocator()
    {
        for (const SemDeclHeader& Header : Session.declHeadersInModule(Id))
        {
            INK_RETURN_IF(Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsGlobalAllocator, GlobalAllocatorRef{Header.Def, nullptr});
        }
        return std::nullopt;
    }

    std::expected<std::vector<hir::HirInitHookEntry>, ModuleLoadError> SourceModuleProvider::startupInitHooks()
    {
        std::vector<hir::HirInitHookEntry> Hooks;
        for (const SemDeclHeader& Header : Session.declHeadersInModule(Id))
        {
            if (Header.isInitHook())
            {
                Hooks.push_back(hir::HirInitHookEntry{Header.Def, Id.Index, Header.DecodedAttrs->InitPriority, Header.ExpandedOrder});
            }
        }
        return Hooks;
    }

    std::expected<const SemDeclHeader*, ModuleLoadError> SourceModuleProvider::loadDeclHeader(hir::DefId Def)
    {
        return Session.findLoadedDeclHeader(Def);
    }

    std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> SourceModuleProvider::loadInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return Session.findInstantiatedAttrs(Def, Instance);
    }

    std::expected<const SemFunctionDetail*, ModuleLoadError> SourceModuleProvider::loadFunctionDetail(hir::DefId FuncDef, const hir::MonomorphKey* Instance)
    {
        return Session.findFunctionDetail(FuncDef, Instance);
    }

    std::expected<const SemVarDetail*, ModuleLoadError> SourceModuleProvider::loadVarDetail(hir::DefId VarDef, const hir::MonomorphKey* Instance)
    {
        return Session.findVarDetail(VarDef, Instance);
    }

    std::expected<const SemTypeAliasDetail*, ModuleLoadError> SourceModuleProvider::loadTypeAliasDetail(hir::DefId AliasDef, const hir::MonomorphKey* Instance)
    {
        return Session.findTypeAliasDetail(AliasDef, Instance);
    }

    std::expected<const SemEnumVariantDetail*, ModuleLoadError> SourceModuleProvider::loadEnumVariantDetail(hir::DefId VariantDef, const hir::MonomorphKey* Instance)
    {
        return Session.findEnumVariantDetail(VariantDef, Instance);
    }

    std::expected<const hir::NominalTypeInfo*, ModuleLoadError> SourceModuleProvider::loadNominalTypeInfo(hir::TypeId Type)
    {
        return Session.layoutTable().findNominalInfo(Type);
    }

    std::expected<const hir::TypeLayout*, ModuleLoadError> SourceModuleProvider::loadTypeLayout(hir::TypeId Type)
    {
        return Session.layoutTable().findLayout(Type);
    }

    std::expected<const hir::VTableLayout*, ModuleLoadError> SourceModuleProvider::loadClassVTable(hir::TypeId ClassType)
    {
        return Session.layoutTable().findClassVTable(ClassType);
    }

    std::expected<const hir::InterfaceTableLayout*, ModuleLoadError> SourceModuleProvider::loadInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType)
    {
        return Session.layoutTable().findInterfaceTable(ImplType, InterfaceType);
    }

    std::expected<const ValidatedExtend*, ModuleLoadError> SourceModuleProvider::loadExtendDetail(hir::DefId ExtendDef)
    {
        return Session.findValidatedExtend(ExtendDef);
    }

    std::expected<const ExpandedContainer*, ModuleLoadError> SourceModuleProvider::loadDeclShape(hir::DefId TargetDef, const hir::MonomorphKey* Instance)
    {
        return Session.findExpandedContainer(TargetDef, Instance);
    }

    std::expected<const TemplateSkeleton*, ModuleLoadError> SourceModuleProvider::loadTemplateSkeleton(hir::DefId TemplateDef)
    {
        return Session.findTemplateSkeleton(TemplateDef);
    }

    std::expected<const hir::HirFuncBody*, ModuleLoadError> SourceModuleProvider::loadEvaluatableBody(const BodyLookupKey& Key)
    {
        return Session.findLoweredBody(Key);
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SourceModuleProvider::loadMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance)
    {
        return Session.findMaterializedGlobalInit(GlobalDef, HostInstance);
    }

    std::expected<std::optional<hir::ConstValId>, ModuleLoadError> SourceModuleProvider::loadComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* HostInstance)
    {
        return Session.findComptimeConstVal(ConstDef, HostInstance);
    }

    std::expected<const AttributeDef*, ModuleLoadError> SourceModuleProvider::loadAttributeDef(hir::DefId AttrDef)
    {
        return Session.findAttributeDef(AttrDef);
    }

    std::expected<const DecoratorDef*, ModuleLoadError> SourceModuleProvider::loadDecoratorDef(hir::DefId DecDef)
    {
        return Session.findDecoratorDef(DecDef);
    }

    std::expected<bool, ModuleLoadError> SourceModuleProvider::hydrateWellKnownItems(WellKnownItems& OutItems)
    {
        static_cast<void>(OutItems);
        return true;
    }

    core::SourceId SourceModuleProvider::sourceId() const noexcept
    {
        return Source;
    }

    std::string_view SourceModuleProvider::physicalFileKey() const noexcept
    {
        return PhysicalKey;
    }

    const frontend::ast::TranslationUnit* SourceModuleProvider::astRoot() const noexcept
    {
        return Root;
    }

    ScopeId SourceModuleProvider::rootScope() const noexcept
    {
        return RootScope;
    }

    void SourceModuleProvider::setRootScope(ScopeId RootScopeId) noexcept
    {
        RootScope = RootScopeId;
    }
} // namespace ink::sema
