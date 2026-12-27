#include "sema_test_helpers.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/reflect/runtime_reflect_planner.h"
#include "ink/sema/session/sema_records.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>

namespace ink::sema::test
{
    namespace
    {
        std::string readRealStdBuiltinSource()
        {
            const std::filesystem::path BuiltinPath = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
            std::ifstream In(BuiltinPath, std::ios::binary);
            INK_PANIC_IF(!In.is_open(), "failed to open real src/std/builtin.ink");
            std::ostringstream Buffer;
            Buffer << In.rdbuf();
            return Buffer.str();
        }

        struct RealBuiltinSemaHarness final : SemaTestHarness
        {
                explicit RealBuiltinSemaHarness(SemaSessionOptions Opts = {})
                    : SemaTestHarness(makeTestTarget(), withNoCore(std::move(Opts)))
                {
                    const auto BuiltinMod = addSourceModule("std.builtin", readRealStdBuiltinSource(), "std.builtin");
                    INK_CHECK(BuiltinMod.has_value());
                }

                static SemaSessionOptions withNoCore(SemaSessionOptions Opts)
                {
                    Opts.Mode = BootstrapMode::BuildingBuiltin;
                    return Opts;
                }
        };

        std::optional<std::int64_t> readComptimeI32(const SemaTestHarness& Harness, ModuleId Mod, std::string_view Name)
        {
            const auto Def = Harness.findDecl(Mod, Name);
            if (!Def)
            {
                return std::nullopt;
            }
            const auto Val = Harness.Session->findComptimeConstVal(*Def, nullptr);
            if (!Val)
            {
                return std::nullopt;
            }
            const auto& CV = Harness.Session->constValPool().get(*Val);
            if (CV.Kind != ComptimeValueKind::SignedInt)
            {
                return std::nullopt;
            }
            return CV.intValue().tryGetInt64();
        }
    } // namespace

    // Verify Stage 5.2 custom attribute declarations, companion record construction, defaults, generic attributes, per-mount readonly asRecord slots, and runtime tag retention/materialization.
    TEST(Stage5AttrQuoteHygieneTest, CustomAttributeCompanionRecordPerMountSlotsAndRuntimeTags)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public attribute[target = [MetaTarget.Struct, MetaTarget.Field, MetaTarget.EnumCase], scope = [DeclScope.TopLevel, DeclScope.Member], retention = AttrRetention.Runtime, repeatable = true]
Mark(code: i32, label: string = "def");

public attribute[target = MetaTarget.Struct, retention = AttrRetention.Comptime]
Flag();

template[T: type]
public attribute[target = MetaTarget.Struct, retention = AttrRetention.Runtime]
TypedTag(val: T);

#[Flag]
#[Mark(10)]
#[Mark(code = 10, label = "def")]
#[TypedTag(42)]
#[reflect]
public struct Tagged {
    #[Mark(7, "f")]
    public var x: i32;
}

comptime {
    const ti = typeInfo(Tagged);
    const a0 = ti.attrs[1];
    const a1 = ti.attrs[2];
    const p0 = a0.asRecord[Mark]();
    const p1 = a1.asRecord[Mark]();
    const p0Again = typeInfo(Tagged).attrs[1].asRecord[Mark]();
    if (p0 == nullptr || p1 == nullptr) {
        compileError("asRecord returned null for Mark");
    }
    if (p0->code != 10 || p1->code != 10) {
        compileError("unexpected Mark.code");
    }
    if (p0 == p1) {
        compileError("distinct mounts with equal values must not share readonly record slot");
    }
    if (p0 != p0Again) {
        compileError("re-querying the same mount must reuse the same readonly record slot");
    }
    const tp = ti.attrs[3].asRecord[TypedTag[i64]]();
    if (tp == nullptr || tp->val != 42) {
        compileError("generic custom attribute deduction or record failed");
    }
    const m = Mark(99);
    if (m.code != 99) {
        compileError("companion record constructor failed");
    }
}

public comptime const RECORD_CODE: i32 = Mark(5, "ok").code;
)ink");
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "RECORD_CODE"), 5);

        const auto TaggedDef = Harness.findDecl(*Mod, "Tagged");
        ASSERT_TRUE(TaggedDef);
        const auto* Hdr = Harness.Session->findLoadedDeclHeader(*TaggedDef);
        ASSERT_NE(Hdr, nullptr);
        std::size_t RuntimeTagCount = 0U;
        for (const AppliedAttribute& A : Hdr->AppliedAttrs)
        {
            if (A.Retention == AttrRetentionKind::Runtime && A.MaterializedRuntimeTagVal.valid())
            {
                ++RuntimeTagCount;
            }
        }
        EXPECT_EQ(RuntimeTagCount, 3U);

        const auto TaggedTy = Harness.Session->typeTable().findNominal(*TaggedDef);
        ASSERT_TRUE(TaggedTy);
        ASSERT_NE(Out.ReflectPlan, nullptr);
        const auto* Plan = Out.ReflectPlan->findTypeMetadata(*TaggedTy);
        ASSERT_NE(Plan, nullptr);
        EXPECT_GE(Plan->Tags.size(), 3U);
        ASSERT_EQ(Plan->Fields.size(), 1U);
        EXPECT_EQ(Plan->Fields[0].Tags.size(), 1U);
    }

    // Verify Stage 5.2 multi-variant enum case attribute syntax versus split cases: distinct asRecord slots per variant, independent runtime tag targets, preserved order, and per-variant evaluation warnings.
    TEST(Stage5AttrQuoteHygieneTest, MultiVariantEnumCaseAttributesVsSplitCases)
    {
        const std::string Shared = R"ink(
public attribute[target = MetaTarget.EnumCase, retention = AttrRetention.Runtime, repeatable = true]
CaseTag(id: i32);

comptime func probe(n: i32) -> i32 {
    compileWarning("case-probe");
    return n;
}
)ink";

        const std::string CombinedSrc = Shared + R"ink(
