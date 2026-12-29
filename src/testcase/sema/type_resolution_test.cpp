#include "sema_test_helpers.h"

#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/query/query_engine.h"

#include <algorithm>
#include <string>

namespace ink::sema::test
{

    namespace
    {
        constexpr std::size_t AliasDepth = 100000U;

        std::string aliasChain(bool Reverse, bool BackEdge)
        {
            std::string Source;
            Source.reserve(24U * AliasDepth);
            for (std::size_t Index = 0U; Index <= AliasDepth; ++Index)
            {
                const auto Current = Reverse ? AliasDepth - Index : Index;
                const auto Target = Current == AliasDepth ? (BackEdge ? "A0" : "i32") : "A" + std::to_string(Current + 1U);
                Source += "using A" + std::to_string(Current) + " = " + Target + ";\n";
            }
            Source += "public func f(a: A0) -> A0 { return a; }";
            return Source;
        }
    } // namespace

    // Expand a hundred thousand forward edges, invalidate from the tail, then cancel exactly halfway through the retry.
    TEST(TypeResolutionTest, ForwardAliasChainAndMidpointCancellation)
    {
        core::CancellationSource Cancel;
        SemaSessionOptions Options;
        Options.Cancel = Cancel.token();
        SemaTestHarness Harness(makeTestTarget(), std::move(Options));
        const auto Mod = Harness.addSourceModule("app", aliasChain(false, false));
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded);
        const auto First = Harness.findDecl(*Mod, "A0");
        const auto Middle = Harness.findDecl(*Mod, "A50000");
        const auto Last = Harness.findDecl(*Mod, "A100000");
        ASSERT_TRUE(First && Middle && Last);
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        const auto RootKey = QueryKey::makeDecl(QueryKind::TypeAliasExpand, *First);
        const auto MidKey = QueryKey::makeDecl(QueryKind::TypeAliasExpand, *Middle);
        const auto TailKey = QueryKey::makeDecl(QueryKind::TypeAliasExpand, *Last);
        ASSERT_NE(Session.findTypeAliasDetail(*First), nullptr);
        EXPECT_EQ(Session.findTypeAliasDetail(*First)->ResolvedTargetType, Session.typeTable().builtinInt(32U, hir::Signedness::Signed));
        Engine.invalidateSubgraph(TailKey);
        ASSERT_EQ(Engine.statusOf(RootKey), QueryStatus::NotStarted);
        ASSERT_EQ(Session.findTypeAliasDetail(*First), nullptr);

