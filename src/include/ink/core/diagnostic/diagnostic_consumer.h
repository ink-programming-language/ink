#ifndef INK_CORE_DIAGNOSTIC_CONSUMER_H
#define INK_CORE_DIAGNOSTIC_CONSUMER_H

#include "ink/core/diagnostic/diagnostic.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace ink::core
{
    class DiagnosticConsumer
    {
        public:
            virtual ~DiagnosticConsumer() = default;
            virtual void consume(const Diagnostic& DiagnosticEntry) = 0;
    };

    class CollectingDiagnosticConsumer final : public DiagnosticConsumer
    {
        public:
            void consume(const Diagnostic& DiagnosticEntry) override;

            const std::vector<Diagnostic>& diagnostics() const noexcept
            {
                return Diagnostics;
            }

            std::size_t errorCount() const noexcept
            {
                return ErrorCount;
            }

            std::size_t warningCount() const noexcept
            {
                return WarningCount;
            }

            bool hasErrors() const noexcept
            {
                return ErrorCount != 0;
            }

            std::vector<Diagnostic> takeDiagnostics() noexcept
            {
                ErrorCount = 0;
                WarningCount = 0;
                return std::move(Diagnostics);
            }

            void clear() noexcept
            {
                Diagnostics.clear();
                ErrorCount = 0;
                WarningCount = 0;
            }

        private:
            std::vector<Diagnostic> Diagnostics;
            std::size_t ErrorCount = 0;
            std::size_t WarningCount = 0;
    };
} // namespace ink::core

#endif
