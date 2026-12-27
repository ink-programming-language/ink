#include "sema_test_helpers.h"

namespace ink::sema::test
{
    // op-cast-protocol. Validate even uncalled methods, keep literals exact
    // during overload selection, and never apply a conversion implicitly.
    TEST(NominalTypeTest, ChecksTargetSideConversionProtocols)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("func __cast_from__(n: i32) -> i32 { return n; }", SemaCastProtocolInvalid);
        expectSourceDiagnostic("struct A { func __cast_from__(&self, x: i32) -> Self { return A(); } }", SemaCastProtocolInvalid);
        expectSourceDiagnostic("struct A { static func __cast_from__(x: &i32) -> Self { return A(); } }", SemaCastProtocolInvalid);
        expectSourceDiagnostic("struct A { static func __cast_from__(x: i32 = 0) -> Self { return A(); } }", SemaCastProtocolInvalid);
        expectSourceDiagnostic("struct A { static func __cast_from__(x: i32) -> i32 { return x; } }", SemaCastProtocolInvalid);
        constexpr auto Type = "struct A { static func __cast_from__(x: u8) -> Self { return A(); } } ";
        expectSourceDiagnostic(std::string(Type) + "func f() -> A { return cast[A](256); }", SemaIllegalCastConversion);
        expectSourceDiagnostic(std::string(Type) + "func f(n: u8) -> A { return n; }", SemaTypeMismatch);
        expectSourceDiagnostic("struct A { func __deinit__(&self) -> void {} } func f(x: A) -> A { return cast[A](x); }", SemaNotCopyConstructible);
        expectSourceDiagnostic("struct A { static func __cast_from__(n: u8) -> Self { return A(); } static func __cast_from__(n: i8) -> Self { return A(); } } func f() -> A { return cast[A](1); }", SemaAmbiguousOverload);
    }

    // Only independently typed call results received by value can lose
    // move. Borrowing the temporary must not suggest borrowing its source.
    TEST(NominalTypeTest, RedundantMoveDependsOnTheValueConsumer)
    {
        const std::string Source = R"ink(
func answer() -> i32 { return 1; }
func consume() -> i32 {
    var x: i32 = 1;
    const borrowed: &const i32 = move(x);
    x = 2;
    const temporary: &const i32 = move(answer());
    const n: i32 = move(answer());
    return borrowed + temporary + n + x;
}
)ink";
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Source));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        INK_ASSERT_OK_AND_ASSIGN(const auto* Warning, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaWarnRedundantMove));
        EXPECT_EQ(core::sourceTextInRange(Source, Warning->Span), "move(answer())");
        EXPECT_EQ(Warning->Span.getBegin().getByteOffset(), Source.rfind("move(answer())"));
    }

    // Pointer-only builtins must not apply to arbitrary objects or to
    // opaque element strides. Explicit discards and ordinary methods are quiet.
    TEST(NominalTypeTest, DistinguishesPointerOperationsAndTypePrefixes)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("func f(x: i32) -> void { _ = *const x; }", SemaTypePrefixOpRequiresType);
        expectSourceDiagnostic("func f(x: i32) -> void { _ = &const x; }", SemaTypePrefixOpRequiresType);
        expectSourceDiagnostic("func f(p: *i32) -> void { _ = p.add(); }", SemaNoMatchingOverload);
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
struct Other { func add(&const self, delta: isize) -> isize { return delta; } }
func f(p: *const i32, x: Other) -> void {
    p.addr();
    p.add(1);
    (*const i32).fromAddr(0);
    _ = p.add(delta = 0);
    _ = p.addr();
    x.add(1);
}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(SemaWarnUnusedPointerResult), 3U);
    }

    // Narrow runtime integer arithmetic wraps, and division by a typed
    // floating-point zero remains a valid IEEE operation after the diagnostic.
    TEST(NominalTypeTest, DiagnosesTypedWrapAndFloatZeroWithoutRejectingValues)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func arithmetic() -> void {
    _ = cast[i8](127) + 1;
    _ = cast[u8](0) - 1;
    _ = cast[u8](16) * 16;
    _ = -cast[i8](-128);
    _ = cast[i8](-128) / -1;
    _ = cast[u8](254) + 1;
    _ = cast[f32](1.0) / -0.0;
    _ = cast[f64](0.0) / 0.0;
}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnConstantOverflow), 5U);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnFloatDivByZero), 2U);
    }

    // ParenType is transparent and the array count is evaluated before interning the enclosing tuple.
    TEST(NominalTypeTest, CanonicalizesGroupedAndCompositeTypes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "using Row = tuple[array[u8, 1 + 2], tuple[]]; func f(x: (i32), y: Row) -> void {}");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Func = Harness.findDecl(*Mod, "f");
        ASSERT_TRUE(Func);
        const auto* Detail = Harness.Session->findFunctionDetail(*Func);
        ASSERT_NE(Detail, nullptr);
        const auto Params = Detail->Signature.CanonicalSig.Params;
        ASSERT_EQ(Params.size(), 2U);
        auto& Types = Harness.Session->typeTable();
        EXPECT_EQ(Params[0].Type, Types.builtinInt(32, hir::Signedness::Signed));
        const auto Parts = Types.get(Params[1].Type).TupleElements;
        ASSERT_EQ(Parts.size(), 2U);
        EXPECT_EQ(Parts.front(), Types.internArray(Types.builtinInt(8, hir::Signedness::Unsigned), 3));
        EXPECT_EQ(Parts.back(), Types.internTuple({}));
    }

    // Explicit discriminants may depend on a later case, and subsequent implicit values follow their predecessor.
    TEST(NominalTypeTest, ForwardDiscriminant)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "enum E { case A = cast[i64](Self.B) + 2, B = 4, C, D = if (Self.F != Self.G) 7 else 8, F = -7, G = 255; }");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Owner = Harness.findDecl(*Mod, "E");
        ASSERT_TRUE(Owner);
        const auto* Record = Harness.Session->findExpandedContainer(*Owner, nullptr);
        ASSERT_NE(Record, nullptr);
        const char* Expected[] = {"6", "4", "5", "7", "-7", "255"};
        ASSERT_EQ(Record->OrderedDecls.size(), std::size(Expected));
        for (std::size_t I = 0; I < std::size(Expected); ++I)
        {
            const auto* Variant = Harness.Session->findEnumVariantDetail(Record->OrderedDecls[I]);
            ASSERT_NE(Variant, nullptr);
            EXPECT_EQ(Variant->Discriminant.toDecimalString(true), Expected[I]);
        }
    }

    // Discriminant cycles, duplicate values and implicit tag overflow have distinct diagnostics.
    TEST(NominalTypeTest, InvalidDiscriminants)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("enum E { case A = 1, B = 1; }", SemaEnumDiscriminantDuplicate);
        expectSourceDiagnostic("#[tag(u8)] enum E { case A = 255, B; }", SemaEnumDiscriminantOverflow);
        expectSourceDiagnostic("#[tag(u8)] enum E { case A = 256; }", SemaEnumDiscriminantOverflow);
        expectSourceDiagnostic(R"ink(#[repr("C")] enum E { case A = -2147483649; })ink", SemaReprCEnumOutOfCIntRange);
        expectSourceDiagnostic("enum E { case A = cast[i64](Self.B), B; }", SemaEnumDiscriminantCycle);
        expectSourceDiagnostic("enum E { case A = if (Self.A == Self.B) 3 else 4, B = 2; }", SemaEnumDiscriminantCycle);
    }

    // A union needs storage and only one member may supply its default.
    TEST(NominalTypeTest, UnionFieldConstraints)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("union U {}", SemaEmptyUnionBody);
        expectSourceDiagnostic("union U { const x: i32 = 1; }", SemaUnionConstFieldForbidden);
        expectSourceDiagnostic("union U { var x: i32 = 1; var y: u8 = 0; }", SemaUnionMultipleDefaultFields);
    }

    // A field must be written on both continuations; a converged loop head also remembers a possible prior write.
    TEST(NominalTypeTest, ConstructorFieldJoins)
    {
        using enum core::DiagnosticKind;
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "struct S { const a: i32; var b: i32; func __construct__(&self, c: bool) -> void { if (c) { self.a = 7; } else { self.a = 9; } self.b = self.a; } }"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectSourceDiagnostic("struct S { var n: i32; func __construct__(&self, b: bool) -> void { if (b) { self.n = 1; } } }", SemaCtorMissingFieldInit);
        expectSourceDiagnostic("struct S { var n: i32; func __construct__(&self, b: bool) -> void { if (b) { self.n = 1; } self.n = 2; } }", SemaCtorFieldDuplicateInit);
        expectSourceDiagnostic("struct S { var n: i32; func __construct__(&self, b: bool) -> void { while (b) { self.n = 1; } } }", SemaCtorFieldDuplicateInit);
        expectSourceDiagnostic("struct S { var n: i32; func __construct__(&self) -> void { self.n = self.n; } }", SemaCtorReadUninitializedField);
        expectSourceDiagnostic("struct S { var a:i32; var b:i32; func __construct__(&self,c:bool) -> void { self.a=1; self.b=2; (if(c) self.a else self.b) = 4; } }", SemaCtorSliceFieldPartialInit);
        expectSourceDiagnostic("struct S { var n:i32; func __construct__(&self,c:bool) -> void { self.n=1; var x:i32=3; (if(c) x else self.n) = 4; } }", SemaCtorSliceFieldPartialInit);
    }

    // init-definite. A fixed alias can read an initialized field but cannot reinitialize it, including after delegation.
    TEST(NominalTypeTest, RejectsIndirectConstructorUpdates)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct S { var n:i32; func __construct__(&self)->void { self.n=1; *(&self.n)=2; } }", SemaCtorFieldDuplicateInit);
        expectSourceDiagnostic("struct S { var n:i32; func __construct__(&self)->void { self.n=1; *(&self.n)+=2; } }", SemaCtorSliceFieldPartialInit);
        expectSourceDiagnostic("struct S { var n:i32; func __construct__(&self)->void { self.n=1; const p=&self.n; defer { *p=2; } } }", SemaCtorStage1SelfEscape);
        expectSourceDiagnostic("struct S { var n:i32; func __construct__(&self,b:bool)->void { self.n=1; const p=&self.n; if (b) { *p=2; } } }", SemaCtorFieldDuplicateInit);
        expectSourceDiagnostic("struct S { var n:i32; func __construct__(&self,n:i32)->void { self.n=n; } func __construct__(&self)->void { self.__construct__(1); *(&self.n)=2; } }", SemaCtorFieldDuplicateInit);
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "struct S { var n:i32; var p:*i32; const r:&i32; func __construct__(&self,p:*i32,r:&i32)->void { self.n=1; self.p=p; self.r=r; const a=&self.n; *self.p=*a; *(&self.r)=*a; } }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Stage one forbids both a whole-object borrow and a deferred projection even after the last field is initialized.
    TEST(NominalTypeTest, ConstructorSelfIsSealedUntilCompletion)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct S { var n: i32; func __construct__(&self) -> void { self.n = 1; _ = &self; } }", SemaCtorStage1SelfEscape);
        expectSourceDiagnostic("struct S { var n: i32; func __construct__(&self) -> void { self.n = 1; defer { _ = self.n; } } }", SemaCtorStage1SelfEscape);
        expectSourceDiagnostic("struct P { var x: i32; } struct S { var p: P; func __construct__(&self) -> void { self.p.x = 1; } }", SemaCtorSliceFieldPartialInit);
    }

    // A delegating constructor reuses the incoming self storage and hands completion back to the original caller.
    TEST(NominalTypeTest, DelegatesWithoutReadingSelfOrRunningAnExtraHook)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Counter {
    var n: i32 = 1;
    var x: i32;
    func __construct__(&self, x: i32) -> void { self.x = x + self.n; }
    func __construct__(&self) -> void { self.__construct__(5); }
    func __init__(&self) -> void { self.x += 10; }
    func read(&const self) -> i32 { return self.x; }
}
func f() -> i32 { var x = Counter(); return x.read(); }
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        const auto Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        std::size_t Delegates = 0;
        for (const auto& Module : Out.HirModules)
        {
            for (const auto* Fn : Module->functions())
            {
                if (Fn->IsDelegatingConstructor)
                {
                    ++Delegates;
                    ASSERT_EQ(Fn->RootBlock->Statements.size(), 1U);
                    const auto* Stmt = Fn->RootBlock->Statements.front();
                    ASSERT_EQ(Stmt->kind(), hir::HirStmtKind::Expr);
                    const auto* Value = static_cast<const hir::HirExprStmt*>(Stmt)->Expr;
                    ASSERT_EQ(Value->kind(), hir::HirExprKind::Construct);
                    const auto* Ctor = static_cast<const hir::HirConstructExpr*>(Value);
                    EXPECT_TRUE(Ctor->Destination.isPlace());
                    EXPECT_TRUE(Ctor->Plan.InitHooksToRun.empty());
                    EXPECT_EQ(Ctor->Plan.TargetKind, hir::ConstructTargetKind::DelegatedSelf);
                }
            }
        }
        EXPECT_EQ(Delegates, 1U);
    }

    // Delegation must precede runtime statements, cannot capture self in an argument and cannot form a cycle.
    TEST(NominalTypeTest, RejectsInvalidDelegations)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct S { func __construct__(&self) -> void { var x = 1; self.__construct__(); } }", SemaCtorDelegationNotFirstStmt);
        expectSourceDiagnostic("struct S { var n: i32; func __construct__(&self) -> void { self.__construct__(self.n); } }", SemaCtorDelegationUsesSelf);
        expectSourceDiagnostic("struct S { func __construct__(&self) -> void { self.__construct__(1); } func __construct__(&self, x: i32) -> void { self.__construct__(); } }", SemaCtorDelegationCycle);
    }

    // A reference field is bound to the supplied place before use. After delegation it cannot be initialized again.
    TEST(NominalTypeTest, BindsReferenceFieldsAtFirstInitialization)
    {
        const std::string Header = "struct Watch { const value: &i32; func __construct__(&self, n: &i32) -> void { self.value = n; } ";
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Header + "func __deinit__(&self) -> void { self.value += 1; } } func f() -> void { var x: i32 = 1; const w = Watch(x); }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectSourceDiagnostic(Header + "func __deinit__(&self) -> void { self.value += 1; } } func f() -> void { var x: i32 = 1; const w = Watch(x); _ = move(x); }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
        expectSourceDiagnostic(Header + "func __construct__(&self, n: &i32, m: &i32) -> void { self.__construct__(m); } func __deinit__(&self) -> void { self.value += 1; } } func f() -> void { var x: i32 = 1; var y: i32 = 2; const w = Watch(m = x, n = y); _ = move(x); }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
        expectSourceDiagnostic(Header + "func __construct__(&self, n: &i32, m: &i32) -> void { self.__construct__(n); self.value = m; } }", core::DiagnosticKind::SemaCtorFieldDuplicateInit);
    }

    // A tuple write, an array element and a tuple projection cannot each stand in for a complete stage-one field initialization.
    TEST(NominalTypeTest, RejectsDestructuringAndElementwiseConstruction)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct Pair { var x: i32; var y: i32; func __construct__(&self) -> void { (self.x, self.y) = (1, 2); } }", SemaCtorSliceFieldPartialInit);
        expectSourceDiagnostic("struct Row { var a: array[i32, 2]; func __construct__(&self) -> void { self.a[0] = 1; } }", SemaCtorSliceFieldPartialInit);
        expectSourceDiagnostic("struct Row { var a: tuple[i32, i32]; func __construct__(&self) -> void { self.a[0] = 1; } }", SemaCtorSliceFieldPartialInit);
    }

    // A candidate-specific literal can initialize a delegating, heap or named call. A tie between two empty views stays ambiguous.
    TEST(NominalTypeTest, ConstructorCandidatesShareContextualLiteralProbes)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
