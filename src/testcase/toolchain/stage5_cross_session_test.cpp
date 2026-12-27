#include "../diagnostic_coverage.h"
#include "../process.h"
#include "ink/core/name/name_pool.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/session/module_interface.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/inspect/hir_snapshot.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace ink::toolchain::workspace::test
{
    namespace
    {
        target::TargetContext makeStage5Target()
        {
            target::TargetContextMetadata Meta;
            Meta.AbiEnvironment = "msvc";
            auto Res = target::TargetContext::tryCreate(target::TargetArch::X86_64, target::TargetOS::Windows, target::ByteOrder::LittleEndian, true, std::move(Meta));
            INK_PANIC_IF(!Res.has_value(), "invalid Stage 5 target context");
            return std::move(*Res);
        }

        std::filesystem::path repoStdPath(std::string_view RelPath)
        {
            return std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std" / RelPath;
        }

        std::string formatOutcomes(const PackageCheckOutcome& Out)
        {
            std::ostringstream Os;
            for (const auto& D : Out.Diagnostics)
            {
                const auto& Meta = core::diagnosticMetadata(D.Kind);
                Os << Meta.Code << " [" << (Meta.DefaultSeverity == core::DiagnosticSeverity::Error ? "E" : "W") << "]: " << Meta.DefaultMessage;
                if (!D.Arguments.empty())
                {
                    Os << " (";
                    for (std::size_t I = 0U; I < D.Arguments.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            Os << ", ";
                        }
                        Os << core::diagnosticArgumentName(D.Arguments[I].Name) << "=";
                        if (const auto* S = std::get_if<std::string>(&D.Arguments[I].Value))
                        {
                            Os << *S;
                        }
                        else if (const auto* B = std::get_if<bool>(&D.Arguments[I].Value))
                        {
                            Os << (*B ? "true" : "false");
                        }
                        else if (const auto* V = std::get_if<std::int64_t>(&D.Arguments[I].Value))
                        {
                            Os << *V;
                        }
                        else if (const auto* U = std::get_if<std::uint64_t>(&D.Arguments[I].Value))
                        {
                            Os << *U;
                        }
                    }
                    Os << ")";
                }
                if (Out.DiagnosticSources != nullptr && D.Source.valid())
                {
                    if (const auto Buf = Out.DiagnosticSources->findSource(D.Source))
                    {
                        const auto Text = core::sourceTextInRange(Buf->text(), D.Span);
                        if (!Text.empty())
                        {
                            Os << " [" << Text << "]";
                        }
                    }
                }
                Os << "\n";
            }
            return Os.str();
        }

        bool hasDiag(const PackageCheckOutcome& Out, core::DiagnosticKind Kind) noexcept
        {
            for (const auto& D : Out.Diagnostics)
            {
                if (D.Kind == Kind)
                {
                    ink::test::detail::recordDiagnostic(Kind);
                    return true;
                }
            }
            return false;
        }

        std::optional<std::int64_t> readComptimeI64(const CheckedPackage& Pkg, std::string_view ModPath, std::string_view Name)
        {
            const auto& Sess = Pkg.session();
            const auto ModId = Sess.findModuleByPath(ModPath);
            INK_RETURN_IF(!ModId.has_value(), std::nullopt);
            const core::Name Target = core::NamePool::instance().intern(Name);
            for (const auto& Hdr : Sess.declHeadersInModule(*ModId))
            {
                if (Hdr.Name == Target && Hdr.IsComptime)
                {
                    const auto ValId = Sess.findComptimeConstVal(Hdr.Def, nullptr);
                    INK_RETURN_IF(!ValId.has_value(), std::nullopt);
                    const auto& Val = Sess.constValPool().get(*ValId);
                    if (Val.Kind == sema::ComptimeValueKind::SignedInt)
                    {
                        return Val.intValue().tryGetInt64();
                    }
                    if (Val.Kind == sema::ComptimeValueKind::UnsignedInt)
                    {
                        const auto U = Val.intValue().tryGetUInt64();
                        return U ? std::optional<std::int64_t>{static_cast<std::int64_t>(*U)} : std::nullopt;
                    }
                    if (Val.Kind == sema::ComptimeValueKind::Bool)
                    {
                        return Val.boolValue() ? 1 : 0;
                    }
                }
            }
            return std::nullopt;
        }

        struct RealStdSnapshots
        {
                std::shared_ptr<const CheckedPackage> Builtin;
                std::shared_ptr<const CheckedPackage> Core;
                std::shared_ptr<const CheckedPackage> Task;
                std::shared_ptr<const CheckedPackage> Iter;
        };

        // Check std.builtin -> std.core -> std.task -> std.iter in four separate independent SemaSessions.
        RealStdSnapshots buildRealStdSnapshots(const target::TargetContext& Target, bool WithTaskAndIter = false)
        {
            RealStdSnapshots Snaps;

            PackageCheckRequest BuiltinReq;
            BuiltinReq.Node.PackageName = "std.builtin";
            BuiltinReq.Node.PackageRootDir = repoStdPath("");
            BuiltinReq.Node.BootstrapMode = driver::DriverBootstrapMode::BuildingBuiltin;
            BuiltinReq.Node.SourceFiles = {
                PackageSourceFile{.PhysicalPath = repoStdPath("builtin.ink"), .CanonicalModulePath = "std.builtin", .IsDirectoryMod = false},
            };
            BuiltinReq.Target = &Target;
            const auto BuiltinOut = WorkspaceChecker::checkPackage(BuiltinReq);
            EXPECT_TRUE(BuiltinOut.Succeeded) << formatOutcomes(BuiltinOut);
            Snaps.Builtin = BuiltinOut.Snapshot;
            if (!Snaps.Builtin)
            {
                return Snaps;
            }
            if (const auto TiDef = Snaps.Builtin->session().wellKnownItems().tryGet(sema::WellKnownItemKind::TypeInfoStruct))
            {
                const auto TiTy = Snaps.Builtin->session().typeTable().findNominal(*TiDef);
                EXPECT_TRUE(TiTy.has_value());
                if (TiTy.has_value())
                {
                    const auto* TiInfo = Snaps.Builtin->session().layoutTable().findNominalInfo(*TiTy);
                    EXPECT_NE(TiInfo, nullptr) << "std.builtin snapshot missing NominalTypeInfo for TypeInfo";
                    if (TiInfo != nullptr)
                    {
                        EXPECT_FALSE(TiInfo->Fields.empty()) << "std.builtin snapshot TypeInfo has 0 fields";
                    }
                }
            }

            PackageCheckRequest CoreReq;
            CoreReq.Node.PackageName = "std.core";
            CoreReq.Node.PackageRootDir = repoStdPath("core");
            CoreReq.Node.BootstrapMode = driver::DriverBootstrapMode::BuildingCore;
            CoreReq.Node.SourceFiles = {
                PackageSourceFile{.PhysicalPath = repoStdPath("core/mod.ink"), .CanonicalModulePath = "std.core", .IsDirectoryMod = true},
                PackageSourceFile{.PhysicalPath = repoStdPath("core/util.ink"), .CanonicalModulePath = "std.core.util", .IsDirectoryMod = false},
            };
            CoreReq.PinnedDependencies = {Snaps.Builtin};
            CoreReq.DirectDependencyNames = {"std.builtin"};
            CoreReq.EnforceDirectDependencies = true;
            CoreReq.Target = &Target;
            const auto CoreOut = WorkspaceChecker::checkPackage(CoreReq);
            EXPECT_TRUE(CoreOut.Succeeded) << formatOutcomes(CoreOut);
            Snaps.Core = CoreOut.Snapshot;
            if (!Snaps.Core || !WithTaskAndIter)
            {
                return Snaps;
            }

            PackageCheckRequest TaskReq;
            TaskReq.Node.PackageName = "std.task";
            TaskReq.Node.PackageRootDir = repoStdPath("task");
            TaskReq.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            TaskReq.Node.SourceFiles = {
                PackageSourceFile{.PhysicalPath = repoStdPath("task/mod.ink"), .CanonicalModulePath = "std.task", .IsDirectoryMod = true},
            };
            TaskReq.PinnedDependencies = {Snaps.Builtin, Snaps.Core};
            TaskReq.DirectDependencyNames = {"std.builtin", "std.core"};
            TaskReq.EnforceDirectDependencies = true;
            TaskReq.Target = &Target;
            const auto TaskOut = WorkspaceChecker::checkPackage(TaskReq);
            EXPECT_TRUE(TaskOut.Succeeded) << formatOutcomes(TaskOut);
            Snaps.Task = TaskOut.Snapshot;
            if (!Snaps.Task)
            {
                return Snaps;
            }

            PackageCheckRequest IterReq;
            IterReq.Node.PackageName = "std.iter";
            IterReq.Node.PackageRootDir = repoStdPath("iter");
            IterReq.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            IterReq.Node.SourceFiles = {
                PackageSourceFile{.PhysicalPath = repoStdPath("iter/mod.ink"), .CanonicalModulePath = "std.iter", .IsDirectoryMod = true},
            };
            IterReq.PinnedDependencies = {Snaps.Builtin, Snaps.Core, Snaps.Task};
            IterReq.DirectDependencyNames = {"std.builtin", "std.core", "std.task"};
            IterReq.EnforceDirectDependencies = true;
            IterReq.Target = &Target;
            const auto IterOut = WorkspaceChecker::checkPackage(IterReq);
            EXPECT_TRUE(IterOut.Succeeded) << formatOutcomes(IterOut);
            Snaps.Iter = IterOut.Snapshot;
            return Snaps;
        }
    } // namespace

    // Verify Stage 5.4 independent-session bootstrap (BuildingBuiltin -> BuildingCore -> Normal & NoCore), Stage 4 range/repeat/3-round index re-execution over snapshots, and HirSnapshotComparer invariance + 3 mutation detections.
    TEST(Stage5CrossSessionTest, BootstrapBuiltinCoreNormalNoCoreAndHirSnapshotDiffs)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target, false);
        ASSERT_NE(Std.Builtin, nullptr);
        ASSERT_NE(Std.Core, nullptr);

        // Verify std.core snapshot has concrete modules std.core + std.core.util and intermediate dir "std".
        EXPECT_EQ(Std.Core->bootstrapMode(), sema::BootstrapMode::BuildingCore);
        EXPECT_TRUE(Std.Core->session().findModuleByPath("std.core").has_value());
        EXPECT_TRUE(Std.Core->session().findModuleByPath("std.core.util").has_value());
        if (const auto CoreMod = Std.Core->session().findModuleByPath("std.core"))
        {
            const auto SliceIterName = core::NamePool::instance().intern("SliceIterator");
            for (const auto& H : Std.Core->session().declHeadersInModule(*CoreMod))
            {
                if (H.Name == SliceIterName)
                {
                    const auto* Cont = Std.Core->session().findExpandedContainer(H.Def, nullptr);
                    EXPECT_NE(Cont, nullptr) << "Std.Core SliceIterator missing ExpandedContainer";
                    if (Cont != nullptr)
                    {
                        EXPECT_EQ(Cont->OrderedDecls.size(), 4U) << "Std.Core SliceIterator OrderedDecls.size()=" << Cont->OrderedDecls.size();
                    }
                    const auto* Sk = Std.Core->session().findTemplateSkeleton(H.Def);
                    EXPECT_NE(Sk, nullptr) << "Std.Core SliceIterator missing TemplateSkeleton";
                }
            }
            const auto OwnedExt = Std.Core->session().extendRegistry().ownedExtensionsOf(*CoreMod);
            EXPECT_FALSE(OwnedExt.empty()) << "Std.Core has no owned extensions";
        }

        // Independent Normal consumer exercising Prelude, i32.MIN/MAX, slice iteration, comptime for 0..4 (sum=6/drops=4 and break at 2 sum=1/drops=3), [v; N] repeat, and generic Entry e[0]=1 Round 1 & Round 3.
        const std::string ConsumerSource = R"ink(