        // An incomplete cache hit runs the invalidator synchronously as the resolver descends.
        {
            QueryGuard Incomplete(Engine, MidKey, {}, {});
            ASSERT_EQ(Incomplete.enterResult(), QueryEnterResult::Entered);
            Engine.recordDependency(TailKey, {}, {}, false);
            ASSERT_EQ(Incomplete.finish(QueryOutcome::Success), QueryStatus::Completed);
            ASSERT_FALSE(Engine.dependenciesComplete(MidKey));
        }
        Engine.setInstantiatorInvalidator([&](const QueryKey& Key)
                                          {
                                              if (Key == MidKey)
                                              {
                                                  EXPECT_TRUE(Engine.isActiveOnStack(RootKey));
                                                  Cancel.cancel();
                                              }
                                          });
        auto Services = Harness.Driver->passes();
        const LintSnapshotGuard Outer(Session.lintScopes(), 7U);
        EXPECT_EQ(Services.Types.resolveTypeAlias(*First, nullptr, {}, {}), Session.typeTable().builtinError());
        Engine.setInstantiatorInvalidator({});
        EXPECT_TRUE(Cancel.isCancelled());
        EXPECT_EQ(Session.lintScopes().currentEffectiveMask(), 7U);
        EXPECT_EQ(Engine.currentWriteVersion(), 0U);
        for (const auto Key : {RootKey, MidKey, TailKey})
        {
            EXPECT_EQ(Engine.statusOf(Key), QueryStatus::NotStarted);
            EXPECT_TRUE(Engine.dependenciesOf(Key).empty());
            EXPECT_EQ(Session.findTypeAliasDetail(Key.TargetDef), nullptr);
        }
        EXPECT_TRUE(Harness.Collector.diagnostics().empty());
    }

    // The reverse declaration order should rely on cache hits and reach the same canonical type in a fresh session.
    TEST(TypeResolutionTest, ReverseAliasChainUsesCompletedTargets)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", aliasChain(true, false));
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded);
        const auto First = Harness.findDecl(*Mod, "A0");
        ASSERT_TRUE(First);
        auto Services = Harness.Driver->passes();
        EXPECT_EQ(Services.Types.resolveTypeAlias(*First, nullptr, {}, {}), Harness.Session->typeTable().builtinInt(32U, hir::Signedness::Signed));
        EXPECT_TRUE(Harness.Collector.diagnostics().empty());
    }

    // A tail back-edge reports one cycle at the closing use and all participating guards leave the stack.
    TEST(TypeResolutionTest, DeepAliasCycleHasOneClosingDiagnostic)
    {
        SemaTestHarness Harness;
        const auto Source = aliasChain(false, true);
        const auto Mod = Harness.addSourceModule("app", Source);
        ASSERT_TRUE(Mod);
        EXPECT_FALSE(Harness.compile().Succeeded);
        ASSERT_EQ(Harness.Collector.diagnostics().size(), 1U);
        INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaTypeAliasCycle));
        EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), "A0");
        auto& Engine = Harness.Session->queryEngine();
        EXPECT_EQ(Engine.currentWriteVersion(), 0U);
        for (const auto Name : {"A0", "A50000", "A100000"})
        {
            const auto Def = Harness.findDecl(*Mod, Name);
            ASSERT_TRUE(Def);
            EXPECT_EQ(Engine.statusOf(QueryKey::makeDecl(QueryKind::TypeAliasExpand, *Def)), QueryStatus::Failed);
            EXPECT_EQ(Harness.Session->findTypeAliasDetail(*Def), nullptr);
        }
    }

    // Pointers and qualified slice arguments suspend their enclosing function type without losing parameter order or qualifiers.
    TEST(TypeResolutionTest, AliasContinuationsPreserveWrappedFunctionTypes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
using Handler = func(Borrow, Span) -> Pointer;
using Borrow = &const Pointer;
using Span = std.builtin.slice[Pointer];
using Pointer = *const Number;
using Number = i32;
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Types = Harness.Session->typeTable();
        const auto Pointer = Types.internPointer(Types.builtinInt(32U, hir::Signedness::Signed), hir::Qualifier::Const);
        const auto Borrow = Types.internReference(Pointer, hir::Qualifier::Const);
        const auto Slice = Types.internSlice(Pointer, hir::Qualifier::Const);
        const hir::SemFuncParam Params[] = {{Borrow}, {Slice}};
        const auto Expected = Types.internFunc(hir::SemFuncSig{.Params = Params, .ReturnType = Pointer});
        const auto Handler = Harness.findDecl(*Mod, "Handler");
        ASSERT_TRUE(Handler);
        auto Services = Harness.Driver->passes();
        EXPECT_EQ(Services.Types.resolveTypeAlias(*Handler, nullptr, {}, {}), Expected);
        const auto Edges = Harness.Session->queryEngine().dependenciesOf(QueryKey::makeDecl(QueryKind::TypeAliasExpand, *Handler));
        EXPECT_EQ(std::ranges::count_if(Edges, [](const QueryEdge& Edge)
                                        {
                                            return Edge.Callee.Kind == QueryKind::TypeAliasExpand;
                                        }),
                  3);
    }

    // An alias used as the pointee of a pointer must still be checked at the use site after waiting for its target.
    TEST(TypeResolutionTest, InvalidReferenceUnderPointerReportsUseSite)
    {
        SemaTestHarness Harness;
        const std::string Source = "using Outer = *Borrow; using Borrow = &const Number; using Number = i32;";
        ASSERT_TRUE(Harness.addSourceModule("app", Source));
        ASSERT_FALSE(Harness.compile().Succeeded);
        INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaInvalidReferenceTypePosition));
        EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), "Borrow");
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTypeAliasNotAType));
    }

    // iface-polymorphism: aliases denote the same unsized interface, while pointers, borrows and forward bindings are valid views.
    TEST(TypeResolutionTest, RejectsBareInterfaceByValue)
    {
        for (const auto* Use : {"func bad(x: Alias) -> void {}", "struct Bad { var x: Alias; }", "using Bad = tuple[Alias];"})
        {
            SemaTestHarness Harness;
            const std::string Source = std::string("interface I {} using Alias = I; ") + Use;
            SCOPED_TRACE(Source);
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaBareInterfaceByValue));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), "Alias");
        }
        SemaTestHarness Valid;
        ASSERT_TRUE(Valid.addSourceModule("app", "interface I {} struct S : I {} func accept(p: *I, r: &const I) -> void {} template[T: type] func relay(forward f: I, x: T) -> void {}"));
        EXPECT_TRUE(Valid.compile().Succeeded) << Valid.dumpDiagnostics();
    }

    // Test-only declarations are excluded before body checking under either attribute spelling.
    TEST(TypeResolutionTest, RecognizesQualifiedAndShortBuiltinAttributes)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[test] func hidden() -> i32 { return unknown; }
