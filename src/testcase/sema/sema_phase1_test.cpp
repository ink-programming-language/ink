#include "sema_test_helpers.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/check/type_checker.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/query/query_engine.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <gtest/gtest.h>

namespace ink::sema::test
{
    // Verify built-in attribute validation catches target mismatches, non-repeatable duplicates, invalid argument types, and FFI ABI conflicts.
    TEST(SemaPhase1Test, BuiltinAttributesAndFfiValidation)
    {
        // Non-repeatable duplicate #[abi] -> INK-S0322.
        expectSourceDiagnostic("#[abi(\"C\")]\n#[abi(\"C\")]\nfunc f() -> i32 { return 0; }\n", core::DiagnosticKind::SemaAttributeNotRepeatable);

        // Invalid attribute argument type #[abi(123)] -> INK-S0323.
        expectSourceDiagnostic("#[abi(123)]\nfunc f() -> i32 { return 0; }\n", core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict);

        // #[linkExport] without body -> INK-S0462.
        expectSourceDiagnostic("#[abi(\"C\")]\n#[linkExport(\"missing_body\")]\npublic func f() -> i32;\n", core::DiagnosticKind::SemaInvalidFfiLinkTarget);

        // #[linkImport] with body -> INK-S0462.
        expectSourceDiagnostic("#[abi(\"C\")]\n#[linkImport(\"has_body\")]\nfunc f() -> i32 { return 1; }\n", core::DiagnosticKind::SemaInvalidFfiLinkTarget);

        // Non-FFI-safe parameter type (string) in #[abi("C")] function -> INK-S0460.
        expectSourceDiagnostic("#[abi(\"C\")]\n#[linkImport(\"bad_c\")]\nfunc bad(s: string) -> i32;\n", core::DiagnosticKind::SemaFfiUnsafeType);

        // Duplicate #[linkExport] external symbol -> INK-S0963.
        expectSourceDiagnostic(R"ink(#[abi("C")]
#[linkExport("dup_sym")]
public func a() -> i32 { return 1; }
#[abi("C")]
#[linkExport("dup_sym")]
public func b() -> i32 { return 2; }
)ink",
                               core::DiagnosticKind::SemaDuplicateLinkExportSymbol);

