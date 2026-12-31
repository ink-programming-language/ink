#include "sema_test_helpers.h"

#include "ink/hir/hir_stmt.h"
#include "ink/sema/check/type_checker.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <array>
#include <limits>

namespace ink::sema::test
{
    // Invalidating the declared type evicts its constant, dependent constants and the consuming function, then rebuilds all three.
    TEST(SemaRegressionTest, ConstantTypeInvalidationReachesTransitiveConsumers)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", "comptime const a: i32 = 1; comptime const b: i32 = a + a; public func f() -> i32 { return b; }");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto A = Harness.findDecl(*Module, "a");
        const auto B = Harness.findDecl(*Module, "b");
        const auto F = Harness.findDecl(*Module, "f");
        ASSERT_TRUE(A && B && F);
        auto& Session = *Harness.Session;
        const auto Original = Session.findComptimeConstVal(*B, nullptr);
        ASSERT_TRUE(Original);
        ASSERT_NE(Session.findLoweredBody(BodyLookupKey{*F}), nullptr);
        const auto Type = QueryKey::makeDecl(QueryKind::GlobalDeclType, *A);
        const auto Edges = Session.queryEngine().dependenciesOf(QueryKey::makeDecl(QueryKind::ComptimeConstEval, *A));
        EXPECT_TRUE(std::ranges::contains(Edges, Type, &QueryEdge::Callee));
        Session.queryEngine().invalidateSubgraph(Type);
        EXPECT_FALSE(Session.findVarDetail(*A)->Type.valid());
        EXPECT_FALSE(Session.findComptimeConstVal(*A, nullptr));
        EXPECT_FALSE(Session.findComptimeConstVal(*B, nullptr));
        EXPECT_EQ(Session.findLoweredBody(BodyLookupKey{*F}), nullptr);
        auto Services = Harness.Driver->passes();
        ASSERT_NE(Services.Checker.checkAndLowerFunctionBody(*F), nullptr) << Harness.dumpDiagnostics();
        EXPECT_EQ(Session.findComptimeConstVal(*B, nullptr), Original);
    }

    // Cancellation during a suspended declaration unwinds the producer and the long caller block without publishing pending edges.
    TEST(SemaRegressionTest, CancelsConstantWorkInsideALongFunctionAndRetriesCleanly)
    {
        std::string Source = "comptime const a: i32 = 1 + b; comptime const b: i32 = 2; public func f() -> i32 { _ = a;";
        for (std::size_t Index = 0; Index < 512; ++Index)
        {
            Source += "_ = 1;";
        }
        Source += "return a; }";
        core::CancellationSource Cancel;
        SemaSessionOptions Options;
        Options.Cancel = Cancel.token();
        SemaTestHarness Harness(makeTestTarget(), std::move(Options));
        const auto Mod = Harness.addSourceModule("app", Source);
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto A = Harness.findDecl(*Mod, "a");
        const auto B = Harness.findDecl(*Mod, "b");
        const auto F = Harness.findDecl(*Mod, "f");
        ASSERT_TRUE(A && B && F);
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        const auto Root = QueryKey::makeBody({*F});
        const auto Outer = QueryKey::makeDecl(QueryKind::ComptimeConstEval, *A);
        const auto Inner = QueryKey::makeDecl(QueryKind::ComptimeConstEval, *B);
        Engine.invalidateSubgraph(Inner);
        QueryGuard Incomplete(Engine, Inner, {}, {});
        ASSERT_EQ(Incomplete.enterResult(), QueryEnterResult::Entered);
        Engine.recordDependency(QueryKey::makeDecl(QueryKind::GlobalDeclType, *B), {}, {}, false);
        ASSERT_EQ(Incomplete.finish(QueryOutcome::Success), QueryStatus::Completed);
        Engine.setInstantiatorInvalidator([&](const QueryKey& Key)
                                          {
                                              if (Key == Inner)
                                              {
                                                  EXPECT_TRUE(Engine.isActiveOnStack(Root));
                                                  EXPECT_TRUE(Engine.isActiveOnStack(Outer));
                                                  Cancel.cancel();
                                              }
                                          });
        auto Services = Harness.Driver->passes();
        EXPECT_EQ(Services.Checker.checkAndLowerFunctionBody(*F), nullptr);
        Engine.setInstantiatorInvalidator({});
        ASSERT_TRUE(Cancel.isCancelled());
        for (const auto Key : {Root, Outer, Inner})
        {
            EXPECT_EQ(Engine.statusOf(Key), QueryStatus::NotStarted);
            EXPECT_TRUE(Engine.dependenciesOf(Key).empty());
        }
        EXPECT_EQ(Engine.currentWriteVersion(), 0U);
        EXPECT_TRUE(Harness.Collector.diagnostics().empty());
        ReachabilityCollector Collector(Session);
        EXPECT_FALSE(Collector.collectPackageReachability(Harness.PackageModules, {}, {}, {}, std::nullopt));
        EXPECT_TRUE(Collector.symbolPlans().empty());
        SemaTestHarness Retry;
        const auto RetryMod = Retry.addSourceModule("app", Source);
        ASSERT_TRUE(RetryMod);
        ASSERT_TRUE(Retry.compile().Succeeded) << Retry.dumpDiagnostics();
        const auto RetryA = Retry.findDecl(*RetryMod, "a");
        ASSERT_TRUE(RetryA);
        const auto Value = Retry.Session->findComptimeConstVal(*RetryA, nullptr);
        ASSERT_TRUE(Value);
        EXPECT_EQ(Retry.Session->constValPool().get(*Value).intValue().tryGetInt64(), 3);
    }

    // A bad boolean left operand must not be converted again after checking a forward right operand.
    TEST(SemaRegressionTest, DiagnosesInvalidLogicalOperandOnce)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "comptime const a: bool = 1 && b; comptime const b: bool = true;"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeMismatch), 1U) << Harness.dumpDiagnostics();
    }

    // An explicit unresolved type is not a request to infer the default integer type.
    TEST(SemaRegressionTest, DoesNotInferThroughBrokenConstantAnnotation)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "comptime const a: Missing = 1; public func f() -> i32 { return a; }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeMismatch), 0U);
    }

    // Two uses of an active constant report the first back edge once, without merging intersecting cycles.
    TEST(SemaRegressionTest, DiagnosesDistinctActiveConstantCyclesAtTheRead)
    {
        SemaTestHarness Harness;
        const std::string Text = "comptime const a: i32 = b; comptime const b: i32 = a + a;";
        ASSERT_TRUE(Harness.addSourceModule("app", Text));
        EXPECT_FALSE(Harness.compile().Succeeded);
        const auto Error = Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaDependencyCycle);
        ASSERT_TRUE(Error) << Harness.dumpDiagnostics();
        EXPECT_EQ((*Error)->Span.getBegin().getByteOffset(), Text.find("a + a"));
        EXPECT_EQ((*Error)->Span.getEnd().getByteOffset(), Text.find("a + a") + 1U);
        SemaTestHarness Intersecting;
        ASSERT_TRUE(Intersecting.addSourceModule("app", "comptime const a: i32 = b; comptime const b: i32 = a + b;"));
        EXPECT_FALSE(Intersecting.compile().Succeeded);
        EXPECT_EQ(Intersecting.countDiagnostic(core::DiagnosticKind::SemaDependencyCycle), 2U) << Intersecting.dumpDiagnostics();
    }

    // Omitted parameters check the defining expression once even if a referencing declaration comes first.
    TEST(SemaRegressionTest, NestedDefaultFailuresAreIndependentOfDeclarationOrder)
    {
        const std::string Outer = "func outer(x: i32 = inner()) -> i32 { return x; }\n";
        const std::string Inner = "func inner(y: i32 = missing) -> i32 { return y; }\n";
        for (const auto& Source : {Outer + Inner, Inner + Outer})
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Harness.dumpDiagnostics();
        }
        SemaTestHarness Cycle;
        ASSERT_TRUE(Cycle.addSourceModule("app", Outer + "func inner(y: i32 = outer()) -> i32 { return y; }"));
        EXPECT_FALSE(Cycle.compile().Succeeded);
        EXPECT_EQ(Cycle.countDiagnostic(core::DiagnosticKind::SemaDependencyCycle), 1U) << Cycle.dumpDiagnostics();
    }

    // Untyped rvalues still identify the left-hand source range and allow independent RHS failures.
    TEST(SemaRegressionTest, ReportsNonPlacesBeforeMaterializingAssignmentTargets)
    {
        for (const std::string Left : {"1", "1.0", "nullptr", "(1 + 1)", "true"})
        {
            const std::string Prefix = "public func bad() -> void { ";
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Prefix + Left + " = 2; }"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            const auto Error = Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow);
            ASSERT_TRUE(Error) << Harness.dumpDiagnostics();
            EXPECT_EQ((*Error)->Span.getBegin().getByteOffset(), Prefix.size());
            EXPECT_EQ((*Error)->Span.getEnd().getByteOffset(), Prefix.size() + Left.size());
        }
        SemaTestHarness Both;
        ASSERT_TRUE(Both.addSourceModule("app", "func bad() -> void { 1 += missing; unknown = 2; }"));
        EXPECT_FALSE(Both.compile().Succeeded);
        EXPECT_EQ(Both.countDiagnostic(core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow), 1U);
        EXPECT_EQ(Both.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 2U);
    }

    // Failed conditions never become unconditional loops, and nested statements are still checked.
    TEST(SemaRegressionTest, InvalidConditionsDoNotProduceSpuriousFlowDiagnostics)
    {
        for (const std::string Loop : {"for (; 1; ) {}", "while (1) {}", "do {} while (1);", "if (1) {}", "if (false) {} elif (1) {}"})
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "public func f() -> i32 { " + Loop + " return 1; }"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeMismatch), 1U) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnreachableCode));
        }
        SemaTestHarness Nested;
        ASSERT_TRUE(Nested.addSourceModule("app", "public func f() -> i32 { for (; bad; ) { _ = other; } return 1; }"));
        EXPECT_FALSE(Nested.compile().Succeeded);
        EXPECT_EQ(Nested.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 2U);
        EXPECT_FALSE(Nested.hasDiagnostic(core::DiagnosticKind::SemaWarnUnreachableCode));
        expectSourceDiagnostic("public func f() -> i32 { for (;;) {} return 1; }", core::DiagnosticKind::SemaWarnUnreachableCode);
    }

    // Dynamic global initialization is a direct first write. Later writes to the same global remain updates.
    TEST(SemaRegressionTest, PreservesDynamicGlobalFirstWrite)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "func source() -> i32 { return 42; } var g: i32 = source(); public func update() -> void { g = 7; }");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto G = Harness.findDecl(*Mod, "g");
        const auto F = Harness.findDecl(*Mod, "update");
        ASSERT_TRUE(G && F);
        const auto* Init = Harness.Session->findLoweredBody(BodyLookupKey{*G, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit});
        const auto* Update = Harness.Session->findLoweredBody(BodyLookupKey{*F});
        ASSERT_TRUE(Init && Update);
        ASSERT_EQ(Init->RootBlock->Statements.size(), 1U);
        ASSERT_EQ(Update->RootBlock->Statements.size(), 1U);
        const auto* First = hir::dynCast<hir::HirAssignStmt>(Init->RootBlock->Statements.front());
        const auto* Later = hir::dynCast<hir::HirAssignStmt>(Update->RootBlock->Statements.front());
        ASSERT_TRUE(First && Later);
        EXPECT_EQ(First->Mode, hir::AssignmentMode::FirstOrRebuildInit);
        EXPECT_EQ(First->Plan.Init, hir::AssignmentInitKind::Direct);
        EXPECT_EQ(Later->Mode, hir::AssignmentMode::Update);
        EXPECT_EQ(Later->Plan.Update.Kind, hir::AssignmentUpdateKind::TrivialBitwiseStore);
    }

    // Every compound assignment must retain its independent expected operator in frozen HIR. Plain assignment has none.
    TEST(SemaRegressionTest, MapsEveryCompoundAssignmentToItsBinaryOperation)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
