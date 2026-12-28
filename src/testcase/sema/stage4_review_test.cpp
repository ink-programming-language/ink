#include "sema_test_helpers.h"

#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/comptime/sandbox_file_reader.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/types/type_resolver.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>

namespace ink::sema::test
{
    namespace
    {
        std::string standardSource(const char* Path)
        {
            std::ifstream Input(std::filesystem::path(INK_REPO_SOURCE_DIR) / Path, std::ios::binary);
            std::ostringstream Contents;
            Contents << Input.rdbuf();
            return Contents.str();
        }

        void addStandardModules(SemaTestHarness& Harness)
        {
            ASSERT_TRUE(Harness.addSourceModule("std.builtin", standardSource("src/std/builtin.ink"), "std.builtin"));
            ASSERT_TRUE(Harness.addSourceModule("std.core.util", standardSource("src/std/core/util.ink"), "std.core"));
            ASSERT_TRUE(Harness.addSourceModule("std.core", standardSource("src/std/core/mod.ink"), "std.core", "src/std/core/mod.ink"));
        }

        void checkProgram(std::string Source, std::optional<core::DiagnosticKind> Expected = std::nullopt)
        {
            SemaTestHarness Harness;
            addStandardModules(Harness);
            ASSERT_TRUE(Harness.addSourceModule("app", std::move(Source))) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.compile().Succeeded, !Expected) << Harness.dumpDiagnostics();
            if (Expected)
            {
                EXPECT_TRUE(Harness.hasDiagnostic(*Expected)) << Harness.dumpDiagnostics();
            }
        }

        // Check frozen assignment plans, RHS side effects, copy destinations and callable conversions together.
        TEST(Stage4ReviewTest, AssignmentAndCopyPlans)
        {
            checkProgram(standardSource("src/testcase/std/assignment.ink"));
        }

        // Construct at the supplied address, including nested array defaults, repeated hooks and converted spreads.
        TEST(Stage4ReviewTest, ConstructionAndArrayPlans)
        {
            checkProgram(standardSource("src/testcase/std/construction.ink"));
            checkProgram("struct E { public func __construct__(&self, x: i32) -> void {} } comptime { const a = allocArray[array[E, 0]](1); freeArray(a); }", core::DiagnosticKind::SemaNoMatchingOverload);
        }

