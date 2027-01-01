#include "../diagnostic_coverage.h"
#include "../process.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/file_lock.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/testing/test_reporter.h"
#include "ink/toolchain/testing/test_runner.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace
{
    namespace fs = std::filesystem;

    void writeTextFile(const fs::path& Path, std::string_view Content)
    {
        std::error_code Ec;
        if (Path.has_parent_path())
        {
            fs::create_directories(Path.parent_path(), Ec);
        }
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(Out.good()) << "failed to write " << Path.string();
        Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
        Out.flush();
        ASSERT_TRUE(Out.good());
    }

    std::string readTextFile(const fs::path& Path)
    {
        std::ifstream In(Path, std::ios::binary);
        std::ostringstream Os;
        Os << In.rdbuf();
        return Os.str();
    }

    fs::path ensureStage7Sysroot()
    {
        static fs::path Cached = []() -> fs::path
        {
            const std::string HostTriple = ink::toolchain::driver::TargetSpecResolver::hostDefaultTriple();
            const fs::path Root = fs::temp_directory_path() / "ink_stage7_shared_sysroot";
            const fs::path Marker = Root / HostTriple / "delivery_manifest.json";
            std::error_code Ec;
            fs::create_directories(Root, Ec);
            auto Lock = ink::core::ScopedFileLock::acquireExclusive(Root / ".build.lock");
            if (fs::is_regular_file(Marker, Ec) && !Ec)
            {
                std::error_code TimeEc;
                const auto MarkerTime = fs::last_write_time(Marker, TimeEc);
                const auto BuilderTime = fs::last_write_time(fs::path(INK_TEST_INK_STD_BUILD_EXE), TimeEc);
                const auto ManifestTime = fs::last_write_time(fs::path(INK_TEST_STD_MANIFEST), TimeEc);
                if (!TimeEc && MarkerTime >= BuilderTime && MarkerTime >= ManifestTime)
                {
                    return Root;
                }
                fs::remove_all(Root / HostTriple, Ec);
            }
            const auto Res = ink::test::runProcess(
                fs::path(INK_TEST_INK_STD_BUILD_EXE),
                {
                    "--manifest",
                    INK_TEST_STD_MANIFEST,
                    "--sysroot-out",
                    ink::test::pathString(Root),
                    "--runtime-lib",
                    INK_TEST_INK_RUNTIME_LIB,
                },
                180000);
            if (Res.ExitCode != 0)
            {
                return {};
            }
            return Root;
        }();
        return Cached;
    }
} // namespace

