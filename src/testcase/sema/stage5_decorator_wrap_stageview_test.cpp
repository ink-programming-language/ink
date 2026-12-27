#include "sema_test_helpers.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_records.h"

#include <chrono>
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

    // Verify Stage 5.3 inner-to-outer decorator stacking and immutable stage views: swapping @deriveEq and @dirtyFlag order changes the fields observed by @deriveEq (via both TypeDeclInfo and declShape) without final members overwriting early snapshots.
    TEST(Stage5DecoratorWrapStageViewTest, SwapDeriveEqAndDirtyFlagOrderPreservesStageViews)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
dirtyFlag(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] {
        public var dirty: bool = false;
    };
}

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
deriveEq(ty: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    const paramFields: i32 = cast[i32](ty.fields.len());
    const shapeFields: i32 = cast[i32](declShape(ty.resolvedType.value()).fields.len());
    return quote[CodeKind.TypeMember] {
        public static comptime const OBSERVED_PARAM_FIELDS: i32 = $(paramFields);
        public static comptime const OBSERVED_SHAPE_FIELDS: i32 = $(shapeFields);
        public func __eq__(&const self, other: &const Self) -> bool {
            comptime for (f in typeInfo(Self).fields) {
                if (self.$$#(f) != other.$$#(f)) { return false; }
            }
            return true;
        }
    };
}

@deriveEq
@dirtyFlag
public struct DirtyInner {
    public var x: i32;
}

@dirtyFlag
@deriveEq
public struct DeriveInner {
    public var x: i32;
}

public comptime const INNER_DIRTY_PARAM: i32 = DirtyInner.OBSERVED_PARAM_FIELDS;
public comptime const INNER_DIRTY_SHAPE: i32 = DirtyInner.OBSERVED_SHAPE_FIELDS;
public comptime const INNER_DERIVE_PARAM: i32 = DeriveInner.OBSERVED_PARAM_FIELDS;
public comptime const INNER_DERIVE_SHAPE: i32 = DeriveInner.OBSERVED_SHAPE_FIELDS;
public comptime const FINAL_DERIVE_INNER_FIELDS: i32 = cast[i32](typeInfo(DeriveInner).fields.len());
)ink");
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "INNER_DIRTY_PARAM"), 2);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "INNER_DIRTY_SHAPE"), 2);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "INNER_DERIVE_PARAM"), 1);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "INNER_DERIVE_SHAPE"), 1);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "FINAL_DERIVE_INNER_FIELDS"), 2);
    }

    // Verify Stage 5.3 Augment, TopLevel, and Phase 4 StaticValidate decorators (including per-instance static validation on generic structs, legal overloads vs duplicate generated members, and decorator error diagnostics).
    TEST(Stage5DecoratorWrapStageViewTest, AugmentTopLevelStaticValidationAndDiagnostics)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public interface IMarker {}

public decorator[target = MetaTarget.Struct, role = DecoratorRole.Augment]
addMarker(_: TypeDeclInfo, iface: type) -> TypeAugment {
    return TypeAugment(
        bases = quote[CodeKind.Base] { $(iface) },
        members = quote[CodeKind.TypeMember] {
            public comptime func tag(&const self, extra: i32) -> i32 { return extra + 1; }
        },
        topLevel = quote[CodeKind.Decl] {
            public comptime const AUG_TOP: i32 = 17;
        }
    );
}

public decorator[target = MetaTarget.Struct]
assertSize(ty: TypeInfo, expected: usize) -> void {
    if (!ty.size.hasValue() || ty.size.value() != expected) {
        compileError("size mismatch");
    }
}

@assertSize(4)
@addMarker(IMarker)
public struct Marked {
    public var v: i32;
    public comptime func tag(&const self) -> i32 { return self.v; }
}

template[T: type]
@assertSize(4)
public struct CheckBox {
    public var data: T;
}