#[std.builtin.test] func alsoHidden() -> i32 { return missing; }
public func visible() -> std.builtin.i32 { return 1; }
)ink"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Every unsupported suffix must be reported at the bracketed expression, even on an otherwise valid type path.
    TEST(TypeResolutionTest, RejectsUnconsumedTypeSuffixes)
    {
        constexpr const char* Cases[] = {
            "func f(x: i32[Missing]) -> void {}",
            "func f(x: std.builtin.i32[Missing]) -> void {}",
            "func f(x: std[Missing].builtin.i32) -> void {}",
            "func f(x: std.builtin[Missing].i32) -> void {}",
            "using Int = i32; func f(x: Int[Missing]) -> void {}",
            "func f(x: slice[i32][Missing]) -> void {}",
            "using Bad = std.builtin.i32[Missing];",
            "func f(x: i32) -> i32 { return cast[std.builtin.i32[Missing]](x); }",
        };
        for (const auto* Source : Cases)
        {
            SCOPED_TRACE(Source);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            const auto Output = Harness.compile();
            EXPECT_FALSE(Output.Succeeded);
            EXPECT_TRUE(Output.HirModules.empty());
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol));
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaUnsupportedSyntax));
            EXPECT_EQ(core::sourceTextInRange(Source, Diag->Span), "[Missing]");
        }
    }

    // A qualified alias consumes exactly the last path component, never a prefix before a trailing member.
    TEST(TypeResolutionTest, RejectsTrailingMemberAfterImportedAlias)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.lib", "public using Int = i32;"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.addSourceModule("app.main", "import app.lib; func f(x: app.lib.Int.Missing) -> void {}"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
    }

    // A previous declaration's error cannot suppress independent alias errors or duplicate a failing lookup.
    TEST(TypeResolutionTest, AliasDiagnosticsAreLocalToEachExpansion)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "using A = 1; using B = 2; using C = Missing;"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeAliasNotAType), 2U) << Harness.dumpDiagnostics();
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Harness.dumpDiagnostics();
    }

    // Looking up a failed alias through another alias must not report the dependent aliases as non-types.
    TEST(TypeResolutionTest, CachedAliasFailuresDoNotCascade)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "using Bad = 1; using Direct = Bad; using Indirect = *Bad;"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeAliasNotAType), 1U) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol));
    }

    // Qualified names and nested type expressions share resolution in aliases, parameters and cast arguments.
    TEST(TypeResolutionTest, ResolvesQualifiedTypesInsideAliasesSlicesAndCasts)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
using Num = std.builtin.i32;
using Ptr = *const std.builtin.i32;
using Buffer = slice[Ptr];
func take(xs: std.builtin.mut_slice[slice[Num]]) -> void {}
func widen(x: Num) -> i64 { return cast[std.builtin.i64](x); }
)ink"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }
} // namespace ink::sema::test
