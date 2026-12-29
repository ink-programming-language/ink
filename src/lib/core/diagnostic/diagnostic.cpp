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

        constexpr bool validateDiagnosticDomains() noexcept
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
            }
            return true;
        }

        static_assert(!SortedDiagnosticTable.empty() && SortedDiagnosticTable[0].Kind == DiagnosticKind::Unknown);
        static_assert(std::ranges::adjacent_find(SortedDiagnosticTable, {}, &DiagnosticMetadata::Number) == SortedDiagnosticTable.end(), "diagnostic.def diagnostic numbers must be unique");
        static_assert(std::ranges::adjacent_find(SortedCodeTable, {}, &CodeEntry::Code) == SortedCodeTable.end(), "diagnostic.def diagnostic codes must be unique");
        static_assert(validateDiagnosticDomains(), "diagnostic.def number top byte must match DiagnosticDomain");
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
        switch (Entry.Kind)
        {
        case DiagnosticKind::DriverInvalidArgument:
        case DiagnosticKind::DriverMissingInput:
        case DiagnosticKind::DriverResponseFileFailed:
        case DiagnosticKind::DriverInvalidTargetSpec:
        case DiagnosticKind::DriverSysrootNotFound:
        case DiagnosticKind::DriverSourceReadFailed:
        case DiagnosticKind::DriverArtifactWriteFailed:
        case DiagnosticKind::DriverInvalidConfigOverride:
        case DiagnosticKind::DriverLinkerNotFound:
        case DiagnosticKind::DriverNativeToolchainUnavailable:
        case DiagnosticKind::InkMetaCapacityExceeded:
        case DiagnosticKind::CodeGenArtifactWriteFailed:
        case DiagnosticKind::CodeGenInitStubFailed:
        case DiagnosticKind::WorkspaceManifestNotFound:
        case DiagnosticKind::WorkspaceManifestParseFailed:
        case DiagnosticKind::WorkspaceLockfileMismatch:
        case DiagnosticKind::WorkspaceUnknownFeatureOrProfile:
        case DiagnosticKind::WorkspaceSourceDiscoveryFailed:
        case DiagnosticKind::WorkspaceCacheIoFailed:
        case DiagnosticKind::WorkspaceSubtoolNotFound:
        case DiagnosticKind::ToolLintFixConflict:
        case DiagnosticKind::ToolManagerOperationFailed:
            return ToolExitCode::InvocationFailed;
        default:
            return ToolExitCode::CheckFailed;
        }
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