public comptime func run() -> i32 {
    const m = Marked(10);
    const b = CheckBox[i32](5);
    return AUG_TOP + m.tag() + m.tag(2) + b.data;
}

public comptime const AUG_RES: i32 = run();
)ink");
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        // 17 + 10 + 3 + 5 = 35.
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "AUG_RES"), 35);

        // Phase 4 static validation failure on mismatched generic instance CheckBox[i64] must report INK-S0970.
        {
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct]
assertSize(ty: TypeInfo, expected: usize) -> void {
    if (!ty.size.hasValue() || ty.size.value() != expected) {
        compileError("size mismatch");
    }
}
template[T: type]
@assertSize(4)
public struct CheckBox { public var data: T; }
public func use(x: CheckBox[i64]) -> i64 { return x.data; }
)ink"));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaUserCompileError)) << Bad.dumpDiagnostics();
        }

        // Invalid decorator signature/role (INK-S0330), target/scope mismatch (INK-S0337), local TopLevel boundary (INK-S0332), and template-def dependent arg (INK-S0331).
        const auto ExpectDiag = [](const std::string& Src, core::DiagnosticKind Expected)
        {
            SCOPED_TRACE(Src);
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", Src));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(Expected)) << Bad.dumpDiagnostics();
        };

        ExpectDiag("public decorator[target = MetaTarget.FuncBody] badRole(x: DeclInfo) -> void {}", core::DiagnosticKind::SemaDecoratorSignatureInvalid);
        ExpectDiag("public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member] onlyStruct(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { return quote[CodeKind.TypeMember] {}; }\n@onlyStruct func f() -> void {}", core::DiagnosticKind::SemaDecoratorTargetOrScopeMismatch);
        ExpectDiag("public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member] addM(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { return quote[CodeKind.TypeMember] {}; }\n@addM #[repr(\"C\")] struct Opaque;", core::DiagnosticKind::SemaDecoratorTargetOrScopeMismatch);
        ExpectDiag("public decorator[target = MetaTarget.TopLevelFunc, role = DecoratorRole.TopLevel] topOnly(_: FuncDeclInfo) -> Code[CodeKind.Decl] { return quote[CodeKind.Decl] {}; }\nfunc outer() -> void { @topOnly var x: i32 = 1; }", core::DiagnosticKind::SemaDecoratorTopLevelBoundary);
        ExpectDiag("public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member] addIf(_: TypeDeclInfo, b: bool) -> Code[CodeKind.TypeMember] { return quote[CodeKind.TypeMember] {}; }\ntemplate[B: bool] @addIf(B) struct S {}", core::DiagnosticKind::SemaTemplateDefDecoratorDependentArg);
    }

    // Verify Stage 5.3 @wrap decorator: multi-layer inner-to-outer wrap chain, wrap.original, wrap.argExprs (including anonymous parameters), wrap.originalCall, receiver binding, interface fulfillment without leaking OriginalImplDef into TypeInfo.methods, and error checks (INK-S0335, INK-S0336, INK-S0567).
    TEST(Stage5DecoratorWrapStageViewTest, WrapMultiLayerOriginalCallInterfaceAndDiagnostics)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
addOneFirst(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    const first = wrap.argExprs[0];
    const second = wrap.argExprs[1];
    return quote[CodeKind.Stmt] {
        return $(wrap.original)($(first) + 1, $(second));
    };
}

public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
doubleResult(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        const res = $(wrap.originalCall);
        return res * 2;
    };
}

public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
passVoid(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        $(wrap.originalCall);
    };
}

public interface ICalc {
    func eval(&const self, a: i32, _: i32) -> i32;
}

public struct Calc : ICalc {
    public var bias: i32;

    @doubleResult
    @addOneFirst
    public func eval(&const self, a: i32, _: i32) -> i32 {
        return self.bias + a;
    }

    @passVoid
    public func __move_assign__(&self, other: &Self) -> void {
        self.bias = other.bias;
    }
}

