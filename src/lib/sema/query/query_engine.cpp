#include "ink/core/support/hash.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/query/query_engine.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <algorithm>
#include <functional>
#include <queue>
#include <ranges>
#include <string>
#include <unordered_set>

namespace ink::sema
{
    namespace
    {
        void mergeReads(CandidateReadSet& Destination, const CandidateReadSet& Source, const std::unordered_set<QueryKey, QueryKeyHash>* ExcludedTargets = nullptr)
        {
            Destination.Complete = Destination.Complete && Source.Complete;
            for (const QueryEdge& Edge : Source.Edges)
            {
                if (ExcludedTargets != nullptr && ExcludedTargets->contains(Edge.Callee))
                {
                    continue;
                }
                Destination.Edges.push_back(Edge);
            }
            Destination.Probes.insert(Destination.Probes.end(), Source.Probes.begin(), Source.Probes.end());
            Destination.FileReads.insert(Destination.FileReads.end(), Source.FileReads.begin(), Source.FileReads.end());
        }

        std::string describeQueryKey(const SemaSession& Session, const QueryKey& Key)
        {
            const auto DeclLabel = [&Session](hir::DefId Def) -> std::string
            {
                if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def))
                {
                    const std::string_view Name = core::NamePool::instance().text(Header->Name);
                    INK_RETURN_IF(!Name.empty(), std::string(Name));
                }
                return "def(" + std::to_string(Def.ModuleIndex) + ":" + std::to_string(Def.LocalDefIndex) + ")";
            };

