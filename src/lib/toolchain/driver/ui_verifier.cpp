#include "ink/toolchain/driver/ui_verifier.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"

#include "ink/core/numeric/numeric_literal.h"

#include <utility>
#include <map>
#include <tuple>
#include <cstddef>
#include <limits>
#include <sstream>
#include <string_view>

namespace ink::toolchain::driver
{
    namespace
    {
        std::string_view trimLeftSpaces(std::string_view Text) noexcept
        {
            while (!Text.empty() && (Text.front() == ' ' || Text.front() == '\t'))
            {
                Text.remove_prefix(1U);
            }
            return Text;
        }

        std::string_view trimRightWhitespace(std::string_view Text) noexcept
        {
            while (!Text.empty() && (Text.back() == ' ' || Text.back() == '\t' || Text.back() == '\r' || Text.back() == '\n'))
            {
                Text.remove_suffix(1U);
            }
            return Text;
        }

        std::optional<std::size_t> parsePositiveSize(std::string_view Text) noexcept
        {
            const auto Value = core::parseUnsignedDecimal<std::size_t>(Text);
            if (!Value || *Value == 0)
            {
                return std::nullopt;
            }
            return *Value;
        }

        core::Diagnostic makeVerifyMismatch(core::SourceId Source, core::SourceRange Span, std::string Path, std::string Description)
        {
            auto Diag = core::makeDiagnostic<core::DiagnosticKind::DriverVerifyDiagnosticsMismatch>(Span, std::move(Path), std::move(Description));
            Diag.Source = Source;
            return Diag;
        }

        std::string formatSpanLocation(const core::SourceManager& Sources, core::SourceId Source, core::SourceRange Span)
        {
            const auto Buf = Sources.findSource(Source);
            if (Buf == nullptr || !Span.isValid())
            {
                return "<unknown>";
            }
            const std::size_t BeginOff = Span.getBegin().getByteOffset();
            const std::size_t EndOff = Span.getEnd().getByteOffset();
            const std::size_t L1 = Buf->lineNumber(BeginOff);
            const std::size_t C1 = Buf->byteColumn(L1, BeginOff);
            const std::size_t L2 = Buf->lineNumber(EndOff);
            const std::size_t C2 = Buf->byteColumn(L2, EndOff);
            return Buf->name() + "@" + std::to_string(L1) + ":" + std::to_string(C1) + ".." + std::to_string(L2) + ":" + std::to_string(C2);
        }

        using MatchKey = std::tuple<core::SourceId, core::SourceLocation, core::SourceLocation, core::DiagnosticSeverity, std::string_view>;

        struct Bucket
        {
                std::vector<std::size_t> Markers;
                std::vector<std::size_t> Diagnostics;
        };

        class DiagnosticMatcher final
        {
            public:
                DiagnosticMatcher(std::span<const ExpectedDiagnosticSpec> Expected, std::span<const core::Diagnostic> Actual)
                    : Expected(Expected),
                      Actual(Actual),
                      Messages(Actual.size()),
                      MatchLeft(Expected.size(), Unmatched),
                      MatchRight(Actual.size(), Unmatched)
                {
                    std::map<MatchKey, Bucket> Buckets;
                    for (std::size_t I = 0; I < Expected.size(); ++I)
                    {
                        const auto& Spec = Expected[I];
                        Buckets[{Spec.Source, Spec.PrimaryRange.getBegin(), Spec.PrimaryRange.getEnd(), Spec.Severity, Spec.ExpectedCode}].Markers.push_back(I);
                    }
                    for (std::size_t J = 0; J < Actual.size(); ++J)
                    {
                        const auto& Entry = Actual[J];
                        Buckets[{Entry.Source, Entry.Span.getBegin(), Entry.Span.getEnd(), Entry.effectiveSeverity(), Entry.code()}].Diagnostics.push_back(J);
                    }
                    for (const auto& Entry : Buckets)
                    {
                        match(Entry.second);
                    }
                }

                bool matchedMarker(std::size_t I) const noexcept
                {
                    return MatchLeft[I] != Unmatched;
                }

                bool matchedDiagnostic(std::size_t J) const noexcept
                {
                    return MatchRight[J] != Unmatched;
                }

                const std::string& message(std::size_t J)
                {
                    if (!Messages[J])
                    {
                        Messages[J] = core::formatDiagnosticMessage(Actual[J]).Message;
                    }
                    return *Messages[J];
                }

            private:
                static constexpr auto Unmatched = std::numeric_limits<std::size_t>::max();
                std::span<const ExpectedDiagnosticSpec> Expected;
                std::span<const core::Diagnostic> Actual;
                std::vector<std::optional<std::string>> Messages;
                std::vector<std::size_t> MatchLeft;
                std::vector<std::size_t> MatchRight;

