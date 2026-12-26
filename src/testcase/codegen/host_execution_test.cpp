#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"
#include "../sema/builtin_fixture.h"

#include <array>

namespace ink::codegen::test
{
    namespace
    {
        void expectSubDriverStatus(const std::string& Source, const std::vector<std::string>& Args, int Status)
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
            {
                const std::string Stem(codeGenOptLevelName(Level));
                SCOPED_TRACE(Stem);
                SourceCodegenFixture Fix(HostSpec);
                const auto Obj = Temp.path() / (Stem + HostSpec.ObjectFileExtension);
                ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj));
#if INK_TEST_CAN_RUN_HOST
                const auto Exe = Temp.path() / (Stem + HostSpec.ExecutableExtension);
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                expectHostStatus(Exe, Args, Status);
#else
                static_cast<void>(Args);
                static_cast<void>(Status);
#endif
            }
        }

        void expectSubDriverValue(const std::string& Source, std::int32_t Expected)
        {
            expectSubDriverStatus(Source, {"value", std::to_string(Expected)}, InkHostSuccess);
        }

        ::testing::AssertionResult buildManualSubAndEmitObj(bool MutateToAdd, CodeGenOptLevel OptLevel, const std::filesystem::path& OutObj, DiffOperation& Operation, bool WithStatementExpressions = false)
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
            frontend::FrontendContext Frontend(Sources, Diagnostics);
            const auto HostSpec = toolchain::driver::TargetSpecResolver::resolve(toolchain::driver::TargetSpecInput{});
            INK_RETURN_IF(!HostSpec.has_value(), ::testing::AssertionFailure() << "failed to resolve host target spec");
            sema::SemaContext Context(Frontend, core::SemaConfigLimits{});
            sema::SemaSessionOptions Opts;
            Opts.CurrentPackageName = "manual";
            sema::SemaSession Session(Context, HostSpec->Target, std::move(Opts));

            const auto SrcId = Sources.tryAddSource("manual.ink", "");
            INK_RETURN_IF(!SrcId.has_value(), ::testing::AssertionFailure() << "failed to register manual source");
            const auto ModId = Session.registerSourceModule("manual", "manual", "manual.ink", false, *SrcId, nullptr);
            INK_RETURN_IF(!ModId.has_value(), ::testing::AssertionFailure() << "failed to register manual module");

            const hir::TypeId I32 = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
            hir::TypeLayout I32Layout;
            I32Layout.Type = I32;
            I32Layout.ByteSize = 4U;
            I32Layout.ByteAlign = 4U;
            I32Layout.RequiredAlign = 4U;
            Session.storeComputedLayout(I32Layout);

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
            DiffFn.Signature.CanonicalSig.Params = TwoI32;
            DiffFn.Signature.CanonicalSig.ReturnType = I32;
            Session.storeFunctionDetail(DiffDef, std::move(DiffFn));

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
            RunFn.Signature.CanonicalSig.Abi = hir::AbiKind::C;
            RunFn.Signature.CanonicalSig.Params = TwoI32;
            RunFn.Signature.CanonicalSig.ReturnType = I32;
            Session.storeFunctionDetail(RunDef, std::move(RunFn));

            // Manually construct frozen HIR for diff(a, b) = a - b (or mutated a + b).
            hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
            const hir::HirFuncBody* DiffBody = nullptr;
            {
                const hir::CleanupScopeId ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = DiffDef, .Signature = Session.findFunctionDetail(DiffDef)->Signature.CanonicalSig, .Source = *SrcId, .Span = Span});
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
                const hir::CleanupScopeId ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = RunDef, .Signature = Session.findFunctionDetail(RunDef)->Signature.CanonicalSig, .Source = *SrcId, .Span = Span});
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
            INK_RETURN_IF(!TypeKeys.prepareStableDeclKeys(ManualMods), ::testing::AssertionFailure() << "failed to prepare stable declaration keys");
            sema::SymbolMangler Mangler(Session, TypeKeys);
            const auto DiffSymbol = Mangler.mangleFunction(DiffDef, nullptr);

            BackendOptions BackOpts;
            BackOpts.Target = HostSpec->Target;
            BackOpts.NormalizedTriple = HostSpec->NormalizedTriple;
            BackOpts.OptLevel = OptLevel;

            auto Backend = BackendEmitter::create(BackOpts);
            INK_RETURN_IF(!Backend.has_value(), ::testing::AssertionFailure() << "failed to create BackendEmitter");

            llvm::LLVMContext LlvmCtx;
            llvm::Module LlvmMod("manual", LlvmCtx);
            (*Backend)->configureModule(LlvmMod);

            AbiLowering Abi(LlvmCtx, Session.typeTable(), Session.layoutTable());
            sema::RuntimeReflectPlan EmptyReflect;
            GlobalDataEmitter Globals(LlvmMod, Session, Mangler, Abi, EmptyReflect);
            FunctionEmitter FuncEmit(LlvmMod, Session, Mangler, Abi, Globals);

            INK_RETURN_IF(!FuncEmit.emitFunctionBody(*DiffBody, sema::MachineLinkageKind::LocalInternal), ::testing::AssertionFailure() << "failed to emit manual diff body");
            INK_RETURN_IF(!FuncEmit.emitFunctionBody(*RunBody, sema::MachineLinkageKind::ExternalStrong), ::testing::AssertionFailure() << "failed to emit manual runSub body");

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
                INK_RETURN_IF(DeferredStores != 2U, ::testing::AssertionFailure() << "expected 2 deferred stores after sub, got " << DeferredStores);
            }
            BackendOutputPaths OutPaths;
            OutPaths.ObjectFilePath = OutObj;
            const auto EmitRes = (*Backend)->emitAotObjectFile(LlvmMod, OutPaths, &Diagnostics);
            INK_RETURN_IF(!EmitRes.has_value() || !EmitRes->Succeeded, ::testing::AssertionFailure() << "failed to emit AOT object file");
            return ::testing::AssertionSuccess();
        }
    } // namespace

    // Compatible imports alias one address even when negation exposes a folded comparison.
    TEST(CodeGenHostExecutionTest, ComparesRepeatedImportsUsingTheRuntimeAddress)
    {
        const auto* Source = R"ink(
#[abi("C")] #[linkImport("v")] var x: i32;
#[abi("C")] #[linkImport("v")] var y: i32;
public func first() -> bool { return &x == &y; }
public func second() -> bool { return !(&x != &y); }
#[abi("C")] #[linkExport("ink_sub")]
public func runSub(a: i32, b: i32) -> i32 {
    if (!first() || !second()) { return 99; }
    return a - b;
}
)ink";
        expectSubDriverValue(Source, 5);
    }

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
        const auto Obj = Temp.path() / ("jump" + Fix.HostSpec.ObjectFileExtension);
        const auto Exe = Temp.path() / ("jump" + Fix.HostSpec.ExecutableExtension);
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Obj));
#if INK_TEST_CAN_RUN_HOST
        ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
        expectHostStatus(Exe, {"value", "2"}, InkHostSuccess);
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
                std::string Source = "func diff(a: i32, b: i32) -> i32 { return ";
                Source += Expected == DiffOperation::Add ? "a + b;" : "a - b;";
                Source += R"ink( }
