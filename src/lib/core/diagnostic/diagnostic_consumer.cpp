#include "ink/core/diagnostic/diagnostic_consumer.h"

namespace ink::core
{
    void CollectingDiagnosticConsumer::consume(const Diagnostic& DiagnosticEntry)
    {
        if (DiagnosticEntry.classification() == DiagnosticClass::InternalCompilerError || DiagnosticEntry.effectiveSeverity() == DiagnosticSeverity::Error)
        {
            ++ErrorCount;
        }
        else if (DiagnosticEntry.effectiveSeverity() == DiagnosticSeverity::Warning)
        {
            ++WarningCount;
        }
        Diagnostics.push_back(DiagnosticEntry);
    }
} // namespace ink::core
