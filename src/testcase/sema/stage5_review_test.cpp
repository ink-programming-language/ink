#include "stage5_sema_helpers.h"

#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/name_resolver.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>

namespace ink::sema::test
{
    // Check constructor arguments and implicit enum values across in-place expansion.
    TEST(Stage5ReviewTest, ExpandedOrderControlsFieldsAndDiscriminants)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public struct S {
    comptime if (true) ${ public var first: i32; }
    public var second: i32;
}
public comptime const FIRST: i32 = S(11, 22).first;
comptime {
    if (typeInfo(S).fields[0].name != "first" || typeInfo(S).fields[0].offset.value() != 0 || typeInfo(S).fields[1].offset.value() != 4) {
        compileError("field order or offset changed");
    }
}
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "FIRST"), 11);
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
public struct S {
    comptime if (true) ${ public var first: i32; }
    public var second: i32;
}
public comptime const FIRST: i32 = S[i32](11, 22).first;
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "FIRST"), 11);
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public enum E {
    case A;
    comptime if (true) ${ case B; }
    case C;
}
public comptime const V: i32 = cast[i32](E.B);
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "V"), 1);
        }
    }

    // Both a shared template member and a member appended by another decorator must be wrapped once.
    TEST(Stage5ReviewTest, WrapsSharedAndAddedMembers)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
inc(w: WrapFuncInfo) -> Code[CodeKind.Stmt] { return quote[CodeKind.Stmt] { return $(w.originalCall) + 1; }; }
template[T: type]
public struct X {
    @inc public static comptime func run() -> i32 { return 1; }
}
public comptime const R: i32 = X[i32].run();
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "R"), 2);
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
inc(w: WrapFuncInfo) -> Code[CodeKind.Stmt] { return quote[CodeKind.Stmt] { return $(w.originalCall) + 1; }; }
public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
add(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    return quote[CodeKind.TypeMember] { @inc public static comptime func run() -> i32 { return 1; } };
}
@add public struct X {}
public comptime const R: i32 = X.run();
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "R"), 2);
        }
    }

    // The decorator and the resolved function must see the same generated parameter.
    TEST(Stage5ReviewTest, SignatureViewExpandsParameterSplices)
    {
        // Replay two independently captured substitutions through the same quote template.
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
comptime func literal(v: i32) -> Code[CodeKind.Expr] {
    return quote[CodeKind.Expr] { $(v) };
}
public comptime const BOTH: i32 = $(literal(3)) * 10 + $(literal(7));
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "BOTH"), 37);
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.TopLevelFunc, role = DecoratorRole.TopLevel]
probe(fun: FuncDeclInfo) -> Code[CodeKind.Decl] {
    const n: i32 = cast[i32](fun.params.len());
    return quote[CodeKind.Decl] { public comptime const COUNT: i32 = $(n); };
}
comptime func mk() -> Code[CodeKind.Param] { return quote[CodeKind.Param] { x: i32 }; }
@probe public func foo($(mk())) -> i32 { return 0; }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "COUNT"), 1);
        }
    }

    // An auxiliary block, field type or recursively generated export can reject the entire plan.
    TEST(Stage5ReviewTest, ChecksInstanceOutputBeforeCommit)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.MemberFunc, role = DecoratorRole.TopLevel]