        // Conflict with reserved runtime entry __ink_trap -> INK-S0969.
        expectSourceDiagnostic("#[abi(\"C\")]\n#[linkExport(\"__ink_trap\")]\npublic func trap(code: u32) -> void {}\n", core::DiagnosticKind::SemaRuntimeEntryConflict);
    }

    // A failed attribute query must not turn into a second "missing import" or be diagnosed again on a cache hit.
    TEST(SemaPhase1Test, DistinguishesFailedLinkAttributesFromMissingAttributes)
    {
        const auto CheckSingle = [](const std::string& Source, core::DiagnosticKind Kind, std::string_view Range)
        {
            SCOPED_TRACE(Source);
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Mod);
            EXPECT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(Kind));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), Range.empty() ? std::string_view(Source) : Range);
            ASSERT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
            if (Kind == core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict)
            {
                const auto Def = Harness.findDecl(*Mod, "f");
                ASSERT_TRUE(Def);
                BuiltinAttrDecoder Decoder(*Harness.Session);
                EXPECT_EQ(Decoder.decodePreSignatureForDecl(*Def, nullptr, {}), nullptr);
                EXPECT_EQ(Harness.Session->findDecodedHeaderAttrs(*Def), nullptr);
                EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U);
            }
        };
        CheckSingle("func f() -> void;", core::DiagnosticKind::SemaInvalidFfiLinkTarget, {});
        CheckSingle("#[abi(\"C\")] #[linkExport(\"missing_body\")] public func f() -> i32;", core::DiagnosticKind::SemaInvalidFfiLinkTarget, {});
        CheckSingle("#[linkImport(wrong = \"f\")] func f() -> void;", core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict, "wrong");
        CheckSingle("#[linkImport(wrong = \"f\")] var f: i32;", core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict, "wrong");
        CheckSingle("#[abi(1)] #[linkImport(\"f\")] func f() -> void;", core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict, "abi(1)");
        BuiltinSemaTestHarness Valid;
        ASSERT_TRUE(Valid.addSourceModule("app", "#[abi(\"C\"), linkImport(\"ext\")] func f() -> i32; #[abi(\"C\"), linkExport(\"out\")] public func g() -> i32 { return f(); }"));
        EXPECT_TRUE(Valid.compile().Succeeded) << Valid.dumpDiagnostics();
    }

    // Invalidating the decoder cannot turn a partial or empty attribute evaluation into a valid signature.
    TEST(SemaPhase1Test, RejectsPartialAttributeListsAfterInvalidation)
    {
        for (const auto* Source : {"#[abi(\"C\")] #[abi(\"C\")] func f() -> void {}", "#[unknown] func f() -> void {}"})
        {
            SCOPED_TRACE(Source);
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Mod);
            EXPECT_FALSE(Harness.compile().Succeeded);
            const auto Def = Harness.findDecl(*Mod, "f");
            ASSERT_TRUE(Def);
            auto& Session = *Harness.Session;
            auto& Engine = Session.queryEngine();
            auto Services = Harness.Driver->passes();
            const auto Decode = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, *Def);
            const auto Signature = QueryKey::makeDecl(QueryKind::DeclSignature, *Def);
            EXPECT_EQ(Engine.statusOf(Decode), QueryStatus::Failed);
            EXPECT_FALSE(Services.Types.resolveFuncSignature(*Def));
            EXPECT_EQ(Session.findFunctionDetail(*Def), nullptr);
            Engine.invalidateSubgraph(Decode);
            EXPECT_EQ(Engine.statusOf(Signature), QueryStatus::NotStarted);
            EXPECT_FALSE(Services.Types.resolveFuncSignature(*Def));
            EXPECT_EQ(Engine.statusOf(Decode), QueryStatus::Failed);
            EXPECT_EQ(Engine.statusOf(Signature), QueryStatus::Failed);
            EXPECT_EQ(Session.findDecodedHeaderAttrs(*Def), nullptr);
            EXPECT_EQ(Session.findFunctionDetail(*Def), nullptr);
            EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
        }
    }

    // A surviving alignment attribute cannot authorize publication of a global initializer after evaluation failed.
    TEST(SemaPhase1Test, DiscardsGlobalInitializerForFailedAttributes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "#[align(16)] #[unknown] var g: i32 = 42;");
        ASSERT_TRUE(Mod);
        EXPECT_FALSE(Harness.compile().Succeeded);
        const auto Def = Harness.findDecl(*Mod, "g");
        ASSERT_TRUE(Def);
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        auto Services = Harness.Driver->passes();
        const auto Decode = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, *Def);
        Engine.invalidateSubgraph(Decode);
        hir::HirGlobalVar Global;
        const hir::HirFuncBody* Body = nullptr;
        EXPECT_FALSE(Services.Checker.checkGlobalVarInit(*Def, Global, Body));
        EXPECT_EQ(Engine.statusOf(Decode), QueryStatus::Failed);
        EXPECT_EQ(Engine.statusOf(QueryKey::makeDecl(QueryKind::GlobalInitValue, *Def)), QueryStatus::Failed);
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*Def, nullptr).has_value());
        EXPECT_EQ(Body, nullptr);
        EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
    }

    // A splice or pack in a concrete signature must fail at the original item before any fixed signature is published.
    TEST(SemaPhase1Test, RejectsUnexpandedSignatureItems)
    {
        const auto Check = [](const std::string& Source, core::DiagnosticKind Kind, std::string_view Item)
        {
            SCOPED_TRACE(Source);
            BuiltinSemaTestHarness Harness;
            const auto Module = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Module);
            const auto Output = Harness.compile();
            EXPECT_FALSE(Output.Succeeded);
            EXPECT_TRUE(Output.HirModules.empty());
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(Kind));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), Item);
            EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
            const auto Func = Harness.findDecl(*Module, "f");
            ASSERT_TRUE(Func);
            EXPECT_EQ(Harness.Session->findFunctionDetail(*Func), nullptr);
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{*Func}), nullptr);
        };
        Check("public func f($(missing)) -> i32 { return 7; }", core::DiagnosticKind::SemaUndefinedSymbol, "missing");
        Check(R"ink(public func f(x: (i32).$#("Bar")) -> i32 { return 7; })ink", core::DiagnosticKind::SemaUnsupportedSyntax, R"ink($#("Bar"))ink");
        Check("public func f(x: i32...) -> i32 { return x; }", core::DiagnosticKind::SemaPackExpansionWithoutPack, "x: i32...");
        Check("public func f(cb: func_ptr(i32...) -> i32) -> i32 { return cb(1); }", core::DiagnosticKind::SemaPackExpansionWithoutPack, "i32...");
        Check("public func f(cb: func_ptr(i32, u8...) -> i32) -> void {}", core::DiagnosticKind::SemaPackExpansionWithoutPack, "u8...");
        Check(R"ink(#[abi("C"), linkImport("v")] func f(x: i32..., ...) -> i32;)ink", core::DiagnosticKind::SemaPackExpansionWithoutPack, "x: i32...");
        Check(R"ink(public func f(cb: #[abi("C")] func(i32..., ...) -> i32) -> void {})ink", core::DiagnosticKind::SemaPackExpansionWithoutPack, "i32...");
    }

    // Read-only imports, mutable globals, parameter defaults and delayed const initialization use the same declaration facts.
    TEST(SemaPhase1Test, PreservesBindingMutabilityAndSourceDefaults)
    {
        EXPECT_EQ(SemVarDetail{}.Mutability, frontend::ast::MutabilityKind::Const);
        EXPECT_EQ(SemParamDetail{}.DefaultAst, nullptr);
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
#[abi("C"), linkImport("external")] const source: i32;
var destination: i32 = 0;
func assign(x: i32, y: i32 = 3) -> void { const sum: i32; sum = x + y; destination = sum; }
public func run() -> void { assign(source); }
)ink");
        ASSERT_TRUE(Module);
        const auto Output = Harness.compile();
        ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_EQ(Output.HirModules.size(), 1U);
        const auto Globals = Output.HirModules.front()->globals();
        ASSERT_EQ(Globals.size(), 2U);
        EXPECT_TRUE(Globals[0].IsLinkImport);
        EXPECT_TRUE(Globals[0].IsConst);
        EXPECT_FALSE(Globals[1].IsConst);
        const auto Assign = Harness.findDecl(*Module, "assign");
        ASSERT_TRUE(Assign);
        const auto* Function = Harness.Session->findFunctionDetail(*Assign);
        ASSERT_NE(Function, nullptr);
        ASSERT_EQ(Function->Signature.Params.size(), 2U);
        EXPECT_EQ(Function->Signature.Params[0].DefaultAst, nullptr);
        EXPECT_NE(Function->Signature.Params[1].DefaultAst, nullptr);
    }

    // Each unknown lint has its own range and cannot be suppressed by the same attribute.
    TEST(SemaPhase1Test, LocatesUnknownLintIdentifiersIndividually)
    {
        BuiltinSemaTestHarness Harness;
        const std::string Source = R"ink(
#[allow(first_unknown, unknown_lint, second_unknown)]
public func run() -> void {}
)ink";
        ASSERT_TRUE(Harness.addSourceModule("app", Source));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto& Diagnostics = Harness.Collector.diagnostics();
        ASSERT_EQ(Diagnostics.size(), 2U) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnUnknownLint), 2U);
        EXPECT_EQ(core::sourceTextInRange(Source, Diagnostics[0].Span), "first_unknown");
        EXPECT_EQ(core::sourceTextInRange(Source, Diagnostics[1].Span), "second_unknown");
    }

    // A non-template forward parameter fails even if the function is never called or has another independent error.
    TEST(SemaPhase1Test, RejectsNonTemplateForwardParameters)
    {
        for (const std::string Param : {"forward x: i32", "forward x: &const i32"})
        {
            const auto Source = "public func f(" + Param + ") -> i32 { return x; }";
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Mod);
            EXPECT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaInvalidForwardParam));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), Param);
            EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
            const auto Def = Harness.findDecl(*Mod, "f");
            ASSERT_TRUE(Def);
            EXPECT_EQ(Harness.Session->findFunctionDetail(*Def, nullptr), nullptr);
        }
        BuiltinSemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", "#[abi(1)] func f(forward x: i32) -> i32 { return x; } func g() -> i32 { return f(1); }"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_EQ(Bad.countDiagnostic(core::DiagnosticKind::SemaInvalidForwardParam), 1U);
        EXPECT_EQ(Bad.countDiagnostic(core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict), 1U);
        BuiltinSemaTestHarness Good;
        ASSERT_TRUE(Good.addSourceModule("app", "func f(x: &const i32) -> i32 { return x; } public func g(x: i32) -> i32 { return f(x); }"));
        EXPECT_TRUE(Good.compile().Succeeded) << Good.dumpDiagnostics();
    }

    // A missing body, a cold declaration and a non-void noreturn signature each produce a diagnostic.
    TEST(SemaPhase1Test, ReportsIndependentPostSignatureErrorsTogether)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "#[cold, noreturn] func broken() -> i32;"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaInvalidFfiLinkTarget), 1U) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict), 2U) << Harness.dumpDiagnostics();
    }

    // Verify 256-bit exact comptime_int boundary arithmetic, comptime_float overflow, division by zero, adjacent prefix signs, and negative shifts.
    TEST(SemaPhase1Test, ComptimeInt256BitBoundaryAndArithmeticDiagnostics)
    {
        // (1 << 254) > 0 fits in signed 256-bit two's complement and evaluates to true.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", "public func ok() -> bool { return (1 << 254) > 0; }\n");
            ASSERT_TRUE(Mod.has_value());
            const SemaCompileOutput Out = Harness.compile();
            EXPECT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            const auto Def = Harness.findDecl(*Mod, "ok");
            ASSERT_TRUE(Def.has_value());
            const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
            ASSERT_NE(Body, nullptr);
            ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
            const auto* Ret = hir::dynCast<hir::HirReturnStmt>(Body->RootBlock->Statements.front());
            ASSERT_NE(Ret, nullptr);
            const auto* ConstExpr = hir::dynCast<hir::HirConstValExpr>(Ret->Value);
            ASSERT_NE(ConstExpr, nullptr);
            EXPECT_TRUE(Harness.Session->constValPool().get(ConstExpr->Value).boolValue());
        }

        // (1 << 255) > 0 overflows signed 256-bit comptime_int -> INK-S0704.
        expectSourceDiagnostic("public func bad() -> bool { return (1 << 255) > 0; }\n", core::DiagnosticKind::SemaUntypedIntOverflow256);

        // Floating-point literal exceeding f32 range when narrowed to f32 -> INK-S0705.
        expectSourceDiagnostic("public func badFloat() -> f32 { return 1e300; }\n", core::DiagnosticKind::SemaUntypedFloatOverflowOrNaN);
        expectSourceDiagnostic("public func aboveMax() -> f32 { return 3.4028236e38; }\n", core::DiagnosticKind::SemaUntypedFloatOverflowOrNaN);

        // Compile-time floating-point division by zero -> INK-S0703.
        expectSourceDiagnostic("public func divZero() -> f64 { return 1.0 / 0.0; }\n", core::DiagnosticKind::SemaUntypedFloatInvalidArithmetic);

        // Adjacent unparenthesized ++ / -- -> INK-S0714.
        expectSourceDiagnostic("public func badPrefix(x: i32) -> i32 { return --x; }\n", core::DiagnosticKind::SemaAdjacentPrefixSigns);

        // Constant negative shift count -> INK-S0715.
        expectSourceDiagnostic("public func badShift(x: i32) -> i32 { return x << -1; }\n", core::DiagnosticKind::SemaNegativeShift);
    }

    // Value parameters own writable slots, while reference slots stay fixed even when their referents are writable.
    TEST(SemaPhase1Test, KeepsParameterMutabilityConsistentThroughLowering)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