public func apply(p: *i32, x: i32) -> void {
    *p = x;
    *p += x;
    *p -= x;
    *p *= x;
    *p /= x;
    *p %= x;
    *p &= x;
    *p |= x;
    *p ^= x;
    *p <<= x;
    *p >>= x;
}
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "apply");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        using Op = hir::HirBinaryOpKind;
        constexpr std::optional<Op> Expected[] = {
            std::nullopt,
            Op::Add,
            Op::Sub,
            Op::Mul,
            Op::Div,
            Op::Mod,
            Op::BitAnd,
            Op::BitOr,
            Op::BitXor,
            Op::Shl,
            Op::Shr,
        };
        const auto Statements = Body->RootBlock->Statements;
        ASSERT_EQ(Statements.size(), std::size(Expected));
        for (std::size_t I = 0U; I < Statements.size(); ++I)
        {
            const auto* Assignment = hir::dynCast<hir::HirAssignStmt>(Statements[I]);
            ASSERT_NE(Assignment, nullptr);
            EXPECT_EQ(Assignment->CompoundOp, Expected[I]) << I;
        }
    }

    // Definition-site warnings occur once but each omitted argument materializes its own caller temporary.
    TEST(SemaRegressionTest, ChecksDefaultOnceAndRebuildsTemporaryForEachCall)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
