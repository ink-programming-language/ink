#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/support/core_define.h"

#include <algorithm>

namespace ink::core
{
    bool DiagnosticEngine::addConsumer(DiagnosticConsumer& Consumer)
    {
        if (std::find(Consumers.begin(), Consumers.end(), &Consumer) == Consumers.end())
        {
            Consumers.push_back(&Consumer);
            return true;
        }
        return false;
    }

    void DiagnosticEngine::removeConsumer(DiagnosticConsumer& Consumer) noexcept
    {
        if (DispatchDepth == 0)
        {
            std::erase(Consumers, &Consumer);
        }
        else if (const auto Slot = std::find(Consumers.begin(), Consumers.end(), &Consumer); Slot != Consumers.end())
        {
            *Slot = nullptr;
        }
    }

    void DiagnosticEngine::report(Diagnostic DiagnosticEntry)
    {
        if (DiagnosticEntry.classification() == DiagnosticClass::InternalCompilerError)
        {
            reportICE(DiagnosticEntry);
        }
        // A callback can append (and reallocate) or clear slots. Keep only indices across calls.
        ++DispatchDepth;
        const std::size_t Count = Consumers.size();
        for (std::size_t Index = 0; Index < Count; ++Index)
        {
            if (DiagnosticConsumer* Consumer = Consumers[Index])
            {
                Consumer->consume(DiagnosticEntry);
            }
        }
        if (--DispatchDepth == 0)
        {
            std::erase(Consumers, nullptr);
        }
    }

    [[noreturn]] void DiagnosticEngine::reportICE(const Diagnostic& DiagnosticEntry)
    {
        if (Sources)
        {
            std::string Rendered = StructuredDiagnosticFormatter(*Sources, DiagnosticOutputStyle::Human, false).formatDiagnostic(DiagnosticEntry);
            while (!Rendered.empty() && Rendered.back() == '\n')
            {
                Rendered.pop_back();
            }
            INK_PANIC(Rendered);
        }
        INK_PANIC(StructuredDiagnosticFormatter::formatSourcelessICE(DiagnosticEntry));
    }
} // namespace ink::core
