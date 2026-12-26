#include "../process.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/toolchain/driver/compiler_driver.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <gtest/gtest.h>

namespace ink::toolchain::driver::test
{
    // Client-visible completion distinguishes private verification, public error cancellation, early cancellation and I/O failure.
    TEST(DriverClientTest, CompletionStatusPreservesErrorPriorityAndPrivateDiagnostics)
    {
        struct CancelOnDiagnostic final : core::DiagnosticConsumer
        {
                void consume(const core::Diagnostic&) override
                {
                    Cancellation.cancel();
                }

                core::CancellationSource Cancellation;
        };
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Path = Temp.path() / "expected.ink";
        {
            std::ofstream File(Path, std::ios::binary);
            File << "// expected-error INK-T0005 @2:1..2:3\r\n0b\r\n";
            ASSERT_TRUE(File);
        }
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        CancelOnDiagnostic Consumer;
        core::ScopedDiagnosticConsumer Subscription(Diagnostics, Consumer);
        CompilerDriver Driver(Sources, Diagnostics);
        DriverCompileRequest Request;
        Request.InputFiles = {Path};
        Request.VerifyDiagnostics = true;
        Request.Cancel = Consumer.Cancellation.token();
        const auto Check = [&](int ExitCode, bool Cancelled)
        {
            const auto Result = Driver.compile(Request);
            EXPECT_EQ(Result.ExitCode, ExitCode);
            EXPECT_EQ(Result.Succeeded, ExitCode == 0);
            EXPECT_EQ(Result.Cancelled, Cancelled);
            EXPECT_TRUE(Result.EmittedFiles.empty());
            EXPECT_TRUE(Result.EmittedHirText.empty());
            EXPECT_TRUE(Result.EmittedLlvmIr.empty());
            EXPECT_FALSE(Result.BuildKey);
        };
        Check(0, false);
        EXPECT_FALSE(Request.Cancel.isCancelled());
        Request.VerifyDiagnostics = false;
        Request.EmitKinds = {EmitKind::Tokens};
        Request.OutDir = Temp.path() / "out";
        Check(1, true);
        Check(3, true);
        Request.Cancel = {};
        Request.InputFiles = {Temp.path() / "missing.ink"};
        Check(2, false);
        std::error_code Error;
        EXPECT_FALSE(std::filesystem::exists(*Request.OutDir / "expected.tokens", Error));
        EXPECT_FALSE(Error);

        // A command-line warning reaches the public consumer while verification is finishing.
        const auto Valid = Temp.path() / "valid.ink";
        {
            std::ofstream File(Valid, std::ios::binary);
            File << "public func f() -> i32 { return 1; }\n";
            ASSERT_TRUE(File);
        }
        Consumer.Cancellation = {};
        Request = {};
        Request.InputFiles = {Valid};
        Request.VerifyDiagnostics = true;
        Request.LintOverrides = {{"no_such_lint"}};
        Request.Cancel = Consumer.Cancellation.token();
        Check(3, true);
        EXPECT_TRUE(Request.Cancel.isCancelled());
    }

    // A destination that becomes invalid after preparation must prevent publication of both files and in-memory results.
    TEST(DriverClientTest, PublicationFailureWithholdsHirAndBackendResults)
    {
        struct BlockOutputOnWarning final : core::DiagnosticConsumer
        {
                void consume(const core::Diagnostic& Entry) override
                {
                    if (Entry.Kind == core::DiagnosticKind::SemaWarnUnknownLint)
                    {
                        std::error_code Error;
                        EXPECT_TRUE(std::filesystem::create_directory(Output, Error));
                        EXPECT_FALSE(Error);
                    }
                    if (Entry.Kind == core::DiagnosticKind::DriverArtifactWriteFailed)
                    {
                        WriteFailed = true;
                    }
                }

                std::filesystem::path Output;
                bool WriteFailed = false;
        };
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Path = Temp.path() / "sample.ink";
        {
            std::ofstream File(Path, std::ios::binary);
            File << "public func f() -> i32 { return 1; }\n";
            ASSERT_TRUE(File);
        }
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        BlockOutputOnWarning Consumer;
        Consumer.Output = Temp.path() / "blocked.ll";
        core::ScopedDiagnosticConsumer Subscription(Diagnostics, Consumer);
        CompilerDriver Driver(Sources, Diagnostics);
        DriverCompileRequest Request;
        Request.InputFiles = {Path};
        Request.ExplicitSysroot = Temp.path();
        Request.OutputFile = Consumer.Output;
        Request.EmitKinds = {EmitKind::Hir, EmitKind::LlvmIr};
        Request.CaptureLlvmIr = true;
        Request.LintOverrides = {{"no_such_lint"}};
        const auto Result = Driver.compile(Request);
        EXPECT_TRUE(Consumer.WriteFailed);
        EXPECT_EQ(Result.ExitCode, 2);
        EXPECT_FALSE(Result.Succeeded);
        EXPECT_FALSE(Result.Cancelled);
        ASSERT_TRUE(Result.Sysroot);
        EXPECT_TRUE(Result.Sysroot->Exists);
        EXPECT_TRUE(Result.EmittedFiles.empty());
        EXPECT_TRUE(Result.EmittedHirText.empty());
        EXPECT_TRUE(Result.EmittedLlvmIr.empty());
        EXPECT_FALSE(Result.BuildKey);
        EXPECT_TRUE(Result.RequiredCompilerSupport.empty());
        EXPECT_TRUE(Result.AssemblyCompilerSupport.empty());
        std::error_code Error;
        EXPECT_TRUE(std::filesystem::is_directory(Consumer.Output, Error));
        EXPECT_FALSE(Error);
        EXPECT_FALSE(std::filesystem::exists(Temp.path() / "sample.hir", Error));
        EXPECT_FALSE(Error);
    }

