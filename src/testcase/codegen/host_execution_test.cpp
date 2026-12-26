#include "codegen_test_helpers.h"
#include "../sema/builtin_fixture.h"

#include <array>

namespace ink::codegen::test
{
    namespace
    {
        ::testing::AssertionResult buildManualSubAndEmitObj(bool MutateToAdd, CodeGenOptLevel OptLevel, const std::filesystem::path& OutObj, DiffOperation& Operation, bool WithStatementExpressions = false)
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
            frontend::FrontendContext Frontend(Sources, Diagnostics);
            const auto HostSpec = toolchain::driver::TargetSpecResolver::resolve(toolchain::driver::TargetSpecInput{});
            if (!HostSpec.has_value())
            {
                return ::testing::AssertionFailure() << "failed to resolve host target spec";
            }
            sema::SemaContext Context(Frontend, core::SemaConfigLimits{});
            sema::SemaSessionOptions Opts;
            Opts.CurrentPackageName = "manual";
            sema::SemaSession Session(Context, HostSpec->Target, std::move(Opts));

            const auto SrcId = Sources.tryAddSource("manual.ink", "");
            if (!SrcId.has_value())
            {
                return ::testing::AssertionFailure() << "failed to register manual source";
            }
            const auto ModId = Session.registerSourceModule("manual", "manual", "manual.ink", false, *SrcId, nullptr);
            if (!ModId.has_value())
            {
                return ::testing::AssertionFailure() << "failed to register manual module";
            }

            const hir::TypeId I32 = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
            hir::TypeLayout I32Layout;
            I32Layout.Type = I32;
            I32Layout.ByteSize = 4U;
            I32Layout.ByteAlign = 4U;
            I32Layout.RequiredAlign = 4U;
            Session.layoutTable().storeLayout(I32, I32Layout);

            const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(1U)};
            const std::array<hir::SemFuncParam, 2> TwoI32 = {hir::SemFuncParam{I32}, hir::SemFuncParam{I32}};

            // Declare internal diff(a: i32, b: i32) -> i32.
            sema::SemDeclHeader DiffHdr;
            DiffHdr.Kind = sema::SemDeclKind::Function;
            DiffHdr.Name = core::NamePool::instance().intern("diff");
            DiffHdr.Origin.Source = *SrcId;
            DiffHdr.Origin.Span = Span;
            DiffHdr.Origin.KeywordOriginModule = *ModId;
            DiffHdr.Origin.KeywordTokenOrdinal = 0U;
            DiffHdr.ExpandedOrder = 0U;
            const hir::DefId DiffDef = Session.allocateDefId(*ModId, std::move(DiffHdr));

            sema::SemFunctionDetail DiffFn;
            DiffFn.HasBody = true;
            DiffFn.Signature.CanonicalSig.Abi = hir::AbiKind::Ink;
            DiffFn.Signature.CanonicalSig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(TwoI32);
            DiffFn.Signature.CanonicalSig.ReturnType = I32;
            Session.storeFunctionDetail(DiffDef, DiffFn);

            // Declare exported #[abi("C")] #[linkExport("ink_sub")] public func runSub(a: i32, b: i32) -> i32.
            sema::DeclAttrSummary ExportAttrs;
            ExportAttrs.HasExplicitAbi = true;
            ExportAttrs.ExplicitAbi = hir::AbiKind::C;
            ExportAttrs.IsLinkExport = true;
            ExportAttrs.ExplicitLinkSymbol = "ink_sub";
            const sema::DeclAttrSummary* StoredExport = Session.storeDeclAttrSummary(ExportAttrs);

            sema::SemDeclHeader RunHdr;
            RunHdr.Kind = sema::SemDeclKind::Function;
            RunHdr.Name = core::NamePool::instance().intern("runSub");
            RunHdr.Visibility = frontend::ast::VisibilityKind::Public;
            RunHdr.DecodedAttrs = StoredExport;
            RunHdr.Origin.Source = *SrcId;
            RunHdr.Origin.Span = Span;
            RunHdr.Origin.KeywordOriginModule = *ModId;
            RunHdr.Origin.KeywordTokenOrdinal = 10U;
            RunHdr.ExpandedOrder = 1U;
            const hir::DefId RunDef = Session.allocateDefId(*ModId, std::move(RunHdr));