emit(_: FuncDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] { func helper() -> i32 { return 1; } };
}
template[N: usize] public struct Box {
    comptime if (N > 0) ${ @emit public static func f() -> i32 { return 1; } }
}
public func run() -> i32 { return Box[1].f(); }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.MemberFunc, role = DecoratorRole.TopLevel]
emit(_: FuncDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        comptime { compileError("must run"); }
        func helper() -> void {}
    };
}
template[N: usize] public struct Box {
    comptime if (N > 0) ${ @emit public static func f() -> i32 { return 1; } }
}
public func run() -> i32 { return Box[1].f(); }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUserCompileError)) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.Session->instanceOutputRegistry().committedPlans().empty());
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.MemberFunc, role = DecoratorRole.TopLevel]
emit(_: FuncDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        struct Bad { public var b: MissingType; }
    };
}
template[N: usize] public struct Box {
    comptime if (N > 0) ${ @emit public static func f() -> i32 { return 1; } }
}
public func run() -> i32 { return Box[1].f(); }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.Session->instanceOutputRegistry().committedPlans().empty());
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.TopLevelFunc, role = DecoratorRole.TopLevel]
second(_: FuncDeclInfo) -> Code[CodeKind.Decl] { return quote[CodeKind.Decl] { public func leak() -> void {} }; }
public decorator[target = MetaTarget.MemberFunc, role = DecoratorRole.TopLevel]
emit(_: FuncDeclInfo) -> Code[CodeKind.Decl] { return quote[CodeKind.Decl] { @second func helper() -> void {} }; }
template[N: usize] public struct Box { comptime if (N > 0) ${ @emit public static func f() -> i32 { return 1; } } }
public func run() -> i32 { return Box[1].f(); }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaVisibleInstantiationOutput)) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.Session->instanceOutputRegistry().committedPlans().empty());
        }
    }

    // An ineligible overload does not establish a dependency even across two mutually referring producers.
    TEST(Stage5ReviewTest, RechecksActualOverloadSelection)
    {
        // Both sides of a genuine SCC wait cycle must remember failure after the scheduler returns.
        {
            RealBuiltinSemaHarness Harness;
            const auto A = Harness.addSourceModule("app.a", R"ink(
from app.b import *;
comptime if (fromB()) ${ public comptime func fromA() -> bool { return true; } }
)ink");
            const auto B = Harness.addSourceModule("app.b", R"ink(
from app.a import *;
comptime if (fromA()) ${ public comptime func fromB() -> bool { return true; } }
)ink");
            ASSERT_TRUE(A && B);
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaExpansionOrderCycle)) << Harness.dumpDiagnostics();
            for (const auto Module : {*A, *B})
            {
                const auto* Source = Harness.Session->getSourceModule(Module);
                const auto Key = QueryKey::makeDecl(QueryKind::ExpandDeclScope, Source->moduleDef());
                auto& Queries = Harness.Session->queryEngine();
                EXPECT_EQ(Queries.statusOf(Key), QueryStatus::Failed);
                QueryGuard Repeat(Queries, Key, Source->sourceId(), {});
                EXPECT_EQ(Repeat.enterResult(), QueryEnterResult::CacheHitFailed);
            }
        }
        // Each splice reads its own generator, none reads the other 127 products.
        {
            std::string Input;
            for (unsigned I = 0; I < 128U; ++I)
            {
                const auto Id = std::to_string(I);
                Input += "comptime func make" + Id + "() -> Code[CodeKind.Decl] { return quote[CodeKind.Decl] { public comptime const item" + Id + ": i32 = " + Id + "; }; }\n$(make" + Id + "());\n";
            }
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Input);
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "item127"), 127);
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public comptime func fa(x: i64) -> i32 { return 1; }
public comptime func fb(x: i64) -> i32 { return 1; }
comptime func makeFa() -> Code[CodeKind.Decl] {
    const _ = fb(1);
    return quote[CodeKind.Decl] { public comptime func fa() -> i32 { return 2; } };
}
comptime func makeFb() -> Code[CodeKind.Decl] {
    const _ = fa(1);
    return quote[CodeKind.Decl] { public comptime func fb() -> i32 { return 2; } };
}
$(makeFa());
$(makeFb());
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public comptime func gen(x: i64) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public comptime func gen() -> Code[CodeKind.Decl] { return quote[CodeKind.Decl] {}; }
    };
}
$(gen(4));
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
public comptime func gen(x: T) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        public comptime func gen(x: i64) -> Code[CodeKind.Decl] { return quote[CodeKind.Decl] {}; }
    };
}
$(gen(4));
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaExpansionOrderCycle)) << Harness.dumpDiagnostics();
            const auto Def = Harness.Session->getSourceModule(*Mod)->moduleDef();
            EXPECT_EQ(Harness.Session->queryEngine().statusOf(QueryKey::makeDecl(QueryKind::ExpandDeclScope, Def)), QueryStatus::Failed);
            const auto* Container = Harness.Session->findExpandedContainer(Def, nullptr);
            EXPECT_TRUE(!Container || !Container->ExpansionCompleted);
        }
    }

    // Releasing a blocked overload producer must invalidate a selection made in an earlier round.
    TEST(Stage5ReviewTest, RechecksIndirectLateOverloadInEveryOrder)
    {
        const std::string Definitions = R"ink(
template[T: type]
public comptime func pick(x: T) -> i32 { return 10; }
comptime func makeBetterPick() -> Code[CodeKind.Decl] {
    const _ = flag();
    return quote[CodeKind.Decl] { public comptime func pick(x: i32) -> i32 { return 20; } };
}
comptime func usePick() -> Code[CodeKind.Decl] {
    const v: i32 = 1;
    if (pick(v) == 20) { return quote[CodeKind.Decl] { public comptime const CHOSEN: i32 = 20; }; }
    return quote[CodeKind.Decl] { public comptime const CHOSEN: i32 = 10; };
}
comptime func makeFlag() -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] { public comptime func flag() -> bool { return true; } };
}
)ink";
        std::array<std::string, 3> Calls = {"$(makeBetterPick());", "$(makeFlag());", "$(usePick());"};
        do
        {
            RealBuiltinSemaHarness Harness;
            const auto Module = Harness.addSourceModule("app", Definitions + Calls[0] + Calls[1] + Calls[2]);
            ASSERT_TRUE(Module);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Module, "CHOSEN"), 20) << Calls[0] << Calls[1];
        } while (std::next_permutation(Calls.begin(), Calls.end()));
    }

    // A declaration condition reads a function generated by a host decorator in the same module.
    TEST(Stage5ReviewTest, MountsParticipateInExpansion)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct, role = DecoratorRole.TopLevel]
