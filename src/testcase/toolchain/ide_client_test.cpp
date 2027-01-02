#include "../process.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/toolchain/ide/analysis_host.h"
#include "ink/toolchain/ide/analysis_snapshot.h"
#include "ink/toolchain/ide/ide_types.h"
#include "ink/toolchain/ide/vfs.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ink::toolchain::ide::test
{
    namespace
    {
        namespace fs = std::filesystem;

        void writeText(const fs::path& Path, std::string_view Content)
        {
            std::error_code Ec;
            if (Path.has_parent_path())
            {
                fs::create_directories(Path.parent_path(), Ec);
            }
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
        }

        std::string utf8Str(const fs::path& Path)
        {
            const auto U8 = Path.u8string();
            return std::string(reinterpret_cast<const char*>(U8.data()), U8.size());
        }
    } // namespace

    // Verify VirtualFileSystem overlays, AnalysisHost standalone queries (hover docs/layout, gotoDefinition, completions, signatureHelp via CallBindingObserver, inactivePreprocessorRanges, semanticTokens, inlayHints, inspectLayoutAt, viewHirAt, formatFile), and shadow-safe rename rejection.
    TEST(IdeClientTest, StandaloneAnalysisQueriesSignatureHelpLayoutAndShadowSafeRename)
    {
        const fs::path TmpDir = fs::temp_directory_path() / "ink_ide_client_standalone_test";
        std::error_code Ec;
        fs::remove_all(TmpDir, Ec);
        const fs::path FilePath = TmpDir / "sample.ink";

        const std::string Source =
            "#if (false)\n"
            "public func disabled_branch() -> i32 { return 0; }\n"
            "#endif\n"
            "/// Point record.\n"
            "public struct Point {\n"
            "    public var x: i32;\n"
            "    public var y: i64;\n"
            "}\n"
            "/// Adds two ints.\n"
            "public func compute(left: i32, right: i32) -> i32 {\n"
            "    return left + right;\n"
            "}\n"
            "public func compute(left: f64, right: f64) -> f64 {\n"
            "    return left + right;\n"
            "}\n"
            "public func caller() -> i32 {\n"
            "    const localVal = compute(right = 2, left = 1);\n"
            "    var p: Point = Point(x = localVal, y = 0);\n"
            "    return p.x;\n"
            "}\n"
            "public func shadowCheck() -> i32 {\n"
            "    const outerX: i32 = 10;\n"
            "    {\n"
            "        const innerY: i32 = 20;\n"
            "        return outerX + innerY;\n"
            "    }\n"
            "}\n";
        writeText(FilePath, Source);
        const std::string CanPath = VirtualFileSystem::normalizePath(utf8Str(FilePath));

        VirtualFileSystem Vfs;
        AnalysisHost Host(Vfs);
        workspace::BuildPlanOptions Env;
        Host.configureStandalone(CanPath, Env, false);

        const AnalysisSnapshot Snap = Host.snapshot();
        EXPECT_TRUE(Host.isCurrent(Snap));
        const core::CancellationToken NoCancel;

        // 1. Diagnostics clean.
        auto Diags = Snap.diagnostics(CanPath, NoCancel);
        ASSERT_TRUE(Diags.has_value());
        for (const auto& D : *Diags)
        {
            ADD_FAILURE() << core::diagnosticCode(D.Kind) << ": " << core::formatDiagnosticMessage(D).Message;
        }
        EXPECT_TRUE(Diags->empty());

        // 2. Inactive preprocessor range covers `#if false` block.
        auto Inactive = Snap.inactivePreprocessorRanges(CanPath, NoCancel);
        ASSERT_TRUE(Inactive.has_value());
        EXPECT_FALSE(Inactive->empty());

        // 3. Semantic tokens & inlay hints (`localVal` inferred `: i32`).
        auto SemToks = Snap.semanticTokens(CanPath, NoCancel);
        ASSERT_TRUE(SemToks.has_value());
        EXPECT_GT(SemToks->size(), 20U);

        const core::SourceRange FullRange(core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(Source.size())));
        auto Hints = Snap.inlayHints(CanPath, FullRange, NoCancel);
        ASSERT_TRUE(Hints.has_value());
        bool SawInferredLocal = false;
        for (const auto& H : *Hints)
        {
            if (H.HintKind == InlayHintItem::Kind::InferredType && H.Label == ": i32")
            {
                SawInferredLocal = true;
            }
        }
        EXPECT_TRUE(SawInferredLocal);

        // 4. Hover on `Point` carries doc comment + layout size/align!
        const std::uint32_t PointUseOff = static_cast<std::uint32_t>(Source.find("var p: Point") + 7U);
        auto HoverRes = Snap.hover({CanPath, PointUseOff}, NoCancel);
        ASSERT_TRUE(HoverRes.has_value() && HoverRes->has_value());
        EXPECT_NE((*HoverRes)->SignatureText.find("struct Point"), std::string::npos);
        ASSERT_TRUE((*HoverRes)->DocumentationMarkdown.has_value());
        EXPECT_NE((*HoverRes)->DocumentationMarkdown->find("Point record."), std::string::npos);
        ASSERT_TRUE((*HoverRes)->TypeByteSize.has_value());
        EXPECT_EQ(*(*HoverRes)->TypeByteSize, 16U);

        // 5. inspectLayoutAt on `Point` returns exact fields & offsets (x@0, y@8).
        auto LayoutRes = Snap.inspectLayoutAt({CanPath, PointUseOff}, NoCancel);
        ASSERT_TRUE(LayoutRes.has_value() && LayoutRes->has_value());
        EXPECT_EQ((*LayoutRes)->ByteSize, 16U);
        EXPECT_EQ((*LayoutRes)->ByteAlign, 8U);
        ASSERT_EQ((*LayoutRes)->Fields.size(), 2U);
        EXPECT_EQ((*LayoutRes)->Fields[0].Name, "x");
        EXPECT_EQ((*LayoutRes)->Fields[0].ByteOffset, 0U);
        EXPECT_EQ((*LayoutRes)->Fields[1].Name, "y");
        EXPECT_EQ((*LayoutRes)->Fields[1].ByteOffset, 8U);

        // 6. SignatureHelp via CallBindingObserver with named arguments (`right = 2, left = 1`) maps source args to params accurately!
        const std::uint32_t CallArgOff = static_cast<std::uint32_t>(Source.find("right = 2") + 1U);
        auto SigRes = Snap.signatureHelp({CanPath, CallArgOff}, NoCancel);
        ASSERT_TRUE(SigRes.has_value() && SigRes->has_value());
        EXPECT_EQ((*SigRes)->Signatures.size(), 2U);
        ASSERT_TRUE((*SigRes)->ActiveSignature.has_value());
        const auto& ActiveSig = (*SigRes)->Signatures[*(*SigRes)->ActiveSignature];
        ASSERT_EQ(ActiveSig.ParameterLabels.size(), 2U);
        // Source arg 0 (`right = 2`) binds to parameter 1 (`right: i32`)!
        bool FoundNamedBinding = false;
        for (const auto& B : ActiveSig.Bindings)
        {
            if (B.SourceArgument == 0U && B.Parameter == 1U)
            {
                FoundNamedBinding = true;
            }
        }
        EXPECT_TRUE(FoundNamedBinding);
        EXPECT_EQ(ActiveSig.ActiveParameter, 1U);

        // 7. viewHirAt inside `caller` renders HIR function body.
        auto HirRes = Snap.viewHirAt({CanPath, PointUseOff}, NoCancel);
        ASSERT_TRUE(HirRes.has_value() && HirRes->has_value());
        EXPECT_NE((*HirRes)->find("caller"), std::string::npos);

        // 8. Completions at `p.` include struct fields `x` and `y`.
        const std::uint32_t DotPos = static_cast<std::uint32_t>(Source.find("p.x") + 2U);
        auto CompRes = Snap.completions({CanPath, DotPos}, NoCancel);
        ASSERT_TRUE(CompRes.has_value());
        bool SawFieldX = false;
        for (const auto& C : *CompRes)
        {
            if (C.Label == "x")
            {
                SawFieldX = true;
            }
        }
        EXPECT_TRUE(SawFieldX);

        // 9. Shadow-safe rename: renaming `outerX` to `innerY` MUST be rejected (would be shadowed inside inner block!), while renaming `outerX` to `outerZ` succeeds!
        const std::uint32_t OuterXOff = static_cast<std::uint32_t>(Source.find("outerX"));
        auto BadRename = Snap.prepareAndComputeRename({CanPath, OuterXOff}, "innerY", NoCancel);
        ASSERT_TRUE(BadRename.has_value());
        EXPECT_FALSE(BadRename->has_value());

        auto GoodRename = Snap.prepareAndComputeRename({CanPath, OuterXOff}, "outerZ", NoCancel);
        ASSERT_TRUE(GoodRename.has_value() && GoodRename->has_value());
        EXPECT_EQ((*GoodRename)->FileEdits.at(CanPath).size(), 2U);

        // 10. Formatting returns edits cleanly.
        auto FmtRes = Snap.formatFile(CanPath, std::nullopt, NoCancel);
        ASSERT_TRUE(FmtRes.has_value());

        // 11. Cancellation guard returns QueryCancelStatus::Cancelled.
        core::CancellationSource CancelSrc;
        CancelSrc.cancel();
        auto CancelledRes = Snap.hover({CanPath, PointUseOff}, CancelSrc.token());
        EXPECT_FALSE(CancelledRes.has_value());
        EXPECT_EQ(CancelledRes.error(), QueryCancelStatus::Cancelled);

        // 12. Snapshot staleness after overlay edit!
        Vfs.setOverlay(CanPath, 2, Source + "\n// edited\n");
        const std::array<std::string, 1U> Changed{CanPath};
        Host.applyFileChanges(Changed);
        EXPECT_FALSE(Host.isCurrent(Snap));
        EXPECT_TRUE(Host.isCurrent(Host.snapshot()));

        fs::remove_all(TmpDir, Ec);
    }

    // Complete an imported type or a borrowed instance in a broken overlay without discarding its diagnostics.
    TEST(IdeClientTest, CompletesIncompleteImportedStaticMembers)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Main = Temp.path() / "src/mod.ink";
        writeText(Temp.path() / "ink.toml", "[package]\nname = \"demo\"\nversion = \"0.1.0\"\nkind = \"bin\"\nno-core = true\n");
        writeText(Temp.path() / "src/fs.ink", R"INK(
public struct File {
    private var handle: i32;
    public static func open() -> i32 { return 1; }
    public static func create() -> i32 { return 2; }
    public static func fromRawHandle() -> i32 { return 3; }
    private static func hidden() -> i32 { return 3; }
    public func read(&const self) -> i32 { return self.handle; }
}
)INK");
        const std::string Aliased = "import demo.fs as fs;\nstruct File { public static func unrelated() -> i32 { return 0; } }\npublic func main() -> i32 { var f = fs.File.";
        writeText(Main, Aliased + "; return 0; }");
        workspace::BuildPlanOptions Plan;
        Plan.CheckOnly = true;
        auto Graph = workspace::WorkspaceResolver::resolve(utf8Str(Temp.path()), Plan);
        ASSERT_TRUE(Graph.has_value()) << core::formatDiagnosticMessage(Graph.error()).Message;

        VirtualFileSystem Vfs;
        AnalysisHost Host(Vfs);
        Host.configureWorkspace(std::move(*Graph), Plan, false);
        const auto Path = VirtualFileSystem::normalizePath(utf8Str(Main));
        const std::array Changed{Path};
        const core::CancellationToken NoCancel;
        std::int64_t Version = 0;
        const auto Check = [&](const std::string& Prefix, const std::string& Suffix, bool Instance, bool Incomplete = true)
        {
            SCOPED_TRACE(Prefix + "|" + Suffix);
            Vfs.setOverlay(Path, ++Version, Prefix + Suffix);
            Host.applyFileChanges(Changed);
            const auto Snap = Host.snapshot();
            const auto Items = Snap.completions({Path, static_cast<std::uint32_t>(Prefix.size())}, NoCancel);
            ASSERT_TRUE(Items.has_value());
            EXPECT_TRUE(std::ranges::all_of(*Items, &CompletionCandidate::IsMemberCompletion));
            EXPECT_EQ(std::ranges::contains(*Items, "open", &CompletionCandidate::Label), !Instance);
            EXPECT_EQ(std::ranges::contains(*Items, "fromRawHandle", &CompletionCandidate::Label), !Instance);
            if (Prefix.ends_with('.'))
            {
                EXPECT_EQ(std::ranges::contains(*Items, "create", &CompletionCandidate::Label), !Instance);
            }
            EXPECT_EQ(std::ranges::contains(*Items, "read", &CompletionCandidate::Label), Instance);
            EXPECT_FALSE(std::ranges::contains(*Items, "hidden", &CompletionCandidate::Label));
            EXPECT_FALSE(std::ranges::contains(*Items, "handle", &CompletionCandidate::Label));
            EXPECT_FALSE(std::ranges::contains(*Items, "unrelated", &CompletionCandidate::Label));
            const auto Diags = Snap.diagnostics(Path, NoCancel);
            ASSERT_TRUE(Diags.has_value());
            EXPECT_EQ(std::ranges::any_of(*Diags, [](const core::Diagnostic& Diag)
                                          {
                                              return Diag.effectiveSeverity() == core::DiagnosticSeverity::Error;
                                          }),
                      Incomplete);
        };
        Check(Aliased, "; return 0; }", false);
        Check(Aliased, "\nreturn 0; }", false);
        Check(Aliased, "", false);
        Check(Aliased + "op", "; return 0; }", false);
        Check(Aliased + "from", "; return 0; }", false);
        Check("from demo.fs import File;\npublic func main() -> i32 { var f = File.", "; return 0; }", false);
        Check("from demo.fs import File;\npublic func use(file: &File) -> void { file.", "; }\npublic func main() -> i32 { return 0; }", true);
        Check(Aliased, "open(); return f; }", false, false);

        const std::string Module = "import demo.fs as disk;\npublic func main() -> i32 { disk.";
        for (const auto* Suffix : {" }", "File.open(); return 0; }"})
        {
            Vfs.setOverlay(Path, ++Version, Module + Suffix);
            Host.applyFileChanges(Changed);
            const auto Items = Host.snapshot().completions({Path, static_cast<std::uint32_t>(Module.size())}, NoCancel);
            ASSERT_TRUE(Items.has_value());
            ASSERT_EQ(Items->size(), 1U);
            EXPECT_EQ(Items->front().Label, "File");
            EXPECT_TRUE(Items->front().IsMemberCompletion);
        }
    }

    // Verify multi-package workspace incremental invalidation, cross-package gotoDefinition, findReferences, rename, and missing-import codeActions.
    TEST(IdeClientTest, WorkspaceCrossPackageEditInvalidationRenameAndImportAction)
    {
        const fs::path TmpDir = fs::temp_directory_path() / "ink_ide_client_workspace_test";
        std::error_code Ec;
        fs::remove_all(TmpDir, Ec);

        writeText(TmpDir / "ink.toml",
                  "[workspace]\n"
                  "members = [\"lib_a\", \"app_b\"]\n");
        writeText(TmpDir / "lib_a" / "ink.toml",
                  "[package]\n"
                  "name = \"lib_a\"\n"
                  "version = \"0.1.0\"\n"
                  "kind = \"lib\"\n"
                  "no-core = true\n");
        writeText(TmpDir / "lib_a" / "src" / "mod.ink",
                  "/// Exports a helper.\n"
                  "public func greet(v: i32) -> i32 { return v + 1; }\n");

        writeText(TmpDir / "app_b" / "ink.toml",
                  "[package]\n"
                  "name = \"app_b\"\n"
                  "version = \"0.1.0\"\n"
                  "kind = \"lib\"\n"
                  "no-core = true\n"
                  "[dependencies]\n"
                  "lib_a = { path = \"../lib_a\" }\n");
        const std::string AppSrc =
            "import lib_a;\n"
            "public func useGreet() -> i32 { return lib_a.greet(41); }\n";
        writeText(TmpDir / "app_b" / "src" / "mod.ink", AppSrc);

        workspace::BuildPlanOptions PlanOpts;
        PlanOpts.ExplicitManifestPath = utf8Str(TmpDir / "ink.toml");
        PlanOpts.AllWorkspaceMembers = true;
        auto GraphRes = workspace::WorkspaceResolver::resolve(utf8Str(TmpDir), PlanOpts);
        ASSERT_TRUE(GraphRes.has_value());

        VirtualFileSystem Vfs;
        AnalysisHost Host(Vfs);
        Host.configureWorkspace(std::move(*GraphRes), PlanOpts, false);

        const std::string LibPath = VirtualFileSystem::normalizePath(utf8Str(TmpDir / "lib_a" / "src" / "mod.ink"));
        const std::string AppPath = VirtualFileSystem::normalizePath(utf8Str(TmpDir / "app_b" / "src" / "mod.ink"));
        const core::CancellationToken NoCancel;

        const AnalysisSnapshot Snap1 = Host.snapshot();
        ASSERT_TRUE(Snap1.document(LibPath).has_value()) << "LibPath not in snapshot: " << LibPath;
        ASSERT_TRUE(Snap1.document(AppPath).has_value()) << "AppPath not in snapshot: " << AppPath;
        auto LibDiags1 = Snap1.diagnostics(LibPath, NoCancel);
        ASSERT_TRUE(LibDiags1.has_value());
        for (const auto& D : *LibDiags1)
        {
            ADD_FAILURE() << "lib_a: " << core::diagnosticCode(D.Kind) << ": " << core::formatDiagnosticMessage(D).Message;
        }
        auto AppDiags1 = Snap1.diagnostics(AppPath, NoCancel);
        ASSERT_TRUE(AppDiags1.has_value());
        for (const auto& D : *AppDiags1)
        {
            ADD_FAILURE() << "app_b: " << core::diagnosticCode(D.Kind) << ": " << core::formatDiagnosticMessage(D).Message;
        }
        EXPECT_TRUE(AppDiags1->empty());

        // Cross-package gotoDefinition from `app_b` -> `lib_a`!
        const std::uint32_t GreetCallOff = static_cast<std::uint32_t>(AppSrc.find("greet(41)"));
        auto Defs = Snap1.gotoDefinition({AppPath, GreetCallOff}, NoCancel);
        ASSERT_TRUE(Defs.has_value() && !Defs->empty());
        EXPECT_EQ(Defs->front().CanonicalPath, LibPath);

        // Cross-package findReferences includes BOTH `lib_a` declaration and `app_b` call!
        auto Refs = Snap1.findReferences({AppPath, GreetCallOff}, true, NoCancel);
        ASSERT_TRUE(Refs.has_value());
        EXPECT_EQ(Refs->size(), 2U);

        // Cross-package rename updates BOTH files atomically!
        auto Rename = Snap1.prepareAndComputeRename({AppPath, GreetCallOff}, "salute", NoCancel);
        ASSERT_TRUE(Rename.has_value() && Rename->has_value());
        EXPECT_TRUE((*Rename)->FileEdits.contains(LibPath));
        EXPECT_TRUE((*Rename)->FileEdits.contains(AppPath));

        // Breaking signature in upstream `lib_a` overlay immediately invalidates downstream `app_b` diagnostics!
        Vfs.setOverlay(LibPath, 2, "public func greet(v: i32, extra: i32) -> i32 { return v + extra; }\n");
        const std::array<std::string, 1U> Changed{LibPath};
        Host.applyFileChanges(Changed);

        const AnalysisSnapshot Snap2 = Host.snapshot();
        EXPECT_FALSE(Host.isCurrent(Snap1));
        auto AppDiags2 = Snap2.diagnostics(AppPath, NoCancel);
        ASSERT_TRUE(AppDiags2.has_value());
        EXPECT_FALSE(AppDiags2->empty());

        // Missing-import code action: referencing `greet` without import suggests `import lib_a.greet;`.
        Vfs.setOverlay(LibPath, 3, "public func greet(v: i32) -> i32 { return v + 1; }\n");
        const std::string UnimportedApp = "public func useGreet() -> i32 { return greet(41); }\n";
        Vfs.setOverlay(AppPath, 2, UnimportedApp);
        const std::array<std::string, 2U> BothChanged{LibPath, AppPath};
        Host.applyFileChanges(BothChanged);

        const AnalysisSnapshot Snap3 = Host.snapshot();
        const core::SourceRange FullApp(core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(static_cast<std::uint32_t>(UnimportedApp.size())));
        auto Actions = Snap3.codeActions(AppPath, FullApp, NoCancel);
        ASSERT_TRUE(Actions.has_value());
        bool SawImportAction = false;
        for (const auto& Act : *Actions)
        {
            if (Act.Title.find("Import 'greet' from 'lib_a'") != std::string::npos)
            {
                SawImportAction = true;
            }
        }
        EXPECT_TRUE(SawImportAction);

        fs::remove_all(TmpDir, Ec);
    }
} // namespace ink::toolchain::ide::test