            sema::SemFunctionDetail RunFn;
            RunFn.HasBody = true;
            RunFn.IsExternAbi = true;
            RunFn.Signature.CanonicalSig.Abi = hir::AbiKind::C;
            RunFn.Signature.CanonicalSig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(TwoI32);
            RunFn.Signature.CanonicalSig.ReturnType = I32;
            Session.storeFunctionDetail(RunDef, RunFn);

            // Manually construct frozen HIR for diff(a, b) = a - b (or mutated a + b).
            hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
            const hir::HirFuncBody* DiffBody = nullptr;
            {
                const hir::CleanupScopeId ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = DiffDef, .Signature = DiffFn.Signature.CanonicalSig, .Source = *SrcId, .Span = Span});
                Builder.setCurrentSource(*SrcId, {});
                const hir::LocalSlotId SlotA = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = I32, .Mutability = hir::Qualifier::Mut, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
                const hir::LocalSlotId SlotB = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("b"), .Type = I32, .Mutability = hir::Qualifier::Mut, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
                const hir::CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope);
                const hir::HirExpr* RefA = Builder.buildSlotRef(SlotA, I32, hir::PlaceCategory::MutablePlace, Span);
                const hir::HirExpr* RefB = Builder.buildSlotRef(SlotB, I32, hir::PlaceCategory::MutablePlace, Span);
                const hir::HirExpr* Op = Builder.buildBinaryArith(MutateToAdd ? hir::HirBinaryOpKind::Add : hir::HirBinaryOpKind::Sub, RefA, RefB, I32, Span);
                std::vector<const hir::HirStmt*> Stmts;
                if (WithStatementExpressions)
                {
                    const auto DeferWrite = [&](hir::CleanupScopeId Scope, const hir::HirExpr* Target, const hir::HirExpr* Value)
                    {
                        const auto Cleanup = Builder.pushCleanupScope(Scope, hir::CleanupScopeFlags::DeferBoundary);
                        const std::array Writes = {Builder.buildAssign(hir::AssignmentMode::Update, Target, Value, Value->type(), {}, {}, Span)};
                        hir::HirCleanupAction Action;
                        Action.Kind = hir::CleanupActionKind::DeferStmtBlock;
                        Action.DeferBody = Builder.buildBlock(Cleanup, Writes, Span);
                        Builder.registerCleanupAction(Scope, Action);
                        return Builder.buildDeferReg(Scope, 0U, Span);
                    };

                    // Select *p while p still points to a. An early defer would instead overwrite b.
                    const auto Pointer = Session.typeTable().internPointer(I32, hir::Qualifier::Mut);
                    const auto SlotP = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::LocalVar, .Type = Pointer, .Mutability = hir::Qualifier::Mut, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
                    const auto* RefP = Builder.buildSlotRef(SlotP, Pointer, hir::PlaceCategory::MutablePlace, Span);
                    Stmts.push_back(Builder.buildSlotInit(SlotP, Builder.buildAddressOf(RefA, Pointer, Span), {}, Span));
                    const auto PlaceScope = Builder.pushCleanupScope(BodyScope);
                    const std::array PlaceStmts = {DeferWrite(PlaceScope, RefP, Builder.buildAddressOf(RefB, Pointer, Span))};
                    const auto* Place = Builder.buildStmtExpr(Builder.buildBlock(PlaceScope, PlaceStmts, Span), Builder.buildDeref(RefP, I32, hir::PlaceCategory::MutablePlace, Span), Span);
                    Stmts.push_back(Builder.buildAssign(hir::AssignmentMode::Update, Place, RefA, I32, {}, {}, Span));

                    // A nested return must preserve both the computed difference and the enclosing defer.
                    Stmts.push_back(DeferWrite(BodyScope, RefB, RefA));
                    const auto ReturnScope = Builder.pushCleanupScope(BodyScope);
                    const auto ValueScope = Builder.pushCleanupScope(ReturnScope);
                    const std::array ValueStmts = {DeferWrite(ValueScope, RefA, RefB)};
                    const auto* Value = Builder.buildStmtExpr(Builder.buildBlock(ValueScope, ValueStmts, Span), Op, Span);
                    const std::array ReturnStmts = {Builder.buildReturn(ReturnScope, Value, {}, Span)};
                    Op = Builder.buildStmtExpr(Builder.buildBlock(ReturnScope, ReturnStmts, Span), RefA, Span);
                }
                Stmts.push_back(Builder.buildReturn(BodyScope, Op, {}, Span));
                const hir::HirBlockStmt* Root = Builder.buildBlock(BodyScope, Stmts, Span);
                hir::MutableHirFuncBody Mut = Builder.sealBeforeFlow(Root);
                DiffBody = Builder.finalizeAfterFlow(std::move(Mut));
            }

            // Manually construct frozen HIR for runSub(a, b) = diff(a, b).
            const hir::HirFuncBody* RunBody = nullptr;
            {
                const hir::CleanupScopeId ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = RunDef, .Signature = RunFn.Signature.CanonicalSig, .Source = *SrcId, .Span = Span});
                Builder.setCurrentSource(*SrcId, {});
                const hir::LocalSlotId SlotA = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
                const hir::LocalSlotId SlotB = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("b"), .Type = I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
                const hir::CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope);
                const hir::HirExpr* RefA = Builder.buildSlotRef(SlotA, I32, hir::PlaceCategory::ConstPlace, Span);
                const hir::HirExpr* RefB = Builder.buildSlotRef(SlotB, I32, hir::PlaceCategory::ConstPlace, Span);
                const std::array<const hir::HirExpr*, 2> Args = {RefA, RefB};
                const std::array<std::uint32_t, 2> Map = {0U, 1U};
                hir::HirCallDesc CallDesc;
                CallDesc.Target = hir::HirDirectCallTarget{DiffDef};
                CallDesc.OrderedEvalArgs = Args;
                CallDesc.ParamToEvalOrderMap = Map;
                CallDesc.ResultType = I32;
                CallDesc.Span = Span;
                const hir::HirExpr* Call = Builder.buildCall(CallDesc);
                const hir::HirStmt* Ret = Builder.buildReturn(BodyScope, Call, {}, Span);
                const std::array<const hir::HirStmt*, 1> Stmts = {Ret};
                const hir::HirBlockStmt* Root = Builder.buildBlock(BodyScope, Stmts, Span);
                hir::MutableHirFuncBody Mut = Builder.sealBeforeFlow(Root);
                RunBody = Builder.finalizeAfterFlow(std::move(Mut));
            }

            sema::TypeKeyEncoder TypeKeys(Session);
            const std::array<sema::ModuleId, 1> ManualMods = {*ModId};
            if (!TypeKeys.prepareStableDeclKeys(ManualMods))
            {
                return ::testing::AssertionFailure() << "failed to prepare stable declaration keys";
            }
            sema::SymbolMangler Mangler(Session, TypeKeys);
            const auto DiffSymbol = Mangler.mangleFunction(DiffDef, nullptr);

            BackendOptions BackOpts;
            BackOpts.Target = HostSpec->Target;
            BackOpts.NormalizedTriple = HostSpec->NormalizedTriple;
            BackOpts.OptLevel = OptLevel;

            auto Backend = BackendEmitter::create(BackOpts);
            if (!Backend.has_value())
            {
                return ::testing::AssertionFailure() << "failed to create BackendEmitter";
            }

            llvm::LLVMContext LlvmCtx;
            llvm::Module LlvmMod("manual", LlvmCtx);
            (*Backend)->configureModule(LlvmMod);

            AbiLowering Abi(LlvmCtx, Session.typeTable(), Session.layoutTable());
            sema::RuntimeReflectPlan EmptyReflect;
            GlobalDataEmitter Globals(LlvmMod, Session, Mangler, Abi, EmptyReflect);
            FunctionEmitter FuncEmit(LlvmMod, Session, Mangler, Abi, Globals);

            if (!FuncEmit.emitFunctionBody(*DiffBody, sema::MachineLinkageKind::LocalInternal))
            {
                return ::testing::AssertionFailure() << "failed to emit manual diff body";
            }
            if (!FuncEmit.emitFunctionBody(*RunBody, sema::MachineLinkageKind::ExternalStrong))
            {
                return ::testing::AssertionFailure() << "failed to emit manual runSub body";
            }

            Operation = inspectDiff(LlvmMod, DiffSymbol);
            if (WithStatementExpressions)
            {
                bool Computed = false;
                unsigned DeferredStores = 0U;
                for (const auto& Instruction : llvm::instructions(LlvmMod.getFunction(DiffSymbol)))
                {
                    Computed |= Instruction.getOpcode() == llvm::Instruction::Sub;
                    if (Computed && llvm::isa<llvm::StoreInst>(Instruction))
                    {
                        ++DeferredStores;
                    }
                }
                if (DeferredStores != 2U)
                {
                    return ::testing::AssertionFailure() << "expected 2 deferred stores after sub, got " << DeferredStores;
                }
            }
            BackendOutputPaths OutPaths;
            OutPaths.ObjectFilePath = OutObj;
            const auto EmitRes = (*Backend)->emitAotObjectFile(LlvmMod, OutPaths, &Diagnostics);
            if (!EmitRes.has_value() || !EmitRes->Succeeded)
            {
                return ::testing::AssertionFailure() << "failed to emit AOT object file";
            }
            return ::testing::AssertionSuccess();
        }
    } // namespace

    // Deferred nested loops grow the jump table while continue and break still need the original destination.
    TEST(CodeGenHostExecutionTest, PreservesOuterJumpTargetsAcrossNestedDeferredLoops)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        std::string Source = R"ink(#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var count: i32 = 0;
    var step: i32 = 0;
    while (step < b) {
        defer {
)ink";
        for (int I = 0; I < 18; ++I)
        {
            Source += "while (a < 0) {";
        }
        Source += std::string(18, '}');
        Source += R"ink(
            count += 1;
        }
        step += 1;
        if (step == 1) { continue; }
        break;
    }
    return count;
})ink";
        std::string Pre;
        std::string Post;
        std::string Symbol;
        const auto Obj = Temp.path() / ("jump" + Fix.HostSpec.ObjectFileExtension);
        const auto Exe = Temp.path() / ("jump" + Fix.HostSpec.ExecutableExtension);
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Obj, Pre, Post, Symbol));
#if INK_TEST_CAN_RUN_HOST
        ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
        const auto Run = runProcess(Exe, {});
        ASSERT_TRUE(Run.Exited);
        EXPECT_EQ(Run.ExitCode, 2);