// Verify all 4 test modes (Unit with private helper + expect-trap TRAP pipe + ignored policy, Integration with HARNESS_ARGS passthrough, DocTest statements/program, CompileFailUi), channel conflict precheck, ink-doc CLI, and debugger views.
TEST(Stage7TestingAndDocTest, EndToEndUnitIntegrationDocUiAndDebuggerViews)
{
    const fs::path Sysroot = ensureStage7Sysroot();
    ASSERT_FALSE(Sysroot.empty()) << "failed to build shared host sysroot";

    ink::test::TemporaryDirectory Tmp;
    const fs::path PkgDir = Tmp.path() / "sample_pkg";
    writeTextFile(PkgDir / "ink.toml",
                  "[package]\n"
                  "name = \"sample_pkg\"\n"
                  "version = \"0.1.0\"\n"
                  "kind = \"lib\"\n"
                  "no-core = true\n"
                  "\n"
                  "[test.cases.\"sample_pkg::unit::skipped_case\"]\n"
                  "ignored = true\n"
                  "\n"
                  "[test.cases.\"sample_pkg::unit::div_zero_trap\"]\n"
                  "expect-trap = true\n");

    writeTextFile(PkgDir / "src" / "mod.ink",
                  "private func secretValue() -> i32 {\n"
                  "    return 40;\n"
                  "}\n"
                  "\n"
                  "/// Adds two integers.\n"
                  "/// ```ink statements\n"
                  "/// import sample_pkg;\n"
                  "/// // ink-body\n"
                  "/// const x = sample_pkg.add(2, 3);\n"
                  "/// if (x != 5) { return 1; }\n"
                  "/// ```\n"
                  "/// ```ink\n"
                  "/// // display-only fence that does not compile as runnable program\n"
                  "/// not valid standalone code!\n"
                  "/// ```\n"
                  "public func add(a: i32, b: i32) -> i32 {\n"
                  "    return a + b;\n"
                  "}\n"
                  "\n"
                  "#[test]\n"
                  "func smoke_private() -> void {\n"
                  "    const v = secretValue() + add(1, 1);\n"
                  "    if (v != 42) {\n"
                  "        var z: i32 = 0;\n"
                  "        const _ = 1 / z;\n"
                  "    }\n"
                  "}\n"
                  "\n"
                  "#[test]\n"
                  "func skipped_case() -> void {\n"
                  "    var z: i32 = 0;\n"
                  "    const _ = 1 / z;\n"
                  "}\n"
                  "\n"
                  "#[test]\n"
                  "func div_zero_trap() -> void {\n"
                  "    var z: i32 = 0;\n"
                  "    const _ = 1 / z;\n"
                  "}\n");

    writeTextFile(PkgDir / "tests" / "integ_a.ink",
                  "import sample_pkg;\n"
                  "func main(args: slice[string]) -> i32 {\n"
                  "    if (sample_pkg.add(20, 22) != 42) { return 2; }\n"
                  "    if (args.len() != 3) { return 3; }\n"
                  "    if (args[0] != \"a b\" || args[1] != \"\" || args[2] != \"--\") { return 4; }\n"
                  "    return 0;\n"
                  "}\n");

    writeTextFile(PkgDir / "ui" / "bad_lex.ink",
                  "// expected-error INK-T0005 @2:1..2:3\n"
                  "0b\n");

    writeTextFile(PkgDir / "ui" / "pair" / "helper.ink",
                  "public func ok() -> i32 { return 1; }\n");
    writeTextFile(PkgDir / "ui" / "pair" / "bad.ink",
                  "import pair.helper;\n"
                  "public func f() -> i32 {\n"
                  "    // expected-error INK-S0201 @4:12..4:18\n"
                  "    return \"oops\";\n"
                  "}\n");

    const std::string LinkerChoice = INK_TEST_LLD_ENABLED ? "lld" : "system";
    const std::string ManifestArg = ink::test::pathString(PkgDir / "ink.toml");
    const std::string SysrootArg = ink::test::pathString(Sysroot);

    // 1. Precheck channel conflict: --nocapture --format json --error-format json MUST be rejected before launching tests!
    {
        const auto ConflictRes = ink::test::runProcess(
            fs::path(INK_TEST_INK_TEST_EXE),
            {"--manifest-path", ManifestArg, "--sysroot", SysrootArg, "--nocapture", "--format", "json", "--error-format", "json"},
            30000);
        EXPECT_NE(ConflictRes.ExitCode, 0);
    }

    // 2. --list (default: unit + integration + doc, excluding ignored and UI!).
    {
        const auto ListRes = ink::test::runProcess(
            fs::path(INK_TEST_INK_TEST_EXE),
            {"--manifest-path", ManifestArg, "--sysroot", SysrootArg, "--list"},
            60000);
        EXPECT_EQ(ListRes.ExitCode, 0) << ListRes.Stderr;
        EXPECT_NE(ListRes.Stdout.find("sample_pkg::unit::smoke_private"), std::string::npos);
        EXPECT_NE(ListRes.Stdout.find("sample_pkg::unit::div_zero_trap"), std::string::npos);
        EXPECT_EQ(ListRes.Stdout.find("sample_pkg::unit::skipped_case"), std::string::npos);
        EXPECT_NE(ListRes.Stdout.find("sample_pkg::integration::integ_a.ink"), std::string::npos);
        EXPECT_NE(ListRes.Stdout.find("sample_pkg.add::doc::"), std::string::npos);
        EXPECT_EQ(ListRes.Stdout.find("sample_pkg::ui::"), std::string::npos);
    }

    // 3. Run Unit + Integration + DocTest with verbatim HARNESS_ARGS passthrough (`"a b"`, `""`, `"--"`) and JSON report!
    {
        const fs::path ReportPath = Tmp.path() / "report.json";
        const auto RunRes = ink::test::runProcess(
            fs::path(INK_TEST_INK_TEST_EXE),
            {"--manifest-path", ManifestArg, "--sysroot", SysrootArg, "--linker", LinkerChoice, "--format", "json", "--output-report", ink::test::pathString(ReportPath), "--", "a b", "", "--"},
            180000);
        EXPECT_EQ(RunRes.ExitCode, 0) << "STDOUT:\n"
                                      << RunRes.Stdout << "\nSTDERR:\n"
                                      << RunRes.Stderr;
        const std::string Json = readTextFile(ReportPath);
        EXPECT_NE(Json.find("\"complete\":true"), std::string::npos) << Json;
        EXPECT_NE(Json.find("\"failed\":0"), std::string::npos) << Json;
        EXPECT_NE(Json.find("\"passed\":4"), std::string::npos) << Json;
        EXPECT_NE(Json.find("\"trap_reason\":1"), std::string::npos) << Json; // DivideByZero == 1!
    }

    // 4. Run CompileFailUi tests (`--ui --list` and `--ui`).
    {
        const auto UiList = ink::test::runProcess(
            fs::path(INK_TEST_INK_TEST_EXE),
            {"--manifest-path", ManifestArg, "--sysroot", SysrootArg, "--ui", "--list"},
            60000);
        EXPECT_EQ(UiList.ExitCode, 0) << UiList.Stderr;
        EXPECT_NE(UiList.Stdout.find("sample_pkg::ui::bad_lex"), std::string::npos);
        EXPECT_NE(UiList.Stdout.find("sample_pkg::ui::pair"), std::string::npos);

        const auto UiRun = ink::test::runProcess(
            fs::path(INK_TEST_INK_TEST_EXE),
            {"--manifest-path", ManifestArg, "--sysroot", SysrootArg, "--ui", "--exact", "sample_pkg::ui::bad_lex"},
            60000);
        EXPECT_EQ(UiRun.ExitCode, 0) << "STDOUT:\n"
                                     << UiRun.Stdout << "\nSTDERR:\n"
                                     << UiRun.Stderr;
    }

    // 5. Run `ink-doc` CLI in HTML and JSON modes with `--check-links`.
    {
        const fs::path DocOut = Tmp.path() / "docs_html";
        const auto DocRes = ink::test::runProcess(
            fs::path(INK_TEST_INK_DOC_EXE),
            {"--manifest-path", ManifestArg, "--sysroot", SysrootArg, "--no-deps", "--check-links", "--format", "html", "-o", ink::test::pathString(DocOut)},
            60000);
        EXPECT_EQ(DocRes.ExitCode, 0) << "STDOUT:\n"
                                      << DocRes.Stdout << "\nSTDERR:\n"
                                      << DocRes.Stderr;
        EXPECT_TRUE(fs::is_regular_file(DocOut / "index.html"));
        EXPECT_TRUE(fs::is_regular_file(DocOut / "sample_pkg.html"));
        EXPECT_TRUE(fs::is_regular_file(DocOut / "search-index.json"));
    }

    // 6. Verify debugger type view scripts exist under share/ink/debug/.
    {
        const fs::path DebugDir = fs::path(INK_REPO_SOURCE_DIR) / "share" / "ink" / "debug";
        EXPECT_TRUE(fs::is_regular_file(DebugDir / "ink_lldb.py"));
        EXPECT_TRUE(fs::is_regular_file(DebugDir / "ink_gdb.py"));
        EXPECT_TRUE(fs::is_regular_file(DebugDir / "ink.natvis"));
    }

    // 7. Verify `ink-test --ui` fails with INK-L0005 on tampered expectations and `ink-doc --check-links` fails with INK-L0006 on broken doc links.
    {
        const fs::path BadPkg = Tmp.path() / "bad_pkg";
        writeTextFile(BadPkg / "ink.toml",
                      "[package]\n"
                      "name = \"bad_pkg\"\n"
                      "version = \"0.1.0\"\n"
                      "kind = \"lib\"\n"
                      "no-core = true\n"
                      "ui-tests = \"ui\"\n");
        writeTextFile(BadPkg / "src" / "mod.ink",
                      "/// Broken link: [missing](ink:bad_pkg.no_such_symbol).\n"
                      "public func ok() -> i32 { return 1; }\n");
        writeTextFile(BadPkg / "ui" / "mismatch.ink",
                      "// expected-error INK-T0099\n"
                      "public func valid_not_error() -> i32 { return 0; }\n");

        const std::string BadManifest = ink::test::pathString(BadPkg / "ink.toml");
        const auto FailTestRes = ink::test::runProcess(fs::path(INK_TEST_INK_TEST_EXE), {"--manifest-path", BadManifest, "--sysroot", SysrootArg, "--ui"}, 60000);
        EXPECT_EQ(FailTestRes.ExitCode, 1) << FailTestRes.Stdout << "\n"
                                           << FailTestRes.Stderr;
        EXPECT_NE(FailTestRes.Stderr.find("INK-L0005"), std::string::npos) << FailTestRes.Stderr;
        ink::test::expectDiagnostic(ink::core::makeDiagnostic<ink::core::DiagnosticKind::ToolTestExecutionFailed>({}, std::uint64_t{1U}, std::uint64_t{1U}), ink::core::DiagnosticKind::ToolTestExecutionFailed);

        const auto BadDocRes = ink::test::runProcess(fs::path(INK_TEST_INK_DOC_EXE), {"--manifest-path", BadManifest, "--sysroot", SysrootArg, "--no-deps", "--check-links", "--format", "json", "-o", ink::test::pathString(Tmp.path() / "bad_docs")}, 60000);
        EXPECT_EQ(BadDocRes.ExitCode, 1) << BadDocRes.Stdout << "\n"
                                         << BadDocRes.Stderr;
        EXPECT_NE(BadDocRes.Stderr.find("INK-L0006"), std::string::npos) << BadDocRes.Stderr;
        ink::test::expectDiagnostic(ink::core::makeDiagnostic<ink::core::DiagnosticKind::ToolDocBrokenLink>({}, "bad_pkg.no_such_symbol", "mod.ink"), ink::core::DiagnosticKind::ToolDocBrokenLink);
    }
}

