#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"

#include <gtest/gtest.h>
#include <llvm/Support/JSON.h>

#include <array>
#include <optional>
#include <string>
#include <utility>

namespace ink::core::test
{
    namespace
    {
        std::optional<llvm::json::Object> parseObject(const std::string& Text)
        {
            auto Parsed = llvm::json::parse(Text);
            if (!Parsed)
            {
                ADD_FAILURE() << llvm::toString(Parsed.takeError());
                return std::nullopt;
            }
            auto* Object = Parsed->getAsObject();
            if (Object == nullptr)
            {
                ADD_FAILURE() << "expected a JSON object";
                return std::nullopt;
            }
            return std::move(*Object);
        }

        const llvm::json::Object* objectAt(const llvm::json::Object& Parent, llvm::StringRef Name, std::size_t Index = 0)
        {
            const auto* Array = Parent.getArray(Name);
            return Array && Index < Array->size() ? (*Array)[Index].getAsObject() : nullptr;
        }

        std::string withoutColor(std::string Text)
        {
            for (auto Start = Text.find("\x1b["); Start != std::string::npos; Start = Text.find("\x1b[", Start))
            {
                const auto End = Text.find('m', Start);
                if (End == std::string::npos)
                {
                    break;
                }
                Text.erase(Start, End - Start + 1);
            }
            return Text;
        }
    } // namespace

