#include "sema_test_helpers.h"

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/comptime_value.h"

#include <bit>
#include <limits>

namespace ink::sema::test
{
    namespace
    {
        // A function containing only compile-time bindings and a folded return
        // must have just the return statement in its runtime body.
        const ComptimeValue* returnedConstant(SemaTestHarness& Harness, ModuleId Module, std::string_view Name)
        {
            const auto Def = Harness.findDecl(Module, Name);
            const auto* Body = Def ? Harness.Session->findLoweredBody(BodyLookupKey{*Def}) : nullptr;
            INK_RETURN_IF(!Body || Body->RootBlock->Statements.size() != 1U || Body->RootBlock->Statements.front()->kind() != hir::HirStmtKind::Return, nullptr);
            const auto* Expr = static_cast<const hir::HirReturnStmt*>(Body->RootBlock->Statements.front())->Value;
            INK_RETURN_IF(!Expr || Expr->kind() != hir::HirExprKind::ConstVal, nullptr);
            return &Harness.Session->constValPool().get(static_cast<const hir::HirConstValExpr*>(Expr)->Value);
        }
    } // namespace

    // Aliased global and function imports cannot be compared during required constant evaluation.
    TEST(CheckedValuesTest, DefersExternalAddressComparisonsAndPreservesNullChecks)
    {
        const std::string Imports = R"ink(
#[abi("C")] #[linkImport("v")] var x: i32;
#[abi("C")] #[linkImport("v")] var y: i32;
#[abi("C")] #[linkImport("f")] func a() -> i32;
#[abi("C")] #[linkImport("f")] func b() -> i32;
#[abi("C")] #[linkExport("other")] var exported: i32 = 0;
)ink";
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", Imports + R"ink(
public var same: bool = &x == &y;
public var sameFn: bool = a == b;
public func nonNull() -> bool { return comptime(&x != nullptr); }
public func sameAddress() -> bool { return comptime(&x == &x); }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        for (const auto* Name : {"same", "sameFn"})
        {
            const auto Def = Harness.findDecl(*Module, Name);
            ASSERT_TRUE(Def);
            EXPECT_FALSE(Harness.Session->findMaterializedGlobalInit(*Def, nullptr));
            EXPECT_NE(Harness.Session->findLoweredBody(BodyLookupKey{*Def, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit}), nullptr);
        }
        for (const auto* Name : {"sameAddress", "nonNull"})
        {
            const auto* Const = returnedConstant(Harness, *Module, Name);
            ASSERT_NE(Const, nullptr);
            EXPECT_TRUE(Const->boolValue());
        }
        for (const auto* Expr : {"&x == &y", "!(&x != &y)", "&x != &exported", "&exported == &y", "a == b"})
        {
            expectSourceDiagnostic(Imports + "comptime const result: bool = " + Expr + ";", core::DiagnosticKind::SemaComptimeInvalidPtrCompare);
        }
    }

    // A non-null mutable pointer may stay in comptime, but cannot escape via a binding, an inline result or a mutable argument.
    TEST(CheckedValuesTest, RejectsNonNullMutablePointerMaterialization)
    {
        constexpr std::pair<const char*, const char*> Cases[] = {
            {"public func f() -> *i32 { return comptime(&x); }", "comptime(&x)"},
            {"public func f() -> void { const p = comptime(&x); }", "comptime(&x)"},
            {"const p: *i32 = comptime(&x);", "comptime(&x)"},
            {"comptime const p: *i32 = &x; const result: *i32 = p;", "p"},
            {"comptime const p: *i32 = &x; public func f() -> *i32 { return p; }", "p"},
            {"comptime const p: *i32 = &x; public func f() -> *const i32 { return p; }", "p"},
            {"public func f() -> *i32 { comptime const p: *i32 = &x; return p; }", "p"},
            {"public func f() -> *i32 { comptime var p: *i32 = nullptr; p = &x; return p; }", "p"},
            {"func take(p: *i32) -> void {} public func f() -> void { take(comptime(&x)); }", "comptime(&x)"},
            {"public func f(take: func_ptr(*i32) -> void) -> void { take(comptime(&x)); }", "comptime(&x)"},
            {R"ink(#[abi("C"), linkImport] func take(n: i32, ...) -> void; public func f() -> void { take(1, comptime(&x)); })ink", "comptime(&x)"},
        };
        for (const auto& [Body, Span] : Cases)
        {
            SCOPED_TRACE(Body);
            const auto Source = std::string("var x: i32 = 1; ") + Body;
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaMaterializeMutablePtrForbidden));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), Span);
        }
    }

    // Only the result crosses the stage boundary when a mutable address is compared or converted to a read-only pointer.
    TEST(CheckedValuesTest, AllowsComptimePointerUseAndReadOnlyMaterialization)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