func inc(n: &i32) -> void { n += 1; }
public func run(x: i32, dst: &i32, src: &const i32) -> i32 {
    x = src;
    x += 1;
    inc(x);
    const p: *i32 = &x;
    *p = 42;
    dst += move(x);
    x = 7;
    return x;
}
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "run");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        for (const std::string_view Name : {"x", "dst", "src"})
        {
            SCOPED_TRACE(Name);
            const bool IsValue = Name == "x";
            const auto Param = Harness.findDecl(*Module, Name);
            ASSERT_TRUE(Param);
            const auto* Detail = Harness.Session->findVarDetail(*Param);
            ASSERT_NE(Detail, nullptr);
            EXPECT_EQ(Detail->Mutability, IsValue ? frontend::ast::MutabilityKind::Var : frontend::ast::MutabilityKind::Const);
            const auto Slot = std::ranges::find(Body->LocalSlots, core::NamePool::instance().intern(Name), &hir::HirLocalSlot::Name);
            ASSERT_NE(Slot, Body->LocalSlots.end());
            EXPECT_EQ(Slot->Kind, hir::LocalSlotKind::Param);
            EXPECT_EQ(Slot->IsMutable, IsValue);
            EXPECT_EQ(Slot->IsReferenceBinding, !IsValue);
        }
        const auto Statements = Body->RootBlock->Statements;
        ASSERT_GE(Statements.size(), 3U);
        const auto* Update = hir::dynCast<hir::HirAssignStmt>(Statements.front());
        const auto* Rebuild = hir::dynCast<hir::HirAssignStmt>(Statements[Statements.size() - 2U]);
        ASSERT_NE(Update, nullptr);
        ASSERT_NE(Rebuild, nullptr);
        EXPECT_EQ(Update->Target->category(), hir::PlaceCategory::MutablePlace);
        EXPECT_EQ(Update->Mode, hir::AssignmentMode::Update);
        EXPECT_EQ(Rebuild->Mode, hir::AssignmentMode::FirstOrRebuildInit);
    }

    // A read-only referent cannot be written, passed to a mutable reference, or addressed as a writable pointee.
    TEST(SemaPhase1Test, RejectsMutableUsesOfReadOnlyParameters)
    {
        const auto Check = [](const std::string& Statement, core::DiagnosticKind Kind, std::string_view ExpectedText)
        {
            SCOPED_TRACE(Statement);
            SemaTestHarness Harness;
            const std::string Source = "func inc(n: &i32) -> void { n += 1; } public func run(r: &const i32) -> void { " + Statement + " }";
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(Kind));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), ExpectedText);
            EXPECT_EQ(Diag->Span.getBegin().getByteOffset(), Source.find(ExpectedText, Source.find(Statement)));
            EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
        };
        Check("r = 0;", core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow, "r");
        Check("r += 1;", core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow, "r");
        Check("inc(r);", core::DiagnosticKind::SemaNoMatchingOverload, "r");
        Check("const p: *i32 = &r;", core::DiagnosticKind::SemaTypeMismatch, "&r");
    }

    // A known boolean result must preserve all runtime paths for definite initialization, even under repeated negation.
    TEST(SemaPhase1Test, ChecksUninitializedReadsInsideNegatedRuntimeBranches)
    {
        for (const std::string Expr : {"if (true) false else x", "!(if (true) false else x)", "!!(if (true) false else x)", "!(if (false) x else true)", "false && x", "!(false && x)", "!!(true || x)"})
        {
            SCOPED_TRACE(Expr);
            SemaTestHarness Harness;
            const std::string Source = "public func run() -> bool { var x: bool; return " + Expr + "; }";
            const auto Module = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Module);
            EXPECT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaUseOfUninitializedVar));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), "x");
            EXPECT_EQ(Diag->Span.getBegin().getByteOffset(), Source.rfind('x'));
            EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
            const auto Def = Harness.findDecl(*Module, "run");
            ASSERT_TRUE(Def);
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{*Def}), nullptr);
        }
    }

    // Runtime reads count as uses under negation, and explicit constant evaluation still produces a folded bool.
    TEST(SemaPhase1Test, KeepsNegatedRuntimeUsesAndFoldsComptimeBooleans)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
public func branch() -> bool { var x: bool = true; return !!(if (true) false else x); }
public func logical() -> bool { var y: bool = true; return !(false && y); }
public func folded() -> bool { return comptime(!(false && true)); }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.Collector.diagnostics().empty()) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "folded");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
        const auto* Ret = hir::dynCast<hir::HirReturnStmt>(Body->RootBlock->Statements.front());
        ASSERT_NE(Ret, nullptr);
        const auto* Constant = hir::dynCast<hir::HirConstValExpr>(Ret->Value);
        ASSERT_NE(Constant, nullptr);
        EXPECT_TRUE(Harness.Session->constValPool().get(Constant->Value).boolValue());
    }

    // Verify local scoping/shadowing, uninitialized reads, delayed const init vs loop reassignment, noreturn divergence, and defer checks.
    TEST(SemaPhase1Test, LocalScopingDefiniteInitNoreturnAndDeferFlow)
    {
        // Shadowing `var x = x + 1` reads outer x before inner x enters scope, and delayed const init succeeds outside loops.
        {
            BuiltinSemaTestHarness Harness;
            const std::string Src = R"ink(public func validFlow(cond: bool) -> i32
{
    var x: i32 = 10;
    const y: i32;
    if (cond)
    {
        var x = x + 1;
        y = x;
    }
    else
    {
        y = x + 2;
    }
    return y;
}
)ink";
            ASSERT_TRUE(Harness.addSourceModule("app", Src).has_value());
            const SemaCompileOutput Out = Harness.compile();
            EXPECT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }

        // Reading uninitialized local -> INK-S0801.
        expectSourceDiagnostic("public func uninit() -> i32 { var x: i32; return x; }\n", core::DiagnosticKind::SemaUseOfUninitializedVar);

        // Initializing a const variable inside a loop -> INK-S0804.
        expectSourceDiagnostic(R"ink(public func loopConst(n: i32) -> i32
{
    const x: i32;
    var i: i32 = 0;
    while (i < n)
    {
        x = i;
        i += 1;
    }
    return 0;
}
)ink",
                               core::DiagnosticKind::SemaConstDelayedInitInLoop);

        // Missing return on non-void function -> INK-S0870.
        expectSourceDiagnostic("public func noRet(c: bool) -> i32 { if (c) { return 1; } }\n", core::DiagnosticKind::SemaNonVoidFunctionMissingReturn);

        // #[noreturn] function returning normally -> INK-S0871, or falling through -> INK-S0872.
        expectSourceDiagnostic("#[noreturn]\npublic func badNoRet() -> void { return; }\n", core::DiagnosticKind::SemaNoreturnFunctionReturns);
        expectSourceDiagnostic("#[noreturn]\npublic func badFallthrough() -> void {}\n", core::DiagnosticKind::SemaNoreturnFunctionFallsThrough);

        // Defer escaping via return -> INK-S0860; defer binding uninitialized variable -> INK-S0840.
        expectSourceDiagnostic("public func badDefer() -> i32 { defer { return 1; } return 0; }\n", core::DiagnosticKind::SemaControlFlowCrossesBoundary);
        expectSourceDiagnostic(R"ink(public func deferUninit() -> i32
{
    var x: i32;
    defer { _ = x; }
    x = 5;
    return x;
}
)ink",
                               core::DiagnosticKind::SemaDeferBindsUninitializedVar);
    }

    // Parentheses preserve exhaustive switch coverage and the closed HIR bounds of half-open integer and Unicode ranges.
    TEST(SemaPhase1Test, NormalizesGroupedSwitchRangesBeforeCheckingCoverage)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
