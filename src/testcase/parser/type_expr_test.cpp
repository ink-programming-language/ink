#include "parser_test_support.h"

namespace ink::frontend::parser::test
{
    // Pointer and reference types preserve nested qualifiers, paths, generics, function types and parenthesized type expressions.
    TEST_F(ParserTest, ParsesPointerAndReferenceTypesWithConstQualifiers)
    {
        EXPECT_EQ(dumpTypeSource("*i32"), "(Pointer (NamedType i32))");
        EXPECT_EQ(dumpTypeSource("*const i32"), "(Pointer const (NamedType i32))");
        EXPECT_EQ(dumpTypeSource("&i32"), "(Reference (NamedType i32))");
        EXPECT_EQ(dumpTypeSource("&const *const i32"), "(Reference const (Pointer const (NamedType i32)))");
        EXPECT_EQ(dumpTypeSource("**const i32"), "(Pointer (Pointer const (NamedType i32)))");
        EXPECT_EQ(dumpTypeSource("func(&const T, *U) -> &R"), "(FuncType (Params ((Reference const (NamedType T))) ((Pointer (NamedType U)))) -> (Reference (NamedType R)))");
        EXPECT_EQ(dumpTypeSource("tuple[]"), "(NamedType tuple[])");
        EXPECT_EQ(dumpTypeSource("Tuple[i32, *Ts...]"), "(NamedType Tuple[(Id i32) (Expand (Unary * (Id Ts)))])");
        EXPECT_EQ(dumpTypeSource("Outer[T].Pack...[i][U]"), "(NamedType Outer[(Id T)] Pack...[(Id i)][(Id U)])");
        EXPECT_EQ(dumpTypeSource("$(container)[i32]"), "(NamedType (Splice (Id container))[(Id i32)])");
        EXPECT_EQ(dumpTypeSource("#[abi(\"C\")] func(const ref i32, Ts..., ...) -> *i32"), "(FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) (Params (const ref (NamedType i32)) ((NamedType Ts) ...) ...) -> (Pointer (NamedType i32)))");
        EXPECT_EQ(dumpTypeSource("(typeof(x))"), "(ParenType (Call (Id typeof) (Id x)))");
    }

    // Function pointer spelling survives pointer, attributed, nested and generic type expression contexts.
    TEST_F(ParserTest, PreservesFuncPtrTypeSpelling)
    {
        EXPECT_EQ(dumpTypeSource("func_ptr(i32) -> i32"), "(FuncType func_ptr (Params ((NamedType i32))) -> (NamedType i32))");
        EXPECT_EQ(dumpTypeSource("*#[abi(\"C\")] func_ptr(i32, ...) -> i32"), "(Pointer (FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) func_ptr (Params ((NamedType i32)) ...) -> (NamedType i32)))");
        EXPECT_EQ(dumpTypeSource("func_ptr(func() -> void) -> *func_ptr(Ts...) -> bool"), "(FuncType func_ptr (Params ((FuncType (Params) -> (NamedType void)))) -> (Pointer (FuncType func_ptr (Params ((NamedType Ts) ...)) -> (NamedType bool))))");
        EXPECT_EQ(dumpTypeSource("array[func_ptr() -> void, 1]"), "(NamedType array[(FuncTypeExpr (FuncType func_ptr (Params) -> (NamedType void))) (Int 1)])");
        EXPECT_EQ(dumpExprSource("func_ptr() -> void == func() -> void"), "(Bin == (FuncTypeExpr (FuncType func_ptr (Params) -> (NamedType void))) (FuncTypeExpr (FuncType (Params) -> (NamedType void))))");
        EXPECT_EQ(dumpExprSource("..func_ptr() -> void"), "(Range .. <none> (FuncTypeExpr (FuncType func_ptr (Params) -> (NamedType void))))");
    }

    // A callback alias, event field initialized to nullptr, pointer array and calls parse together without treating func_ptr as a declaration.
    TEST_F(ParserTest, ParsesFuncPtrCallbackRegistrationAndDispatch)
    {
        const auto Unit = parseSource("using Handler = func_ptr(i32) -> void; struct Event { var callback: Handler = nullptr; } func notify(n: i32) -> void {} func emit() -> void { var e = Event(); e.callback = notify; e.callback?.(1); const callbacks: array[func_ptr(i32) -> void, 2] = [notify, notify]; for (cb in callbacks) { cb(2); } }");
        EXPECT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_NE(Unit.Root, nullptr);
        EXPECT_EQ(Unit.Root->Items.size(), 4U);
    }

