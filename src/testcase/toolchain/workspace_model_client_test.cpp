#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "../diagnostic_coverage.h"
#include "ink/toolchain/workspace/lockfile.h"
#include "ink/toolchain/workspace/manifest.h"
#include "ink/toolchain/workspace/source_discovery.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

namespace ink::toolchain::workspace::test
{
    namespace
    {
        namespace fs = std::filesystem;

        std::atomic<std::uint64_t> TempDirSeq{1U};

        struct TempWorkspaceDir final
        {
                fs::path Root;

                explicit TempWorkspaceDir(std::string_view Prefix)
                {
                    std::error_code Ec;
                    Root = fs::temp_directory_path(Ec) / (std::string(Prefix) + "_" + std::to_string(TempDirSeq.fetch_add(1U)));
                    fs::remove_all(Root, Ec);
                    fs::create_directories(Root, Ec);
                }

                ~TempWorkspaceDir()
                {
                    std::error_code Ec;
                    fs::remove_all(Root, Ec);
                }

                std::string utf8() const
                {
                    return driver::pathToUtf8(Root);
                }

                void write(std::string_view RelPath, std::string_view Content) const
                {
                    const fs::path Full = Root / core::pathFromUtf8(RelPath).value();
                    std::error_code Ec;
                    fs::create_directories(Full.parent_path(), Ec);
                    std::ofstream Out(Full, std::ios::binary | std::ios::trunc);
                    Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
                    ASSERT_TRUE(Out.good());
                }
        };
    } // namespace

    // Every token.def keyword is reserved, while non-keywords and NFC-equivalent feature names follow the scanner.
    TEST(WorkspaceModelClientTest, ExternalKeysMatchLanguageIdentifiers)
    {
#define INK_KEYWORD(Name, Label, Spelling) EXPECT_FALSE(normalizeWorkspaceKey(Spelling, false)) << Spelling;
#include "ink/frontend/tokenizer/token.def"
#undef INK_KEYWORD
        EXPECT_FALSE(normalizeWorkspaceKey("_", false));
        EXPECT_FALSE(normalizeWorkspaceKey("a.b", false));
        EXPECT_FALSE(normalizeWorkspaceKey("a.attribute", true));
        EXPECT_TRUE(normalizeWorkspaceKey("match.catch", true));
        EXPECT_TRUE(normalizeWorkspaceKey("_name", false));
        const auto Key = normalizeWorkspaceKey("e\xCC\x81", false);
        ASSERT_TRUE(Key);
        EXPECT_EQ(*Key, "\xC3\xA9");
    }

    // A locator keeps A leased across an update, ignores stale mirror files, and refuses a revoked selector.
    TEST(WorkspaceModelClientTest, ResolvesManagedSysrootByGeneration)
    {
        TempWorkspaceDir Temp("managed_sysroot");
        Temp.write("target/.generations/gen_a/meta/std.a.inkmeta", "a");
        Temp.write("target/.generations/gen_b/meta/std.b.inkmeta", "b");
        Temp.write("target/meta/std.stale.inkmeta", "obsolete");
        Temp.write("target/current.generation", "gen_a\n");
        const driver::SysrootLocateOptions Request{.ExplicitSysroot = Temp.Root, .NormalizedTriple = "target", .RequireTargetLibDir = true};
        std::error_code Ec;
        const auto Leases = Temp.Root / "target/.generations/gen_a/.leases";
        {
            const auto First = driver::SysrootLocator::locate(Request);
            ASSERT_TRUE(First);
            ASSERT_EQ(First->StdPackages.size(), 1U);
            EXPECT_EQ(First->StdPackages.front().first, "std.a");
            Temp.write("target/current.generation", "gen_b\n");
            const auto Next = driver::SysrootLocator::locate(Request);
            ASSERT_TRUE(Next);
            ASSERT_EQ(Next->StdPackages.size(), 1U);
            EXPECT_EQ(Next->StdPackages.front().first, "std.b");
            EXPECT_NE(First->TargetLibDir, Next->TargetLibDir);
            EXPECT_FALSE(fs::is_empty(Leases, Ec));
            ASSERT_TRUE(fs::remove(Temp.Root / "target/current.generation", Ec));
            EXPECT_FALSE(driver::SysrootLocator::locate(Request));
        }
        EXPECT_TRUE(fs::is_empty(Leases, Ec));
    }

