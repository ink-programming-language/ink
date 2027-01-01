#pragma once

#include "../diagnostic_coverage.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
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
    inline target::TargetContext makeStage5Target()
    {
        target::TargetContextMetadata Meta;
        Meta.AbiEnvironment = "msvc";
        auto Res = target::TargetContext::tryCreate(target::TargetArch::X86_64, target::TargetOS::Windows, target::ByteOrder::LittleEndian, true, std::move(Meta));
        INK_PANIC_IF(!Res.has_value(), "invalid Stage 5 target context");
        return std::move(*Res);
    }

    inline std::filesystem::path repoStdPath(std::string_view RelPath)
    {
        return std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std" / RelPath;
    }

    inline PackageCheckOutcome checkSourcePackage(const PackageCheckRequest& Request)
    {
        auto Result = WorkspaceChecker::checkPackage(Request);
        if (Result.Snapshot && !Request.Node.SourceFiles.empty())
        {
            ink::test::detail::recordLayer("source");
        }
        return Result;
    }

    inline std::string formatOutcomes(const PackageCheckOutcome& Out)
    {
        std::ostringstream Os;
        for (const auto& D : Out.Diagnostics)
        {
            Os << D.code() << " " << core::formatDiagnosticMessage(D).Message;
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

    inline bool hasDiag(const PackageCheckOutcome& Out, core::DiagnosticKind Kind) noexcept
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

    inline void expectLibraryWarnings(const PackageCheckOutcome& Out, std::size_t Moves, std::size_t Unused = 0U)
    {
        std::size_t MoveCount = 0;
        std::size_t UnusedCount = 0;
        for (const auto& Diag : Out.Diagnostics)
        {
            EXPECT_EQ(Diag.effectiveSeverity(), core::DiagnosticSeverity::Warning);
            ASSERT_TRUE(Diag.Source.valid());
            ASSERT_NE(Out.DiagnosticSources, nullptr);
            const auto Source = Out.DiagnosticSources->findSource(Diag.Source);
            ASSERT_TRUE(Source);
            const auto Text = core::sourceTextInRange(Source->text(), Diag.Span);
            if (Diag.Kind == core::DiagnosticKind::SemaWarnManualMove)
            {
                EXPECT_NE(Text.find("slot"), std::string_view::npos) << Text;
                EXPECT_TRUE(core::formatDiagnosticMessage(Diag).Message.contains("OptionalStorage["));
            }
            else
            {
                EXPECT_TRUE(Text.contains("resource") || Text.contains("copyOnly")) << Text;
            }
            MoveCount += Diag.Kind == core::DiagnosticKind::SemaWarnManualMove;
            UnusedCount += Diag.Kind == core::DiagnosticKind::SemaWarnUnusedVariable;
        }
        EXPECT_EQ(MoveCount, Moves) << formatOutcomes(Out);
        EXPECT_EQ(UnusedCount, Unused) << formatOutcomes(Out);
        EXPECT_EQ(Out.Diagnostics.size(), Moves + Unused) << formatOutcomes(Out);
    }

    struct RealStdSnapshots
    {
            std::shared_ptr<const CheckedPackage> Builtin;
            std::shared_ptr<const CheckedPackage> Core;
            std::shared_ptr<const CheckedPackage> Task;
            std::shared_ptr<const CheckedPackage> Iter;
            std::vector<std::shared_ptr<const CheckedPackage>> TaskAndIterDeps;
    };

    // Check std.builtin -> std.core -> std.task -> std.iter in four separate independent SemaSessions.
    inline RealStdSnapshots buildRealStdSnapshots(const target::TargetContext& Target, bool WithTaskAndIter = false)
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
        expectLibraryWarnings(BuiltinOut, 0U);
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
        expectLibraryWarnings(CoreOut, 0U);
        Snaps.Core = CoreOut.Snapshot;
        if (!Snaps.Core || !WithTaskAndIter)
        {
            return Snaps;
        }

        const auto CheckStdPkg = [&](std::string Name, std::filesystem::path RootDir, std::vector<PackageSourceFile> Sources, std::vector<std::shared_ptr<const CheckedPackage>> Pinned, std::vector<std::string> DirectNames, driver::DriverBootstrapMode Mode = driver::DriverBootstrapMode::Normal) -> std::shared_ptr<const CheckedPackage>
        {
            PackageCheckRequest Req;
            Req.AuthorizedStdPackage = Name;
            Req.Node.PackageName = std::move(Name);
            Req.Node.PackageRootDir = std::move(RootDir);
            Req.Node.BootstrapMode = Mode;
            Req.Node.SourceFiles = std::move(Sources);
            Req.PinnedDependencies = std::move(Pinned);
            Req.DirectDependencyNames = std::move(DirectNames);
            Req.EnforceDirectDependencies = true;
            Req.Target = &Target;
            const auto Out = WorkspaceChecker::checkPackage(Req);
            EXPECT_TRUE(Out.Succeeded) << formatOutcomes(Out);
            expectLibraryWarnings(Out, 0U);
            return Out.Snapshot;
        };

        const auto AtomicSnap = CheckStdPkg("std.atomic", repoStdPath("atomic"), {PackageSourceFile{.PhysicalPath = repoStdPath("atomic/mod.ink"), .CanonicalModulePath = "std.atomic", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core}, {"std.builtin", "std.core"});
        const auto PlatformSnap = CheckStdPkg("std.platform", repoStdPath("platform"), {PackageSourceFile{.PhysicalPath = repoStdPath("platform/mod.ink"), .CanonicalModulePath = "std.platform", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core}, {"std.builtin", "std.core"});
        const auto DebugSnap = CheckStdPkg("std.debug", repoStdPath("debug"), {PackageSourceFile{.PhysicalPath = repoStdPath("debug/mod.ink"), .CanonicalModulePath = "std.debug", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core}, {"std.builtin", "std.core"});
        if (!AtomicSnap || !PlatformSnap || !DebugSnap)
        {
            return Snaps;
        }
        const auto HashSnap = CheckStdPkg("std.hash", repoStdPath("hash"), {PackageSourceFile{.PhysicalPath = repoStdPath("hash/mod.ink"), .CanonicalModulePath = "std.hash", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core, AtomicSnap}, {"std.builtin", "std.core", "std.atomic"});
        const auto AlgoSnap = CheckStdPkg("std.algo", repoStdPath("algo"), {PackageSourceFile{.PhysicalPath = repoStdPath("algo/mod.ink"), .CanonicalModulePath = "std.algo", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core}, {"std.builtin", "std.core"});
        if (!HashSnap || !AlgoSnap)
        {
            return Snaps;
        }
        const auto CollectionsSnap = CheckStdPkg("std.collections", repoStdPath("collections"), {PackageSourceFile{.PhysicalPath = repoStdPath("collections/mod.ink"), .CanonicalModulePath = "std.collections", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core, AtomicSnap, HashSnap, AlgoSnap}, {"std.builtin", "std.core", "std.hash", "std.algo"});
        const auto MemorySnap = CheckStdPkg("std.memory", repoStdPath("memory"), {PackageSourceFile{.PhysicalPath = repoStdPath("memory/mod.ink"), .CanonicalModulePath = "std.memory", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core, AtomicSnap, DebugSnap}, {"std.builtin", "std.core", "std.atomic", "std.debug"});
        if (!CollectionsSnap || !MemorySnap)
        {
            return Snaps;
        }
        const auto UnicodeSnap = CheckStdPkg("std.unicode", repoStdPath("unicode"), {PackageSourceFile{.PhysicalPath = repoStdPath("unicode/mod.ink"), .CanonicalModulePath = "std.unicode", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core, AtomicSnap, HashSnap, AlgoSnap, CollectionsSnap}, {"std.builtin", "std.core", "std.collections"});
        if (!UnicodeSnap)
        {
            return Snaps;
        }
        const auto FmtSnap = CheckStdPkg("std.fmt", repoStdPath("fmt"), {PackageSourceFile{.PhysicalPath = repoStdPath("fmt/mod.ink"), .CanonicalModulePath = "std.fmt", .IsDirectoryMod = true}, PackageSourceFile{.PhysicalPath = repoStdPath("fmt/strconv.ink"), .CanonicalModulePath = "std.fmt.strconv", .IsDirectoryMod = false}}, {Snaps.Builtin, Snaps.Core, AtomicSnap, HashSnap, AlgoSnap, CollectionsSnap, UnicodeSnap}, {"std.builtin", "std.core", "std.collections", "std.unicode"});
        if (!FmtSnap)
        {
            return Snaps;
        }
        const auto IoSnap = CheckStdPkg("std.io", repoStdPath("io"), {PackageSourceFile{.PhysicalPath = repoStdPath("io/mod.ink"), .CanonicalModulePath = "std.io", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core, AtomicSnap, HashSnap, AlgoSnap, CollectionsSnap, UnicodeSnap, FmtSnap}, {"std.builtin", "std.core", "std.collections", "std.fmt"});
        const auto TimeSnap = CheckStdPkg("std.time", repoStdPath("time"), {PackageSourceFile{.PhysicalPath = repoStdPath("time/mod.ink"), .CanonicalModulePath = "std.time", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core, AtomicSnap, HashSnap, AlgoSnap, CollectionsSnap, UnicodeSnap, FmtSnap}, {"std.builtin", "std.core", "std.fmt"});
        if (!IoSnap || !TimeSnap)
        {
            return Snaps;
        }
        const auto ConcurrencySnap = CheckStdPkg("std.concurrency", repoStdPath("concurrency"), {PackageSourceFile{.PhysicalPath = repoStdPath("concurrency/mod.ink"), .CanonicalModulePath = "std.concurrency", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core, AtomicSnap, PlatformSnap, DebugSnap, HashSnap, AlgoSnap, CollectionsSnap, MemorySnap, UnicodeSnap, FmtSnap, IoSnap, TimeSnap}, {"std.builtin", "std.core", "std.atomic", "std.platform", "std.debug", "std.collections", "std.memory", "std.time", "std.io"});
        if (!ConcurrencySnap)
        {
            return Snaps;
        }
        Snaps.Task = CheckStdPkg("std.task", repoStdPath("task"), {PackageSourceFile{.PhysicalPath = repoStdPath("task/mod.ink"), .CanonicalModulePath = "std.task", .IsDirectoryMod = true}, PackageSourceFile{.PhysicalPath = repoStdPath("task/sync.ink"), .CanonicalModulePath = "std.task.sync", .IsDirectoryMod = false}, PackageSourceFile{.PhysicalPath = repoStdPath("task/channel.ink"), .CanonicalModulePath = "std.task.channel", .IsDirectoryMod = false}}, {Snaps.Builtin, Snaps.Core, AtomicSnap, PlatformSnap, DebugSnap, HashSnap, AlgoSnap, CollectionsSnap, MemorySnap, UnicodeSnap, FmtSnap, IoSnap, TimeSnap, ConcurrencySnap}, {"std.builtin", "std.core", "std.atomic", "std.platform", "std.collections", "std.memory", "std.time", "std.concurrency"});
        if (!Snaps.Task)
        {
            return Snaps;
        }
        Snaps.Iter = CheckStdPkg("std.iter", repoStdPath("iter"), {PackageSourceFile{.PhysicalPath = repoStdPath("iter/mod.ink"), .CanonicalModulePath = "std.iter", .IsDirectoryMod = true}}, {Snaps.Builtin, Snaps.Core, AtomicSnap, PlatformSnap, DebugSnap, HashSnap, AlgoSnap, CollectionsSnap, MemorySnap, UnicodeSnap, FmtSnap, IoSnap, TimeSnap, ConcurrencySnap, Snaps.Task}, {"std.builtin", "std.core", "std.collections", "std.memory", "std.task"});
        if (!Snaps.Iter)
        {
            return Snaps;
        }
        Snaps.TaskAndIterDeps = {Snaps.Builtin, Snaps.Core, AtomicSnap, PlatformSnap, DebugSnap, HashSnap, AlgoSnap, CollectionsSnap, MemorySnap, UnicodeSnap, FmtSnap, IoSnap, TimeSnap, ConcurrencySnap, Snaps.Task, Snaps.Iter};
        return Snaps;
    }
} // namespace ink::toolchain::workspace::test
