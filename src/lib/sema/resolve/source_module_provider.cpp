#include "ink/sema/session/module_interface.h"

#include "ink/core/name/name_pool.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_session.h"

#include <utility>

namespace ink::sema
{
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
        if (!RootScope.valid())
        {
            return Exported;
        }
        const LexicalScopeNode& Scope = Session.nameResolver().scope(RootScope);
        const auto Found = Scope.Symbols.find(SymbolName);
        if (Found == Scope.Symbols.end())
        {
            return Exported;
        }
        for (const ScopeBindingEntry& Entry : Found->second)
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
            if (Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsInitHook)
            {
                continue;
            }
            if (Header->Visibility == frontend::ast::VisibilityKind::Public)
            {
                Exported.push_back(Entry.Def);
            }
        }
        return Exported;
    }

    std::expected<ModuleRootLookupResult, ModuleLoadError> SourceModuleProvider::lookupInModuleRootScope(core::Name SymbolName)
    {
        ModuleRootLookupResult Result;
        if (RootScope.valid())
        {
            const LexicalScopeNode& Scope = Session.nameResolver().scope(RootScope);
            if (const auto Found = Scope.Symbols.find(SymbolName); Found != Scope.Symbols.end())
            {
                for (const ScopeBindingEntry& Entry : Found->second)
                {
                    if (Entry.IsImported)
                    {
                        continue;
                    }
                    const SemDeclHeader* Header = Session.findLoadedDeclHeader(Entry.Def);
                    if (Header != nullptr && Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsInitHook)
                    {
                        continue;
                    }
                    Result.Decls.push_back(Entry.Def);
                }
            }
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
        if (!RootScope.valid())
        {
            return Exported;
        }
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
            if (Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsInitHook)
            {
                continue;
            }
            if (Header.Visibility == frontend::ast::VisibilityKind::Public)
            {
                Exported.push_back(Header.Def);
            }
        }
        return Exported;
    }

    std::expected<HiddenDeclPresence, ModuleLoadError> SourceModuleProvider::probeHiddenDeclPresence(core::Name SymbolName)
    {
        HiddenDeclPresence Presence = HiddenDeclPresence::None;
        if (!RootScope.valid())
        {
            return Presence;
        }
        const LexicalScopeNode& Scope = Session.nameResolver().scope(RootScope);
        const auto Found = Scope.Symbols.find(SymbolName);
        if (Found == Scope.Symbols.end())
        {
            return Presence;
        }
        for (const ScopeBindingEntry& Entry : Found->second)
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
            if (Header->DecodedAttrs != nullptr && Header->DecodedAttrs->IsInitHook)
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
        if (SegText.empty() || SegText == "mod" || !DirectoryModule)
        {
            return std::nullopt;
        }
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
            if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def))
            {
                if (Header->Visibility == frontend::ast::VisibilityKind::Public)
                {
                    PublicExtends.push_back(Def);
                }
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
            if (Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsGlobalAllocator)
            {
                return GlobalAllocatorRef{Header.Def, nullptr};
            }
        }
        return std::nullopt;
    }

    std::expected<std::vector<hir::HirInitHookEntry>, ModuleLoadError> SourceModuleProvider::startupInitHooks()
    {
        std::vector<hir::HirInitHookEntry> Hooks;
        for (const SemDeclHeader& Header : Session.declHeadersInModule(Id))
        {
            if (Header.DecodedAttrs != nullptr && Header.DecodedAttrs->IsInitHook)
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
