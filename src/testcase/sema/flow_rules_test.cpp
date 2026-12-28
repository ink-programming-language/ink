#include "sema_test_helpers.h"

#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/flow/flow_analyzer.h"

#include <algorithm>
#include <string>
#include <vector>

namespace ink::sema::test
{
    namespace
    {
        struct BorrowSample
        {
                core::SourceRange Range;
                std::size_t Alternatives;
                std::size_t Total;
        };

        SemaSessionOptions observeBorrows(std::vector<BorrowSample>& Samples)
        {
            SemaSessionOptions Options;
            Options.ObserveBorrowCheck = [&](core::SourceRange Range, std::size_t Alternatives, std::size_t Total)
            {
                Samples.push_back({Range, Alternatives, Total});
            };
            return Options;
        }
    } // namespace

    // escape-lifetime. At the first read, twenty independent source choices have two live alternatives each.
    TEST(SemaFlowRulesTest, MeasuresLiveBorrowRecordsAtEachSourceRead)
    {
        for (const bool Shared : {false, true})
        {
            SCOPED_TRACE(Shared);
            std::string Text = "func observe(c: array[bool, 20]) -> void {";
            if (Shared)
            {
                Text += "var x: i32 = 1; var y: i32 = 2;";
            }
            for (unsigned I = 0; I < 20U; ++I)
            {
                const auto N = std::to_string(I);
                if (Shared)
                {
                    Text += "const p" + N + " = if (c[" + N + "]) &x else &y;";
                }
                else
                {
                    Text += "var x" + N + ": i32 = 1; const p" + N + " = &x" + N + ";";
                    Text += "if (c[" + N + "]) { _ = move(x" + N + "); }";
                }
            }
            for (unsigned I = 0; I < 20U; ++I)
            {
                Text += "_ = *p" + std::to_string(I) + ";";
            }
            Text += "}";
            std::vector<BorrowSample> Samples;
            SemaTestHarness Harness(makeTestTarget(), observeBorrows(Samples));
            bindTestBuiltins(*Harness.Session);
            ASSERT_TRUE(Harness.addSourceModule("app", Text));
            EXPECT_EQ(Harness.compile().Succeeded, Shared) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaInvalidatedAliasAccess), Shared ? 0U : 20U) << Harness.dumpDiagnostics();
            ASSERT_EQ(Samples.size(), 20U);
            for (std::size_t I = 0; I < Samples.size(); ++I)
            {
                EXPECT_EQ(core::sourceTextInRange(Text, Samples[I].Range), "*p" + std::to_string(I));
                EXPECT_EQ(Samples[I].Alternatives, 2U);
                EXPECT_EQ(Samples[I].Total, (20U - I) * 2U);
            }
        }
    }

    // escape-lifetime. A late const pointer observes only moves on the edge that assigned that pointer.
    TEST(SemaFlowRulesTest, DelayedConstantPointerPreservesBranchCorrelation)
    {
        for (const bool Invalidate : {false, true})
        {
            const std::string Text = std::string("func choose(c: bool) -> i32 { var x: i32 = 1; var y: i32 = 2; const p: *i32; if (c) { p = &x; _ = move(") + (Invalidate ? "x" : "y") + "); } else { p = &y; _ = move(x); } return *p; }";
            std::vector<BorrowSample> Samples;
            SemaTestHarness Harness(makeTestTarget(), observeBorrows(Samples));
            bindTestBuiltins(*Harness.Session);
            ASSERT_TRUE(Harness.addSourceModule("app", Text));
            EXPECT_EQ(Harness.compile().Succeeded, !Invalidate) << Harness.dumpDiagnostics();
            ASSERT_EQ(Samples.size(), 1U);
            EXPECT_EQ(Samples.front().Alternatives, 2U);
            EXPECT_EQ(Samples.front().Total, 2U);
            if (Invalidate)
            {
                INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaInvalidatedAliasAccess));
                EXPECT_EQ(core::sourceTextInRange(Text, Error->Span), "*p");
            }
        }
    }

    // escape-lifetime. Twenty independent projections grow by one alternative per join, with or without shared roots.
    TEST(SemaFlowRulesTest, BoundsIndependentProjectionPeaksAndSelectedOrigins)
    {
        SemaTestHarness Harness;
        auto& Types = Harness.Session->typeTable();
        hir::HirBuilder Builder(Harness.Session->hirArena(), Types);
        const auto Params = Builder.beginFunction({.Signature = {.ReturnType = Types.builtinVoid()}});
        const auto Type = Types.builtinInt(32U, hir::Signedness::Signed);
        const auto Pointer = Types.internPointer(Type, hir::Qualifier::Mut);
        std::vector<hir::LocalSlotId> Roots;
        for (unsigned I = 0U; I < 20U; ++I)
        {
            Roots.push_back(Builder.allocateSlot({.Type = Type, .DeclarationScope = Params}));
        }
        const auto Origin = [&](hir::LocalSlotId Slot)
        {
            const auto* Place = Builder.buildSlotRef(Slot, Type, hir::PlaceCategory::MutablePlace, {});
            return BorrowAlternative{.Target = {.Slot = Slot}, .Origin = Builder.buildAddressOf(Place, Pointer, {}), .Fixed = true};
        };
        const auto Count = [](const FlowState& State)
        {
            std::size_t Total = 0U;
            for (const auto& [Id, Group] : State.Borrows)
            {
                Total += Group.size();
            }
            return Total;
        };
        for (const bool Shared : {false, true})
        {
            FlowState State;
            for (unsigned I = 0U; I < 20U; ++I)
            {
                State.Borrows[I].insert(Origin(Roots[Shared ? 0U : I]));
            }
            std::size_t Peak = Count(State);
            for (unsigned I = 0U; I < 20U; ++I)
            {
                auto Other = State;
                auto Changed = *Other.Borrows[I].begin();
                if (Shared)
                {
                    Changed = Origin(Roots[1U]);
                }
                else
                {
                    Changed.InvalidatedBy = Builder.buildMoveSlot(Roots[I], Type, {});
                }
                Other.Borrows[I] = {Changed};
                EXPECT_EQ(Count(Other), Count(State));
                State = FlowState::join(State, Other);
                EXPECT_EQ(Count(State), 21U + I);
                Peak = std::max(Peak, Count(State));
            }
            EXPECT_EQ(Peak, 40U);
            FlowState Selected;
            for (unsigned I = 0U; I < 20U; ++I)
            {
                ASSERT_EQ(State.Borrows[I].size(), 2U);
                FlowState Edge;
                Edge.Borrows[20U] = State.Borrows[I];
                EXPECT_EQ(Count(Edge), 2U);
                Selected = FlowState::join(Selected, Edge);
                EXPECT_EQ(Count(Selected), (I + 1U) * 2U);
            }
            EXPECT_EQ(FlowState::join(Selected, Selected), Selected);
        }
        Builder.abandonDraft();
    }

    // escape-lifetime. One selected pointer flows through two aliases. An unselected root cannot invalidate the dereference.
    TEST(SemaFlowRulesTest, KeepsSelectedRootsThroughTwoAliasBindings)
    {
        std::string Text = "func f(c: &const array[bool, 20]) -> i32 { var x: i32 = 1; var y: i32 = 2; var z: i32 = 3;";
        std::string Choice = "p19";
        for (unsigned I = 0; I < 20U; ++I)
        {
            const auto Index = std::to_string(I);
            Text += "const p" + Index + " = if (c[" + Index + "]) &x else &y;";
            if (I != 19U)
            {
                Choice = "if (c[" + Index + "]) p" + Index + " else (" + Choice + ")";
            }
        }
        Text += "const q = " + Choice + "; const forwarded = &*q; const alias = forwarded;";
        const auto GoodText = Text + "_ = move(z); return *alias; }";
        std::vector<BorrowSample> Samples;
        SemaTestHarness Good(makeTestTarget(), observeBorrows(Samples));
        bindTestBuiltins(*Good.Session);
        ASSERT_TRUE(Good.addSourceModule("app", GoodText));
        EXPECT_TRUE(Good.compile().Succeeded) << Good.dumpDiagnostics();
        ASSERT_FALSE(Samples.empty());
        EXPECT_EQ(core::sourceTextInRange(GoodText, Samples.back().Range), "*alias");
        EXPECT_EQ(Samples.back().Alternatives, 40U);
        EXPECT_EQ(Samples.back().Total, 40U);
        BuiltinSemaTestHarness Bad;
        ASSERT_TRUE(Bad.addSourceModule("app", Text + "_ = move(x); return *alias; }"));
        EXPECT_FALSE(Bad.compile().Succeeded);
        EXPECT_EQ(Bad.countDiagnostic(core::DiagnosticKind::SemaInvalidatedAliasAccess), 1U) << Bad.dumpDiagnostics();
    }

    // Forty independent choices have 2^40 concrete paths. Neither reaching definition
    // is invalidated on its own edge, even though both potential roots can move.
    TEST(SemaFlowRulesTest, KeepsBorrowOriginsPairedWithTheirOwnMoveEdges)
    {
        std::string Source = "func f(choices: &const array[bool, 40]) -> void {";
        for (std::size_t I = 0; I != 40; ++I)
        {
            const auto N = std::to_string(I);
            Source += "var x" + N + " = 1; var y" + N + " = 2; var p" + N + " = &x" + N + ";";
            Source += "if (choices[" + N + "]) { p" + N + " = &y" + N + "; _ = move(x" + N + "); } else { _ = move(y" + N + "); }";
            Source += "defer { _ = *p" + N + "; }";
        }
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Source + "}"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnDanglingDeferAlias)) << Harness.dumpDiagnostics();
    }

    // The destructor reads a non-rebindable pointer on exit, including when the owner was declared later in the file.
    TEST(SemaFlowRulesTest, ChecksDeferredDestructorReadsAgainstTheExitState)
    {
        const auto* Observer = "struct Observer { const value: *i32; func __deinit__(&self) -> void { _ = *self.value; } }";
        expectSourceDiagnostic(std::string("func f() -> void { var x: i32 = 2; const observer = Observer(&x); _ = move(x); } ") + Observer, core::DiagnosticKind::SemaInvalidatedAliasAccess);
        expectSourceDiagnostic(std::string(Observer) + " func f() -> i32 { var x: i32 = 2; const p = &x; const observer = Observer(p); return move(x); }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", std::string(Observer) + " func f() -> void { var x: i32 = 2; { const early = Observer(&x); } const late = Observer(&x); _ = move(x); x = 3; }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // An inline address selection, a pointer cast and a chain used only by cleanup each reach the invalidating move.
    TEST(SemaFlowRulesTest, TracesIndirectReadsFromTheirActualCheckpoints)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("func f(b: bool) -> i32 { var x: i32 = 1; var y: i32 = 2; const p = &x; const q = &y; _ = move(x); return *(if (b) p else q); }", SemaInvalidatedAliasAccess);
        expectSourceDiagnostic("func f() -> u8 { var x: i32 = 1; const p = &x; _ = move(x); return *ptrCast[*u8](p); }", SemaInvalidatedAliasAccess);
        expectSourceDiagnostic("func f(b: bool) -> void { var x: i32 = 1; var y: i32 = 2; const p = if (b) &x else &y; const q = &*p; const r = q; defer { _ = *r; } _ = move(y); }", SemaInvalidatedAliasAccess);
    }

    // drop-rebuild. The two moves occur on disjoint edges and the saved address travels through two copies to a defer.
    TEST(SemaFlowRulesTest, CorrelatesDeferredRestorationWithItsOwnMove)
    {
        for (const bool Wrong : {false, true})
        {
            const std::string Text = std::string("func f(b: bool) -> void { var x: i32 = 1; var y: i32 = 2; const p: *i32; if (b) { p = &") + (Wrong ? "y" : "x") + "; _ = move(*(&x)); } else { p = &y; _ = move(*(&y)); } const q = p; const r = q; defer _ = new[r] i32(7); }";
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Text));
            EXPECT_EQ(Harness.compile().Succeeded, !Wrong) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUnrestoredManualMove), Wrong ? 1U : 0U) << Harness.dumpDiagnostics();
            if (Wrong)
            {
                INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaUnrestoredManualMove));
                ASSERT_EQ(Error->Related.size(), 1U);
                EXPECT_EQ(core::sourceTextInRange(Text, Error->Related.front().Span), "move(*(&x))");
            }
        }
    }

    // escape-ub-contract. Each choice of p is paired with a disjoint q, even at a single indirect move after the join.
    TEST(SemaFlowRulesTest, KeepsMoveAndLocatorChoicesPaired)
    {
        using enum core::DiagnosticKind;
        const std::string Observer = "struct Observer { const value: *i32; func __deinit__(&self) -> void { read(self.value); } } func read(p: *i32) -> void { _ = *p; } ";
        const auto Select = Observer + "func f(b: bool) -> i32 { var x: i32 = 1; var y: i32 = 2; const p: *i32; const q: *i32; if (b) { p = &x; q = &y; } else { p = &y; q = &x; } const saved = p; ";
        const auto Start = Select + "const g = Observer(q); _ = move(*saved); ";
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Start + "_ = new[p] i32(7); return *q; }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectSourceDiagnostic(Start + "_ = new[q] i32(7); return 0; }", SemaUnrestoredManualMove);
        expectSourceDiagnostic(Start + "_ = new[p] i32(7); return *saved; }", SemaInvalidatedAliasAccess);
        const auto Drop = "const h = move(g); _ = move(*saved); _ = new[p] i32(7); return 0; }";
        BuiltinSemaTestHarness Transferred;
        ASSERT_TRUE(Transferred.addSourceModule("app", Select + "var g = Observer(q); " + Drop));
        EXPECT_TRUE(Transferred.compile().Succeeded) << Transferred.dumpDiagnostics();
        expectSourceDiagnostic(Select + "var g = Observer(p); " + Drop, SemaInvalidatedAliasAccess);
        const auto Projection = Observer + "struct S { var n: i32; } func g(b: bool) -> void { var x = S(1); var y = S(2); const p: *S; const r: *i32; if (b) { p = &";
        const std::string Use = "; r = &y.n; _ = move(y.n); } else { p = &y; r = &x.n; _ = move(x.n); } const q = &p->n; const observer = Observer(q); _ = new[r] i32(3); }";
        BuiltinSemaTestHarness Disjoint;
        ASSERT_TRUE(Disjoint.addSourceModule("app", Projection + "x" + Use));
        EXPECT_TRUE(Disjoint.compile().Succeeded) << Disjoint.dumpDiagnostics();
        expectSourceDiagnostic(Projection + "y" + Use, SemaInvalidatedAliasAccess);
    }

    // drop-rebuild. A known mismatching arm still needs a repair, which can arrive via the opposite selection in a defer.
    TEST(SemaFlowRulesTest, KeepsUnrepairedArmsAfterSelectedPlacement)
    {
        const std::string Start = "func f(b: bool) -> void { var x: i32 = 1; var y: i32 = 2; _ = move(*(&x)); _ = move(*(&y)); const p: *i32; const q: *i32; if (b) { p = &x; q = &y; } else { p = &y; q = &x; } _ = new[p] i32(7); ";
        BuiltinSemaTestHarness Complete;
        ASSERT_TRUE(Complete.addSourceModule("app", Start + "defer _ = new[q] i32(8); }"));
        EXPECT_TRUE(Complete.compile().Succeeded) << Complete.dumpDiagnostics();
        BuiltinSemaTestHarness Missing;
        ASSERT_TRUE(Missing.addSourceModule("app", Start + "}"));
        EXPECT_FALSE(Missing.compile().Succeeded);
        EXPECT_EQ(Missing.countDiagnostic(core::DiagnosticKind::SemaUnrestoredManualMove), 2U) << Missing.dumpDiagnostics();
        expectSourceDiagnostic("func f(b: bool) -> void { var x: i32 = 1; var y: i32 = 2; _ = move(*(&x)); const p = if (b) &x else &y; _ = new[p] i32(7); }", core::DiagnosticKind::SemaUnrestoredManualMove);
    }

    // drop-rebuild. Unknown aliases affect only compatible obligations. A dynamic index keeps its array prefix.
    TEST(SemaFlowRulesTest, SeparatesUnknownAndDisjointRestorations)
    {
        using enum core::DiagnosticKind;
        const std::string Start = "func f() -> void { var x: i32 = 1; var y: u8 = 2; var p = &x; _ = move(*(&x)); _ = move(*(&y)); _ = new[p] i32(7); ";
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Start + "}"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(SemaUnrestoredManualMove), 1U) << Harness.dumpDiagnostics();
        expectSourceDiagnostic(Start + "_ = new[&y] u8(2); }", SemaWarnManualMove);
        expectSourceDiagnostic("func f(i: usize) -> void { var x: array[i32, 2] = [1, 2]; var y: array[i32, 2] = [1, 2]; _ = move(x[0]); _ = new[&y[i]] i32(3); }", SemaUnrestoredManualMove);
        expectSourceDiagnostic("func f(i: usize) -> void { var x: array[i32, 2] = [1, 2]; _ = move(x[0]); _ = new[&x[i]] i32(3); }", SemaWarnManualMove);
        expectSourceDiagnostic("func f(c: bool) -> void { var x: i32 = 1; var y: i32 = 2; var p = &x; const q = &y; defer _ = *(if (c) p else q); _ = move(x); _ = move(y); }", SemaInvalidatedAliasAccess);
        expectSourceDiagnostic("func f() -> void { var x: i32 = 1; var y: i32 = 2; var p = &x; const pp = &p; *pp = &y; defer _ = *p; _ = move(y); }", SemaWarnDanglingDeferAlias);
        BuiltinSemaTestHarness Rebound;
        ASSERT_TRUE(Rebound.addSourceModule("app", "func f() -> void { var x: i32 = 1; var y: i32 = 2; var p = &x; const pp = &p; *pp = &y; defer _ = *p; _ = move(x); }"));
        EXPECT_TRUE(Rebound.compile().Succeeded) << Rebound.dumpDiagnostics();
        EXPECT_FALSE(Rebound.hasDiagnostic(SemaWarnDanglingDeferAlias));
    }

    // mem-move-assign. A cleanup through the selected pointer must repair the actual side that lost its field.
    TEST(SemaFlowRulesTest, ChecksSelectedMoveAssignmentVacancy)
    {
        const std::string Start = "struct R { var n: i32; func __move_assign__(&self, other: &Self) -> void { const p: *i32; if (other.n == 1) { p = &";
        const std::string End = "; _ = move(other.n); } else { p = &self.n; _ = move(self.n); } defer _ = new[p] i32(3); } }";
        expectSourceDiagnostic(Start + "other.n" + End, core::DiagnosticKind::SemaWarnManualMove);
        expectSourceDiagnostic(Start + "self.n" + End, core::DiagnosticKind::SemaMoveAssignContractViolation);
        const std::string Escape = "struct S { var n: i32; var a: *i32; var b: *i32; func __move_assign__(&self, other: &Self) -> void { const outPtr: **i32; if (other.n == 1) { self.a = &other.n; outPtr = &self.";
        const std::string Clear = "; } else { self.b = &other.n; outPtr = &self.b; } const saved = outPtr; defer *saved = other.a; } }";
        BuiltinSemaTestHarness Cleared;
        ASSERT_TRUE(Cleared.addSourceModule("app", Escape + "a" + Clear));
        EXPECT_TRUE(Cleared.compile().Succeeded) << Cleared.dumpDiagnostics();
        expectSourceDiagnostic(Escape + "b" + Clear, core::DiagnosticKind::SemaMoveAssignContractViolation);
        const std::string Overwrite = "struct S { var n: i32; var a: *i32; var b: *i32; func __move_assign__(&self, other: &Self) -> void { self.a = &other.n; const p: **i32; const q: **i32; if (other.n == 1) { p = &self.a; q = &self.b; } else { p = &self.b; q = &self.a; } *p = other.a; ";
        expectSourceDiagnostic(Overwrite + "} }", core::DiagnosticKind::SemaMoveAssignContractViolation);
        BuiltinSemaTestHarness Repaired;
        ASSERT_TRUE(Repaired.addSourceModule("app", Overwrite + "defer *q = other.a; } }"));
        EXPECT_TRUE(Repaired.compile().Succeeded) << Repaired.dumpDiagnostics();
    }

    // mem-new-delete. Only a complete lifetime end on every path suppresses a live nontrivial placement warning.
    TEST(SemaFlowRulesTest, DistinguishesWholeSlotDestructionBeforePlacement)
    {
        const std::string Start = "struct R { var n: i32; func __deinit__(&self) -> void {} } func f(b: bool) -> void { var r = R(1); const addr = &r; ";
        const std::string End = "_ = new[addr] R(2); }";
        for (const auto* Body : {"", "if (b) { r.__deinit__(); }", "r.n.__deinit__();", "r.__deinit__(); _ = new[addr] R(0);"})
        {
            expectSourceDiagnostic(Start + Body + End, core::DiagnosticKind::SemaWarnOverwriteLiveNonTrivial);
        }
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Start + "if (b) { r.__deinit__(); } else { _ = move(*addr); } " + End));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnOverwriteLiveNonTrivial)) << Harness.dumpDiagnostics();
    }

    // op-builtin-eq-string. A borrowed location cannot be moved while the other operand is still being evaluated.
    TEST(SemaFlowRulesTest, RetainsSequencePlacesUntilTheRightOperandIsReady)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("func f(a: string) -> string { return a + move(a); }", SemaCallArgBorrowMoveConflict);
        expectSourceDiagnostic("func f(a: array[i32, 2]) -> bool { return a == move(a); }", SemaCallArgBorrowMoveConflict);
        expectSourceDiagnostic("func f(a: tuple[i32, i32]) -> bool { return a != move(a); }", SemaCallArgBorrowMoveConflict);
        expectSourceDiagnostic("func f(a: slice[i32]) -> bool { return a == move(a); }", SemaCallArgBorrowMoveConflict);
        expectSourceDiagnostic("struct S {} func f(a: array[S, 2]) -> bool { return a == a; }", SemaInvalidUnaryOrBinaryOp);
        expectSourceDiagnostic("#[noncopyable] struct S { func __eq__(&const self, rhs: Self) -> bool { return true; } } func f(a: slice[S]) -> bool { return a == a; }", SemaInvalidUnaryOrBinaryOp);
    }

    // mem-raii-move. A fresh write on the next iteration or in the step comes too late to repair this edge.
    TEST(SemaFlowRulesTest, ChecksMovesBeforeStepContinueAndBackedge)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("func f(b: bool) -> void { var x: i32; while (b) { x = 1; _ = move(x); } }", SemaMoveInLoopWithoutReinit);
        expectSourceDiagnostic("func f(b: bool) -> void { for (var x: i32 = 0; b; x = 1) { _ = move(x); } }", SemaMoveInLoopWithoutReinit);
        expectSourceDiagnostic("func f(b: bool) -> void { var x: i32; outer: while (b) { x = 1; while (b) { _ = move(x); continue outer; } } }", SemaMoveInLoopWithoutReinit);
        expectSourceDiagnostic("func f(b: bool) -> void { var x: i32; do { x = 1; if (b) { _ = move(x); } } while (b); }", SemaMoveInLoopWithoutReinit);
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func f(b: bool) -> void {
    var x: i32 = 1;
    outer: while (b) {
        var y: i32 = 2;
        while (b) {
            _ = move(y);
            _ = move(x);
            x = 4;
            continue outer;
        }
        _ = move(x);
        if (b) { break; }
        x = 5;
    }
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // A later loop iteration can reach an invalidated projection even if the complete binding was rebuilt.
    TEST(SemaFlowRulesTest, ProjectionInvalidationSurvivesAContinueBackedge)
    {
        expectSourceDiagnostic("struct S { var n: i32; } func f(c: bool) -> i32 { var x = S(1); var y = S(2); const p: *S; if (c) { p = &x; } else { p = &y; } const q = &p->n; _ = move(y); y = S(3); return *q; }", core::DiagnosticKind::SemaInvalidatedAliasAccess);
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "struct S { var n: i32; } func f(c: bool) -> void { var x = S(1); const p = &x.n; while (c) { _ = *p; _ = move(x); x = S(2); continue; } }"));
        const auto Result = Harness.compile();
        EXPECT_FALSE(Result.Succeeded);
        EXPECT_TRUE(Result.HirModules.empty());
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaInvalidatedAliasAccess), 1U) << Harness.dumpDiagnostics();
    }

    // closure-fn-value. Warn only for a writable alias of the selected callee and explain when its entry is loaded.
    TEST(SemaFlowRulesTest, DistinguishesCalleeSlotMutationFromPointerCopies)
    {
        for (const bool Single : {true, false})
        {
            BuiltinSemaTestHarness Harness;
            const std::string Text = std::string("using F = ") + (Single ? "func_ptr" : "func") + R"ink((i32) -> i32;
struct Pair { var first: F; var second: F; }
func replace(slot: &F) -> i32 { return 1; }
func read(slot: &const F) -> i32 { return 1; }
func invoke(pair: &Pair) -> i32 {
    const alias: &F = pair.first;
    _ = pair.first(read(pair.first));
    _ = pair.first(replace(pair.second));
    return pair.first(replace(alias));
}
)ink";
            ASSERT_TRUE(Harness.addSourceModule("app", Text));
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            INK_ASSERT_OK_AND_ASSIGN(const auto* Warning, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaWarnCalleeMutation));
            EXPECT_EQ(core::sourceTextInRange(Text, Warning->Span), "alias");
            EXPECT_TRUE(core::formatDiagnosticMessage(*Warning).Message.contains(Single ? "before argument evaluation" : "after argument binding"));
        }
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
using F = func_ptr(i32) -> i32;
func use(p: F) -> i32 { return 1; }
func invoke(p: F) -> i32 {
    var copy = p;
    _ = p(use(copy));
    return p(use(move(copy)));
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnCalleeMutation));
    }

    // All inline projections pin the owning slot through the end of the call, including a dynamic array index.
    TEST(SemaFlowRulesTest, InlineArgumentsProtectTheirOwners)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct S { var x: i32; } func take(x: &const i32, s: S) -> void {} func f(s: S) -> void { take(s.x, move(s)); }", SemaCallArgBorrowMoveConflict);
        expectSourceDiagnostic("using T = tuple[i32, i32]; func take(x: &const i32, s: T) -> void {} func f(s: T) -> void { take(s[0], move(s)); }", SemaCallArgBorrowMoveConflict);
        expectSourceDiagnostic("using T = array[i32, 3]; func take(x: &const i32, s: T) -> void {} func f(s: T, i: usize) -> void { take(s[i], move(s)); }", SemaCallArgBorrowMoveConflict);
    }

    // A direct argument borrow protects its selected slots until this call completes, including nested arguments.
    TEST(SemaFlowRulesTest, RejectsMovesAcrossActiveArgumentBorrows)
    {
        for (const auto* Call : {"take(x, move(x))", "take(x, consume(move(x)))", "take(if (c) y else x, move(x))", "reverse(a = x, b = move(x))", "fp(x, move(x))"})
        {
            SCOPED_TRACE(Call);
            BuiltinSemaTestHarness Harness;
            const std::string Source = std::string(R"ink(
func take(a: &const i32, b: i32) -> void {}
func reverse(b: i32, a: &const i32) -> void {}
func consume(x: i32) -> i32 { return x; }
public func run(c: bool, fp: func_ptr(&const i32, i32) -> void) -> void {
    var x: i32 = 1;
    var y: i32 = 2;
)ink") + Call + "; }";
            const auto Module = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Module);
            EXPECT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaCallArgBorrowMoveConflict));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), "move(x)");
            const auto Def = Harness.findDecl(*Module, "run");
            ASSERT_TRUE(Def);
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{*Def}), nullptr);
        }
    }

    // Value arguments, independent temporary slots and completed nested calls do not keep the original slot borrowed.
    TEST(SemaFlowRulesTest, ReleasesCallBorrowsAtTheRightBoundary)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func take(a: &const i32, b: i32) -> void {}
