#include "../parser/parser_test_support.h"

namespace ink::frontend::ast::test
{
    using ASTDumperTest = parser::test::ParserTest;

    // A forward declaration has no member list. Enum cases preserve attributes, individual discriminants and dynamic names.
    TEST_F(ASTDumperTest, DistinguishesForwardDeclarationsEmptyBodiesAndEnumCases)
    {
        EXPECT_EQ(dumpSource("struct F; struct E {}"), "(TranslationUnit (struct F ;) (struct E (Members)))");
        EXPECT_EQ(dumpSource("enum Color { #[deprecated] case Red, Green = 3, $#(last); }"), "(TranslationUnit (enum Color (Members (EnumCase (Attr (Item (MetaPath deprecated))) (Variant Red) (Variant Green = (Int 3)) (Variant (DynIdent (Id last)))))))");
        EXPECT_EQ(dumpSource("extend *T { public using Item = Box[T]; }"), "(TranslationUnit (Extend (Pointer (NamedType T)) (Members (TypeAlias public Item = (Index (Id Box) [(Id T)])))))");
    }

    // Options, optional parameter lists, generic attribute paths and the decorator body remain distinct in the dump.
    TEST_F(ASTDumperTest, PreservesMetaOptionsAndDeclarationParameters)
    {
        EXPECT_EQ(dumpSource("public attribute[target = MetaTarget.Field] tag;"), "(TranslationUnit (AttributeDecl public (Options (target (Member (Id MetaTarget) Field))) tag))");
        EXPECT_EQ(dumpSource("attribute[repeatable = true] tag(x: i32 = 1);"), "(TranslationUnit (AttributeDecl (Options (repeatable true)) tag (Params (Param x (NamedType i32) = (Int 1)))))");
        EXPECT_EQ(dumpSource("decorator[target = T, role = R] wrap(x: T) -> T { return x; }"), "(TranslationUnit (DecoratorDecl (Options (target (Id T)) (role (Id R))) wrap (Params (Param x (NamedType T))) -> (NamedType T) (Block (Return (Id x)))))");
        EXPECT_EQ(dumpSource("#[M.Tag[T], Empty[]] func f() -> void;"), "(TranslationUnit (FuncDecl (Attr (Item (MetaPath M Tag [(Id T)])) (Item (MetaPath Empty []))) f (Params) -> (NamedType void) ;))");
    }

    // Conditional bases retain the difference between an expanded single base, a splice list and a fallback.
    TEST_F(ASTDumperTest, PreservesConditionalBaseBranchesAndTypeSuffixes)
    {
        EXPECT_EQ(dumpSource("struct S : comptime if (a) A... elif (b) ${ B, C } else D {}"), "(TranslationUnit (struct S (Bases (ComptimeBaseIf (Id a) (Expand (NamedType A)) elif (Id b) (SpliceBases (NamedType B) (NamedType C)) else (NamedType D))) (Members)))");
        EXPECT_EQ(dumpTypeSource("(T).Item[U]"), "(ParenType (Id T) Item[(Id U)])");
    }

    // Declaration slots, labels and single versus pack splices survive nested compile-time control flow.
    TEST_F(ASTDumperTest, PreservesComptimeDeclarationSlotsJumpsAndSplices)
    {
        EXPECT_EQ(dumpSource("comptime {} $(decls)...;"), "(TranslationUnit (ComptimeBlockDecl top-level (Block)) (SplicePackDecl (Splice (Id decls))))");
        EXPECT_EQ(dumpSource("comptime if (a) $(one); elif (b) ${}"), "(TranslationUnit (ComptimeDeclIf top-level (Id a) (SpliceDecl (Splice (Id one))) elif (Id b) (SpliceDecls)))");
        EXPECT_EQ(dumpSource("struct S { loop: comptime for (x in xs) ${ comptime continue loop; comptime break; } }"), "(TranslationUnit (struct S (Members (ComptimeDeclFor type-member label loop (ForIn x in (Id xs)) (SpliceDecls (ComptimeContinueDecl type-member loop) (ComptimeBreakDecl type-member))))))");
    }