public func bare(x: u8) -> i32 { switch (x) { case 0..=255: { return 1; } } }
public func grouped(x: u8) -> i32 { switch (x) { case (0..=255): { return 1; } } }
public func endpoints(x: u8) -> i32 { switch (x) { case (0)..=(255): { return 1; } } }
public func split(x: u8) -> i32 { switch (x) { case ((0..255)), (255): { return 1; } } }
public func letters(x: char) -> i32 {
    switch (x) {
    case ('\u0000'..'\uE000'): { return 1; }
    case (('\uE000'..='\U0010FFFF')): { return 2; }
    }
}
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.Collector.diagnostics().empty()) << Harness.dumpDiagnostics();
        const auto SwitchFor = [&](std::string_view Name) -> const hir::HirSwitchStmt*
        {
            const auto Def = Harness.findDecl(*Module, Name);
            const auto* Body = Def ? Harness.Session->findLoweredBody(BodyLookupKey{*Def}) : nullptr;
            return Body && Body->RootBlock && Body->RootBlock->Statements.size() == 1U ? hir::dynCast<hir::HirSwitchStmt>(Body->RootBlock->Statements.front()) : nullptr;
        };
        const auto& Pool = Harness.Session->constValPool();
        const auto* Split = SwitchFor("split");
        ASSERT_NE(Split, nullptr);
        EXPECT_TRUE(Split->CasesCoverFullDomain);
        ASSERT_EQ(Split->Arms.size(), 1U);
        const auto Patterns = Split->Arms.front().Patterns;
        ASSERT_EQ(Patterns.size(), 2U);
        ASSERT_EQ(Patterns[0].Kind, hir::SwitchPatternKind::ClosedRange);
        EXPECT_EQ(Pool.get(Patterns[0].LowOrSingle).intValue().tryGetUInt64(), 0U);
        EXPECT_EQ(Pool.get(Patterns[0].HighBound).intValue().tryGetUInt64(), 254U);
        ASSERT_EQ(Patterns[1].Kind, hir::SwitchPatternKind::SingleValue);
        EXPECT_EQ(Pool.get(Patterns[1].LowOrSingle).intValue().tryGetUInt64(), 255U);
        const auto* Letters = SwitchFor("letters");
        ASSERT_NE(Letters, nullptr);
        EXPECT_TRUE(Letters->CasesCoverFullDomain);
        ASSERT_EQ(Letters->Arms.size(), 2U);
        ASSERT_EQ(Letters->Arms[0].Patterns.size(), 1U);
        ASSERT_EQ(Letters->Arms[1].Patterns.size(), 1U);
        EXPECT_EQ(Pool.get(Letters->Arms[0].Patterns.front().HighBound).charValue(), 0xD7FFU);
        EXPECT_EQ(Pool.get(Letters->Arms[1].Patterns.front().LowOrSingle).charValue(), 0xE000U);
        EXPECT_EQ(Pool.get(Letters->Arms[1].Patterns.front().HighBound).charValue(), 0x10FFFFU);
    }

    // Gaps leave a missing return, while grouped empty ranges and overlaps diagnose just the offending pattern.
    TEST(SemaPhase1Test, DiagnosesGapsEmptyRangesAndOverlapInGroupedSwitchPatterns)
    {
        const auto Check = [](const std::string& Cases, core::DiagnosticKind Kind, std::string_view ExpectedSpan)
        {
            SCOPED_TRACE(Cases);
            SemaTestHarness Harness;
            const std::string Source = "public func f(x: u8) -> i32 { switch (x) { case " + Cases + ": { return 1; } } }";
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(Kind));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), ExpectedSpan.empty() ? std::string_view(Source) : ExpectedSpan);
            EXPECT_EQ(Diag->Span.getBegin().getByteOffset(), ExpectedSpan.empty() ? 0U : Source.rfind(ExpectedSpan));
            EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
        };
        Check("((0..255))", core::DiagnosticKind::SemaNonVoidFunctionMissingReturn, {});
        Check("((0..127)), (128..=255)", core::DiagnosticKind::SemaNonVoidFunctionMissingReturn, {});
        Check("((7..7))", core::DiagnosticKind::SemaSwitchEmptyRangePattern, "7..7");
        Check("(10..=9)", core::DiagnosticKind::SemaSwitchEmptyRangePattern, "10..=9");
        Check("(0..=7), ((7..=10))", core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern, "7..=10");
        Check("((0..=100)), (100)", core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern, "100");
    }

    // Verify switch empty ranges, overlapping patterns, exhaustive default warnings, explicit casts, and C variadic argument rules.
    TEST(SemaPhase1Test, SwitchPatternsExplicitCastsAndCVariadicRules)
    {
        // Switch overlapping range -> INK-S0772; empty range -> INK-S0771.
        expectSourceDiagnostic(R"ink(public func sw(x: i32) -> i32
{
    switch (x)
    {
    case 0..=10: { return 1; }
    case 5..=15: { return 2; }
    default: { return 0; }
    }
}
)ink",
                               core::DiagnosticKind::SemaSwitchDuplicateOrOverlapPattern);

        // Switch covering full bool domain with default emits INK-S9006 unreachable default warning.
        expectSourceDiagnostic(R"ink(public func swBool(b: bool) -> i32
{
    switch (b)
    {
    case true: { return 1; }
    case false: { return 0; }
    default: { return 2; }
    }
}
)ink",
                               core::DiagnosticKind::SemaWarnUnreachableDefault);

        // Explicit casts: cast, constCast, ptrCast, bitCast, and redundant cast warning (INK-S9003).
        expectSourceDiagnostic(R"ink(public func casts(a: i32, p: *const i32) -> u32
{
    const f: f32 = cast[f32](a);
    const bits: u32 = bitCast[u32](f);
    const mp: *i32 = constCast[*i32](p);
    const bp: *u8 = ptrCast[*u8](mp);
    const same: i32 = cast[i32](a + 0);
    const checked: u8 = cast[u8](same);
    _ = bp;
    return bits + cast[u32](checked);
}
)ink",
                               core::DiagnosticKind::SemaWarnRedundantCast);

        // C variadic rejects bare untyped integer literal -> INK-S0464, accepts typed scalar.
        expectSourceDiagnostic(R"ink(#[abi("C")]
#[linkImport("c_var")]
func cvar(fmt: *const u8, ...) -> i32;
public func callBad(p: *const u8) -> i32 { return cvar(p, 42); }
)ink",
                               core::DiagnosticKind::SemaInvalidCVariadicArg);
        {
            BuiltinSemaTestHarness Harness;
            const std::string GoodSrc = R"ink(#[abi("C")]
#[linkImport("c_var")]
func cvar(fmt: *const u8, ...) -> i32;
public func callGood(p: *const u8, x: i16, y: f32) -> i32 { return cvar(p, x, y); }
)ink";
            ASSERT_TRUE(Harness.addSourceModule("app", GoodSrc).has_value());
            const SemaCompileOutput Out = Harness.compile();
            EXPECT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }
    }
    // Reject illegal scalar conversions at their source before a malformed check reaches IR emission.
    TEST(SemaPhase1Test, CheckedCastsRequireSameScalarType)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
