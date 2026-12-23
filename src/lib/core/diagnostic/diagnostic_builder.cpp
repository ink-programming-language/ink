#include "ink/core/diagnostic/diagnostic_builder.h"

#include <utility>

namespace ink::core
{
    DiagnosticBuilder::DiagnosticBuilder(Diagnostic Result)
        : Result(std::move(Result))
    {
    }

    Diagnostic DiagnosticBuilder::build() &&
    {
        return std::move(Result);
    }
} // namespace ink::core
