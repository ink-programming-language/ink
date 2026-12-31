#ifndef INK_TOOLCHAIN_DRIVER_ARGUMENTS_H
#define INK_TOOLCHAIN_DRIVER_ARGUMENTS_H

#include "ink/codegen/codegen_options.h"
#include "ink/core/name/module_names.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/lint_overrides.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/support/cancellation.h"
#include "ink/target/native_provider.h"
#include "ink/toolchain/driver/driver_options.h"

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ink::sema
{
    class LintRegistry;
} // namespace ink::sema

namespace ink::toolchain::driver
{
    inline constexpr char CompilerName[] = "inkc";

    struct DriverExternDep
    {
            std::string PackageName;
            std::filesystem::path InkMetaPath;
            bool IsDirect = true;
    };

    struct DriverSearchPath
    {
            std::string Kind = "all"; // "all", "meta", "native"
            std::filesystem::path Directory;
    };

    struct DriverNativeLib
    {
            std::string Kind; // "", "static", "dylib", "framework"
            std::string Name;
    };

    struct DriverConfigEntry
    {
            std::string Key;
            std::variant<bool, std::int64_t, std::string> Value;
    };

    struct DriverCompileRequest
    {
            std::vector<std::filesystem::path> InputFiles;
            std::optional<std::filesystem::path> OutputFile;
            std::optional<std::filesystem::path> OutDir;
            std::optional<std::filesystem::path> OutputInkMetaFile;
            std::optional<std::string> PackageName;
            std::string PackageSemVer = std::string(core::DefaultPackageSemVer);
            std::optional<std::filesystem::path> PackageRoot;
            DriverBootstrapMode BootstrapMode = DriverBootstrapMode::Normal;
            std::optional<std::string> StdPackageName;
            CrateType OutputCrateType = CrateType::Lib;
            bool HasExplicitCrateType = false;
            std::vector<EmitKind> EmitKinds;
            std::vector<std::pair<std::string, bool>> Features;
            std::vector<DriverConfigEntry> ConfigEntries;
            DriverBuildMode BuildMode = DriverBuildMode::Debug;
            std::optional<std::string> ExplicitInkVersion;
            std::vector<DriverExternDep> ExternDeps;
            std::vector<std::pair<std::string, std::filesystem::path>> ResourceRoots;
            std::vector<DriverSearchPath> SearchDirs;
            std::vector<DriverNativeLib> NativeLibs;
            std::vector<target::NativeProviderSpec> NativeProviders;
            bool EnableIncremental = true;
            bool AllowComptimeAbsIo = false;
            bool AllowComptimeOutsideIo = false;
            bool TimePasses = false;
            bool Verbose = false;
            std::optional<std::filesystem::path> LogFile;
            bool VerifyDiagnostics = false;
            bool ShowHelp = false;
            bool ShowVersion = false;
            TargetSpecInput TargetInput;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::O0;
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::None;
            codegen::RelocModelKind RelocModel = codegen::RelocModelKind::Default;
            codegen::CodeModelKind CodeModel = codegen::CodeModelKind::Default;
            std::optional<std::filesystem::path> ExplicitSysroot;
            std::optional<std::string> EnvInkSysroot;
            std::optional<std::filesystem::path> NativeToolchainPath;
            std::string LinkerChoice = "lld";
            std::vector<std::string> LinkerArgs;
            ConfigLimitOverrides LimitOverrides;
            core::ConfigEnvironmentSnapshot Environment;
            core::CancellationToken Cancel;
            bool CaptureLlvmIr = false;
            bool SingleTextEmitToStdout = false;
            std::vector<std::pair<std::string, std::array<std::uint8_t, 16>>> ExpectedDependencyBuilds;
            std::shared_ptr<const sema::LintRegistry> Lints;
            std::vector<core::LintOverrideEntry> LintOverrides;
            core::DiagnosticOutputStyle DiagStyle = core::DiagnosticOutputStyle::Human;
            core::ColorPolicy Color = core::ColorPolicy::Auto;
            std::optional<std::filesystem::path> ExecutablePath;
    };

    std::expected<DriverCompileRequest, core::Diagnostic> parseDriverArguments(std::span<const std::string_view> RawArgs, std::optional<std::filesystem::path> ExecutablePath = std::nullopt, core::DiagnosticOutputStyle* ParsedStyle = nullptr, core::ColorPolicy* ParsedColor = nullptr);
    std::string buildHelpText();
} // namespace ink::toolchain::driver

#endif
