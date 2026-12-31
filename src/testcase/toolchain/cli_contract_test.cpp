#include "../process.h"
#include "ink/core/diagnostic/tool_exit_code.h"

#include <fstream>
#include <string_view>

#include <gtest/gtest.h>

namespace ink::toolchain::test
{
    namespace
    {
        using ink::core::ToolExitCode;
        using ink::test::runProcess;

        constexpr const char* PublicTools[] = {
            INK_TEST_INK_EXE,
            INK_TEST_INKC_EXE,
            INK_TEST_INK_LINK_EXE,
            INK_TEST_INK_LINT_EXE,
            INK_TEST_INK_FMT_EXE,
            INK_TEST_INK_TEST_EXE,
            INK_TEST_INK_DOC_EXE,
            INK_TEST_INK_FFI_EXE,
            INK_TEST_INK_META_EXE,
            INK_TEST_INK_DEMANGLE_EXE,
            INK_TEST_INK_STD_BUILD_EXE,
            INK_TEST_INK_LSP_EXE,
            INK_TEST_INKUP_EXE,
        };

        void expectJsonErrorCode(const ink::test::ProcessResult& Result, std::string_view ExpectedCode)
        {
            ASSERT_TRUE(Result.Exited);
            EXPECT_EQ(Result.ExitCode, ToolExitCode::InvocationFailed) << Result.Stderr;
            EXPECT_TRUE(Result.Stdout.empty()) << Result.Stdout;
            EXPECT_TRUE(Result.Stderr.starts_with('{')) << Result.Stderr;
            EXPECT_TRUE(Result.Stderr.contains(ExpectedCode)) << Result.Stderr;
            EXPECT_FALSE(Result.Stderr.contains('\x1b'));
        }

        void expectJsonArgumentError(const ink::test::ProcessResult& Result)
        {
            expectJsonErrorCode(Result, "INK-D0001");
        }
    } // namespace

    // Lowercase -v requests logging while uppercase -V still selects the version on every public executable.
    TEST(CliContractTest, VerboseIsDistinctFromVersion)
    {
        for (const auto* Tool : PublicTools)
        {
            SCOPED_TRACE(Tool);
            const auto Help = runProcess(Tool, {"-v", "--help"});
            ASSERT_TRUE(Help.Exited);
            EXPECT_EQ(Help.ExitCode, ToolExitCode::Success) << Help.Stderr;
            EXPECT_FALSE(Help.Stdout.empty());
            const auto Version = runProcess(Tool, {"-V"});
            EXPECT_EQ(Version.ExitCode, ToolExitCode::Success) << Version.Stderr;
            EXPECT_FALSE(Version.Stdout.empty());
            EXPECT_NE(Version.Stdout, Help.Stdout);
        }
    }

    // Both joined and separate common option values must be validated, with errors honoring the selected diagnostic stream.
    TEST(CliContractTest, InvalidColorIsNeverSilentlyCoercedToAuto)
    {
        for (const auto* Tool : PublicTools)
        {
            SCOPED_TRACE(Tool);
            expectJsonArgumentError(runProcess(Tool, {"--error-format=json", "--color", "nonsense"}));
        }
        expectJsonArgumentError(runProcess(INK_TEST_INK_LINT_EXE, {"--error-format", "json", "--color=nonsense", "--list-rules"}));
        expectJsonArgumentError(runProcess(INK_TEST_INK_FFI_EXE, {"import-header", "--error-format=json", "--color=nonsense"}));
    }

    // The outer dispatcher must preserve the order of inherited options and subcommand overrides.
    TEST(CliContractTest, DispatchKeepsGlobalOptionsAndOverrides)
    {
        for (const auto* Command : {"fmt", "lint", "test", "doc", "meta", "ffi", "link", "demangle", "lsp"})
        {
            SCOPED_TRACE(Command);
            expectJsonArgumentError(runProcess(INK_TEST_INK_EXE, {"--error-format", "json", "--color=always", Command, "--bad"}));
        }
        expectJsonArgumentError(runProcess(INK_TEST_INK_EXE, {"--error-format=short", "fmt", "--error-format=json", "--bad"}));
    }

