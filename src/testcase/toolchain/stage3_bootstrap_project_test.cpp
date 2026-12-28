#include "../diagnostic_coverage.h"
#include "../process.h"
#include "../../lib/toolchain/driver/source_reader.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/toolchain/driver/arguments.h"
#include "ink/toolchain/driver/compiler_driver.h"

#include <algorithm>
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
        void writeText(const std::filesystem::path& Path, std::string_view Content)
        {
            std::error_code Ec;
            std::filesystem::create_directories(Path.parent_path(), Ec);
            ASSERT_FALSE(Ec);
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
            ASSERT_TRUE(Out);
        }

        struct CompileRun
        {
                driver::DriverExecutionResult Result;
                std::vector<core::Diagnostic> Diagnostics;

                bool hasDiagnostic(core::DiagnosticKind Kind) const
                {
                    bool Found = false;
                    for (const auto& Entry : Diagnostics)
                    {
                        if (Entry.Kind == Kind)
                        {
                            ink::test::expectDiagnostic(Entry, Kind);
                            Found = true;
                        }
                    }
                    return Found;
                }
        };

        CompileRun runDriver(const driver::DriverCompileRequest& Request)
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);
            CompileRun Out;
            Out.Result = Driver.compile(Request);
            Out.Diagnostics = Collector.takeDiagnostics();
            return Out;
        }
    } // namespace

    // End-to-end on-disk multi-module project covers single-file root, directory root, mod.ink, relative imports, aliases, named/wildcard imports, legal cyclic imports, empty intermediate directories, and reversed input order determinism.
    TEST(Stage3BootstrapProjectTest, OnDiskMultiModuleProjectAndReversedInputOrder)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Root = Temp.path() / "proj";

        // 1) Single-file root compiles standalone with package name inferred from filename.
        {
            const auto SingleFile = Temp.path() / "solo.ink";
            writeText(SingleFile, "public func answer() -> i32 { return 42; }\n");
            driver::DriverCompileRequest Req;
            Req.InputFiles = {SingleFile};
            Req.OutDir = Temp.path() / "out_solo";
            Req.EmitKinds = {driver::EmitKind::Hir, driver::EmitKind::Obj};
            const auto Run = runDriver(Req);
            ASSERT_TRUE(Run.Result.Succeeded);
            EXPECT_EQ(Run.Result.ExitCode, 0);
            EXPECT_TRUE(Run.Result.EmittedHirText.contains("module solo"));
        }

        // 2) Full directory-root project with mod.ink, cyclic imports, relative imports, aliases, wildcard, empty intermediate dir, and cross-module member lookup.
        const auto ModRoot = Root / "mod.ink";
        const auto MathMod = Root / "math" / "mod.ink";
        const auto MathHelper = Root / "math" / "helper.ink";
        const auto NsLeaf = Root / "ns" / "leaf.ink";
        const auto EntryFile = Root / "entry.ink";

        writeText(ModRoot, "public const BaseOffset: i32 = 10;\n");
        writeText(MathMod,
                  "import demo.math.helper;\n"
                  "public enum Kind { case Alpha = 1; case Beta = 2; }\n"
                  "public struct Pair\n"
                  "{\n"
                  "    public struct Tag { public var id: i32; }\n"
                  "    public var left: i32;\n"
                  "    public var right: i32;\n"
                  "    public static const Scale: i32 = 3;\n"
                  "    public static func make(v: i32) -> Pair { return Pair(left = v, right = demo.math.helper.bump(v)); }\n"
                  "    public func total(&const self) -> i32 { return self.left + self.right; }\n"
                  "}\n");
        writeText(MathHelper,
                  "import demo.math;\n"
                  "from . import Kind;\n"
                  "public func bump(x: i32) -> i32\n"
                  "{\n"
                  "    const k: Kind = Kind.Beta;\n"
                  "    if (k == Kind.Beta) { return x + 1; }\n"
                  "    return x;\n"
                  "}\n");
        writeText(NsLeaf, "public func leafValue() -> i32 { return 7; }\n");
        writeText(EntryFile,
                  "import demo.math;\n"
                  "import demo.math as m;\n"
                  "from demo.math import Pair as P;\n"
                  "from demo.math.helper import *;\n"
                  "from demo.ns import leaf;\n"
                  "from . import BaseOffset;\n"
                  "public func run() -> i32\n"
                  "{\n"
                  "    const p: P = demo.math.Pair.make(BaseOffset);\n"
                  "    const t: m.Pair.Tag = m.Pair.Tag(id = 4);\n"
                  "    return p.total() + bump(t.id) + m.Pair.Scale + leaf.leafValue();\n"
                  "}\n");

        const std::vector<std::filesystem::path> ForwardInputs = {ModRoot, MathMod, MathHelper, NsLeaf, EntryFile};
        std::vector<std::filesystem::path> ReverseInputs(ForwardInputs.rbegin(), ForwardInputs.rend());

        driver::DriverCompileRequest ForwardReq;
        ForwardReq.PackageName = "demo";
        ForwardReq.PackageRoot = Root;
        ForwardReq.InputFiles = ForwardInputs;
        ForwardReq.OutDir = Temp.path() / "out_fwd";
        ForwardReq.EmitKinds = {driver::EmitKind::Hir, driver::EmitKind::Obj};

        driver::DriverCompileRequest ReverseReq = ForwardReq;
        ReverseReq.InputFiles = ReverseInputs;
        ReverseReq.OutDir = Temp.path() / "out_rev";

        const auto ForwardRun = runDriver(ForwardReq);
        const auto ReverseRun = runDriver(ReverseReq);
        ASSERT_TRUE(ForwardRun.Result.Succeeded);
        ASSERT_TRUE(ReverseRun.Result.Succeeded);
        EXPECT_TRUE(ForwardRun.Diagnostics.empty());
        EXPECT_TRUE(ReverseRun.Diagnostics.empty());
        EXPECT_EQ(ForwardRun.Result.EmittedHirText, ReverseRun.Result.EmittedHirText);
        for (const auto* Result : {&ForwardRun.Result, &ReverseRun.Result})
        {
            bool HasObject = false;
            for (const auto& Path : Result->EmittedFiles)
            {
                std::error_code Error;
                if ((Path.extension() == ".obj" || Path.extension() == ".o") && std::filesystem::file_size(Path, Error) > 0U && !Error)
                {
                    HasObject = true;
                }
            }
            ASSERT_TRUE(HasObject);
        }
        ink::test::detail::recordLayer("object");
    }

    // On-disk project error checks diagnose case mismatch (INK-S0103), leaf-dir conflict (INK-S0105), submodule under leaf (INK-S0106), relative escape (INK-S0107), and produce identical errors under reversed input order.
    TEST(Stage3BootstrapProjectTest, OnDiskPathErrorsAndOrderIndependence)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        // 1) Leaf + dir conflict (INK-S0105) regardless of input order.
        {
            const auto Root = Temp.path() / "conflict";
            const auto Leaf = Root / "dup.ink";
            const auto DirMod = Root / "dup" / "mod.ink";
            writeText(Leaf, "public func a() -> i32 { return 1; }\n");
            writeText(DirMod, "public func b() -> i32 { return 2; }\n");
            for (const bool Reverse : {false, true})
            {
                driver::DriverCompileRequest Req;
                Req.PackageName = "app";
                Req.PackageRoot = Root;
                Req.InputFiles = Reverse ? std::vector{DirMod, Leaf} : std::vector{Leaf, DirMod};
                Req.EmitKinds = {driver::EmitKind::Hir};
                const auto Run = runDriver(Req);
                EXPECT_EQ(Run.Result.ExitCode, 1);
                EXPECT_TRUE(Run.hasDiagnostic(core::DiagnosticKind::SemaModuleLeafDirConflict));
            }
        }

        // 2) Submodule under leaf file (INK-S0106) both in input planning and import resolution.
        {
            const auto Root = Temp.path() / "leaf_sub";
            const auto Leaf = Root / "leaf.ink";
            const auto Child = Root / "leaf" / "sub.ink";
            const auto Main = Root / "main.ink";
            writeText(Leaf, "public func a() -> i32 { return 1; }\n");
            writeText(Child, "public func b() -> i32 { return 2; }\n");
            writeText(Main, "import app.leaf.sub;\n");

            for (const bool Reverse : {false, true})
            {
                driver::DriverCompileRequest PlanReq;
                PlanReq.PackageName = "app";
                PlanReq.PackageRoot = Root;
                PlanReq.InputFiles = Reverse ? std::vector{Child, Leaf} : std::vector{Leaf, Child};
                PlanReq.EmitKinds = {driver::EmitKind::Hir};
                const auto PlanRun = runDriver(PlanReq);
                EXPECT_EQ(PlanRun.Result.ExitCode, 1);
                EXPECT_TRUE(PlanRun.hasDiagnostic(core::DiagnosticKind::SemaSubmoduleUnderLeafModule));
            }

            driver::DriverCompileRequest ImportReq;
            ImportReq.PackageName = "app";
            ImportReq.PackageRoot = Root;
            ImportReq.InputFiles = {Leaf, Main};
            ImportReq.EmitKinds = {driver::EmitKind::Hir};
            const auto ImportRun = runDriver(ImportReq);
            EXPECT_EQ(ImportRun.Result.ExitCode, 1);
            EXPECT_TRUE(ImportRun.hasDiagnostic(core::DiagnosticKind::SemaSubmoduleUnderLeafModule));
        }

        // 3) On-disk exact case mismatch (INK-S0103) when import spelling differs from filesystem entry.
        {
            const auto Root = Temp.path() / "case_check";
            const auto Helper = Root / "helper.ink";
            const auto Main = Root / "main.ink";
            writeText(Helper, "public func f() -> i32 { return 1; }\n");
            writeText(Main, "import app.Helper;\n");
            driver::DriverCompileRequest Req;
            Req.PackageName = "app";
            Req.PackageRoot = Root;
            Req.InputFiles = {Helper, Main};
            Req.EmitKinds = {driver::EmitKind::Hir};
            const auto Run = runDriver(Req);
            EXPECT_EQ(Run.Result.ExitCode, 1);
            EXPECT_TRUE(Run.hasDiagnostic(core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch));
        }

        // A21: explicit registration may not turn an NFD file name into an NFC module.
        {
            const auto Root = Temp.path() / "normalization";
            const auto File = Root / u8"e\u0301.ink";
            writeText(File, "public func f() -> void {}\n");
            driver::DriverCompileRequest Req;
            Req.PackageName = "app";
            Req.PackageRoot = Root;
            Req.InputFiles = {File};
            const auto Plan = driver::planSourceInputs(Req);
            ASSERT_FALSE(Plan);
            EXPECT_EQ(Plan.error().Kind, core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch);
        }
        // A22: the physical identity index also catches aliases of a non-adjacent file.
        {
            const auto Root = Temp.path() / "identity";
            driver::DriverCompileRequest Req;
            Req.PackageName = "app";
            Req.PackageRoot = Root;
            for (int I = 0; I < 100; ++I)
            {
                const auto Path = Root / ("source" + std::to_string(I) + ".ink");
                writeText(Path, "");
                Req.InputFiles.push_back(Path);
            }
            ASSERT_TRUE(driver::planSourceInputs(Req));
            const auto Alias = Root / "linked.ink";
            std::error_code Error;
            std::filesystem::create_hard_link(Req.InputFiles.front(), Alias, Error);
            Req.InputFiles.push_back(Error ? Req.InputFiles.front() : Alias);
            const auto Plan = driver::planSourceInputs(Req);
            ASSERT_FALSE(Plan);
            ink::test::expectDiagnostic(Plan.error(), core::DiagnosticKind::SemaModulePhysicalFileAlias);
        }

        // 4) Relative import escaping package root (INK-S0107) on disk.
        {
            const auto Root = Temp.path() / "rel_escape";
            const auto Sub = Root / "sub" / "a.ink";
            writeText(Sub, "from ... import x;\n");
            driver::DriverCompileRequest Req;
            Req.PackageName = "app";
            Req.PackageRoot = Root;
            Req.InputFiles = {Sub};
            Req.EmitKinds = {driver::EmitKind::Hir};
            const auto Run = runDriver(Req);
            EXPECT_EQ(Run.Result.ExitCode, 1);
            EXPECT_TRUE(Run.hasDiagnostic(core::DiagnosticKind::SemaRelativeImportEscapesPackage));
        }
    }

    // Bootstrap module tree follows arch-driver-bootstrap-inputs for std.builtin, std.core, std.core.util, consumer package identity, and reserved package conflicts.
    TEST(Stage3BootstrapProjectTest, BootstrapModuleTreeIdentityAndReservedConflicts)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        const auto BuiltinFile = Temp.path() / "std" / "builtin.ink";
        const auto CoreRoot = Temp.path() / "core";
        const auto CoreMod = CoreRoot / "mod.ink";
        const auto CoreUtil = CoreRoot / "util.ink";
        const auto AppFile = Temp.path() / "app.ink";

        const std::filesystem::path RepoBuiltin = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
        std::ifstream BuiltinIn(RepoBuiltin, std::ios::binary);
        ASSERT_TRUE(BuiltinIn.is_open());
        const std::string RealBuiltinSource((std::istreambuf_iterator<char>(BuiltinIn)), std::istreambuf_iterator<char>());
        writeText(BuiltinFile, RealBuiltinSource);
        writeText(CoreMod, "import std.core.util;\npublic func coreAnswer() -> i32 { return std.core.util.utilAnswer(); }\n");
        writeText(CoreUtil, "public func utilAnswer() -> i32 { return 17; }\n");
        writeText(AppFile, "public func appAnswer() -> i32 { return 3; }\n");

        // 1) --bootstrap-mode builtin <builtin.ink> -> package std.builtin, module std.builtin.
        {
            const std::string BuiltinPath = ink::test::pathString(BuiltinFile);
            const std::string_view Args[] = {"--bootstrap-mode", "builtin", "--emit=hir", BuiltinPath};
            const auto Parsed = driver::parseDriverArguments(Args);
            ASSERT_TRUE(Parsed.has_value());
            EXPECT_EQ(Parsed->BootstrapMode, driver::DriverBootstrapMode::BuildingBuiltin);
            const auto Planned = driver::planSourceInputs(*Parsed);
            ASSERT_TRUE(Planned.has_value());
            EXPECT_EQ(Planned->PackageName, "std.builtin");
            ASSERT_EQ(Planned->Files.size(), 1U);
            EXPECT_EQ(Planned->Files.front().ModuleName, "std.builtin");
            EXPECT_TRUE(Planned->Files.front().IsDirectoryMod);

            auto CompileReq = *Parsed;
            CompileReq.OutDir = Temp.path() / "out_builtin";
            const auto Run = runDriver(CompileReq);
            ASSERT_TRUE(Run.Result.Succeeded);
            EXPECT_TRUE(Run.Result.EmittedHirText.contains("module std.builtin"));
        }

        // 2) --bootstrap-mode core --package-name std.core --package-root core core/mod.ink core/util.ink -> std.core + std.core.util (forward & reversed).
        {
            const std::string CoreRootStr = ink::test::pathString(CoreRoot);
            const std::string CoreModStr = ink::test::pathString(CoreMod);
            const std::string CoreUtilStr = ink::test::pathString(CoreUtil);
            std::string ForwardHir;
            for (const bool Reverse : {false, true})
            {
                const std::string_view Args[] = {
                    "--bootstrap-mode=core",
                    "--package-name",
                    "std.core",
                    "--package-root",
                    CoreRootStr,
                    "--emit=hir",
                    Reverse ? CoreUtilStr : CoreModStr,
                    Reverse ? CoreModStr : CoreUtilStr,
                };
                const auto Parsed = driver::parseDriverArguments(Args);
                ASSERT_TRUE(Parsed.has_value());
                const auto Planned = driver::planSourceInputs(*Parsed);
                ASSERT_TRUE(Planned.has_value());
                EXPECT_EQ(Planned->PackageName, "std.core");
                ASSERT_EQ(Planned->Files.size(), 2U);
                std::vector<std::string> Names = {Planned->Files[0].ModuleName, Planned->Files[1].ModuleName};
                std::ranges::sort(Names);
                EXPECT_EQ(Names, (std::vector<std::string>{"std.core", "std.core.util"}));

                auto CompileReq = *Parsed;
                CompileReq.OutDir = Temp.path() / (Reverse ? "out_core_rev" : "out_core_fwd");
                const auto Run = runDriver(CompileReq);
                ASSERT_TRUE(Run.Result.Succeeded);
                EXPECT_TRUE(Run.Result.EmittedHirText.contains("module std.core\n"));
                EXPECT_TRUE(Run.Result.EmittedHirText.contains("module std.core.util\n"));
                if (!Reverse)
                {
                    ForwardHir = Run.Result.EmittedHirText;
                }
                else
                {
                    EXPECT_EQ(Run.Result.EmittedHirText, ForwardHir);
                }
            }
        }

        // 3) Consumer package identity (--package-name app app.ink).
        {
            const std::string AppStr = ink::test::pathString(AppFile);
            const std::string_view Args[] = {"--package-name", "app", AppStr};
            const auto Parsed = driver::parseDriverArguments(Args);
            ASSERT_TRUE(Parsed.has_value());
            const auto Planned = driver::planSourceInputs(*Parsed);
            ASSERT_TRUE(Planned.has_value());
            EXPECT_EQ(Planned->PackageName, "app");
            ASSERT_EQ(Planned->Files.size(), 1U);
            EXPECT_EQ(Planned->Files.front().ModuleName, "app");
        }

        // 4) Reserved name conflicts and invalid bootstrap argument combinations -> INK-D0001.
        {
            const std::string BuiltinStr = ink::test::pathString(BuiltinFile);
            const std::string AppStr = ink::test::pathString(AppFile);

            // Mismatched explicit --package-name under --bootstrap-mode builtin.
            const std::string_view MismatchArgs[] = {"--bootstrap-mode", "builtin", "--package-name", "std.core", BuiltinStr};
            const auto MismatchParsed = driver::parseDriverArguments(MismatchArgs);
            ASSERT_TRUE(MismatchParsed.has_value());
            const auto MismatchPlanned = driver::planSourceInputs(*MismatchParsed);
            ASSERT_FALSE(MismatchPlanned.has_value());
            ink::test::expectDiagnostic(MismatchPlanned.error(), core::DiagnosticKind::DriverInvalidArgument);

            // Mutually exclusive --no-core and --bootstrap-mode.
            const std::string_view ConflictArgs[] = {"--no-core", "--bootstrap-mode=core", AppStr};
            const auto ConflictParsed = driver::parseDriverArguments(ConflictArgs);
            ASSERT_FALSE(ConflictParsed.has_value());
            ink::test::expectDiagnostic(ConflictParsed.error(), core::DiagnosticKind::DriverInvalidArgument);

            // Ordinary package cannot claim reserved `std` or `std.*` package names.
            for (const std::string_view Reserved : {"std", "std.core", "std.custom", "mod"})
            {
                driver::DriverCompileRequest Req;
                Req.PackageName = std::string(Reserved);
                Req.InputFiles = {AppFile};
                const auto Planned = driver::planSourceInputs(Req);
                ASSERT_FALSE(Planned.has_value()) << Reserved;
                ink::test::expectDiagnostic(Planned.error(), core::DiagnosticKind::DriverInvalidArgument);
            }

            // Upper std package via StdPackageName succeeds when matching and fails on mismatch or dedicated-mode name.
            driver::DriverCompileRequest UpperOk;
            UpperOk.StdPackageName = "std.iter";
            UpperOk.PackageName = "std.iter";
            UpperOk.InputFiles = {AppFile};
            const auto UpperPlanned = driver::planSourceInputs(UpperOk);
            ASSERT_TRUE(UpperPlanned.has_value());
            EXPECT_EQ(UpperPlanned->PackageName, "std.iter");

            driver::DriverCompileRequest UpperDedicated = UpperOk;
            UpperDedicated.StdPackageName = "std.core";
            UpperDedicated.PackageName = "std.core";
            const auto UpperDedicatedRes = driver::planSourceInputs(UpperDedicated);
            ASSERT_FALSE(UpperDedicatedRes.has_value());
            ink::test::expectDiagnostic(UpperDedicatedRes.error(), core::DiagnosticKind::DriverInvalidArgument);
        }
    }
} // namespace ink::toolchain::test
