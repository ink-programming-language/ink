#include "codegen_test_helpers.h"

#include <array>

namespace ink::codegen::test
{
    namespace
    {
        struct IsolatedManualBodyCase
        {
                core::SourceManager Sources;
                core::CollectingDiagnosticConsumer Collector;
                core::DiagnosticEngine Diagnostics;
                core::ScopedDiagnosticConsumer Subscription;
                frontend::FrontendContext Frontend;
                sema::SemaContext Context;
                std::unique_ptr<sema::SemaSession> Session;
                core::SourceId SrcId;
                sema::ModuleId ModId;
                hir::TypeId I32;
                hir::DefId FuncDef;
                hir::SemFuncSig Sig;

                explicit IsolatedManualBodyCase(const toolchain::driver::ResolvedTargetSpec& HostSpec)
                    : Diagnostics(Sources),
                      Subscription(Diagnostics, Collector),
                      Frontend(Sources, Diagnostics),
                      Context(Frontend, core::SemaConfigLimits{})
                {
                    sema::SemaSessionOptions Opts;
                    Opts.CurrentPackageName = "manual_neg";
                    Session = std::make_unique<sema::SemaSession>(Context, HostSpec.Target, std::move(Opts));
                }

                void initialize()
                {
                    INK_ASSERT_OK_AND_ASSIGN(SrcId, Sources.tryAddSource("manual_neg.ink", ""));
                    INK_ASSERT_OK_AND_ASSIGN(ModId, Session->registerSourceModule("manual_neg", "manual_neg", "manual_neg.ink", false, SrcId, nullptr));
                    I32 = Session->typeTable().builtinInt(32U, hir::Signedness::Signed);
                    hir::TypeLayout Layout;
                    Layout.Type = I32;
                    Layout.ByteSize = 4U;
                    Layout.ByteAlign = 4U;
                    Layout.RequiredAlign = 4U;
                    Session->storeComputedLayout(Layout);

                    const core::SourceRange Span = core::SourceRange::fromByteOffsets(0U, 1U);
                    const std::array<hir::SemFuncParam, 1> Params = {hir::SemFuncParam{I32}};
                    sema::SemDeclHeader Hdr;
                    Hdr.Kind = sema::SemDeclKind::Function;
                    Hdr.Name = core::NamePool::instance().intern("faulty");
                    Hdr.Origin.Source = SrcId;
                    Hdr.Origin.Span = Span;
                    Hdr.Origin.KeywordOriginModule = ModId;
                    Hdr.Origin.KeywordTokenOrdinal = 0U;
                    FuncDef = Session->allocateDefId(ModId, std::move(Hdr));

                    sema::SemFunctionDetail Detail;
                    Detail.HasBody = true;
                    Detail.Signature.CanonicalSig.Abi = hir::AbiKind::Ink;
                    Detail.Signature.CanonicalSig.Params = Session->hirArena().copySlice<hir::SemFuncParam>(Params);
                    Detail.Signature.CanonicalSig.ReturnType = I32;
                    Sig = Detail.Signature.CanonicalSig;
                    Session->storeFunctionDetail(FuncDef, Detail);
                }

                std::optional<core::Diagnostic> emitBody(const hir::HirFuncBody& Body)
                {
                    sema::TypeKeyEncoder Keys(*Session);
                    const std::array<sema::ModuleId, 1> Mods = {ModId};
                    EXPECT_TRUE(Keys.prepareStableDeclKeys(Mods));
                    sema::SymbolMangler Mangler(*Session, Keys);
                    llvm::LLVMContext Ctx;
                    llvm::Module Mod("manual_neg", Ctx);
                    AbiLowering Abi(Ctx, Session->typeTable(), Session->layoutTable());
                    sema::RuntimeReflectPlan Reflect;
                    GlobalDataEmitter Globals(Mod, *Session, Mangler, Abi, Reflect);
                    FunctionEmitter Emitter(Mod, *Session, Mangler, Abi, Globals);
                    const bool Ok = Emitter.emitFunctionBody(Body, sema::MachineLinkageKind::LocalInternal);
                    EXPECT_FALSE(Ok);
                    return Emitter.error();
                }
        };
    } // namespace