func copy(a: i32, b: i32) -> void {}
func read(a: &const i32) -> i32 { return a; }
public func run(x: i32, y: i32, z: i32, w: i32) -> void {
    take(x, move(y));
    copy(read(x), move(x));
    take(w + 1, move(w));
    copy(z, move(z));
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Every possible destination must still be live after the RHS, including repeated arms and nested dereferences.
    TEST(SemaFlowRulesTest, RechecksAssignmentBasesAfterMovingTheValue)
    {
        using enum core::DiagnosticKind;
        struct Case
        {
                const char* Statement;
                const char* Base;
                core::DiagnosticKind Expected;
        };
        constexpr Case Cases[] = {
            {"(if (c) x else y) = move(x)", "x", SemaUseAfterMove},
            {"(if (c) x else y) += move(y)", "y", SemaUseAfterMove},
            {"(if (c) x else (if (d) y else x)) = move(x)", "x", SemaUseAfterMove},
            {"(if (c) x else y) = if (d) move(x) else 0", "x", SemaUseOfMaybeInitializedVar},
            {"*p = read(move(p))", "p", SemaUseAfterMove},
            {"*(if (c) p else q) += read(move(q))", "q", SemaUseAfterMove},
            {"(if (c) *p else y) = read(move(p))", "p", SemaUseAfterMove},
            {"**pp = read(*move(pp))", "pp", SemaUseAfterMove},
            {"x += move(x)", "x", SemaUseAfterMove},
        };
        for (const auto& Item : Cases)
        {
            SCOPED_TRACE(Item.Statement);
            BuiltinSemaTestHarness Harness;
            const std::string Source = std::string(R"ink(
func read(p: *i32) -> i32 { return *p; }
public func run(c: bool, d: bool, p: *i32, q: *i32, pp: **i32) -> void {
    var x: i32 = 1;
    var y: i32 = 2;
)ink") + Item.Statement + "; }";
            const auto Module = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Module);
            EXPECT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(Item.Expected));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), Item.Base);
            EXPECT_EQ(Harness.Session->diagEmitter().hardErrorCount(), 1U) << Harness.dumpDiagnostics();
            const auto Def = Harness.findDecl(*Module, "run");
            ASSERT_TRUE(Def);
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{*Def}), nullptr);
        }
    }

    // Selecting a target evaluates its condition once and does not protect unrelated slots or prevent whole-slot rebuilding.
    TEST(SemaFlowRulesTest, KeepsAssignmentSelectionSeparateFromWriteback)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func read(p: *i32) -> i32 { return *p; }
