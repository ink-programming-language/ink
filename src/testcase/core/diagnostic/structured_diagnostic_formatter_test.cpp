#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"

#include <gtest/gtest.h>

#include <array>
#include <string>

namespace ink::core::test
{
    // StructuredDiagnosticFormatter renders Human, Short, JSON Lines, and SARIF 2.1.0 honoring effectiveSeverity and ANSI color isolation.
    TEST(StructuredDiagnosticFormatterTest, FormatsAllStylesAndRespectsEffectiveSeverity)
    {
        SourceManager Sources;
        const SourceId Primary = Sources.addSource("main.ink", "func f() -> void {\n    var unused = 1;\n}\n");
        const SourceId Dep = Sources.addSourcelessLineTableBuffer("lib/dep.ink", 30U, {0U, 10U}).value();

        const Diagnostic Warning = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(27, 33), "unused")
                                       .source(Primary)
                                       .related(DiagnosticRelatedKind::ExpansionOrigin, Dep, SourceRange::fromByteOffsets(12, 16), {{DiagnosticArgumentName::Description, std::string("quote \"a\"\nb\\c")}})
                                       .build();
        const Diagnostic Promoted = makeDiagnosticBuilder<DiagnosticKind::SemaWarnUnusedVariable>(SourceRange::fromByteOffsets(27, 33), "unused").source(Primary).severityOverride(DiagnosticSeverity::Error).build();

        // Human style with ANSI color includes escape sequences; without color matches plain formatter.
        const StructuredDiagnosticFormatter HumanColor(Sources, DiagnosticOutputStyle::Human, true);
        const std::string ColoredHuman = HumanColor.formatDiagnostic(Warning);
        EXPECT_NE(ColoredHuman.find("\x1b[1;33mwarning[INK-S9001]\x1b[0m"), std::string::npos);
        EXPECT_NE(ColoredHuman.find("lib/dep.ink:2:3:"), std::string::npos);

        // Short style renders compact single-line coordinates without excerpts.
        const StructuredDiagnosticFormatter ShortPlain(Sources, DiagnosticOutputStyle::Short, false);
        const std::string ShortText = ShortPlain.formatDiagnostic(Promoted);
        EXPECT_EQ(ShortText, "main.ink:2:9: error[INK-S9001]: unused variable 'unused'\n");

        // JSON Lines never emits ANSI color codes, escapes special characters, and reports effective severity.
        const StructuredDiagnosticFormatter JsonFmt(Sources, DiagnosticOutputStyle::JsonLines, true);
        const std::string JsonWarn = JsonFmt.formatDiagnostic(Warning);
        EXPECT_EQ(JsonWarn.find('\x1b'), std::string::npos);
        EXPECT_EQ(JsonWarn.find('\n'), std::string::npos);
        EXPECT_NE(JsonWarn.find("\"kind\":\"diagnostic\""), std::string::npos);
        EXPECT_NE(JsonWarn.find("\"code\":\"INK-S9001\""), std::string::npos);
        EXPECT_NE(JsonWarn.find("\"severity\":\"warning\""), std::string::npos);
        EXPECT_NE(JsonWarn.find("\"file\":\"main.ink\",\"line\":2,\"column\":9"), std::string::npos);
        EXPECT_NE(JsonWarn.find("\"file\":\"lib/dep.ink\",\"line\":2,\"column\":3"), std::string::npos);
        EXPECT_NE(JsonWarn.find("quote \\\"a\\\"\\nb\\\\c"), std::string::npos);

        const std::string JsonPromoted = JsonFmt.formatDiagnostic(Promoted);
        EXPECT_NE(JsonPromoted.find("\"severity\":\"error\""), std::string::npos);
        EXPECT_EQ(JsonFmt.formatJsonCancellationSummary(), "{\"kind\":\"summary\",\"cancelled\":true,\"complete\":false}");

        // SARIF 2.1.0 embeds tool metadata, cancellation/completeness properties, and committed results without ANSI escapes.
        const StructuredDiagnosticFormatter SarifFmt(Sources, DiagnosticOutputStyle::Sarif210, true);
        const std::array<Diagnostic, 2> Batch = {Warning, Promoted};
        const std::string SarifComplete = SarifFmt.formatSarifLog(Batch, "inkc", "0.1.0", false);
        EXPECT_EQ(SarifComplete.find('\x1b'), std::string::npos);
        EXPECT_NE(SarifComplete.find("\"version\":\"2.1.0\""), std::string::npos);
        EXPECT_NE(SarifComplete.find("\"name\":\"inkc\",\"version\":\"0.1.0\""), std::string::npos);
        EXPECT_NE(SarifComplete.find("\"properties\":{\"cancelled\":false,\"complete\":true}"), std::string::npos);
        EXPECT_NE(SarifComplete.find("\"ruleId\":\"INK-S9001\",\"level\":\"warning\""), std::string::npos);
        EXPECT_NE(SarifComplete.find("\"ruleId\":\"INK-S9001\",\"level\":\"error\""), std::string::npos);
        EXPECT_NE(SarifComplete.find("\"relatedLocations\":["), std::string::npos);

        const std::string SarifCancelled = SarifFmt.formatSarifLog(std::span<const Diagnostic>(&Promoted, 1U), "inkc", "0.1.0", true);
        EXPECT_NE(SarifCancelled.find("\"properties\":{\"cancelled\":true,\"complete\":false}"), std::string::npos);
        EXPECT_NE(SarifCancelled.find("\"ruleId\":\"INK-S9001\",\"level\":\"error\""), std::string::npos);
    }
} // namespace ink::core::test
