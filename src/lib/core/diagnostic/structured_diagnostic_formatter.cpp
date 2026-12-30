#include "ink/core/support/json_string.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "ink/core/support/uri.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

namespace ink::core
{
    namespace
    {
        constexpr std::string_view AnsiReset = "\x1b[0m";
        constexpr std::string_view AnsiBoldRed = "\x1b[1;31m";
        constexpr std::string_view AnsiBoldYellow = "\x1b[1;33m";
        constexpr std::string_view AnsiBoldCyan = "\x1b[1;36m";

        struct ResolvedLocation
        {
                std::shared_ptr<const SourceBuffer> Source;
                SourceRange Span;
                std::size_t Line = 0;

                std::string_view file() const noexcept
                {
                    return Source ? std::string_view(Source->name()) : "<unknown>";
                }

                std::size_t byteColumn() const noexcept
                {
                    return Source->byteColumn(Line, Span.getBegin().getByteOffset());
                }
        };

        ResolvedLocation resolveLocation(std::shared_ptr<const SourceBuffer> Source, SourceRange Span)
        {
            const bool InBounds = Source && Span.isValid() && Span.getEnd().getByteOffset() <= Source->byteLength();
            const auto Line = InBounds ? Source->lineNumber(Span.getBegin().getByteOffset()) : 0;
            return {std::move(Source), Span, Line};
        }

        ResolvedLocation resolveNote(const SourceManager& Sources, const ResolvedLocation& Primary, const FormattedDiagnosticNote& Note)
        {
            return resolveLocation(Note.Source.valid() ? Sources.findSource(Note.Source) : Primary.Source, Note.Span.value_or(SourceRange{}));
        }

        std::string_view severityColor(DiagnosticSeverity Severity) noexcept
        {
            INK_RETURN_IF(Severity == DiagnosticSeverity::Error, AnsiBoldRed);
            INK_RETURN_IF(Severity == DiagnosticSeverity::Warning, AnsiBoldYellow);
            return AnsiBoldCyan;
        }

        std::string formatColoredLabel(std::string_view Label, std::string_view Color, bool EnableAnsiColor)
        {
            INK_RETURN_IF(!EnableAnsiColor, std::string(Label));
            std::string Output;
            Output.reserve(Color.size() + Label.size() + AnsiReset.size());
            Output.append(Color);
            Output.append(Label);
            Output.append(AnsiReset);
            return Output;
        }

        void appendSourcePreview(std::string& Output, const ResolvedLocation& Location, std::string_view CaretColor, bool EnableAnsiColor)
        {
            const auto& Source = *Location.Source;
            const auto& Text = Source.text();
            const auto& LineStarts = Source.lineStarts();
            const std::size_t Begin = Location.Span.getBegin().getByteOffset();
            const std::size_t End = Location.Span.getEnd().getByteOffset();
            const std::size_t LastLine = Begin == End ? Location.Line : Source.lineNumber(End - 1);
            const std::size_t NumberWidth = std::to_string(LastLine).size();
            for (std::size_t Line = Location.Line; Line <= LastLine; ++Line)
            {
                const std::size_t LineBegin = LineStarts[Line - 1];
                std::size_t LineEnd = Line < LineStarts.size() ? LineStarts[Line] : Text.size();
                while (LineEnd > LineBegin && (Text[LineEnd - 1] == '\r' || Text[LineEnd - 1] == '\n'))
                {
                    --LineEnd;
                }
                const std::size_t HighlightBegin = std::clamp(Begin, LineBegin, LineEnd);
                const std::size_t HighlightEnd = std::clamp(End, HighlightBegin, LineEnd);
                std::string Preview;
                std::size_t MarkerBegin = 0;
                std::size_t MarkerEnd = 0;
                for (std::size_t Offset = LineBegin; Offset <= LineEnd; ++Offset)
                {
                    if (Offset == HighlightBegin)
                    {
                        MarkerBegin = Preview.size();
                    }
                    if (Offset == HighlightEnd)
                    {
                        MarkerEnd = Preview.size();
                    }
                    if (Offset == LineEnd)
                    {
                        break;
                    }
                    const auto Byte = static_cast<unsigned char>(Text[Offset]);
                    if (Byte == '\t')
                    {
                        constexpr std::size_t TabWidth = 8U;
                        Preview.append(TabWidth - Preview.size() % TabWidth, ' ');
                    }
                    else if (isPrintableAscii(Byte))
                    {
                        Preview.push_back(static_cast<char>(Byte));
                    }
                    else
                    {
                        Preview.append("\\x");
                        Preview.push_back(UpperHexDigits[(Byte >> 4U) & 0x0FU]);
                        Preview.push_back(UpperHexDigits[Byte & 0x0FU]);
                    }
                }
                const std::string Number = std::to_string(Line);
                Output.push_back(' ');
                Output.append(NumberWidth - Number.size(), ' ');
                Output.append(Number);
                Output.append(" | ");
                Output.append(Preview);
                Output.push_back('\n');
                Output.push_back(' ');
                Output.append(NumberWidth, ' ');
                Output.append(" | ");
                Output.append(MarkerBegin, ' ');
                std::string Marker(1U, '^');
                if (MarkerEnd > MarkerBegin + 1U)
                {
                    Marker.append(MarkerEnd - MarkerBegin - 1U, '~');
                }
                Output.append(formatColoredLabel(Marker, CaretColor, EnableAnsiColor));
                Output.push_back('\n');
            }
        }

