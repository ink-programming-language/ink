#include "sema_test_helpers.h"
#include "../../lib/sema/check/candidate_batch.h"

#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"

namespace ink::sema::test
{
    // mem-move-assign: no spelling can extract the compiler-bound source borrow.
    TEST(ProtocolQueryTest, RejectsExplicitMoveAssignment)
    {
        using enum core::DiagnosticKind;
        const std::string Record = "struct R { func __move_assign__(&self, other: &Self) -> void {} } ";
        expectSourceDiagnostic(Record + "func f(x: &R, y: &R) -> void { x.__move_assign__(y); }", SemaExplicitMoveAssignCall);
        expectSourceDiagnostic(Record + "func f(x: &R) -> void { _ = x.__move_assign__; }", SemaExplicitMoveAssignCall);
        expectSourceDiagnostic(Record + "func f(x: &R, y: &R) -> void { R.__move_assign__(x, y); }", SemaExplicitMoveAssignCall);
        expectSourceDiagnostic("#[nonmovable] struct R { func __assign__(&self, other: &const Self) -> void {} } func f(x: &R, y: &R) -> void { x.__assign__(y); }", SemaNotCopyAssignable);
    }

    // mem-union-pod: removing an active member leaves the union initialized,
    // whereas a vacancy inside a live member still needs reconstruction.
    TEST(ProtocolQueryTest, DistinguishesInactiveUnionsFromVacantFields)
    {
        using enum core::DiagnosticKind;
        const std::string Records = "struct Part { var n: i32; } union U { var n: i32; var p: Part; } ";
        expectSourceDiagnostic(Records + "func f() -> void { var u = U(n = 1); _ = move(u.n); }", SemaWarnManualMove);
        expectSourceDiagnostic(Records + "func f() -> void { var u = U(p = Part(7)); _ = move(u.p.n); }", SemaUnrestoredManualMove);
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Records + "struct R { var u: U; func __move_assign__(&self, other: &Self) -> void { other.u.n.__deinit__(); } } func f() -> void { var u = U(n = 1); const p = &u.n; (*p).__deinit__(); }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // mem-raii-assign and mem-move-assign: protect the destination continuously
    // and inspect source borrows and field vacancies after each exit's defers.
    TEST(ProtocolQueryTest, ChecksAssignmentLifetimeAcrossExits)
    {
        using enum core::DiagnosticKind;
        const std::string Method = "struct R { var ptr: *i32; var n: i32; func __move_assign__(&self, other: &Self) -> void { ";
        expectSourceDiagnostic(Method + "self.__deinit__(); _ = new[&self] R(other.ptr, 1); } }", SemaAssignmentLifetimeViolation);
        expectSourceDiagnostic("struct R { var n: i32; func __assign__(&self, other: &const Self) -> void { const address = &self; _ = new[address] R(1); } }", SemaAssignmentLifetimeViolation);
        expectSourceDiagnostic(Method + "if (other.n == 1) { self.ptr = &other.n; return; } } }", SemaMoveAssignContractViolation);
        expectSourceDiagnostic(Method + "const alias = &other.n; self.ptr = alias; } }", SemaMoveAssignContractViolation);
        expectSourceDiagnostic(Method + "self.ptr = new[&other.n] i32(0); } }", SemaMoveAssignContractViolation);
        expectSourceDiagnostic("struct Part { var ptr: *i32; } struct R { var p: Part; var n: i32; func __move_assign__(&self, other: &Self) -> void { self.p.__deinit__(); _ = new[&self.p] Part(&other.n); } }", SemaMoveAssignContractViolation);
        expectSourceDiagnostic(Method + "other.n.__deinit__(); other.n = 2; } }", SemaMoveAssignContractViolation);
        expectSourceDiagnostic(Method + "self.n = move(other.n); } }", SemaMoveAssignContractViolation);
        expectSourceDiagnostic(Method + "_ = move(other); } }", SemaMoveNonMovablePlace);

        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Method + R"ink(
    self.ptr = &other.n;
    defer { self.ptr = other.ptr; }
    if (other.n > 0) {
        defer { _ = new[&other.n] i32(0); }
        self.n = move(other.n);
        return;
    }
    self.n.__deinit__();
    _ = new[&self.n] i32(1);
} }
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // drop-raii-aggregate: destruction is available on scalar mutable places
    // and rejects a const, temporary, packed or argument-bearing receiver.
    TEST(ProtocolQueryTest, ChecksExplicitDestruction)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("func f() -> void { const x = 7; x.__deinit__(); }", SemaInvalidPlaceWriteOrMutBorrow);
        expectSourceDiagnostic("struct R {} func f() -> void { R().__deinit__(); }", SemaInvalidPlaceWriteOrMutBorrow);
        expectSourceDiagnostic("func f(x: &i32) -> void { x.__deinit__(1); }", SemaNoMatchingOverload);
        expectSourceDiagnostic("func f(x: &i32) -> void { x.__deinit__()(); }", SemaExprNotCallableIndexableOrDeref);
        expectSourceDiagnostic("#[packed] struct R { var x: u8; var n: i32; } func f(x: &R) -> void { x.n.__deinit__(); }", SemaPackedUnalignedAccessForbidden);
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", "public func f(x: *i32) -> void { x->__deinit__(); _ = new[x] i32(12); }");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Owner = Harness.findDecl(*Module, "f");
        ASSERT_TRUE(Owner);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Owner});
        ASSERT_TRUE(Body && Body->RootBlock && !Body->RootBlock->Statements.empty());
        const auto* Statement = hir::dynCast<hir::HirExprStmt>(Body->RootBlock->Statements.front());
        ASSERT_TRUE(Statement);
        const auto* Drop = hir::dynCast<hir::HirExplicitDeinitExpr>(Statement->Expr);
        ASSERT_TRUE(Drop && Drop->PlaceExpr);
        EXPECT_EQ(Drop->PlaceExpr->kind(), hir::HirExprKind::Deref);
        EXPECT_EQ(Drop->PlaceExpr->category(), hir::PlaceCategory::MutablePlace);
    }

    // mem-raii-assign: the operation depends on the state after RHS
    // evaluation. An available copy assignment accepts an owned fallback.
    TEST(ProtocolQueryTest, SelectsAssignmentProtocolsAtTheWritePoint)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Counter {
    var n: i32;
    func __assign__(&self, other: &const Self) -> void { self.n += other.n; }
    func __deinit__(&self) -> void {}
}
public func run(live: bool) -> i32 {
    var x: Counter;
    if (live) { x = Counter(1); }
    x = Counter(2);
    x = move(x);
    return x.n;
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "run");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body && Body->RootBlock);
        const auto Statements = Body->RootBlock->Statements;
        ASSERT_EQ(Statements.size(), 4U);
        const auto* Branch = hir::dynCast<hir::HirIfStmt>(Statements[0]);
        ASSERT_TRUE(Branch && Branch->ThenBlock);
        ASSERT_EQ(Branch->ThenBlock->Statements.size(), 1U);
        const auto* First = hir::dynCast<hir::HirAssignStmt>(Branch->ThenBlock->Statements.front());
        const auto* Both = hir::dynCast<hir::HirAssignStmt>(Statements[1]);
        const auto* Rebuild = hir::dynCast<hir::HirAssignStmt>(Statements[2]);
        ASSERT_TRUE(First && Both && Rebuild);
        EXPECT_EQ(First->Mode, hir::AssignmentMode::FirstOrRebuildInit);
        EXPECT_EQ(Both->Mode, hir::AssignmentMode::ConditionalInitOrUpdate);
        EXPECT_EQ(Both->Plan.Init, hir::AssignmentInitKind::Direct);
        EXPECT_EQ(Both->Plan.Update.Kind, hir::AssignmentUpdateKind::CopyAssign);
        EXPECT_TRUE(Both->Plan.Update.Method.valid());
        EXPECT_TRUE(Both->Plan.TargetDropFlag.valid());
        EXPECT_EQ(First->Plan.TargetDropFlag, Both->Plan.TargetDropFlag);
        ASSERT_TRUE(Both->Plan.OwnedSourceSlot.valid());
        ASSERT_EQ(Both->StmtTemporaries.size(), 1U);
        EXPECT_EQ(Both->StmtTemporaries[0].Slot, Both->Plan.OwnedSourceSlot);
        EXPECT_TRUE(Both->StmtTemporaries[0].ConditionFlag.valid());
        EXPECT_EQ(Rebuild->Mode, hir::AssignmentMode::FirstOrRebuildInit);
        EXPECT_EQ(Rebuild->Plan.TargetDropFlag, Both->Plan.TargetDropFlag);
        EXPECT_EQ(Rebuild->Plan.Update.Kind, hir::AssignmentUpdateKind::None);
        EXPECT_FALSE(Rebuild->Plan.OwnedSourceSlot.valid());
    }

    // mem-raii-assign: delayed initialization, live lvalue updates and
    // live rvalue updates diagnose the precise operation that is unavailable.
    TEST(ProtocolQueryTest, ReportsMissingAssignmentProtocols)
    {
        using enum core::DiagnosticKind;
        const std::string Header = "struct Owner { var n: i32; func __deinit__(&self) -> void {} } ";
        expectSourceDiagnostic(Header + "func f(a: Owner) -> void { var x: Owner; x = a; }", SemaNotCopyConstructible);
        expectSourceDiagnostic(Header + "func f(a: Owner) -> void { var x = Owner(1); x = a; }", SemaNotCopyAssignable);
        expectSourceDiagnostic(Header + "func f() -> void { var x = Owner(1); x = Owner(2); }", SemaNotMoveAssignable);
        expectSourceDiagnostic(Header + "func f(c: bool) -> void { var x: Owner; if (c) { x = Owner(1); } x = Owner(2); }", SemaNotMoveAssignable);
    }

    // mem-copy-protocol and init-syntax-scope: invalid declarations must fail before an expression could select them.
    TEST(ProtocolQueryTest, InvalidMethodDeclarationsAndCopies)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("#[noncopyable] struct Owner { func __assign__(&self, other: &const Self) -> void {} }", SemaNonCopyableWithCopyProtocol);
        expectSourceDiagnostic("enum E { case A; func __eq__(&const self, other: &const Self) -> bool { return true; } }", SemaEnumEqProtocolForbidden);
        expectSourceDiagnostic("struct S { func __construct__(&self, other: Self) -> void {} }", SemaSameTypeConstructor);
        expectSourceDiagnostic("#[noncopyable] struct Owner {} func copy(x: Owner) -> void { const a = [x; 2]; }", SemaNotCopyConstructible);
    }

    // mem-copy-protocol: distinguish explicit-only, const-field, noncopyable and move-fallback behavior from trivial copying.
    TEST(ProtocolQueryTest, LifecyclePredicatesFollowActualOperationRules)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Plain { var n: i32; }
