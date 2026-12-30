#include "../core/support/environment_test_support.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/driver/arguments.h"

#include <gtest/gtest.h>

namespace ink::toolchain::driver::test
{
    // A native macOS install must find the same sysroot after an OS update, while explicit Darwin versions remain intact.
    TEST(OptionsClientTest, KeepsDarwinSysrootStableAndHonorsExplicitVersions)
    {
        const auto Host = TargetSpecResolver::resolve({});
        ASSERT_TRUE(Host);
        if (Host->Target.os() == target::TargetOS::MacOS)
        {
            EXPECT_EQ(Host->NormalizedTriple, Host->Target.formatTriple());
        }
        const auto Versioned = TargetSpecResolver::resolve({.Triple = "aarch64-apple-darwin24.1.0"});
        ASSERT_TRUE(Versioned);
        EXPECT_EQ(Versioned->NormalizedTriple, "aarch64-apple-darwin24.1.0");
    }

    // A standalone options client can parse aliases, repeated lists, scalar overrides and lint levels without Sema.
    TEST(OptionsClientTest, ParsesAndDescribesSupportedArguments)
    {
        const std::string_view Args[] = {"--target-cpu=old", "--cpu", "generic", "-O2", "-Oz", "--crate-type=obj", "--emit=hir", "--emit", "hir,obj", "-W", "example", "main.ink"};
        const auto Request = parseDriverArguments(Args);
        ASSERT_TRUE(Request);
        EXPECT_EQ(Request->TargetInput.Cpu, "generic");
        EXPECT_EQ(Request->OptLevel, codegen::CodeGenOptLevel::Oz);
        EXPECT_EQ(Request->OutputCrateType, CrateType::Obj);
        EXPECT_EQ(Request->EmitKinds, (std::vector<EmitKind>{EmitKind::Hir, EmitKind::Obj}));
        ASSERT_EQ(Request->LintOverrides.size(), 1U);
        EXPECT_EQ(Request->LintOverrides.front().Level, core::LintOverrideLevel::Warn);
        const auto Help = buildHelpText();
        EXPECT_TRUE(Help.contains("--cpu"));
        EXPECT_TRUE(Help.contains("sarif"));
        EXPECT_TRUE(Help.contains("llvm-ir"));
        EXPECT_TRUE(Help.contains("llvm-bc"));
        EXPECT_FALSE(Help.contains("rlib"));
        EXPECT_TRUE(Help.contains("inkmeta"));
        for (const auto& Desc : crateDescriptors())
        {
            EXPECT_EQ(parseCrateType(Desc.Name), Desc.Kind);
            EXPECT_EQ(crateTypeName(Desc.Kind), Desc.Name);
            EXPECT_TRUE(supportsCrateType(Desc.Kind));
        }
        for (const auto& Desc : emitDescriptors())
        {
            EXPECT_EQ(parseEmitKind(Desc.Name), Desc.Kind);
            EXPECT_EQ(emitKindName(Desc.Kind), Desc.Name);
            EXPECT_EQ(describeEmit(Desc.Kind), &Desc);
        }
        EXPECT_EQ(parseEmitKind("inkmeta"), EmitKind::InkMeta);
        EXPECT_EQ(emitKindName(EmitKind::InkMeta), "inkmeta");
        EXPECT_EQ(parseCrateType("bin"), CrateType::Bin);
        EXPECT_EQ(parseCrateType("lib"), CrateType::Lib);
    }

    // Unknown values have no descriptor or spelling and cannot select an output.
    TEST(OptionsClientTest, RejectsUnknownDescriptorNamesAndKinds)
    {
        constexpr auto UnknownCrate = static_cast<CrateType>(0xFFU);
        constexpr auto UnknownEmit = static_cast<EmitKind>(0xFFU);
        EXPECT_FALSE(parseCrateType("unknown"));
        EXPECT_FALSE(supportsCrateType(UnknownCrate));
        EXPECT_EQ(crateTypeName(UnknownCrate), "unknown");
        EXPECT_FALSE(parseEmitKind("unknown"));
        EXPECT_EQ(describeEmit(UnknownEmit), nullptr);
        EXPECT_EQ(emitKindName(UnknownEmit), "unknown");
    }

    // Invalid options return D0001 to the calling process without logging or exiting.
    TEST(OptionsClientTest, RejectsUnimplementedOrMalformedOptions)
    {
        for (const auto* Text : {"--emit=obj,", "--crate-type=exe", "-O4", "--help=x", "--out-dir", "--unknown", "-", "-oout", "--emit=", "--version=false", "--help=", "--verify-diagnostics=on"})
        {
            const std::string_view Args[] = {Text};
            const auto Request = parseDriverArguments(Args);
            ASSERT_FALSE(Request) << Text;
            EXPECT_EQ(Request.error().Kind, core::DiagnosticKind::DriverInvalidArgument);
        }
    }