        // Keep paths and messages printable without allowing external input to inject terminal controls.
        void appendTextField(std::string& Output, std::string_view Text)
        {
            for (std::size_t Offset = 0; Offset < Text.size();)
            {
                const auto Scalar = decodeUtf8(Text, Offset);
                if (Scalar.Valid && (isPrintableAscii(Scalar.Value) || Scalar.Value > 0x9F))
                {
                    Output.append(Text.substr(Offset, Scalar.Length));
                }
                else
                {
                    for (const char Byte : Text.substr(Offset, Scalar.Length))
                    {
                        Output += fmt::format("\\x{:02X}", static_cast<unsigned char>(Byte));
                    }
                }
                Offset += Scalar.Length;
            }
        }

        void appendTextLocation(std::string& Output, const ResolvedLocation& Location, std::string_view Label, std::string_view Color, bool EnableAnsiColor, std::string_view Message, bool IncludePreview)
        {
            if (Location.Source)
            {
                appendTextField(Output, Location.file());
                if (Location.Line != 0)
                {
                    Output += fmt::format(":{}:{}", Location.Line, Location.byteColumn());
                }
                Output += ": ";
            }
            Output += formatColoredLabel(Label, Color, EnableAnsiColor);
            Output += ": ";
            appendTextField(Output, Message);
            Output.push_back('\n');
            if (IncludePreview && Location.Line != 0 && Location.Source->hasSourceText())
            {
                appendSourcePreview(Output, Location, Color, EnableAnsiColor);
            }
        }

        void appendJsonLocation(std::string& Output, const ResolvedLocation& Location)
        {
            if (!Location.Source && !Location.Span.isValid())
            {
                Output += "null";
                return;
            }
            Output += "{\"file\":";
            Output += quoteJsonString(Location.file());
            if (Location.Line != 0)
            {
                Output += fmt::format(",\"line\":{},\"column\":{}", Location.Line, Location.byteColumn());
            }
            if (Location.Span.isValid())
            {
                Output += fmt::format(",\"byteBegin\":{},\"byteEnd\":{}", Location.Span.getBegin().getByteOffset(), Location.Span.getEnd().getByteOffset());
            }
            Output.push_back('}');
        }

        std::string artifactUri(std::string_view Path)
        {
            return filePathToUri(Path);
        }