    // A permutation can cover both evaluated operands and still be too long for a one-parameter callee.
    TEST(CodeGenBackendTest, RejectsCompleteMappingWithWrongFixedArity)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        IsolatedManualBodyCase Case(HostSpec);
        ASSERT_NO_FATAL_FAILURE(Case.initialize());
        ASSERT_EQ(Case.Sig.Params.size(), 1U);
        const core::SourceRange Span = core::SourceRange::fromByteOffsets(0U, 1U);
        hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
        const auto Params = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
        Builder.setCurrentSource(Case.SrcId, {});
        const auto Slot = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Type = Case.I32, .Span = Span});
        const auto Scope = Builder.pushCleanupScope(Params);
        const auto* First = Builder.buildSlotRef(Slot, Case.I32, hir::PlaceCategory::ConstPlace, Span);
        const auto* Second = Builder.buildSlotRef(Slot, Case.I32, hir::PlaceCategory::ConstPlace, Span);
        const std::array Args = {First, Second};
        const std::array<std::uint32_t, 2> Map = {1U, 0U};
        hir::HirCallDesc Call;
        Call.Target = hir::HirDirectCallTarget{Case.FuncDef};
        Call.OrderedEvalArgs = Args;
        Call.ParamToEvalOrderMap = Map;
        Call.ResultType = Case.I32;
        Call.Span = Span;
        const std::array Statements = {Builder.buildReturn(Scope, Builder.buildCall(Call), {}, Span)};
        auto Draft = Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, Span));
        const auto* Body = Builder.finalizeAfterFlow(std::move(Draft));
        const auto Error = Case.emitBody(*Body);
        ASSERT_TRUE(Error);
        ink::test::expectDiagnostic(*Error, core::DiagnosticKind::CodeGenTargetInitFailed);
        EXPECT_THAT(core::formatDiagnosticMessage(*Error).Message, ::testing::HasSubstr("mapping does not match the target signature"));
    }

    // A scalar return reserves an HIR slot but has no indirect ABI storage to read.
    TEST(CodeGenBackendTest, RejectsReferencesToAnUnallocatedReturnSlot)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        IsolatedManualBodyCase Case(HostSpec);
        ASSERT_NO_FATAL_FAILURE(Case.initialize());
        const core::SourceRange Span = core::SourceRange::fromByteOffsets(0U, 1U);
        hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
        const auto Params = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
        Builder.setCurrentSource(Case.SrcId, {});
        static_cast<void>(Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Type = Case.I32, .Span = Span}));
        const auto Scope = Builder.pushCleanupScope(Params);
        const auto* Read = Builder.buildSlotRef(hir::LocalSlotId{0U}, Case.I32, hir::PlaceCategory::ConstPlace, Span);
        const std::array Statements = {Builder.buildReturn(Scope, Read, {}, Span)};
        auto Draft = Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, Span));
        const auto* Body = Builder.finalizeAfterFlow(std::move(Draft));
        ASSERT_FALSE(Body->LocalSlots.empty());
        ASSERT_EQ(Body->LocalSlots.front().Kind, hir::LocalSlotKind::SretTarget);
        const auto Error = Case.emitBody(*Body);
        ASSERT_TRUE(Error);
        EXPECT_THAT(core::formatDiagnosticMessage(*Error).Message, ::testing::HasSubstr("invalid local slot reference"));
    }

    // A missing statement block produces no address and leaves its branch open. It cannot count as a diverging arm.
    TEST(CodeGenBackendTest, RejectsMissingAddressInConditionalPlace)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        IsolatedManualBodyCase Case(HostSpec);
        ASSERT_NO_FATAL_FAILURE(Case.initialize());
        auto& Types = Case.Session->typeTable();
        hir::HirBuilder Builder(Case.Session->hirArena(), Types);
        const auto Span = core::SourceRange::fromByteOffsets(0U, 1U);
        const auto Params = Builder.beginFunction({.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
        const auto Slot = Builder.allocateSlot({.Kind = hir::LocalSlotKind::Param, .Type = Case.I32, .Span = Span});
        const auto Scope = Builder.pushCleanupScope(Params);
        const auto* Ref = Builder.buildSlotRef(Slot, Case.I32, hir::PlaceCategory::ConstPlace, Span);
        const auto* Cond = Builder.buildBinaryArith(hir::HirBinaryOpKind::Eq, Ref, Ref, Types.builtinBool(), Span);
        const auto* MissingBlock = Builder.buildStmtExpr(nullptr, Ref, Span);
        const auto* Place = Builder.buildConditional(Cond, MissingBlock, Ref, Case.I32, hir::PlaceCategory::ConstPlace, hir::PackedAccess::Aligned, Span);
        const auto* Address = Builder.buildAddressOf(Place, Types.internPointer(Case.I32, hir::Qualifier::Const), Span);
        const std::array Statements = {Builder.buildExprStmt(Address, {}, Span), Builder.buildReturn(Scope, Ref, {}, Span)};
        const auto* Body = Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, Span)));
        const auto Error = Case.emitBody(*Body);
        ASSERT_TRUE(Error);
        EXPECT_THAT(core::formatDiagnosticMessage(*Error).Message, ::testing::HasSubstr("conditional branch type mismatch"));
    }

    // Successive bodies reuse slot indices, but each parameter and move must retain its own storage alignment.
    TEST(CodeGenBackendTest, PreservesSlotAlignmentAcrossBodies)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        const auto* Source = R"ink(