            using detail::QueryKeyShape;
            const auto& Descriptor = detail::queryDescriptor(Key.Kind);
            const auto Describe = [Label = Descriptor.Label](std::string_view Target)
            {
                std::string Result;
                Result.reserve(Label.size() + Target.size() + 2U);
                Result.append(Label).append("(").append(Target).append(")");
                return Result;
            };
            switch (Descriptor.Shape)
            {
            case QueryKeyShape::InstantiatedDecl:
            case QueryKeyShape::Decl:
            case QueryKeyShape::Extend:
                return Describe(DeclLabel(Key.TargetDef));
            case QueryKeyShape::Type:
            case QueryKeyShape::Protocol:
                return Describe(sema::formatTypeName(Session, Key.TargetType));
            case QueryKeyShape::Body:
                return Describe(DeclLabel(Key.Body.OwnerDef));
            case QueryKeyShape::NameProbe:
                return Describe(core::NamePool::instance().text(Key.ProbedName));
            case QueryKeyShape::Invalid:
                break;
            }
            return std::string(Descriptor.Label);
        }
    } // namespace

    QueryEngine::QueryEngine(SemaSession& Session, SemaDiagEmitter& DiagEmitter)
        : Session(Session),
          DiagEmitter(DiagEmitter)
    {
    }

    QueryEngine::~QueryEngine()
    {
        while (!ActiveStack.empty())
        {
            const QueryKey TopKey = ActiveStack.back().Key;
            static_cast<void>(finishQuery(TopKey, QueryOutcome::Failure));
        }
    }

    QueryEnterResult QueryEngine::tryBeginQuery(const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), QueryEnterResult::Cancelled);

        recordDependency(Key, TriggerSource, TriggerSpan);

        if (const auto ActiveIt = ActiveIndices.find(Key); ActiveIt != ActiveIndices.end())
        {
            const std::size_t FirstIndex = ActiveIt->second;
            for (std::size_t Index = FirstIndex; Index < ActiveStack.size(); ++Index)
            {
                ActiveStack[Index].PoisonedByCycle = true;
            }
            // The caller's active ancestors cannot change until it pops. Each start
            // index therefore identifies exactly one ordered path ending here.
            auto& Reported = ActiveStack.back().ReportedCycleStarts;
            if (!std::ranges::contains(Reported, FirstIndex))
            {
                Reported.push_back(FirstIndex);
                reportCycleFrom(FirstIndex, Key, TriggerSource, TriggerSpan);
            }
            return QueryEnterResult::CycleDetected;
        }

        for (const auto* Candidate : std::views::reverse(DiagEmitter.candidateStack()))
        {
            const auto CandMapIt = TentativeResults.find(Candidate);
            if (CandMapIt == TentativeResults.end())
            {
                continue;
            }
            const auto TentIt = CandMapIt->second.find(Key);
            if (TentIt == CandMapIt->second.end())
            {
                continue;
            }
            if (!TentIt->second.Inputs.Complete)
            {
                if (Candidate == DiagEmitter.currentCandidate())
                {
                    Session.finishQueryWrites(TentIt->second.Version, false);
                    CandMapIt->second.erase(TentIt);
                }
                break;
            }
            INK_RETURN_IF(TentIt->second.State == QueryStatus::Completed, QueryEnterResult::CacheHitCompleted);
            break;
        }

        if (const auto StateIt = States.find(Key); StateIt != States.end())
        {
            INK_RETURN_IF(StateIt->second == QueryStatus::Completed && dependenciesComplete(Key), QueryEnterResult::CacheHitCompleted);
            INK_RETURN_IF(StateIt->second == QueryStatus::Failed, QueryEnterResult::CacheHitFailed);
            // Only invalidate global caches outside speculative candidate probes.
            if (DiagEmitter.currentCandidate() == nullptr)
            {
                invalidateSubgraph(Key);
            }
        }

        ActiveFrame Frame;
        Frame.Key = Key;
        Frame.TriggerSource = TriggerSource;
        Frame.TriggerSpan = TriggerSpan;
        Frame.HardErrorCountAtEntry = DiagEmitter.hardErrorCount();
        Frame.Candidate = DiagEmitter.currentCandidate();
        Frame.Pending.Version = NextVersion++;
        Frame.Pending.State = QueryStatus::InProgress;
        Frame.Pending.Inputs.Consumer = Key;
        if (auto* CallerReads = currentReads(); CallerReads != nullptr && !CallerReads->Edges.empty() && CallerReads->Edges.back().Callee == Key)
        {
            CallerReads->Edges.back().Version = Frame.Pending.Version;
        }

        const std::size_t Index = ActiveStack.size();
        ActiveStack.push_back(std::move(Frame));
        ActiveIndices[Key] = Index;
        return QueryEnterResult::Entered;
    }

    QueryStatus QueryEngine::finishQuery(const QueryKey& Key, QueryOutcome Outcome)
    {
        INK_CHECK(!ActiveStack.empty());
        ActiveFrame Frame = std::move(ActiveStack.back());
        INK_CHECK(Frame.Key == Key);
        ActiveStack.pop_back();
        ActiveIndices.erase(Key);

        if (Session.options().Cancel.isCancelled())
        {
            Session.finishQueryWrites(Frame.Pending.Version, false);
            erasePendingEdge(currentReads(), Key);
            return QueryStatus::NotStarted;
        }

        if (!Frame.Pending.Inputs.Complete)
        {
            if (auto* Caller = currentReads())
            {
                Caller->Complete = false;
            }
        }
        const bool HardErrorOccurred = Frame.PoisonedByCycle || (DiagEmitter.hardErrorCount() > Frame.HardErrorCountAtEntry);
        if (HardErrorOccurred)
        {
            Session.finishQueryWrites(Frame.Pending.Version, false);
            if (Frame.Candidate != nullptr)
            {
                if (auto* Caller = currentReads())
                {
                    mergeReads(*Caller, Frame.Pending.Inputs);
                }
            }
            publishFrameEdges(Key, Frame.Pending.Inputs);
            States[Key] = QueryStatus::Failed;
            return QueryStatus::Failed;
        }

        if (Outcome == QueryOutcome::Success)
        {
            if (Frame.Candidate != nullptr)
            {
                Frame.Pending.State = QueryStatus::Completed;
                auto& Slot = TentativeResults[Frame.Candidate][Key];
                if (Slot.Version != 0U)
                {
                    Session.finishQueryWrites(Slot.Version, false);
                }
                Slot = std::move(Frame.Pending);
                return QueryStatus::Completed;
            }
            Session.finishQueryWrites(Frame.Pending.Version, true);
            publishFrameEdges(Key, Frame.Pending.Inputs);
            States[Key] = QueryStatus::Completed;
            return QueryStatus::Completed;
        }

        if (Outcome == QueryOutcome::PendingExpansion)
        {
            Session.finishQueryWrites(Frame.Pending.Version, false);
            erasePendingEdge(currentReads(), Key);
            return QueryStatus::NotStarted;
        }

        if (Outcome == QueryOutcome::SubstitutionFailure || Frame.Candidate != nullptr || DiagEmitter.inSfinaeTrap())
        {
            Session.finishQueryWrites(Frame.Pending.Version, false);
            erasePendingEdge(currentReads(), Key);
            if (auto* Caller = currentReads())
            {
                mergeReads(*Caller, Frame.Pending.Inputs);
            }
            return QueryStatus::NotStarted;
        }

        Session.finishQueryWrites(Frame.Pending.Version, false);
        publishFrameEdges(Key, Frame.Pending.Inputs);
        States[Key] = QueryStatus::Failed;
        return QueryStatus::Failed;
    }

    void QueryEngine::reportCycleFrom(std::size_t FirstIndex, const QueryKey& RepeatedKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
    {
        std::string CyclePath;
        std::vector<core::DiagnosticRelatedInformation> Notes;
        for (std::size_t Index = FirstIndex; Index < ActiveStack.size(); ++Index)
        {
            if (!CyclePath.empty())
            {
                CyclePath.append(" -> ");
            }
            const std::string Step = describeQueryKey(Session, ActiveStack[Index].Key);
            CyclePath.append(Step);
            Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::CycleEdge, ActiveStack[Index].TriggerSource, ActiveStack[Index].TriggerSpan, {core::DiagnosticArgument{core::DiagnosticArgumentName::Description, Step}}});
        }
        if (!CyclePath.empty())
        {
            CyclePath.append(" -> ");
        }
        const std::string RepeatedLabel = describeQueryKey(Session, RepeatedKey);
        CyclePath.append(RepeatedLabel);
        Notes.push_back(core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::CycleEdge, TriggerSource, TriggerSpan, {core::DiagnosticArgument{core::DiagnosticArgumentName::Description, RepeatedLabel}}});

        switch (RepeatedKey.Kind)
        {
        case QueryKind::GlobalInitValue:
            DiagEmitter.emitError<core::DiagnosticKind::SemaGlobalInitCycle>(TriggerSource, TriggerSpan, Notes, CyclePath);
            break;
        case QueryKind::ExpandDeclScope:
        case QueryKind::DeclShapeView:
        case QueryKind::AttributeDefRegister:
        case QueryKind::DecoratorDefRegister:
        case QueryKind::BuiltinAttrDecode:
            DiagEmitter.emitError<core::DiagnosticKind::SemaExpansionOrderCycle>(TriggerSource, TriggerSpan, Notes, CyclePath);
            break;
        case QueryKind::ProtocolCapability:
            DiagEmitter.emitError<core::DiagnosticKind::SemaProtocolQueryCycle>(TriggerSource, TriggerSpan, Notes, CyclePath);
            break;
        case QueryKind::TypeAliasExpand:
            DiagEmitter.emitError<core::DiagnosticKind::SemaTypeAliasCycle>(TriggerSource, TriggerSpan, Notes, CyclePath);
            break;
        case QueryKind::EnumDiscriminant:
            DiagEmitter.emitError<core::DiagnosticKind::SemaEnumDiscriminantCycle>(TriggerSource, TriggerSpan, Notes, CyclePath);
            break;
        case QueryKind::TypeLayoutCompute:
            DiagEmitter.emitError<core::DiagnosticKind::SemaRecursiveValueLayoutCycle>(TriggerSource, TriggerSpan, Notes, CyclePath);
            break;
        case QueryKind::ClassOrInterfaceHierarchy:
            {
                bool IsInterface = false;
                if (Session.typeTable().contains(RepeatedKey.TargetType))
                {
                    const hir::SemType& SemTy = Session.typeTable().get(RepeatedKey.TargetType);
                    if (SemTy.NominalDef.valid())
                    {
                        if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(SemTy.NominalDef))
                        {
                            IsInterface = Header->Kind == SemDeclKind::Interface;
                        }
                    }
                }
                if (IsInterface)
                {
                    DiagEmitter.emitError<core::DiagnosticKind::SemaInterfaceInheritanceCycle>(TriggerSource, TriggerSpan, Notes, CyclePath);
                }
                else
                {
                    DiagEmitter.emitError<core::DiagnosticKind::SemaClassInheritanceCycle>(TriggerSource, TriggerSpan, Notes, CyclePath);
                }
                break;
            }
        default:
            DiagEmitter.emitError<core::DiagnosticKind::SemaDependencyCycle>(TriggerSource, TriggerSpan, Notes, CyclePath);
            break;
        }
    }

    void QueryEngine::removeEdgesFrom(const QueryKey& Owner)
    {
        const auto Found = DependencyGraph.find(Owner);
        INK_RETURN_IF(Found == DependencyGraph.end());
        for (const QueryEdge& Edge : Found->second)
        {
            if (const auto RevIt = ReverseDependencyGraph.find(Edge.Callee); RevIt != ReverseDependencyGraph.end())
            {
                auto& Dependents = RevIt->second;
                std::erase(Dependents, Owner);
                if (Dependents.empty())
                {
                    ReverseDependencyGraph.erase(RevIt);
                }
            }
        }
        DependencyGraph.erase(Found);
    }

    void QueryEngine::publishFrameEdges(const QueryKey& Owner, const CandidateReadSet& Inputs)
    {
        removeEdgesFrom(Owner);
        std::vector<QueryEdge> PublishedEdges = Inputs.Edges;
        for (QueryEdge& Edge : PublishedEdges)
        {
            Edge.Version = 0U;
            auto& Dependents = ReverseDependencyGraph[Edge.Callee];
            // Old edges were removed above and this batch appends only Owner.
            if (Dependents.empty() || Dependents.back() != Owner)
            {
                Dependents.push_back(Owner);
            }
        }
        DependencyGraph[Owner] = std::move(PublishedEdges);
        LookupProbes[Owner] = Inputs.Probes;
        FileReads[Owner] = Inputs.FileReads;
        CompleteInputs[Owner] = Inputs.Complete;
    }

    CandidateReadSet* QueryEngine::currentReads()
    {
        const auto* Candidate = DiagEmitter.currentCandidate();
        INK_RETURN_IF(!ActiveStack.empty() && ActiveStack.back().Candidate == Candidate, &ActiveStack.back().Pending.Inputs);
        return Candidate != nullptr ? &CandidateReads[Candidate] : nullptr;
    }

    void QueryEngine::erasePendingEdge(CandidateReadSet* Reads, const QueryKey& Callee) noexcept
    {
        INK_RETURN_IF(Reads == nullptr);
        if (const auto Match = std::ranges::find_last(Reads->Edges, Callee, &QueryEdge::Callee); !Match.empty())
        {
            Reads->Edges.erase(Match.begin());
        }
    }

    const TentativeQueryResult* QueryEngine::findVisibleTentative(const QueryKey& Key, const CandidateDiagnostics* ExcludedCandidate) const noexcept
    {
        // The innermost candidate shadows outer results until it is committed or discarded.
        for (const auto* Candidate : std::views::reverse(DiagEmitter.candidateStack()))
        {
            if (Candidate == ExcludedCandidate)
            {
                continue;
            }
            const auto Results = TentativeResults.find(Candidate);
            if (Results == TentativeResults.end())
            {
                continue;
            }
            if (const auto Match = Results->second.find(Key); Match != Results->second.end())
            {
                return &Match->second;
            }
        }
        return nullptr;
    }

    bool QueryEngine::isKeyCommittedOrOuterTentative(const QueryKey& Key, const CandidateDiagnostics* ExcludedCandidate) const noexcept
    {
        return States.contains(Key) || ActiveIndices.contains(Key) || findVisibleTentative(Key, ExcludedCandidate) != nullptr;
    }

    void QueryEngine::recordDependency(const QueryKey& Target, core::SourceId UseSource, core::SourceRange UseSpan, bool Complete)
    {
        if (auto* Reads = currentReads())
        {
            if (!UseSource.valid() && !ActiveStack.empty())
            {
                UseSource = ActiveStack.back().TriggerSource;
                UseSpan = ActiveStack.back().TriggerSpan;
            }
            Reads->Complete = Reads->Complete && Complete;
            Reads->Edges.push_back(QueryEdge{Target, UseSource, UseSpan, visibleVersion(Target)});
        }
    }

    void QueryEngine::recordNegativeNameProbe(ModuleId TargetModule, core::Name Name, core::SourceId UseSource, core::SourceRange UseSpan)
    {
        QueryKey ProbeKey;
        ProbeKey.Kind = QueryKind::NegativeNameProbe;
        ProbeKey.QueryingModule = TargetModule;
        ProbeKey.ProbedName = Name;
        recordDependency(ProbeKey, UseSource, UseSpan);
    }

    void QueryEngine::recordLookupProbe(const LookupProbe& Probe)
    {
        if (auto* Reads = currentReads())
        {
            Reads->Probes.push_back(Probe);
        }
    }

    void QueryEngine::recordFileRead(FileReadRef Ref)
    {
        if (auto* Reads = currentReads())
        {
            Reads->FileReads.push_back(Ref);
        }
    }

    void QueryEngine::finishCandidateEffects(CandidateDiagnostics& Candidate, bool Selected)
    {
        if (Session.options().Cancel.isCancelled())
        {
            // A cancelled probe contributes neither a selection decision nor its inputs.
            CandidateReads.erase(&Candidate);
            finishCandidateResults(Candidate, false);
            Candidate.Warnings.clear();
            return;
        }
        finishCandidateReads(Candidate, Selected);
        finishCandidateResults(Candidate, Selected);
        if (Selected)
        {
            DiagEmitter.commitCandidateWarnings(Candidate);
        }
    }

    void QueryEngine::finishCandidateReads(const CandidateDiagnostics& Candidate, bool Selected)
    {
        auto Reads = CandidateReads.extract(&Candidate);
        auto* Dest = currentReads();
        INK_RETURN_IF(!Dest);
        if (Selected)
        {
            if (!Reads.empty())
            {
                mergeReads(*Dest, Reads.mapped());
            }
            return;
        }

        // Rejected candidates affect overload selection too. Keep transitive reads
        // but strip edges pointing to results that will be rolled back.
        std::unordered_set<QueryKey, QueryKeyHash> Discarded;
        const auto Results = TentativeResults.find(&Candidate);
        if (Results != TentativeResults.end())
        {
            Discarded.reserve(Results->second.size());
            for (const auto& Key : std::views::keys(Results->second))
            {
                Discarded.insert(Key);
            }
        }
        if (!Reads.empty())
        {
            for (const auto& Edge : Reads.mapped().Edges)
            {
                // A missing name is an invalidation key with no query result to roll back.
                if (Edge.Callee.Kind != QueryKind::NegativeNameProbe && !isKeyCommittedOrOuterTentative(Edge.Callee, &Candidate))
                {
                    Discarded.insert(Edge.Callee);
                }
            }
            mergeReads(*Dest, Reads.mapped(), &Discarded);
        }
        if (Results != TentativeResults.end())
        {
            for (const auto& Result : std::views::values(Results->second))
            {
                mergeReads(*Dest, Result.Inputs, &Discarded);
            }
        }
    }

    void QueryEngine::finishCandidateResults(const CandidateDiagnostics& Candidate, bool Selected)
    {
        auto Found = TentativeResults.extract(&Candidate);
        INK_RETURN_IF(Found.empty());
        const CandidateDiagnostics* ParentCandidate = DiagEmitter.currentCandidate();
        for (auto& [Key, Tentative] : Found.mapped())
        {
            if (Selected && Tentative.State == QueryStatus::Completed)
            {
                if (ParentCandidate != nullptr && ParentCandidate != &Candidate)
                {
                    auto& Destination = TentativeResults[ParentCandidate][Key];
                    if (Destination.Version != 0U)
                    {
                        Session.finishQueryWrites(Destination.Version, false);
                    }
                    Destination = std::move(Tentative);
                }
                else
                {
                    Session.finishQueryWrites(Tentative.Version, true);
                    publishFrameEdges(Key, Tentative.Inputs);
                    States[Key] = QueryStatus::Completed;
                }
            }
            else
            {
                Session.finishQueryWrites(Tentative.Version, false);
            }
        }
    }

    std::span<const FileReadRef> QueryEngine::fileReadsOf(const QueryKey& Key) const noexcept
    {
        const auto Found = FileReads.find(Key);
        INK_RETURN_IF(Found == FileReads.end(), {});
        return Found->second;
    }

    std::span<const LookupProbe> QueryEngine::lookupProbesOf(const QueryKey& Key) const noexcept
    {
        const auto Found = LookupProbes.find(Key);
        INK_RETURN_IF(Found == LookupProbes.end(), {});
        return Found->second;
    }

    bool QueryEngine::dependenciesComplete(const QueryKey& Key) const noexcept
    {
        const auto Found = CompleteInputs.find(Key);
        return Found != CompleteInputs.end() && Found->second;
    }

    QueryStatus QueryEngine::statusOf(const QueryKey& Key) const noexcept
    {
        INK_RETURN_IF(ActiveIndices.contains(Key), QueryStatus::InProgress);
        if (const auto* Result = findVisibleTentative(Key))
        {
            return Result->State;
        }
        const auto Found = States.find(Key);
        return Found != States.end() ? Found->second : QueryStatus::NotStarted;
    }

    bool QueryEngine::isActiveOnStack(const QueryKey& Key) const noexcept
    {
        return ActiveIndices.contains(Key);
    }

    std::size_t QueryEngine::currentWriteVersion() const noexcept
    {
        return ActiveStack.empty() ? 0U : ActiveStack.back().Pending.Version;
    }

    std::size_t QueryEngine::visibleVersion(const QueryKey& Key) const noexcept
    {
        if (const auto ActiveIt = ActiveIndices.find(Key); ActiveIt != ActiveIndices.end())
        {
            return ActiveStack[ActiveIt->second].Pending.Version;
        }
        const auto* Result = findVisibleTentative(Key);
        return Result ? Result->Version : 0U;
    }

    std::span<const QueryEdge> QueryEngine::dependenciesOf(const QueryKey& Key) const noexcept
    {
        const auto Found = DependencyGraph.find(Key);
        INK_RETURN_IF(Found == DependencyGraph.end(), {});
        return Found->second;
    }

    const std::unordered_map<QueryKey, std::vector<QueryEdge>, QueryKeyHash>& QueryEngine::allDependencies() const noexcept
    {
        return DependencyGraph;
    }

    void QueryEngine::setInstantiatorInvalidator(std::function<void(const QueryKey&)> Callback)
    {
        InstantiatorInvalidator = std::move(Callback);
    }

    void QueryEngine::invalidateSessionCacheForKey(const QueryKey& Key)
    {
        switch (Key.Kind)
        {
        case QueryKind::ExpandDeclScope:
        case QueryKind::DeclShapeView:
            Session.invalidateExpandedContainer(Key.TargetDef, Key.InstanceKey);
            break;
        case QueryKind::AttributeDefRegister:
        case QueryKind::DecoratorDefRegister:
            Session.invalidateAttributeOrDecoratorDef(Key.TargetDef);
            break;
        case QueryKind::BuiltinAttrDecode:
            Session.invalidateDecodedAttrs(InstantiatedDeclKey{Key.TargetDef, Key.InstanceKey});
            break;
        case QueryKind::GlobalDeclType:
            Session.invalidateGlobalDeclType(InstantiatedDeclKey{Key.TargetDef, Key.InstanceKey});
            break;
        case QueryKind::TypeAliasExpand:
        case QueryKind::DeclSignature:
        case QueryKind::EnumDiscriminant:
            Session.invalidateDeclDetails(InstantiatedDeclKey{Key.TargetDef, Key.InstanceKey});
            break;
        case QueryKind::NominalInfoBuild:
        case QueryKind::ClassOrInterfaceHierarchy:
        case QueryKind::TypeLayoutCompute:
            // The worklist handles these together with the HIR cascade.
            break;
        case QueryKind::FfiSafetyCheck:
            Session.invalidateFfiSafety(Key.TargetType);
            break;
        case QueryKind::ExtendValidate:
            Session.invalidateValidatedExtend(Key.TargetDef);
            break;
        case QueryKind::GlobalInitValue:
            Session.invalidateGlobalInit(Key.TargetDef, Key.InstanceKey);
            break;
        case QueryKind::ComptimeConstEval:
            Session.invalidateComptimeConstVal(Key.TargetDef, Key.InstanceKey);
            break;
        case QueryKind::CtorDelegationTarget:
            Session.invalidateCtorDelegationTarget(InstantiatedDeclKey{Key.TargetDef, Key.InstanceKey});
            break;
        case QueryKind::LowerFuncBody:
            Session.invalidateLoweredBody(Key.Body);
            break;
        case QueryKind::ProtocolCapability:
            break;
        case QueryKind::ReflectTypeInfo:
            Session.invalidateReflectTypeInfo(Key.TargetType);
            break;
        case QueryKind::NegativeNameProbe:
            break;
        }
        if (InstantiatorInvalidator)
        {
            InstantiatorInvalidator(Key);
        }
    }

    void QueryEngine::invalidateSubgraph(const QueryKey& ChangedRoot)
    {
        INK_CHECK(DiagEmitter.currentCandidate() == nullptr);
        std::queue<QueryKey> Worklist;
        std::unordered_set<QueryKey, QueryKeyHash> Visited;
        std::unordered_set<hir::TypeId> ClearedLayouts;
        std::unordered_set<hir::TypeId> ClearedHierarchies;
        const auto Enqueue = [&](const QueryKey& Key)
        {
            if (Visited.insert(Key).second)
            {
                Worklist.push(Key);
            }
        };
        Enqueue(ChangedRoot);

        while (!Worklist.empty())
        {
            const QueryKey Current = Worklist.front();
            Worklist.pop();

            // Detach all readers together so their later removal cannot rescan this bucket.
            if (auto Readers = ReverseDependencyGraph.extract(Current); !Readers.empty())
            {
                for (const QueryKey& Dependent : Readers.mapped())
                {
                    Enqueue(Dependent);
                }
            }

            // HIR also tracks dependencies for fixed layouts with no query edges.
            // Enqueue their keys once, without replaying the same HIR traversal.
            if (Current.Kind == QueryKind::TypeLayoutCompute && !ClearedLayouts.contains(Current.TargetType))
            {
                for (const auto Type : Session.invalidateLayout(Current.TargetType))
                {
                    ClearedLayouts.insert(Type);
                    Enqueue(QueryKey::makeType(QueryKind::TypeLayoutCompute, Type));
                }
            }
            if ((Current.Kind == QueryKind::NominalInfoBuild || Current.Kind == QueryKind::ClassOrInterfaceHierarchy) && !ClearedHierarchies.contains(Current.TargetType))
            {
                for (const auto Type : Session.invalidateHierarchy(Current.TargetType))
                {
                    ClearedHierarchies.insert(Type);
                    ClearedLayouts.insert(Type);
                    Enqueue(QueryKey::makeType(QueryKind::NominalInfoBuild, Type));
                    Enqueue(QueryKey::makeType(QueryKind::ClassOrInterfaceHierarchy, Type));
                    Enqueue(QueryKey::makeType(QueryKind::TypeLayoutCompute, Type));
                }
            }

            removeEdgesFrom(Current);
            States.erase(Current);
            LookupProbes.erase(Current);
            FileReads.erase(Current);
            CompleteInputs.erase(Current);
            for (auto& TentMap : std::views::values(TentativeResults))
            {
                if (const auto TentIt = TentMap.find(Current); TentIt != TentMap.end())
                {
                    Session.finishQueryWrites(TentIt->second.Version, false);
                    TentMap.erase(TentIt);
                }
            }
            invalidateSessionCacheForKey(Current);
        }
    }

    QueryGuard::QueryGuard(QueryEngine& Engine, const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan)
        : Engine(Engine),
          Key(Key),
          Result(Engine.tryBeginQuery(Key, TriggerSource, TriggerSpan)),
          Finished(Result != QueryEnterResult::Entered)
    {
    }

    QueryGuard::~QueryGuard() noexcept
    {
        if (!Finished)
        {
            static_cast<void>(Engine.finishQuery(Key, QueryOutcome::Failure));
        }
    }

    QueryEnterResult QueryGuard::enterResult() const noexcept
    {
        return Result;
    }

    QueryStatus QueryGuard::finish(QueryOutcome Outcome)
    {
        INK_CHECK(!Finished);
        Finished = true;
        return Engine.finishQuery(Key, Outcome);
    }
} // namespace ink::sema
