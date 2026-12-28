#include "sema_test_helpers.h"
#include "stage5_sema_helpers.h"

#include "ink/hir/layout.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/types/symbol_mangler.h"

#include <algorithm>
#include <string>
#include <unordered_set>

namespace ink::sema::test
{
    namespace
    {
        void expectInteger(const SemaTestHarness& Harness, ModuleId Module, std::string_view Name, std::int64_t Expected)
        {
            SCOPED_TRACE(Name);
            const auto Def = Harness.findDecl(Module, Name);
            ASSERT_TRUE(Def);
            const auto Value = Harness.Session->findComptimeConstVal(*Def, nullptr);
            ASSERT_TRUE(Value);
            EXPECT_EQ(Harness.Session->constValPool().get(*Value).intValue().tryGetInt64(), Expected);
        }
    } // namespace

    // A01: the module queried for disambiguation is not the target of a relative child import.
    TEST(Stage3ReviewTest, ImportOwnChild)
    {
        SemaTestHarness Harness;
        const auto Parent = Harness.addSourceModule("app", "from . import child; public func call() -> i32 { return child.f(); }", "app", "mod.ink");
        ASSERT_TRUE(Parent);
        ASSERT_TRUE(Harness.addSourceModule("app.child", "public func f() -> i32 { return 3; }"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();

        SemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", "from . import f as other; public func f() -> i32 { return 3; }", "app", "mod.ink"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaSelfModuleImport)) << Bad.dumpDiagnostics();
    }

    // A11: allocator storage is a top-level variable but each concrete bridge method belongs to the host instance.
    TEST(Stage3ReviewTest, InstantiateAllocatorMethods)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
template[T: type] struct A {
    public var x: T;
    public func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; }
    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {}
}
#[globalAllocator] const allocator: A[i32] = A[i32](x = 0);
)ink"));
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        const auto Alloc = Out.Reachability->globalAllocator();
        ASSERT_TRUE(Alloc);
        EXPECT_EQ(Alloc->InstanceKey, nullptr);
        const auto* Var = Harness.Session->findVarDetail(Alloc->DeclDef);
        ASSERT_NE(Var, nullptr);
        const auto* Host = Harness.Session->typeTable().get(Var->Type).InstanceKey;
        ASSERT_NE(Host, nullptr);
        for (const auto& Method : {Alloc->AllocMethod, Alloc->FreeMethod})
        {
            EXPECT_EQ(Method.InstanceKey, Host);
            EXPECT_NE(Out.Reachability->findBody({Method.MethodDef, Host}), nullptr);
        }
    }

    // A12/A14: nontrivial inline captures and larger heap captures both call through their real environment.
    TEST(Stage3ReviewTest, ErasedClosureStorage)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Tiny { public var x: i32; func __deinit__(&self) -> void {} }
struct Big { public var x: i64; public var y: i64; }
func small() -> i32 {
    const f: func() -> i32 = lambda[s = Tiny(x = 4)]() -> i32 => s.x;
    return f() + f();
}
func large() -> i64 {
    const f: func() -> i64 = lambda[s = Big(x = 1, y = 2)]() -> i64 => s.x + s.y;
    return f() + f();
}
comptime const a: i32 = small();
comptime const b: i64 = large();
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectInteger(Harness, *Mod, "a", 8);
        expectInteger(Harness, *Mod, "b", 6);
        bool Inline = false;
        bool Heap = false;
        for (std::uint32_t I = 0; I < Harness.Session->typeTable().typeCount(); ++I)
        {
            const auto Mode = Harness.Session->layoutTable().closureStorageMode(hir::TypeId{I});
            Inline |= Mode == hir::ClosureStorageMode::Inline;
            Heap |= Mode == hir::ClosureStorageMode::Heap;
        }
        EXPECT_TRUE(Inline && Heap);
    }

    // A13: a three-cycle is distinct from its inverse for calls, aggregate fields and explicit constructors.
    TEST(Stage3ReviewTest, ComptimeArgumentPermutation)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func digits(a: i32, b: i32, c: i32) -> i32 { return a * 100 + b * 10 + c; }
struct Record { public var a: i32; public var b: i32; public var c: i32; }
struct User {
    public var n: i32;
    public func __construct__(&self, a: i32, b: i32, c: i32) -> void { self.n = digits(a, b, c); }
}
func aggregate() -> i32 {
    const r = Record(c = 3, a = 1, b = 2);
    return digits(r.a, r.b, r.c);
}
comptime const call: i32 = digits(c = 3, a = 1, b = 2);
comptime const record: i32 = aggregate();
comptime const constructed: i32 = User(b = 2, c = 3, a = 1).n;
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        for (const auto* Name : {"call", "record", "constructed"})
        {
            expectInteger(Harness, *Mod, Name, 123);
        }
    }

    // A17: a global can be the first and only request to lower a function which produces a closure.
    TEST(Stage3ReviewTest, ClosureFromGlobal)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type] func identity(x: T) -> i32 {
    const g = lambda() -> i32 => 5;
    return g();
}
public const global: i32 = identity(true);
)ink");
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        const auto Closures = Harness.Session->closureBodiesInModule(*Mod);
        ASSERT_EQ(Closures.size(), 1U);
        const auto* Body = Closures.front();
        ASSERT_EQ(Out.HirModules.size(), 1U);
        EXPECT_EQ(std::ranges::count(Out.HirModules.front()->functions(), Body), 1);
        EXPECT_EQ(Out.Reachability->findBody({Body->OwnerDef, Body->InstanceKey}), Body);
    }

    // A03: both a generic implementation and a generic requirement carry their owning instance into dispatch.
    TEST(Stage3ReviewTest, GenericInterfaceDispatch)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