        std::optional<std::size_t> codePointColumn(const SourceBuffer& Source, std::size_t Line, std::size_t Offset)
        {
            const std::string_view Text = Source.text();
            INK_RETURN_IF(Offset > 0 && Offset < Text.size() && Text[Offset - 1] == '\r' && Text[Offset] == '\n', std::nullopt);
            const auto Prefix = Text.substr(0, Offset);
            std::size_t Column = 1;
            for (std::size_t Cursor = Source.lineStarts()[Line - 1]; Cursor < Offset; ++Column)
            {
                const auto Scalar = decodeUtf8(Prefix, Cursor);
                INK_RETURN_IF(!Scalar.Valid, std::nullopt);
                Cursor += Scalar.Length;
            }
            return Column;
        }

        void appendSarifPhysicalLocation(std::string& Output, const ResolvedLocation& Location)
        {
            Output += "{\"artifactLocation\":{\"uri\":";
            Output += quoteJsonString(artifactUri(Location.file()));
            Output.push_back('}');
            if (Location.Line != 0)
            {
                const auto Begin = Location.Span.getBegin().getByteOffset();
                const auto End = Location.Span.getEnd().getByteOffset();
                Output += fmt::format(",\"region\":{{\"byteOffset\":{},\"byteLength\":{}", Begin, End - Begin);
                // SARIF defaults incomplete text coordinates to a whole line. Emit the
                // complete half-open range only when both code-point columns are known.
                const auto& Source = *Location.Source;
                if (Source.hasSourceText())
                {
                    const auto EndLine = Source.lineNumber(End);
                    const auto StartColumn = codePointColumn(Source, Location.Line, Begin);
                    const auto EndColumn = codePointColumn(Source, EndLine, End);
                    if (StartColumn && EndColumn)
                    {
                        Output += fmt::format(",\"startLine\":{},\"startColumn\":{},\"endLine\":{},\"endColumn\":{}", Location.Line, *StartColumn, EndLine, *EndColumn);
                    }
                }
                Output.push_back('}');
            }
            Output.push_back('}');
        }
    } // namespace

    StructuredDiagnosticFormatter::StructuredDiagnosticFormatter(const SourceManager& Sources, DiagnosticOutputStyle Style, bool EnableAnsiColor)
        : Sources(Sources),
          Style(Style),
          EnableAnsiColor(EnableAnsiColor)
    {
    }

    std::string StructuredDiagnosticFormatter::formatDiagnostic(const Diagnostic& Entry) const
    {
        if (Style == DiagnosticOutputStyle::Sarif210)
        {
            const std::span<const Diagnostic> Single(&Entry, 1U);
            return formatSarifLog(Single, "ink", "", false);
        }

        const auto Formatted = formatDiagnosticMessage(Entry);
        const auto PrimaryLoc = resolveLocation(Sources.findSource(Entry.Source), Entry.Span);
        std::string Output;
        if (Style == DiagnosticOutputStyle::Human || Style == DiagnosticOutputStyle::Short)
        {
            const bool IncludePreview = Style == DiagnosticOutputStyle::Human;
            const bool IsIce = Entry.classification() == DiagnosticClass::InternalCompilerError;
            const char* SeverityName = IsIce ? diagnosticClassName(DiagnosticClass::InternalCompilerError) : diagnosticSeverityName(Formatted.Severity);
            const auto Label = fmt::format("{}[{}]", SeverityName, Entry.code());
            appendTextLocation(Output, PrimaryLoc, Label, severityColor(Formatted.Severity), EnableAnsiColor, Formatted.Message, IncludePreview);
            for (const auto& Note : Formatted.Notes)
            {
                appendTextLocation(Output, resolveNote(Sources, PrimaryLoc, Note), "note", AnsiBoldCyan, EnableAnsiColor, Note.Message, IncludePreview);
            }
            return Output;
        }

        Output += "{\"kind\":\"diagnostic\",\"code\":";
        Output += quoteJsonString(Entry.code());
        Output += ",\"severity\":";
        Output += quoteJsonString(diagnosticSeverityName(Formatted.Severity));
        Output += ",\"classification\":";
        Output += quoteJsonString(diagnosticClassName(Entry.classification()));
        Output += ",\"message\":";
        Output += quoteJsonString(Formatted.Message);
        Output += ",\"location\":";
        appendJsonLocation(Output, PrimaryLoc);
        Output += ",\"notes\":[";
        for (std::size_t Index = 0; Index < Formatted.Notes.size(); ++Index)
        {
            if (Index > 0)
            {
                Output.push_back(',');
            }
            const FormattedDiagnosticNote& Note = Formatted.Notes[Index];
            Output += "{\"message\":";
            Output += quoteJsonString(Note.Message);
            Output += ",\"location\":";
            appendJsonLocation(Output, resolveNote(Sources, PrimaryLoc, Note));
            Output.push_back('}');
        }
        Output += "]}";
        return Output;
    }