struct Fixed { const n: i32; }
struct Owner { func __deinit__(&self) -> void {} }
struct AssignOnly { func __assign__(&self, other: &const Self) -> void {} }
#[noncopyable] struct Token { var n: i32; }
#[nonmovable] struct Pinned { var n: i32; }
using Alias = Plain;
comptime const ok: bool = isCopyConstructible(Alias) && isCopyAssignable(Plain) && isMoveAssignable(Plain);
comptime const fixed: bool = isCopyConstructible(Fixed) && !isCopyAssignable(Fixed) && !isMoveAssignable(Fixed);
comptime const owner: bool = !isCopyConstructible(Owner) && !isMoveAssignable(Owner);
comptime const fallback: bool = !isCopyConstructible(AssignOnly) && isCopyAssignable(AssignOnly) && isMoveAssignable(AssignOnly);
comptime const token: bool = !isCopyConstructible(Token) && !isCopyAssignable(Token) && isMoveAssignable(Token);
comptime const pinned: bool = !isMovable(Pinned) && !isCopyConstructible(Pinned) && !isMoveAssignable(Pinned);
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        for (const auto* Name : {"ok", "fixed", "owner", "fallback", "token", "pinned"})
        {
            const auto Def = Harness.findDecl(*Mod, Name);
            ASSERT_TRUE(Def) << Name;
            const auto Value = Harness.Session->findComptimeConstVal(*Def, nullptr);
            ASSERT_TRUE(Value) << Name;
            EXPECT_TRUE(Harness.Session->constValPool().get(*Value).boolValue()) << Name;
        }
    }

    // mem-move-assign. Both a pinned type and its array depend on the nominal facts behind a negative result.
    TEST(ProtocolQueryTest, PinnedAssignmentRecordsNegativeInputs)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", "#[nonmovable] struct Pinned { var n: i32; }");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto Services = Harness.Driver->passes();
        const auto Def = Harness.findDecl(*Module, "Pinned");
        ASSERT_TRUE(Def);
        const auto Pinned = Session.typeTable().findNominal(*Def);
        ASSERT_TRUE(Pinned);
        const auto Array = Session.typeTable().internArray(*Pinned, 2U);
        const auto Key = QueryKey::makeProtocol(ProtocolOpKind::MoveAssignable, *Pinned, *Module);
        const auto Outer = QueryKey::makeProtocol(ProtocolOpKind::MoveAssignable, Array, *Module);
        EXPECT_EQ(Services.Checker.queryProtocol(ProtocolOpKind::MoveAssignable, Array, *Module), false);
        EXPECT_EQ(Session.findProtocolCapability(Key), false);
        EXPECT_FALSE(Session.queryEngine().dependenciesOf(Key).empty());
        Session.queryEngine().invalidateSubgraph(QueryKey::makeType(QueryKind::NominalInfoBuild, *Pinned));
        EXPECT_FALSE(Session.findProtocolCapability(Key));
        EXPECT_FALSE(Session.findProtocolCapability(Outer));
    }

    // mem-union-pod. Owned union assignment transfers storage once, without permitting copies or overwriting const leaves.
    TEST(ProtocolQueryTest, UnionTransferDoesNotRequireCopy)
    {
        const std::string Records = "enum E { case A; } union U { var n: i32; var e: E; } ";
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", Records + R"ink(
comptime const ok: bool = isMoveAssignable(U) && !isCopyAssignable(U) && !isCopyConstructible(U);
func f() -> i32 { var u = U(n = 1); u = U(n = 2); return u.n; }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "ok");
        ASSERT_TRUE(Def);
        const auto Value = Harness.Session->findComptimeConstVal(*Def, nullptr);
        ASSERT_TRUE(Value);
        EXPECT_TRUE(Harness.Session->constValPool().get(*Value).boolValue());
        expectSourceDiagnostic(Records + "func f() -> void { var u = U(n = 1); var t = U(n = 2); u = t; }", core::DiagnosticKind::SemaNotCopyAssignable);
        expectSourceDiagnostic("struct Fixed { const n: i32; } union Slot { var n: i32; var child: array[Fixed, 1]; } func f() -> void { var u = Slot(n = 1); u = Slot(n = 2); }", core::DiagnosticKind::SemaNotMoveAssignable);
    }

    // op-comparison-query: test lookup, borrowed versus owned arguments, independent order operators and absence without calling the method.
    TEST(ProtocolQueryTest, ComparisonProbesCheckSelectedArgumentCopy)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Empty {}
