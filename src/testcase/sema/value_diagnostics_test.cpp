#include "sema_test_helpers.h"

namespace ink::sema::test
{
    // layout-enum-tag and layout-packed: use the effective target width and reject taking an unaligned address.
    TEST(ValueDiagnosticsTest, RejectsUnrepresentableEnumAndPackedAddress)
    {
        expectSourceDiagnostic(R"ink(#[repr("C")] enum E { case Last = 2147483647, Overflow; })ink", core::DiagnosticKind::SemaReprCEnumOutOfCIntRange);
        expectSourceDiagnostic("#[packed] struct S { var first: u8; var n: u32; } func read(x: S) -> void { _ = &x.n; }", core::DiagnosticKind::SemaPackedUnalignedAccessForbidden);
    }

    // layout-repr-c: freestanding ABI alignment is stricter for by-value arguments than for local objects.
    TEST(ValueDiagnosticsTest, FreestandingOverAlignedParameter)
    {
        SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86_64, target::TargetOS::None, ""));
        bindTestBuiltins(*Harness.Session);
        const auto Mod = Harness.addSourceModule("app", R"ink(
#[repr("C")] #[align(32)] struct Big { var n: u32; }
#[abi("C")] #[linkImport] func consume(value: Big) -> void;
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        const auto Output = Harness.compile();
        EXPECT_FALSE(Output.Succeeded);
        EXPECT_TRUE(Output.HirModules.empty());
        INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaOverAlignedByValCAbiUnsupported));
        EXPECT_STREQ(Error->code(), "INK-S0465");
    }

    // op-collection-literal: individually representable fixed projections must not wrap their combined usize capacity.
    TEST(ValueDiagnosticsTest, DetectsProjectedLengthOverflowBeforeAllocation)
    {
        using enum core::DiagnosticKind;
        for (const auto Arch : {target::TargetArch::X86, target::TargetArch::X86_64})
        {
            const auto Half = std::to_string(makeTestTarget(Arch).maximumPointerSizeValue() >> 1U);
            for (const bool Builder : {false, true})
            {
                for (const bool Overflow : {false, true})
                {
                    SemaTestHarness Harness(makeTestTarget(Arch));
                    bindTestBuiltins(*Harness.Session);
                    std::string Source = R"ink(
struct Sink {
    static func __list_builder__(capacity: usize) -> Sink { return Sink(); }
    func __list_push__(&self, value: u8) -> void {}
    func __list_finish__(&self) -> Sink { return Sink(); }
}
)ink";
                    Source += "func f(a: array[u8, " + Half + "]) -> void { const b";
                    Source += Builder ? ": Sink" : "";
                    Source += Overflow ? " = [a..., a..., 0, 1]; }" : " = [a..., a..., 0]; }";
                    SCOPED_TRACE(Source);
                    ASSERT_TRUE(Harness.addSourceModule("app", Source));
                    const auto Output = Harness.compile();
                    EXPECT_EQ(Harness.hasDiagnostic(SemaCollectionCapacityOverflow), Overflow) << Harness.dumpDiagnostics();
                    if (!Overflow && Builder)
                    {
                        EXPECT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();
                    }
                    else
                    {
                        EXPECT_FALSE(Output.Succeeded);
                        EXPECT_TRUE(Output.HirModules.empty());
                        EXPECT_TRUE(Harness.hasDiagnostic(Overflow ? SemaCollectionCapacityOverflow : SemaObjectSizeExceedsIsizeMax)) << Harness.dumpDiagnostics();
                    }
                }
            }
        }
    }

    // A constructor, receiver method and later-declared helper forward the same fixed borrow. Attribute the error to the final dereference.
    TEST(ValueDiagnosticsTest, DestructorTracesDirectHelpersAcrossForwardDeclarations)
    {
        const std::string Text = R"ink(
func f() -> i32 {
    var x: i32 = 1;
    const owner = Observer(&x);
    return move(x);
}
struct Observer {
    const value: *i32;
    func __construct__(&self, input: *i32) -> void { self.value = input; }
    func __deinit__(&self) -> void { self.inspect(); }
    func inspect(&self) -> void { const p = self.get(); consume(p); }
    func get(&self) -> *i32 { return self.value; }
}
func consume(p: *i32) -> void { const alias = p; *alias = 7; }
)ink";
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Text) && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        const auto Output = Harness.compile();
        EXPECT_FALSE(Output.Succeeded);
        EXPECT_TRUE(Output.HirModules.empty());
        INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaInvalidatedAliasAccess));
        EXPECT_EQ(core::sourceTextInRange(Text, Error->Span), "*alias");
        ASSERT_EQ(Error->Related.size(), 2U);
        EXPECT_EQ(Error->Related[0].Kind, core::DiagnosticRelatedKind::BorrowedHere);
        EXPECT_EQ(core::sourceTextInRange(Text, Error->Related[0].Span), "&x");
        EXPECT_EQ(Error->Related[1].Kind, core::DiagnosticRelatedKind::FirstMovedHere);
        EXPECT_EQ(core::sourceTextInRange(Text, Error->Related[1].Span), "move(x)");
    }

    // Every reachable exit must access the same field, even through a switch, a jump, or an action registered before return.
    TEST(ValueDiagnosticsTest, DestructorJoinsBranchesAndReplaysDeferredReads)
    {
        const std::string Header = "struct Guard { const p: *i32; const b: bool; func __deinit__(&self) -> void { ";
        const std::string Tail = " } } func f(b: bool) -> void { var x: i32 = 1; const g = Guard(&x, b); _ = move(x); }";
        for (const auto* Code : {"{ const q = self.p; _ = *q; }", "if (self.b) { _ = *self.p; return; } defer { *self.p = 2; }", "switch (self.b) { case true: { _ = *self.p; } case false: { _ = *self.p; } }", "while (true) { const q = self.p; _ = *q; break; }", "do { _ = *self.p; } while (false);", "_ = if (self.b) *self.p else *self.p;"})
        {
            expectSourceDiagnostic(Header + Code + Tail, core::DiagnosticKind::SemaInvalidatedAliasAccess);
        }
    }

    // Only the fixed field read by an active nested destructor contributes a cleanup check, including after transferring the whole owner.
    TEST(ValueDiagnosticsTest, DestructorUsesNestedOwnersAndConstantGuards)
    {
        const std::string Header = R"ink(
struct Guard {
    const p: *i32;
    const enabled: bool;
    func __deinit__(&self) -> void {
        if (!self.enabled) { return; }
        const q = self.p;
        _ = *q;
    }
}
struct Nested { var guard: Guard; }
func f() -> void { var x: i32 = 1; var y: i32 = 2;
)ink";
        for (const auto* Code : {"const g = Nested(Guard(&x, true));", "const g = [Guard(&y, false), Guard(&x, true)];", "const g = (Guard(&y, true), Guard(&x, true));", "const g = Guard(&x, true); const h = move(g);"})
        {
            expectSourceDiagnostic(Header + Code + " _ = move(x); }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
        }
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Header + "const g = Nested(Guard(&x, false)); const h = Guard(&y, true); _ = move(x); }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // escape-ub-contract limits mandatory errors to proven accesses. A dynamic call still evaluates each of its arguments.
    TEST(ValueDiagnosticsTest, DestructorChecksIndirectArgumentsWithoutAssumingCalleeBehavior)
    {
        expectSourceDiagnostic("struct G { const p: *i32; const cb: func(i32) -> void; func __deinit__(&self) -> void { self.cb(*self.p); } } func f(cb: func(i32) -> void) -> void { var x: i32 = 1; const g = G(&x, move(cb)); _ = move(x); }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
struct Guard {
    const p: *i32;
    const cb: func(*i32) -> void;
    const b: bool;
    func __deinit__(&self) -> void {
        self.cb(self.p);
        if (self.b) { return; }
        _ = *self.p;
    }
}
func f(cb: func(*i32) -> void, b: bool) -> void {
    var x: i32 = 1;
    const g = Guard(&x, move(cb), b);
    _ = move(x);
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // The old cleanup runs at explicit destruction. Reconstructing or moving the guard selects the cleanup of the actual resident object.
    TEST(ValueDiagnosticsTest, DestructorTracksResidentAcrossPlacementAndConditionalOwnership)
    {
        const std::string Header = "struct Guard { const p: *i32; func __deinit__(&self) -> void { const q = self.p; _ = *q; } } func f(b: bool) -> void { var x: i32 = 1; var y: i32 = 2; ";
        for (const auto* Code : {"var g = Guard(&x); _ = move(x); g.__deinit__(); _ = new[&g] Guard(&y);", "var g = Guard(&y); g.__deinit__(); _ = new[&g] Guard(&x); _ = move(x);", "var g: Guard; if (b) { g = Guard(&x); _ = move(x); }"})
        {
            expectSourceDiagnostic(Header + Code + " }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
        }
        for (const auto* Code : {"var g = Guard(&x); g.__deinit__(); _ = new[&g] Guard(&y); _ = move(x);", "var g = Guard(&x); if (b) { { const h = move(g); } _ = move(x); }"})
        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Header + Code + " }"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }
    }

    // Placement through a saved address changes the resident cleanup. A delayed const and an alias of that const select the same owner.
    TEST(ValueDiagnosticsTest, DestructorRebindsAfterPlacementThroughSavedAddress)
    {
        const std::string Header = "struct Guard { const p: *i32; func __deinit__(&self) -> void { _ = *self.p; } } func f(b: bool) -> void { var x: i32 = 1; var y: i32 = 2; var g = Guard(&y); ";
        for (const auto* Bind : {"const ptr = &g;", "const ptr: *Guard; ptr = &g;", "const p: *Guard; if (b) { p = &g; } else { p = &g; } const ptr = p;"})
        {
            const auto Prefix = Header + Bind + " const q = &x; g.__deinit__(); _ = new[ptr] Guard(q); ";
            expectSourceDiagnostic(Prefix + "_ = move(x); }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Prefix + "_ = move(y); }"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnOverwriteLiveNonTrivial));
        }
    }

    // Conditional owners can observe different targets. A move on the opposite arm never invalidates the selected guard.
    TEST(ValueDiagnosticsTest, DestructorBindsBeforeConditionalOwnersJoin)
    {
        const std::string Header = "struct Guard { const p: *i32; var n: i32; func __deinit__(&self) -> void { _ = *self.p; } } func f(a: bool, b: bool) -> void { var x: i32 = 1; var y: i32 = 2; const p = &x; const q = &y; ";
        for (const auto* Prefix : {"const g = ", "const g: Guard; g = "})
        {
            expectSourceDiagnostic(Header + Prefix + "if (b) Guard(&x, 1) else Guard(&y, 2); _ = move(x); }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
            expectSourceDiagnostic(Header + Prefix + "if (b) Guard(p, move(x)) else Guard(q, move(x)); }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Header + Prefix + "if (b) Guard(p, move(y)) else if (a) Guard(q, move(x)) else Guard(p, 3); }"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }
        expectSourceDiagnostic(Header + "const old = Guard(p, 1); const g = if (b) move(old) else move(old); _ = move(x); }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
    }
} // namespace ink::sema::test
