#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/session/sem_decl.h"

#include <string>

namespace ink::sema::test
{
    namespace
    {
        void expectSingleDiag(const std::string& Source, core::DiagnosticKind Expected)
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << "Expected failure for:\n"
                                        << Source;
            EXPECT_TRUE(Harness.hasDiagnostic(Expected)) << "Missing expected diagnostic for:\n"
                                                         << Source << "\nActual:\n"
                                                         << Harness.dumpDiagnostics();
        }
    } // namespace

    // extend-template-params / extend-methods / call-param-class-self: verifies extend target restrictions (INK-S0570, INK-S0571), forbidden members (INK-S0574), non-final class by-value self (INK-S0518), builtin user protocol restriction (INK-S0564), and primary/inherited/adopted/same-module conflicts (INK-S0575).
    TEST(Stage3ExtendOverloadTest, ExtendDeclRestrictionsAndConflicts)
    {
        // INK-S0570: default template parameter on extend.
        expectSingleDiag("struct Box {}\ntemplate[T: type = i32] extend Box {}\n", core::DiagnosticKind::SemaExtendDefaultTemplateParam);

        // INK-S0571: forbidden top-level targets (void, &T, &const T, bare interface, *interface, *const interface).
        expectSingleDiag("extend void { public static func f() -> void {} }\n", core::DiagnosticKind::SemaExtendInvalidTarget);
        expectSingleDiag("extend &i32 { public func f(&const self) -> i32 { return 1; } }\n", core::DiagnosticKind::SemaExtendInvalidTarget);
        expectSingleDiag("extend &const i32 { public func f(&const self) -> i32 { return 1; } }\n", core::DiagnosticKind::SemaExtendInvalidTarget);
        expectSingleDiag("interface I { func m(&const self) -> i32; }\nextend I { public func f(&const self) -> i32 { return 1; } }\n", core::DiagnosticKind::SemaExtendInvalidTarget);
        expectSingleDiag("interface I { func m(&const self) -> i32; }\nextend *I { public func f(&const self) -> i32 { return 1; } }\n", core::DiagnosticKind::SemaExtendInvalidTarget);
        expectSingleDiag("interface I { func m(&const self) -> i32; }\nextend *const I { public func f(&const self) -> i32 { return 1; } }\n", core::DiagnosticKind::SemaExtendInvalidTarget);

        // INK-S0574: forbidden members inside extend.
        expectSingleDiag("struct S {}\nextend S { public var x: i32 = 0; }\n", core::DiagnosticKind::SemaExtendForbiddenMember);
        expectSingleDiag("struct S {}\nextend S { public static var x: i32 = 0; }\n", core::DiagnosticKind::SemaExtendForbiddenMember);
        expectSingleDiag("struct S {}\nextend S { public static comptime var x: i32 = 0; }\n", core::DiagnosticKind::SemaExtendForbiddenMember);
        expectSingleDiag("struct S {}\nextend S { public struct Inner {} }\n", core::DiagnosticKind::SemaExtendForbiddenMember);
        expectSingleDiag("struct S {}\nextend S { public func __construct__(&self) -> void {} }\n", core::DiagnosticKind::SemaExtendForbiddenMember);
        expectSingleDiag("struct S {}\nextend S { public func __deinit__(&self) -> void {} }\n", core::DiagnosticKind::SemaExtendForbiddenMember);
        expectSingleDiag("struct S {}\nextend S { public func __copy__(&const self) -> S { return S(); } }\n", core::DiagnosticKind::SemaExtendForbiddenMember);
        expectSingleDiag("interface I { func m(&const self) -> i32; }\nstruct S : I { public func m(&const self) -> i32 { return 1; } }\nextend S { public func I.m(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaExtendForbiddenMember);
        expectSingleDiag("class C {}\nextend C { #[virtual] public func f(&const self) -> i32 { return 1; } }\n", core::DiagnosticKind::SemaExtendForbiddenMember);
        expectSingleDiag("#[repr(\"C\")] struct Opaque;\nextend Opaque { public func inst(&const self) -> i32 { return 1; } }\n", core::DiagnosticKind::SemaExtendForbiddenMember);

        // INK-S0518: non-final class extend cannot take by-value self.
        expectSingleDiag("class OpenC {}\nextend OpenC { public func take(self) -> i32 { return 1; } }\n", core::DiagnosticKind::SemaNonFinalClassByValueSelf);

        // INK-S0564: builtin target forbids user protocol methods in extend.
        expectSingleDiag("extend i32 { public func __add__(&const self, o: i32) -> i32 { return o; } }\n", core::DiagnosticKind::SemaBuiltinProtocolExtendForbidden);

        // INK-S0575: conflicts with primary method, primary field, inherited base method, adopted interface default, pointer builtin, and same-module extend (through using alias).
        expectSingleDiag("struct S { public func f(&const self, x: i32) -> i32 { return x; } }\nextend S { public func f(&const self, x: i32) -> i32 { return x; } }\n", core::DiagnosticKind::SemaExtendMemberConflict);
        expectSingleDiag("struct S { public var val: i32; }\nextend S { public func val(&const self) -> i32 { return self.val; } }\n", core::DiagnosticKind::SemaExtendMemberConflict);
        expectSingleDiag("class B { public func ping(&const self) -> i32 { return 1; } }\nclass D : B {}\nextend D { public func ping(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaExtendMemberConflict);
        expectSingleDiag("interface I { func tag(&const self) -> i32 { return 1; } }\nstruct S : I {}\nextend S { public func tag(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaExtendMemberConflict);
        expectSingleDiag("extend *i32 { public func addr(&const self) -> usize { return 0; } }\n", core::DiagnosticKind::SemaExtendMemberConflict);
        expectSingleDiag("struct S {}\nusing SAlias = S;\nextend S { public using T = i32; }\nextend SAlias { public using T = i64; }\n", core::DiagnosticKind::SemaExtendMemberConflict);
        expectSingleDiag("struct S {}\nusing SAlias = S;\nextend S { public static comptime const K: i32 = 1; }\nextend SAlias { public static comptime const K: i32 = 2; }\n", core::DiagnosticKind::SemaExtendMemberConflict);
        expectSingleDiag("struct S {}\nusing SAlias = S;\nextend S { public func dup(&const self, x: i32) -> i32 { return x; } }\nextend SAlias { public func dup(&const self, x: i32) -> i32 { return x; } }\n", core::DiagnosticKind::SemaExtendMemberConflict);

        // Valid extensions: final class by-value self, opaque static & *opaque instance, non-conflicting overloads across alias.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[final]
public class Sealed { public var v: i32 = 5; }
extend Sealed
{
    public func consume(self) -> i32 { return self.v; }
}
#[repr("C")]
public struct Opaque;
extend Opaque
{
    public static func tag() -> i32 { return 9; }
}
extend *Opaque
{
    public func isNull(&const self) -> bool { return self.addr() == 0; }
}
public struct Box { public var x: i32 = 1; }
using BoxAlias = Box;
extend Box
{
    public using Me = Self;
    public static comptime const BaseVal: i32 = 10;
    public func calc(&const self, a: i32) -> i32 { return self.x + a; }
}
extend BoxAlias
{
    public func calc(&const self, flag: bool) -> i32 { return if (flag) self.x else 0; }
}
public func ok() -> i32
{
    const s = Sealed();
    const b: Box.Me = Box();
    const p: *Opaque = nullptr;
    return move(s).consume() + Opaque.tag() + cast[i32](if (p.isNull()) 1 else 0) + Box.BaseVal + b.calc(cast[i32](2)) + b.calc(true);
}
)ink"));
            const auto Out = Harness.compile();
            EXPECT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }
    }

    // extend-methods: verifies extension visibility and activation across import, alias import, wildcard import, submodule import, named-decl non-activation, indirect-import non-activation, cross-module ambiguity, and exact static type boundary (no array->slice or mut_slice->slice conversion).
    TEST(Stage3ExtendOverloadTest, ExtendVisibilityImportActivationAndExactReceiverBoundary)
    {
        const std::string TypesSrc = R"ink(
public struct Item { public var v: i32 = 3; }
)ink";
        const std::string ExtSrc = R"ink(
import app.types;
public func marker() -> i32 { return 1; }
extend app.types.Item
{
    public using Val = i32;
    public static comptime const Bonus: i32 = 4;
    public func boosted(&const self) -> i32 { return self.v + Bonus; }
    func hidden(&const self) -> i32 { return 99; }
}
)ink";
        const std::string SubSrc = R"ink(