    // Pointer literals and patterns use nullptr. A guarded chain keeps each base, index and argument once under the fallback.
    TEST_F(ParserTest, ParsesPointerChecksAndGuardedAccessWithFallback)
    {
        EXPECT_EQ(dumpExprSource("nullptr"), "nullptr");
        EXPECT_EQ(dumpExprSource("null"), "(Id null)");
        EXPECT_EQ(dumpExprSource("p != nullptr"), "(Bin != (Id p) nullptr)");
        EXPECT_EQ(dumpExprSource("match (p) { nullptr => 0, _ => 1 }"), "(MatchExpr (Id p) (Arm (LitPat nullptr) => (Int 0)) (Arm (Wildcard) => (Int 1)))");
        EXPECT_EQ(dumpExprSource("get()?.items?.[index()]?.(arg()) orelse fallback()"), "(Bin orelse (OptCall (OptIndex (OptMember (Call (Id get)) items) [(Call (Id index))]) (Call (Id arg))) (Call (Id fallback)))");
        EXPECT_EQ(dumpExprSource("f($(p)?.value orelse 0)"), "(Call (Id f) (Bin orelse (OptMember (Splice (Id p)) value) (Int 0)))");
        EXPECT_EQ(dumpExprSource("(a orelse b)?.value orelse 0"), "(Bin orelse (OptMember (Paren (Bin orelse (Id a) (Id b))) value) (Int 0))");
        EXPECT_EQ(dumpTypeSource("optional[type]"), "(NamedType optional[(Id type)])");
        EXPECT_EQ(dumpTypeSource("Box[&const T]"), "(NamedType Box[(Unary &const (Id T))])");
        EXPECT_EQ(dumpExprSource("optional[*i32]()"), "(Call (Index (Id optional) [(Unary * (Id i32))]))");
        EXPECT_EQ(dumpExprSource("optional[*i32](nullptr)"), "(Call (Index (Id optional) [(Unary * (Id i32))]) nullptr)");
        expectHasDiagnostic("const V: i32 = p?.value orelse ;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = p?.;", DiagnosticKind::ParserExpectedToken);
    }

    // Ordinary allocation and placement construction share type, argument, and postfix grammar. Forward takes exactly one expression.
    TEST_F(ParserTest, ParsesPlacementConstructionAndForwarding)
    {
        EXPECT_EQ(dumpExprSource("new T()"), "(New (NamedType T))");
        EXPECT_EQ(dumpExprSource("new[&u.value] T(forward(v))"), "(New (At (Unary & (Member (Id u) value))) (NamedType T) (Forward (Id v)))");
        EXPECT_EQ(dumpExprSource("new[slot()] Box[T](size = 1, args...,).value"), "(Member (New (At (Call (Id slot))) (NamedType Box[(Id T)]) (NamedArg size (Int 1)) (Expand (Id args))) value)");
        EXPECT_EQ(dumpExprSource("forward(p orelse q)?.value"), "(OptMember (Forward (Bin orelse (Id p) (Id q))) value)");
        EXPECT_EQ(dumpExprSource("..forward(x)"), "(Range .. <none> (Forward (Id x)))");
        EXPECT_EQ(dumpExprSource("..new T()"), "(Range .. <none> (New (NamedType T)))");
        expectHasDiagnostic("const p = new[] T();", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const p = new[&u.value] T;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const v = forward();", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const v = forward(a, b);", DiagnosticKind::ParserUnclosedDelimiter);
    }

    // The former prefix operator is an ordinary callee, and adjacent expressions require a separator.
    TEST_F(ParserTest, ParsesTryAsIdentifierAndRejectsUnaryTry)
    {
        EXPECT_EQ(dumpExprSource("try(read())"), "(Call (Id try) (Call (Id read)))");
        expectHasDiagnostic("const value = try read();", DiagnosticKind::ParserExpectedToken);
    }

