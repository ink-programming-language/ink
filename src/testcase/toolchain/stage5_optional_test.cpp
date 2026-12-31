#include "stage5_workspace_helpers.h"

namespace ink::toolchain::workspace::test
{
    namespace
    {
        std::string readTextFile(const std::filesystem::path& Path)
        {
            std::ifstream In(Path, std::ios::binary);
            INK_PANIC_IF(!In.is_open(), "failed to open file: " + Path.string());
            std::ostringstream Buffer;
            Buffer << In.rdbuf();
            return Buffer.str();
        }

    } // namespace

    // Run the on-disk program unmodified, then prove the eight assertions and both assignment restrictions independently.
    TEST(Stage5OptionalTest, OptionalInkVerbatimAndInvertedCompileErrors)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
        ASSERT_NE(Std.Builtin, nullptr);
        ASSERT_NE(Std.Core, nullptr);

        const std::filesystem::path OptionalPath = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "testcase" / "std" / "optional.ink";

        PackageCheckRequest VerbatimReq;
        VerbatimReq.Node.PackageName = "opt_verbatim";
        VerbatimReq.Node.PackageRootDir = OptionalPath.parent_path();
        VerbatimReq.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
        VerbatimReq.Node.SourceFiles = {PackageSourceFile{.PhysicalPath = OptionalPath, .CanonicalModulePath = "opt_verbatim", .IsDirectoryMod = false}};
        VerbatimReq.PinnedDependencies = {Std.Builtin, Std.Core};
        VerbatimReq.DirectDependencyNames = {"std.builtin", "std.core"};
        VerbatimReq.EnforceDirectDependencies = true;
        VerbatimReq.Target = &Target;
        const auto VerbatimOut = checkSourcePackage(VerbatimReq);
        ASSERT_TRUE(VerbatimOut.Succeeded) << formatOutcomes(VerbatimOut);
        ASSERT_NE(VerbatimOut.Snapshot, nullptr);
        expectLibraryWarnings(VerbatimOut, 0U, 2U);

        // std.builtin's optional.take() allows its own internal manual move, so denying manual_move succeeds cleanly on unmodified optional.ink.
        auto StrictManualMove = VerbatimReq;
        StrictManualMove.LintOverrides = {{"manual_move", core::LintOverrideLevel::Deny}};
        const auto AllowedManualMove = checkSourcePackage(StrictManualMove);
        ASSERT_TRUE(AllowedManualMove.Succeeded) << formatOutcomes(AllowedManualMove);

        // User-level manual move of a dereferenced Resource pointer without #[allow(manual_move)] still triggers INK-S9019 (and fails under -D manual_move).
        {
            const std::string BaseText = readTextFile(OptionalPath);
            std::string ManualMoveText = BaseText;
            ManualMoveText += "\nfunc manualMoveTrigger(p: *Resource, drops: *i32) -> void {\n"
                              "    const stolen = move(*p);\n"
                              "    new[p] Resource(drops);\n"
                              "    _ = move(stolen);\n"
                              "}\n";
            auto ManualReq = StrictManualMove;
            ManualReq.Node.SourceFiles.front().InMemoryContent = std::move(ManualMoveText);
            const auto ManualRes = checkSourcePackage(ManualReq);
            EXPECT_FALSE(ManualRes.Succeeded);
            EXPECT_TRUE(hasDiag(ManualRes, core::DiagnosticKind::SemaWarnManualMove)) << formatOutcomes(ManualRes);
        }

        // Denying unused_variable still upgrades the two user unused-variable warnings in optional.ink into errors.
        auto Strict = VerbatimReq;
        Strict.LintOverrides = {{"unused_variable", core::LintOverrideLevel::Deny}};
        const auto Rejected = checkSourcePackage(Strict);
        ASSERT_FALSE(Rejected.Succeeded);
        EXPECT_EQ(Rejected.Snapshot, nullptr);
        EXPECT_TRUE(hasDiag(Rejected, core::DiagnosticKind::SemaWarnUnusedVariable)) << formatOutcomes(Rejected);
        for (const auto& Diag : Rejected.Diagnostics)
        {
            if (Diag.Kind == core::DiagnosticKind::SemaWarnUnusedVariable)
            {
                EXPECT_EQ(Diag.effectiveSeverity(), core::DiagnosticSeverity::Error);
            }
        }