#[reflect]
public enum Combined {
    #[CaseTag(probe(1))]
    #[CaseTag(2)]
    case A, B;
}
comptime {
    const ti = typeInfo(Combined);
    const pa0 = ti.variants[0].attrs[0].asRecord[CaseTag]();
    const pb0 = ti.variants[1].attrs[0].asRecord[CaseTag]();
    const pa1 = ti.variants[0].attrs[1].asRecord[CaseTag]();
    const pb1 = ti.variants[1].attrs[1].asRecord[CaseTag]();
    if (pa0 == nullptr || pb0 == nullptr || pa1 == nullptr || pb1 == nullptr) {
        compileError("missing CaseTag record");
    }
    if (pa0 == pb0 || pa1 == pb1) {
        compileError("A and B must have distinct mount slots");
    }
    if (pa0->id != 1 || pb0->id != 1 || pa1->id != 2 || pb1->id != 2) {
        compileError("unexpected CaseTag ordering or value");
    }
}
)ink";

        const std::string SplitSrc = Shared + R"ink(
#[reflect]
public enum Split {
    #[CaseTag(probe(1))]
    #[CaseTag(2)]
    case A;
    #[CaseTag(probe(1))]
    #[CaseTag(2)]
    case B;
}
comptime {
    const ti = typeInfo(Split);
    const pa0 = ti.variants[0].attrs[0].asRecord[CaseTag]();
    const pb0 = ti.variants[1].attrs[0].asRecord[CaseTag]();
    if (pa0 == nullptr || pb0 == nullptr || pa0 == pb0) {
        compileError("split cases must also have distinct mount slots");
    }
}
)ink";

        RealBuiltinSemaHarness H1;
        const auto M1 = H1.addSourceModule("app", CombinedSrc);
        ASSERT_TRUE(M1);
        ASSERT_TRUE(H1.compile().Succeeded) << H1.dumpDiagnostics();
        EXPECT_EQ(H1.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 2U);

        RealBuiltinSemaHarness H2;
        const auto M2 = H2.addSourceModule("app", SplitSrc);
        ASSERT_TRUE(M2);
        ASSERT_TRUE(H2.compile().Succeeded) << H2.dumpDiagnostics();
        EXPECT_EQ(H2.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 2U);
    }

    // Verify Stage 5.2 custom attribute error diagnostics: invalid meta options (INK-S0310), bad attribute parameters (INK-S0314), empty target/scope intersection (INK-S0315), using alias in #[...] (INK-S0320), target mismatch (INK-S0321), non-repeatable duplicate across generic args (INK-S0322), and #[reflect] on Comptime retention (INK-S0323).
    TEST(Stage5AttrQuoteHygieneTest, CustomAttributeDiagnostics)
    {
        const auto ExpectDiag = [](const std::string& Src, core::DiagnosticKind Expected)
        {
            SCOPED_TRACE(Src);
            RealBuiltinSemaHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Src));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(Expected)) << Harness.dumpDiagnostics();
        };

        ExpectDiag("attribute[target = MetaTarget.FuncBody] BadOpt();", core::DiagnosticKind::SemaMetaOptionInvalid);
        ExpectDiag("attribute[target = MetaTarget.Struct] BadParam(x: &i32);", core::DiagnosticKind::SemaAttributeParamInvalid);
        ExpectDiag("attribute[target = MetaTarget.Field, scope = DeclScope.TopLevel] EmptyInter();", core::DiagnosticKind::SemaAttributeDeclInvalidContext);
        ExpectDiag("attribute[target = MetaTarget.Struct] Orig();\nusing Alias = Orig;\n#[Alias] struct S {}", core::DiagnosticKind::SemaMetaPathNotCanonical);
        ExpectDiag("attribute[target = MetaTarget.Field] OnlyField();\n#[OnlyField] struct S {}", core::DiagnosticKind::SemaAttributeTargetOrScopeMismatch);
        ExpectDiag("template[T: type] attribute[target = MetaTarget.Struct] Once(v: T);\n#[Once(1)] #[Once(true)] struct S {}", core::DiagnosticKind::SemaAttributeNotRepeatable);
        ExpectDiag("#[reflect] attribute[target = MetaTarget.Struct, retention = AttrRetention.Comptime] NoRefl();", core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict);
    }

    // Verify Stage 5.2 all nine CodeKind quote/splice slots (Expr, Stmt, Decl, TypeMember, InterfaceMember, Param, TemplateParam, Type, Base), kind mismatch rejection, and immediate syntax validation of evaluated unspliced fragments vs untaken branches.
    TEST(Stage5AttrQuoteHygieneTest, AllNineCodeSlotsAndImmediateQuoteValidation)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public interface IBase {
    func getVal(&const self) -> i32;
}
public interface IExtra {
    func extra(&const self) -> i32;
}