#[abi("C")] #[linkExport("ink_sub")]
public func runSub(a: i32, b: i32) -> i32 { return )ink";
                Source += Expected == DiffOperation::Missing ? "a - b; }" : "diff(a, b); }";
                INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source, Level, Obj));
                EXPECT_EQ(hasSubtractionCall(Output.Operation), Expected == DiffOperation::Sub);
                EXPECT_EQ(Output.Operation, Expected);
                ASSERT_FALSE(Output.DiffSymbol.empty());
                EXPECT_EQ(Output.PreOptIr.contains(Output.DiffSymbol), Expected != DiffOperation::Missing);
                EXPECT_FALSE(Output.PreOptIr.contains("mustprogress"));
                EXPECT_FALSE(Output.PreOptIr.contains("unnamed_addr"));
                EXPECT_FALSE(Output.PostOptIr.contains(" unnamed_addr"));
                if (Level == CodeGenOptLevel::O0)
                {
                    EXPECT_FALSE(Output.PostOptIr.contains("mustprogress"));
                    EXPECT_FALSE(Output.PostOptIr.contains("unnamed_addr"));
                }
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                expectDifference(Exe, Expected == DiffOperation::Add);
                RecordProperty("host_execution", "executed");
#else
                RecordProperty("host_execution", "unavailable: IR and object only");