public struct DropCounter {
    public var drops: *i32;
    public func __construct__(&self, drops: *i32) -> void { self.drops = drops; }
    public func __copy__(&const self) -> Self { return DropCounter(self.drops); }
    func __deinit__(&self) -> void { *self.drops += 1; }
}

public comptime func rangeFullSumAndDrops() -> tuple[i32, i32] {
    var sum: i32 = 0;
    var drops: i32 = 0;
    comptime for (i: i32 in 0..4) {
        defer { drops += 1; }
        sum += i;
    }
    return (sum, drops);
}

public comptime func rangeBreakSumAndDrops() -> tuple[i32, i32] {
    var sum: i32 = 0;
    var drops: i32 = 0;
    comptime for (i: i32 in 0..4) {
        defer { drops += 1; }
        if (i == 2) { break; }
        sum += i;
    }
    return (sum, drops);
}

public comptime func repeatCountCheck() -> i32 {
    var evals: i32 = 0;
    var drops: i32 = 0;
    const makeOne = lambda[&evals, &drops]() -> DropCounter {
        evals += 1;
        return DropCounter(&drops);
    };
    const zeroArr: array[DropCounter, 0] = [makeOne(); 0];
    _ = zeroArr;
    const oneVal = DropCounter(&drops);
    const twoArr: array[DropCounter, 2] = [oneVal; 2];
    _ = twoArr;
    return evals * 100 + drops;
}

public comptime func sliceAndPreludeCheck() -> i32 {
    const arr: array[i32, 4] = [10, 20, 30, 40];
    const s = arr[1..3];
    var total: i32 = 0;
    for (v in s) { total += v; }
    const sameRange = (Range[i32] == std.core.Range[i32]);
    const minOk = i32.MIN < 0 && i32.MAX > 0;
    const rBonus: i32 = if (sameRange) 1 else 0;
    const mBonus: i32 = if (minOk) 2 else 0;
    return total + rBonus + mBonus;
}

template[T: type]
public struct EntryRef {
    public var data: T;
    public func __getitem__(&self, idx: usize) -> &T { _ = idx; return self.data; }
}

template[T: type]
public struct EntryVal {
    public var data: T;
    public var setCount: i32;
    public func __getitem__(&const self, idx: usize) -> T { _ = idx; return self.data; }
    public func __setitem__(&self, v: T, idx: usize) -> void { _ = idx; self.data = v; self.setCount += 1; }
}

public func indexWriteSmoke(x: &i32, y: &i32) -> i32 {
    defer { x += 100; }
    var er = EntryRef[i32](0);
    er[0] = 7;
    var ev = EntryVal[i32](0, 0);
    ev[0] = 11;
    x += 1;
    y += 2;
    return er.data + ev.data + ev.setCount;
}

