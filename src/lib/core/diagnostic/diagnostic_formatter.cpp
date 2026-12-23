#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/diagnostic/diagnostic_traits.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"

#include <spdlog/fmt/bundled/args.h>
#include <spdlog/fmt/fmt.h>

#include <cstddef>
#include <optional>
#include <string_view>
#include <type_traits>

namespace ink::core
{
    namespace
    {
        std::string codePointName(char32_t Value)
        {
            constexpr char Digits[] = "0123456789ABCDEF";
            std::string Result = "U+";
            std::string Hexadecimal;
            do
            {
                Hexadecimal.push_back(Digits[Value & 0xFU]);
                Value >>= 4U;
            } while (Value != 0);
            while (Hexadecimal.size() < 4)
            {
                Hexadecimal.push_back('0');
            }
            Result.append(Hexadecimal.rbegin(), Hexadecimal.rend());
            return Result;
        }

        const char* sourceContextText(DiagnosticSourceContext Context) noexcept
        {
            switch (Context)
            {
            case DiagnosticSourceContext::SourceText:
                return "appears in source text";
            case DiagnosticSourceContext::Identifier:
                return "appears in an identifier";
            case DiagnosticSourceContext::Unknown:
                break;
            }
            return "appears in an unknown source context";
        }

        std::optional<std::string> findRelatedArgumentString(const DiagnosticRelatedInformation& Related, DiagnosticArgumentName Name)
        {
            for (const DiagnosticArgument& Argument : Related.Arguments)
            {
                if (Argument.Name != Name)
                {
                    continue;
                }
                return std::visit(
                    [](const auto& Value) -> std::string
                    {
                        using ValueType = std::decay_t<decltype(Value)>;
                        if constexpr (std::is_same_v<ValueType, std::string>)
                        {
                            return Value;
                        }
                        else if constexpr (std::is_same_v<ValueType, char32_t>)
                        {
                            return codePointName(Value);
                        }
                        else if constexpr (std::is_same_v<ValueType, DiagnosticSourceContext>)
                        {
                            return sourceContextText(Value);
                        }
                        else if constexpr (std::is_same_v<ValueType, bool>)
                        {
                            return Value ? "true" : "false";
                        }
                        else
                        {
                            return std::to_string(Value);
                        }
                    },
                    Argument.Value);
            }
            return std::nullopt;
        }

        template <typename Specification>
        bool hasArgument(const std::vector<DiagnosticArgument>& Arguments)
        {
            using ValueType = typename Specification::ValueType;
            std::size_t MatchCount = 0;
            for (const DiagnosticArgument& Argument : Arguments)
            {
                if (Argument.Name == Specification::Name && std::holds_alternative<ValueType>(Argument.Value))
                {
                    ++MatchCount;
                }
            }
            return MatchCount == 1;
        }

        template <typename... Specifications>
        bool matchesSchema(DiagnosticArgumentSchema<Specifications...>, const std::vector<DiagnosticArgument>& Arguments)
        {
            return Arguments.size() == sizeof...(Specifications) && (hasArgument<Specifications>(Arguments) && ...);
        }

        using FormatArgumentStore = fmt::dynamic_format_arg_store<fmt::format_context>;

        void addFormatArgument(FormatArgumentStore& Store, const DiagnosticArgument& Argument)
        {
            const char* Name = diagnosticArgumentName(Argument.Name);
            auto AddArgument = [&Store, Name](const auto& Value)
            {
                using ValueType = std::decay_t<decltype(Value)>;
                if constexpr (std::is_same_v<ValueType, char32_t>)
                {
                    Store.push_back(fmt::arg(Name, codePointName(Value)));
                }
                else if constexpr (std::is_same_v<ValueType, DiagnosticSourceContext>)
                {
                    Store.push_back(fmt::arg(Name, sourceContextText(Value)));
                }
                else
                {
                    Store.push_back(fmt::arg(Name, Value));
                }
            };
            std::visit(AddArgument, Argument.Value);
        }