#endif
    }

    // The disconnected entry still returns five and has a sub instruction, but no longer calls diff.
    TEST(CodeGenHostExecutionTest, SourceGroupSubAndMutationCheckAtO0AndO2)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            for (const auto Expected : {DiffOperation::Sub, DiffOperation::Add, DiffOperation::Missing})
            {
                SourceCodegenFixture Fix(HostSpec);
                const std::string Stem = "source-" + std::string(codeGenOptLevelName(Level)) + "-" + std::to_string(static_cast<unsigned>(Expected));
                const auto Obj = Temp.path() / (Stem + Fix.HostSpec.ObjectFileExtension);
                const auto Exe = Temp.path() / (Stem + Fix.HostSpec.ExecutableExtension);
                std::string Pre;
                std::string Post;
                std::string DiffSym;
                std::string Source = "func diff(a: i32, b: i32) -> i32 { return ";
                Source += Expected == DiffOperation::Add ? "a + b;" : "a - b;";
                Source += R"ink( }
#[abi("C")] #[linkExport("ink_sub")]
public func runSub(a: i32, b: i32) -> i32 { return )ink";
                Source += Expected == DiffOperation::Missing ? "a - b; }" : "diff(a, b); }";
                ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj, Pre, Post, DiffSym));
                EXPECT_EQ(Fix.Operation, Expected);
                ASSERT_FALSE(DiffSym.empty());
                EXPECT_EQ(Pre.find(DiffSym) == std::string::npos, Expected == DiffOperation::Missing);
                EXPECT_EQ(Pre.find("mustprogress"), std::string::npos);
                EXPECT_EQ(Pre.find("unnamed_addr"), std::string::npos);
                EXPECT_EQ(Post.find(" unnamed_addr"), std::string::npos);
                if (Level == CodeGenOptLevel::O0)
                {
                    EXPECT_EQ(Post.find("mustprogress"), std::string::npos);
                    EXPECT_EQ(Post.find("unnamed_addr"), std::string::npos);
                }
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                const auto Run = runProcess(Exe, {});
                ASSERT_TRUE(Run.Exited);
                EXPECT_EQ(Run.ExitCode, Expected == DiffOperation::Add ? 13 : 5);