public comptime func runIdxSmoke() -> i32 {
    var a: i32 = 0;
    var b: i32 = 0;
    const r = indexWriteSmoke(a, b);
    return r * 1000 + a + b;
}

public comptime const FULL_PAIR: tuple[i32, i32] = rangeFullSumAndDrops();
public comptime const FULL_SUM: i32 = FULL_PAIR[0];
public comptime const FULL_DROPS: i32 = FULL_PAIR[1];
public comptime const BREAK_PAIR: tuple[i32, i32] = rangeBreakSumAndDrops();
public comptime const BREAK_SUM: i32 = BREAK_PAIR[0];
public comptime const BREAK_DROPS: i32 = BREAK_PAIR[1];
public comptime const SLICE_PRELUDE: i32 = sliceAndPreludeCheck();
public comptime const REPEAT_MARK: i32 = repeatCountCheck();
public comptime const IDX_SMOKE: i32 = runIdxSmoke();
)ink";

        // Build two independent dummy deps so we can verify HIR snapshot invariance across dep mount order and directories.
        PackageCheckRequest Dep1Req;
        Dep1Req.Node.PackageName = "dep_one";
        Dep1Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        Dep1Req.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "dep_one", .IsDirectoryMod = false, .InMemoryContent = "public comptime const D1: i32 = 1;\n"}};
        Dep1Req.PinnedDependencies = {Std.Builtin, Std.Core};
        Dep1Req.DirectDependencyNames = {"std.builtin", "std.core"};
        Dep1Req.EnforceDirectDependencies = true;
        Dep1Req.Target = &Target;
        const auto Dep1Out = WorkspaceChecker::checkPackage(Dep1Req);
        ASSERT_TRUE(Dep1Out.Succeeded) << formatOutcomes(Dep1Out);

        PackageCheckRequest Dep2Req;
        Dep2Req.Node.PackageName = "dep_two";
        Dep2Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        Dep2Req.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "dep_two", .IsDirectoryMod = false, .InMemoryContent = "public comptime const D2: i32 = 2;\n"}};
        Dep2Req.PinnedDependencies = {Std.Builtin, Std.Core};
        Dep2Req.DirectDependencyNames = {"std.builtin", "std.core"};
        Dep2Req.EnforceDirectDependencies = true;
        Dep2Req.Target = &Target;
        const auto Dep2Out = WorkspaceChecker::checkPackage(Dep2Req);
        ASSERT_TRUE(Dep2Out.Succeeded) << formatOutcomes(Dep2Out);

        const auto CheckConsumer = [&](std::string_view DirName, std::string SourceText, std::vector<std::shared_ptr<const CheckedPackage>> Deps) -> PackageCheckOutcome
        {
            PackageCheckRequest Req;
            Req.Node.PackageName = "app";
            Req.Node.PackageRootDir = std::filesystem::path(DirName);
            Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            Req.Node.SourceFiles = {PackageSourceFile{.PhysicalPath = std::filesystem::path(DirName) / "app.ink", .CanonicalModulePath = "app", .IsDirectoryMod = false, .InMemoryContent = std::move(SourceText)}};
            Req.PinnedDependencies = std::move(Deps);
            Req.DirectDependencyNames = {"std.builtin", "std.core", "dep_one", "dep_two"};
            Req.EnforceDirectDependencies = true;
            Req.Target = &Target;
            return WorkspaceChecker::checkPackage(Req);
        };

        const auto AppOut1 = CheckConsumer("dir_alpha", ConsumerSource, {Std.Builtin, Std.Core, Dep1Out.Snapshot, Dep2Out.Snapshot});
        ASSERT_TRUE(AppOut1.Succeeded) << formatOutcomes(AppOut1);
        ASSERT_NE(AppOut1.Snapshot, nullptr);

        // Verify all memory adapters report isLoadedFromMetadata() == false.
        for (const sema::ModuleId DepModId : AppOut1.Snapshot->session().loadedDependencyModules())
        {
            const auto* Mod = AppOut1.Snapshot->session().getModule(DepModId);
            ASSERT_NE(Mod, nullptr);
            EXPECT_FALSE(Mod->isLoadedFromMetadata());
        }

        // Verify exact comptime results over real std.builtin + std.core snapshots.
        EXPECT_EQ(readComptimeI64(*AppOut1.Snapshot, "app", "FULL_SUM"), 6);
        EXPECT_EQ(readComptimeI64(*AppOut1.Snapshot, "app", "FULL_DROPS"), 4);
        EXPECT_EQ(readComptimeI64(*AppOut1.Snapshot, "app", "BREAK_SUM"), 1);
        EXPECT_EQ(readComptimeI64(*AppOut1.Snapshot, "app", "BREAK_DROPS"), 3);
        EXPECT_EQ(readComptimeI64(*AppOut1.Snapshot, "app", "SLICE_PRELUDE"), 53);
        // evals=1 ([makeOne(); 0] evaluates once and drops temporary => drops=1 before return; twoArr + oneVal drop on exit).
        EXPECT_EQ(readComptimeI64(*AppOut1.Snapshot, "app", "REPEAT_MARK"), 101);
        // er.data=7, ev.data=11, ev.setCount=1 => r=19; a=101 (defer +100 and *x+=1), b=2 => 19103.
        EXPECT_EQ(readComptimeI64(*AppOut1.Snapshot, "app", "IDX_SMOKE"), 19103);

        // Round 2 generic Entry ambiguity (ref getter + integer setter -> INK-S0731 and no snapshot delivered!).
        {
            PackageCheckRequest AmbigReq;
            AmbigReq.Node.PackageName = "ambig_idx";
            AmbigReq.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            AmbigReq.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "ambig_idx", .IsDirectoryMod = false, .InMemoryContent = R"ink(
template[T: type]
public struct EntryBoth {
    public var data: T;
    public func __getitem__(&self, idx: usize) -> &T { _ = idx; return self.data; }
    public func __setitem__(&self, v: T, idx: usize) -> void { _ = idx; self.data = v; }
}
public func trigger() -> void {
    var e = EntryBoth[i32](0);
    e[0] = 1;
}
)ink"}};
            AmbigReq.PinnedDependencies = {Std.Builtin, Std.Core};
            AmbigReq.DirectDependencyNames = {"std.builtin", "std.core"};
            AmbigReq.EnforceDirectDependencies = true;
            AmbigReq.Target = &Target;
            const auto AmbigOut = WorkspaceChecker::checkPackage(AmbigReq);
            EXPECT_FALSE(AmbigOut.Succeeded);
            EXPECT_EQ(AmbigOut.Snapshot, nullptr);
            EXPECT_TRUE(hasDiag(AmbigOut, core::DiagnosticKind::SemaAmbiguousOverload)) << formatOutcomes(AmbigOut);
        }

        // Re-check same consumer with reordered independent dependencies and different host directory -> identical canonical HIR snapshot!
        const auto AppOut2 = CheckConsumer("dir_beta/nested", ConsumerSource, {Dep2Out.Snapshot, Std.Core, Std.Builtin, Dep1Out.Snapshot});
        ASSERT_TRUE(AppOut2.Succeeded) << formatOutcomes(AppOut2);
        const auto* Hir1 = AppOut1.Snapshot->findHirModule("app");
        const auto* Hir2 = AppOut2.Snapshot->findHirModule("app");
        ASSERT_NE(Hir1, nullptr);
        ASSERT_NE(Hir2, nullptr);

        const auto MakeSnapOpts = [](const CheckedPackage& Pkg)
        {
            inspect::HirSnapshotOptions Opts;
            Opts.IncludeOrigins = true;
            Opts.NormalizeSource = [&Pkg](core::SourceId Src) -> std::string
            {
                if (const auto Buf = Pkg.sourceManager().findSource(Src))
                {
                    const std::filesystem::path P(std::string(Buf->name()));
                    return P.filename().string();
                }
                return "<unknown>";
            };
            return Opts;
        };

        const auto Snap1 = inspect::HirSnapshotComparer::captureModule(AppOut1.Snapshot->session(), *Hir1, MakeSnapOpts(*AppOut1.Snapshot));
        const auto Snap2 = inspect::HirSnapshotComparer::captureModule(AppOut2.Snapshot->session(), *Hir2, MakeSnapOpts(*AppOut2.Snapshot));
        const auto SameDiff = inspect::HirSnapshotComparer::compare(Snap1, Snap2);
        EXPECT_TRUE(SameDiff.Equal) << "fn=" << SameDiff.FunctionKey << " left=" << SameDiff.LeftDetail << " right=" << SameDiff.RightDetail;

        // Mutation 1: swap __setitem__ overload (change idx parameter type from usize to i32).
        {
            std::string Mut1 = ConsumerSource;
            const auto Pos = Mut1.find("public func __setitem__(&self, v: T, idx: usize) -> void");
            ASSERT_NE(Pos, std::string::npos);
            Mut1.replace(Pos, std::string_view("public func __setitem__(&self, v: T, idx: usize) -> void").size(), "public func __setitem__(&self, v: T, idx: i32) -> void");
            const auto MutOut = CheckConsumer("dir_mut1", Mut1, {Std.Builtin, Std.Core, Dep1Out.Snapshot, Dep2Out.Snapshot});
            ASSERT_TRUE(MutOut.Succeeded) << formatOutcomes(MutOut);
            const auto SnapMut = inspect::HirSnapshotComparer::captureModule(MutOut.Snapshot->session(), *MutOut.Snapshot->findHirModule("app"), MakeSnapOpts(*MutOut.Snapshot));
            const auto Diff = inspect::HirSnapshotComparer::compare(Snap1, SnapMut);
            EXPECT_FALSE(Diff.Equal);
            EXPECT_FALSE(Diff.FunctionKey.empty());
        }

        // Mutation 2: swap two side-effect steps (x += 1; y += 2; -> y += 2; x += 1;).
        {
            std::string Mut2 = ConsumerSource;
            const auto Pos = Mut2.find("x += 1;\n    y += 2;");
            ASSERT_NE(Pos, std::string::npos);
            Mut2.replace(Pos, std::string_view("x += 1;\n    y += 2;").size(), "y += 2;\n    x += 1;");
            const auto MutOut = CheckConsumer("dir_mut2", Mut2, {Std.Builtin, Std.Core, Dep1Out.Snapshot, Dep2Out.Snapshot});
            ASSERT_TRUE(MutOut.Succeeded) << formatOutcomes(MutOut);
            const auto SnapMut = inspect::HirSnapshotComparer::captureModule(MutOut.Snapshot->session(), *MutOut.Snapshot->findHirModule("app"), MakeSnapOpts(*MutOut.Snapshot));
            const auto Diff = inspect::HirSnapshotComparer::compare(Snap1, SnapMut);
            EXPECT_FALSE(Diff.Equal);
            EXPECT_NE(Diff.FunctionKey.find("indexWriteSmoke"), std::string::npos);
        }

        // Mutation 3: delete one cleanup (remove `defer { x += 100; }`).
        {
            std::string Mut3 = ConsumerSource;
            const auto Pos = Mut3.find("defer { x += 100; }\n");
            ASSERT_NE(Pos, std::string::npos);
            Mut3.erase(Pos, std::string_view("defer { x += 100; }\n").size());
            const auto MutOut = CheckConsumer("dir_mut3", Mut3, {Std.Builtin, Std.Core, Dep1Out.Snapshot, Dep2Out.Snapshot});
            ASSERT_TRUE(MutOut.Succeeded) << formatOutcomes(MutOut);
            const auto SnapMut = inspect::HirSnapshotComparer::captureModule(MutOut.Snapshot->session(), *MutOut.Snapshot->findHirModule("app"), MakeSnapOpts(*MutOut.Snapshot));
            const auto Diff = inspect::HirSnapshotComparer::compare(Snap1, SnapMut);
            EXPECT_FALSE(Diff.Equal);
            EXPECT_NE(Diff.FunctionKey.find("indexWriteSmoke"), std::string::npos);
        }

        // Verify NoCore consumer works with ONLY std.builtin mounted (slice/optional work, std.core Range/i32.MIN unavailable).
        {
            PackageCheckRequest NoCoreReq;
            NoCoreReq.Node.PackageName = "nocore_app";
            NoCoreReq.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
            NoCoreReq.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "nocore_app", .IsDirectoryMod = false, .InMemoryContent = R"ink(
public comptime func checkBuiltinOnly() -> i32 {
    const o = optional[i32](41);
    var arr: array[i32, 2] = [1, 2];
    var s: slice[i32] = arr;
    return o.value() + cast[i32](s.len());
}
public comptime const NC_VAL: i32 = checkBuiltinOnly();
)ink"}};
            NoCoreReq.PinnedDependencies = {Std.Builtin};
            NoCoreReq.DirectDependencyNames = {"std.builtin"};
            NoCoreReq.EnforceDirectDependencies = true;
            NoCoreReq.Target = &Target;
            const auto NcOut = WorkspaceChecker::checkPackage(NoCoreReq);
            ASSERT_TRUE(NcOut.Succeeded) << formatOutcomes(NcOut);
            EXPECT_EQ(readComptimeI64(*NcOut.Snapshot, "nocore_app", "NC_VAL"), 43);

            // Referencing std.core Prelude `Range` under NoCore must fail.
            NoCoreReq.Node.SourceFiles[0].InMemoryContent = "public func bad(r: Range[i32]) -> i32 { return r.start; }\n";
            const auto NcBad = WorkspaceChecker::checkPackage(NoCoreReq);
            EXPECT_FALSE(NcBad.Succeeded);
            EXPECT_EQ(NcBad.Snapshot, nullptr);
        }
    }

    // Verify Stage 5.4 cross-package extension visibility (public vs private, non-transitivity via B, def-site binding in B's generic template, direct dependency enforcement, and first-instantiator swap).
    TEST(Stage5CrossSessionTest, ExtensionVisibilityAndDefSiteGenericBindingAcrossPackages)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target, false);
        ASSERT_NE(Std.Builtin, nullptr);
        ASSERT_NE(Std.Core, nullptr);

        PackageCheckRequest ReqA;
        ReqA.Node.PackageName = "ext_a";
        ReqA.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        ReqA.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "ext_a", .IsDirectoryMod = false, .InMemoryContent = R"ink(
