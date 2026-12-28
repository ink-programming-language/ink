#ifndef INK_SEMA_SESSION_MODULE_INTERFACE_H
#define INK_SEMA_SESSION_MODULE_INTERFACE_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/layout.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    struct AttributeDef;
    struct DecoratorDef;
    struct ExpandedContainer;
    struct InstantiatedDeclAttrs;
    struct NamespaceTreeNode;
    struct TemplateSkeleton;
    struct ValidatedExtend;
    struct WellKnownItems;

    enum class ModuleLoadErrorKind : std::uint8_t
    {
        ContainerCorrupted,
        InvalidRecordPayload,
        IncompatibleDependency,
        Io,
    };

    struct ModuleLoadError
    {
            ModuleLoadErrorKind Kind = ModuleLoadErrorKind::ContainerCorrupted;
            std::string Message;
            std::string ArtifactPath;
            std::uint16_t SectionKind = 0;
            std::uint32_t RecordIndex = 0;
            std::uint64_t ByteOffset = 0;
            std::error_code NativeError;
    };

    enum class HiddenDeclPresence : std::uint8_t
    {
        None = 0,
        HasPrivateDecl = 1U << 0,
        HasInitHook = 1U << 1,
    };

    constexpr HiddenDeclPresence operator|(HiddenDeclPresence Left, HiddenDeclPresence Right) noexcept
    {
        return static_cast<HiddenDeclPresence>(static_cast<std::uint8_t>(Left) | static_cast<std::uint8_t>(Right));
    }

    constexpr bool hasHiddenDeclFlag(HiddenDeclPresence Value, HiddenDeclPresence Flag) noexcept
    {
        return (static_cast<std::uint8_t>(Value) & static_cast<std::uint8_t>(Flag)) != 0U;
    }

    struct ModuleImportEdgeSummary
    {
            ModuleId TargetModule;
            bool IsDisambiguationProbe = false;
    };

    struct GlobalAllocatorRef
    {
            hir::DefId DeclDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
    };

    enum class ModuleRootLookupMode : std::uint8_t
    {
        Lexical,
        Qualified,
    };

    struct ModuleRootLookupResult
    {
            std::vector<hir::DefId> Decls;
            const NamespaceTreeNode* NamespaceNode = nullptr;
            std::optional<ModuleId> AliasTargetModule;
    };

    class ModuleInterface
    {
        public:
            virtual ~ModuleInterface() = default;

            virtual ModuleId moduleId() const noexcept = 0;
            hir::DefId moduleDef() const noexcept
            {
                return hir::DefId{moduleId().Index, hir::DefId::InvalidIndex - 1U};
            }

            virtual std::string_view packageName() const noexcept = 0;
            virtual std::string_view canonicalPath() const noexcept = 0;
            virtual bool isConcreteModule() const noexcept = 0;
            virtual bool isDirectoryModule() const noexcept = 0;
            virtual bool isLoadedFromMetadata() const noexcept = 0;

            virtual std::expected<std::vector<hir::DefId>, ModuleLoadError> lookupExportedDecls(core::Name SymbolName) = 0;
            virtual std::expected<ModuleRootLookupResult, ModuleLoadError> lookupInModuleRootScope(core::Name SymbolName, ModuleRootLookupMode Mode = ModuleRootLookupMode::Lexical) = 0;
            virtual std::expected<std::vector<hir::DefId>, ModuleLoadError> allExportedDecls() = 0;
            virtual std::expected<HiddenDeclPresence, ModuleLoadError> probeHiddenDeclPresence(core::Name SymbolName) = 0;
            virtual std::expected<std::optional<ModuleId>, ModuleLoadError> probeChildModule(core::Name Segment) = 0;
            virtual std::expected<std::vector<hir::DefId>, ModuleLoadError> ownedPublicExtensions()
            {
                return std::vector<hir::DefId>{};
            }

            virtual std::expected<std::vector<ModuleImportEdgeSummary>, ModuleLoadError> moduleImportEdges() = 0;

            virtual std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError> globalAllocator() = 0;
            virtual std::expected<std::vector<hir::HirInitHookEntry>, ModuleLoadError> startupInitHooks() = 0;

            virtual std::expected<const SemDeclHeader*, ModuleLoadError> loadDeclHeader(hir::DefId Def) = 0;

            virtual std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> loadInstantiatedAttrs(hir::DefId, const hir::MonomorphKey*)
            {
                return nullptr;
            }

            virtual std::expected<const SemFunctionDetail*, ModuleLoadError> loadFunctionDetail(hir::DefId FuncDef, const hir::MonomorphKey* Instance = nullptr) = 0;
            virtual std::expected<const SemVarDetail*, ModuleLoadError> loadVarDetail(hir::DefId VarDef, const hir::MonomorphKey* Instance = nullptr) = 0;

            virtual std::expected<const SemTypeAliasDetail*, ModuleLoadError> loadTypeAliasDetail(hir::DefId, const hir::MonomorphKey* = nullptr)
            {
                return nullptr;
            }

            virtual std::expected<const SemEnumVariantDetail*, ModuleLoadError> loadEnumVariantDetail(hir::DefId, const hir::MonomorphKey* = nullptr)
            {
                return nullptr;
            }

            virtual std::expected<const hir::NominalTypeInfo*, ModuleLoadError> loadNominalTypeInfo(hir::TypeId)
            {
                return nullptr;
            }

            virtual std::expected<const hir::TypeLayout*, ModuleLoadError> loadTypeLayout(hir::TypeId)
            {
                return nullptr;
            }

            virtual std::expected<const hir::VTableLayout*, ModuleLoadError> loadClassVTable(hir::TypeId)
            {
                return nullptr;
            }

            virtual std::expected<const hir::InterfaceTableLayout*, ModuleLoadError> loadInterfaceTable(hir::TypeId, hir::TypeId)
            {
                return nullptr;
            }

            virtual std::expected<const ValidatedExtend*, ModuleLoadError> loadExtendDetail(hir::DefId)
            {
                return nullptr;
            }

            virtual std::expected<const ExpandedContainer*, ModuleLoadError> loadDeclShape(hir::DefId, const hir::MonomorphKey*)
            {
                return nullptr;
            }

            virtual std::expected<const TemplateSkeleton*, ModuleLoadError> loadTemplateSkeleton(hir::DefId)
            {
                return nullptr;
            }

            virtual std::expected<const hir::HirFuncBody*, ModuleLoadError> loadEvaluatableBody(const BodyLookupKey&)
            {
                return nullptr;
            }

            virtual std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadMaterializedGlobalInit(hir::DefId, const hir::MonomorphKey*)
            {
                return std::nullopt;
            }

            virtual std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadComptimeConstVal(hir::DefId, const hir::MonomorphKey*)
            {
                return std::nullopt;
            }

            virtual std::expected<const AttributeDef*, ModuleLoadError> loadAttributeDef(hir::DefId)
            {
                return nullptr;
            }

            virtual std::expected<const DecoratorDef*, ModuleLoadError> loadDecoratorDef(hir::DefId)
            {
                return nullptr;
            }

            virtual std::expected<bool, ModuleLoadError> hydrateWellKnownItems(WellKnownItems&)
            {
                return true;
            }
    };

    class SourceModuleProvider final : public ModuleInterface
    {
        public:
            SourceModuleProvider(SemaSession& Session, ModuleId Id, std::string PackageName, std::string CanonicalPath, std::string PhysicalFileKey, bool IsDirectoryMod, core::SourceId Source, const frontend::ast::TranslationUnit* AstRoot);

            ModuleId moduleId() const noexcept override;
            std::string_view packageName() const noexcept override;
            std::string_view canonicalPath() const noexcept override;
            bool isConcreteModule() const noexcept override;
            bool isDirectoryModule() const noexcept override;
            bool isLoadedFromMetadata() const noexcept override;

            std::expected<std::vector<hir::DefId>, ModuleLoadError> lookupExportedDecls(core::Name SymbolName) override;
            std::expected<ModuleRootLookupResult, ModuleLoadError> lookupInModuleRootScope(core::Name SymbolName, ModuleRootLookupMode Mode = ModuleRootLookupMode::Lexical) override;
            std::expected<std::vector<hir::DefId>, ModuleLoadError> allExportedDecls() override;
            std::expected<HiddenDeclPresence, ModuleLoadError> probeHiddenDeclPresence(core::Name SymbolName) override;
            std::expected<std::optional<ModuleId>, ModuleLoadError> probeChildModule(core::Name Segment) override;
            std::expected<std::vector<hir::DefId>, ModuleLoadError> ownedPublicExtensions() override;
            std::expected<std::vector<ModuleImportEdgeSummary>, ModuleLoadError> moduleImportEdges() override;
            std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError> globalAllocator() override;
            std::expected<std::vector<hir::HirInitHookEntry>, ModuleLoadError> startupInitHooks() override;

            std::expected<const SemDeclHeader*, ModuleLoadError> loadDeclHeader(hir::DefId Def) override;
            std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> loadInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance) override;
            std::expected<const SemFunctionDetail*, ModuleLoadError> loadFunctionDetail(hir::DefId FuncDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const SemVarDetail*, ModuleLoadError> loadVarDetail(hir::DefId VarDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const SemTypeAliasDetail*, ModuleLoadError> loadTypeAliasDetail(hir::DefId AliasDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const SemEnumVariantDetail*, ModuleLoadError> loadEnumVariantDetail(hir::DefId VariantDef, const hir::MonomorphKey* Instance = nullptr) override;
            std::expected<const hir::NominalTypeInfo*, ModuleLoadError> loadNominalTypeInfo(hir::TypeId Type) override;
            std::expected<const hir::TypeLayout*, ModuleLoadError> loadTypeLayout(hir::TypeId Type) override;
            std::expected<const hir::VTableLayout*, ModuleLoadError> loadClassVTable(hir::TypeId ClassType) override;
            std::expected<const hir::InterfaceTableLayout*, ModuleLoadError> loadInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType) override;
            std::expected<const ValidatedExtend*, ModuleLoadError> loadExtendDetail(hir::DefId ExtendDef) override;
            std::expected<const ExpandedContainer*, ModuleLoadError> loadDeclShape(hir::DefId TargetDef, const hir::MonomorphKey* Instance) override;
            std::expected<const TemplateSkeleton*, ModuleLoadError> loadTemplateSkeleton(hir::DefId TemplateDef) override;
            std::expected<const hir::HirFuncBody*, ModuleLoadError> loadEvaluatableBody(const BodyLookupKey& Key) override;
            std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance) override;
            std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* HostInstance) override;
            std::expected<const AttributeDef*, ModuleLoadError> loadAttributeDef(hir::DefId AttrDef) override;
            std::expected<const DecoratorDef*, ModuleLoadError> loadDecoratorDef(hir::DefId DecDef) override;
            std::expected<bool, ModuleLoadError> hydrateWellKnownItems(WellKnownItems& OutItems) override;

            core::SourceId sourceId() const noexcept;
            std::string_view physicalFileKey() const noexcept;
            const frontend::ast::TranslationUnit* astRoot() const noexcept;
            ScopeId rootScope() const noexcept;
            void setRootScope(ScopeId Root) noexcept;

        private:
            SemaSession& Session;
            ModuleId Id;
            std::string Package;
            std::string CanonicalModulePath;
            std::string PhysicalKey;
            bool DirectoryModule = false;
            core::SourceId Source;
            const frontend::ast::TranslationUnit* Root = nullptr;
            ScopeId RootScope;
    };
} // namespace ink::sema

#endif