public func badF(x: f64) -> i32 { return checkCast[i32](x); }
public func badI(x: i32) -> u8 { return checkCast[u8](x); }
public func badC(x: char) -> i32 { return checkCast[i32](x); }
)ink");
        ASSERT_TRUE(Module.has_value());
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaIllegalCastConversion), 3U) << Harness.dumpDiagnostics();

        BuiltinSemaTestHarness Good;
        ASSERT_TRUE(Good.addSourceModule("app", "public func f(x: i32) -> i32 { return checkCast[i32](x); } public func g(p: *i32) -> *i32 { return checkCast[*i32](p); }").has_value());
        ASSERT_TRUE(Good.compile().Succeeded) << Good.dumpDiagnostics();
    }

    // The compound node must keep the source right operand, with no second occurrence of the target.
    TEST(SemaPhase1Test, CompoundRightOperandAndOperatorDomain)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "public func f(p: *i32, x: i32) -> void { *p += x; }").has_value());
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_EQ(Out.HirModules.size(), 1U);
        const auto Functions = Out.HirModules.front()->functions();
        ASSERT_EQ(Functions.size(), 1U);
        const auto Stmts = Functions.front()->RootBlock->Statements;
        ASSERT_FALSE(Stmts.empty());
        ASSERT_EQ(Stmts.front()->kind(), hir::HirStmtKind::Assign);
        const auto* Update = static_cast<const hir::HirAssignStmt*>(Stmts.front());
        EXPECT_TRUE(Update->isCompoundAssign());
        EXPECT_EQ(Update->Value->kind(), hir::HirExprKind::SlotRef);

        SemaTestHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", "public func f(p: *f32, i: *i32) -> void { *p %= 1.0; *i <<= 1.0; }").has_value());
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp), 2U) << Invalid.dumpDiagnostics();
    }

    // A void return keeps its call, while divergent arms do not need a void-to-integer conversion.
    TEST(SemaPhase1Test, VoidReturnAndDivergentCalls)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func put(p: *i32) -> void { *p = 7; }
public func run(p: *i32) -> void { return put(p); }
#[noreturn] func die() -> void { while (true) {} }
public func direct() -> i32 { return die(); }
public func one(b: bool) -> i32 { return if (b) die() else 42; }
public func both(b: bool) -> i32 { return if (b) die() else die(); }
public func gate(b: bool) -> bool { return b && die(); }
)ink");
        ASSERT_TRUE(Mod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "run");
        ASSERT_TRUE(Def.has_value());
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        ASSERT_FALSE(Body->RootBlock->Statements.empty());
        ASSERT_EQ(Body->RootBlock->Statements.front()->kind(), hir::HirStmtKind::Return);
        const auto* Ret = static_cast<const hir::HirReturnStmt*>(Body->RootBlock->Statements.front());
        ASSERT_NE(Ret->Value, nullptr);
        EXPECT_EQ(Ret->Value->kind(), hir::HirExprKind::Call);
    }

    // Read-only temporary bindings carry a real place and preserve both statement and local lifetimes.
    TEST(SemaPhase1Test, ReferenceMaterializationAndDirectEscapes)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func read(x: &const i32) -> i32 { return x; }
public func keep(x: &i32) -> &i32 { return x; }
public func choose(c: bool, x: &i32, y: &i32) -> &i32 { return if (c) x else y; }
public func indirectAlias() -> &const i32 { const r: &const i32 = 7; return r; }
public func run(x: i32) -> i32 { const r: &const i32 = x + 1; return r + read(7); }
)ink");
        ASSERT_TRUE(Mod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "run");
        ASSERT_TRUE(Def.has_value());
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        std::size_t Local = 0;
        std::size_t Argument = 0;
        for (const auto& Slot : Body->LocalSlots)
        {
            Local += Slot.Kind == hir::LocalSlotKind::ScopeTemporary;
            Argument += Slot.Kind == hir::LocalSlotKind::StmtTemporary;
            const auto* Location = Harness.Session->findHirOrigin(Slot.Origin);
            ASSERT_NE(Location, nullptr);
            EXPECT_EQ(Location->Span, Slot.Span);
            EXPECT_EQ(Location->Source, Slot.Source);
        }
        EXPECT_EQ(Local, 1U);
        EXPECT_EQ(Argument, 1U);

        SemaTestHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", R"ink(
public func bad() -> &i32 { var local: i32 = 0; return local; }
public func badTemp() -> &const i32 { return 7; }
public func badValue(x: i32) -> &const i32 { return x; }
public func badBranch(c: bool, caller: &i32) -> &i32 { var local: i32 = 1; return if (c) caller else local; }
public func mismatch(x: &i64) -> &i32 { return x; }
)ink")
                        .has_value());
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaDanglingDirectBorrow), 4U) << Invalid.dumpDiagnostics();
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaTypeMismatch), 1U) << Invalid.dumpDiagnostics();
    }

    // Caller parameters must not be visible to the default expression; explicit values suppress its evaluation.
    TEST(SemaPhase1Test, DeclarationScopeForOmittedArguments)
    {
        SemaTestHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", "func pick(x: i32 = y) -> i32 { return x; } public func run(y: i32) -> i32 { return pick(); }").has_value());
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Invalid.dumpDiagnostics();

        SemaTestHarness Good;
        ASSERT_TRUE(Good.addSourceModule("app", "func value() -> i32 { return 42; } func pick(x: i32 = value()) -> i32 { return x; } public func run(value: i32) -> i32 { return pick() + pick(value); }").has_value());
        ASSERT_TRUE(Good.compile().Succeeded) << Good.dumpDiagnostics();

        SemaTestHarness WrongType;
        ASSERT_TRUE(WrongType.addSourceModule("app", "func pick(x: i32 = true) -> i32 { return x; } public func run() -> i32 { return pick(); }").has_value());
        EXPECT_FALSE(WrongType.compile().Succeeded);
        EXPECT_EQ(WrongType.countDiagnostic(core::DiagnosticKind::SemaTypeMismatch), 1U) << WrongType.dumpDiagnostics();
    }

    // Labeled break must name the actual for-loop id; labeled switches and nested continue share that stack.
    TEST(SemaPhase1Test, LabelIdentityAndReachableExit)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public func f() -> i32 { outer: for (;;) { break outer; } return 0; }
public func g(x: i32) -> i32 { target: switch (x) { case 1: { break target; } default: { return 2; } } return x; }
public func h(b: bool) -> void { loop: while (b) { switch (b) { case true: { continue loop; } default: { break loop; } } } }
)ink");
        ASSERT_TRUE(Mod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnreachableCode)) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "f");
        ASSERT_TRUE(Def.has_value());
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        ASSERT_FALSE(Body->RootBlock->Statements.empty());
        const auto* First = Body->RootBlock->Statements.front();
        ASSERT_EQ(First->kind(), hir::HirStmtKind::ForClassic);
        const auto* Loop = static_cast<const hir::HirForClassicStmt*>(First);
        ASSERT_FALSE(Loop->BodyBlock->Statements.empty());
        const auto* Jump = Loop->BodyBlock->Statements.front();
        ASSERT_EQ(Jump->kind(), hir::HirStmtKind::Break);
        EXPECT_EQ(Loop->LoopTargetId, static_cast<const hir::HirJumpStmt*>(Jump)->TargetLoopOrSwitchId);
    }

    // Invalid scrutinees and dynamic case patterns cannot be published as a shortened switch.
    TEST(SemaPhase1Test, InvalidSwitchNeverBuildsPartialArms)
    {
        SemaTestHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", R"ink(
public func badFloat(x: f32) -> void { switch (x) { case 1: {} } }
public func missing() -> void { switch (unknown) { case 1: {} } }
public func runtimeCase(x: i32, y: i32) -> void { switch (x) { case y: {} default: {} } }
)ink")
                        .has_value());
        const auto Out = Invalid.compile();
        EXPECT_FALSE(Out.Succeeded);
        EXPECT_TRUE(Out.HirModules.empty());
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaSwitchConditionTypeInvalid), 1U) << Invalid.dumpDiagnostics();
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Invalid.dumpDiagnostics();
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaComptimeForbiddenOperation), 1U) << Invalid.dumpDiagnostics();
    }

    // Integer and floating literals remain in disjoint implicit domains, with a separate explicit cast.
    TEST(SemaPhase1Test, UntypedNumericDomainIsolation)
    {
        SemaTestHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", R"ink(
public func mixed() -> bool { return 1 == 1.0; }
public func arithmetic() -> f64 { return 1 + 2.0; }
public func implicit() -> f64 { return 1; }
)ink")
                        .has_value());
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaTypeMismatch), 3U) << Invalid.dumpDiagnostics();
        BuiltinSemaTestHarness Good;
        ASSERT_TRUE(Good.addSourceModule("app", "public func f() -> f64 { return cast[f64](1) + 2.0; }").has_value());
        EXPECT_TRUE(Good.compile().Succeeded) << Good.dumpDiagnostics();
    }

    // Inspect pooled constants, including the sign of underflow, the least subnormal and finite upper boundary.
    TEST(SemaPhase1Test, DecimalUnderflowKeepsSign)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public func neg() -> f32 { return -1e-100; }