func choose(c: bool) -> i32 { return if (c) 1 else 2; }
public func run(c: bool, d: bool, p: *i32, q: *i32, z: i32) -> i32 {
    var x: i32 = 1;
    var y: i32 = 2;
    (if (move(c)) x else y) = move(z);
    (if (d) x else y) += choose(move(d));
    *p = read(move(q));
    x = move(x);
    return move(x) + y;
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Invalid targets and rejected moves already have a diagnostic before writeback.
    TEST(SemaFlowRulesTest, DoesNotRepeatAssignmentBaseErrors)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
func uninit(c: bool) -> void { var x: i32; var y: i32 = 1; (if (c) x else y) = 2; }
func bound(c: bool) -> void { var x: i32 = 1; var y: i32 = 2; defer _ = x; (if (c) x else y) = move(x); }
)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUseOfUninitializedVar), 1U);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMoveDeferBoundVar), 1U);
        EXPECT_EQ(Harness.Session->diagEmitter().hardErrorCount(), 2U) << Harness.dumpDiagnostics();
    }

    // A return in a redundant default is unreachable, but omitting one boolean case makes it violate noreturn.
    TEST(SemaFlowRulesTest, OnlyReachableDefaultCanReturnFromNoReturnFunction)
    {
        for (bool Complete : {true, false})
        {
            BuiltinSemaTestHarness Harness;
            const std::string Cases = Complete ? "true, false" : "true";
            ASSERT_TRUE(Harness.addSourceModule("app", "#[noreturn] func f(b: bool) -> void { switch (b) { case " + Cases + ": { while (true) {} } default: { return; } } }"));
            EXPECT_EQ(Harness.compile().Succeeded, Complete) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnreachableDefault), Complete);
            EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaNoreturnFunctionReturns), !Complete);
        }
    }

    // Reading a variable solely in a redundant default does not count as a reachable use.
    TEST(SemaFlowRulesTest, UnreachableDefaultDoesNotMarkSlotsAsRead)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(b: bool) -> void { var x: i32; switch (b) { case true, false: {} default: { _ = x; } } }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable));
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUseOfUninitializedVar));
    }

    // Leaving a nested defer scope preserves the enclosing registration and its diagnostic origin.
    TEST(SemaFlowRulesTest, DeferBindingsSurviveNestedRegistration)
    {
        BuiltinSemaTestHarness Harness;
        const std::string Text = "func f() -> i32 { var x: i32 = 1; defer x = 2; { defer _ = x; } return move(x); }";
        ASSERT_TRUE(Harness.addSourceModule("app", Text));
        EXPECT_FALSE(Harness.compile().Succeeded);
        INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaMoveDeferBoundVar));
        ASSERT_EQ(Diag->Related.size(), 1U);
        EXPECT_EQ(Diag->Related.front().Kind, core::DiagnosticRelatedKind::DeferBoundHere);
        EXPECT_EQ(Diag->Related.front().Span.getBegin().getByteOffset(), Text.find("defer"));
    }

    // Leaving a nested defer restores the outer return barrier, and leaving the outer defer removes it.
    TEST(SemaFlowRulesTest, RestoresReturnBoundaryAfterNestedDefer)
    {
        SemaTestHarness Harness;
        const std::string Text = "func f() -> void { defer { defer {} return; } return; }";
        ASSERT_TRUE(Harness.addSourceModule("app", Text));
        EXPECT_FALSE(Harness.compile().Succeeded);
        INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaControlFlowCrossesBoundary));
        EXPECT_EQ(Diag->Span.getBegin().getByteOffset(), Text.find("return"));
    }

    // A deferred body cannot move an enclosing slot even when it is itself inside a defer.
    TEST(SemaFlowRulesTest, NestedDeferCannotMoveOuterLocal)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f() -> void { defer { var x: i32 = 1; defer { _ = move(x); } } }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDeferMovesOuterVar), 1U) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMoveDeferBoundVar));
    }

    // Defer registers only from its statement to the end of the current block, including loop bodies.
    TEST(SemaFlowRulesTest, DeferBindingsStayInTheirLexicalScope)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(func f(c: bool) -> i32
{
    var x: i32 = 1;
    while (c)
    {
        _ = move(x);
        x = 1;
        defer _ = x;
    }
    if (c) { defer _ = x; }
    else { defer { var x: i32 = 1; _ = move(x); } }
    return move(x);
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Loop fixed-point iterations must not duplicate a move diagnostic, even if a subsequent assignment restores x.
    TEST(SemaFlowRulesTest, LoopReportsActiveDeferMoveOnce)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(c: bool) -> void { var x: i32 = 1; defer _ = x; while (c) { _ = move(x); x = 2; } }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMoveDeferBoundVar), 1U) << Harness.dumpDiagnostics();
    }

    // A branch may already initialize a const without any repeated loop execution.
    TEST(SemaFlowRulesTest, DelayedConstReportsThePriorWrite)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func f(c: bool) -> i32 { const x: i32; if (c) { x = 1; } x = 2; return x; }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaConstDelayedInitInLoop));
        EXPECT_NE(Harness.dumpDiagnostics().find("already initialized on some control-flow paths"), std::string::npos);
    }

    // Hook-free dependencies unlock b before the first choice and a before the second, both ahead of c.
    TEST(SemaFlowRulesTest, SchedulesThroughHookFreeDependenciesBeforeBreakingTies)
    {
        const ProgramInitHookDesc Hooks[] = {
            {"app.c", "init_c", 0, 0U},
            {"app.a", "init_a", 0, 0U},
            {"app.b", "init_b", 0, 0U},
        };
        const ProgramModuleDepDesc Edges[] = {
            {"app.a", "app.middle"},
            {"app.middle", "app.b"},
            {"app.b", "app.leaf"},
        };
        INK_ASSERT_OK_AND_ASSIGN(const auto Plan, InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {}));
        EXPECT_EQ(Plan.NonNegativeInitHooks, (std::vector<std::string>{"init_b", "init_a", "init_c"}));
    }

    // Program scheduling recovers a shortest path through unmarked modules, independent of duplicate or reversed input edges.
    TEST(SemaFlowRulesTest, ProgramHookCycleFollowsCanonicalEdges)
    {
        const ProgramInitHookDesc Hooks[] = {
            {"app.b", "b_init", 0, 0U},
            {"app.a", "a_init", 0, 0U},
        };
        ProgramModuleDepDesc Edges[] = {
            {"app.d", "app.a"},
            {"app.c", "app.a"},
            {"app.c", "app.a"},
            {"app.b", "app.d"},
            {"app.b", "app.c"},
            {"app.a", "app.b"},
        };
        for (int I = 0; I < 2; ++I)
        {
            const auto Plan = InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {});
            INK_ASSERT_ERROR_DIAGNOSTIC(Plan, SemaInitHookPriorityGroupCycle);
            EXPECT_NE(core::formatDiagnosticMessage(Plan.error()).Message.find("app.a -> app.c -> app.b -> app.a"), std::string::npos);
            std::ranges::reverse(Edges);
        }
    }

    // The package check uses the same dependency-to-user path and accepts multiple hooks from the same module.
    TEST(SemaFlowRulesTest, PackageHookCycleIncludesIntermediateModule)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.c", "import app.a;"));
        ASSERT_TRUE(Harness.addSourceModule("app.a", "import app.b; #[init(0)] func first() -> void {} #[init(0)] func second() -> void {}"));
        ASSERT_TRUE(Harness.addSourceModule("app.b", "import app.c; #[init(0)] func third() -> void {}"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        ASSERT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInitHookPriorityGroupCycle)) << Harness.dumpDiagnostics();
        EXPECT_NE(Harness.dumpDiagnostics().find("app.a -> app.c -> app.b -> app.a"), std::string::npos);
    }

    // Function-level allow suppresses unused locals. Unreachable bindings stay silent and local variable attributes are rejected by the parser.
    TEST(SemaFlowRulesTest, LocalAllowUnreachableLocalsAndIllegalLocalAttributes)
    {
        BuiltinSemaTestHarness Allowed;
        ASSERT_TRUE(Allowed.addSourceModule("app", R"ink(
#[allow(unused_variable)]
func f() -> i32
{
    var silenced: i32 = 1;
    return 0;
}
func g() -> i32
{
    return 0;
    var unreachableLocal: i32 = 2;
}
)ink"));
        EXPECT_TRUE(Allowed.compile().Succeeded) << Allowed.dumpDiagnostics();
        EXPECT_FALSE(Allowed.hasDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable)) << Allowed.dumpDiagnostics();
        EXPECT_TRUE(Allowed.hasDiagnostic(core::DiagnosticKind::SemaWarnUnreachableCode)) << Allowed.dumpDiagnostics();

        BuiltinSemaTestHarness Invalid;
        EXPECT_FALSE(Invalid.addSourceModule("app", "func f() -> void { #[noreturn] var bad: i32 = 1; _ = bad; }\n"));
        EXPECT_TRUE(Invalid.hasDiagnostic(core::DiagnosticKind::ParserInvalidModifier)) << Invalid.dumpDiagnostics();
    }
} // namespace ink::sema::test