var x: i32 = 1;
comptime const p: *i32 = &x;
comptime const empty: *i32 = nullptr;
public func same() -> bool { return comptime(p == &x); }
public func select() -> bool { comptime var local: *i32 = &x; return comptime if (local != nullptr) true else false; }
public func snapshot() -> *i32 { return empty; }
public func direct() -> *const i32 { return comptime(&x); }
public func nested() -> *const i32 { return comptime(comptime(p)); }
func read(ptr: *const i32) -> i32 { return *ptr; }
public func call() -> i32 { return read(comptime(&x)); }
public func choose(b: bool) -> i32 { return read(if (b) comptime(&x) else &x); }
public func indirect(reader: func_ptr(*const i32) -> i32) -> i32 { return reader(comptime(&x)); }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto X = Harness.findDecl(*Module, "x");
        ASSERT_TRUE(X);
        for (const auto* Name : {"same", "select"})
        {
            const auto* Value = returnedConstant(Harness, *Module, Name);
            ASSERT_NE(Value, nullptr);
            ASSERT_EQ(Value->Kind, ComptimeValueKind::Bool);
            EXPECT_TRUE(Value->boolValue());
        }
        const auto* Empty = returnedConstant(Harness, *Module, "snapshot");
        ASSERT_NE(Empty, nullptr);
        EXPECT_EQ(Empty->Kind, ComptimeValueKind::NullPtr);
        for (const auto* Name : {"direct", "nested"})
        {
            const auto* Value = returnedConstant(Harness, *Module, Name);
            ASSERT_NE(Value, nullptr);
            ASSERT_EQ(Value->Kind, ComptimeValueKind::StaticGlobalAddr);
            EXPECT_EQ(Value->globalAddrValue().GlobalDef, *X);
            EXPECT_TRUE(Harness.Session->typeTable().get(Value->Type).IsConstQual);
        }
        for (const auto* Name : {"call", "indirect", "choose"})
        {
            const auto Def = Harness.findDecl(*Module, Name);
            ASSERT_TRUE(Def);
            const auto* Body = Harness.Session->findLoweredBody(BodyLookupKey{*Def});
            ASSERT_NE(Body, nullptr);
            ASSERT_EQ(Body->RootBlock->Statements.size(), 1U);
            const auto* Return = hir::dynCast<hir::HirReturnStmt>(Body->RootBlock->Statements.front());
            ASSERT_NE(Return, nullptr);
            const auto* Call = hir::dynCast<hir::HirCallExpr>(Return->Value);
            ASSERT_NE(Call, nullptr);
            ASSERT_EQ(Call->OrderedEvalArgs.size(), 1U);
            const auto* Arg = Call->OrderedEvalArgs.front();
            EXPECT_EQ(Arg->kind(), std::string_view(Name) == "choose" ? hir::HirExprKind::Conditional : hir::HirExprKind::ConstVal);
            EXPECT_TRUE(Harness.Session->typeTable().get(Arg->type()).IsConstQual);
        }
    }

    // Runtime address formation remains legal and only a non-null mutable global initializer needs a dynamic body.
    TEST(CheckedValuesTest, DistinguishesDynamicAndStaticPointerInitializers)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