struct Row {
    var n: i32;
    func __construct__(&self, values: array[i32, 2], index: usize = 0) -> void { self.n = values[index]; }
    func __construct__(&self, values: bool) -> void { self.n = 0; }
    func __construct__(&self) -> void { self.__construct__([1, 2]); }
}
func f() -> void {
    const a = Row([1, 2]);
    const b = Row(index = 1, values = [3, 4]);
    const c = Row();
    const p = new Row([5, 6]);
    delete p;
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectSourceDiagnostic("struct V { func __construct__(&self, x: slice[i32]) -> void {} func __construct__(&self, x: slice[u32]) -> void {} } func f() -> void { _ = V([]); }", core::DiagnosticKind::SemaAmbiguousOverload);
    }

    // init-default-synth. Check uncalled defaults and prevent implicit capture of a caller's self, without hiding explicit arguments.
    TEST(NominalTypeTest, FieldDefaultsUseDeclarationContext)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct Unused { var bad: i32 = missing(); }", SemaUndefinedSymbol);
        expectSourceDiagnostic("struct S { var n: i32; var bad: i32 = self.n; func __construct__(&self) -> void { self.n = 1; } }", SemaUndefinedSymbol);
        expectSourceDiagnostic("struct Cycle { var n: i32 = Cycle().n; }", SemaDependencyCycle);
        BuiltinSemaTestHarness Invalid;
        const std::string Source = R"ink(
