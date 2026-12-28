#include "sema_test_helpers.h"

#include "ink/sema/query/query_engine.h"

#include <algorithm>
#include <string>

namespace ink::sema::test
{
    namespace
    {
        std::string entrySource(unsigned Round, bool Warnings)
        {
            std::string Text = R"ink(
struct Entry {
    var n: i32 = 0;
    var label: string = "";
)ink";
            if (Warnings)
            {
                Text += R"ink(    #[deprecated("getter-trial")])ink";
            }
            Text += "    func __getitem__(&self, i: usize) -> ";
            Text += Round == 3 ? "i32" : "&i32";
            Text += R"ink( { return self.n; }
    func __setitem__(&self, v: string, i: usize) -> void { self.label = move(v); }
)ink";
            if (Round != 1)
            {
                if (Warnings)
                {
                    Text += R"ink(    #[deprecated("setter-trial")])ink";
                }
                Text += "    func __setitem__(&self, v: i32, i: usize) -> void { self.n = v; }\n";
            }
            Text += R"ink(}

func writeEntry() -> void {
    var e = Entry();
    e[0] = 1;
}

func writeLabel() -> void {
    var e = Entry();
    e[0] = "s";
}
)ink";
            return Text;
        }

        void checkEntry(unsigned Round, bool Warnings)
        {
            const auto Text = entrySource(Round, Warnings);
            SCOPED_TRACE(Text);
            BuiltinSemaTestHarness Harness;
            const auto Module = Harness.addSourceModule("app", Text);
            ASSERT_TRUE(Module);
            const auto Result = Harness.compile();
            ASSERT_EQ(Result.Succeeded, Round != 2) << Harness.dumpDiagnostics();
            auto& Session = *Harness.Session;
            auto& Engine = Session.queryEngine();
            const auto Def = Harness.findDecl(*Module, "writeEntry");
            ASSERT_TRUE(Def);
            const auto BodyKey = QueryKey::makeBody({*Def});
            for (const auto Name : {"__getitem__", "__setitem__"})
            {
                const auto Identifier = core::NamePool::instance().intern(Name);
                const auto Probes = Engine.lookupProbesOf(BodyKey);
                const auto Probe = std::ranges::find(Probes, Identifier, &LookupProbe::ProbedName);
                ASSERT_NE(Probe, Probes.end());
                EXPECT_TRUE(Probe->Found);
                if (Result.Succeeded)
                {
                    EXPECT_NE(Probe->ResultHash, 0U);
                    EXPECT_TRUE(Probe->PendingDeclarations.empty());
                }
                else
                {
                    // An ambiguous package never seals. Keep the observed set
                    // without pretending its local declaration IDs are stable.
                    EXPECT_FALSE(Engine.dependenciesComplete(BodyKey));
                    EXPECT_EQ(Probe->ResultHash, 0U);
                }
                for (const auto& Header : Session.declHeadersInModule(*Module))
                {
                    if (Header.Name == Identifier)
                    {
                        EXPECT_TRUE(std::ranges::contains(Engine.dependenciesOf(BodyKey), QueryKey::makeDecl(QueryKind::DeclSignature, Header.Def), &QueryEdge::Callee));
                        if (!Result.Succeeded)
                        {
                            const auto Observed = std::ranges::find(Probe->PendingDeclarations, Header.Def, &LookupDeclaration::Def);
                            ASSERT_NE(Observed, Probe->PendingDeclarations.end());
                            EXPECT_TRUE(Observed->ContentVersion);
                        }
                    }
                }
            }
            const auto Messages = Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), Warnings && Round != 2 ? 1U : 0U) << Messages;
            EXPECT_EQ(Messages.contains("getter-trial"), Warnings && Round == 1);
            EXPECT_EQ(Messages.contains("setter-trial"), Warnings && Round == 3);
            const auto* Body = Session.findLoweredBody(BodyLookupKey{*Def});
            if (Round == 2)
            {
                EXPECT_TRUE(Result.HirModules.empty());
                EXPECT_FALSE(Body);
                INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaAmbiguousOverload));
                EXPECT_EQ(Diag->Span.getBegin().getByteOffset(), Text.find("e[0] = 1"));
                ASSERT_EQ(Diag->Related.size(), 2U);
                EXPECT_EQ(Diag->Related[0].Kind, core::DiagnosticRelatedKind::ConflictCandidate);
                EXPECT_EQ(Diag->Related[1].Kind, core::DiagnosticRelatedKind::ConflictCandidate);
                EXPECT_TRUE(core::sourceTextInRange(Text, Diag->Related[0].Span).contains("__getitem__"));
                EXPECT_TRUE(core::sourceTextInRange(Text, Diag->Related[1].Span).contains("__setitem__"));
                return;
            }
            ASSERT_TRUE(Body);
            const auto Statements = Body->RootBlock->Statements;
            ASSERT_EQ(Statements.size(), 2U);
            if (Round == 1)
            {
                const auto* Write = hir::dynCast<hir::HirAssignStmt>(Statements[1]);
                ASSERT_TRUE(Write);
                const auto* Ref = hir::dynCast<hir::HirDerefExpr>(Write->Target);
                ASSERT_TRUE(Ref);
                const auto* Read = hir::dynCast<hir::HirCallExpr>(Ref->PtrExpr);
                ASSERT_TRUE(Read && Read->directTarget());
                EXPECT_EQ(Read->directTarget()->Callee, Harness.findDecl(*Module, "__getitem__"));
                EXPECT_EQ(Read->OrderedEvalArgs.size(), 1U);
                EXPECT_EQ(Write->Target->category(), hir::PlaceCategory::MutablePlace);
            }
            const auto CheckSetter = [&](const hir::HirStmt* Stmt, std::string_view ExpectedValue)
            {
                const auto* Statement = hir::dynCast<hir::HirExprStmt>(Stmt);
                ASSERT_TRUE(Statement);
                const auto* Call = hir::dynCast<hir::HirCallExpr>(Statement->Expr);
                ASSERT_TRUE(Call && Call->directTarget());
                const auto* Header = Session.findLoadedDeclHeader(Call->directTarget()->Callee);
                ASSERT_TRUE(Header);
                EXPECT_EQ(core::NamePool::instance().text(Header->Name), "__setitem__");
                ASSERT_EQ(Call->OrderedEvalArgs.size(), 2U);
                ASSERT_EQ(Call->ParamToEvalOrderMap.size(), 2U);
                EXPECT_EQ(Call->ParamToEvalOrderMap[0], 1U);
                EXPECT_EQ(Call->ParamToEvalOrderMap[1], 0U);
                EXPECT_EQ(core::sourceTextInRange(Text, Call->OrderedEvalArgs[0]->span()), "0");
                EXPECT_EQ(core::sourceTextInRange(Text, Call->OrderedEvalArgs[1]->span()), ExpectedValue);
                EXPECT_EQ(Call->OrderedEvalArgs[1]->type(), Session.findFunctionDetail(Header->Def)->Signature.Params[0].Type);
            };
            if (Round == 3)
            {
                CheckSetter(Statements[1], "1");
            }
            // The string write must not supply the integer write's losing signature edges.
            const auto LabelDef = Harness.findDecl(*Module, "writeLabel");
            ASSERT_TRUE(LabelDef);
            const auto* LabelBody = Session.findLoweredBody(BodyLookupKey{*LabelDef});
            ASSERT_TRUE(LabelBody);
            ASSERT_EQ(LabelBody->RootBlock->Statements.size(), 2U);
            CheckSetter(LabelBody->RootBlock->Statements[1], "\"s\"");
        }
    } // namespace

    // op-index-protocol. Start with Entry, add an integer setter, then change the getter to return by value.
    TEST(IndexWriteTest, SelectsAnUpdateOrRejectsAnAmbiguousWrite)
    {
        for (unsigned Round = 1; Round <= 3; ++Round)
        {
            checkEntry(Round, false);
        }
    }

    // arch-sema-candidate-effects. Only the uniquely selected path may commit its own warning.
    TEST(IndexWriteTest, CommitsOnlyTheWinningPathAndRetainsBothReads)
    {
        for (unsigned Round = 1; Round <= 3; ++Round)
        {
            checkEntry(Round, true);
        }
    }

    // op-index-protocol. A cycle during the getter's assignability check must stop before setter lookup.
    TEST(IndexWriteTest, StopsBeforeSetterOnGetterCycle)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", entrySource(1, true));
        ASSERT_TRUE(Module && Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "writeEntry");
        ASSERT_TRUE(Def);
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        const auto Body = QueryKey::makeBody({*Def});
        const auto Check = QueryKey::makeProtocol(ProtocolOpKind::MoveAssignable, Session.typeTable().lookupBuiltin("i32"), *Module);
        ASSERT_TRUE(std::ranges::contains(Engine.dependenciesOf(Body), Check, &QueryEdge::Callee));
        ASSERT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U);
        Engine.invalidateSubgraph(Check);
        const auto& Origin = Session.findLoadedDeclHeader(*Def)->Origin;
        QueryGuard Cycle(Engine, Check, Origin.Source, Origin.Span);
        ASSERT_EQ(Cycle.enterResult(), QueryEnterResult::Entered);
        auto Services = Harness.Driver->passes();
        EXPECT_FALSE(Services.Checker.checkAndLowerFunctionBody(*Def));
        EXPECT_EQ(Cycle.finish(QueryOutcome::Failure), QueryStatus::Failed);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaProtocolQueryCycle), 1U) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload), 0U);
        EXPECT_FALSE(Session.findLoweredBody({*Def}));
        const auto Reads = Engine.lookupProbesOf(Body);
        EXPECT_TRUE(std::ranges::contains(Reads, core::NamePool::instance().intern("__getitem__"), &LookupProbe::ProbedName));
        EXPECT_FALSE(std::ranges::contains(Reads, core::NamePool::instance().intern("__setitem__"), &LookupProbe::ProbedName));
    }

    // op-index-protocol. The two conversion failures must produce one diagnostic at the write.
    TEST(IndexWriteTest, ReportsBothFailedPathsWithoutSpeculativeErrors)
    {
        auto Text = entrySource(1, true);
        Text.replace(Text.find("e[0] = 1;"), 9U, "e[0] = true;");
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", Text));
        EXPECT_FALSE(Harness.compile().Succeeded);
        INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload));
        ASSERT_EQ(Error->Related.size(), 2U);
        EXPECT_EQ(Error->Span.getBegin().getByteOffset(), Text.find("e[0] = true"));
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTypeMismatch));
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse));
    }

    // op-compound-assign. The getter fixes an integer literal to usize before setter overload resolution.
    TEST(IndexWriteTest, PreservesTheConcreteKeyTypeAndItsOriginalPlace)
    {
        expectSourceDiagnostic(R"ink(
struct Cell {
    var n: i32 = 0;
    func __getitem__(&const self, i: usize) -> i32 { return self.n; }
    func __setitem__(&self, v: i32, i: i32) -> void { self.n = v; }
}
func use() -> void { var c = Cell(); c[0] = 1; c[0] += 1; }
)ink",
                               core::DiagnosticKind::SemaNoMatchingOverload);
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
struct Cell {
    var n: i32 = 0;
    func __getitem__(&const self, i: slice[i32]) -> i32 { return self.n; }
    func __setitem__(&self, v: i32, i: &const array[i32, 2]) -> void { self.n = v; }
}
func use() -> void { var c = Cell(); var a: array[i32, 2] = [3, 5]; c[a] += 1; }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "use");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        const auto* Statement = hir::dynCast<hir::HirExprStmt>(Body->RootBlock->Statements.back());
        ASSERT_TRUE(Statement);
        const auto* Writeback = hir::dynCast<hir::HirStmtExpr>(Statement->Expr);
        ASSERT_TRUE(Writeback);
        ASSERT_EQ(Writeback->Block->Statements.size(), 5U);
        const auto* Read = hir::dynCast<hir::HirSlotInitStmt>(Writeback->Block->Statements[3]);
        ASSERT_TRUE(Read);
        const auto* Getter = hir::dynCast<hir::HirCallExpr>(Read->InitValue);
        ASSERT_TRUE(Getter);
        const auto* Slice = hir::dynCast<hir::HirCastExpr>(Getter->OrderedEvalArgs.front());
        ASSERT_TRUE(Slice);
        EXPECT_EQ(Slice->CastKind, hir::HirCastKind::ArrayToSliceView);
        const auto* Setter = hir::dynCast<hir::HirCallExpr>(Writeback->ResultExpr);
        ASSERT_TRUE(Setter);
        const auto* Array = hir::dynCast<hir::HirBindRefExpr>(Setter->OrderedEvalArgs.front());
        ASSERT_TRUE(Array);
        EXPECT_EQ(Slice->Operand, Array->TargetPlace);
    }

    // drop-order. Protocol operands borrowed from temporaries live through the write and are then released in reverse order.
    TEST(IndexWriteTest, KeepsBorrowedKeysAndValuesThroughTheWrite)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
