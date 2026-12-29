#ifndef INK_CORE_DIAGNOSTIC_TOOL_EXIT_CODE_H
#define INK_CORE_DIAGNOSTIC_TOOL_EXIT_CODE_H

#include "ink/core/diagnostic/diagnostic.h"

#include <span>

namespace ink::core
{
    // Process exit codes for Ink tools. Numeric order does not determine failure priority.
    struct ToolExitCode final
    {
            static constexpr int Success = 0;
            static constexpr int CheckFailed = 1;      // Source or tool diagnostics.
            static constexpr int InvocationFailed = 2; // Arguments, configuration or I/O.
            static constexpr int Cancelled = 3;        // Cancellation without an earlier failure.
    };

    // Single source of truth for mapping a diagnostic or batch of diagnostics to a ToolExitCode
    // per docs/architecture/toolchain/diagnostics.md#arch-toolchain-cli-common.
    int classifyDiagnosticExitCode(const Diagnostic& Entry) noexcept;
    int mergeBatchExitCode(std::span<const Diagnostic> Diagnostics, bool Cancelled, bool HadFailure = false) noexcept;
} // namespace ink::core

#endif