    // An independent driver client sees identical HIR with and without object emission and no HIR in object-only mode.
    TEST(DriverClientTest, EmitHirConsistencyAndObjSkipsHirPrinter)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto& TempDir = Temp.path();
        std::error_code Ec;

        const std::filesystem::path SrcPath = TempDir / "driver_sample.ink";
        {
            std::ofstream Out(SrcPath, std::ios::binary | std::ios::trunc);
            Out << "public func diff(a: i32, b: i32) -> i32\n{\n    return a - b;\n}\n";
        }

        // 1) --emit=hir
        std::string HirOnlyText;
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
            CompilerDriver Driver(Sources, Diagnostics);
            DriverCompileRequest Req;
            Req.InputFiles = {SrcPath};
            Req.OutDir = TempDir / "out_hir";
            Req.EmitKinds = {EmitKind::Hir};
            const DriverExecutionResult Res = Driver.compile(Req);
            ASSERT_EQ(Res.ExitCode, 0);
            ASSERT_TRUE(Res.Succeeded);
            ASSERT_EQ(Res.EmittedFiles.size(), 1U);
            EXPECT_EQ(Res.EmittedFiles.front(), *Req.OutDir / "driver_sample.hir");
            std::ifstream File(Res.EmittedFiles.front(), std::ios::binary);
            ASSERT_TRUE(File);
            HirOnlyText.assign(std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>());
            EXPECT_TRUE(HirOnlyText.contains("func diff"));
            EXPECT_EQ(Res.EmittedHirText, HirOnlyText);
        }

        // 2) --emit=hir,obj produces identical HIR text and emits both artifacts.
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
            CompilerDriver Driver(Sources, Diagnostics);
            DriverCompileRequest Req;
            Req.InputFiles = {SrcPath};
            Req.OutDir = TempDir / "out_both";
            Req.EmitKinds = {EmitKind::Hir, EmitKind::Obj};
            const DriverExecutionResult Res = Driver.compile(Req);
            ASSERT_EQ(Res.ExitCode, 0);
            ASSERT_TRUE(Res.Succeeded);
            EXPECT_EQ(Res.EmittedHirText, HirOnlyText);
            EXPECT_EQ(Res.EmittedFiles.size(), 2U);
            std::ifstream File(*Req.OutDir / "driver_sample.hir", std::ios::binary);
            ASSERT_TRUE(File);
            EXPECT_EQ(std::string(std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()), HirOnlyText);
        }

        // 3) --emit=obj exposes only the object file.
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
            CompilerDriver Driver(Sources, Diagnostics);
            DriverCompileRequest Req;
            Req.InputFiles = {SrcPath};
            Req.OutDir = TempDir / "out_obj";
            Req.EmitKinds = {EmitKind::Obj};
            const DriverExecutionResult Res = Driver.compile(Req);
            ASSERT_EQ(Res.ExitCode, 0);
            ASSERT_TRUE(Res.Succeeded);
            EXPECT_TRUE(Res.EmittedHirText.empty());
            EXPECT_FALSE(std::filesystem::exists(*Req.OutDir / "driver_sample.hir", Ec));
            ASSERT_FALSE(Ec);
            ASSERT_EQ(Res.EmittedFiles.size(), 1U);
            const auto Size = std::filesystem::file_size(Res.EmittedFiles.front(), Ec);
            ASSERT_FALSE(Ec);
            EXPECT_GT(Size, 0U);
            EXPECT_TRUE(Res.BuildKey.has_value());
            EXPECT_TRUE(Res.EmittedLlvmIr.empty());
            Req.CaptureLlvmIr = true;
            const auto Captured = Driver.compile(Req);
            ASSERT_TRUE(Captured.Succeeded);
            EXPECT_TRUE(Captured.EmittedLlvmIr.contains("sub i32"));
            EXPECT_EQ(Captured.EmittedFiles, Res.EmittedFiles);
        }
    }
} // namespace ink::toolchain::driver::test