add(_: TypeDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] { public comptime func flag() -> bool { return true; } };
}
@add public struct S {}
comptime if (flag()) ${ public comptime const V: i32 = 9; }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "V"), 9);
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Consumer = Harness.addSourceModule("app.a", R"ink(
from app.b import *;
comptime if (flag()) ${ public comptime const V: i32 = 9; }
)ink");
            const auto Producer = Harness.addSourceModule("app.b", R"ink(
from app.a import *;
@add public struct S {}
public decorator[target = MetaTarget.Struct, role = DecoratorRole.TopLevel]
add(_: TypeDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] { public comptime func flag() -> bool { return true; } };
}
)ink");
            ASSERT_TRUE(Consumer && Producer);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Consumer, "V"), 9);
        }
    }

    // Definition checks independent mounts and defers the template-owned value to its substitution scope.
    TEST(Stage5ReviewTest, TemplateAttributePhases)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public attribute[target = MetaTarget.Struct] Tag(v: i32);
template[N: i32] #[Tag(N)] public struct Box {}
comptime { if (typeInfo(Box[5]).attrs[0].asRecord[Tag]()->v != 5) { compileError("tag missing"); } }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public attribute[target = MetaTarget.Field] Tag(v: i32);
template[T: type] public struct Box { #[Tag(missing())] public var x: T; }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public attribute[target = MetaTarget.Field] Tag(v: i32);
template[T: type] public struct Box { #[Tag(1)] #[Tag(2)] public var x: T; }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaAttributeNotRepeatable)) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type] public struct Box { #[doesnotexist] public var x: T; }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
        }
    }

    // Dynamic names on an attribute and a decorator use the normal meta lookup.
    TEST(Stage5ReviewTest, ResolvesDynamicMetaPaths)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public attribute[target = MetaTarget.Struct] Tag(v: i32);
#[$#("Tag")(1)] public struct X {}
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
add(_: TypeDeclInfo) -> Code[CodeKind.TypeMember] { return quote[CodeKind.TypeMember] { public var v: i32; }; }
@$#("add") public struct X {}
public comptime const R: i32 = X(3).v;
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "R"), 3);
        }
    }

    // Reject incompatible first parameters, role masks and nested concrete types.
    TEST(Stage5ReviewTest, ValidatesCompleteTargetSet)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct]
