#include "../expected_assertions.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/toolchain/inspect/hir_printer.h"

#include <array>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

namespace ink::test::standalone
{
    bool verifyHirPrinterHeaderStandalone() noexcept;
} // namespace ink::test::standalone

namespace ink::toolchain::inspect::test
{
    // The snapshot links each reservation and saved address to the body without printing, traversing or evaluating a second operand.
    TEST(InspectClientTest, PrintsSuspendDependenciesAndCancellationOrder)
    {
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        frontend::FrontendContext Frontend(Sources, Diagnostics);
        const auto Target = target::TargetContext::native();
        sema::SemaContext Context(Frontend, core::SemaConfigLimits{});
        sema::SemaSession Session(Context, Target, {.CurrentPackageName = "printer_coroutine"});
        auto& Types = Session.typeTable();
        const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
        const auto Handle = Types.internNominal({0U, 1U}, hir::TypeFlags::None);
        hir::HirBuilder Builder(Session.hirArena(), Types);
        const hir::HirCoroutineInfo Info{.Kind = hir::CoroutineKind::AsyncGenerator, .BodyResultType = Types.builtinVoid(), .ElementType = I32};
        const auto Params = Builder.beginFunction({.OwnerDef = {0U, 0U}, .Signature = {.ReturnType = Handle}}, Info);
        Builder.setHandleCtor({.MethodDef = {0U, 2U}});
        const auto Scope = Builder.pushCleanupScope(Params);
        const auto Input = Builder.allocateSlot({.Type = Handle, .DeclarationScope = Scope});
        const auto Child = Builder.allocateSlot({.Kind = hir::LocalSlotKind::AwaitTask, .Type = Handle, .DeclarationScope = Scope});
        const auto Flag = Builder.allocateDropFlagForSlot(Child);
        const auto Arg = Builder.allocateSlot({.Kind = hir::LocalSlotKind::StmtTemporary, .Type = I32, .DeclarationScope = Scope});
        const auto Item = Builder.allocateSlot({.Type = I32, .DeclarationScope = Scope});
        const auto* Place = Builder.buildSlotRef(Item, I32, hir::PlaceCategory::ConstPlace, {});
        const auto* Bound = Builder.buildBindRef(Place, hir::Qualifier::Const, Types.internReference(I32, hir::Qualifier::Const), {});
        const auto* Await = Builder.buildAwait(Builder.buildMoveSlot(Input, Handle, {}), Child, I32, hir::PlaceCategory::Rvalue, {});
        const std::array<const hir::HirExpr*, 2> Args{Bound, Await};
        const std::array Map{0U, 1U};
        hir::HirCallDesc Desc;
        Desc.Target = hir::HirDirectCallTarget{{0U, 3U}};
        Desc.OrderedEvalArgs = Args;
        Desc.ParamToEvalOrderMap = Map;
        Desc.ResultType = I32;
        const auto* Call = Builder.buildCall(Desc);
        Builder.registerReservation({Call, hir::ReservationKind::Argument, 1U, Arg});
        const auto* Yield = Builder.buildYield(Call, {}, {});
        const std::array<const hir::HirStmt*, 1> Statements{Yield};
        auto Draft = Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, {}));
        const std::array Slots{Child, Arg, Item};
        const std::array Flags{Flag};
        const std::array Saved{Place};
        const std::array Pending{Arg};
        const std::array Cleanup{hir::HirSuspendCleanup{.Kind = hir::SuspendCleanupKind::ArgumentStorage, .Value = {Arg}}, hir::HirSuspendCleanup{.Scope = Scope}, hir::HirSuspendCleanup{.Scope = Params}};
        Draft.setSuspendPoint(Await->SuspendId, {.IsReachable = true, .LiveSlots = Slots, .LiveFlags = Flags, .SavedPlaces = Saved, .PendingArgs = Pending, .Cleanup = Cleanup});
        Draft.setSuspendPoint(Yield->SuspendId, {.IsReachable = true, .Cleanup = std::span(Cleanup).last(2U)});
        const auto* Body = Builder.finalizeAfterFlow(std::move(Draft));
        const auto Dump = HirTextPrinter::printFunctionBody(Session, *Body);
        EXPECT_EQ(Dump, HirTextPrinter::printFunctionBody(Session, *Body));
        EXPECT_TRUE(Dump.contains(R"(    coroutine result=void element=i32 ctor=def#0:2
    reserve %2 owner=e0 argument=1
    suspend #0 live=[%1, %2, %3] flags=[f0] pending=[%2] places=[e1]
        cancel argument_storage %2
        cancel scope s1 defer_end=0
        cancel scope s0 defer_end=0
    suspend #1 live=[] flags=[] pending=[] places=[]
        cancel scope s1 defer_end=0
        cancel scope s0 defer_end=0
)")) << Dump;
        EXPECT_TRUE(Dump.contains("yield suspend=#1 e0=call def#0:3(")) << Dump;
        EXPECT_TRUE(Dump.contains("e1=%3")) << Dump;
        EXPECT_TRUE(Dump.contains("await(move(%0), task=%1, suspend=#0 : i32)")) << Dump;
    }

    // Verify an independent client linking only ink::inspect (with zero codegen closure) can print frozen HIR modules and individual function bodies identically and deterministically.
    TEST(InspectClientTest, PrintModuleMatchesPrintFunctionBodyWithoutCodeGen)
    {
        std::string FirstDump;
        for (unsigned Pass = 0; Pass < 2U; ++Pass)
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            Diagnostics.addConsumer(Collector);
            frontend::FrontendContext Frontend(Sources, Diagnostics);

            const std::string SourceText = R"ink(func diff(a: i32, b: i32) -> i32
{
    return a - b;
}
public func runSub(a: i32, b: i32) -> i32
{
    return diff(a, b);
}
public func reversed(a: i32, b: i32) -> i32
{
    return diff(b = a, a = b);
}
public func firstValue() -> f64
{
    return 1.0000001;
}
public func secondValue() -> f64
{
    return 1.0000002;
}
)ink";
            INK_ASSERT_OK_AND_ASSIGN(const auto SrcId, Sources.tryAddSource("inspect_sample.ink", SourceText));
            const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, SrcId);
            ASSERT_TRUE(Tokens.succeeded());
            const target::TargetContext Target = target::TargetContext::native();
            frontend::preprocessor::PreprocessorStandardOptions PreprocessorOptions;
            PreprocessorOptions.Target = Target;
            INK_ASSERT_OK_AND_ASSIGN(const auto Env, frontend::preprocessor::PreprocessorEnvironment::createStandard(PreprocessorOptions));
            const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, Env);
            ASSERT_TRUE(Preproc.succeeded());
            const auto Parsed = frontend::parser::parse(Frontend, Preproc);
            ASSERT_TRUE(Parsed.Succeeded);

            sema::SemaContext SemaCtx(Frontend, core::SemaConfigLimits{});
            sema::SemaSessionOptions Opts;
            Opts.CurrentPackageName = "inspect_sample";
            static_assert(std::is_constructible_v<sema::SemaSession, sema::SemaContext&, const target::TargetContext&, sema::SemaSessionOptions>);
            static_assert(!std::is_constructible_v<sema::SemaSession, sema::SemaContext&, target::TargetContext&&, sema::SemaSessionOptions>);
            sema::SemaSession Session(SemaCtx, Target, std::move(Opts));
            sema::SemaDriver Driver(Session);

            INK_ASSERT_OK_AND_ASSIGN(const auto ModId, Session.registerSourceModule("inspect_sample", "inspect_sample", "inspect_sample.ink", false, SrcId, Parsed.Root));
            const std::array<sema::ModuleId, 1> Mods = {ModId};
            const sema::SemaCompileOutput Out = Driver.compilePackage(Mods);
            Diagnostics.removeConsumer(Collector);
            ASSERT_TRUE(Out.Succeeded);
            ASSERT_EQ(Out.HirModules.size(), 1U);
            ASSERT_NE(Out.HirModules.front(), nullptr);

            const hir::HirModule& HirMod = *Out.HirModules.front();
            ASSERT_EQ(HirMod.functions().size(), 5U);

            const std::string FullModuleDump = HirTextPrinter::printModule(Session, HirMod);
            const std::string FullModuleDumpRepeat = HirTextPrinter::printModule(Session, HirMod);
            EXPECT_EQ(FullModuleDump, FullModuleDumpRepeat);
            if (Pass == 0U)
            {
                FirstDump = FullModuleDump;
            }
            else
            {
                EXPECT_EQ(FullModuleDump, FirstDump);
            }

            auto CheckOrigin = [&](hir::HirOriginId Origin, core::SourceId Source, core::SourceRange Span)
            {
                const auto* Record = Session.findHirOrigin(Origin);
                ASSERT_NE(Record, nullptr);
                EXPECT_EQ(Record->Source, Source);
                EXPECT_EQ(Record->Span, Span);
            };

            for (const hir::HirFuncBody* Body : HirMod.functions())
            {
                ASSERT_NE(Body, nullptr);
                CheckOrigin(Body->Origin, Body->Source, Body->Span);
                for (const auto& Slot : Body->LocalSlots)
                {
                    CheckOrigin(Slot.Origin, Slot.Source, Slot.Span);
                }
                ASSERT_NE(Body->RootBlock, nullptr);
                CheckOrigin(Body->RootBlock->origin(), Body->RootBlock->source(), Body->RootBlock->span());
                ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
                const auto* Return = Body->RootBlock->Statements.front();
                ASSERT_EQ(Return->kind(), hir::HirStmtKind::Return);
                CheckOrigin(Return->origin(), Return->source(), Return->span());
                const auto* Value = static_cast<const hir::HirReturnStmt*>(Return)->Value;
                ASSERT_NE(Value, nullptr);
                CheckOrigin(Value->origin(), Value->source(), Value->span());
                if (Value->kind() == hir::HirExprKind::BinaryArith)
                {
                    const auto* Sub = static_cast<const hir::HirBinaryArithExpr*>(Value);
                    CheckOrigin(Sub->Lhs->origin(), Sub->Lhs->source(), Sub->Lhs->span());
                    CheckOrigin(Sub->Rhs->origin(), Sub->Rhs->source(), Sub->Rhs->span());
                    EXPECT_NE(Sub->Lhs->origin(), Sub->Rhs->origin());
                }
                const std::string FuncDump = HirTextPrinter::printFunctionBody(Session, *Body);
                EXPECT_NE(FullModuleDump.find(FuncDump), std::string::npos);
            }
            EXPECT_NE(FullModuleDump.find("func diff(i32, i32) -> i32"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("func runSub(i32, i32) -> i32"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("return call diff(%1, %2) : i32 target=inspect_sample.diff@0.0"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("return call diff(%1, %2) map=[1,0] : i32 target=inspect_sample.diff@0.0"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("return const(1.0000001 : f64)"), std::string::npos);
            EXPECT_NE(FullModuleDump.find("return const(1.0000002 : f64)"), std::string::npos);
        }
    }

    // Switch initializers keep their own spans before the header, and optional constructor arguments add exactly one separator each.
    TEST(InspectClientTest, PrintsSwitchInitializersBeforeHeaderAndSeparatesArguments)
    {
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        frontend::FrontendContext Frontend(Sources, Diagnostics);
        const auto Target = target::TargetContext::native();
        sema::SemaContext Context(Frontend, core::SemaConfigLimits{});
        sema::SemaSession Session(Context, Target, {.CurrentPackageName = "printer_switch"});
        INK_ASSERT_OK_AND_ASSIGN(const auto Source, Sources.tryAddSource("switch.ink", "switch x {}"));
        auto& Types = Session.typeTable();
        const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
        const auto Pair = Types.internTuple(std::array{I32, I32});
        const auto Pointer = Types.internPointer(Pair, hir::Qualifier::Mut);
        hir::HirBuilder Builder(Session.hirArena(), Types);
        const auto ParamScope = Builder.beginFunction({.OwnerDef = {0U, 0U}, .Signature = {.ReturnType = Types.builtinVoid()}, .Source = Source});
        const auto Scope = Builder.pushCleanupScope(ParamScope);
        const auto Slot = Builder.allocateSlot({.Type = I32, .DeclarationScope = Scope});
        const auto* Value = Builder.buildSlotRef(Slot, I32, hir::PlaceCategory::ConstPlace, {});
        const auto* Empty = Builder.buildHeapNew({.ConstructedType = Pair}, {}, {}, Pointer, {});
        const auto* Filled = Builder.buildHeapNew({.ConstructedType = Pair}, std::array{Value, Value}, {}, Pointer, {});
        const std::array Init = {
            Builder.buildExprStmt(Empty, {}, core::SourceRange::fromByteOffsets(1U, 2U)),
            Builder.buildExprStmt(Filled, {}, core::SourceRange::fromByteOffsets(3U, 4U)),
        };
        const auto* Jump = Builder.buildJump(hir::JumpKind::Break, Scope, Scope, 7U, {});
        const auto* Default = Builder.buildBlock(Scope, std::array{Jump}, {});
        const auto* Switch = Builder.buildSwitch(Scope, Init, Scope, Value, hir::SwitchDomainKind::Scalar, hir::SwitchExhaustiveness::Partial, {}, Default, 7U, core::SourceRange::fromByteOffsets(0U, 11U));
        const auto* Block = Builder.buildBlock(Scope, std::array{Switch}, {});
        const auto* Body = Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Block));
        const auto Dump = HirTextPrinter::printFunctionBody(Session, *Body, {.IncludeSpans = true});
        EXPECT_TRUE(Dump.contains(R"(        @f0[1,2) expr heap_new(tuple[i32, i32] : *tuple[i32, i32])
        @f0[3,4) expr heap_new(tuple[i32, i32], %0, %0 : *tuple[i32, i32])
        @f0[0,11) switch %0 {
            default:
                block s1 {
                    break target=7
)")) << Dump;
    }

    // Print both conditional write operations and the distinct liveness
    // flags for the target and the owned assignment source.
    TEST(InspectClientTest, PrintsNestedUpdatePlanAndConditionalSourceCleanup)
    {
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        frontend::FrontendContext Frontend(Sources, Diagnostics);
        const auto Target = target::TargetContext::native();
        sema::SemaContext Context(Frontend, core::SemaConfigLimits{});
        sema::SemaSession Session(Context, Target, {.CurrentPackageName = "printer_assignment"});
        auto& Types = Session.typeTable();
        const auto Type = Types.internArray(Types.builtinString(), 2U);
        hir::HirBuilder Builder(Session.hirArena(), Types);
        const auto ParamScope = Builder.beginFunction({.OwnerDef = {0U, 0U}, .Signature = {.ReturnType = Types.builtinVoid()}});
        const auto Scope = Builder.pushCleanupScope(ParamScope);
        const auto X = Builder.allocateSlot({.Type = Type, .Mutability = hir::Qualifier::Mut, .DeclarationScope = Scope});
        const auto Y = Builder.allocateSlot({.Type = Type, .Mutability = hir::Qualifier::Mut, .DeclarationScope = Scope});
        const auto* Dest = Builder.buildSlotRef(X, Type, hir::PlaceCategory::MutablePlace, {});
        const auto* Value = Builder.buildMoveSlot(Y, Type, {});
        const auto* Assign = hir::cast<hir::HirAssignStmt>(Builder.buildAssign(hir::AssignmentMode::Undetermined, Dest, Value, Type, {}, {}, {}));
        const auto* Root = Builder.buildBlock(Scope, std::array<const hir::HirStmt*, 1U>{Assign}, {});
        auto Draft = Builder.sealBeforeFlow(Root);
        const auto Temp = Draft.allocateAssignmentTemporary(*Assign);
        const auto Flag = Draft.allocateDropFlagForSlot(X);
        const auto Live = Draft.allocateDropFlagForSlot(Temp);
        const std::array Elements = {hir::AssignmentUpdate{.Kind = hir::AssignmentUpdateKind::BuiltinMove}};
        const hir::AssignmentPlan Plan{.Init = hir::AssignmentInitKind::Direct, .Update = {hir::AssignmentUpdateKind::Elementwise, {}, Elements}, .OwnedSourceSlot = Temp, .TargetDropFlag = Flag};
        Draft.patchAssignStmt(Assign, hir::AssignmentMode::ConditionalInitOrUpdate, Plan, std::array{hir::StmtTemporaryCleanup{Temp, Live}});
        const auto* Body = Builder.finalizeAfterFlow(std::move(Draft));
        const auto Dump = HirTextPrinter::printFunctionBody(Session, *Body);
        EXPECT_TRUE(Dump.contains("[init=direct] [update=elementwise(builtin_move)] [target_flag=f0] [owned_source=%2] [temps=1] [drop=%2 if=f1]")) << Dump;
    }

    // The shared jump node prints distinct break and continue edges inside a loop with an omitted condition.
    TEST(InspectClientTest, PrintsNestedJumpKindsAndPackedCondition)
    {
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        frontend::FrontendContext Frontend(Sources, Diagnostics);
        const auto Target = target::TargetContext::native();
        sema::SemaContext Context(Frontend, core::SemaConfigLimits{});
        sema::SemaSession Session(Context, Target, {.CurrentPackageName = "printer_loop"});
        auto& Types = Session.typeTable();
        const auto Pair = Types.internTuple(std::array{Types.builtinBool(), Types.builtinBool()});
        hir::HirBuilder Builder(Session.hirArena(), Types);
        const auto ParamScope = Builder.beginFunction({.OwnerDef = {0U, 0U}, .Signature = {.ReturnType = Types.builtinVoid()}});
        const auto Scope = Builder.pushCleanupScope(ParamScope);
        const auto Slot = Builder.allocateSlot({.Type = Pair, .DeclarationScope = Scope});
        const auto* Ref = Builder.buildSlotRef(Slot, Pair, hir::PlaceCategory::ConstPlace, {});
        const auto* Cond = Builder.buildTupleElement(Ref, 1U, Types.builtinBool(), hir::PlaceCategory::ConstPlace, hir::PackedAccess::UnalignedPacked, {});
        const auto* Then = Builder.buildBlock(Scope, std::array{Builder.buildJump(hir::JumpKind::Continue, Scope, Scope, 4U, {})}, {});
        const auto* Else = Builder.buildBlock(Scope, std::array{Builder.buildJump(hir::JumpKind::Break, Scope, Scope, 4U, {})}, {});
        const auto* Branch = Builder.buildIf(Cond, {}, Then, Else, {});
        const auto* LoopBody = Builder.buildBlock(Scope, std::array{Branch}, {});
        const auto* Loop = Builder.buildForClassic(Scope, {}, nullptr, {}, true, LoopBody, nullptr, 4U, {});
        const auto* Root = Builder.buildBlock(Scope, std::array{Loop}, {});
        const auto* Body = Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root));
        const auto Dump = HirTextPrinter::printFunctionBody(Session, *Body);
        EXPECT_TRUE(Dump.contains(R"(        for_classic cond=<null>
            block s1 {
                if tuple_element(%0, element=1, unaligned : bool)
                    block s1 {
                        continue target=4
                    }
                else
                    block s1 {
                        break target=4
                    }
)")) << Dump;
    }

    // Verify HirTextPrinter prints defer cleanup bodies, symbolic trap names, intrinsic call targets, deterministic spans across SourceManagers, and improved type_display formatting.
    TEST(InspectClientTest, PrintsDeferBodiesSymbolicTrapsStableSpansAndTypeDisplay)
    {
        auto CompileAndDump = [](bool RegisterDummyFirst, std::string& Dump)
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
            frontend::FrontendContext Frontend(Sources, Diagnostics);
            if (RegisterDummyFirst)
            {
                ASSERT_TRUE(Sources.tryAddSource("dummy.ink", "").has_value());
            }
            const std::string SourceText = "public func withDefer(a: i32) -> i32\n"
                                           "{\n"
                                           "    var x: i32 = a;\n"
                                           "    defer { x += 1; }\n"
                                           "    return x;\n"
                                           "}\n";
            INK_ASSERT_OK_AND_ASSIGN(const auto SrcId, Sources.tryAddSource("defer_sample.ink", SourceText));
            const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, SrcId);
            ASSERT_TRUE(Tokens.succeeded());
            const target::TargetContext Target = target::TargetContext::native();
            frontend::preprocessor::PreprocessorStandardOptions PPOpts;
            PPOpts.Target = Target;
            INK_ASSERT_OK_AND_ASSIGN(const auto Env, frontend::preprocessor::PreprocessorEnvironment::createStandard(PPOpts));
            const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, Env);
            ASSERT_TRUE(Preproc.succeeded());
            const auto Parsed = frontend::parser::parse(Frontend, Preproc);
            ASSERT_TRUE(Parsed.Succeeded);
            sema::SemaContext SemaCtx(Frontend, core::SemaConfigLimits{});
            sema::SemaSessionOptions Opts;
            Opts.CurrentPackageName = "defer_sample";
            sema::SemaSession Session(SemaCtx, Target, std::move(Opts));
            sema::SemaDriver Driver(Session);
            INK_ASSERT_OK_AND_ASSIGN(const auto ModId, Session.registerSourceModule("defer_sample", "defer_sample", "defer_sample.ink", false, SrcId, Parsed.Root));
            const std::array<sema::ModuleId, 1> Mods = {ModId};
            const auto Out = Driver.compilePackage(Mods);
            ASSERT_TRUE(Out.Succeeded);
            ASSERT_EQ(Out.HirModules.size(), 1U);
            ASSERT_NE(Out.HirModules.front(), nullptr);
            Dump = HirTextPrinter::printModule(Session, *Out.HirModules.front(), {.IncludeSpans = true});
        };

        std::string First;
        std::string Second;
        ASSERT_NO_FATAL_FAILURE(CompileAndDump(false, First));
        ASSERT_NO_FATAL_FAILURE(CompileAndDump(true, Second));
        // Module-local @f0 span indices stay identical regardless of global SourceId assignment.
        EXPECT_EQ(First, Second);
        EXPECT_TRUE(First.contains("action #0 defer")) << First;
        EXPECT_TRUE(First.contains("assign ") && First.contains("%2 += ")) << First;
        EXPECT_TRUE(First.contains("@f0[")) << First;

        // Verify symbolic HirTrapKind, HirIntrinsicCallTarget, TestedTargetType, and type_display formatting.
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        frontend::FrontendContext Frontend(Sources, Diagnostics);
        const target::TargetContext Target = target::TargetContext::native();
        sema::SemaContext SemaCtx(Frontend, core::SemaConfigLimits{});
        sema::SemaSession Session(SemaCtx, Target, {.CurrentPackageName = "printer_nodes"});
        INK_ASSERT_OK_AND_ASSIGN(const auto SrcId, Sources.tryAddSource("nodes.ink", ""));
        INK_ASSERT_OK_AND_ASSIGN(const auto ModId, Session.registerSourceModule("printer_nodes", "printer_nodes", "nodes.ink", false, SrcId, nullptr));
        const hir::TypeId I32 = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
        const hir::TypeId CodeExpr = Session.typeTable().builtinCodeFragment(frontend::ast::CodeSlotKind::Expr);
        EXPECT_EQ(sema::formatTypeName(Session, CodeExpr), "Code[Expr]");

        hir::SemFuncSig MethodSig;
        MethodSig.ReceiverType = I32;
        MethodSig.ReturnType = I32;
        const hir::TypeId MethodTy = Session.typeTable().internFunc(MethodSig);
        EXPECT_EQ(sema::formatTypeName(Session, MethodTy), "func(self: i32) -> i32");

        sema::SemDeclHeader FnHdr;
        FnHdr.Kind = sema::SemDeclKind::Function;
        FnHdr.Name = core::NamePool::instance().intern("trapAndIntrinsic");
        const hir::DefId FnDef = Session.allocateDefId(ModId, std::move(FnHdr));
        hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
        const auto Span = core::SourceRange::fromByteOffsets(0U, 1U);
        const auto ParamScope = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = FnDef, .Signature = {.ReturnType = I32}, .Source = SrcId, .Span = Span});
        Builder.setCurrentSource(SrcId, {});
        const auto BodyScope = Builder.pushCleanupScope(ParamScope);
        hir::HirCallDesc IntrinsicCall;
        IntrinsicCall.Target = hir::HirIntrinsicCallTarget{.Kind = hir::HirIntrinsicKind::PtrAdd, .TargetType = I32, .DirectCallee = FnDef};
        IntrinsicCall.ResultType = I32;
        IntrinsicCall.Span = Span;
        const auto* IntrExpr = Builder.buildCall(IntrinsicCall);
        const auto* TrapExpr = Builder.buildTrap(hir::HirTrapKind::DivideByZero, I32, Span);
        const std::array<const hir::HirStmt*, 2> Stmts = {Builder.buildExprStmt(IntrExpr, {}, Span), Builder.buildReturn(BodyScope, TrapExpr, {}, Span)};
        auto Mut = Builder.sealBeforeFlow(Builder.buildBlock(BodyScope, Stmts, Span));
        const hir::HirFuncBody* Body = Builder.finalizeAfterFlow(std::move(Mut));
        const std::string Dump = HirTextPrinter::printFunctionBody(Session, *Body);
        EXPECT_TRUE(Dump.contains("intrinsic(ptr_add type=i32 callee=trapAndIntrinsic)")) << Dump;
        EXPECT_FALSE(Dump.contains("<indirect>")) << Dump;
        EXPECT_TRUE(Dump.contains("trap(divide_by_zero)")) << Dump;
        EXPECT_TRUE(ink::test::standalone::verifyHirPrinterHeaderStandalone());

        // Exhaustive HirTextPrinter distinguishes omitted SliceRange bounds, CompileDiag warning/error, WrapLayerDepth, and StmtTemporaries.
        const auto WrapParam = Builder.beginFunction(hir::HirFunctionHeader{.OwnerDef = FnDef, .Signature = {.ReturnType = I32}, .Source = SrcId, .Span = Span, .WrapLayerDepth = 2U});
        Builder.setCurrentSource(SrcId, {});
        const auto WrapScope = Builder.pushCleanupScope(WrapParam);
        const auto Zero = Session.constValPool().intern(sema::ComptimeValue::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, 0)));
        const auto* ZeroExpr = Builder.buildConstVal(Zero, I32, hir::PlaceCategory::Rvalue, Span);
        const auto* LeftSlice = Builder.buildSliceRange(ZeroExpr, nullptr, ZeroExpr, false, I32, Span);
        const auto* RightSlice = Builder.buildSliceRange(ZeroExpr, ZeroExpr, nullptr, true, I32, Span);
        const auto* WarnDiag = Builder.buildCompileDiag(true, ZeroExpr, Span);
        const auto* ErrDiag = Builder.buildCompileDiag(false, ZeroExpr, Span);
        const std::array<hir::StmtTemporaryCleanup, 1> Temps = {hir::StmtTemporaryCleanup{hir::LocalSlotId{0U}, {}, {}}};
        const std::array<const hir::HirStmt*, 4> WrapStmts = {
            Builder.buildExprStmt(LeftSlice, Temps, Span),
            Builder.buildExprStmt(RightSlice, {}, Span),
            Builder.buildExprStmt(WarnDiag, {}, Span),
            Builder.buildReturn(WrapScope, ErrDiag, {}, Span),
        };
        auto WrapMut = Builder.sealBeforeFlow(Builder.buildBlock(WrapScope, WrapStmts, Span));
        const hir::HirFuncBody* WrapBody = Builder.finalizeAfterFlow(std::move(WrapMut));
        const std::string WrapDump = HirTextPrinter::printFunctionBody(Session, *WrapBody);
        EXPECT_TRUE(WrapDump.contains("[wrap=2]")) << WrapDump;
        EXPECT_TRUE(WrapDump.contains("[temps=1]")) << WrapDump;
        EXPECT_TRUE(WrapDump.contains("start=<none>, end=const(0 : i32), inclusive=false")) << WrapDump;
        EXPECT_TRUE(WrapDump.contains("start=const(0 : i32), end=<none>, inclusive=true")) << WrapDump;
        EXPECT_TRUE(WrapDump.contains("compile_warning(")) << WrapDump;
        EXPECT_TRUE(WrapDump.contains("compile_error(")) << WrapDump;
    }
} // namespace ink::toolchain::inspect::test
