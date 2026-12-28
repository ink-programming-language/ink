#include "sema_test_helpers.h"
#include "builtin_fixture.h"

#include "ink/hir/hir_builder.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/query/decl_query.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace ink::sema
{
    struct QueryEngineTestAccess
    {
            static QueryEnterResult leaveOpenForShutdown(QueryEngine& Engine, const QueryKey& Key)
            {
                return Engine.tryBeginQuery(Key, {}, {});
            }
    };
} // namespace ink::sema

namespace ink::sema::test
{
    // Declaration queries publish successful writes only and restore the caller's lint mask on both outcomes and cache hits.
    TEST(SemaSkeletonTest, DeclarationQueryCachesOutcomesAndRestoresLintMask)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        const LintSnapshotGuard Caller(Session.lintScopes(), 1U);
        for (const bool Succeeds : {true, false})
        {
            SemDeclHeader Header;
            Header.Def = {0U, Succeeds ? 1U : 2U};
            Header.InheritedAllowLintMask = 2U;
            unsigned Calls = 0;
            const auto Compute = [&]()
            {
                ++Calls;
                EXPECT_EQ(Session.lintScopes().currentEffectiveMask(), 2U);
                Session.storeFunctionDetail(Header.Def, {});
                return Succeeds;
            };
            for (unsigned Attempt = 0; Attempt < 2U; ++Attempt)
            {
                EXPECT_EQ(runBoolQuery(Session, QueryKind::DeclSignature, Header, Compute), Succeeds);
                EXPECT_EQ(Session.lintScopes().currentEffectiveMask(), 1U);
                EXPECT_EQ(Session.findFunctionDetail(Header.Def) != nullptr, Succeeds);
            }
            EXPECT_EQ(Calls, 1U);
        }
    }

    // Attribute lookup follows kind IDs even though test is registered before init, and the two affect different summary fields.
    TEST(SemaSkeletonTest, BuiltinAttributeLookupPreservesRegistrationOrder)
    {
        EXPECT_EQ(builtinAttribute(BuiltinAttrKind::None), nullptr);
        EXPECT_EQ(builtinAttribute(BuiltinAttrKind::Count), nullptr);
        for (const auto& Entry : builtinAttributes())
        {
            ASSERT_EQ(builtinAttribute(Entry.Kind), &Entry);
        }
        EXPECT_LT(builtinAttribute(BuiltinAttrKind::Test), builtinAttribute(BuiltinAttrKind::Init));

        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", "");
        ASSERT_TRUE(Module.has_value());
        const auto Def = Harness.Session->allocateDefId(*Module, {});
        BuiltinAttrDecoder Decoder(*Harness.Session);
        const std::array Attrs = {
            AppliedAttribute{.BuiltinKind = BuiltinAttrKind::Test, .IsEvaluated = true},
            AppliedAttribute{.BuiltinKind = BuiltinAttrKind::Cold, .IsEvaluated = true},
        };
        const auto* Summary = Decoder.decodePreSignatureForDecl(Def, nullptr, Attrs);
        ASSERT_NE(Summary, nullptr);
        EXPECT_TRUE(Summary->IsUnitTest);
        EXPECT_TRUE(Summary->IsCold);
        EXPECT_FALSE(Summary->IsInitHook);
        EXPECT_EQ(Summary, Harness.Session->findDecodedHeaderAttrs(Def));
        EXPECT_EQ(Summary, Decoder.decodePreSignatureForDecl(Def, nullptr, {}));
        Harness.Session->queryEngine().invalidateSubgraph(QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, Def));
        EXPECT_EQ(Harness.Session->findDecodedHeaderAttrs(Def), nullptr);
        const auto* Rebuilt = Decoder.decodePreSignatureForDecl(Def, nullptr, {});
        ASSERT_NE(Rebuilt, nullptr);
        EXPECT_FALSE(Rebuilt->IsCold);
        EXPECT_EQ(Rebuilt, Harness.Session->findDecodedHeaderAttrs(Def));
    }

    // Neither a cancelled decode nor an empty completed query can lend a nonexistent declaration summary.
    TEST(SemaSkeletonTest, RequiresPublishedAttributeSummary)
    {
        core::CancellationSource Cancel;
        SemaSessionOptions Options;
        Options.Cancel = Cancel.token();
        SemaTestHarness Harness(makeTestTarget(), std::move(Options));
        auto& Session = *Harness.Session;
        const auto Module = Harness.addSourceModule("app", "");
        ASSERT_TRUE(Module);
        const auto Def = Session.allocateDefId(*Module, {});
        const auto Key = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, Def);
        BuiltinAttrDecoder Decoder(Session);
        EXPECT_EQ(Decoder.decodePreSignatureForDecl({}, nullptr, {}), nullptr);
        QueryGuard Empty(Session.queryEngine(), Key, {}, {});
        ASSERT_EQ(Empty.enterResult(), QueryEnterResult::Entered);
        ASSERT_EQ(Empty.finish(QueryOutcome::Success), QueryStatus::Completed);
        EXPECT_EQ(Decoder.decodePreSignatureForDecl(Def, nullptr, {}), nullptr);
        Session.queryEngine().invalidateSubgraph(Key);
        Cancel.cancel();
        EXPECT_EQ(Decoder.decodePreSignatureForDecl(Def, nullptr, {}), nullptr);
        EXPECT_EQ(Session.findDecodedHeaderAttrs(Def), nullptr);
        EXPECT_EQ(Session.queryEngine().statusOf(Key), QueryStatus::NotStarted);
    }

    // Publishing a function detail must detach its canonical signature from mutable caller storage on every write.
    TEST(SemaSkeletonTest, StoresIndependentFunctionParameterSlices)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        const hir::DefId First{0U, 30U};
        const hir::DefId Second{0U, 31U};
        const auto I32 = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
        const auto Bool = Session.typeTable().builtinBool();
        std::array Params = {hir::SemFuncParam{I32}};
        SemFunctionDetail Detail;
        Detail.Signature.CanonicalSig.Params = Params;
        Detail.Signature.CanonicalSig.ReturnType = Session.typeTable().builtinVoid();
        Session.storeFunctionDetail(First, Detail);
        Session.storeFunctionDetail(Second, Detail);
        Params[0].Type = Bool;
        const auto* Stored = Session.findFunctionDetail(First);
        ASSERT_NE(Stored, nullptr);
        ASSERT_EQ(Stored->Signature.CanonicalSig.Params.size(), 1U);
        EXPECT_EQ(Stored->Signature.CanonicalSig.Params[0].Type, I32);

        hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
        const auto ParamScope = Builder.beginFunction({.OwnerDef = First, .Signature = Stored->Signature.CanonicalSig});
        Builder.allocateSlot({.Kind = hir::LocalSlotKind::Param, .Type = I32});
        const auto* Root = Builder.buildBlock(Builder.pushCleanupScope(ParamScope), {}, {});
        const auto* Body = Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root));
        Session.storeFunctionDetail(First, Detail);
        Params[0].Type = I32;
        ASSERT_NE(Session.findFunctionDetail(First), nullptr);
        ASSERT_NE(Session.findFunctionDetail(Second), nullptr);
        EXPECT_EQ(Session.findFunctionDetail(First)->Signature.CanonicalSig.Params[0].Type, Bool);
        EXPECT_EQ(Session.findFunctionDetail(Second)->Signature.CanonicalSig.Params[0].Type, I32);
        EXPECT_EQ(Body->Signature.Params[0].Type, I32);
    }

    // Registration keys identify a declaration, while ordinary signatures also distinguish its instances.
    TEST(SemaSkeletonTest, QueryKeyDeclarationAndRegistrationIdentity)
    {
        const hir::DefId Def{2U, 7U};
        const hir::MonomorphKey Instance{};
        for (const auto Kind : {QueryKind::AttributeDefRegister, QueryKind::DecoratorDefRegister})
        {
            const auto Key = QueryKey::makeDecl(Kind, Def);
            auto WithInstance = Key;
            WithInstance.InstanceKey = &Instance;
            EXPECT_EQ(Key, WithInstance);
            EXPECT_EQ(Key.hash(), WithInstance.hash());
            EXPECT_NE(Key, QueryKey::makeDecl(Kind, hir::DefId{2U, 8U}));
        }
        const auto Signature = QueryKey::makeDecl(QueryKind::DeclSignature, Def);
        EXPECT_NE(Signature, QueryKey::makeDecl(QueryKind::DeclSignature, Def, &Instance));
        EXPECT_NE(Signature, QueryKey::makeDecl(QueryKind::GlobalDeclType, Def));
    }

    // arch-sema-query. A mismatched factory cannot create an empty identity, even when debug checks are disabled.
    TEST(SemaQueryKeyDeathTest, RejectsMismatchedFactories)
    {
        const hir::MonomorphKey Instance{};
        EXPECT_DEATH(QueryKey::makeDecl(QueryKind::TypeLayoutCompute, {1U, 2U}), "invalid declaration query payload");
        EXPECT_DEATH(QueryKey::makeDecl(QueryKind::AttributeDefRegister, {1U, 2U}, &Instance), "invalid declaration query payload");
        EXPECT_DEATH(QueryKey::makeType(QueryKind::ProtocolCapability, {1U}), "invalid type query payload");
    }

    // Each query kind ignores unused storage in QueryKey, including the declaration fields alongside a full body key.
    TEST(SemaSkeletonTest, QueryKeyUsesOnlyItsOwnPayload)
    {
        const hir::MonomorphKey Instance{};
        QueryKey Full;
        Full.TargetDef = {1U, 2U};
        Full.TargetType = {3U};
        Full.InstanceKey = &Instance;
        Full.QueryingModule = {4U};
        Full.TemplateDefModule = {5U};
        Full.ProbedName = core::NamePool::instance().intern("query_probe");
        Full.SubOpCode = static_cast<std::uint8_t>(ProtocolOpKind::HasEq);
        Full.Body = BodyLookupKey{Full.TargetDef, &Instance, 1U, hir::SynthLifecycleTag::None};

        const auto Check = [&](QueryKind Kind, auto... Fields)
        {
            Full.Kind = Kind;
            QueryKey Projected;
            Projected.Kind = Kind;
            ((Projected.*Fields = Full.*Fields), ...);
            EXPECT_EQ(Full, Projected);
            EXPECT_EQ(Full.hash(), Projected.hash());
            const auto DropField = [&](auto Field)
            {
                auto Missing = Projected;
                Missing.*Field = QueryKey{}.*Field;
                EXPECT_NE(Full, Missing);
            };
            (DropField(Fields), ...);
        };
        for (std::size_t Index = 0; Index < std::size(detail::QueryDescriptors); ++Index)
        {
            const auto Kind = static_cast<QueryKind>(Index);
            const auto& Descriptor = detail::queryDescriptor(Kind);
            SCOPED_TRACE(std::string(Descriptor.Label));
            EXPECT_FALSE(Descriptor.Label.empty());
            using enum detail::QueryKeyShape;
            switch (Descriptor.Shape)
            {
            case InstantiatedDecl:
                Check(Kind, &QueryKey::TargetDef, &QueryKey::InstanceKey);
                EXPECT_EQ(Full, QueryKey::makeDecl(Kind, Full.TargetDef, Full.InstanceKey));
                break;
            case Decl:
                Check(Kind, &QueryKey::TargetDef);
                EXPECT_EQ(Full, QueryKey::makeDecl(Kind, Full.TargetDef));
                break;
            case Type:
                Check(Kind, &QueryKey::TargetType);
                EXPECT_EQ(Full, QueryKey::makeType(Kind, Full.TargetType));
                break;
            case Extend:
                Check(Kind, &QueryKey::TargetType, &QueryKey::QueryingModule, &QueryKey::TargetDef, &QueryKey::InstanceKey);
                EXPECT_NE(Full, QueryKey::makeDecl(Kind, Full.TargetDef));
                break;
            case Body:
                Check(Kind, &QueryKey::Body);
                EXPECT_EQ(Full, QueryKey::makeBody(Full.Body));
                break;
            case Protocol:
                Check(Kind, &QueryKey::SubOpCode, &QueryKey::TargetType, &QueryKey::TemplateDefModule, &QueryKey::QueryingModule);
                EXPECT_EQ(Full, QueryKey::makeProtocol(ProtocolOpKind::HasEq, Full.TargetType, Full.QueryingModule, Full.TemplateDefModule));
                break;
            case NameProbe:
                Check(Kind, &QueryKey::ProbedName, &QueryKey::QueryingModule);
                break;
            case Invalid:
                FAIL() << "unregistered query shape";
            }
        }
        const auto Ordinary = QueryKey::makeBody(Full.Body);
        EXPECT_EQ(Ordinary.TargetDef, hir::DefId{});
        EXPECT_EQ(Ordinary.InstanceKey, nullptr);
        auto Wrapped = Ordinary;
        ++Wrapped.Body.WrapLayerDepth;
        EXPECT_NE(Ordinary, Wrapped);
        auto Synthesized = Ordinary;
        Synthesized.Body.SynthTag = hir::SynthLifecycleTag::MemberwiseCopyCtor;
        SemaTestHarness Harness;
        auto& Engine = Harness.Session->queryEngine();
        for (const auto Key : {Ordinary, Wrapped, Synthesized})
        {
            QueryGuard Guard(Engine, Key, {}, {});
            ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
            ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
        }
        Engine.invalidateSubgraph(Wrapped);
        EXPECT_EQ(Engine.statusOf(Ordinary), QueryStatus::Completed);
        EXPECT_EQ(Engine.statusOf(Synthesized), QueryStatus::Completed);
        EXPECT_EQ(Engine.statusOf(Wrapped), QueryStatus::NotStarted);
    }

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

        INK_ASSERT_OK_AND_ASSIGN(const auto* Cycle, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaTypeAliasCycle));
        EXPECT_TRUE(core::formatDiagnosticMessage(*Cycle).Message.contains("using(def(0:1)) -> using(def(0:2)) -> using(def(0:1))"));
        ASSERT_EQ(Cycle->Related.size(), 3U);
        for (const auto& Edge : Cycle->Related)
        {
            EXPECT_EQ(Edge.Kind, core::DiagnosticRelatedKind::CycleEdge);
        }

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

    // Repeated reads close one path once. Both intersecting paths and a new activation still report their own cycles.
    TEST(SemaSkeletonTest, RepeatedCycleEdgesPreserveSitesAndDistinctPaths)
    {
        SemaTestHarness Harness;
        auto& Engine = Harness.Session->queryEngine();
        INK_ASSERT_OK_AND_ASSIGN(const auto Source, Harness.Sources.tryAddSource("reads.ink", "a b a b"));
        const auto A = QueryKey::makeDecl(QueryKind::ComptimeConstEval, {0U, 1U});
        const auto B = QueryKey::makeDecl(QueryKind::ComptimeConstEval, {0U, 2U});
        const auto First = core::SourceRange::fromByteOffsets(0U, 1U);
        const auto Second = core::SourceRange::fromByteOffsets(4U, 5U);
        QueryGuard Outer(Engine, A, Source, First);
        QueryGuard Inner(Engine, B, Source, First);
        ASSERT_EQ(Outer.enterResult(), QueryEnterResult::Entered);
        ASSERT_EQ(Inner.enterResult(), QueryEnterResult::Entered);
        for (const auto Span : {First, Second})
        {
            EXPECT_EQ(QueryGuard(Engine, A, Source, Span).enterResult(), QueryEnterResult::CycleDetected);
        }
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDependencyCycle), 1U);
        EXPECT_EQ(QueryGuard(Engine, B, Source, Second).enterResult(), QueryEnterResult::CycleDetected);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDependencyCycle), 2U);
        EXPECT_EQ(Inner.finish(QueryOutcome::Success), QueryStatus::Failed);
        EXPECT_EQ(QueryGuard(Engine, A, Source, Second).enterResult(), QueryEnterResult::CycleDetected);
        EXPECT_EQ(Outer.finish(QueryOutcome::Success), QueryStatus::Failed);
        const auto Reads = Engine.dependenciesOf(B);
        ASSERT_EQ(Reads.size(), 3U);
        EXPECT_EQ(Reads[0].TriggerSpan, First);
        EXPECT_EQ(Reads[1].TriggerSpan, Second);
        EXPECT_EQ(QueryGuard(Engine, A, Source, First).enterResult(), QueryEnterResult::CacheHitFailed);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDependencyCycle), 3U);
        Engine.invalidateSubgraph(A);
        QueryGuard Retry(Engine, A, Source, First);
        ASSERT_EQ(Retry.enterResult(), QueryEnterResult::Entered);
        EXPECT_EQ(QueryGuard(Engine, A, Source, Second).enterResult(), QueryEnterResult::CycleDetected);
        EXPECT_EQ(Retry.finish(QueryOutcome::Success), QueryStatus::Failed);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDependencyCycle), 4U);
    }

    // Repeated positions remain visible on forward edges. A shared layout invalidates each reader once in publication order.
    TEST(SemaSkeletonTest, WideLayoutDependenciesKeepPublicationOrderAcrossRebuilds)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        const auto Root = QueryKey::makeType(QueryKind::TypeLayoutCompute, Session.typeTable().builtinBool());
        INK_ASSERT_OK_AND_ASSIGN(const auto Source, Harness.Sources.tryAddSource("uses.ink", "x y"));
        std::vector<QueryKey> Invalidated;
        Engine.setInstantiatorInvalidator([&](const QueryKey& Key)
                                          {
                                              Invalidated.push_back(Key);
                                          });
        for (const auto Width : {1024U, 2048U, 4096U})
        {
            Invalidated.clear();
            std::vector<QueryKey> Expected = {Root};
            for (std::uint32_t Index = 0; Index < Width; ++Index)
            {
                const auto Reader = QueryKey::makeDecl(QueryKind::DeclSignature, {0U, Index});
                QueryGuard Guard(Engine, Reader, Source, {});
                ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
                Engine.recordDependency(Root, Source, core::SourceRange::fromByteOffsets(0U, 1U));
                Engine.recordDependency(Root, Source, core::SourceRange::fromByteOffsets(2U, 3U));
                ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
                ASSERT_EQ(Engine.dependenciesOf(Reader).size(), 2U);
                Expected.push_back(Reader);
            }
            const auto Join = QueryKey::makeDecl(QueryKind::DeclSignature, {0U, Width});
            QueryGuard Guard(Engine, Join, Source, {});
            ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
            Engine.recordDependency(Expected[1], Source, {});
            Engine.recordDependency(Expected.back(), Source, {});
            ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
            Expected.push_back(Join);
            Engine.invalidateSubgraph(Root);
            EXPECT_EQ(Invalidated, Expected);
            EXPECT_TRUE(Engine.allDependencies().empty());
        }
        // Adding a name can reach the same query through its negative probe and several overloads.
        Invalidated.clear();
        const ModuleId Module{0U};
        const auto Name = core::NamePool::instance().intern("generated");
        const hir::DefId Overloads[] = {{0U, 10U}, {0U, 11U}};
        const auto Left = QueryKey::makeDecl(QueryKind::DeclSignature, {0U, 12U});
        const auto Right = QueryKey::makeDecl(QueryKind::DeclSignature, {0U, 13U});
        const auto Join = QueryKey::makeDecl(QueryKind::DeclSignature, {0U, 14U});
        for (const auto& Reader : {Left, Right})
        {
            QueryGuard Guard(Engine, Reader, Source, {});
            ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
            Engine.recordNegativeNameProbe(Module, Name, Source, {});
            for (const auto Overload : Overloads)
            {
                Engine.recordDependency(QueryKey::makeDecl(QueryKind::DeclSignature, Overload), Source, {});
            }
            ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
        }
        QueryGuard Both(Engine, Join, Source, {});
        ASSERT_EQ(Both.enterResult(), QueryEnterResult::Entered);
        Engine.recordDependency(Left, Source, {});
        Engine.recordDependency(Right, Source, {});
        ASSERT_EQ(Both.finish(QueryOutcome::Success), QueryStatus::Completed);
        Engine.invalidateQueriesForAddedName(Module, Name, Overloads);
        EXPECT_EQ(Invalidated, (std::vector<QueryKey>{Left, Right, Join}));
        EXPECT_TRUE(Engine.allDependencies().empty());
        Engine.setInstantiatorInvalidator({});
    }

    // A mixed cycle names the body owner, protocol type and probed name even when other key fields are populated.
    TEST(SemaSkeletonTest, QueryCycleLabelsUseTheMatchingKeyFields)
    {
        SemaTestHarness Harness;
        auto& Engine = Harness.Session->queryEngine();
        auto Body = QueryKey::makeBody({{2U, 7U}});
        Body.TargetDef = {1U, 3U};
        const auto Protocol = QueryKey::makeProtocol(ProtocolOpKind::HasEq, Harness.Session->typeTable().builtinBool(), {2U});
        const QueryKey Probe{.Kind = QueryKind::NegativeNameProbe, .QueryingModule = {2U}, .ProbedName = core::NamePool::instance().intern("missing")};
        QueryGuard Root(Engine, Body, {}, {});
        QueryGuard Capability(Engine, Protocol, {}, {});
        QueryGuard Lookup(Engine, Probe, {}, {});
        QueryGuard Repeated(Engine, Body, {}, {});
        ASSERT_EQ(Repeated.enterResult(), QueryEnterResult::CycleDetected);
        INK_ASSERT_OK_AND_ASSIGN(const auto* Cycle, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaDependencyCycle));
        EXPECT_TRUE(core::formatDiagnosticMessage(*Cycle).Message.contains("lowerBody(def(2:7)) -> protocol(bool) -> probe(missing) -> lowerBody(def(2:7))")) << Harness.dumpDiagnostics();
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
        const QueryKey KeyDep = QueryKey::makeBody({hir::DefId{0U, 2U}});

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
            Harness.Session->diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(*Src, Span, "missing");
            EXPECT_EQ(GuardErr.finish(QueryOutcome::Success), QueryStatus::Failed);
        }
        EXPECT_EQ(Engine.statusOf(KeyErr), QueryStatus::Failed);
    }

    // The four fixed services share their session's lifetime, and outstanding queries unwind before their caches disappear.
    TEST(SemaSkeletonTest, RuntimeServicesAreStableAcrossRegistrationAndShutdown)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        const auto& ReadOnly = std::as_const(Session);
        const auto* Hygiene = &ReadOnly.hygieneTable();
        const auto* Resolver = &ReadOnly.nameResolver();
        const auto* Graph = &ReadOnly.moduleGraph();
        const auto* Extensions = &ReadOnly.extendRegistry();
        ASSERT_TRUE(Harness.addSourceModule("app", "func f() -> void {}"));
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_EQ(Hygiene, &Session.hygieneTable());
        EXPECT_EQ(Resolver, &Session.nameResolver());
        EXPECT_EQ(Graph, &Session.moduleGraph());
        EXPECT_EQ(Extensions, &Session.extendRegistry());
        EXPECT_EQ(&ReadOnly.queryEngine(), &Session.queryEngine());

        // Deliberately leave two raw frames active. Neither a guard nor the driver outlives the session.
        Harness.Driver.reset();
        const hir::DefId Def{0U, 707U};
        ASSERT_EQ(QueryEngineTestAccess::leaveOpenForShutdown(Session.queryEngine(), QueryKey::makeDecl(QueryKind::DeclSignature, Def)), QueryEnterResult::Entered);
        Session.storeFunctionDetail(Def, SemFunctionDetail{});
        ASSERT_EQ(QueryEngineTestAccess::leaveOpenForShutdown(Session.queryEngine(), QueryKey::makeDecl(QueryKind::TypeAliasExpand, Def)), QueryEnterResult::Entered);
        Session.storeTypeAliasDetail(Def, SemTypeAliasDetail{});
        Harness.Session.reset();
    }

    // A fixed array layout has no recorded element edge, yet HIR invalidation must evict its query and all its readers.
    TEST(SemaSkeletonTest, FixedLayoutCascadesInvalidateQueriesAndReaders)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        LayoutCalculator Layouts(Session);
        const auto Element = Session.typeTable().builtinChar();
        const auto Array = Session.typeTable().internArray(Element, 3U);
        const auto Outer = Session.typeTable().internArray(Array, 2U);
        const auto Pointer = Session.typeTable().internPointer(Element, hir::Qualifier::Mut);
        const auto LayoutKey = [](hir::TypeId Type)
        {
            return QueryKey::makeType(QueryKind::TypeLayoutCompute, Type);
        };
        ASSERT_NE(Layouts.computeLayout(Element, {}, {}), nullptr);
        ASSERT_NE(Layouts.computeLayout(Pointer, {}, {}), nullptr);
        Session.storeComputedLayout(hir::TypeLayout{.Type = Array, .ByteSize = 15U});
        ASSERT_NE(Layouts.computeLayout(Outer, {}, {}), nullptr);
        EXPECT_EQ(Session.findComputedLayout(Outer)->ByteSize, 30U);
        EXPECT_TRUE(Engine.dependenciesOf(LayoutKey(Array)).empty());
        const auto Reader = QueryKey::makeDecl(QueryKind::DeclSignature, {0U, 707U});
        {
            QueryGuard Guard(Engine, Reader, {}, {});
            ASSERT_NE(Layouts.computeLayout(Outer, {}, {}), nullptr);
            ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
        }
        Engine.invalidateSubgraph(LayoutKey(Element));
        for (const auto Type : {Element, Array, Outer})
        {
            EXPECT_EQ(Session.findComputedLayout(Type), nullptr);
            EXPECT_EQ(Engine.statusOf(LayoutKey(Type)), QueryStatus::NotStarted);
        }
        EXPECT_EQ(Engine.statusOf(Reader), QueryStatus::NotStarted);
        EXPECT_EQ(Engine.statusOf(LayoutKey(Pointer)), QueryStatus::Completed);
        ASSERT_NE(Layouts.computeLayout(Outer, {}, {}), nullptr);
        EXPECT_EQ(Session.findComputedLayout(Outer)->ByteSize, 24U);
        Session.storeComputedLayout(hir::TypeLayout{.Type = Element, .ByteSize = 2U});
        EXPECT_EQ(Engine.statusOf(LayoutKey(Outer)), QueryStatus::NotStarted);
        ASSERT_NE(Layouts.computeLayout(Outer, {}, {}), nullptr);
        EXPECT_EQ(Session.findComputedLayout(Outer)->ByteSize, 12U);
        Engine.invalidateSubgraph(QueryKey::makeType(QueryKind::ClassOrInterfaceHierarchy, Element));
        EXPECT_EQ(Engine.statusOf(LayoutKey(Element)), QueryStatus::NotStarted);
        EXPECT_EQ(Engine.statusOf(LayoutKey(Outer)), QueryStatus::NotStarted);
        ASSERT_NE(Layouts.computeLayout(Outer, {}, {}), nullptr);
        EXPECT_EQ(Session.findComputedLayout(Outer)->ByteSize, 24U);
    }

    // Cancellation after a child finishes must discard its reads, staged layouts and warnings before either candidate commits.
    TEST(SemaSkeletonTest, CancelledCandidateDoesNotPublishCompletedChildren)
    {
        for (const bool CancelInner : {false, true})
        {
            core::CancellationSource Cancel;
            SemaSessionOptions Options;
            Options.Cancel = Cancel.token();
            SemaTestHarness Harness(makeTestTarget(), std::move(Options));
            auto& Session = *Harness.Session;
            auto& Engine = Session.queryEngine();
            auto& Emitter = Session.diagEmitter();
            const auto Source = Harness.Sources.tryAddSource("candidate.ink", "value");
            ASSERT_TRUE(Source);
            LayoutCalculator Layouts(Session);
            const auto Element = Session.typeTable().builtinChar();
            const auto Array = Session.typeTable().internArray(Element, 3U);
            const auto Owner = QueryKey::makeBody({{0U, 708U}});
            QueryGuard Caller(Engine, Owner, {}, {});
            ASSERT_EQ(Caller.enterResult(), QueryEnterResult::Entered);
            CandidateDiagnostics Outer;
            {
                CandidateEffectScope OuterScope(Emitter, Outer);
                CandidateDiagnostics Inner;
                {
                    CandidateEffectScope InnerScope(Emitter, Inner);
                    ASSERT_NE(Layouts.computeLayout(Array, {}, {}), nullptr);
                    EXPECT_EQ(Session.layoutTable().findLayout(Array), nullptr);
                    Emitter.reportWarning<core::DiagnosticKind::SemaWarnUnusedVariable>(*Source, core::SourceRange::fromByteOffsets(0U, 5U), "value");
                    ASSERT_EQ(Inner.Warnings.size(), 1U);
                }
                if (CancelInner)
                {
                    Cancel.cancel();
                }
                Engine.finishCandidateEffects(Inner, true);
                EXPECT_TRUE(Inner.Warnings.empty());
                EXPECT_EQ(Outer.Warnings.size(), CancelInner ? 0U : 1U);
                EXPECT_EQ(Session.findComputedLayout(Array) == nullptr, CancelInner);
            }
            Cancel.cancel();
            Engine.finishCandidateEffects(Outer, true);
            EXPECT_TRUE(Outer.Warnings.empty());
            EXPECT_EQ(Caller.finish(QueryOutcome::Success), QueryStatus::NotStarted);
            EXPECT_EQ(Engine.statusOf(Owner), QueryStatus::NotStarted);
            EXPECT_TRUE(Engine.allDependencies().empty());
            for (const auto Type : {Element, Array})
            {
                const auto Key = QueryKey::makeType(QueryKind::TypeLayoutCompute, Type);
                EXPECT_EQ(Engine.statusOf(Key), QueryStatus::NotStarted);
                EXPECT_EQ(Engine.visibleVersion(Key), 0U);
                EXPECT_EQ(Session.findComputedLayout(Type), nullptr);
            }
            EXPECT_TRUE(Harness.Collector.diagnostics().empty());
        }

        SemaTestHarness Retry;
        auto& Types = Retry.Session->typeTable();
        LayoutCalculator Layouts(*Retry.Session);
        ASSERT_NE(Layouts.computeLayout(Types.internArray(Types.builtinChar(), 3U), {}, {}), nullptr);
    }

    // Both explicit and RAII exits must roll back pending versions when the token changes inside the child.
    TEST(SemaSkeletonTest, CancellationUnwindsActiveQueryVersions)
    {
        for (const bool ExplicitFinish : {false, true})
        {
            core::CancellationSource Cancel;
            SemaSessionOptions Options;
            Options.Cancel = Cancel.token();
            SemaTestHarness Harness(makeTestTarget(), std::move(Options));
            auto& Session = *Harness.Session;
            auto& Engine = Session.queryEngine();
            const auto Outer = QueryKey::makeDecl(QueryKind::TypeAliasExpand, {0U, 711U});
            const auto Inner = QueryKey::makeDecl(QueryKind::TypeAliasExpand, {0U, 712U});
            {
                QueryGuard Parent(Engine, Outer, {}, {});
                ASSERT_EQ(Parent.enterResult(), QueryEnterResult::Entered);
                Session.storeTypeAliasDetail(Outer.TargetDef, SemTypeAliasDetail{});
                {
                    QueryGuard Child(Engine, Inner, {}, {});
                    ASSERT_EQ(Child.enterResult(), QueryEnterResult::Entered);
                    Session.storeTypeAliasDetail(Inner.TargetDef, SemTypeAliasDetail{});
                    Cancel.cancel();
                    if (ExplicitFinish)
                    {
                        EXPECT_EQ(Child.finish(QueryOutcome::Success), QueryStatus::NotStarted);
                    }
                }
                if (ExplicitFinish)
                {
                    EXPECT_EQ(Parent.finish(QueryOutcome::Failure), QueryStatus::NotStarted);
                }
            }
            for (const auto Key : {Outer, Inner})
            {
                EXPECT_EQ(Engine.statusOf(Key), QueryStatus::NotStarted);
                EXPECT_FALSE(Engine.isActiveOnStack(Key));
                EXPECT_EQ(Session.findTypeAliasDetail(Key.TargetDef), nullptr);
                EXPECT_TRUE(Engine.dependenciesOf(Key).empty());
            }
            EXPECT_EQ(Engine.currentWriteVersion(), 0U);
        }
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

        Harness.Session->diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>({}, {}, "cancelled");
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
            Emitter.reportWarning<core::DiagnosticKind::SemaWarnUnusedVariable>(*Src, Span, "x");
            Emitter.reportError<core::DiagnosticKind::SemaTypeMismatch>(*Src, Span, "i32", "bool");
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
                Emitter.reportError<core::DiagnosticKind::SemaUndefinedSymbol>(*Src, Span, "bad");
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
                Emitter.reportWarning<core::DiagnosticKind::SemaWarnUnusedVariable>(*Src, Span, "y");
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

        // Repeated allow attributes are valid and still suppress a denied lint.
        {
            const std::string AllowedSrc = R"ink(#[allow(unused_variable)]
#[allow(unused_variable)]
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
        Harness.Session->diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>({}, {}, "absent");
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
            EXPECT_TRUE(Harness.hasDiagnostic(Async ? core::DiagnosticKind::SemaInvalidAsyncReturnType : core::DiagnosticKind::SemaInvalidGeneratorType)) << Harness.dumpDiagnostics();

            // Bodyless declarations fail before the handle's return type is checked.
            SemaTestHarness Declaration;
            ASSERT_TRUE(Declaration.addSourceModule("app", std::string(Async ? "async" : "generator") + " func task() -> i32;"));
            const auto Rejected = Declaration.compile();
            EXPECT_FALSE(Rejected.Succeeded);
            EXPECT_TRUE(Rejected.HirModules.empty());
            EXPECT_TRUE(Declaration.hasDiagnostic(Async ? core::DiagnosticKind::SemaInvalidAsyncDeclaration : core::DiagnosticKind::SemaInvalidGeneratorDeclaration)) << Declaration.dumpDiagnostics();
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
        DeclExpander::registerBuiltinAttributes(*Harness.Session, *Builtin);
        ASSERT_TRUE(Harness.addSourceModule("app", "#[abi(\"C\")] func run() -> i32 { return 0; }\n"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol));
        EXPECT_NE(Harness.dumpDiagnostics().find("std.builtin.string"), std::string::npos);
    }

    // Decoded attributes affect both the canonical signature and its lowered body, while plain declarations have no producer.
    TEST(SemaSkeletonTest, SignatureAndBodyDependOnDecodedAttributes)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
#[abi("C")] #[cold] func annotated() -> i32 { return 3; }
func independent() -> i32 { return 4; }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Annotated = Harness.findDecl(*Module, "annotated");
        const auto Independent = Harness.findDecl(*Module, "independent");
        ASSERT_TRUE(Annotated && Independent);
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        const auto Decode = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, *Annotated);
        const auto Signature = QueryKey::makeDecl(QueryKind::DeclSignature, *Annotated);
        const auto Body = QueryKey::makeBody({*Annotated});
        const auto PlainSignature = QueryKey::makeDecl(QueryKind::DeclSignature, *Independent);
        EXPECT_TRUE(std::ranges::contains(Engine.dependenciesOf(Signature), Decode, &QueryEdge::Callee));
        EXPECT_TRUE(std::ranges::contains(Engine.dependenciesOf(Body), Decode, &QueryEdge::Callee));
        EXPECT_FALSE(std::ranges::contains(Engine.dependenciesOf(PlainSignature), QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, *Independent), &QueryEdge::Callee));
        EXPECT_TRUE(Engine.dependenciesComplete(PlainSignature));
        ASSERT_NE(Session.findFunctionDetail(*Annotated), nullptr);
        EXPECT_EQ(Session.findFunctionDetail(*Annotated)->Signature.CanonicalSig.Abi, hir::AbiKind::C);
        Engine.invalidateSubgraph(Decode);
        EXPECT_EQ(Engine.statusOf(Signature), QueryStatus::NotStarted);
        EXPECT_EQ(Engine.statusOf(Body), QueryStatus::NotStarted);
        EXPECT_EQ(Engine.statusOf(PlainSignature), QueryStatus::Completed);
        EXPECT_EQ(Session.findFunctionDetail(*Annotated), nullptr);
        EXPECT_EQ(Session.findLoweredBody(Body.Body), nullptr);
        auto Services = Harness.Driver->passes();
        ASSERT_TRUE(Services.Types.resolveFuncSignature(*Annotated));
        EXPECT_EQ(Engine.statusOf(Decode), QueryStatus::Completed);
        ASSERT_NE(Session.findFunctionDetail(*Annotated), nullptr);
        EXPECT_EQ(Session.findFunctionDetail(*Annotated)->Signature.CanonicalSig.Abi, hir::AbiKind::C);
        EXPECT_TRUE(std::ranges::contains(Engine.dependenciesOf(Signature), Decode, &QueryEdge::Callee));

        Engine.invalidateSubgraph(Decode);
        ASSERT_NE(Services.AttrDecoder.decodePreSignatureForDecl(*Annotated, nullptr, {}), nullptr);
        ASSERT_TRUE(Services.Types.resolveFuncSignature(*Annotated));
        ASSERT_NE(Session.findFunctionDetail(*Annotated), nullptr);
        EXPECT_EQ(Session.findFunctionDetail(*Annotated)->Signature.CanonicalSig.Abi, hir::AbiKind::Ink);
        const auto* Rebuilt = Services.Checker.checkAndLowerFunctionBody(*Annotated, nullptr);
        ASSERT_NE(Rebuilt, nullptr);
        EXPECT_FALSE(Rebuilt->IsCold);
    }

    // The dynamic and static payloads share one key, and taking a typed global's address never reads its initializer.
    TEST(SemaSkeletonTest, GlobalInitAndTypeInvalidationRebuildOnlyAffectedPayloads)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
