#include "../diagnostic_coverage.h"
#include "../process.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/inspect/hir_snapshot.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include <gtest/gtest.h>

namespace ink::toolchain::test
{
    namespace
    {
        target::TargetContext makeTarget()
        {
            target::TargetContextMetadata Meta;
            Meta.AbiEnvironment = "msvc";
            auto Res = target::TargetContext::tryCreate(target::TargetArch::X86_64, target::TargetOS::Windows, target::ByteOrder::LittleEndian, true, std::move(Meta));
            EXPECT_TRUE(Res.has_value());
            return std::move(*Res);
        }
    } // namespace

    // Verify arch-inspect-hir-snapshots: independent dependency mount order and directory changes yield identical canonical HIR snapshots despite differing session IDs, while swapping __setitem__ overload, swapping side-effecting eval steps, or deleting a cleanup action are all detected with location details.
    TEST(Stage5HirSnapshotTest, MountOrderInvarianceAndThreeMutationDetectors)
    {
        const auto Target = makeTarget();

        // Two independent dependency packages A and B.
        workspace::PackageCheckRequest ReqA;
        ReqA.Node.PackageName = "dep_a";
        ReqA.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        ReqA.Node.SourceFiles = {workspace::PackageSourceFile{.CanonicalModulePath = "dep_a", .InMemoryContent = "public func fa(x: i32) -> i32 { return x + 1; }\n"}};
        ReqA.Target = &Target;
        const auto OutA = workspace::WorkspaceChecker::checkPackage(ReqA);
        ASSERT_TRUE(OutA.Succeeded);

        workspace::PackageCheckRequest ReqB;
        ReqB.Node.PackageName = "dep_b";
        ReqB.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        ReqB.Node.SourceFiles = {workspace::PackageSourceFile{.CanonicalModulePath = "dep_b", .InMemoryContent = "public func fb(x: i32) -> i32 { return x + 2; }\n"}};
        ReqB.Target = &Target;
        const auto OutB = workspace::WorkspaceChecker::checkPackage(ReqB);
        ASSERT_TRUE(OutB.Succeeded);

        const std::string ConsumerSource =
            "import dep_a;\n"
            "import dep_b;\n"
            "public struct Box\n"
            "{\n"
            "    public var v: i32;\n"
            "    public func __setitem__(&self, val: i32, idx: i32) -> void { self.v = idx + val; }\n"
            "    public func __setitem__(&self, val: i32, idx: i64) -> void { self.v = val; }\n"
            "    public func __deinit__(&self) -> void { self.v = 0; }\n"
            "}\n"
            "func side(x: i32) -> i32 { return dep_a.fa(x) + dep_b.fb(x); }\n"
            "func combine(a: i32, b: i32) -> i32 { return a + b; }\n"
            "public func entry() -> i32\n"
            "{\n"
            "    var b = Box(v = 1);\n"
            "    defer { b.v += 10; }\n"
            "    b[0] = combine(side(1), side(2));\n"
            "    return b.v;\n"
            "}\n";

        auto CheckConsumer = [&](std::string RootDir, std::string Source, bool SwapMountOrder)
        {
            workspace::PackageCheckRequest Req;
            Req.Node.PackageName = "consumer";
            Req.Node.PackageRootDir = RootDir;
            Req.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
            Req.Node.SourceFiles = {workspace::PackageSourceFile{.PhysicalPath = std::filesystem::path(RootDir) / "consumer.ink", .CanonicalModulePath = "consumer", .InMemoryContent = std::move(Source)}};
            Req.PinnedDependencies = SwapMountOrder ? std::vector{OutB.Snapshot, OutA.Snapshot} : std::vector{OutA.Snapshot, OutB.Snapshot};
            Req.Target = &Target;
            return workspace::WorkspaceChecker::checkPackage(Req);
        };

        const auto Run1 = CheckConsumer("dir_alpha", ConsumerSource, false);
        const auto Run2 = CheckConsumer("dir_beta/nested", ConsumerSource, true);
        ASSERT_TRUE(Run1.Succeeded) << (Run1.Diagnostics.empty() ? "Run1 failed" : std::string(core::diagnosticMetadata(Run1.Diagnostics.front().Kind).Code) + ": " + core::diagnosticMetadata(Run1.Diagnostics.front().Kind).DefaultMessage);
        ASSERT_TRUE(Run2.Succeeded) << (Run2.Diagnostics.empty() ? "Run2 failed" : std::string(core::diagnosticMetadata(Run2.Diagnostics.front().Kind).Code) + ": " + core::diagnosticMetadata(Run2.Diagnostics.front().Kind).DefaultMessage);

        // Confirm session ModuleIds actually differ between Run1 (dep_a=0, dep_b=1) and Run2 (dep_b=0, dep_a=1).
        EXPECT_NE(Run1.Snapshot->session().findModuleByPath("dep_a"), Run2.Snapshot->session().findModuleByPath("dep_a"));

        const auto* Mod1 = Run1.Snapshot->findHirModule("consumer");
        const auto* Mod2 = Run2.Snapshot->findHirModule("consumer");
        ASSERT_NE(Mod1, nullptr);
        ASSERT_NE(Mod2, nullptr);

        const auto Snap1 = inspect::HirSnapshotComparer::captureModule(Run1.Snapshot->session(), *Mod1);
        const auto Snap2 = inspect::HirSnapshotComparer::captureModule(Run2.Snapshot->session(), *Mod2);
        const auto SameDiff = inspect::HirSnapshotComparer::compare(Snap1, Snap2);
        EXPECT_TRUE(SameDiff.Equal) << SameDiff.FunctionKey << " @ " << SameDiff.NodePath << ": " << SameDiff.LeftDetail << " vs " << SameDiff.RightDetail;

        const inspect::HirSnapshotOptions Structural{.IncludeOrigins = false};
        const auto Baseline = inspect::HirSnapshotComparer::captureModule(Run1.Snapshot->session(), *Mod1, Structural);
        ASSERT_TRUE(Baseline.CaptureError.empty()) << Baseline.CaptureError;

        // Mutation 1: swap __setitem__ overload from (i32, i32) to (i64, i32).
        std::string MutOverload = ConsumerSource;
        const auto Pos1 = MutOverload.find("b[0] =");
        ASSERT_NE(Pos1, std::string::npos);
        MutOverload.replace(Pos1, 6U, "const idx64: i64 = 0; b[idx64] =");
        const auto RunMut1 = CheckConsumer("dir_alpha", MutOverload, false);
        ASSERT_TRUE(RunMut1.Succeeded) << (RunMut1.Diagnostics.empty() ? "RunMut1 failed" : std::string(core::diagnosticMetadata(RunMut1.Diagnostics.front().Kind).Code) + ": " + core::diagnosticMetadata(RunMut1.Diagnostics.front().Kind).DefaultMessage);
        const auto SnapMut1 = inspect::HirSnapshotComparer::captureModule(RunMut1.Snapshot->session(), *RunMut1.Snapshot->findHirModule("consumer"), Structural);
        ASSERT_TRUE(SnapMut1.CaptureError.empty()) << SnapMut1.CaptureError;
        const auto Diff1 = inspect::HirSnapshotComparer::compare(Baseline, SnapMut1);
        EXPECT_FALSE(Diff1.Equal);
        EXPECT_NE(Diff1.FunctionKey.find("entry"), std::string::npos);

        // Mutation 2: swap the two side-effecting argument evaluation steps side(1) and side(2).
        std::string MutEvalOrder = ConsumerSource;
        const auto Pos2 = MutEvalOrder.find("combine(side(1), side(2))");
        ASSERT_NE(Pos2, std::string::npos);
        MutEvalOrder.replace(Pos2, 25U, "combine(side(2), side(1))");
        const auto RunMut2 = CheckConsumer("dir_alpha", MutEvalOrder, false);
        ASSERT_TRUE(RunMut2.Succeeded);
        const auto SnapMut2 = inspect::HirSnapshotComparer::captureModule(RunMut2.Snapshot->session(), *RunMut2.Snapshot->findHirModule("consumer"), Structural);
        ASSERT_TRUE(SnapMut2.CaptureError.empty()) << SnapMut2.CaptureError;
        const auto Diff2 = inspect::HirSnapshotComparer::compare(Baseline, SnapMut2);
        EXPECT_FALSE(Diff2.Equal);
        EXPECT_NE(Diff2.FunctionKey.find("entry"), std::string::npos);

        // Mutation 3: delete the defer cleanup action.
        std::string MutCleanup = ConsumerSource;
        const auto Pos3 = MutCleanup.find("    defer { b.v += 10; }\n");
        ASSERT_NE(Pos3, std::string::npos);
        MutCleanup.erase(Pos3, 25U);
        const auto RunMut3 = CheckConsumer("dir_alpha", MutCleanup, false);
        ASSERT_TRUE(RunMut3.Succeeded);
        const auto SnapMut3 = inspect::HirSnapshotComparer::captureModule(RunMut3.Snapshot->session(), *RunMut3.Snapshot->findHirModule("consumer"), Structural);
        ASSERT_TRUE(SnapMut3.CaptureError.empty()) << SnapMut3.CaptureError;
        const auto Diff3 = inspect::HirSnapshotComparer::compare(Baseline, SnapMut3);
        EXPECT_FALSE(Diff3.Equal);
        EXPECT_NE(Diff3.FunctionKey.find("entry"), std::string::npos);
        ink::test::detail::recordLayer("hir");
    }
} // namespace ink::toolchain::test