        template <typename... Specifications>
        std::string formatMessage(DiagnosticArgumentSchema<Specifications...> Schema, const Diagnostic& DiagnosticEntry, const char* FormatPattern, const char* FallbackMessage)
        {
            if (!matchesSchema(Schema, DiagnosticEntry.Arguments))
            {
                return FallbackMessage;
            }
            FormatArgumentStore Store;
            for (const DiagnosticArgument& Argument : DiagnosticEntry.Arguments)
            {
                addFormatArgument(Store, Argument);
            }
            return fmt::vformat(FormatPattern, Store);
        }

        std::string formatRegisteredMessage(const Diagnostic& DiagnosticEntry)
        {
            switch (DiagnosticEntry.Kind)
            {
#define INK_DIAGNOSTIC(Name, Number, Domain, Code, Class, DefaultSeverity, DefaultMessage, FormatPattern, ArgumentSchema) \
    case DiagnosticKind::Name:                                                                                            \
        return formatMessage(typename DiagnosticTraits<DiagnosticKind::Name>::Arguments{}, DiagnosticEntry, FormatPattern, DefaultMessage);
#include "ink/core/diagnostic/diagnostic.def"
#undef INK_DIAGNOSTIC
            }
            return "unknown diagnostic";
        }

        std::string formatRelatedMessage(const DiagnosticRelatedInformation& Related)
        {
            const auto Description = findRelatedArgumentString(Related, DiagnosticArgumentName::Description);
            const auto SymbolName = findRelatedArgumentString(Related, DiagnosticArgumentName::SymbolName);
            const auto TypeName = findRelatedArgumentString(Related, DiagnosticArgumentName::TypeName);
            const auto FunctionName = findRelatedArgumentString(Related, DiagnosticArgumentName::FunctionName);
            const auto FieldName = findRelatedArgumentString(Related, DiagnosticArgumentName::FieldName);
            const auto Context = findRelatedArgumentString(Related, DiagnosticArgumentName::Context);

            switch (Related.Kind)
            {
            case DiagnosticRelatedKind::MostRecentUnclosedBlockComment:
                return "most recent unclosed block comment starts here";
            case DiagnosticRelatedKind::MostRecentBlockCommentOpeningUnavailable:
                return "the opening of the most recent block comment is unavailable";
            case DiagnosticRelatedKind::PreviousVisibleCharacter:
                return "previous visible character is here";
            case DiagnosticRelatedKind::NextVisibleCharacter:
                return "next visible character is here";
            case DiagnosticRelatedKind::UnmatchedOpeningDelimiter:
                return "opening delimiter is here";
            case DiagnosticRelatedKind::UnclosedPreprocessorDirective:
                return "matching '#if' directive starts here";
            case DiagnosticRelatedKind::PreviousDeclaration:
                if (SymbolName)
                {
                    return fmt::format("previous declaration of '{}' is here", *SymbolName);
                }
                if (FieldName)
                {
                    return fmt::format("previous declaration of field '{}' is here", *FieldName);
                }
                if (FunctionName)
                {
                    return fmt::format("previous declaration of '{}' is here", *FunctionName);
                }
                return "previous declaration is here";
            case DiagnosticRelatedKind::ConflictCandidate:
                if (FunctionName && Description)
                {
                    return fmt::format("candidate '{}': {}", *FunctionName, *Description);
                }
                if (SymbolName && Description)
                {
                    return fmt::format("conflicting candidate '{}': {}", *SymbolName, *Description);
                }
                if (FunctionName)
                {
                    return fmt::format("conflicting candidate '{}' is here", *FunctionName);
                }
                if (SymbolName)
                {
                    return fmt::format("conflicting candidate '{}' is here", *SymbolName);
                }
                if (Description)
                {
                    return fmt::format("conflicting candidate: {}", *Description);
                }
                return "conflicting candidate is here";
            case DiagnosticRelatedKind::FirstMovedHere:
                if (SymbolName)
                {
                    return fmt::format("'{}' was first moved here", *SymbolName);
                }
                return "value was first moved here";
            case DiagnosticRelatedKind::DeferBoundHere:
                if (SymbolName)
                {
                    return fmt::format("'defer' bound '{}' here", *SymbolName);
                }
                return "'defer' bound here";
            case DiagnosticRelatedKind::InstantiationSite:
                if (SymbolName)
                {
                    return fmt::format("in instantiation of '{}' requested here", *SymbolName);
                }
                if (TypeName)
                {
                    return fmt::format("in instantiation of '{}' requested here", *TypeName);
                }
                if (Description)
                {
                    return fmt::format("in instantiation requested here: {}", *Description);
                }
                return "in instantiation requested here";
            case DiagnosticRelatedKind::ExpansionOrigin:
                if (Description)
                {
                    return fmt::format("expanded here: {}", *Description);
                }
                if (SymbolName)
                {
                    return fmt::format("expanded from '{}' here", *SymbolName);
                }
                return "expanded from here";
            case DiagnosticRelatedKind::AllocationSite:
                if (Description)
                {
                    return fmt::format("allocated here: {}", *Description);
                }
                if (SymbolName)
                {
                    return fmt::format("'{}' was allocated here", *SymbolName);
                }
                return "allocated here";
            case DiagnosticRelatedKind::BorrowedHere:
                if (SymbolName)
                {
                    return fmt::format("'{}' is borrowed here", *SymbolName);
                }
                if (Context)
                {
                    return fmt::format("borrowed in {} here", *Context);
                }
                return "borrowed here";
            case DiagnosticRelatedKind::CycleEdge:
                if (Description)
                {
                    return fmt::format("dependency cycle edge: {}", *Description);
                }
                if (SymbolName)
                {
                    return fmt::format("dependency cycle edge through '{}' here", *SymbolName);
                }
                return "dependency cycle edge is here";
            case DiagnosticRelatedKind::InheritedFrom:
                if (TypeName)
                {
                    return fmt::format("inherited from '{}' here", *TypeName);
                }
                if (SymbolName)
                {
                    return fmt::format("inherited from '{}' here", *SymbolName);
                }
                return "inherited from base declaration here";
            case DiagnosticRelatedKind::Unknown:
                return Description ? *Description : "related source location";
            }
            return "related source location";
        }
    } // namespace