        const std::string RunnableText = readTextFile(OptionalPath);
        const auto CheckVariant = [&](std::string Text, core::DiagnosticKind Expected, std::size_t CallOffset = std::string::npos)
        {
            auto Req = VerbatimReq;
            Req.Node.SourceFiles.front().InMemoryContent = std::move(Text);
            const auto Result = checkSourcePackage(Req);
            EXPECT_FALSE(Result.Succeeded);
            EXPECT_EQ(Result.Snapshot, nullptr);
            EXPECT_TRUE(hasDiag(Result, Expected)) << formatOutcomes(Result);
            std::size_t HardErrors = 0U;
            for (const auto& D : Result.Diagnostics)
            {
                HardErrors += D.effectiveSeverity() == core::DiagnosticSeverity::Error;
                if (D.Kind == Expected && CallOffset != std::string::npos)
                {
                    ASSERT_NE(Result.DiagnosticSources, nullptr);
                    const auto Source = Result.DiagnosticSources->findSource(D.Source);
                    ASSERT_TRUE(Source);
                    const auto EndOfCall = Source->text().find(';', CallOffset);
                    ASSERT_NE(EndOfCall, std::string::npos);
                    EXPECT_GE(D.Span.getBegin().getByteOffset(), CallOffset);
                    EXPECT_LT(D.Span.getBegin().getByteOffset(), EndOfCall);
                }
            }
            EXPECT_EQ(HardErrors, 1U) << formatOutcomes(Result);
        };

        // An empty optional is already alive. Assignment requires the corresponding assignment protocol on Resource.
        constexpr std::string_view Declaration = "var movedTarget: optional[Resource];";
        constexpr std::string_view Transfer = "movedTarget = move(owner);";
        const auto Init = RunnableText.find(Declaration);
        ASSERT_NE(Init, std::string::npos);
        ASSERT_EQ(RunnableText.rfind(Declaration), Init);
        std::string Assigned = RunnableText;
        Assigned.replace(Init, Declaration.size(), "var movedTarget = optional[Resource]();");
        CheckVariant(Assigned, core::DiagnosticKind::SemaNotMoveAssignable);
        const auto Move = Assigned.find(Transfer);
        ASSERT_NE(Move, std::string::npos);
        ASSERT_EQ(Assigned.rfind(Transfer), Move);
        Assigned.replace(Move, Transfer.size(), "movedTarget = owner;");
        CheckVariant(std::move(Assigned), core::DiagnosticKind::SemaNotCopyAssignable);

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

        for (const bool UseCRLF : {false, true})
        {
            SCOPED_TRACE(UseCRLF ? "CRLF" : "LF");
            std::string Source;
            for (const char Ch : RunnableText)
            {
                if (Ch == '\r')
                {
                    continue;
                }
                if (Ch == '\n' && UseCRLF)
                {
                    Source.push_back('\r');
                }
                Source.push_back(Ch);
            }
            for (const auto& Inv : Inversions)
            {
                SCOPED_TRACE(std::string(Inv.Label));
                std::string Mutated = Source;
                const auto Pos = Mutated.find(Inv.Find);
                ASSERT_NE(Pos, std::string::npos);
                ASSERT_EQ(Mutated.rfind(Inv.Find), Pos);
                Mutated.replace(Pos, Inv.Find.size(), Inv.Replace);
                const auto Call = Mutated.find("compileError(", Pos);
                ASSERT_NE(Call, std::string::npos);
                CheckVariant(std::move(Mutated), core::DiagnosticKind::SemaUserCompileError, Call);
            }
        }
    }

    // Verify Stage 5.5 full 4-way empty/engaged copy and move assignment matrix, capability restrictions, drop ordering, and live-payload pointer stability distinguishing assignment from emplace.
    TEST(Stage5OptionalTest, OptionalAssignmentMatrixCapabilitiesAndPointerStability)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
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
    if (!hasEq(RuntimeTypeInfo)) { compileError("runtime type handles must support equality"); }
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
        const auto Out = checkSourcePackage(Req);
        ASSERT_TRUE(Out.Succeeded) << formatOutcomes(Out);
    }

    // Verify Stage 5.5 exportable runtime counterpart src/testcase/std/optional_runtime.ink seals cleanly with C ABI exports against real std.builtin + std.core snapshots for Stage 6.6 handoff.
    TEST(Stage5OptionalTest, OptionalRuntimeCounterpartSealsWithCExports)
    {
        const auto Target = makeStage5Target();
        const auto Std = buildRealStdSnapshots(Target);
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
        const auto Out = checkSourcePackage(Req);
        ASSERT_TRUE(Out.Succeeded) << formatOutcomes(Out);
        ASSERT_NE(Out.Snapshot, nullptr);

        expectLibraryWarnings(Out, 0U);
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
                    const auto* Attrs = Out.Snapshot->session().findDecodedHeaderAttrs(Fn->OwnerDef);
                    ASSERT_NE(Attrs, nullptr) << ExportName;
                    EXPECT_TRUE(Attrs->IsLinkExport) << ExportName;
                    EXPECT_EQ(Attrs->ExplicitLinkSymbol.value_or(std::string(ExportName)), ExportName);
                    EXPECT_EQ(Fn->Signature.Abi, hir::AbiKind::C) << ExportName;
                    Found = true;
                    break;
                }
            }
            EXPECT_TRUE(Found) << "missing exported HIR function: " << ExportName;
        }
    }
} // namespace ink::toolchain::workspace::test
