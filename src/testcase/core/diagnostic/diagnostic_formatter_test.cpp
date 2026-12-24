#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>

namespace ink::core::test
{
    namespace
    {
        std::string formatHuman(const Diagnostic& Entry, const SourceManager& Sources)
        {
            return StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Human, false).formatDiagnostic(Entry);
        }
    } // namespace

    // Source identity, one-based byte coordinates and half-open offsets describe the diagnostic's registered file.
    TEST(DiagnosticFormatterTest, RendersRegisteredSourceAndByteRange)
    {
        SourceManager Sources;
        ASSERT_TRUE(Sources.tryAddSource("unrelated.ink", "not the diagnostic source").has_value());
        const auto SourceResult = Sources.tryAddSource("actual.ink", "first\nalpha beta\n");
        ASSERT_TRUE(SourceResult.has_value());
        const SourceId Source = *SourceResult;
        auto Entry = makeDiagnostic<DiagnosticKind::PreprocessorInvalidCondition>(SourceRange::fromByteOffsets(8, 11), "expected ';'");
        Entry.Source = Source;

        const std::string Text = formatHuman(Entry, Sources);
        EXPECT_NE(Text.find("actual.ink:2:3: error[INK-PP0004]: invalid preprocessor condition: expected ';'"), std::string::npos);
        EXPECT_NE(Text.find("[bytes 8, 11)"), std::string::npos);
        EXPECT_NE(Text.find("2 | alpha beta"), std::string::npos);
        EXPECT_NE(Text.find("^~~"), std::string::npos);
        EXPECT_EQ(Text.find("unrelated.ink"), std::string::npos);
        EXPECT_EQ(Text.find("1 | first"), std::string::npos);
    }

    // LF, CRLF and CR each advance one source line without leaking carriage returns into rendered excerpts.
    TEST(DiagnosticFormatterTest, RecognizesAllSupportedLineEndings)
    {
        constexpr std::array<std::string_view, 3> Endings = {"\n", "\r\n", "\r"};
        for (const std::string_view Ending : Endings)
        {
            SCOPED_TRACE(std::string(Ending));
            SourceManager Sources;
            const std::string SourceText = "before" + std::string(Ending) + "target" + std::string(Ending) + "after";
            const auto SourceResult = Sources.tryAddSource("lines.ink", SourceText);
            ASSERT_TRUE(SourceResult.has_value());
            const SourceId Source = *SourceResult;
            const std::size_t Begin = 6 + Ending.size();
            auto Entry = makeDiagnostic<DiagnosticKind::InvalidCharacter>(SourceRange::fromByteOffsets(Begin, Begin + 3));
            Entry.Source = Source;

            const std::string Text = formatHuman(Entry, Sources);
            EXPECT_NE(Text.find("lines.ink:2:1:"), std::string::npos);
            EXPECT_NE(Text.find("2 | target"), std::string::npos);
            EXPECT_NE(Text.find("^~~"), std::string::npos);
            EXPECT_EQ(Text.find("3 | after"), std::string::npos);
            EXPECT_EQ(Text.find('\r'), std::string::npos);
        }
    }

    // A multiline range includes its partially covered last line but excludes a line beginning exactly at End.
    TEST(DiagnosticFormatterTest, RendersOnlyLinesCoveredByHalfOpenRange)
    {
        SourceManager Sources;
        const auto SourceResult = Sources.tryAddSource("range.ink", "abc\nmiddle\nlast\nuntouched");
        ASSERT_TRUE(SourceResult.has_value());
        const SourceId Source = *SourceResult;
        auto Entry = makeDiagnostic<DiagnosticKind::InvalidCharacter>(SourceRange::fromByteOffsets(1, 14));
        Entry.Source = Source;

        const std::string AcrossLines = formatHuman(Entry, Sources);
        EXPECT_NE(AcrossLines.find("range.ink:1:2:"), std::string::npos);
        EXPECT_NE(AcrossLines.find("1 | abc"), std::string::npos);
        EXPECT_NE(AcrossLines.find("2 | middle"), std::string::npos);
        EXPECT_NE(AcrossLines.find("3 | last"), std::string::npos);
        EXPECT_EQ(AcrossLines.find("4 | untouched"), std::string::npos);

        Entry.Span = SourceRange::fromByteOffsets(1, 11);
        const std::string AtLineBoundary = formatHuman(Entry, Sources);
        EXPECT_NE(AtLineBoundary.find("[bytes 1, 11)"), std::string::npos);
        EXPECT_NE(AtLineBoundary.find("2 | middle"), std::string::npos);
        EXPECT_EQ(AtLineBoundary.find("3 | last"), std::string::npos);
    }

    // Insertion points at an empty file, an ordinary EOF and the empty line after a final newline retain a caret.
    TEST(DiagnosticFormatterTest, RendersPointAndEofLocations)
    {
        struct Case
        {
                std::string_view Source;
                std::string_view Location;
        };
        constexpr Case Cases[] = {
            {"", "point.ink:1:1:"},
            {"abc", "point.ink:1:4:"},
            {"abc\n", "point.ink:2:1:"},
        };
        for (const Case& Value : Cases)
        {
            SCOPED_TRACE(std::string(Value.Location));
            SourceManager Sources;
            const auto SourceResult = Sources.tryAddSource("point.ink", std::string(Value.Source));
            ASSERT_TRUE(SourceResult.has_value());
            const SourceId Source = *SourceResult;
            auto Entry = makeDiagnostic<DiagnosticKind::PreprocessorInvalidCondition>(SourceRange::fromByteOffsets(Value.Source.size(), Value.Source.size()), "unexpected EOF");
            Entry.Source = Source;

            const std::string Text = formatHuman(Entry, Sources);
            EXPECT_NE(Text.find(Value.Location), std::string::npos);
            EXPECT_NE(Text.find('^'), std::string::npos);
            EXPECT_EQ(Text.find('~'), std::string::npos);
        }
    }

    // A missing or unknown source preserves byte offsets without fabricating a filename, line or excerpt.
    TEST(DiagnosticFormatterTest, MissingSourceKeepsBytesWithoutCoordinates)
    {
        SourceManager Sources;
        ASSERT_TRUE(Sources.tryAddSource("unrelated.ink", "abcdef").has_value());
        const SourceId MissingSources[] = {SourceId{}, SourceId(std::numeric_limits<std::uint64_t>::max())};
        for (const SourceId Source : MissingSources)
        {
            auto Entry = makeDiagnostic<DiagnosticKind::PreprocessorInvalidCondition>(SourceRange::fromByteOffsets(2, 5), "unexpected token");
            Entry.Source = Source;

            const std::string Text = formatHuman(Entry, Sources);
            EXPECT_NE(Text.find("<unknown>: error[INK-PP0004]: invalid preprocessor condition: unexpected token"), std::string::npos);
            EXPECT_NE(Text.find("[bytes 2, 5)"), std::string::npos);
            EXPECT_EQ(Text.find("<unknown>:1:"), std::string::npos);
            EXPECT_EQ(Text.find("unrelated.ink"), std::string::npos);
            EXPECT_EQ(Text.find(" | "), std::string::npos);
        }
    }

    // Invalid, reversed and out-of-bounds ranges keep the diagnostic message without inventing valid coordinates.
    TEST(DiagnosticFormatterTest, RejectsUnusableRangesForSourceRendering)
    {
        SourceManager Sources;
        const auto SourceResult = Sources.tryAddSource("bounds.ink", "abc");
        ASSERT_TRUE(SourceResult.has_value());
        const SourceId Source = *SourceResult;
        const SourceRange Ranges[] = {
            {},
            SourceRange::fromByteOffsets(2, 1),
            SourceRange::fromByteOffsets(1, 9),
            SourceRange::fromByteOffsets(9, 9),
        };
        for (const SourceRange Span : Ranges)
        {
            auto Entry = makeDiagnostic<DiagnosticKind::PreprocessorInvalidCondition>(Span, "unexpected token");
            Entry.Source = Source;

            const std::string Text = formatHuman(Entry, Sources);
            EXPECT_NE(Text.find("bounds.ink: error[INK-PP0004]: invalid preprocessor condition: unexpected token"), std::string::npos);
            EXPECT_EQ(Text.find("bounds.ink:1:"), std::string::npos);
            EXPECT_EQ(Text.find(" | "), std::string::npos);
        }
    }

    // Tabs expand to eight-column stops while diagnostic coordinates continue to count original source bytes.
    TEST(DiagnosticFormatterTest, AlignsCaretAfterTabExpansion)
    {
        SourceManager Sources;
        const auto SourceResult = Sources.tryAddSource("tabs.ink", "a\tb");
        ASSERT_TRUE(SourceResult.has_value());
        const SourceId Source = *SourceResult;
        auto Entry = makeDiagnostic<DiagnosticKind::InvalidCharacter>(SourceRange::fromByteOffsets(2, 3));
        Entry.Source = Source;

        const std::string Text = formatHuman(Entry, Sources);
        EXPECT_NE(Text.find("tabs.ink:1:3:"), std::string::npos);
        EXPECT_NE(Text.find("1 | a       b"), std::string::npos);
        EXPECT_NE(Text.find("|         ^"), std::string::npos);
        EXPECT_EQ(Text.find('\t'), std::string::npos);
    }

    // Non-ASCII and invalid UTF-8 bytes are escaped individually and highlights use their expanded display widths.
    TEST(DiagnosticFormatterTest, EscapesUtf8BytesAndPreservesByteColumns)
    {
        SourceManager Sources;
        std::string SourceText = "a";
        SourceText.push_back(static_cast<char>(0xC3));
        SourceText.push_back(static_cast<char>(0xA9));
        SourceText.push_back(static_cast<char>(0xFF));
        SourceText.push_back('b');
        const auto SourceResult = Sources.tryAddSource("bytes.ink", SourceText);
        ASSERT_TRUE(SourceResult.has_value());
        const SourceId Source = *SourceResult;
        auto Entry = makeDiagnostic<DiagnosticKind::InvalidUtf8>(SourceRange::fromByteOffsets(3, 4));
        Entry.Source = Source;

        const std::string Text = formatHuman(Entry, Sources);
        EXPECT_NE(Text.find("bytes.ink:1:4:"), std::string::npos);
        EXPECT_NE(Text.find("[bytes 3, 4)"), std::string::npos);
        EXPECT_NE(Text.find("a\\xC3\\xA9\\xFFb"), std::string::npos);
        EXPECT_NE(Text.find("|          ^~~~"), std::string::npos);
        EXPECT_EQ(Text.find(static_cast<char>(0xC3)), std::string::npos);
        EXPECT_EQ(Text.find(static_cast<char>(0xFF)), std::string::npos);
    }

    // Related delimiter and preprocessor records become explanatory notes while retaining their original spans.
    TEST(DiagnosticFormatterTest, PreservesRelatedNotesAndTheirSourceLocations)
    {
        SourceManager Sources;
        const auto SourceResult = Sources.tryAddSource("notes.ink", "a (#if open\n!");
        ASSERT_TRUE(SourceResult.has_value());
        const SourceId Source = *SourceResult;
        const SourceRange DelimiterSpan = SourceRange::fromByteOffsets(2, 3);
        const SourceRange DirectiveSpan = SourceRange::fromByteOffsets(3, 6);
        auto Entry = makeDiagnosticBuilder<DiagnosticKind::ParserUnclosedDelimiter>(SourceRange::fromByteOffsets(12, 13), "')'").related(DiagnosticRelatedKind::UnmatchedOpeningDelimiter, DelimiterSpan).related(DiagnosticRelatedKind::UnclosedPreprocessorDirective, DirectiveSpan).build();
        Entry.Source = Source;

        const FormattedDiagnostic Formatted = formatDiagnosticMessage(Entry);
        ASSERT_EQ(Formatted.Notes.size(), 2U);
        EXPECT_EQ(Formatted.Notes[0].Span, DelimiterSpan);
        EXPECT_EQ(Formatted.Notes[1].Span, DirectiveSpan);
        EXPECT_FALSE(Formatted.Notes[0].Message.empty());
        EXPECT_FALSE(Formatted.Notes[1].Message.empty());
        EXPECT_NE(Formatted.Notes[0].Message, Formatted.Notes[1].Message);

        const std::string Text = formatHuman(Entry, Sources);
        EXPECT_NE(Text.find("notes.ink:2:1: error[INK-P0007]"), std::string::npos);
        EXPECT_NE(Text.find("notes.ink:1:3: note:"), std::string::npos);
        EXPECT_NE(Text.find("notes.ink:1:4: note:"), std::string::npos);
        EXPECT_NE(Text.find(Formatted.Notes[0].Message), std::string::npos);
        EXPECT_NE(Text.find(Formatted.Notes[1].Message), std::string::npos);
        EXPECT_NE(Text.find("[bytes 2, 3)"), std::string::npos);
        EXPECT_NE(Text.find("[bytes 3, 6)"), std::string::npos);
    }

    // Related information without a usable location remains visible without borrowing the primary diagnostic's span.
    TEST(DiagnosticFormatterTest, RendersRelatedNoteWithoutInventingItsLocation)
    {
        SourceManager Sources;
        const auto SourceResult = Sources.tryAddSource("notes.ink", "/*");
        ASSERT_TRUE(SourceResult.has_value());
        const SourceId Source = *SourceResult;
        auto Entry = makeDiagnosticBuilder<DiagnosticKind::UnterminatedBlockComment>(SourceRange::fromByteOffsets(0, 2)).related(DiagnosticRelatedKind::UnmatchedOpeningDelimiter, {}).build();
        Entry.Source = Source;

        const FormattedDiagnostic Formatted = formatDiagnosticMessage(Entry);
        ASSERT_EQ(Formatted.Notes.size(), 1U);
        EXPECT_TRUE(!Formatted.Notes[0].Span || Formatted.Notes[0].Span->isInvalid());
        EXPECT_FALSE(Formatted.Notes[0].Message.empty());
        const std::string Text = formatHuman(Entry, Sources);
        EXPECT_NE(Text.find(Formatted.Notes[0].Message), std::string::npos);
        EXPECT_EQ(Text.find("notes.ink:1:1: note:"), std::string::npos);
    }

    // An explicitly promoted diagnostic retains its effective ICE classification in the source-aware text overload.
    TEST(DiagnosticFormatterTest, RendersEffectiveInternalErrorClassification)
    {
        SourceManager Sources;
        auto Entry = makeDiagnosticBuilder<DiagnosticKind::PreprocessorInvalidCondition>(SourceRange::fromByteOffsets(0, 1), "unexpected token").promoteToICE().build();
        const auto Source = Sources.tryAddSource("ice.ink", "!");
        ASSERT_TRUE(Source.has_value());
        Entry.Source = *Source;

        const std::string Text = formatHuman(Entry, Sources);
        EXPECT_NE(Text.find("ice.ink:1:1: internal compiler error[INK-PP0004]: invalid preprocessor condition: unexpected token"), std::string::npos);
        EXPECT_NE(Text.find("1 | !"), std::string::npos);
        EXPECT_NE(Text.find('^'), std::string::npos);
    }

    // Cross-file related notes resolve against their own SourceId while omitting source preview for sourceless line-table buffers.
    TEST(DiagnosticFormatterTest, RendersCrossFileNotesAndSourcelessBuffers)
    {
        SourceManager Sources;
        const auto PrimaryFileResult = Sources.tryAddSource("app.ink", "var x: i32 = 1;\n");
        ASSERT_TRUE(PrimaryFileResult.has_value());
        const SourceId PrimaryFile = *PrimaryFileResult;
        const auto OtherFileResult = Sources.tryAddSource("defs.ink", "line1\nvar x: i32 = 2;\n");
        ASSERT_TRUE(OtherFileResult.has_value());
        const SourceId OtherFile = *OtherFileResult;
        const auto SourcelessFile = Sources.addSourcelessLineTableBuffer("dep.inkmeta:mod.ink", 40U, {0U, 12U, 24U});
        ASSERT_TRUE(SourcelessFile.has_value());

        const Diagnostic Entry = makeDiagnosticBuilder<DiagnosticKind::SemaDuplicateDeclaration>(SourceRange::fromByteOffsets(4, 5), "x")
                                     .source(PrimaryFile)
                                     .related(DiagnosticRelatedKind::PreviousDeclaration, OtherFile, SourceRange::fromByteOffsets(10, 11), {{DiagnosticArgumentName::SymbolName, std::string("x")}})
                                     .related(DiagnosticRelatedKind::ExpansionOrigin, *SourcelessFile, SourceRange::fromByteOffsets(15, 20), {{DiagnosticArgumentName::Description, std::string("macro splice")}})
                                     .related(DiagnosticRelatedKind::CycleEdge, SourceRange::fromByteOffsets(0, 3), {{DiagnosticArgumentName::Description, std::string("x -> x")}})
                                     .build();

        const std::string Text = formatHuman(Entry, Sources);
        EXPECT_NE(Text.find("app.ink:1:5: error[INK-S0210]: redeclaration of 'x' in the same scope"), std::string::npos);
        EXPECT_NE(Text.find("defs.ink:2:5: note: previous declaration of 'x' is here"), std::string::npos);
        EXPECT_NE(Text.find("2 | var x: i32 = 2;"), std::string::npos);
        EXPECT_NE(Text.find("dep.inkmeta:mod.ink:2:4: note: expanded here: macro splice [bytes 15, 20)"), std::string::npos);
        // Invalid note SourceId falls back to primary file.
        EXPECT_NE(Text.find("app.ink:1:1: note: dependency cycle edge: x -> x"), std::string::npos);

        // A primary diagnostic in a sourceless buffer prints line/column coordinates without echoing source lines.
        const Diagnostic SourcelessPrimary = makeDiagnosticBuilder<DiagnosticKind::SemaUndefinedSymbol>(SourceRange::fromByteOffsets(26, 30), "foo").source(*SourcelessFile).build();
        const std::string SourcelessText = formatHuman(SourcelessPrimary, Sources);
        EXPECT_NE(SourcelessText.find("dep.inkmeta:mod.ink:3:3: error[INK-S0201]: use of undeclared identifier 'foo' [bytes 26, 30)"), std::string::npos);
        EXPECT_EQ(SourcelessText.find(" | "), std::string::npos);
    }

    // All semantic related-note kinds format both parameterized and default fallback messages accurately.
    TEST(DiagnosticFormatterTest, FormatsAllSemanticRelatedNoteVariantsAndFallbacks)
    {
        const Diagnostic Entry = makeDiagnosticBuilder<DiagnosticKind::SemaDuplicateDeclaration>({}, "item")
                                     .related(DiagnosticRelatedKind::PreviousDeclaration, {}, {{DiagnosticArgumentName::FieldName, std::string("age")}})
                                     .related(DiagnosticRelatedKind::PreviousDeclaration, {}, {{DiagnosticArgumentName::FunctionName, std::string("run")}})
                                     .related(DiagnosticRelatedKind::PreviousDeclaration, {})
                                     .related(DiagnosticRelatedKind::ConflictCandidate, {}, {{DiagnosticArgumentName::FunctionName, std::string("f")}, {DiagnosticArgumentName::Description, std::string("exact match")}})
                                     .related(DiagnosticRelatedKind::ConflictCandidate, {}, {{DiagnosticArgumentName::SymbolName, std::string("S")}, {DiagnosticArgumentName::Description, std::string("imported")}})
                                     .related(DiagnosticRelatedKind::ConflictCandidate, {}, {{DiagnosticArgumentName::FunctionName, std::string("g")}})
                                     .related(DiagnosticRelatedKind::ConflictCandidate, {}, {{DiagnosticArgumentName::SymbolName, std::string("T")}})
                                     .related(DiagnosticRelatedKind::ConflictCandidate, {}, {{DiagnosticArgumentName::Description, std::string("fallback")}})
                                     .related(DiagnosticRelatedKind::ConflictCandidate, {})
                                     .related(DiagnosticRelatedKind::FirstMovedHere, {}, {{DiagnosticArgumentName::SymbolName, std::string("buf")}})
                                     .related(DiagnosticRelatedKind::FirstMovedHere, {})
                                     .related(DiagnosticRelatedKind::DeferBoundHere, {}, {{DiagnosticArgumentName::SymbolName, std::string("fp")}})
                                     .related(DiagnosticRelatedKind::DeferBoundHere, {})
                                     .related(DiagnosticRelatedKind::InstantiationSite, {}, {{DiagnosticArgumentName::SymbolName, std::string("Box")}})
                                     .related(DiagnosticRelatedKind::InstantiationSite, {}, {{DiagnosticArgumentName::TypeName, std::string("Vec[i32]")}})
                                     .related(DiagnosticRelatedKind::InstantiationSite, {}, {{DiagnosticArgumentName::Description, std::string("nested")}})
                                     .related(DiagnosticRelatedKind::InstantiationSite, {})
                                     .related(DiagnosticRelatedKind::ExpansionOrigin, {}, {{DiagnosticArgumentName::SymbolName, std::string("gen")}})
                                     .related(DiagnosticRelatedKind::ExpansionOrigin, {})
                                     .related(DiagnosticRelatedKind::AllocationSite, {}, {{DiagnosticArgumentName::Description, std::string("heap")}})
                                     .related(DiagnosticRelatedKind::AllocationSite, {}, {{DiagnosticArgumentName::SymbolName, std::string("slot")}})
                                     .related(DiagnosticRelatedKind::AllocationSite, {})
                                     .related(DiagnosticRelatedKind::BorrowedHere, {}, {{DiagnosticArgumentName::SymbolName, std::string("ref")}})
                                     .related(DiagnosticRelatedKind::BorrowedHere, {}, {{DiagnosticArgumentName::Context, std::string("call")}})
                                     .related(DiagnosticRelatedKind::BorrowedHere, {})
                                     .related(DiagnosticRelatedKind::CycleEdge, {}, {{DiagnosticArgumentName::SymbolName, std::string("Node")}})
                                     .related(DiagnosticRelatedKind::CycleEdge, {})
                                     .related(DiagnosticRelatedKind::InheritedFrom, {}, {{DiagnosticArgumentName::TypeName, std::string("Base")}})
                                     .related(DiagnosticRelatedKind::InheritedFrom, {}, {{DiagnosticArgumentName::SymbolName, std::string("Iface")}})
                                     .related(DiagnosticRelatedKind::InheritedFrom, {})
                                     .related(DiagnosticRelatedKind::Unknown, {}, {{DiagnosticArgumentName::Description, std::string("custom note")}})
                                     .related(DiagnosticRelatedKind::Unknown, {})
                                     .build();

        const FormattedDiagnostic Formatted = formatDiagnosticMessage(Entry);
        ASSERT_EQ(Formatted.Notes.size(), 32U);
        EXPECT_EQ(Formatted.Notes[0].Message, "previous declaration of field 'age' is here");
        EXPECT_EQ(Formatted.Notes[1].Message, "previous declaration of 'run' is here");
        EXPECT_EQ(Formatted.Notes[2].Message, "previous declaration is here");
        EXPECT_EQ(Formatted.Notes[3].Message, "candidate 'f': exact match");
        EXPECT_EQ(Formatted.Notes[4].Message, "conflicting candidate 'S': imported");
        EXPECT_EQ(Formatted.Notes[5].Message, "conflicting candidate 'g' is here");
        EXPECT_EQ(Formatted.Notes[6].Message, "conflicting candidate 'T' is here");
        EXPECT_EQ(Formatted.Notes[7].Message, "conflicting candidate: fallback");
        EXPECT_EQ(Formatted.Notes[8].Message, "conflicting candidate is here");
        EXPECT_EQ(Formatted.Notes[9].Message, "'buf' was first moved here");
        EXPECT_EQ(Formatted.Notes[10].Message, "value was first moved here");
        EXPECT_EQ(Formatted.Notes[11].Message, "'defer' bound 'fp' here");
        EXPECT_EQ(Formatted.Notes[12].Message, "'defer' bound here");
        EXPECT_EQ(Formatted.Notes[13].Message, "in instantiation of 'Box' requested here");
        EXPECT_EQ(Formatted.Notes[14].Message, "in instantiation of 'Vec[i32]' requested here");
        EXPECT_EQ(Formatted.Notes[15].Message, "in instantiation requested here: nested");
        EXPECT_EQ(Formatted.Notes[16].Message, "in instantiation requested here");
        EXPECT_EQ(Formatted.Notes[17].Message, "expanded from 'gen' here");
        EXPECT_EQ(Formatted.Notes[18].Message, "expanded from here");
        EXPECT_EQ(Formatted.Notes[19].Message, "allocated here: heap");
        EXPECT_EQ(Formatted.Notes[20].Message, "'slot' was allocated here");
        EXPECT_EQ(Formatted.Notes[21].Message, "allocated here");
        EXPECT_EQ(Formatted.Notes[22].Message, "'ref' is borrowed here");
        EXPECT_EQ(Formatted.Notes[23].Message, "borrowed in call here");
        EXPECT_EQ(Formatted.Notes[24].Message, "borrowed here");
        EXPECT_EQ(Formatted.Notes[25].Message, "dependency cycle edge through 'Node' here");
        EXPECT_EQ(Formatted.Notes[26].Message, "dependency cycle edge is here");
        EXPECT_EQ(Formatted.Notes[27].Message, "inherited from 'Base' here");
        EXPECT_EQ(Formatted.Notes[28].Message, "inherited from 'Iface' here");
        EXPECT_EQ(Formatted.Notes[29].Message, "inherited from base declaration here");
        EXPECT_EQ(Formatted.Notes[30].Message, "custom note");
        EXPECT_EQ(Formatted.Notes[31].Message, "related source location");
    }
} // namespace ink::core::test
