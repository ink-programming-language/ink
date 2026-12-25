#include "sema_test_helpers.h"
#include "builtin_fixture.h"

#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/query/query_engine.h"

#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace ink::sema::test
{
    // Verify QueryEngine detects self-cycles and multi-hop cycles, emits a single cycle diagnostic with CycleEdge notes, and suppresses cascaded failures on outer cycle frames.
    TEST(SemaSkeletonTest, QueryEngineDetectsSelfAndMultiHopCyclesWithSingleDiagnostic)
    {
        SemaTestHarness Harness;
        QueryEngine& Engine = Harness.Session->queryEngine();
        const auto Src = Harness.Sources.tryAddSource("cycle.ink", "type A = B;\ntype B = A;\n");
        ASSERT_TRUE(Src.has_value());
        const core::SourceRange SpanA{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(10U)};
        const core::SourceRange SpanB{core::SourceLocation::fromByteOffset(12U), core::SourceLocation::fromByteOffset(22U)};

        const QueryKey KeyA = QueryKey::makeDecl(QueryKind::TypeAliasExpand, hir::DefId{0U, 1U});
        const QueryKey KeyB = QueryKey::makeDecl(QueryKind::TypeAliasExpand, hir::DefId{0U, 2U});

        {
            QueryGuard GuardA(Engine, KeyA, *Src, SpanA);
            ASSERT_EQ(GuardA.enterResult(), QueryEnterResult::Entered);
            {
                QueryGuard GuardB(Engine, KeyB, *Src, SpanB);
                ASSERT_EQ(GuardB.enterResult(), QueryEnterResult::Entered);
                {
                    QueryGuard GuardA2(Engine, KeyA, *Src, SpanB);
                    EXPECT_EQ(GuardA2.enterResult(), QueryEnterResult::CycleDetected);
                }
                EXPECT_EQ(GuardB.finish(QueryOutcome::Failure), QueryStatus::Failed);
            }
            EXPECT_EQ(GuardA.finish(QueryOutcome::Failure), QueryStatus::Failed);
        }

        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeAliasCycle), 1U);
        bool FoundCycleEdgeNote = false;
        for (const core::Diagnostic& Diag : Harness.Collector.diagnostics())
        {
            if (Diag.Kind == core::DiagnosticKind::SemaTypeAliasCycle)
            {
                for (const core::DiagnosticRelatedInformation& Rel : Diag.Related)
                {
                    if (Rel.Kind == core::DiagnosticRelatedKind::CycleEdge)
                    {
                        FoundCycleEdgeNote = true;
                    }
                }
            }
        }
        EXPECT_TRUE(FoundCycleEdgeNote);

        // Self-cycle on DeclSignature emits SemaDependencyCycle.
        const QueryKey KeySelf = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 9U});
        {
            QueryGuard GuardOuter(Engine, KeySelf, *Src, SpanA);
            ASSERT_EQ(GuardOuter.enterResult(), QueryEnterResult::Entered);
            {
                QueryGuard GuardInner(Engine, KeySelf, *Src, SpanA);
                EXPECT_EQ(GuardInner.enterResult(), QueryEnterResult::CycleDetected);
            }
            EXPECT_EQ(GuardOuter.finish(QueryOutcome::Failure), QueryStatus::Failed);
        }
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDependencyCycle), 1U);
    }

    // Verify QueryEngine caches completed queries, overrides Success to Failed when hard errors occurred during execution, and invalidates dependent subgraphs.
    TEST(SemaSkeletonTest, QueryEngineCachingHardErrorOverrideAndInvalidation)
    {
        SemaTestHarness Harness;
        QueryEngine& Engine = Harness.Session->queryEngine();
        const auto Src = Harness.Sources.tryAddSource("cache.ink", "func f() -> i32 { return 1; }\n");
        ASSERT_TRUE(Src.has_value());
        const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(4U)};

        const QueryKey KeyRoot = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 1U});
        const QueryKey KeyDep = QueryKey::makeDecl(QueryKind::LowerFuncBody, hir::DefId{0U, 2U});

        {
            QueryGuard GuardDep(Engine, KeyDep, *Src, Span);
            ASSERT_EQ(GuardDep.enterResult(), QueryEnterResult::Entered);
            {
                QueryGuard GuardRoot(Engine, KeyRoot, *Src, Span);
                ASSERT_EQ(GuardRoot.enterResult(), QueryEnterResult::Entered);
                EXPECT_EQ(GuardRoot.finish(QueryOutcome::Success), QueryStatus::Completed);
            }
            EXPECT_EQ(GuardDep.finish(QueryOutcome::Success), QueryStatus::Completed);
        }

        {
            QueryGuard Cached(Engine, KeyDep, *Src, Span);
            EXPECT_EQ(Cached.enterResult(), QueryEnterResult::CacheHitCompleted);
        }

        Engine.invalidateSubgraph(KeyRoot);
        EXPECT_EQ(Engine.statusOf(KeyRoot), QueryStatus::NotStarted);
        EXPECT_EQ(Engine.statusOf(KeyDep), QueryStatus::NotStarted);

        // Hard error emitted inside a query forces QueryOutcome::Success to become QueryStatus::Failed.
        const QueryKey KeyErr = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 3U});
        {
            QueryGuard GuardErr(Engine, KeyErr, *Src, Span);
            ASSERT_EQ(GuardErr.enterResult(), QueryEnterResult::Entered);
            static_cast<void>(Harness.Session->diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>(*Src, Span, {}, "missing"));
            EXPECT_EQ(GuardErr.finish(QueryOutcome::Success), QueryStatus::Failed);
        }
        EXPECT_EQ(Engine.statusOf(KeyErr), QueryStatus::Failed);
    }

    // Verify CancellationToken cancels queries cleanly and aborts SemaDriver::compilePackage with Cancelled set to true.
    TEST(SemaSkeletonTest, CancellationTokenCancelsQueriesAndCompilePackage)
    {
        core::CancellationSource CancelSrc;
        SemaSessionOptions Opts;
        Opts.Cancel = CancelSrc.token();
        Opts.CurrentPackageName = "app";

        SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
        ASSERT_TRUE(Harness.addSourceModule("app", "func ok() -> i32 { return 0; }\n").has_value());

        Harness.Session->diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>({}, {}, {}, "cancelled");
        EXPECT_TRUE(Harness.Collector.diagnostics().empty());
        CancelSrc.cancel();

        const QueryKey Key = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 1U});
        QueryGuard Guard(Harness.Session->queryEngine(), Key, {}, {});
        EXPECT_EQ(Guard.enterResult(), QueryEnterResult::Cancelled);

        const SemaCompileOutput Out = Harness.compile();
        EXPECT_FALSE(Out.Succeeded);
        EXPECT_TRUE(Out.Cancelled);
        EXPECT_TRUE(Harness.Collector.diagnostics().empty());
        EXPECT_TRUE(Out.HirModules.empty());
        EXPECT_TRUE(Out.InstanceStartupPlans.empty());
        EXPECT_TRUE(Out.CompactSymbols.empty());
        EXPECT_EQ(Out.Reachability, nullptr);
        EXPECT_EQ(Out.ReflectPlan, nullptr);
        EXPECT_FALSE(Out.TargetFailure);
        EXPECT_FALSE(Out.LoadFailure);
    }

    // Verify LintRegistry resolves built-in lints and groups, and rejects conflicting extension lint names.
    TEST(SemaSkeletonTest, LintRegistryGroupsAndExtensionCollisionRejection)
    {
        LintRegistry Registry;
        const auto UnusedVar = Registry.resolveLintMask("unused_variable");
        const auto UnusedGroup = Registry.resolveLintMask("unused");
        const auto AllGroup = Registry.resolveLintMask("all");

        ASSERT_TRUE(UnusedVar.has_value());
        ASSERT_TRUE(UnusedGroup.has_value());
        ASSERT_TRUE(AllGroup.has_value());
        EXPECT_NE((*UnusedVar & *UnusedGroup), 0ULL);
        EXPECT_NE((*UnusedGroup & *AllGroup), 0ULL);
        EXPECT_FALSE(Registry.resolveLintMask("nonexistent_lint_xyz").has_value());

        std::string Error;
        const std::vector<std::pair<std::string, std::string>> ValidExt = {{"mytool", "custom_rule"}};
        EXPECT_TRUE(Registry.registerExtensions(ValidExt, Error));
        EXPECT_TRUE(Registry.isExtension("mytool_custom_rule"));

        const std::vector<std::pair<std::string, std::string>> CollidingBuiltin = {{"unused", "variable"}};
        EXPECT_FALSE(Registry.registerExtensions(CollidingBuiltin, Error));
        EXPECT_FALSE(Error.empty());
    }

    // Verify SemaDiagEmitter traps SfinaeEligible failures inside SfinaeDiagTrap, bypasses traps inside SfinaeSuspendGuard, and buffers/commits candidate warnings.
    TEST(SemaSkeletonTest, SfinaeTrapSuspendGuardAndCandidateWarningBuffering)
    {
        SemaTestHarness Harness;
        SemaDiagEmitter& Emitter = Harness.Session->diagEmitter();
        const auto Src = Harness.Sources.tryAddSource("sfinae.ink", "func f() {}\n");
        ASSERT_TRUE(Src.has_value());
        const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(4U)};

        // 1. Trapped SfinaeEligible error does not emit to DiagnosticEngine, and discarded candidate warnings do not leak.
        {
            CandidateDiagnostics Cand;
            CandidateEffectScope Scope(Emitter, Cand);
            SfinaeDiagTrap Trap(Emitter);
            static_cast<void>(Emitter.emitWarning<core::DiagnosticKind::SemaWarnUnusedVariable>(*Src, Span, {}, "x"));
            static_cast<void>(Emitter.emitError<core::DiagnosticKind::SemaTypeMismatch>(*Src, Span, {}, "i32", "bool"));
            EXPECT_TRUE(Trap.trappedSfinaeFailure());
            EXPECT_FALSE(Trap.encounteredHardError());
            EXPECT_EQ(Cand.Warnings.size(), 1U);
        }
        EXPECT_EQ(Emitter.hardErrorCount(), 0U);
        EXPECT_EQ(Harness.Collector.diagnostics().size(), 0U);

        // 2. SfinaeSuspendGuard lets real errors escape the active trap and records them as hard errors.
        {
            SfinaeDiagTrap Trap(Emitter);
            {
                SfinaeSuspendGuard Suspend(Emitter);
                static_cast<void>(Emitter.emitError<core::DiagnosticKind::SemaUndefinedSymbol>(*Src, Span, {}, "bad"));
            }
            EXPECT_TRUE(Trap.encounteredHardError());
        }
        EXPECT_EQ(Emitter.hardErrorCount(), 1U);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U);

        // 3. Committed candidate warnings appear in DiagnosticEngine.
        {
            CandidateDiagnostics SelectedCand;
            {
                CandidateEffectScope Scope(Emitter, SelectedCand);
                static_cast<void>(Emitter.emitWarning<core::DiagnosticKind::SemaWarnUnusedVariable>(*Src, Span, {}, "y"));
            }
            Emitter.commitCandidateWarnings(SelectedCand);
        }
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable), 1U);
    }

    // Verify CLI -A/-W/-D lint overrides follow strict last-flag-wins order and interact with lexical #[allow(...)].
    TEST(SemaSkeletonTest, LintOverrideOrderAndAllowSuppression)
    {
        const std::string Src = R"ink(func check() -> i32
{
    const unusedLocal: i32 = 42;
    return 0;
}
)ink";

        // Case 1: -A unused -D unused_variable => unused_variable is denied (compile fails!).
        {
            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "app";
            core::CancellationSource Token;
            Opts.Cancel = Token.token();
            Opts.LintOverrides = {{"unused", LintOverrideLevel::Allow}, {"unused_variable", LintOverrideLevel::Deny}};
            SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
            ASSERT_TRUE(Harness.addSourceModule("app", Src).has_value());
            const SemaCompileOutput Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            EXPECT_EQ(Harness.Session->diagEmitter().deniedWarningCount(), 1U);
            EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable));
        }

        // Case 2: -D unused_variable -A unused => unused_variable is allowed (compile succeeds with zero warnings!).
        {
            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "app";
            Opts.LintOverrides = {{"unused_variable", LintOverrideLevel::Deny}, {"unused", LintOverrideLevel::Allow}};
            SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
            ASSERT_TRUE(Harness.addSourceModule("app", Src).has_value());
            const SemaCompileOutput Out = Harness.compile();
            EXPECT_TRUE(Out.Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable), 0U);
        }

        // Case 3: #[allow(unused_variable)] suppresses unused_variable even under -D unused_variable.
        {
            const std::string AllowedSrc = R"ink(#[allow(unused_variable)]
func check() -> i32
{
    const unusedLocal: i32 = 42;
    return 0;
}
)ink";
            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "app";
            Opts.LintOverrides = {{"unused_variable", LintOverrideLevel::Deny}};
            SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
            bindTestBuiltins(*Harness.Session);
            ASSERT_TRUE(Harness.addSourceModule("app", AllowedSrc).has_value());
            const SemaCompileOutput Out = Harness.compile();
            EXPECT_TRUE(Out.Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaWarnUnusedVariable), 0U);
        }
    }
    // A live token must commit earlier component diagnostics once at the request boundary.
    TEST(SemaSkeletonTest, LiveRequestPublishesErrorsOnce)
    {
        core::CancellationSource Source;
        SemaSessionOptions Options;
        Options.Cancel = Source.token();
        SemaTestHarness Harness(makeTestTarget(), std::move(Options));
        Harness.Session->diagEmitter().emitError<core::DiagnosticKind::SemaUndefinedSymbol>({}, {}, {}, "absent");
        EXPECT_TRUE(Harness.Collector.diagnostics().empty());
        const auto Result = Harness.compile();
        EXPECT_FALSE(Result.Cancelled);
        EXPECT_FALSE(Result.Succeeded);
        ASSERT_EQ(Harness.Collector.diagnostics().size(), 1U);
        ink::test::expectDiagnostic(Harness.Collector.diagnostics().front(), core::DiagnosticKind::SemaUndefinedSymbol);
    }

    // Scalar signatures cannot silently erase coroutine modifiers.
    TEST(SemaSkeletonTest, RejectsAsyncAndGeneratorBeforeLowering)
    {
        for (const bool Async : {true, false})
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", std::string(Async ? "async" : "generator") + " func task() -> i32 { return 1; }\n");
            ASSERT_TRUE(Mod);
            const auto Result = Harness.compile();
            EXPECT_FALSE(Result.Succeeded);
            EXPECT_TRUE(Result.HirModules.empty());
            EXPECT_TRUE(Harness.hasDiagnostic(Async ? core::DiagnosticKind::SemaInvalidAsyncDeclaration : core::DiagnosticKind::SemaInvalidGeneratorDeclaration)) << Harness.dumpDiagnostics();
        }
    }

    // A missing std.builtin must not be synthesized just to satisfy a user attribute.
    TEST(SemaSkeletonTest, RequiresRealAttributeIdentity)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "#[abi(\"C\")] func testEntry() -> i32 { return 0; }\n"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_FALSE(Harness.Session->findModuleByPath("std.builtin"));
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol));
    }

    // Attribute registration alone does not provide a declaration identity for string arguments.
    TEST(SemaSkeletonTest, AttributeArgumentsNeedStringIdentity)
    {
        SemaTestHarness Harness;
        const auto Builtin = Harness.Session->registerSourceModule("std", "std.builtin", "", false, {}, nullptr);
        ASSERT_TRUE(Builtin);
        Harness.Session->registerBuiltinAttributes(*Builtin);
        ASSERT_TRUE(Harness.addSourceModule("app", "#[abi(\"C\")] func run() -> i32 { return 0; }\n"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol));
        EXPECT_NE(Harness.dumpDiagnostics().find("std.builtin.string"), std::string::npos);
    }

    // Verify candidate-local failure does not poison global query state, active queries read their own pending writes, and nested candidates see outer tentative writes.
    TEST(SemaSkeletonTest, QueryEngineCandidateIsolationSelfReadAndNestedVisibility)
    {
        SemaTestHarness Harness;
        QueryEngine& Engine = Harness.Session->queryEngine();
        SemaDiagEmitter& Emitter = Harness.Session->diagEmitter();
        const hir::DefId DefA{0U, 10U};
        const hir::DefId DefB{0U, 11U};
        const QueryKey KeyA = QueryKey::makeDecl(QueryKind::ComptimeConstEval, DefA);
        const QueryKey KeyB = QueryKey::makeDecl(QueryKind::ComptimeConstEval, DefB);
        const hir::ConstValId ValA = Harness.Session->constValPool().intern(ComptimeValue::makeBool(Harness.Session->typeTable().builtinBool(), true));
        const hir::ConstValId ValB = Harness.Session->constValPool().intern(ComptimeValue::makeBool(Harness.Session->typeTable().builtinBool(), false));

        // 1. Candidate-local Failure (without hard error) must NOT poison global States[KeyA].
        {
            CandidateDiagnostics Cand;
            {
                CandidateEffectScope Scope(Emitter, Cand);
                QueryGuard Guard(Engine, KeyA, {}, {});
                ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
                Harness.Session->registerComptimeConstVal(DefA, nullptr, ValA);
                // Active query can read back its own PendingWrites.
                EXPECT_EQ(Harness.Session->findComptimeConstVal(DefA, nullptr), ValA);
                EXPECT_EQ(Guard.finish(QueryOutcome::Failure), QueryStatus::NotStarted);
            }
            Engine.finishCandidateEffects(Cand, false);
        }
        EXPECT_EQ(Engine.statusOf(KeyA), QueryStatus::NotStarted);
        EXPECT_FALSE(Harness.Session->findComptimeConstVal(DefA, nullptr).has_value());

        // 2. Nested candidate observes outer candidate's tentative result and writes; rejecting inner does not disturb outer.
        {
            CandidateDiagnostics Outer;
            {
                CandidateEffectScope OuterScope(Emitter, Outer);
                {
                    QueryGuard OuterQuery(Engine, KeyA, {}, {});
                    ASSERT_EQ(OuterQuery.enterResult(), QueryEnterResult::Entered);
                    Harness.Session->registerComptimeConstVal(DefA, nullptr, ValA);
                    EXPECT_EQ(OuterQuery.finish(QueryOutcome::Success), QueryStatus::Completed);
                }

                CandidateDiagnostics Inner;
                {
                    CandidateEffectScope InnerScope(Emitter, Inner);
                    EXPECT_EQ(Engine.statusOf(KeyA), QueryStatus::Completed);
                    EXPECT_EQ(Harness.Session->findComptimeConstVal(DefA, nullptr), ValA);
                    QueryGuard Hit(Engine, KeyA, {}, {});
                    EXPECT_EQ(Hit.enterResult(), QueryEnterResult::CacheHitCompleted);

                    QueryGuard InnerQuery(Engine, KeyB, {}, {});
                    ASSERT_EQ(InnerQuery.enterResult(), QueryEnterResult::Entered);
                    Harness.Session->registerComptimeConstVal(DefB, nullptr, ValB);
                    EXPECT_EQ(InnerQuery.finish(QueryOutcome::Success), QueryStatus::Completed);
                }
                Engine.finishCandidateEffects(Inner, false);
                EXPECT_EQ(Engine.statusOf(KeyB), QueryStatus::NotStarted);
                EXPECT_FALSE(Harness.Session->findComptimeConstVal(DefB, nullptr).has_value());
                EXPECT_EQ(Harness.Session->findComptimeConstVal(DefA, nullptr), ValA);
            }
            Engine.finishCandidateEffects(Outer, true);
        }
        EXPECT_EQ(Engine.statusOf(KeyA), QueryStatus::Completed);
        EXPECT_EQ(Harness.Session->findComptimeConstVal(DefA, nullptr), ValA);

        // 3. Rejected candidate strips edges pointing to discarded tentative keys while keeping transitive inputs.
        const QueryKey KeyOwner = QueryKey::makeDecl(QueryKind::LowerFuncBody, hir::DefId{0U, 20U});
        const QueryKey KeyTentative = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 21U});
        const QueryKey KeyRealDep = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 22U});
        {
            QueryGuard OwnerGuard(Engine, KeyOwner, {}, {});
            ASSERT_EQ(OwnerGuard.enterResult(), QueryEnterResult::Entered);
            CandidateDiagnostics Rejected;
            {
                CandidateEffectScope Scope(Emitter, Rejected);
                QueryGuard TentGuard(Engine, KeyTentative, {}, {});
                ASSERT_EQ(TentGuard.enterResult(), QueryEnterResult::Entered);
                Engine.recordDependency(KeyRealDep, {}, {});
                EXPECT_EQ(TentGuard.finish(QueryOutcome::Success), QueryStatus::Completed);
            }
            Engine.finishCandidateEffects(Rejected, false);
            EXPECT_EQ(OwnerGuard.finish(QueryOutcome::Success), QueryStatus::Completed);
        }
        const auto OwnerDeps = Engine.dependenciesOf(KeyOwner);
        bool HasTentativeEdge = false;
        bool HasRealDepEdge = false;
        for (const QueryEdge& Edge : OwnerDeps)
        {
            if (Edge.Callee == KeyTentative)
            {
                HasTentativeEdge = true;
            }
            if (Edge.Callee == KeyRealDep)
            {
                HasRealDepEdge = true;
            }
        }
        EXPECT_FALSE(HasTentativeEdge);
        EXPECT_TRUE(HasRealDepEdge);
    }

    // Verify AttemptDiagnostics::Discard rolls back hardErrorCount and deniedWarningCount, and destroying SemaSession with active pending query writes unwinds safely without UAF.
    TEST(SemaSkeletonTest, AttemptDiscardRollsBackCountsAndSessionDestroyUnwindsSafely)
    {
        SemaSessionOptions Opts;
        Opts.LintOverrides = {{"unused_variable", LintOverrideLevel::Deny}};
        SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
        SemaDiagEmitter& Emitter = Harness.Session->diagEmitter();

        AttemptDiagnostics Segment;
        AttemptDiagnostics* Prev = Emitter.exchangeAttempt(&Segment);
        static_cast<void>(Emitter.emitError<core::DiagnosticKind::SemaUndefinedSymbol>({}, {}, {}, "transient"));
        static_cast<void>(Emitter.emitWarning<core::DiagnosticKind::SemaWarnUnusedVariable>({}, {}, {}, "unused"));
        EXPECT_EQ(Emitter.hardErrorCount(), 1U);
        EXPECT_EQ(Emitter.deniedWarningCount(), 1U);
        Emitter.exchangeAttempt(Prev);

        Emitter.finishAttempt(Segment, AttemptDisposition::Discard);
        EXPECT_EQ(Emitter.hardErrorCount(), 0U);
        EXPECT_EQ(Emitter.deniedWarningCount(), 0U);
        EXPECT_TRUE(Harness.Collector.diagnostics().empty());

        // Destroy a SemaSession while a QueryEngine frame with PendingWrites is still active on the stack.
        {
            core::SourceManager LocalSources;
            core::DiagnosticEngine LocalDiags;
            frontend::FrontendContext LocalFrontend(LocalSources, LocalDiags);
            core::SemaConfigLimits Limits;
            SemaContext LocalContext(LocalFrontend, Limits);
            const target::TargetContext Target = makeTestTarget();
            SemaSession LocalSession(LocalContext, Target, SemaSessionOptions{});
            const hir::DefId PendingDef{0U, 5U};
            const QueryKey PendingKey = QueryKey::makeDecl(QueryKind::ComptimeConstEval, PendingDef);
            ASSERT_EQ(LocalSession.queryEngine().tryBeginQuery(PendingKey, {}, {}), QueryEnterResult::Entered);
            const hir::ConstValId Val = LocalSession.constValPool().intern(ComptimeValue::makeBool(LocalSession.typeTable().builtinBool(), true));
            LocalSession.registerComptimeConstVal(PendingDef, nullptr, Val);
            // Exiting scope destroys LocalSession with PendingKey still active on ActiveStack.
        }
    }

    // Verify getSourceModule returns nullptr for custom non-source ModuleInterface providers and invalidateGlobalDeclType preserves Phase 1 AST fields.
    TEST(SemaSkeletonTest, CustomModuleProviderAndGlobalDeclTypeInvalidation)
    {
        class StubInMemoryModule final : public ModuleInterface
        {
            public:
                explicit StubInMemoryModule(ModuleId Id)
                    : Id(Id)
                {
                }

                ModuleId moduleId() const noexcept override
                {
                    return Id;
                }
                std::string_view packageName() const noexcept override
                {
                    return "mem";
                }
                std::string_view canonicalPath() const noexcept override
                {
                    return "mem.stub";
                }
                bool isConcreteModule() const noexcept override
                {
                    return true;
                }
                bool isDirectoryModule() const noexcept override
                {
                    return false;
                }
                bool isLoadedFromMetadata() const noexcept override
                {
                    return false;
                }
                std::expected<std::vector<hir::DefId>, ModuleLoadError> lookupExportedDecls(core::Name) override
                {
                    return std::vector<hir::DefId>{};
                }
                std::expected<ModuleRootLookupResult, ModuleLoadError> lookupInModuleRootScope(core::Name) override
                {
                    return ModuleRootLookupResult{};
                }
                std::expected<std::vector<hir::DefId>, ModuleLoadError> allExportedDecls() override
                {
                    return std::vector<hir::DefId>{};
                }
                std::expected<HiddenDeclPresence, ModuleLoadError> probeHiddenDeclPresence(core::Name) override
                {
                    return HiddenDeclPresence::None;
                }
                std::expected<std::optional<ModuleId>, ModuleLoadError> probeChildModule(core::Name) override
                {
                    return std::nullopt;
                }
                std::expected<std::vector<hir::DefId>, ModuleLoadError> ownedPublicExtensions() override
                {
                    return std::vector<hir::DefId>{};
                }
                std::expected<std::vector<ModuleImportEdgeSummary>, ModuleLoadError> moduleImportEdges() override
                {
                    return std::vector<ModuleImportEdgeSummary>{};
                }
                std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError> globalAllocator() override
                {
                    return std::nullopt;
                }
                std::expected<std::vector<hir::HirInitHookEntry>, ModuleLoadError> startupInitHooks() override
                {
                    return std::vector<hir::HirInitHookEntry>{};
                }
                std::expected<const SemDeclHeader*, ModuleLoadError> loadDeclHeader(hir::DefId) override
                {
                    return nullptr;
                }
                std::expected<const InstantiatedDeclAttrs*, ModuleLoadError> loadInstantiatedAttrs(hir::DefId, const hir::MonomorphKey*) override
                {
                    return nullptr;
                }
                std::expected<const SemFunctionDetail*, ModuleLoadError> loadFunctionDetail(hir::DefId, const hir::MonomorphKey*) override
                {
                    return nullptr;
                }
                std::expected<const SemVarDetail*, ModuleLoadError> loadVarDetail(hir::DefId, const hir::MonomorphKey*) override
                {
                    return nullptr;
                }
                std::expected<const SemTypeAliasDetail*, ModuleLoadError> loadTypeAliasDetail(hir::DefId, const hir::MonomorphKey*) override
                {
                    return nullptr;
                }
                std::expected<const SemEnumVariantDetail*, ModuleLoadError> loadEnumVariantDetail(hir::DefId, const hir::MonomorphKey*) override
                {
                    return nullptr;
                }
                std::expected<const hir::NominalTypeInfo*, ModuleLoadError> loadNominalTypeInfo(hir::TypeId) override
                {
                    return nullptr;
                }
                std::expected<const hir::TypeLayout*, ModuleLoadError> loadTypeLayout(hir::TypeId) override
                {
                    return nullptr;
                }
                std::expected<const hir::VTableLayout*, ModuleLoadError> loadClassVTable(hir::TypeId) override
                {
                    return nullptr;
                }
                std::expected<const hir::InterfaceTableLayout*, ModuleLoadError> loadInterfaceTable(hir::TypeId, hir::TypeId) override
                {
                    return nullptr;
                }
                std::expected<const ValidatedExtend*, ModuleLoadError> loadExtendDetail(hir::DefId) override
                {
                    return nullptr;
                }
                std::expected<const ExpandedContainer*, ModuleLoadError> loadDeclShape(hir::DefId, const hir::MonomorphKey*) override
                {
                    return nullptr;
                }
                std::expected<const TemplateSkeleton*, ModuleLoadError> loadTemplateSkeleton(hir::DefId) override
                {
                    return nullptr;
                }
                std::expected<const hir::HirFuncBody*, ModuleLoadError> loadEvaluatableBody(const BodyLookupKey&) override
                {
                    return nullptr;
                }
                std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadMaterializedGlobalInit(hir::DefId, const hir::MonomorphKey*) override
                {
                    return std::nullopt;
                }
                std::expected<std::optional<hir::ConstValId>, ModuleLoadError> loadComptimeConstVal(hir::DefId, const hir::MonomorphKey*) override
                {
                    return std::nullopt;
                }
                std::expected<const AttributeDef*, ModuleLoadError> loadAttributeDef(hir::DefId) override
                {
                    return nullptr;
                }
                std::expected<const DecoratorDef*, ModuleLoadError> loadDecoratorDef(hir::DefId) override
                {
                    return nullptr;
                }
                std::expected<bool, ModuleLoadError> hydrateWellKnownItems(WellKnownItems&) override
                {
                    return true;
                }

            private:
                ModuleId Id;
        };

        SemaTestHarness Harness;
        const auto Attached = Harness.Session->attachMetadataModule(std::make_unique<StubInMemoryModule>(ModuleId{0U}));
        ASSERT_TRUE(Attached.has_value());
        EXPECT_NE(Harness.Session->getModule(*Attached), nullptr);
        EXPECT_EQ(Harness.Session->getSourceModule(*Attached), nullptr);
        EXPECT_EQ(Harness.Session->findModuleByPath("mem.stub"), *Attached);

        const auto SrcMod = Harness.addSourceModule("app", "const G: i32 = 7;\nfunc main() -> i32 { return G; }\n");
        ASSERT_TRUE(SrcMod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded);
        const auto& Headers = Harness.Session->declHeadersInModule(*SrcMod);
        hir::DefId GlobalDef;
        for (const SemDeclHeader& H : Headers)
        {
            if (H.Kind == SemDeclKind::GlobalVar)
            {
                GlobalDef = H.Def;
                break;
            }
        }
        ASSERT_TRUE(GlobalDef.valid());
        const SemVarDetail* Before = Harness.Session->findVarDetail(GlobalDef);
        ASSERT_NE(Before, nullptr);
        ASSERT_TRUE(Before->Type.valid());
        ASSERT_NE(Before->TypeSyntax, nullptr);
        ASSERT_NE(Before->DefaultExprAst, nullptr);

        Harness.Session->queryEngine().invalidateSubgraph(QueryKey::makeDecl(QueryKind::GlobalDeclType, GlobalDef));
        const SemVarDetail* After = Harness.Session->findVarDetail(GlobalDef);
        ASSERT_NE(After, nullptr);
        EXPECT_FALSE(After->Type.valid());
        EXPECT_EQ(After->TypeSyntax, Before->TypeSyntax);
        EXPECT_EQ(After->DefaultExprAst, Before->DefaultExprAst);
        EXPECT_TRUE(After->IsConst);
        EXPECT_TRUE(After->HasInitializer);
    }
} // namespace ink::sema::test
