#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "../sema/builtin_fixture.h"

#include <algorithm>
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
                const auto Emitted = Fix.compileSourceAndEmitObj(Source, Level, Obj);
                ASSERT_TRUE(Emitted) << core::formatDiagnosticMessage(Emitted.error()).Message;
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

        const hir::HirExpr* buildManualRepeats(sema::SemaSession& Session, hir::HirBuilder& Builder, hir::CleanupScopeId Scope, const hir::HirExpr* A, const hir::HirExpr* B, std::vector<const hir::HirStmt*>& Statements)
        {
            const auto I32 = A->type();
            const auto USize = Session.typeTable().builtinSizeInt(hir::Signedness::Unsigned);
            const auto Span = A->span();
            const auto* Sum = A;
            for (std::uint32_t Count = 0; Count <= 2U; ++Count)
            {
                const auto Array = Session.typeTable().internArray(I32, Count);
                Session.storeComputedLayout({.Type = Array, .ByteSize = std::max(1U, Count) * 4U, .ByteAlign = 4U, .RequiredAlign = 4U});
                const auto Slot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::LocalVar, .Type = Array, .Span = Span, .DeclarationScope = Scope});
                const auto* Add = Builder.buildBinaryArith(hir::HirBinaryOpKind::Add, A, B, I32, Span);
                const std::array Effect = {Builder.buildAssign(hir::AssignmentMode::Update, A, Add, I32, {.Update = {hir::AssignmentUpdateKind::TrivialBitwiseStore}}, {}, Span)};
                const auto* Block = Builder.buildBlock(Builder.pushCleanupScope(Scope), Effect, Span);
                const std::array Args = {Builder.buildStmtExpr(Block, A, Span)};
                const hir::ConstructPlan Plan{.InitKind = hir::ConstructInitKind::ArrayElementsOrRepeat, .ConstructedType = Array};
                const auto* Repeat = Builder.buildConstruct(Plan, hir::HirDestination::slot(Slot), Args, {}, Span, hir::ConstructArrayMode::Repeat);
                Statements.push_back(Builder.buildSlotInit(Slot, Repeat, {}, Span));
                for (std::uint32_t I = 0; I < Count; ++I)
                {
                    const auto Value = sema::ComptimeValue::makeUnsignedInt(USize, *core::IntegerBits::fromUnsigned(static_cast<std::uint32_t>(Session.target().pointerWidth()), I));
                    const auto* Index = Builder.buildConstVal(Session.constValPool().intern(Value), USize, hir::PlaceCategory::Rvalue, Span);
                    const auto* Ref = Builder.buildSlotRef(Slot, Array, hir::PlaceCategory::ConstPlace, Span);
                    const auto* Read = Builder.buildArrayOrSliceIndex(Ref, Index, I32, hir::PlaceCategory::ConstPlace, hir::BoundsCheckMode::Checked, hir::PackedAccess::Aligned, Span);
                    Sum = Builder.buildBinaryArith(hir::HirBinaryOpKind::Add, Sum, Read, I32, Span);
                }
            }
            return Sum;
        }

        ::testing::AssertionResult buildManualSubAndEmitObj(bool MutateToAdd, CodeGenOptLevel OptLevel, const std::filesystem::path& OutObj, DiffOperation& Operation, bool WithStatementExpressions = false, bool WithRepeats = false)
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
                if (WithRepeats)
                {
                    Op = buildManualRepeats(Session, Builder, BodyScope, RefA, RefB, Stmts);
                }
                if (WithStatementExpressions)
                {
                    const auto DeferWrite = [&](hir::CleanupScopeId Scope, const hir::HirExpr* Target, const hir::HirExpr* Value)
                    {
                        const auto Cleanup = Builder.pushCleanupScope(Scope, hir::CleanupScopeFlags::DeferBoundary);
                        const std::array Writes = {Builder.buildAssign(hir::AssignmentMode::Update, Target, Value, Value->type(), {.Update = {hir::AssignmentUpdateKind::TrivialBitwiseStore}}, {}, Span)};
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
                    Stmts.push_back(Builder.buildAssign(hir::AssignmentMode::Update, Place, RefA, I32, {.Update = {hir::AssignmentUpdateKind::TrivialBitwiseStore}}, {}, Span));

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

    // mem-union-pod. An enum excludes bitwise copy but the owning replacement must transfer the active integer once.
    TEST(CodeGenHostExecutionTest, TransfersNonPlainUnionAsOneValue)
    {
        expectSubDriverValue(R"ink(
enum E { case A; }
union U { var n: i32; var e: E; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var u = U(n = 1);
    u = U(n = u.n + 1);
    return u.n;
}
)ink",
                             2);
    }

    // drop-rebuild: the explicit drop observes the original object. After
    // rebuilding it and moving one field, lexical cleanup sees its successor.
    TEST(CodeGenHostExecutionTest, RebuildsAfterExplicitDestructionAndManualFieldMove)
    {
        const auto* Source = R"ink(
struct Item {
    var trace: *i32;
    var n: i32;
    func __deinit__(&self) -> void { *self.trace = *self.trace * 10 + self.n; }
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var trace: i32 = 0;
    {
        var item = Item(&trace, a);
        const address = &item;
        item.__deinit__();
        if (trace != a) { _ = new[address] Item(&trace, 0); return -1; }
        _ = new[address] Item(&trace, b);
        const n = move(item.n);
        _ = new[&item.n] i32(n + 1);
    }
    return trace;
}
)ink";
        expectSubDriverValue(Source, 95);
    }

    // mem-new-delete. Placement computes its address once before arguments, and typed null deletion skips destruction.
    TEST(CodeGenHostExecutionTest, AllocatesReinitializesAndDeletesObjects)
    {
        const auto* Source = R"ink(
struct Guard {
    var counter: *i32;
    func __deinit__(&self) -> void { *self.counter += 1; }
}
func address(p: *i32, count: *i32) -> *i32 { *count += 1; return p; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var n: i32 = 0;
    const p = new i32(a + b);
    const first = *p;
    const q = new[address(p, &n)] i32(first + n);
    const second = *q;
    delete q;
    const g = new Guard(&n);
    delete g;
    const nil: *Guard = nullptr;
    delete nil;
    return first * 10000 + second * 100 + n;
}
)ink";
        expectSubDriverValue(Source, 13 * 10000 + 14 * 100 + 2);
    }

    // basic-global-init. Circular relocations must link before entry, and the
    // addend on a nested array element must include both padding and stride.
    TEST(CodeGenHostExecutionTest, StaticRelocationsIncludeSubobjectOffsets)
    {
        const auto* Source = R"ink(
struct State {
    const id: i32;
    const next: *const State;
}
const StateA: State = State(id = 1, next = &StateB);
const StateB: State = State(id = 2, next = &StateA);
struct Data {
    const tag: u8;
    const items: array[i32, 3];
}
const Third: *const i32 = comptime(&Values.items[2]);
const Values: Data = Data(tag = 1, items = [41, 42, 43]);
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return (*StateA.next).id * 1000 + (*StateB.next).id * 100 + *Third;
}
)ink";
        expectSubDriverValue(Source, 2143);
    }

    // ct-materialize. Exercise static and function-local address requests.
    // Equal readonly payloads still have distinct observable symbol addresses.
    TEST(CodeGenHostExecutionTest, ReadonlyCopiesRemainAddressDistinct)
    {
        const auto* Source = R"ink(
comptime const First: i32 = 21;
comptime const Second: i32 = 21;
const Left: *const i32 = &First;
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const right = addrOf(Second);
    if (right == Left) { return 0; }
    return *Left + *right;
}
)ink";
        expectSubDriverValue(Source, 42);
    }

    // ct-materialize. Both a pointer and a nonempty view keep their local
    // immutable snapshots alive after the declaring functions return.
    TEST(CodeGenHostExecutionTest, LocalReadonlySnapshotsSurviveReturn)
    {
        const auto* Source = R"ink(
func address() -> *const i32 {
    comptime const n: i32 = 21;
    return &n;
}
func items() -> slice[i32] {
    comptime const a: array[i32, 2] = [7, 8];
    return a;
}
func read(n: &const i32) -> i32 { return n; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    comptime const n: i32 = 13;
    const p = address();
    const v = items();
    return *p * 10000 + v[1] * 100 + read(n);
}
)ink";
        expectSubDriverValue(Source, 210813);
    }

    // basic-global-init. Two static-field symbols sharing a source name
    // belong to different nominal hosts. Use one as a view and one by address.
    TEST(CodeGenHostExecutionTest, StaticFieldRelocationsRespectTheirOwner)
    {
        const auto* Source = R"ink(
struct Left {
    static const View: slice[i32] = Left.Data;
    static const Data: array[i32, 2] = [7, 8];
}
struct Right {
    static comptime const Data: i32 = 21;
    static comptime const Items: array[i32, 2] = [11, 13];
}
const Pointer: *const i32 = &Right.Data;
const ItemsView: slice[i32] = Right.Items;
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return Left.View[1] * 10000 + *Pointer * 100 + ItemsView[1];
}
)ink";
        expectSubDriverValue(Source, 82113);
    }

    // mem-new-delete. Both buffer calls bind the capacity and arguments once, including the zero-capacity path.
    TEST(CodeGenHostExecutionTest, RawBuffersHaveIndependentSlotsAndCanonicalEmptyStorage)
    {
        const auto* Source = R"ink(
func capacity(count: *i32, n: usize) -> usize { *count += 1; return n; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var n: i32 = 0;
    const empty = allocBuffer[i32](capacity(&n, 0));
    freeBuffer[i32](empty);
    const data = allocBuffer[i32](cap = capacity(&n, 2));
    _ = new[&data[0]] i32(a);
    _ = new[&data[1]] i32(b);
    const total = data[0] * 100 + data[1] * 10 + n;
    freeBuffer[i32](buf = data);
    return total;
}
)ink";
        expectSubDriverValue(Source, 942);
    }

    // mem-new-delete. Check capacity before multiplication even when usize multiplication would wrap to zero.
    TEST(CodeGenHostExecutionTest, RawBufferOverflowTrapsBeforeAllocation)
    {
        const auto* Source = R"ink(
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    _ = allocBuffer[i32](cast[usize](-1));
    return a + b;
}
)ink";
        expectSubDriverStatus(Source, {"trap"}, InkHostTrapBase + static_cast<int>(hir::HirTrapKind::OutOfMemory));
    }

    // op-optional-chain. The same receiver feeds all suffixes, and skipped callbacks, indices and fallback expressions leave no effects.
    TEST(CodeGenHostExecutionTest, NullableSuffixesSkipAllLaterEffects)
    {
        const auto* Source = R"ink(
struct Node {
    var next: *Node;
    var n: i32;
    var callback: func_ptr(*i32) -> void;
    func get(&const self) -> i32 { return self.n; }
}
func bump(p: *i32) -> void { *p += 1; }
func visit(p: *Node, log: *i32) -> *Node { *log += 10; return p; }
func fallback(log: *i32) -> i32 { *log += 100; return 7; }
func index(log: *i32) -> usize { *log += 1000; return 0; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var log: i32 = 0;
    var tail = Node(nullptr, a, bump);
    var head = Node(&tail, b, nullptr);
    const nil: *Node = nullptr;
    const p = visit(&head, &log)?.next;
    const first = p?.get() orelse fallback(&log);
    const second = visit(nil, &log)?.next?.n orelse fallback(&log);
    p?.callback?.(&log);
    head.callback?.(&log);
    nil?.callback?.(&log);
    const empty: *array[i32, 1] = nullptr;
    const third = empty?.[index(&log)] orelse b;
    const chosen = p?.next orelse &head;
    return log * 10000 + first * 1000 + second * 100 + third * 10 + chosen->n;
}
)ink";
        expectSubDriverValue(Source, 121 * 10000 + 9 * 1000 + 7 * 100 + 4 * 10 + 4);
    }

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

    // Each manual [a += b; N] source runs once, even at zero. The slots retain 17, 21, 21 while a ends at 21.
    TEST(CodeGenHostExecutionTest, ManualArrayRepeatCountsZeroOneTwo)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Stem(codeGenOptLevelName(Level));
            const auto Obj = Temp.path() / (Stem + Spec.ObjectFileExtension);
            DiffOperation Operation = DiffOperation::Missing;
            ASSERT_TRUE(buildManualSubAndEmitObj(false, Level, Obj, Operation, false, true));
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / (Stem + Spec.ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {"value", "80"}, InkHostSuccess);
#endif
        }
    }

    // Repeat evaluation, zero-length spread, tuple projections and mutable view updates all share the original storage.
    TEST(CodeGenHostExecutionTest, ArrayRepeatAndViewWritesAtO0AndO2)
    {
        constexpr auto Source = R"ink(
func tick(p: *i32) -> i32 { *p += 1; return *p; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var n: i32 = 0;
    var empty: array[i32, 0] = [tick(&n); 0];
    const one: array[i32, 1] = [tick(&n); 1];
    var two: array[i32, 2] = [tick(&n); 2];
    const view: mut_slice[i32] = two;
    view[1] += a;
    const joined: array[i32, 4] = [one..., empty..., two..., b];
    const pair = (joined[0], joined[1]);
    return n * 10000 + pair[0] * 1000 + pair[1] * 100 + joined[2] * 10 + joined[3];
}
)ink";
        expectSubDriverValue(Source, 30000 + 2000 + 300 + 120 + 4);
    }

    // op-index-protocol. Value reads use a setter once, whereas mutable references update their saved place directly.
    TEST(CodeGenHostExecutionTest, SavesCompoundIndexArgumentsAtO0AndO2)
    {
        constexpr auto Source = R"ink(
struct Cell {
    var n: i32 = 0;
    var writes: i32 = 0;
    func __getitem__(&const self, i: usize) -> i32 { return self.n; }
    func __setitem__(&self, v: i32, i: usize) -> void { self.n = v; self.writes += 1; }
    func __getitem__(&self, key: bool) -> &i32 { return self.n; }
}
func key(ticks: &i32) -> usize { ticks += 1; return 0; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var calls: i32 = 0;
    var c = Cell();
    c[key(calls)] = a;
    c[key(calls)] += b;
    c[true] += 1;
    return calls * 1000 + c.writes * 100 + c.n;
}
)ink";
        expectSubDriverValue(Source, 2214);
    }

    // place-category. Reference leaves are read on writeback. Value leaves and target indexes must be captured before any write.
    TEST(CodeGenHostExecutionTest, TupleSnapshotsAndSavedLocationsAtO0AndO2)
    {
        expectSubDriverValue(R"ink(
func pair() -> tuple[i32, i32] { return (3, 4); }
func unit() -> tuple[] { return (); }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(x: i32, y: i32) -> i32 {
    var a: i32 = 1;
    var b: i32 = 2;
    (a, b) = (b, a);
    const first = a * 10 + b;
    const refs: tuple[&i32, &i32] = (b, a);
    (a, b) = refs;
    var t = pair();
    (t[1], t[0]) = t;
    var i: usize = 0;
    var arr: array[i32, 2] = [0, 0];
    (i, arr[i]) = (1, 7);
    (a, b) = (move(b), move(a));
    () = unit();
    return first * 100000 + a * 10000 + b * 1000 + t[0] * 100 + t[1] * 10 + arr[0];
}
)ink",
                             2111437);
    }

    // op-index-protocol. Locate the writable getter and evaluate the setter key before RHS evaluation, and invoke the setter only during writeback.
    TEST(CodeGenHostExecutionTest, TupleAssignmentIndexesRunOnceAtO0AndO2)
    {
        expectSubDriverValue(R"ink(
struct Cell {
    var log: *i32;
    var n: i32;
    func __getitem__(&self, key: bool) -> &i32 { *self.log = *self.log * 10 + 1; return self.n; }
    func __setitem__(&self, v: i32, key: usize) -> void { *self.log = *self.log * 10 + 4; self.n += v; }
}
func next(log: *i32) -> usize { *log = *log * 10 + 2; return 0; }
func rhs(log: *i32) -> tuple[i32, i32] { *log = *log * 10 + 3; return (5, 7); }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(x: i32, y: i32) -> i32 {
    var log: i32 = 0;
    var c = Cell(&log, 0);
    (c[true], c[next(&log)]) = rhs(&log);
    return log * 100 + c.n;
}
)ink",
                             123412);
    }

    // op-index-protocol. Copy a value key during location, borrow the original for the other setter and drop each once.
    TEST(CodeGenHostExecutionTest, TupleSetterArgumentLifetimes)
    {
        expectSubDriverValue(R"ink(
var trace: i32 = 0;
struct Key {
    var code: i32;
    func __copy__(&const self) -> Key { trace = trace * 10 + 1; return Key(4); }
    func __deinit__(&self) -> void { trace = trace * 10 + self.code; }
}
struct Owned {
    func __setitem__(&self, v: array[u8, 1], key: Key) -> void { trace = trace * 10 + 3; }
}
struct Borrowed {
    var original: usize;
    func __setitem__(&self, v: array[u8, 1], key: &const Key) -> void {
        if (ptrAddr(&key) == self.original) { trace = trace * 10 + 5; }
    }
}
func rhs() -> u8 { trace = trace * 10 + 2; return 1; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(x: i32, y: i32) -> i32 {
    {
        var key = Key(6);
        var a = Owned();
        var b = Borrowed(ptrAddr(&key));
        (a[key], b[key]) = ([rhs()], [rhs()]);
    }
    return trace;
}
)ink",
                             1223456);
    }

    // op-protocol-table. The getter selects the old slot before rhs changes the selected side.
    TEST(CodeGenHostExecutionTest, EvaluatesProtocolReceiverExactlyOnceAtO0AndO2)
    {
        constexpr auto Source = R"ink(
struct Slot {
    var n: i32 = 1;
    func __iadd__(&self, v: i32) -> void { self.n += v; }
    func __neg__(&const self) -> i32 { return -self.n; }
    func __contains__(&const self, v: i32) -> bool { return self.n == v; }
    func __add__(&const self, v: i32) -> i32 { return self.n + v; }
}
struct Selector {
    var left: Slot = Slot();
    var right: Slot = Slot();
    var useRight: bool = false;
    func __getitem__(&self, i: usize) -> &Slot {
        if (self.useRight) { return self.right; }
        return self.left;
    }
}
func rhs(c: &Selector) -> Slot { c.useRight = true; return Slot(n = 7); }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var c = Selector();
    c[0] += rhs(c).n;
    if (8 in c.left) { return (c.left + b) * 100 - (-c.right); }
    return -1;
}
)ink";
        expectSubDriverValue(Source, 1201);
    }

    // Static slice relocation must point at its forward-declared array and use the element stride.
    TEST(CodeGenHostExecutionTest, LoadsStaticViewAtO0AndO2)
    {
        constexpr auto Source = R"ink(
const view: slice[i32] = words;
const words: array[i32, 2] = [7, 11];
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 { return view[0] * a + view[1] * b; }
)ink";
        expectSubDriverValue(Source, 7 * 9 + 11 * 4);
    }

    // The index is known only at run time and must pass through the checked subscript path.
    TEST(CodeGenHostExecutionTest, TrapsArrayBoundsAtO0AndO2)
    {
        constexpr auto Source = R"ink(
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const data = [a, b];
    return data[cast[usize](b)];
}
)ink";
        expectSubDriverStatus(Source, {"trap"}, InkHostTrapBase + 2);
    }

    // op-index-protocol. A value getter and a borrowed getter both use user-defined compound operations before writeback.
    TEST(CodeGenHostExecutionTest, InvokesCompoundProtocolsOnSavedIndexValues)
    {
        expectSubDriverValue(R"ink(
var trace: i32 = 0;
func key() -> usize { trace = trace * 10 + 1; return 0; }
func rhs() -> i32 { trace = trace * 10 + 2; return 2; }
struct Slot {
    var n:i32;
    func __iadd__(&self, v:i32) -> void { trace = trace * 10 + 4; self.n += v; }
}
struct Bag {
    var cell:Slot;
    func __getitem__(&self, i:usize) -> Slot { trace = trace * 10 + 3; return self.cell; }
    func __setitem__(&self, v:Slot, i:usize) -> void { trace = trace * 10 + 5; self.cell = v; }
}
struct Item {
    var n:i32;
    func __copy__(&const self) -> Item { return Item(self.n * 2); }
    func __assign__(&self, v:&const Item) -> void { self.n = v.n; }
    func __add__(&const self, v:i32) -> Item { return Item(self.n + v); }
}
struct Other {
    var cell:Item;
    func __getitem__(&self, i:usize) -> &const Item { return self.cell; }
    func __setitem__(&self, v:Item, i:usize) -> void { self.cell = v; }
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a:i32, b:i32) -> i32 {
    var x = Bag(Slot(a));
    x[key()] += rhs();
    if (x.cell.n != a + 2) { return 0; }
    var y = Other(Item(b));
    y[0] += 2;
    if (y.cell.n != b * 2 + 2) { return 1; }
    return trace;
}
)ink",
                             12345);
    }

    // mem-union-plain. Replacement clears high bytes after reading the old value, while a field write preserves them.
    TEST(CodeGenHostExecutionTest, ZeroesOnlyFreshPlainUnionValues)
    {
        expectSubDriverValue(R"ink(
#[repr("C")] union U { var small:u8 = 3; var bytes:array[u8, 8]; }
func make() -> U { return U(small = 9); }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a:i32, b:i32) -> i32 {
    var u = U(bytes = [1; 8]);
    u.small = 5;
    var c = u;
    if (c.bytes[0] != 5 || c.bytes[1] != 1 || c.bytes[7] != 1) { return 1; }
    u = U(small = u.small);
    if (u.bytes[0] != 5 || u.bytes[1] != 0 || u.bytes[7] != 0) { return 2; }
    c = U(small = 7);
    if (c.bytes[0] != 7 || c.bytes[7] != 0) { return 3; }
    c = make();
    if (c.bytes[0] != 9 || c.bytes[7] != 0) { return 4; }
    const p = new U();
    const ok = (*p).bytes[0] == 3 && (*p).bytes[7] == 0;
    delete p;
    if (!ok) { return 5; }
    return 0;
}
)ink",
                             0);
    }

    // mem-raii-move. A resident rebuilt via a saved address is manually owned until the binding is assigned again.
    TEST(CodeGenHostExecutionTest, ReusesMovedStorageWithoutReactivatingTheBinding)
    {
        expectSubDriverValue(R"ink(
var trace: i32 = 0;
struct Guard {
    var id:i32;
    func __deinit__(&self) -> void { trace = trace * 10 + self.id; }
}
func reuseSlot(restore: bool) -> i32 {
    trace = 0;
    {
        var x = Guard(id = 1);
        const p = &x;
        var y = move(x);
        _ = new[p] Guard(id = 2);
        _ = (*p).id;
        (*p).__deinit__();
        if (restore) { x = Guard(id = 3); }
    }
    return trace;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a:i32, b:i32) -> i32 {
    if (reuseSlot(false) != 21) { return 1; }
    return reuseSlot(true);
}
)ink",
                             213);
    }

    // drop-order. The moved guard must drop once at the inner block exit, before the outer block observes its counter.
    TEST(CodeGenHostExecutionTest, DropsOnlyTheLiveGuardAtTheInnerExit)
    {
        constexpr auto Source = R"ink(struct Guard {
    var counter: *i32;

    func __deinit__(&self) -> void {
        *self.counter += 1;
    }
}

