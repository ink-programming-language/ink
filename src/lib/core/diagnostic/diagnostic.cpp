#include "ink/core/diagnostic/diagnostic_traits.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <array>
#include <string_view>

namespace ink::core
{
    namespace
    {
        constexpr DiagnosticMetadata UnsortedDiagnosticTable[] = {
#define INK_DIAGNOSTIC(Name, Number, Domain, Code, Class, DefaultSeverity, ExitClass, DefaultMessage, FormatPattern, ArgumentSchema) {DiagnosticKind::Name, Number, DiagnosticDomain::Domain, Code, #Name, DiagnosticClass::Class, DiagnosticSeverity::DefaultSeverity, DiagnosticExitClass::ExitClass, DefaultMessage, FormatPattern, DiagnosticTraits<DiagnosticKind::Name>::Arguments::Specs},
#include "ink/core/diagnostic/diagnostic.def"
#undef INK_DIAGNOSTIC
        };

        constexpr auto SortedDiagnosticTable = []()
        {
            auto Sorted = std::to_array(UnsortedDiagnosticTable);
            std::ranges::sort(Sorted, {}, &DiagnosticMetadata::Number);
            return Sorted;
        }();

        struct CodeEntry
        {
                std::string_view Code;
                DiagnosticKind Kind;
        };

        constexpr auto SortedCodeTable = []()
        {
            std::array<CodeEntry, std::size(UnsortedDiagnosticTable) - 1U> Codes{};
            std::size_t Out = 0U;
            for (const auto& Entry : SortedDiagnosticTable)
            {
                if (Entry.Kind == DiagnosticKind::Unknown)
                {
                    continue;
                }
                Codes[Out++] = {Entry.Code, Entry.Kind};
            }
            std::ranges::sort(Codes, {}, &CodeEntry::Code);
            return Codes;
        }();

        struct NameEntry
        {
                std::string_view Name;
                DiagnosticKind Kind;
        };

        constexpr auto SortedNameTable = []()
        {
            std::array<NameEntry, std::size(UnsortedDiagnosticTable)> Names{};
            std::size_t Out = 0U;
            for (const auto& Entry : SortedDiagnosticTable)
            {
                Names[Out++] = {Entry.KindName, Entry.Kind};
            }
            std::ranges::sort(Names, {}, &NameEntry::Name);
            return Names;
        }();

        constexpr std::string_view diagnosticDomainCodePrefix(DiagnosticDomain Domain) noexcept
        {
            switch (Domain)
            {
            case DiagnosticDomain::Unknown:
                return {};
            case DiagnosticDomain::Tokenizer:
                return "INK-T";
            case DiagnosticDomain::Parser:
                return "INK-P";
            case DiagnosticDomain::Semantic:
                return "INK-S";
            case DiagnosticDomain::Preprocessor:
                return "INK-PP";
            case DiagnosticDomain::InkMeta:
                return "INK-M";
            case DiagnosticDomain::CodeGen:
                return "INK-G";
            case DiagnosticDomain::Core:
                return "INK-C";
            case DiagnosticDomain::Driver:
                return "INK-D";
            case DiagnosticDomain::Workspace:
                return "INK-W";
            case DiagnosticDomain::Tooling:
                return "INK-L";
            }
            return {};
        }

        constexpr const char* argumentNameText(DiagnosticArgumentName Name) noexcept
        {
            switch (Name)
            {
#define INK_DIAGNOSTIC_ARGUMENT_NAME(Item) \
    case DiagnosticArgumentName::Item:     \
        return #Item;
#include "ink/core/diagnostic/diagnostic_argument_name.def"
#undef INK_DIAGNOSTIC_ARGUMENT_NAME
            }
            return "Unknown";
        }

        consteval bool validateDiagnosticDomainsAndCodes() noexcept
        {
            for (const auto& Entry : SortedDiagnosticTable)
            {
                if (Entry.Kind == DiagnosticKind::Unknown)
                {
                    continue;
                }
                if ((Entry.Number >> 24U) != static_cast<std::uint32_t>(Entry.Domain))
                {
                    return false;
                }
                const std::string_view Prefix = diagnosticDomainCodePrefix(Entry.Domain);
                const std::string_view Code(Entry.Code);
                if (Prefix.empty() || !Code.starts_with(Prefix) || Code.size() != Prefix.size() + 4U)
                {
                    return false;
                }
                std::uint32_t ParsedNumber = 0U;
                for (std::size_t I = Prefix.size(); I < Code.size(); ++I)
                {
                    const char Ch = Code[I];
                    if (Ch < '0' || Ch > '9')
                    {
                        return false;
                    }
                    ParsedNumber = ParsedNumber * 10U + static_cast<std::uint32_t>(Ch - '0');
                }
                if (ParsedNumber != (Entry.Number & 0x00FFFFFFU))
                {
                    return false;
                }
            }
            return true;
        }

