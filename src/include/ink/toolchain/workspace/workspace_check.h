#ifndef INK_TOOLCHAIN_WORKSPACE_WORKSPACE_CHECK_H
#define INK_TOOLCHAIN_WORKSPACE_WORKSPACE_CHECK_H

#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/lint_overrides.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/cancellation.h"
#include "ink/core/support/hash.h"
#include "ink/frontend/context.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_session.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::inkmeta
{
    class PackageStoreRegistry;
} // namespace ink::inkmeta

namespace ink::sema
{
    class MemberBindingObserver;
} // namespace ink::sema

namespace ink::toolchain::workspace
{
    struct SnapshotIdentity
    {
            std::uint64_t SnapshotId = 0;
            std::string PackageName;

            bool valid() const noexcept
            {
                return SnapshotId != 0U;
            }

            bool operator==(const SnapshotIdentity&) const noexcept = default;
    };

    enum class SnapshotOriginKind : std::uint8_t
    {
        Decl = 0,
        Type,
        MonomorphKey,
        SyntaxRoot,
        QuoteTemplate,
        CodeFragment,
        HygieneEntry,
        ReadonlySlot,
        ReadonlyBytes,
        AttrRecordSlot,
        StageView,
    };

    struct SnapshotOriginRef
    {
            std::uint64_t OriginSnapshotId = 0;
            SnapshotOriginKind Kind = SnapshotOriginKind::Decl;
            std::uint32_t PrimaryIndex = 0;
            std::uint32_t SecondaryIndex = 0;

            bool operator==(const SnapshotOriginRef&) const noexcept = default;
    };

