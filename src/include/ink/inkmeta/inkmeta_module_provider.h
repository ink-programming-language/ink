#ifndef INK_INKMETA_INKMETA_MODULE_PROVIDER_H
#define INK_INKMETA_INKMETA_MODULE_PROVIDER_H

#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/session/module_interface.h"

#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::inkmeta
{
    class InkMetaModuleProvider final : public sema::ModuleInterface
    {
        public:
            InkMetaModuleProvider(sema::SemaSession& Session, PackageMetadataStore& Store, sema::ModuleId AssignedId, LocalRef ModuleRecordRef, std::string CanonicalPath, bool IsConcreteMod, bool IsDirectoryMod);

            sema::ModuleId moduleId() const noexcept override;
            std::string_view packageName() const noexcept override;
            std::string_view canonicalPath() const noexcept override;
            bool isConcreteModule() const noexcept override;
            bool isDirectoryModule() const noexcept override;
            bool isLoadedFromMetadata() const noexcept override;

            std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> lookupExportedDecls(core::Name SymbolName) override;
            std::expected<sema::ModuleRootLookupResult, sema::ModuleLoadError> lookupInModuleRootScope(core::Name SymbolName, sema::ModuleRootLookupMode Mode = sema::ModuleRootLookupMode::Lexical) override;
            std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> allExportedDecls() override;
            std::expected<sema::HiddenDeclPresence, sema::ModuleLoadError> probeHiddenDeclPresence(core::Name SymbolName) override;
            std::expected<std::optional<sema::ModuleId>, sema::ModuleLoadError> probeChildModule(core::Name Segment) override;
            std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> ownedPublicExtensions() override;
            std::expected<std::vector<sema::ModuleImportEdgeSummary>, sema::ModuleLoadError> moduleImportEdges() override;
            std::expected<std::optional<sema::GlobalAllocatorRef>, sema::ModuleLoadError> globalAllocator() override;
            std::expected<std::vector<hir::HirInitHookEntry>, sema::ModuleLoadError> startupInitHooks() override;

            std::expected<const sema::SemDeclHeader*, sema::ModuleLoadError> loadDeclHeader(hir::DefId Def) override;
            std::expected<const sema::InstantiatedDeclAttrs*, sema::ModuleLoadError> loadInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) override;
            std::expected<const sema::SemFunctionDetail*, sema::ModuleLoadError> loadFunctionDetail(hir::DefId FuncDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const sema::SemVarDetail*, sema::ModuleLoadError> loadVarDetail(hir::DefId VarDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const sema::SemTypeAliasDetail*, sema::ModuleLoadError> loadTypeAliasDetail(hir::DefId AliasDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const sema::SemEnumVariantDetail*, sema::ModuleLoadError> loadEnumVariantDetail(hir::DefId VariantDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const hir::NominalTypeInfo*, sema::ModuleLoadError> loadNominalTypeInfo(hir::TypeId Type) override;
            std::expected<const hir::TypeLayout*, sema::ModuleLoadError> loadTypeLayout(hir::TypeId Type) override;
            std::expected<const hir::VTableLayout*, sema::ModuleLoadError> loadClassVTable(hir::TypeId ClassType) override;
            std::expected<const hir::InterfaceTableLayout*, sema::ModuleLoadError> loadInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) override;
            std::expected<const sema::ValidatedExtend*, sema::ModuleLoadError> loadExtendDetail(hir::DefId ExtendDef) override;
            std::expected<const sema::ExpandedContainer*, sema::ModuleLoadError> loadDeclShape(hir::DefId TargetDef, const hir::MonomorphKey* Instance) override;
            std::expected<const sema::TemplateSkeleton*, sema::ModuleLoadError> loadTemplateSkeleton(hir::DefId TemplateDef) override;
            std::expected<const hir::HirFuncBody*, sema::ModuleLoadError> loadEvaluatableBody(const sema::BodyLookupKey& Key) override;
            std::expected<std::optional<hir::ConstValId>, sema::ModuleLoadError> loadMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance) override;
            std::expected<std::optional<hir::ConstValId>, sema::ModuleLoadError> loadComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* HostInstance) override;
            std::expected<const sema::AttributeDef*, sema::ModuleLoadError> loadAttributeDef(hir::DefId AttrDef) override;
            std::expected<const sema::DecoratorDef*, sema::ModuleLoadError> loadDecoratorDef(hir::DefId DecDef) override;
            std::expected<bool, sema::ModuleLoadError> hydrateWellKnownItems(sema::WellKnownItems& OutItems) override;

        private:
            static sema::ModuleLoadError toModuleLoadError(const MetaError& Error, std::string_view FallbackArtifactPath);
            std::expected<void, sema::ModuleLoadError> ensureModuleHeaderLoaded();
            std::expected<void, sema::ModuleLoadError> ensureNameDirectoryLoaded();
            std::expected<void, sema::ModuleLoadError> ensureBucketResolved(core::Name SymbolName);
            std::expected<void, sema::ModuleLoadError> ensureAllExportBucketsLoaded();
            std::expected<void, sema::ModuleLoadError> ensureRootScopeNamespaceLoaded();

            sema::SemaSession& Session;
            PackageMetadataStore& Store;
            sema::ModuleId AssignedModuleId;
            LocalRef ModuleHeaderRef;
            std::string CanonicalModulePath;
            bool ConcreteModule = true;
            bool DirectoryModule = false;
            bool HeaderDecoded = false;
            bool NameDirectoryDecoded = false;
            bool AllExportsDecoded = false;
            bool RootNamespaceDecoded = false;
            std::optional<LocalRef> RootScopeRef;
            std::optional<LocalRef> ExtensionIndexRef;
            std::vector<LocalRef> ChildModuleRefs;
            std::vector<LocalRef> ImportEdgeRefs;
            std::vector<LocalRef> ExportBucketRefs;
            std::vector<LocalRef> StartupHookRefs;
            std::unordered_map<core::Name, LocalRef> ExportBucketRefsByName;
            std::vector<core::Name> OrderedExportBucketNames;
            std::unordered_map<core::Name, std::vector<hir::DefId>> ExportBuckets;
            std::vector<hir::DefId> AllExportedList;
            std::unordered_map<core::Name, sema::HiddenDeclPresence> HiddenDeclFlags;
            std::unordered_map<core::Name, sema::ModuleId> ChildModulesBySegment;
            std::unordered_map<core::Name, std::vector<hir::DefId>> RootScopeSymbols;
            std::unordered_map<core::Name, sema::ModuleId> ImportedModuleAliasesCache;
    };
} // namespace ink::inkmeta

#endif