extend i32 {
    public func pubDouble(&const self) -> i32 { return self * 2; }
    func privTriple(&const self) -> i32 { return self * 3; }
}
)ink"}};
        ReqA.PinnedDependencies = {Std.Builtin, Std.Core};
        ReqA.DirectDependencyNames = {"std.builtin", "std.core"};
        ReqA.EnforceDirectDependencies = true;
        ReqA.Target = &Target;
        const auto OutA = WorkspaceChecker::checkPackage(ReqA);
        ASSERT_TRUE(OutA.Succeeded) << formatOutcomes(OutA);

        PackageCheckRequest ReqB;
        ReqB.Node.PackageName = "ext_b";
        ReqB.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        ReqB.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "ext_b", .IsDirectoryMod = false, .InMemoryContent = R"ink(
import ext_a;

template[T: type]
public func applyPubDouble(x: T) -> i32 {
    return x.pubDouble();
}
)ink"}};
        ReqB.PinnedDependencies = {Std.Builtin, Std.Core, OutA.Snapshot};
        ReqB.DirectDependencyNames = {"std.builtin", "std.core", "ext_a"};
        ReqB.EnforceDirectDependencies = true;
        ReqB.Target = &Target;
        const auto OutB = WorkspaceChecker::checkPackage(ReqB);
        ASSERT_TRUE(OutB.Succeeded) << formatOutcomes(OutB);
        if (const auto BMod = OutB.Snapshot->session().findModuleByPath("ext_b"))
        {
            std::string ActList;
            for (const auto ActMod : OutB.Snapshot->session().extendRegistry().activatedSourcesOf(*BMod))
            {
                if (const auto* M = OutB.Snapshot->session().getModule(ActMod))
                {
                    ActList += std::string(M->canonicalPath()) + ",";
                }
            }
            EXPECT_NE(ActList.find("ext_a"), std::string::npos) << "OutB activatedSources=" << ActList;
            for (const auto& H : OutB.Snapshot->session().declHeadersInModule(*BMod))
            {
                if (H.Name == core::NamePool::instance().intern("applyPubDouble"))
                {
                    const auto* Sk = OutB.Snapshot->session().findTemplateSkeleton(H.Def);
                    EXPECT_NE(Sk, nullptr);
                    if (Sk != nullptr)
                    {
                        std::string DefExtList;
                        for (const auto EDef : Sk->VisibleExtensionsAtDef)
                        {
                            if (const auto* M = OutB.Snapshot->session().getModule(sema::ModuleId{EDef.ModuleIndex}))
                            {
                                DefExtList += std::string(M->canonicalPath()) + "#" + std::to_string(EDef.LocalDefIndex) + ",";
                            }
                        }
                        EXPECT_NE(DefExtList.find("ext_a"), std::string::npos) << "applyPubDouble VisibleExtensionsAtDef=" << DefExtList;
                    }
                }
            }
        }

        // Consumer importing ext_a directly sees public extension pubDouble.
        PackageCheckRequest DirectOk;
        DirectOk.Node.PackageName = "c_direct";
        DirectOk.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        DirectOk.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "c_direct", .IsDirectoryMod = false, .InMemoryContent = R"ink(
