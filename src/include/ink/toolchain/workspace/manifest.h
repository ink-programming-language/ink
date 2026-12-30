#ifndef INK_TOOLCHAIN_WORKSPACE_MANIFEST_H
#define INK_TOOLCHAIN_WORKSPACE_MANIFEST_H

#include "ink/codegen/codegen_options.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/version.h"
#include "ink/target/native_provider.h"
#include "ink/toolchain/driver/driver_options.h"

#include <compare>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace ink::toolchain::workspace
{
    struct PackageFileGrant
    {
            bool AllowComptimeAbsIo = false;
            bool AllowComptimeOutsideIo = false;

            bool operator==(const PackageFileGrant&) const noexcept = default;
    };

    enum class PackageOriginKind : std::uint8_t
    {
        LocalPath,
        GitRepository,
        RegistryPackage,
        PrebuiltMetadata,
        PrebuiltIndex,
        Sysroot,
    };

    std::string_view packageOriginKindName(PackageOriginKind Kind) noexcept;
    std::optional<PackageOriginKind> parsePackageOriginKind(std::string_view Name) noexcept;

    using ConfigValue = std::variant<bool, std::int64_t, std::string>;

    struct DependencyDecl
    {
            std::string Name;
            std::string VersionReq;
            std::string DeclaringManifest;
            std::optional<std::string> InheritedFromManifest;
            PackageOriginKind Origin = PackageOriginKind::RegistryPackage;
            std::optional<std::string> LocalPath;
            std::optional<std::string> GitUrl;
            std::optional<std::string> GitRev;
            std::optional<std::string> PrebuiltInkMetaPath;
            std::optional<std::string> PrebuiltIndexLocation;
            std::optional<std::string> ExplicitResourceRoot;
            std::optional<std::string> RegistryName;
            std::vector<std::string> Features;
            std::optional<bool> DefaultFeatures;
            bool WorkspaceInherited = false;
    };

    struct ProfileOverrides
    {
            std::optional<driver::DriverBuildMode> BuildModeValue;
            std::optional<codegen::CodeGenOptLevel> OptLevel;
            std::optional<codegen::DebugInfoLevel> DebugInfo;
            std::optional<codegen::RelocModelKind> RelocModel;
            std::optional<codegen::CodeModelKind> CodeModel;
            std::optional<bool> StripSymbols;
    };

    struct ProfileSpec
    {
            std::string Name;
            driver::DriverBuildMode BuildModeValue = driver::DriverBuildMode::Debug;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::O0;
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::Full;
            codegen::RelocModelKind RelocModel = codegen::RelocModelKind::Default;
            codegen::CodeModelKind CodeModel = codegen::CodeModelKind::Small;
            bool StripSymbols = false;

            bool operator==(const ProfileSpec&) const noexcept = default;
    };

    struct DisabledTestRoot
    {
            bool operator==(const DisabledTestRoot&) const noexcept = default;
    };

    struct TestCasePolicy
    {
            bool Ignored = false;
            bool ExpectTrap = false;

            bool operator==(const TestCasePolicy&) const noexcept = default;
    };

    struct PackageManifestSpec
    {
            std::string Name;
            core::Version Version = core::Version(0, 1, 0);
            std::optional<core::Version> RequiredInkVersion;
            driver::CrateType Kind = driver::CrateType::Lib;
            std::string ManifestPath;
            std::string RootDir;
            std::string SourceRootRelPath = "src";
            std::optional<std::string> UnitTests;
            std::variant<std::monostate, std::string, DisabledTestRoot> IntegrationTests;
            std::variant<std::monostate, std::string, DisabledTestRoot> UiTests;
            bool NoCore = false;
            PackageFileGrant ComptimeFileRequest;
            driver::ConfigLimitOverrides LimitOverrides;
            std::unordered_map<std::string, TestCasePolicy> TestCasePolicies;
            std::unordered_map<std::string, std::vector<std::string>> Features;
            std::unordered_map<std::string, ConfigValue> ConfigDefaults;
            std::vector<DependencyDecl> Dependencies;
            std::vector<DependencyDecl> DevDependencies;
            std::vector<std::string> NativeSearchDirs;
            std::vector<std::string> NativeLibraries;
            std::vector<std::string> NativeLinkArgs;
            std::vector<target::NativeProviderSpec> NativeProviders;
            std::vector<std::string> DeclaredInputFiles;
    };

    struct WorkspaceManifestSpec
    {
            std::string WorkspaceRootDir;
            std::string ManifestPath;
            std::optional<PackageManifestSpec> RootPackage;
            std::vector<std::string> MemberRelativeDirs;
            std::vector<std::string> DefaultMemberRelativeDirs;
            std::vector<std::string> ExcludedRelativeDirs;
            std::unordered_map<std::string, DependencyDecl> SharedDependencies;
            std::unordered_map<std::string, ProfileSpec> Profiles;
            std::unordered_map<std::string, std::string> Registries;
            std::optional<std::string> DefaultRegistry;
    };

    enum class TestGraphKind : std::uint8_t
    {
        Unit = 0,
        Integration = 1,
        DocTest = 2,
        CompileFailUi = 3,
    };

    std::string_view testGraphKindName(TestGraphKind Kind) noexcept;
    std::optional<TestGraphKind> parseTestGraphKind(std::string_view Name) noexcept;

    struct TestScope
    {
            std::string OwnerPackageName;
            TestGraphKind Kind = TestGraphKind::Unit;

            auto operator<=>(const TestScope&) const noexcept = default;
    };

    enum class VersionReqOp : std::uint8_t
    {
        Exact,
        Tilde,
        Caret,
    };

    struct VersionRequirement
    {
            VersionReqOp Op = VersionReqOp::Exact;
            core::Version Base = core::Version(0, 0, 0);
            std::string RawText;

            static std::expected<VersionRequirement, std::string> parse(std::string_view Text);
            bool matches(const core::Version& Candidate) const noexcept;
    };

    ProfileSpec defaultDebugProfile();
    ProfileSpec defaultReleaseProfile();
    ProfileSpec applyProfileOverrides(const ProfileSpec& Base, const ProfileOverrides& Overrides);

    // Validates and normalizes an external key (package name, feature name, or dotted config key) using Unicode 15.1 NFC.
    std::expected<std::string, std::string> normalizeWorkspaceKey(std::string_view Raw, bool AllowDots);
    bool isReservedStdPackageName(std::string_view Name) noexcept;
    bool isValidStdPackageName(std::string_view Name);
    bool isValidCanonicalTestName(std::string_view Name, std::optional<TestGraphKind>* OutKind = nullptr);

    class ManifestLoader final
    {
        public:
            static std::expected<std::string, core::Diagnostic> discoverWorkspaceRoot(std::string_view StartDir);
            static std::expected<WorkspaceManifestSpec, core::Diagnostic> loadWorkspaceManifest(std::string_view ManifestPath);
            static std::expected<WorkspaceManifestSpec, core::Diagnostic> parseWorkspaceManifestText(std::string_view Text, std::string_view ManifestPath);
            static std::expected<PackageManifestSpec, core::Diagnostic> loadPackageManifest(std::string_view ManifestPath, const WorkspaceManifestSpec* Workspace = nullptr);
            static std::expected<PackageManifestSpec, core::Diagnostic> parsePackageManifestText(std::string_view Text, std::string_view ManifestPath, const WorkspaceManifestSpec* Workspace = nullptr);
            static std::expected<std::vector<std::string>, core::Diagnostic> discoverPackageSources(const PackageManifestSpec& Package, bool IsUnitTestBuild);
            static std::expected<std::vector<std::string>, core::Diagnostic> discoverIntegrationSources(const PackageManifestSpec& Package);
            static std::expected<std::vector<std::string>, core::Diagnostic> discoverUiSources(const PackageManifestSpec& Package);
    };
} // namespace ink::toolchain::workspace

#endif