        // A cache hit must retain the concrete signature edge for every caller, in either declaration order.
        TEST(Stage4ReviewTest, GenericSignatureCacheInvalidation)
        {
            {
                SemaTestHarness Harness;
                const auto Mod = Harness.addSourceModule("app", "template[T:type] using Alias = T; public func first() -> Alias[i32] { return 1; } public func second() -> Alias[i32] { return 2; }");
                ASSERT_TRUE(Mod && Harness.compile().Succeeded) << Harness.dumpDiagnostics();
                auto& Queries = Harness.Session->queryEngine();
                const auto Alias = Harness.findDecl(*Mod, "Alias");
                ASSERT_TRUE(Alias);
                std::optional<QueryKey> Producer;
                std::vector<QueryKey> Readers;
                for (const auto Name : {"first", "second"})
                {
                    const auto Def = Harness.findDecl(*Mod, Name);
                    ASSERT_TRUE(Def);
                    const auto Reader = QueryKey::makeDecl(QueryKind::DeclSignature, *Def);
                    Readers.push_back(Reader);
                    const auto Edges = Queries.dependenciesOf(Reader);
                    const auto Found = std::ranges::find_if(Edges, [&](const QueryEdge& Edge)
                                                            {
                                                                return Edge.Callee.Kind == QueryKind::TypeAliasExpand && Edge.Callee.TargetDef == *Alias && Edge.Callee.InstanceKey;
                                                            });
                    ASSERT_NE(Found, Edges.end());
                    Producer = Found->Callee;
                }
                Queries.invalidateSubgraph(*Producer);
                for (const auto& Reader : Readers)
                {
                    EXPECT_EQ(Queries.statusOf(Reader), QueryStatus::NotStarted);
                }
            }
            const std::string A = "public func first()->i32 { return identity[i32](2); }";
            const std::string B = "public func second()->i32 { return identity[i32](3); }";
            for (const auto& Calls : {A + B, B + A})
            {
                SemaTestHarness Harness;
                const auto Mod = Harness.addSourceModule("app", "template[T:type] func identity(a:T)->T { return a; }" + Calls);
                ASSERT_TRUE(Mod && Harness.compile().Succeeded) << Harness.dumpDiagnostics();
                auto& Session = *Harness.Session;
                auto& Queries = Session.queryEngine();
                const auto Identity = Harness.findDecl(*Mod, "identity");
                ASSERT_TRUE(Identity);
                std::optional<QueryKey> Signature;
                std::vector<QueryKey> Bodies;
                for (const auto Name : {"first", "second"})
                {
                    const auto Def = Harness.findDecl(*Mod, Name);
                    ASSERT_TRUE(Def);
                    const auto Body = QueryKey::makeBody(Session.functionBodyKey(*Def, nullptr));
                    ASSERT_EQ(Queries.statusOf(Body), QueryStatus::Completed);
                    Bodies.push_back(Body);
                    const auto Edges = Queries.dependenciesOf(Body);
                    const auto Found = std::ranges::find_if(Edges, [&](const QueryEdge& Edge)
                                                            {
                                                                return Edge.Callee.Kind == QueryKind::DeclSignature && Edge.Callee.TargetDef == *Identity && Edge.Callee.InstanceKey;
                                                            });
                    ASSERT_NE(Found, Edges.end());
                    if (Signature)
                    {
                        EXPECT_EQ(*Signature, Found->Callee);
                    }
                    Signature = Found->Callee;
                }
                Queries.invalidateSubgraph(*Signature);
                for (const auto& Body : Bodies)
                {
                    EXPECT_EQ(Queries.statusOf(Body), QueryStatus::NotStarted);
                }
            }
        }

        // Different concrete interface parents retain their method identity and method templates expose host-only types.
        TEST(Stage4ReviewTest, ReflectionSignatureAndIdentity)
        {
            checkProgram(R"ink(
                template[T: type] interface I { func get(&const self, x: T) -> void; }
                interface Both : I[i32], I[bool] {}
                template[X: type] struct Host {
                    template[T: type] public func m(&const self, x: X, y: T, other: &const Self) -> bool { return true; }
                }
                template[Ts: type...] struct PackHost {
                    template[T: type] public func m(&const self, xs: Ts..., y: T) -> T { return y; }
                }
                comptime {
                    const methods = typeInfo(Both).methods;
                    if (methods.len() != 2 || methods[0].params[0].paramType.value() == methods[1].params[0].paramType.value()) { compileError("parent identity"); }
                    const method = typeInfo(Host[i32]).methods[0];
                    if (method.params[0].paramType.value() != i32 || method.params[1].paramType.hasValue() || !method.params[2].paramType.hasValue() || method.retType.value() != bool) { compileError("partial signature"); }
                    const pack = typeInfo(PackHost[i32, bool]).methods[0];
                    if (pack.params.len() != 3 || pack.params[1].paramType.value() != bool || !pack.params[1].isPack || pack.params[1].name != "xs" || pack.retType.hasValue()) { compileError("partial pack"); }
                    if (typeInfo(optional[i32]).name != "std.builtin.optional[i32]") { compileError("optional name"); }
                }
            )ink");
        }