import app.types;
extend app.types.Item
{
    public func fromSub(&const self) -> i32 { return self.v * 2; }
}
)ink";
        const std::string ReexportSrc = R"ink(
import app.types;
import app.ext;
public func relay(x: &const app.types.Item) -> i32 { return x.boosted(); }
)ink";

        // 1. Direct import, alias import, wildcard import, and submodule import all activate public extensions.
        for (const char* ImportForm : {
                 "import app.types;\nimport app.ext;\nfrom app.pkg import sub;\n",
                 "import app.types;\nimport app.ext as e;\nfrom app.pkg import sub as s;\n",
                 "import app.types;\nfrom app.ext import *;\nfrom app.pkg import sub;\n",
             })
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.types", TypesSrc));
            ASSERT_TRUE(Harness.addSourceModule("app.ext", ExtSrc));
            ASSERT_TRUE(Harness.addSourceModule("app.pkg", "", "app", "app/pkg/mod.ink"));
            ASSERT_TRUE(Harness.addSourceModule("app.pkg.sub", SubSrc));
            ASSERT_TRUE(Harness.addSourceModule("app", std::string(ImportForm) + R"ink(
public func useAll() -> app.types.Item.Val
{
    const it = app.types.Item(v = 3);
    return it.boosted() + it.fromSub() + app.types.Item.Bonus;
}
)ink",
                                                "app", "app/mod.ink"));
            const auto Out = Harness.compile();
            EXPECT_TRUE(Out.Succeeded) << "Failed for import form: " << ImportForm << "\n"
                                       << Harness.dumpDiagnostics();
        }

        // 2. Named declaration import (`from app.ext import marker;`) does NOT activate `app.ext`'s extensions.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.types", TypesSrc));
            ASSERT_TRUE(Harness.addSourceModule("app.ext", ExtSrc));
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
import app.types;
from app.ext import marker;
public func failNamed() -> i32
{
    const it = app.types.Item(v = 3);
    return marker() + it.boosted();
}
)ink",
                                                "app", "app/mod.ink"));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMemberNotFound)) << Harness.dumpDiagnostics();
        }

        // 3. Indirect import (`import app.reexport;`) does NOT activate `app.ext`'s extensions.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.types", TypesSrc));
            ASSERT_TRUE(Harness.addSourceModule("app.ext", ExtSrc));
            ASSERT_TRUE(Harness.addSourceModule("app.reexport", ReexportSrc));
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
import app.types;
import app.reexport;
public func failIndirect() -> i32
{
    const it = app.types.Item(v = 3);
    return app.reexport.relay(it) + it.boosted();
}
)ink",
                                                "app", "app/mod.ink"));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMemberNotFound)) << Harness.dumpDiagnostics();
        }

        // 4. Private extension member in imported module is not accessible.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.types", TypesSrc));
            ASSERT_TRUE(Harness.addSourceModule("app.ext", ExtSrc));
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
import app.types;
import app.ext;
public func failPrivate() -> i32
{
    const it = app.types.Item(v = 3);
    return it.hidden();
}
)ink",
                                                "app", "app/mod.ink"));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaPrivateAccessViolation)) << Harness.dumpDiagnostics();
        }

        // 5. Cross-module extension ambiguity reports INK-S0731 listing modules for methods, constants, and aliases.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.types", TypesSrc));
            ASSERT_TRUE(Harness.addSourceModule("app.ext_a", "import app.types;\nextend app.types.Item { public func clash(&const self) -> i32 { return 1; } public static comptime const C: i32 = 1; public using A = i32; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.ext_b", "import app.types;\nextend app.types.Item { public func clash(&const self) -> i32 { return 2; } public static comptime const C: i32 = 2; public using A = i64; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
import app.types;
import app.ext_a;
import app.ext_b;
public func callClash() -> i32
{
    const it = app.types.Item(v = 1);
    const x: app.types.Item.A = 0;
    return it.clash() + app.types.Item.C + cast[i32](x);
}
)ink",
                                                "app", "app/mod.ink"));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaAmbiguousOverload), 3U) << Harness.dumpDiagnostics();
            bool SawExtA = false;
            bool SawExtB = false;
            for (const core::Diagnostic& Diag : Harness.Collector.diagnostics())
            {
                if (Diag.Kind != core::DiagnosticKind::SemaAmbiguousOverload)
                {
                    continue;
                }
                for (const auto& Rel : Diag.Related)
                {
                    for (const auto& Arg : Rel.Arguments)
                    {
                        if (const auto* Text = std::get_if<std::string>(&Arg.Value))
                        {
                            if (Text->find("app.ext_a") != std::string::npos)
                            {
                                SawExtA = true;
                            }
                            if (Text->find("app.ext_b") != std::string::npos)
                            {
                                SawExtB = true;
                            }
                        }
                    }
                }
            }
            EXPECT_TRUE(SawExtA);
            EXPECT_TRUE(SawExtB);
        }

        // 6. Exact receiver static type matching: extend slice[i32] is NOT activated by array[i32, 2] or mut_slice[i32].
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
extend slice[i32]
{
    public func firstOrZero(&const self) -> i32 { return self[0]; }
}
public func failArr() -> i32
{
    const a: array[i32, 2] = [7, 8];
    return a.firstOrZero();
}
)ink"));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMemberNotFound)) << Harness.dumpDiagnostics();
        }
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
extend slice[i32]
{
    public func firstOrZero(&const self) -> i32 { return self[0]; }
}
public func failMutSlice(ms: mut_slice[i32]) -> i32
{
    return ms.firstOrZero();
}
)ink"));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMemberNotFound)) << Harness.dumpDiagnostics();
        }
    }

    // call-overload-viable / extend-methods: verifies primary-before-extend layering, derived-to-base stop at first viable layer, no fallback on ambiguity (INK-S0731), losing candidate private warning isolation, query read dependency retention, and incremental invalidation.
    TEST(Stage3ExtendOverloadTest, LayeredOverloadNoFallbackOnAmbiguityWarningIsolationAndInvalidation)
    {
        // 1. Primary ambiguity NEVER falls back to an exact-match extend candidate.
        expectSingleDiag(R"ink(
public struct S
{
    public func ambig(&const self, x: i32) -> i32 { return x; }
    public func ambig(&const self, x: u32) -> i32 { return cast[i32](x); }
}
extend S
{
    public func ambig(&const self, x: i64) -> i32 { return cast[i32](x); }
}
public func run() -> i32
{
    const s = S();
    return s.ambig(1);
}
)ink",
                         core::DiagnosticKind::SemaAmbiguousOverload);

        // 2. Extend-layer ambiguity at Derived stops and reports INK-S0731 (does NOT fall back to Base extend).
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.types", "public class Base {}\npublic class Derived : Base {}\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.ea", "import app.types;\nextend app.types.Derived { public func go(&const self, x: i32) -> i32 { return x; } }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.eb", "import app.types;\nextend app.types.Derived { public func go(&const self, x: u32) -> i32 { return cast[i32](x); } }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.ebase", "import app.types;\nextend app.types.Base { public func go(&const self, x: i64) -> i32 { return cast[i32](x); } }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
import app.types;
import app.ea;
import app.eb;
import app.ebase;
public func run() -> i32
{
    const d = app.types.Derived();
    return d.go(1);
}
)ink",
                                                "app", "app/mod.ink"));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaAmbiguousOverload)) << Harness.dumpDiagnostics();
        }

        // 3. Losing candidate private warning isolation + query read retention + incremental invalidation.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public class Base {}