template[T: type] interface I { func f(&const self) -> T; }
template[T: type] struct S : I[T] {
    public var x: T;
    public func f(&const self) -> T { return self.x; }
}
func use(x: &const I[i32]) -> i32 { return x.f(); }
func probe() -> i32 { const s = S[i32](x = 7); return use(s); }
comptime const result: i32 = probe();
public func run() -> i32 { return probe(); }
)ink");
        ASSERT_TRUE(Mod);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        expectInteger(Harness, *Mod, "result", 7);
        const auto& Types = Harness.Session->typeTable();
        bool Found = false;
        for (std::uint32_t I = 0; I < Types.typeCount(); ++I)
        {
            const auto* Hier = Harness.Session->findNominalHierarchy(hir::TypeId{I});
            if (!Hier || Hier->AllInterfaces.empty())
            {
                continue;
            }
            for (const auto& [Interface, Slots] : Hier->InterfaceBindings)
            {
                for (const auto& Slot : Slots)
                {
                    const auto Req = Slot.Requirement.method(Types);
                    ASSERT_NE(Req.InstanceKey, nullptr);
                    ASSERT_NE(Slot.BoundImpl.InstanceKey, nullptr);
                    EXPECT_NE(Harness.Session->findFunctionDetail(Req.MethodDef, Req.InstanceKey), nullptr);
                    EXPECT_NE(Out.Reachability->findBody({Slot.BoundImpl.MethodDef, Slot.BoundImpl.InstanceKey}), nullptr);
                    Found = true;
                }
            }
        }
        EXPECT_TRUE(Found);
    }

    // A04: an inherited ordinary method must meet every interface return-type constraint.
    TEST(Stage3ReviewTest, CheckInheritedSignature)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
interface I { func f(&const self) -> i32; }
class B { public func f(&const self) -> i64 { return 9; } }
class D : B, I {}
)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaOverrideReturnNotCovariant)) << Harness.dumpDiagnostics();
    }

    // A05/A25: sibling redeclarations of a common requirement share one target while unrelated names keep distinct slots.
    TEST(Stage3ReviewTest, SharedInterfaceRequirement)
    {
        const std::string Prelude = R"ink(
interface I { func f(&const self) -> i32; }
interface A : I { func f(&const self) -> i32; }
interface B : I { func f(&const self) -> i32; }
interface C { func g(&const self) -> i32 { return 4; } }
struct S : B, C, A {
    func A.f(&const self) -> i32 { return 1; }
)ink";
        SemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", Prelude + "func B.f(&const self) -> i32 { return 2; } }"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaDuplicateExplicitIfaceImpl)) << Bad.dumpDiagnostics();
        SemaTestHarness Good;
        const auto Mod = Good.addSourceModule("app", Prelude + "}");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Good.compile().Succeeded) << Good.dumpDiagnostics();
        const auto Def = Good.findDecl(*Mod, "S");
        ASSERT_TRUE(Def);
        const auto Type = Good.Session->typeTable().findNominal(*Def);
        ASSERT_TRUE(Type);
        const auto* Hier = Good.Session->findNominalHierarchy(*Type);
        ASSERT_NE(Hier, nullptr);
        ASSERT_EQ(Hier->InterfaceBindings.size(), 4U);
        hir::ResolvedMethodRef Target;
        std::size_t Matched = 0;
        for (const auto& [Interface, Slots] : Hier->InterfaceBindings)
        {
            for (const auto& Slot : Slots)
            {
                if (Slot.IsExplicitImpl)
                {
                    if (!Target.valid())
                    {
                        Target = Slot.BoundImpl;
                    }
                    EXPECT_EQ(Target, Slot.BoundImpl);
                    ++Matched;
                }
            }
        }
        EXPECT_EQ(Matched, 5U);
    }

    // A06: explicitly targeting an interface does not exempt a replacement from the override requirement.
    TEST(Stage3ReviewTest, ExplicitOverride)
    {
        const std::string Prelude = "interface I { func f(&const self) -> i32 { return 1; } } struct S : I { ";
        const std::string Method = "func I.f(&const self) -> i32 { return 2; } }";
        BuiltinSemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", Prelude + Method));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaMissingOverrideAttr)) << Bad.dumpDiagnostics();
        BuiltinSemaTestHarness Good;
        ASSERT_TRUE(Good.addSourceModule("app", Prelude + "#[override] " + Method));
        EXPECT_TRUE(Good.compile().Succeeded) << Good.dumpDiagnostics();
    }

    // A07: distinguish receivers and compare a static candidate with the instance receiver as its first argument.
    TEST(Stage3ReviewTest, InheritedOverloads)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