#[abi("C")] #[linkExport("ink_drop")]
func checkDrop(x: i32) -> i32 {
    var n: i32 = 0;
    var seen: i32 = 0;
    {
        var first = Guard(&n);
        {
            var second = move(first);
            *second.counter = x;
        }
        seen = n;
    }
    return 10 * seen + n;
})ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Stem(codeGenOptLevelName(Level));
            SCOPED_TRACE(Stem);
            SourceCodegenFixture Fix(Spec);
            const auto Obj = Temp.path() / (Stem + Spec.ObjectFileExtension);
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj));
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / (Stem + Spec.ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_DROP_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {}, InkHostSuccess);
#endif
        }
    }

    // Delegation and the field default run once before the complete-object hook, which observes the initialized field.
    TEST(CodeGenHostExecutionTest, DelegationCompletesOnlyTheOutermostObject)
    {
        expectSubDriverValue(R"ink(
struct Counter {
    var n: i32 = 1;
    var x: i32;
    func __construct__(&self, x: i32) -> void { self.x = x + self.n; }
    func __construct__(&self) -> void { self.__construct__(5); }
    func __init__(&self) -> void { self.x += 10; }
    func read(&const self) -> i32 { return self.x; }
}
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var x = Counter();
    var y = Counter(a);
    return 100 * x.read() + y.read();
}
)ink",
                             1620);
    }

    // Synthesized copies preserve the post-hook state. A user copy explicitly constructing its result runs that constructor's hook exactly once.
    TEST(CodeGenHostExecutionTest, CopiesDoNotRepeatInitializationHooks)
    {
        expectSubDriverValue(R"ink(
struct Plain {
    var x: i32;
    func __init__(&self) -> void { self.x += 1; }
}
struct Custom {
    var x: i32;
    func __init__(&self) -> void { self.x += 1; }
    func __copy__(&const self) -> Self { return Custom(self.x); }
}
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var x = Plain(1);
    var y = Plain(x);
    var z = y;
    var v = Custom(1);
    var w = v;
    return 100 * y.x + 10 * z.x + w.x;
}
)ink",
                             223);
    }

    // Constructing a reference field stores the incoming address, so a write during cleanup updates the original argument.
    TEST(CodeGenHostExecutionTest, ReferenceFieldBindsBeforeDestruction)
    {
        expectSubDriverValue(R"ink(
struct Watch {
    const value: &i32;
    func __construct__(&self, x: &i32) -> void { self.value = x; }
    func __construct__(&self, x: &i32, y: &i32) -> void { self.__construct__(y); }
    func __deinit__(&self) -> void { self.value += 10; }
}
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var x: i32 = 1;
    var y: i32 = 2;
    { const w = Watch(y = x, x = y); }
    return x + y;
}
)ink",
                             13);
    }

    // A by-value source calls the copy protocol once while an implicit return transfers the original slot without dropping it.
    TEST(CodeGenHostExecutionTest, ExplicitCopyAndImplicitReturnMove)
    {
        expectSubDriverValue(R"ink(
struct Mark {
    var log: *i32;
    func __copy__(&const self) -> Self {
        *self.log += 10;
        return Mark(self.log);
    }
    func __deinit__(&self) -> void { *self.log += 1; }
}
func make(p: *i32) -> Mark { var first = Mark(p); return first; }
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var n: i32 = 0;
    {
        var source = make(&n);
        var copy = source;
    }
    return n;
}
)ink",
                             12);
    }

    // Each discarded owned value dies at its statement. Reading a place does not copy it, and an anonymous binding survives to scope exit.
    TEST(CodeGenHostExecutionTest, DiscardedValuesAndAnonymousBindingsHaveDifferentLifetimes)
    {
        expectSubDriverValue(R"ink(
struct Mark {
    var log: *i32;
    var id: i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.id; }
}
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var log: i32 = 0;
    var seen: i32 = 0;
    {
        var guard = Mark(&log, 4);
        _ = guard;
        Mark(&log, 1);
        var _ = Mark(&log, 3);
        _ = Mark(&log, 2);
        seen = log;
    }
    return 10000 * seen + log;
}
)ink",
                             121234);
    }

    // An unnamed rest is left in the host while the first and last components become independent owning slots.
    TEST(CodeGenHostExecutionTest, TupleBindingDropsOnlyUnboundRestAtStatementEnd)
    {
        expectSubDriverValue(R"ink(
struct Mark {
    var log: *i32;
    var id: i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.id; }
}
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var log: i32 = 0;
    var seen: i32 = 0;
    {
        var pair = (Mark(&log, 1), Mark(&log, 2), Mark(&log, 3));
        var (first, ..., last) = move(pair);
        seen = log;
    }
    return 1000 * seen + log;
}
)ink",
                             2231);
    }

    // The unselected field dies at statement end. The selected field survives until the receiving scope exits.
    TEST(CodeGenHostExecutionTest, TemporaryFieldMovePreservesSiblingCleanup)
    {
        expectSubDriverValue(R"ink(
struct Mark {
    var log: *i32;
    var id: i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.id; }
}
struct Pair { var left: Mark; var right: Mark; }
func make(p: *i32) -> Pair { return Pair(Mark(p, 1), Mark(p, 2)); }
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var n: i32 = 0;
    var seen: i32 = 0;
    {
        var selected = make(&n).left;
        seen = n;
    }
    return 100 * seen + n;
}
)ink",
                             221);
    }

    // An invalid outer projection traps before a later index has a chance to divide by zero.
    TEST(CodeGenHostExecutionTest, NestedTemporaryProjectionChecksEachIndexBeforeContinuing)
    {
        expectSubDriverStatus(R"ink(
struct Item { var n: i32; }
func second(zero: i32) -> usize { return cast[usize](1 / zero); }
#[abi("C")] #[linkExport("ink_sub")]
public func selectItem(a: i32, b: i32) -> i32 {
    const chosen = [[Item(a)], [Item(b)]][cast[usize](b)][second(a - a)];
    return chosen.n;
}
)ink",
                              {"trap"}, InkHostTrapBase + static_cast<int>(hir::HirTrapKind::BoundsCheck));
    }

    // The dynamic index has one effect, and both extraction and reverse destruction read its saved slot.
    TEST(CodeGenHostExecutionTest, TemporaryArrayMoveEvaluatesIndexOnce)
    {
        expectSubDriverValue(R"ink(
struct Mark {
    var log: *i32;
    var id: i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.id; }
}
func choose(p: *i32) -> usize { *p += 1; return 1; }
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var n: i32 = 0;
    var count: i32 = 0;
    {
        var selected = [Mark(&n, 1), Mark(&n, 2), Mark(&n, 3)][choose(&count)];
    }
    return 1000 * count + n;
}
)ink",
                             1312);
    }

    // Only the taken arm owns an argument temporary, and its destructor runs before entering the if body.
    TEST(CodeGenHostExecutionTest, TemporaryBorrowRespectsShortCircuit)
    {
        expectSubDriverValue(R"ink(
struct Mark {
    var log: *i32;
    func __deinit__(&self) -> void { *self.log += 1; }
}
func check(m: &const Mark) -> bool { return *m.log == 0; }
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var n: i32 = 0;
    if (a == 0 && check(Mark(&n))) { return 80; }
    if (a != 0 && check(Mark(&n))) { return n; }
    return 90;
}
)ink",
                             1);
    }

    // A switch destroys arm locals, the reached argument temporary and the
    // header binding in that order on normal, break and return edges.
    TEST(CodeGenHostExecutionTest, SwitchKeepsOnlyReachedScrutineeTemporaries)
    {
        expectSubDriverValue(R"ink(
struct Mark {
    var log: *i32;
    var id: i32;
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.id; }
}
func check(m: &const Mark) -> bool { return *m.log == 0; }
func once(mode: i32, log: *i32) -> void {
    switch (var header = Mark(log, 9); mode != 0 && check(Mark(log, 1))) {
        case true: {
            var arm = Mark(log, 2);
            if (mode == 1) { break; }
            if (mode == 2) { return; }
        }
        default: { var arm = Mark(log, 3); }
    }
    *log = *log * 10 + 4;
}
#[abi("C")] #[linkExport("ink_sub")]
public func f(a: i32, b: i32) -> i32 {
    var n: i32 = 0;
    once(0, &n);
    if (n != 394) { return n + 30000; }
    n = 0;
    once(1, &n);
    if (n != 2194) { return n + 10000; }
    n = 0;
    once(2, &n);
    if (n != 219) { return n + 20000; }
    n = 0;
    once(3, &n);
    return n;
}
)ink",
                             2194);
    }

    // Both paths copy-initialize y and then copy-assign it. Only a live x
    // invokes the move protocol and destroys an independent RHS object.
    TEST(CodeGenHostExecutionTest, AssignmentKeepsIdentityAndCleansOwnedSource)
    {
        expectSubDriverValue(R"ink(
struct Mark {
    var log: *i32;
    func __copy__(&const self) -> Self {
        *self.log += 1000;
        return Mark(self.log);
    }
    func __assign__(&self, other: &const Self) -> void { *self.log += 100; }
    func __move_assign__(&self, other: &Self) -> void { *self.log += 10; }
    func __deinit__(&self) -> void { *self.log += 1; }
}
func make(p: *i32) -> Mark { return Mark(p); }
func run(live: bool) -> i32 {
    var n: i32 = 0;
    {
        var x: Mark;
        if (live) { x = make(&n); }
        x = make(&n);
        var y: Mark;
        y = x;
        y = x;
        y = move(y);
    }
    return n;
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    return 10000 * run(a < b) + run(a > b);
}
)ink",
                             11021113);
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
    // conv-cast. Distinguish signed and unsigned narrow enum storage, prefer
    // identity copy over a same-type protocol, and preserve literal ranking.
    TEST(CodeGenHostExecutionTest, ExecutesUserConversionsAndRestoresEnumTags)
    {
        expectSubDriverValue(R"ink(
enum Negative { case N = -7, P = 42; }
enum Positive { case P = 255; }
struct Token {
    var n: i32;
    static func __cast_from__(x: u8) -> Self { return Token(cast[i32](x) + 1); }
    static func __cast_from__(x: &const Self) -> Self { return Token(99); }
    func __copy__(&const self) -> Self { return Token(self.n * 2); }
}
using Alias = Token;
func decode(x: Negative, y: Positive) -> i32 { return cast[i32](x) + cast[i32](y); }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const t = cast[Alias](17);
    const copy = cast[Token](t);
    return decode(Negative.N, Positive.P) + copy.n;
}
)ink",
                             284);
    }

    // A pointer step uses the complete element stride, including padding.
    // The read-only pointer and its byte address survive a round trip.
    TEST(CodeGenHostExecutionTest, StepsByAlignedElementAndRoundTripsPointer)
    {
        expectSubDriverValue(R"ink(
#[align(16)] struct Cell { var value: i32; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var cells: array[Cell, 2] = [Cell(3), Cell(8)];
    const p = &cells[0];
    const end = p.add(2);
    const last = end.add(-1);
    last->value += 4;
    const view = (*const Cell).fromAddr(last.addr());
    const bytes: *const u8 = ptrData(view);
    if (bytes.addr() != p.addr() + 16) { return -1; }
    return cells[0].value * 100 + view->value;
}
)ink",
                             312);
    }

    // branch-result-type and flow-switch. Select the packed arm, then dispatch a sparse negative enum exactly once.
    TEST(CodeGenHostExecutionTest, SelectsPackedFieldAndSparseVariantAtO0AndO2)
    {
        expectSubDriverValue(R"ink(
#[tag(i8)] enum Mode { case First = -3, Last = 12; }
#[packed] struct Packet { var prefix: u8; var value: i32; }
func chooseTag(counter: &i32) -> Mode { counter += 1; return Mode.First; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var p = Packet(1, a);
    var count: i32 = 0;
    (if (a > b) p.value else count) += b;
    switch (chooseTag(count)) {
        case Mode.Last: { return 0; }
        case Mode.First: { return count * 100 + p.value; }
    }
}
)ink",
                             113);
    }

    // op-collection-literal. One source per repeat, including zero. By-value pushes own copies and borrowed pushes share a place.
    TEST(CodeGenHostExecutionTest, CountsListRepeatCopiesAndBorrowedIdentity)
    {
        expectSubDriverValue(R"ink(
struct Mark {
    var log: *i32;
    func __copy__(&const self) -> Self { *self.log += 10; return Mark(self.log); }
    func __deinit__(&self) -> void { *self.log += 1; }
}
func source(log: *i32) -> Mark { *log += 100; return Mark(log); }
struct Owned {
    var n: i32;
    static func __list_builder__(capacity: usize) -> ValueSink { return ValueSink(cast[i32](capacity)); }
}
struct ValueSink {
    var count: i32;
    func __list_push__(&self, m: Mark) -> void { self.count += 1; }
    func __list_finish__(&self) -> Owned { return Owned(self.count); }
}
struct Borrowed {
    var n: i32;
    static func __list_builder__(capacity: usize) -> RefSink { return RefSink(nullptr, 0); }
}
struct RefSink {
    var first: *const Mark;
    var count: i32;
    func __list_push__(&self, m: &const Mark) -> void {
        if (self.first == nullptr) { self.first = &m; }
        if (self.first == &m) { self.count += 1; }
    }
    func __list_finish__(&self) -> Borrowed { return Borrowed(self.count); }
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var trace: i32 = 0;
    const x: Owned = [source(&trace); 0];
    const y: Owned = [source(&trace); 1];
    const z: Owned = [source(&trace); 2];
    const w: Borrowed = [source(&trace); 2];
    var l = Mark(&trace);
    const s: Borrowed = [l; 2];
    const t: Owned = [l; 2];
    return 100 * trace + x.n + y.n + z.n + w.n + s.n + t.n;
}
)ink",
                             44814);
    }

    // Dictionary entries never deduplicate at the call site. List builders consume fixed projections in order.
    TEST(CodeGenHostExecutionTest, RunsCollectionBuildersAndFixedProjections)
    {
        expectSubDriverValue(R"ink(
struct Sink {
    var n: i32;
    static func __map_builder__(capacity: usize) -> Sink { return Sink(cast[i32](capacity)); }
    func __map_insert__(&self, k: i32, v: &const i32) -> void { self.n = self.n * 100 + k * 10 + v; }
    func __map_finish__(&self) -> Sink { return Sink(self.n); }
    static func __list_builder__(capacity: usize) -> Sink { return Sink(cast[i32](capacity)); }
    func __list_push__(&self, v: i32) -> void { self.n = self.n * 10 + v; }
    func __list_finish__(&self) -> Sink { return Sink(self.n); }
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    const data: array[i32, 2] = [a, b];
    const x: Sink = [1: a, 1: b];
    const y: Sink = [3, data..., 7];
    const empty: Sink = [:];
    const none: Sink = [];
    return x.n + y.n + empty.n + none.n;
}
)ink",
                             65861);
    }

    // op-builtin-eq-string. A right-side call replaces the left string before concatenation and comparison load it.
    TEST(CodeGenHostExecutionTest, ReadsStringPlaceAfterRightSideEffects)
    {
        expectSubDriverValue(R"ink(
func reset(value: &string) -> string {
    value = "B" + value;
    return "X";
}
func replace(value: &string) -> string {
    value = "changed";
    return "changed";
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var s: string = "A";
    const result = s + reset(s);
    if (result != "BAX") { return 1; }
    if (s != replace(s)) { return 2; }
    return a + b;
}
)ink",
                             13);
    }

    // op-builtin-eq-string. Unequal lengths skip every element. A mismatch skips subsequent tuple components and array items.
    TEST(CodeGenHostExecutionTest, ShortCircuitsNestedSequenceComparisons)
    {
        expectSubDriverValue(R"ink(
struct Item {
    var trace: *i32;
    var n: i32;
    func __eq__(&const self, rhs: &const Self) -> bool {
        *self.trace = *self.trace * 10 + self.n;
        return self.n == rhs.n;
    }
}
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var visits: i32 = 0;
    var x: array[Item, 3] = [Item(&visits, a), Item(&visits, b), Item(&visits, 1)];
    var y: array[Item, 3] = [Item(&visits, a), Item(&visits, 3), Item(&visits, 2)];
    const single: array[Item, 1] = [Item(&visits, a)];
    const shortView: slice[Item] = single;
    const left: mut_slice[Item] = x;
    const right: slice[Item] = y;
    if (left == shortView || visits != 0) { return 1; }
    if ((1, x) == (2, y) || visits != 0) { return 2; }
    if (x == y || visits != 94) { return 3; }
    if (!(left != right) || visits != 9494) { return 4; }
    if (right != y || visits != 9494932) { return 5; }
    return visits;
}
)ink",
                             9494932);
    }

    // A nontrivial array backing a temporary view lives through all argument evaluation and drops after the call.
    TEST(CodeGenHostExecutionTest, KeepsArrayAliveWhenPassingTemporaryView)
    {
        expectSubDriverValue(R"ink(
struct Mark { var log: *i32; func __deinit__(&self) -> void { *self.log += 1; } }
func read(s: slice[Mark]) -> i32 { return *s[0].log; }
#[abi("C")] #[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32 {
    var trace: i32 = 0;
    const saved = read([Mark(&trace), Mark(&trace)]);
    return saved * 10 + trace;
}
)ink",
                             2);
    }
} // namespace ink::codegen::test