    // Verify workspace_model builds deterministic topological order, transitive closures, and diagnoses cycles, missing dependencies, duplicate names, and empty names without codegen/sema dependencies.
    TEST(WorkspaceModelClientTest, BuildsDeterministicDagAndDiagnosesGraphErrors)
    {
        // Valid 3-package DAG: app -> lib_b -> lib_a, app -> lib_a.
        const PackageSpecInput ValidSpecs[] = {
            PackageSpecInput{.PackageName = "app", .DirectDependencyNames = {"lib_b", "lib_a"}},
            PackageSpecInput{.PackageName = "lib_b", .DirectDependencyNames = {"lib_a"}},
            PackageSpecInput{.PackageName = "lib_a"},
        };
        const auto Graph = WorkspaceModelBuilder::buildGraph(ValidSpecs);
        ASSERT_TRUE(Graph.has_value());
        ASSERT_EQ(Graph->Nodes.size(), 3U);
        ASSERT_EQ(Graph->TopologicalOrder.size(), 3U);

        const auto IdA = Graph->findNode("lib_a");
        const auto IdB = Graph->findNode("lib_b");
        const auto IdApp = Graph->findNode("app");
        ASSERT_TRUE(IdA.has_value());
        ASSERT_TRUE(IdB.has_value());
        ASSERT_TRUE(IdApp.has_value());
        EXPECT_EQ(Graph->TopologicalOrder[0], *IdA);
        EXPECT_EQ(Graph->TopologicalOrder[1], *IdB);
        EXPECT_EQ(Graph->TopologicalOrder[2], *IdApp);

        const auto Closure = Graph->transitiveClosure(*IdApp);
        ASSERT_EQ(Closure.size(), 2U);
        EXPECT_EQ(Closure[0], *IdA);
        EXPECT_EQ(Closure[1], *IdB);

        PackageSpecInput NonSequential[] = {
            PackageSpecInput{.PackageName = "a", .DirectDependencyNames = {"c"}},
            PackageSpecInput{.PackageName = "b", .DirectDependencyNames = {"a"}},
            PackageSpecInput{.PackageName = "c", .DirectDependencyNames = {"d"}},
            PackageSpecInput{.PackageName = "d", .DirectDependencyNames = {"b"}},
        };
        for (int Round = 0; Round < 2; ++Round)
        {
            const auto Cycle = WorkspaceModelBuilder::buildGraph(NonSequential);
            ASSERT_FALSE(Cycle.has_value());
            EXPECT_NE(core::formatDiagnosticMessage(Cycle.error()).Message.find("a -> c -> d -> b -> a"), std::string::npos);
            std::swap(NonSequential[1], NonSequential[2]);
        }

        // Package dependency cycle -> INK-W0004.
        const PackageSpecInput CyclicSpecs[] = {
            PackageSpecInput{.PackageName = "pkg_a", .DirectDependencyNames = {"pkg_b"}},
            PackageSpecInput{.PackageName = "pkg_b", .DirectDependencyNames = {"pkg_a"}},
        };
        const auto CyclicRes = WorkspaceModelBuilder::buildGraph(CyclicSpecs);
        ASSERT_FALSE(CyclicRes.has_value());
        ink::test::expectDiagnostic(CyclicRes.error(), core::DiagnosticKind::WorkspacePackageCycle);

        // Missing dependency -> INK-W0005.
        const PackageSpecInput MissingDepSpecs[] = {
            PackageSpecInput{.PackageName = "app", .DirectDependencyNames = {"ghost"}},
        };
        const auto MissingRes = WorkspaceModelBuilder::buildGraph(MissingDepSpecs);
        ASSERT_FALSE(MissingRes.has_value());
        ink::test::expectDiagnostic(MissingRes.error(), core::DiagnosticKind::WorkspaceDependencyResolutionFailed);

        // Duplicate package name -> INK-W0006.
        const PackageSpecInput DupSpecs[] = {
            PackageSpecInput{.PackageName = "dup"},
            PackageSpecInput{.PackageName = "dup"},
        };
        const auto DupRes = WorkspaceModelBuilder::buildGraph(DupSpecs);
        ASSERT_FALSE(DupRes.has_value());
        ink::test::expectDiagnostic(DupRes.error(), core::DiagnosticKind::WorkspaceDuplicatePackageName);

        // Empty package name -> INK-W0002.
        const PackageSpecInput EmptySpecs[] = {
            PackageSpecInput{.PackageName = ""},
        };
        const auto EmptyRes = WorkspaceModelBuilder::buildGraph(EmptySpecs);
        ASSERT_FALSE(EmptyRes.has_value());
        ink::test::expectDiagnostic(EmptyRes.error(), core::DiagnosticKind::WorkspaceManifestParseFailed);
    }