class B {
    public func f(&const self) -> i32 { return 1; }
    public static func g() -> i32 { return 2; }
}
class D : B {
    public func f(&self) -> i32 { return 3; }
    public func g(&self, x: i32) -> i32 { return x; }
}
func use(v: &D) -> i32 { return v.f() + v.g(4); }
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();

        SemaTestHarness Conflict;
        ASSERT_TRUE(Conflict.addSourceModule("app", R"ink(
class B { public func f(&const self) -> i32 { return 1; } }
class D : B { public static func f(v: &const B) -> i32 { return 2; } }
)ink"));
        EXPECT_FALSE(Conflict.compile().Succeeded);
        EXPECT_TRUE(Conflict.hasDiagnostic(core::DiagnosticKind::SemaBaseMemberSignatureConflict)) << Conflict.dumpDiagnostics();
    }

    // A23/A24: the override and the original default can come from distinct generic hosts.
    TEST(Stage3ReviewTest, GenericVirtualDefaults)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
template[T: type] class B {
    #[virtual] public func f(&const self, x: i32 = 3) -> i32 { return x; }
}
class D : B[i32] {
    #[override] public func f(&const self, x: i32) -> i32 { return x; }
}
template[T: type] class E : B[T] {
    #[override] public func f(&const self, x: i32) -> i32 { return x; }
}
func invoke(x: &const D, y: &const E[i32]) -> i32 { return x.f() + y.f(); }
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // A18/A19: every committed startup action resolves to one emitted entry and never to the ordinary module list.
    TEST(Stage3ReviewTest, InstanceStartupRoots)
    {
        RealBuiltinSemaHarness Harness;
        const auto App = Harness.addSourceModule("app", R"ink(
func fetch() -> i32 { return 7; }
public decorator[target = MetaTarget.MemberFunc, role = DecoratorRole.TopLevel]
registerHook(_: FuncDeclInfo) -> Code[CodeKind.Decl] {
    return quote[CodeKind.Decl] {
        var __dyn: i32 = fetch();
        #[init]
        func __inst_reg() -> void {}
    };
}
template[N: usize]
public struct Reg {
    comptime if (N > 0) ${
        @registerHook
        public static func ping() -> i32 { return cast[i32](N); }
    }
}
public func useAll() -> i32 { return Reg[2].ping() + Reg[1].ping() + Reg[2].ping(); }
)ink");
        ASSERT_TRUE(App);
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_EQ(Out.InstanceStartupPlans.size(), 2U);
        EXPECT_LT(Out.InstanceStartupPlans[0].HostPathBytes, Out.InstanceStartupPlans[1].HostPathBytes);
        for (const auto& Module : Out.HirModules)
        {
            if (Module->moduleId() == App->Index)
            {
                EXPECT_TRUE(Module->dynamicInitEntries().empty());
                EXPECT_TRUE(Module->initHooks().empty());
            }
        }
        const auto& Mangler = Harness.Driver->mangler();
        for (const auto& Plan : Out.InstanceStartupPlans)
        {
            ASSERT_EQ(Plan.Actions.size(), 2U);
            EXPECT_FALSE(Plan.Actions[0].Priority);
            EXPECT_TRUE(Plan.Actions[1].Priority);
            std::uint32_t Ordinal = 0;
            for (const auto& Action : Plan.Actions)
            {
                EXPECT_EQ(Action.ExpandedOrder, Ordinal++);
                const auto* Header = Harness.Session->findLoadedDeclHeader(Action.TargetDecl);
                ASSERT_NE(Header, nullptr);
                const auto* Host = Header->Origin.HostInstanceKey;
                ASSERT_NE(Host, nullptr);
                const auto Tag = Action.Priority ? hir::SynthLifecycleTag::None : hir::SynthLifecycleTag::DynamicGlobalInit;
                EXPECT_EQ(Action.MangledActionSymbol, Mangler.mangleFunction(Action.TargetDecl, Host, 0U, Tag));
                EXPECT_NE(Out.Reachability->findBody({Action.TargetDecl, Host, 0U, Tag}), nullptr);
                EXPECT_EQ(std::ranges::count_if(Out.Reachability->symbolPlans(), [&](const auto& Symbol)
                                                {
                                                    return Symbol.Def == Action.TargetDecl && Symbol.InstanceKey == Host && Symbol.SynthTag == Tag && Symbol.EmitRuntimeMachineCode;
                                                }),
                          1);
            }
        }
    }

    // A02: declaration-side type references participate in visibility checks, substitutions and bodies do not.
    TEST(Stage3ReviewTest, PublicTemplateSignatures)
    {
        for (const auto* Signature : {
                 "template[T: type] public func leak(p: *Secret, v: T) -> void {}",
                 "template[T: type] where (T != Secret) public func leak(x: T) -> void {}",
                 "template[T: type] public struct Leak { public var member: *Secret; }",
                 "template[T: type] public struct Leak { public var member: Secret; } func use(a: Leak[i32], b: Leak[bool]) -> void {}",
                 "using Alias = Secret; template[T: type] public func leak(p: Alias, v: T) -> void {}",
                 "template[B: bool] public struct Obj { comptime if (B) ${ public var secret: Secret; } } public func use(v: Obj[true]) -> void {}",
                 "template[T: type] public struct Box { public var v: T; } public func use(v: Box[Secret]) -> void {}",
             })
        {
            SCOPED_TRACE(Signature);
            SemaTestHarness Bad;
            ASSERT_TRUE(Bad.addSourceModule("app", std::string("struct Secret {} ") + Signature));
            EXPECT_FALSE(Bad.compile().Succeeded);
            EXPECT_EQ(Bad.countDiagnostic(core::DiagnosticKind::SemaPrivateTypeInPublicSignature), 1U) << Bad.dumpDiagnostics();
        }

        SemaTestHarness Good;
        ASSERT_TRUE(Good.addSourceModule("app", R"ink(
struct Secret {}
template[T: type] public func identity(x: T) -> T { const y = Secret(); return x; }
template[B: bool] public struct Obj { comptime if (B) ${ public var secret: Secret; } }
public func run(v: Obj[false]) -> void { const z = identity(Secret()); }
)ink"));
        EXPECT_TRUE(Good.compile().Succeeded) << Good.dumpDiagnostics();
    }

    // A08: the closure owns its captured pack after expansion even when the pack is empty.
    TEST(Stage3ReviewTest, CapturePacks)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
template[Ts: type...] func readArgs(args: Ts...) -> i64 {
    const g = lambda[args...]() -> i64 => 1;
    return g();
}
template[Ts: type...] func first(args: Ts...) -> i64 {
    const g = lambda[args...]() -> i64 => args...[0];
    return g();
}
template[Ts: type...] func forwardFirst(forward args: Ts...) -> i64 {
    const g = lambda[xs = forward(args)...]() -> i64 => first(xs...);
    return g();
}
template[Ts: type...] func borrow(args: Ts...) -> i64 {
    const read = lambda[&const args...]() -> i64 => args...[0];
    const write = lambda[&args...]() -> i64 { args...[0] = 9; return args...[0]; };
    return write() + read();
}
comptime const result: i64 = readArgs() + readArgs(true) + first(5, false) + forwardFirst(10, true);
comptime const refResult: i64 = borrow(4, true);
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectInteger(Harness, *Mod, "result", 17);
        expectInteger(Harness, *Mod, "refResult", 18);
    }

    // A09: defaults read the selected closure object's field and cannot accidentally bind the caller's local.
    TEST(Stage3ReviewTest, CapturedDefault)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func run() -> i64 {
    const x: i64 = 3;
    const g = lambda[x = 7](a: i64 = x) -> i64 => a;
    var y: i64 = 4;
    const h = lambda[&const y](a: i64 = y) -> i64 => a;
    y = 5;
    return g() * 100 + g(x) * 10 + h();
}
comptime const result: i64 = run();
comptime const immediate: i64 = (lambda[x = 8](a: i64 = x) -> i64 => a)();
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectInteger(Harness, *Mod, "result", 735);
        expectInteger(Harness, *Mod, "immediate", 8);
    }

    // A10: ordinary members and extension fallbacks at the root remain visible beyond 256 base edges.
    TEST(Stage3ReviewTest, DeepMemberLookup)
    {
        SemaTestHarness Harness;
        std::string Source = "class C0 { public func f(&const self) -> i32 { return 3; } }\n";
        for (int I = 1; I <= 256; ++I)
        {
            Source += "class C" + std::to_string(I) + " : C" + std::to_string(I - 1) + " {}\n";
        }
        Source += "extend C0 { public func g(&const self) -> i32 { return 4; } }\n";
        Source += "func use(x: &const C256) -> i32 { return x.f() + x.g(); }\n";
        ASSERT_TRUE(Harness.addSourceModule("app", Source));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // A15: an explicit comptime closure borrows the original slot while the sibling value capture takes a snapshot.
    TEST(Stage3ReviewTest, ComptimeReferenceCapture)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func run() -> i32 {
    comptime var x: i32 = 1;
    comptime const g = comptime lambda[&const x]() -> i32 => x;
    comptime const h = comptime lambda[x]() -> i32 => x;
    comptime { x = 2; }
    return comptime(g() * 10 + h());
}
comptime const result: i32 = run();
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectInteger(Harness, *Mod, "result", 21);

        SemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", R"ink(
func run() -> i32 {
    comptime var x: i32 = 1;
    comptime const g = comptime lambda[&x]() -> i32 => x;
    return comptime(g());
}
)ink"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaLambdaCaptureInvalid)) << Bad.dumpDiagnostics();
    }

    // A16: a type-valued field makes even an unannotated closure a compile-time-only value.
    TEST(Stage3ReviewTest, InferredComptimeClosure)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func run() -> i32 {
    comptime const g = lambda[t = i32]() -> i32 => 1;
    return comptime(g());
}
comptime const result: i32 = run();
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectInteger(Harness, *Mod, "result", 1);
    }

    // A20: checking the declaration catches writable defaults even if the argument is always passed.
    TEST(Stage3ReviewTest, MutableReferenceDefault)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public func run() -> i32 {
    var v: i32 = 2;
    const g = lambda(x: &i32 = 1) -> i32 => x;
    return g(v);
}
)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMutRefParamDefaultForbidden)) << Harness.dumpDiagnostics();
    }

    // A26: static non-method and instance method lookup observe the same active extension at a generic definition site.
    TEST(Stage3ReviewTest, ExtensionLayers)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.base", "public struct S { public var x: i32; }"));
        ASSERT_TRUE(Harness.addSourceModule("app.lib", R"ink(
from app.base import S;
extend S {
    public static comptime const Bonus: i32 = 3;
    public func get(&const self) -> i32 { return self.x; }
}
template[T: type] public func pick(v: T) -> i32 { return v.get() + T.Bonus; }
)ink"));
        ASSERT_TRUE(Harness.addSourceModule("app.main", R"ink(
from app.base import S;
from app.lib import pick;
public func run() -> i32 { return pick(S(x = 4)); }
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // A27/A28: the captured initializer inherits outer lints, and parameter expansion cannot check it twice.
    TEST(Stage3ReviewTest, CaptureLintBoundary)
    {
        RealBuiltinSemaHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[deprecated] func old() -> i32 { return 7; }
comptime func mkParam() -> Code[CodeKind.Param] { return quote[CodeKind.Param] { a: i32 }; }
public func run() -> i32 {
    const g = #[allow(deprecated)] lambda[x = old()]($(mkParam())) -> i32 => old();
    return g(3);
}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U) << Harness.dumpDiagnostics();
    }

    // SCC final rebinding diagnoses the first genuinely conflicting import even when an external import won initially.
    TEST(Stage3ReviewTest, RebindExternalImportsAfterExpansion)
    {
        for (const auto* Imports : {"from app.a import x; from app.b import x;", "from app.b import x; from app.a import x;"})
        {
            for (const auto* Expansion : {"", "comptime if (true) ${ public const z: i32 = 3; }"})
            {
                SemaTestHarness Harness;
                ASSERT_TRUE(Harness.addSourceModule("app", std::string(Imports) + Expansion + "public func r()->i32{return x;}", "app", "mod.ink"));
                ASSERT_TRUE(Harness.addSourceModule("app.a", "import app; public const x:i32=1;"));
                ASSERT_TRUE(Harness.addSourceModule("app.b", "public const x:i32=2;"));
                EXPECT_FALSE(Harness.compile().Succeeded);
                EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDuplicateDeclaration), 1U) << Harness.dumpDiagnostics();
            }
        }
    }

    // Qualified calls rank static and instance candidates together and exhaust primary methods before extends.
    TEST(Stage3ReviewTest, QualifiedMixedReceiverLayers)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct S {
    public static func f(s:&const S,x:i32)->i32{return 3;}
    public func f(&const self,x:bool)->i32{return 2;}
}
extend S {public func f(&const self,x:i64)->i32{return 4;}}
func run()->i32{const s=S();return S.f(s,1)+S.f(s,true);}
comptime const result:i32=run();
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectInteger(Harness, *Mod, "result", 5);
    }

    // A private base field from another module is a distinct slot from the visible derived field.
    TEST(Stage3ReviewTest, HiddenBaseFieldKeepsDistinctStorage)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