#[deprecated] func old() -> i32 { return 7; }
func take(x: i32, y: &const i32 = old()) -> void {}
#[allow(deprecated)] func silent(y: i32 = old()) -> void {}
public func run() -> void { take(1); take(2); silent(); }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U);
        const auto Take = Harness.findDecl(*Module, "take");
        const auto Run = Harness.findDecl(*Module, "run");
        ASSERT_TRUE(Take && Run);
        EXPECT_FALSE(Harness.Session->checkedDefaultArg(*Take, 0U).wasChecked());
        EXPECT_NE(Harness.Session->checkedDefaultArg(*Take, 1U).expression(), nullptr);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Run});
        ASSERT_NE(Body, nullptr);
        ASSERT_EQ(Body->RootBlock->Statements.size(), 3U);
        std::array<hir::LocalSlotId, 2> Temporaries;
        for (std::size_t I = 0U; I < Temporaries.size(); ++I)
        {
            const auto* Statement = hir::dynCast<hir::HirExprStmt>(Body->RootBlock->Statements[I]);
            ASSERT_NE(Statement, nullptr);
            const auto* Call = hir::dynCast<hir::HirCallExpr>(Statement->Expr);
            ASSERT_NE(Call, nullptr);
            ASSERT_EQ(Call->OrderedEvalArgs.size(), 2U);
            const auto* Borrow = hir::dynCast<hir::HirBindRefExpr>(Call->OrderedEvalArgs[1]);
            ASSERT_NE(Borrow, nullptr);
            const auto* Temporary = hir::dynCast<hir::HirStmtExpr>(Borrow->TargetPlace);
            ASSERT_NE(Temporary, nullptr);
            const auto* Ref = hir::dynCast<hir::HirSlotRefExpr>(Temporary->ResultExpr);
            ASSERT_NE(Ref, nullptr);
            Temporaries[I] = Ref->Slot;
        }
        EXPECT_NE(Temporaries[0], Temporaries[1]);
        Harness.Session->queryEngine().invalidateSubgraph(QueryKey::makeDecl(QueryKind::DeclSignature, *Take));
        EXPECT_TRUE(Harness.Session->checkedDefaultArgs(*Take).empty());
    }

    // A failed default remains a failure on a second check without reporting its error again.
    TEST(SemaRegressionTest, ReusesFailedDefaultWithoutLosingTheFailure)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", "func broken(x: i32 = missing) -> void {}");
        ASSERT_TRUE(Module);
        EXPECT_FALSE(Harness.compile().Succeeded);
        const auto Def = Harness.findDecl(*Module, "broken");
        ASSERT_TRUE(Def);
        EXPECT_TRUE(Harness.Session->checkedDefaultArg(*Def, 0U).failed());
        auto Services = Harness.Driver->passes();
        EXPECT_FALSE(Services.Checker.checkDefaultArguments(*Def));
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Harness.dumpDiagnostics();
    }

    // Invalid inferred values are diagnostic-only, whether the variable is referenced or unused.
    TEST(SemaRegressionTest, InvalidInferredLocalsNeverProduceHir)
    {
        for (const auto* Text : {"func f() -> i32 { var x = missing; return x; }", "func f() -> i32 { var x = [1, true]; return 1; }"})
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Text));
            auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_TRUE(Out.HirModules.empty());
        }
    }

    // Both inferred and discarded collections retain their two evaluations in a constructed array.
    TEST(SemaRegressionTest, InferredAndDiscardedArraysReachHir)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f() -> i32 { var x = [1, 2]; _ = [1, 2]; return 1; }"));
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_EQ(Out.HirModules.size(), 1U);
        ASSERT_EQ(Out.HirModules.front()->functions().size(), 1U);
        const auto Stmts = Out.HirModules.front()->functions().front()->RootBlock->Statements;
        ASSERT_EQ(Stmts.size(), 3U);
        ASSERT_EQ(Stmts[0]->kind(), hir::HirStmtKind::SlotInit);
        ASSERT_EQ(Stmts[1]->kind(), hir::HirStmtKind::Expr);
        for (const auto* Value : {static_cast<const hir::HirSlotInitStmt*>(Stmts[0])->InitValue, static_cast<const hir::HirExprStmt*>(Stmts[1])->Expr})
        {
            ASSERT_EQ(Value->kind(), hir::HirExprKind::Construct);
            const auto* Array = static_cast<const hir::HirConstructExpr*>(Value);
            EXPECT_EQ(Array->Plan.InitKind, hir::ConstructInitKind::ArrayElementsOrRepeat);
            EXPECT_EQ(Array->OrderedEvalArgs.size(), 2U);
            EXPECT_EQ(Harness.Session->typeTable().get(Array->type()).ArrayCount, 2U);
        }
    }

    // Membership and fallback operators cannot be dispatched to the HIR arithmetic builder.
    TEST(SemaRegressionTest, UnsupportedBinaryOperatorsReportAtTheOperator)
    {
        for (const auto* Op : {"in", "!in", "orelse"})
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", std::string("func f(x: i32) -> i32 { return x ") + Op + " x; }"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp));
        }
    }

    // Local struct and type alias declarations lower cleanly, while non-type expressions in local tuple type syntax are diagnosed as unsupported syntax (INK-S0782).
    TEST(SemaRegressionTest, UnsupportedStatementsAreDiagnosed)
    {
        for (const auto* Text : {"func f() -> i32 { struct LocalS { var x: i32; } const s = LocalS(x = 7); return s.x; }", "func f() -> i32 { using I = i32; const v: I = 1; return v; }"})
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Text));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }
        SemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", "func f() -> i32 { var v: tuple[(comptime if (true) 3 else i32)]; return 0; }"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedSyntax)) << Bad.dumpDiagnostics();
    }

    // Switch initialization executes exactly once before dispatch, and the copied case patterns survive the checker.
    TEST(SemaRegressionTest, SwitchInitializerAndPatternsSurviveLowering)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "public func f() -> i32 { var x: i32 = 0; switch (x = 1; x) { case 1, 2: { return x; } default: { return 0; } } }"));
        auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded);
        ASSERT_EQ(Out.HirModules.size(), 1U);
        ASSERT_EQ(Out.HirModules.front()->functions().size(), 1U);
        const auto* Block = Out.HirModules.front()->functions().front()->RootBlock;
        ASSERT_NE(Block, nullptr);
        ASSERT_EQ(Block->Statements.size(), 2U);
        ASSERT_EQ(Block->Statements.back()->kind(), hir::HirStmtKind::Switch);
        const auto* Switch = static_cast<const hir::HirSwitchStmt*>(Block->Statements.back());
        ASSERT_EQ(Switch->InitStmts.size(), 1U);
        EXPECT_EQ(Switch->InitStmts.front()->kind(), hir::HirStmtKind::Assign);
        ASSERT_EQ(Switch->Arms.size(), 1U);
        EXPECT_EQ(Switch->Arms.front().Patterns.size(), 2U);
    }

    // Only a reachable default break contributes to fallthrough from a non-void function.
    TEST(SemaRegressionTest, ExhaustiveSwitchIgnoresDefaultBreak)
    {
        for (bool Complete : {true, false})
        {
            SemaTestHarness Harness;
            const std::string Cases = Complete ? "true, false" : "true";
            ASSERT_TRUE(Harness.addSourceModule("app", "func f(flag: bool) -> i32 { switch (flag) { case " + Cases + ": { return 1; } default: { break; } } }"));
            EXPECT_EQ(Harness.compile().Succeeded, Complete);
            EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnreachableDefault), Complete);
            EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaNonVoidFunctionMissingReturn), !Complete);
        }
    }

    // A fresh delayed const in the loop is initialized once per iteration. Its outer equivalent is not.
    TEST(SemaRegressionTest, LoopEntryResetsOnlyItsOwnLocals)
    {
        SemaTestHarness Good;
        ASSERT_TRUE(Good.addSourceModule("app", "func f(c: bool) -> void { while (c) { const x: i32; x = 1; _ = x; } }"));
        EXPECT_TRUE(Good.compile().Succeeded);
        SemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", "func f(c: bool) -> void { while (c) { const x: i32; while (c) { x = 1; _ = x; } } }"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaConstDelayedInitInLoop));
    }

    // A defer-local declaration shadows its outer namesake, while a nested loop can still capture an outer slot.
    TEST(SemaRegressionTest, DeferCapturesOnlyFreeSlots)
    {
        SemaTestHarness Good;
        ASSERT_TRUE(Good.addSourceModule("app", "func f() -> void { var y: i32; defer { var y: i32 = 1; _ = y; } }"));
        EXPECT_TRUE(Good.compile().Succeeded);
        SemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", "func f(c: bool) -> void { var y: i32; defer { while (c) { _ = y; } } }"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaDeferBindsUninitializedVar));
    }

    // Nested fixed-point solving must not recursively repeat the formal pass or duplicate diagnostics.
    TEST(SemaRegressionTest, NestedLoopsHaveOneFormalPass)
    {
        SemaTestHarness Harness;
        std::string Text = "func f(c: bool) -> void { var x: i32;";
        for (int I = 0; I < 26; ++I)
        {
            Text += "while (c) {";
        }
        Text += "_ = x;";
        Text.append(27, '}');
        ASSERT_TRUE(Harness.addSourceModule("app", Text));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUseOfUninitializedVar), 1U);
    }

    // Constant switch patterns must see the local compile-time table of their active function.
    TEST(SemaRegressionTest, LocalComptimeConstInSwitch)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(x: i32) -> i32 { comptime const v: i32 = 2; switch (x) { case v: {return 0;} default: {return 1;} } }"));
        EXPECT_TRUE(Harness.compile().Succeeded);
    }

    // A failed global initializer must not trigger a second dynamic expression check.
    TEST(SemaRegressionTest, GlobalInitializerDiagnosesOnce)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "var n: i32 = missing;"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U);
    }

    // The declaration positions are owned by the session even after its driver has gone away.
    TEST(SemaRegressionTest, ExpandedPositionsOutliveDriver)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "func f() -> void {} func g() -> void {}");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded);
        Harness.Driver.reset();
        const auto* Record = Harness.Session->findExpandedContainer(Harness.Session->getSourceModule(*Mod)->moduleDef(), nullptr);
        ASSERT_NE(Record, nullptr);
        ASSERT_EQ(Record->DeclarationPositions.size(), 2U);
        EXPECT_EQ(Record->DeclarationPositions.back().ExpandedOrder, 1U);
    }

    // A session can outlive nested drivers and must restore the prior invalidator on teardown.
    TEST(SemaRegressionTest, RestoresSessionHooksAfterDriverTeardown)
    {
        SemaTestHarness Harness;
        Harness.Driver.reset();
        auto& Engine = Harness.Session->queryEngine();
        unsigned Calls = 0;
        Engine.setInstantiatorInvalidator([&](const QueryKey&)
                                          {
                                              ++Calls;
                                          });
        const auto Root = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0, 0});
        auto First = std::make_unique<SemaDriver>(*Harness.Session);
        {
            SemaDriver Second(*Harness.Session);
            First.reset();
            Engine.invalidateSubgraph(Root);
            EXPECT_EQ(Calls, 0U);
        }
        Engine.invalidateSubgraph(Root);
        EXPECT_EQ(Calls, 1U);
        {
            SemaDriver Third(*Harness.Session);
            Engine.invalidateSubgraph(Root);
        }
        Engine.invalidateSubgraph(Root);
        EXPECT_EQ(Calls, 2U);
        Engine.setInstantiatorInvalidator({});
    }

    // An invalidated callee signature evicts its own body and direct callers, preserving unrelated bodies.
    TEST(SemaRegressionTest, BodyDependsOnSignaturesItReads)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "func target() -> i32 { return 1; } func caller() -> i32 { return target(); } func other() -> i32 { return 2; }");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded);
        const auto* Record = Harness.Session->findExpandedContainer(Harness.Session->getSourceModule(*Mod)->moduleDef(), nullptr);
        ASSERT_NE(Record, nullptr);
        const auto& Decls = Record->OrderedDecls;
        ASSERT_EQ(Decls.size(), 3U);
        auto& Queries = Harness.Session->queryEngine();
        Queries.invalidateSubgraph(QueryKey::makeDecl(QueryKind::DeclSignature, Decls[0]));
        EXPECT_EQ(Queries.statusOf(QueryKey::makeBody({Decls[0]})), QueryStatus::NotStarted);
        EXPECT_EQ(Queries.statusOf(QueryKey::makeBody({Decls[1]})), QueryStatus::NotStarted);
        EXPECT_EQ(Queries.statusOf(QueryKey::makeBody({Decls[2]})), QueryStatus::Completed);
    }

    // Missing signature reads block subsequent reuse until a concrete signature can be loaded.
    TEST(SemaRegressionTest, IncompleteSignatureReadPreventsCacheHit)
    {
        SemaTestHarness Harness;
        auto& Queries = Harness.Session->queryEngine();
        const auto Key = QueryKey::makeBody({hir::DefId{0, 8}});
        const hir::DefId Missing{0U, 9U};
        // Pure findFunctionDetail must not record query dependency edges.
        {
            const auto PureKey = QueryKey::makeBody({hir::DefId{0, 7}});
            QueryGuard Pure(Queries, PureKey, {}, {});
            ASSERT_EQ(Pure.enterResult(), QueryEnterResult::Entered);
            EXPECT_EQ(Harness.Session->findFunctionDetail(Missing), nullptr);
            EXPECT_EQ(Pure.finish(QueryOutcome::Success), QueryStatus::Completed);
            EXPECT_TRUE(Queries.dependenciesComplete(PureKey));
        }
        {
            QueryGuard First(Queries, Key, {}, {});
            ASSERT_EQ(First.enterResult(), QueryEnterResult::Entered);
            EXPECT_EQ(Harness.Session->readFunctionSignature(Missing, {}, {}), nullptr);
            EXPECT_EQ(First.finish(QueryOutcome::Success), QueryStatus::Completed);
        }
        EXPECT_FALSE(Queries.dependenciesComplete(Key));
        Harness.Session->storeFunctionDetail(Missing, SemFunctionDetail{});
        QueryGuard Retry(Queries, Key, {}, {});
        ASSERT_EQ(Retry.enterResult(), QueryEnterResult::Entered);
        ASSERT_NE(Harness.Session->readFunctionSignature(Missing, {}, {}), nullptr);
        EXPECT_EQ(Retry.finish(QueryOutcome::Success), QueryStatus::Completed);
        EXPECT_TRUE(Queries.dependenciesComplete(Key));
    }

    // Discarding a losing overload retains its nested query reads without publishing the query itself.
    TEST(SemaRegressionTest, RejectedCandidatePreservesTransitiveInputs)
    {
        SemaTestHarness Harness;
        auto& Queries = Harness.Session->queryEngine();
        const auto Caller = QueryKey::makeBody({hir::DefId{0, 1}});
        const auto Nested = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0, 2});
        const auto Input = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0, 3});
        QueryGuard Owner(Queries, Caller, {}, {});
        CandidateDiagnostics Candidate;
        {
            CandidateEffectScope Scope(Harness.Session->diagEmitter(), Candidate);
            QueryGuard Guard(Queries, Nested, {}, {});
            Queries.recordDependency(Input, {}, {});
            ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
        }
        Harness.Session->queryEngine().finishCandidateEffects(Candidate, false);
        EXPECT_EQ(Queries.statusOf(Nested), QueryStatus::NotStarted);
        ASSERT_EQ(Owner.finish(QueryOutcome::Success), QueryStatus::Completed);
        Queries.invalidateSubgraph(Input);
        EXPECT_EQ(Queries.statusOf(Caller), QueryStatus::NotStarted);
    }

    // A qualified miss affects overload selection even for a losing candidate. Only that module and name invalidate the caller.
    TEST(SemaRegressionTest, CandidateNameMissInvalidatesOnlyTheMatchingLookup)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app.lib", "public func present() -> void {}");
        const auto Consumer = Harness.addSourceModule("app.main", "public func run() -> void {}");
        ASSERT_TRUE(Module && Consumer);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Run = Harness.findDecl(*Consumer, "run");
        ASSERT_TRUE(Run);
        INK_ASSERT_OK_AND_ASSIGN(const auto Source, Harness.Sources.tryAddSource("use.ink", "lib.missing"));
        const auto Span = core::SourceRange::fromByteOffsets(4U, 11U);
        auto& Session = *Harness.Session;
        auto& Queries = Session.queryEngine();
        const auto Missing = core::NamePool::instance().intern("missing");
        const auto Present = core::NamePool::instance().intern("present");
        const QueryKey Probe{.Kind = QueryKind::NegativeNameProbe, .QueryingModule = *Module, .ProbedName = Missing};
        const auto Caller = QueryKey::makeBody({*Run});
        const VisibilityAccessContext Access{.FromModule = *Consumer};
        Queries.invalidateSubgraph(Caller);
        for (bool Selected : {false, true})
        {
            SCOPED_TRACE(Selected);
            QueryGuard Owner(Queries, Caller, Source, {});
            ASSERT_EQ(Owner.enterResult(), QueryEnterResult::Entered);
            CandidateDiagnostics Candidate;
            {
                CandidateEffectScope Scope(Session.diagEmitter(), Candidate);
                const auto Lookup = Session.nameResolver().lookupQualifiedInModule(*Module, Missing, Access, Source, Span);
                ASSERT_TRUE(Lookup);
                EXPECT_EQ(Lookup->Kind, LookupOutcomeKind::NotFound);
                const auto Found = Session.nameResolver().lookupQualifiedInModule(*Module, Present, Access, Source, {});
                ASSERT_TRUE(Found);
                EXPECT_EQ(Found->Kind, LookupOutcomeKind::Decls);
            }
            Queries.finishCandidateEffects(Candidate, Selected);
            ASSERT_EQ(Owner.finish(QueryOutcome::Success), QueryStatus::Completed);
            const auto Edges = Queries.dependenciesOf(Caller);
            ASSERT_EQ(Edges.size(), 1U);
            EXPECT_EQ(Edges.front().Callee, Probe);
            EXPECT_EQ(Edges.front().TriggerSource, Source);
            EXPECT_EQ(Edges.front().TriggerSpan, Span);
            EXPECT_TRUE(Queries.dependenciesComplete(Caller));
            EXPECT_EQ(Queries.statusOf(Probe), QueryStatus::NotStarted);
            Queries.invalidateSubgraph(QueryKey{.Kind = QueryKind::NegativeNameProbe, .QueryingModule = *Module, .ProbedName = Present});
            Queries.invalidateSubgraph(QueryKey{.Kind = QueryKind::NegativeNameProbe, .QueryingModule = *Consumer, .ProbedName = Missing});
            EXPECT_EQ(QueryGuard(Queries, Caller, Source, {}).enterResult(), QueryEnterResult::CacheHitCompleted);
            Queries.invalidateSubgraph(Probe);
            EXPECT_EQ(Queries.statusOf(Caller), QueryStatus::NotStarted);
            EXPECT_TRUE(Queries.dependenciesOf(Caller).empty());
        }
    }

    // A substitution failure transfers its missing name to the consumer, while deferred expansion discards this attempt's reads.
    TEST(SemaRegressionTest, CandidateRollbackTransfersOnlyRetainedNameProbes)
    {
        for (const auto Outcome : {QueryOutcome::SubstitutionFailure, QueryOutcome::PendingExpansion})
        {
            SCOPED_TRACE(Outcome == QueryOutcome::SubstitutionFailure ? "substitution failure" : "pending expansion");
            SemaTestHarness Harness;
            auto& Queries = Harness.Session->queryEngine();
            const auto Caller = QueryKey::makeBody({{0U, 1U}});
            const auto Nested = QueryKey::makeDecl(QueryKind::DeclSignature, {0U, 2U});
            const QueryKey Probe{.Kind = QueryKind::NegativeNameProbe, .QueryingModule = {0U}, .ProbedName = core::NamePool::instance().intern("missing")};
            QueryGuard Owner(Queries, Caller, {}, {});
            CandidateDiagnostics Candidate;
            {
                CandidateEffectScope Scope(Harness.Session->diagEmitter(), Candidate);
                QueryGuard Guard(Queries, Nested, {}, {});
                ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
                Queries.recordNegativeNameProbe(Probe.QueryingModule, Probe.ProbedName, {}, {});
                EXPECT_EQ(Guard.finish(Outcome), QueryStatus::NotStarted);
            }
            Queries.finishCandidateEffects(Candidate, false);
            ASSERT_EQ(Owner.finish(QueryOutcome::Success), QueryStatus::Completed);
            EXPECT_EQ(Queries.statusOf(Nested), QueryStatus::NotStarted);
            const auto Edges = Queries.dependenciesOf(Caller);
            if (Outcome == QueryOutcome::SubstitutionFailure)
            {
                ASSERT_EQ(Edges.size(), 1U);
                EXPECT_EQ(Edges.front().Callee, Probe);
            }
            else
            {
                EXPECT_TRUE(Edges.empty());
            }
            Queries.invalidateSubgraph(Probe);
            EXPECT_EQ(Queries.statusOf(Caller), Outcome == QueryOutcome::SubstitutionFailure ? QueryStatus::NotStarted : QueryStatus::Completed);
        }
    }

    // A nested candidate remains tentative until its parent wins, including queries that emitted no warning.
    TEST(SemaRegressionTest, CandidateWritesFollowOuterSelection)
    {
        for (bool Selected : {false, true})
        {
            SemaTestHarness Harness;
            auto& Queries = Harness.Session->queryEngine();
            const auto Key = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0, 3});
            CandidateDiagnostics Outer;
            {
                CandidateEffectScope OuterScope(Harness.Session->diagEmitter(), Outer);
                CandidateDiagnostics Inner;
                {
                    CandidateEffectScope InnerScope(Harness.Session->diagEmitter(), Inner);
                    QueryGuard Guard(Queries, Key, {}, {});
                    ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
                    ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
                }
                Harness.Session->queryEngine().finishCandidateEffects(Inner, true);
                EXPECT_NE(Queries.visibleVersion(Key), 0U);
            }
            EXPECT_EQ(Queries.statusOf(Key), QueryStatus::NotStarted);
            Harness.Session->queryEngine().finishCandidateEffects(Outer, Selected);
            EXPECT_EQ(Queries.statusOf(Key), Selected ? QueryStatus::Completed : QueryStatus::NotStarted);
        }
    }

    // Fixture identities must remain bound in builds that compile all INK_CHECK calls away.
    TEST(SemaRegressionTest, RequiredBuiltinIdentitiesAndModuleOwnership)
    {
        BuiltinSemaTestHarness Harness;
        const auto Builtin = Harness.Session->findModuleByPath("std.builtin");
        ASSERT_TRUE(Builtin);
        const auto& Items = Harness.Session->wellKnownItems();
        EXPECT_TRUE(Items.verifyBuiltinModuleBindings(*Harness.Session, *Builtin));
        EXPECT_FALSE(Items.verifyBuiltinModuleBindings(*Harness.Session, {}));
        EXPECT_FALSE(Items.verifyCoreModuleBindings(*Harness.Session, {}));
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(x: i32) -> i32 { return move[i32](x); }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidCastForm));
    }

    // Sibling aliases resolve against the importing package. Escaping the package reports the relative path.
    TEST(SemaRegressionTest, RelativeImportUsesSameTargetForGraphAndBinding)
    {
        SemaTestHarness Harness;
        const auto Target = Harness.addSourceModule("app.lib", "public func f() -> i32 { return 1; }");
        const auto Caller = Harness.addSourceModule("app.main", "from .lib import f as g; func h() -> i32 { return g(); }");
        ASSERT_TRUE(Target && Caller);
        ASSERT_TRUE(Harness.compile().Succeeded);
        const auto Edges = Harness.Session->moduleGraph().dependenciesOf(*Caller);
        ASSERT_EQ(Edges.size(), 1U);
        EXPECT_EQ(Edges.front().Target, *Target);
        SemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app.main", "from ..lib import f;"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaRelativeImportEscapesPackage));
    }

    // Distinct allocations of equal byte strings intern once, while float sign and declared type are significant.
    TEST(SemaRegressionTest, ConstantsInternByTypedValue)
    {
        ConstValPool Pool;
        const auto First = Pool.intern(ComptimeValue::makeString({1U}, std::string("x\0z", 3U)));
        EXPECT_EQ(First, Pool.intern(ComptimeValue::makeString({1U}, std::string("x\0z", 3U))));
        EXPECT_NE(First, Pool.intern(ComptimeValue::makeString({2U}, std::string("x\0z", 3U))));
        EXPECT_NE(Pool.intern(ComptimeValue::makeFloat64({3U}, 0.0)), Pool.intern(ComptimeValue::makeFloat64({3U}, -0.0)));
        EXPECT_EQ(Pool.size(), 4U);
    }

    // Array products and trailing tuple padding must respect the target isize limit and never seed failed entries.
    TEST(SemaRegressionTest, CompositeLayoutBoundariesAndMissingLayouts)
    {
        SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86));
        LayoutCalculator Layouts(*Harness.Session);
        auto& Types = Harness.Session->typeTable();
        const auto Byte = Types.builtinInt(8U, hir::Signedness::Unsigned);
        const auto Word = Types.builtinInt(32U, hir::Signedness::Unsigned);
        const auto Limit = std::numeric_limits<std::int32_t>::max();
        const auto Largest = Types.internArray(Byte, Limit);
        ASSERT_NE(Layouts.computeLayout(Largest, {}, {}), nullptr);
        const std::array Elements = {Word, Types.internArray(Byte, Limit - 4)};
        for (const auto Type : {Types.internArray(Word, std::numeric_limits<std::uint64_t>::max()), Types.internTuple(Elements), Types.internNominal(hir::DefId{0U, 9U}, hir::TypeFlags::None)})
        {
            EXPECT_EQ(Layouts.computeLayout(Type, {}, {}), nullptr);
            EXPECT_EQ(Harness.Session->layoutTable().findLayout(Type), nullptr);
        }
        Harness.Session->diagEmitter().finishRequest(false);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaObjectSizeExceedsIsizeMax), 2U);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnavailableTypeLayout));
    }

    // Nonadjacent subranges hidden inside an earlier long interval each need their own overlap diagnostic.
    TEST(SemaRegressionTest, LongIntervalConflictsWithEachNestedCase)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(n: i32) -> void { switch (n) { case 0..=100: {} case 1..=2: {} case 3..=4: {} default: {} } }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern), 2U);
    }

    // Invalid parameter names, reserved names and missing initializers each fail in the declaration phase.
    TEST(SemaRegressionTest, DeclarationDiagnostics)
    {
        expectSourceDiagnostic(R"ink(func f(x: i32, x: i32) -> void {})ink", core::DiagnosticKind::SemaDuplicateDeclaration);
        expectSourceDiagnostic(R"ink(func bool() -> void {})ink", core::DiagnosticKind::SemaHardReservedTopLevelName);
        expectSourceDiagnostic(R"ink(comptime const x: i32;)ink", core::DiagnosticKind::SemaComptimeConstMissingInit);
        expectSourceDiagnostic(R"ink(comptime var x: i32 = 1;)ink", core::DiagnosticKind::SemaComptimeVarInvalidScope);
        expectSourceDiagnostic(R"ink(func __unknown__() -> void {})ink", core::DiagnosticKind::SemaUnknownReservedDunderName);
        expectSourceDiagnostic(R"ink(var x: i32;)ink", core::DiagnosticKind::SemaRuntimeGlobalMissingInit);
        expectSourceDiagnostic(R"ink(func f(x: void) -> void {})ink", core::DiagnosticKind::SemaInvalidVoidTypePosition);
        expectSourceDiagnostic(R"ink(var x: &i32 = 1;)ink", core::DiagnosticKind::SemaInvalidReferenceTypePosition);
        expectSourceDiagnostic(R"ink(func f(x: &i32 = 1) -> void {})ink", core::DiagnosticKind::SemaMutRefParamDefaultForbidden);
    }

    // Numeric traps, invalid calls and malformed switch patterns each have dedicated use-site diagnostics.
    TEST(SemaRegressionTest, ExpressionDiagnostics)
    {
        expectSourceDiagnostic(R"ink(func f() -> i32 { return 1 / 0; })ink", core::DiagnosticKind::SemaUntypedIntDivZeroOrNegShift);
        expectSourceDiagnostic(R"ink(func f() -> void { _ = 18446744073709551616; })ink", core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow);
        expectSourceDiagnostic(R"ink(func f() -> void { var n = nullptr; })ink", core::DiagnosticKind::SemaBareNullptrWithoutExpectedType);
        expectSourceDiagnostic(R"ink(func f() -> i8 { return 256; })ink", core::DiagnosticKind::SemaUntypedIntOutOfRangeForTarget);
        expectSourceDiagnostic(R"ink(func f(x: i32) -> void { x(); })ink", core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref);
        expectSourceDiagnostic(R"ink(func f(x: i32) -> i32 { return x.missing; })ink", core::DiagnosticKind::SemaMemberNotFound);
        expectSourceDiagnostic(R"ink(func g(x: i32) -> void {} func f() -> void { g(); })ink", core::DiagnosticKind::SemaNoMatchingOverload);
        expectSourceDiagnostic(R"ink(comptime func g() -> i32 {return 1;} func f() -> i32 { return g(); })ink", core::DiagnosticKind::SemaComptimeFuncCalledInRuntime);
        expectSourceDiagnostic(R"ink(func f(x: i32) -> void { switch (x) { case 3..=1: {} default: {} } })ink", core::DiagnosticKind::SemaSwitchEmptyRangePattern);
        expectSourceDiagnostic(R"ink(func f(x: i32) -> void { switch (x) { default: {} default: {} } })ink", core::DiagnosticKind::SemaSwitchDuplicateDefault);
        expectSourceDiagnostic(R"ink(func f(x: bool, a: i32) -> void { _ = if (x) a else true; })ink", core::DiagnosticKind::SemaBranchTypeUnifyFailed);
    }

    // Definite assignment, moves and label checks distinguish their respective failure cases.
    TEST(SemaRegressionTest, ControlFlowDiagnostics)
    {
        expectSourceDiagnostic(R"ink(func f() -> void { outer: while (true) { outer: while (true) {} } })ink", core::DiagnosticKind::SemaDuplicateLoopLabel);
        expectSourceDiagnostic(R"ink(func f() -> void { var x: i32 = 0; _ = move(x); _ = x; })ink", core::DiagnosticKind::SemaUseAfterMove);
        expectSourceDiagnostic(R"ink(func f(c: bool) -> i32 { var x: i32; if (c) { x = 1; } return x; })ink", core::DiagnosticKind::SemaUseOfMaybeInitializedVar);
        expectSourceDiagnostic(R"ink(func f() -> void { _ += 1; })ink", core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow);
        expectSourceDiagnostic(R"ink(func f() -> void { const x: &i32; })ink", core::DiagnosticKind::SemaUninitializedLocalReference);
        expectSourceDiagnostic(R"ink(func f() -> void { break; })ink", core::DiagnosticKind::SemaUndefinedBreakContinueTarget);
    }

    // Initializer hooks, imported symbol names and allocator attributes are checked after binding.
    TEST(SemaRegressionTest, AttributeDiagnostics)
    {
        expectSourceDiagnostic(R"ink(#[init] func boot() -> void {} func f() -> void { boot(); })ink", core::DiagnosticKind::SemaInitHookDirectReferenceForbidden);
        expectSourceDiagnostic(R"ink(#[noreturn] var x: i32 = 1;)ink", core::DiagnosticKind::SemaAttributeTargetOrScopeMismatch);
        expectSourceDiagnostic(R"ink(#[abi("C")] #[linkImport("")] func f() -> void;)ink", core::DiagnosticKind::SemaInvalidExternalSymbolName);
        expectSourceDiagnostic(R"ink(#[globalAllocator] var n: i32 = 1;)ink", core::DiagnosticKind::SemaInvalidGlobalAllocator);
        expectSourceDiagnostic(R"ink(#[abi("C")] #[linkImport("f")] #[linkExport("f")] public func f() -> void;)ink", core::DiagnosticKind::SemaLinkImportExportConflict);
        expectSourceDiagnostic(R"ink(#[abi("C")] #[linkImport("f")] func first(a: i32) -> void; #[abi("C")] #[linkImport("f")] func second(a: bool) -> void;)ink", core::DiagnosticKind::SemaIncompatibleLinkImportSymbol);
    }

    // Unreachable code, deprecated calls, invalid shift widths and unknown lints remain recoverable.
    TEST(SemaRegressionTest, WarningDiagnostics)
    {
        expectSourceDiagnostic(R"ink(func f() -> i32 { return 1; return 2; })ink", core::DiagnosticKind::SemaWarnUnreachableCode);
        expectSourceDiagnostic(R"ink(#[deprecated] func old() -> void {} func f() -> void { old(); })ink", core::DiagnosticKind::SemaWarnDeprecatedUse);
        expectSourceDiagnostic(R"ink(func f(x: i32) -> i32 { return x << 64; })ink", core::DiagnosticKind::SemaWarnShiftOutOfRange);
        expectSourceDiagnostic(R"ink(#[allow(no_such_lint)] func f() -> void {})ink", core::DiagnosticKind::SemaWarnUnknownLint);
    }

    // The core catalog must have a unique semantic lint bit for every semantic warning.
    TEST(SemaRegressionTest, WarningCatalogMatchesLintRegistry)
    {
        const LintRegistry Registry;
        constexpr core::DiagnosticKind Kinds[] = {
#define INK_DIAGNOSTIC(Name, ...) core::DiagnosticKind::Name,
#include "ink/core/diagnostic/diagnostic_user.def"
#undef INK_DIAGNOSTIC
        };
        std::size_t Count = 0U;
        for (const auto Kind : Kinds)
        {
            if (core::diagnosticDomain(Kind) == core::DiagnosticDomain::Semantic && core::diagnosticDefaultSeverity(Kind) == core::DiagnosticSeverity::Warning)
            {
                EXPECT_TRUE(Registry.bitForDiagnostic(Kind)) << core::diagnosticCode(Kind);
                ++Count;
            }
        }
        EXPECT_EQ(Registry.descriptors().size(), Count);
    }

    // Attribute evaluation can fold literals without performing runtime name lookup before signature binding.
    TEST(SemaRegressionTest, AttributeConstantPolicy)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(#[abi("C" + "")] #[linkImport("ab" + "cd")] func imported() -> void; #[init(1 + 2 * 3)] func boot() -> void {})ink"));
        EXPECT_TRUE(Harness.compile().Succeeded);
        expectSourceDiagnostic(R"ink(#[abi(unknown())] func f() -> void {})ink", core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict);
    }

    // Generic labels on builtins, non-type aliases and indirect metadata names are rejected by separate validators.
    TEST(SemaRegressionTest, TypeAndMetadataSyntaxDiagnostics)
    {
        expectSourceDiagnostic("using Alias = i32; #[Alias] func f() -> void {}", core::DiagnosticKind::SemaMetaPathNotCanonical);
        expectSourceDiagnostic("func f(x: slice[n = i32]) -> void {}", core::DiagnosticKind::SemaNamedArgOnBuiltinType);
        expectSourceDiagnostic("using Alias = 1;", core::DiagnosticKind::SemaTypeAliasNotAType);
        expectSourceDiagnostic("func f(x: (1)) -> void {}", core::DiagnosticKind::SemaInvalidTypeofOperand);
    }

    // Type bodies restrict Self, nested blocks cannot shadow a template parameter, and local declarations reject static.
    TEST(SemaRegressionTest, LocalDeclarationContextDiagnostics)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "");
        ASSERT_TRUE(Mod);
        auto& Session = *Harness.Session;
        auto& Names = Session.nameResolver();
        const auto Source = Session.getSourceModule(*Mod)->sourceId();
        const auto Params = Names.createScope({}, *Mod, ScopeKind::TemplateParams);
        const auto Body = Names.createScope(Params, *Mod, ScopeKind::NominalBody);
        SemDeclHeader Header;
        Header.Name = core::NamePool::instance().intern("T");
        Header.Kind = SemDeclKind::LocalVar;
        Header.Origin.Source = Source;
        Header.IsStatic = true;
        const auto Def = Session.allocateDefId(*Mod, Header);
        ScopeBindingEntry Entry;
        Entry.Def = Def;
        ASSERT_TRUE(Names.declareSymbol(Params, Header.Name, Entry, Source, {}));
        EXPECT_FALSE(Names.declareSymbol(Body, Header.Name, Entry, Source, {}));
        EXPECT_FALSE(Names.declareSymbol(Body, core::NamePool::instance().intern("Self"), Entry, Source, {}));
        auto Services = Harness.Driver->passes();
        auto& Expander = Services.Expander;
        EXPECT_FALSE(Expander.validateDeclContextRules(DeclContainerKind::LocalBlock, false, Def));
        Session.diagEmitter().finishRequest(false);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTemplateParamShadowed));
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidSelfTypeUse));
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaLocalStaticOrVisForbidden));
    }

    // Reading an outer runtime variable across a function barrier cannot be treated as a constant reference.
    TEST(SemaRegressionTest, NestedFunctionRejectsImplicitCapture)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "");
        ASSERT_TRUE(Mod);
        auto& Session = *Harness.Session;
        auto& Names = Session.nameResolver();
        const auto Source = Session.getSourceModule(*Mod)->sourceId();
        const auto Outer = Names.createScope({}, *Mod, ScopeKind::LexicalBlock);
        const auto Inner = Names.createScope(Outer, *Mod, ScopeKind::FuncParams);
        SemDeclHeader Header;
        Header.Name = core::NamePool::instance().intern("x");
        Header.Kind = SemDeclKind::LocalVar;
        ScopeBindingEntry Entry;
        Entry.Def = Session.allocateDefId(*Mod, Header);
        Entry.IsValueBinding = true;
        ASSERT_TRUE(Names.declareSymbol(Outer, Header.Name, Entry, Source, {}));
        auto Services = Harness.Driver->passes();
        auto& Checker = Services.Checker;
        const frontend::ast::IdentifierExpr Ref(Header.Name, {});
        EXPECT_FALSE(Checker.evalConstantExpr(&Ref, std::nullopt, Inner, Source));
        Session.diagEmitter().finishRequest(false);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaBlockedOuterLocalCapture));
    }

    // Public APIs cannot expose a private type, and foreign modules cannot import its declaration directly.
    TEST(SemaRegressionTest, PrivateTypesAndForeignAccess)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app.lib", "");
        const auto Other = Harness.addSourceModule("app.client", "");
        ASSERT_TRUE(Mod && Other);
        auto& Session = *Harness.Session;
        const auto Source = Session.getSourceModule(*Mod)->sourceId();
        SemDeclHeader Hidden;
        Hidden.Kind = SemDeclKind::Struct;
        Hidden.Name = core::NamePool::instance().intern("Hidden");
        Hidden.Origin.Source = Source;
        const auto Def = Session.allocateDefId(*Mod, Hidden);
        SemDeclHeader Public;
        Public.Kind = SemDeclKind::Function;
        Public.Name = core::NamePool::instance().intern("publish");
        Public.Visibility = frontend::ast::VisibilityKind::Public;
        Public.Origin.Source = Source;
        const auto Function = Session.allocateDefId(*Mod, Public);
        SemFunctionDetail Detail;
        Detail.Signature.CanonicalSig.ReturnType = Session.typeTable().internNominal(Def, hir::TypeFlags::None);
        Session.storeFunctionDetail(Function, std::move(Detail));
        VisibilityChecker Visibility(Session);
        VisibilityAccessContext Context;
        Context.FromModule = *Other;
        EXPECT_FALSE(Visibility.checkAccessOrDiagnose(Def, Context, Source, {}));
        EXPECT_FALSE(Visibility.checkPublicSignatureConsistency({Function, nullptr}));
        Session.diagEmitter().finishRequest(false);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaPrivateAccessViolation));
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaPrivateTypeInPublicSignature));
    }

    // Opaque values and compile-time integers are forbidden in runtime local storage.
    TEST(SemaRegressionTest, RestrictedRuntimeTypePositions)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto Services = Harness.Driver->passes();
        auto& Resolver = Services.Types;
        const auto Opaque = Session.typeTable().internNominal(hir::DefId{0U, 4U}, hir::TypeFlags::IsOpaqueFfi);
        EXPECT_FALSE(Resolver.validateTypeForPosition(Opaque, TypePositionKind::LocalVar, false, {}, {}));
        EXPECT_FALSE(Resolver.validateTypeForPosition(Session.typeTable().builtinComptimeInt(), TypePositionKind::LocalVar, false, {}, {}));
        Session.diagEmitter().finishRequest(false);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaOpaqueTypeByValue));
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeOnlyTypeInRuntime));
    }

    // A runtime break cannot target a splice-body comptime for label, a comptime break cannot target a runtime loop, while a runtime break can target a block-body comptime for (ct-for).
    TEST(SemaRegressionTest, ComptimeJumpCannotCrossStage)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        LabelScopeStack Labels;
        ActiveLabelFrame SpliceLoop;
        SpliceLoop.Kind = LabelTargetKind::ComptimeForSplice;
        SpliceLoop.Label = core::NamePool::instance().intern("outer");
        ASSERT_TRUE(Labels.pushTarget(SpliceLoop, Session.diagEmitter(), Session.hygieneTable()));
        auto Result = Labels.resolveBreakOrContinue(false, false, SpliceLoop.Label, {}, {}, {}, Session.hygieneTable());
        ASSERT_FALSE(Result);
        static_cast<void>(Session.diagEmitter().emitErrorDiagnostic(std::move(Result.error())));
        Session.diagEmitter().finishRequest(false);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeForInvalidJump));

        ActiveLabelFrame BlockLoop;
        BlockLoop.Kind = LabelTargetKind::ComptimeForBlock;
        BlockLoop.Label = core::NamePool::instance().intern("blk");
        ASSERT_TRUE(Labels.pushTarget(BlockLoop, Session.diagEmitter(), Session.hygieneTable()));
        auto BlockResult = Labels.resolveBreakOrContinue(false, false, BlockLoop.Label, {}, {}, {}, Session.hygieneTable());
        EXPECT_TRUE(BlockResult.has_value());
    }

    // A movable rvalue passes through move once, even when an identity cast still wraps a slot reference.
    TEST(SemaRegressionTest, PreservesMovableRvaluesAndTheirSourceSlots)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