    // Standalone FFI expands response files once. Dispatch preserves quoted @ literals and data after the Clang boundary.
    TEST(CliContractTest, FfiResponseFilesAreExpandedExactlyOnce)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Response = Temp.path() / "cli args.rsp";
        const auto Missing = "@" + ink::test::pathString(Temp.path() / "missing.rsp");
        const auto MissingResult = runProcess(INK_TEST_INK_FFI_EXE, {Missing});
        ASSERT_EQ(MissingResult.ExitCode, ToolExitCode::InvocationFailed);
        EXPECT_TRUE(MissingResult.Stderr.contains("INK-D0003")) << MissingResult.Stderr;
        {
            std::ofstream Output(Response, std::ios::binary);
            Output << "ffi import-header --error-format=json \"@unreadable-quoted-path\" --";
            ASSERT_TRUE(Output.good());
        }
        expectJsonErrorCode(runProcess(INK_TEST_INK_EXE, {"@" + ink::test::pathString(Response), Missing, "", "--"}), "INK-D0002");
        expectJsonErrorCode(runProcess(INK_TEST_INK_FFI_EXE, {"import-header", "--error-format=json", "--", Missing, ""}), "INK-D0002");
    }

    // Logs and compiler timings cannot share the structured diagnostic stream.
    TEST(CliContractTest, StructuredDiagnosticsRequireAnIndependentLogDestination)
    {
        for (const auto* Tool : {INK_TEST_INK_LINK_EXE, INK_TEST_INK_FMT_EXE, INK_TEST_INK_LINT_EXE, INK_TEST_INK_TEST_EXE, INK_TEST_INK_DOC_EXE})
        {
            SCOPED_TRACE(Tool);
            expectJsonArgumentError(runProcess(Tool, {"--verbose", "--error-format=json"}));
        }
        expectJsonArgumentError(runProcess(INK_TEST_INKC_EXE, {"--time-passes", "--error-format=json"}));
    }

    // Verify early response-file errors honor --error-format=json, invalid bool config overrides are rejected, and inkup rejects unknown subcommand flags while accepting --installed.
    TEST(CliContractTest, PrescanResponseErrorsStrictConfigAndInkupFlags)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const std::string MissingRsp = "@" + ink::test::pathString(Temp.path() / "does_not_exist.rsp");

        // Early --error-format=json must apply to response-file expansion failures (INK-D0003).
        const auto RspRes = runProcess(INK_TEST_INK_EXE, {"--error-format=json", MissingRsp});
        ASSERT_TRUE(RspRes.Exited);
        EXPECT_EQ(RspRes.ExitCode, ToolExitCode::InvocationFailed);
        EXPECT_TRUE(RspRes.Stderr.starts_with('{')) << RspRes.Stderr;
        EXPECT_TRUE(RspRes.Stderr.contains("INK-D0003")) << RspRes.Stderr;

        // Invalid typed boolean config override must fail with INK-D0008 rather than silently coercing to false.
        const auto BadCfg = runProcess(INK_TEST_INK_EXE, {"build", "--error-format=json", "--config", "app.flag=bool:invalid"});
        ASSERT_TRUE(BadCfg.Exited);
        EXPECT_EQ(BadCfg.ExitCode, ToolExitCode::InvocationFailed);
        EXPECT_TRUE(BadCfg.Stderr.starts_with('{')) << BadCfg.Stderr;
        EXPECT_TRUE(BadCfg.Stderr.contains("INK-D0008")) << BadCfg.Stderr;

        // inkup subcommands must reject unknown flags with structured JSON diagnostics.
        expectJsonArgumentError(runProcess(INK_TEST_INKUP_EXE, {"--error-format=json", "target", "list", "--unknown-flag"}));

        // inkup target list --installed is recognized as a valid flag (fails on missing active toolchain, not INK-D0001).
        const auto InstalledFlag = runProcess(INK_TEST_INKUP_EXE, {"--error-format=json", "--ink-home", ink::test::pathString(Temp.path() / "home"), "target", "list", "--installed"});
        ASSERT_TRUE(InstalledFlag.Exited);
        EXPECT_FALSE(InstalledFlag.Stderr.contains("INK-D0001")) << InstalledFlag.Stderr;
    }

    // Human CLI invocation errors omit synthetic unknown filenames, suppress ANSI escapes on piped stderr, and include a help hint.
    TEST(CliContractTest, HumanCliErrorsOmitUnknownPrefixSuppressPipedColorAndHintHelp)
    {
        const auto UnknownOpt = runProcess(INK_TEST_INKC_EXE, {"-i", "missing.ink", "-S"});
        ASSERT_TRUE(UnknownOpt.Exited);
        EXPECT_EQ(UnknownOpt.ExitCode, ToolExitCode::InvocationFailed);
        EXPECT_TRUE(UnknownOpt.Stdout.empty()) << UnknownOpt.Stdout;
        EXPECT_TRUE(UnknownOpt.Stderr.starts_with("error[INK-D0001]: ")) << UnknownOpt.Stderr;
        EXPECT_FALSE(UnknownOpt.Stderr.contains("<unknown>")) << UnknownOpt.Stderr;
        EXPECT_FALSE(UnknownOpt.Stderr.contains('\x1b')) << UnknownOpt.Stderr;
        EXPECT_TRUE(UnknownOpt.Stderr.contains("note: run 'inkc --help' for usage")) << UnknownOpt.Stderr;

        const auto MissingInput = runProcess(INK_TEST_INKC_EXE, {});
        ASSERT_TRUE(MissingInput.Exited);
        EXPECT_EQ(MissingInput.ExitCode, ToolExitCode::InvocationFailed);
        EXPECT_TRUE(MissingInput.Stderr.starts_with("error[INK-D0002]: ")) << MissingInput.Stderr;
        EXPECT_FALSE(MissingInput.Stderr.contains("<unknown>")) << MissingInput.Stderr;
        EXPECT_FALSE(MissingInput.Stderr.contains('\x1b')) << MissingInput.Stderr;
        EXPECT_TRUE(MissingInput.Stderr.contains("note: run 'inkc --help' for usage")) << MissingInput.Stderr;

        const auto ForcedColor = runProcess(INK_TEST_INKC_EXE, {"--color=always", "-i"});
        ASSERT_TRUE(ForcedColor.Exited);
        EXPECT_EQ(ForcedColor.ExitCode, ToolExitCode::InvocationFailed);
        EXPECT_TRUE(ForcedColor.Stderr.starts_with("\x1b[1;31merror[INK-D0001]\x1b[0m: ")) << ForcedColor.Stderr;
        EXPECT_FALSE(ForcedColor.Stderr.contains("<unknown>")) << ForcedColor.Stderr;
        EXPECT_TRUE(ForcedColor.Stderr.contains("\x1b[1;36mnote\x1b[0m: run 'inkc --help' for usage")) << ForcedColor.Stderr;

        const auto ShortError = runProcess(INK_TEST_INKC_EXE, {"--error-format=short", "-i"});
        ASSERT_TRUE(ShortError.Exited);
        EXPECT_EQ(ShortError.ExitCode, ToolExitCode::InvocationFailed);
        EXPECT_TRUE(ShortError.Stderr.starts_with("error[INK-D0001]: ")) << ShortError.Stderr;
        EXPECT_FALSE(ShortError.Stderr.contains("<unknown>")) << ShortError.Stderr;
        EXPECT_FALSE(ShortError.Stderr.contains("--help")) << ShortError.Stderr;
    }
} // namespace ink::toolchain::test