public class Derived : Base
{
    #[deprecated("old_primary")]
    public func act(&const self, flag: bool) -> i32 { return if (flag) 1 else 0; }
}
extend Derived
{
    public func act(&const self, x: i32) -> i32 { return x + 10; }
    #[deprecated("losing_i64")]
    public func pick(&const self, x: i64) -> i32 { return cast[i32](x); }
    public func pick(&const self, x: i32) -> i32 { return x * 2; }
}
extend Base
{
    public func act(&const self, x: i32) -> i32 { return 999; }
    public func act(&const self, x: u8) -> i32 { return cast[i32](x) + 100; }
}
public func caller() -> i32
{
    const d = Derived();
    return d.act(cast[i32](5)) + d.act(cast[u8](2)) + d.pick(cast[i32](3));
}
)ink"));
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            // Neither the rejected deprecated primary `act(bool)` nor the losing deprecated `pick(i64)` may emit a warning!
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse)) << Harness.dumpDiagnostics();

            // Verify query engine recorded read dependencies from caller onto both ExtendValidate queries and invalidates caller when an extend changes!
            const auto AppMod = Harness.Session->findModuleByPath("app");
            ASSERT_TRUE(AppMod.has_value());
            hir::DefId CallerDef;
            for (const SemDeclHeader& Hdr : Harness.Session->declHeadersInModule(*AppMod))
            {
                if (Hdr.Kind == SemDeclKind::Function && core::NamePool::instance().text(Hdr.Name) == "caller")
                {
                    CallerDef = Hdr.Def;
                    break;
                }
            }
            ASSERT_TRUE(CallerDef.valid());
            const auto CallerBodyKey = QueryKey::makeBody(BodyLookupKey{CallerDef});
            EXPECT_EQ(Harness.Session->queryEngine().statusOf(CallerBodyKey), QueryStatus::Completed);

            const auto OwnedExtends = Harness.Session->extendRegistry().ownedExtensionsOf(*AppMod);
            ASSERT_EQ(OwnedExtends.size(), 2U);
            const auto ExtKey = QueryKey::makeDecl(QueryKind::ExtendValidate, OwnedExtends.front());
            EXPECT_EQ(Harness.Session->queryEngine().statusOf(ExtKey), QueryStatus::Completed);

            // Invalidate the extend validation query -> caller body must be transitively invalidated!
            Harness.Session->queryEngine().invalidateSubgraph(ExtKey);
            EXPECT_EQ(Harness.Session->queryEngine().statusOf(ExtKey), QueryStatus::NotStarted);
            EXPECT_EQ(Harness.Session->queryEngine().statusOf(CallerBodyKey), QueryStatus::NotStarted);
        }

        // 4. Winning deprecated candidate DOES emit SemaWarnDeprecatedUse!
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public struct S {}
extend S
{
    #[deprecated("winning_i64")]
    public func pick(&const self, x: i64) -> i32 { return cast[i32](x); }
    public func pick(&const self, x: i32) -> i32 { return x * 2; }
}
public func caller() -> i32
{
    const s = S();
    return s.pick(cast[i64](7));
}
)ink"));
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse)) << Harness.dumpDiagnostics();
        }
    }
} // namespace ink::sema::test