                void match(const Bucket& Group)
                {
                    // Resolve overlapping substring constraints first. Unconstrained markers
                    // consume the remaining diagnostics in linear time.
                    for (const auto I : Group.Markers)
                    {
                        if (Expected[I].MessageSubstring)
                        {
                            augment(I, Group.Diagnostics);
                        }
                    }
                    auto Next = Group.Diagnostics.begin();
                    for (const auto I : Group.Markers)
                    {
                        if (Expected[I].MessageSubstring)
                        {
                            continue;
                        }
                        while (Next != Group.Diagnostics.end() && matchedDiagnostic(*Next))
                        {
                            ++Next;
                        }
                        if (Next == Group.Diagnostics.end())
                        {
                            return;
                        }
                        MatchRight[*Next] = I;
                        MatchLeft[I] = static_cast<std::size_t>(Next - Group.Diagnostics.begin());
                        ++Next;
                    }
                }

                void augment(std::size_t Start, std::span<const std::size_t> Candidates)
                {
                    // Store predecessor markers by local candidate index to avoid recursive rematching.
                    std::vector<std::size_t> Previous(Candidates.size(), Unmatched);
                    std::vector<std::size_t> Pending{Start};
                    for (std::size_t Index = 0; Index < Pending.size(); ++Index)
                    {
                        const auto I = Pending[Index];
                        for (std::size_t K = 0; K < Candidates.size(); ++K)
                        {
                            const auto J = Candidates[K];
                            if (Previous[K] != Unmatched || !message(J).contains(*Expected[I].MessageSubstring))
                            {
                                continue;
                            }
                            Previous[K] = I;
                            if (matchedDiagnostic(J))
                            {
                                Pending.push_back(MatchRight[J]);
                                continue;
                            }
                            for (auto Current = K; Current != Unmatched;)
                            {
                                const auto Marker = Previous[Current];
                                MatchRight[Candidates[Current]] = Marker;
                                Current = std::exchange(MatchLeft[Marker], Current);
                            }
                            return;
                        }
                    }
                }
        };
    } // namespace

    std::vector<ExpectedDiagnosticSpec> UiDiagnosticVerifier::parseExpectations(core::SourceId Source, std::span<const frontend::tokenizer::LineCommentRecord> LineComments, const core::SourceManager& Sources, std::vector<core::Diagnostic>& OutErrors)
    {
        std::vector<ExpectedDiagnosticSpec> Specs;
        const auto Buffer = Sources.findSource(Source);
        if (Buffer == nullptr || !Buffer->hasSourceText())
        {
            return Specs;
        }
        const std::string& Text = Buffer->text();

        for (const frontend::tokenizer::LineCommentRecord& Record : LineComments)
        {
            if (Record.Source != Source || !Record.Span.isValid())
            {
                continue;
            }
            const std::size_t Begin = Record.Span.getBegin().getByteOffset();
            const std::size_t End = Record.Span.getEnd().getByteOffset();
            if (End > Text.size() || End < Begin + 2U)
            {
                continue;
            }
            std::string_view Comment(Text.data() + Begin, End - Begin);
            if (!Comment.starts_with("//"))
            {
                continue;
            }
            Comment.remove_prefix(2U);
            Comment = trimLeftSpaces(Comment);
            Comment = trimRightWhitespace(Comment);

            if (!Comment.starts_with("expected-"))
            {
                continue;
            }

            core::DiagnosticSeverity Severity = core::DiagnosticSeverity::Error;
            if (Comment.starts_with("expected-error"))
            {
                Severity = core::DiagnosticSeverity::Error;
                Comment.remove_prefix(14U);
            }
            else if (Comment.starts_with("expected-warning"))
            {
                Severity = core::DiagnosticSeverity::Warning;
                Comment.remove_prefix(16U);
            }
            else if (Comment.starts_with("expected-note"))
            {
                Severity = core::DiagnosticSeverity::Note;
                Comment.remove_prefix(13U);
            }
            else
            {
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "unrecognized expected-* severity marker in comment"));
                continue;
            }

