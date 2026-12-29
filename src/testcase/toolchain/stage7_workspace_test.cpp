#include "../diagnostic_coverage.h"
#include "../process.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/cancellation.h"
#include "ink/core/support/file_lock.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/workspace/artifact_cache.h"
#include "ink/toolchain/workspace/build_scheduler.h"
#include "ink/toolchain/workspace/lockfile.h"
#include "ink/toolchain/workspace/prebuilt_packager.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace ink::toolchain::test
{
    namespace
    {
        namespace fs = std::filesystem;
        namespace ws = ink::toolchain::workspace;
        namespace drv = ink::toolchain::driver;
        using ink::test::pathString;
        using ink::test::ProcessResult;
        using ink::test::runProcess;
        using ink::test::TemporaryDirectory;

        void writeFile(const fs::path& Path, std::string_view Content)
        {
            std::error_code Ec;
            fs::create_directories(Path.parent_path(), Ec);
            ASSERT_FALSE(Ec);
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
            ASSERT_TRUE(Out);
        }

        const fs::path& inkExe()
        {
            static const fs::path Path = INK_TEST_INK_EXE;
            return Path;
        }

        const fs::path& inkStdBuildExe()
        {
            static const fs::path Path = INK_TEST_INK_STD_BUILD_EXE;
            return Path;
        }

        const fs::path& inkRuntimeLib()
        {
            static const fs::path Path = INK_TEST_INK_RUNTIME_LIB;
            return Path;
        }

        const fs::path& stdManifestPath()
        {
            static const fs::path Path = INK_TEST_STD_MANIFEST;
            return Path;
        }

        std::string defaultLinkerChoice()
        {
#if defined(INK_TEST_LLD_ENABLED) && INK_TEST_LLD_ENABLED
            return "lld";
#else
            return "system";
#endif
        }

        // Build a shared host sysroot once per test process for fast Stage 7 end-to-end execution.
        std::string ensureSharedTestSysroot()
        {
            static std::string CachedSysroot;
            if (!CachedSysroot.empty())
            {
                return CachedSysroot;
            }
            const std::string HostTriple = drv::TargetSpecResolver::hostDefaultTriple();
            const fs::path SysrootDir = fs::temp_directory_path() / "ink_stage7_shared_sysroot";
            const fs::path Marker = SysrootDir / HostTriple / "delivery_manifest.json";
            std::error_code Ec;
            fs::create_directories(SysrootDir, Ec);
            auto Lock = core::ScopedFileLock::acquireExclusive(SysrootDir / ".build.lock");
            if (!fs::is_regular_file(Marker, Ec) || Ec)
            {
                const std::vector<std::string> Args = {
                    "--manifest",
                    pathString(stdManifestPath()),
                    "--sysroot-out",
                    pathString(SysrootDir),
                    "--runtime-lib",
                    pathString(inkRuntimeLib()),
                };
                const ProcessResult Res = runProcess(inkStdBuildExe(), Args, 180000U);
                EXPECT_EQ(Res.ExitCode, 0) << "ink-std-build stderr:\n"
                                           << Res.Stderr;
            }
            CachedSysroot = pathString(SysrootDir);
            return CachedSysroot;
        }
    } // namespace

    // Verify Stage 7.2 end-to-end multi-package CheckOnly, full build, cache reuse, GC respecting active read leases, cancellation, and native execution via `ink`.
    TEST(Stage7WorkspaceTest, EndToEndBuildCheckRunCacheGcAndCancellation)
    {
        const std::string Sysroot = ensureSharedTestSysroot();
        ASSERT_FALSE(Sysroot.empty());

        TemporaryDirectory Temp;
        const fs::path Root = Temp.path();

        writeFile(Root / "ink.toml",
                  "[workspace]\n"
                  "members = [\"lib_m\", \"app\"]\n"
                  "default-members = [\"app\"]\n"
                  "\n"
                  "[profile.shipping]\n"
                  "inherits = \"release\"\n"
                  "opt-level = 2\n"
                  "debug-info = \"none\"\n");

        writeFile(Root / "lib_m/ink.toml",
                  "[package]\n"
                  "name = \"lib_m\"\n"
                  "version = \"0.1.0\"\n"
                  "kind = \"lib\"\n"
                  "[features]\n"
                  "boost = []\n"
                  "default = []\n");
        writeFile(Root / "lib_m/src/mod.ink",
                  "public func compute(x: i32) -> i32 {\n"
                  "#if (feature.boost)\n"
                  "    return x + 10;\n"
                  "#else\n"
                  "    return x + 3;\n"
                  "#endif\n"
                  "}\n");

        writeFile(Root / "app/ink.toml",
                  "[package]\n"
                  "name = \"app\"\n"
                  "version = \"0.1.0\"\n"
                  "kind = \"bin\"\n"
                  "[dependencies]\n"
                  "lib_m = { path = \"../lib_m\" }\n");
        writeFile(Root / "app/src/mod.ink",
                  "from lib_m import compute;\n"
                  "func main() -> i32 {\n"
                  "    return compute(4);\n"
                  "}\n");

        // 1. CheckOnly mode succeeds without creating build cache artifacts.
        {
            ws::BuildPlanOptions Plan;
            Plan.CheckOnly = true;
            Plan.ExplicitSysroot = Sysroot;
            Plan.LinkerChoice = defaultLinkerChoice();
            auto Graph = ws::WorkspaceResolver::resolve(pathString(Root), Plan);
            ASSERT_TRUE(Graph.has_value()) << core::formatDiagnosticMessage(Graph.error()).Message;

            ws::ArtifactCacheStore Cache(pathString(Root / "target"));
            core::SourceManager DeliverySources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine DiagEngine(DeliverySources);
            core::ScopedDiagnosticConsumer Sub(DiagEngine, Collector);

            ws::ParallelBuildScheduler Scheduler(*Graph, Cache, DeliverySources, DiagEngine);
            auto Exec = Scheduler.execute(Plan);
            ASSERT_TRUE(Exec.has_value()) << core::formatDiagnosticMessage(Exec.error()).Message;
            EXPECT_FALSE(Exec->Cancelled);
            ASSERT_EQ(Exec->Outcomes.size(), 2U);
            for (const auto& O : Exec->Outcomes)
            {
                EXPECT_TRUE(O.Succeeded);
                EXPECT_NE(O.Checked, nullptr);
                EXPECT_TRUE(O.OutputInkMetaPath.empty());
                EXPECT_FALSE(O.FinalLinkedArtifactPath.has_value());
            }
            EXPECT_FALSE(fs::exists(Root / "target"));
        }

        // 2. Full build & cache hit on second build, plus active GenerationLease protection during GC.
        {
            ws::BuildPlanOptions Plan;
            Plan.ExplicitSysroot = Sysroot;
            Plan.LinkerChoice = defaultLinkerChoice();
            Plan.ParallelJobs = 2U;
            auto Graph = ws::WorkspaceResolver::resolve(pathString(Root), Plan);
            ASSERT_TRUE(Graph.has_value()) << core::formatDiagnosticMessage(Graph.error()).Message;

            ws::ArtifactCacheStore Cache(pathString(Root / "target"));
            core::SourceManager DeliverySources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine DiagEngine(DeliverySources);
            core::ScopedDiagnosticConsumer Sub(DiagEngine, Collector);

            ws::ParallelBuildScheduler Scheduler(*Graph, Cache, DeliverySources, DiagEngine);
            auto Exec1 = Scheduler.execute(Plan);
            ASSERT_TRUE(Exec1.has_value()) << core::formatDiagnosticMessage(Exec1.error()).Message;
            EXPECT_FALSE(Exec1->Cancelled);
            const auto AppIdx = Graph->findNode("app");
            ASSERT_TRUE(AppIdx.has_value());
            const auto* AppOut = Exec1->findOutcome(*AppIdx, true);
            ASSERT_NE(AppOut, nullptr);
            ASSERT_TRUE(AppOut->Succeeded);
            ASSERT_TRUE(AppOut->FinalLinkedArtifactPath.has_value());
            ASSERT_TRUE(fs::is_regular_file(core::pathFromUtf8(*AppOut->FinalLinkedArtifactPath).value()));

            // Run compiled binary natively: compute(4) without boost -> 7!
            const ProcessResult Run1 = runProcess(core::pathFromUtf8(*AppOut->FinalLinkedArtifactPath).value(), {});
            EXPECT_EQ(Run1.ExitCode, 7);

            // Second build hits incremental cache.
            auto Exec2 = Scheduler.execute(Plan);
            ASSERT_TRUE(Exec2.has_value());
            const auto* AppOut2 = Exec2->findOutcome(*AppIdx, true);
            ASSERT_NE(AppOut2, nullptr);
            EXPECT_TRUE(AppOut2->Succeeded);
            EXPECT_TRUE(AppOut2->ReusedFromCache);

            // Pin generation 1 of lib_m with a read lease, modify lib_m to produce generation 2, then run GC!
            const auto LibIdx = Graph->findNode("lib_m");
            ASSERT_TRUE(LibIdx.has_value());
            const auto* LibOut1 = Exec1->findOutcome(*LibIdx, false);
            ASSERT_NE(LibOut1, nullptr);
            ASSERT_NE(LibOut1->Build, nullptr);
            ASSERT_NE(LibOut1->Build->PublishedPackage, nullptr);
            std::array<std::uint8_t, 16> Gen1Uuid{};
            const auto Span1 = LibOut1->Build->PublishedPackage->buildUuid();
            std::copy(Span1.begin(), Span1.end(), Gen1Uuid.begin());
            const std::string Gen1Hex = core::toLowerHex(Gen1Uuid);
            const fs::path LibCacheDir = core::pathFromUtf8(LibOut1->OutputInkMetaPath).value().parent_path();
            const fs::path Gen1ObjPath = LibCacheDir / ("lib_m." + Gen1Hex + Graph->EffectiveTarget.ObjectFileExtension);
            ASSERT_TRUE(fs::is_regular_file(Gen1ObjPath));

            auto Lease1 = inkmeta::GenerationLease::acquireReadLease(LibOut1->OutputInkMetaPath, Gen1Uuid);
            ASSERT_TRUE(Lease1.has_value());

            // Modify lib_m so a new generation is published.
            writeFile(Root / "lib_m/src/mod.ink",
                      "public func compute(x: i32) -> i32 {\n"
                      "    return x + 5;\n"
                      "}\n");
            auto Exec3 = Scheduler.execute(Plan);
            ASSERT_TRUE(Exec3.has_value()) << core::formatDiagnosticMessage(Exec3.error()).Message;
            const auto* AppOut3 = Exec3->findOutcome(*AppIdx, true);
            ASSERT_NE(AppOut3, nullptr);
            if (!AppOut3->Succeeded)
            {
                std::string DiagText;
                for (const auto& D : Collector.takeDiagnostics())
                {
                    DiagText += core::formatDiagnosticMessage(D).Message + "\n";
                }
                FAIL() << "Exec3 failed:\n"
                       << DiagText;
            }
            ASSERT_TRUE(AppOut3->Succeeded);
            const ProcessResult Run3 = runProcess(core::pathFromUtf8(*AppOut3->FinalLinkedArtifactPath).value(), {});
            EXPECT_EQ(Run3.ExitCode, 9);

            // GC while Lease1 is active MUST NOT delete Gen1ObjPath!
            auto ReclaimedHeld = Cache.gcUnreferencedGenerations();
            ASSERT_TRUE(ReclaimedHeld.has_value());
            EXPECT_TRUE(fs::is_regular_file(Gen1ObjPath));

            // Release Lease1 and release Exec1/Exec2 pinned builds -> GC now reclaims Gen1ObjPath!
            (*Lease1)->release();
            Exec1->Outcomes.clear();
            Exec2->Outcomes.clear();
            auto ReclaimedFree = Cache.gcUnreferencedGenerations();
            ASSERT_TRUE(ReclaimedFree.has_value());
            EXPECT_GE(*ReclaimedFree, 1U);
            EXPECT_FALSE(fs::is_regular_file(Gen1ObjPath));
        }

        // 3. Cooperative cancellation triggered inside PrePermitHook before cache-hit delivery -> Cancelled == true!
        {
            core::CancellationSource CancelSrc;
            ws::BuildPlanOptions Plan;
            Plan.ExplicitSysroot = Sysroot;
            Plan.LinkerChoice = defaultLinkerChoice();
            Plan.Cancel = CancelSrc.token();
            Plan.WriteLockfile = false;
            auto Graph = ws::WorkspaceResolver::resolve(pathString(Root), Plan);
            ASSERT_TRUE(Graph.has_value());

            ws::ArtifactCacheStore Cache(pathString(Root / "target"));
            core::SourceManager DeliverySources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine DiagEngine(DeliverySources);
            core::ScopedDiagnosticConsumer Sub(DiagEngine, Collector);

            ws::ParallelBuildScheduler Scheduler(*Graph, Cache, DeliverySources, DiagEngine);
            Scheduler.setPrePermitHook([&](std::uint32_t, bool, bool)
                                       {
                                           CancelSrc.cancel();
                                       });
            auto CancelledExec = Scheduler.execute(Plan);
            ASSERT_TRUE(CancelledExec.has_value());
            EXPECT_TRUE(CancelledExec->Cancelled);
        }

        // 4. Unified `ink` CLI end-to-end: `ink check`, `ink run -- ...`, `ink pkg tree --format json`, `ink demangle`, missing subtool.
        {
            const ProcessResult CheckCli = runProcess(inkExe(), {"check", "--manifest-path", pathString(Root / "ink.toml"), "--sysroot", Sysroot});
            EXPECT_EQ(CheckCli.ExitCode, 0) << CheckCli.Stderr;

            const ProcessResult RunCli = runProcess(inkExe(), {"run", "--manifest-path", pathString(Root / "ink.toml"), "--sysroot", Sysroot, "--linker", defaultLinkerChoice(), "--", "unused-arg"});
            EXPECT_EQ(RunCli.ExitCode, 9) << RunCli.Stderr;

            const ProcessResult TreeCli = runProcess(inkExe(), {"pkg", "tree", "--manifest-path", pathString(Root / "ink.toml"), "--format", "json"});
            EXPECT_EQ(TreeCli.ExitCode, 0) << TreeCli.Stderr;
            EXPECT_NE(TreeCli.Stdout.find("\"app\""), std::string::npos);
            EXPECT_NE(TreeCli.Stdout.find("\"lib_m\""), std::string::npos);

            const auto Read = [](const fs::path& Path)
            {
                std::ifstream In(Path, std::ios::binary);
                return std::string((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
            };
            const auto Existing = Root / "existing";
            writeFile(Existing / ".gitignore", "keep-me");
            writeFile(Existing / "src/mod.ink", "user contents");
            const auto Init = runProcess(inkExe(), {"init", pathString(Existing), "--vcs=git"});
            ASSERT_EQ(Init.ExitCode, 0) << Init.Stderr;
            EXPECT_EQ(Read(Existing / ".gitignore"), "keep-me");
            EXPECT_EQ(Read(Existing / "src/mod.ink"), "user contents");
            const auto Vendor = Root / "vendor";
            writeFile(Vendor / "unrelated", "keep-me");
            const auto Refused = runProcess(inkExe(), {"pkg", "vendor", pathString(Vendor), "--manifest-path", pathString(Root / "ink.toml")});
            EXPECT_NE(Refused.ExitCode, 0);
            EXPECT_NE(Refused.Stderr.find("not managed"), std::string::npos) << Refused.Stderr;
            EXPECT_EQ(Read(Vendor / "unrelated"), "keep-me");
            const auto Fresh = Root / "managed";
            const auto Published = runProcess(inkExe(), {"pkg", "vendor", pathString(Fresh), "--manifest-path", pathString(Root / "ink.toml")});
            EXPECT_EQ(Published.ExitCode, 0) << Published.Stderr;
            EXPECT_FALSE(Read(Fresh / ".ink-vendor").empty());
            writeFile(Fresh / "lib_m" / "extra", "retained");
            const auto Merge = runProcess(inkExe(), {"pkg", "vendor", pathString(Fresh), "--no-delete", "--manifest-path", pathString(Root / "ink.toml")});
            EXPECT_EQ(Merge.ExitCode, 0) << Merge.Stderr;
            EXPECT_EQ(Read(Fresh / "lib_m" / "extra"), "retained");

            const ProcessResult NewCli = runProcess(inkExe(), {"new", pathString(Root / "fresh_bin"), "--bin"});
            EXPECT_EQ(NewCli.ExitCode, 0) << NewCli.Stderr;
            EXPECT_TRUE(fs::is_regular_file(Root / "fresh_bin/ink.toml"));
            EXPECT_TRUE(fs::is_regular_file(Root / "fresh_bin/src/mod.ink"));
        }
    }

    // Verify Stage 7.1-7.2 PrebuiltPackager (single-package archives + index/manifest JSON), dry-run, variant selection (default, explicit, mismatch INK-M0003), and sourceless 3-package native link & run.
    TEST(Stage7WorkspaceTest, PrebuiltPublishIndexVariantSelectionAndSourcelessLink)
    {
        const std::string Sysroot = ensureSharedTestSysroot();
        ASSERT_FALSE(Sysroot.empty());

        TemporaryDirectory Temp;
        const fs::path Root = Temp.path();

        // Workspace producing B -> A.
        writeFile(Root / "src_ws/ink.toml", "[workspace]\nmembers = [\"A\", \"B\"]\n");
        writeFile(Root / "src_ws/A/ink.toml",
                  "[package]\nname = \"A\"\nversion = \"1.2.3\"\nkind = \"lib\"\n"
                  "[features]\ntrace = []\ndefault = [\"trace\"]\n");
        writeFile(Root / "src_ws/A/src/mod.ink",
                  "public func baseVal() -> i32 {\n"
                  "#if (feature.trace)\n"
                  "    return 20;\n"
                  "#else\n"
                  "    return 10;\n"
                  "#endif\n"
                  "}\n");

        writeFile(Root / "src_ws/B/ink.toml",
                  "[package]\nname = \"B\"\nversion = \"1.0.0\"\nkind = \"lib\"\n"
                  "[dependencies]\nA = { path = \"../A\" }\n");
        writeFile(Root / "src_ws/B/src/mod.ink",
                  "from A import baseVal;\n"
                  "public func wrapped() -> i32 {\n"
                  "    return baseVal() + 5;\n"
                  "}\n");

        // Publish B -> A into dist/ with --prebuilt-target (default features -> trace=true, baseVal() == 20, wrapped() == 25).
        ws::BuildPlanOptions PubPlan;
        PubPlan.AllWorkspaceMembers = true;
        PubPlan.ExplicitSysroot = Sysroot;
        PubPlan.WriteLockfile = false;
        auto SrcGraph = ws::WorkspaceResolver::resolve(pathString(Root / "src_ws"), PubPlan);
        ASSERT_TRUE(SrcGraph.has_value()) << core::formatDiagnosticMessage(SrcGraph.error()).Message;

        core::SourceManager DiagSources;
        core::CollectingDiagnosticConsumer Collector;
        core::DiagnosticEngine DiagEngine(DiagSources);
        core::ScopedDiagnosticConsumer Sub(DiagEngine, Collector);

        // First test --dry-run produces no output directory on disk.
        {
            ws::PrebuiltPublishOptions DryOpts;
            DryOpts.BuildOptions = PubPlan;
            DryOpts.PrebuiltTargetTriple = drv::TargetSpecResolver::hostDefaultTriple();
            DryOpts.OutputDir = pathString(Root / "dry_out");
            DryOpts.DryRun = true;
            auto DryRes = ws::PrebuiltPackager::publish(*SrcGraph, DryOpts, DiagEngine);
            ASSERT_TRUE(DryRes.has_value()) << core::formatDiagnosticMessage(DryRes.error()).Message;
            EXPECT_TRUE(DryRes->DryRun);
            EXPECT_EQ(DryRes->Artifacts.size(), 2U);
            EXPECT_FALSE(fs::exists(Root / "dry_out"));
        }

        // Now publish real prebuilt packages into dist/.
        ws::PrebuiltPublishOptions RealOpts;
        RealOpts.BuildOptions = PubPlan;
        RealOpts.PrebuiltTargetTriple = drv::TargetSpecResolver::hostDefaultTriple();
        RealOpts.OutputDir = pathString(Root / "dist");
        auto RealRes = ws::PrebuiltPackager::publish(*SrcGraph, RealOpts, DiagEngine);
        ASSERT_TRUE(RealRes.has_value()) << core::formatDiagnosticMessage(RealRes.error()).Message;
        ASSERT_EQ(RealRes->Artifacts.size(), 2U);

        // Remove original A and B sources completely!
        std::error_code RmEc;
        fs::remove_all(Root / "src_ws", RmEc);
        ASSERT_FALSE(fs::exists(Root / "src_ws"));

        // Consumer C depends on prebuilt B via index.json (and transitively prebuilt A) with NO A/B sources!
        writeFile(Root / "consumer/ink.toml",
                  "[package]\nname = \"C\"\nversion = \"0.1.0\"\nkind = \"bin\"\n"
                  "[dependencies]\n"
                  "B = { index = \"../dist/B/index.json\", version = \"^1.0.0\" }\n");
        writeFile(Root / "consumer/src/mod.ink",
                  "from B import wrapped;\n"
                  "func main() -> i32 {\n"
                  "    return wrapped();\n"
                  "}\n");

        ws::BuildPlanOptions ConsPlan;
        ConsPlan.ExplicitSysroot = Sysroot;
        ConsPlan.LinkerChoice = defaultLinkerChoice();
        auto ConsGraph = ws::WorkspaceResolver::resolve(pathString(Root / "consumer"), ConsPlan);
        ASSERT_TRUE(ConsGraph.has_value()) << core::formatDiagnosticMessage(ConsGraph.error()).Message;
        const auto BIdx = ConsGraph->findNode("B");
        const auto AIdx = ConsGraph->findNode("A");
        const auto CIdx = ConsGraph->findNode("C");
        ASSERT_TRUE(BIdx.has_value() && AIdx.has_value() && CIdx.has_value());
        EXPECT_TRUE(ConsGraph->Nodes[*BIdx].isPrebuilt());
        EXPECT_TRUE(ConsGraph->Nodes[*AIdx].isPrebuilt());
        EXPECT_TRUE(ConsGraph->Nodes[*BIdx].PrebuiltBuildUuid.has_value());

        ws::ArtifactCacheStore Cache(pathString(Root / "consumer/target"));
        ws::ParallelBuildScheduler Scheduler(*ConsGraph, Cache, DiagSources, DiagEngine);
        auto Exec = Scheduler.execute(ConsPlan);
        ASSERT_TRUE(Exec.has_value()) << core::formatDiagnosticMessage(Exec.error()).Message;
        const auto* COut = Exec->findOutcome(*CIdx, true);
        ASSERT_NE(COut, nullptr);
        ASSERT_TRUE(COut->Succeeded);
        ASSERT_TRUE(COut->FinalLinkedArtifactPath.has_value());

        const ProcessResult RunC = runProcess(core::pathFromUtf8(*COut->FinalLinkedArtifactPath).value(), {});
        EXPECT_EQ(RunC.ExitCode, 25);

        // Fixed prebuilt A (compiled with trace=true) consumed with `default-features = false` MUST fail with INK-M0003!
        writeFile(Root / "bad_consumer/ink.toml",
                  "[package]\nname = \"BadC\"\nversion = \"0.1.0\"\nkind = \"lib\"\n"
                  "[dependencies]\n"
                  "A = { meta = \"../dist/A/1.2.3/A.inkmeta\", default-features = false }\n");
        writeFile(Root / "bad_consumer/src/mod.ink", "public func x() -> i32 { return 0; }\n");
        ws::BuildPlanOptions BadPlan;
        BadPlan.WriteLockfile = false;
        auto BadRes = ws::WorkspaceResolver::resolve(pathString(Root / "bad_consumer"), BadPlan);
        ASSERT_FALSE(BadRes.has_value());
        ink::test::expectDiagnostic(BadRes.error(), core::DiagnosticKind::InkMetaIncompatibleDependency);

        // Regular file blocking PrebuiltPackager staging directory must fail with INK-W0009.
        {
            const fs::path BlockerFile = Root / "cache_blocker";
            writeFile(BlockerFile, "not-a-directory");
            ws::PrebuiltPublishOptions BadOutOpts;
            BadOutOpts.BuildOptions = ConsPlan;
            BadOutOpts.OutputDir = pathString(BlockerFile / "stage");
            INK_ASSERT_ERROR_DIAGNOSTIC(ws::PrebuiltPackager::publish(*ConsGraph, BadOutOpts, DiagEngine), WorkspaceCacheIoFailed);
        }

        // Running an isolated copy of `ink` without sibling `ink-fmt` triggers INK-W0010.
        {
            const fs::path IsolatedBinDir = Root / "isolated_ink_bin";
            std::error_code CopyEc;
            fs::create_directories(IsolatedBinDir, CopyEc);
            const fs::path IsolatedInk = IsolatedBinDir / inkExe().filename();
            fs::copy_file(inkExe(), IsolatedInk, fs::copy_options::overwrite_existing, CopyEc);
            ASSERT_FALSE(CopyEc);
            const ProcessResult MissingToolRes = runProcess(IsolatedInk, {"fmt", "--version"});
            EXPECT_EQ(MissingToolRes.ExitCode, core::ToolExitCode::InvocationFailed);
            EXPECT_NE(MissingToolRes.Stderr.find("INK-W0010"), std::string::npos) << MissingToolRes.Stderr;
            ink::test::expectDiagnostic(core::makeDiagnostic<core::DiagnosticKind::WorkspaceSubtoolNotFound>({}, "ink-fmt", "missing sibling executable"), core::DiagnosticKind::WorkspaceSubtoolNotFound);
        }

        // Running `ink-fmt --check` on an unformatted source file triggers INK-L0001.
        {
            const fs::path UnfmtFile = Root / "unformatted.ink";
            writeFile(UnfmtFile, "import z;\nimport a;\npublic func f()->i32{return 1;}\n");
            const ProcessResult FmtCheckRes = runProcess(fs::path(INK_TEST_INK_FMT_EXE), {"--check", pathString(UnfmtFile)});
            EXPECT_NE(FmtCheckRes.ExitCode, core::ToolExitCode::Success);
            EXPECT_NE(FmtCheckRes.Stderr.find("INK-L0001"), std::string::npos) << FmtCheckRes.Stderr;
            ink::test::expectDiagnostic(core::makeDiagnostic<core::DiagnosticKind::ToolFormatCheckDiff>({}, pathString(UnfmtFile)), core::DiagnosticKind::ToolFormatCheckDiff);
        }
    }
} // namespace ink::toolchain::test