    // Verify LockfileManager reproduces the exact 94-byte canonical SourceSha256 vector and canonical TOML format from manifest.md.
    TEST(WorkspaceModelClientTest, LockfileCanonical94ByteSourceSha256AndRoundTrip)
    {
        TempWorkspaceDir Dir("ink_lock_94b");
        Dir.write("ink.toml", "[package]\nname=\"P\"\nversion=\"1.0.0\"\n");
        Dir.write("src/mod.ink", "");

        BuildPlanOptions Opts;
        Opts.WriteLockfile = true;
        auto Graph = WorkspaceResolver::resolve(Dir.utf8(), Opts);
        ASSERT_TRUE(Graph.has_value()) << core::formatDiagnosticMessage(Graph.error()).Message;

        const std::string ExpectedToml =
            "FormatVersion = 1\n"
            "[[Packages]]\n"
            "Name = \"P\"\n"
            "Version = \"1.0.0\"\n"
            "Origin = \"LocalPath\"\n"
            "SourceLocator = \".\"\n"
            "SourceSha256 = \"599db66cd1d56e51f9d7cca045919846d3788f3f837b55f1e07be1cd4be27948\"\n"
            "Variants = []\n"
            "DirectDependencyNames = []\n"
            "DevDependencyNames = []\n";

        EXPECT_EQ(LockfileManager::serialize(Graph->Lockfile), ExpectedToml);

        // Unrelated untracked README must NOT alter SourceSha256.
        Dir.write("README.md", "ignored doc\n");
        auto Graph2 = WorkspaceResolver::resolve(Dir.utf8(), Opts);
        ASSERT_TRUE(Graph2.has_value());
        EXPECT_EQ(LockfileManager::serialize(Graph2->Lockfile), ExpectedToml);

        // Round-trip parse from disk ink.lock must produce identical LockfileDocument.
        auto ReadBack = LockfileManager::readFile(driver::pathToUtf8(Dir.Root / "ink.lock"));
        ASSERT_TRUE(ReadBack.has_value()) << core::formatDiagnosticMessage(ReadBack.error()).Message;
        EXPECT_EQ(*ReadBack, Graph->Lockfile);

        // Under --locked, modifying src/mod.ink must fail with INK-W0003.
        Dir.write("src/mod.ink", "public func x() -> i32 { return 1; }\n");
        BuildPlanOptions LockedOpts;
        LockedOpts.Locked = true;
        auto LockedRes = WorkspaceResolver::resolve(Dir.utf8(), LockedOpts);
        ASSERT_FALSE(LockedRes.has_value());
        ink::test::expectDiagnostic(LockedRes.error(), core::DiagnosticKind::WorkspaceLockfileMismatch);
    }

