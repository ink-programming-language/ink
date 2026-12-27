#ifndef INK_TOOLCHAIN_DRIVER_ARGUMENTS_H
#define INK_TOOLCHAIN_DRIVER_ARGUMENTS_H

#include "ink/codegen/codegen_options.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/lint_overrides.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/support/cancellation.h"
#include "ink/toolchain/driver/driver_options.h"

#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::toolchain::driver
{
    inline constexpr char CompilerName[] = "inkc";

    struct DriverCompileRequest
    {
            std::vector<std::filesystem::path> InputFiles;
            std::optional<std::filesystem::path> OutputFile;
            std::optional<std::filesystem::path> OutDir;
            std::optional<std::string> PackageName;
            std::optional<std::filesystem::path> PackageRoot;
            DriverBootstrapMode BootstrapMode = DriverBootstrapMode::Normal;
            std::optional<std::string> StdPackageName;
            CrateType OutputCrateType = CrateType::Obj;
            std::vector<EmitKind> EmitKinds;
            std::vector<std::pair<std::string, bool>> Features;
            bool VerifyDiagnostics = false;
            bool ShowHelp = false;
            bool ShowVersion = false;
            TargetSpecInput TargetInput;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::O0;
            std::optional<std::filesystem::path> ExplicitSysroot;
            std::optional<std::string> EnvInkSysroot;
            ConfigLimitOverrides LimitOverrides;
            core::ConfigEnvironmentSnapshot Environment;
            core::CancellationToken Cancel;
            bool CaptureLlvmIr = false;
            std::vector<core::LintOverrideEntry> LintOverrides;
            core::DiagnosticOutputStyle DiagStyle = core::DiagnosticOutputStyle::Human;
            core::ColorPolicy Color = core::ColorPolicy::Auto;
            std::optional<std::filesystem::path> ExecutablePath;
    };

    std::expected<DriverCompileRequest, core::Diagnostic> parseDriverArguments(std::span<const std::string_view> RawArgs, std::optional<std::filesystem::path> ExecutablePath = std::nullopt, core::DiagnosticOutputStyle* ParsedStyle = nullptr, core::ColorPolicy* ParsedColor = nullptr);
    std::string buildHelpText();
} // namespace ink::toolchain::driver

#endif