    struct SnapshotOriginRefHash
    {
            std::size_t operator()(const SnapshotOriginRef& Ref) const noexcept
            {
                std::size_t Seed = std::hash<std::uint64_t>{}(Ref.OriginSnapshotId);
                Seed = core::hashCombine(Seed, std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(Ref.Kind)));
                Seed = core::hashCombine(Seed, std::hash<std::uint32_t>{}(Ref.PrimaryIndex));
                Seed = core::hashCombine(Seed, std::hash<std::uint32_t>{}(Ref.SecondaryIndex));
                return Seed;
            }
    };

    struct PublishedRecordOrigin
    {
            std::array<std::uint8_t, 16> BuildUuid{};
            std::uint8_t SectionKind = 0U;
            std::uint32_t RecordIndex = 0U;

            bool operator==(const PublishedRecordOrigin&) const noexcept = default;
    };

    struct PublishedDeclOrigin
    {
            std::array<std::uint8_t, 16> BuildUuid{};
            std::string ModulePath;
            std::vector<std::uint8_t> StableDeclKey;

            bool operator==(const PublishedDeclOrigin&) const noexcept = default;
    };

    struct PublishedHygieneMarkOrigin
    {
            std::array<std::uint8_t, 16> BuildUuid{};
            bool IsExpansionMark = false;
            std::uint32_t OriginMarkValue = 0U;

            bool operator==(const PublishedHygieneMarkOrigin&) const noexcept = default;
    };

    // Frozen reverse origin table recorded when sealing a CheckedPackage so forwarded items retain original snapshot identity.
    struct FrozenOriginTable
    {
            std::uint64_t SelfSnapshotId = 0;
            std::unordered_map<hir::DefId, SnapshotOriginRef, hir::DefIdHash> DeclOrigins;
            std::unordered_map<std::uint32_t, SnapshotOriginRef> ReadonlySlotOrigins;
            std::unordered_map<std::uint32_t, SnapshotOriginRef> ReadonlyBytesOrigins;
            std::unordered_map<std::uint32_t, SnapshotOriginRef> AttrRecordSlotOrigins;
            std::unordered_map<sema::CodeFragmentId, SnapshotOriginRef> CodeFragmentOrigins;
            std::unordered_map<sema::StageViewId, SnapshotOriginRef> StageViewOrigins;
            std::unordered_map<sema::HygieneId, SnapshotOriginRef> HygieneOrigins;
            std::unordered_map<hir::DefId, PublishedDeclOrigin, hir::DefIdHash> PublishedDeclOrigins;
            std::unordered_map<std::uint32_t, PublishedRecordOrigin> PublishedReadonlySlotOrigins;
            std::unordered_map<std::uint32_t, PublishedRecordOrigin> PublishedAttrRecordSlotOrigins;
            std::unordered_map<sema::CodeFragmentId, PublishedRecordOrigin> PublishedCodeFragmentOrigins;
            std::unordered_map<std::uint32_t, PublishedHygieneMarkOrigin> PublishedScopeMarkOrigins;
            std::unordered_map<std::uint32_t, PublishedHygieneMarkOrigin> PublishedExpansionMarkOrigins;

            SnapshotOriginRef originOfDecl(hir::DefId Def) const noexcept;
            SnapshotOriginRef originOfReadonlySlot(std::uint32_t SlotId) const noexcept;
            SnapshotOriginRef originOfReadonlyBytes(std::uint32_t BlobId) const noexcept;
            SnapshotOriginRef originOfAttrRecordSlot(std::uint32_t SlotId) const noexcept;
            SnapshotOriginRef originOfCodeFragment(sema::CodeFragmentId Id) const noexcept;
            SnapshotOriginRef originOfStageView(sema::StageViewId Id) const noexcept;
    };

    struct ExternalMetadataDep
    {
            std::string PackageName;
            std::string InkMetaPath;
            bool IsDirect = false;
            std::optional<std::array<std::uint8_t, 16>> ExpectedBuildUuid;
    };

    // Immutable, read-only semantic snapshot produced by a successful CheckOnly seal.
    // Alive until the last downstream consumer releases its shared_ptr.
    class CheckedPackage final
    {
        public:
            ~CheckedPackage();

            CheckedPackage(const CheckedPackage&) = delete;
            CheckedPackage& operator=(const CheckedPackage&) = delete;

            const SnapshotIdentity& identity() const noexcept;
            std::string_view packageName() const noexcept;
            std::string_view packageRootDir() const noexcept;
            sema::BootstrapMode bootstrapMode() const noexcept;
            const target::TargetContext& target() const noexcept;
            const core::SourceManager& sourceManager() const noexcept;
            const sema::SemaSession& session() const noexcept;
            std::span<const std::string> modulePaths() const noexcept;
            std::span<const std::string> intermediateDirectories() const noexcept;
            std::span<const std::shared_ptr<const CheckedPackage>> pinnedDependencies() const noexcept;
            std::span<const ExternalMetadataDep> pinnedMetadataDeps() const noexcept;
            const FrozenOriginTable& frozenOrigins() const noexcept;
            std::shared_ptr<const CheckedPackage> findSnapshotInClosure(std::uint64_t SnapshotId) const noexcept;
            const hir::HirModule* findHirModule(std::string_view CanonicalPath) const noexcept;

        private:
            friend class WorkspaceChecker;
            struct Storage;

            explicit CheckedPackage(std::unique_ptr<Storage> Impl);

            std::unique_ptr<Storage> Impl;
    };

    // Per-consumer bidirectional identity map shared by every memory adapter mounted into the same consumer SemaSession.
    class CrossSessionIdentityMap final
    {
        public:
            explicit CrossSessionIdentityMap(sema::SemaSession& ConsumerSession);
            ~CrossSessionIdentityMap();

            CrossSessionIdentityMap(const CrossSessionIdentityMap&) = delete;
            CrossSessionIdentityMap& operator=(const CrossSessionIdentityMap&) = delete;

            std::shared_ptr<const CheckedPackage> findMountedSnapshot(std::uint64_t SnapshotId) const noexcept;
            std::optional<sema::ModuleId> findConsumerModule(std::uint64_t SnapshotId, sema::ModuleId UpstreamMod) const noexcept;

            std::expected<hir::DefId, sema::ModuleLoadError> importDecl(const CheckedPackage& SourceSnapshot, hir::DefId UpstreamDef);
            std::expected<hir::TypeId, sema::ModuleLoadError> importType(const CheckedPackage& SourceSnapshot, hir::TypeId UpstreamType);
            std::expected<const hir::MonomorphKey*, sema::ModuleLoadError> importMonomorphKey(const CheckedPackage& SourceSnapshot, const hir::MonomorphKey* UpstreamKey);
            std::expected<hir::ConstValId, sema::ModuleLoadError> importConstVal(const CheckedPackage& SourceSnapshot, hir::ConstValId UpstreamConstId);
            std::expected<sema::HygieneId, sema::ModuleLoadError> importHygiene(const CheckedPackage& SourceSnapshot, sema::HygieneId UpstreamHygiene);
            std::expected<std::uint32_t, sema::ModuleLoadError> importAttrRecordSlot(const CheckedPackage& SourceSnapshot, std::uint32_t UpstreamSlotId);
            std::expected<std::uint32_t, sema::ModuleLoadError> importReadonlySlot(const CheckedPackage& SourceSnapshot, std::uint32_t UpstreamSlotId);
            std::expected<std::uint32_t, sema::ModuleLoadError> importReadonlyBytes(const CheckedPackage& SourceSnapshot, std::uint32_t UpstreamBlobId);
            std::expected<sema::CodeFragmentId, sema::ModuleLoadError> importCodeFragment(const CheckedPackage& SourceSnapshot, sema::CodeFragmentId UpstreamFragmentId);
            std::expected<sema::StageViewId, sema::ModuleLoadError> importStageView(const CheckedPackage& SourceSnapshot, sema::StageViewId UpstreamViewId);
            std::expected<const hir::HirFuncBody*, sema::ModuleLoadError> importFuncBody(const CheckedPackage& SourceSnapshot, const hir::HirFuncBody* UpstreamBody);

            void bindPublishedRegistry(inkmeta::PackageStoreRegistry* Registry) noexcept;
            FrozenOriginTable freezeOrigins(std::uint64_t NewSnapshotId) const;

        private:
            friend class CheckedPackageModuleAdapter;
            friend class WorkspaceChecker;
            void syncMountedBindings(const CheckedPackage& Snapshot);
            struct ImplState;

            std::unique_ptr<ImplState> State;
    };

    struct PackageCheckRequest
    {
            PackageSourceNode Node;
            std::vector<std::shared_ptr<const CheckedPackage>> PinnedDependencies;
            std::vector<ExternalMetadataDep> ExternalMetadataDeps;
            std::unordered_map<std::string, std::string> DependencyResourceRoots;
            std::vector<std::string> DirectDependencyNames;
            bool EnforceDirectDependencies = false;
            const target::TargetContext* Target = nullptr;
            std::string NormalizedTriple;
            core::FrontendConfigLimits FrontendLimits;
            core::SemaConfigLimits SemaLimits;
            core::CancellationToken Cancel;
            std::vector<core::LintOverrideEntry> LintOverrides;
            std::shared_ptr<const sema::LintRegistry> ValidatedLints;
            std::unordered_map<std::string, PackageFileGrant> BuildFileAccess;
            std::optional<frontend::preprocessor::PreprocessorStandardOptions> Preprocessor;
            std::string AuthorizedStdPackage;
            sema::MemberBindingObserver* MemberObserver = nullptr;
    };

    using CheckedPackages = std::unordered_map<std::uint32_t, std::shared_ptr<const CheckedPackage>>;

    inline constexpr sema::BootstrapMode toSemaBootstrapMode(driver::DriverBootstrapMode Mode) noexcept
    {
        switch (Mode)
        {
        case driver::DriverBootstrapMode::Normal:
            return sema::BootstrapMode::Normal;
        case driver::DriverBootstrapMode::NoCore:
            return sema::BootstrapMode::NoCore;
        case driver::DriverBootstrapMode::BuildingBuiltin:
            return sema::BootstrapMode::BuildingBuiltin;
        case driver::DriverBootstrapMode::BuildingCore:
            return sema::BootstrapMode::BuildingCore;
        case driver::DriverBootstrapMode::BuildingStdConcurrency:
            return sema::BootstrapMode::BuildingStdConcurrency;
        }
        return sema::BootstrapMode::Normal;
    }

    frontend::preprocessor::PreprocessorStandardOptions buildPreprocOptions(const PackageNode& Node, const ProfileSpec& Profile, const driver::ResolvedTargetSpec& Target, const core::Version& InkVersion);
    std::expected<PackageCheckRequest, core::Diagnostic> makeCheckRequest(const WorkspaceGraph& Graph, const PackageNode& Node, const BuildPlanOptions& Options, const CheckedPackages& CheckedLibByNode, bool IsExecutableRoot, const std::optional<driver::ResolvedSysroot>& ActiveSysroot);

    struct PackageCheckOutcome
    {
            std::uint32_t NodeIndex = 0;
            std::string PackageName;
            bool Succeeded = false;
            bool Cancelled = false;
            std::shared_ptr<const CheckedPackage> Snapshot;
            std::shared_ptr<const core::SourceManager> DiagnosticSources;
            std::vector<core::Diagnostic> Diagnostics;
    };

    struct WorkspaceCheckOptions
    {
            const target::TargetContext* Target = nullptr;
            std::string NormalizedTriple;
            core::FrontendConfigLimits FrontendLimits;
            core::SemaConfigLimits SemaLimits;
            core::CancellationToken Cancel;
            std::vector<core::LintOverrideEntry> LintOverrides;
            std::shared_ptr<const sema::LintRegistry> ValidatedLints;
            std::vector<ExternalMetadataDep> ExternalMetadataDeps;
            std::unordered_map<std::string, frontend::preprocessor::PreprocessorStandardOptions> PackagePreprocessors;
    };

    class WorkspaceChecker final
    {
        public:
            static PackageCheckOutcome checkPackage(const PackageCheckRequest& Request);
            static std::vector<PackageCheckOutcome> checkGraph(const WorkspaceCheckGraph& Graph, const WorkspaceCheckOptions& Options);
            static std::expected<void, core::Diagnostic> mountCheckedPackage(sema::SemaSession& ConsumerSession, const std::shared_ptr<const CheckedPackage>& Snapshot, const std::shared_ptr<CrossSessionIdentityMap>& SharedMap);

        private:
            static std::expected<void, core::Diagnostic> mountDependencies(sema::SemaSession& ConsumerSession, std::span<const std::shared_ptr<const CheckedPackage>> Dependencies, const std::shared_ptr<CrossSessionIdentityMap>& SharedMap);
    };
} // namespace ink::toolchain::workspace

#endif