    // Verify ManifestLoader profile defaults, inheritance, workspace member selection, shared dependencies, and language version intersection.
    TEST(WorkspaceModelClientTest, ManifestProfilesMembersSharedDepsAndLanguageVersion)
    {
        TempWorkspaceDir Dir("ink_ws_manifest");
        Dir.write("ink.toml",
                  "[workspace]\n"
                  "members = [\"A\", \"B\", \"C\"]\n"
                  "exclude = [\"C\"]\n"
                  "default-members = [\"A\"]\n"
                  "\n"
                  "[workspace.dependencies]\n"
                  "SharedLib = { path = \"libs/SharedLib\", features = [\"trace\"] }\n"
                  "\n"
                  "[profile.shipping]\n"
                  "inherits = \"release\"\n"
                  "opt-level = 3\n"
                  "debug-info = \"none\"\n"
                  "strip = true\n");
        Dir.write("libs/SharedLib/ink.toml",
                  "[package]\nname = \"SharedLib\"\nversion = \"1.0.0\"\nink-version = \"1.2.0\"\n"
                  "[features]\ntrace = []\nlog = [\"trace\"]\ndefault = [\"log\"]\n");
        Dir.write("libs/SharedLib/src/mod.ink", "public func s() -> i32 { return 1; }\n");

        Dir.write("A/ink.toml",
                  "[package]\nname = \"A\"\nversion = \"0.1.0\"\n"
                  "[dependencies]\nSharedLib = { workspace = true, features = [\"log\"] }\n");
        Dir.write("A/src/mod.ink", "public func a() -> i32 { return 2; }\n");

        Dir.write("B/ink.toml", "[package]\nname = \"B\"\nversion = \"0.1.0\"\n");
        Dir.write("B/src/mod.ink", "public func b() -> i32 { return 3; }\n");

        Dir.write("C/ink.toml", "[package]\nname = \"C\"\nversion = \"0.1.0\"\n");
        Dir.write("C/src/mod.ink", "public func c() -> i32 { return 4; }\n");

        // Language version 1.1.0 only -> fails for SharedLib requiring 1.2.0 (INK-W0005).
        {
            BuildPlanOptions Opts;
            Opts.WriteLockfile = false;
            Opts.SupportedLanguageVersionsOverride = std::vector<core::Version>{core::Version(1U, 1U, 0U)};
            auto FailRes = WorkspaceResolver::resolve(Dir.utf8(), Opts);
            ASSERT_FALSE(FailRes.has_value());
            ink::test::expectDiagnostic(FailRes.error(), core::DiagnosticKind::WorkspaceDependencyResolutionFailed);
        }

        // Language version 1.3.0 satisfies >= 1.2.0, default selection picks only A (+ SharedLib dep), shipping profile inherits release.
        {
            BuildPlanOptions Opts;
            Opts.WriteLockfile = false;
            Opts.ProfileName = "shipping";
            Opts.SupportedLanguageVersionsOverride = std::vector<core::Version>{core::Version(1U, 3U, 0U)};
            auto Res = WorkspaceResolver::resolve(Dir.utf8(), Opts);
            ASSERT_TRUE(Res.has_value()) << core::formatDiagnosticMessage(Res.error()).Message;
            EXPECT_EQ(Res->EffectiveProfile.BuildModeValue, driver::DriverBuildMode::Release);
            EXPECT_EQ(Res->EffectiveProfile.OptLevel, codegen::CodeGenOptLevel::O3);
            EXPECT_EQ(Res->EffectiveProfile.DebugInfo, codegen::DebugInfoLevel::None);
            EXPECT_TRUE(Res->EffectiveProfile.StripSymbols);
            ASSERT_EQ(Res->SelectedRootIndices.size(), 1U);
            EXPECT_EQ(Res->Nodes[Res->SelectedRootIndices[0]].Manifest.Name, "A");
            const auto SharedIdx = Res->findNode("SharedLib");
            ASSERT_TRUE(SharedIdx.has_value());
            EXPECT_TRUE(Res->Nodes[*SharedIdx].FeatureInputs.at("trace"));
            EXPECT_TRUE(Res->Nodes[*SharedIdx].FeatureInputs.at("log"));
        }

        // --workspace picks A and B (never excluded C); -p C fails; -p B picks only B.
        {
            BuildPlanOptions Opts;
            Opts.WriteLockfile = false;
            Opts.AllWorkspaceMembers = true;
            Opts.SupportedLanguageVersionsOverride = std::vector<core::Version>{core::Version(1U, 2U, 0U)};
            auto Res = WorkspaceResolver::resolve(Dir.utf8(), Opts);
            ASSERT_TRUE(Res.has_value()) << core::formatDiagnosticMessage(Res.error()).Message;
            EXPECT_EQ(Res->SelectedRootIndices.size(), 2U);
            EXPECT_TRUE(Res->findNode("A").has_value());
            EXPECT_TRUE(Res->findNode("B").has_value());
            EXPECT_FALSE(Res->findNode("C").has_value());

            BuildPlanOptions ExcludedOpts;
            ExcludedOpts.WriteLockfile = false;
            ExcludedOpts.SelectedPackages = {"C"};
            auto ExclRes = WorkspaceResolver::resolve(Dir.utf8(), ExcludedOpts);
            ASSERT_FALSE(ExclRes.has_value());
            ink::test::expectDiagnostic(ExclRes.error(), core::DiagnosticKind::WorkspaceDependencyResolutionFailed);
        }

        // BOM rejection and non-root [profile.*] rejection -> INK-W0002.
        {
            Dir.write("B/ink.toml", "\xEF\xBB\xBF[package]\nname = \"B\"\nversion = \"0.1.0\"\n");
            auto BomRes = ManifestLoader::loadPackageManifest(driver::pathToUtf8(Dir.Root / "B/ink.toml"));
            ASSERT_FALSE(BomRes.has_value());
            ink::test::expectDiagnostic(BomRes.error(), core::DiagnosticKind::WorkspaceManifestParseFailed);

            Dir.write("B/ink.toml", "[package]\nname = \"B\"\nversion = \"0.1.0\"\n[profile.custom]\nopt-level = 3\n");
            auto WsSpec = ManifestLoader::loadWorkspaceManifest(driver::pathToUtf8(Dir.Root / "ink.toml"));
            ASSERT_TRUE(WsSpec.has_value());
            auto NonRootProf = ManifestLoader::loadPackageManifest(driver::pathToUtf8(Dir.Root / "B/ink.toml"), &*WsSpec);
            ASSERT_FALSE(NonRootProf.has_value());
            ink::test::expectDiagnostic(NonRootProf.error(), core::DiagnosticKind::WorkspaceManifestParseFailed);
        }

        // Missing manifest (INK-W0001), unknown profile (INK-W0007), and missing source root (INK-W0008).
        {
            TempWorkspaceDir EmptyDir("ink_ws_missing_manifest");
            BuildPlanOptions MissingOpts;
            MissingOpts.WriteLockfile = false;
            INK_ASSERT_ERROR_DIAGNOSTIC(WorkspaceResolver::resolve(EmptyDir.utf8(), MissingOpts), WorkspaceManifestNotFound);

            BuildPlanOptions UnknownProfOpts;
            UnknownProfOpts.WriteLockfile = false;
            UnknownProfOpts.ProfileName = "nonexistent_profile";
            UnknownProfOpts.SupportedLanguageVersionsOverride = std::vector<core::Version>{core::Version(1U, 3U, 0U)};
            INK_ASSERT_ERROR_DIAGNOSTIC(WorkspaceResolver::resolve(Dir.utf8(), UnknownProfOpts), WorkspaceUnknownFeatureOrProfile);

            TempWorkspaceDir NoSrcDir("ink_ws_missing_src");
            NoSrcDir.write("ink.toml", "[package]\nname = \"NoSrc\"\nversion = \"0.1.0\"\n");
            BuildPlanOptions NoSrcOpts;
            NoSrcOpts.WriteLockfile = false;
            INK_ASSERT_ERROR_DIAGNOSTIC(WorkspaceResolver::resolve(NoSrcDir.utf8(), NoSrcOpts), WorkspaceSourceDiscoveryFailed);
        }
    }

