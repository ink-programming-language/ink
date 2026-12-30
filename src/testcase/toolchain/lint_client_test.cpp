#include "../diagnostic_coverage.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/source/text_edit.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/toolchain/lint/fixit_engine.h"
#include "ink/toolchain/lint/lint_pass.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace ws = ink::toolchain::workspace;
    namespace lnt = ink::toolchain::lint;

    std::atomic<std::uint64_t> TempCounter{0U};

    struct ScopedTempDir
    {
            fs::path Root;

            ScopedTempDir()
            {
                std::error_code Ec;
                const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
                Root = fs::temp_directory_path(Ec) / ("ink_lint_client_test_" + std::to_string(Stamp) + "_" + std::to_string(TempCounter.fetch_add(1U)));
                fs::create_directories(Root, Ec);
            }

            ~ScopedTempDir()
            {
                std::error_code Ec;
                fs::remove_all(Root, Ec);
            }
    };

    std::string utf8Path(const fs::path& P)
    {
        const auto U8 = P.u8string();
        std::string S(reinterpret_cast<const char*>(U8.data()), U8.size());
        std::replace(S.begin(), S.end(), '\\', '/');
        return S;
    }

    void writeText(const fs::path& P, std::string_view Content)
    {
        std::error_code Ec;
        fs::create_directories(P.parent_path(), Ec);
        std::ofstream Out(P, std::ios::binary | std::ios::trunc);
        Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
    }

    std::string readText(const fs::path& P)
    {
        std::ifstream In(P, std::ios::binary);
        return std::string((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
    }

    ws::PackageCheckOutcome checkSingleFileWithLints(const fs::path& FilePath, std::string_view SourceText, std::shared_ptr<const ink::sema::LintRegistry> Lints)
    {
        writeText(FilePath, SourceText);
        const ink::target::TargetContext Target = ink::target::TargetContext::native();
        const std::string Triple = ink::toolchain::driver::TargetSpecResolver::hostDefaultTriple();

        // Check std.builtin once from repo source so builtin attributes (#[repr], #[abi], #[linkExport], #[allow]) and move() are bound.
        const fs::path BuiltinFile = fs::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
        ws::PackageCheckRequest BuiltinReq;
        BuiltinReq.Node.NodeIndex = 0U;
        BuiltinReq.Node.PackageName = "std.builtin";
        BuiltinReq.Node.PackageSemVer = "0.1.0";
        BuiltinReq.Node.PackageRootDir = BuiltinFile.parent_path();
        BuiltinReq.Node.BootstrapMode = ink::toolchain::driver::DriverBootstrapMode::BuildingBuiltin;
        ws::PackageSourceFile BuiltinSrc;
        BuiltinSrc.PhysicalPath = BuiltinFile;
        BuiltinSrc.CanonicalModulePath = "std.builtin";
        BuiltinSrc.IsDirectoryMod = true;
        BuiltinReq.Node.SourceFiles.push_back(std::move(BuiltinSrc));
        BuiltinReq.Target = &Target;
        BuiltinReq.NormalizedTriple = Triple;
        BuiltinReq.ValidatedLints = Lints;
        auto BuiltinOut = ws::WorkspaceChecker::checkPackage(BuiltinReq);
        EXPECT_TRUE(BuiltinOut.Succeeded);

        ws::PackageCheckRequest Req;
        Req.Node.NodeIndex = 1U;
        Req.Node.PackageName = "lintdemo";
        Req.Node.PackageSemVer = "0.1.0";
        Req.Node.PackageRootDir = FilePath.parent_path();
        Req.Node.BootstrapMode = ink::toolchain::driver::DriverBootstrapMode::NoCore;
        if (BuiltinOut.Snapshot != nullptr)
        {
            Req.PinnedDependencies.push_back(BuiltinOut.Snapshot);
            Req.DirectDependencyNames.push_back("std.builtin");
        }
        ws::PackageSourceFile Src;
        Src.PhysicalPath = FilePath;
        Src.CanonicalModulePath = "lintdemo";
        Src.IsDirectoryMod = true;
        Src.InMemoryContent = std::string(SourceText);
        Req.Node.SourceFiles.push_back(std::move(Src));
        Req.Target = &Target;
        Req.NormalizedTriple = Triple;
        Req.ValidatedLints = std::move(Lints);
        return ws::WorkspaceChecker::checkPackage(Req);
    }

    // Verifies all four LintCategory passes emit INK-L0003, extension #[allow(...)] and #[allow(all)] suppress findings cleanly without unknown-lint warnings, profiles/overrides alter severities, and MachineApplicable FixSuggestions apply cleanly.
    TEST(LintClientTest, AllCategoriesSuppressionProfilesAndFixSuggestion)
    {
        ScopedTempDir Tmp;
        const fs::path ModFile = Tmp.Root / "mod.ink";

        const std::string Source =
            "#[repr(\"C\")]\n"
            "public struct BigPayload\n"
            "{\n"
            "    public var data: array[u64, 16];\n"
            "}\n"
            "\n"
            "#[abi(\"C\")]\n"
            "#[linkExport(\"take_big\")]\n"
            "public func takeBig(p: BigPayload) -> i32\n"
            "{\n"
            "    return 1;\n"
            "}\n"
            "\n"
            "public func noisy(x: i32) -> i32\n"
            "{\n"
            "    if (x == x)\n"
            "    {\n"
            "    }\n"
            "    var y: i32 = move(x);\n"
            "    return y;\n"
            "}\n"
            "\n"
            "#[allow(lint_perf_redundant_move)]\n"
            "public func suppressedMove(x: i32) -> i32\n"
            "{\n"
            "    var y: i32 = move(x);\n"
            "    return y;\n"
            "}\n"
            "\n"
            "#[allow(all)]\n"
            "public func suppressedAll(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32, g: i32, h: i32) -> i32\n"
            "{\n"
            "    var y: i32 = move(a);\n"
            "    return y + b + c + d + e + f + g + h;\n"
            "}\n"
            "\n"
            "public func tooMany(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32, g: i32, h: i32) -> i32\n"
            "{\n"
            "    return a + b + c + d + e + f + g + h;\n"
            "}\n";

        auto ValidatedLints = std::make_shared<ink::sema::LintRegistry>();
        const auto ExtRegs = lnt::builtinExtensionLintRegistrations();
        std::string RegErr;
        ASSERT_TRUE(ValidatedLints->registerExtensions(ExtRegs, RegErr)) << RegErr;

        auto Outcome = checkSingleFileWithLints(ModFile, Source, ValidatedLints);
        if (!Outcome.Succeeded)
        {
            std::string DiagDump;
            if (Outcome.DiagnosticSources != nullptr)
            {
                ink::core::StructuredDiagnosticFormatter Fmt(*Outcome.DiagnosticSources, ink::core::DiagnosticOutputStyle::Human, false);
                for (const auto& D : Outcome.Diagnostics)
                {
                    DiagDump += Fmt.formatDiagnostic(D) + "\n";
                }
            }
            FAIL() << "Check failed:\n"
                   << DiagDump;
        }
        ASSERT_NE(Outcome.Snapshot, nullptr);
        // No SemaWarnUnknownLint warning should fire for registered extension lint `lint_perf_redundant_move`!
        for (const auto& D : Outcome.Diagnostics)
        {
            EXPECT_NE(D.Kind, ink::core::DiagnosticKind::SemaWarnUnknownLint) << "Unexpected unknown-lint warning for registered extension lint";
        }

        lnt::LintPassManager Manager;
        lnt::registerBuiltinLintPasses(Manager);
        ASSERT_TRUE(Manager.applyProfile("default"));

        const auto* Mod = Outcome.Snapshot->findHirModule("lintdemo");
        ASSERT_NE(Mod, nullptr);
        const std::vector<const ink::hir::HirModule*> Mods{Mod};
        const auto Findings = Manager.runOnModules(Outcome.Snapshot->session(), Mods);

        std::size_t EmptyBlockCount = 0U;
        std::size_t SelfCmpCount = 0U;
        std::size_t RedundantMoveCount = 0U;
        std::size_t FfiLargeCount = 0U;
        std::size_t ExcessiveParamsCount = 0U;
        std::optional<lnt::FixSuggestion> MoveFix;

        for (const auto& F : Findings)
        {
            ink::test::expectDiagnostic(F.Diag, ink::core::DiagnosticKind::ToolLintWarning);
            if (F.RuleName == "lint_correctness_empty_block")
            {
                ++EmptyBlockCount;
            }
            else if (F.RuleName == "lint_correctness_self_comparison")
            {
                ++SelfCmpCount;
            }
            else if (F.RuleName == "lint_perf_redundant_move")
            {
                ++RedundantMoveCount;
                if (!F.Fixes.empty())
                {
                    MoveFix = F.Fixes.front();
                }
            }
            else if (F.RuleName == "lint_ffi_large_by_value_param")
            {
                ++FfiLargeCount;
            }
            else if (F.RuleName == "lint_style_excessive_params")
            {
                ++ExcessiveParamsCount;
            }
        }

        EXPECT_EQ(EmptyBlockCount, 1U);
        EXPECT_EQ(SelfCmpCount, 1U);
        // Only `noisy` triggers redundant_move (`suppressedMove` and `suppressedAll` are suppressed via SemaSession::isExtensionSuppressed!).
        EXPECT_EQ(RedundantMoveCount, 1U);
        EXPECT_EQ(FfiLargeCount, 1U);
        // Only `tooMany` triggers excessive_params (`suppressedAll` is suppressed by #[allow(all)]!).
        EXPECT_EQ(ExcessiveParamsCount, 1U);
        ASSERT_TRUE(MoveFix.has_value());
        EXPECT_TRUE(MoveFix->MachineApplicable);

        // Verify pedantic profile elevates findings to Error severity.
        ASSERT_TRUE(Manager.applyProfile("pedantic"));
        const auto PedanticFindings = Manager.runOnModules(Outcome.Snapshot->session(), Mods);
        ASSERT_FALSE(PedanticFindings.empty());
        EXPECT_EQ(PedanticFindings.front().Diag.effectiveSeverity(), ink::core::DiagnosticSeverity::Error);

        // Apply the MachineApplicable redundant move FixSuggestion via FixItEngine and verify disk content.
        lnt::FixBatch Batch;
        const std::string CanMod = utf8Path(ModFile);
        auto DigRes = lnt::FixItEngine::computeFileDigestHex(CanMod);
        ASSERT_TRUE(DigRes.has_value());
        Batch.FileDigests.emplace(CanMod, *DigRes);
        Batch.Suggestions.push_back(*MoveFix);
        auto Applied = lnt::FixItEngine::applyFixes(Batch, false, true);
        ASSERT_TRUE(Applied.has_value()) << static_cast<int>(Applied.error().Kind);
        EXPECT_EQ(*Applied, 1U);
        const std::string Updated = readText(ModFile);
        EXPECT_NE(Updated.find("var y: i32 = x;"), std::string::npos);
    }

    // Verifies FixItEngine dry-run zero-temp-files, stale-digest rejection (INK-L0004), overlapping-span rejection (INK-L0004), two-phase rollback on injected failure, and preserving externally modified files on Recheck failure.
    TEST(LintClientTest, FixItEngineDryRunConflictRollbackAndExternalWriteSafety)
    {
        ScopedTempDir Tmp;
        const fs::path FileA = Tmp.Root / "a.ink";
        const fs::path FileB = Tmp.Root / "b.ink";
        writeText(FileA, "var a = p.x;\n");
        writeText(FileB, "var b = q.y;\n");
        const std::string PathA = utf8Path(FileA);
        const std::string PathB = utf8Path(FileB);

        auto MakeTwoFileBatch = [&]() -> lnt::FixBatch
        {
            lnt::FixBatch B;
            B.FileDigests[PathA] = *lnt::FixItEngine::computeFileDigestHex(PathA);
            B.FileDigests[PathB] = *lnt::FixItEngine::computeFileDigestHex(PathB);
            lnt::FixSuggestion S;
            S.Message = "replace dot with arrow";
            S.MachineApplicable = true;
            S.FileEdits[PathA].push_back(ink::core::TextEdit{ink::core::SourceRange(ink::core::SourceLocation::fromByteOffset(9U), ink::core::SourceLocation::fromByteOffset(10U)), "->"});
            S.FileEdits[PathB].push_back(ink::core::TextEdit{ink::core::SourceRange(ink::core::SourceLocation::fromByteOffset(9U), ink::core::SourceLocation::fromByteOffset(10U)), "->"});
            B.Suggestions.push_back(std::move(S));
            return B;
        };

        // 1. Dry-run leaves files intact and creates zero temp files.
        {
            const auto Batch = MakeTwoFileBatch();
            auto DryRes = lnt::FixItEngine::applyFixes(Batch, true, true);
            ASSERT_TRUE(DryRes.has_value());
            EXPECT_EQ(*DryRes, 2U);
            EXPECT_EQ(readText(FileA), "var a = p.x;\n");
            EXPECT_EQ(readText(FileB), "var b = q.y;\n");
            std::size_t FileCount = 0U;
            for (const auto& Entry : fs::directory_iterator(Tmp.Root))
            {
                static_cast<void>(Entry);
                ++FileCount;
            }
            EXPECT_EQ(FileCount, 2U);
        }

        // 2. Stale digest rejected with INK-L0004.
        {
            auto Batch = MakeTwoFileBatch();
            auto Missing = Batch;
            Missing.FileDigests.erase(PathA);
            EXPECT_FALSE(lnt::FixItEngine::applyFixes(Missing, true, true).has_value());
            Batch.FileDigests[PathA] = "0000000000000000000000000000000000000000000000000000000000000000";
            auto StaleRes = lnt::FixItEngine::applyFixes(Batch, false, true);
            ASSERT_FALSE(StaleRes.has_value());
            ink::test::expectDiagnostic(StaleRes.error(), ink::core::DiagnosticKind::ToolLintFixConflict);
        }

        // 3. Overlapping spans rejected with INK-L0004.
        {
            auto Batch = MakeTwoFileBatch();
            Batch.Suggestions[0].FileEdits[PathA].push_back(ink::core::TextEdit{ink::core::SourceRange(ink::core::SourceLocation::fromByteOffset(8U), ink::core::SourceLocation::fromByteOffset(11U)), "->"});
            auto OverlapRes = lnt::FixItEngine::applyFixes(Batch, false, true);
            ASSERT_FALSE(OverlapRes.has_value());
            EXPECT_EQ(OverlapRes.error().Kind, ink::core::DiagnosticKind::ToolLintFixConflict);
        }

        // 4. Two-phase rollback when replacing the 2nd file fails -> 1st file is rolled back cleanly!
        {
            auto Batch = MakeTwoFileBatch();
            Batch.InjectReplaceFailure = [&](std::string_view TargetPath, std::size_t)
            {
                return TargetPath == PathB;
            };
            auto RollRes = lnt::FixItEngine::applyFixes(Batch, false, true);
            ASSERT_FALSE(RollRes.has_value());
            EXPECT_EQ(RollRes.error().Kind, ink::core::DiagnosticKind::ToolLintFixConflict);
            EXPECT_EQ(readText(FileA), "var a = p.x;\n");
            EXPECT_EQ(readText(FileB), "var b = q.y;\n");
        }

        // A third input can invalidate the batch even when no edit targets that file.
        {
            const auto Manifest = Tmp.Root / "ink.toml";
            writeText(Manifest, "old");
            auto Batch = MakeTwoFileBatch();
            const auto ManifestPath = utf8Path(Manifest);
            Batch.FileDigests[ManifestPath] = *lnt::FixItEngine::computeFileDigestHex(ManifestPath);
            Batch.InjectReplaceFailure = [&](std::string_view Target, std::size_t)
            {
                if (Target == PathB)
                {
                    writeText(Manifest, "new");
                }
                return false;
            };
            INK_ASSERT_ERROR_DIAGNOSTIC(lnt::FixItEngine::applyFixes(Batch, false, true), ToolLintFixConflict);
            EXPECT_EQ(readText(FileA), "var a = p.x;\n");
            EXPECT_EQ(readText(FileB), "var b = q.y;\n");
            EXPECT_EQ(readText(Manifest), "new");
            INK_ASSERT_ERROR_DIAGNOSTIC(lnt::FixItEngine::applyFixes(Batch, true, true), ToolLintFixConflict);
        }

        // Detect an external write during a successful recheck and never roll back the external content.
        {
            auto Batch = MakeTwoFileBatch();
            Batch.Recheck = [&]() -> std::expected<bool, ink::core::Diagnostic>
            {
                writeText(FileA, "external\n");
                return true;
            };
            INK_ASSERT_ERROR_DIAGNOSTIC(lnt::FixItEngine::applyFixes(Batch, false, true), ToolLintFixConflict);
            EXPECT_EQ(readText(FileA), "external\n");
            EXPECT_EQ(readText(FileB), "var b = q.y;\n");
            writeText(FileA, "var a = p.x;\n");
        }

        // 5. Recheck failure after external edit to FileA preserves FileA's external content while rolling back FileB!
        {
            auto Batch = MakeTwoFileBatch();
            Batch.Recheck = [&]() -> std::expected<bool, ink::core::Diagnostic>
            {
                writeText(FileA, "// external user edit\n");
                return false;
            };
            auto RecheckFail = lnt::FixItEngine::applyFixes(Batch, false, true);
            ASSERT_FALSE(RecheckFail.has_value());
            EXPECT_EQ(RecheckFail.error().Kind, ink::core::DiagnosticKind::ToolLintFixConflict);
            EXPECT_EQ(readText(FileA), "// external user edit\n");
            EXPECT_EQ(readText(FileB), "var b = q.y;\n");
        }
    }

    // Verifies MemberMigration::plan imports v1 snapshot JSON, runs MemberBindingObserver recheck to mark verified '.' -> '->' chains MachineApplicable, and keeps optional '?.' chains and generated sites non-machine-applicable.
    TEST(LintClientTest, MemberMigrationPlanAndObserverRecheck)
    {
        const std::string SnapshotJson =
            "{\n"
            "  \"schema_version\": 1,\n"
            "  \"package\": \"demo\",\n"
            "  \"entries\": [\n"
            "    {\"chain_id\": \"c_verified\", \"file\": \"src/main.ink\", \"dot_offset\": 10, \"access_kind\": \".\", \"member\": \"val\", \"generated\": false},\n"
            "    {\"chain_id\": \"c_optional\", \"file\": \"src/main.ink\", \"dot_offset\": 25, \"access_kind\": \"?.\", \"member\": \"val\", \"generated\": false},\n"
            "    {\"chain_id\": \"c_generated\", \"file\": \"src/main.ink\", \"dot_offset\": 40, \"access_kind\": \".\", \"member\": \"val\", \"generated\": true}\n"
            "  ]\n"
            "}\n";

        lnt::MigrationInputs Inputs;
        Inputs.PackageName = "demo";

        // Prepare a dummy SemaSession & MemberAccessExpr solely to verify MemberBindingObserver invocation plumbing.
        ink::core::SourceManager DummySources;
        ink::core::DiagnosticEngine DummyDiag(DummySources);
        ink::frontend::FrontendContext DummyFrontend(DummySources, DummyDiag);
        ink::sema::SemaContext DummyCtx(DummyFrontend, ink::core::SemaConfigLimits{});
        const ink::target::TargetContext Target = ink::target::TargetContext::native();
        ink::sema::SemaSession DummySession(DummyCtx, Target, ink::sema::SemaSessionOptions{});
        ink::frontend::ast::MemberAccessExpr DummyAccess(nullptr, ink::frontend::ast::DeclName{}, ink::frontend::ast::MemberAccessKind::Dot, {}, {});

        const ink::core::Name ValName = ink::core::NamePool::instance().intern("val");
        auto PlanRes = lnt::MemberMigration::plan(SnapshotJson, Inputs, [&](const lnt::FixSuggestion& Trial, ink::sema::MemberBindingObserver& Observer) -> std::expected<bool, ink::core::Diagnostic>
                                                  {
                                                      if (!Trial.FileEdits.empty())
                                                      {
                                                          ink::sema::CheckedExprResult DummyExpr;
                                                          Observer.onCommittedAccess(DummySession, ink::core::SourceId{}, DummyAccess, ValName, nullptr, DummyExpr, DummyExpr, std::nullopt, nullptr, std::nullopt);
                                                      }
                                                      return true;
                                                  });
        ASSERT_TRUE(PlanRes.has_value());
        ASSERT_EQ(PlanRes->size(), 3U);

        bool SawVerified = false;
        bool SawOptionalManual = false;
        bool SawGeneratedManual = false;
        for (const auto& F : *PlanRes)
        {
            ASSERT_EQ(F.Fixes.size(), 1U);
            if (F.Fixes[0].Message.find("c_verified") != std::string::npos)
            {
                EXPECT_TRUE(F.Fixes[0].MachineApplicable);
                SawVerified = true;
            }
            else if (F.Fixes[0].Message.find("c_optional") != std::string::npos)
            {
                EXPECT_FALSE(F.Fixes[0].MachineApplicable);
                SawOptionalManual = true;
            }
            else if (F.Fixes[0].Message.find("c_generated") != std::string::npos)
            {
                EXPECT_FALSE(F.Fixes[0].MachineApplicable);
                SawGeneratedManual = true;
            }
        }
        EXPECT_TRUE(SawVerified);
        EXPECT_TRUE(SawOptionalManual);
        EXPECT_TRUE(SawGeneratedManual);

        // Unrelated member name observed during recheck must NOT mark the migration chain MachineApplicable.
        const ink::core::Name OtherName = ink::core::NamePool::instance().intern("other");
        auto WrongMemberRes = lnt::MemberMigration::plan(SnapshotJson, Inputs, [&](const lnt::FixSuggestion& Trial, ink::sema::MemberBindingObserver& Observer) -> std::expected<bool, ink::core::Diagnostic>
                                                         {
                                                             if (!Trial.FileEdits.empty())
                                                             {
                                                                 ink::sema::CheckedExprResult DummyExpr;
                                                                 Observer.onCommittedAccess(DummySession, ink::core::SourceId{}, DummyAccess, OtherName, nullptr, DummyExpr, DummyExpr, std::nullopt, nullptr, std::nullopt);
                                                             }
                                                             return true;
                                                         });
        ASSERT_TRUE(WrongMemberRes.has_value());
        for (const auto& F : *WrongMemberRes)
        {
            ASSERT_EQ(F.Fixes.size(), 1U);
            EXPECT_FALSE(F.Fixes[0].MachineApplicable);
        }
    }
} // namespace