    std::string StructuredDiagnosticFormatter::formatSarifLog(std::span<const Diagnostic> Entries, std::string_view ToolName, std::string_view ToolVersion, bool Cancelled) const
    {
        std::string Output;
        Output += "{\"$schema\":\"https://json.schemastore.org/sarif-2.1.0.json\",\"version\":\"2.1.0\",\"runs\":[{\"tool\":{\"driver\":{\"name\":";
        Output += quoteJsonString(ToolName);
        Output += ",\"version\":";
        Output += quoteJsonString(ToolVersion);
        Output += "}},\"columnKind\":\"unicodeCodePoints\",\"newlineSequences\":[\"\\r\\n\",\"\\r\",\"\\n\"],\"properties\":{\"cancelled\":";
        Output += Cancelled ? "true" : "false";
        Output += ",\"complete\":";
        Output += Cancelled ? "false" : "true";
        Output += "},\"results\":[";

        for (std::size_t Index = 0; Index < Entries.size(); ++Index)
        {
            if (Index > 0)
            {
                Output.push_back(',');
            }
            const Diagnostic& Entry = Entries[Index];
            const FormattedDiagnostic Formatted = formatDiagnosticMessage(Entry);
            const auto PrimaryLoc = resolveLocation(Sources.findSource(Entry.Source), Entry.Span);

            Output += "{\"ruleId\":";
            Output += quoteJsonString(Entry.code());
            Output += ",\"level\":";
            Output += quoteJsonString(Formatted.Severity == DiagnosticSeverity::Unknown ? "note" : diagnosticSeverityName(Formatted.Severity));
            Output += ",\"message\":{\"text\":";
            Output += quoteJsonString(Formatted.Message);
            Output.push_back('}');

            if (PrimaryLoc.Source && !PrimaryLoc.file().empty())
            {
                Output += ",\"locations\":[{\"physicalLocation\":";
                appendSarifPhysicalLocation(Output, PrimaryLoc);
                Output += "}]";
            }

            if (!Formatted.Notes.empty())
            {
                Output += ",\"relatedLocations\":[";
                for (std::size_t NoteIndex = 0; NoteIndex < Formatted.Notes.size(); ++NoteIndex)
                {
                    if (NoteIndex > 0)
                    {
                        Output.push_back(',');
                    }
                    const FormattedDiagnosticNote& Note = Formatted.Notes[NoteIndex];
                    const auto NoteLoc = resolveNote(Sources, PrimaryLoc, Note);
                    Output += fmt::format("{{\"id\":{},\"message\":{{\"text\":", NoteIndex + 1U);
                    Output += quoteJsonString(Note.Message);
                    Output.push_back('}');
                    if (NoteLoc.Source && !NoteLoc.file().empty())
                    {
                        Output += ",\"physicalLocation\":";
                        appendSarifPhysicalLocation(Output, NoteLoc);
                    }
                    Output.push_back('}');
                }
                Output.push_back(']');
            }
            Output.push_back('}');
        }

        Output += "]}]}";
        return Output;
    }