import app.sub;
public class B{private var x:i32=1;}
func read(d:&const app.sub.D)->i32{return d.x;}
func run()->i32{const d=app.sub.D();return read(d);}
comptime const result:i32=run();
)ink",
                                                 "app", "mod.ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.addSourceModule("app.sub", "import app; public class D:app.B{public var x:i32=2;}"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectInteger(Harness, *Mod, "result", 2);
    }

    // Super lookup keeps generic host keys, instance overloads and base extensions, but rejects extension bodies.
    TEST(Stage3ReviewTest, PrimarySuperLookup)
    {
        RealBuiltinSemaHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
template[T:type] class B {
    public static func f()->i32{return 0;}
    public func f(&const self,x:T)->T{return x;}
}
extend B[i32] { public func h(&const self)->i32{return 2;} }
#[final] class D:B[i32]{public func g(self)->i32{return super.f(1)+super.h();}}
public func run()->i32{return D().g();}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        SemaTestHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", "class B{public func f(&const self)->i32{return 2;}} class D:B{} extend D{public func g(&const self)->i32{return super.f();}}"));
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_TRUE(Invalid.hasDiagnostic(core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse)) << Invalid.dumpDiagnostics();
    }

    // Capture names are resolved in the surrounding context, including init-capture declarations.
    TEST(Stage3ReviewTest, DynamicCaptureNames)
    {
        RealBuiltinSemaHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public func run(x:i32)->i32 {
    const f=lambda[$#("x"),$#("y")=x]()->i32=>x+y;
    return f();
}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Named IIFE inference follows the argument binding, while a function-valued result contextualizes the body.
    TEST(Stage3ReviewTest, ImmediateCallArgumentBinding)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public func run(a:i32,b:bool)->i32{return (lambda(x,y)=>if(y) x else 0)(y=b,x=a);}
public func wrap()->i32 {const f:func_ptr(i32)->i32=(lambda() => identity)();return f(8);}
func identity(x:i32)->i32{return x;}
template[Ts:type...] func invoke(xs:Ts...)->i32{
    const f:func_ptr(i32,i32)->i32=lambda(a:i32,b:i32)->i32=>a+b;
    return f(xs...)+(lambda(a:i32,b:i32)->i32=>a+b)(xs...);
}
public func runPack()->i32{return invoke[i32,i32](1,2);}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // A nonviable canonical slice method falls through to a visible slice extension.
    TEST(Stage3ReviewTest, SliceCanonicalMethodFallback)
    {
        RealBuiltinSemaHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "extend slice[i32]{public func len(&const self,x:i32)->i32{return 4;}} public func run(s:&const slice[i32])->i32{return s.len(1);}"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Generic member alias substitution must not bypass access control.
    TEST(Stage3ReviewTest, GenericPrivateAliasAccess)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "import app.sub; public func run(x:app.sub.S[i32].E)->i32{return x;}", "app", "mod.ink"));
        ASSERT_TRUE(Harness.addSourceModule("app.sub", "template[T:type] public struct S{private using E=T;}"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaPrivateAccessViolation)) << Harness.dumpDiagnostics();
    }

    // Inherited names and adopted defaults share ordinary member space, explicit implementations stay separate.
    TEST(Stage3ReviewTest, MemberConflictsAfterInheritanceAndAdoption)
    {
        for (const auto* Source : {
                 "class B{public var x:i32;} class D:B{public var x:i32;}",
                 "class B{public var x:i32;} class D:B{public func x(&const self)->i32{return 5;}}",
                 "class B{public using x=i32;} class D:B{public var x:i32;}",
                 "interface I{func tag(&const self)->i32{return 1;}} struct S:I{public var tag:i32;}",
                 "interface I{func tag(&const self)->i32{return 1;}} struct S:I{private func tag(&const self)->i32{return 3;}}"})
        {
            SCOPED_TRACE(Source);
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaDuplicateDeclaration)) << Harness.dumpDiagnostics();
        }
    }

    // A redeclaration joining two inherited interface families cannot pick one of two different implementations.
    TEST(Stage3ReviewTest, InheritedExplicitBindingsUnify)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