    // Verify feature unification, dev-dependency isolation, test roots, UI groups, version requirements, and cross-package physical alias INK-S0104.
    TEST(WorkspaceModelClientTest, FeaturesTestRootsUiGroupsAndPhysicalIdentity)
    {
        // Version constraint boundary tests.
        {
            const auto Exact = VersionRequirement::parse("1.2.3");
            ASSERT_TRUE(Exact.has_value());
            EXPECT_TRUE(Exact->matches(core::Version(1U, 2U, 3U)));
            EXPECT_FALSE(Exact->matches(core::Version(1U, 2U, 4U)));

            const auto Tilde = VersionRequirement::parse("~1.2.3");
            ASSERT_TRUE(Tilde.has_value());
            EXPECT_TRUE(Tilde->matches(core::Version(1U, 2U, 9U)));
            EXPECT_FALSE(Tilde->matches(core::Version(1U, 3U, 0U)));

            const auto Caret1 = VersionRequirement::parse("^1.2.3");
            ASSERT_TRUE(Caret1.has_value());
            EXPECT_TRUE(Caret1->matches(core::Version(1U, 9U, 0U)));
            EXPECT_FALSE(Caret1->matches(core::Version(2U, 0U, 0U)));

            const auto Caret0 = VersionRequirement::parse("^0.2.3");
            ASSERT_TRUE(Caret0.has_value());
            EXPECT_TRUE(Caret0->matches(core::Version(0U, 2U, 9U)));
            EXPECT_FALSE(Caret0->matches(core::Version(0U, 3U, 0U)));

            const auto Caret00 = VersionRequirement::parse("^0.0.3");
            ASSERT_TRUE(Caret00.has_value());
            EXPECT_TRUE(Caret00->matches(core::Version(0U, 0U, 3U)));
            EXPECT_FALSE(Caret00->matches(core::Version(0U, 0U, 4U)));

            const auto CaretZero = VersionRequirement::parse("^0.0.0");
            ASSERT_TRUE(CaretZero.has_value());
            EXPECT_TRUE(CaretZero->matches(core::Version(0U, 0U, 0U)));
            EXPECT_FALSE(CaretZero->matches(core::Version(0U, 0U, 1U)));

            EXPECT_FALSE(VersionRequirement::parse("1.2").has_value());
            EXPECT_FALSE(VersionRequirement::parse("1.2.*").has_value());
        }

        // Test roots, UI grouping, and dev-dependency isolation.
        TempWorkspaceDir Dir("ink_test_roots");
        Dir.write("mock/ink.toml", "[package]\nname = \"mock\"\nversion = \"0.1.0\"\n");
        Dir.write("mock/src/mod.ink", "public func m() -> i32 { return 7; }\n");

        Dir.write("pkg/ink.toml",
                  "[package]\nname = \"pkg\"\nversion = \"0.1.0\"\n"
                  "unit-tests = \"src/unit\"\n"
                  "integration-tests = \"tests\"\n"
                  "ui-tests = \"ui\"\n"
                  "[dev-dependencies]\nmock = { path = \"../mock\" }\n");
        Dir.write("pkg/src/mod.ink", "public func run() -> i32 { return 1; }\n");
        Dir.write("pkg/src/unit/smoke.ink", "import mock;\n#[test] func t() -> void {}\n");
        Dir.write("pkg/tests/api.ink", "func main() -> i32 { return 0; }\n");
        Dir.write("pkg/ui/bad.ink", "// expected-error INK-T0005 @2:1..2:3\n0b\n");
        Dir.write("pkg/ui/pair/a.ink", "public func a() -> i32 { return 1; }\n");
        Dir.write("pkg/ui/pair/b.ink", "public func b() -> i32 { return 2; }\n");

        BuildPlanOptions Opts;
        Opts.WriteLockfile = false;
        Opts.BuildUnitTests = true;
        Opts.DiscoverIntegrationTests = true;
        Opts.DiscoverUiTests = true;
        auto Graph = WorkspaceResolver::resolve(driver::pathToUtf8(Dir.Root / "pkg"), Opts);
        ASSERT_TRUE(Graph.has_value()) << core::formatDiagnosticMessage(Graph.error()).Message;

        // Normal graph excludes unit-tests, integration-tests, ui-tests, and dev-dependency mock.
        EXPECT_FALSE(Graph->findNode("mock").has_value());
        const auto PkgIdx = Graph->findNode("pkg");
        ASSERT_TRUE(PkgIdx.has_value());
        EXPECT_EQ(Graph->Nodes[*PkgIdx].SourceFiles.size(), 1U);
        EXPECT_EQ(Graph->Nodes[*PkgIdx].IntegrationSourceFiles.size(), 1U);
        ASSERT_EQ(Graph->Nodes[*PkgIdx].UiGroups.size(), 2U);
        EXPECT_EQ(Graph->Nodes[*PkgIdx].UiGroups[0].PackageName, "bad");
        EXPECT_EQ(Graph->Nodes[*PkgIdx].UiGroups[0].SourceFiles.size(), 1U);
        EXPECT_EQ(Graph->Nodes[*PkgIdx].UiGroups[1].PackageName, "pair");
        EXPECT_EQ(Graph->Nodes[*PkgIdx].UiGroups[1].SourceFiles.size(), 2U);

        // Unit test graph includes unit-tests subdir AND dev-dependency mock!
        const auto* UnitGraphSpec = Graph->findTestGraph("pkg", TestGraphKind::Unit);
        ASSERT_NE(UnitGraphSpec, nullptr);
        ASSERT_NE(UnitGraphSpec->Graph, nullptr);
        EXPECT_TRUE(UnitGraphSpec->Graph->findNode("mock").has_value());
        const auto UnitPkgIdx = UnitGraphSpec->Graph->findNode("pkg");
        ASSERT_TRUE(UnitPkgIdx.has_value());
        EXPECT_TRUE(UnitGraphSpec->Graph->Nodes[*UnitPkgIdx].IsUnitTestBuild);
        EXPECT_EQ(UnitGraphSpec->Graph->Nodes[*UnitPkgIdx].SourceFiles.size(), 2U);

        // Integration test graph exposes normal pkg (without mock direct dep) + mock in DirectDepIndices!
        const auto* IntGraphSpec = Graph->findTestGraph("pkg", TestGraphKind::Integration);
        ASSERT_NE(IntGraphSpec, nullptr);
        ASSERT_EQ(IntGraphSpec->DirectDepIndices.size(), 2U);
        const auto IntPkgIdx = IntGraphSpec->Graph->findNode("pkg");
        ASSERT_TRUE(IntPkgIdx.has_value());
        EXPECT_TRUE(IntGraphSpec->Graph->Nodes[*IntPkgIdx].DirectDepIndices.empty());

        // Cross-package physical identity conflict via hard link -> INK-S0104!
        TempWorkspaceDir AliasDir("ink_alias_test");
        AliasDir.write("P/ink.toml", "[package]\nname = \"P\"\nversion = \"0.1.0\"\n[dependencies]\nQ = { path = \"../Q\" }\n");
        AliasDir.write("P/src/mod.ink", "public func p() -> i32 { return 1; }\n");
        AliasDir.write("Q/ink.toml", "[package]\nname = \"Q\"\nversion = \"0.1.0\"\n");
        AliasDir.write("Q/src/mod.ink", "public func q() -> i32 { return 2; }\n");
        std::error_code HardLinkEc;
        fs::create_hard_link(AliasDir.Root / "Q/src/mod.ink", AliasDir.Root / "P/src/shared.ink", HardLinkEc);
        if (!HardLinkEc)
        {
            BuildPlanOptions AliasOpts;
            AliasOpts.WriteLockfile = false;
            auto AliasRes = WorkspaceResolver::resolve(driver::pathToUtf8(AliasDir.Root / "P"), AliasOpts);
            ASSERT_FALSE(AliasRes.has_value());
            ink::test::expectDiagnostic(AliasRes.error(), core::DiagnosticKind::SemaModulePhysicalFileAlias);
        }
    }

