#include "sema_test_helpers.h"

#include "ink/sema/comptime/comptime_value.h"

#include <array>
#include <string>

namespace ink::sema::test
{
    // op-collection-literal. A repeated source is evaluated before the loop. The builder lives until finish.
    TEST(CollectionBuilderTest, BuildsOnePlaceAndReusesItForRepeatedBorrow)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Mark { func __deinit__(&self) -> void {} }
struct Sink {
    static func __list_builder__(capacity: usize) -> Sink { return Sink(); }
    func __list_push__(&self, item: &const Mark) -> void {}
    func __list_finish__(&self) -> Sink { return Sink(); }
    func __deinit__(&self) -> void {}
}
func build() -> void {
    var mark = Mark();
    const x: Sink = [Mark(); 0];
    const y: Sink = [Mark(); 1];
    const z: Sink = [mark; 2];
    const empty: Sink = [];
}
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "build");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        ASSERT_EQ(Body->RootBlock->Statements.size(), 5U);
        const std::array ExpectedCapacity{0U, 1U, 2U, 0U};
        for (std::size_t I = 0; I < ExpectedCapacity.size(); ++I)
        {
            const auto* Init = hir::dynCast<hir::HirSlotInitStmt>(Body->RootBlock->Statements[I + 1U]);
            ASSERT_TRUE(Init);
            const auto* Literal = hir::dynCast<hir::HirStmtExpr>(Init->InitValue);
            ASSERT_TRUE(Literal);
            const auto Steps = Literal->Block->Statements;
            ASSERT_EQ(Steps.size(), I == 3U ? 1U : 2U);
            const auto* Storage = hir::dynCast<hir::HirSlotInitStmt>(Steps[0]);
            ASSERT_TRUE(Storage);
            const auto* Factory = hir::dynCast<hir::HirCallExpr>(Storage->InitValue);
            ASSERT_TRUE(Factory && Factory->OrderedEvalArgs.size() == 1U);
            const auto* Capacity = hir::dynCast<hir::HirConstValExpr>(Factory->OrderedEvalArgs[0]);
            ASSERT_TRUE(Capacity);
            EXPECT_EQ(Harness.Session->constValPool().get(Capacity->Value).intValue().tryGetUInt64(), ExpectedCapacity[I]);
            const auto* Finish = hir::dynCast<hir::HirCallExpr>(Literal->ResultExpr);
            ASSERT_TRUE(Finish && Finish->directTarget());
            EXPECT_TRUE(Finish->OrderedEvalArgs.empty());
            const auto* Receiver = hir::dynCast<hir::HirBindRefExpr>(Finish->calleeOrReceiver());
            ASSERT_TRUE(Receiver);
            EXPECT_EQ(hir::cast<hir::HirSlotRefExpr>(Receiver->TargetPlace)->Slot, Storage->Slot);
            const auto Actions = Body->CleanupScopes[Literal->Block->Scope.Index].Actions;
            ASSERT_EQ(Actions.size(), 1U);
            EXPECT_EQ(Actions[0].TargetSlot, Storage->Slot);
            if (I == 0U)
            {
                const auto* Block = hir::dynCast<hir::HirBlockStmt>(Steps[1]);
                ASSERT_TRUE(Block && Block->Statements.size() == 1U);
                EXPECT_EQ(Block->Statements.front()->kind(), hir::HirStmtKind::SlotInit);
                EXPECT_EQ(Body->CleanupScopes[Block->Scope.Index].Actions.size(), 1U);
            }
            else if (I == 1U)
            {
                EXPECT_EQ(Steps[1]->kind(), hir::HirStmtKind::Expr);
            }
            else if (I == 2U)
            {
                const auto* Block = hir::dynCast<hir::HirBlockStmt>(Steps[1]);
                ASSERT_TRUE(Block && Block->Statements.size() == 3U);
                const auto* Capture = hir::dynCast<hir::HirSlotInitStmt>(Block->Statements.front());
                ASSERT_TRUE(Capture && Body->LocalSlots[Capture->Slot.Index].IsReferenceBinding);
                const auto* Loop = hir::dynCast<hir::HirWhileStmt>(Block->Statements.back());
                ASSERT_TRUE(Loop && Loop->BodyBlock->Statements.size() == 2U);
                const auto* Call = hir::cast<hir::HirCallExpr>(hir::cast<hir::HirExprStmt>(Loop->BodyBlock->Statements.front())->Expr);
                ASSERT_EQ(Call->OrderedEvalArgs.size(), 1U);
                const auto* Borrow = hir::dynCast<hir::HirBindRefExpr>(Call->OrderedEvalArgs[0]);
                ASSERT_TRUE(Borrow && Borrow->IsConstRef);
                const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Borrow->TargetPlace);
                ASSERT_TRUE(Deref);
                EXPECT_EQ(hir::cast<hir::HirSlotRefExpr>(Deref->PtrExpr)->Slot, Capture->Slot);
            }
        }
    }

    // op-collection-literal. A spread alone cannot pick between protocols. An invalid insertion cannot silently become an array.
    TEST(CollectionBuilderTest, RejectsAmbiguousInvalidAndNoncopyableSources)
    {
        using enum core::DiagnosticKind;
        const std::string Both = R"ink(
struct Sink {
    static func __list_builder__(capacity: usize) -> Sink { return Sink(); }
    func __list_push__(&self, item: i32) -> void {}
    func __list_finish__(&self) -> Sink { return Sink(); }
    static func __map_builder__(capacity: usize) -> Sink { return Sink(); }
    func __map_insert__(&self, key: i32, item: i32) -> void {}
    func __map_finish__(&self) -> Sink { return Sink(); }
}
)ink";
        expectSourceDiagnostic(Both + "func f(a: array[i32, 1]) -> Sink { return [a...]; }", SemaCollectionLiteralProtocolAmbiguous);
        expectSourceDiagnostic("struct Bad {} func f() -> Bad { return []; }", SemaIterOrCollectionProtocolInvalid);
        const std::string NoCopy = R"ink(