interface I {func f(&self)->i32;}
interface J {func f(&self)->i32;}
interface K:I,J {func f(&self)->i32;}
class B:I,J {func I.f(&self)->i32{return 1;} func J.f(&self)->i32{return 2;}}
class D:B,K {}
)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaDuplicateExplicitIfaceImpl)) << Harness.dumpDiagnostics();
    }

    // A more specific abstract declaration hides the original default from subsequent override checks.
    TEST(Stage3ReviewTest, ReabstractedInterfaceDefault)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
interface I {func f(&self)->i32{return 1;}}
interface J:I {func f(&self)->i32;}
interface K:J {func f(&self)->i32{return 2;}}
struct A:K {}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Fold equal interfaces introduced by different substitutions but keep true direct duplicates diagnostic.
    TEST(Stage3ReviewTest, SubstitutedInterfaceDuplicates)
    {
        for (const auto* Kind : {"struct", "interface"})
        {
            const auto Prefix = std::string("template[T:type] interface I{} template[A:type,B:type] ") + Kind + " S:";
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Prefix + "I[A],I[B]{} func use(s:&const S[i32,i32])->void{}"));
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            SemaTestHarness Invalid;
            ASSERT_TRUE(Invalid.addSourceModule("app", Prefix + "I[A],I[A]{} func use(s:&const S[i32,i32])->void{}"));
            EXPECT_FALSE(Invalid.compile().Succeeded);
            EXPECT_TRUE(Invalid.hasDiagnostic(core::DiagnosticKind::SemaDuplicateDirectInterface)) << Invalid.dumpDiagnostics();
        }
    }

    // Concrete generic instances must honor final bases and computed comptime-only storage flags.
    TEST(Stage3ReviewTest, GenericBaseEligibility)
    {
        RealBuiltinSemaHarness Final;
        ASSERT_TRUE(Final.addSourceModule("app", "#[final] class B{} template[T:type] class D:T{} func f(s:&const D[B])->void{}"));
        EXPECT_FALSE(Final.compile().Succeeded);
        EXPECT_TRUE(Final.hasDiagnostic(core::DiagnosticKind::SemaInheritFinalClass)) << Final.dumpDiagnostics();
        SemaTestHarness Ct;
        ASSERT_TRUE(Ct.addSourceModule("app", "interface I{} template[T:type] struct S:I {var x:T;} comptime func f(s:S[type])->void{}"));
        EXPECT_FALSE(Ct.compile().Succeeded);
        EXPECT_TRUE(Ct.hasDiagnostic(core::DiagnosticKind::SemaComptimeOnlyInterfaceImpl)) << Ct.dumpDiagnostics();
    }

    // Address uses in later SCCs or instantiated static fields produce one frozen copy per requested identity.
    TEST(Stage3ReviewTest, FrozenCopiesAtPackageSeal)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