#endif
            }
        }

        // Verify the AOT guardrail directly at O2: a side-effect-free infinite loop must neither acquire mustprogress nor be deleted.
        {
            SourceCodegenFixture SpinFix(HostSpec);
            std::string SpinPre;
            std::string SpinPost;
            std::string SpinSym;
            const auto SpinObj = Temp.path() / ("spin" + SpinFix.HostSpec.ObjectFileExtension);
            ASSERT_TRUE(SpinFix.compileSourceAndEmitObj("public func spin() -> void { while (true) {} }\n", CodeGenOptLevel::O2, SpinObj, SpinPre, SpinPost, SpinSym));
            EXPECT_EQ(SpinPre.find("mustprogress"), std::string::npos);
            EXPECT_EQ(SpinPre.find("unnamed_addr"), std::string::npos);
            EXPECT_EQ(SpinPost.find("mustprogress"), std::string::npos);
            EXPECT_EQ(SpinPost.find(" unnamed_addr"), std::string::npos);
            EXPECT_NE(SpinPost.find("br label"), std::string::npos);
            EXPECT_EQ(SpinPost.find("unreachable"), std::string::npos);
        }
    }

    // Independently built frozen HIR must return the value of its single direct call at both optimization levels.
    TEST(CodeGenHostExecutionTest, ManualHirGroupSubAndMutationCheckAtO0AndO2)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            for (const bool Mutate : {false, true})
            {
                const std::string Stem = "manual-" + std::string(codeGenOptLevelName(Level)) + "-" + std::to_string(static_cast<unsigned>(Mutate));
                const auto Obj = Temp.path() / (Stem + Spec->ObjectFileExtension);
                const auto Exe = Temp.path() / (Stem + Spec->ExecutableExtension);
                DiffOperation Operation = DiffOperation::Missing;
                ASSERT_TRUE(buildManualSubAndEmitObj(Mutate, Level, Obj, Operation));
                EXPECT_EQ(Operation, Mutate ? DiffOperation::Add : DiffOperation::Sub);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                const auto Run = runProcess(Exe, {});
                ASSERT_TRUE(Run.Exited);
                EXPECT_EQ(Run.ExitCode, Mutate ? 13 : 5);
#endif
            }
        }
    }

    // Block expressions evaluate addresses and values before defer, including returns that leave an enclosing block.
    TEST(CodeGenHostExecutionTest, StatementExpressionsPreserveResultsAndOuterDefers)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Stem = "stmt-expr-" + std::string(codeGenOptLevelName(Level));
            const auto Obj = Temp.path() / (Stem + Spec->ObjectFileExtension);
            DiffOperation Operation = DiffOperation::Missing;
            ASSERT_TRUE(buildManualSubAndEmitObj(false, Level, Obj, Operation, true));
            EXPECT_EQ(Operation, DiffOperation::Sub);
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / (Stem + Spec->ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            const auto Run = runProcess(Exe, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 5);
#endif
        }
    }

    // Verify alias-sensitive compound updates, a single address evaluation, cleanup order and temporary lifetimes on the host.
    TEST(CodeGenHostExecutionTest, EvaluatesUpdatesReturnsAndReferencesInOrder)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const std::string Source = R"ink(