import ext_a;
public comptime const VAL: i32 = cast[i32](6).pubDouble();
)ink"}};
        DirectOk.PinnedDependencies = {Std.Builtin, Std.Core, OutA.Snapshot};
        DirectOk.DirectDependencyNames = {"std.builtin", "std.core", "ext_a"};
        DirectOk.EnforceDirectDependencies = true;
        DirectOk.Target = &Target;
        const auto DirectOkOut = WorkspaceChecker::checkPackage(DirectOk);
        ASSERT_TRUE(DirectOkOut.Succeeded) << formatOutcomes(DirectOkOut);
        EXPECT_EQ(readComptimeI64(*DirectOkOut.Snapshot, "c_direct", "VAL"), 12);

        // Consumer importing ext_a directly must NOT see private extension privTriple.
        DirectOk.Node.SourceFiles[0].InMemoryContent = "import ext_a;\npublic comptime const BAD: i32 = cast[i32](6).privTriple();\n";
        const auto DirectPrivBad = WorkspaceChecker::checkPackage(DirectOk);
        EXPECT_FALSE(DirectPrivBad.Succeeded);
        EXPECT_EQ(DirectPrivBad.Snapshot, nullptr);

        // Consumer importing ONLY ext_b (ext_a only in transitive closure, NOT direct deps):
        // 1) Instantiating ext_b.applyPubDouble still binds ext_a's extension at ext_b's def site!
        const auto MakeViaBReq = [&](std::string PkgName, std::string Src)
        {
            PackageCheckRequest Req;
            Req.Node.PackageName = std::move(PkgName);
            Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            Req.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = Req.Node.PackageName, .IsDirectoryMod = false, .InMemoryContent = std::move(Src)}};
            Req.PinnedDependencies = {Std.Builtin, Std.Core, OutA.Snapshot, OutB.Snapshot};
            Req.DirectDependencyNames = {"std.builtin", "std.core", "ext_b"};
            Req.EnforceDirectDependencies = true;
            Req.Target = &Target;
            return Req;
        };

        const auto ViaBOk1 = WorkspaceChecker::checkPackage(MakeViaBReq("c_via_b_1", "import ext_b;\npublic comptime const R1: i32 = ext_b.applyPubDouble(cast[i32](9));\n"));
        ASSERT_TRUE(ViaBOk1.Succeeded) << formatOutcomes(ViaBOk1);
        EXPECT_EQ(readComptimeI64(*ViaBOk1.Snapshot, "c_via_b_1", "R1"), 18);

        // Swap first instantiator (another independent session instantiating ext_b.applyPubDouble first).
        const auto ViaBOk2 = WorkspaceChecker::checkPackage(MakeViaBReq("c_via_b_2", "import ext_b;\npublic comptime const R2: i32 = ext_b.applyPubDouble(cast[i32](15));\n"));
        ASSERT_TRUE(ViaBOk2.Succeeded) << formatOutcomes(ViaBOk2);
        EXPECT_EQ(readComptimeI64(*ViaBOk2.Snapshot, "c_via_b_2", "R2"), 30);

        // 2) Importing ONLY ext_b must NOT expose ext_a's extension directly in consumer.
        const auto ViaBNoExt = WorkspaceChecker::checkPackage(MakeViaBReq("c_no_ext", "import ext_b;\npublic comptime const BAD: i32 = cast[i32](9).pubDouble();\n"));
        EXPECT_FALSE(ViaBNoExt.Succeeded);
        EXPECT_EQ(ViaBNoExt.Snapshot, nullptr);

        // 3) Explicitly importing ext_a when ext_a was removed from DirectDependencyNames must be rejected!
        const auto ViaBNoDirectDep = WorkspaceChecker::checkPackage(MakeViaBReq("c_no_dep", "import ext_a;\npublic comptime const BAD: i32 = cast[i32](9).pubDouble();\n"));
        EXPECT_FALSE(ViaBNoDirectDep.Succeeded);
        EXPECT_EQ(ViaBNoDirectDep.Snapshot, nullptr);
    }

    // Verify Stage 5.4 three-package identity regression: A mounts two equal-value repeatable attrs + readonly seq + early stage view + nested splice + template; B forwards item #2; C reads directly & via B under swapped mount orders, missing/restored A, edited A template body, and broken upstream A.
    TEST(Stage5CrossSessionTest, ThreePackageIdentityForwardingMutationAndUpstreamFailure)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target, false);
        ASSERT_NE(Std.Builtin, nullptr);
        ASSERT_NE(Std.Core, nullptr);

        const auto MakeSourceA = [](int Delta)
        {
            return std::string(R"ink(
public attribute[target = MetaTarget.Struct, repeatable = true]
Mark(val: i32);

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
addExtra(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] { public var extra: i32 = 0; };
}

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
captureEarlyView(ty: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public static comptime const EARLY_VIEW: TypeDeclInfo = $(ty);
        public static comptime const EARLY_FIELD_COUNT: i32 = $(cast[i32](ty.fields.len()));
    };
}