import app.sub;
template[T:type] struct G{public static comptime const v:i32=7;}
public func a()->*const i32{return &app.sub.v;}
public func b()->*const i32{return &G[i32].v;}
public func c()->*const i32{return &G[i64].v;}
public func d()->*const i32{return &G[i32].v;}
public func e()->i32{return G[bool].v;}
)ink",
                                            "app", "mod.ink"));
        ASSERT_TRUE(Harness.addSourceModule("app.sub", "public comptime const v:i32=7;"));
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        std::unordered_set<const hir::MonomorphKey*> Hosts;
        for (const auto& Mod : Out.HirModules)
        {
            for (const auto& Global : Mod->globals())
            {
                EXPECT_TRUE(Global.IsConst && !Global.NeedsExitDestructor && Global.MaterializedInit.valid());
                EXPECT_TRUE(Hosts.insert(Global.HostInstanceKey).second);
            }
        }
        EXPECT_TRUE(Hosts.contains(nullptr));
        EXPECT_EQ(Hosts.size(), 3U);
    }

    // A public concrete library type retains its methods, static storage and lifecycle without any local calls.
    TEST(Stage3ReviewTest, ConcreteLibraryRoots)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func initialize()->i32{return 9;}
public struct S {
    public var x:i32=initialize();
    public static var n:i32=42;
    public func get(&const self)->i32{return self.x;}
    public static func stat()->i32{return 3;}
    private func unused(&const self)->void{}
    func __deinit__(&self)->void{}
}
)ink"));
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        std::unordered_set<std::string> Names;
        for (const auto& Plan : Out.Reachability->symbolPlans())
        {
            const auto* Header = Harness.Session->findLoadedDeclHeader(Plan.Def);
            ASSERT_TRUE(Header);
            if (Plan.EmitRuntimeMachineCode && Plan.Linkage == MachineLinkageKind::ExternalStrong)
            {
                Names.emplace(core::NamePool::instance().text(Header->Name));
            }
        }
        for (const auto* Name : {"initialize", "n", "get", "stat", "__deinit__"})
        {
            EXPECT_TRUE(Names.contains(Name)) << Name;
        }
        EXPECT_FALSE(Names.contains("unused"));
    }

    // Uninstantiated public templates retain direct, transitive and deferred helpers without changing source visibility.
    TEST(Stage3ReviewTest, RetainPrivateTemplateDependencies)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func leaf()->i32{return 3;}
