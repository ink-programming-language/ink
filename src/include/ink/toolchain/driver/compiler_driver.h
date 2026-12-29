#ifndef INK_TOOLCHAIN_DRIVER_COMPILER_DRIVER_H
#define INK_TOOLCHAIN_DRIVER_COMPILER_DRIVER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/inkmeta/build_types.h"
#include "ink/toolchain/driver/arguments.h"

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
    struct DriverExecutionResult
    {
            int ExitCode = core::ToolExitCode::Success;
            bool Succeeded = false;
            bool ReusedIncrementalCache = false;
            std::vector<std::filesystem::path> EmittedFiles;
            std::string EmittedHirText;
            bool Cancelled = false;
            std::optional<ResolvedSysroot> Sysroot;
            std::string EmittedLlvmIr;
            std::optional<inkmeta::BackendBuildKey> BuildKey;
            std::vector<inkmeta::CompilerSupportRef> RequiredCompilerSupport;
            std::vector<inkmeta::CompilerSupportRef> AssemblyCompilerSupport;
            std::optional<std::filesystem::path> PublishedInkMetaPath;
            std::vector<std::pair<std::string, std::uint64_t>> PassTimingsMicros;
            std::string StdoutText;
    };

    int backendFailureExitCode(core::DiagnosticKind Kind) noexcept;

    class CompilerDriver final
    {
        public:
            CompilerDriver(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics);

            std::expected<DriverCompileRequest, core::Diagnostic> parseArguments(std::span<const std::string_view> RawArgs, std::optional<std::filesystem::path> ExecutablePath = std::nullopt, core::DiagnosticOutputStyle* ParsedStyle = nullptr, core::ColorPolicy* ParsedColor = nullptr) const;
            DriverExecutionResult compile(const DriverCompileRequest& Request);

        private:
            core::SourceManager& Sources;
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::toolchain::driver

#endif