struct Sample { var n: i32; var other: i32 = self.n; }
struct Other { var n: i32; func clone(&self) -> Sample { return Sample(7); } }
func copy() -> Sample { return Sample(8); }
)ink";
        ASSERT_TRUE(Invalid.addSourceModule("app", Source));
        EXPECT_FALSE(Invalid.compile().Succeeded);
        INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Invalid.findUniqueDiagnostic(SemaUndefinedSymbol));
        EXPECT_EQ(core::sourceTextInRange(Source, Error->Span), "self");
        BuiltinSemaTestHarness Valid;
        ASSERT_TRUE(Valid.addSourceModule("app", R"ink(
comptime const answer: i32 = 42;
struct Sample { var n: i32; var other: i32 = answer; }
struct Other { var n: i32; func clone(&self) -> Sample { const a = Sample(self.n); return Sample(self.n, a.other); } }
)ink"));
        EXPECT_TRUE(Valid.compile().Succeeded) << Valid.dumpDiagnostics();
    }

    // A defaulted const field runs after defaulted var parameters, regardless of declaration order.
    TEST(NominalTypeTest, MixedDefaultsWarnAtTheConstructionSite)
    {
        expectSourceDiagnostic("struct S { const x: i32 = 1; var y: i32 = 2; } func f() -> void { _ = S(); }", core::DiagnosticKind::SemaWarnMixedFieldDefaults);
    }

    // Returning a local managed value transfers ownership only if no active defer still observes its slot.
    TEST(NominalTypeTest, ReturnTransferRules)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("#[nonmovable] struct P {} func f() -> P { var p = P(); return p; }", SemaReturnNonMovableVar);
        expectSourceDiagnostic("struct P { func __deinit__(&self) -> void {} } func f() -> P { var p = P(); defer { _ = &p; } return p; }", SemaReturnBlockedByDefer);
        expectSourceDiagnostic("struct P { func __deinit__(&self) -> void {} } func f() -> void { var p = P(); var q = p; }", SemaNotCopyConstructible);
    }

    // A manual move preserves automatic cleanup even for trivial fields and fixed array indices.
    TEST(NominalTypeTest, ManualMoveRequiresPlacementReconstruction)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct S { var n: i32; } func f() -> void { var s = S(1); _ = move(s.n); s.n = 4; }", SemaUnrestoredManualMove);
        expectSourceDiagnostic("func f() -> void { var a: array[i32, 2] = [1, 2]; _ = move(a[0]); _ = new[&a[1]] i32(8); }", SemaUnrestoredManualMove);
        expectSourceDiagnostic("func f() -> void { var x: i32 = 1; const p = &x; _ = move(*p); }", SemaUnrestoredManualMove);
        expectSourceDiagnostic("func f() -> void { var a: array[i32, 2] = [1, 2]; const p = &a[1]; _ = move(a[1]); _ = new[p] i32(8); }", SemaWarnManualMove);
        expectSourceDiagnostic("func f(i: usize) -> void { var a: array[i32, 2] = [1, 2]; _ = move(a[i]); }", SemaWarnManualMove);
        expectSourceDiagnostic("struct S { var n: i32; } func f() -> void { const s = S(1); _ = move(s.n); }", SemaMoveNonMovablePlace);
    }

    // A deferred placement new discharges the obligation only on exits where it was registered.
    TEST(NominalTypeTest, ManualMoveUsesCleanupPrefix)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("func f() -> void { var x: i32 = 4; const p = &x; _ = move(*p); defer { _ = new[p] i32(1); } }", SemaWarnManualMove);
        expectSourceDiagnostic("func f(c: bool) -> void { var x: i32 = 4; const p = &x; _ = move(*p); if (c) { return; } defer { _ = new[p] i32(1); } }", SemaUnrestoredManualMove);
    }

    // The invalidation stays paired with the original borrow across a join and a delayed writeback.
    TEST(NominalTypeTest, InvalidatedDirectAliasesHaveBothOrigins)
    {
        using enum core::DiagnosticKind;
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(c: bool) -> void { var x = 3; const p = &x; if (c) { _ = move(x); } _ = *p; }"));
        ASSERT_FALSE(Harness.compile().Succeeded);
        ASSERT_TRUE(Harness.hasDiagnostic(SemaInvalidatedAliasAccess)) << Harness.dumpDiagnostics();
        for (const auto& Diagnostic : Harness.Collector.diagnostics())
        {
            if (Diagnostic.Kind == SemaInvalidatedAliasAccess)
            {
                ASSERT_EQ(Diagnostic.Related.size(), 2U);
                EXPECT_EQ(Diagnostic.Related[0].Kind, core::DiagnosticRelatedKind::BorrowedHere);
                EXPECT_EQ(Diagnostic.Related[1].Kind, core::DiagnosticRelatedKind::FirstMovedHere);
            }
        }
        expectSourceDiagnostic("func f() -> void { var x = 3; const p = &x; *p = move(x); }", SemaInvalidatedAliasAccess);
        expectSourceDiagnostic("func f() -> void { var x: i32 = 3; const p = &x; _ = move(*p); _ = new[p] i32(2); _ = *p; }", SemaInvalidatedAliasAccess);
        expectSourceDiagnostic("func f() -> void { var x = 3; const p = &x; defer { _ = *p; } _ = move(x); }", SemaInvalidatedAliasAccess);
        expectSourceDiagnostic("func f() -> void { var x = 3; var p = &x; defer { _ = *p; } _ = move(x); }", SemaWarnDanglingDeferAlias);
    }

    // A known disjoint branch leaves x vacant. A rebindable pointer may still designate its storage.
    TEST(NominalTypeTest, DistinguishesDisjointAndUncertainPlacement)
    {
        expectSourceDiagnostic("func f(b: bool) -> void { var x: i32 = 1; var y: i32 = 2; var z: i32 = 3; const p = if (b) &y else &z; _ = move(*(&x)); _ = new[p] i32(4); }", core::DiagnosticKind::SemaUnrestoredManualMove);
        BuiltinSemaTestHarness Fixed;
        ASSERT_TRUE(Fixed.addSourceModule("app", "func f(b: bool) -> void { var x: i32 = 1; var y: i32 = 2; const p = if (b) &x else &y; _ = move(*(&x)); _ = new[p] i32(4); }"));
        const auto Output = Fixed.compile();
        EXPECT_FALSE(Output.Succeeded);
        EXPECT_TRUE(Output.HirModules.empty());
        EXPECT_EQ(Fixed.countDiagnostic(core::DiagnosticKind::SemaUnrestoredManualMove), 1U) << Fixed.dumpDiagnostics();
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(b: bool) -> void { var x: i32 = 1; var y: i32 = 2; var p = if (b) &x else &y; _ = move(*(&x)); _ = new[p] i32(4); }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnrestoredManualMove));
        BuiltinSemaTestHarness Unknown;
        ASSERT_TRUE(Unknown.addSourceModule("app", "func f(p: *i32) -> void { var x: i32 = 1; _ = move(*(&x)); _ = new[p] i32(4); }"));
        EXPECT_TRUE(Unknown.compile().Succeeded) << Unknown.dumpDiagnostics();
        EXPECT_FALSE(Unknown.hasDiagnostic(core::DiagnosticKind::SemaUnrestoredManualMove));
    }

    // Only the complete binding regains its former direct borrows after a binding move and assignment.
    TEST(NominalTypeTest, RebindingDistinguishesCompleteObjectAndProjection)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f() -> i32 { var x: i32 = 3; const p = &x; _ = move(x); x = 8; return *p; }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectSourceDiagnostic("struct S { var n: i32; } func f() -> i32 { var x = S(3); const p = &x.n; _ = move(x); x = S(8); return *p; }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
        expectSourceDiagnostic("func f() -> i32 { var x:i32=1; const p=&x; _=move(x); _=new[p] i32(2); return x; }", core::DiagnosticKind::SemaUseAfterMove);
        expectSourceDiagnostic("struct S { var n:i32; } func f() -> i32 { var x=S(1); const p=&x; const q=&x.n; _=move(x); _=new[p] S(2); return *q; }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
    }

    // Components shadow old declarations simultaneously. Rest bindings preserve zero and singleton tuple types.
    TEST(NominalTypeTest, NestedTupleBindingHasOneSnapshot)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func swap() -> i32 {
    var (x, y): tuple[i32, i32] = (1, 2);
    const (x, middle..., (y, z)) = (y, x, (x, y));
    const (first, empty...) = middle;
    const unit: tuple[] = empty;
    return x * 100 + y * 10 + z + first;
}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectSourceDiagnostic("func f() -> void { const (x, (y, x)) = (1, (2, 3)); }", core::DiagnosticKind::SemaDuplicateDeclaration);
        expectSourceDiagnostic("func f() -> void { var (x, y) = (1, 2, 3); }", core::DiagnosticKind::SemaTypeMismatch);
        expectSourceDiagnostic("func f(p: tuple[i32, i32]) -> void { const (a, b): &tuple[i32, i32] = p; }", core::DiagnosticKind::SemaInvalidReferenceTypePosition);
    }

    // Moving the entire guard makes its counter projection unavailable in the inner scope.
    TEST(NominalTypeTest, RejectsProjectionAfterWholeObjectMove)
    {
        expectSourceDiagnostic(R"ink(struct Guard {
    var counter: *i32;

    func __deinit__(&self) -> void {
        *self.counter += 1;
    }
}

#[abi("C")] #[linkExport("ink_drop")]
func checkDrop(x: i32) -> i32 {
    var n: i32 = 0;
    var seen: i32 = 0;
    {
        var first = Guard(&n);
        {
            var second = move(first);
            _ = first.counter;
            *second.counter = x;
        }
        seen = n;
    }
    return 10 * seen + n;
})ink",
                               core::DiagnosticKind::SemaUseAfterMove);
    }
} // namespace ink::sema::test