@addExtra
@captureEarlyView
#[Mark(7)]
#[Mark(7)]
public struct Target {
    public var x: i32;
}

comptime const SEQ_ARR: array[i32, 3] = [3, 5, 8];
public comptime const SEQ: slice[i32] = SEQ_ARR;
public comptime const FIELDS: slice[FieldInfo] = typeInfo(Target).fields;

public comptime func makeNestedExpr(base: i32) -> Code[CodeKind.Expr] {
    const inner = quote[CodeKind.Expr] { $(base) + 1 };
    return quote[CodeKind.Expr] { ($(inner)) * 2 };
}

template[T: type]
public func shift(v: T) -> T {
    return v + cast[T]()ink") +
                   std::to_string(Delta) + R"ink();
}
)ink";
        };

        const auto CheckA = [&](std::string Src) -> PackageCheckOutcome
        {
            PackageCheckRequest Req;
            Req.Node.PackageName = "pkg_a";
            Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            Req.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "pkg_a", .IsDirectoryMod = false, .InMemoryContent = std::move(Src)}};
            Req.PinnedDependencies = {Std.Builtin, Std.Core};
            Req.DirectDependencyNames = {"std.builtin", "std.core"};
            Req.EnforceDirectDependencies = true;
            Req.Target = &Target;
            return WorkspaceChecker::checkPackage(Req);
        };

        const std::string SourceB = R"ink(
import pkg_a;

public comptime const FWD_ATTR: AttrInfo = typeInfo(pkg_a.Target).attrs[1];
public comptime const FWD_PTR: *const pkg_a.Mark = FWD_ATTR.asRecord[pkg_a.Mark]();
public comptime const FWD_SEQ: slice[i32] = pkg_a.SEQ;
public comptime const FWD_FIELDS: slice[FieldInfo] = pkg_a.FIELDS;
public comptime const FWD_EARLY_VIEW: TypeDeclInfo = pkg_a.Target.EARLY_VIEW;
public comptime const FWD_EXPR: Code[CodeKind.Expr] = pkg_a.makeNestedExpr(cast[i32](10));

template[T: type]
public func relayShift(v: T) -> T {
    return pkg_a.shift(v);
}
)ink";

        const auto CheckB = [&](const std::shared_ptr<const CheckedPackage>& SnapA) -> PackageCheckOutcome
        {
            PackageCheckRequest Req;
            Req.Node.PackageName = "pkg_b";
            Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            Req.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "pkg_b", .IsDirectoryMod = false, .InMemoryContent = SourceB}};
            Req.PinnedDependencies = {Std.Builtin, Std.Core, SnapA};
            Req.DirectDependencyNames = {"std.builtin", "std.core", "pkg_a"};
            Req.EnforceDirectDependencies = true;
            Req.Target = &Target;
            return WorkspaceChecker::checkPackage(Req);
        };

        const std::string SourceC = R"ink(
import pkg_a;
import pkg_b;

comptime {
    const attrs = typeInfo(pkg_a.Target).attrs;
    if (attrs.len() != 2) {
        compileError("expected two repeatable Mark attributes on pkg_a.Target");
    }
    const p0 = attrs[0].asRecord[pkg_a.Mark]();
    const p1 = attrs[1].asRecord[pkg_a.Mark]();
    const fwdDirect = pkg_b.FWD_PTR;
    const fwdRec = pkg_b.FWD_ATTR.asRecord[pkg_a.Mark]();
    if (p0 == nullptr || p1 == nullptr || fwdDirect == nullptr || fwdRec == nullptr) {
        compileError("asRecord pointers must be non-null");
    }
    if (p0->val != 7 || p1->val != 7 || fwdDirect->val != 7) {
        compileError("attribute record payloads must equal 7");
    }
    if (p1 != fwdDirect || p1 != fwdRec) {
        compileError("forwarded second attribute must share exact readonly slot identity with direct attrs[1]");
    }
    if (p0 == fwdDirect || p0 == p1) {
        compileError("first equal-value repeatable attribute must retain distinct mount identity from second");
    }
    if (pkg_b.FWD_SEQ[2] != 8 || pkg_a.FIELDS.asPtr() != pkg_b.FWD_FIELDS.asPtr() || pkg_b.FWD_FIELDS.len() != 2) {
        compileError("readonly sequence must preserve shared backing identity across forwarding");
    }
    if (pkg_b.FWD_EARLY_VIEW.fields.len() != 1 || pkg_a.Target.EARLY_VIEW.fields.len() != 1 || typeInfo(pkg_a.Target).fields.len() != 2) {
        compileError("forwarded early stage view must preserve pre-addExtra field count while final typeInfo has 2 fields");
    }
}