func direct()->i32{return leaf();}
func later()->i32{return 4;}
func unused()->i32{return 0;}
template[T:type] func inner(x:T)->i32{return direct();}
template[T:type] public func outer(x:T)->i32{return inner[T](x);}
template[B:bool] public func conditional()->i32{comptime if(B){return later();} else {return 5;}}
)ink"));
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        std::unordered_set<std::string> Names;
        for (const auto& Plan : Out.Reachability->symbolPlans())
        {
            const auto* Header = Harness.Session->findLoadedDeclHeader(Plan.Def);
            ASSERT_TRUE(Header);
            if (Plan.EmitRuntimeMachineCode && Plan.ExportInInkMetaEvalBody && Plan.Linkage == MachineLinkageKind::ExternalStrong)
            {
                EXPECT_NE(Header->Visibility, frontend::ast::VisibilityKind::Public);
                Names.emplace(core::NamePool::instance().text(Header->Name));
            }
        }
        for (const auto* Name : {"direct", "later", "leaf"})
        {
            EXPECT_TRUE(Names.contains(Name)) << Name;
        }
        EXPECT_FALSE(Names.contains("unused"));
    }

    // One method declaration contributes multiple instantiated interface requirements, regardless of parent order.
    TEST(Stage3ReviewTest, MultipleConcreteInterfaceHosts)
    {
        for (const auto* Parents : {"I[i32],I[i64]", "I[i64],I[i32]"})
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", std::string("template[T:type] interface I {func id(&const self,x:T)->T;} interface J:") + Parents + "{} func run(x:&const J,v:i32)->i32 {return x.id(v);} func other(x:&const J,v:i64)->i64{return x.id(v);}"));
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }
    }

    // A concrete non-template type must check a generic default used for both ordinary and interface dispatch.
    TEST(Stage3ReviewTest, GenericInterfaceDefaultOnConcreteHost)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
template[T:type] interface I {func id(&const self,x:T)->T {return x;}}
struct S:I[i32]{}
func use(x:&const I[i32])->i32{return x.id(8);}
public func run()->i32 {const s=S();return use(s)+s.id(8);}
)ink"));
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        bool Found = false;
        for (const auto& Plan : Out.Reachability->symbolPlans())
        {
            if (core::NamePool::instance().text(Harness.Session->findLoadedDeclHeader(Plan.Def)->Name) == "id")
            {
                EXPECT_NE(Plan.InstanceKey, nullptr);
                EXPECT_NE(Out.Reachability->findBody({Plan.Def, Plan.InstanceKey}), nullptr);
                Found = true;
            }
        }
        EXPECT_TRUE(Found);
        SemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", "template[T:type] interface I {func id(&const self,x:T)->T {return x.nomethod();}} struct S:I[i32]{}"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_TRUE(Bad.hasDiagnostic(core::DiagnosticKind::SemaMemberNotFound)) << Bad.dumpDiagnostics();
    }

    // Contextual lambda consensus excludes bad counts, receiver layers, reference shapes and incompatible ordinary arguments.
    TEST(Stage3ReviewTest, ContextualLambdaCandidateFiltering)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func pick(a:bool,f:func(i32)->i32)->i32{return f(4);}
func pick(a:i32,f:func(bool)->i32)->i32{return f(true);}
func count(f:func(i32)->i32,a:i32)->i32{return f(4);}
func count(f:func(bool)->i32)->i32{return f(true);}
func borrow(f:func(&i32)->i32)->i32{return 4;}
func borrow(f:func(bool)->i32)->i32{return 6;}
template[T:type] struct S{public func pick(&const self,f:func(T)->T,x:T)->T{return f(x);}}
struct A{public func pick(&const self,b:bool)->i32{return 1;}}
extend A{public func pick(&const self,f:func(i32)->i32)->i32{return f(9);}}
public func run()->i32{
    const s=S[i32]();
    const a=A();
    return pick(true,lambda(x)=>x)+count(lambda(x)=>if(x) 7 else 0)+borrow(lambda(&x)=>x)+s.pick(lambda(x)=>x,9)+a.pick(lambda(x)=>x);
}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // A concrete target and a matched generic target check member conflicts against the actual primary signature.
    TEST(Stage3ReviewTest, ValidateExtensionInstances)
    {
        const std::string Primary = "template[T:type] struct S {public func f(&const self,x:T)->i32{return 3;}} ";
        const std::string Use = "public func run()->i32{const s=S[i32]();return s.f(1);}";
        for (const auto* Ext : {"extend S[i32]{public func f(&const self,x:i32)->i32{return 4;}}", "template[U:type] extend S[U]{public func f(&const self,x:U)->i32{return 4;}}"})
        {
            SCOPED_TRACE(Ext);
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Primary + Ext + Use));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaExtendMemberConflict)) << Harness.dumpDiagnostics();
        }
        SemaTestHarness Excluded;
        ASSERT_TRUE(Excluded.addSourceModule("app", Primary + "template[U:type] where(false) extend S[U]{public func f(&const self,x:U)->i32{return 4;}}" + Use));
        ASSERT_TRUE(Excluded.compile().Succeeded) << Excluded.dumpDiagnostics();
    }

    // Generic extension aliases in signatures and local annotations use the matched extension's substitution.
    TEST(Stage3ReviewTest, GenericExtensionTypeAliases)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