#endif
            }
        }

        // Verify the AOT guardrail directly at O2: a side-effect-free infinite loop must neither acquire mustprogress nor be deleted.
        {
            SourceCodegenFixture SpinFix(HostSpec);
            const auto SpinObj = Temp.path() / ("spin" + SpinFix.HostSpec.ObjectFileExtension);
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, SpinFix.compileSourceAndEmitObj("public func spin() -> void { while (true) {} }\n", CodeGenOptLevel::O2, SpinObj));
            EXPECT_FALSE(Output.PreOptIr.contains("mustprogress"));
            EXPECT_FALSE(Output.PreOptIr.contains("unnamed_addr"));
            EXPECT_FALSE(Output.PostOptIr.contains("mustprogress"));
            EXPECT_FALSE(Output.PostOptIr.contains(" unnamed_addr"));
            EXPECT_TRUE(Output.PostOptIr.contains("br label"));
            EXPECT_FALSE(Output.PostOptIr.contains("unreachable"));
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
                EXPECT_EQ(hasSubtractionCall(Operation), !Mutate);
                EXPECT_EQ(Operation, Mutate ? DiffOperation::Add : DiffOperation::Sub);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                expectDifference(Exe, Mutate);
                RecordProperty("host_execution", "executed");
#else
                RecordProperty("host_execution", "unavailable: IR and object only");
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
            expectDifference(Exe, false);
#endif
        }
    }

    // Verify alias-sensitive compound updates, a single address evaluation, cleanup order and temporary lifetimes on the host.
    TEST(CodeGenHostExecutionTest, EvaluatesUpdatesReturnsAndReferencesInOrder)
    {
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
        expectSubDriverValue(Source, 21 + 1 + 10 + 10 + 7 + 7 + 5);
    }

    // Overload probes must not duplicate side effects. Named arguments run in source order before defaults.
    TEST(CodeGenHostExecutionTest, MaterializesConditionalArgumentsOnceInSourceOrder)
    {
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
        expectSubDriverValue(Source, 7);
    }

#if INK_TEST_CAN_RUN_HOST
    // Normal returns must not impersonate a low-byte match, trap, or failure before entry.
    TEST(CodeGenHostExecutionTest, DistinguishesFullResultsFromTrapAndDriverStatuses)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Value : {"261", "101", "-2147483648"})
        {
            SCOPED_TRACE(Value);
            SourceCodegenFixture Fix(Spec);
            const auto Obj = Temp.path() / (std::string(Value) + Spec.ObjectFileExtension);
            const auto Exe = Temp.path() / (std::string(Value) + Spec.ExecutableExtension);
            const std::string Source = std::string(R"ink(#[abi("C")] #[linkExport("ink_sub")] public func entry(a: i32, b: i32) -> i32 { return )ink") + Value + "; }";
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Obj));
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {"value", Value}, InkHostSuccess);
            expectHostStatus(Exe, {"value", "5"}, InkHostValueMismatch);
            expectHostStatus(Exe, {"trap"}, InkHostMissingTrap);
            expectHostStatus(Exe, {"value", "2147483648"}, InkHostBadArguments);
        }
    }

    // The process watchdog must report a timeout without a normal or trap status.
    TEST(CodeGenHostExecutionTest, DistinguishesTimeoutFromTrap)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        SourceCodegenFixture Fix(Spec);
        const auto Obj = Temp.path() / ("spin" + Spec.ObjectFileExtension);
        const auto Exe = Temp.path() / ("spin" + Spec.ExecutableExtension);
        const auto* Source = R"ink(#[abi("C")] #[linkExport("ink_sub")] public func spin(a: i32, b: i32) -> i32 { while (true) {} })ink";
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O2, Obj));
        ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
        const auto Run = runProcess(Exe, {"trap"}, 100U);
        EXPECT_TRUE(Run.Launched);
        EXPECT_TRUE(Run.TimedOut);
        EXPECT_FALSE(Run.Exited);
    }