    // Verify LockfileManager::commit merges independent scopes cleanly and requests ResolveAgain when a read scope changes.
    TEST(WorkspaceModelClientTest, LockfileCommitConcurrentScopeMergeAndConflict)
    {
        TempWorkspaceDir Dir("ink_lock_commit");
        const std::string LockPath = driver::pathToUtf8(Dir.Root / "ink.lock");

        LockfileDocument BaseDoc;
        LockedPackageEntry NormalEntry;
        NormalEntry.Name = "App";
        NormalEntry.Version = core::Version(1U, 0U, 0U);
        NormalEntry.Origin = PackageOriginKind::LocalPath;
        NormalEntry.SourceLocator = ".";
        BaseDoc.Packages.push_back(NormalEntry);

        LockfileBaseline Base;
        Base.Lockfile = BaseDoc;

        // Write initial lockfile to disk.
        {
            std::ofstream Out(Dir.Root / "ink.lock", std::ios::binary | std::ios::trunc);
            const std::string Text = LockfileManager::serialize(BaseDoc);
            Out.write(Text.data(), static_cast<std::streamsize>(Text.size()));
        }

        // Process 1 adds Unit test scope concurrently.
        LockfileDocument DocWithUnit = BaseDoc;
        LockedPackageEntry UnitEntry = NormalEntry;
        UnitEntry.Scope = TestScope{"App", TestGraphKind::Unit};
        DocWithUnit.Packages.push_back(UnitEntry);
        const std::optional<TestScope> UnitReadScopes[] = {TestScope{"App", TestGraphKind::Unit}};
        auto Commit1 = LockfileManager::commit(LockPath, Base, DocWithUnit, UnitReadScopes);
        ASSERT_TRUE(Commit1.has_value());
        EXPECT_EQ(*Commit1, LockfileCommit::Committed);

        // Process 2 (with stale Base before Unit existed) adds Integration scope -> must merge both!
        LockfileDocument DocWithInt = BaseDoc;
        LockedPackageEntry IntEntry = NormalEntry;
        IntEntry.Scope = TestScope{"App", TestGraphKind::Integration};
        DocWithInt.Packages.push_back(IntEntry);
        const std::optional<TestScope> IntReadScopes[] = {TestScope{"App", TestGraphKind::Integration}};
        auto Commit2 = LockfileManager::commit(LockPath, Base, DocWithInt, IntReadScopes);
        ASSERT_TRUE(Commit2.has_value());
        EXPECT_EQ(*Commit2, LockfileCommit::Committed);

        auto FinalDoc = LockfileManager::readFile(LockPath);
        ASSERT_TRUE(FinalDoc.has_value());
        EXPECT_EQ(FinalDoc->Packages.size(), 3U);

        // Process 3 with stale Base trying to touch Unit scope (which Process 1 modified) -> ResolveAgain!
        auto Commit3 = LockfileManager::commit(LockPath, Base, DocWithUnit, UnitReadScopes);
        ASSERT_TRUE(Commit3.has_value());
        EXPECT_EQ(*Commit3, LockfileCommit::ResolveAgain);
    }