public comptime const SPLICE_VAL: i32 = $(pkg_b.FWD_EXPR);
public comptime const SHIFT_VAL: i32 = pkg_b.relayShift(cast[i32](5));
)ink";

        const auto OutA1 = CheckA(MakeSourceA(10));
        ASSERT_TRUE(OutA1.Succeeded) << formatOutcomes(OutA1);
        EXPECT_GE(OutA1.Snapshot->session().constValPool().attrRecordSlotCount(), 2U) << "pkg_a attrRecordSlotCount";
        const auto OutB1 = CheckB(OutA1.Snapshot);
        ASSERT_TRUE(OutB1.Succeeded) << formatOutcomes(OutB1);

        // Order 1: mount A before B.
        const auto CheckC = [&](std::vector<std::shared_ptr<const CheckedPackage>> Deps, std::vector<std::string> Direct) -> PackageCheckOutcome
        {
            PackageCheckRequest Req;
            Req.Node.PackageName = "pkg_c";
            Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            Req.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "pkg_c", .IsDirectoryMod = false, .InMemoryContent = SourceC}};
            Req.PinnedDependencies = std::move(Deps);
            Req.DirectDependencyNames = std::move(Direct);
            Req.EnforceDirectDependencies = true;
            Req.Target = &Target;
            return WorkspaceChecker::checkPackage(Req);
        };

        const auto OutC1 = CheckC({Std.Builtin, Std.Core, OutA1.Snapshot, OutB1.Snapshot}, {"std.builtin", "std.core", "pkg_a", "pkg_b"});
        ASSERT_TRUE(OutC1.Succeeded) << formatOutcomes(OutC1);
        EXPECT_EQ(readComptimeI64(*OutC1.Snapshot, "pkg_c", "SPLICE_VAL"), 22);
        EXPECT_EQ(readComptimeI64(*OutC1.Snapshot, "pkg_c", "SHIFT_VAL"), 15);

        // Order 2: swap mount order (B before A) in a brand new consumer session -> identical identity & values!
        const auto OutC2 = CheckC({Std.Core, OutB1.Snapshot, Std.Builtin, OutA1.Snapshot}, {"std.builtin", "std.core", "pkg_b", "pkg_a"});
        ASSERT_TRUE(OutC2.Succeeded) << formatOutcomes(OutC2);
        EXPECT_EQ(readComptimeI64(*OutC2.Snapshot, "pkg_c", "SPLICE_VAL"), 22);
        EXPECT_EQ(readComptimeI64(*OutC2.Snapshot, "pkg_c", "SHIFT_VAL"), 15);

        // Remove A from C's pinned closure -> must fail with dependency error; restoring A in fresh session succeeds again.
        const auto OutCMissingA = CheckC({Std.Builtin, Std.Core, OutB1.Snapshot}, {"std.builtin", "std.core", "pkg_b"});
        EXPECT_FALSE(OutCMissingA.Succeeded);
        EXPECT_EQ(OutCMissingA.Snapshot, nullptr);

        const auto OutCRestored = CheckC({Std.Builtin, Std.Core, OutA1.Snapshot, OutB1.Snapshot}, {"std.builtin", "std.core", "pkg_a", "pkg_b"});
        ASSERT_TRUE(OutCRestored.Succeeded) << formatOutcomes(OutCRestored);

        // Edit A's exported template body (10 -> 25): B & C observe new result 30 while old SnapA1 stays readonly (rechecking against old SnapA1/OutB1 still gives 15!).
        const auto OutA2 = CheckA(MakeSourceA(25));
        ASSERT_TRUE(OutA2.Succeeded) << formatOutcomes(OutA2);
        EXPECT_NE(OutA2.Snapshot->identity().SnapshotId, OutA1.Snapshot->identity().SnapshotId);
        const auto OutB2 = CheckB(OutA2.Snapshot);
        ASSERT_TRUE(OutB2.Succeeded) << formatOutcomes(OutB2);
        const auto OutCNew = CheckC({Std.Builtin, Std.Core, OutA2.Snapshot, OutB2.Snapshot}, {"std.builtin", "std.core", "pkg_a", "pkg_b"});
        ASSERT_TRUE(OutCNew.Succeeded) << formatOutcomes(OutCNew);
        EXPECT_EQ(readComptimeI64(*OutCNew.Snapshot, "pkg_c", "SHIFT_VAL"), 30);

        // Verify old snapshot OutA1/OutB1 remained completely immutable.
        const auto OutCOldCheck = CheckC({Std.Builtin, Std.Core, OutA1.Snapshot, OutB1.Snapshot}, {"std.builtin", "std.core", "pkg_a", "pkg_b"});
        ASSERT_TRUE(OutCOldCheck.Succeeded) << formatOutcomes(OutCOldCheck);
        EXPECT_EQ(readComptimeI64(*OutCOldCheck.Snapshot, "pkg_c", "SHIFT_VAL"), 15);

        // Break upstream A in checkGraph -> downstream B & C fail cleanly with WorkspaceDependencyResolutionFailed and no fallback.
        const PackageSpecInput BrokenSpecs[] = {
            PackageSpecInput{
                .PackageName = "std.builtin",
                .PackageRootDir = repoStdPath(""),
                .BootstrapMode = driver::DriverBootstrapMode::BuildingBuiltin,
                .SourceFiles = {PackageSourceFile{.PhysicalPath = repoStdPath("builtin.ink"), .CanonicalModulePath = "std.builtin", .IsDirectoryMod = false}},
            },
            PackageSpecInput{
                .PackageName = "std.core",
                .PackageRootDir = repoStdPath("core"),
                .BootstrapMode = driver::DriverBootstrapMode::BuildingCore,
                .SourceFiles = {
                    PackageSourceFile{.PhysicalPath = repoStdPath("core/mod.ink"), .CanonicalModulePath = "std.core", .IsDirectoryMod = true},
                    PackageSourceFile{.PhysicalPath = repoStdPath("core/util.ink"), .CanonicalModulePath = "std.core.util", .IsDirectoryMod = false},
                },
                .DirectDependencyNames = {"std.builtin"},
            },
            PackageSpecInput{
                .PackageName = "pkg_a",
                .BootstrapMode = driver::DriverBootstrapMode::Normal,
                .SourceFiles = {PackageSourceFile{.CanonicalModulePath = "pkg_a", .IsDirectoryMod = false, .InMemoryContent = "public func broken() -> i32 { return \"nope\"; }\n"}},
                .DirectDependencyNames = {"std.builtin", "std.core"},
            },
            PackageSpecInput{
                .PackageName = "pkg_b",
                .BootstrapMode = driver::DriverBootstrapMode::Normal,
                .SourceFiles = {PackageSourceFile{.CanonicalModulePath = "pkg_b", .IsDirectoryMod = false, .InMemoryContent = SourceB}},
                .DirectDependencyNames = {"std.builtin", "std.core", "pkg_a"},
            },
            PackageSpecInput{
                .PackageName = "pkg_c",
                .BootstrapMode = driver::DriverBootstrapMode::Normal,
                .SourceFiles = {PackageSourceFile{.CanonicalModulePath = "pkg_c", .IsDirectoryMod = false, .InMemoryContent = SourceC}},
                .DirectDependencyNames = {"std.builtin", "std.core", "pkg_a", "pkg_b"},
            },
        };
        const auto BrokenGraph = WorkspaceModelBuilder::buildGraph(BrokenSpecs);
        ASSERT_TRUE(BrokenGraph.has_value());
        WorkspaceCheckOptions GraphOpts;
        GraphOpts.Target = &Target;
        const auto BrokenOutcomes = WorkspaceChecker::checkGraph(*BrokenGraph, GraphOpts);
        const auto& BA = BrokenOutcomes[*BrokenGraph->findNode("pkg_a")];
        const auto& BB = BrokenOutcomes[*BrokenGraph->findNode("pkg_b")];
        const auto& BC = BrokenOutcomes[*BrokenGraph->findNode("pkg_c")];
        EXPECT_FALSE(BA.Succeeded);
        EXPECT_EQ(BA.Snapshot, nullptr);
        EXPECT_FALSE(BB.Succeeded);
        EXPECT_EQ(BB.Snapshot, nullptr);
        EXPECT_TRUE(hasDiag(BB, core::DiagnosticKind::WorkspaceDependencyResolutionFailed));
        EXPECT_FALSE(BC.Succeeded);
        EXPECT_EQ(BC.Snapshot, nullptr);
        EXPECT_TRUE(hasDiag(BC, core::DiagnosticKind::WorkspaceDependencyResolutionFailed));
    }

    // Verify Stage 5.4 real std.task and std.iter definition packages across independent sessions: Task/Generator/AsyncGenerator, aliases, user same-name Task, Task[void], &T/&const T, interface views, nested tasks, @wrap originals, interface fulfillment, reflection, lint suppression, illegal elements, SFINAE vs body hard error, and comptime call rejection.
    TEST(Stage5CrossSessionTest, RealStdTaskAndStdIterCoroutinesCrossSession)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target, true);
        ASSERT_NE(Std.Builtin, nullptr);
        ASSERT_NE(Std.Core, nullptr);
        ASSERT_NE(Std.Task, nullptr);
        ASSERT_NE(Std.Iter, nullptr);

        // Verify std.task and std.iter bound their WellKnownItems from real source packages.
        EXPECT_TRUE(Std.Task->session().wellKnownItems().isBound(sema::WellKnownItemKind::TaskType));
        EXPECT_TRUE(Std.Task->session().wellKnownItems().isBound(sema::WellKnownItemKind::TaskCtor));
        EXPECT_TRUE(Std.Iter->session().wellKnownItems().isBound(sema::WellKnownItemKind::GeneratorType));
        EXPECT_TRUE(Std.Iter->session().wellKnownItems().isBound(sema::WellKnownItemKind::GeneratorCtor));
        EXPECT_TRUE(Std.Iter->session().wellKnownItems().isBound(sema::WellKnownItemKind::AsyncGeneratorType));
        EXPECT_TRUE(Std.Iter->session().wellKnownItems().isBound(sema::WellKnownItemKind::AsyncGeneratorCtor));
        EXPECT_TRUE(Std.Iter->session().wellKnownItems().isBound(sema::WellKnownItemKind::AsyncGeneratorNext));

        const auto CheckCoroApp = [&](std::string Src) -> PackageCheckOutcome
        {
            PackageCheckRequest Req;
            Req.Node.PackageName = "coro_app";
            Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            Req.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "coro_app", .IsDirectoryMod = false, .InMemoryContent = std::move(Src)}};
            Req.PinnedDependencies = {Std.Builtin, Std.Core, Std.Task, Std.Iter};
            Req.DirectDependencyNames = {"std.builtin", "std.core", "std.task", "std.iter"};
            Req.EnforceDirectDependencies = true;
            Req.Target = &Target;
            return WorkspaceChecker::checkPackage(Req);
        };

        // Positive suite covering aliases, user same-name Task, Task[void], &T/&const T, interface views, nested tasks, for-await, @wrap on coroutine & generator, interface fulfillment, typeof & comptime reflection, SFINAE fallback, and lexical lint suppression.
        const auto GoodOut = CheckCoroApp(R"ink(
from std.task import Task as StdTask, yieldNow;
from std.iter import Generator, AsyncGenerator;

public struct Task {
    public var payload: i32;
}

using IntTask = StdTask[i32];

public interface IView {
    func tag(&const self) -> i32;
}

public interface IAsyncWorker {
    func compute(&const self, x: i32) -> StdTask[i32];
}

public struct Worker : IView, IAsyncWorker {
    public var id: i32;
    public func tag(&const self) -> i32 { return self.id; }
    public async func compute(&const self, x: i32) -> StdTask[i32] {
        await yieldNow();
        return self.id + x;
    }
}

public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
wrapAsync(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        return await $(wrap.originalCall);
    };
}