    // Operator precedence and associativity follow the full grammar hierarchy from orelse down to multiplicative, unary, and postfix, while explicit cast primitives parse as generic calls and infix 'as' expressions are rejected.
    TEST_F(ParserTest, EnforcesExpressionPrecedenceAndAssociativity)
    {
        EXPECT_EQ(dumpExprSource("a || b && c == d orelse e..f | g ^ h & i << j + k * -l"), "(Bin orelse (Bin || (Id a) (Bin && (Id b) (Bin == (Id c) (Id d)))) (Range .. (Id e) (Bin | (Id f) (Bin ^ (Id g) (Bin & (Id h) (Bin << (Id i) (Bin + (Id j) (Bin * (Id k) (Unary - (Id l))))))))))");
        // 'orelse' is right-associative.
        EXPECT_EQ(dumpExprSource("a orelse b orelse c"), "(Bin orelse (Id a) (Bin orelse (Id b) (Id c)))");
        // Standard binary operators are left-associative.
        EXPECT_EQ(dumpExprSource("10 - 3 - 2"), "(Bin - (Bin - (Int 10) (Int 3)) (Int 2))");
        EXPECT_EQ(dumpExprSource("a + b - c"), "(Bin - (Bin + (Id a) (Id b)) (Id c))");
        EXPECT_EQ(dumpExprSource("16 / 4 / 2"), "(Bin / (Bin / (Int 16) (Int 4)) (Int 2))");
        EXPECT_EQ(dumpExprSource("a * b / c % d"), "(Bin % (Bin / (Bin * (Id a) (Id b)) (Id c)) (Id d))");
        EXPECT_EQ(dumpExprSource("a << b >> c"), "(Bin >> (Bin << (Id a) (Id b)) (Id c))");
        EXPECT_EQ(dumpExprSource("a & b & c"), "(Bin & (Bin & (Id a) (Id b)) (Id c))");
        EXPECT_EQ(dumpExprSource("a ^ b ^ c"), "(Bin ^ (Bin ^ (Id a) (Id b)) (Id c))");
        EXPECT_EQ(dumpExprSource("a | b | c"), "(Bin | (Bin | (Id a) (Id b)) (Id c))");
        EXPECT_EQ(dumpExprSource("a && b && c"), "(Bin && (Bin && (Id a) (Id b)) (Id c))");
        EXPECT_EQ(dumpExprSource("a || b || c"), "(Bin || (Bin || (Id a) (Id b)) (Id c))");
        // Type tests 'is' / '!is' and membership 'in' / '!in' sit at ComparisonExpr precedence.
        EXPECT_EQ(dumpExprSource("x is Circle"), "(TypeTest is (Id x) (NamedType Circle))");
        EXPECT_EQ(dumpExprSource("x !is *Circle"), "(TypeTest !is (Id x) (Pointer (NamedType Circle)))");
        EXPECT_EQ(dumpExprSource("x !in maybeRange orelse 0..10"), "(Bin orelse (Bin !in (Id x) (Id maybeRange)) (Range .. (Int 0) (Int 10)))");
        // Explicit cast primitives parse uniformly as generic postfix calls without infix CastExpr.
        EXPECT_EQ(dumpExprSource("cast[i32](42)"), "(Call (Index (Id cast) [(Id i32)]) (Int 42))");
        EXPECT_EQ(dumpExprSource("dynCast[Circle](shape)?.radius"), "(OptMember (Call (Index (Id dynCast) [(Id Circle)]) (Id shape)) radius)");
        EXPECT_EQ(dumpExprSource("checkCast[i32](opt)"), "(Call (Index (Id checkCast) [(Id i32)]) (Id opt))");
        EXPECT_EQ(dumpExprSource("constCast[ptr[u8]](p)"), "(Call (Index (Id constCast) [(Index (Id ptr) [(Id u8)])]) (Id p))");
        EXPECT_EQ(dumpExprSource("ptrCast[*#[abi(\"C\")] func(i32) -> i32](sym)"), "(Call (Index (Id ptrCast) [(Unary * (FuncTypeExpr (FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) (Params ((NamedType i32))) -> (NamedType i32))))]) (Id sym))");
        // Infix 'as' cast syntax is removed; 'as' is reserved strictly for import aliases.
        expectHasDiagnostic("const V: i32 = x as i32;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i64 = *p as i64;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: (User as JsonCodec).Output = 1;", DiagnosticKind::ParserExpectedToken);
    }

    // All six RangeExpr forms work cleanly, and '..' immediately before 'orelse', '!in', or '!is' terminates the range.
    TEST_F(ParserTest, ParsesAllRangeFormsAndRangeBoundaryDisambiguations)
    {
        EXPECT_EQ(dumpExprSource(".."), "(Range .. <none> <none>)");
        EXPECT_EQ(dumpExprSource("..10"), "(Range .. <none> (Int 10))");
        EXPECT_EQ(dumpExprSource("..=10"), "(Range ..= <none> (Int 10))");
        EXPECT_EQ(dumpExprSource("1.."), "(Range .. (Int 1) <none>)");
        EXPECT_EQ(dumpExprSource("1..10"), "(Range .. (Int 1) (Int 10))");
        EXPECT_EQ(dumpExprSource("1..=10"), "(Range ..= (Int 1) (Int 10))");
        EXPECT_EQ(dumpExprSource("a.. orelse b"), "(Bin orelse (Range .. (Id a) <none>) (Id b))");
        // Critical Step 10 boundary: '..' followed by '!in' / '!is' ends the range.
        EXPECT_EQ(dumpExprSource("a.. !in rs"), "(Bin !in (Range .. (Id a) <none>) (Id rs))");
        EXPECT_EQ(dumpExprSource("a.. !is Range"), "(TypeTest !is (Range .. (Id a) <none>) (NamedType Range))");
    }

