#ifndef INK_INKMETA_PACKAGE_METADATA_STORE_H
#define INK_INKMETA_PACKAGE_METADATA_STORE_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/core/support/sha256.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/layout.h"
#include "ink/hir/types.h"
#include "ink/inkmeta/build_types.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/container_writer.h"
#include "ink/inkmeta/meta_format.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/sema_session.h"
#include "ink/target/target_context.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ink::inkmeta
{
    class PackageStoreRegistry;
    class PackageMetadataStore;

    // Cross-process read lease pinning an immutable published package generation until release.
    class GenerationLease final
    {
        public:
            GenerationLease() = default;
            ~GenerationLease();

            GenerationLease(const GenerationLease&) = delete;
            GenerationLease& operator=(const GenerationLease&) = delete;
            GenerationLease(GenerationLease&& Other) noexcept;
            GenerationLease& operator=(GenerationLease&& Other) noexcept;

            static constexpr std::string_view LeaseDirName = ".inkmeta.leases";

            static std::expected<std::unique_ptr<GenerationLease>, MetaError> acquireReadLease(std::string_view ManifestPath, std::span<const std::uint8_t, 16> BuildUuid);
            static std::unordered_set<std::string> collectActiveLeasedUuids(const std::filesystem::path& ManifestDir);
            std::string_view leasePath() const noexcept;
            bool isActive() const noexcept;
            void release() noexcept;

        private:
            struct State;
            std::unique_ptr<State> Impl;
    };

    class PackagePublication final
    {
        public:
            static std::expected<std::unique_ptr<PackagePublication>, MetaError> begin(std::string_view OutputInkMetaPath, std::string_view OutputCodeArtifactPath);
            std::string_view manifestPath() const noexcept;
            std::string_view codeArtifactPath() const noexcept;
            std::span<const std::uint8_t, 16> buildUuid() const noexcept;
            ~PackagePublication();

            PackagePublication(const PackagePublication&) = delete;
            PackagePublication& operator=(const PackagePublication&) = delete;

        private:
            friend class InkMetaSerializer;
            PackagePublication() = default;
            std::expected<PackageMetadataStore*, MetaError> commit(InkMetaContainerWriter& Writer, std::string_view PackageName, PackageStoreRegistry& Registry);
            struct State;
            std::unique_ptr<State> Data;
    };

    struct DependentPackageSummary
    {
            std::string PackageName;
            std::string PackageSemVer;
            std::array<std::uint8_t, 16> BuildUuid{};
            bool IsDirect = false;
            std::optional<std::string> ResourceRootRelPath;
    };

    struct DefinitionCoverageSummary
    {
            std::vector<std::pair<std::string, std::vector<std::uint8_t>>> SharedKeys;
            std::vector<std::pair<std::vector<std::uint8_t>, std::uint32_t>> StartupHosts;
    };

    struct WireEntityRef
    {
            std::uint16_t DepPackageOrdinal = 0U;
            LocalRef LocalDeclRef = LocalRef::null();
            std::string ModulePath;
            std::vector<std::uint8_t> StableDeclKey;

            bool isLocal() const noexcept
            {
                return DepPackageOrdinal == 0U;
            }
    };

    struct PackageManifestSummary
    {
            std::string PackageName;
            std::string PackageSemVer;
            std::array<std::uint8_t, 16> BuildUuid{};
            std::string ToolchainVer;
            std::string SemanticsVer;
            std::uint32_t TypeKeyVer = CurrentTypeKeyVer;
            std::uint32_t TableAbiVer = CurrentTableAbiVer;
            std::uint32_t InkCallAbiVersion = CurrentInkCallAbiVersion;
            sema::BootstrapMode Mode = sema::BootstrapMode::Normal;
            target::TargetArch Arch = target::TargetArch::Unknown;
            target::TargetOS OS = target::TargetOS::Unknown;
            target::TargetBackend Backend = target::TargetBackend::AOT;
            std::string AbiEnvironment;
            std::vector<std::string> AbiFlags;
            std::uint32_t PointerBits = 64U;
            std::uint32_t CIntBitWidth = 32U;
            bool SupportsCVariadic = true;
            std::uint64_t MaxAlignment = 8192U;
            target::ByteOrder Order = target::ByteOrder::LittleEndian;
            std::optional<core::Sha256Digest> PreprocEnvDigest;
            std::vector<std::pair<std::string, bool>> EffectiveFeatures;
            sema::PackageFilePermission ComptimeFileRequest;
            std::string ResourceRootBase;
            std::vector<LocalRef> ModuleHeaderRefs;
            std::vector<LocalRef> DepPackageRefs;
            std::vector<LocalRef> ArtifactRefs;
            std::optional<LocalRef> GlobalAllocatorModuleRef;
            std::optional<WireEntityRef> GlobalAllocatorDecl;
            std::optional<LocalRef> GlobalAllocatorInstanceRef;
            std::optional<LocalRef> WellKnownItemsRef;
            DefinitionCoverageSummary Coverage;
    };

    struct GeneratedLinkSymbol
    {
            enum class Role : std::uint8_t
            {
                Generated,
                AllocatorBridge,
            };

            enum class Kind : std::uint8_t
            {
                Function,
                Data,
            };

            std::string FinalSymbolName;
            std::vector<std::uint8_t> DefinitionKey;
            Role ProviderRole = Role::Generated;
            Kind SymbolKind = Kind::Function;
            std::vector<std::uint8_t> PhysicalContract;
            core::SourceId Source;
            core::SourceRange Span;
    };

    enum class RuntimeSymbolKind : std::uint8_t
    {
        Function = 0U,
        GlobalVar = 1U,
        Data = 2U,
        ClosureEntry = 3U,
    };

    enum class RuntimeFfiDirection : std::uint8_t
    {
        None = 0U,
        Import = 1U,
        Export = 2U,
    };

    constexpr std::string_view runtimeSymbolKindName(RuntimeSymbolKind Kind) noexcept
    {
        switch (Kind)
        {
        case RuntimeSymbolKind::Function:
            return "Function";
        case RuntimeSymbolKind::GlobalVar:
            return "GlobalVar";
        case RuntimeSymbolKind::Data:
            return "Data";
        case RuntimeSymbolKind::ClosureEntry:
            return "ClosureEntry";
        }
        return "Function";
    }

    constexpr std::optional<RuntimeSymbolKind> parseRuntimeSymbolKind(std::string_view Name) noexcept
    {
        if (Name == "Function")
        {
            return RuntimeSymbolKind::Function;
        }
        if (Name == "GlobalVar")
        {
            return RuntimeSymbolKind::GlobalVar;
        }
        if (Name == "Data")
        {
            return RuntimeSymbolKind::Data;
        }
        if (Name == "ClosureEntry")
        {
            return RuntimeSymbolKind::ClosureEntry;
        }
        return std::nullopt;
    }

    constexpr std::string_view runtimeFfiDirectionName(RuntimeFfiDirection Direction) noexcept
    {
        switch (Direction)
        {
        case RuntimeFfiDirection::None:
            return "None";
        case RuntimeFfiDirection::Import:
            return "Import";
        case RuntimeFfiDirection::Export:
            return "Export";
        }
        return "None";
    }

    constexpr std::optional<RuntimeFfiDirection> parseRuntimeFfiDirection(std::string_view Name) noexcept
    {
        if (Name == "None")
        {
            return RuntimeFfiDirection::None;
        }
        if (Name == "Import")
        {
            return RuntimeFfiDirection::Import;
        }
        if (Name == "Export")
        {
            return RuntimeFfiDirection::Export;
        }
        return std::nullopt;
    }

    struct DecodedRuntimeSymbol
    {
            LocalRef RecordRef = LocalRef::null();
            WireEntityRef Entity;
            std::optional<LocalRef> InstanceRef;
            RuntimeSymbolKind SymbolKind = RuntimeSymbolKind::Function;
            sema::MachineLinkageKind Linkage = sema::MachineLinkageKind::LocalInternal;
            RuntimeFfiDirection FfiDirection = RuntimeFfiDirection::None;
            std::optional<std::string> RawSymbolName;
            std::string MangledSymbolName;
            LocalRef SymbolTypeRef = LocalRef::null();
            std::optional<LocalRef> ClosureTypeRef;
            std::optional<bool> IsReadonly;
            bool IsReadonlySection = false;
            bool IsGlobalAllocator = false;
    };

    struct DecodedOdrDigest
    {
            LocalRef RecordRef = LocalRef::null();
            std::string EntityKind;
            std::vector<std::uint8_t> CanonicalTargetKeyBytes;
            core::Sha256Digest ContentDigest{};
            std::vector<std::uint8_t> StructuralSummaryBytes;
            LocalRef OriginRef = LocalRef::null();
    };

    struct DecodedCompactSymbol
    {
            LocalRef RecordRef = LocalRef::null();
            std::string MangledSymbolName;
            std::vector<std::uint8_t> CanonicalPayload;
            LocalRef OriginRef = LocalRef::null();
    };

    struct DecodedGeneratedLinkSymbol
    {
            LocalRef RecordRef = LocalRef::null();
            std::string FinalSymbolName;
            std::vector<std::uint8_t> DefinitionKey;
            GeneratedLinkSymbol::Role ProviderRole = GeneratedLinkSymbol::Role::Generated;
            GeneratedLinkSymbol::Kind SymbolKind = GeneratedLinkSymbol::Kind::Function;
            std::vector<std::uint8_t> PhysicalContract;
            LocalRef OriginRef = LocalRef::null();
    };

    struct AttrRecordSlotOrigin
    {
            std::array<std::uint8_t, 16> OriginBuildUuid{};
            LocalRef OriginLocalRef = LocalRef::null();

            bool operator==(const AttrRecordSlotOrigin& Other) const noexcept = default;
    };

    class PackageMetadataStore final
    {
        public:
            ~PackageMetadataStore();

            std::string_view packageName() const noexcept;
            std::string_view artifactPath() const noexcept;
            std::span<const std::uint8_t, 16> buildUuid() const noexcept;
            InkMetaContainerReader& container() noexcept;
            const InkMetaContainerReader& container() const noexcept;
            const PackageManifestSummary& manifest() const noexcept;
            std::span<const DependentPackageSummary> dependentPackages() const noexcept;
            std::span<const CompanionArtifactDesc> companionArtifacts() const noexcept;
            const std::unordered_map<std::string, bool>& effectiveFeatures() const noexcept;
            sema::PackageFilePermission comptimeFileRequest() const noexcept;
            void clearSessionBindings() noexcept;

            // Session-independent manifest/link/startup queries.
            std::expected<bool, MetaError> hasProgramEntryAdapter() const;
            std::expected<PackageStartupManifest, MetaError> readStartupManifest() const;
            std::expected<std::vector<std::uint8_t>, MetaError> readOdrVerificationSectionBytes() const;
            std::expected<std::vector<DecodedRuntimeSymbol>, MetaError> readAllRuntimeSymbols() const;
            std::expected<std::vector<DecodedOdrDigest>, MetaError> readAllOdrDigests() const;
            std::expected<std::vector<DecodedCompactSymbol>, MetaError> readAllCompactSymbols() const;
            std::expected<std::vector<DecodedGeneratedLinkSymbol>, MetaError> readAllGeneratedLinkSymbols() const;
            std::expected<std::string, MetaError> readUtf8String(LocalRef Ref) const;
            std::expected<std::vector<std::uint8_t>, MetaError> readBlobBytes(LocalRef Ref) const;
            std::expected<LocalRef, MetaError> findLocalDeclByStableKey(std::string_view ModulePath, std::span<const std::uint8_t> StableDeclKey) const;
            std::expected<void, MetaError> verifyAllRecordsStructure() const;

            // Attach all modules of this package into a consumer SemaSession.
            std::expected<std::vector<sema::ModuleId>, MetaError> attachModulesToSession(sema::SemaSession& Session);

            // Session-bound lazy decoding and hydration.
            std::expected<hir::DefId, MetaError> resolveEntityRef(sema::SemaSession& Session, const EntityRef& Ref);
            std::expected<hir::DefId, MetaError> resolveWireEntityRef(sema::SemaSession& Session, const WireEntityRef& Ref);
            std::expected<hir::TypeId, MetaError> decodeOrGetType(sema::SemaSession& Session, LocalRef TypeRecordRef);
            std::expected<const hir::MonomorphKey*, MetaError> decodeOrGetMonomorphKey(sema::SemaSession& Session, LocalRef InstanceRecordRef);
            std::expected<hir::ConstValId, MetaError> decodeOrGetConstVal(sema::SemaSession& Session, LocalRef ValueRecordRef);
            std::expected<const sema::InstantiatedDeclAttrs*, MetaError> decodeOrGetInstantiatedAttrs(sema::SemaSession& Session, hir::DefId Def, const hir::MonomorphKey* Instance);
            std::expected<const sema::SemFunctionDetail*, MetaError> decodeOrGetFunctionDetail(sema::SemaSession& Session, LocalRef FuncDetailRef, hir::DefId FuncDef, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const sema::SemVarDetail*, MetaError> decodeOrGetVarDetail(sema::SemaSession& Session, LocalRef VarDetailRef, hir::DefId VarDef, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const sema::SemTypeAliasDetail*, MetaError> decodeOrGetTypeAliasDetail(sema::SemaSession& Session, LocalRef AliasDetailRef, hir::DefId AliasDef, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const sema::SemEnumVariantDetail*, MetaError> decodeOrGetEnumVariantDetail(sema::SemaSession& Session, LocalRef VariantDetailRef, hir::DefId VariantDef, const hir::MonomorphKey* Instance = nullptr);
            std::expected<const hir::NominalTypeInfo*, MetaError> decodeOrGetNominalTypeInfo(sema::SemaSession& Session, hir::TypeId Type, LocalRef NominalDetailRef);
            std::expected<const hir::TypeLayout*, MetaError> decodeOrGetTypeLayout(sema::SemaSession& Session, hir::TypeId Type, LocalRef LayoutRef);
            std::expected<const hir::TypeLayout*, MetaError> decodeOrGetLayoutForType(sema::SemaSession& Session, hir::TypeId Type);
            std::expected<const hir::VTableLayout*, MetaError> decodeOrGetClassVTable(sema::SemaSession& Session, hir::TypeId ClassType, LocalRef VTableRef);
            std::expected<const hir::VTableLayout*, MetaError> decodeOrGetClassVTableForType(sema::SemaSession& Session, hir::TypeId ClassType);
            std::expected<const hir::InterfaceTableLayout*, MetaError> decodeOrGetInterfaceTable(sema::SemaSession& Session, hir::TypeId ImplType, hir::TypeId InterfaceType, LocalRef ITableRef);
            std::expected<const hir::InterfaceTableLayout*, MetaError> decodeOrGetInterfaceTableForType(sema::SemaSession& Session, hir::TypeId ImplType, hir::TypeId InterfaceType);
            std::expected<const sema::ValidatedExtend*, MetaError> decodeOrGetExtendDetail(sema::SemaSession& Session, LocalRef ExtendDetailRef, hir::DefId ExtendDef);
            std::expected<const sema::ExpandedContainer*, MetaError> decodeOrGetDeclShape(sema::SemaSession& Session, hir::DefId TargetDef, const hir::MonomorphKey* Instance);
            std::expected<const sema::TemplateSkeleton*, MetaError> decodeOrGetTemplateSkeleton(sema::SemaSession& Session, LocalRef TemplateRecordRef, hir::DefId TemplateDef);
            std::expected<const frontend::ast::Expr*, MetaError> decodeOrGetStandaloneExpr(sema::SemaSession& Session, LocalRef ExprRecordRef);
            sema::ScopeId getOrCreateModuleRootScope(sema::SemaSession& Session, sema::ModuleId ModId);
            std::expected<const hir::HirFuncBody*, MetaError> decodeOrGetHirEvalBody(sema::SemaSession& Session, LocalRef BodyRecordRef, const sema::BodyLookupKey& Key);
            std::expected<std::uint32_t, MetaError> decodeOrGetQuoteTemplateId(sema::SemaSession& Session, LocalRef QuoteTemplateRef);
            std::expected<sema::CodeFragmentId, MetaError> decodeOrGetCodeFragmentId(sema::SemaSession& Session, LocalRef FragmentRef);
            std::expected<frontend::ast::QuoteSubstitution, MetaError> decodeOrGetFragmentSubstitution(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef SubRef, bool ExpectedIsDynamicIdent);
            std::expected<sema::StageViewId, MetaError> decodeOrGetStageViewId(sema::SemaSession& Session, LocalRef StageViewRef);
            std::expected<std::uint32_t, MetaError> decodeOrGetComptimeReadonlySlotId(sema::SemaSession& Session, LocalRef SlotRef);
            std::expected<std::uint32_t, MetaError> decodeOrGetAttrRecordSlotId(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef OriginSlotRef);
            std::expected<const sema::AttributeDef*, MetaError> decodeOrGetAttributeDef(sema::SemaSession& Session, LocalRef AttrDefRef);
            std::expected<const sema::DecoratorDef*, MetaError> decodeOrGetDecoratorDef(sema::SemaSession& Session, LocalRef DecoDefRef);
            std::expected<bool, MetaError> hydrateWellKnownItems(sema::SemaSession& Session, sema::WellKnownItems& OutItems);
            std::expected<core::SourceId, MetaError> decodeOrGetSourceFile(sema::SemaSession& Session, LocalRef SourceLineTableRef);
            std::expected<sema::HygieneId, MetaError> decodeOrGetHygieneContext(sema::SemaSession& Session, LocalRef HygieneRef);
            std::expected<const sema::SemDeclHeader*, MetaError> decodeOrGetDeclHeader(sema::SemaSession& Session, LocalRef DeclHeaderRef, hir::DefId Def);
            std::expected<const frontend::ast::AttrItem*, MetaError> decodeOrGetStandaloneAttrItem(sema::SemaSession& Session, LocalRef AttrItemRecordRef);
            std::expected<const frontend::ast::TypeNode*, MetaError> decodeOrGetStandaloneTypeNode(sema::SemaSession& Session, LocalRef TypeRecordRef);

            std::size_t decodedHirBodyCount() const noexcept
            {
                return DecodedHirBodies.size();
            }

            std::size_t decodedTemplateCount() const noexcept
            {
                return DecodedTemplates.size();
            }

            PackageMetadataStore* findInDependencyClosureByBuildUuid(std::span<const std::uint8_t, 16> BuildUuid) const noexcept;
            std::expected<std::optional<std::uint64_t>, MetaError> findDeclContentVersion(LocalRef DeclHeaderRef) const;
            std::expected<std::unordered_map<std::uint32_t, std::uint64_t>, MetaError> readAllItemContentVersions() const;

            std::optional<LocalRef> findLocalDeclRef(hir::DefId Def) const noexcept;
            std::optional<std::span<const std::uint8_t>> findStableDeclKey(hir::DefId Def) const noexcept;
            std::optional<LocalRef> findLocalTypeRef(hir::TypeId Type) const noexcept;
            std::optional<LocalRef> findLocalInstanceRef(const hir::MonomorphKey* Instance) const noexcept;
            std::optional<LocalRef> findDeclDetailRef(LocalRef DeclHeaderRef) const noexcept;
            std::optional<LocalRef> findDeclTemplateRef(LocalRef DeclHeaderRef) const noexcept;

            PackageStoreRegistry& registry() noexcept
            {
                return Registry;
            }

            const PackageStoreRegistry& registry() const noexcept
            {
                return Registry;
            }

            std::span<PackageMetadataStore* const> resolvedDependencies() const noexcept
            {
                return ResolvedDependencies;
            }

        private:
            friend class PackageStoreRegistry;
            friend class InkMetaModuleProvider;

            PackageMetadataStore(PackageStoreRegistry& Owner, std::string Path, std::unique_ptr<GenerationLease> Lease, std::shared_ptr<InkMetaContainerReader> Container);
            PackageMetadataStore(PackageStoreRegistry& Owner, const PackageMetadataStore& Fixed);
            struct DecodedTokenOrigin
            {
                    std::uint16_t OriginPackageOrdinal = 0U;
                    LocalRef ModStrRef;
                    LocalRef KwModStrRef;
                    LocalRef SrcFileRef;
                    core::SourceRange Span;
                    std::uint32_t PrePruneOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
                    std::optional<std::string> ExpansionPointKind;
                    std::uint32_t OutputOrdinal = 0U;
                    LocalRef HygieneRef;
                    LocalRef ParentExpansionOriginRef;
            };
            struct CachedInstanceRefs
            {
                    std::optional<std::vector<WireEntityRef>> OutputDecls;
                    LocalRef NominalDetailRef = LocalRef::null();
                    LocalRef LayoutRef = LocalRef::null();
                    LocalRef VTableRef = LocalRef::null();
                    std::vector<LocalRef> InterfaceTableRefs;
                    LocalRef InterfaceIndexRef = LocalRef::null();
                    std::vector<LocalRef> MemberSymbolRefs;
                    std::vector<std::tuple<WireEntityRef, LocalRef, std::uint32_t, hir::SynthLifecycleTag, LocalRef>> EvalBodyRefs;
                    std::vector<std::pair<WireEntityRef, LocalRef>> StaticMaterializedRefs;
                    std::vector<std::pair<WireEntityRef, LocalRef>> StaticComptimeConstRefs;
                    std::vector<std::pair<WireEntityRef, LocalRef>> InstantiatedDetailRefs;
                    std::vector<std::pair<WireEntityRef, std::vector<LocalRef>>> InstantiatedAttrRefs;
                    LocalRef QueryDepRef = LocalRef::null();
            };
            std::expected<void, MetaError> decodeSignatureDetail(sema::SemaSession& Session, LocalRef SigRef, hir::DefId OwnerDef, sema::SemSignatureDetail& OutSig);
            std::expected<DecodedTokenOrigin, MetaError> readTokenOriginRecord(LocalRef OriginRef, std::string_view ContextLabel) const;
            std::expected<void, MetaError> validateTokenOriginChain(LocalRef OriginRef, std::string_view ContextLabel) const;
            std::expected<std::vector<sema::AppliedAttribute>, MetaError> decodeAppliedAttrList(sema::SemaSession& Session, hir::DefId TargetDef, const hir::MonomorphKey* Instance, std::span<const LocalRef> AttrRefs, core::SourceId FallbackSource, core::SourceRange FallbackSpan);
            std::expected<void, MetaError> buildNominalTypeRefIndex() const;
            std::expected<void, MetaError> initFromManifestLite(const struct PackageManifestLite& Lite);
            std::expected<void, MetaError> loadManifestSummary(std::optional<std::string_view> ExpectedPackageName);
            std::expected<void, MetaError> buildDeclKeyIndex() const;
            std::expected<void, MetaError> drainDeferredHydrations(sema::SemaSession& Session);
            void bindResolvedDependencies(std::vector<PackageMetadataStore*> Dependencies) noexcept;

            PackageStoreRegistry& Registry;
            std::shared_ptr<GenerationLease> ReadLease;
            std::shared_ptr<InkMetaContainerReader> Reader;
            std::string ArtifactPath;
            PackageManifestSummary Manifest;
            std::vector<DependentPackageSummary> DependentPackages;
            std::vector<CompanionArtifactDesc> Artifacts;
            std::unordered_map<std::string, bool> EffectiveFeatures;
            std::vector<PackageMetadataStore*> ResolvedDependencies;
            mutable bool DeclKeyIndexBuilt = false;
            mutable std::unordered_map<std::string, std::unordered_map<std::string, LocalRef>> DeclKeyIndex;
            mutable std::unordered_map<std::uint32_t, std::vector<LocalRef>> DeclChildrenByOwner;
            mutable std::unordered_map<std::uint32_t, LocalRef> DeclDetailRefs;
            mutable std::unordered_map<std::uint32_t, LocalRef> DeclTemplateRefs;
            mutable bool NominalTypeRefIndexBuilt = false;
            mutable std::unordered_map<std::uint32_t, std::vector<LocalRef>> NominalDeclIndexToTypeRefs;
            std::unordered_map<std::uint32_t, sema::ModuleId> LocalModuleToSessionModule;
            std::unordered_map<std::uint32_t, sema::ScopeId> ModuleRootScopes;
            std::unordered_map<std::uint32_t, hir::DefId> LocalDeclToSessionDef;
            std::unordered_map<std::uint32_t, hir::TypeId> LocalTypeToSessionType;
            std::unordered_map<std::uint32_t, const hir::MonomorphKey*> LocalInstanceToSessionKey;
            std::unordered_map<std::uint64_t, LocalRef> SessionDefToLocalDecl;
            std::unordered_map<std::uint64_t, std::vector<std::uint8_t>> SessionDefToStableDeclKey;
            std::unordered_map<std::uint32_t, LocalRef> SessionTypeToLocalType;
            std::unordered_map<const hir::MonomorphKey*, LocalRef> SessionKeyToLocalInstance;
            std::unordered_map<std::uint32_t, hir::ConstValId> LocalValToSessionVal;
            std::unordered_map<std::uint32_t, std::uint32_t> DecodedQuoteTemplateIds;
            std::unordered_map<std::uint32_t, sema::CodeFragmentId> DecodedCodeFragmentIds;
            std::unordered_map<std::uint32_t, std::uint32_t> DecodedReadonlySlotIds;
            std::unordered_map<std::uint32_t, const sema::TemplateSkeleton*> DecodedTemplates;
            std::unordered_map<std::uint32_t, const frontend::ast::Expr*> DecodedStandaloneExprs;
            std::unordered_map<std::uint32_t, const frontend::ast::AttrItem*> DecodedStandaloneAttrItems;
            std::unordered_map<std::uint32_t, const frontend::ast::TypeNode*> DecodedStandaloneTypeNodes;
            std::unordered_map<std::uint32_t, CachedInstanceRefs> DecodedInstanceCaches;
            std::unordered_map<std::uint32_t, LocalRef> NominalVTableRefs;
            std::unordered_map<std::uint64_t, LocalRef> NominalITableRefs;
            std::unordered_map<std::uint32_t, const hir::HirFuncBody*> DecodedHirBodies;
            std::unordered_map<std::uint32_t, const sema::AttributeDef*> DecodedAttrDefs;
            std::unordered_map<std::uint32_t, const sema::DecoratorDef*> DecodedDecoratorDefs;
            std::unordered_map<std::uint32_t, core::SourceId> DecodedSourceFiles;
            std::unordered_map<std::string, std::tuple<std::uint64_t, core::Sha256Digest, std::vector<std::size_t>>> VerifiedSourceSignatures;
            std::unordered_map<std::uint32_t, sema::HygieneId> DecodedHygieneContexts;
            std::unordered_map<std::uint32_t, sema::StageViewId> DecodedStageViews;
            std::unordered_map<std::uint32_t, std::vector<LocalRef>> FragmentSubstitutionRefs;
            std::unordered_set<std::uint32_t> ActiveTypeDecoding;
            std::unordered_set<std::uint32_t> ActiveConstDecoding;
            std::unordered_set<std::uint32_t> ActiveDeclResolving;
            std::unordered_set<std::uint32_t> ActiveNominalDecoding;
            std::unordered_set<std::uint32_t> ActiveInstanceDecoding;
            std::unordered_set<std::uint32_t> ActiveDetailHydration;
            std::unordered_set<std::uint32_t> ActiveShapeHydration;
            std::unordered_set<std::uint32_t> HydratedDeclDetails;
            std::vector<std::pair<LocalRef, hir::DefId>> DeferredDeclHydrations;
            std::vector<std::pair<hir::TypeId, LocalRef>> DeferredLayoutHydrations;
            bool DrainingDeferredHydrations = false;
    };

    class PackageStoreRegistry final
    {
        public:
            explicit PackageStoreRegistry(const PackageResourceRootMap& ResourceRoots = {});
            PackageStoreRegistry(const PackageStoreRegistry&) = delete;
            PackageStoreRegistry& operator=(const PackageStoreRegistry&) = delete;

            std::expected<PackageMetadataStore*, MetaError> loadAndRegisterPackage(std::string_view ExpectedPackageName, std::string_view FilePath, bool IsDirect = false);
            std::expected<void, MetaError> inheritPinnedPackages(const PackageStoreRegistry& Loaded);
            std::expected<PackageMetadataStore*, MetaError> loadInspectionRoot(std::string_view FilePath);
            bool isDirectDependency(std::string_view PackageName) const noexcept;
            std::expected<void, MetaError> wireAndVerifyAllDependencies();
            PackageMetadataStore* findPackage(std::string_view PackageName) const noexcept;
            PackageMetadataStore* findPackageByBuildUuid(std::span<const std::uint8_t, 16> BuildUuid) const noexcept;
            std::span<const std::unique_ptr<PackageMetadataStore>> stores() const noexcept;
            const PackageResourceRootMap& resourceRoots() const noexcept
            {
                return ResourceRoots;
            }

            void bindSessionHygieneMark(std::span<const std::uint8_t, 16> OriginBuildUuid, bool IsExpansionMark, std::uint32_t OriginMarkValue, std::uint32_t SessionMarkValue);
            std::expected<std::uint32_t, MetaError> mapOrAllocateSessionHygieneMark(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, bool IsExpansionMark, std::uint32_t OriginMarkValue);
            std::expected<std::uint32_t, MetaError> resolveOrDecodeAttrRecordSlot(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef OriginSlotRef, const PackageMetadataStore* ScopeStore = nullptr);
            std::optional<AttrRecordSlotOrigin> findAttrRecordSlotOrigin(std::uint32_t ReadonlyRecordSlotId) const noexcept;
            void visitSessionOrigins(const std::function<void(std::span<const std::uint8_t, 16>, MetaRecordKind, LocalRef, std::uint32_t)>& VisitRecord, const std::function<void(std::span<const std::uint8_t, 16>, bool, std::uint32_t, std::uint32_t)>& VisitMark) const;
            void clearAllSessionBindings() noexcept;

        private:
            friend class PackagePublication;
            std::expected<PackageMetadataStore*, MetaError> stagePublishedPackage(std::string_view PackageName, std::string_view FinalPath, std::unique_ptr<GenerationLease> Lease, std::shared_ptr<InkMetaContainerReader> Reader);
            void cancelStagedPackage(PackageMetadataStore& Store) noexcept;

            struct OriginHygieneMarkKey
            {
                    std::array<std::uint8_t, 16> OriginBuildUuid{};
                    bool IsExpansionMark = false;
                    std::uint32_t OriginMarkValue = 0U;

                    bool operator==(const OriginHygieneMarkKey& Other) const noexcept = default;
            };

            struct OriginKeyHash
            {
                    std::size_t operator()(const OriginHygieneMarkKey& Key) const noexcept;
                    std::size_t operator()(const AttrRecordSlotOrigin& Key) const noexcept;
            };

            PackageResourceRootMap ResourceRoots;
            std::vector<std::unique_ptr<PackageMetadataStore>> OwnedStores;
            std::unordered_map<std::string, PackageMetadataStore*> StoresByPackageName;
            std::unordered_map<std::string, PackageMetadataStore*> StagedPriorStores;
            std::unordered_set<std::string> DirectDependencyNames;
            std::unordered_map<OriginHygieneMarkKey, std::uint32_t, OriginKeyHash> SessionHygieneMarkMap;
            std::unordered_map<std::uint32_t, OriginHygieneMarkKey> SessionScopeMarkOrigins;
            std::unordered_map<std::uint32_t, OriginHygieneMarkKey> SessionExpansionMarkOrigins;
            std::unordered_map<AttrRecordSlotOrigin, std::uint32_t, OriginKeyHash> SessionAttrRecordSlotMap;
            std::unordered_map<std::uint32_t, AttrRecordSlotOrigin> AttrRecordSlotOrigins;
    };

    // Helper for loading a full PackageManifestSummary from a standalone reader without a registry (for `ink-meta info`).
    std::expected<PackageManifestSummary, MetaError> inspectPackageManifestOnly(const InkMetaContainerReader& Reader, std::vector<DependentPackageSummary>* OutDeps = nullptr, std::vector<CompanionArtifactDesc>* OutArtifacts = nullptr);

    // Reconstruct a TargetContext directly from a decoded package manifest summary.
    target::TargetContext targetFromManifest(const PackageManifestSummary& Manifest);

    // Convert a Sema ModuleLoadError into its canonical user-facing Diagnostic.
    core::Diagnostic moduleLoadErrorToDiagnostic(const sema::ModuleLoadError& Failure);

    // RAII guard clearing all session bindings on a PackageStoreRegistry when leaving scope.
    class ScopedMetadataSession final
    {
        public:
            explicit ScopedMetadataSession(PackageStoreRegistry& Registry) noexcept
                : Registry(Registry)
            {
            }

            ~ScopedMetadataSession() noexcept
            {
                Registry.clearAllSessionBindings();
            }

            ScopedMetadataSession(const ScopedMetadataSession&) = delete;
            ScopedMetadataSession& operator=(const ScopedMetadataSession&) = delete;

        private:
            PackageStoreRegistry& Registry;
    };

    // Isolated temporary SemaSession hydrated from a PackageStoreRegistry or standalone PackageMetadataStore with RAII cleanup of store session bindings.
    class MetadataInspectionSession final
    {
        public:
            ~MetadataInspectionSession();
            MetadataInspectionSession(const MetadataInspectionSession&) = delete;
            MetadataInspectionSession& operator=(const MetadataInspectionSession&) = delete;
            MetadataInspectionSession(MetadataInspectionSession&&) noexcept;
            MetadataInspectionSession& operator=(MetadataInspectionSession&&) noexcept;

            static std::expected<MetadataInspectionSession, MetaError> open(PackageStoreRegistry& Registry, PackageMetadataStore& TargetStore, const target::TargetContext& Target);
            static std::expected<MetadataInspectionSession, MetaError> open(PackageStoreRegistry& Registry, PackageMetadataStore& TargetStore);
            static std::expected<MetadataInspectionSession, MetaError> openForStore(PackageMetadataStore& Store, std::vector<sema::ModuleId>* OutAttachedModules = nullptr);

            sema::SemaSession& session() noexcept;
            const sema::SemaSession& session() const noexcept;
            const target::TargetContext& target() const noexcept;

        private:
            struct Impl;
            std::unique_ptr<Impl> State;
            explicit MetadataInspectionSession(std::unique_ptr<Impl> State) noexcept;
    };
} // namespace ink::inkmeta

#endif
