#include "ink/toolchain/driver/arguments.h"

#include <gtest/gtest.h>

namespace ink::toolchain::driver::test
{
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
        EXPECT_FALSE(Help.contains("llvm-bc"));
        EXPECT_FALSE(Help.contains("rlib"));
        for (const auto& Desc : crateDescriptors())
        {
            EXPECT_EQ(parseCrateType(Desc.Name), Desc.Kind);
            EXPECT_EQ(crateTypeName(Desc.Kind), Desc.Name);
            EXPECT_EQ(supportsCrateType(Desc.Kind), Desc.Kind == CrateType::Obj);
        }
    }

    // Invalid options return D0001 to the calling process without logging or exiting.
    TEST(OptionsClientTest, RejectsUnimplementedOrMalformedOptions)
    {
        for (const auto* Text : {"--emit=link", "--emit=obj,", "--crate-type=exe", "--crate-type=dylib", "--crate-type=rlib", "-O4", "--help=x", "--out-dir", "--unknown"})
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
} // namespace ink::toolchain::driver::test
