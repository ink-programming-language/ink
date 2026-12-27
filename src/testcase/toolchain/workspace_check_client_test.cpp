#include "../diagnostic_coverage.h"
#include "../process.h"
#include "ink/core/support/cancellation.h"
#include "ink/sema/session/module_interface.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>

namespace ink::toolchain::workspace::test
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

        void writeSource(const std::filesystem::path& Path, std::string_view Text)
        {
            std::error_code Ec;
            std::filesystem::create_directories(Path.parent_path(), Ec);
            ASSERT_FALSE(Ec);
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            Out.write(Text.data(), static_cast<std::streamsize>(Text.size()));
            ASSERT_TRUE(Out);
        }
    } // namespace

    // Verify independent CheckOnly two-package sealing from an empty directory, intermediate directory modules, memory adapter isLoadedFromMetadata()==false, multi-consumer isolation, and failure/cancellation non-delivery.
    TEST(WorkspaceCheckClientTest, TwoPackageCheckOnlyEmptyDirAdapterIsolationAndFailurePropagation)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Target = makeTarget();

        const auto LibRoot = Temp.path() / "lib";
        const auto LibMod = LibRoot / "mod.ink";
        const auto LibLeaf = LibRoot / "sub" / "leaf.ink";
        const auto AppRoot = Temp.path() / "app";
        const auto AppMod = AppRoot / "mod.ink";
        const auto EmptyWorkDir = Temp.path() / "empty_out";
        std::filesystem::create_directories(EmptyWorkDir);

        writeSource(LibMod, "public func baseValue() -> i32 { return 20; }\n");
        writeSource(LibLeaf, "public func leafValue() -> i32 { return 22; }\n");
        writeSource(AppMod,
                    "import lib;\n"
                    "from lib.sub import leaf;\n"
                    "public func answer() -> i32 { return lib.baseValue() + leaf.leafValue(); }\n");

        const PackageSpecInput Specs[] = {
            PackageSpecInput{
                .PackageName = "lib",
                .PackageRootDir = LibRoot,
                .BootstrapMode = driver::DriverBootstrapMode::NoCore,
                .SourceFiles = {
                    PackageSourceFile{.PhysicalPath = LibMod, .CanonicalModulePath = "lib", .IsDirectoryMod = true},
                    PackageSourceFile{.PhysicalPath = LibLeaf, .CanonicalModulePath = "lib.sub.leaf", .IsDirectoryMod = false},
                },
            },
            PackageSpecInput{
                .PackageName = "app",
                .PackageRootDir = AppRoot,
                .BootstrapMode = driver::DriverBootstrapMode::NoCore,
                .SourceFiles = {
                    PackageSourceFile{.PhysicalPath = AppMod, .CanonicalModulePath = "app", .IsDirectoryMod = true},
                },
                .DirectDependencyNames = {"lib"},
            },
        };

        const auto Graph = WorkspaceModelBuilder::buildGraph(Specs);
        ASSERT_TRUE(Graph.has_value());

        WorkspaceCheckOptions Opts;
        Opts.Target = &Target;
        const auto Outcomes = WorkspaceChecker::checkGraph(*Graph, Opts);
        ASSERT_EQ(Outcomes.size(), 2U);

        const auto& LibOut = Outcomes[*Graph->findNode("lib")];
        const auto& AppOut = Outcomes[*Graph->findNode("app")];
        ASSERT_TRUE(LibOut.Succeeded) << (LibOut.Diagnostics.empty() ? "lib failed" : core::diagnosticMetadata(LibOut.Diagnostics.front().Kind).Code);
        ASSERT_NE(LibOut.Snapshot, nullptr);
        ASSERT_TRUE(AppOut.Succeeded) << (AppOut.Diagnostics.empty() ? "app failed" : std::string(core::diagnosticMetadata(AppOut.Diagnostics.front().Kind).Code) + ": " + core::diagnosticMetadata(AppOut.Diagnostics.front().Kind).DefaultMessage);
        ASSERT_NE(AppOut.Snapshot, nullptr);

        // Verify intermediate directory "lib.sub" was recorded and mounted with isLoadedFromMetadata()==false.
        ASSERT_EQ(LibOut.Snapshot->intermediateDirectories().size(), 1U);
        EXPECT_EQ(LibOut.Snapshot->intermediateDirectories()[0], "lib.sub");
        for (const sema::ModuleId DepModId : AppOut.Snapshot->session().loadedDependencyModules())
        {
            const sema::ModuleInterface* Mod = AppOut.Snapshot->session().getModule(DepModId);
            ASSERT_NE(Mod, nullptr);
            EXPECT_FALSE(Mod->isLoadedFromMetadata());
        }
        const auto SubDirMod = AppOut.Snapshot->session().findModuleByPath("lib.sub");
        ASSERT_TRUE(SubDirMod.has_value());
        EXPECT_FALSE(AppOut.Snapshot->session().getModule(*SubDirMod)->isConcreteModule());

        // Empty output directory must remain completely untouched (CheckOnly never emits objects/manifests).
        EXPECT_TRUE(std::filesystem::is_empty(EmptyWorkDir));

        // Verify two independent consumers sharing the exact same readonly LibOut.Snapshot remain fully isolated.
        PackageCheckRequest Consumer1;
        Consumer1.Node.PackageName = "c1";
        Consumer1.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        Consumer1.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "c1", .IsDirectoryMod = false, .InMemoryContent = "import lib;\npublic func f1() -> i32 { return lib.baseValue() + 1; }\n"}};
        Consumer1.PinnedDependencies = {LibOut.Snapshot};
        Consumer1.Target = &Target;

        PackageCheckRequest Consumer2;
        Consumer2.Node.PackageName = "c2";
        Consumer2.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        Consumer2.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "c2", .IsDirectoryMod = false, .InMemoryContent = "import lib;\npublic func f2() -> i32 { return lib.baseValue() + 2; }\n"}};
        Consumer2.PinnedDependencies = {LibOut.Snapshot};
        Consumer2.Target = &Target;

        const auto C1Out = WorkspaceChecker::checkPackage(Consumer1);
        const auto C2Out = WorkspaceChecker::checkPackage(Consumer2);
        ASSERT_TRUE(C1Out.Succeeded);
        ASSERT_TRUE(C2Out.Succeeded);
        EXPECT_NE(C1Out.Snapshot->identity().SnapshotId, C2Out.Snapshot->identity().SnapshotId);
        EXPECT_FALSE(C1Out.Snapshot->session().findModuleByPath("c2").has_value());
        EXPECT_FALSE(C2Out.Snapshot->session().findModuleByPath("c1").has_value());

        // Verify importing non-concrete intermediate dir directly is rejected (INK-S0111 and INK-S0115).
        PackageCheckRequest BadDirImport;
        BadDirImport.Node.PackageName = "bad_dir";
        BadDirImport.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        BadDirImport.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "bad_dir", .IsDirectoryMod = false, .InMemoryContent = "import lib.sub;\n"}};
        BadDirImport.PinnedDependencies = {LibOut.Snapshot};
        BadDirImport.Target = &Target;
        const auto BadDirOut = WorkspaceChecker::checkPackage(BadDirImport);
        EXPECT_FALSE(BadDirOut.Succeeded);
        EXPECT_EQ(BadDirOut.Snapshot, nullptr);
        ASSERT_FALSE(BadDirOut.Diagnostics.empty());
        ink::test::expectDiagnostic(BadDirOut.Diagnostics.front(), core::DiagnosticKind::SemaModuleNotFound);

        PackageCheckRequest BadWildcardDir;
        BadWildcardDir.Node.PackageName = "bad_wild";
        BadWildcardDir.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
        BadWildcardDir.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "bad_wild", .IsDirectoryMod = false, .InMemoryContent = "from lib.sub import *;\n"}};
        BadWildcardDir.PinnedDependencies = {LibOut.Snapshot};
        BadWildcardDir.Target = &Target;
        const auto BadWildOut = WorkspaceChecker::checkPackage(BadWildcardDir);
        EXPECT_FALSE(BadWildOut.Succeeded);
        EXPECT_EQ(BadWildOut.Snapshot, nullptr);
        ASSERT_FALSE(BadWildOut.Diagnostics.empty());
        ink::test::expectDiagnostic(BadWildOut.Diagnostics.front(), core::DiagnosticKind::SemaWildcardImportNonModule);

        // Verify cancellation delivers no snapshot and sets Cancelled=true.
        core::CancellationSource CancelSrc;
        CancelSrc.cancel();
        WorkspaceCheckOptions CancelledOpts;
        CancelledOpts.Target = &Target;
        CancelledOpts.Cancel = CancelSrc.token();
        const auto CancelledOutcomes = WorkspaceChecker::checkGraph(*Graph, CancelledOpts);
        for (const auto& O : CancelledOutcomes)
        {
            EXPECT_TRUE(O.Cancelled);
            EXPECT_FALSE(O.Succeeded);
            EXPECT_EQ(O.Snapshot, nullptr);
        }

        // Verify upstream failure delivers no snapshot and downstream does not fall back to any historical snapshot.
        PackageSpecInput BrokenSpecs[2] = {Specs[0], Specs[1]};
        BrokenSpecs[0].SourceFiles[0].InMemoryContent = "public func baseValue() -> i32 { return \"bad\"; }\n";
        const auto BrokenGraph = WorkspaceModelBuilder::buildGraph(BrokenSpecs);
        ASSERT_TRUE(BrokenGraph.has_value());
        const auto BrokenOutcomes = WorkspaceChecker::checkGraph(*BrokenGraph, Opts);
        const auto& BrokenLib = BrokenOutcomes[*BrokenGraph->findNode("lib")];
        const auto& BrokenApp = BrokenOutcomes[*BrokenGraph->findNode("app")];
        EXPECT_FALSE(BrokenLib.Succeeded);
        EXPECT_EQ(BrokenLib.Snapshot, nullptr);
        EXPECT_FALSE(BrokenApp.Succeeded);
        EXPECT_EQ(BrokenApp.Snapshot, nullptr);
        ASSERT_FALSE(BrokenApp.Diagnostics.empty());
        ink::test::expectDiagnostic(BrokenApp.Diagnostics.front(), core::DiagnosticKind::WorkspaceDependencyResolutionFailed);
    }
} // namespace ink::toolchain::workspace::test