    bool operator==(const FormattedDiagnosticNote& Left, const FormattedDiagnosticNote& Right)
    {
        return Left.Source == Right.Source && Left.Span == Right.Span && Left.Message == Right.Message;
    }

    bool operator!=(const FormattedDiagnosticNote& Left, const FormattedDiagnosticNote& Right)
    {
        return !(Left == Right);
    }

    bool operator==(const FormattedDiagnostic& Left, const FormattedDiagnostic& Right)
    {
        return Left.Severity == Right.Severity && Left.Message == Right.Message && Left.Notes == Right.Notes;
    }

    bool operator!=(const FormattedDiagnostic& Left, const FormattedDiagnostic& Right)
    {
        return !(Left == Right);
    }

    FormattedDiagnostic DiagnosticFormatter::format(const Diagnostic& DiagnosticEntry) const
    {
        FormattedDiagnostic Result{DiagnosticEntry.effectiveSeverity(), formatRegisteredMessage(DiagnosticEntry), {}};
        for (const DiagnosticRelatedInformation& Related : DiagnosticEntry.Related)
        {
            Result.Notes.push_back({Related.Source, Related.Span.isValid() ? std::optional<SourceRange>(Related.Span) : std::nullopt, formatRelatedMessage(Related)});
        }
        return Result;
    }

    std::string DiagnosticFormatter::format(const Diagnostic& DiagnosticEntry, const SourceManager& Sources) const
    {
        return StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Human, false).formatDiagnostic(DiagnosticEntry);
    }
} // namespace ink::core