    void importDiagnosticsFromSourceManager(SourceManager& Dest, const SourceManager& Src, std::span<const Diagnostic> Entries, std::vector<Diagnostic>& Out)
    {
        if (&Dest == &Src)
        {
            Out.insert(Out.end(), Entries.begin(), Entries.end());
            return;
        }
        std::unordered_map<std::uint64_t, SourceId> Remap;
        const auto MapSource = [&](SourceId Id) -> SourceId
        {
            if (!Id.valid())
            {
                return {};
            }
            if (const auto Found = Remap.find(Id.value()); Found != Remap.end())
            {
                return Found->second;
            }
            const auto Buf = Src.findSource(Id);
            if (!Buf)
            {
                Remap.emplace(Id.value(), SourceId{});
                return {};
            }
            SourceId Mapped{};
            if (Buf->hasSourceText())
            {
                if (auto Added = Dest.tryAddSource(Buf->name(), Buf->text()); Added.has_value())
                {
                    Mapped = *Added;
                }
            }
            else if (auto Added = Dest.addSourcelessLineTableBuffer(Buf->name(), Buf->byteLength(), Buf->lineStarts()); Added.has_value())
            {
                Mapped = *Added;
            }
            Remap.emplace(Id.value(), Mapped);
            return Mapped;
        };

        Out.reserve(Out.size() + Entries.size());
        for (Diagnostic Copy : Entries)
        {
            Copy.Source = MapSource(Copy.Source);
            for (auto& Rel : Copy.Related)
            {
                Rel.Source = MapSource(Rel.Source);
            }
            Out.push_back(std::move(Copy));
        }
    }

    std::vector<std::string> StructuredDiagnosticFormatter::formatBatch(std::span<const Diagnostic> Entries, std::string_view ToolName, std::string_view ToolVersion, bool Cancelled, bool SuppressSarif) const
    {
        std::vector<std::string> Records;
        auto PushTrimmed = [&Records](std::string Text)
        {
            if (Text.ends_with('\n'))
            {
                Text.pop_back();
            }
            Records.push_back(std::move(Text));
        };
        if (Style == DiagnosticOutputStyle::Sarif210)
        {
            if (!SuppressSarif)
            {
                PushTrimmed(formatSarifLog(Entries, ToolName, ToolVersion, Cancelled));
            }
            return Records;
        }
        Records.reserve(Entries.size() + 1U);
        for (const auto& Entry : Entries)
        {
            PushTrimmed(formatDiagnostic(Entry));
        }
        if (Style == DiagnosticOutputStyle::Human && !ToolName.empty())
        {
            const bool HasCliUsageError = std::ranges::any_of(Entries, [](const Diagnostic& Entry)
                                                              {
                                                                  return Entry.Kind == DiagnosticKind::DriverInvalidArgument || Entry.Kind == DiagnosticKind::DriverMissingInput;
                                                              });
            if (HasCliUsageError)
            {
                std::string Hint = formatColoredLabel("note", AnsiBoldCyan, EnableAnsiColor);
                Hint += ": run '";
                appendTextField(Hint, ToolName);
                Hint += " --help' for usage";
                Records.push_back(std::move(Hint));
            }
        }
        if (Cancelled && Style == DiagnosticOutputStyle::JsonLines)
        {
            PushTrimmed(formatJsonCancellationSummary());
        }
        return Records;
    }

    std::string StructuredDiagnosticFormatter::formatJsonCancellationSummary()
    {
        return "{\"kind\":\"summary\",\"cancelled\":true,\"complete\":false}";
    }

    std::string StructuredDiagnosticFormatter::formatSourcelessICE(const Diagnostic& Entry)
    {
        const FormattedDiagnostic Formatted = formatDiagnosticMessage(Entry);
        std::string Output = fmt::format("internal compiler error[{}]: ", Entry.code());
        appendTextField(Output, Formatted.Message);
        for (const FormattedDiagnosticNote& Note : Formatted.Notes)
        {
            Output += "\nnote: ";
            appendTextField(Output, Note.Message);
        }
        return Output;
    }
} // namespace ink::core