var x: i32 = 1;
var writable: *i32 = &x;
const fixed: *i32 = &x;
const readonly: *const i32 = &x;
const explicitReadonly: *const i32 = comptime(&x);
var empty: *i32 = nullptr;
public func address() -> *i32 { return &x; }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        for (const auto* Name : {"writable", "fixed"})
        {
            const auto Def = Harness.findDecl(*Module, Name);
            ASSERT_TRUE(Def);
            EXPECT_FALSE(Harness.Session->findMaterializedGlobalInit(*Def, nullptr));
            EXPECT_NE(Harness.Session->findLoweredBody(BodyLookupKey{*Def, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit}), nullptr);
        }
        for (const auto* Name : {"readonly", "explicitReadonly", "empty"})
        {
            const auto Def = Harness.findDecl(*Module, Name);
            ASSERT_TRUE(Def);
            const auto Init = Harness.Session->findMaterializedGlobalInit(*Def, nullptr);
            ASSERT_TRUE(Init);
            EXPECT_EQ(Harness.Session->constValPool().get(*Init).Kind, std::string_view(Name) == "empty" ? ComptimeValueKind::NullPtr : ComptimeValueKind::StaticGlobalAddr);
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{*Def, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit}), nullptr);
        }
    }

    // A huge exact shift of zero stays zero and the largest unsigned result still fits its contextual target.
    TEST(CheckedValuesTest, NarrowsExactIntegerResultsAtTheUnsignedBoundary)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