public comptime func run() -> i32 {
    const c = Calc(10);
    // Inner @addOneFirst turns a=4 -> 5, original returns 10+5=15, outer @doubleResult returns 30.
    return c.eval(4, 99);
}

public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
passGeneric(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        return $(wrap.originalCall);
    };
}

template[T: type, Args: type...]
@passGeneric
public comptime func forwardSum(forward first: T, rest: Args...) -> i64 {
    var acc: i64 = first;
    comptime for (v in rest) {
        acc += v;
    }
    return acc;
}

public comptime const WRAP_RES: i32 = run();
public comptime const WRAP_PACK_RES: i32 = cast[i32](forwardSum(10, 20, 30));
public comptime const CALC_METHOD_COUNT: i32 = cast[i32](typeInfo(Calc).methods.len());
)ink");
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "WRAP_RES"), 30);
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "WRAP_PACK_RES"), 60);
        // Only eval and __move_assign__ (not private OriginalImplDef layers) appear in TypeInfo.methods!
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "CALC_METHOD_COUNT"), 2);

        // Forbidden wrap target (__construct__ -> INK-S0335).
        {
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
pass(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] { return quote[CodeKind.Stmt] { return $(wrap.originalCall); }; }
public struct S {
    @pass
    public func __construct__(&self) -> void {}
}
)ink"));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaWrapDecoratorInvalidTarget)) << Bad.dumpDiagnostics();
        }

        // Taking wrap.original as a value instead of direct call -> INK-S0336.
        {
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
badTake(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        const fn = $(wrap.original);
        return fn(1);
    };
}
@badTake
public func f(x: i32) -> i32 { return x; }
)ink"));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaWrapOriginalInvalidUse)) << Bad.dumpDiagnostics();
        }

        // Wrapped __move_assign__ passing a different lvalue instead of compiler-bound other -> INK-S0567.
        {
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
badMoveWrap(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        var alt = Self(0);
        $(wrap.original)(alt);
    };
}
public struct M {
    public var v: i32;
    @badMoveWrap
    public func __move_assign__(&self, other: &Self) -> void { self.v = other.v; }
}
)ink"));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaExplicitMoveAssignCall)) << Bad.dumpDiagnostics();
        }
    }

    // Verify Stage 5.3 instance-private auxiliary outputs, deduplicated HirInstanceStartupPlan generation (without polluting ordinary module hooks/exports), INK-S0334 rejection of visible instantiation outputs, and incremental file-read invalidation revoking stale startup hooks.
    TEST(Stage5DecoratorWrapStageViewTest, InstanceAuxiliaryOutputsStartupPlansAndInvalidation)
    {
        // 1. Deduplicated instance startup plan + isolation from ordinary module root/hooks.
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
var counter: i32 = 0;

public decorator[target = MetaTarget.MemberFunc, role = DecoratorRole.TopLevel]
registerHook(_: FuncDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        #[init]
        func __inst_reg() -> void {
            counter += 1;
        }
    };
}

template[N: usize]
public struct Reg {
    comptime if (N > 0) ${
        @registerHook
        public static func ping() -> i32 { return cast[i32](N); }
    }
}