template[T:type] struct S{}
template[U:type] extend S[U]{public using E=U;}
public func run(x:S[i32].E)->i32{const y:S[i32].E=x;return y;}
public func other(x:S[bool].E)->bool{return x;}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Same-named members on unrelated targets coexist, with the first equivalent target reported as the origin.
    TEST(Stage3ReviewTest, DistinctExtensionTargets)
    {
        std::string Source;
        for (unsigned I = 0; I < 128U; ++I)
        {
            const auto Type = "S" + std::to_string(I);
            Source += "struct " + Type + "{} extend " + Type + "{public using E=i32;} ";
        }
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Source));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        SemaTestHarness Conflict;
        ASSERT_TRUE(Conflict.addSourceModule("app", Source + "extend S101{public using E=bool;}"));
        EXPECT_FALSE(Conflict.compile().Succeeded);
        EXPECT_EQ(Conflict.countDiagnostic(core::DiagnosticKind::SemaExtendMemberConflict), 1U) << Conflict.dumpDiagnostics();
    }

    // The anonymous entry encodes its generic host and lexical position regardless of first-instantiation order.
    TEST(Stage3ReviewTest, StableGenericClosureEntries)
    {
        std::string Names[2];
        for (const bool Reverse : {false, true})
        {
            SemaTestHarness Harness;
            const std::string Prefix = "template[N:i32] func make()->func_ptr()->i32{return lambda()->i32=>N;} public func run()->i32{return ";
            ASSERT_TRUE(Harness.addSourceModule("app", Prefix + (Reverse ? "make[2]()()+make[1]()();}" : "make[1]()()+make[2]()();}")));
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            ASSERT_EQ(Out.Reachability->closureEntryPlans().size(), 2U);
            for (const auto& Entry : Out.Reachability->closureEntryPlans())
            {
                ASSERT_NE(Entry.CallInstance, nullptr);
                ASSERT_EQ(Entry.CallInstance->CanonicalArgs.size(), 1U);
                const auto Arg = Entry.CallInstance->CanonicalArgs.front().valueArg();
                ASSERT_TRUE(Arg.valid());
                const auto N = Harness.Session->constValPool().get(Arg).intValue().tryGetInt64();
                ASSERT_TRUE(N && (*N == 1 || *N == 2));
                const auto Name = Harness.Driver->mangler().mangleClosureEntry(Entry.Key);
                ASSERT_FALSE(Name.empty());
                if (!Reverse)
                {
                    Names[*N - 1] = Name;
                }
                else
                {
                    EXPECT_EQ(Names[*N - 1], Name);
                }
            }
        }
        EXPECT_NE(Names[0], Names[1]);

        // Two pack items, two scalar splices, two expression sequence items and two statement splices.
        RealBuiltinSemaHarness Expanded;
        ASSERT_TRUE(Expanded.addSourceModule("app", R"ink(
comptime const q:Code[CodeKind.Expr]=quote[CodeKind.Expr]{lambda()->i32=>2};
comptime const s:Code[CodeKind.Stmt]=quote[CodeKind.Stmt]{const f:func_ptr()->i32=lambda()->i32=>2;};
func read(x:i32,f:func_ptr()->i32)->i32{return x+f();}
func both(a:i32,b:i32)->i32{return a+b;}
func call(f:func_ptr()->i32,g:func_ptr()->i32)->i32{return f()+g();}
template[Ts:type...]func make(xs:Ts...)->i32{return both(read(xs,lambda()->i32=>2)...);}
public func run()->i32{
    $(s);
    $(s);
    const x:func_ptr()->i32=$(q);
    const y:func_ptr()->i32=$(q);
    return make[i32,i32](4,5)+call($([q,q])...)+x()+y();
}
)ink"));
        const auto Out = Expanded.compile();
        ASSERT_TRUE(Out.Succeeded) << Expanded.dumpDiagnostics();
        std::unordered_set<std::string> Entries;
        for (const auto& Entry : Out.Reachability->closureEntryPlans())
        {
            const auto Name = Expanded.Driver->mangler().mangleClosureEntry(Entry.Key);
            ASSERT_FALSE(Name.empty());
            EXPECT_TRUE(Entries.emplace(Name).second);
        }
        EXPECT_EQ(Entries.size(), 8U);
    }

    // Inference and final lowering share each nested closure identity, including value captures and block bodies.
    TEST(Stage3ReviewTest, NestedInferredClosures)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func run()->i32{
    const x:i32=3;
    const f=lambda()=>lambda()->i32=>2;
    const g=lambda[x](){return lambda[x]()->i32=>x;};
    return f()()+g()();
}
comptime const result:i32=run();
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectInteger(Harness, *Mod, "result", 5);
        EXPECT_EQ(Harness.Session->closureBodiesInModule(*Mod).size(), 4U);
    }
} // namespace ink::sema::test