        consteval bool validateDiagnosticFormatPatterns() noexcept
        {
            for (const auto& Entry : SortedDiagnosticTable)
            {
                if (Entry.Kind == DiagnosticKind::Unknown)
                {
                    continue;
                }
                // Check for duplicate argument names in the schema.
                for (std::size_t I = 0U; I < Entry.Arguments.size(); ++I)
                {
                    for (std::size_t J = I + 1U; J < Entry.Arguments.size(); ++J)
                    {
                        if (Entry.Arguments[I].Name == Entry.Arguments[J].Name)
                        {
                            return false;
                        }
                    }
                }
                // Validate balanced braces and verify every named placeholder matches the argument schema.
                const std::string_view Pattern(Entry.FormatPattern);
                for (std::size_t I = 0U; I < Pattern.size(); ++I)
                {
                    if (Pattern[I] == '{')
                    {
                        if (I + 1U < Pattern.size() && Pattern[I + 1U] == '{')
                        {
                            ++I;
                            continue;
                        }
                        const std::size_t Close = Pattern.find('}', I + 1U);
                        if (Close == std::string_view::npos)
                        {
                            return false;
                        }
                        std::string_view Placeholder = Pattern.substr(I + 1U, Close - I - 1U);
                        if (const std::size_t Colon = Placeholder.find(':'); Colon != std::string_view::npos)
                        {
                            Placeholder = Placeholder.substr(0U, Colon);
                        }
                        if (Placeholder.empty())
                        {
                            return false;
                        }
                        bool Found = false;
                        for (const auto& Spec : Entry.Arguments)
                        {
                            if (std::string_view(argumentNameText(Spec.Name)) == Placeholder)
                            {
                                Found = true;
                                break;
                            }
                        }
                        if (!Found)
                        {
                            return false;
                        }
                        I = Close;
                    }
                    else if (Pattern[I] == '}')
                    {
                        if (I + 1U < Pattern.size() && Pattern[I + 1U] == '}')
                        {
                            ++I;
                            continue;
                        }
                        return false;
                    }
                }
            }
            return true;
        }

        static_assert(!SortedDiagnosticTable.empty() && SortedDiagnosticTable[0].Kind == DiagnosticKind::Unknown);
        static_assert(std::ranges::adjacent_find(SortedDiagnosticTable, {}, &DiagnosticMetadata::Number) == SortedDiagnosticTable.end(), "diagnostic.def diagnostic numbers must be unique");
        static_assert(std::ranges::adjacent_find(SortedCodeTable, {}, &CodeEntry::Code) == SortedCodeTable.end(), "diagnostic.def diagnostic codes must be unique");
        static_assert(validateDiagnosticDomainsAndCodes(), "diagnostic.def codes and domain numbers must match");
        static_assert(validateDiagnosticFormatPatterns(), "diagnostic.def format patterns must reference valid schema argument names");
    } // namespace

    const DiagnosticMetadata& diagnosticMetadata(DiagnosticKind Kind) noexcept
    {
        const auto Number = static_cast<std::uint32_t>(Kind);
        const auto Found = std::ranges::lower_bound(SortedDiagnosticTable, Number, {}, &DiagnosticMetadata::Number);
        return Found != SortedDiagnosticTable.end() && Found->Number == Number ? *Found : SortedDiagnosticTable.front();
    }

    std::optional<DiagnosticKind> findDiagnosticKindByCode(std::string_view Code) noexcept
    {
        INK_RETURN_IF(Code.empty(), std::nullopt);
        const auto Found = std::ranges::lower_bound(SortedCodeTable, Code, {}, &CodeEntry::Code);
        return Found != SortedCodeTable.end() && Found->Code == Code ? std::optional{Found->Kind} : std::nullopt;
    }

    std::optional<DiagnosticKind> findDiagnosticKindByName(std::string_view Name) noexcept
    {
        INK_RETURN_IF(Name.empty(), std::nullopt);
        const auto Found = std::ranges::lower_bound(SortedNameTable, Name, {}, &NameEntry::Name);
        return Found != SortedNameTable.end() && Found->Name == Name ? std::optional{Found->Kind} : std::nullopt;
    }

    std::uint32_t diagnosticNumber(DiagnosticKind Kind) noexcept
    {
        return diagnosticMetadata(Kind).Number;
    }

    const char* diagnosticCode(DiagnosticKind Kind) noexcept
    {
        return diagnosticMetadata(Kind).Code;
    }

    const char* diagnosticKindName(DiagnosticKind Kind) noexcept
    {
        return diagnosticMetadata(Kind).KindName;
    }

    const char* diagnosticDefaultMessage(DiagnosticKind Kind) noexcept
    {
        return diagnosticMetadata(Kind).DefaultMessage;
    }