public func useAll() -> i32 {
    const a = Reg[1].ping();
    const b = Reg[1].ping();
    const z = Reg[0]();
    return a + b;
}
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            // Exactly 1 committed instance startup plan (for Reg[1], NOT Reg[0]), deduplicated across two uses!
            ASSERT_EQ(Out.InstanceStartupPlans.size(), 1U);
            EXPECT_EQ(Out.InstanceStartupPlans[0].Actions.size(), 1U);
            // Auxiliary __inst_reg must NOT pollute ordinary module root lookup or module InitHooks!
            const auto* SrcMod = Harness.Session->getSourceModule(*Mod);
            ASSERT_NE(SrcMod, nullptr);
            const auto& RootSyms = Harness.Session->nameResolver().scope(SrcMod->rootScope()).Symbols;
            EXPECT_FALSE(RootSyms.contains(core::NamePool::instance().intern("__inst_reg")));
            for (const auto& HM : Out.HirModules)
            {
                if (HM->canonicalPath() == "app")
                {
                    EXPECT_TRUE(HM->initHooks().empty());
                }
            }
        }

        // 2. Visible top-level instantiation output (public decl, extend, or CallSite dynamic name) must report INK-S0334.
        for (const std::string BadBody : {
                 "public func leak() -> void {}",
                 "extend i32 {}",
                 "func $#(\"dynLeak\")() -> void {}",
             })
        {
            SCOPED_TRACE(BadBody);
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", std::string(R"ink(
public decorator[target = MetaTarget.MemberFunc, role = DecoratorRole.TopLevel]
emitBad(_: FuncDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        )ink") + BadBody + std::string(R"ink(
    };
}
template[N: usize]
public struct Box {
    comptime if (N > 0) ${
        @emitBad
        public static func f() -> i32 { return 1; }
    }
}
public func run() -> i32 { return Box[1].f(); }
)ink")));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaVisibleInstantiationOutput)) << Bad.dumpDiagnostics();
        }

        // 3. Modifying a file read by a decorator to remove an #[init] hook revokes the old plan on invalidation and matches a clean compile.
        const auto TmpDir = std::filesystem::temp_directory_path() / ("ink_stage5_deco_inv_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(TmpDir);
        const auto FlagFile = TmpDir / "emit_hook.txt";
        {
            std::ofstream OutF(FlagFile, std::ios::binary);
            OutF << "yes";
        }
        const std::string Source = R"ink(
var hookCount: i32 = 0;

public decorator[target = MetaTarget.MemberFunc, role = DecoratorRole.TopLevel]
condHook(_: FuncDeclInfo) -> Code[CodeKind.Decl] {
    const content = readFile("emit_hook.txt");
    if (content.hasValue() && content.value() == "yes") {
        return quote[CodeKind.Decl] {
            #[init]
            func __cond_init() -> void {
                hookCount += 1;
            }
        };
    }
    return quote[CodeKind.Decl] {};
}

template[N: usize]
public struct Gate {
    comptime if (N > 0) ${
        @condHook
        public static func run() -> i32 { return 1; }
    }
}

public func entry() -> i32 { return Gate[1].run(); }
)ink";

        const auto MakeOpts = [&]()
        {
            SemaSessionOptions Opts;
            Opts.Mode = BootstrapMode::BuildingBuiltin;
            Opts.PackageRootDir = TmpDir.string();
            return Opts;
        };

        // Round 1: emit_hook.txt == "yes" -> 1 startup hook plan.
        {
            RealBuiltinSemaHarness H1(MakeOpts());
            const auto Mod = H1.addSourceModule("app", Source, "app", (TmpDir / "app.ink").string());
            ASSERT_TRUE(Mod);
            const auto Out1 = H1.compile();
            ASSERT_TRUE(Out1.Succeeded) << H1.dumpDiagnostics();
            EXPECT_EQ(Out1.InstanceStartupPlans.size(), 1U);

            // Modify emit_hook.txt -> "no", invalidate Gate container in-session, verify committed plan is revoked.
            {
                std::ofstream OutF(FlagFile, std::ios::binary | std::ios::trunc);
                OutF << "no";
            }
            const auto GateDef = H1.findDecl(*Mod, "Gate");
            ASSERT_TRUE(GateDef);
            H1.Session->queryEngine().invalidateSubgraph(QueryKey::makeDecl(QueryKind::ExpandDeclScope, *GateDef, nullptr));
            EXPECT_TRUE(H1.Session->instanceOutputRegistry().committedPlans().empty());
        }

        // Round 2: clean check with emit_hook.txt == "no" -> 0 startup plans (matches invalidated state).
        {
            RealBuiltinSemaHarness H2(MakeOpts());
            const auto Mod = H2.addSourceModule("app", Source, "app", (TmpDir / "app.ink").string());
            ASSERT_TRUE(Mod);
            const auto Out2 = H2.compile();
            ASSERT_TRUE(Out2.Succeeded) << H2.dumpDiagnostics();
            EXPECT_TRUE(Out2.InstanceStartupPlans.empty());
        }

        std::error_code Ec;
        std::filesystem::remove_all(TmpDir, Ec);
    }

    // Verify Stage 5.3 InterfaceAugment, FuncWrap(body, topLevel), @wrap preserving super/noreturn/where constraints, and collision detection between generated and handwritten members.
    TEST(Stage5DecoratorWrapStageViewTest, InterfaceAugmentWrapSuperNoreturnWhereAndCollision)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public interface IRoot {
    func rootId(&const self) -> i32;
}