public func byteValue(x: u8) -> u8 { var y: u8 = x; return move(y); }
public func wordValue(x: i32) -> i32 { var y: i32 = x; return move(y); }
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source));
        EXPECT_THAT(Output.PreOptIr, ::testing::HasSubstr("load i8, ptr %y, align 1"));
        EXPECT_THAT(Output.PreOptIr, ::testing::HasSubstr("load i32, ptr %y, align 4"));
        EXPECT_THAT(Output.PreOptIr, ::testing::HasSubstr("store i8 %0, ptr %x, align 1"));
        EXPECT_THAT(Output.PreOptIr, ::testing::HasSubstr("store i32 %0, ptr %x, align 4"));
    }

    // Invalid HIR, unsupported cleanup/temporaries/block-break/coroutine nodes, and constant narrowing must fail explicitly with precise diagnostics.
    TEST(CodeGenBackendTest, RejectsMalformedManualHirAndMissingLayouts)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        const core::SourceRange Span = core::SourceRange::fromByteOffsets(0U, 1U);

        // 1) Invalid ConstValId.
        {
            IsolatedManualBodyCase Case(HostSpec);
            ASSERT_NO_FATAL_FAILURE(Case.initialize());
            hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
            const auto ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
            Builder.setCurrentSource(Case.SrcId, {});
            static_cast<void>(Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = Case.I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span}));
            const auto BodyScope = Builder.pushCleanupScope(ParamScope);
            const auto* BadConst = Builder.buildConstVal({}, Case.I32, hir::PlaceCategory::Rvalue, Span);
            const std::array<const hir::HirStmt*, 1> Stmts = {Builder.buildReturn(BodyScope, BadConst, {}, Span)};
            auto Mut = Builder.sealBeforeFlow(Builder.buildBlock(BodyScope, Stmts, Span));
            const hir::HirFuncBody* Body = Builder.finalizeAfterFlow(std::move(Mut));
            const auto Err = Case.emitBody(*Body);
            ASSERT_TRUE(Err);
            ink::test::expectDiagnostic(*Err, core::DiagnosticKind::CodeGenTargetInitFailed);
            EXPECT_EQ(Err->Source, Case.SrcId);
        }

        // 2) Unsupported HirCastKind (ArrayToSliceView).
        {
            IsolatedManualBodyCase Case(HostSpec);
            ASSERT_NO_FATAL_FAILURE(Case.initialize());
            hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
            const auto ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
            Builder.setCurrentSource(Case.SrcId, {});
            const auto SlotA = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = Case.I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
            const auto BodyScope = Builder.pushCleanupScope(ParamScope);
            const auto* RefA = Builder.buildSlotRef(SlotA, Case.I32, hir::PlaceCategory::ConstPlace, Span);
            const auto* BadCast = Builder.buildCast(hir::HirCastKind::ArrayToSliceView, RefA, Case.I32, Span);
            const std::array<const hir::HirStmt*, 1> Stmts = {Builder.buildReturn(BodyScope, BadCast, {}, Span)};
            auto Mut = Builder.sealBeforeFlow(Builder.buildBlock(BodyScope, Stmts, Span));
            const hir::HirFuncBody* Body = Builder.finalizeAfterFlow(std::move(Mut));
            const auto Err = Case.emitBody(*Body);
            ASSERT_TRUE(Err);
            ink::test::expectDiagnostic(*Err, core::DiagnosticKind::CodeGenTargetInitFailed);
            EXPECT_EQ(Err->Source, Case.SrcId);
        }

        // 3) String switch lowering rejected explicitly.
        {
            IsolatedManualBodyCase Case(HostSpec);
            ASSERT_NO_FATAL_FAILURE(Case.initialize());
            hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
            const auto ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
            Builder.setCurrentSource(Case.SrcId, {});
            const auto SlotA = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = Case.I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
            const auto BodyScope = Builder.pushCleanupScope(ParamScope);
            const auto* RefA = Builder.buildSlotRef(SlotA, Case.I32, hir::PlaceCategory::ConstPlace, Span);
            const std::array<const hir::HirStmt*, 2> Stmts = {Builder.buildSwitch(BodyScope, {}, BodyScope, RefA, hir::SwitchDomainKind::String, hir::SwitchExhaustiveness::Partial, {}, nullptr, 0U, Span), Builder.buildReturn(BodyScope, RefA, {}, Span)};
            auto Mut = Builder.sealBeforeFlow(Builder.buildBlock(BodyScope, Stmts, Span));
            const hir::HirFuncBody* Body = Builder.finalizeAfterFlow(std::move(Mut));
            const auto Err = Case.emitBody(*Body);
            ASSERT_TRUE(Err);
            ink::test::expectDiagnostic(*Err, core::DiagnosticKind::CodeGenTargetInitFailed);
            EXPECT_EQ(Err->Source, Case.SrcId);
        }

        // 4) Non-empty StmtTemporaries, labeled block BreakTargetId, DropSlot cleanup action, and CoroutinePlan must explicitly fail.
        {
            IsolatedManualBodyCase Case(HostSpec);
            ASSERT_NO_FATAL_FAILURE(Case.initialize());
            hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
            const auto ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
            Builder.setCurrentSource(Case.SrcId, {});
            const auto SlotA = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = Case.I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
            const auto BodyScope = Builder.pushCleanupScope(ParamScope);
            const auto* RefA = Builder.buildSlotRef(SlotA, Case.I32, hir::PlaceCategory::ConstPlace, Span);
            const std::array<hir::StmtTemporaryCleanup, 1> Temps = {hir::StmtTemporaryCleanup{SlotA, {}, {}}};
            const std::array<const hir::HirStmt*, 1> Stmts = {Builder.buildReturn(BodyScope, RefA, Temps, Span)};
            auto Mut = Builder.sealBeforeFlow(Builder.buildBlock(BodyScope, Stmts, Span));
            const hir::HirFuncBody* Body = Builder.finalizeAfterFlow(std::move(Mut));
            const auto Err = Case.emitBody(*Body);
            ASSERT_TRUE(Err);
            ink::test::expectDiagnostic(*Err, core::DiagnosticKind::CodeGenTargetInitFailed);
        }
        {
            IsolatedManualBodyCase Case(HostSpec);
            ASSERT_NO_FATAL_FAILURE(Case.initialize());
            hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
            const auto ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
            Builder.setCurrentSource(Case.SrcId, {});
            const auto SlotA = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = Case.I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
            const auto BodyScope = Builder.pushCleanupScope(ParamScope);
            const auto* RefA = Builder.buildSlotRef(SlotA, Case.I32, hir::PlaceCategory::ConstPlace, Span);
            const std::array<const hir::HirStmt*, 1> Stmts = {Builder.buildReturn(BodyScope, RefA, {}, Span)};
            auto Mut = Builder.sealBeforeFlow(Builder.buildBlock(BodyScope, Stmts, Span, 42U));
            const hir::HirFuncBody* Body = Builder.finalizeAfterFlow(std::move(Mut));
            const auto Err = Case.emitBody(*Body);
            ASSERT_TRUE(Err);
            ink::test::expectDiagnostic(*Err, core::DiagnosticKind::CodeGenTargetInitFailed);
        }
        {
            IsolatedManualBodyCase Case(HostSpec);
            ASSERT_NO_FATAL_FAILURE(Case.initialize());
            hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
            const auto ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
            Builder.setCurrentSource(Case.SrcId, {});
            const auto SlotA = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = Case.I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
            const auto BodyScope = Builder.pushCleanupScope(ParamScope);
            hir::HirCleanupAction DropAction;
            DropAction.Kind = hir::CleanupActionKind::DropSlotUnconditional;
            DropAction.TargetSlot = SlotA;
            Builder.registerCleanupAction(BodyScope, DropAction);
            const auto* RefA = Builder.buildSlotRef(SlotA, Case.I32, hir::PlaceCategory::ConstPlace, Span);
            const std::array<const hir::HirStmt*, 2> Stmts = {Builder.buildDeferReg(BodyScope, 0U, Span), Builder.buildReturn(BodyScope, RefA, {}, Span)};
            auto Mut = Builder.sealBeforeFlow(Builder.buildBlock(BodyScope, Stmts, Span));
            const hir::HirFuncBody* Body = Builder.finalizeAfterFlow(std::move(Mut));
            const auto Err = Case.emitBody(*Body);
            ASSERT_TRUE(Err);
            ink::test::expectDiagnostic(*Err, core::DiagnosticKind::CodeGenTargetInitFailed);
        }
        {
            IsolatedManualBodyCase Case(HostSpec);
            ASSERT_NO_FATAL_FAILURE(Case.initialize());
            hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
            hir::HirCoroutineInfo CoroInfo;
            CoroInfo.Kind = hir::CoroutineKind::Async;
            CoroInfo.BodyResultType = Case.I32;
            const auto ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span}, CoroInfo);
            Builder.setCurrentSource(Case.SrcId, {});
            const auto SlotA = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = Case.I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
            const auto BodyScope = Builder.pushCleanupScope(ParamScope);
            const auto* RefA = Builder.buildSlotRef(SlotA, Case.I32, hir::PlaceCategory::ConstPlace, Span);
            const std::array<const hir::HirStmt*, 1> Stmts = {Builder.buildReturn(BodyScope, RefA, {}, Span)};
            auto Mut = Builder.sealBeforeFlow(Builder.buildBlock(BodyScope, Stmts, Span));
            const hir::HirFuncBody* Body = Builder.finalizeAfterFlow(std::move(Mut));
            const auto Err = Case.emitBody(*Body);
            ASSERT_TRUE(Err);
            ink::test::expectDiagnostic(*Err, core::DiagnosticKind::CodeGenTargetInitFailed);
        }

        // 5) Missing layouts, oversized integer constant, f64->f32 constant narrowing rejection, and trap signature conflict.
        SourceCodegenFixture Fix(HostSpec);
        llvm::LLVMContext Context;
        auto& Types = Fix.Session->typeTable();
        auto& Layouts = Fix.Session->layoutTable();
        AbiLowering Abi(Context, Types, Layouts);
        const auto Tuple = Types.internTuple({});
        EXPECT_EQ(Abi.lowerStorageType({}), nullptr);
        EXPECT_EQ(Abi.lowerStorageType(Tuple), nullptr);
        hir::SemFuncSig Signature;
        Signature.ReturnType = Tuple;
        EXPECT_FALSE(Abi.lowerFunctionSignature(Signature));
        hir::TypeLayout Empty;
        Empty.Type = Tuple;
        Fix.Session->storeComputedLayout(Empty);
        ASSERT_NE(Abi.lowerStorageType(Tuple), nullptr);
        EXPECT_EQ(Abi.lowerStorageType(Tuple)->getArrayNumElements(), 0U);
        sema::RuntimeReflectPlan Reflect;
        sema::TypeKeyEncoder Keys(*Fix.Session);
        sema::SymbolMangler Mangler(*Fix.Session, Keys);
        llvm::Module Module("invalid", Context);
        GlobalDataEmitter Globals(Module, *Fix.Session, Mangler, Abi, Reflect);
        const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
        const auto F32 = Types.builtinFloat(32U);
        const auto F64 = Types.builtinFloat(64U);
        const auto Large = core::IntegerBits::fromWords(128U, std::array<std::uint64_t, 2>{0U, 1U});
        ASSERT_TRUE(Large);
        auto& Pool = Fix.Session->constValPool();
        EXPECT_EQ(Globals.lowerConstantValue(Pool.intern(sema::ComptimeValue::makeSignedInt(I32, *Large)), I32), nullptr);
        EXPECT_EQ(Globals.lowerConstantValue(hir::ConstValId{Pool.size()}, I32), nullptr);
        const auto F64Const = Pool.intern(sema::ComptimeValue::makeFloat64(F64, 1.5));
        EXPECT_EQ(Globals.lowerConstantValue(F64Const, F32), nullptr);
        EXPECT_NE(Globals.lowerConstantValue(F64Const, F64), nullptr);
        const auto Zero = Pool.intern(sema::ComptimeValue::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, 0)));
        ASSERT_NE(Globals.lowerConstantValue(Zero, I32), nullptr);
        EXPECT_TRUE(Globals.lowerConstantValue(Zero, I32)->isNullValue());

        FunctionEmitter Functions(Module, *Fix.Session, Mangler, Abi, Globals);
        const auto Trap = Fix.Session->target().decorateExternalSymbol("__ink_trap", target::CallingConvention::DefaultC, true);
        auto* WrongType = llvm::FunctionType::get(llvm::Type::getInt32Ty(Context), false);
        llvm::Function::Create(WrongType, llvm::GlobalValue::ExternalLinkage, formatAotLlvmGlobalName(Trap, true), &Module);
        EXPECT_EQ(Functions.getOrDeclareTrapFunction(), nullptr);
        ASSERT_TRUE(Functions.error());
        ink::test::expectDiagnostic(*Functions.error(), core::DiagnosticKind::CodeGenProgramLinkConflict);
    }

    // Platform-specific runtime contracts include type, argument count, data/function identity and calling convention.
    TEST(CodeGenBackendTest, NativeContractsFollowTargetAndRejectAbiMismatches)
    {
        toolchain::driver::TargetSpecInput Input;
        Input.Triple = "i686-pc-windows-msvc";
        const auto Win32 = toolchain::driver::TargetSpecResolver::resolve(Input);
        ASSERT_TRUE(Win32);
        Input.Triple = "x86_64-pc-windows-msvc";
        const auto Win64 = toolchain::driver::TargetSpecResolver::resolve(Input);
        ASSERT_TRUE(Win64);
        const auto Divide = hir::TargetHelperTable::findHelper(Win32->Target, "__alldiv");
        ASSERT_TRUE(Divide);
        EXPECT_EQ(Divide->SymbolName, "_alldiv");
        EXPECT_FALSE(hir::TargetHelperTable::findHelper(Win32->Target, "_alldiv"));
        EXPECT_TRUE(hir::TargetHelperTable::findHelper(Win32->Target, "_memcpy"));
        EXPECT_TRUE(hir::TargetHelperTable::findHelper(Win32->Target, "__fltused"));
        EXPECT_TRUE(hir::TargetHelperTable::findHelper(Win32->Target, "__allshl"));
        EXPECT_TRUE(hir::TargetHelperTable::findHelper(Win32->Target, "__allshr"));
        EXPECT_TRUE(hir::TargetHelperTable::findHelper(Win32->Target, "__aullshr"));
        EXPECT_FALSE(hir::TargetHelperTable::findHelper(Win64->Target, "__alldiv"));
        EXPECT_EQ(Divide->Signature.Abi, hir::AbiKind::StdCall);
        EXPECT_EQ(Divide->Signature.paramCount(), 2U);
        const auto Marker = hir::TargetHelperTable::findHelper(Win64->Target, "_fltused");
        ASSERT_TRUE(Marker);
        EXPECT_TRUE(Marker->Signature.IsData);
        llvm::LLVMContext Context;
        llvm::Module Module("abi", Context);
        const auto& Trap = hir::runtime::Trap;
        auto* Type = AbiLowering::nativeFunctionType(Context, Trap.Signature, 32U);
        auto* Entry = llvm::Function::Create(Type, llvm::GlobalValue::ExternalLinkage, Trap.SymbolName, &Module);
        EXPECT_TRUE(AbiLowering::matchesNativeSignature(*Entry, Trap.Signature, 32U));
        Entry->setCallingConv(llvm::CallingConv::X86_StdCall);
        EXPECT_FALSE(AbiLowering::matchesNativeSignature(*Entry, Trap.Signature, 32U));
        EXPECT_FALSE(AbiLowering::matchesNativeSignature(*Entry, Marker->Signature, 32U));
        auto* Small = AbiLowering::nativeFunctionType(Context, hir::runtime::HeapAlloc.Signature, 32U);
        auto* Wide = AbiLowering::nativeFunctionType(Context, hir::runtime::HeapAlloc.Signature, 64U);
        EXPECT_TRUE(Small->getParamType(0)->isIntegerTy(32U));
        EXPECT_TRUE(Wide->getParamType(0)->isIntegerTy(64U));
    }

    // A two-word tuple splits into Ink arguments but uses pointers in fixed and variadic C positions after sret.
    TEST(CodeGenBackendTest, MapsAggregateAndVariadicArgumentsAfterHiddenReturn)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"}));
        SourceCodegenFixture Fix(Spec);
        llvm::LLVMContext Context;
        auto& Types = Fix.Session->typeTable();
        AbiLowering Abi(Context, Types, Fix.Session->layoutTable());
        const auto WordBytes = Spec.Target.pointerByteWidth();
        const auto Word = Types.builtinSizeInt(hir::Signedness::Unsigned);
        const std::array<hir::TypeId, 2> Elements = {Word, Word};
        const auto Pair = Types.internTuple(Elements);
        Fix.Session->storeComputedLayout(hir::TypeLayout{.Type = Pair, .ByteSize = 2U * WordBytes, .ByteAlign = WordBytes, .RequiredAlign = WordBytes});

        const std::array<hir::SemFuncParam, 1> Params = {hir::SemFuncParam{Pair}};
        hir::SemFuncSig Sig;
        Sig.Params = Params;
        Sig.ReturnType = Pair;
        const auto Ink = Abi.lowerFunctionSignature(Sig);
        ASSERT_TRUE(Ink);
        EXPECT_EQ(Ink->Physical.ReturnRole, hir::LoweredReturnRole::DirectAggregate);
        ASSERT_EQ(Ink->ParamMappings.size(), 1U);
        EXPECT_EQ(Ink->ParamMappings.front().FirstLlvmArgIndex, 0U);
        EXPECT_EQ(Ink->ParamMappings.front().LlvmArgCount, 2U);
        EXPECT_EQ(Ink->ParamMappings.front().CoercedTypes.size(), 2U);

        Sig.Abi = hir::AbiKind::C;
        Sig.IsCVariadic = true;
        const std::array<hir::TypeId, 2> Tail = {Pair, Word};
        const auto Call = Abi.lowerCallSignature(Sig, false, Tail);
        ASSERT_TRUE(Call);
        ASSERT_TRUE(Call->Fixed.HasSretParam);
        ASSERT_EQ(Call->Fixed.ParamMappings.size(), 1U);
        EXPECT_EQ(Call->Fixed.ParamMappings.front().FirstLlvmArgIndex, 1U);
        EXPECT_EQ(Call->Fixed.ParamMappings.front().Role, hir::LoweredParamRole::IndirectCallerCopyPtr);
        ASSERT_EQ(Call->VariadicMappings.size(), 2U);
        EXPECT_EQ(Call->VariadicMappings[0].FirstLlvmArgIndex, 2U);
        EXPECT_EQ(Call->VariadicMappings[0].Role, hir::LoweredParamRole::IndirectCallerCopyPtr);
        ASSERT_EQ(Call->VariadicMappings[0].CoercedTypes.size(), 1U);
        EXPECT_TRUE(Call->VariadicMappings[0].CoercedTypes.front()->isPointerTy());
        EXPECT_EQ(Call->VariadicMappings[1].FirstLlvmArgIndex, 3U);
        ASSERT_EQ(Call->VariadicMappings[1].CoercedTypes.size(), 1U);
        EXPECT_EQ(Call->VariadicMappings[1].CoercedTypes.front(), Abi.lowerStorageType(Word));
    }

    // AbiLowering emits LLVM sret(T) and byval(T) parameter attributes, validates explicit alignment, and preserves ReceiverMapping.
    TEST(CodeGenBackendTest, EmitsSretByValAttributesAndPreservesReceiverMapping)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        llvm::LLVMContext Ctx;
        auto& Types = Fix.Session->typeTable();
        auto& Layouts = Fix.Session->layoutTable();

        const hir::TypeId I64 = Types.builtinInt(64U, hir::Signedness::Signed);
        const std::array<hir::TypeId, 4> FourI64 = {I64, I64, I64, I64};
        const hir::TypeId BigTuple = Types.internTuple(FourI64);
        hir::TypeLayout BigLayout;
        BigLayout.Type = BigTuple;
        BigLayout.ByteSize = 32U;
        BigLayout.ByteAlign = 8U;
        BigLayout.RequiredAlign = 8U;
        Fix.Session->storeComputedLayout(BigLayout);

        AbiLowering Abi(Ctx, Types, Layouts);
        const std::array<hir::SemFuncParam, 1> Params = {hir::SemFuncParam{I64}};
        hir::SemFuncSig MethodSig;
        MethodSig.Abi = hir::AbiKind::Ink;
        MethodSig.ReceiverType = Types.internPointer(BigTuple, hir::Qualifier::Mut);
        MethodSig.Params = Params;
        MethodSig.ReturnType = BigTuple;

        const auto Lowered = Abi.lowerFunctionSignature(MethodSig);
        ASSERT_TRUE(Lowered);
        EXPECT_TRUE(Lowered->HasSretParam);
        EXPECT_EQ(Lowered->SretArgIndex, 0U);
        ASSERT_NE(Lowered->SretElementType, nullptr);
        ASSERT_TRUE(Lowered->ReceiverMapping.has_value());
        EXPECT_EQ(Lowered->ReceiverMapping->FirstLlvmArgIndex, 1U);
        EXPECT_EQ(Lowered->ReceiverMapping->LlvmArgCount, 1U);

        llvm::Module Mod("sret_byval", Ctx);
        auto* Fn = llvm::Function::Create(Lowered->LlvmFuncType, llvm::GlobalValue::ExternalLinkage, "sret_fn", &Mod);
        Abi.applyFunctionAttributes(*Fn, *Lowered);
        EXPECT_TRUE(Fn->hasParamAttribute(0U, llvm::Attribute::StructRet));
        EXPECT_EQ(Fn->getParamStructRetType(0U), Lowered->SretElementType);
        EXPECT_EQ(Fn->getParamAlign(0U), llvm::Align(8U));

        // Verify byval(T) emission on a call/function carrying an IndirectByValPtr physical parameter.
        LoweredFuncAbi ByValAbi = *Lowered;
        ByValAbi.Physical.Params[1U].Role = hir::LoweredParamRole::IndirectByValPtr;
        ByValAbi.Physical.Params[1U].StorageType = BigTuple;
        ByValAbi.Physical.Params[1U].ExplicitAlign = 8U;
        ByValAbi.ParamByValTypes[1U] = Lowered->SretElementType;
        auto* ByValFn = llvm::Function::Create(ByValAbi.LlvmFuncType, llvm::GlobalValue::ExternalLinkage, "byval_fn", &Mod);
        Abi.applyFunctionAttributes(*ByValFn, ByValAbi);
        EXPECT_TRUE(ByValFn->hasParamAttribute(1U, llvm::Attribute::ByVal));
        EXPECT_EQ(ByValFn->getParamByValType(1U), Lowered->SretElementType);

        // EnumStorageType must lower directly to its scalar storage type and invalidate cached types when LayoutTable changes.
        const hir::TypeId EnumTy = Types.internNominal(hir::DefId{0U, 777U}, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
        hir::TypeLayout EnumLayout;
        EnumLayout.Type = EnumTy;
        EnumLayout.ByteSize = 4U;
        EnumLayout.ByteAlign = 4U;
        EnumLayout.EnumStorageType = Types.builtinInt(32U, hir::Signedness::Signed);
        Fix.Session->storeComputedLayout(EnumLayout);
        llvm::Type* LoweredEnum = Abi.lowerStorageType(EnumTy);
        ASSERT_NE(LoweredEnum, nullptr);
        EXPECT_TRUE(LoweredEnum->isIntegerTy(32U));
        EnumLayout.ByteSize = 2U;
        EnumLayout.ByteAlign = 2U;
        EnumLayout.EnumStorageType = Types.builtinInt(16U, hir::Signedness::Signed);
        Fix.Session->storeComputedLayout(EnumLayout);
        llvm::Type* ReloweredEnum = Abi.lowerStorageType(EnumTy);
        ASSERT_NE(ReloweredEnum, nullptr);
        EXPECT_TRUE(ReloweredEnum->isIntegerTy(16U));
    }

    // Verify AbiLowering invalidates FuncAbiCache on TypeTable flag changes, Win32 x86_fastcallcc helper decoration uses GlobalValue mangling, and Inactive defer actions are ignored during CodeGen.
    TEST(CodeGenBackendTest, AbiFlagSyncWin32FastcallHelperAndInactiveDefer)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        // 1) Updating IsNonMovable on a small struct must invalidate AbiLowering's FuncAbiCache immediately.
        {
            SourceCodegenFixture Fix(HostSpec);
            llvm::LLVMContext Ctx;
            auto& Types = Fix.Session->typeTable();
            auto& Layouts = Fix.Session->layoutTable();
            const hir::TypeId SmallStruct = Types.internNominal(hir::DefId{0U, 888U}, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
            hir::TypeLayout SmallLayout;
            SmallLayout.Type = SmallStruct;
            SmallLayout.ByteSize = 8U;
            SmallLayout.ByteAlign = 8U;
            SmallLayout.RequiredAlign = 8U;
            Fix.Session->storeComputedLayout(SmallLayout);

            AbiLowering Abi(Ctx, Types, Layouts);
            hir::SemFuncSig RetSig;
            RetSig.Abi = hir::AbiKind::Ink;
            RetSig.ReturnType = SmallStruct;
            const auto Direct = Abi.lowerFunctionSignature(RetSig);
            ASSERT_TRUE(Direct);
            EXPECT_FALSE(Direct->HasSretParam);

            Types.updateNominalFlags(SmallStruct, hir::TypeFlags::IsNonMovable);
            const auto Indirect = Abi.lowerFunctionSignature(RetSig);
            ASSERT_TRUE(Indirect);
            EXPECT_TRUE(Indirect->HasSretParam);
        }

        // 2) An Inactive cleanup action carrying a non-null DeferBody is skipped by FunctionEmitter.
        {
            IsolatedManualBodyCase Case(HostSpec);
            ASSERT_NO_FATAL_FAILURE(Case.initialize());
            const core::SourceRange Span = core::SourceRange::fromByteOffsets(0U, 1U);
            hir::HirBuilder Builder(Case.Session->hirArena(), Case.Session->typeTable());
            const auto ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = Case.FuncDef, .Signature = Case.Sig, .Source = Case.SrcId, .Span = Span});
            Builder.setCurrentSource(Case.SrcId, {});
            const auto SlotA = Builder.allocateSlot(hir::HirSlotDesc{.Kind = hir::LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = Case.I32, .Mutability = hir::Qualifier::Const, .BindingKind = hir::SlotBindingKind::Value, .Span = Span});
            const auto BodyScope = Builder.pushCleanupScope(ParamScope);
            const auto* RefA = Builder.buildSlotRef(SlotA, Case.I32, hir::PlaceCategory::ConstPlace, Span);
            const auto* BadCast = Builder.buildCast(hir::HirCastKind::ArrayToSliceView, RefA, Case.I32, Span);
            const std::array<const hir::HirStmt*, 1> DeadDeferStmts = {Builder.buildExprStmt(BadCast, {}, Span)};
            const auto* DeadDeferBlock = Builder.buildBlock(BodyScope, DeadDeferStmts, Span);
            hir::HirCleanupAction InactiveAction;
            InactiveAction.Kind = hir::CleanupActionKind::Inactive;
            InactiveAction.DeferBody = DeadDeferBlock;
            Builder.registerCleanupAction(BodyScope, InactiveAction);
            const std::array<const hir::HirStmt*, 1> Stmts = {Builder.buildReturn(BodyScope, RefA, {}, Span)};
            auto Mut = Builder.sealBeforeFlow(Builder.buildBlock(BodyScope, Stmts, Span));
            const hir::HirFuncBody* Body = Builder.finalizeAfterFlow(std::move(Mut));

            sema::TypeKeyEncoder Keys(*Case.Session);
            const std::array<sema::ModuleId, 1> Mods = {Case.ModId};
            ASSERT_TRUE(Keys.prepareStableDeclKeys(Mods));
            sema::SymbolMangler Mangler(*Case.Session, Keys);
            llvm::LLVMContext Ctx;
            llvm::Module Mod("inactive_defer", Ctx);
            AbiLowering Abi(Ctx, Case.Session->typeTable(), Case.Session->layoutTable());
            sema::RuntimeReflectPlan Reflect;
            GlobalDataEmitter Globals(Mod, *Case.Session, Mangler, Abi, Reflect);
            FunctionEmitter Emitter(Mod, *Case.Session, Mangler, Abi, Globals);
            EXPECT_TRUE(Emitter.emitFunctionBody(*Body, sema::MachineLinkageKind::LocalInternal));
            EXPECT_FALSE(Emitter.error().has_value());
        }

