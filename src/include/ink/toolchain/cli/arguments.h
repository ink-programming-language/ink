#ifndef INK_TOOLCHAIN_CLI_ARGUMENTS_H
#define INK_TOOLCHAIN_CLI_ARGUMENTS_H

#include "ink/core/diagnostic/structured_diagnostic_formatter.h"

#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::toolchain::cli
{
    std::expected<std::vector<std::string>, std::string> collectUtf8Arguments(int Argc, char** Argv);
    std::expected<std::filesystem::path, core::Diagnostic> parsePath(std::string_view Text, std::string_view Option = "path");
    std::expected<std::string, core::Diagnostic> formatPath(const std::filesystem::path& Path, std::string_view Option = "path");
    std::expected<std::string, core::Diagnostic> currentDirectory();
    std::optional<std::filesystem::path> resolveExecutablePath(std::string_view Argv0);

    template <typename T>
    struct Choice
    {
            std::string_view Name;
            T Value;
    };

    inline constexpr Choice<core::DiagnosticOutputStyle> ErrorFormats[] = {
        {"human", core::DiagnosticOutputStyle::Human},
        {"short", core::DiagnosticOutputStyle::Short},
        {"json", core::DiagnosticOutputStyle::JsonLines},
        {"sarif", core::DiagnosticOutputStyle::Sarif210},
    };

    inline constexpr Choice<core::ColorPolicy> ColorPolicies[] = {
        {"auto", core::ColorPolicy::Auto},
        {"always", core::ColorPolicy::Always},
        {"never", core::ColorPolicy::Never},
    };

    core::Diagnostic invalidOption(std::string_view Flag, std::string Reason);
    bool useColor(core::DiagnosticOutputStyle Style, core::ColorPolicy Policy) noexcept;
    std::expected<void, core::Diagnostic> validateLogDestination(core::DiagnosticOutputStyle Style, bool LogsRequested, bool HasLogFile);
    std::pair<std::string_view, std::optional<std::string_view>> splitFlag(std::string_view Argument) noexcept;

    struct CommonOptions
    {
            core::DiagnosticOutputStyle ErrorStyle = core::DiagnosticOutputStyle::Human;
            core::ColorPolicy Color = core::ColorPolicy::Auto;
            bool Verbose = false;
            std::optional<std::string> LogFile;
            bool ShowHelp = false;
            bool ShowVersion = false;

            std::expected<void, core::Diagnostic> validate(bool Timings = false) const;
    };

    // First argument reserved by ink's sibling-tool protocol. It never reaches an application, harness or Clang.
    inline constexpr std::string_view ExpandedArgumentsMarker = "--ink-internal-expanded-argv";
} // namespace ink::toolchain::cli

#endif
