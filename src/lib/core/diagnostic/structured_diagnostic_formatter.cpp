#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"

#include <spdlog/fmt/fmt.h>

#include <algorithm>
#include <cstddef>
#include <optional>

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
                std::string File;
                bool HasCoordinates = false;
                std::size_t Line = 0;
                std::size_t Column = 0;
                bool HasByteSpan = false;
                std::size_t ByteBegin = 0;
                std::size_t ByteEnd = 0;
        };

        ResolvedLocation resolveLocation(const SourceBuffer* Source, SourceRange Span)
        {
            ResolvedLocation Location;
            Location.File = Source ? Source->name() : "<unknown>";
            if (Span.isValid())
            {
                Location.HasByteSpan = true;
                Location.ByteBegin = Span.getBegin().getByteOffset();
                Location.ByteEnd = Span.getEnd().getByteOffset();
                if (Source && Location.ByteEnd <= Source->byteLength() && !Source->lineStarts().empty())
                {
                    Location.HasCoordinates = true;
                    Location.Line = Source->lineNumber(Location.ByteBegin);
                    Location.Column = Location.ByteBegin - Source->lineStarts()[Location.Line - 1] + 1;
                }
            }
            return Location;
        }

        std::string escapeJsonString(std::string_view Text)
        {
            std::string Output;
            Output.reserve(Text.size() + 2U);
            Output.push_back('"');
            for (const unsigned char Ch : Text)
            {
                switch (Ch)
                {
                case '"':
                    Output += "\\\"";
                    break;
                case '\\':
                    Output += "\\\\";
                    break;
                case '\b':
                    Output += "\\b";
                    break;
                case '\f':
                    Output += "\\f";
                    break;
                case '\n':
                    Output += "\\n";
                    break;
                case '\r':
                    Output += "\\r";
                    break;
                case '\t':
                    Output += "\\t";
                    break;
                default:
                    if (Ch < 0x20U)
                    {
                        Output += fmt::format("\\u{:04X}", static_cast<unsigned int>(Ch));
                    }
                    else
                    {
                        Output.push_back(static_cast<char>(Ch));
                    }
                    break;
                }
            }
            Output.push_back('"');
            return Output;
        }

        std::string_view severityColor(DiagnosticSeverity Severity, bool IsIce) noexcept
        {
            if (IsIce || Severity == DiagnosticSeverity::Error)
            {
                return AnsiBoldRed;
            }
            if (Severity == DiagnosticSeverity::Warning)
            {
                return AnsiBoldYellow;
            }
            return AnsiBoldCyan;
        }

        std::string_view sarifLevel(const Diagnostic& Entry) noexcept
        {
            if (Entry.classification() == DiagnosticClass::InternalCompilerError)
            {
                return "error";
            }
            switch (Entry.effectiveSeverity())
            {
            case DiagnosticSeverity::Error:
                return "error";
            case DiagnosticSeverity::Warning:
                return "warning";
            case DiagnosticSeverity::Note:
            case DiagnosticSeverity::Unknown:
                return "note";
            }
            return "note";
        }

        std::string formatColoredLabel(std::string_view Label, std::string_view Color, bool EnableAnsiColor)
        {
            if (!EnableAnsiColor)
            {
                return std::string(Label);
            }
            std::string Output;
            Output.reserve(Color.size() + Label.size() + AnsiReset.size());
            Output.append(Color);
            Output.append(Label);
            Output.append(AnsiReset);
            return Output;
        }

        void appendSourcePreview(std::string& Output, const SourceBuffer& Source, SourceRange Span)
        {
            const auto& Text = Source.text();
            const auto& LineStarts = Source.lineStarts();
            const std::size_t Begin = Span.getBegin().getByteOffset();
            const std::size_t End = Span.getEnd().getByteOffset();
            const std::size_t FirstLine = Source.lineNumber(Begin);
            const std::size_t LastLine = Source.lineNumber(End == Begin ? End : End - 1);
            const std::size_t NumberWidth = std::to_string(LastLine).size();
            for (std::size_t Line = FirstLine; Line <= LastLine; ++Line)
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
                        Preview.append(8 - Preview.size() % 8, ' ');
                    }
                    else if (Byte >= 0x20 && Byte < 0x7f)
                    {
                        Preview.push_back(static_cast<char>(Byte));
                    }
                    else
                    {
                        Preview += fmt::format("\\x{:02X}", Byte);
                    }
                }
                const std::string Number = std::to_string(Line);
                Output += fmt::format(" {}{} | {}\n", std::string(NumberWidth - Number.size(), ' '), Number, Preview);
                Output += fmt::format(" {} | {}^{}\n", std::string(NumberWidth, ' '), std::string(MarkerBegin, ' '), std::string(MarkerEnd > MarkerBegin ? MarkerEnd - MarkerBegin - 1 : 0, '~'));
            }
        }

        void appendJsonLocation(std::string& Output, const ResolvedLocation& Location, bool HasSource)
        {
            if (!HasSource && !Location.HasByteSpan)
            {
                Output += "null";
                return;
            }
            Output += "{\"file\":";
            Output += escapeJsonString(Location.File);
            if (Location.HasCoordinates)
            {
                Output += fmt::format(",\"line\":{},\"column\":{}", Location.Line, Location.Column);
            }
            if (Location.HasByteSpan)
            {
                Output += fmt::format(",\"byteBegin\":{},\"byteEnd\":{}", Location.ByteBegin, Location.ByteEnd);
            }
            Output.push_back('}');
        }

        void appendSarifPhysicalLocation(std::string& Output, const ResolvedLocation& Location)
        {
            Output += "{\"artifactLocation\":{\"uri\":";
            Output += escapeJsonString(Location.File);
            Output.push_back('}');
            if (Location.HasCoordinates || Location.HasByteSpan)
            {
                Output += ",\"region\":{";
                bool FirstField = true;
                if (Location.HasCoordinates)
                {
                    Output += fmt::format("\"startLine\":{},\"startColumn\":{}", Location.Line, Location.Column);
                    FirstField = false;
                }
                if (Location.HasByteSpan)
                {
                    if (!FirstField)
                    {
                        Output.push_back(',');
                    }
                    Output += fmt::format("\"byteOffset\":{},\"byteLength\":{}", Location.ByteBegin, Location.ByteEnd - Location.ByteBegin);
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

        const DiagnosticFormatter BaseFormatter;
        const FormattedDiagnostic Formatted = BaseFormatter.format(Entry);
        const auto PrimarySource = Sources.findSource(Entry.Source);
        const bool IsIce = Entry.classification() == DiagnosticClass::InternalCompilerError;
        const char* SeverityName = IsIce ? diagnosticClassName(DiagnosticClass::InternalCompilerError) : diagnosticSeverityName(Formatted.Severity);

        if (Style == DiagnosticOutputStyle::Human)
        {
            if (!EnableAnsiColor)
            {
                return BaseFormatter.format(Entry, Sources);
            }
            std::string Output;
            const ResolvedLocation PrimaryLoc = resolveLocation(PrimarySource.get(), Entry.Span);
            Output += PrimaryLoc.File;
            if (PrimaryLoc.HasCoordinates)
            {
                Output += fmt::format(":{}:{}", PrimaryLoc.Line, PrimaryLoc.Column);
            }
            const std::string Label = fmt::format("{}[{}]", SeverityName, Entry.code());
            Output += fmt::format(": {}: {}", formatColoredLabel(Label, severityColor(Formatted.Severity, IsIce), true), Formatted.Message);
            if (PrimaryLoc.HasByteSpan)
            {
                Output += fmt::format(" [bytes {}, {})", PrimaryLoc.ByteBegin, PrimaryLoc.ByteEnd);
            }
            Output.push_back('\n');
            if (PrimaryLoc.HasCoordinates && PrimarySource && PrimarySource->hasSourceText())
            {
                appendSourcePreview(Output, *PrimarySource, Entry.Span);
            }
            for (const FormattedDiagnosticNote& Note : Formatted.Notes)
            {
                const auto NoteSource = Note.Source.valid() ? Sources.findSource(Note.Source) : PrimarySource;
                const SourceRange NoteSpan = Note.Span.value_or(SourceRange{});
                const ResolvedLocation NoteLoc = resolveLocation(NoteSource.get(), NoteSpan);
                Output += NoteLoc.File;
                if (NoteLoc.HasCoordinates)
                {
                    Output += fmt::format(":{}:{}", NoteLoc.Line, NoteLoc.Column);
                }
                Output += fmt::format(": {}: {}", formatColoredLabel("note", AnsiBoldCyan, true), Note.Message);
                if (NoteLoc.HasByteSpan)
                {
                    Output += fmt::format(" [bytes {}, {})", NoteLoc.ByteBegin, NoteLoc.ByteEnd);
                }
                Output.push_back('\n');
                if (NoteLoc.HasCoordinates && NoteSource && NoteSource->hasSourceText())
                {
                    appendSourcePreview(Output, *NoteSource, NoteSpan);
                }
            }
            return Output;
        }

        if (Style == DiagnosticOutputStyle::Short)
        {
            std::string Output;
            const ResolvedLocation PrimaryLoc = resolveLocation(PrimarySource.get(), Entry.Span);
            Output += PrimaryLoc.File;
            if (PrimaryLoc.HasCoordinates)
            {
                Output += fmt::format(":{}:{}", PrimaryLoc.Line, PrimaryLoc.Column);
            }
            const std::string Label = fmt::format("{}[{}]", SeverityName, Entry.code());
            Output += fmt::format(": {}: {}\n", formatColoredLabel(Label, severityColor(Formatted.Severity, IsIce), EnableAnsiColor), Formatted.Message);
            for (const FormattedDiagnosticNote& Note : Formatted.Notes)
            {
                const auto NoteSource = Note.Source.valid() ? Sources.findSource(Note.Source) : PrimarySource;
                const ResolvedLocation NoteLoc = resolveLocation(NoteSource.get(), Note.Span.value_or(SourceRange{}));
                Output += NoteLoc.File;
                if (NoteLoc.HasCoordinates)
                {
                    Output += fmt::format(":{}:{}", NoteLoc.Line, NoteLoc.Column);
                }
                Output += fmt::format(": {}: {}\n", formatColoredLabel("note", AnsiBoldCyan, EnableAnsiColor), Note.Message);
            }
            return Output;
        }

        // DiagnosticOutputStyle::JsonLines (structured output never emits ANSI colors)
        const ResolvedLocation PrimaryLoc = resolveLocation(PrimarySource.get(), Entry.Span);
        std::string Output;
        Output += "{\"kind\":\"diagnostic\",\"code\":";
        Output += escapeJsonString(Entry.code());
        Output += ",\"severity\":";
        Output += escapeJsonString(diagnosticSeverityName(Formatted.Severity));
        Output += ",\"classification\":";
        Output += escapeJsonString(diagnosticClassName(Entry.classification()));
        Output += ",\"message\":";
        Output += escapeJsonString(Formatted.Message);
        Output += ",\"location\":";
        appendJsonLocation(Output, PrimaryLoc, PrimarySource != nullptr);
        Output += ",\"notes\":[";
        for (std::size_t Index = 0; Index < Formatted.Notes.size(); ++Index)
        {
            if (Index > 0)
            {
                Output.push_back(',');
            }
            const FormattedDiagnosticNote& Note = Formatted.Notes[Index];
            const auto NoteSource = Note.Source.valid() ? Sources.findSource(Note.Source) : PrimarySource;
            const ResolvedLocation NoteLoc = resolveLocation(NoteSource.get(), Note.Span.value_or(SourceRange{}));
            Output += "{\"message\":";
            Output += escapeJsonString(Note.Message);
            Output += ",\"location\":";
            appendJsonLocation(Output, NoteLoc, NoteSource != nullptr);
            Output.push_back('}');
        }
        Output += "]}";
        return Output;
    }

    std::string StructuredDiagnosticFormatter::formatSarifLog(std::span<const Diagnostic> Entries, std::string_view ToolName, std::string_view ToolVersion, bool Cancelled) const
    {
        const DiagnosticFormatter BaseFormatter;
        std::string Output;
        Output += "{\"$schema\":\"https://json.schemastore.org/sarif-2.1.0.json\",\"version\":\"2.1.0\",\"runs\":[{\"tool\":{\"driver\":{\"name\":";
        Output += escapeJsonString(ToolName);
        Output += ",\"version\":";
        Output += escapeJsonString(ToolVersion);
        Output += "}},\"properties\":{\"cancelled\":";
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
            const FormattedDiagnostic Formatted = BaseFormatter.format(Entry);
            const auto PrimarySource = Sources.findSource(Entry.Source);
            const ResolvedLocation PrimaryLoc = resolveLocation(PrimarySource.get(), Entry.Span);

            Output += "{\"ruleId\":";
            Output += escapeJsonString(Entry.code());
            Output += ",\"level\":";
            Output += escapeJsonString(sarifLevel(Entry));
            Output += ",\"message\":{\"text\":";
            Output += escapeJsonString(Formatted.Message);
            Output.push_back('}');

            if (PrimarySource != nullptr || PrimaryLoc.HasByteSpan)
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
                    const auto NoteSource = Note.Source.valid() ? Sources.findSource(Note.Source) : PrimarySource;
                    const ResolvedLocation NoteLoc = resolveLocation(NoteSource.get(), Note.Span.value_or(SourceRange{}));
                    Output += fmt::format("{{\"id\":{},\"message\":{{\"text\":", NoteIndex + 1U);
                    Output += escapeJsonString(Note.Message);
                    Output.push_back('}');
                    if (NoteSource != nullptr || NoteLoc.HasByteSpan)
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

    std::string StructuredDiagnosticFormatter::formatJsonCancellationSummary() const
    {
        return "{\"kind\":\"summary\",\"cancelled\":true,\"complete\":false}";
    }
} // namespace ink::core