struct Item { func __deinit__(&self) -> void {} }
struct Sink {
    static func __list_builder__(capacity: usize) -> Sink { return Sink(); }
    func __list_push__(&self, item: Item) -> void {}
    func __list_finish__(&self) -> Sink { return Sink(); }
}
)ink";
        expectSourceDiagnostic(NoCopy + "func f() -> Sink { return [Item(); 2]; }", SemaNotCopyConstructible);
        expectSourceDiagnostic(NoCopy + "func f(x: Item) -> Sink { return [x; 1]; }", SemaNotCopyConstructible);
    }

    // call-overload-context. Independent fixed-array typing beats a retyped shape. An empty literal has no such preference.
    TEST(CollectionBuilderTest, RanksIndependentAndContextuallyRetypedArguments)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
func pick(items: array[i32, 2]) -> i32 { return 1; }
func pick(items: array[i64, 2]) -> i32 { return 2; }
func view(items: slice[i32]) -> i32 { return 3; }
func run() -> i32 { return pick([1, 2]) + view([]) + view([1, 2]); }
)ink");
        ASSERT_TRUE(Mod && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "run");
        ASSERT_TRUE(Def);
        const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
        ASSERT_TRUE(Body);
        const auto* Return = hir::cast<hir::HirReturnStmt>(Body->RootBlock->Statements.front());
        const auto* Sum = hir::cast<hir::HirBinaryArithExpr>(Return->Value);
        const auto* Pair = hir::cast<hir::HirBinaryArithExpr>(Sum->Lhs);
        const auto* Array = hir::cast<hir::HirCallExpr>(Pair->Lhs)->OrderedEvalArgs.front();
        const auto* Empty = hir::cast<hir::HirCallExpr>(Pair->Rhs)->OrderedEvalArgs.front();
        const auto* View = hir::cast<hir::HirCallExpr>(Sum->Rhs)->OrderedEvalArgs.front();
        const auto& Table = Harness.Session->typeTable();
        EXPECT_EQ(Table.get(Array->type()).ElementType, Table.builtinInt(64U, hir::Signedness::Signed));
        EXPECT_EQ(Empty->kind(), hir::HirExprKind::ConstVal);
        EXPECT_EQ(Empty->type(), View->type());
        EXPECT_EQ(hir::cast<hir::HirCastExpr>(View)->CastKind, hir::HirCastKind::ArrayToSliceView);
        EXPECT_EQ(Table.get(View->type()).ElementType, Table.builtinInt(32U, hir::Signedness::Signed));
        expectSourceDiagnostic("func f(a: slice[i32]) -> void {} func f(a: slice[i64]) -> void {} func g() -> void { f([]); }", core::DiagnosticKind::SemaAmbiguousOverload);
    }

    // call-overload-ranking. Binary, reversed and compound operators share contextual matching and replay only the selected literal.
    TEST(CollectionBuilderTest, ContextualOperatorArguments)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
