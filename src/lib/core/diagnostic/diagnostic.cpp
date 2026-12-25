#include "ink/core/diagnostic/diagnostic.h"

#include <algorithm>
#include <array>
#include <iterator>

namespace ink::core
{
    namespace
    {
        template <DiagnosticArgumentSpec... Specs>
        struct SpecList
        {
                static constexpr std::array<DiagnosticArgumentSpec, sizeof...(Specs)> Storage = {Specs...};

                static constexpr std::span<const DiagnosticArgumentSpec> span() noexcept
                {
                    return Storage;
                }
        };

        template <>
        struct SpecList<>
        {
                static constexpr std::span<const DiagnosticArgumentSpec> span() noexcept
                {
                    return {};
                }
        };

        constexpr DiagnosticMetadata UnsortedDiagnosticTable[] = {
#define INK_DIAGNOSTIC_ARGUMENT(Name, Type)                        \
    DiagnosticArgumentSpec                                         \
    {                                                              \
        DiagnosticArgumentName::Name, DiagnosticArgumentType::Type \
    }
#define INK_DIAGNOSTIC_ARGUMENTS(...) SpecList<__VA_ARGS__>::span()
#define INK_DIAGNOSTIC(Name, Number, Domain, Code, Class, DefaultSeverity, DefaultMessage, FormatPattern, ArgumentSchema) {DiagnosticKind::Name, Number, DiagnosticDomain::Domain, Code, #Name, DiagnosticClass::Class, DiagnosticSeverity::DefaultSeverity, DefaultMessage, FormatPattern, ArgumentSchema},
#include "ink/core/diagnostic/diagnostic.def"
#undef INK_DIAGNOSTIC
#undef INK_DIAGNOSTIC_ARGUMENTS
#undef INK_DIAGNOSTIC_ARGUMENT
        };

        constexpr auto SortedDiagnosticTable = []() constexpr
        {
            std::array<DiagnosticMetadata, std::size(UnsortedDiagnosticTable)> Sorted{};
            for (std::size_t Index = 0; Index < Sorted.size(); ++Index)
            {
                Sorted[Index] = UnsortedDiagnosticTable[Index];
            }
            std::sort(Sorted.begin(), Sorted.end(), [](const DiagnosticMetadata& Left, const DiagnosticMetadata& Right)
                      {
                          return Left.Number < Right.Number;
                      });
            return Sorted;
        }();

        consteval bool hasStrictlyIncreasingDiagnosticNumbers() noexcept
        {
            for (std::size_t Index = 1; Index < SortedDiagnosticTable.size(); ++Index)
            {
                if (SortedDiagnosticTable[Index].Number <= SortedDiagnosticTable[Index - 1].Number)
                {
                    return false;
                }
            }
            return true;
        }

        static_assert(!SortedDiagnosticTable.empty() && SortedDiagnosticTable[0].Kind == DiagnosticKind::Unknown);
        static_assert(hasStrictlyIncreasingDiagnosticNumbers(), "diagnostic.def diagnostic numbers must be strictly unique");
    } // namespace

    const DiagnosticMetadata& diagnosticMetadata(DiagnosticKind Kind) noexcept
    {
        const auto Number = static_cast<std::uint32_t>(Kind);
        const auto Found = std::lower_bound(SortedDiagnosticTable.begin(), SortedDiagnosticTable.end(), Number, [](const DiagnosticMetadata& Entry, std::uint32_t Target)
                                            {
                                                return Entry.Number < Target;
                                            });
        if (Found != SortedDiagnosticTable.end() && Found->Number == Number)
        {
            return *Found;
        }
        return SortedDiagnosticTable[0];
    }

    std::optional<DiagnosticKind> findDiagnosticKindByCode(std::string_view Code) noexcept
    {
        if (Code.empty())
        {
            return std::nullopt;
        }
        for (const DiagnosticMetadata& Entry : SortedDiagnosticTable)
        {
            if (Entry.Kind != DiagnosticKind::Unknown && std::string_view(Entry.Code) == Code)
            {
                return Entry.Kind;
            }
        }
        return std::nullopt;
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
        case DiagnosticArgumentName::Unknown:
            return "Unknown";
        case DiagnosticArgumentName::Character:
            return "Character";
        case DiagnosticArgumentName::Context:
            return "Context";
        case DiagnosticArgumentName::Expected:
            return "Expected";
        case DiagnosticArgumentName::Actual:
            return "Actual";
        case DiagnosticArgumentName::Description:
            return "Description";
        case DiagnosticArgumentName::TypeName:
            return "TypeName";
        case DiagnosticArgumentName::SymbolName:
            return "SymbolName";
        case DiagnosticArgumentName::FunctionName:
            return "FunctionName";
        case DiagnosticArgumentName::ModuleName:
            return "ModuleName";
        case DiagnosticArgumentName::ExpectedCount:
            return "ExpectedCount";
        case DiagnosticArgumentName::ActualCount:
            return "ActualCount";
        case DiagnosticArgumentName::Size:
            return "Size";
        case DiagnosticArgumentName::ActualValue:
            return "ActualValue";
        case DiagnosticArgumentName::AttrName:
            return "AttrName";
        case DiagnosticArgumentName::LintName:
            return "LintName";
        case DiagnosticArgumentName::FieldName:
            return "FieldName";
        case DiagnosticArgumentName::Path:
            return "Path";
        case DiagnosticArgumentName::AbiName:
            return "AbiName";
        case DiagnosticArgumentName::CyclePath:
            return "CyclePath";
        case DiagnosticArgumentName::LimitValue:
            return "LimitValue";
        case DiagnosticArgumentName::OptionName:
            return "OptionName";
        case DiagnosticArgumentName::ToolName:
            return "ToolName";
        case DiagnosticArgumentName::PackageName:
            return "PackageName";
        case DiagnosticArgumentName::TargetTriple:
            return "TargetTriple";
        case DiagnosticArgumentName::ExitStatus:
            return "ExitStatus";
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