#if INK_LLVM_HAS_X86
        // 3) Win32 x86_fastcallcc __security_check_cookie GlobalValue must mangle to @__security_check_cookie@4 in SupportTracker.
        {
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            toolchain::driver::TargetSpecInput Win32In;
            Win32In.Triple = "i686-pc-windows-msvc";
            const auto Win32Spec = toolchain::driver::TargetSpecResolver::resolve(Win32In);
            ASSERT_TRUE(Win32Spec);
            BackendOptions Opts;
            Opts.Target = Win32Spec->Target;
            Opts.NormalizedTriple = Win32Spec->NormalizedTriple;
            const auto Backend = BackendEmitter::create(Opts);
            ASSERT_TRUE(Backend);

            llvm::LLVMContext Ctx;
            llvm::Module Mod("win32_cookie", Ctx);
            (*Backend)->configureModule(Mod);
            auto* I32Ty = llvm::Type::getInt32Ty(Ctx);
            auto* CookieTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), {I32Ty}, false);
            auto* CookieFn = llvm::Function::Create(CookieTy, llvm::GlobalValue::ExternalLinkage, "__security_check_cookie", &Mod);
            CookieFn->setCallingConv(llvm::CallingConv::X86_FastCall);

            auto* CallerTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), {I32Ty}, false);
            auto* Caller = llvm::Function::Create(CallerTy, llvm::GlobalValue::ExternalLinkage, "call_cookie", &Mod);
            llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Ctx, "entry", Caller));
            auto* Call = Builder.CreateCall(CookieFn, {Caller->getArg(0)});
            Call->setCallingConv(llvm::CallingConv::X86_FastCall);
            Builder.CreateRetVoid();

            BackendOutputPaths Paths;
            Paths.ObjectFilePath = Temp.path() / "win32_cookie.obj";
            const auto Res = (*Backend)->emitAotObjectFile(Mod, Paths);
            ASSERT_TRUE(Res.has_value());
            ASSERT_TRUE(Res->Succeeded);
            ASSERT_EQ(Res->RequiredCompilerSupport.size(), 1U);
            EXPECT_EQ(Res->RequiredCompilerSupport.front().HelperName, "@__security_check_cookie@4");
        }
#endif
    }
} // namespace ink::codegen::test