struct Ordered {
    func __lt__(&const self, other: &const Self) -> bool { return false; }
    func __eq__(&const self, other: &const Self) -> bool { return false; }
}
#[noncopyable] struct Owned {
    func __eq__(&const self, other: Self) -> bool { return true; }
}
struct ViaExtend { var n:i32; }
extend ViaExtend {
    public func __eq__(&const self, other:&const ViaExtend)->bool {return self.n == other.n;}
}
struct Generic {
    template[T:type] public func __eq__(&const self, other:&const T)->bool {return true;}
}
template[T:type] struct Box {
    public func __eq__(&const self, other:&const Self)->bool {return true;}
}
comptime const viaExtension: bool = hasEq(ViaExtend);
comptime const viaGeneric: bool = hasEq(Generic);
comptime const viaInstance: bool = hasEq(Box[i32]);
comptime const scalar: bool = hasLt(i32) && hasGe(char) && hasEq(bool) && !hasGt(bool);
comptime const absent: bool = !hasEq(Empty) && !hasLe(Ordered) && !hasGe(Ordered);
comptime const borrowed: bool = hasEq(Ordered) && hasLt(Ordered);
comptime const blocked: bool = !hasEq(Owned);
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        for (const auto* Name : {"scalar", "absent", "borrowed", "blocked", "viaExtension", "viaGeneric", "viaInstance"})
        {
            const auto Def = Harness.findDecl(*Mod, Name);
            ASSERT_TRUE(Def) << Name;
            const auto Value = Harness.Session->findComptimeConstVal(*Def, nullptr);
            ASSERT_TRUE(Value) << Name;
            EXPECT_TRUE(Harness.Session->constValPool().get(*Value).boolValue()) << Name;
        }
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaNotCopyConstructible));
    }

    // op-comparison-query: use distinct types to expose swapped form bindings and reject unknown query codes before caching.
    TEST(ProtocolQueryTest, StableCapabilityCodesAndBindings)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
