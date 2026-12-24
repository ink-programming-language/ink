#ifndef INK_CORE_DIAGNOSTIC_STRUCTURED_DIAGNOSTIC_FORMATTER_H
#define INK_CORE_DIAGNOSTIC_STRUCTURED_DIAGNOSTIC_FORMATTER_H

#include "ink/core/diagnostic/diagnostic.h"

#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace ink::core
{
    class SourceManager;

    enum class DiagnosticOutputStyle : std::uint8_t
    {
        Human,
        Short,
        JsonLines,
        Sarif210,
    };

    enum class ColorPolicy : std::uint8_t
    {
        Auto,
        Always,
        Never,
    };

    class StructuredDiagnosticFormatter final
    {
        public:
            StructuredDiagnosticFormatter(const SourceManager& Sources, DiagnosticOutputStyle Style, bool EnableAnsiColor);

            // Format a single diagnostic into memory UTF-8 text (Human/Short/JSON Lines/SARIF) for caller spdlog sinks.
            // Columns in Human/Short/JSON Lines are one-based byte offsets; Human previews expand tabs to eight-column stops.
            // When Style is Sarif210, wraps the single entry in a standalone SARIF log with default tool name "ink" and
            // empty version; callers emitting multi-diagnostic logs or custom tool metadata should call formatSarifLog().
            std::string formatDiagnostic(const Diagnostic& Entry) const;
            // Wrap a batch of diagnostics into a complete SARIF 2.1.0 JSON UTF-8 document.
            std::string formatSarifLog(std::span<const Diagnostic> Entries, std::string_view ToolName, std::string_view ToolVersion, bool Cancelled) const;
            static std::string formatJsonCancellationSummary();
            // Render an ICE without an attached SourceManager while sanitizing terminal controls and preserving notes.
            static std::string formatSourcelessICE(const Diagnostic& Entry);

        private:
            const SourceManager& Sources;
            DiagnosticOutputStyle Style = DiagnosticOutputStyle::Human;
            bool EnableAnsiColor = false;
    };
} // namespace ink::core

#endif