struct Mark { func __deinit__(&self) -> void {} }
struct Cell {
    var n: i32 = 0;
    func __getitem__(&self, i: &const Mark) -> &i32 { return self.n; }
    func __setitem__(&self, v: &const Mark, i: &const Mark) -> void {}
    func __iadd__(&self, v: &const Mark) -> void {}
}
func use() -> void {
    var c = Cell();
    c[Mark()] = 1;
    c[Mark()] = Mark();
    c += Mark();
}
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Module, "use");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        const auto Statements = Body->RootBlock->Statements;
        ASSERT_EQ(Statements.size(), 4U);
        const auto* Getter = hir::dynCast<hir::HirAssignStmt>(Statements[1]);
        const auto* Setter = hir::dynCast<hir::HirExprStmt>(Statements[2]);
        const auto* Update = hir::dynCast<hir::HirExprStmt>(Statements[3]);
        ASSERT_TRUE(Getter && Setter && Update);
        EXPECT_EQ(Getter->StmtTemporaries.size(), 1U);
        EXPECT_EQ(Update->StmtTemporaries.size(), 1U);
        ASSERT_EQ(Setter->StmtTemporaries.size(), 2U);
        const auto* Call = hir::dynCast<hir::HirCallExpr>(Setter->Expr);
        ASSERT_TRUE(Call && Call->OrderedEvalArgs.size() == 2U);
        for (std::size_t I = 0; I < 2U; ++I)
        {
            const auto* Bind = hir::dynCast<hir::HirBindRefExpr>(Call->OrderedEvalArgs[I]);
            ASSERT_TRUE(Bind);
            const auto* Owner = hir::dynCast<hir::HirStmtExpr>(Bind->TargetPlace);
            ASSERT_TRUE(Owner);
            const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Owner->ResultExpr);
            ASSERT_TRUE(Slot);
            const auto& Action = Setter->StmtTemporaries[1U - I];
            EXPECT_EQ(Action.Slot, Slot->Slot);
            EXPECT_TRUE(Action.ConditionFlag.valid());
            EXPECT_EQ(Action.ConditionFlag, Body->LocalSlots[Slot->Slot.Index].DropFlag);
        }
    }

    // mem-raii-assign. The receiver underlying a saved getter result must survive the RHS.
    TEST(IndexWriteTest, RejectsAMoveAfterSelectingTheDestination)
    {
        expectSourceDiagnostic(R"ink(
struct Cell {
    var n: i32 = 0;
    func __getitem__(&self, i: usize) -> &i32 { return self.n; }
}
func consume(c: Cell) -> i32 { return c.n; }
func use() -> void { var c = Cell(); c[0] = consume(move(c)); }
)ink",
                               core::DiagnosticKind::SemaUseAfterMove);
    }

    // op-protocol-table. Invalid operators fail at declaration, regardless of available fallback methods.
    TEST(IndexWriteTest, ChecksProtocolReceiverParameterAndResultContracts)
    {
        for (const auto* Declaration : {"func __iadd__(&self, v: &Self) -> void {}", "func __iadd__(&self, v: i32 = 1) -> void {}", "func __neg__(&self) -> i32 { return 1; }", "func __lt__(&const self, v: i32) -> i32 { return v; }", "func __deref__(&self) -> i32 { return 0; }", "func __setitem__(&const self, v: i32) -> void {}", "func __getitem__(&self) -> void {}"})
        {
            expectSourceDiagnostic(std::string("struct Value { ") + Declaration + " }", core::DiagnosticKind::SemaProtocolSignatureInvalid);
        }
    }

    // arch-sema-query-dependencies: equal method text in different hosts and edits to a losing overload have distinct digests.
    TEST(IndexWriteTest, SealsMemberProbesWithStableOwners)
    {
        std::uint64_t LastA = 0;
        std::uint64_t LastB = 0;
        for (const bool Edited : {false, true})
        {
            BuiltinSemaTestHarness Harness;
            std::string Source = R"ink(
struct A {
    func __getitem__(&self, i: usize) -> i32 { return 0; }
    func __getitem__(&self, i: string) -> i32 { return 1; }
}
struct B {
    func __getitem__(&self, i: usize) -> i32 { return 0; }
    func __getitem__(&self, i: string) -> i32 { return 1; }
}
func readA() -> i32 { var obj = A(); return obj[0]; }
func readB() -> i32 { var obj = B(); return obj[0]; }
)ink";
            if (Edited)
            {
                Source.replace(Source.find("return 1"), 8U, "return 2");
            }
            const auto Module = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Module);
            auto& Engine = Harness.Session->queryEngine();
            const auto Name = core::NamePool::instance().intern("__getitem__");
            const auto Missing = QueryKey::makeType(QueryKind::ReflectTypeInfo, Harness.Session->typeTable().builtinBool());
            {
                QueryGuard Guard(Engine, Missing, {}, {});
                LookupProbe Probe{"app", Name, LookupProbeKind::Name, true};
                Probe.PendingDeclarations.push_back({{}, 1U});
                Engine.recordLookupProbe(std::move(Probe));
                ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
            }
            EXPECT_FALSE(Engine.dependenciesComplete(Missing));
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Engine.dependenciesComplete(Missing));
            ASSERT_EQ(Engine.lookupProbesOf(Missing).size(), 1U);
            EXPECT_TRUE(Engine.lookupProbesOf(Missing).front().PendingDeclarations.empty());
            const auto Read = [&](std::string_view Function) -> std::uint64_t
            {
                const auto Def = Harness.findDecl(*Module, Function);
                if (Def)
                {
                    const auto Body = QueryKey::makeBody({*Def});
                    EXPECT_TRUE(Engine.dependenciesComplete(Body));
                    const auto Probes = Engine.lookupProbesOf(Body);
                    const auto Found = std::ranges::find(Probes, Name, &LookupProbe::ProbedName);
                    if (Found != Probes.end())
                    {
                        EXPECT_TRUE(Found->PendingDeclarations.empty());
                        return Found->ResultHash;
                    }
                }
                return 0U;
            };
            const auto A = Read("readA");
            const auto B = Read("readB");
            EXPECT_NE(A, 0U);
            EXPECT_NE(B, 0U);
            EXPECT_NE(A, B);
            if (Edited)
            {
                EXPECT_NE(A, LastA);
                EXPECT_EQ(B, LastB);
            }
            LastA = A;
            LastB = B;
        }
    }

    // op-index-protocol + arch-sema-candidate-effects. Re-runs the 3-round Entry[T] e[0] = 1 regression on a generic struct specialization, verifying winner-only private warnings and retained read dependencies.
    TEST(IndexWriteTest, GenericEntryThreeRoundIndexWriteAndCandidateEffects)
    {
        auto GenericEntrySource = [](unsigned Round, bool Warnings) -> std::string
        {
            std::string Text = R"ink(
template[T: type]
struct Entry {
    var n: T;
    var label: string = "";
)ink";
            if (Warnings)
            {
                Text += "    #[deprecated(\"getter-trial\")]\n";
            }
            Text += "    func __getitem__(&self, i: usize) -> ";
            Text += Round == 3 ? "T" : "&T";
            Text += R"ink( { return self.n; }
    func __setitem__(&self, v: string, i: usize) -> void { self.label = move(v); }
)ink";
            if (Round != 1)
            {
                if (Warnings)
                {
                    Text += "    #[deprecated(\"setter-trial\")]\n";
                }
                Text += "    func __setitem__(&self, v: T, i: usize) -> void { self.n = v; }\n";
            }
            Text += R"ink(}

func writeEntry() -> void {
    var e = Entry[i32](0);
    e[0] = 1;
}

func writeLabel() -> void {
    var e = Entry[i32](0);
    e[0] = "s";
}
)ink";
            return Text;
        };

        for (const bool Warnings : {false, true})
        {
            for (unsigned Round = 1; Round <= 3; ++Round)
            {
                const auto Text = GenericEntrySource(Round, Warnings);
                SCOPED_TRACE(Text);
                BuiltinSemaTestHarness Harness;
                const auto Module = Harness.addSourceModule("app", Text);
                ASSERT_TRUE(Module);
                const auto Result = Harness.compile();
                ASSERT_EQ(Result.Succeeded, Round != 2) << Harness.dumpDiagnostics();
                auto& Session = *Harness.Session;
                auto& Engine = Session.queryEngine();
                const auto Def = Harness.findDecl(*Module, "writeEntry");
                ASSERT_TRUE(Def);
                const auto BodyKey = QueryKey::makeBody({*Def});
                for (const auto Name : {"__getitem__", "__setitem__"})
                {
                    const auto Identifier = core::NamePool::instance().intern(Name);
                    const auto Probes = Engine.lookupProbesOf(BodyKey);
                    const auto Probe = std::ranges::find(Probes, Identifier, &LookupProbe::ProbedName);
                    ASSERT_NE(Probe, Probes.end());
                    EXPECT_TRUE(Probe->Found);
                }
                const auto Messages = Harness.dumpDiagnostics();
                EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), Warnings && Round != 2 ? 1U : 0U) << Messages;
                EXPECT_EQ(Messages.contains("getter-trial"), Warnings && Round == 1);
                EXPECT_EQ(Messages.contains("setter-trial"), Warnings && Round == 3);
                const auto* Body = Session.findLoweredBody(BodyLookupKey{*Def});
                if (Round == 2)
                {
                    EXPECT_TRUE(Result.HirModules.empty());
                    EXPECT_FALSE(Body);
                    INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaAmbiguousOverload));
                    EXPECT_EQ(Diag->Span.getBegin().getByteOffset(), Text.find("e[0] = 1"));
                    ASSERT_EQ(Diag->Related.size(), 2U);
                    continue;
                }
                ASSERT_TRUE(Body);
                ASSERT_EQ(Body->RootBlock->Statements.size(), 2U);
                if (Round == 1)
                {
                    const auto* Write = hir::dynCast<hir::HirAssignStmt>(Body->RootBlock->Statements[1]);
                    ASSERT_TRUE(Write);
                    const auto* Ref = hir::dynCast<hir::HirDerefExpr>(Write->Target);
                    ASSERT_TRUE(Ref);
                    const auto* Read = hir::dynCast<hir::HirCallExpr>(Ref->PtrExpr);
                    ASSERT_TRUE(Read && Read->directTarget());
                    EXPECT_EQ(Read->directTarget()->Callee, Harness.findDecl(*Module, "__getitem__"));
                    EXPECT_NE(Read->directTarget()->Instance, nullptr);
                }
                else
                {
                    const auto* Stmt = hir::dynCast<hir::HirExprStmt>(Body->RootBlock->Statements[1]);
                    ASSERT_TRUE(Stmt);
                    const auto* Call = hir::dynCast<hir::HirCallExpr>(Stmt->Expr);
                    ASSERT_TRUE(Call && Call->directTarget());
                    const auto* Header = Session.findLoadedDeclHeader(Call->directTarget()->Callee);
                    ASSERT_TRUE(Header);
                    EXPECT_EQ(core::NamePool::instance().text(Header->Name), "__setitem__");
                    EXPECT_NE(Call->directTarget()->Instance, nullptr);
                }
            }
        }
    }
} // namespace ink::sema::test
