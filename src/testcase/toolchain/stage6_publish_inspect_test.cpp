#include "../diagnostic_coverage.h"
#include "../process.h"
#include "ink/codegen/package_compiler.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/context.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/driver/compiler_driver.h"
#include "ink/toolchain/inspect/abi_differ.h"
#include "ink/toolchain/inspect/meta_inspector.h"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace ink::toolchain::test
{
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
            ASSERT_TRUE(Out.good());
            Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
            Out.close();
            ASSERT_TRUE(Out.good());
        }

        std::string readTextFile(const fs::path& Path)
        {
            std::ifstream In(Path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
        }

        codegen::PackageBuildOptions makeSimpleBuildOptions(const std::string& PkgName, const fs::path& SrcPath, const fs::path& OutMeta, const fs::path& OutObj)
        {
            codegen::PackageBuildOptions Opts;
            Opts.PackageName = PkgName;
            Opts.PackageSemVer = "1.0.0";
            Opts.PackageRootDir = ink::test::pathString(SrcPath.parent_path());
            Opts.SourceFilePaths = {ink::test::pathString(SrcPath)};
            Opts.SessionOptions.SingleFileRootSource = ink::test::pathString(SrcPath);
            Opts.SessionOptions.Mode = sema::BootstrapMode::NoCore;
            Opts.Target = target::TargetContext::native();
            Opts.OptLevel = codegen::CodeGenOptLevel::O0;
            Opts.DebugInfo = codegen::DebugInfoLevel::None;
            Opts.OutputInkMetaPath = ink::test::pathString(OutMeta);
            Opts.OutputCodeArtifactPath = ink::test::pathString(OutObj);
            return Opts;
        }
    } // namespace

    // Verify DebugInfoEmitter produces CodeView/DWARF metadata for line-tables and full levels along with bitcode and host entry adapter.
    TEST(Stage6PublishInspectTest, DebugInfoBitcodeAndHostEntryAdapterEmission)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const fs::path MainSrc = Temp.path() / "app.ink";
        writeTextFile(MainSrc, "struct Pair { public var a: i32; public var b: i32; }\n"
                               "public func main() -> i32 {\n"
                               "    var p = Pair(a = 10, b = 32);\n"
                               "    return p.a + p.b;\n"
                               "}\n");

        core::SourceManager Sources;
        core::CollectingDiagnosticConsumer Collector;
        core::DiagnosticEngine Diags(Sources);
        core::ScopedDiagnosticConsumer Sub(Diags, Collector);
        driver::CompilerDriver Driver(Sources, Diags);

        driver::DriverCompileRequest Req;
        Req.InputFiles = {MainSrc};
        Req.PackageName = "app";
        Req.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        Req.OutputCrateType = driver::CrateType::Bin;
        Req.DebugInfo = codegen::DebugInfoLevel::Full;
        Req.OutDir = Temp.path() / "out";
        Req.EmitKinds = {driver::EmitKind::LlvmIr, driver::EmitKind::LlvmBc, driver::EmitKind::Obj, driver::EmitKind::InkMeta, driver::EmitKind::DepInfo, driver::EmitKind::ExpandedAst};
        Req.CaptureLlvmIr = true;
        Req.TimePasses = true;

        const auto Res = Driver.compile(Req);
        ASSERT_EQ(Res.ExitCode, 0);
        ASSERT_TRUE(Res.Succeeded);
        EXPECT_TRUE(Res.EmittedLlvmIr.contains("DISubprogram"));
        EXPECT_TRUE(Res.EmittedLlvmIr.contains("DICompileUnit"));
        EXPECT_TRUE(Res.EmittedLlvmIr.contains("Debug Info Version"));
        EXPECT_TRUE(Res.EmittedLlvmIr.contains("define dso_local i32 @") || Res.EmittedLlvmIr.contains("define i32 @"));
        EXPECT_FALSE(Res.PassTimingsMicros.empty());

        std::error_code Ec;
        EXPECT_GT(fs::file_size(*Req.OutDir / "app.bc", Ec), 0U);
        EXPECT_FALSE(Ec);
        const std::string DepText = readTextFile(*Req.OutDir / "app.d");
        EXPECT_TRUE(DepText.contains("app.ink"));

        ASSERT_TRUE(Res.PublishedInkMetaPath.has_value());
        inkmeta::PackageStoreRegistry Reg;
        auto Root = Reg.loadInspectionRoot(ink::test::pathString(*Res.PublishedInkMetaPath));
        ASSERT_TRUE(Root.has_value());
        auto HasEntry = (*Root)->hasProgramEntryAdapter();
        ASSERT_TRUE(HasEntry.has_value());
        EXPECT_TRUE(*HasEntry);
    }

    // Verify PackageCompiler generational publish, sourceless consumption, incremental reuse with warning replay, archive callback, fallback, and permit rejection.
    TEST(Stage6PublishInspectTest, PackageCompilerPublishConsumeIncrementalFallbackAndArchiveSwitch)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const fs::path LibSrc = Temp.path() / "libsrc" / "mathlib.ink";
        const fs::path AppSrc = Temp.path() / "appsrc" / "consumer.ink";
        writeTextFile(LibSrc, "public func mulAdd(a: i32, b: i32, c: i32) -> i32 {\n"
                              "    var unused_local: i32 = 1;\n"
                              "    return a * b + c;\n"
                              "}\n");
        writeTextFile(AppSrc, "import mathlib;\n"
                              "public func run() -> i32 {\n"
                              "    return mathlib.mulAdd(6, 7, 0);\n"
                              "}\n");

        const fs::path LibMeta = Temp.path() / "out" / "mathlib.inkmeta";
        const fs::path LibObj = Temp.path() / "out" / "mathlib.obj";
        const fs::path AppMeta = Temp.path() / "out" / "consumer.inkmeta";
        const fs::path AppObj = Temp.path() / "out" / "consumer.obj";

        // 1) Initial publish of mathlib (produces unused variable warning).
        std::array<std::uint8_t, 16> FirstUuid{};
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diags(Sources);
            core::ScopedDiagnosticConsumer Sub(Diags, Collector);
            frontend::FrontendContext Frontend(Sources, Diags);
            codegen::PackageCompiler Compiler(Frontend);
            auto Opts = makeSimpleBuildOptions("mathlib", LibSrc, LibMeta, LibObj);
            const auto Built = Compiler.compilePackage(Opts);
            ASSERT_TRUE(Built.Succeeded);
            EXPECT_FALSE(Built.ReusedIncrementalCache);
            ASSERT_NE(Built.PublishedPackage, nullptr);
            std::copy(Built.PublishedPackage->buildUuid().begin(), Built.PublishedPackage->buildUuid().end(), FirstUuid.begin());
            bool SawUnusedWarn = false;
            for (const auto& D : Collector.diagnostics())
            {
                if (D.Kind == core::DiagnosticKind::SemaWarnUnusedVariable)
                {
                    SawUnusedWarn = true;
                }
            }
            EXPECT_TRUE(SawUnusedWarn);
        }

        // 2) Incremental rebuild hits cache and replays committed warning cleanly.
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diags(Sources);
            core::ScopedDiagnosticConsumer Sub(Diags, Collector);
            frontend::FrontendContext Frontend(Sources, Diags);
            codegen::PackageCompiler Compiler(Frontend);
            auto Opts = makeSimpleBuildOptions("mathlib", LibSrc, LibMeta, LibObj);
            const auto Built = Compiler.compilePackage(Opts);
            ASSERT_TRUE(Built.Succeeded);
            EXPECT_TRUE(Built.ReusedIncrementalCache);
            ASSERT_NE(Built.PublishedPackage, nullptr);
            EXPECT_TRUE(std::equal(FirstUuid.begin(), FirstUuid.end(), Built.PublishedPackage->buildUuid().begin()));
            bool ReplayedWarn = false;
            for (const auto& D : Collector.diagnostics())
            {
                if (D.Kind == core::DiagnosticKind::SemaWarnUnusedVariable)
                {
                    ReplayedWarn = true;
                }
            }
            EXPECT_TRUE(ReplayedWarn);
        }

        // 3) Stale publication permit returns NeedsReschedule without delivering warnings.
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diags(Sources);
            core::ScopedDiagnosticConsumer Sub(Diags, Collector);
            frontend::FrontendContext Frontend(Sources, Diags);
            codegen::PackageCompiler Compiler(Frontend);
            auto Opts = makeSimpleBuildOptions("mathlib", LibSrc, LibMeta, LibObj);
            Opts.AcquirePublicationPermit = [](const inkmeta::PackageStoreRegistry&) -> std::unique_ptr<codegen::PublicationPermit>
            {
                return nullptr;
            };
            const auto Built = Compiler.compilePackage(Opts);
            EXPECT_FALSE(Built.Succeeded);
            EXPECT_TRUE(Built.NeedsReschedule);
            EXPECT_TRUE(Collector.diagnostics().empty());
        }

        // 4) Switching to BuildCompanionArchive invalidates ObjectFile cache and publishes StaticArchive.
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diags(Sources);
            core::ScopedDiagnosticConsumer Sub(Diags, Collector);
            frontend::FrontendContext Frontend(Sources, Diags);
            codegen::PackageCompiler Compiler(Frontend);
            auto Opts = makeSimpleBuildOptions("mathlib", LibSrc, LibMeta, Temp.path() / "out" / "mathlib.lib");
            bool ArchiveCalled = false;
            Opts.BuildCompanionArchive = [&](std::string_view ObjPath, std::string_view ArchivePath) -> std::expected<void, core::Diagnostic>
            {
                ArchiveCalled = true;
                std::error_code Ec;
                fs::copy_file(core::pathFromUtf8(ObjPath).value(), core::pathFromUtf8(ArchivePath).value(), fs::copy_options::overwrite_existing, Ec);
                return {};
            };
            const auto Built = Compiler.compilePackage(Opts);
            ASSERT_TRUE(Built.Succeeded);
            EXPECT_FALSE(Built.ReusedIncrementalCache);
            EXPECT_TRUE(ArchiveCalled);
            ASSERT_NE(Built.PublishedPackage, nullptr);
            ASSERT_FALSE(Built.PublishedPackage->companionArtifacts().empty());
            EXPECT_EQ(Built.PublishedPackage->companionArtifacts().front().Kind, inkmeta::CompanionArtifactKind::StaticArchive);
        }

        // 5) Delete lib source completely and compile consumer via DependencySourceFallback pointing to published LibMeta.
        std::error_code RmEc;
        fs::remove(LibSrc, RmEc);
        ASSERT_FALSE(fs::exists(LibSrc, RmEc));
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diags(Sources);
            core::ScopedDiagnosticConsumer Sub(Diags, Collector);
            frontend::FrontendContext Frontend(Sources, Diags);
            codegen::PackageCompiler Compiler(Frontend);
            auto Opts = makeSimpleBuildOptions("consumer", AppSrc, AppMeta, AppObj);
            Opts.Dependencies = {{"mathlib", ink::test::pathString(Temp.path() / "out" / "missing_mathlib.inkmeta"), true}};
            bool FallbackInvoked = false;
            Opts.DependencySourceFallback = [&](const codegen::FailedDependency& Failed) -> std::expected<std::string, core::Diagnostic>
            {
                FallbackInvoked = true;
                EXPECT_EQ(Failed.ExpectedPackageName, "mathlib");
                return ink::test::pathString(LibMeta);
            };
            const auto Built = Compiler.compilePackage(Opts);
            EXPECT_TRUE(FallbackInvoked);
            EXPECT_FALSE(Collector.hasErrors());
            std::string DiagSummary;
            for (const auto& D : Collector.diagnostics())
            {
                DiagSummary += std::string(D.code()) + ": ";
                for (const auto& A : D.Arguments)
                {
                    if (const auto* S = std::get_if<std::string>(&A.Value))
                    {
                        DiagSummary += *S + " ";
                    }
                }
                DiagSummary += "\n";
            }
            ASSERT_TRUE(Built.Succeeded) << DiagSummary;
            ASSERT_NE(Built.PublishedPackage, nullptr);
            EXPECT_EQ(Built.PublishedPackage->dependentPackages().size(), 1U);
            EXPECT_EQ(Built.PublishedPackage->dependentPackages().front().PackageName, "mathlib");
            EXPECT_TRUE(Built.PublishedPackage->dependentPackages().front().IsDirect);
        }
    }

    // A new dependency or visibility change must not inherit the old manifest even when no source bytes change.
    TEST(Stage6PublishInspectTest, IncrementalReuseRequiresExactDependencyEdges)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Compile = [&](const codegen::PackageBuildOptions& Options)
        {
            core::SourceManager Sources;
            core::DiagnosticEngine Diagnostics(Sources);
            frontend::FrontendContext Frontend(Sources, Diagnostics);
            const auto Result = codegen::PackageCompiler(Frontend).compilePackage(Options);
            return std::pair{Result.Succeeded, Result.ReusedIncrementalCache};
        };
        const auto Input = Temp.path() / "app.ink";
        const auto Library = Temp.path() / "library.ink";
        writeTextFile(Input, "public func answer() -> i32 { return 42; }\n");
        writeTextFile(Library, "public func value() -> i32 { return 5; }\n");
        const auto Dependency = makeSimpleBuildOptions("library", Library, Temp.path() / "library.inkmeta", Temp.path() / "library.obj");
        auto Options = makeSimpleBuildOptions("app", Input, Temp.path() / "app.inkmeta", Temp.path() / "app.obj");
        const std::pair Fresh{true, false};
        const std::pair Hit{true, true};
        ASSERT_EQ(Compile(Dependency), Fresh);
        ASSERT_EQ(Compile(Options), Fresh);
        EXPECT_EQ(Compile(Options), Hit);
        Options.Dependencies = {{"library", Dependency.OutputInkMetaPath, true}};
        EXPECT_EQ(Compile(Options), Fresh);
        EXPECT_EQ(Compile(Options), Hit);
        Options.Dependencies.front().IsDirect = false;
        EXPECT_EQ(Compile(Options), Fresh);
        EXPECT_EQ(Compile(Options), Hit);
    }

    // The object-only path must re-deliver cached bytes, and HIR still requires fresh intermediate results.
    TEST(Stage6PublishInspectTest, DriverObjectDeliveryAndMixedOutputs)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Input = Temp.path() / "mathlib.ink";
        writeTextFile(Input, "public func answer() -> i32 { return 42; }\n");
        driver::DriverCompileRequest Request;
        Request.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        Request.InputFiles = {Input};
        Request.EmitKinds = {driver::EmitKind::Obj};
        Request.OutDir = Temp.path() / "cache";
        Request.OutputFile = Temp.path() / "delivered.obj";
        Request.TimePasses = true;
        const auto Compile = [&]()
        {
            core::SourceManager Sources;
            core::DiagnosticEngine Diagnostics(Sources);
            return driver::CompilerDriver(Sources, Diagnostics).compile(Request);
        };
        const auto Cold = Compile();
        ASSERT_TRUE(Cold.Succeeded);
        ASSERT_TRUE(Cold.PublishedInkMetaPath);
        EXPECT_FALSE(Cold.ReusedIncrementalCache);
        EXPECT_EQ(Cold.EmittedFiles, std::vector<fs::path>{*Request.OutputFile});
        EXPECT_TRUE(Cold.StdoutText.empty());
        EXPECT_FALSE(Cold.PassTimingsMicros.empty());
        const auto Bytes = readTextFile(*Request.OutputFile);
        ASSERT_FALSE(Bytes.empty());
        writeTextFile(*Request.OutputFile, "previous delivery");
        const auto Hit = Compile();
        ASSERT_TRUE(Hit.Succeeded);
        EXPECT_TRUE(Hit.ReusedIncrementalCache);
        EXPECT_EQ(readTextFile(*Request.OutputFile), Bytes);
        Request.EmitKinds.push_back(driver::EmitKind::Hir);
        const auto Mixed = Compile();
        ASSERT_TRUE(Mixed.Succeeded);
        EXPECT_FALSE(Mixed.ReusedIncrementalCache);
        EXPECT_EQ(Mixed.EmittedFiles.size(), 2U);
        EXPECT_FALSE(Mixed.EmittedHirText.empty());
        EXPECT_EQ(readTextFile(*Request.OutDir / "mathlib.hir"), Mixed.EmittedHirText);
        Request.EmitKinds = {driver::EmitKind::LlvmIr};
        Request.OutputFile = Temp.path() / "mathlib.ll";
        const auto Ir = Compile();
        EXPECT_TRUE(Ir.Succeeded);
        EXPECT_FALSE(Ir.PublishedInkMetaPath);
        EXPECT_FALSE(readTextFile(*Request.OutputFile).empty());
    }

    // Leaf and directory modules have the same canonical name but distinct relative resources. Recheck subsequent edits and nesting limits.
    TEST(Stage6PublishInspectTest, ReplaysModuleResourceAndFrontendLimits)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Root = Temp.path() / "mod.ink";
        const auto Leaf = Temp.path() / "x.ink";
        const auto Directory = Temp.path() / "x" / "mod.ink";
        const auto Metadata = Temp.path() / "out" / "pkg.inkmeta";
        writeTextFile(Root, "#if (true)\n#if (true)\npublic func answer() -> i32 { return 42; }\n#endif\n#endif\n");
        writeTextFile(Leaf, "comptime { _ = readFile(\"resource.txt\"); }\n");
        writeTextFile(Temp.path() / "resource.txt", "leaf");
        writeTextFile(Directory.parent_path() / "resource.txt", "directory");
        const auto BuiltinMeta = Temp.path() / "out" / "std.builtin.inkmeta";
        {
            core::SourceManager Sources;
            core::DiagnosticEngine Diagnostics(Sources);
            frontend::FrontendContext Frontend(Sources, Diagnostics);
            auto Builtin = makeSimpleBuildOptions("std.builtin", fs::path(INK_TEST_STD_MANIFEST).parent_path() / "builtin.ink", BuiltinMeta, Temp.path() / "out" / "std.builtin.obj");
            Builtin.SessionOptions.Mode = sema::BootstrapMode::BuildingBuiltin;
            ASSERT_TRUE(codegen::PackageCompiler(Frontend).compilePackage(Builtin).Succeeded);
        }
        auto Options = makeSimpleBuildOptions("pkg", Root, Metadata, Temp.path() / "out" / "pkg.obj");
        Options.Dependencies = {{"std.builtin", ink::test::pathString(BuiltinMeta), true}};
        Options.SessionOptions.SingleFileRootSource.reset();
        Options.SourceFilePaths.push_back(ink::test::pathString(Leaf));
        const auto Compile = [&](core::FrontendConfigLimits Limits = {})
        {
            core::SourceManager Sources;
            core::DiagnosticEngine Diagnostics(Sources);
            frontend::FrontendContext Frontend(Sources, Diagnostics, Limits);
            const auto Built = codegen::PackageCompiler(Frontend).compilePackage(Options);
            return std::pair{Built.Succeeded, Built.ReusedIncrementalCache};
        };
        const std::pair Fresh{true, false};
        const std::pair Hit{true, true};
        EXPECT_EQ(Compile(), Fresh);
        EXPECT_EQ(Compile(), Hit);
        std::error_code Ec;
        fs::rename(Leaf, Directory, Ec);
        ASSERT_FALSE(Ec);
        Options.SourceFilePaths.back() = ink::test::pathString(Directory);
        EXPECT_EQ(Compile(), Fresh);
        EXPECT_EQ(Compile(), Hit);
        writeTextFile(Temp.path() / "resource.txt", "ignored");
        EXPECT_EQ(Compile(), Hit);
        writeTextFile(Directory.parent_path() / "resource.txt", "new bytes");
        EXPECT_EQ(Compile(), Fresh);
        EXPECT_EQ(Compile(), Hit);
        // Invalid UTF-8 returns an empty optional. An unchanged failed read can replay, then valid text invalidates it.
        writeTextFile(Directory.parent_path() / "resource.txt", "\xFF");
        EXPECT_EQ(Compile(), Fresh);
        EXPECT_EQ(Compile(), Hit);
        writeTextFile(Directory.parent_path() / "resource.txt", "x");
        EXPECT_EQ(Compile(), Fresh);
        EXPECT_EQ(Compile(), Hit);
        core::FrontendConfigLimits Strict;
        Strict.PreprocessorMaxNestingDepth = 1;
        EXPECT_EQ(Compile(Strict), std::make_pair(false, false));
        EXPECT_EQ(Compile(), Hit);
    }

    // A missing dependency produces one diagnostic without fallback. A cancellation during fallback must discard the failed attempt.
    TEST(Stage6PublishInspectTest, FailedDependencyReportsOnceOrCancels)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Input = Temp.path() / "app.ink";
        writeTextFile(Input, "public func answer() -> i32 { return 42; }\n");
        auto Options = makeSimpleBuildOptions("app", Input, Temp.path() / "app.inkmeta", Temp.path() / "app.obj");
        Options.Dependencies = {{"missing", ink::test::pathString(Temp.path() / "missing.inkmeta"), true}};
        core::SourceManager Sources;
        core::CollectingDiagnosticConsumer Collector;
        core::DiagnosticEngine Diagnostics(Sources);
        core::ScopedDiagnosticConsumer Sub(Diagnostics, Collector);
        frontend::FrontendContext Frontend(Sources, Diagnostics);
        codegen::PackageCompiler Compiler(Frontend);
        EXPECT_FALSE(Compiler.compilePackage(Options).Succeeded);
        EXPECT_EQ(Collector.diagnostics().size(), 1U);
        Collector.clear();
        core::CancellationSource Cancel;
        Options.Cancel = Cancel.token();
        Options.DependencySourceFallback = [&](const codegen::FailedDependency& Failure) -> std::expected<std::string, core::Diagnostic>
        {
            Cancel.cancel();
            return Failure.ManifestPath;
        };
        EXPECT_TRUE(Compiler.compilePackage(Options).Cancelled);
        EXPECT_TRUE(Collector.diagnostics().empty());
    }

    // Three-round index-write regression: round 1 publishes, round 2 fails INK-S0731 keeping round 1 manifest intact, round 3 publishes new generation.
    TEST(Stage6PublishInspectTest, ThreeRoundIndexWriteIncrementalGenerationRegression)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const fs::path EntrySrc = Temp.path() / "entrypkg.ink";
        const fs::path OutMeta = Temp.path() / "cache" / "entrypkg.inkmeta";
        const fs::path OutObj = Temp.path() / "cache" / "entrypkg.obj";

        const auto CompileRound = [&](std::string_view SourceText, bool& OutReused, std::array<std::uint8_t, 16>& OutUuid, std::vector<core::DiagnosticKind>& OutKinds) -> bool
        {
            writeTextFile(EntrySrc, SourceText);
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diags(Sources);
            core::ScopedDiagnosticConsumer Sub(Diags, Collector);
            frontend::FrontendContext Frontend(Sources, Diags);
            codegen::PackageCompiler Compiler(Frontend);
            auto Opts = makeSimpleBuildOptions("entrypkg", EntrySrc, OutMeta, OutObj);
            const auto Built = Compiler.compilePackage(Opts);
            OutReused = Built.ReusedIncrementalCache;
            for (const auto& D : Collector.diagnostics())
            {
                OutKinds.push_back(D.Kind);
            }
            if (Built.PublishedPackage != nullptr)
            {
                std::copy(Built.PublishedPackage->buildUuid().begin(), Built.PublishedPackage->buildUuid().end(), OutUuid.begin());
            }
            return Built.Succeeded;
        };

        // Round 1: mutable-ref getter path succeeds and publishes generation 1.
        const char* Round1Src =
            "public struct Entry {\n"
            "    public var n: i32;\n"
            "    public func __getitem__(&self, i: usize) -> &i32 { return self.n; }\n"
            "}\n"
            "public func testWrite() -> i32 {\n"
            "    var e = Entry(n = 0);\n"
            "    e[0] = 1;\n"
            "    return e.n;\n"
            "}\n";
        bool Reused1 = false;
        std::array<std::uint8_t, 16> Uuid1{};
        std::vector<core::DiagnosticKind> Diags1;
        ASSERT_TRUE(CompileRound(Round1Src, Reused1, Uuid1, Diags1));
        EXPECT_FALSE(Reused1);

        // Repeat Round 1 unchanged -> cache hit with identical generation UUID.
        bool Reused1b = false;
        std::array<std::uint8_t, 16> Uuid1b{};
        std::vector<core::DiagnosticKind> Diags1b;
        ASSERT_TRUE(CompileRound(Round1Src, Reused1b, Uuid1b, Diags1b));
        EXPECT_TRUE(Reused1b);
        EXPECT_EQ(Uuid1, Uuid1b);

        // Round 2: adding __setitem__ alongside mutable-ref __getitem__ triggers INK-S0731; round 1 manifest must stay intact on disk.
        const char* Round2Src =
            "public struct Entry {\n"
            "    public var n: i32;\n"
            "    public func __getitem__(&self, i: usize) -> &i32 { return self.n; }\n"
            "    public func __setitem__(&self, v: i32, i: usize) -> void { self.n = v; }\n"
            "}\n"
            "public func testWrite() -> i32 {\n"
            "    var e = Entry(n = 0);\n"
            "    e[0] = 1;\n"
            "    return e.n;\n"
            "}\n";
        bool Reused2 = false;
        std::array<std::uint8_t, 16> Uuid2{};
        std::vector<core::DiagnosticKind> Diags2;
        EXPECT_FALSE(CompileRound(Round2Src, Reused2, Uuid2, Diags2));
        EXPECT_FALSE(Reused2);
        EXPECT_TRUE(std::ranges::contains(Diags2, core::DiagnosticKind::SemaAmbiguousOverload));
        {
            inkmeta::PackageStoreRegistry CheckReg;
            auto CheckStore = CheckReg.loadInspectionRoot(ink::test::pathString(OutMeta));
            ASSERT_TRUE(CheckStore.has_value());
            EXPECT_TRUE(std::equal(Uuid1.begin(), Uuid1.end(), (*CheckStore)->buildUuid().begin()));
        }

        // Round 3: returning by-value i32 from __getitem__ selects __setitem__ and publishes a brand-new generation.
        const char* Round3Src =
            "public struct Entry {\n"
            "    public var n: i32;\n"
            "    public func __getitem__(&self, i: usize) -> i32 { return self.n; }\n"
            "    public func __setitem__(&self, v: i32, i: usize) -> void { self.n = v; }\n"
            "}\n"
            "public func testWrite() -> i32 {\n"
            "    var e = Entry(n = 0);\n"
            "    e[0] = 1;\n"
            "    return e.n;\n"
            "}\n";
        bool Reused3 = false;
        std::array<std::uint8_t, 16> Uuid3{};
        std::vector<core::DiagnosticKind> Diags3;
        ASSERT_TRUE(CompileRound(Round3Src, Reused3, Uuid3, Diags3));
        EXPECT_FALSE(Reused3);
        EXPECT_NE(Uuid1, Uuid3);
    }

    // End-to-end CLI verification for inkc, ink-meta (info/verify/dump/diff/verify-link), and ink-demangle (--with-meta).
    TEST(Stage6PublishInspectTest, InkMetaAndInkDemangleCliEndToEnd)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const fs::path V1Src = Temp.path() / "v1" / "api.ink";
        const fs::path V2ParamRenameSrc = Temp.path() / "v2" / "api.ink";
        const fs::path V3AbiBreakSrc = Temp.path() / "v3" / "api.ink";

        writeTextFile(V1Src, "public struct Data { public var value: i32; }\n"
                             "public func compute(x: i32) -> i32 { return x + 1; }\n");
        writeTextFile(V2ParamRenameSrc, "public struct Data { public var value: i32; }\n"
                                        "public func compute(y: i32) -> i32 { return y + 1; }\n");
        writeTextFile(V3AbiBreakSrc, "public struct Data { public var value: f32; }\n"
                                     "public func compute(x: i32) -> i32 { return x + 1; }\n");

        const fs::path Meta1 = Temp.path() / "out1" / "api.inkmeta";
        const fs::path Meta2 = Temp.path() / "out2" / "api.inkmeta";
        const fs::path Meta3 = Temp.path() / "out3" / "api.inkmeta";

        const auto CompileWithInkc = [&](const fs::path& Src, const fs::path& MetaOut)
        {
            const auto Res = ink::test::runProcess(INK_TEST_INKC_EXE, {"--no-core", "--crate-type=lib", "--package-name=api", "--output-inkmeta", ink::test::pathString(MetaOut), "--out-dir", ink::test::pathString(MetaOut.parent_path()), ink::test::pathString(Src)});
            ASSERT_TRUE(Res.Launched);
            ASSERT_EQ(Res.ExitCode, 0) << Res.Stderr;
        };

        CompileWithInkc(V1Src, Meta1);
        CompileWithInkc(V2ParamRenameSrc, Meta2);
        CompileWithInkc(V3AbiBreakSrc, Meta3);

        // 1) ink-meta info --format json
        const auto InfoRes = ink::test::runProcess(INK_TEST_INK_META_EXE, {"info", "--format", "json", ink::test::pathString(Meta1)});
        ASSERT_EQ(InfoRes.ExitCode, 0) << InfoRes.Stderr;
        EXPECT_TRUE(InfoRes.Stdout.contains("\"packageName\": \"api\""));
        EXPECT_TRUE(InfoRes.Stdout.contains("\"overheadBytes\""));

        // 2) ink-meta verify & verify --strict
        const auto VerRes = ink::test::runProcess(INK_TEST_INK_META_EXE, {"verify", "--strict", ink::test::pathString(Meta1)});
        ASSERT_EQ(VerRes.ExitCode, 0) << VerRes.Stderr;
        EXPECT_TRUE(VerRes.Stdout.contains("OK"));

        // 3) ink-meta dump --layouts --startup
        const auto DumpRes = ink::test::runProcess(INK_TEST_INK_META_EXE, {"dump", "--layouts", "--startup", ink::test::pathString(Meta1)});
        ASSERT_EQ(DumpRes.ExitCode, 0) << DumpRes.Stderr;
        EXPECT_TRUE(DumpRes.Stdout.contains("api.Data"));
        EXPECT_TRUE(DumpRes.Stdout.contains("api.compute"));

        // 4) ink-meta diff: parameter rename breaks source API (--fail-on-breaking exits 1), but passes --abi-only --fail-on-breaking!
        const auto DiffRenameFull = ink::test::runProcess(INK_TEST_INK_META_EXE, {"diff", "--fail-on-breaking", ink::test::pathString(Meta1), ink::test::pathString(Meta2)});
        EXPECT_EQ(DiffRenameFull.ExitCode, 1);
        EXPECT_TRUE(DiffRenameFull.Stderr.contains("INK-L0009"));

        const auto DiffRenameAbi = ink::test::runProcess(INK_TEST_INK_META_EXE, {"diff", "--abi-only", "--fail-on-breaking", ink::test::pathString(Meta1), ink::test::pathString(Meta2)});
        EXPECT_EQ(DiffRenameAbi.ExitCode, 0) << DiffRenameAbi.Stderr;

        // 5) ink-meta diff: changing struct field i32 -> f32 breaks ABI under --abi-only --fail-on-breaking!
        const auto DiffFieldAbi = ink::test::runProcess(INK_TEST_INK_META_EXE, {"diff", "--abi-only", "--fail-on-breaking", ink::test::pathString(Meta1), ink::test::pathString(Meta3)});
        EXPECT_EQ(DiffFieldAbi.ExitCode, 1);
        EXPECT_TRUE(DiffFieldAbi.Stderr.contains("INK-L0009"));
        ink::test::expectDiagnostic(core::makeDiagnostic<core::DiagnosticKind::ToolMetaBreakingChange>({}, "api.Data", "field type changed from i32 to f32"), core::DiagnosticKind::ToolMetaBreakingChange);

        // 6) ink-meta verify-link
        const auto LinkVerRes = ink::test::runProcess(INK_TEST_INK_META_EXE, {"verify-link", "--meta", "api=" + ink::test::pathString(Meta1)});
        EXPECT_EQ(LinkVerRes.ExitCode, 0) << LinkVerRes.Stderr;

        // 7) ink-demangle --with-meta recovers signature for mangled compute symbol and respects --no-types.
        inkmeta::PackageStoreRegistry InspectReg;
        auto RootStore = InspectReg.loadInspectionRoot(ink::test::pathString(Meta1));
        ASSERT_TRUE(RootStore.has_value());
        auto Syms = (*RootStore)->readAllRuntimeSymbols();
        ASSERT_TRUE(Syms.has_value());
        std::string ComputeMangled;
        for (const auto& S : *Syms)
        {
            if (S.MangledSymbolName.starts_with("_INKv2_fn_"))
            {
                ComputeMangled = S.MangledSymbolName;
                break;
            }
        }
        ASSERT_FALSE(ComputeMangled.empty());
        const auto DemWithMeta = ink::test::runProcess(INK_TEST_INK_DEMANGLE_EXE, {"--with-meta", ink::test::pathString(Meta1), ComputeMangled});
        ASSERT_EQ(DemWithMeta.ExitCode, 0) << DemWithMeta.Stderr;
        EXPECT_TRUE(DemWithMeta.Stdout.contains("compute"));
        EXPECT_TRUE(DemWithMeta.Stdout.contains("(i32) -> i32"));

        const auto DemNoTypes = ink::test::runProcess(INK_TEST_INK_DEMANGLE_EXE, {"--no-types", "--with-meta", ink::test::pathString(Meta1), ComputeMangled});
        ASSERT_EQ(DemNoTypes.ExitCode, 0) << DemNoTypes.Stderr;
        EXPECT_TRUE(DemNoTypes.Stdout.contains("compute"));
        EXPECT_FALSE(DemNoTypes.Stdout.contains("-> i32"));
    }
} // namespace ink::toolchain::test