public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
wrapGen(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        return $(wrap.originalCall);
    };
}

@wrapAsync
public async func wrappedAsync(x: i32) -> IntTask {
    await yieldNow();
    return x + 1;
}

@wrapGen
public generator func wrappedGen() -> Generator[i32] {
    yield 10;
    yield 20;
}

public async func voidTask() -> StdTask[void] {
    await yieldNow();
}

public async func refTasks(x: &i32, y: &const i32, view: &const IView) -> StdTask[i32] {
    const readRef = async lambda[&const y]() -> StdTask[&const i32] { return y; };
    const writeRef = async lambda[&x]() -> StdTask[&i32] { return x; };
    const viewTask = async lambda[&const view]() -> StdTask[&const IView] { return view; };
    (await writeRef()) = 5;
    const v = await readRef();
    const iv: &const IView = await viewTask();
    return v + iv.tag();
}

public async func nestedTask() -> StdTask[StdTask[i32]] {
    return wrappedAsync(41);
}

public async generator func asyncStream() -> AsyncGenerator[i32] {
    yield await wrappedAsync(3);
    yield 7;
}

#[allow(unused_variable)]
public async func consumeAll(w: &const Worker) -> StdTask[i32] {
    const unusedInCoro: i32 = 99;
    await voidTask();
    const inner = await nestedTask();
    var total: i32 = await move(inner);
    total += await w.compute(2);
    for await (item in asyncStream()) {
        total += item;
    }
    const localUserTask = Task(total);
    return localUserTask.payload;
}

// Generic SFINAE: non-movable element rejected in Generator[T] signature falls back cleanly to non-generator overload.
#[nonmovable, noncopyable]
public struct NonMovable { public var k: i32; }

template[T: type]
where (isMovable(T))
public func selectPath(_: T) -> i32 { return 1; }

template[T: type]
public func selectPath(_: &const T) -> i32 { return 2; }

comptime {
    if (typeof(wrappedAsync(1)) != StdTask[i32]) {
        compileError("typeof(wrappedAsync(1)) must be std.task.Task[i32]");
    }
    if (typeof(Task(1)) == StdTask[i32]) {
        compileError("user-defined struct Task must remain distinct from std.task.Task");
    }
    if (typeInfo(StdTask[i32]).kind != TypeKind.Struct || typeInfo(Generator[i32]).kind != TypeKind.Struct || typeInfo(AsyncGenerator[i32]).kind != TypeKind.Struct) {
        compileError("coroutine handles must reflect as structs");
    }
    if (typeInfo(typeof(wrappedAsync)).funcRet.value() != StdTask[i32] || typeInfo(typeof(wrappedGen)).funcRet.value() != Generator[i32]) {
        compileError("wrapped coroutine reflection must preserve handle return types");
    }
}

public comptime func runSfinaeNm() -> i32 {
    const nm = NonMovable(3);
    return selectPath(nm);
}

public comptime const SFINAE_NM: i32 = runSfinaeNm();
)ink");
        ASSERT_TRUE(GoodOut.Succeeded) << formatOutcomes(GoodOut);
        EXPECT_EQ(readComptimeI64(*GoodOut.Snapshot, "coro_app", "SFINAE_NM"), 2);

        // Negative 1: illegal generator element (&i32, void, NonMovable) -> SemaInvalidGeneratorType (INK-S0773).
        const auto BadGenRef = CheckCoroApp("from std.iter import Generator;\ngenerator func bad() -> Generator[&i32] {}\n");
        EXPECT_FALSE(BadGenRef.Succeeded);
        EXPECT_TRUE(hasDiag(BadGenRef, core::DiagnosticKind::SemaInvalidGeneratorType)) << formatOutcomes(BadGenRef);

        const auto BadGenVoid = CheckCoroApp("from std.iter import Generator;\ngenerator func bad() -> Generator[void] {}\n");
        EXPECT_FALSE(BadGenVoid.Succeeded);
        EXPECT_TRUE(hasDiag(BadGenVoid, core::DiagnosticKind::SemaInvalidGeneratorType)) << formatOutcomes(BadGenVoid);

        const auto BadGenNM = CheckCoroApp("from std.iter import Generator;\n#[nonmovable, noncopyable] struct NM { var x: i32; }\ngenerator func bad() -> Generator[NM] {}\n");
        EXPECT_FALSE(BadGenNM.Succeeded);
        EXPECT_TRUE(hasDiag(BadGenNM, core::DiagnosticKind::SemaInvalidGeneratorType)) << formatOutcomes(BadGenNM);

        // Negative 2: selected coroutine body hard error (dangling local borrow returned via Task[&i32]).
        const auto BadDangling = CheckCoroApp("from std.task import Task;\nasync func bad() -> Task[&i32] { var x: i32 = 1; return x; }\n");
        EXPECT_FALSE(BadDangling.Succeeded);
        EXPECT_TRUE(hasDiag(BadDangling, core::DiagnosticKind::SemaDanglingDirectBorrow)) << formatOutcomes(BadDangling);

        // Negative 3: actual compile-time invocation of async func / generator func must be rejected (INK-S0905).
        const auto BadComptimeCall = CheckCoroApp(R"ink(
from std.task import Task;
async func makeTask() -> Task[i32] { return 1; }
comptime func badEval() -> i32 {
    _ = makeTask();
    return 0;
}
public comptime const BAD: i32 = badEval();
)ink");
        EXPECT_FALSE(BadComptimeCall.Succeeded);
        EXPECT_TRUE(hasDiag(BadComptimeCall, core::DiagnosticKind::SemaComptimeForbiddenOperation)) << formatOutcomes(BadComptimeCall);
    }
} // namespace ink::toolchain::workspace::test