public func pos() -> f64 { return 1e-999; }
public func sub() -> f32 { return 1.40129846e-45; }
public func large() -> f32 { return 3.4028235e38; }
)ink");
        ASSERT_TRUE(Mod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto Value = [&](std::string_view Name) -> const ComptimeValue*
        {
            const auto Def = Harness.findDecl(*Mod, Name);
            const auto* Body = Def.has_value() ? Harness.Session->findLoweredBody(BodyLookupKey{*Def}) : nullptr;
            INK_RETURN_IF(Body == nullptr || Body->RootBlock->Statements.empty() || Body->RootBlock->Statements.front()->kind() != hir::HirStmtKind::Return, nullptr);
            const auto* Expr = static_cast<const hir::HirReturnStmt*>(Body->RootBlock->Statements.front())->Value;
            INK_RETURN_IF(Expr == nullptr || Expr->kind() != hir::HirExprKind::ConstVal, nullptr);
            return &Harness.Session->constValPool().get(static_cast<const hir::HirConstValExpr*>(Expr)->Value);
        };
        ASSERT_NE(Value("neg"), nullptr);
        ASSERT_NE(Value("pos"), nullptr);
        ASSERT_NE(Value("sub"), nullptr);
        ASSERT_NE(Value("large"), nullptr);
        EXPECT_EQ(Value("neg")->float32Value(), 0.0F);
        EXPECT_TRUE(std::signbit(Value("neg")->float32Value()));
        EXPECT_EQ(Value("pos")->float64Value(), 0.0);
        EXPECT_FALSE(std::signbit(Value("pos")->float64Value()));
        EXPECT_EQ(Value("sub")->float32Value(), std::numeric_limits<float>::denorm_min());
        EXPECT_EQ(Value("large")->float32Value(), std::numeric_limits<float>::max());

        SemaTestHarness Overflow;
        ASSERT_TRUE(Overflow.addSourceModule("app", "public func overflow() -> f64 { return 1e999; }").has_value());
        EXPECT_FALSE(Overflow.compile().Succeeded);
        EXPECT_EQ(Overflow.countDiagnostic(core::DiagnosticKind::SemaUntypedFloatOverflowOrNaN), 1U);
    }

    // Independent literal fit outranks contextual retyping, but mutually better arguments remain ambiguous.
    TEST(SemaPhase1Test, PerArgumentRankingAndDefaultTieBreak)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func f(a: i64, b: i32) -> i32 { return 1; }
func f(a: i32, b: i32) -> i32 { return 2; }
func g(a: i32, b: i32 = 0) -> i32 { return 1; }
func g(a: i32) -> i32 { return 2; }
public func run() -> i32 { return f(b = 2, a = 1); }
public func defaults(x: i32) -> i32 { return g(x); }
)ink");
        ASSERT_TRUE(Mod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "run");
        ASSERT_TRUE(Def.has_value());
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        ASSERT_FALSE(Body->RootBlock->Statements.empty());
        const auto* Stmt = Body->RootBlock->Statements.front();
        ASSERT_EQ(Stmt->kind(), hir::HirStmtKind::Return);
        const auto* Expr = static_cast<const hir::HirReturnStmt*>(Stmt)->Value;
        ASSERT_NE(Expr, nullptr);
        ASSERT_EQ(Expr->kind(), hir::HirExprKind::Call);
        const auto* Direct = static_cast<const hir::HirCallExpr*>(Expr)->directTarget();
        ASSERT_NE(Direct, nullptr);
        const auto* Called = Harness.Session->findFunctionDetail(Direct->Callee);
        ASSERT_NE(Called, nullptr);
        ASSERT_EQ(Called->Signature.Params.size(), 2U);
        EXPECT_EQ(Called->Signature.Params[0].Type, Harness.Session->typeTable().builtinInt(64U, hir::Signedness::Signed));

        SemaTestHarness Ambiguous;
        ASSERT_TRUE(Ambiguous.addSourceModule("app", R"ink(
func f(a: i64, b: i32) -> i32 { return 1; }
func f(a: i32, b: i64) -> i32 { return 2; }
public func run() -> i32 { return f(1, 2); }
)ink")
                        .has_value());
        EXPECT_FALSE(Ambiguous.compile().Succeeded);
        EXPECT_EQ(Ambiguous.countDiagnostic(core::DiagnosticKind::SemaAmbiguousOverload), 1U);
    }

    // The C variadic promotion step must reuse its probe, preserving a single cast warning.
    TEST(SemaPhase1Test, VariadicProbeWarnsExactlyOnce)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[abi("C")] #[linkImport("c_var")] func cvar(fmt: *const u8, ...) -> i32;
public func checkTail(p: *const u8, x: i32, y: f32) -> i32 { return cvar(p, cast[i32](x + 0), y); }
)ink")
                        .has_value());
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnRedundantCast), 1U);
    }

    // Shadowing a bound soft intrinsic must call the local function and a missing identity must not be fabricated.
    TEST(SemaPhase1Test, SoftFormsRespectLexicalLookup)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "func move(x: i32) -> i32 { return x + 1; } public func run(x: i32) -> i32 { return move(x); }");
        ASSERT_TRUE(Mod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "run");
        const auto Move = Harness.findDecl(*Mod, "move");
        ASSERT_TRUE(Def.has_value());
        ASSERT_TRUE(Move.has_value());
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        ASSERT_FALSE(Body->RootBlock->Statements.empty());
        const auto* Return = Body->RootBlock->Statements.front();
        ASSERT_EQ(Return->kind(), hir::HirStmtKind::Return);
        const auto* Expr = static_cast<const hir::HirReturnStmt*>(Return)->Value;
        ASSERT_NE(Expr, nullptr);
        ASSERT_EQ(Expr->kind(), hir::HirExprKind::Call);
        const auto* Direct = static_cast<const hir::HirCallExpr*>(Expr)->directTarget();
        ASSERT_NE(Direct, nullptr);
        EXPECT_EQ(Direct->Callee, *Move);

        SemaTestHarness NoBuiltins;
        ASSERT_TRUE(NoBuiltins.addSourceModule("app", "public func f(x: i32) -> i32 { return move(x); }").has_value());
        EXPECT_FALSE(NoBuiltins.compile().Succeeded);
        EXPECT_TRUE(NoBuiltins.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol));
    }

    // Prefix signs separated by whitespace, comments or parentheses are not adjacent source tokens.
    TEST(SemaPhase1Test, PrefixSignsUseOriginalSourceRanges)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "public func signs(x: i32) -> i32 { return - -x + (+ /* gap */ +x) + (-(-x)); }").has_value());
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        SemaTestHarness Adjacent;
        ASSERT_TRUE(Adjacent.addSourceModule("app", "public func signs(x: i32) -> i32 { return --x + ++x; }").has_value());
        EXPECT_FALSE(Adjacent.compile().Succeeded);
        EXPECT_EQ(Adjacent.countDiagnostic(core::DiagnosticKind::SemaAdjacentPrefixSigns), 2U) << Adjacent.dumpDiagnostics();
    }

    // A default expression that recursively omits itself must fail before unbounded expression lowering.
    TEST(SemaPhase1Test, RecursiveDefaultIsRejected)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func choose(x: i32 = choose()) -> i32 { return x; } public func run() -> i32 { return choose(); }").has_value());
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDependencyCycle), 1U) << Harness.dumpDiagnostics();
    }

    // Nested defaults retain declaration ranges, while the caller and defer action keep the restored origin.
    TEST(SemaPhase1Test, DefaultAndDeferOrigins)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func first(x: i32 = 7) -> i32 { return x; }