var n: i32 = 7;
func locate(p: *i32, count: *i32) -> *i32 { *count += 1; return p; }
func set(p: *i32) -> i32 { *p = 20; return 1; }
func put(p: *i32) -> void { *p = 7; }
func pass(p: *i32) -> void { defer { *p += 3; } return put(p); }
func move(value: i32) -> i32 { return value + 1; }
func read(x: &const i32) -> i32 { return x; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var x: i32 = a;
    var count: i32 = 0;
    *locate(&x, &count) += set(&x);
    var y: i32 = b;
    pass(&y);
    const r: &const i32 = a + 1;
    const ch: char = '😀';
    if (cast[i32](ch) != 128512) { return 99; }
    return x + count + y + r + read(7) + checkCast[i32](n) + move(b);
}
)ink";
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            SourceCodegenFixture Fix(HostSpec);
            const auto Stem = "order-" + std::string(codeGenOptLevelName(Level));
            const auto Obj = Temp.path() / (Stem + Fix.HostSpec.ObjectFileExtension);
            const auto Exe = Temp.path() / (Stem + Fix.HostSpec.ExecutableExtension);
            std::string Pre;
            std::string Post;
            std::string Symbol;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj, Pre, Post, Symbol));
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            const auto Run = runProcess(Exe, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 21 + 1 + 10 + 10 + 7 + 7 + 5);
#endif
        }
    }

    // Overload probes must not duplicate side effects. Named arguments run in source order before defaults.
    TEST(CodeGenHostExecutionTest, MaterializesConditionalArgumentsOnceInSourceOrder)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const std::string Source = R"ink(