#[deprecated] func value() -> i32 { return 7; }
public func once() -> i32 { return move(value()); }
public func input(x: i32) -> i32 {
    const a = move(cast[i32](1));
    const b = move(cast[i32](x));
    const c = move(checkCast[i32](x));
    return x + a + b + c;
}
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U);
        const auto Def = Harness.findDecl(*Module, "once");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
        const auto* Return = hir::dynCast<hir::HirReturnStmt>(Body->RootBlock->Statements.front());
        ASSERT_NE(Return, nullptr);
        ASSERT_NE(Return->Value, nullptr);
        EXPECT_EQ(Return->Value->kind(), hir::HirExprKind::Call);
    }

    // Untyped operands and non-owning reference places must not satisfy the requirements of pointer or move operations.
    TEST(SemaRegressionTest, RejectsInvalidUntypedAndNonOwningPlaceOperations)
    {
        struct Case
        {
                const char* Source;
                core::DiagnosticKind Expected;
        };
        constexpr Case Cases[] = {
            {"public func f() -> *i32 { return &1; }", core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow},
            {"public func f() -> i32 { return *1; }", core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref},
            {"public func f() -> i32 { return *nullptr; }", core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref},
            {"public func f() -> i32 { return move(1); }", core::DiagnosticKind::SemaMoveNonMovablePlace},
            {"public func f() -> *i32 { return addrOf(1); }", core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow},
            {"public func f() -> usize { return ptrAddr(nullptr); }", core::DiagnosticKind::SemaIllegalCastConversion},
            {"public func f(x: &i32) -> i32 { return move(x); }", core::DiagnosticKind::SemaMoveNonMovablePlace},
            {"func empty() -> void {} public func f() -> void { move(empty()); }", core::DiagnosticKind::SemaMoveNonMovableType},
            {"public func f(p: *const i32) -> i32 { return move(*p); }", core::DiagnosticKind::SemaMoveNonMovablePlace},
        };
        for (const auto& Entry : Cases)
        {
            expectSourceDiagnostic(Entry.Source, Entry.Expected);
        }
    }

    // Production SemaDriver enforces public signature visibility, rejects unsupported top-level decls, and never guesses builtin identities by spelling.
    TEST(SemaRegressionTest, EndToEndVisibilityUnsupportedDeclsAndBuiltinIdentityRules)
    {
        // End-to-end VisibilityChecker catches private type leaked through public function signature.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "struct Secret {}\npublic func leak(p: *Secret) -> void {}\n"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaPrivateTypeInPublicSignature)) << Harness.dumpDiagnostics();
        }

        // Unsupported dynamic member type path must report SemaUnsupportedSyntax instead of succeeding silently.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(public func bad(x: (i32).$#("Bar")) -> void {}