    // Statement headers distinguish a declaration from an assignment list and keep multi-item switch arms separate from default.
    TEST_F(ASTDumperTest, PreservesInitializersElifAndSwitchArms)
    {
        EXPECT_EQ(dumpFuncBody("if (var x = 1; x) {} elif (y = 2; y) {} else {}"), "(Block (If (InitCond (VarDecl var (Bind x = (Int 1))) (Id x)) (Block) elif (InitCond (Init (Assign = (Id y) (Int 2))) (Id y)) (Block) else (Block)))");
        EXPECT_EQ(dumpFuncBody("switch (x) { case 1, 2: { break; } default: { return; } }"), "(Block (Switch (Id x) (Case (Int 1) (Int 2) (Block (Break))) (Default (Block (Return)))))");
        EXPECT_EQ(dumpFuncBody("for (i = 0; ; i += 1) {}"), "(Block (For (ForClassic (Init (Assign = (Id i) (Int 0))) <none> (Step (Assign += (Id i) (Int 1)))) (Block)))");
    }

    // Runtime and compile-time loops preserve the jump label and keep do-while conditions after their body.
    TEST_F(ASTDumperTest, DistinguishesLoopKindsLabeledJumpsAndDefer)
    {
        EXPECT_EQ(dumpFuncBody("outer: while (a) { defer {} break outer; } do { continue; } while (b);"), "(Block (Labeled outer (While (Id a) (Block (Defer (Block)) (Break outer)))) (DoWhile (Block (Continue)) (Id b)))");
        EXPECT_EQ(dumpFuncBody("ct: comptime for (x in xs) { comptime continue ct; comptime break; }"), "(Block (Labeled ct (ComptimeFor (ForIn x in (Id xs)) (Block (ComptimeContinue ct) (ComptimeBreak)))))");
        EXPECT_EQ(dumpFuncBody("comptime if (a) $(gen); elif (b) {}"), "(Block (ComptimeIf (Id a) (SpliceDecl (Splice (Id gen))) elif (Id b) (Block)))");
    }

    // Float spellings are lossless, raw characters remain marked and decoded control characters are escaped in one line of output.
    TEST_F(ASTDumperTest, DistinguishesRawAndDecodedLiterals)
    {
        EXPECT_EQ(dumpExprSource("1.25e+03"), "(Float 1.25e+03)");
        EXPECT_EQ(dumpExprSource("'\\n'"), "(Char 10)");
        EXPECT_EQ(dumpExprSource("r'A'"), "(Char raw 65)");
        EXPECT_EQ(dumpExprSource("\"\"\"a\\r\\t\\x00b\"\"\""), "(Str multiline \"a\\r\\t\\x00b\")");
        EXPECT_EQ(dumpExprSource("r\"\"\"a\\b\r\nc\"\"\""), "(Str raw multiline \"a\\\\b\\nc\")");
        EXPECT_EQ(dumpExprSource("lambda(x: i32) -> i32 { return x; }"), "(Lambda (Params (x : (NamedType i32))) -> (NamedType i32) (Block (Return (Id x))))");
    }

    // After one replay the inner quote distinguishes inherited expression and dynamic-name substitutions from local splices.
    TEST_F(ASTDumperTest, DistinguishesNestedQuoteSubstitutions)
    {
        const auto [Unit, Slot] = replayQuoteBody(CodeSlotKind::Expr, "quote[CodeKind.Expr] { $$(x) + $(y) + $#(z) }");
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_TRUE(Slot.Succeeded);
        ASSERT_NE(Slot.Expression, nullptr);
        EXPECT_EQ(dumpExpr(*Slot.Expression), "(Quote [(Member (Id CodeKind) Expr)] (QSplice (Id x)) (QRaw PLUS) (QSubst (Splice@1#0 (Id y))) (QRaw PLUS) (QSubstDyn (DynIdent@1#1 (Id z))))");
    }

    // Recovery nodes in each family have a distinct dump, even when a child or type is absent during construction.
    TEST(ASTErrorDumpTest, DistinguishesErrorNodesFromMissingChildren)
    {
        EXPECT_EQ(dumpDecl(ErrorDecl({})), "(ErrorDecl)");
        EXPECT_EQ(dumpStmt(ErrorStmt({})), "(ErrorStmt)");
        EXPECT_EQ(dumpExpr(ErrorExpr({})), "(ErrorExpr)");
        EXPECT_EQ(dumpType(ErrorType({})), "(ErrorType)");
        EXPECT_EQ(dumpExpr(SpliceExpr(nullptr, {})), "(Splice <null>)");
        EXPECT_EQ(dumpDecl(ExtendDecl(nullptr, nullptr, {}, {}, {})), "(Extend <null> (Members))");
    }
} // namespace ink::frontend::ast::test
