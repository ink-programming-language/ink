#ifndef INK_CORE_DIAGNOSTIC_BUILDER_H
#define INK_CORE_DIAGNOSTIC_BUILDER_H

#include "ink/core/diagnostic/diagnostic_traits.h"

#include <type_traits>
#include <utility>

namespace ink::core
{
    namespace detail
    {
        template <typename T>
        inline constexpr bool IsDiagnosticInteger = std::is_integral_v<T> && !std::is_same_v<T, bool> && !std::is_same_v<T, char> && !std::is_same_v<T, wchar_t> && !std::is_same_v<T, char8_t> && !std::is_same_v<T, char16_t> && !std::is_same_v<T, char32_t>;

        template <typename ExpectedType, typename ArgumentType>
        ExpectedType normalizeDiagnosticArgument(ArgumentType&& Value)
        {
            using ActualType = std::decay_t<ArgumentType>;
            if constexpr (std::is_same_v<ExpectedType, std::string>)
            {
                static_assert(std::is_constructible_v<std::string, ArgumentType&&>, "diagnostic string arguments must be string-like values");
                return std::string(std::forward<ArgumentType>(Value));
            }
            else if constexpr (std::is_same_v<ExpectedType, std::uint64_t>)
            {
                static_assert(IsDiagnosticInteger<ActualType> && std::is_unsigned_v<ActualType>, "diagnostic unsigned integer arguments must be non-character unsigned integral values");
                return static_cast<std::uint64_t>(Value);
            }
            else if constexpr (std::is_same_v<ExpectedType, std::int64_t>)
            {
                static_assert(IsDiagnosticInteger<ActualType> && std::is_signed_v<ActualType>, "diagnostic signed integer arguments must be non-character signed integral values");
                return static_cast<std::int64_t>(Value);
            }
            else
            {
                static_assert(std::is_same_v<ExpectedType, ActualType>, "diagnostic argument does not match the registered type");
                return std::forward<ArgumentType>(Value);
            }
        }

        template <typename... Specifications, typename... ArgumentTypes>
        std::vector<DiagnosticArgument> makeDiagnosticArguments(DiagnosticArgumentSchema<Specifications...>, ArgumentTypes&&... Arguments)
        {
            if constexpr (sizeof...(Specifications) == sizeof...(ArgumentTypes))
            {
                return {DiagnosticArgument{Specifications::Name, normalizeDiagnosticArgument<typename Specifications::ValueType>(std::forward<ArgumentTypes>(Arguments))}...};
            }
            else
            {
                static_assert(sizeof...(Specifications) == sizeof...(ArgumentTypes), "diagnostic argument count does not match the registered schema");
                return {};
            }
        }
    } // namespace detail

    template <DiagnosticKind Kind, typename... ArgumentTypes>
    Diagnostic makeDiagnostic(SourceRange Span, ArgumentTypes&&... Arguments)
    {
        using ArgumentSchema = typename DiagnosticTraits<Kind>::Arguments;
        return {Kind, {}, Span, detail::makeDiagnosticArguments(ArgumentSchema{}, std::forward<ArgumentTypes>(Arguments)...), {}, false, std::nullopt};
    }

    class DiagnosticBuilder
    {
        public:
            explicit DiagnosticBuilder(Diagnostic Result)
                : Result(std::move(Result))
            {
            }

            auto&& source(this auto&& Self, SourceId Source)
            {
                Self.Result.Source = Source;
                return std::forward<decltype(Self)>(Self);
            }

            auto&& promoteToICE(this auto&& Self)
            {
                Self.Result.PromotedToICE = true;
                Self.Result.SeverityOverride.reset();
                return std::forward<decltype(Self)>(Self);
            }

            auto&& severityOverride(this auto&& Self, DiagnosticSeverity Severity)
            {
                auto& Entry = Self.Result;
                if (Entry.classification() != DiagnosticClass::InternalCompilerError && Severity != DiagnosticSeverity::Unknown && Severity != diagnosticDefaultSeverity(Entry.Kind))
                {
                    Entry.SeverityOverride = Severity;
                }
                else
                {
                    Entry.SeverityOverride.reset();
                }
                return std::forward<decltype(Self)>(Self);
            }

            auto&& related(this auto&& Self, DiagnosticRelatedKind Kind, SourceId Source, SourceRange Span, std::vector<DiagnosticArgument> Arguments = {})
            {
                Self.Result.Related.push_back({Kind, Source, Span, std::move(Arguments)});
                return std::forward<decltype(Self)>(Self);
            }

            auto&& related(this auto&& Self, DiagnosticRelatedKind Kind, SourceRange Span, std::vector<DiagnosticArgument> Arguments = {})
            {
                return std::forward<decltype(Self)>(Self).related(Kind, SourceId{}, Span, std::move(Arguments));
            }

            Diagnostic build() &&
            {
                return std::move(Result);
            }

        private:
            Diagnostic Result;
    };

    template <DiagnosticKind Kind, typename... ArgumentTypes>
    DiagnosticBuilder makeDiagnosticBuilder(SourceRange Span, ArgumentTypes&&... Arguments)
    {
        return DiagnosticBuilder(makeDiagnostic<Kind>(Span, std::forward<ArgumentTypes>(Arguments)...));
    }
} // namespace ink::core

#endif