public func zero() -> i64 { return 0 << (1 << 200); }
public func largest() -> u64 { return (1 << 64) - 1; }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Zero = returnedConstant(Harness, *Module, "zero");
        const auto* Largest = returnedConstant(Harness, *Module, "largest");
        ASSERT_NE(Zero, nullptr);
        ASSERT_NE(Largest, nullptr);
        ASSERT_EQ(Zero->Kind, ComptimeValueKind::SignedInt);
        ASSERT_EQ(Largest->Kind, ComptimeValueKind::UnsignedInt);
        EXPECT_EQ(Zero->intValue().tryGetInt64(), 0);
        EXPECT_EQ(Largest->intValue().tryGetUInt64(), std::numeric_limits<std::uint64_t>::max());

        SemaTestHarness Overflow;
        ASSERT_TRUE(Overflow.addSourceModule("app", "public func tooLarge() -> u64 { return 1 << 64; }"));
        EXPECT_FALSE(Overflow.compile().Succeeded);
        EXPECT_EQ(Overflow.countDiagnostic(core::DiagnosticKind::SemaUntypedIntOutOfRangeForTarget), 1U) << Overflow.dumpDiagnostics();
    }

    // Forward references suspend inside an expression, resume both operands, and skip unselected comptime arms.
    TEST(CheckedValuesTest, ResumesLongConstantChainsInEitherDeclarationOrder)
    {
        constexpr std::size_t Depth = 4096U;
        for (bool Reverse : {false, true})
        {
            std::string Source;
            for (std::size_t I = 0; I <= Depth; ++I)
            {
                const auto Index = Reverse ? Depth - I : I;
                const auto Init = Index == Depth ? "1" : "1 + c" + std::to_string(Index + 1U);
                Source += "comptime const c" + std::to_string(Index) + ": i32 = " + Init + ";\n";
            }
            Source += R"ink(
comptime const result: i32 = comptime if (enabled) c0 + tail else result;
comptime const enabled: bool = true;
comptime const tail: i32 = c4096 + c4096;
public func g() -> i32 { return result; }
)ink";
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Mod);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto* Value = returnedConstant(Harness, *Mod, "g");
            ASSERT_NE(Value, nullptr);
            EXPECT_EQ(Value->intValue().tryGetInt64(), 4099);
        }
    }

    // A skipped operand requires the declared type, not the unfinished constant's value.
    TEST(CheckedValuesTest, ChecksShortCircuitTypesWithoutForcingSkippedValues)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", "comptime const a: bool = false && a; comptime const b: bool = true || b; public func f() -> bool { return comptime(!a && b); }");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Value = returnedConstant(Harness, *Module, "f");
        ASSERT_NE(Value, nullptr);
        EXPECT_TRUE(Value->boolValue());
        expectSourceDiagnostic("comptime const a: bool = false && b; comptime const b: i32 = 1;", core::DiagnosticKind::SemaTypeMismatch);
        expectSourceDiagnostic("comptime const a: bool = true || missing;", core::DiagnosticKind::SemaUndefinedSymbol);
    }

    // Casts from Unicode scalars truncate the low bits or zero extend before interpreting the destination sign.
    TEST(CheckedValuesTest, FoldsExplicitCharacterCastsByBitPattern)
    {
        struct Example
        {
                const char* Escape;
                std::int64_t I8;
                std::uint64_t U8;
                std::uint64_t U16;
                std::uint64_t Wide;
        };
        constexpr Example Cases[] = {
            {R"(\u007F)", 127, 127U, 127U, 127U},
            {R"(\u0080)", -128, 128U, 128U, 128U},
            {R"(\u00FF)", -1, 255U, 255U, 255U},
            {R"(\u0100)", 0, 0U, 256U, 256U},
            {R"(\u4E2D)", 45, 45U, 0x4E2DU, 0x4E2DU},
            {R"(\U0010FFFF)", -1, 255U, 0xFFFFU, 0x10FFFFU},
        };
        for (const auto& Example : Cases)
        {
            SCOPED_TRACE(Example.Escape);
            BuiltinSemaTestHarness Harness;
            std::string Source;
            for (const std::string Type : {"i8", "u8", "u16", "u32", "u64"})
            {
                Source += "public func as_" + Type + "() -> " + Type + " { return comptime(cast[" + Type + "]('" + Example.Escape + "')); }\n";
            }
            const auto Module = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Module);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto* I8 = returnedConstant(Harness, *Module, "as_i8");
            const auto* U8 = returnedConstant(Harness, *Module, "as_u8");
            const auto* U16 = returnedConstant(Harness, *Module, "as_u16");
            const auto* U32 = returnedConstant(Harness, *Module, "as_u32");
            const auto* U64 = returnedConstant(Harness, *Module, "as_u64");
            ASSERT_TRUE(I8 && U8 && U16 && U32 && U64);
            EXPECT_EQ(I8->intValue().tryGetInt64(), Example.I8);
            EXPECT_EQ(U8->intValue().tryGetUInt64(), Example.U8);
            EXPECT_EQ(U16->intValue().tryGetUInt64(), Example.U16);
            EXPECT_EQ(U32->intValue().tryGetUInt64(), Example.Wide);
            EXPECT_EQ(U64->intValue().tryGetUInt64(), Example.Wide);
        }
        expectSourceDiagnostic("func bad(x: i32) -> char { return cast[char](x); }", core::DiagnosticKind::SemaIllegalCastConversion);
    }

    // A failed local, header or discard expression cannot be mistaken for a statement with no runtime effect.
    TEST(CheckedValuesTest, RejectsInvalidUntypedUnaryOperations)
    {
        for (const auto* Body : {"const bad = ~1.0;", "if (const bad = ~1.0; true) {}", "_ = ~1.0;", "const _ = ~1.0;"})
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", std::string("public func f() -> void { ") + Body + " }");
            ASSERT_TRUE(Mod);
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp), 1U) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedSyntax));
            const auto Def = Harness.findDecl(*Mod, "f");
            ASSERT_TRUE(Def);
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{*Def}), nullptr);
        }
    }

    // Typed MIN / -1 and MIN % -1 agree with the runtime wrapping operations.
    TEST(CheckedValuesTest, FoldsWrappingDivisionAndRemainder)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public func quotient() -> i8 { comptime const m: i8 = -128; return comptime(m / -1); }