reject(_: FuncInfo) -> void {}
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaDecoratorSignatureInvalid)) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = [MetaTarget.Struct, MetaTarget.Field]] bad(_: FieldInfo) -> void {}
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaDecoratorSignatureInvalid)) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.TopLevelFunc, role = DecoratorRole.Member]
bad(_: FuncDeclInfo) -> Code[CodeKind.TypeMember] { return quote[CodeKind.TypeMember] {}; }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaDecoratorSignatureInvalid)) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct, scope = DeclScope.Member] onlyStruct(_: TypeInfo) -> void {}
public struct Outer { @onlyStruct public enum E { case A; } }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaDecoratorTargetOrScopeMismatch)) << Harness.dumpDiagnostics();
        }
    }

    // Generic decorator extra arguments are checked under inferred and explicit substitutions.
    TEST(Stage5ReviewTest, DeducesDecoratorParameters)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
add(_: TypeDeclInfo, x: T) -> Code[CodeKind.TypeMember] { return quote[CodeKind.TypeMember] { public var v: i32; }; }
@add(1) public struct X {}
public comptime const R: i32 = X(3).v;
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "R"), 3);
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
add(_: TypeDeclInfo, x: T) -> Code[CodeKind.TypeMember] { return quote[CodeKind.TypeMember] { public var v: i32; }; }
@add[i64](1) public struct X {}
public comptime const R: i32 = X(3).v;
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "R"), 3);
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type]
public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
add(_: TypeDeclInfo, x: T, y: i32 = 2, z: i32 = 3) -> Code[CodeKind.TypeMember] {
    const digits = cast[i32](x) * 100 + y * 10 + z;
    return quote[CodeKind.TypeMember] { public static comptime const R: i32 = $(digits); };
}
@add(z = 3, x = 1) public struct X {}
public comptime const R: i32 = X.R;
)ink");
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "R"), 123);
        }
    }

    // A generated wrapper resolves its own private helper in the instance and keeps it off the root scope.
    TEST(Stage5ReviewTest, PrivateHelpersShareBatchHygiene)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
impl(w: WrapFuncInfo) -> FuncWrap {
    return FuncWrap(body = quote[CodeKind.Stmt] { return helper(); }, topLevel = quote[CodeKind.Decl] { func helper() -> i32 { return 7; } });
}
template[N: usize]
public struct Box {
    comptime if (N > 0) ${ @impl public static func f() -> i32 { return 1; } }
}
public func run() -> i32 { return Box[1].f(); }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            const auto Root = Harness.Session->getSourceModule(*Mod)->rootScope();
            EXPECT_FALSE(Harness.Session->nameResolver().scope(Root).Symbols.contains(core::NamePool::instance().intern("helper")));
            ASSERT_EQ(Harness.Session->instanceOutputRegistry().committedPlans().size(), 1U);
            EXPECT_EQ(Harness.Session->instanceOutputRegistry().committedPlans().front()->Declarations.OrderedDecls.size(), 1U);
        }
    }

    // The validator of the earlier declaration must run before the next standalone block.
    TEST(Stage5ReviewTest, OrdersValidatorsAndBlocks)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct]
first(_: TypeInfo) -> void { compileWarning("first"); }
public decorator[target = MetaTarget.Struct, role = DecoratorRole.TopLevel]
emitBlock(_: TypeDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] { comptime { compileWarning("third"); } };
}
@first public struct X {}
@emitBlock public struct Y {}
comptime { compileWarning("second"); }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            const auto Log = Harness.dumpDiagnostics();
            ASSERT_NE(Log.find("second"), std::string::npos) << Log;
            EXPECT_LT(Log.find("first"), Log.find("second")) << Log;
            ASSERT_NE(Log.find("third"), std::string::npos) << Log;
            EXPECT_LT(Log.find("second"), Log.find("third")) << Log;
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 3U);
        }
    }

    // The host always precedes its member validators and blocks, regardless of unrelated module positions.
    TEST(Stage5ReviewTest, OrdersTemplateHostBeforeMembers)
    {
        for (const auto* Prefix : {"", "public struct Unrelated {}"})
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", std::string(Prefix) + R"ink(
template[T:type] @outer public struct Box { @inner public var x: T; comptime {compileWarning("checkBlock");} }
public decorator[target=MetaTarget.Struct] outer(_:TypeInfo) -> void {compileWarning("checkOuter");}
public decorator[target=MetaTarget.Field] inner(_:FieldInfo) -> void {compileWarning("checkInner");}
public func run(v:Box[i32]) -> i32 {return v.x;}
)ink");
            ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Log = Harness.dumpDiagnostics();
            ASSERT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 3U) << Log;
            EXPECT_LT(Log.find("checkOuter"), Log.find("checkInner")) << Log;
            EXPECT_LT(Log.find("checkInner"), Log.find("checkBlock")) << Log;
        }
    }

    // Only committed generic functions run their attached validation, once per concrete key.
    TEST(Stage5ReviewTest, ValidatesConcreteGenericFunctions)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.TopLevelFunc] note(_: FuncInfo) -> void { compileWarning("called"); }