var trace: i32 = 0;
func mark(digit: i32) -> bool { trace = trace * 10 + digit; return true; }
func combine(lhs: &const i32, rhs: i32, suffix: i32 = if (mark(3)) 4 else 0) -> i32 { return lhs + rhs + suffix; }
func combine(lhs: bool, rhs: bool) -> i32 { return 99; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const value = combine(rhs = if (mark(1)) 2 else 0, lhs = if (mark(2)) 1 else 0);
    if (trace != 123) { return 98; }
    return value;
}
)ink";
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            SourceCodegenFixture Fix(HostSpec);
            const auto Stem = "conditional-args-" + std::string(codeGenOptLevelName(Level));
            const auto Obj = Temp.path() / (Stem + Fix.HostSpec.ObjectFileExtension);
            const auto Exe = Temp.path() / (Stem + Fix.HostSpec.ExecutableExtension);
            std::string Pre;
            std::string Post;
            std::string Symbol;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj, Pre, Post, Symbol));
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            const auto Run = runProcess(Exe, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 7);
#endif
        }
    }

    // A typed null must trigger CheckCastFailed before the enclosing function can return.
    TEST(CodeGenHostExecutionTest, CheckedPointerTrapsAtO0AndO2)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const std::string Source = R"ink(
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const p: *i32 = nullptr;
    _ = checkCast[*i32](p);
    return a - b;
}
)ink";
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            SourceCodegenFixture Fix(HostSpec);
            const auto Stem = "null-" + std::string(codeGenOptLevelName(Level));
            const auto Obj = Temp.path() / (Stem + Fix.HostSpec.ObjectFileExtension);
            const auto Exe = Temp.path() / (Stem + Fix.HostSpec.ExecutableExtension);
            std::string Pre;
            std::string Post;
            std::string Symbol;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj, Pre, Post, Symbol));
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            const auto Run = runProcess(Exe, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 100 + static_cast<int>(hir::HirTrapKind::CheckCastFailed));
#endif
        }
    }

    // Verify integer wrapping arithmetic, MIN/-1 division and remainder, overshift clamping, and runtime traps (DivideByZero and NegativeShift) in executed host binaries.
    TEST(CodeGenHostExecutionTest, IntegerArithmeticLoweringAndRuntimeTraps)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        const auto& TempDir = Temp.path();
        ASSERT_FALSE(TempDir.empty());

        const std::string ArithSrc = "#[abi(\"C\")] #[linkExport(\"ink_wrap_add\")]\n"
                                     "public func wrapAdd(a: i32, b: i32) -> i32 { return a + b; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_div\")]\n"
                                     "public func safeDiv(a: i32, b: i32) -> i32 { return a / b; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_mod\")]\n"
                                     "public func safeMod(a: i32, b: i32) -> i32 { return a % b; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_shift_u8_u64\")]\n"
                                     "public func shiftU8(v: u8, s: u64) -> u8 { return v << s; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_shift_i32_i32\")]\n"
                                     "public func shiftI32(v: i32, s: i32) -> i32 { return v >> s; }\n";

        const std::array<CodeGenOptLevel, 2> Levels = {CodeGenOptLevel::O0, CodeGenOptLevel::O2};
        for (const CodeGenOptLevel Level : Levels)
        {
            SourceCodegenFixture Fix(HostSpec);
            const std::string Suffix = std::string(codeGenOptLevelName(Level));
            const std::filesystem::path ObjPath = TempDir / ("arith_" + Suffix + Fix.HostSpec.ObjectFileExtension);
            const std::filesystem::path ExePath = TempDir / ("arith_" + Suffix + Fix.HostSpec.ExecutableExtension);
            std::string PreOptIr;
            std::string PostOptIr;
            std::string DiffSym;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(ArithSrc, Level, ObjPath, PreOptIr, PostOptIr, DiffSym));
            EXPECT_EQ(PreOptIr.find("add nsw"), std::string::npos);

