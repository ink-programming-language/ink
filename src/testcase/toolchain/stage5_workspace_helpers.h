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
        expectLibraryWarnings(BuiltinOut, 6U);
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
        // Core instantiates optional[char], optional[CString] and the byte-slice iterator's optional[u8].
        expectLibraryWarnings(CoreOut, 3U);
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
        expectLibraryWarnings(TaskOut, 0U);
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
        expectLibraryWarnings(IterOut, 0U);
        Snaps.Iter = IterOut.Snapshot;
        return Snaps;
    }
} // namespace ink::toolchain::workspace::test
