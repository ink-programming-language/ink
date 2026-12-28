#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/session/sem_decl.h"

#include <string>

namespace ink::sema::test
{
    namespace
    {
        void expectDiagnostic(const std::string& Source, core::DiagnosticKind Expected)
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            const auto Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded) << "Expected compile failure for:\n"
                                        << Source;
            EXPECT_TRUE(Harness.hasDiagnostic(Expected)) << "Missing expected diagnostic for:\n"
                                                         << Source << "\nActual:\n"
                                                         << Harness.dumpDiagnostics();
        }
    } // namespace

    // class-inherit-vdispatch / value-no-inherit / iface-polymorphism: validates base clauses, inheritance cycles, final classes, multiple base classes, duplicate direct interfaces, comptime-only interface impl, and interface member restrictions.
    TEST(Stage3OopInterfaceTest, ClassAndInterfaceInheritanceValidity)
    {
        // INK-S0500: struct cannot inherit from a class.
        expectDiagnostic("class Base {}\nstruct Bad : Base {}\n", core::DiagnosticKind::SemaValueTypeBaseNotInterface);

        // INK-S0501: cyclic class inheritance.
        expectDiagnostic("class A : B {}\nclass B : A {}\n", core::DiagnosticKind::SemaClassInheritanceCycle);

        // INK-S0502: inheriting from #[final] class.
        expectDiagnostic("#[final] class Sealed {}\nclass Bad : Sealed {}\n", core::DiagnosticKind::SemaInheritFinalClass);

        // INK-S0503: multiple base classes.
        expectDiagnostic("class A {}\nclass B {}\nclass C : A, B {}\n", core::DiagnosticKind::SemaMultipleBaseClasses);

        // INK-S0530: cyclic interface inheritance.
        expectDiagnostic("interface IA : IB {}\ninterface IB : IA {}\n", core::DiagnosticKind::SemaInterfaceInheritanceCycle);

        // INK-S0531: comptime-only type implementing interface.
        expectDiagnostic("interface I {}\nstruct Bad : I { var t: type; }\n", core::DiagnosticKind::SemaComptimeOnlyInterfaceImpl);

        // INK-S0532: duplicate direct interface in the same base clause.
        expectDiagnostic("interface IA {}\nstruct Bad : IA, IA {}\n", core::DiagnosticKind::SemaDuplicateDirectInterface);

        // INK-S0533: interface cannot declare static/comptime methods or default arguments on methods.
        for (const auto* Source : {"interface Bad { static func f(&const self) -> i32 { return 1; } }", "interface Bad { comptime func f(&const self) -> i32 { return 1; } }"})
        {
            BuiltinSemaTestHarness Invalid;
            EXPECT_FALSE(Invalid.addSourceModule("app", Source));
            EXPECT_TRUE(Invalid.hasDiagnostic(core::DiagnosticKind::ParserInvalidModifier)) << Invalid.dumpDiagnostics();
        }
        expectDiagnostic("interface Bad { func f(&const self, x: i32 = 1) -> i32; }\n", core::DiagnosticKind::SemaInterfaceMethodInvalidDecl);

        // INK-S0534: interface cannot inherit from a non-interface.
        expectDiagnostic("class C {}\ninterface Bad : C {}\n", core::DiagnosticKind::SemaInterfaceNonInterfaceBase);
    }

    // iface-polymorphism / class-inherit-vdispatch / iface-class-ref-self / iface-disambig: checks virtual/override/final rules, covariance, noreturn preservation, non-virtual conflicts, by-value self, unimplemented requirements, default ambiguity, and explicit interface implementations.
    TEST(Stage3OopInterfaceTest, VirtualOverrideAndInterfaceDisambiguation)
    {
        // INK-S0510: missing #[override] when overriding virtual method.
        expectDiagnostic("class B { #[virtual] public func f(&const self) -> i32 { return 1; } }\nclass D : B { public func f(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaMissingOverrideAttr);

        // INK-S0511: spurious #[override] on method that overrides nothing.
        expectDiagnostic("class B { public func f(&const self) -> i32 { return 1; } }\nclass D : B { #[override] public func g(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaSpuriousOverrideAttr);

        // INK-S0512: overriding #[final] virtual method.
        expectDiagnostic("class B { #[virtual, final] public func f(&const self) -> i32 { return 1; } }\nclass D : B { #[override] public func f(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaOverrideFinalMethod);

        // INK-S0513: override signature mismatch (receiver mutability / param mismatch).
        expectDiagnostic("class B { #[virtual] public func f(&const self, x: i32) -> i32 { return x; } }\nclass D : B { #[override] public func f(&self, x: i32) -> i32 { return x; } }\n", core::DiagnosticKind::SemaOverrideSignatureMismatch);

        // INK-S0514: non-covariant return type on override.
        expectDiagnostic("class B { #[virtual] public func f(&const self) -> i32 { return 1; } }\nclass D : B { #[override] public func f(&const self) -> i64 { return 2; } }\n", core::DiagnosticKind::SemaOverrideReturnNotCovariant);

        // INK-S0515: override parameter cannot declare default argument.
        expectDiagnostic("class B { #[virtual] public func f(&const self, x: i32 = 1) -> i32 { return x; } }\nclass D : B { #[override] public func f(&const self, x: i32 = 2) -> i32 { return x; } }\n", core::DiagnosticKind::SemaOverrideDefaultArgForbidden);

        // INK-S0516: override must preserve #[noreturn].
        expectDiagnostic("class B { #[virtual, noreturn] public func stop(&const self) -> void { while (true) {} } }\nclass D : B { #[override] public func stop(&const self) -> void {} }\n", core::DiagnosticKind::SemaOverrideNoreturnViolation);

        // INK-S0517: method conflicts with visible non-virtual base method.
        expectDiagnostic("class B { public func f(&const self) -> i32 { return 1; } }\nclass D : B { public func f(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaBaseMemberSignatureConflict);

        // INK-S0518: non-#[final] class method cannot take self by value.
        expectDiagnostic("class B { public func consume(self) -> void {} }\n", core::DiagnosticKind::SemaNonFinalClassByValueSelf);

        // INK-S0520: comptime method cannot override runtime virtual method.
        expectDiagnostic("class B { #[virtual] public func f(&const self) -> i32 { return 1; } }\nclass D : B { #[override] public comptime func f(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaComptimeOnlyOverride);

        // INK-S0535: unimplemented required interface method.
        expectDiagnostic("interface I { func run(&const self) -> i32; }\nstruct Bad : I {}\n", core::DiagnosticKind::SemaInterfaceMethodUnimplemented);

        // INK-S0536: ambiguous competing interface default methods.
        expectDiagnostic("interface IA { func tag(&const self) -> i32 { return 1; } }\ninterface IB { func tag(&const self) -> i32 { return 2; } }\nstruct Bad : IA, IB {}\n", core::DiagnosticKind::SemaInterfaceDefaultAmbiguous);

        // INK-S0540: explicit interface implementation targeting an unimplemented interface.
        expectDiagnostic("interface IA { func f(&const self) -> i32; }\ninterface IB { func f(&const self) -> i32; }\nstruct S : IA { public func f(&const self) -> i32 { return 1; } func IB.f(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaExplicitIfaceImplInvalidHost);

        // INK-S0541: duplicate explicit interface implementation on equivalence class (IB unifies IA.f).
        expectDiagnostic("interface IA { func f(&const self) -> i32; }\ninterface IB : IA { func f(&const self) -> i32; }\nstruct S : IB, IA { func IA.f(&const self) -> i32 { return 1; } func IB.f(&const self) -> i32 { return 2; } }\n", core::DiagnosticKind::SemaDuplicateExplicitIfaceImpl);

        // INK-S0542: explicit interface implementation cannot be called directly on concrete type.
        expectDiagnostic(R"ink(
interface IA { func f(&const self) -> i32; }
struct S : IA { func IA.f(&const self) -> i32 { return 7; } }
public func run() -> i32 { const s = S(); return s.f(); }
)ink",
                         core::DiagnosticKind::SemaExplicitIfaceImplDirectCall);
    }

    // conv-dyncast / init-definite / class-super-dispatch / conv-dyncast / op-type-test-is: checks super(...) placement and self prohibition, missing super(), invalid super static/deinit use, unreachable dynCast/is, always-true warning, and comptime T is U.
    TEST(Stage3OopInterfaceTest, SuperConstructorRulesAndUnreachableDynCast)
    {
        // INK-S0830: super(...) must be first executable statement.
        expectDiagnostic(R"ink(
class Base { public var a: i32 = 1; }
class Derived : Base
{
    public var b: i32;
    public func __construct__(&self, x: i32) -> void
    {
        self.b = x;
        super();
    }
}
)ink",
                         core::DiagnosticKind::SemaCtorDelegationNotFirstStmt);

        // INK-S0831: super(...) arguments cannot reference self.
        expectDiagnostic(R"ink(
class Base
{
    public var a: i32;
    public func __construct__(&self, x: i32) -> void { self.a = x; }
}
class Derived : Base
{
    public var b: i32 = 2;
    public func __construct__(&self) -> void
    {
        super(self.b);
    }
}
)ink",
                         core::DiagnosticKind::SemaCtorDelegationUsesSelf);

        // INK-S0833: derived class must call super(...) when base has no default constructor.
        expectDiagnostic(R"ink(
class Base
{
    public var a: i32;
    public func __construct__(&self, x: i32) -> void { self.a = x; }
}
class Derived : Base
{
    public var b: i32;
    public func __construct__(&self, y: i32) -> void { self.b = y; }
}
)ink",
                         core::DiagnosticKind::SemaCtorMissingSuperCall);

        // INK-S0732: super cannot access static members or __deinit__.
        expectDiagnostic(R"ink(
class Base { public static func kind() -> i32 { return 1; } }
class Derived : Base { public func bad(&const self) -> i32 { return super.kind(); } }
)ink",
                         core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse);
        expectDiagnostic(R"ink(
class Base { public func __deinit__(&self) -> void {} }
class Derived : Base { public func bad(&self) -> void { super.__deinit__(); } }
)ink",
                         core::DiagnosticKind::SemaInvalidSuperOrNewDeleteUse);

        // INK-S0723: unreachable dynCast and is on #[final] class.
        expectDiagnostic(R"ink(
interface I {}
#[final] class Sealed {}
public func bad(p: *Sealed) -> *I { return dynCast[*I](p); }
)ink",
                         core::DiagnosticKind::SemaUnreachableDynCastOrIs);
        expectDiagnostic(R"ink(
interface I {}
#[final] class Sealed {}
public func bad(p: *Sealed) -> bool { return p is *I; }
)ink",
                         core::DiagnosticKind::SemaUnreachableDynCastOrIs);

        // INK-S9004 warning on statically always-true dynCast/is + comptime type-value `is` without pointer penetration.
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public interface I {}
public class Base : I {}
public class Derived : Base {}
public comptime const C1: bool = Derived is Base;
public comptime const C2: bool = Derived is I;
public comptime const C3: bool = (*Derived) is (*Base);
public func up(p: *Derived) -> *Base { return dynCast[*Base](p); }
)ink"));
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnAlwaysTrueDynCast)) << Harness.dumpDiagnostics();

            const auto CheckBoolConst = [&](std::string_view Name, bool Expected)
            {
                const auto ModId = Harness.Session->findModuleByPath("app");
                ASSERT_TRUE(ModId.has_value());
                const auto Sym = core::NamePool::instance().intern(Name);
                for (const auto& Hdr : Harness.Session->declHeadersInModule(*ModId))
                {
                    if (Hdr.Name == Sym)
                    {
                        const auto Val = Harness.Session->findComptimeConstVal(Hdr.Def, nullptr);
                        ASSERT_TRUE(Val.has_value());
                        EXPECT_EQ(Harness.Session->constValPool().get(*Val).boolValue(), Expected) << Name;
                        return;
                    }
                }
                FAIL() << "Missing constant " << Name;
            };
            CheckBoolConst("C1", true);
            CheckBoolConst("C2", true);
            CheckBoolConst("C3", false);
        }
    }

    // layout-type-desc / RuntimeReflectPlan: verifies Phase 5 populates basic TypeDescRecords for unreflected classes, interfaces, and interface-implementing structs with unfiltered DirectBaseType and InterfaceIndex sorted by (hash64, key).
    TEST(Stage3OopInterfaceTest, RuntimeReflectPlanPopulatesTypeDescsAndSortedInterfaceIndex)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
