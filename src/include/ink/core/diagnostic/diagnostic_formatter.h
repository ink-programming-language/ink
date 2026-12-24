#ifndef INK_CORE_DIAGNOSTIC_FORMATTER_H
#define INK_CORE_DIAGNOSTIC_FORMATTER_H

#include "ink/core/diagnostic/diagnostic.h"

#include <optional>
#include <string>
#include <vector>

namespace ink::core
{
    struct FormattedDiagnosticNote
    {
            SourceId Source;
            std::optional<SourceRange> Span;
            std::string Message;

            bool operator==(const FormattedDiagnosticNote&) const = default;
    };

    struct FormattedDiagnostic
    {
            DiagnosticSeverity Severity = DiagnosticSeverity::Unknown;
            std::string Message;
            std::vector<FormattedDiagnosticNote> Notes;

            bool operator==(const FormattedDiagnostic&) const = default;
    };

    // Format a diagnostic's primary message and related notes without source-buffer lookup.
    // For source-aware Human/Short/JSON Lines/SARIF rendering, use StructuredDiagnosticFormatter.
    FormattedDiagnostic formatDiagnosticMessage(const Diagnostic& DiagnosticEntry);

    class DiagnosticFormatter
    {
        public:
            FormattedDiagnostic format(const Diagnostic& DiagnosticEntry) const
            {
                return formatDiagnosticMessage(DiagnosticEntry);
            }
    };
} // namespace ink::core

#endif