comptime const ok: bool = isCopyConstructible(i8) && isCopyAssignable(i16) && hasEq(i32) && hasLt(i64) && hasLe(u8) && hasGt(u16) && hasGe(u32) && isMoveAssignable(u64);
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto Services = Harness.Driver->passes();
        const auto& Types = Session.typeTable();
        using enum ProtocolOpKind;
        using enum hir::Signedness;
        const QueryKey Expected[] = {
            QueryKey::makeProtocol(CopyConstructible, Types.builtinInt(8U, Signed), *Module),
            QueryKey::makeProtocol(CopyAssignable, Types.builtinInt(16U, Signed), *Module),
            QueryKey::makeProtocol(HasEq, Types.builtinInt(32U, Signed), *Module),
            QueryKey::makeProtocol(HasLt, Types.builtinInt(64U, Signed), *Module),
            QueryKey::makeProtocol(HasLe, Types.builtinInt(8U, Unsigned), *Module),
            QueryKey::makeProtocol(HasGt, Types.builtinInt(16U, Unsigned), *Module),
            QueryKey::makeProtocol(HasGe, Types.builtinInt(32U, Unsigned), *Module),
            QueryKey::makeProtocol(MoveAssignable, Types.builtinInt(64U, Unsigned), *Module),
        };
        for (std::size_t Code = 0; Code < std::size(Expected); ++Code)
        {
            const auto& Key = Expected[Code];
            EXPECT_EQ(Key.SubOpCode, Code);
            EXPECT_EQ(Session.findProtocolCapability(Key), true) << Code;
            EXPECT_EQ(Services.Checker.queryProtocol(static_cast<ProtocolOpKind>(Code), Key.TargetType, *Module), true) << Code;
        }
        for (const auto Invalid : {Count, static_cast<ProtocolOpKind>(255U)})
        {
            const auto Key = QueryKey::makeProtocol(Invalid, Types.builtinBool(), *Module);
            EXPECT_FALSE(Services.Checker.queryProtocol(Invalid, Key.TargetType, *Module).has_value());
            EXPECT_FALSE(Session.findProtocolCapability(Key).has_value());
            EXPECT_EQ(Session.queryEngine().statusOf(Key), QueryStatus::NotStarted);
        }

        BuiltinSemaTestHarness Shadow;
        ASSERT_TRUE(Shadow.addSourceModule("app", "func hasEq(x: i32) -> i32 { return x; } public func run() -> i32 { return hasEq(42); }"));
        EXPECT_TRUE(Shadow.compile().Succeeded) << Shadow.dumpDiagnostics();
    }

    // arch-sema-query: retain separate operation, accessing module and definition module keys, including negative results.
    TEST(ProtocolQueryTest, VisibilityAndSelectiveInvalidation)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "struct Item { private func __eq__(&const self, rhs: &const Self) -> bool { return false; } }");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto Services = Harness.Driver->passes();
        const auto Def = Harness.findDecl(*Mod, "Item");
        ASSERT_TRUE(Def);
        const auto Type = Session.typeTable().findNominal(*Def);
        ASSERT_TRUE(Type);
        const ModuleId Outside{Mod->Index + 1U};
        const auto& Origin = Session.findLoadedDeclHeader(*Def)->Origin;
        const auto Check = [&](const QueryKey& Key)
        {
            return Services.Checker.queryProtocol(static_cast<ProtocolOpKind>(Key.SubOpCode), Key.TargetType, Key.QueryingModule, Key.TemplateDefModule, Origin.Source, Origin.Span);
        };
        using enum ProtocolOpKind;
        const auto Own = QueryKey::makeProtocol(HasEq, *Type, *Mod);
        const auto Foreign = QueryKey::makeProtocol(HasEq, *Type, Outside);
        const auto Template = QueryKey::makeProtocol(HasEq, *Type, *Mod, Outside);
        const auto Copy = QueryKey::makeProtocol(CopyConstructible, *Type, *Mod);
        EXPECT_EQ(Check(Own), true);
        EXPECT_EQ(Check(Foreign), false);
        EXPECT_EQ(Check(Template), true);
        EXPECT_EQ(Check(Copy), true);
        auto& Engine = Session.queryEngine();
        Engine.invalidateSubgraph(Own);
        EXPECT_FALSE(Session.findProtocolCapability(Own));
        EXPECT_EQ(Session.findProtocolCapability(Foreign), false);
        EXPECT_EQ(Session.findProtocolCapability(Template), true);
        EXPECT_EQ(Session.findProtocolCapability(Copy), true);
        EXPECT_EQ(Check(Own), true);
        Engine.invalidateSubgraph(Own);
        {
            // Model a restored completed query whose payload was not available.
            QueryGuard MissingPayload(Engine, Own, Origin.Source, Origin.Span);
            ASSERT_EQ(MissingPayload.enterResult(), QueryEnterResult::Entered);
            EXPECT_EQ(MissingPayload.finish(QueryOutcome::Success), QueryStatus::Completed);
        }
        EXPECT_EQ(Engine.statusOf(Own), QueryStatus::Completed);
        EXPECT_EQ(Check(Own), true);
        EXPECT_EQ(Session.findProtocolCapability(Own), true);
    }

    // arch-sema-candidate-results: discard tentative nested results together, retaining them only for a selected path.
    TEST(ProtocolQueryTest, CandidateLocalAnswersAndDependencies)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto Services = Harness.Driver->passes();
        const auto Type = Session.typeTable().builtinBool();
        const auto Array = Session.typeTable().internArray(Type, 0U);
        const ModuleId From{0U};
        const auto Root = QueryKey::makeProtocol(ProtocolOpKind::HasEq, Array, From);
        const auto Leaf = QueryKey::makeProtocol(ProtocolOpKind::HasEq, Type, From);
        for (const bool Selected : {false, true})
        {
            CandidateDiagnostics Candidate;
            {
                CandidateEffectScope Scope(Session.diagEmitter(), Candidate);
                EXPECT_EQ(Services.Checker.queryProtocol(ProtocolOpKind::HasEq, Array, From), true);
                EXPECT_EQ(Session.findProtocolCapability(Root), true);
                EXPECT_EQ(Session.findProtocolCapability(Leaf), true);
            }
            Session.queryEngine().finishCandidateEffects(Candidate, Selected);
            EXPECT_EQ(Session.findProtocolCapability(Root).has_value(), Selected);
            EXPECT_EQ(Session.findProtocolCapability(Leaf).has_value(), Selected);
        }
        Session.queryEngine().invalidateSubgraph(Leaf);
        EXPECT_FALSE(Session.findProtocolCapability(Root));
        EXPECT_FALSE(Session.findProtocolCapability(Leaf));
    }

    // arch-sema-candidate-results: an invalidated child or losing read forces a fresh decision before a winner can publish.
    TEST(ProtocolQueryTest, RetriesInvalidatedCandidateVersions)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        auto& Emitter = Session.diagEmitter();
        auto Services = Harness.Driver->passes();
        const auto Type = Session.typeTable().builtinBool();
        const auto Array = Session.typeTable().internArray(Type, 0U);
        const ModuleId From{0U};
        const auto Root = QueryKey::makeProtocol(ProtocolOpKind::HasEq, Array, From);
        const auto Leaf = QueryKey::makeProtocol(ProtocolOpKind::HasEq, Type, From);
        const auto Input = QueryKey::makeDecl(QueryKind::DeclSignature, {0U, 1U});
        CandidateDiagnostics Candidate;
        {
            CandidateEffectScope Scope(Emitter, Candidate);
            ASSERT_EQ(Services.Checker.queryProtocol(ProtocolOpKind::HasEq, Array, From), true);
            ASSERT_EQ(Session.findProtocolCapability(Leaf), true);
            Emitter.reportWarning<core::DiagnosticKind::SemaWarnUnusedVariable>({}, {}, "stale");
        }
        ASSERT_EQ(Candidate.Warnings.size(), 1U);
        Engine.invalidateSubgraph(Leaf);
        EXPECT_FALSE(Engine.finishCandidateEffects(Candidate, true));
        EXPECT_TRUE(Candidate.Warnings.empty());
        EXPECT_FALSE(Session.findProtocolCapability(Leaf).has_value());
        EXPECT_FALSE(Session.findProtocolCapability(Root).has_value());
        EXPECT_EQ(Engine.statusOf(Root), QueryStatus::NotStarted);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable), 0U);

        // Two versions of the same key have different inputs. The inner
        // consumer reads the version transferred to its parent by an earlier trial.
        CandidateDiagnostics Outer;
        CandidateDiagnostics Reader;
        CandidateDiagnostics Sibling;
        {
            CandidateEffectScope Parent(Emitter, Outer);
            CandidateDiagnostics Inner;
            {
                CandidateEffectScope Trial(Emitter, Inner);
                QueryGuard Guard(Engine, Leaf, {}, {});
                Engine.recordDependency(Input, {}, {});
                Session.storeProtocolCapability(Leaf, false);
                ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
            }
            ASSERT_TRUE(Engine.finishCandidateEffects(Inner, true));
            CandidateEffectScope Trial(Emitter, Reader);
            ASSERT_EQ(Services.Checker.queryProtocol(ProtocolOpKind::HasEq, Array, From), false);
        }
        {
            CandidateEffectScope Trial(Emitter, Sibling);
            ASSERT_EQ(Services.Checker.queryProtocol(ProtocolOpKind::HasEq, Array, From), true);
        }
        Engine.invalidateSubgraph(Input);
        EXPECT_TRUE(Engine.candidateNeedsRetry(Outer));
        EXPECT_TRUE(Engine.candidateNeedsRetry(Reader));
        EXPECT_FALSE(Engine.candidateNeedsRetry(Sibling));
        EXPECT_FALSE(Engine.finishCandidateEffects(Reader, false));
        EXPECT_FALSE(Engine.finishCandidateEffects(Outer, true));
        ASSERT_TRUE(Engine.finishCandidateEffects(Sibling, true));
        EXPECT_EQ(Session.findProtocolCapability(Root), true);
        ASSERT_EQ(Engine.dependenciesOf(Root).size(), 1U);
        EXPECT_EQ(Engine.dependenciesOf(Root).front().Callee, Leaf);
        EXPECT_EQ(Engine.dependenciesOf(Root).front().Version, 0U);

        // The losing candidate reads a committed result. A retry must suppress
        // even the winner's warning, then allow a different winner to publish.
        for (const bool Retry : {false, true})
        {
            CandidateBatch Batch{Engine, {}};
            auto& First = Batch.Pending.emplace_back();
            auto& Second = Batch.Pending.emplace_back();
            {
                CandidateEffectScope Trial(Emitter, First);
                Emitter.reportWarning<core::DiagnosticKind::SemaWarnUnusedVariable>({}, {}, "first");
            }
            {
                CandidateEffectScope Trial(Emitter, Second);
                ASSERT_EQ(Services.Checker.queryProtocol(ProtocolOpKind::HasEq, Array, From), true);
            }
            Engine.invalidateSubgraph(Retry ? Input : Leaf);
            EXPECT_EQ(Batch.needsRetry(), !Retry);
            EXPECT_EQ(Batch.finish(Retry ? &Second : &First), Retry);
            EXPECT_EQ(Session.findProtocolCapability(Root).has_value(), Retry);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable), 0U);
        }
    }

    // basic-decl-order: a cycle is a hard query failure, never a cacheable negative answer.
    TEST(ProtocolQueryTest, RecursiveQueryReportsCycleOnce)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto Services = Harness.Driver->passes();
        const auto Type = Session.typeTable().builtinBool();
        const ModuleId From{0U};
        const auto Source = Harness.Sources.tryAddSource("cycle.ink", "hasEq(bool)");
        ASSERT_TRUE(Source);
        const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(11U)};
        const auto Key = QueryKey::makeProtocol(ProtocolOpKind::HasEq, Type, From);
        QueryGuard Outer(Session.queryEngine(), Key, *Source, Span);
        ASSERT_EQ(Outer.enterResult(), QueryEnterResult::Entered);
        EXPECT_FALSE(Services.Checker.queryProtocol(ProtocolOpKind::HasEq, Type, From, {}, *Source, Span));
        EXPECT_EQ(Outer.finish(QueryOutcome::Success), QueryStatus::Failed);
        EXPECT_FALSE(Session.findProtocolCapability(Key));
        INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaProtocolQueryCycle));
        EXPECT_STREQ(Error->code(), "INK-S0153");
        EXPECT_EQ(Error->Span, Span);
    }
} // namespace ink::sema::test