            if (Comment.empty() || (Comment.front() != ' ' && Comment.front() != '\t'))
            {
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "expected whitespace and diagnostic code after expected-* marker"));
                continue;
            }
            Comment = trimLeftSpaces(Comment);

            const std::size_t SpaceAfterCode = Comment.find_first_of(" \t");
            if (SpaceAfterCode == std::string_view::npos)
            {
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "missing @L1:C1..L2:C2 span specification in expected-* marker"));
                continue;
            }
            const std::string_view CodeToken = Comment.substr(0U, SpaceAfterCode);
            if (!core::findDiagnosticKindByCode(CodeToken).has_value())
            {
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "unknown or invalid diagnostic code '" + std::string(CodeToken) + "' in expected-* marker"));
                continue;
            }
            Comment = trimLeftSpaces(Comment.substr(SpaceAfterCode));

            const std::size_t SpaceAfterSpan = Comment.find_first_of(" \t");
            const std::string_view SpanToken = SpaceAfterSpan == std::string_view::npos ? Comment : Comment.substr(0U, SpaceAfterSpan);
            const std::string_view Remainder = SpaceAfterSpan == std::string_view::npos ? std::string_view{} : trimLeftSpaces(Comment.substr(SpaceAfterSpan));

            if (!SpanToken.starts_with("@"))
            {
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "expected '@L1:C1..L2:C2' span in expected-* marker"));
                continue;
            }
            const std::string_view RangeBody = SpanToken.substr(1U);
            const std::size_t Dots = RangeBody.find("..");
            if (Dots == std::string_view::npos)
            {
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "missing '..' in '@L1:C1..L2:C2' span"));
                continue;
            }
            const std::string_view StartPart = RangeBody.substr(0U, Dots);
            const std::string_view EndPart = RangeBody.substr(Dots + 2U);
            const std::size_t StartColon = StartPart.find(':');
            const std::size_t EndColon = EndPart.find(':');
            if (StartColon == std::string_view::npos || EndColon == std::string_view::npos)
            {
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "invalid 'L:C' syntax in '@L1:C1..L2:C2' span"));
                continue;
            }

            const auto L1 = parsePositiveSize(StartPart.substr(0U, StartColon));
            const auto C1 = parsePositiveSize(StartPart.substr(StartColon + 1U));
            const auto L2 = parsePositiveSize(EndPart.substr(0U, EndColon));
            const auto C2 = parsePositiveSize(EndPart.substr(EndColon + 1U));
            if (!L1.has_value() || !C1.has_value() || !L2.has_value() || !C2.has_value())
            {
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "line and column numbers must be positive integers"));
                continue;
            }

            const auto StartOffset = Buffer->byteOffset(*L1, *C1);
            const auto EndOffset = Buffer->byteOffset(*L2, *C2);
            if (!StartOffset || !EndOffset)
            {
                const auto Line = !StartOffset ? *L1 : *L2;
                const auto Column = !StartOffset ? *C1 : *C2;
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "location " + std::to_string(Line) + ":" + std::to_string(Column) + " is out of range or not on a UTF-8 codepoint boundary"));
                continue;
            }
            if (*StartOffset > *EndOffset)
            {
                OutErrors.push_back(makeVerifyMismatch(Source, Record.Span, Buffer->name(), "span start offset exceeds span end offset"));
                continue;
            }

            ExpectedDiagnosticSpec Spec;
            Spec.Source = Source;
            Spec.PrimaryRange = core::SourceRange{core::SourceLocation::fromByteOffset(*StartOffset), core::SourceLocation::fromByteOffset(*EndOffset)};
            Spec.Severity = Severity;
            Spec.ExpectedCode = std::string(CodeToken);
            if (!Remainder.empty())
            {
                Spec.MessageSubstring = std::string(Remainder);
            }
            Spec.MarkerSpan = Record.Span;
            Specs.push_back(std::move(Spec));
        }

        return Specs;
    }

    UiVerifyResult UiDiagnosticVerifier::verify(std::span<const ExpectedDiagnosticSpec> Expected, std::span<const core::Diagnostic> Actual, const core::SourceManager& Sources)
    {
        UiVerifyResult Result;
        Result.Expectations.assign(Expected.begin(), Expected.end());

        DiagnosticMatcher Matches(Expected, Actual);
        for (std::size_t I = 0; I < Expected.size(); ++I)
        {
            if (!Matches.matchedMarker(I))
            {
                const auto Buf = Sources.findSource(Expected[I].Source);
                const std::string Path = Buf != nullptr ? Buf->name() : "<unknown>";
                std::ostringstream Msg;
                Msg << "expected " << core::diagnosticSeverityName(Expected[I].Severity) << " " << Expected[I].ExpectedCode << " at " << formatSpanLocation(Sources, Expected[I].Source, Expected[I].PrimaryRange);
                if (Expected[I].MessageSubstring.has_value())
                {
                    Msg << " containing '" << *Expected[I].MessageSubstring << "'";
                }
                Msg << " was not emitted";
                Result.VerificationErrors.push_back(makeVerifyMismatch(Expected[I].Source, Expected[I].MarkerSpan, Path, Msg.str()));
            }
        }

        for (std::size_t J = 0; J < Actual.size(); ++J)
        {
            if (!Matches.matchedDiagnostic(J))
            {
                const auto Buf = Sources.findSource(Actual[J].Source);
                const std::string Path = Buf != nullptr ? Buf->name() : "<unknown>";
                std::ostringstream Msg;
                Msg << "unexpected " << core::diagnosticSeverityName(Actual[J].effectiveSeverity()) << " " << Actual[J].code() << " at " << formatSpanLocation(Sources, Actual[J].Source, Actual[J].Span) << ": " << Matches.message(J);
                Result.VerificationErrors.push_back(makeVerifyMismatch(Actual[J].Source, Actual[J].Span, Path, Msg.str()));
            }
        }

        Result.Passed = Result.VerificationErrors.empty();
        return Result;
    }
} // namespace ink::toolchain::driver