func source() -> i32 { return 42; }
#[align(16)] var dynamicValue: i32 = source();
const fixedValue: i32 = 7;
const address: *const i32 = &fixedValue;
const other: i32 = source();
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Dynamic = Harness.findDecl(*Module, "dynamicValue");
        const auto Fixed = Harness.findDecl(*Module, "fixedValue");
        const auto Address = Harness.findDecl(*Module, "address");
        const auto Other = Harness.findDecl(*Module, "other");
        ASSERT_TRUE(Dynamic && Fixed && Address && Other);
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        auto Services = Harness.Driver->passes();
        const auto Init = [](hir::DefId Def)
        {
            return QueryKey::makeDecl(QueryKind::GlobalInitValue, Def);
        };
        const auto Decl = [](hir::DefId Def)
        {
            return QueryKey::makeDecl(QueryKind::GlobalDeclType, Def);
        };
        const BodyLookupKey Body{*Dynamic, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit};
        ASSERT_NE(Session.findLoweredBody(Body), nullptr);
        EXPECT_TRUE(std::ranges::contains(Engine.dependenciesOf(Init(*Dynamic)), Decl(*Dynamic), &QueryEdge::Callee));
        EXPECT_TRUE(std::ranges::contains(Engine.dependenciesOf(Init(*Address)), Decl(*Fixed), &QueryEdge::Callee));
        EXPECT_FALSE(std::ranges::contains(Engine.dependenciesOf(Init(*Address)), Init(*Fixed), &QueryEdge::Callee));
        Engine.invalidateSubgraph(Init(*Fixed));
        EXPECT_EQ(Engine.statusOf(Init(*Address)), QueryStatus::Completed);
        EXPECT_FALSE(Session.findMaterializedGlobalInit(*Fixed, nullptr).has_value());

        hir::HirGlobalVar Global;
        const hir::HirFuncBody* DynamicBody = nullptr;
        ASSERT_TRUE(Services.Checker.checkGlobalVarInit(*Dynamic, Global, DynamicBody));
        ASSERT_NE(DynamicBody, nullptr);
        const auto Decode = QueryKey::makeDecl(QueryKind::BuiltinAttrDecode, *Dynamic);
        EXPECT_EQ(Global.ExplicitAlign, 16U);
        EXPECT_TRUE(std::ranges::contains(Engine.dependenciesOf(Init(*Dynamic)), Decode, &QueryEdge::Callee));
        Engine.invalidateSubgraph(Decode);
        EXPECT_EQ(Engine.statusOf(Init(*Dynamic)), QueryStatus::NotStarted);
        EXPECT_EQ(Session.findLoweredBody(Body), nullptr);
        ASSERT_TRUE(Services.Checker.checkGlobalVarInit(*Dynamic, Global, DynamicBody));
        ASSERT_NE(DynamicBody, nullptr);
        EXPECT_EQ(Global.ExplicitAlign, 16U);
        Engine.invalidateSubgraph(Decl(*Dynamic));
        EXPECT_EQ(Engine.statusOf(Init(*Dynamic)), QueryStatus::NotStarted);
        EXPECT_EQ(Session.findLoweredBody(Body), nullptr);
        EXPECT_EQ(Engine.statusOf(Init(*Other)), QueryStatus::Completed);
        ASSERT_TRUE(Services.Checker.checkGlobalVarInit(*Dynamic, Global, DynamicBody));
        EXPECT_EQ(Global.InitKind, hir::GlobalInitKind::DynamicRuntime);
        EXPECT_EQ(Engine.statusOf(Decl(*Dynamic)), QueryStatus::Completed);
        EXPECT_EQ(Session.findLoweredBody(Body), DynamicBody);

        Engine.invalidateSubgraph(Init(*Dynamic));
        EXPECT_EQ(Session.findLoweredBody(Body), nullptr);
        auto Updated = *Session.findVarDetail(*Dynamic);
        ASSERT_TRUE(Updated.Type.valid());
        Updated.DefaultExprAst = Session.findVarDetail(*Fixed)->DefaultExprAst;
        Session.storeVarDetail(*Dynamic, Updated);
        ASSERT_TRUE(Services.Checker.checkGlobalVarInit(*Dynamic, Global, DynamicBody));
        EXPECT_EQ(Global.InitKind, hir::GlobalInitKind::StaticMaterialized);
        EXPECT_EQ(Global.DynamicInitBody, nullptr);
        EXPECT_EQ(DynamicBody, nullptr);
        EXPECT_EQ(Session.findLoweredBody(Body), nullptr);
        EXPECT_TRUE(Session.findMaterializedGlobalInit(*Dynamic, nullptr).has_value());
        EXPECT_EQ(Engine.statusOf(Init(*Other)), QueryStatus::Completed);
        EXPECT_TRUE(Engine.dependenciesComplete(Init(*Other)));
        EXPECT_EQ(Engine.statusOf(Init(*Fixed)), QueryStatus::NotStarted);
    }

    // A session-level variable detail without explicit syntax owns its inferred type through the initializer version.
    TEST(SemaSkeletonTest, InferredDetailTypeBelongsToInitializer)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        const hir::DefId Def{0U, 870U};
        const auto Init = QueryKey::makeDecl(QueryKind::GlobalInitValue, Def);
        const auto Decl = QueryKey::makeDecl(QueryKind::GlobalDeclType, Def);
        Session.storeVarDetail(Def, SemVarDetail{});
        {
            QueryGuard Guard(Engine, Init, {}, {});
            ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
            const auto* Input = Session.readGlobalDeclType(Def, {}, {});
            ASSERT_NE(Input, nullptr);
            ASSERT_EQ(Input->TypeSyntax, nullptr);
            auto Inferred = *Input;
            Inferred.Type = Session.typeTable().builtinBool();
            Session.storeVarDetail(Def, Inferred);
            ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
        }
        EXPECT_TRUE(Engine.dependenciesComplete(Init));
        EXPECT_TRUE(std::ranges::contains(Engine.dependenciesOf(Init), Decl, &QueryEdge::Callee));
        EXPECT_TRUE(Session.findVarDetail(Def)->Type.valid());
        Engine.invalidateSubgraph(Init);
        ASSERT_NE(Session.findVarDetail(Def), nullptr);
        EXPECT_FALSE(Session.findVarDetail(Def)->Type.valid());
    }

    // Variable details prefer the active write, then visible producers in lookup order, then the committed value.
    TEST(SemaSkeletonTest, VariableDetailVisibilityAcrossNestedQueries)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto& Engine = Session.queryEngine();
        const hir::DefId Def{0U, 15U};
        const auto Original = Session.typeTable().builtinBool();
        const auto Declared = Session.typeTable().builtinChar();
        const auto Initialized = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
        const auto ReadType = [&]()
        {
            const auto* Detail = Session.findVarDetail(Def);
            return Detail ? Detail->Type : hir::TypeId{};
        };
        Session.storeVarDetail(Def, SemVarDetail{.Type = Original});
        QueryGuard Declaration(Engine, QueryKey::makeDecl(QueryKind::GlobalDeclType, Def), {}, {});
        ASSERT_EQ(Declaration.enterResult(), QueryEnterResult::Entered);
        EXPECT_EQ(ReadType(), Original);
        Session.storeVarDetail(Def, SemVarDetail{.Type = Declared});

        QueryGuard Initializer(Engine, QueryKey::makeDecl(QueryKind::GlobalInitValue, Def), {}, {});
        ASSERT_EQ(Initializer.enterResult(), QueryEnterResult::Entered);
        EXPECT_EQ(ReadType(), Declared);
        Session.storeVarDetail(Def, SemVarDetail{.Type = Initialized});
        EXPECT_EQ(ReadType(), Initialized);

        // Neither enclosing query is the active reader. The declaration precedes the initializer in findVarDetail.
        QueryGuard Reader(Engine, QueryKey::makeDecl(QueryKind::ComptimeConstEval, Def), {}, {});
        ASSERT_EQ(Reader.enterResult(), QueryEnterResult::Entered);
        EXPECT_EQ(ReadType(), Declared);
        EXPECT_EQ(Reader.finish(QueryOutcome::PendingExpansion), QueryStatus::NotStarted);
        EXPECT_EQ(ReadType(), Initialized);
        EXPECT_EQ(Initializer.finish(QueryOutcome::Success), QueryStatus::Completed);
        EXPECT_EQ(ReadType(), Declared);
        EXPECT_EQ(Declaration.finish(QueryOutcome::PendingExpansion), QueryStatus::NotStarted);
        EXPECT_EQ(ReadType(), Initialized);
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
        const QueryKey KeyOwner = QueryKey::makeBody({hir::DefId{0U, 20U}});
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

        // RAII AttemptScopeGuard rolls back buffered diagnostics automatically on scope exit.
        AttemptDiagnostics Segment;
        {
            AttemptScopeGuard Guard(Emitter, Segment);
            Emitter.reportError<core::DiagnosticKind::SemaUndefinedSymbol>({}, {}, "transient");
            Emitter.reportWarning<core::DiagnosticKind::SemaWarnUnusedVariable>({}, {}, "unused");
            EXPECT_EQ(Emitter.hardErrorCount(), 1U);
            EXPECT_EQ(Emitter.deniedWarningCount(), 1U);
        }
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
            ASSERT_EQ(QueryEngineTestAccess::leaveOpenForShutdown(LocalSession.queryEngine(), PendingKey), QueryEnterResult::Entered);
            const hir::ConstValId Val = LocalSession.constValPool().intern(ComptimeValue::makeBool(LocalSession.typeTable().builtinBool(), true));
            LocalSession.registerComptimeConstVal(PendingDef, nullptr, Val);
            // Exiting scope destroys LocalSession with PendingKey still active on ActiveStack.
        }
    }

    namespace
    {
        class EmptyTestModule : public ModuleInterface
        {
            public:
                explicit EmptyTestModule(ModuleId Id)
                    : Id(Id)
                {
                }

                ModuleId moduleId() const noexcept override
                {
                    return Id;
                }

                bool isConcreteModule() const noexcept override
                {
                    return true;
                }

                bool isDirectoryModule() const noexcept override
                {
                    return false;
                }

                std::expected<std::vector<hir::DefId>, ModuleLoadError> lookupExportedDecls(core::Name) override
                {
                    return std::vector<hir::DefId>{};
                }

                std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError> globalAllocator() override
                {
                    return std::nullopt;
                }

                std::expected<std::vector<hir::HirInitHookEntry>, ModuleLoadError> startupInitHooks() override
                {
                    return std::vector<hir::HirInitHookEntry>{};
                }

                std::expected<ModuleRootLookupResult, ModuleLoadError> lookupInModuleRootScope(core::Name, ModuleRootLookupMode) override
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

                std::expected<std::vector<ModuleImportEdgeSummary>, ModuleLoadError> moduleImportEdges() override
                {
                    return std::vector<ModuleImportEdgeSummary>{};
                }

                std::expected<const SemDeclHeader*, ModuleLoadError> loadDeclHeader(hir::DefId) override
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

            private:
                ModuleId Id;
        };
    } // namespace

    // Verify getSourceModule returns nullptr for custom non-source ModuleInterface providers and invalidateGlobalDeclType preserves Phase 1 AST fields.
    TEST(SemaSkeletonTest, CustomModuleProviderAndGlobalDeclTypeInvalidation)
    {
        class StubInMemoryModule final : public EmptyTestModule
        {
            public:
                using EmptyTestModule::EmptyTestModule;

                std::string_view packageName() const noexcept override
                {
                    return "mem";
                }

                std::string_view canonicalPath() const noexcept override
                {
                    return "mem.stub";
                }

                bool isLoadedFromMetadata() const noexcept override
                {
                    return false;
                }

                std::expected<const SemFunctionDetail*, ModuleLoadError> loadFunctionDetail(hir::DefId, const hir::MonomorphKey*) override
                {
                    return &CachedFn;
                }

                std::expected<const SemVarDetail*, ModuleLoadError> loadVarDetail(hir::DefId, const hir::MonomorphKey*) override
                {
                    return &CachedVar;
                }

            private:
                SemFunctionDetail CachedFn;
                SemVarDetail CachedVar;
        };

        SemaTestHarness Harness;
        // Mismatched ModuleId on external provider must be rejected before registration.
        const auto Mismatched = Harness.Session->attachMetadataModule(std::make_unique<StubInMemoryModule>(ModuleId{99U}));
        EXPECT_FALSE(Mismatched.has_value());

        const auto Attached = Harness.Session->attachMetadataModule(std::make_unique<StubInMemoryModule>(ModuleId{0U}));
        ASSERT_TRUE(Attached.has_value());
        EXPECT_NE(Harness.Session->getModule(*Attached), nullptr);
        EXPECT_EQ(Harness.Session->getSourceModule(*Attached), nullptr);
        EXPECT_EQ(Harness.Session->findModuleByPath("mem.stub"), *Attached);
        // Non-metadata in-memory ModuleInterface providers must still serve lazy getFunctionDetail / getVarDetail lookups.
        const auto LoadedFn = Harness.Session->getFunctionDetail(hir::DefId{Attached->Index, 0U});
        ASSERT_TRUE(LoadedFn.has_value());
        EXPECT_NE(*LoadedFn, nullptr);
        const auto LoadedVar = Harness.Session->getVarDetail(hir::DefId{Attached->Index, 1U});
        ASSERT_TRUE(LoadedVar.has_value());
        EXPECT_NE(*LoadedVar, nullptr);

        const auto SrcMod = Harness.addSourceModule("app", "const G: i32 = 7;\nfunc main() -> i32 { return G; }\n");
        ASSERT_TRUE(SrcMod.has_value());
        ASSERT_TRUE(Harness.compile().Succeeded);
        auto Headers = Harness.Session->declHeadersInModule(*SrcMod);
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
        EXPECT_EQ(After->Mutability, frontend::ast::MutabilityKind::Const);
        EXPECT_TRUE(After->HasInitializer);
    }

    // Verify full-table candidate rollback isolation (FunctionDetails, TypeAliasDetails, Arena-copied TypeLayout with Fields) and stripped dangling edges on rolled-back subqueries.
    TEST(SemaSkeletonTest, CandidateRollbackIsolatesAllDetailsAndStripsRolledBackEdges)
    {
        SemaTestHarness Harness;
        SemaSession& Session = *Harness.Session;
        QueryEngine& Engine = Session.queryEngine();
        SemaDiagEmitter& Emitter = Session.diagEmitter();

        const hir::DefId FnDef{0U, 30U};
        const hir::DefId AliasDef{0U, 31U};
        const hir::TypeId Int32Ty = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
        const hir::TypeId NominalTy = Session.typeTable().internNominal(hir::DefId{0U, 32U}, hir::TypeFlags::None);
        const hir::TypeLayout* LayoutPtr = nullptr;

        {
            CandidateDiagnostics Cand;
            {
                CandidateEffectScope Scope(Emitter, Cand);
                {
                    QueryGuard SigGuard(Engine, QueryKey::makeDecl(QueryKind::DeclSignature, FnDef), {}, {});
                    ASSERT_EQ(SigGuard.enterResult(), QueryEnterResult::Entered);
                    SemFunctionDetail Detail;
                    Detail.HasBody = true;
                    Detail.Signature.CanonicalSig.ReturnType = Int32Ty;
                    Session.storeFunctionDetail(FnDef, std::move(Detail));
                    EXPECT_EQ(SigGuard.finish(QueryOutcome::Success), QueryStatus::Completed);
                }
                {
                    QueryGuard AliasGuard(Engine, QueryKey::makeDecl(QueryKind::TypeAliasExpand, AliasDef), {}, {});
                    ASSERT_EQ(AliasGuard.enterResult(), QueryEnterResult::Entered);
                    SemTypeAliasDetail AliasDetail;
                    AliasDetail.ResolvedTargetType = Int32Ty;
                    Session.storeTypeAliasDetail(AliasDef, AliasDetail);
                    EXPECT_EQ(AliasGuard.finish(QueryOutcome::Success), QueryStatus::Completed);
                }
                {
                    QueryGuard LayoutGuard(Engine, QueryKey::makeType(QueryKind::TypeLayoutCompute, NominalTy), {}, {});
                    ASSERT_EQ(LayoutGuard.enterResult(), QueryEnterResult::Entered);
                    std::vector<hir::FieldLayout> TempFields;
                    hir::FieldLayout Field;
                    Field.ByteOffset = 0U;
                    Field.FieldType = Int32Ty;
                    TempFields.push_back(Field);
                    hir::TypeLayout Layout;
                    Layout.Type = NominalTy;
                    Layout.ByteSize = 4U;
                    Layout.ByteAlign = 4U;
                    Layout.RequiredAlign = 1U;
                    Layout.Fields = TempFields;
                    Session.storeComputedLayout(Layout);
                    EXPECT_EQ(LayoutGuard.finish(QueryOutcome::Success), QueryStatus::Completed);
                    LayoutPtr = Session.findComputedLayout(NominalTy);
                }
                ASSERT_NE(Session.findFunctionDetail(FnDef), nullptr);
                ASSERT_NE(Session.findTypeAliasDetail(AliasDef), nullptr);
                ASSERT_NE(LayoutPtr, nullptr);
                ASSERT_EQ(LayoutPtr->Fields.size(), 1U);
                EXPECT_EQ(LayoutPtr->Fields[0].FieldType, Int32Ty);
            }
            Engine.finishCandidateEffects(Cand, false);
        }

        // Rejected candidate leaves global session caches completely clean, and the Arena-copied layout stays readable without UAF.
        EXPECT_EQ(Session.findFunctionDetail(FnDef), nullptr);
        EXPECT_EQ(Session.findTypeAliasDetail(AliasDef), nullptr);
        EXPECT_EQ(Session.findComputedLayout(NominalTy), nullptr);
        ASSERT_NE(LayoutPtr, nullptr);
        EXPECT_EQ(LayoutPtr->ByteSize, 4U);
        ASSERT_EQ(LayoutPtr->Fields.size(), 1U);
        EXPECT_EQ(LayoutPtr->Fields[0].FieldType, Int32Ty);

        // Rolled-back PendingExpansion subquery must not leave a dangling edge on its caller.
        const QueryKey CallerKey = QueryKey::makeBody({hir::DefId{0U, 40U}});
        const QueryKey PendingKey = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 41U});
        {
            QueryGuard CallerGuard(Engine, CallerKey, {}, {});
            ASSERT_EQ(CallerGuard.enterResult(), QueryEnterResult::Entered);
            {
                QueryGuard PendingGuard(Engine, PendingKey, {}, {});
                ASSERT_EQ(PendingGuard.enterResult(), QueryEnterResult::Entered);
                EXPECT_EQ(PendingGuard.finish(QueryOutcome::PendingExpansion), QueryStatus::NotStarted);
            }
            EXPECT_EQ(CallerGuard.finish(QueryOutcome::Success), QueryStatus::Completed);
        }
        bool FoundPendingEdge = false;
        for (const QueryEdge& Edge : Engine.dependenciesOf(CallerKey))
        {
            if (Edge.Callee == PendingKey)
            {
                FoundPendingEdge = true;
            }
        }
        EXPECT_FALSE(FoundPendingEdge);
    }

    // Verify std.builtin root scope matches ordinary modules (Prelude parent and OwnerDecl), real-source global init cycles report INK-S0151, and InstantiatedAttr cache hits honor InstanceKey.
    TEST(SemaSkeletonTest, BuiltinRootScopeGlobalInitCycleAndInstantiatedAttrCacheHit)
    {
        // 1. std.builtin root scope structure matches regular modules.
        {
            SemaTestHarness Harness;
            const auto BuiltinMod = Harness.Session->registerSourceModule("std", "std.builtin", "", false, {}, nullptr);
            ASSERT_TRUE(BuiltinMod.has_value());
            DeclExpander::registerBuiltinAttributes(*Harness.Session, *BuiltinMod);
            const SourceModuleProvider* SrcMod = Harness.Session->getSourceModule(*BuiltinMod);
            ASSERT_NE(SrcMod, nullptr);
            ASSERT_TRUE(SrcMod->rootScope().valid());
            const LexicalScopeNode& RootNode = Harness.Session->nameResolver().scope(SrcMod->rootScope());
            EXPECT_EQ(RootNode.Kind, ScopeKind::ModuleRoot);
            EXPECT_EQ(RootNode.OwnerDecl, SrcMod->moduleDef());
            ASSERT_TRUE(RootNode.Parent.valid());
            EXPECT_EQ(Harness.Session->nameResolver().scope(RootNode.Parent).Kind, ScopeKind::Prelude);
        }

        // 2. Runtime globals run through QueryKind::GlobalInitValue (caching static materialization without emitting a dynamic body, and reporting INK-S0151 on re-entrant init cycles).
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("app", "const G: i32 = 42;\nfunc main() -> i32 { return G; }\n");
            ASSERT_TRUE(Mod.has_value());
            const SemaCompileOutput Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            hir::DefId GlobalDef;
            for (const SemDeclHeader& Header : Harness.Session->declHeadersInModule(*Mod))
            {
                if (Header.Kind == SemDeclKind::GlobalVar)
                {
                    GlobalDef = Header.Def;
                    break;
                }
            }
            ASSERT_TRUE(GlobalDef.valid());
            const QueryKey InitKey = QueryKey::makeDecl(QueryKind::GlobalInitValue, GlobalDef);
            EXPECT_EQ(Harness.Session->queryEngine().statusOf(InitKey), QueryStatus::Completed);
            EXPECT_TRUE(Harness.Session->findMaterializedGlobalInit(GlobalDef, nullptr).has_value());
            EXPECT_EQ(Harness.Session->findLoweredBody(BodyLookupKey{GlobalDef, nullptr, 0U, hir::SynthLifecycleTag::DynamicGlobalInit}), nullptr);

            // Invalidate and re-enter GlobalInitValue to confirm cycle detection reports INK-S0151.
            Harness.Session->queryEngine().invalidateSubgraph(InitKey);
            {
                QueryGuard Outer(Harness.Session->queryEngine(), InitKey, {}, {});
                ASSERT_EQ(Outer.enterResult(), QueryEnterResult::Entered);
                QueryGuard Inner(Harness.Session->queryEngine(), InitKey, {}, {});
                EXPECT_EQ(Inner.enterResult(), QueryEnterResult::CycleDetected);
                EXPECT_EQ(Outer.finish(QueryOutcome::Failure), QueryStatus::Failed);
            }
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaGlobalInitCycle)) << Harness.dumpDiagnostics();
        }

        // 3. BuiltinAttrDecoder cache hit with InstanceKey returns instantiated summary rather than template Header->DecodedAttrs.
        {
            SemaTestHarness Harness;
            SemaSession& Session = *Harness.Session;
            const auto Mod = Harness.addSourceModule("app", "func f() -> void {}\n");
            ASSERT_TRUE(Mod.has_value());
            SemDeclHeader Header;
            Header.Kind = SemDeclKind::Function;
            Header.Name = core::NamePool::instance().intern("tmpl");
            Header.IsTemplate = true;
            const hir::DefId TmplDef = Session.allocateDefId(*Mod, std::move(Header));

            hir::MonomorphKey RawKey;
            RawKey.TemplateDef = TmplDef;
            const hir::MonomorphKey* InstKey = Session.internMonomorphKey(RawKey);

            AppliedAttribute ColdAttr;
            ColdAttr.BuiltinKind = BuiltinAttrKind::Cold;
            ColdAttr.IsEvaluated = true;
            const std::array<AppliedAttribute, 1> InstAttrs = {ColdAttr};

            BuiltinAttrDecoder Decoder(Session);
            const auto* First = Decoder.decodePreSignatureForDecl(TmplDef, InstKey, InstAttrs);
            ASSERT_NE(First, nullptr);
            EXPECT_TRUE(First->IsCold);
            EXPECT_EQ(Session.findLoadedDeclHeader(TmplDef)->DecodedAttrs, nullptr);
            ASSERT_NE(Session.findInstantiatedAttrs(TmplDef, InstKey), nullptr);
            EXPECT_EQ(Session.findInstantiatedAttrs(TmplDef, InstKey)->DecodedAttrs, First);
            EXPECT_EQ(Decoder.decodePreSignatureForDecl(TmplDef, InstKey, {}), First);
        }
    }

    // Verify unknown CLI lint overrides warn with INK-S9014, HygieneTable records the last expansion mark, TypeKeyEncoder rejects wide integer payloads, and SymbolMangler rejects empty global names.
    TEST(SemaSkeletonTest, UnknownCliLintHygieneLastMarkWideIntKeyAndEmptyGlobalGuard)
    {
        // 1. Unknown CLI lint override emits SemaWarnUnknownLint (INK-S9014).
        {
            SemaSessionOptions Opts;
            Opts.LintOverrides.push_back(core::LintOverrideEntry{"nonexistent_cli_lint_name", core::LintOverrideLevel::Allow});
            SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWarnUnknownLint)) << Harness.dumpDiagnostics();
        }

        // 2. HygieneTable records the LAST expansion mark when multiple expansion marks are stacked.
        {
            SemaTestHarness Harness;
            auto& Hygiene = Harness.Session->hygieneTable();
            const std::array<HygieneMark, 2> Marks = {
                HygieneMark{true, 10U},
                HygieneMark{true, 20U},
            };
            const HygieneId Id = Hygiene.intern(ModuleId{0U}, Marks, false);
            EXPECT_EQ(Hygiene.get(Id).LastExpansionMark, 20U);
        }

        // 3. TypeKeyEncoder rejects mismatched/wide (>64-bit) IntegerBits payload instead of silently truncating.
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("m", "");
            ASSERT_TRUE(Mod);
            auto& Types = Harness.Session->typeTable();
            const auto WideBits = core::IntegerBits::fromUnsigned(128U, 1ULL);
            ASSERT_TRUE(WideBits.has_value());
            const hir::TypeId U64 = Types.builtinInt(64U, hir::Signedness::Unsigned);
            const hir::ConstValId WideVal = Harness.Session->constValPool().intern(ComptimeValue::makeUnsignedInt(U64, *WideBits));
            SemDeclHeader Header;
            Header.Name = core::NamePool::instance().intern("WideBox");
            Header.Kind = SemDeclKind::Struct;
            Header.Origin.KeywordOriginModule = *Mod;
            Header.Origin.KeywordTokenOrdinal = 1U;
            const hir::DefId Def = Harness.Session->allocateDefId(*Mod, Header);
            std::array<hir::GenericArg, 1> Args{hir::GenericArg::makeValue(U64, WideVal)};
            hir::MonomorphKey Key;
            Key.TemplateDef = Def;
            Key.CanonicalArgs = Args;
            TypeKeyEncoder Encoder(*Harness.Session);
            EXPECT_TRUE(Encoder.encodeInstanceKey(&Key).empty());
        }

        // 4. SymbolMangler::mangleGlobalVarSymbol returns empty string for an empty external name instead of platform prefix "_".
        {
            SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86, target::TargetOS::Windows, "msvc"));
            const auto Mod = Harness.addSourceModule("m", "");
            ASSERT_TRUE(Mod);
            DeclAttrSummary Attrs;
            Attrs.IsLinkImport = true;
            SemDeclHeader Header;
            Header.Kind = SemDeclKind::GlobalVar;
            Header.Name = core::NAME_None;
            Header.DecodedAttrs = &Attrs;
            const hir::DefId Def = Harness.Session->allocateDefId(*Mod, Header);
            TypeKeyEncoder Encoder(*Harness.Session);
            SymbolMangler Mangler(*Harness.Session, Encoder);
            EXPECT_TRUE(Mangler.mangleGlobalVar(Def, nullptr).empty());
        }
    }

    // Verify Phase 5 propagates ModuleLoadError without emitting spurious allocator diagnostics, and QueryEngine/FfiValidator preserve hard-error and failed-cache invariants.
    TEST(SemaSkeletonTest, Phase5LoadFailureAndQueryFailureCacheInvariants)
    {
        // 1) Phase 5 GlobalAllocatorValidator load error populates Output.LoadFailure without SemaInvalidGlobalAllocator.
        {
            class FailingAllocatorModule final : public EmptyTestModule
            {
                public:
                    using EmptyTestModule::EmptyTestModule;

                    std::string_view packageName() const noexcept override
                    {
                        return "dep";
                    }

                    std::string_view canonicalPath() const noexcept override
                    {
                        return "dep.broken";
                    }

                    bool isLoadedFromMetadata() const noexcept override
                    {
                        return true;
                    }

                    std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError> globalAllocator() override
                    {
                        return std::unexpected(ModuleLoadError{.Kind = ModuleLoadErrorKind::Io, .Message = "simulated Phase 5 read error", .ArtifactPath = "dep.inkmeta"});
                    }
            };

            SemaTestHarness Harness;
            const auto DepMod = Harness.Session->attachMetadataModule(std::make_unique<FailingAllocatorModule>(ModuleId{0U}));
            ASSERT_TRUE(DepMod.has_value());
            const auto SrcMod = Harness.addSourceModule("app", "public func main() -> i32 { return 0; }\n");
            ASSERT_TRUE(SrcMod.has_value());
            const SemaCompileOutput Out = Harness.compile();
            EXPECT_FALSE(Out.Succeeded);
            ASSERT_TRUE(Out.LoadFailure.has_value());
            EXPECT_EQ(Out.LoadFailure->Kind, ModuleLoadErrorKind::Io);
            EXPECT_EQ(Out.LoadFailure->ArtifactPath, "dep.inkmeta");
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaInvalidGlobalAllocator), 0U) << Harness.dumpDiagnostics();
        }

        // 2) Cycle / hard error inside CandidateEffectScope persists Failed and never duplicates cycle diagnostics; Failed with incomplete dep hits CacheHitFailed without re-running.
        {
            SemaTestHarness Harness;
            SemaSession& Session = *Harness.Session;
            QueryEngine& Engine = Session.queryEngine();
            SemaDiagEmitter& Emitter = Session.diagEmitter();

            const QueryKey CycleKey = QueryKey::makeDecl(QueryKind::TypeAliasExpand, hir::DefId{0U, 50U});
            {
                CandidateDiagnostics Cand;
                {
                    CandidateEffectScope Scope(Emitter, Cand);
                    QueryGuard Outer(Engine, CycleKey, {}, {});
                    ASSERT_EQ(Outer.enterResult(), QueryEnterResult::Entered);
                    QueryGuard Inner(Engine, CycleKey, {}, {});
                    EXPECT_EQ(Inner.enterResult(), QueryEnterResult::CycleDetected);
                    EXPECT_EQ(Outer.finish(QueryOutcome::Failure), QueryStatus::Failed);
                }
                Engine.finishCandidateEffects(Cand, false);
            }
            EXPECT_EQ(Engine.statusOf(CycleKey), QueryStatus::Failed);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeAliasCycle), 1U);
            EXPECT_EQ(QueryGuard(Engine, CycleKey, {}, {}).enterResult(), QueryEnterResult::CacheHitFailed);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaTypeAliasCycle), 1U);

            const QueryKey IncompleteFailKey = QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 51U});
            {
                QueryGuard Guard(Engine, IncompleteFailKey, {}, {});
                ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
                Engine.recordNegativeNameProbe(ModuleId{0U}, core::NamePool::instance().intern("missing_name"), {}, {});
                EXPECT_EQ(Guard.finish(QueryOutcome::Failure), QueryStatus::Failed);
            }
            EXPECT_EQ(QueryGuard(Engine, IncompleteFailKey, {}, {}).enterResult(), QueryEnterResult::CacheHitFailed);

            // 3) FfiValidator::checkFfiSafety propagates child query failure as Failed rather than caching Completed(Safe=false).
            const hir::TypeId BadNominal = Session.typeTable().internNominal(hir::DefId{0U, 52U}, hir::TypeFlags::None);
            const hir::TypeId PtrBad = Session.typeTable().internPointer(BadNominal, hir::Qualifier::Mut);
            const QueryKey ChildFfiKey = QueryKey::makeType(QueryKind::FfiSafetyCheck, BadNominal);
            {
                QueryGuard FailChild(Engine, ChildFfiKey, {}, {});
                ASSERT_EQ(FailChild.enterResult(), QueryEnterResult::Entered);
                EXPECT_EQ(FailChild.finish(QueryOutcome::Failure), QueryStatus::Failed);
            }
            FfiValidator Validator(Session);
            EXPECT_FALSE(Validator.checkFfiSafety(PtrBad, hir::AbiKind::C, false, {}, {}));
            EXPECT_EQ(Engine.statusOf(QueryKey::makeType(QueryKind::FfiSafetyCheck, PtrBad)), QueryStatus::Failed);
        }
    }
} // namespace ink::sema::test