func next(y: i32 = first()) -> i32 { return y; }
public func run(p: *i32) -> i32 { defer { *p = 4; } return next(); }
)ink");
        ASSERT_TRUE(Mod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "run");
        ASSERT_TRUE(Def.has_value());
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_NE(Body, nullptr);
        const auto Statements = Body->RootBlock->Statements;
        ASSERT_EQ(Statements.size(), 2U);
        ASSERT_EQ(Statements[0]->kind(), hir::HirStmtKind::DeferReg);
        const auto* Registration = static_cast<const hir::HirDeferRegStmt*>(Statements[0]);
        ASSERT_LT(Registration->Scope.Index, Body->CleanupScopes.size());
        const auto Actions = Body->CleanupScopes[Registration->Scope.Index].Actions;
        ASSERT_LT(Registration->ActionIndex, Actions.size());
        EXPECT_EQ(Actions[Registration->ActionIndex].Origin, Registration->origin());
        ASSERT_EQ(Statements[1]->kind(), hir::HirStmtKind::Return);
        const auto* Value = static_cast<const hir::HirReturnStmt*>(Statements[1])->Value;
        for (const auto Name : {"run", "next", "first"})
        {
            ASSERT_NE(Value, nullptr);
            const auto* Origin = Harness.Session->findHirOrigin(Value->origin());
            ASSERT_NE(Origin, nullptr);
            EXPECT_EQ(Origin->Span, Value->span());
            EXPECT_EQ(Origin->Source, Value->source());
            ASSERT_TRUE(Origin->Parent.has_value());
            const auto* Parent = Harness.Session->findHirOrigin(*Origin->Parent);
            const auto Owner = Harness.findDecl(*Mod, Name);
            ASSERT_TRUE(Owner.has_value());
            ASSERT_NE(Parent, nullptr);
            const auto* Header = Harness.Session->findLoadedDeclHeader(*Owner);
            ASSERT_NE(Header, nullptr);
            EXPECT_EQ(Parent->Span, Header->Origin.Span);
            if (Value->kind() == hir::HirExprKind::Call)
            {
                const auto Args = static_cast<const hir::HirCallExpr*>(Value)->OrderedEvalArgs;
                ASSERT_EQ(Args.size(), 1U);
                Value = Args.front();
            }
        }
        EXPECT_EQ(Value->kind(), hir::HirExprKind::ConstVal);
    }

    // Verify defer-local switch break succeeds, second move reports INK-S0802, header temps bind to header scope, and loop bodies mark IsLoopBodyScope.
    TEST(SemaPhase1Test, DeferSwitchDoubleMoveHeaderCleanupAndLoopBodyFlags)
    {
        // defer { switch (x) { case 1: { break; } } } must succeed without false INK-S0860.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "public func f(x: i32) -> i32 { defer { switch (x) { case 1: { break; } default: {} } } return x; }").has_value());
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }

        // Second move(x) must report SemaUseAfterMove (INK-S0802), not SemaUseOfUninitializedVar (INK-S0801).
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "public func f() -> i32 { var x: i32 = 1; const a = move(x); const b = move(x); return a + b; }").has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUseAfterMove)) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUseOfUninitializedVar)) << Harness.dumpDiagnostics();
        }

        // Reference temporary in if-header binds to HeaderCleanup, and while body sets IsLoopBodyScope.
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", "public func f(b: bool) -> i32 { if (const r: &const i32 = 7; r == 7) { while (b) { break; } } return 0; }");
            ASSERT_TRUE(Mod.has_value());
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Def = Harness.findDecl(*Mod, "f");
            ASSERT_TRUE(Def.has_value());
            const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
            ASSERT_NE(Body, nullptr);
            ASSERT_FALSE(Body->RootBlock->Statements.empty());
            const auto* HeaderBlock = hir::dynCast<hir::HirBlockStmt>(Body->RootBlock->Statements.front());
            ASSERT_NE(HeaderBlock, nullptr);
            bool FoundHeaderTemp = false;
            for (const hir::HirLocalSlot& Slot : Body->LocalSlots)
            {
                if (Slot.Kind == hir::LocalSlotKind::ScopeTemporary)
                {
                    FoundHeaderTemp = Slot.DeclarationScope == HeaderBlock->Scope;
                }
            }
            EXPECT_TRUE(FoundHeaderTemp);
            bool FoundLoopBodyScope = false;
            for (const hir::HirCleanupScope& Scope : Body->CleanupScopes)
            {
                if (Scope.IsLoopBodyScope)
                {
                    FoundLoopBodyScope = true;
                }
            }
            EXPECT_TRUE(FoundLoopBodyScope);
        }
    }

    // Verify elif branch unification, bare function type spelling, single *string FFI diagnostic, shift overflow order, concrete const folding, and isolated switch cases.
    TEST(SemaPhase1Test, ElifUnifyFuncValueFfiDedupShiftOrderAndConstFolding)
    {
        // Multi-arm elif unifies all arms together (`if (b) x elif (!b) 2 else 3` -> i32).
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", "public func f(b: bool, x: i32) -> i32 { const v = if (b) x elif (!b) 2 else 3; return v; }");
            ASSERT_TRUE(Mod.has_value());
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }

        // `if (b) nullptr else nullptr` without expected type emits a single SemaBareNullptrWithoutExpectedType.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "public func f(b: bool) -> void { _ = if (b) nullptr else nullptr; }").has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaBareNullptrWithoutExpectedType), 1U) << Harness.dumpDiagnostics();
        }

        // Bare Ink function name infers `func() -> void`, converts to `func_ptr() -> void`, and lvalue cast does not warn redundant.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
func tick() -> void {}
public func runFn(a: i32) -> i32
{
    const f = tick;
    var p: func_ptr() -> void = tick;
    _ = f;
    _ = p;
    return cast[i32](a);
}
)ink");
            ASSERT_TRUE(Mod.has_value());
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnRedundantCast)) << Harness.dumpDiagnostics();
        }

        // *string in #[abi("C")] emits SemaFfiUnsafeType exactly once (no cascading duplicate on outer pointer).
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "#[abi(\"C\")] #[linkImport(\"bad_ptr\")] func badPtr(p: *string) -> void;").has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaFfiUnsafeType), 1U) << Harness.dumpDiagnostics();
        }

        // x << -(1 << 100) lands untyped shift count to i64 first -> INK-S0706 (not INK-S0715).
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "public func f(x: i32) -> i32 { return x << -(1 << 100); }").has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUntypedIntDefaultI64Overflow)) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaNegativeShift)) << Harness.dumpDiagnostics();
        }

        // Concrete scalar constant folding supports chained `comptime const` declarations and explicit casts.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