    // Chained tuple index accesses split exponent-free decimal float literals after '.' and '?.', while rejecting floats with exponents, non-decimal bases, and leading zeros consistently across single, spaced, chained, and quote-replayed accesses.
    TEST_F(ParserTest, SplitsChainedTupleIndexAccesses)
    {
        EXPECT_EQ(dumpExprSource("t.0"), "(TupleIdx (Id t) 0)");
        EXPECT_EQ(dumpExprSource("t.10"), "(TupleIdx (Id t) 10)");
        EXPECT_EQ(dumpExprSource("t.0.0"), "(TupleIdx (TupleIdx (Id t) 0) 0)");
        EXPECT_EQ(dumpExprSource("t.0.1"), "(TupleIdx (TupleIdx (Id t) 0) 1)");
        EXPECT_EQ(dumpExprSource("t?.0.1"), "(TupleIdx (OptTupleIdx (Id t) 0) 1)");
        EXPECT_EQ(dumpExprSource("t.0.1.2"), "(TupleIdx (TupleIdx (TupleIdx (Id t) 0) 1) 2)");
        EXPECT_EQ(dumpExprSource("t.10.20"), "(TupleIdx (TupleIdx (Id t) 10) 20)");
        expectHasDiagnostic("const V: i32 = t.1e2;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.0x0;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t?.0x1;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.0b1;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.0o7;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.0x0 .0;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.0 .0x0;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.0b0.0;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.0o0.0;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.00;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.01;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.0.01;", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = t.01.0;", DiagnosticKind::ParserInvalidSyntax);

        // Quote replay enforces the same decimal-only and no-leading-zero tuple index rules.
        for (const char* BadQuote : {
                 "const Q: i32 = quote[CodeKind.Expr] { t.0x0 };",
                 "const Q: i32 = quote[CodeKind.Expr] { t.0.01 };",
             })
        {
            SCOPED_TRACE(BadQuote);
            ParsedUnit Unit = parseSource(BadQuote);
            ASSERT_TRUE(Unit.Succeeded);
            const auto* Var = ast::cast<ast::VarDecl>(Unit.Root->Items[0]);
            const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
            Diagnostics.clear();
            const ParsedCodeSlot Slot = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Quote->Tokens, Unit.Source, Quote->getSourceRange());
            EXPECT_FALSE(Slot.Succeeded);
            bool FoundInvalidSyntax = false;
            for (const core::Diagnostic& Entry : Diagnostics.diagnostics())
            {
                if (Entry.Kind == DiagnosticKind::ParserInvalidSyntax)
                {
                    FoundInvalidSyntax = true;
                    break;
                }
            }
            EXPECT_TRUE(FoundInvalidSyntax);
        }
    }

    // Postfix chains support regular/optional calls, subscripts/generics, pack indexing, dynamic spliced members, and named/pack arguments.
    TEST_F(ParserTest, ParsesPostfixChainsAndSeededSpliceArguments)
    {
        EXPECT_EQ(dumpExprSource("obj?.$(name)?.[T, U...]?.(a = 1, $(k) = 2, $(x) + 1, args...)...[0]"), "(PackIndex (OptCall (OptIndex (OptMember (Id obj) (Splice (Id name))) [(Id T) (Expand (Id U))]) (NamedArg a (Int 1)) (NamedArg (Splice (Id k)) (Int 2)) (Bin + (Splice (Id x)) (Int 1)) (Expand (Id args))) (Int 0))");
        EXPECT_EQ(dumpExprSource("arr[0]"), "(Index (Id arr) [(Int 0)])");
        EXPECT_EQ(dumpExprSource("super.$(m)"), "(SuperMember (Splice (Id m)))");
        EXPECT_EQ(dumpExprSource("super(1, key = 2)"), "(SuperCall (Int 1) (NamedArg key (Int 2)))");
        EXPECT_EQ(dumpExprSource("comptime(loadConfig(\"app.json\")).port"), "(Member (Comptime (Call (Id loadConfig) (Str \"app.json\"))) port)");
        EXPECT_EQ(dumpExprSource("**const i32"), "(Unary * (Unary *const (Id i32)))");
    }

    // FuncType and LambdaExpr dispatch deterministically with leading attributes and comptime without backtracking or postfix ambiguity, and FuncType participates directly in unary and binary expressions without extra parentheses.
    TEST_F(ParserTest, DispatchesFuncTypeAndLambdaDeterministically)
    {
        EXPECT_EQ(dumpExprSource("func() -> A.B"), "(FuncTypeExpr (FuncType (Params) -> (NamedType A B)))");
        EXPECT_EQ(dumpExprSource("#[abi(\"C\")] func(i32) -> A[B]"), "(FuncTypeExpr (FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) (Params ((NamedType i32))) -> (NamedType A[(Id B)])))");
        EXPECT_EQ(dumpExprSource("(func() -> A).B"), "(Member (Paren (FuncTypeExpr (FuncType (Params) -> (NamedType A)))) B)");
        EXPECT_EQ(dumpExprSource("func() -> i32 == func() -> i32"), "(Bin == (FuncTypeExpr (FuncType (Params) -> (NamedType i32))) (FuncTypeExpr (FuncType (Params) -> (NamedType i32))))");
        EXPECT_EQ(dumpExprSource("#[abi(\"C\")] func(i32) -> i32 == func(i32) -> i32"), "(Bin == (FuncTypeExpr (FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) (Params ((NamedType i32))) -> (NamedType i32))) (FuncTypeExpr (FuncType (Params ((NamedType i32))) -> (NamedType i32))))");
        EXPECT_EQ(dumpExprSource("*func() -> i32"), "(Unary * (FuncTypeExpr (FuncType (Params) -> (NamedType i32))))");
        EXPECT_EQ(dumpExprSource("#[abi(\"C\")] lambda[](x: i32) -> i32 { return x; }"), "(Lambda (Attr (Item (NamedType abi) (Args (Str \"C\")))) (Captures) (Params (x : (NamedType i32))) -> (NamedType i32) (Block (Return (Id x))))");
        EXPECT_EQ(dumpExprSource("#[inline] comptime lambda[const ref self, ref x, y = 1](a, b = 2, args: Ts...) => a + b"), "(Lambda (Attr (Item (NamedType inline))) comptime (Captures (const ref self) (ref x) (y = (Int 1))) (Params (a) (b = (Int 2)) (args : (NamedType Ts) ...)) (Bin + (Id a) (Id b)))");
        EXPECT_EQ(dumpExprSource("lambda[&const self, &x](&a, &const b) => a + b"), "(Lambda (Captures (const ref self) (ref x)) (Params (ref a) (const ref b)) (Bin + (Id a) (Id b)))");
        EXPECT_EQ(dumpExprSource("lambda() => f(x)"), "(Lambda (Params) (Call (Id f) (Id x)))");
    }