    // Response-file '@' expansion must not trigger on option values, after '--', or on quoted tokens, and '-O 2' works cleanly.
    TEST(OptionsClientTest, PreservesOptionValuesDoubleDashAndSeparateOptimizeLevel)
    {
        const std::string_view Args[] = {"-o", "@out.obj", "-O", "2", "--", "-dash.ink", "@not_a_response.ink"};
        const auto Request = parseDriverArguments(Args);
        ASSERT_TRUE(Request);
        ASSERT_TRUE(Request->OutputFile.has_value());
        EXPECT_EQ(*Request->OutputFile, std::filesystem::path("@out.obj"));
        EXPECT_EQ(Request->OptLevel, codegen::CodeGenOptLevel::O2);
        ASSERT_EQ(Request->InputFiles.size(), 2U);
        EXPECT_EQ(Request->InputFiles[0], std::filesystem::path("-dash.ink"));
        EXPECT_EQ(Request->InputFiles[1], std::filesystem::path("@not_a_response.ink"));
    }

    // Alias normalization preserves scalar precedence, option-like values, and diagnostic style on later errors.
    TEST(OptionsClientTest, ResolvesAliasesAndKeepsPartialDiagnosticSettings)
    {
        const std::string_view Args[] = {"-h", "-V", "--package=old", "--package-name", "new", "--cpu=generic", "-o", "--", "--emit=hir", "--emit=obj"};
        const auto Request = parseDriverArguments(Args);
        ASSERT_TRUE(Request);
        EXPECT_TRUE(Request->ShowHelp);
        EXPECT_TRUE(Request->ShowVersion);
        EXPECT_EQ(Request->PackageName, "new");
        EXPECT_EQ(Request->TargetInput.Cpu, "generic");
        EXPECT_EQ(Request->OutputFile, std::filesystem::path("--"));
        EXPECT_EQ(Request->EmitKinds, (std::vector<EmitKind>{EmitKind::Hir, EmitKind::Obj}));
        const std::string_view Invalid[] = {"--error-format=json", "--color", "never", "--bad"};
        auto Style = core::DiagnosticOutputStyle::Human;
        auto Color = core::ColorPolicy::Auto;
        ASSERT_FALSE(parseDriverArguments(Invalid, {}, &Style, &Color));
        EXPECT_EQ(Style, core::DiagnosticOutputStyle::JsonLines);
        EXPECT_EQ(Color, core::ColorPolicy::Never);
    }

    // Verify declarative OptionParser flags, aliases, joined short options, ranges, choices, passthrough args, and strict parseConfigOverride.
    TEST(OptionsClientTest, DeclarativeOptionParserAndStrictConfigOverrides)
    {
        cli::OptionParser Parser("Usage: demo [OPTIONS]");
        bool Flag = false;
        std::string OptLevel;
        std::vector<std::string> SearchDirs;
        std::vector<std::string> Features;
        std::vector<std::pair<std::string, std::string>> Pairs;
        std::uint32_t Jobs = 0U;
        enum class Mode : std::uint8_t
        {
            Fast,
            Slow,
        };
        Mode SelectedMode = Mode::Fast;
        static constexpr cli::Choice<Mode> Modes[] = {
            {"fast", Mode::Fast},
            {"slow", Mode::Slow},
        };

        Parser.flag("-f,--flag", Flag, "Enable flag");
        Parser.string("-O,--opt", "<LEVEL>", OptLevel, "Optimization level", true);
        Parser.repeatableString("-L", "<DIR>", SearchDirs, "Library directory", true);
        Parser.commaList("--features", "<LIST>", Features, "Feature list", true);
        Parser.keyValue("--define", "<K=V>", Pairs, "Key-value pair");
        Parser.uint32("-j,--jobs", "<N>", Jobs, "Job count", 1U, 64U);
        Parser.choice("--mode", "<fast|slow>", Modes, SelectedMode, "Execution mode");

        const std::string_view Args[] = {"-f", "-O2", "-L/tmp/lib", "--features=a,b", "--define", "k=v", "--jobs=8", "--mode=slow", "pos.ink", "--", "--raw-child"};
        const auto Parsed = Parser.parse(Args, cli::OptionParseOptions{.CaptureDoubleDashTail = true});
        ASSERT_TRUE(Parsed.has_value());
        EXPECT_TRUE(Flag);
        EXPECT_EQ(OptLevel, "2");
        EXPECT_EQ(SearchDirs, (std::vector<std::string>{"/tmp/lib"}));
        EXPECT_EQ(Features, (std::vector<std::string>{"a", "b"}));
        ASSERT_EQ(Pairs.size(), 1U);
        EXPECT_EQ(Pairs[0].first, "k");
        EXPECT_EQ(Pairs[0].second, "v");
        EXPECT_EQ(Jobs, 8U);
        EXPECT_EQ(SelectedMode, Mode::Slow);
        EXPECT_EQ(Parsed->Positionals, (std::vector<std::string>{"pos.ink"}));
        EXPECT_EQ(Parsed->PassthroughArgs, (std::vector<std::string>{"--raw-child"}));
        EXPECT_TRUE(Parser.helpText().contains("--features"));

        const std::string_view OutOfRange[] = {"--jobs=99"};
        EXPECT_FALSE(Parser.parse(OutOfRange).has_value());
        const std::string_view BadChoice[] = {"--mode=unknown"};
        EXPECT_FALSE(Parser.parse(BadChoice).has_value());
        const std::string_view BadComma[] = {"--features=a,"};
        EXPECT_FALSE(Parser.parse(BadComma).has_value());
        const std::string_view Unknown[] = {"--nope"};
        EXPECT_FALSE(Parser.parse(Unknown).has_value());

        const auto BoolOk = parseConfigOverride("a.b=bool:true");
        ASSERT_TRUE(BoolOk.has_value());
        EXPECT_EQ(BoolOk->Key, "a.b");
        EXPECT_EQ(std::get<bool>(BoolOk->Value), true);
        EXPECT_FALSE(parseConfigOverride("a.b=bool:invalid").has_value());
        EXPECT_FALSE(parseConfigOverride("a.b=int:notanint").has_value());
        const auto StrOk = parseConfigOverride("a.b=str:true");
        ASSERT_TRUE(StrOk.has_value());
        EXPECT_EQ(std::get<std::string>(StrOk->Value), "true");
    }