struct Narrow {
    func __add__(&const self, v: array[u8, 1]) -> Narrow { return Narrow(); }
    func __contains__(&const self, v: array[u8, 1]) -> bool { return true; }
    func __iadd__(&self, v: array[u8, 0]) -> void {}
}
struct Wide {
    #[deprecated("losing-narrow")]
    func __add__(&const self, v: array[u8, 1]) -> i32 { return 1; }
    #[deprecated("winning-wide")]
    func __add__(&const self, v: array[i64, 1]) -> i32 { return 2; }
    func __contains__(&const self, v: array[u8, 0]) -> bool { return true; }
}
func run() -> void {
    var n = Narrow();
    _ = n.__add__([1]);
    _ = n + [1];
    _ = [1] in n;
    _ = [1] !in n;
    n += [];
    n += [1];
    _ = [] in Wide();
    _ = Wide() + [1];
}
)ink"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnDeprecatedUse), 1U);
        EXPECT_TRUE(Harness.dumpDiagnostics().contains("winning-wide"));
        EXPECT_FALSE(Harness.dumpDiagnostics().contains("losing-narrow"));
        expectSourceDiagnostic(R"ink(
struct Options {
    func __add__(&const self, v: slice[i32]) -> i32 { return 1; }
    func __add__(&const self, v: slice[i64]) -> i32 { return 2; }
}
func run() -> i32 { return Options() + []; }
)ink",
                               core::DiagnosticKind::SemaAmbiguousOverload);
    }

    // op-collection-literal. Reject malformed declarations even when no literal uses the builder.
    TEST(CollectionBuilderTest, ChecksCollectionSignaturesAtDeclaration)
    {
        using enum core::DiagnosticKind;
        expectSourceDiagnostic("struct Sink { func __list_push__(&self) -> i32 { return 5; } }", SemaProtocolSignatureInvalid);
        expectSourceDiagnostic("struct Sink { static func __list_builder__(cap: i32) -> Sink { return Sink(); } }", SemaProtocolSignatureInvalid);
        expectSourceDiagnostic("struct Sink { func __list_push__(&self, item: &i32) -> void {} }", SemaProtocolSignatureInvalid);
        expectSourceDiagnostic("struct Sink { func __map_insert__(&self, k: i32) -> void {} }", SemaProtocolSignatureInvalid);
        expectSourceDiagnostic("struct Sink { func __list_push__(&self, x:i32) -> void {} func __list_push__(&self, x:i64) -> void {} }", SemaProtocolSignatureInvalid);
        expectSourceDiagnostic("struct Sink { template[T: type] func __list_push__(&self, x:T) -> void {} }", SemaProtocolSignatureInvalid);
        expectSourceDiagnostic("union Bad { var n:i32; } struct Sink { static func __list_builder__(n: usize) -> Bad { return Bad(n = 0); } }", SemaProtocolSignatureInvalid);
        expectSourceDiagnostic("struct Sink { func __map_finish__(&const self) -> Sink { return Sink(); } }", SemaProtocolSignatureInvalid);
    }

    // op-index-protocol. Contextual literals work in both the key and the value, including the reference path.
    TEST(CollectionBuilderTest, UsesCandidateTypesForIndexOperands)
    {
        constexpr auto Decls = R"ink(
struct Sink {
    static func __list_builder__(capacity: usize) -> Sink { return Sink(); }
    func __list_push__(&self, item: i32) -> void {}
    func __list_finish__(&self) -> Sink { return Sink(); }
}
struct X {
    func __setitem__(&self, value: Sink, key: usize) -> void {}
}
struct Y {
    var v: Sink;
    func __getitem__(&self, key: Sink) -> &Sink { return self.v; }
}
)ink";
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", std::string(Decls) + R"ink(
func f() -> void {
    var x = X();
    x[0] = [];
    x[0] = [1, 2];
    x.__setitem__([], 0);
    x.__setitem__([1, 2], 0);
    var z: Sink = [];
    x[0] = z;
    var y = Y(Sink());
    y[[]] = [3];
    _ = y[[1, 2]];
}
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        expectSourceDiagnostic(std::string(Decls) + R"ink(
struct Both {
    var v: Sink;
    func __getitem__(&self, key: usize) -> &Sink { return self.v; }
    func __setitem__(&self, value: Sink, key: usize) -> void {}
}
func f() -> void { var b = Both(Sink()); b[0] = []; }
)ink",
                               core::DiagnosticKind::SemaAmbiguousOverload);
    }
} // namespace ink::sema::test