comptime func mkDecl() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public comptime const GEN_DECL: i32 = 3;
    };
}
$(mkDecl());

comptime func mkIfaceMember() -> Code[CodeKind.InterfaceMember] {
    return quote[CodeKind.InterfaceMember] {
        func ifaceGen(&const self) -> i32;
    };
}
public interface IGen {
    $(mkIfaceMember());
}

comptime func mkTypeMember() -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public var genField: i32 = 4;
    };
}
comptime func mkBases() -> array[Code[CodeKind.Base], 2] {
    return [quote[CodeKind.Base] { IBase }, quote[CodeKind.Base] { IExtra }];
}
public struct Impl : $(mkBases())... {
    $(mkTypeMember());
    public func getVal(&const self) -> i32 { return self.genField; }
    public func extra(&const self) -> i32 { return self.genField + 1; }
}

comptime func mkParam() -> Code[CodeKind.Param] {
    return quote[CodeKind.Param] { a: i32 };
}
comptime func mkType() -> Code[CodeKind.Type] {
    return quote[CodeKind.Type] { i32 };
}
public comptime func addWithSplice($(mkParam()), b: $(mkType())) -> $(mkType()) {
    comptime const stmt = quote[CodeKind.Stmt] { var $#("acc"): i32 = a; };
    $(stmt);
    comptime const expr = quote[CodeKind.Expr] { acc + b };
    return $(expr);
}

comptime func mkTParam() -> Code[CodeKind.TemplateParam] {
    return quote[CodeKind.TemplateParam] { T: type };
}
template[$(mkTParam())]
public comptime func idT(x: T) -> T {
    return x;
}

public comptime func testTupleAndUntakenBranch() -> i32 {
    comptime if (false) {
        comptime const broken = quote[CodeKind.Expr] { 1 + };
    }
    comptime const ts: array[type, 2] = [i32, i32];
    const pair: tuple[$(ts)...] = (10, 20);
    const f = lambda($(mkParam())) -> i32 { return a + 5; };
    return GEN_DECL + addWithSplice(pair[0], pair[1]) + idT[i32](f(2));
}

public comptime const ALL_SLOTS_RES: i32 = testTupleAndUntakenBranch();
)ink");
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "ALL_SLOTS_RES"), 40);

        // Evaluated but unspliced broken quote must report INK-S0352 immediately.
        {
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", R"ink(
public comptime func f() -> i32 {
    comptime const broken = quote[CodeKind.Expr] { 1 + };
    return 0;
}
public comptime const X: i32 = f();
)ink"));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaSpliceInvalidFragment)) << Bad.dumpDiagnostics();
        }

        // CodeKind mismatch (Stmt fragment spliced into Type slot) must report INK-S0350.
        {
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", R"ink(
public func f() -> void {
    comptime const s = quote[CodeKind.Stmt] { var a: i32 = 1; };
    var x: $(s) = 1;
}
)ink"));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaSpliceKindMismatch)) << Bad.dumpDiagnostics();
        }
    }

    // Verify Stage 5.2 left-to-right quote evaluation, immediate per-slot capture before later side effects, nested escapes $$(...) / $$#(...) with inner/outer slot 0 isolation, and repeated replay of the same fragment.
    TEST(Stage5AttrQuoteHygieneTest, QuoteEvaluationOrderImmediateCaptureAndNestedEscapes)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