    // Verify all five ink.toml [comptime] resource-limit keys parse and resolve into ResolvedRequestConfig.
    TEST(WorkspaceModelClientTest, ParsesAllFiveManifestComptimeLimits)
    {
        TempWorkspaceDir Dir("ink_manifest_comptime_limits");
        Dir.write("ink.toml",
                  "[package]\n"
                  "name = \"limits_pkg\"\n"
                  "version = \"0.1.0\"\n"
                  "[comptime]\n"
                  "max-steps = 2048\n"
                  "max-call-depth = 48\n"
                  "max-heap-bytes = 131072\n"
                  "max-heap-slots = 512\n"
                  "max-template-depth = 40\n");

        const auto Loaded = ManifestLoader::loadPackageManifest(driver::pathToUtf8(Dir.Root / "ink.toml"));
        ASSERT_TRUE(Loaded.has_value());
        const auto Resolved = Loaded->LimitOverrides.resolve(core::ConfigEnvironmentSnapshot{});
        ASSERT_TRUE(Resolved.has_value());
        EXPECT_EQ(Resolved->Sema.ComptimeMaxSteps, 2048U);
        EXPECT_EQ(Resolved->Sema.ComptimeMaxCallDepth, 48U);
        EXPECT_EQ(Resolved->Sema.ComptimeMaxHeapBytes, 131072U);
        EXPECT_EQ(Resolved->Sema.ComptimeMaxHeapSlots, 512U);
        EXPECT_EQ(Resolved->Sema.TemplateMaxInstantiationDepth, 40U);
    }
} // namespace ink::toolchain::workspace::test