    // Verify all seven dedicated inkc resource-limit flags parse and resolve cleanly into ResolvedRequestConfig.
    TEST(OptionsClientTest, ParsesAndResolvesAllSevenResourceLimitFlags)
    {
        const std::string_view Args[] = {
            "--comptime-max-steps=1234",
            "--comptime-max-call-depth=56",
            "--comptime-max-heap-bytes=65536",
            "--comptime-max-heap-slots=789",
            "--template-max-depth=44",
            "--preproc-max-depth=33",
            "--parser-max-depth=222",
            "main.ink",
        };
        const auto Request = parseDriverArguments(Args);
        ASSERT_TRUE(Request.has_value());
        const auto Resolved = Request->LimitOverrides.resolve(core::ConfigEnvironmentSnapshot{});
        ASSERT_TRUE(Resolved.has_value());
        EXPECT_EQ(Resolved->Sema.ComptimeMaxSteps, 1234U);
        EXPECT_EQ(Resolved->Sema.ComptimeMaxCallDepth, 56U);
        EXPECT_EQ(Resolved->Sema.ComptimeMaxHeapBytes, 65536U);
        EXPECT_EQ(Resolved->Sema.ComptimeMaxHeapSlots, 789U);
        EXPECT_EQ(Resolved->Sema.TemplateMaxInstantiationDepth, 44U);
        EXPECT_EQ(Resolved->Frontend.PreprocessorMaxNestingDepth, 33U);
        EXPECT_EQ(Resolved->Frontend.ParserMaxRecursionDepth, 222U);
    }

    // Color policy honors structured output formats, explicit overrides, NO_COLOR, and dumb terminals.
    TEST(OptionsClientTest, UseColorRespectsFormatPolicyAndEnvironment)
    {
        using core::ColorPolicy;
        using core::DiagnosticOutputStyle;

        EXPECT_FALSE(cli::useColor(DiagnosticOutputStyle::JsonLines, ColorPolicy::Always));
        EXPECT_FALSE(cli::useColor(DiagnosticOutputStyle::Sarif210, ColorPolicy::Always));
        EXPECT_FALSE(cli::useColor(DiagnosticOutputStyle::Human, ColorPolicy::Never));
        EXPECT_FALSE(cli::useColor(DiagnosticOutputStyle::Short, ColorPolicy::Never));
        EXPECT_TRUE(cli::useColor(DiagnosticOutputStyle::Human, ColorPolicy::Always));
        EXPECT_TRUE(cli::useColor(DiagnosticOutputStyle::Short, ColorPolicy::Always));

        {
            core::test::ScopedEnvironmentVariable NoColor("NO_COLOR");
            ASSERT_TRUE(NoColor.set("1"));
            EXPECT_FALSE(cli::useColor(DiagnosticOutputStyle::Human, ColorPolicy::Auto));
            EXPECT_FALSE(cli::useColor(DiagnosticOutputStyle::Short, ColorPolicy::Auto));
        }
        {
            core::test::ScopedEnvironmentVariable NoColor("NO_COLOR");
            core::test::ScopedEnvironmentVariable Term("TERM");
            ASSERT_TRUE(NoColor.set(nullptr));
            ASSERT_TRUE(Term.set("dumb"));
            EXPECT_FALSE(cli::useColor(DiagnosticOutputStyle::Human, ColorPolicy::Auto));
        }
    }
} // namespace ink::toolchain::driver::test
