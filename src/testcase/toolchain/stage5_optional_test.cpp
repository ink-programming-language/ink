#include "../diagnostic_coverage.h"
#include "ink/core/name/name_pool.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <sstream>
#include <string>

namespace ink::toolchain::workspace::test
{
    namespace
    {
        target::TargetContext makeOptionalTarget()
        {
            target::TargetContextMetadata Meta;
            Meta.AbiEnvironment = "msvc";
            auto Res = target::TargetContext::tryCreate(target::TargetArch::X86_64, target::TargetOS::Windows, target::ByteOrder::LittleEndian, true, std::move(Meta));
            INK_PANIC_IF(!Res.has_value(), "invalid Stage 5.5 target context");
            return std::move(*Res);
        }

        std::string readTextFile(const std::filesystem::path& Path)
        {
            std::ifstream In(Path, std::ios::binary);
            INK_PANIC_IF(!In.is_open(), "failed to open file: " + Path.string());
            std::ostringstream Buffer;
            Buffer << In.rdbuf();
            return Buffer.str();
        }

        std::string formatDiags(const PackageCheckOutcome& Out)
        {
            std::ostringstream Os;
            for (const auto& D : Out.Diagnostics)
            {
                const auto& Meta = core::diagnosticMetadata(D.Kind);
                Os << Meta.Code << ": " << Meta.DefaultMessage;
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

        bool hasDiagnostic(const PackageCheckOutcome& Out, core::DiagnosticKind Kind) noexcept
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

        struct BaseStdPair
        {
                std::shared_ptr<const CheckedPackage> Builtin;
                std::shared_ptr<const CheckedPackage> Core;
        };

        BaseStdPair buildRealBaseStd(const target::TargetContext& Target)
        {
            BaseStdPair Pair;
            const std::filesystem::path StdRoot = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std";

            PackageCheckRequest BuiltinReq;
            BuiltinReq.Node.PackageName = "std.builtin";
            BuiltinReq.Node.PackageRootDir = StdRoot;
            BuiltinReq.Node.BootstrapMode = driver::DriverBootstrapMode::BuildingBuiltin;
            BuiltinReq.Node.SourceFiles = {PackageSourceFile{.PhysicalPath = StdRoot / "builtin.ink", .CanonicalModulePath = "std.builtin", .IsDirectoryMod = false}};
            BuiltinReq.Target = &Target;
            const auto BuiltinOut = WorkspaceChecker::checkPackage(BuiltinReq);
            EXPECT_TRUE(BuiltinOut.Succeeded) << formatDiags(BuiltinOut);
            Pair.Builtin = BuiltinOut.Snapshot;

            PackageCheckRequest CoreReq;
            CoreReq.Node.PackageName = "std.core";
            CoreReq.Node.PackageRootDir = StdRoot / "core";
            CoreReq.Node.BootstrapMode = driver::DriverBootstrapMode::BuildingCore;
            CoreReq.Node.SourceFiles = {
                PackageSourceFile{.PhysicalPath = StdRoot / "core" / "mod.ink", .CanonicalModulePath = "std.core", .IsDirectoryMod = true},
                PackageSourceFile{.PhysicalPath = StdRoot / "core" / "util.ink", .CanonicalModulePath = "std.core.util", .IsDirectoryMod = false},
            };
            CoreReq.PinnedDependencies = {Pair.Builtin};
            CoreReq.DirectDependencyNames = {"std.builtin"};
            CoreReq.EnforceDirectDependencies = true;
            CoreReq.Target = &Target;
            const auto CoreOut = WorkspaceChecker::checkPackage(CoreReq);
            EXPECT_TRUE(CoreOut.Succeeded) << formatDiags(CoreOut);
            Pair.Core = CoreOut.Snapshot;
            return Pair;
        }
    } // namespace

    // Verify Stage 5.5 verbatim check of src/testcase/std/optional.ink against real std.builtin + std.core snapshots (documenting the mem-raii-assign INK-S0820 spec-vs-fixture conflict on line 76 without modifying optional.ink), full comptime assertion execution when line 76 uses move(owner), and inverted compileError (INK-S0970) detection across all 8 assertions.
    TEST(Stage5OptionalTest, OptionalInkVerbatimAndInvertedCompileErrors)
    {
        const auto Target = makeOptionalTarget();
        const auto Std = buildRealBaseStd(Target);
        ASSERT_NE(Std.Builtin, nullptr);
        ASSERT_NE(Std.Core, nullptr);

        const std::filesystem::path OptionalPath = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "testcase" / "std" / "optional.ink";

        // 1) Read and check src/testcase/std/optional.ink verbatim from disk without modification.
        // Per docs/semantic/03-memory-and-ownership.md (#mem-raii-assign), assigning an lvalue of noncopyable type `optional[Resource]`
        // on line 76 (`movedTarget = owner;`) must emit INK-S0820 (SemaNotCopyAssignable), and ZERO other errors may occur.
        PackageCheckRequest VerbatimReq;
        VerbatimReq.Node.PackageName = "opt_verbatim";
        VerbatimReq.Node.PackageRootDir = OptionalPath.parent_path();
        VerbatimReq.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        VerbatimReq.Node.SourceFiles = {PackageSourceFile{.PhysicalPath = OptionalPath, .CanonicalModulePath = "opt_verbatim", .IsDirectoryMod = false}};
        VerbatimReq.PinnedDependencies = {Std.Builtin, Std.Core};
        VerbatimReq.DirectDependencyNames = {"std.builtin", "std.core"};
        VerbatimReq.EnforceDirectDependencies = true;
        VerbatimReq.Target = &Target;
        const auto VerbatimOut = WorkspaceChecker::checkPackage(VerbatimReq);
        EXPECT_FALSE(VerbatimOut.Succeeded);
        EXPECT_EQ(VerbatimOut.Snapshot, nullptr);
        std::size_t HardErrors = 0U;
        for (const auto& D : VerbatimOut.Diagnostics)
        {
            if (core::diagnosticMetadata(D.Kind).DefaultSeverity == core::DiagnosticSeverity::Error)
            {
                ++HardErrors;
            }
        }
        EXPECT_EQ(HardErrors, 1U) << formatDiags(VerbatimOut);
        EXPECT_TRUE(hasDiagnostic(VerbatimOut, core::DiagnosticKind::SemaNotCopyAssignable)) << formatDiags(VerbatimOut);

        // 2) Confirm replacing only line 76 with `movedTarget = move(owner);` emits INK-S0823 (per mem-copy-protocol,
        // Resource declares custom __deinit__ without __move_assign__, so optional[Resource] has no __move_assign__).
        const std::string OriginalText = readTextFile(OptionalPath);
        const std::string MoveAssignPat = "movedTarget = owner;";
        const auto MoveAssignPos = OriginalText.find(MoveAssignPat);
        ASSERT_NE(MoveAssignPos, std::string::npos);
        {
            std::string MoveAssignOnlyText = OriginalText;
            MoveAssignOnlyText.replace(MoveAssignPos, MoveAssignPat.size(), "movedTarget = move(owner);");
            PackageCheckRequest MaReq;
            MaReq.Node.PackageName = "opt_move_assign_check";
            MaReq.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            MaReq.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "opt_move_assign_check", .IsDirectoryMod = false, .InMemoryContent = std::move(MoveAssignOnlyText)}};
            MaReq.PinnedDependencies = {Std.Builtin, Std.Core};
            MaReq.DirectDependencyNames = {"std.builtin", "std.core"};
            MaReq.EnforceDirectDependencies = true;
            MaReq.Target = &Target;
            const auto MaOut = WorkspaceChecker::checkPackage(MaReq);
            EXPECT_FALSE(MaOut.Succeeded);
            EXPECT_EQ(MaOut.Snapshot, nullptr);
            EXPECT_TRUE(hasDiagnostic(MaOut, core::DiagnosticKind::SemaNotMoveAssignable)) << formatDiags(MaOut);
        }