public func remainder() -> i8 { comptime const m: i8 = -128; return comptime(m % -1); }
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Quotient = returnedConstant(Harness, *Mod, "quotient");
        const auto* Remainder = returnedConstant(Harness, *Mod, "remainder");
        ASSERT_NE(Quotient, nullptr);
        ASSERT_NE(Remainder, nullptr);
        EXPECT_EQ(Quotient->intValue().tryGetInt64(), -128);
        EXPECT_EQ(Remainder->intValue().tryGetInt64(), 0);
    }

    // A reached typed divide-by-zero has its own diagnostic in every required constant context.
    TEST(CheckedValuesTest, ReportsReachedConstantDivisionByZero)
    {
        const char* Cases[] = {
            "comptime const n: i32 = 1; comptime const x: i32 = n / 0;",
            "comptime const n: i32 = 1; const x: i32 = n / 0;",
            "public func f() -> i32 { comptime const n: i32 = 1; return comptime(-(n % 0)); }",
            "public func f() -> void { comptime const n: i32 = 1; comptime const _ = 2 + n / 0; }",
            "public func f() -> void { comptime var n: i32 = 1; n /= 0; }",
        };
        for (const auto* Source : Cases)
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaComptimeIntDivByZero), 1U) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeForbiddenOperation));
        }
    }

    // Runtime division retains its trap, while constant evaluation only visits the selected path.
    TEST(CheckedValuesTest, DefersRuntimeTrapsAndSkipsUnreachedOperations)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
comptime const n: i32 = 1;
func value() -> i32 { return 1; }
var dynamicLeft: i32 = n / 0 + value();
var dynamicRight: i32 = value() + n / 0;
public func runtime() -> i32 { return n / 0; }
public func branch() -> i32 { return comptime(if (true) n else n / 0); }
public func logical() -> bool { return comptime(false && n / 0 == 0); }
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Branch = returnedConstant(Harness, *Mod, "branch");
        const auto* Logical = returnedConstant(Harness, *Mod, "logical");
        ASSERT_NE(Branch, nullptr);
        ASSERT_NE(Logical, nullptr);
        EXPECT_EQ(Branch->intValue().tryGetInt64(), 1);
        EXPECT_FALSE(Logical->boolValue());
    }

    // Identity bit casts preserve the sign bit of zero and the payload of a quiet NaN.
    TEST(CheckedValuesTest, PreservesFloatingPointBitPatterns)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public func zeroBits() -> u32 { return comptime(bitCast[u32](bitCast[f32](cast[f32](-0.0)))); }
public func nanBits() -> u64 { return comptime(bitCast[u64](bitCast[f64](bitCast[f64](cast[u64](0x7ff8000000000001))))); }
public func unordered() -> bool { comptime const x = bitCast[f32](cast[u32](0x7fc00001)); return comptime(x != x && !(x <= x)); }
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Zero = returnedConstant(Harness, *Mod, "zeroBits");
        const auto* NaN = returnedConstant(Harness, *Mod, "nanBits");
        const auto* Unordered = returnedConstant(Harness, *Mod, "unordered");
        ASSERT_NE(Zero, nullptr);
        ASSERT_NE(NaN, nullptr);
        ASSERT_NE(Unordered, nullptr);
        EXPECT_EQ(Zero->intValue().tryGetUInt64(), 0x80000000U);
        EXPECT_EQ(NaN->intValue().tryGetUInt64(), 0x7ff8000000000001ULL);
        EXPECT_TRUE(Unordered->boolValue());
    }

    // Saturation compares against exact powers of two and truncates in-range fractions toward zero.
    TEST(CheckedValuesTest, SaturatesFloatConversionsAtTargetBounds)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public func hi() -> i64 { return comptime(cast[i64](9223372036854775808.0)); }