        // Folded repeats and file reads pay for the logical elements. Integer and float compound operations have equal cost.
        TEST(Stage4ReviewTest, ComptimeOperationBudget)
        {
            const auto run = [](std::string Source, std::uint64_t Limit, bool Success, bool Files = false)
            {
                SCOPED_TRACE(Source);
                core::SemaConfigLimits Limits;
                Limits.ComptimeMaxSteps = Limit;
                SemaSessionOptions Options;
                Options.CurrentPackageName = "app";
                Options.PackageResourceRoots.emplace("app", INK_REPO_SOURCE_DIR);
                SemaTestHarness Harness(makeTestTarget(), Options, Limits);
                if (Files)
                {
                    addStandardModules(Harness);
                }
                ASSERT_TRUE(Harness.addSourceModule("app", std::move(Source), "app", "src/std/core/defs.ink"));
                EXPECT_EQ(Harness.compile().Succeeded, Success) << Harness.dumpDiagnostics();
                EXPECT_EQ(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeStepLimitExceeded), !Success) << Harness.dumpDiagnostics();
            };
            run("public comptime const R: i32 = 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1;", 16U, false);
            run("public comptime const R: i32 = 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1 + 1;", 17U, true);
            run("public comptime const R: array[i32, 20] = [1; 20];", 16U, false);
            run("public comptime const R: array[i32, 20] = [1; 20];", 22U, true);
            run("public comptime const R: array[i32, 20] = [1; 20];", 21U, false);
            run("public comptime const R: bool = false && ([1; 20][0] == 1);", 16U, true);
            run("func f() -> i32 { var i: i32 = 1; i += 1; return i; } comptime const C: i32 = f(); public func g() -> i32 { return C; }", 7U, true);
            run("func f() -> f64 { var i: f64 = 1.0; i += 1.0; return i; } comptime const C: f64 = f(); public func g() -> f64 { return C; }", 7U, true);
            run(R"ink(comptime { _ = readFile("util.ink"); })ink", 128U, false, true);
            run(R"ink(comptime { _ = readFileBytes("util.ink"); })ink", 128U, false, true);
            run(R"ink(comptime { _ = readFile("missing.ink"); })ink", 128U, true, true);
        }

        // Declaration and statement counters use typed steps, immutable snapshots and a shared expansion budget.
        TEST(Stage4ReviewTest, ClassicLoopSnapshotsAndBudget)
        {
            checkProgram(R"ink(
                comptime for (var n: f64 = 0.0; n < 2.0; n += 1.0) ${ comptime { if (n < 0.0) { compileError("invalid snapshot"); } } }
                comptime for (var i: i32 = 8; i > 0; i /= 2) ${ comptime if (i == 1) ${ public comptime const Last: i32 = i; } }
                comptime { if (Last != 1) { compileError("incorrect division"); } }
            )ink");
            checkProgram("public func f() -> void { comptime for (var i: i32 = 0; i < 2; i += 1) { i += 1; } }", core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow);
            core::SemaConfigLimits Limits;
            Limits.ComptimeMaxSteps = 20;
            SemaTestHarness Harness(makeTestTarget(), {}, Limits);
            ASSERT_TRUE(Harness.addSourceModule("app", "public func f() -> void { comptime for (var i: i32 = 0; i < 256; i += 1) {} }"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeStepLimitExceeded)) << Harness.dumpDiagnostics();
        }

        // The first break stops __next__, declaration ranges preserve the header type and repeated arrays use their logical length.
        TEST(Stage4ReviewTest, ExpansionSourcesAndEarlyStop)
        {
            const std::string Iterator = R"ink(
                struct Iter {
                    public var n: usize;
                    public func __next__(&self) -> optional[i32] {
                        const items: array[i32, 1] = [7];
                        const value = items[self.n];
                        self.n += 1;
                        return optional[i32](value);
                    }
                }
                struct Source { public func __iter__(&const self) -> Iter { return Iter(0); } }
)ink";
            checkProgram(Iterator + "public func late() -> void { comptime for (x in comptime(Source())) { _ = x; break; } }", core::DiagnosticKind::SemaComptimeIndexOutOfBounds);
            checkProgram(Iterator + R"ink(
                public func early() -> void { comptime for (x in comptime(Source())) { _ = x; comptime break; } }
                public func unroll() -> i64 {
                    var total: i64 = 0;
                    var exits: i32 = 0;
                    comptime for (n: i64 in [1, 2, 3, 4]) {
                        defer exits += 1;
                        if (n == 2) { continue; }
                        if (n == 4) { break; }
                        total += n;
                    }
                    return total * 10 + cast[i64](exits);
                }
                comptime { if (unroll() != 44) { compileError("incorrect cleanup chain"); } }
                public func count() -> i32 { var n: i32 = 0; comptime for (x in [cast[i32](1); 3]) { n += x; } return n; }
                comptime for (i: i32 in 0..4) ${ comptime if (i == 3) ${ public comptime const Last: i32 = i; } }
                comptime { if (count() != Last) { compileError("wrong iteration count"); } }
                outer: comptime for (i in (1, 2)) ${
                    comptime for (j in (1, 2)) ${ comptime break $#("outer"); }
                    comptime { compileError("wrong break target"); }
                }
            )ink");
            // File reads made inside iterable selection must invalidate the enclosing
            // lower-body query, even if a nested overload trial performs the read.
            {
                SemaSessionOptions Options;
                Options.CurrentPackageName = "app";
                Options.PackageResourceRoots.emplace("app", INK_REPO_SOURCE_DIR);
                SemaTestHarness Harness(makeTestTarget(), Options);
                addStandardModules(Harness);
                const auto Module = Harness.addSourceModule("app", R"ink(
                    struct Iter {
                        public func __next__(&self) -> optional[i32] { return optional[i32](7); }
                    }
                    struct Source { public var iter: Iter; template[Enabled: bool = readFile("util.ink").hasValue()] public func __iter__(&const self) -> Iter { return self.iter; } }
                                    public func early() -> void { comptime for (x in comptime(Source(Iter()))) { _ = x; comptime break; } }
                )ink",
                                                            "app", "src/std/core/defs.ink");
                ASSERT_TRUE(Module && Harness.compile().Succeeded) << Harness.dumpDiagnostics();
                const auto Func = Harness.findDecl(*Module, "early");
                ASSERT_TRUE(Func);
                auto& Queries = Harness.Session->queryEngine();
                const auto Body = QueryKey::makeBody(Harness.Session->functionBodyKey(*Func, nullptr));
                ASSERT_EQ(Queries.statusOf(Body), QueryStatus::Completed);
                ASSERT_EQ(Queries.fileReadsOf(Body).size(), 1U);
                const auto Read = Queries.fileReadsOf(Body).front();
                EXPECT_EQ(Read.ConsumingModule, *Module);
                ASSERT_LT(Read.Index, Harness.Session->sandboxFileReader().recordedDeps(Read.ConsumingModule).size());
                EXPECT_GT(Queries.invalidateQueriesReadingFile(Read), 0U);
                EXPECT_EQ(Queries.statusOf(Body), QueryStatus::NotStarted);
            }
            checkProgram("comptime for (x: bool in (1, 2)) ${ }", core::DiagnosticKind::SemaTypeMismatch);
            checkProgram("func values() -> array[i32, 1] { return [1]; } public func use() -> void { comptime for (x in values()) { comptime if (x == 1) {} } }", core::DiagnosticKind::SemaExpansionConstantRequiresParamFreeExpr);
        }

        // A by-value pack element belongs to its own iteration and a temporary never qualifies for a mutable borrow.
        TEST(Stage4ReviewTest, RuntimeIterationBindingAndDrops)
        {
            checkProgram(R"ink(
                struct Guard {
                    public var p: *i32;
                    public func __copy__(&const self) -> Self { return Guard(self.p); }
                    public func __deinit__(&self) -> void { *(self.p) += 1; }
                }
                template[Ts: type...] func steps(p: *i32, args: Ts...) -> i32 {
                    var sum: i32 = 0;
                    comptime for (x in args) { _ = x; sum += *p; }
                    return sum;
                }
                comptime func f() -> i32 { var drops: i32 = 0; return steps(&drops, Guard(&drops), Guard(&drops)); }
                comptime { if (f() != 1) { compileError("late element drop"); } }
                public func widen(a: array[*i32, 1]) -> void { comptime for (x: *const i32 in a) { _ = x; } }
                public func unpack(a: array[tuple[i32, i32], 2]) -> i32 { var sum: i32 = 0; comptime for ((x, y) in a) { sum += x; sum += y; } return sum; }
            )ink");
            checkProgram("public func f(n: i32) -> void { comptime for (&x in [n; 0]) { _ = x; } }", core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow);
            checkProgram("public func f(n: i32) -> void { comptime for (&x in [n]) { x = 1; } }", core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow);
        }

        // Mutating an original slot through a reference changes later snapshots and projected stores persist.
        TEST(Stage4ReviewTest, PersistentComptimeSlots)
        {
            checkProgram(R"ink(
                public func borrow() -> i32 {
                    comptime var a: array[i32, 1] = [7];
                    comptime for (&const x in a) {
                        comptime { a[0] = 13; }
                        comptime if (x != 13) { compileError("stale element"); }
                        return x;
                    }
                }
                comptime { if (borrow() != 13) { compileError("stale materialization"); } }
                comptime func next(n: &i32) -> i32 { n += 1; return n; }
                public func f() -> i32 {
                    comptime var x: i32 = 0;
                    var (first, second, third) = (x, comptime(next(x)), x);
                    comptime var xs: array[i32, 2] = [1, 2];
                    comptime { xs[0] = 7; }
                    return first + second + third + xs[0];
                }
                comptime { if (f() != 9) { compileError("wrong slot snapshots"); } }
            )ink");
            checkProgram("public func f(flag: bool) -> void { comptime var x: i32 = 0; if (flag) { x += 1; } }", core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow);
        }

        // Crossing from a layout-free host to a laid-out child establishes a distinct byte range with its own one-past address.
        TEST(Stage4ReviewTest, PointerDomainsAndSlices)
        {
            checkProgram(R"ink(
                struct Meta { public var t: type; public var a: i32; public var b: i32; public var xs: array[i32, 2]; }
                comptime func verifyDomain() -> bool {
                    var m = Meta(i32, 1, 2, [3, 7]);
                    const p = &m.xs[0];
                    var xs: array[i32, 2] = [3, 7];
                    const view = slice[i32].fromRawParts(&xs[0], 2);
                    return p.add(1) == &m.xs[1] && p.add(2).add(-1) == &m.xs[1] && (&m.a).add(1) != &m.b && view[1] == 7;
                }
                comptime { if (!verifyDomain()) { compileError("address domain mismatch"); } }
            )ink");
            checkProgram(R"ink(comptime { const p: *i32 = nullptr; _ = p.add(0); })ink", core::DiagnosticKind::SemaComptimePtrOutOfBounds);
            checkProgram(R"ink(comptime { const s = "abc"; const p = s.bytes().asPtr(); _ = p.add(5); })ink", core::DiagnosticKind::SemaComptimePtrOutOfBounds);
        }

        // Nondependent operators and predicates are checked even without instantiation, and method arguments bind after the owner.
        TEST(Stage4ReviewTest, GenericDefinitionAndDeduction)
        {
            checkProgram(R"ink(
                template[T: type] struct Box {
                    template[U: type]
                    public static func make(x: T) -> T { return x; }
                }
                template[T: type] func check(x: T) -> void {
                    _ = x;
                    comptime for (var i: i32 = 0; i < 2; i += 1) { _ = i; }
                }
                template[Ts: type...] func pointers(xs: *Ts...) -> void {}
                public func qualify() -> void { const p: func_ptr(*i32, *bool) -> void = pointers; _ = p; }
                public func call() -> i32 { return Box.make[bool](cast[i32](5)); }
                comptime { if (call() != 5) { compileError("outer inference"); } }
            )ink");
            checkProgram(R"ink(
                template[T: type] func destructure(x: T) -> T { const (a, b) = (x, 1); _ = b; return a; }
                template[T: type] func switchInit(x: T) -> void { switch (const value = x; value) { case 1: {} } }
                template[T: type] func elifInit(x: T) -> void { if (false) {} elif (const y = x; y == 0) {} }
                template[T: type] func local(x: T) -> T { func identity(z: i32) -> i32 { return z; } _ = identity(1); return x; }
                template[T: type] func delayed() -> void { comptime if (false) { missing(); } }
            )ink");
            checkProgram("template[T: type] func wrong() -> void { comptime if (1) {} }", core::DiagnosticKind::SemaTypeMismatch);
            checkProgram("template[T: type] func wrong() -> void { comptime if (true) {} elif (42) {} }", core::DiagnosticKind::SemaTypeMismatch);
            checkProgram("template[T: type] func wrong() -> void { comptime { missing(); } }", core::DiagnosticKind::SemaUndefinedSymbol);
            checkProgram("template[T: type] func wrong() -> void { for (var i: NoType = 0; i < 1; i += 1) {} }", core::DiagnosticKind::SemaUndefinedSymbol);
            checkProgram("template[T: type] func wrong() -> void { for (var T: i32 = 0; T < 1; T += 1) {} }", core::DiagnosticKind::SemaTemplateParamShadowed);
            checkProgram("template[T: type] func wrong() -> void { var x: i32 = 0; _ = x + true; }", core::DiagnosticKind::SemaTypeMismatch);
            checkProgram("template[T: type] func wrong() -> void { var x: i32 = false; }", core::DiagnosticKind::SemaTypeMismatch);
            checkProgram("template[T: type] func wrong() -> i32 { return true; }", core::DiagnosticKind::SemaTypeMismatch);
            checkProgram("template[T: type] func wrong(x: T) -> void { if (false) {} elif (const y = x; y == 0) {} _ = y; }", core::DiagnosticKind::SemaUndefinedSymbol);
            checkProgram("template[T: type] func wrong(x: T) -> i32 { _ = x; return true + false; }", core::DiagnosticKind::SemaInvalidUnaryOrBinaryOp);
            checkProgram("func requiresI32(x: i32) -> i32 { return x; } template[T: type] func wrong(x: T) -> i32 { _ = x; return requiresI32(false); }", core::DiagnosticKind::SemaNoMatchingOverload);
            checkProgram("comptime func count() -> i32 { return 7; } template[T: type] where (false, count()) func wrong() -> void {}", core::DiagnosticKind::SemaWhereConstraintNotBool);
        }

        // Real standard hosts retain built-in slice equality. Nested fields participate in the intrinsic swap preconditions.
        TEST(Stage4ReviewTest, CoreOperations)
        {
            checkProgram(standardSource("src/testcase/std/utf8.ink"));
            checkProgram(R"ink(
                public func same(a: slice[i32], b: slice[i32]) -> bool { return a == b; }
                comptime func equalBytes() -> bool { const a: slice[u8] = "abc".bytes(); return a == a; }
                comptime {
                    if (!equalBytes()) { compileError("slice equality"); }
                }
                template[T: type]
                struct Box { public var x: T; public func __construct__(&self) -> void { self.x = 0; } }
                public func make() -> void { const buf = allocArray[Box[i32]](1); freeArray(buf); }
            )ink");
            checkProgram(R"ink(
                public struct Leaf { public const x: i32; }
                public struct Father { public var leaf: Leaf; }
                public func f(a: &Father, b: &Father) -> void { swap(a, b); }
            )ink",
                         core::DiagnosticKind::SemaInvalidPlaceWriteOrMutBorrow);
        }

        // A suspended predicate must be retried without skipping the pending item or replaying its predecessor.
        TEST(Stage4ReviewTest, GenericWaitAndRetry)
        {
            SemaTestHarness Harness;
            auto Passes = Harness.Driver->passes();
            SemaServices Services = Passes.Services;
            auto& Session = *Harness.Session;
            auto& Queries = Session.queryEngine();
            const frontend::ast::IdentifierExpr First(core::NAME_None, {});
            const frontend::ast::IdentifierExpr Second(core::NAME_None, {});
            const std::array<frontend::ast::WhereItem, 2> Predicates = {
                frontend::ast::WhereItem{.Predicate = &First},
                frontend::ast::WhereItem{.Predicate = &Second},
            };
            const frontend::ast::WhereClause Clause{.Items = Predicates};
            TemplateSkeleton Skeleton;
            Skeleton.WhereAst = &Clause;
            std::uint32_t FirstCount = 0;
            std::uint32_t SecondCount = 0;
            Services.Evaluate = [&](const frontend::ast::Expr* Expr, std::optional<hir::TypeId>, ScopeId, core::SourceId, bool*) -> std::optional<hir::ConstValId>
            {
                if (Expr == &First)
                {
                    ++FirstCount;
                }
                else if (++SecondCount == 1U)
                {
                    const std::array Producers{1U};
                    Queries.recordExpansionWait(Producers);
                    return std::nullopt;
                }
                return Session.constValPool().intern(ComptimeValue::makeBool(Session.typeTable().builtinBool(), true));
            };
            WhereEvaluator Eval(Session, Passes.Types, Services);
            WhereCursor Cursor;
            bool Hard = false;
            {
                ExpansionDeferTrap Deferred(Queries);
                EXPECT_FALSE(Eval.evaluateWhereClause(Skeleton, {}, {}, Cursor, true, Hard, {}, {}).has_value());
                EXPECT_TRUE(Deferred.hasPendingWait());
                EXPECT_FALSE(Hard);
                EXPECT_EQ(Cursor.Item, 1U);
            }
            const auto Result = Eval.evaluateWhereClause(Skeleton, {}, {}, Cursor, true, Hard, {}, {});
            ASSERT_TRUE(Result && *Result);
            EXPECT_EQ(FirstCount, 1U);
            EXPECT_EQ(SecondCount, 2U);
            EXPECT_EQ(Cursor.Item, 2U);

            const auto Module = Harness.addSourceModule("app", "template[T: type] public struct Box { public var value: T; }");
            ASSERT_TRUE(Module && Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Box = Harness.findDecl(*Module, "Box");
            ASSERT_TRUE(Box);
            TemplateInstantiator Instantiator(Session, Passes.Types, Passes.Services);
            const std::array Args{hir::GenericArg::makeType(Session.typeTable().builtinBool())};
            const auto* Key = Instantiator.internMonomorphKey(nullptr, *Box, Args);
            std::uint32_t Attempts = 0;
            InstantiatorHooks Hooks;
            Hooks.ExpandContainer = [&](hir::DefId Def, const hir::MonomorphKey* Instance, ScopeId, const TemplateSkeleton&)
            {
                const auto Recursive = Instantiator.instantiateNominalType(Def, *Instance, *Module, {}, {});
                EXPECT_TRUE(Recursive);
                if (++Attempts == 1U)
                {
                    const std::array Producers{4U};
                    Queries.recordExpansionWait(Producers);
                    return false;
                }
                return true;
            };
            Instantiator.setHooks(std::move(Hooks));
            {
                ExpansionDeferTrap Deferred(Queries);
                const auto Waiting = Instantiator.instantiateNominalType(*Box, *Key, *Module, {}, {});
                ASSERT_FALSE(Waiting);
                EXPECT_TRUE(std::holds_alternative<PendingExpansionWait>(Waiting.error()));
            }
            EXPECT_EQ(Instantiator.currentDepth(), 0U);
            EXPECT_TRUE(Instantiator.instantiateNominalType(*Box, *Key, *Module, {}, {}));
            EXPECT_EQ(Attempts, 2U);
            EXPECT_EQ(Instantiator.currentDepth(), 0U);
            checkProgram("template[T: type] public struct Node { public var next: *Node[T]; } public func accept(x: *Node[i32]) -> *Node[i32] { return x; }");
        }

        // A template arity match alone cannot establish either a runtime reflection method or a private core intrinsic.
        TEST(Stage4ReviewTest, BootstrapContracts)
        {
            {
                SemaSessionOptions Options;
                Options.CurrentPackageName = "std.builtin";
                Options.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Options);
                std::string Source = standardSource("src/std/builtin.ink");
                const std::string Old = "getMutPtr(&const self, obj: *u8) -> *T";
                const auto Position = Source.find(Old);
                ASSERT_NE(Position, std::string::npos);
                Source.replace(Position, Old.size(), "getMutPtr(&const self, obj: *const u8) -> *const T");
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", std::move(Source), "std.builtin"));
                EXPECT_FALSE(Harness.compile().Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaBootstrapMethodSignatureMismatch)) << Harness.dumpDiagnostics();
            }
            {
                SemaSessionOptions Options;
                Options.CurrentPackageName = "std.core";
                Options.Mode = BootstrapMode::BuildingCore;
                SemaTestHarness Harness(makeTestTarget(), Options);
                std::string Source = standardSource("src/std/core/mod.ink");
                const auto Position = Source.find("func __ink_swap(");
                ASSERT_NE(Position, std::string::npos);
                Source.insert(Position, "public ");
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", standardSource("src/std/builtin.ink"), "std.builtin"));
                ASSERT_TRUE(Harness.addSourceModule("std.core.util", standardSource("src/std/core/util.ink"), "std.core"));
                ASSERT_TRUE(Harness.addSourceModule("std.core", std::move(Source), "std.core", "src/std/core/mod.ink"));
                EXPECT_FALSE(Harness.compile().Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaBootstrapLayoutMismatch)) << Harness.dumpDiagnostics();
                EXPECT_FALSE(Harness.Session->wellKnownItems().isBound(WellKnownItemKind::SwapIntrinsic));
            }
        }

        // Retired blocks release their storage without recycling IDs. Missing sources resolve relative to their token's file.
        TEST(Stage4ReviewTest, LedgerAndFileReadDependencies)
        {
            SemaSessionOptions Options;
            Options.CurrentPackageName = "app";
            Options.PackageResourceRoots.emplace("app", INK_REPO_SOURCE_DIR);
            SemaTestHarness Harness(makeTestTarget(), Options);
            auto& Session = *Harness.Session;
            ComptimeAllocTable Ledger(Session.typeTable(), Session.layoutTable(), 4096U, 4096U);
            const auto Ty = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
            const auto Epoch = Ledger.markEvaluationEpoch();
            for (std::size_t I = 0U; I < 1024U; ++I)
            {
                const auto Id = Ledger.allocateLocalSlot(Ty, false, {}, {});
                const auto Ptr = Ledger.makeRootPtr(Id, false);
                ASSERT_FALSE(Ledger.releaseLocalSlot(Id, {}, {}));
                ASSERT_EQ(Ledger.findBlock(Id), nullptr);
                ASSERT_TRUE(Ledger.validateBorrowChain(Ptr, {}, {}));
                ASSERT_FALSE(Ledger.verifyNoUnfreedHeapBlocks(Epoch, {}));
            }
            const auto Id = Ledger.allocateHeapBlock(ComptimeAllocKind::RawBuffer, Ty, 1U, {}, {});
            ASSERT_TRUE(Id);
            ASSERT_TRUE(Ledger.verifyNoUnfreedHeapBlocks(Epoch, {}));
            ASSERT_FALSE(Ledger.freeHeapBlock(*Id, ComptimeAllocKind::RawBuffer, {}, {}));
            EXPECT_FALSE(Ledger.verifyNoUnfreedHeapBlocks(Epoch, {}));

            const auto Source = Harness.Sources.tryAddSource("src/std/core/defs.ink", "");
            ASSERT_TRUE(Source);
            const auto Owner = Harness.addSourceModule("app", "");
            ASSERT_TRUE(Owner);
            auto& Reader = Session.sandboxFileReader();
            const auto Content = Reader.readUtf8File("util.ink", {}, *Owner, *Source, {});
            ASSERT_TRUE(Content && Content->has_value());
            EXPECT_EQ(**Content, standardSource("src/std/core/util.ink"));
            const auto Bytes = Reader.readRawBytesBlob("util.ink", {}, *Owner, *Source, {});
            ASSERT_TRUE(Bytes && Bytes->has_value());
            EXPECT_EQ(Session.constValPool().getReadonlyBytes(**Bytes).size(), (**Content).size());
        }

        // A scalar result and an empty result share the ordinary optional representation, including the active union arm.
        TEST(Stage4ReviewTest, OptionalResults)
        {
            checkProgram(R"ink(
                comptime {
                    if (!char.fromU32(65).hasValue() || char.fromU32(65).value() != 'A') { compileError("missing character"); }
                    if (char.fromU32(0xD800).hasValue()) { compileError("surrogate accepted"); }
                }
            )ink");
        }
    } // namespace
} // namespace ink::sema::test