#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, std::filesystem::path(INK_TEST_HOST_ARITH_DRIVER_OBJ), ExePath));

            const ProcessResult Normal = runProcess(ExePath, {"normal"});
            ASSERT_TRUE(Normal.Exited);
            EXPECT_EQ(Normal.ExitCode, 0);

            const ProcessResult DivZero = runProcess(ExePath, {"div0"});
            ASSERT_TRUE(DivZero.Exited);
            EXPECT_EQ(DivZero.ExitCode, static_cast<int>(100U + static_cast<std::uint32_t>(hir::HirTrapKind::DivideByZero)));

            const ProcessResult NegShift = runProcess(ExePath, {"negshift"});
            ASSERT_TRUE(NegShift.Exited);
            EXPECT_EQ(NegShift.ExitCode, static_cast<int>(100U + static_cast<std::uint32_t>(hir::HirTrapKind::NegativeShift)));
#endif
        }
    }

    // Verify strict IEEE-754 single-rounding floating-point execution of (x + 1) - x and non-contracted a * b + c at both O0 and O2.
    TEST(CodeGenHostExecutionTest, StrictIeee754FloatPrecisionAtO0AndO2)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        const auto& TempDir = Temp.path();
        ASSERT_FALSE(TempDir.empty());

        const std::string FloatSrc = "#[abi(\"C\")] #[linkExport(\"ink_fp32_cancel\")]\n"
                                     "public func fp32Cancel(x: f32) -> f32 { return (x + 1.0) - x; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_fp64_cancel\")]\n"
                                     "public func fp64Cancel(x: f64) -> f64 { return (x + 1.0) - x; }\n"
                                     "#[abi(\"C\")] #[linkExport(\"ink_fp64_fma_check\")]\n"
                                     "public func fp64FmaCheck(a: f64, b: f64, c: f64) -> f64 { return a * b + c; }\n";

        const std::array<CodeGenOptLevel, 2> Levels = {CodeGenOptLevel::O0, CodeGenOptLevel::O2};
        for (const CodeGenOptLevel Level : Levels)
        {
            SourceCodegenFixture Fix(HostSpec);
            const std::string Suffix = std::string(codeGenOptLevelName(Level));
            const std::filesystem::path ObjPath = TempDir / ("fp_" + Suffix + Fix.HostSpec.ObjectFileExtension);
            const std::filesystem::path ExePath = TempDir / ("fp_" + Suffix + Fix.HostSpec.ExecutableExtension);
            std::string PreOptIr;
            std::string PostOptIr;
            std::string DiffSym;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(FloatSrc, Level, ObjPath, PreOptIr, PostOptIr, DiffSym));
            if (Fix.HostSpec.Target.os() == target::TargetOS::Windows && Fix.HostSpec.Target.abiEnvironment() == "msvc" && Fix.HostSpec.Target.arch() == target::TargetArch::X86_64)
            {
                ASSERT_EQ(Fix.Support.size(), 1U);
                EXPECT_EQ(Fix.Support.front().HelperName, "_fltused");
                EXPECT_FALSE(Fix.Support.front().PhysicalContract.empty());
            }
            EXPECT_NE(PreOptIr.find("fmul double"), std::string::npos);
            EXPECT_NE(PostOptIr.find("fmul double"), std::string::npos);
            EXPECT_EQ(PreOptIr.find("fmuladd"), std::string::npos);
            EXPECT_EQ(PostOptIr.find("fmuladd"), std::string::npos);
            EXPECT_EQ(PostOptIr.find("contract"), std::string::npos);