public func lo() -> i64 { return comptime(cast[i64](-9223372036854775808.0)); }
public func top() -> u64 { return comptime(cast[u64](18446744073709551616.0)); }
public func narrow() -> i8 { return comptime(cast[i8](-127.5)); }
public func nanToZero() -> u8 { return comptime(cast[u8](bitCast[f32](cast[u32](0x7fc00001)))); }
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* High = returnedConstant(Harness, *Mod, "hi");
        const auto* Low = returnedConstant(Harness, *Mod, "lo");
        const auto* Top = returnedConstant(Harness, *Mod, "top");
        const auto* Narrow = returnedConstant(Harness, *Mod, "narrow");
        const auto* NaN = returnedConstant(Harness, *Mod, "nanToZero");
        ASSERT_NE(High, nullptr);
        ASSERT_NE(Low, nullptr);
        ASSERT_NE(Top, nullptr);
        ASSERT_NE(Narrow, nullptr);
        ASSERT_NE(NaN, nullptr);
        EXPECT_EQ(High->intValue().tryGetInt64(), std::numeric_limits<std::int64_t>::max());
        EXPECT_EQ(Low->intValue().tryGetInt64(), std::numeric_limits<std::int64_t>::min());
        EXPECT_EQ(Top->intValue().tryGetUInt64(), std::numeric_limits<std::uint64_t>::max());
        EXPECT_EQ(Narrow->intValue().tryGetInt64(), -127);
        EXPECT_EQ(NaN->intValue().tryGetUInt64(), 0U);
    }

    // Only typed data pointers have ordering and only single-slot functions have built-in equality.
    TEST(CheckedValuesTest, ChecksComparisonBeforeNullConversion)
    {
        SemaTestHarness Invalid;
        ASSERT_TRUE(Invalid.addSourceModule("app", R"ink(
public func left(p: *i32) -> bool { return nullptr < p; }
public func right(p: *i32) -> bool { return p >= nullptr; }
public func pair(a: func() -> void, b: func() -> void) -> bool { return a == b; }
)ink"));
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_EQ(Invalid.countDiagnostic(core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp), 3U) << Invalid.dumpDiagnostics();
        SemaTestHarness Valid;
        ASSERT_TRUE(Valid.addSourceModule("app", R"ink(
public func data(p: *i32, q: *const i32) -> bool { return p < q || nullptr == p; }
public func code(a: func_ptr() -> void, b: func_ptr() -> void) -> bool { return a != b && b != nullptr; }
)ink"));
        EXPECT_TRUE(Valid.compile().Succeeded) << Valid.dumpDiagnostics();
    }

    // Compile-time assignments capture their current values and contribute no runtime slot initializers.
    TEST(CheckedValuesTest, UpdatesCompileTimeLocalsAndDiscardsWithoutRuntimeStatements)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
public func f() -> i32 {
    comptime var x: i32;
    x = 7;
    comptime const before: i32;
    before = x;
    x += 2;
    comptime const _ = x * 2;
    comptime var _ = before;
    return comptime(before * 10 + x);
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* Result = returnedConstant(Harness, *Mod, "f");
        ASSERT_NE(Result, nullptr);
        EXPECT_EQ(Result->intValue().tryGetInt64(), 79);
    }

    // A discarded binding still requires a constant value, and writes must stay within their expansion flow.
    TEST(CheckedValuesTest, RejectsInvalidCompileTimeLocalAccess)
    {
        using enum core::DiagnosticKind;
        const std::pair<const char*, core::DiagnosticKind> Cases[] = {
            {"comptime const _ = a;", SemaComptimeForbiddenOperation},
            {"comptime var x: i32 = a;", SemaComptimeForbiddenOperation},
            {"comptime var x: i32 = 1; x = a;", SemaComptimeForbiddenOperation},
            {"comptime var x: i32; x += 1;", SemaUseOfUninitializedVar},
            {"comptime var x: i32; _ = x;", SemaUseOfUninitializedVar},
            {"comptime const x: i32 = 1; x = 2;", SemaInvalidPlaceWriteOrMutBorrow},
            {"comptime var x: i32 = 1; if (true) { x = 2; }", SemaInvalidPlaceWriteOrMutBorrow},
            {"comptime var x: i32 = 1; defer { x += 1; }", SemaInvalidPlaceWriteOrMutBorrow},
        };
        for (const auto& [Body, Kind] : Cases)
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", std::string("public func f(a: i32) -> void { ") + Body + " }"));
            EXPECT_FALSE(Harness.compile().Succeeded) << Body;
            EXPECT_EQ(Harness.countDiagnostic(Kind), 1U) << Body << Harness.dumpDiagnostics();
        }
    }

    // Both &g and addrOf(g) materialize static global addresses, null/pointer comparisons fold at comptime, func bindings match, and runtime-crossing NaNs canonicalize.
    TEST(CheckedValuesTest, FoldsStaticAddressesPointerEqualityFuncValueAndRuntimeNaNCanonicalization)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
const G: i32 = 123;
const P1: *const i32 = &G;
const P2: *const i32 = addrOf(G);
comptime const CP: *const i32 = &G;
func tick() -> i32 { return 7; }
public func checkNullEq() -> bool { return comptime(cast[*const i32](nullptr) == nullptr); }
public func checkAddrNe() -> bool { return comptime(&G != nullptr && &G == &G); }
public func checkFuncBinding() -> func() -> i32
{
    const f = tick;
    const g: func() -> i32 = tick;
    _ = g;
    return f;
}
public func payloadInsideComptime() -> u32
{
    comptime const payload: f32 = bitCast[f32](cast[u32](0x7FC00001));
    return comptime(bitCast[u32](payload));
}
public func canonicalAcrossRuntimeBoundary() -> f32
{
    comptime const payload: f32 = bitCast[f32](cast[u32](0x7FC00001));
    return comptime(payload);
}
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();

        const auto P1Def = Harness.findDecl(*Mod, "P1");
        const auto P2Def = Harness.findDecl(*Mod, "P2");
        ASSERT_TRUE(P1Def && P2Def);
        const auto P1Init = Harness.Session->findMaterializedGlobalInit(*P1Def, nullptr);
        const auto P2Init = Harness.Session->findMaterializedGlobalInit(*P2Def, nullptr);
        ASSERT_TRUE(P1Init.has_value() && P2Init.has_value());
        EXPECT_EQ(Harness.Session->constValPool().get(*P1Init).Kind, ComptimeValueKind::StaticGlobalAddr);
        EXPECT_EQ(Harness.Session->constValPool().get(*P2Init).Kind, ComptimeValueKind::StaticGlobalAddr);

        const auto* NullEq = returnedConstant(Harness, *Mod, "checkNullEq");
        const auto* AddrNe = returnedConstant(Harness, *Mod, "checkAddrNe");
        const auto* ComptimePayload = returnedConstant(Harness, *Mod, "payloadInsideComptime");
        const auto* RuntimeCanon = returnedConstant(Harness, *Mod, "canonicalAcrossRuntimeBoundary");
        ASSERT_NE(NullEq, nullptr);
        ASSERT_NE(AddrNe, nullptr);
        ASSERT_NE(ComptimePayload, nullptr);
        ASSERT_NE(RuntimeCanon, nullptr);
        EXPECT_TRUE(NullEq->boolValue());
        EXPECT_TRUE(AddrNe->boolValue());
        EXPECT_EQ(ComptimePayload->intValue().tryGetUInt64(), 0x7FC00001ULL);
        EXPECT_EQ(std::bit_cast<std::uint32_t>(RuntimeCanon->float32Value()), 0x7FC00000U);
    }

    // Verify comptime-for by-const-reference iteration, comptime interface subtype meta-type check, and lambda invalid attribute rejection.
    TEST(CheckedValuesTest, ComptimeForConstRefInterfaceSubtypeAndLambdaAttributes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
interface IBase
{
    func id(&const self) -> i32;
}
interface ISub : IBase
{
    func extra(&const self) -> i32;
}
comptime func isBase(t: type) -> bool
{
    return t is IBase;
}
template[T: type]
comptime func checkSub() -> bool
{
    return isBase(T);
}
public func sumByConstRef() -> i32
{
    const pair: tuple[i32, i32, i32] = (10, 20, 12);
    var total: i32 = 0;
    comptime for (&const elem in pair)
    {
        total += elem;
    }
    return total;
}
public func isSubBase() -> bool
{
    return comptime(checkSub[ISub]());
}
)ink");
        ASSERT_TRUE(Mod) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto* SubBase = returnedConstant(Harness, *Mod, "isSubBase");
        ASSERT_NE(SubBase, nullptr);
        EXPECT_TRUE(SubBase->boolValue());

        // Lambda with conflicting #[hot] and #[cold] attributes must be rejected.
        {
            BuiltinSemaTestHarness BadHarness;
            ASSERT_TRUE(BadHarness.addSourceModule("bad_lambda", R"ink(
public func bad() -> void
{
    const f = #[hot] #[cold] lambda() -> i32 { return 1; };
    _ = f;
}
)ink"));
            EXPECT_FALSE(BadHarness.compile().Succeeded);
        }
    }
} // namespace ink::sema::test