    // Colored and plain text use identical source previews, cross-file fallbacks and byte coordinates.
    TEST(StructuredDiagnosticFormatterTest, SharesTextRenderingAcrossColorPolicies)
    {
        SourceManager Sources;
        const auto Primary = Sources.tryAddSource("main.ink", "x\r\n\t中y");
        const auto Dep = Sources.addSourcelessLineTableBuffer("lib/dep.ink", 30U, {0U, 10U});
        ASSERT_TRUE(Primary.has_value());
        ASSERT_TRUE(Dep.has_value());
        const auto Warning = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(7, 8), "y").source(*Primary).related(DiagnosticRelatedKind::ExpansionOrigin, *Dep, SourceRange::fromByteOffsets(12, 16)).related(DiagnosticRelatedKind::PreviousDeclaration, SourceRange::fromByteOffsets(0, 0)).build();
        const auto Colored = StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Human, true).formatDiagnostic(Warning);
        const auto Plain = StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Human, false).formatDiagnostic(Warning);
        EXPECT_NE(Colored.find("\x1b[1;33mwarning[INK-S9001]\x1b[0m"), std::string::npos);
        EXPECT_NE(Colored.find("\x1b[1;33m^\x1b[0m"), std::string::npos);
        EXPECT_EQ(withoutColor(Colored), Plain);
        EXPECT_EQ(Plain.find("[bytes"), std::string::npos);
        EXPECT_NE(Plain.find("main.ink:2:5:"), std::string::npos);
        EXPECT_NE(Plain.find("lib/dep.ink:2:3:"), std::string::npos);
        EXPECT_NE(Plain.find("main.ink:1:1: note:"), std::string::npos);
        EXPECT_NE(Plain.find("2 |         \\xE4\\xB8\\xADy"), std::string::npos);
        const auto Short = StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Short, false).formatDiagnostic(Warning);
        EXPECT_EQ(withoutColor(StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Short, true).formatDiagnostic(Warning)), Short);
        EXPECT_EQ(Short.find(" | "), std::string::npos);
        EXPECT_EQ(Short.find("[bytes"), std::string::npos);
        EXPECT_NE(Short.find("main.ink:2:5: warning[INK-S9001]: unused variable 'y'\n"), std::string::npos);
    }

    // Sourceless CLI diagnostics omit synthetic filenames and append one usage hint only in Human batch output.
    TEST(StructuredDiagnosticFormatterTest, OmitsUnknownPrefixAndAddsCliUsageHintInHumanBatch)
    {
        SourceManager Sources;
        const std::array CliErrors = {
            makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "-i", "unknown option"),
            makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "inkc", "no input source files specified"),
        };

        const auto PlainHuman = StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Human, false).formatBatch(CliErrors, "inkc", "0.1.0");
        ASSERT_EQ(PlainHuman.size(), 3U);
        EXPECT_EQ(PlainHuman[0], "error[INK-D0001]: invalid command-line option '-i': unknown option");
        EXPECT_EQ(PlainHuman[1], "error[INK-D0002]: missing required input for 'inkc': no input source files specified");
        EXPECT_EQ(PlainHuman[2], "note: run 'inkc --help' for usage");

        const auto ColoredHuman = StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Human, true).formatBatch(CliErrors, "inkc", "0.1.0");
        ASSERT_EQ(ColoredHuman.size(), 3U);
        EXPECT_EQ(ColoredHuman[0], "\x1b[1;31merror[INK-D0001]\x1b[0m: invalid command-line option '-i': unknown option");
        EXPECT_EQ(ColoredHuman[2], "\x1b[1;36mnote\x1b[0m: run 'inkc --help' for usage");
        EXPECT_EQ(withoutColor(ColoredHuman[0]), PlainHuman[0]);
        EXPECT_EQ(withoutColor(ColoredHuman[2]), PlainHuman[2]);

        const auto ShortBatch = StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Short, false).formatBatch(CliErrors, "inkc", "0.1.0");
        ASSERT_EQ(ShortBatch.size(), 2U);
        EXPECT_EQ(ShortBatch[0], "error[INK-D0001]: invalid command-line option '-i': unknown option");
        EXPECT_EQ(ShortBatch[1], "error[INK-D0002]: missing required input for 'inkc': no input source files specified");

        const auto JsonBatch = StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::JsonLines, true).formatBatch(CliErrors, "inkc", "0.1.0");
        ASSERT_EQ(JsonBatch.size(), 2U);
        for (const std::string& Line : JsonBatch)
        {
            const auto Record = parseObject(Line);
            ASSERT_TRUE(Record);
            EXPECT_EQ(Record->get("location")->kind(), llvm::json::Value::Null);
        }

        const std::array NonCli = {makeDiagnostic<DiagnosticKind::SemaUndefinedSymbol>({}, "foo")};
        const auto NonCliBatch = StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Human, false).formatBatch(NonCli, "inkc", "0.1.0");
        ASSERT_EQ(NonCliBatch.size(), 1U);
        EXPECT_EQ(NonCliBatch[0], "error[INK-S0201]: use of undeclared identifier 'foo'");
    }

    // External paths and arguments cannot inject terminal controls or malformed bytes into text diagnostics.
    TEST(StructuredDiagnosticFormatterTest, EscapesExternalTextWithoutLosingValidUnicode)
    {
        SourceManager Sources;
        const auto Source = Sources.tryAddSource("中\xFF\n.ink", "x");
        ASSERT_TRUE(Source);
        const auto Entry = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(0, 1), "x\x1B[0m\r").source(*Source).build();
        for (const auto Style : {DiagnosticOutputStyle::Human, DiagnosticOutputStyle::Short})
        {
            const auto Text = StructuredDiagnosticFormatter(Sources, Style, false).formatDiagnostic(Entry);
            EXPECT_TRUE(Text.starts_with("中\\xFF\\x0A.ink:1:1: warning[INK-S9001]: unused variable 'x\\x1B[0m\\x0D'"));
            EXPECT_EQ(Text.find('\x1B'), std::string::npos);
        }
    }

    // JSON Lines preserves effective severity, escapes arbitrary input and carries one-based byte columns.
    TEST(StructuredDiagnosticFormatterTest, ParsesJsonRecordsAndCancellationSummary)
    {
        SourceManager Sources;
        const auto Primary = Sources.tryAddSource("main.ink", "中y");
        const auto Dep = Sources.addSourcelessLineTableBuffer("lib/dep.ink", 30U, {0U, 10U});
        ASSERT_TRUE(Primary.has_value());
        ASSERT_TRUE(Dep.has_value());
        const auto Warning = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(3, 4), "y").source(*Primary).severityOverride(DiagnosticSeverity::Error).related(DiagnosticRelatedKind::ExpansionOrigin, *Dep, SourceRange::fromByteOffsets(12, 16), {{DiagnosticArgumentName::Description, std::string("quote \"a\"\nb\\c")}}).build();
        const StructuredDiagnosticFormatter Formatter(Sources, DiagnosticOutputStyle::JsonLines, true);
        const std::string Text = Formatter.formatDiagnostic(Warning);
        EXPECT_EQ(Text.find('\x1b'), std::string::npos);
        EXPECT_EQ(Text.find('\n'), std::string::npos);
        const auto Record = parseObject(Text);
        ASSERT_TRUE(Record);
        EXPECT_EQ(Record->getString("kind").value_or(""), "diagnostic");
        EXPECT_EQ(Record->getString("code").value_or(""), "INK-S9001");
        EXPECT_EQ(Record->getString("severity").value_or(""), "error");
        const auto* Location = Record->getObject("location");
        ASSERT_NE(Location, nullptr);
        EXPECT_EQ(Location->getString("file").value_or(""), "main.ink");
        EXPECT_EQ(Location->getInteger("line"), 1);
        EXPECT_EQ(Location->getInteger("column"), 4);
        EXPECT_EQ(Location->getInteger("byteBegin"), 3);
        EXPECT_EQ(Location->getInteger("byteEnd"), 4);
        const auto* Note = objectAt(*Record, "notes");
        ASSERT_NE(Note, nullptr);
        EXPECT_EQ(Note->getString("message").value_or(""), "expanded here: quote \"a\"\nb\\c");
        const auto* Related = Note->getObject("location");
        ASSERT_NE(Related, nullptr);
        EXPECT_EQ(Related->getString("file").value_or(""), "lib/dep.ink");
        EXPECT_EQ(Related->getInteger("line"), 2);
        EXPECT_EQ(Related->getInteger("column"), 3);

        const auto Summary = parseObject(StructuredDiagnosticFormatter::formatJsonCancellationSummary());
        ASSERT_TRUE(Summary);
        EXPECT_EQ(Summary->getString("kind").value_or(""), "summary");
        EXPECT_EQ(Summary->getBoolean("cancelled"), true);
        EXPECT_EQ(Summary->getBoolean("complete"), false);

        // Sourceless ICE rendering escapes terminal controls and preserves attached notes.
        const auto SourcelessIce = makeDiagnosticBuilder<DiagnosticKind::SemaIcePhaseInvariantViolation>({}, "phase\x1B[31m", "bad\nstate").related(DiagnosticRelatedKind::CycleEdge, {}, {{DiagnosticArgumentName::Description, std::string("a\x1B[0m->b")}}).build();
        const std::string IceText = StructuredDiagnosticFormatter::formatSourcelessICE(SourcelessIce);
        EXPECT_EQ(IceText.find('\x1B'), std::string::npos);
        EXPECT_NE(IceText.find("internal compiler error[INK-S9901]: semantic phase invariant violated in phase\\x1B[31m: bad\\x0Astate"), std::string::npos);
        EXPECT_NE(IceText.find("\nnote: dependency cycle edge: a\\x1B[0m->b"), std::string::npos);
    }

    // Invalid environment bytes cannot corrupt JSON or SARIF even when interpolated into a diagnostic message.
    TEST(StructuredDiagnosticFormatterTest, ReplacesMalformedUtf8InExternalInput)
    {
        ConfigEnvironmentSnapshot Snapshot;
        Snapshot.setRaw(ConfigKind::ComptimeMaxSteps, std::string("\xff"));
        const auto Failed = resolveRequestConfig(Snapshot, {}, {});
        ASSERT_FALSE(Failed.has_value());
        const SourceManager Sources;
        const Diagnostic Entry = Failed.error().toDiagnostic();
        const auto Json = parseObject(StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::JsonLines, true).formatDiagnostic(Entry));
        ASSERT_TRUE(Json);
        EXPECT_TRUE(Json->getString("message").value_or("").contains("\xEF\xBF\xBD"));
        const auto Sarif = parseObject(StructuredDiagnosticFormatter(Sources, DiagnosticOutputStyle::Sarif210, true).formatDiagnostic(Entry));
        ASSERT_TRUE(Sarif);
        const auto* Run = objectAt(*Sarif, "runs");
        ASSERT_NE(Run, nullptr);
        const auto* Result = objectAt(*Run, "results");
        ASSERT_NE(Result, nullptr);
        EXPECT_EQ(Result->getArray("locations"), nullptr);
        const auto* Message = Result->getObject("message");
        ASSERT_NE(Message, nullptr);
        EXPECT_EQ(Message->getString("text"), Json->getString("message"));
    }

    // SARIF zero-width locations stay empty, and split CRLF or malformed UTF-8 never invent a character column.
    TEST(StructuredDiagnosticFormatterTest, DistinguishesInsertionPointsAndUnrepresentableTextRanges)
    {
        SourceManager Sources;
        const auto Source = Sources.tryAddSource("/tmp/a b.ink", "中x\r\n\xFF");
        ASSERT_TRUE(Source);
        const StructuredDiagnosticFormatter Formatter(Sources, DiagnosticOutputStyle::Sarif210, false);
        for (const auto Offset : {3U, 1U, 5U, 7U})
        {
            SCOPED_TRACE(Offset);
            const auto Entry = makeDiagnosticBuilder<DiagnosticKind::InvalidCharacter>(SourceRange::fromByteOffsets(Offset, Offset)).source(*Source).build();
            const auto Sarif = parseObject(Formatter.formatDiagnostic(Entry));
            ASSERT_TRUE(Sarif);
            const auto* Run = objectAt(*Sarif, "runs");
            ASSERT_NE(Run, nullptr);
            const auto* Result = objectAt(*Run, "results");
            ASSERT_NE(Result, nullptr);
            const auto* Location = objectAt(*Result, "locations");
            ASSERT_NE(Location, nullptr);
            const auto* Physical = Location->getObject("physicalLocation");
            ASSERT_NE(Physical, nullptr);
            const auto* Artifact = Physical->getObject("artifactLocation");
            ASSERT_NE(Artifact, nullptr);
            EXPECT_EQ(Artifact->getString("uri").value_or(""), "file:///tmp/a%20b.ink");
            const auto* Region = Physical->getObject("region");
            ASSERT_NE(Region, nullptr);
            EXPECT_EQ(Region->getInteger("byteOffset"), Offset);
            EXPECT_EQ(Region->getInteger("byteLength"), 0);
            if (Offset == 3)
            {
                EXPECT_EQ(Region->getInteger("startColumn"), 2);
                EXPECT_EQ(Region->getInteger("endColumn"), 2);
            }
            else
            {
                EXPECT_EQ(Region->get("startColumn"), nullptr);
                EXPECT_EQ(Region->get("endColumn"), nullptr);
            }
        }
    }

    // A SARIF batch uses escaped file URIs and complete Unicode code-point ranges, falling back to bytes for line tables.
    TEST(StructuredDiagnosticFormatterTest, ParsesSarifBatchesWithUnicodeAndSourcelessLocations)
    {
        SourceManager Sources;
        const auto Source = Sources.tryAddSource("C:\\src dir\\中#%.ink", "中\U0001F600x\r\nabc");
        const auto Dep = Sources.addSourcelessLineTableBuffer("lib/dep.ink", 30U, {0U, 10U});
        ASSERT_TRUE(Source.has_value());
        ASSERT_TRUE(Dep.has_value());
        const auto Warning = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(7, 8), "x").source(*Source).related(DiagnosticRelatedKind::ExpansionOrigin, *Dep, SourceRange::fromByteOffsets(12, 16)).build();
        const auto Promoted = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(7, 12), "x").source(*Source).severityOverride(DiagnosticSeverity::Error).build();
        const std::array Batch = {Warning, Promoted};
        const StructuredDiagnosticFormatter Formatter(Sources, DiagnosticOutputStyle::Sarif210, true);
        for (const bool Cancelled : {false, true})
        {
            const auto Text = Formatter.formatSarifLog(Batch, "inkc", "0.1.0", Cancelled);
            EXPECT_EQ(Text.find('\x1b'), std::string::npos);
            const auto Sarif = parseObject(Text);
            ASSERT_TRUE(Sarif);
            EXPECT_EQ(Sarif->getString("version").value_or(""), "2.1.0");
            const auto* Run = objectAt(*Sarif, "runs");
            ASSERT_NE(Run, nullptr);
            EXPECT_EQ(Run->getString("columnKind").value_or(""), "unicodeCodePoints");
            const auto* Tool = Run->getObject("tool");
            ASSERT_NE(Tool, nullptr);
            const auto* Driver = Tool->getObject("driver");
            ASSERT_NE(Driver, nullptr);
            EXPECT_EQ(Driver->getString("name").value_or(""), "inkc");
            EXPECT_EQ(Driver->getString("version").value_or(""), "0.1.0");
            const auto* Properties = Run->getObject("properties");
            ASSERT_NE(Properties, nullptr);
            EXPECT_EQ(Properties->getBoolean("cancelled"), Cancelled);
            EXPECT_EQ(Properties->getBoolean("complete"), !Cancelled);
            for (std::size_t Index = 0; Index < Batch.size(); ++Index)
            {
                const auto* Result = objectAt(*Run, "results", Index);
                ASSERT_NE(Result, nullptr);
                EXPECT_EQ(Result->getString("ruleId").value_or(""), "INK-S9001");
                EXPECT_EQ(Result->getString("level").value_or(""), Index == 0 ? "warning" : "error");
                const auto* Location = objectAt(*Result, "locations");
                ASSERT_NE(Location, nullptr);
                const auto* Physical = Location->getObject("physicalLocation");
                ASSERT_NE(Physical, nullptr);
                const auto* Artifact = Physical->getObject("artifactLocation");
                ASSERT_NE(Artifact, nullptr);
                EXPECT_EQ(Artifact->getString("uri").value_or(""), "file:///C:/src%20dir/%E4%B8%AD%23%25.ink");
                const auto* Region = Physical->getObject("region");
                ASSERT_NE(Region, nullptr);
                EXPECT_EQ(Region->getInteger("byteOffset"), 7);
                EXPECT_EQ(Region->getInteger("byteLength"), Index == 0 ? 1 : 5);
                EXPECT_EQ(Region->getInteger("startLine"), 1);
                EXPECT_EQ(Region->getInteger("startColumn"), 3);
                EXPECT_EQ(Region->getInteger("endLine"), Index == 0 ? 1 : 2);
                EXPECT_EQ(Region->getInteger("endColumn"), Index == 0 ? 4 : 3);
                if (Index == 0)
                {
                    const auto* Related = objectAt(*Result, "relatedLocations");
                    ASSERT_NE(Related, nullptr);
                    const auto* RelatedPhysical = Related->getObject("physicalLocation");
                    ASSERT_NE(RelatedPhysical, nullptr);
                    const auto* RelatedRegion = RelatedPhysical->getObject("region");
                    ASSERT_NE(RelatedRegion, nullptr);
                    EXPECT_EQ(RelatedRegion->getInteger("byteOffset"), 12);
                    EXPECT_EQ(RelatedRegion->getInteger("byteLength"), 4);
                    EXPECT_EQ(RelatedRegion->get("startColumn"), nullptr);
                    EXPECT_EQ(RelatedRegion->get("startLine"), nullptr);
                }
            }
        }
    }

    // SARIF artifact URIs strip Win32 extended-length prefixes for both drive and UNC paths cleanly.
    TEST(StructuredDiagnosticFormatterTest, NormalizesWin32ExtendedPathsInSarifUris)
    {
        SourceManager Sources;
        const auto DriveFile = Sources.tryAddSource("\\\\?\\C:\\src dir\\main.ink", "x");
        const auto UncFile = Sources.tryAddSource("\\\\?\\UNC\\server\\share\\sub dir\\lib.ink", "x");
        ASSERT_TRUE(DriveFile.has_value());
        ASSERT_TRUE(UncFile.has_value());

        const StructuredDiagnosticFormatter Formatter(Sources, DiagnosticOutputStyle::Sarif210, false);
        const auto ExtractUri = [&](SourceId File) -> std::string
        {
            const auto Entry = makeDiagnosticBuilder<DiagnosticKind::InvalidCharacter>(SourceRange::fromByteOffsets(0, 1)).source(File).build();
            const auto Sarif = parseObject(Formatter.formatDiagnostic(Entry));
            INK_RETURN_IF(!Sarif, {});
            const auto* Run = objectAt(*Sarif, "runs");
            const auto* Result = Run ? objectAt(*Run, "results") : nullptr;
            const auto* Location = Result ? objectAt(*Result, "locations") : nullptr;
            const auto* Physical = Location ? Location->getObject("physicalLocation") : nullptr;
            const auto* Artifact = Physical ? Physical->getObject("artifactLocation") : nullptr;
            return Artifact ? std::string(Artifact->getString("uri").value_or("")) : std::string{};
        };

        EXPECT_EQ(ExtractUri(*DriveFile), "file:///C:/src%20dir/main.ink");
        EXPECT_EQ(ExtractUri(*UncFile), "file://server/share/sub%20dir/lib.ink");
    }

    // Empty SARIF logs produce a valid results array with tool metadata and relative artifact paths stay unprefixed.
    TEST(StructuredDiagnosticFormatterTest, FormatsEmptySarifLogAndRelativeArtifactUris)
    {
        SourceManager Sources;
        const StructuredDiagnosticFormatter Formatter(Sources, DiagnosticOutputStyle::Sarif210, false);
        const auto EmptyLog = parseObject(Formatter.formatSarifLog({}, "inkc", "0.2.0", false));
        ASSERT_TRUE(EmptyLog);
        const auto* Run = objectAt(*EmptyLog, "runs");
        ASSERT_NE(Run, nullptr);
        const auto* Results = Run->getArray("results");
        ASSERT_NE(Results, nullptr);
        EXPECT_TRUE(Results->empty());

        const auto Relative = Sources.tryAddSource("src/sub dir/mod.ink", "a\nb");
        ASSERT_TRUE(Relative.has_value());
        const auto Entry = makeDiagnosticBuilder<DiagnosticKind::InvalidCharacter>(SourceRange::fromByteOffsets(0, 2)).source(*Relative).build();
        const auto Single = parseObject(Formatter.formatDiagnostic(Entry));
        ASSERT_TRUE(Single);
        const auto* SingleRun = objectAt(*Single, "runs");
        ASSERT_NE(SingleRun, nullptr);
        const auto* Result = objectAt(*SingleRun, "results");
        ASSERT_NE(Result, nullptr);
        const auto* Location = objectAt(*Result, "locations");
        ASSERT_NE(Location, nullptr);
        const auto* Physical = Location->getObject("physicalLocation");
        ASSERT_NE(Physical, nullptr);
        const auto* Artifact = Physical->getObject("artifactLocation");
        ASSERT_NE(Artifact, nullptr);
        EXPECT_EQ(Artifact->getString("uri").value_or(""), "src/sub%20dir/mod.ink");
    }
} // namespace ink::core::test