// Verify JUnit XML reporter strips illegal XML 1.0 control characters while preserving legal whitespace.
TEST(Stage7TestingAndDocTest, JUnitReporterSanitizesIllegalXmlControlBytes)
{
    ink::toolchain::testing::TestRunResult Summary;
    ink::toolchain::testing::TestCaseOutcome Outcome;
    Outcome.Descriptor.CanonicalTestName = "pkg::mod::ctrl_case";
    Outcome.Descriptor.PackageName = "pkg";
    Outcome.Status = ink::toolchain::testing::TestStatus::Failed;
    Outcome.CapturedStdout = std::string("ok\tline\n") + std::string("\x01\x08\x0B\x1F", 4U) + "tail";
    Outcome.FailureSummary = std::string("msg") + std::string("\x02\x0C", 2U) + "end";
    Summary.Outcomes.push_back(std::move(Outcome));

    const std::string Xml = ink::toolchain::testing::createTestReporter(ink::toolchain::testing::TestReportFormat::JUnit)->formatSummary(Summary);
    EXPECT_NE(Xml.find("ok\tline\n"), std::string::npos) << Xml;
    EXPECT_NE(Xml.find("tail"), std::string::npos) << Xml;
    EXPECT_EQ(Xml.find('\x01'), std::string::npos) << Xml;
    EXPECT_EQ(Xml.find('\x08'), std::string::npos) << Xml;
    EXPECT_EQ(Xml.find('\x0B'), std::string::npos) << Xml;
    EXPECT_EQ(Xml.find('\x1F'), std::string::npos) << Xml;
    EXPECT_EQ(Xml.find('\x02'), std::string::npos) << Xml;
    EXPECT_EQ(Xml.find('\x0C'), std::string::npos) << Xml;
}
