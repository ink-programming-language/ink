#include "ink/core/diagnostic/diagnostic_traits.h"

#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <array>

namespace ink::core
{
    namespace
    {
        constexpr DiagnosticMetadata UnsortedDiagnosticTable[] = {
#define INK_DIAGNOSTIC(Name, Number, Domain, Code, Class, DefaultSeverity, DefaultMessage, FormatPattern, ArgumentSchema) {DiagnosticKind::Name, Number, DiagnosticDomain::Domain, Code, #Name, DiagnosticClass::Class, DiagnosticSeverity::DefaultSeverity, DefaultMessage, FormatPattern, DiagnosticTraits<DiagnosticKind::Name>::Arguments::Specs},
#include "ink/core/diagnostic/diagnostic.def"
#undef INK_DIAGNOSTIC
        };

        constexpr auto SortedDiagnosticTable = []()
        {
            auto Sorted = std::to_array(UnsortedDiagnosticTable);
            std::ranges::sort(Sorted, {}, &DiagnosticMetadata::Number);
            return Sorted;
        }();

        static_assert(!SortedDiagnosticTable.empty() && SortedDiagnosticTable[0].Kind == DiagnosticKind::Unknown);
        static_assert(std::ranges::adjacent_find(SortedDiagnosticTable, {}, &DiagnosticMetadata::Number) == SortedDiagnosticTable.end(), "diagnostic.def diagnostic numbers must be unique");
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
        const auto Known = std::span{SortedDiagnosticTable}.subspan(1);
        const auto Found = std::ranges::find(Known, Code, &DiagnosticMetadata::Code);
        return Found == Known.end() ? std::nullopt : std::optional{Found->Kind};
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
        switch (Name)
        {
#define INK_DIAGNOSTIC_ARGUMENT_NAME(Name) \
    case DiagnosticArgumentName::Name:     \
        return #Name;
#include "ink/core/diagnostic/diagnostic_argument_name.def"
#undef INK_DIAGNOSTIC_ARGUMENT_NAME
        }
        return "Unknown";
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
