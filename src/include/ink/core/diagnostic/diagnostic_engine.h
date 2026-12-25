#ifndef INK_CORE_DIAGNOSTIC_ENGINE_H
#define INK_CORE_DIAGNOSTIC_ENGINE_H

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"

#include <cstddef>
#include <utility>
#include <vector>

namespace ink::core
{
    class SourceManager;

    class DiagnosticEngine
    {
        public:
            DiagnosticEngine() = default;
            // The optional source manager is borrowed and must outlive the engine.
            explicit DiagnosticEngine(const SourceManager& Sources)
                : Sources(&Sources)
            {
            }

            DiagnosticEngine(const DiagnosticEngine&) = delete;
            DiagnosticEngine& operator=(const DiagnosticEngine&) = delete;
            DiagnosticEngine(DiagnosticEngine&&) = delete;
            DiagnosticEngine& operator=(DiagnosticEngine&&) = delete;

            // Single-threaded, reentrant delivery. A borrowed consumer must be unregistered
            // before destruction. Removal takes effect immediately in all active reports.
            // Additions are visible from the next report, including a nested report.
            bool addConsumer(DiagnosticConsumer& Consumer);
            void removeConsumer(DiagnosticConsumer& Consumer) noexcept;
            // Own a snapshot across callbacks, including replay from a consumer's own storage.
            // ICE is printed synchronously and panics before any consumer can defer or suppress it.
            void report(Diagnostic DiagnosticEntry);

            template <DiagnosticKind Kind, typename... ArgumentTypes>
            void report(SourceRange Span, ArgumentTypes&&... Arguments)
            {
                report(makeDiagnostic<Kind>(Span, std::forward<ArgumentTypes>(Arguments)...));
            }

            template <DiagnosticKind Kind, typename... ArgumentTypes>
            void report(SourceId Source, SourceRange Span, ArgumentTypes&&... Arguments)
            {
                auto Entry = makeDiagnostic<Kind>(Span, std::forward<ArgumentTypes>(Arguments)...);
                Entry.Source = Source;
                report(std::move(Entry));
            }

            // Explicit fatal reporting accepts only registered ICE kinds and never returns to the caller.
            template <DiagnosticKind Kind, typename... ArgumentTypes>
            [[noreturn]] void reportICE(SourceRange Span, ArgumentTypes&&... Arguments)
            {
                static_assert(DiagnosticTraits<Kind>::Classification == DiagnosticClass::InternalCompilerError, "reportICE requires an internal compiler error diagnostic");
                reportICE(makeDiagnostic<Kind>(Span, std::forward<ArgumentTypes>(Arguments)...));
            }

            template <DiagnosticKind Kind, typename... ArgumentTypes>
            [[noreturn]] void reportICE(SourceId Source, SourceRange Span, ArgumentTypes&&... Arguments)
            {
                static_assert(DiagnosticTraits<Kind>::Classification == DiagnosticClass::InternalCompilerError, "reportICE requires an internal compiler error diagnostic");
                auto Entry = makeDiagnostic<Kind>(Span, std::forward<ArgumentTypes>(Arguments)...);
                Entry.Source = Source;
                reportICE(Entry);
            }

        private:
            [[noreturn]] void reportICE(const Diagnostic& DiagnosticEntry);

            const SourceManager* Sources = nullptr;
            std::vector<DiagnosticConsumer*> Consumers;
            std::size_t DispatchDepth = 0;
    };

    // Borrows both objects. Nested subscriptions preserve an existing registration.
    class ScopedDiagnosticConsumer final
    {
        public:
            ScopedDiagnosticConsumer(DiagnosticEngine& Engine, DiagnosticConsumer& Consumer)
                : Engine(Engine),
                  Consumer(Consumer),
                  Registered(Engine.addConsumer(Consumer))
            {
            }

            ~ScopedDiagnosticConsumer()
            {
                if (Registered)
                {
                    Engine.removeConsumer(Consumer);
                }
            }

            ScopedDiagnosticConsumer(const ScopedDiagnosticConsumer&) = delete;
            ScopedDiagnosticConsumer& operator=(const ScopedDiagnosticConsumer&) = delete;

        private:
            DiagnosticEngine& Engine;
            DiagnosticConsumer& Consumer;
            bool Registered;
    };
} // namespace ink::core

#endif