template[T: type] @note public func id(x: T) -> T { return x; }
template[T: type] @note public func unused(x: T) -> T { return x; }
public func run(x: i32) -> i32 { return id(id(x)); }
public func run64(x: i64) -> i64 { return id(x); }
)ink");
        ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 2U) << Harness.dumpDiagnostics();
    }

    // An Augment decorator's definition-time base remains present on each concrete type.
    TEST(Stage5ReviewTest, PreservesAugmentedTemplateBases)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct, role = DecoratorRole.Augment]
addMarker(_: TypeDeclInfo, iface: type) -> TypeAugment {
    return TypeAugment(bases = quote[CodeKind.Base] { $(iface) }, members = quote[CodeKind.TypeMember] {}, topLevel = quote[CodeKind.Decl] {});
}
public interface IMarker {}
template[T: type] @addMarker(IMarker) public struct W { public var a: T; }
public func check(w: &const W[i32]) -> &const IMarker { return w; }
public func check64(w: &const W[i64]) -> &const IMarker { return w; }
)ink");
        ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Mix static and dynamic names without registering a binding or variant twice.
    TEST(Stage5ReviewTest, RegistersDynamicDeclarations)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public attribute[target = MetaTarget.Struct] $#("Tag")(v:i32);
#[Tag(1)] public struct $#("Box") {}
public interface $#("Marker") {}
public using $#("Q") = i32;
public enum E { case A, $#("B"), C, $#("D"); }
public func check(x: Box, y: Q, z: &const Marker) -> E { return E.B; }
)ink");
        ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        RealBuiltinSemaHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", "public struct $#(\"for\") {}"));
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_TRUE(Invalid.hasDiagnostic(core::DiagnosticKind::SemaDynamicIdentInvalid)) << Invalid.dumpDiagnostics();
    }

    // The template view includes direct nondependent products but excludes control declarations.
    TEST(Stage5ReviewTest, SeesNondependentTemplateMembers)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct, role = DecoratorRole.Member]
