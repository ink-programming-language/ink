#include "ink/core/diagnostic/diagnostic_formatter.h"

#include <spdlog/fmt/bundled/args.h>
#include <spdlog/fmt/fmt.h>

#include <cstddef>
#include <optional>
#include <span>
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

        std::string formatArgumentValue(const DiagnosticArgumentValue& Value)
        {
            return std::visit(
                [](const auto& Item) -> std::string
                {
                    using ValueType = std::decay_t<decltype(Item)>;
                    if constexpr (std::is_same_v<ValueType, std::string>)
                    {
                        return Item;
                    }
                    else if constexpr (std::is_same_v<ValueType, char32_t>)
                    {
                        return codePointName(Item);
                    }
                    else if constexpr (std::is_same_v<ValueType, DiagnosticSourceContext>)
                    {
                        return sourceContextText(Item);
                    }
                    else if constexpr (std::is_same_v<ValueType, bool>)
                    {
                        return Item ? "true" : "false";
                    }
                    else
                    {
                        return std::to_string(Item);
                    }
                },
                Value);
        }

        std::optional<std::string> findRelatedArgumentString(const DiagnosticRelatedInformation& Related, DiagnosticArgumentName Name)
        {
            for (const DiagnosticArgument& Argument : Related.Arguments)
            {
                if (Argument.Name == Name)
                {
                    return formatArgumentValue(Argument.Value);
                }
            }
            return std::nullopt;
        }

        bool holdsExpectedType(const DiagnosticArgumentValue& Value, DiagnosticArgumentType Type) noexcept
        {
            switch (Type)
            {
            case DiagnosticArgumentType::Boolean:
                return std::holds_alternative<bool>(Value);
            case DiagnosticArgumentType::SignedInteger:
                return std::holds_alternative<std::int64_t>(Value);
            case DiagnosticArgumentType::UnsignedInteger:
                return std::holds_alternative<std::uint64_t>(Value);
            case DiagnosticArgumentType::Character:
                return std::holds_alternative<char32_t>(Value);
            case DiagnosticArgumentType::String:
                return std::holds_alternative<std::string>(Value);
            case DiagnosticArgumentType::SourceContext:
                return std::holds_alternative<DiagnosticSourceContext>(Value);
            }
            return false;
        }

        bool matchesSchema(std::span<const DiagnosticArgumentSpec> Specs, const std::vector<DiagnosticArgument>& Arguments) noexcept
        {
            if (Arguments.size() != Specs.size())
            {
                return false;
            }
            for (const DiagnosticArgumentSpec& Spec : Specs)
            {
                std::size_t MatchCount = 0;
                for (const DiagnosticArgument& Argument : Arguments)
                {
                    if (Argument.Name == Spec.Name && holdsExpectedType(Argument.Value, Spec.Type))
                    {
                        ++MatchCount;
                    }
                }
                if (MatchCount != 1U)
                {
                    return false;
                }
            }
            return true;
        }

        using FormatArgumentStore = fmt::dynamic_format_arg_store<fmt::format_context>;

        void addFormatArgument(FormatArgumentStore& Store, const DiagnosticArgument& Argument)
        {
            const char* Name = diagnosticArgumentName(Argument.Name);
            std::visit(
                [&Store, Name](const auto& Value)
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
                },
                Argument.Value);
        }

        std::string formatRegisteredMessage(const Diagnostic& DiagnosticEntry)
        {
            const DiagnosticMetadata& Meta = diagnosticMetadata(DiagnosticEntry.Kind);
            if (!matchesSchema(Meta.Arguments, DiagnosticEntry.Arguments))
            {
                return Meta.DefaultMessage;
            }
            if (Meta.Arguments.empty())
            {
                return fmt::vformat(Meta.FormatPattern, fmt::format_args{});
            }
            FormatArgumentStore Store;
            for (const DiagnosticArgument& Argument : DiagnosticEntry.Arguments)
            {
                addFormatArgument(Store, Argument);
            }
            return fmt::vformat(Meta.FormatPattern, Store);
        }

        std::string formatRelatedMessage(const DiagnosticRelatedInformation& Related)
        {
            const auto Arg = [&Related](DiagnosticArgumentName Name)
            {
                return findRelatedArgumentString(Related, Name);
            };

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
                if (const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName))
                {
                    return fmt::format("previous declaration of '{}' is here", *SymbolName);
                }
                if (const auto FieldName = Arg(DiagnosticArgumentName::FieldName))
                {
                    return fmt::format("previous declaration of field '{}' is here", *FieldName);
                }
                if (const auto FunctionName = Arg(DiagnosticArgumentName::FunctionName))
                {
                    return fmt::format("previous declaration of '{}' is here", *FunctionName);
                }
                return "previous declaration is here";
            case DiagnosticRelatedKind::ConflictCandidate:
                {
                    const auto FunctionName = Arg(DiagnosticArgumentName::FunctionName);
                    const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName);
                    const auto Description = Arg(DiagnosticArgumentName::Description);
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
                }
            case DiagnosticRelatedKind::FirstMovedHere:
                if (const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName))
                {
                    return fmt::format("'{}' was first moved here", *SymbolName);
                }
                return "value was first moved here";
            case DiagnosticRelatedKind::DeferBoundHere:
                if (const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName))
                {
                    return fmt::format("'defer' bound '{}' here", *SymbolName);
                }
                return "'defer' bound here";
            case DiagnosticRelatedKind::InstantiationSite:
                if (const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName))
                {
                    return fmt::format("in instantiation of '{}' requested here", *SymbolName);
                }
                if (const auto TypeName = Arg(DiagnosticArgumentName::TypeName))
                {
                    return fmt::format("in instantiation of '{}' requested here", *TypeName);
                }
                if (const auto Description = Arg(DiagnosticArgumentName::Description))
                {
                    return fmt::format("in instantiation requested here: {}", *Description);
                }
                return "in instantiation requested here";
            case DiagnosticRelatedKind::ExpansionOrigin:
                if (const auto Description = Arg(DiagnosticArgumentName::Description))
                {
                    return fmt::format("expanded here: {}", *Description);
                }
                if (const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName))
                {
                    return fmt::format("expanded from '{}' here", *SymbolName);
                }
                return "expanded from here";
            case DiagnosticRelatedKind::AllocationSite:
                if (const auto Description = Arg(DiagnosticArgumentName::Description))
                {
                    return fmt::format("allocated here: {}", *Description);
                }
                if (const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName))
                {
                    return fmt::format("'{}' was allocated here", *SymbolName);
                }
                return "allocated here";
            case DiagnosticRelatedKind::BorrowedHere:
                if (const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName))
                {
                    return fmt::format("'{}' is borrowed here", *SymbolName);
                }
                if (const auto Context = Arg(DiagnosticArgumentName::Context))
                {
                    return fmt::format("borrowed in {} here", *Context);
                }
                return "borrowed here";
            case DiagnosticRelatedKind::CycleEdge:
                if (const auto Description = Arg(DiagnosticArgumentName::Description))
                {
                    return fmt::format("dependency cycle edge: {}", *Description);
                }
                if (const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName))
                {
                    return fmt::format("dependency cycle edge through '{}' here", *SymbolName);
                }
                return "dependency cycle edge is here";
            case DiagnosticRelatedKind::InheritedFrom:
                if (const auto TypeName = Arg(DiagnosticArgumentName::TypeName))
                {
                    return fmt::format("inherited from '{}' here", *TypeName);
                }
                if (const auto SymbolName = Arg(DiagnosticArgumentName::SymbolName))
                {
                    return fmt::format("inherited from '{}' here", *SymbolName);
                }
                return "inherited from base declaration here";
            case DiagnosticRelatedKind::Unknown:
                if (const auto Description = Arg(DiagnosticArgumentName::Description))
                {
                    return *Description;
                }
                return "related source location";
            }
            return "related source location";
        }
    } // namespace

    FormattedDiagnostic DiagnosticFormatter::format(const Diagnostic& DiagnosticEntry) const
    {
        FormattedDiagnostic Result{DiagnosticEntry.effectiveSeverity(), formatRegisteredMessage(DiagnosticEntry), {}};
        Result.Notes.reserve(DiagnosticEntry.Related.size());
        for (const DiagnosticRelatedInformation& Related : DiagnosticEntry.Related)
        {
            Result.Notes.push_back({Related.Source, Related.Span.isValid() ? std::optional<SourceRange>(Related.Span) : std::nullopt, formatRelatedMessage(Related)});
        }
        return Result;
    }
} // namespace ink::core