    const char* diagnosticFormatPattern(DiagnosticKind Kind) noexcept
    {
        return diagnosticMetadata(Kind).FormatPattern;
    }

    DiagnosticDomain diagnosticDomain(DiagnosticKind Kind) noexcept
    {
        return diagnosticMetadata(Kind).Domain;
    }

    DiagnosticClass diagnosticClass(DiagnosticKind Kind) noexcept
    {
        return diagnosticMetadata(Kind).Classification;
    }

    DiagnosticSeverity diagnosticDefaultSeverity(DiagnosticKind Kind) noexcept
    {
        return diagnosticMetadata(Kind).DefaultSeverity;
    }

    const char* diagnosticClassName(DiagnosticClass Class) noexcept
    {
        switch (Class)
        {
        case DiagnosticClass::Unknown:
            return "unknown";
        case DiagnosticClass::User:
            return "user";
        case DiagnosticClass::InternalCompilerError:
            return "internal compiler error";
        }
        return "unknown";
    }

    const char* diagnosticSeverityName(DiagnosticSeverity Severity) noexcept
    {
        switch (Severity)
        {
        case DiagnosticSeverity::Unknown:
            return "unknown";
        case DiagnosticSeverity::Error:
            return "error";
        case DiagnosticSeverity::Warning:
            return "warning";
        case DiagnosticSeverity::Note:
            return "note";
        }
        return "unknown";
    }

    const char* diagnosticArgumentName(DiagnosticArgumentName Name) noexcept
    {
        return argumentNameText(Name);
    }

    std::string_view diagnosticRelatedKindName(DiagnosticRelatedKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_DIAGNOSTIC_RELATED_KIND(Name) \
    case DiagnosticRelatedKind::Name:     \
        return #Name;
#include "ink/core/diagnostic/diagnostic_related.def"
#undef INK_DIAGNOSTIC_RELATED_KIND
        }
        return "Unknown";
    }

    std::optional<DiagnosticRelatedKind> parseDiagnosticRelatedKind(std::string_view Name) noexcept
    {
#define INK_DIAGNOSTIC_RELATED_KIND(Item)   \
    if (Name == #Item)                      \
    {                                       \
        return DiagnosticRelatedKind::Item; \
    }
#include "ink/core/diagnostic/diagnostic_related.def"
#undef INK_DIAGNOSTIC_RELATED_KIND
        return std::nullopt;
    }

    int classifyDiagnosticExitCode(const Diagnostic& Entry) noexcept
    {
        if (Entry.effectiveSeverity() != DiagnosticSeverity::Error)
        {
            return ToolExitCode::Success;
        }
        return diagnosticMetadata(Entry.Kind).ExitClass == DiagnosticExitClass::InvocationFailed ? ToolExitCode::InvocationFailed : ToolExitCode::CheckFailed;
    }

    int mergeBatchExitCode(std::span<const Diagnostic> Diagnostics, bool Cancelled, bool HadFailure) noexcept
    {
        bool HasInvFailed = false;
        bool HasCheckFailed = HadFailure;
        for (const auto& Entry : Diagnostics)
        {
            const int Code = classifyDiagnosticExitCode(Entry);
            if (Code == ToolExitCode::InvocationFailed)
            {
                HasInvFailed = true;
            }
            else if (Code == ToolExitCode::CheckFailed)
            {
                HasCheckFailed = true;
            }
        }
        if (HasInvFailed)
        {
            return ToolExitCode::InvocationFailed;
        }
        if (HasCheckFailed)
        {
            return ToolExitCode::CheckFailed;
        }
        if (Cancelled)
        {
            return ToolExitCode::Cancelled;
        }
        return ToolExitCode::Success;
    }

    std::uint32_t Diagnostic::number() const noexcept
    {
        return diagnosticNumber(Kind);
    }

    const char* Diagnostic::code() const noexcept
    {
        return diagnosticCode(Kind);
    }

    DiagnosticClass Diagnostic::classification() const noexcept
    {
        return PromotedToICE ? DiagnosticClass::InternalCompilerError : diagnosticClass(Kind);
    }

    DiagnosticSeverity Diagnostic::effectiveSeverity() const noexcept
    {
        return classification() == DiagnosticClass::InternalCompilerError ? DiagnosticSeverity::Error : SeverityOverride.value_or(diagnosticDefaultSeverity(Kind));
    }

    bool operator==(const Diagnostic& Left, const Diagnostic& Right)
    {
        return Left.Kind == Right.Kind && Left.Source == Right.Source && Left.Span == Right.Span && Left.Arguments == Right.Arguments && Left.Related == Right.Related && Left.classification() == Right.classification() && Left.effectiveSeverity() == Right.effectiveSeverity();
    }
} // namespace ink::core