check(ty: TypeDeclInfo) -> Code[CodeKind.TypeMember] {
    if (ty.fields.len() != 2) { compileError("wrong template view"); }
    return quote[CodeKind.TypeMember] {};
}
comptime func mk() -> Code[CodeKind.TypeMember] {return quote[CodeKind.TypeMember] { public var x:i32; };}
template[T: type] @check public struct W {
    $(mk());
    comptime if (true) ${ public var middle:T; }
    public var $#("last"):i32;
}
public func read(w: W[i32]) -> i32 { return w.x + w.middle + w.last; }
)ink");
        ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Evaluate independent arguments once and report their errors even if the template stays unused.
    TEST(Stage5ReviewTest, DefersOnlyDependentCustomAttributeArguments)
    {
        for (const auto* Use : {"", "public func use(a:S[i32], b:S[i64])->void {}"})
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", std::string(R"ink(
public attribute[target = MetaTarget.Struct] Mark(a:i32,b:type);
comptime func probe() -> i32 { compileWarning("tested"); return 1; }
template[T: type] #[Mark(probe(), T)] public struct S { public var x: T; }
)ink") + Use);
            ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 1U) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness DependentRecord;
            ASSERT_TRUE(DependentRecord.addSourceModule("app", R"ink(
template[U:type] public attribute[target = MetaTarget.Struct] Mark(a:i32,b:U);
comptime func probe() -> i32 { compileWarning("tested"); return 1; }
template[T:type] #[Mark[T](b = 1, a = probe())] public struct S { public var x:T; }
public func use(a:S[i32], b:S[i64])->void {}
)ink"));
            ASSERT_TRUE(DependentRecord.compile().Succeeded) << DependentRecord.dumpDiagnostics();
            EXPECT_EQ(DependentRecord.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 1U) << DependentRecord.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness InferredRecord;
            ASSERT_TRUE(InferredRecord.addSourceModule("app", R"ink(
template[U:type] public attribute[target = MetaTarget.Struct] Mark(a:i32,b:U);
comptime func probe() -> i32 { compileWarning("tested"); return 1; }
template[N:i32] #[Mark(probe(), N)] public struct S { public var x:i32; }
public func use(a:S[1], b:S[2])->void {}
)ink"));
            ASSERT_TRUE(InferredRecord.compile().Succeeded) << InferredRecord.dumpDiagnostics();
            EXPECT_EQ(InferredRecord.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 1U) << InferredRecord.dumpDiagnostics();
        }
        RealBuiltinSemaHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", R"ink(
public attribute[target = MetaTarget.Struct] Mark(a:i32,b:type);
comptime func probe() -> i32 { compileError("tested"); return 1; }
template[T: type] #[Mark(probe(), T)] public struct S { public var x: T; }
)ink"));
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_TRUE(Invalid.hasDiagnostic(core::DiagnosticKind::SemaUserCompileError)) << Invalid.dumpDiagnostics();
    }

    // A nondependent Param splice binds names before phase one and runs only once across concrete calls.
    TEST(Stage5ReviewTest, ReusesNondependentSignatureSegments)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
comptime func mkParam() -> Code[CodeKind.Param] {
    compileWarning("generated");
    return quote[CodeKind.Param] { a: i32 };
}
template[T: type]
public comptime func first($(mkParam()), b:T) -> i32 { return a; }
public comptime const R: i32 = first(7, true) + first(1, 10);
)ink");
        ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUserCompileWarning), 1U) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "R"), 8);
    }

    // A local function is registered at its declaration and may wrap its original body.
    TEST(Stage5ReviewTest, WrapsBlockLocalFunctions)
    {
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
func run() -> i32 { func localrun() -> i32 { return 1; } return localrun(); }
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        }
        {
            RealBuiltinSemaHarness Harness;
            const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.FuncBody, role = DecoratorRole.Wrap]
inc(w: WrapFuncInfo) -> Code[CodeKind.Stmt] { return quote[CodeKind.Stmt] { return $(w.originalCall) + 1; }; }
public comptime func go() -> i32 {
    @inc func run() -> i32 { return 1; }
    return run();
}
public comptime const R: i32 = go();
)ink");
            ASSERT_TRUE(Mod);
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_EQ(readComptimeI32(Harness, *Mod, "R"), 2);
        }
    }

    // Where reflection stores the ellipsis separately from the expression slot and replays the pack per element.
    TEST(Stage5ReviewTest, PreservesWherePackOnReflection)
    {
        RealBuiltinSemaHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public decorator[target = MetaTarget.Struct, role = DecoratorRole.TopLevel]
copyWhere(info: TypeDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        template[Ts: type...] where ($(info.whereClause)...)
        public struct Copied { public var value: i32; }
    };
}
template[Ts: type...] where ((Ts == i32)...)
@copyWhere public struct Example {}
public comptime const V: i32 = Copied[i32, i32](7).value;
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(readComptimeI32(Harness, *Mod, "V"), 7);
        EXPECT_TRUE(std::ranges::any_of(Harness.Session->codeFragments(), [](const CodeFragmentRecord* Fragment)
                                        {
                                            return Fragment && Fragment->IsWherePackExpansion && Fragment->WherePackSource.valid() && Fragment->WherePackTokenOrdinal != frontend::tokenizer::Token::InvalidPrePruneOrdinal;
                                        }));
    }
} // namespace ink::sema::test