#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, std::filesystem::path(INK_TEST_HOST_FLOAT_DRIVER_OBJ), ExePath));
            const ProcessResult Run = runProcess(ExePath, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 0);
#endif
        }

#if INK_LLVM_HAS_X86
        // Verify x86_64 with +fma enabled still emits separate multiply and add instructions (no vfmadd contraction) at -O2, and that CompilerVersion override propagates to BackendBuildKey.
        {
            toolchain::driver::TargetSpecInput FmaIn;
            FmaIn.Triple = "x86_64-pc-windows-msvc";
            FmaIn.MachineFeatures = {"+fma"};
            INK_ASSERT_OK_AND_ASSIGN(auto FmaSpec, toolchain::driver::TargetSpecResolver::resolve(FmaIn));
            SourceCodegenFixture Fix(std::move(FmaSpec));
            BackendOutputPaths Paths;
            Paths.AsmPath = TempDir / "fma_check.s";
            const auto Emitted = Fix.compileSourceAndEmitPackage(FloatSrc, CodeGenOptLevel::O2, Paths, "9.9.9-custom");
            ASSERT_TRUE(Emitted.has_value());
            EXPECT_EQ(Emitted->BuildKey.CompilerVersion, "9.9.9-custom");
            std::ifstream AsmFile(*Paths.AsmPath, std::ios::binary);
            ASSERT_TRUE(AsmFile);
            const std::string AsmText{std::istreambuf_iterator<char>(AsmFile), std::istreambuf_iterator<char>()};
            EXPECT_TRUE(AsmText.contains("vmulsd") || AsmText.contains("mulsd")) << AsmText;
            EXPECT_TRUE(AsmText.contains("vaddsd") || AsmText.contains("addsd")) << AsmText;
            EXPECT_FALSE(AsmText.contains("vfmadd")) << AsmText;
            EXPECT_FALSE(AsmText.contains("fmadd")) << AsmText;
        }
#endif
    }

    // Verify Stage 1 scalar delayed initialization with branch and loop ConditionalInitOrUpdate lowers cleanly and executes accurately at both O0 and O2.
    TEST(CodeGenHostExecutionTest, ScalarDelayedInitConditionalReassignAtO0AndO2)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        const auto& TempDir = Temp.path();
        ASSERT_FALSE(TempDir.empty());

        const std::string Source = R"ink(
#[abi("C")] #[linkExport("ink_sub")]
public func delayedSub(a: i32, b: i32) -> i32
{
    var x: i32;
    if (a > b)
    {
        x = a;
    }
    x = a - b;
    var i: i32 = 0;
    while (i < 2)
    {
        var y: i32;
        if (i == 0)
        {
            y = 1;
        }
        y = x;
        x = y;
        i = i + 1;
    }
    return x;
}
)ink";

        for (const CodeGenOptLevel Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            SourceCodegenFixture Fix(HostSpec);
            const std::string Suffix = std::string(codeGenOptLevelName(Level));
            const std::filesystem::path ObjPath = TempDir / ("delayed_sub_" + Suffix + Fix.HostSpec.ObjectFileExtension);
            const std::filesystem::path ExePath = TempDir / ("delayed_sub_" + Suffix + Fix.HostSpec.ExecutableExtension);
            std::string PreOptIr;
            std::string PostOptIr;
            std::string DiffSym;
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, ObjPath, PreOptIr, PostOptIr, DiffSym));
            EXPECT_NE(PreOptIr.find("sub i32"), std::string::npos) << PreOptIr;
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, std::filesystem::path(INK_TEST_HOST_SUB_DRIVER_OBJ), ExePath));
            const ProcessResult Run = runProcess(ExePath, {});
            ASSERT_TRUE(Run.Exited);
            EXPECT_EQ(Run.ExitCode, 5);
#endif
        }
    }
} // namespace ink::codegen::test
