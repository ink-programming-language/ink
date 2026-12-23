#include "ink/core/diagnostic/diagnostic_consumer.h"

namespace ink::core
{
    void CollectingDiagnosticConsumer::consume(const Diagnostic& DiagnosticEntry)
    {
        const auto Severity = DiagnosticEntry.effectiveSeverity();
        if (Severity == DiagnosticSeverity::Error)
        {
            ++ErrorCount;
        }
        else if (Severity == DiagnosticSeverity::Warning)
        {
            ++WarningCount;
        }
        Diagnostics.push_back(DiagnosticEntry);
    }
} // namespace ink::core