comptime func nextVal(n: &i32) -> Code[CodeKind.Expr] {
    n += 1;
    const v = n;
    return quote[CodeKind.Expr] { $(v) };
}

comptime func makeDiff() -> Code[CodeKind.Expr] {
    var n: i32 = 0;
    return quote[CodeKind.Expr] { $(nextVal(n)) - $(nextVal(n)) };
}

comptime func mutateArr(a: &array[type, 1]) -> type {
    a[0] = bool;
    return bool;
}

comptime func makeCapturedTupleType() -> Code[CodeKind.Type] {
    var arr: array[type, 1] = [i32];
    return quote[CodeKind.Type] { tuple[$(arr)..., $(mutateArr(arr))] };
}

public comptime func checkOrderAndCapture() -> i32 {
    const diff: i32 = $(makeDiff());

    const t: $(makeCapturedTupleType()) = (7, true);
    const first: i32 = t[0];

    // Nested escape: outer binds x=10, inner slot 0 binds y=3 via call-site $$#("y") escape.
    comptime const x: i32 = 10;
    comptime const outerQ = quote[CodeKind.Expr] {
        quote[CodeKind.Expr] { $$($$#("y")) + $(x) }
    };
    comptime const y: i32 = 3;
    comptime const innerQ = $(outerQ);
    const r1: i32 = $(innerQ);
    const r2: i32 = $(innerQ);
    return diff + first + r1 + r2;
}

public comptime const ORDER_CAP_RES: i32 = checkOrderAndCapture();
)ink");
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        // diff = (1 - 2) = -1, first = 7, r1 = 13, r2 = 13 -> -1 + 7 + 13 + 13 = 32.
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "ORDER_CAP_RES"), 32);
    }

    // Verify Stage 5.2 full hygiene: block segment shadowing, cross-module DefinitionSite lookup vs private cross-module rejection (INK-S0230), and call-site visibility of dynamic local variables vs isolated static locals.
    TEST(Stage5AttrQuoteHygieneTest, HygieneBlockShadowingCrossModuleAndDynamicLocals)
    {
        RealBuiltinSemaHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.moda", R"ink(
public comptime func pubHelper() -> i32 { return 100; }
comptime func privHelper() -> i32 { return 5; }
)ink"));
        ASSERT_TRUE(Harness.addSourceModule("app.modb", R"ink(
import app.moda;
public comptime func makeCallPub() -> Code[CodeKind.Expr] {
    return quote[CodeKind.Expr] { app.moda.pubHelper() };
}
)ink"));
        const auto ModC = Harness.addSourceModule("app.modc", R"ink(
import app.modb;

comptime func makeIsolatedAndDynamic() -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        var hidden: i32 = 50;
        var $#("exposed"): i32 = hidden + 5;
    };
}

public comptime func run() -> i32 {
    var x: i32 = 1;
    comptime const q = quote[CodeKind.Expr] { x };
    var x: i32 = 2;
    const shadowed: i32 = $(q);

    var hidden: i32 = 7;
    $(makeIsolatedAndDynamic());
    const fromCrossMod: i32 = $(app.modb.makeCallPub());
    return shadowed + hidden + exposed + fromCrossMod;
}

public comptime const HYG_RES: i32 = run();
)ink");
        ASSERT_TRUE(ModC);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        // shadowed=1, hidden=7, exposed=55, fromCrossMod=100 => 163.
        EXPECT_EQ(readComptimeI32(Harness, *ModC, "HYG_RES"), 163);

        // DefinitionSite quote referencing a private symbol from its own module fails with INK-S0230 when spliced into another module.
        {
            RealBuiltinSemaHarness PrivH;
            ASSERT_TRUE(PrivH.addSourceModule("app.modpriv", R"ink(
comptime func secret() -> i32 { return 9; }
public comptime func leakQuote() -> Code[CodeKind.Expr] {
    return quote[CodeKind.Expr] { secret() };
}
)ink"));
            ASSERT_TRUE(PrivH.addSourceModule("app.moduse", R"ink(
import app.modpriv;
public comptime func f() -> i32 { return $(app.modpriv.leakQuote()); }
public comptime const V: i32 = f();
)ink"));
            EXPECT_FALSE(PrivH.compile().Succeeded);
            EXPECT_TRUE(PrivH.hasDiagnostic(core::DiagnosticKind::SemaPrivateAccessViolation)) << PrivH.dumpDiagnostics();
        }
    }

    // Verify Stage 5.2 dynamic string identifiers (UTF-8, XID, NFC normalization, invalid inputs -> INK-S0355) and reflection member-identity access (obj.$#(info), p->$#(info), wrong host/instance -> INK-S0356).
    TEST(Stage5AttrQuoteHygieneTest, DynamicStringIdentifiersAndReflectionMemberIdentity)
    {
        RealBuiltinSemaHarness Harness;
        // NFD "e\xCC\x81" normalizes to NFC "\xC3\xA9".
        const std::string Src = std::string(R"ink(
template[T: type]
public struct Box {
    public var val: T;
}

public comptime func run() -> i32 {
    var asciiVar: i32 = 10;
    const asciiRead: i32 = $#("asciiVar");
    var caf)ink") + "\xC3\xA9" + std::string(R"ink(: i32 = 12;
    const nfcRead: i32 = $#("caf)ink") +
                                "e\xCC\x81" + std::string(R"ink(");

    var b = Box[i32](30);
    comptime const fInfo = typeInfo(Box[i32]).fields[0];
    const p: *Box[i32] = &b;
    const v1: i32 = b.$#(fInfo);
    const v2: i32 = p->$#(fInfo);
    return asciiRead + nfcRead + v1 + v2;
}

public comptime const DYN_RES: i32 = run();
)ink");
        const auto Mod = Harness.addSourceModule("app", Src);
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "DYN_RES"), 82);

        // Invalid dynamic identifier strings (empty, '_', keyword, invalid leading digit) must report INK-S0355.
        for (const std::string BadName : {"", "_", "if", "1bad"})
        {
            SCOPED_TRACE(BadName);
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", "public comptime func f() -> i32 { var $#(\"" + BadName + "\"): i32 = 1; return 0; }\npublic comptime const X: i32 = f();\n"));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaDynamicIdentInvalid)) << Bad.dumpDiagnostics();
        }

        // Reflection member-identity from Box[bool] applied to Box[i32] must report INK-S0356.
        {
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", R"ink(
template[T: type]
public struct Box {
    public var val: T;
}
public comptime func f() -> bool {
    var b = Box[i32](1);
    comptime const wrongField = typeInfo(Box[bool]).fields[0];
    return b.$#(wrongField);
}
public comptime const X: bool = f();
)ink"));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaDynamicMemberIdentityMismatch)) << Bad.dumpDiagnostics();
        }
    }
} // namespace ink::sema::test