#endif

    // A typed null must trigger CheckCastFailed before the enclosing function can return.
    TEST(CodeGenHostExecutionTest, CheckedPointerTrapsAtO0AndO2)
    {
        const std::string Source = R"ink(
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const p: *i32 = nullptr;
    _ = checkCast[*i32](p);
    return a - b;
}
)ink";
        expectSubDriverStatus(Source, {"trap"}, InkHostTrapBase + 7);
    }

    // The callback signature selects the integer overload, which modifies only its private copy of the argument.
    TEST(CodeGenHostExecutionTest, CallsFunctionPointerWithPrivateParameterCopy)
    {
        const std::string Source = R"ink(
func increment(x: bool) -> bool { return !x; }
func increment(x: i32) -> i32 { x += 1; return x; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const callback: func_ptr(i32) -> i32 = increment;
    if (callback != increment) { return 0; }
    const result = callback(a);
    return result * 100 + a;
}
)ink";
        expectSubDriverValue(Source, 1009);
    }

    // Once all arguments return normally, calling a null function pointer must report NullFuncCall (4).
    TEST(CodeGenHostExecutionTest, NullFunctionTrapsAfterSuccessfulArgument)
    {
        const std::string Source = R"ink(
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const callback: func_ptr(i32) -> i32 = nullptr;
    return callback(a - b);
}
)ink";
        expectSubDriverStatus(Source, {"trap"}, InkHostTrapBase + 4);
    }

    // Division by zero in an argument takes precedence over the null indirect call trap.
    TEST(CodeGenHostExecutionTest, EvaluatesArgumentsBeforeNullFunctionTrap)
    {
        const std::string Source = R"ink(
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const callback: func_ptr(i32) -> i32 = nullptr;
    return callback(a / (b - b));
}
)ink";
        expectSubDriverStatus(Source, {"trap"}, InkHostTrapBase + 1);
    }

    // Verify arithmetic boundaries and traps alongside direct and indirect C ABI boolean round trips.
    TEST(CodeGenHostExecutionTest, IntegerArithmeticLoweringAndRuntimeTraps)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        const auto& TempDir = Temp.path();
        ASSERT_FALSE(TempDir.empty());

        const std::string ArithSrc = R"ink(
#[abi("C")] #[linkExport("ink_wrap_add")]
public func wrapAdd(a: i32, b: i32) -> i32 { return a + b; }
#[abi("C")] #[linkExport("ink_div")]
public func safeDiv(a: i32, b: i32) -> i32 { return a / b; }
#[abi("C")] #[linkExport("ink_mod")]
public func safeMod(a: i32, b: i32) -> i32 { return a % b; }
#[abi("C")] #[linkExport("ink_shift_u8_u64")]
public func shiftU8(v: u8, s: u64) -> u8 { return v << s; }
#[abi("C")] #[linkExport("ink_shift_i32_i32")]
public func shiftI32(v: i32, s: i32) -> i32 { return v >> s; }
#[abi("C")] #[linkExport("ink_shift_signed_byte")]
public func shiftSignedByte(v: i32, s: u8) -> i32 { return cast[i32](cast[i8](v)) << s; }
#[abi("C")] #[linkExport("ink_shift_unsigned_byte")]
public func shiftUnsignedByte(v: i32, s: u8) -> i32 { return cast[i32](cast[u8](v)) << s; }
#[abi("C")] #[linkImport("host_bool_echo")]
func hostEcho(x: bool) -> bool;
#[abi("C")] #[linkExport("ink_bool_direct")]
public func boolDirect(x: bool) -> bool { return hostEcho(x); }
#[abi("C")] #[linkExport("ink_bool_indirect")]
public func boolIndirect(x: bool, callback: #[abi("C")] func(bool) -> bool) -> bool { return !callback(x); }
)ink";

        const std::array<CodeGenOptLevel, 2> Levels = {CodeGenOptLevel::O0, CodeGenOptLevel::O2};
        for (const CodeGenOptLevel Level : Levels)
        {
            SourceCodegenFixture Fix(HostSpec);
            const std::string Suffix = std::string(codeGenOptLevelName(Level));
            const std::filesystem::path ObjPath = TempDir / ("arith_" + Suffix + Fix.HostSpec.ObjectFileExtension);
            const std::filesystem::path ExePath = TempDir / ("arith_" + Suffix + Fix.HostSpec.ExecutableExtension);
            SCOPED_TRACE(Suffix);
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(ArithSrc, Level, ObjPath));
            EXPECT_FALSE(Output.PreOptIr.contains("add nsw"));
            EXPECT_TRUE(Output.PreOptIr.contains("host_bool_echo"));
            EXPECT_TRUE(Output.PreOptIr.contains("fncall.null"));
            if (Fix.HostSpec.Target.os() == target::TargetOS::Windows && Fix.HostSpec.Target.arch() == target::TargetArch::X86_64)
            {
                EXPECT_TRUE(Output.PreOptIr.contains("call zeroext i1 %"));
                EXPECT_TRUE(Output.PreOptIr.contains("call zeroext i1 @"));
                EXPECT_TRUE(Output.PreOptIr.contains("i1 zeroext"));
            }