public decorator[target = MetaTarget.Interface, role = DecoratorRole.Augment]
augIface(_: TypeDeclInfo) -> InterfaceAugment {
    return InterfaceAugment(
        bases = quote[CodeKind.Base] { IRoot },
        members = quote[CodeKind.InterfaceMember] {
            func extraId(&const self) -> i32;
        },
        topLevel = quote[CodeKind.Decl] {
            public comptime const IFACE_AUG_MARK: i32 = 42;
        }
    );
}

@augIface
public interface IExtended {}

public struct Impl : IExtended {
    public func rootId(&const self) -> i32 { return 7; }
    public func extraId(&const self) -> i32 { return 8; }
}

public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
wrapWithHelper(wrap: WrapFuncInfo) -> FuncWrap {
    return FuncWrap(
        body = quote[CodeKind.Stmt] {
            return $(wrap.originalCall) + WRAP_HELPER_BONUS;
        },
        topLevel = quote[CodeKind.Decl] {
            public comptime const WRAP_HELPER_BONUS: i32 = 5;
        }
    );
}

public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
wrapPass(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        return $(wrap.originalCall);
    };
}

public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
wrapDiverge(wrap: WrapFuncInfo) -> Code[CodeKind.Stmt] {
    return quote[CodeKind.Stmt] {
        $(wrap.originalCall);
    };
}

public class Base {
    public var n: i32;
    public func __construct__(&self, v: i32) -> void { self.n = v; }
    #[virtual]
    public func val(&const self) -> i32 { return self.n; }
}

public class Derived : Base {
    public func __construct__(&self, v: i32) -> void { super(v); }
    @wrapWithHelper
    #[override]
    public func val(&const self) -> i32 { return super.val() + 1; }
}

@wrapDiverge
#[noreturn]
public func haltLoop() -> void {
    while (true) {}
}

public func useDiverge(flag: bool) -> i32 {
    if (flag) {
        haltLoop();
    }
    return 9;
}

template[T: type]
where (T == i32)
@wrapPass
public comptime func onlyI32(x: T) -> T {
    return x + 3;
}

public comptime func run() -> i32 {
    const imp = Impl();
    const d = Derived(10);
    return IFACE_AUG_MARK + imp.rootId() + imp.extraId() + d.val() + onlyI32(cast[i32](4));
}

public comptime const RES: i32 = run();
)ink");
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        // 42 + 7 + 8 + (10 + 1 + 5) + (4 + 3) = 80.
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "RES"), 80);

        // Generated field colliding with handwritten field must fail cleanly.
        {
            RealBuiltinSemaHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
dupField(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] { public var x: i32; };
}
@dupField
public struct S { public var x: i32; }
)ink"));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaDuplicateFieldName) || Bad.hasDiagnostic(core::DiagnosticKind::SemaDuplicateDeclaration)) << Bad.dumpDiagnostics();
        }
    }
} // namespace ink::sema::test