        // 3) Execute the complete declaration-level comptime block in an isolated in-memory copy using delayed first-init
        // (`var movedTarget: optional[Resource]; movedTarget = move(owner);`), verifying every assertion & drop count (drops==1, drops==2, calls==0).
        const std::string InitAndAssignPat = "var movedTarget = optional[Resource]();\n        movedTarget = owner;";
        const auto InitAndAssignPos = OriginalText.find(InitAndAssignPat);
        ASSERT_NE(InitAndAssignPos, std::string::npos);
        std::string RunnableText = OriginalText;
        RunnableText.replace(InitAndAssignPos, InitAndAssignPat.size(), "var movedTarget: optional[Resource];\n        movedTarget = move(owner);");

        PackageCheckRequest RunReq;
        RunReq.Node.PackageName = "opt_runnable";
        RunReq.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        RunReq.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "opt_runnable", .IsDirectoryMod = false, .InMemoryContent = RunnableText}};
        RunReq.PinnedDependencies = {Std.Builtin, Std.Core};
        RunReq.DirectDependencyNames = {"std.builtin", "std.core"};
        RunReq.EnforceDirectDependencies = true;
        RunReq.Target = &Target;
        const auto RunOut = WorkspaceChecker::checkPackage(RunReq);
        ASSERT_TRUE(RunOut.Succeeded) << formatDiags(RunOut);
        ASSERT_NE(RunOut.Snapshot, nullptr);

        // 4) Invert key assertions in isolated in-memory copies to prove every comptime assertion genuinely executed.
        struct InversionCase
        {
                std::string_view Label;
                std::string_view Find;
                std::string_view Replace;
        };
        const InversionCase Inversions[] = {
            {"empty vs stored nullptr", "present.value() != nullptr", "present.value() == nullptr"},
            {"nested optional state", "!nested.hasValue() || nested.value().hasValue()", "nested.hasValue()"},
            {"optional[type] survival", "snapshot.value() != i32", "snapshot.value() == i32"},
            {"take transfers ownership (drops==1)", "drops != 1", "drops == 1"},
            {"exit destroys remaining resource (drops==2)", "drops != 2", "drops == 2"},
            {"Pinned emplace(42)", "pinned.value().id != 42", "pinned.value().id == 42"},
            {"CopyOnlyPinned copy(99)", "copiedOpt.value().id != 99", "copiedOpt.value().id == 99"},
            {"null callback short-circuit (calls==0)", "calls != 0", "calls == 0"},
        };

        for (const auto& Inv : Inversions)
        {
            SCOPED_TRACE(std::string(Inv.Label));
            std::string Mutated = RunnableText;
            const auto Pos = Mutated.find(Inv.Find);
            ASSERT_NE(Pos, std::string::npos) << "pattern not found in optional.ink: " << Inv.Find;
            Mutated.replace(Pos, Inv.Find.size(), Inv.Replace);

            PackageCheckRequest MutReq;
            MutReq.Node.PackageName = "opt_inverted";
            MutReq.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            MutReq.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "opt_inverted", .IsDirectoryMod = false, .InMemoryContent = std::move(Mutated)}};
            MutReq.PinnedDependencies = {Std.Builtin, Std.Core};
            MutReq.DirectDependencyNames = {"std.builtin", "std.core"};
            MutReq.EnforceDirectDependencies = true;
            MutReq.Target = &Target;
            const auto MutOut = WorkspaceChecker::checkPackage(MutReq);
            EXPECT_FALSE(MutOut.Succeeded) << "inverted assertion unexpectedly passed: " << Inv.Label;
            EXPECT_EQ(MutOut.Snapshot, nullptr);
            EXPECT_TRUE(hasDiagnostic(MutOut, core::DiagnosticKind::SemaUserCompileError)) << formatDiags(MutOut);
        }
    }

    // Verify Stage 5.5 full 4-way empty/engaged copy and move assignment matrix, capability restrictions, drop ordering, and live-payload pointer stability distinguishing assignment from emplace.
    TEST(Stage5OptionalTest, OptionalAssignmentMatrixCapabilitiesAndPointerStability)
    {
        const auto Target = makeOptionalTarget();
        const auto Std = buildRealBaseStd(Target);
        ASSERT_NE(Std.Builtin, nullptr);
        ASSERT_NE(Std.Core, nullptr);

        PackageCheckRequest Req;
        Req.Node.PackageName = "opt_matrix";
        Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        Req.Node.SourceFiles = {PackageSourceFile{.CanonicalModulePath = "opt_matrix", .IsDirectoryMod = false, .InMemoryContent = R"ink(
#[noncopyable]
public struct MoveTrack {
    public var id: i32;
    var drops: *i32;

    public func __construct__(&self, id: i32, drops: *i32) -> void {
        self.id = id;
        self.drops = drops;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        self.id = other.id;
        swap(self.drops, other.drops);
    }

    func __deinit__(&self) -> void {
        *self.drops += 1;
    }
}

#[nonmovable, noncopyable]
public struct Pinned { public var v: i32; }

#[nonmovable]
public struct CopyOnlyPinned {
    public var v: i32;
    public func __copy__(&const self) -> Self { return CopyOnlyPinned(self.v); }
}

comptime {
    // Capability traits per docs/std/optional.md.
    if (!isCopyConstructible(optional[i32]) || !isCopyAssignable(optional[i32]) || !isMovable(optional[i32]) || !isMoveAssignable(optional[i32])) {
        compileError("optional[i32] must support all copy and move protocols");
    }
    if (isCopyConstructible(optional[MoveTrack]) || isCopyAssignable(optional[MoveTrack]) || !isMovable(optional[MoveTrack]) || !isMoveAssignable(optional[MoveTrack])) {
        compileError("optional[MoveTrack] must be move-only and move-assignable");
    }
    if (isMovable(optional[Pinned]) || isCopyConstructible(optional[Pinned]) || isCopyAssignable(optional[Pinned]) || isMoveAssignable(optional[Pinned])) {
        compileError("optional[Pinned] must be nonmovable and noncopyable");
    }
    if (isMovable(optional[CopyOnlyPinned]) || !isCopyConstructible(optional[CopyOnlyPinned]) || isMoveAssignable(optional[CopyOnlyPinned])) {
        compileError("optional[CopyOnlyPinned] must be nonmovable copy-constructible");
    }

    // 4-way copy assignment matrix + engaged<-engaged pointer stability.
    var cDst = optional[i32]();
    var cSrc = optional[i32]();
    cDst = cSrc;
    if (cDst.hasValue()) { compileError("copy empty <- empty must stay empty"); }
    _ = cSrc.emplace(cast[i32](11));
    cDst = cSrc;
    if (!cDst.hasValue() || cDst.value() != 11) { compileError("copy empty <- engaged failed"); }
    const cPtr = cDst.asPtr();
    _ = cSrc.emplace(cast[i32](22));
    cDst = cSrc;
    if (!cDst.hasValue() || cDst.value() != 22 || *cPtr != 22) {
        compileError("copy engaged <- engaged must preserve live payload address and update in place");
    }
    cSrc.reset();
    cDst = cSrc;
    if (cDst.hasValue() || cDst.asPtr() != nullptr) { compileError("copy engaged <- empty must reset destination"); }

    // 4-way move assignment matrix + drop counts + live-payload pointer stability vs emplace replacement.
    var drops: i32 = 0;
    {
        var mDst = optional[MoveTrack]();
        var mSrc = optional[MoveTrack]();

        // 1) empty <- empty
        mDst = move(mSrc);
        if (mDst.hasValue() || drops != 0) { compileError("move empty <- empty failed"); }

        // 2) empty <- engaged
        mSrc = optional[MoveTrack]();
        _ = mSrc.emplace(cast[i32](10), &drops);
        mDst = move(mSrc);
        if (!mDst.hasValue() || mDst.value().id != 10 || drops != 0) {
            compileError("move empty <- engaged failed");
        }

        // 3) engaged <- engaged: updates live destination payload in place (pointer stays valid & observes 20; moved-from temp dropped once -> drops==1).
        const mPtr = mDst.asPtr();
        mSrc = optional[MoveTrack]();
        _ = mSrc.emplace(cast[i32](20), &drops);
        mDst = move(mSrc);
        if (!mDst.hasValue() || mDst.value().id != 20 || mPtr->id != 20 || drops != 1) {
            compileError("move engaged <- engaged must preserve payload lifetime and update through original pointer");
        }

        // emplace destroys existing payload first (drops==2) and reconstructs a new lifetime.
        _ = mDst.emplace(cast[i32](30), &drops);
        if (!mDst.hasValue() || mDst.value().id != 30 || drops != 2) {
            compileError("emplace on engaged optional must drop previous payload before reconstructing");
        }

        // 4) engaged <- empty: resets destination (drops==3).
        mSrc = optional[MoveTrack]();
        mDst = move(mSrc);
        if (mDst.hasValue() || drops != 3) { compileError("move engaged <- empty must drop destination"); }
    }
    if (drops != 3) { compileError("final drop count mismatch"); }
}
)ink"}};
        Req.PinnedDependencies = {Std.Builtin, Std.Core};
        Req.DirectDependencyNames = {"std.builtin", "std.core"};
        Req.EnforceDirectDependencies = true;
        Req.Target = &Target;
        const auto Out = WorkspaceChecker::checkPackage(Req);
        ASSERT_TRUE(Out.Succeeded) << formatDiags(Out);
    }

    // Verify Stage 5.5 exportable runtime counterpart src/testcase/std/optional_runtime.ink seals cleanly with C ABI exports against real std.builtin + std.core snapshots for Stage 6.6 handoff.
    TEST(Stage5OptionalTest, OptionalRuntimeCounterpartSealsWithCExports)
    {
        const auto Target = makeOptionalTarget();
        const auto Std = buildRealBaseStd(Target);
        ASSERT_NE(Std.Builtin, nullptr);
        ASSERT_NE(Std.Core, nullptr);

        const std::filesystem::path RuntimePath = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "testcase" / "std" / "optional_runtime.ink";

        PackageCheckRequest Req;
        Req.Node.PackageName = "optional_runtime";
        Req.Node.PackageRootDir = RuntimePath.parent_path();
        Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        Req.Node.SourceFiles = {PackageSourceFile{.PhysicalPath = RuntimePath, .CanonicalModulePath = "optional_runtime", .IsDirectoryMod = false}};
        Req.PinnedDependencies = {Std.Builtin, Std.Core};
        Req.DirectDependencyNames = {"std.builtin", "std.core"};
        Req.EnforceDirectDependencies = true;
        Req.Target = &Target;
        const auto Out = WorkspaceChecker::checkPackage(Req);
        ASSERT_TRUE(Out.Succeeded) << formatDiags(Out);
        ASSERT_NE(Out.Snapshot, nullptr);

        const hir::HirModule* HirMod = Out.Snapshot->findHirModule("optional_runtime");
        ASSERT_NE(HirMod, nullptr);

        const std::string_view ExpectedExports[] = {
            "ink_opt_empty_vs_null_ptr",
            "ink_opt_copy_assign_matrix",
            "ink_opt_move_assign_matrix",
            "ink_opt_resource_lifecycle",
            "ink_opt_pinned_and_copy_only",
            "ink_opt_null_callback_short_circuit",
        };
        for (const std::string_view ExportName : ExpectedExports)
        {
            bool Found = false;
            for (const auto* Fn : HirMod->functions())
            {
                const auto* Hdr = Out.Snapshot->session().findLoadedDeclHeader(Fn->OwnerDef);
                if (Hdr != nullptr && core::NamePool::instance().text(Hdr->Name) == ExportName)
                {
                    EXPECT_EQ(Fn->Signature.Abi, hir::AbiKind::C) << ExportName;
                    Found = true;
                    break;
                }
            }
            EXPECT_TRUE(Found) << "missing exported HIR function: " << ExportName;
        }
    }
} // namespace ink::toolchain::workspace::test