comptime const A: i32 = 10;
comptime const B: i32 = A + 1;
comptime const C: i8 = cast[i8](B);
public func f() -> i8 { return C; }
)ink");
            ASSERT_TRUE(Mod.has_value());
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto DefC = Harness.findDecl(*Mod, "C");
            ASSERT_TRUE(DefC.has_value());
            const auto ValC = Harness.Session->findComptimeConstVal(*DefC, nullptr);
            ASSERT_TRUE(ValC.has_value());
            EXPECT_EQ(Harness.Session->constValPool().get(*ValC).intValue().tryGetInt64(), 11);
        }

        // Non-constant conditional in switch case (`case if (true) 1 else y:`) is rejected cleanly via isolated evaluation.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "public func f(x: i32, y: i32) -> i32 { switch (x) { case if (true) 1 else y: { return 1; } default: { return 0; } } }").has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeForbiddenOperation)) << Harness.dumpDiagnostics();
        }
    }

    // Verify Batch 2 semantic fixes: #[tag(T)] alias/qualified resolution, same-module qualified lookup filtering, unreachable uninitialized local INK-S9001 suppression, indirect call label/pack priority, and wide literal conditional ranking.
    TEST(SemaPhase1Test, TagAttrQualifiedFilterUnreachableLocalIndirectOrderAndWideConditional)
    {
        // 1) #[tag(T)] resolves aliases and qualified builtin names and records ExplicitEnumTagType.
        {
            BuiltinSemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
using ByteTag = u8;
#[tag(ByteTag)]
enum Color { case Red; }
#[tag(std.builtin.u16)]
enum Wide { case First; }
public func main() -> i32 { return 0; }
)ink");
            ASSERT_TRUE(Mod.has_value());
            static_cast<void>(Harness.compile());
            const auto ColorDef = Harness.findDecl(*Mod, "Color");
            const auto WideDef = Harness.findDecl(*Mod, "Wide");
            ASSERT_TRUE(ColorDef.has_value());
            ASSERT_TRUE(WideDef.has_value());
            const SemDeclHeader* ColorHdr = Harness.Session->findLoadedDeclHeader(*ColorDef);
            const SemDeclHeader* WideHdr = Harness.Session->findLoadedDeclHeader(*WideDef);
            ASSERT_NE(ColorHdr, nullptr);
            ASSERT_NE(ColorHdr->DecodedAttrs, nullptr);
            EXPECT_EQ(ColorHdr->DecodedAttrs->ExplicitEnumTagType, Harness.Session->typeTable().builtinInt(8U, hir::Signedness::Unsigned));
            ASSERT_NE(WideHdr, nullptr);
            ASSERT_NE(WideHdr->DecodedAttrs, nullptr);
            EXPECT_EQ(WideHdr->DecodedAttrs->ExplicitEnumTagType, Harness.Session->typeTable().builtinInt(16U, hir::Signedness::Unsigned));
        }

        // 2) Same-module qualified lookup allows private declarations but rejects imported symbols and #[init] hooks.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.lib", "public func exported() -> i32 { return 1; }").has_value());
            const auto MainMod = Harness.addSourceModule("app.main", R"ink(
from app.lib import exported;
#[init]
func setup() -> void {}
func secret() -> i32 { return 2; }
public func ok() -> i32 { return exported() + secret(); }
)ink");
            ASSERT_TRUE(MainMod.has_value());
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            VisibilityAccessContext SameModAccess;
            SameModAccess.FromModule = *MainMod;
            const auto SecretLookup = Harness.Session->nameResolver().lookupQualifiedInModule(*MainMod, core::NamePool::instance().intern("secret"), SameModAccess, {}, {});
            ASSERT_TRUE(SecretLookup.has_value());
            EXPECT_EQ(SecretLookup->Kind, LookupOutcomeKind::Decls);
            EXPECT_EQ(SecretLookup->Decls.size(), 1U);

            const auto ImportedLookup = Harness.Session->nameResolver().lookupQualifiedInModule(*MainMod, core::NamePool::instance().intern("exported"), SameModAccess, {}, {});
            ASSERT_TRUE(ImportedLookup.has_value());
            EXPECT_EQ(ImportedLookup->Kind, LookupOutcomeKind::NotFound);

            const auto InitLookup = Harness.Session->nameResolver().lookupQualifiedInModule(*MainMod, core::NamePool::instance().intern("setup"), SameModAccess, {}, {});
            ASSERT_TRUE(InitLookup.has_value());
            EXPECT_EQ(InitLookup->Kind, LookupOutcomeKind::ForbiddenInitHookRef);
            EXPECT_TRUE(InitLookup->WasInitHook);
        }

        // 3) Unreachable uninitialized local after return must not emit spurious INK-S9001, while reachable unused local still warns.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public func unreachableDecl() -> i32
{
    return 0;
    var dead: i32;
}
public func reachableUnused() -> i32
{
    var alive: i32;
    return 0;
}
)ink")
                            .has_value());
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable), 1U) << Harness.dumpDiagnostics();
        }

        // 4) Indirect call reports named argument error before arity mismatch.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public func callIndirect(fp: func(i32) -> i32) -> i32
{
    return fp(x = 1, y = 2);
}
)ink")
                            .has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            ASSERT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 1U) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.dumpDiagnostics().contains("indirect calls do not accept named arguments")) << Harness.dumpDiagnostics();
        }

        // 5) Wide untyped integer literal inside conditional does not suffer retyped penalty when selecting u64 overload.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func pick(a: u64, b: i32) -> i32 { return 1; }
func pick(a: u64, b: i64) -> i32 { return 2; }
public func choose(cond: bool) -> i32
{
    return pick(if (cond) 10000000000000000000 else 1, 1);
}
)ink")
                            .has_value());
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }
    }

    // Verify uncalled invalid default argument expressions fail at declaration site, valid public default arguments retain private helper reachability via checked HIR, and evalConstantExpr does not leak HirOrigins.
    TEST(SemaPhase1Test, DeclarationSiteDefaultArgValidationReachabilityAndOriginStability)
    {
        // 1) Broken uncalled default argument fails compilation immediately at declaration site.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", "public func broken(x: i32 = nonexistent_var + 1) -> void {}").has_value());
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Harness.dumpDiagnostics();
        }

        // 2) Public function default argument referencing a private helper retains that helper as ExternalStrong in Phase 5 reachability.
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
func defaultSeed() -> i32 { return 7; }
public func greet(x: i32 = defaultSeed()) -> i32 { return x; }
)ink");
            ASSERT_TRUE(Mod.has_value());
            const SemaCompileOutput Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            ASSERT_NE(Out.Reachability, nullptr);
            const auto SeedDef = Harness.findDecl(*Mod, "defaultSeed");
            ASSERT_TRUE(SeedDef.has_value());
            bool FoundSeedExternal = false;
            for (const EmittedSymbolPlan& Plan : Out.Reachability->symbolPlans())
            {
                if (Plan.Def == *SeedDef && Plan.Linkage == MachineLinkageKind::ExternalStrong)
                {
                    FoundSeedExternal = true;
                }
            }
            EXPECT_TRUE(FoundSeedExternal);
        }

        // 3) Constant expression scratch evaluation in evalConstantExpr does not leak HirSourceOrigin entries into SemaSession.
        {
            SemaTestHarness Small;
            ASSERT_TRUE(Small.addSourceModule("app", "comptime const A: i32 = 1;\npublic func f() -> i32 { return A; }\n").has_value());
            ASSERT_TRUE(Small.compile().Succeeded) << Small.dumpDiagnostics();

            SemaTestHarness Complex;
            ASSERT_TRUE(Complex.addSourceModule("app", "comptime const A: i32 = (1 + 2) * (3 + 4) - (5 + 6);\npublic func f() -> i32 { return A; }\n").has_value());
            ASSERT_TRUE(Complex.compile().Succeeded) << Complex.dumpDiagnostics();

            EXPECT_EQ(Complex.Session->hirOriginCount(), Small.Session->hirOriginCount());
        }
    }
} // namespace ink::sema::test