public func ok() -> i32 { return 1; }
)ink"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedSyntax)) << Harness.dumpDiagnostics();
        }

        // Without std.builtin, #[test] must NOT silently drop a broken function by spelling.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "#[test] func bad() -> i32 { return unknown; }\n"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
        }

        // Qualified #[std.builtin.nonexistent] must never fall back to local unqualified declarations.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "func nonexistent() -> void {}\n#[std.builtin.nonexistent] public func f() -> void {}\n"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMetaPathNotCanonical)) << Harness.dumpDiagnostics();
        }

        // Local variable m shadows an imported module alias m in member access expressions.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.lib", "public func foo() -> i32 { return 1; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.main", "import app.lib as m;\npublic func f() -> i32 { var m: i32 = 1; return m.foo; }\n"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMemberNotFound)) << Harness.dumpDiagnostics();
        }

        // Module alias `import std.builtin as B` resolves primitive types, slices, and string through the alias.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "import std.builtin as B;\npublic func f(x: B.i32, s: B.slice[B.i32]) -> B.i32 { _ = s; return x; }\n"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }

        // HygieneTable unifies invalid and root zero-expansion IDs, and LabelScopeStack reports INK-S0861 when no outer loop exists beyond a barrier.
        {
            SemaTestHarness Harness;
            auto& Session = *Harness.Session;
            const auto Mod = Harness.addSourceModule("app", "");
            ASSERT_TRUE(Mod.has_value());
            const HygieneId Root = Session.hygieneTable().rootHygieneForModule(*Mod);
            EXPECT_TRUE(Session.hygieneTable().sameExpansionContext(HygieneId{}, Root));
            EXPECT_TRUE(Session.hygieneTable().sameExpansionContext(Root, HygieneId{}));

            LabelScopeStack Labels;
            Labels.pushJumpOnlyBarrier({}, {});
            const auto BreakRes = Labels.resolveBreakOrContinue(false, false, core::NAME_None, {}, {}, {}, Session.hygieneTable());
            ASSERT_FALSE(BreakRes.has_value());
            EXPECT_EQ(BreakRes.error().Kind, core::DiagnosticKind::SemaUndefinedBreakContinueTarget);
        }
    }
} // namespace ink::sema::test