#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, std::filesystem::path(INK_TEST_HOST_ARITH_DRIVER_OBJ), ExePath));

            expectHostStatus(ExePath, {"normal"}, InkHostSuccess);
            expectHostStatus(ExePath, {"bool"}, InkHostSuccess);
            // Keep the stable HIR numbers independent of the emitter (DivideByZero = 1, NegativeShift = 12).
            expectHostStatus(ExePath, {"div0"}, InkHostTrapBase + 1);
            expectHostStatus(ExePath, {"negshift"}, InkHostTrapBase + 12);
#endif
        }
    }

    // Check single rounding, FMA contraction, signed zero, NaN payloads and saturating integer conversions at O0 and O2.
    TEST(CodeGenHostExecutionTest, StrictIeee754FloatPrecisionAtO0AndO2)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        const auto& TempDir = Temp.path();
        ASSERT_FALSE(TempDir.empty());

        const std::string FloatSrc = R"ink(
#[abi("C")] #[linkExport("ink_fp32_cancel")]
public func fp32Cancel(x: f32) -> f32 { return (x + 1.0) - x; }
#[abi("C")] #[linkExport("ink_fp64_cancel")]
public func fp64Cancel(x: f64) -> f64 { return (x + 1.0) - x; }
#[abi("C")] #[linkExport("ink_fp64_fma_check")]
public func fp64FmaCheck(a: f64, b: f64, c: f64) -> f64 { return a * b + c; }
#[abi("C")] #[linkExport("ink_fp64_divide")]
public func fp64Divide(x: f64, y: f64) -> f64 { return x / y; }
#[abi("C")] #[linkExport("ink_fp32_bits")]
public func fp32Bits(x: f32) -> u32 { return bitCast[u32](x); }
#[abi("C")] #[linkExport("ink_fp64_to_i32")]
public func fp64ToI32(x: f64) -> i32 { return cast[i32](x); }
#[abi("C")] #[linkExport("ink_fp64_to_u32")]
public func fp64ToU32(x: f64) -> u32 { return cast[u32](x); }
)ink";

        const std::array<CodeGenOptLevel, 2> Levels = {CodeGenOptLevel::O0, CodeGenOptLevel::O2};
        for (const CodeGenOptLevel Level : Levels)
        {
            SourceCodegenFixture Fix(HostSpec);
            const std::string Suffix = std::string(codeGenOptLevelName(Level));
            const std::filesystem::path ObjPath = TempDir / ("fp_" + Suffix + Fix.HostSpec.ObjectFileExtension);
            const std::filesystem::path ExePath = TempDir / ("fp_" + Suffix + Fix.HostSpec.ExecutableExtension);
            SCOPED_TRACE(Suffix);
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(FloatSrc, Level, ObjPath));
            if (Fix.HostSpec.Target.os() == target::TargetOS::Windows && Fix.HostSpec.Target.abiEnvironment() == "msvc" && Fix.HostSpec.Target.arch() == target::TargetArch::X86_64)
            {
                ASSERT_EQ(Output.Support.size(), 1U);
                EXPECT_EQ(Output.Support.front().HelperName, "_fltused");
                EXPECT_FALSE(Output.Support.front().PhysicalContract.empty());
            }
            EXPECT_TRUE(Output.PreOptIr.contains("fmul double"));
            EXPECT_TRUE(Output.PreOptIr.contains("llvm.fptosi.sat.i32.f64"));
            EXPECT_TRUE(Output.PreOptIr.contains("llvm.fptoui.sat.i32.f64"));
            EXPECT_TRUE(Output.PreOptIr.contains("fdiv double"));
            EXPECT_TRUE(Output.PostOptIr.contains("fmul double"));
            EXPECT_FALSE(Output.PreOptIr.contains("fmuladd"));
            EXPECT_FALSE(Output.PostOptIr.contains("fmuladd"));
            EXPECT_FALSE(Output.PostOptIr.contains("contract"));

#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, std::filesystem::path(INK_TEST_HOST_FLOAT_DRIVER_OBJ), ExePath));
            expectHostStatus(ExePath, {}, InkHostSuccess);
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
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source, Level, ObjPath));
            EXPECT_TRUE(Output.PreOptIr.contains("sub i32")) << Output.PreOptIr;
#if INK_TEST_CAN_RUN_HOST
            ASSERT_TRUE(linkHostExecutable(ObjPath, std::filesystem::path(INK_TEST_HOST_SUB_DRIVER_OBJ), ExePath));
            expectDifference(ExePath, false);
#endif
        }
    }
} // namespace ink::codegen::test