public interface IA { func a(&const self) -> i32; }
public interface IB : IA { func b(&const self) -> i32; }
public interface IC { func c(&const self) -> i32; }
public class Base : IA
{
    public var x: i32 = 1;
    #[virtual]
    public func a(&const self) -> i32 { return self.x; }
}
public class Derived : Base, IB, IC
{
    public var y: i32 = 2;
    #[override]
    public func a(&const self) -> i32 { return self.x + self.y; }
    public func b(&const self) -> i32 { return self.y; }
    public func c(&const self) -> i32 { return 3; }
}
public struct Rec : IC
{
    public var z: i32;
    public func c(&const self) -> i32 { return self.z; }
}
public func touch() -> i32
{
    const d = Derived();
    const r = Rec(z = 4);
    const i: &const IC = r;
    return d.a() + i.c();
}
)ink"));
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_NE(Out.ReflectPlan, nullptr);
        EXPECT_FALSE(Out.ReflectPlan->empty());

        const auto ModId = Harness.Session->findModuleByPath("app");
        ASSERT_TRUE(ModId.has_value());
        const auto FindType = [&](std::string_view Name) -> hir::TypeId
        {
            const auto Sym = core::NamePool::instance().intern(Name);
            for (const auto& Hdr : Harness.Session->declHeadersInModule(*ModId))
            {
                if (Hdr.Name == Sym)
                {
                    if (const auto Ty = Harness.Session->typeTable().findNominal(Hdr.Def))
                    {
                        return *Ty;
                    }
                }
            }
            return {};
        };

        const hir::TypeId BaseTy = FindType("Base");
        const hir::TypeId DerivedTy = FindType("Derived");
        const hir::TypeId RecTy = FindType("Rec");
        const hir::TypeId IBTy = FindType("IB");
        ASSERT_TRUE(BaseTy.valid() && DerivedTy.valid() && RecTy.valid() && IBTy.valid());

        const auto* DerivedDesc = Out.ReflectPlan->findTypeDesc(DerivedTy);
        ASSERT_NE(DerivedDesc, nullptr);
        EXPECT_EQ(DerivedDesc->TypeKindOrdinal, static_cast<std::uint32_t>(ReflectTypeKind::Class));
        EXPECT_EQ(DerivedDesc->DirectBaseType, BaseTy);
        EXPECT_FALSE(DerivedDesc->HasRttiMetadata);
        EXPECT_FALSE(DerivedDesc->TypeKeyBytes.empty());
        EXPECT_EQ(DerivedDesc->InterfaceIndex.size(), 3U);
        // Verify InterfaceIndex is strictly sorted by (hash64, unsigned byte lex key).
        for (std::size_t I = 1U; I < DerivedDesc->InterfaceIndex.size(); ++I)
        {
            const auto& Prev = DerivedDesc->InterfaceIndex[I - 1U];
            const auto& Cur = DerivedDesc->InterfaceIndex[I];
            const bool Ordered = Prev.InterfaceTypeKeyHash64 < Cur.InterfaceTypeKeyHash64 || (Prev.InterfaceTypeKeyHash64 == Cur.InterfaceTypeKeyHash64 && Prev.InterfaceTypeKeyBytes < Cur.InterfaceTypeKeyBytes);
            EXPECT_TRUE(Ordered);
        }

        const auto* RecDesc = Out.ReflectPlan->findTypeDesc(RecTy);
        ASSERT_NE(RecDesc, nullptr);
        EXPECT_EQ(RecDesc->TypeKindOrdinal, static_cast<std::uint32_t>(ReflectTypeKind::Struct));
        EXPECT_FALSE(RecDesc->DirectBaseType.valid());
        EXPECT_EQ(RecDesc->InterfaceIndex.size(), 1U);

        const auto* IBDesc = Out.ReflectPlan->findTypeDesc(IBTy);
        ASSERT_NE(IBDesc, nullptr);
        EXPECT_EQ(IBDesc->TypeKindOrdinal, static_cast<std::uint32_t>(ReflectTypeKind::Interface));
    }
} // namespace ink::sema::test