    // IfExpr, ComptimeIfExpr, MatchExpr, and ComptimeMatchExpr parse conditional and match expressions including splice arms and guards.
    TEST_F(ParserTest, ParsesControlFlowExpressions)
    {
        EXPECT_EQ(dumpExprSource("comptime if (c) a else if (d) b else e"), "(ComptimeIfExpr (Id c) (Id a) (IfExpr (Id d) (Id b) (Id e)))");
        EXPECT_EQ(dumpExprSource("comptime match (v) { $(genArms()), $(k) => 1, $(n): i32 if (n > 0) => n, _ => 0, }"), "(ComptimeMatchExpr (Id v) (Splice (Call (Id genArms))) (Arm (PathPat (NamedType (Splice (Id k)))) => (Int 1)) (Arm (BindPat (Splice (Id n)) : (NamedType i32)) if (Bin > (Id n) (Int 0)) => (Id n)) (Arm (Wildcard) => (Int 0)))");
    }

    // Match statements allow empty block fallbacks while match expressions require expression fallbacks such as literals, nullptr, or unit tuples.
    TEST_F(ParserTest, DistinguishesMatchStmtBlockFallbackFromMatchExprExpressionFallback)
    {
        const auto StmtUnit = parseSource("func f(x: i32) -> void { match (x) { 1 => {} _ => {} } }\n");
        ASSERT_TRUE(StmtUnit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(dumpExprSource("match (x) { 1 => 10, _ => 0 }"), "(MatchExpr (Id x) (Arm (LitPat 1) => (Int 10)) (Arm (Wildcard) => (Int 0)))");
        EXPECT_EQ(dumpExprSource("match (x) { 1 => 10, _ => nullptr }"), "(MatchExpr (Id x) (Arm (LitPat 1) => (Int 10)) (Arm (Wildcard) => nullptr))");
        EXPECT_EQ(dumpExprSource("match (x) { 1 => (), _ => () }"), "(MatchExpr (Id x) (Arm (LitPat 1) => (Tuple)) (Arm (Wildcard) => (Tuple)))");
        expectHasDiagnostic("func f(x: i32) -> i32 { return match (x) { 1 => 10, _ => {} }; }", DiagnosticKind::ParserExpectedToken);
    }

    // Tuples and collection literals handle 0/1/N-tuples, pack expansions, repeat arrays, maps, and unresolved pure spread collections.
    TEST_F(ParserTest, ParsesTuplesAndCollectionLiterals)
    {
        EXPECT_EQ(dumpExprSource("()"), "(Tuple)");
        EXPECT_EQ(dumpExprSource("(a)"), "(Paren (Id a))");
        EXPECT_EQ(dumpExprSource("(a,)"), "(Tuple (Id a))");
        EXPECT_EQ(dumpExprSource("(args...)"), "(Tuple (Expand (Id args)))");
        EXPECT_EQ(dumpExprSource("(a, args...)"), "(Tuple (Id a) (Expand (Id args)))");
        EXPECT_EQ(dumpExprSource("[]"), "(Array)");
        EXPECT_EQ(dumpExprSource("[:]"), "(Map)");
        EXPECT_EQ(dumpExprSource("[0; 10]"), "(ArrayRepeat (Int 0) (Int 10))");
        EXPECT_EQ(dumpExprSource("[1, a..., 2,]"), "(Array (Int 1) (Expand (Id a)) (Int 2))");
        EXPECT_EQ(dumpExprSource("[m1..., \"k\": 1, m2...,]"), "(Map (Expand (Id m1)) ((Str \"k\") : (Int 1)) (Expand (Id m2)))");
        EXPECT_EQ(dumpExprSource("[m1..., m2...]"), "(SpreadCollection (Id m1) (Id m2))");
        EXPECT_EQ(dumpExprSource("[m1..., 42]"), "(Array (Expand (Id m1)) (Int 42))");
        expectHasDiagnostic("const V: i32 = [\"a\": 1, 2];", DiagnosticKind::ParserExpectedToken);
    }

    // Non-associative comparisons, type tests, and ranges reject chained or higher-precedence trailing operators across outer lower-precedence boundaries.
    TEST_F(ParserTest, RejectsNonAssociativeEscapeAndHigherPrecedenceAfterTypeTestOrOpenRange)
    {
        // Valid combinations with lower-precedence outer operators remain accepted.
        EXPECT_EQ(dumpExprSource("x is i32 && y !is f64 || z is bool"), "(Bin || (Bin && (TypeTest is (Id x) (NamedType i32)) (TypeTest !is (Id y) (NamedType f64))) (TypeTest is (Id z) (NamedType bool)))");
        EXPECT_EQ(dumpExprSource("a + cast[T](b) * c"), "(Bin + (Id a) (Bin * (Call (Index (Id cast) [(Id T)]) (Id b)) (Id c)))");
        EXPECT_EQ(dumpExprSource("cast[U](cast[T](a)) + b"), "(Bin + (Call (Index (Id cast) [(Id U)]) (Call (Index (Id cast) [(Id T)]) (Id a))) (Id b))");
        EXPECT_EQ(dumpExprSource("a orelse b orelse c == d"), "(Bin orelse (Id a) (Bin orelse (Id b) (Bin == (Id c) (Id d))))");
        EXPECT_EQ(dumpExprSource("x is i32 orelse false"), "(Bin orelse (TypeTest is (Id x) (NamedType i32)) false)");

        // Non-associative comparison and range operators must not escape across outer lower-precedence operators.
        expectHasDiagnostic("const V: bool = a || b == c == d;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: bool = a && b < c < d;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: bool = a && b is T == c;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = a orelse b..c..d;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: bool = a == b..c..d;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = a orelse ..b..c;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = a..b..c;", DiagnosticKind::ParserExpectedToken);

        // Type tests ('is' / '!is') and open-ended ranges must not absorb higher-precedence operators.
        expectHasDiagnostic("const V: i32 = x is i32 + 1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = x is i32 * 2;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = x is i32..y;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = x !is i32 + 1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = a.. / 2;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = .. / 2;", DiagnosticKind::ParserExpectedToken);
    }

    // Unary '&' (address-of) and '*' (dereference) parse at UnaryExpr precedence, compose cleanly with binary '&'/'*', cast primitives, ranges, and dereference assignments, and coexist with ptr/const_ptr/mut_slice type forms.
    TEST_F(ParserTest, ParsesUnaryAddressOfAndDereferenceOperators)
    {
        EXPECT_EQ(dumpExprSource("&x"), "(Unary & (Id x))");
        EXPECT_EQ(dumpExprSource("&a.b"), "(Unary & (Member (Id a) b))");
        EXPECT_EQ(dumpExprSource("&arr[0]"), "(Unary & (Index (Id arr) [(Int 0)]))");
        EXPECT_EQ(dumpExprSource("*p"), "(Unary * (Id p))");
        EXPECT_EQ(dumpExprSource("**pp"), "(Unary * (Unary * (Id pp)))");
        EXPECT_EQ(dumpExprSource("&*p"), "(Unary & (Unary * (Id p)))");
        EXPECT_EQ(dumpExprSource("a * *p"), "(Bin * (Id a) (Unary * (Id p)))");
        EXPECT_EQ(dumpExprSource("a & &x"), "(Bin & (Id a) (Unary & (Id x)))");
        EXPECT_EQ(dumpExprSource("cast[i64](*p)"), "(Call (Index (Id cast) [(Id i64)]) (Unary * (Id p)))");
        EXPECT_EQ(dumpExprSource("cast[const_ptr[i32]](&x)"), "(Call (Index (Id cast) [(Index (Id const_ptr) [(Id i32)])]) (Unary & (Id x)))");
        EXPECT_EQ(dumpExprSource("0..*lenPtr"), "(Range .. (Int 0) (Unary * (Id lenPtr)))");
        EXPECT_EQ(dumpExprSource("..*lenPtr"), "(Range .. <none> (Unary * (Id lenPtr)))");
        EXPECT_EQ(dumpTypeSource("*const FILE"), "(Pointer const (NamedType FILE))");
        EXPECT_EQ(dumpTypeSource("mut_slice[u8]"), "(NamedType mut_slice[(Id u8)])");
        EXPECT_EQ(dumpFuncBody("*p = v; **pp += 1;"), "(Block (Assign = (Unary * (Id p)) (Id v)) (Assign += (Unary * (Unary * (Id pp))) (Int 1)))");
    }

    // Named generic arguments and associated type bindings work in both type and expression positions with identifier or spliced labels, preserve non-named spliced expressions and packs, replay inside quotes, and reject pack expansion on named generic arguments.
    TEST_F(ParserTest, ParsesNamedGenericArgsAndAssociatedTypeBindings)
    {
        EXPECT_EQ(dumpTypeSource("Iterator[Item = i32]"), "(NamedType Iterator[(NamedArg Item (Id i32))])");
        EXPECT_EQ(dumpTypeSource("Converter[i32, Out = optional[string],]"), "(NamedType Converter[(Id i32) (NamedArg Out (Index (Id optional) [(Id string)]))])");
        EXPECT_EQ(dumpTypeSource("Iterator[$(assocName) = func(i32) -> bool]"), "(NamedType Iterator[(NamedArg (Splice (Id assocName)) (FuncTypeExpr (FuncType (Params ((NamedType i32))) -> (NamedType bool))))])");
        EXPECT_EQ(dumpTypeSource("Box[$(T)..., $(U) + 1, $(Ps)...[0], A == B]"), "(NamedType Box[(Expand (Splice (Id T))) (Bin + (Splice (Id U)) (Int 1)) (PackIndex (Splice (Id Ps)) (Int 0)) (Bin == (Id A) (Id B))])");
        EXPECT_EQ(dumpExprSource("Iterator[Item = i32]"), "(Index (Id Iterator) [(NamedArg Item (Id i32))])");
        EXPECT_EQ(dumpExprSource("Converter[i32, $(outName) = string]"), "(Index (Id Converter) [(Id i32) (NamedArg (Splice (Id outName)) (Id string))])");
        EXPECT_EQ(dumpSource("using IntIter = Iterator[Item = i32];"), "(TranslationUnit (TypeAlias IntIter = (Index (Id Iterator) [(NamedArg Item (Id i32))])))");

        // Replay named generic arguments containing preparsed splices inside quote templates.
        ParsedUnit QuoteUnit = parseSource("const Q: i32 = quote[CodeKind.Expr] { Iterator[$(k) = $(v)] };");
        ASSERT_TRUE(QuoteUnit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* QuoteVar = ast::cast<ast::VarDecl>(QuoteUnit.Root->Items[0]);
        const auto* Quote = ast::cast<ast::QuoteExpr>(QuoteVar->Bindings[0].Init);
        const ParsedCodeSlot Slot = parseCodeSlot(Context, QuoteUnit.Context, ast::CodeSlotKind::Expr, Quote->Tokens, QuoteUnit.Source, Quote->getSourceRange());
        ASSERT_TRUE(Slot.Succeeded);
        EXPECT_EQ(Slot.SubstitutionOwner, 1U);
        EXPECT_EQ(ast::dumpExpr(*Slot.Expression), "(Index (Id Iterator) [(NamedArg (Splice@1#0 (Id k)) (Splice@1#1 (Id v)))])");

        // Named generic arguments cannot be followed by pack expansion '...'.
        expectHasDiagnostic("var it: Iterator[Item = i32...];", DiagnosticKind::ParserUnclosedDelimiter);
    }

    // implOf interface-qualified projections and parenthesized type suffixes support generics, pack-index suffixes, and chained associated type projections across declarations, signatures, expressions, patterns, pack expansions, and quote replay.
    TEST_F(ParserTest, ParsesParenthesizedTypeSuffixesAndInterfaceAssociatedTypeProjections)
    {
        EXPECT_EQ(dumpTypeSource("implOf[User, JsonCodec].Output"), "(NamedType implOf[(Id User) (Id JsonCodec)] Output)");
        EXPECT_EQ(dumpTypeSource("implOf[User, JsonCodec].Rebind[i32]"), "(NamedType implOf[(Id User) (Id JsonCodec)] Rebind[(Id i32)])");
        EXPECT_EQ(dumpTypeSource("implOf[User, I1].Iter.Item"), "(NamedType implOf[(Id User) (Id I1)] Iter Item)");
        EXPECT_EQ(dumpTypeSource("implOf[implOf[User, I1].Iter, I2].Item"), "(NamedType implOf[(Member (Index (Id implOf) [(Id User) (Id I1)]) Iter) (Id I2)] Item)");
        EXPECT_EQ(dumpTypeSource("*implOf[User, JsonCodec].Output"), "(Pointer (NamedType implOf[(Id User) (Id JsonCodec)] Output))");
        EXPECT_EQ(dumpTypeSource("std.builtin.implOf[User, JsonCodec].Output"), "(NamedType std builtin implOf[(Id User) (Id JsonCodec)] Output)");
        EXPECT_EQ(dumpTypeSource("(typeof(x)).Item"), "(ParenType (Call (Id typeof) (Id x)) Item)");
        EXPECT_EQ(dumpTypeSource("(chooseGeneric())[i32].Inner"), "(ParenType (Call (Id chooseGeneric))[(Id i32)] Inner)");
        EXPECT_EQ(dumpTypeSource("(choosePack())...[0]"), "(ParenType (Call (Id choosePack))...[(Int 0)])");
        EXPECT_EQ(dumpTypeSource("implOf[User, JsonCodec].$(assocName)[i32]"), "(NamedType implOf[(Id User) (Id JsonCodec)] (Splice (Id assocName))[(Id i32)])");
        EXPECT_EQ(dumpTypeSource("func(implOf[User, JsonCodec].Output) -> implOf[User, XmlCodec].Output"), "(FuncType (Params ((NamedType implOf[(Id User) (Id JsonCodec)] Output))) -> (NamedType implOf[(Id User) (Id XmlCodec)] Output))");

        // Spec example from docs/semantic/06-oop-and-interfaces.md (iface-disambig) parses cleanly without outer parentheses.
        const std::string SpecExample = "interface JsonCodec { assoc Output; func encode(const ref self) -> Self.Output; }\ninterface XmlCodec { assoc Output; func encode(const ref self) -> Self.Output; }\nstruct User { public var name: string; }\nextend User : JsonCodec { assoc Output = string; public func encode(const ref self) -> string { return \"{}\"; } }\nextend User : XmlCodec { assoc Output = array[u8, 4]; public func encode(const ref self) -> array[u8, 4] { return [0; 4]; } }\nfunc demo(u: User) -> void { const j: implOf[User, JsonCodec].Output = JsonCodec.encode(u); const x: implOf[User, XmlCodec].Output = implOf[User, XmlCodec].encode(u); }\n";
        const ParsedUnit SpecUnit = parseSource(SpecExample);
        ASSERT_TRUE(SpecUnit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        // implOf and parenthesized type projections compose with pack expansion, type tests, cast primitives, and binding patterns.
        EXPECT_EQ(dumpSource("struct S : implOf[T, I].Bases... {}"), "(TranslationUnit (struct S (Bases (Expand (NamedType implOf[(Id T) (Id I)] Bases))) (Members)))");
        EXPECT_EQ(dumpSource("func f(xs: (choosePack())...) -> void {}"), "(TranslationUnit (FuncDecl f (Params (Param xs (ParenType (Call (Id choosePack))) ...)) -> (NamedType void) (Block)))");
        EXPECT_EQ(dumpExprSource("v is implOf[User, JsonCodec].Output"), "(TypeTest is (Id v) (NamedType implOf[(Id User) (Id JsonCodec)] Output))");
        EXPECT_EQ(dumpExprSource("cast[implOf[User, JsonCodec].Output](v)"), "(Call (Index (Id cast) [(Member (Index (Id implOf) [(Id User) (Id JsonCodec)]) Output)]) (Id v))");
        EXPECT_EQ(dumpFuncBody("match (x) { v: implOf[User, JsonCodec].Output => {} _ => {} }"), "(Block (MatchStmt (Id x) (Arm (BindPat v : (NamedType implOf[(Id User) (Id JsonCodec)] Output)) => (Block)) (Arm (Wildcard) => (Block))))");

        // Quote replay preserves preparsed splices inside implOf interface-qualified projections.
        ParsedUnit QuoteUnit = parseSource("const Q: i32 = quote[CodeKind.Decl] { const j: implOf[User, JsonCodec].$(assocName) = JsonCodec.encode(u); };");
        ASSERT_TRUE(QuoteUnit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* QuoteVar = ast::cast<ast::VarDecl>(QuoteUnit.Root->Items[0]);
        const auto* Quote = ast::cast<ast::QuoteExpr>(QuoteVar->Bindings[0].Init);
        const ParsedCodeSlot Slot = parseCodeSlot(Context, QuoteUnit.Context, ast::CodeSlotKind::Decl, Quote->Tokens, QuoteUnit.Source, Quote->getSourceRange());
        ASSERT_TRUE(Slot.Succeeded);
        EXPECT_EQ(Slot.SubstitutionOwner, 1U);
        ASSERT_EQ(Slot.Decls.size(), 1U);
        EXPECT_EQ(ast::dumpDecl(*Slot.Decls[0]), "(VarDecl const (Bind j : (NamedType implOf[(Id User) (Id JsonCodec)] (Splice@1#0 (Id assocName))) = (Call (Member (Id JsonCodec) encode) (Id u))))");

        // Missing segment name after '.' in an interface or parenthesized type projection reports a diagnostic.
        expectHasDiagnostic("const j: implOf[User, JsonCodec]. = 1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const j: (typeof(x)). = 1;", DiagnosticKind::ParserExpectedToken);
    }

    // Unsafe function types, unsafe lambdas, and unsafe parenthesized expressions parse across type, unary, range, and expression contexts.
    TEST_F(ParserTest, ParsesUnsafeFuncTypesLambdasAndExpressions)
    {
        EXPECT_EQ(dumpTypeSource("unsafe func(ptr[u8]) -> void"), "(FuncType unsafe (Params ((NamedType ptr[(Id u8)]))) -> (NamedType void))");
        EXPECT_EQ(dumpTypeSource("*#[abi(\"C\")] unsafe func(i32) -> i32"), "(Pointer (FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) unsafe (Params ((NamedType i32))) -> (NamedType i32)))");
        EXPECT_EQ(dumpExprSource("unsafe func(i32) -> i32 == #[abi(\"C\")] unsafe func(i32) -> i32"), "(Bin == (FuncTypeExpr (FuncType unsafe (Params ((NamedType i32))) -> (NamedType i32))) (FuncTypeExpr (FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) unsafe (Params ((NamedType i32))) -> (NamedType i32))))");
        EXPECT_EQ(dumpExprSource("unsafe lambda[p](i: usize) -> u8 => *p"), "(Lambda unsafe (Captures (p)) (Params (i : (NamedType usize))) -> (NamedType u8) (Unary * (Id p)))");
        EXPECT_EQ(dumpExprSource("#[abi(\"C\")] unsafe lambda[](x: ptr[i32]) -> i32 { return *x; }"), "(Lambda (Attr (Item (NamedType abi) (Args (Str \"C\")))) unsafe (Captures) (Params (x : (NamedType ptr[(Id i32)]))) -> (NamedType i32) (Block (Return (Unary * (Id x)))))");
        EXPECT_EQ(dumpExprSource("0..unsafe(*n)"), "(Range .. (Int 0) (Unsafe (Unary * (Id n))))");
        EXPECT_EQ(dumpExprSource("unsafe(*p).x + 1"), "(Bin + (Member (Unsafe (Unary * (Id p))) x) (Int 1))");
    }
} // namespace ink::frontend::parser::test
