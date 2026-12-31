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
#include <unordered_map>
#include <unordered_set>
#include <utility>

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

    QueryEnterResult QueryEngine::tryBeginQuery(const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan, const QueryKey* QualificationReader)
    {
        INK_RETURN_IF(Session.options().Cancel.isCancelled(), QueryEnterResult::Cancelled);

        // Revalidate a completed top-level request, including dependencies retained
        // from discarded candidates. Never mutate committed state during a probe.
        if (!FileReads.empty() && ActiveStack.empty() && DiagEmitter.currentCandidate() == nullptr && States.contains(Key))
        {
            std::vector<QueryKey> Pending = {Key};
            std::unordered_set<QueryKey, QueryKeyHash> Visited;
            std::vector<FileReadRef> Changed;
            while (!Pending.empty())
            {
                const auto Current = Pending.back();
                Pending.pop_back();
                if (!Visited.insert(Current).second)
                {
                    continue;
                }
                for (const auto Read : fileReadsOf(Current))
                {
                    if (!fileReadUnchanged(Read))
                    {
                        Changed.push_back(Read);
                    }
                }
                if (const auto Edges = DependencyGraph.find(Current); Edges != DependencyGraph.end())
                {
                    for (const auto& Edge : Edges->second)
                    {
                        Pending.push_back(Edge.Callee);
                    }
                }
            }
            if (!Changed.empty())
            {
                invalidateQueriesReadingFiles(Changed);
            }
        }

        CandidateReadSet* CallerReads = currentReads();
        if (QualificationReader)
        {
            const auto Reader = ActiveIndices.find(*QualificationReader);
            INK_CHECK(Reader != ActiveIndices.end() && ActiveStack[Reader->second].Candidate == DiagEmitter.currentCandidate());
            CallerReads = &ActiveStack[Reader->second].Pending.Inputs;
            CallerReads->Edges.push_back(QueryEdge{Key, TriggerSource, TriggerSpan, visibleVersion(Key)});
        }
        else
        {
            recordDependency(Key, TriggerSource, TriggerSpan);
        }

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
            if (TentIt->second.State == QueryStatus::Completed)
            {
                if (!ActiveStack.empty())
                {
                    ActiveStack.back().ReadTentativeState = true;
                }
                if (CallerReads != nullptr && !CallerReads->Edges.empty() && CallerReads->Edges.back().Callee == Key)
                {
                    CallerReads->Edges.back().Version = TentIt->second.Version;
                }
                return QueryEnterResult::CacheHitCompleted;
            }
            break;
        }

        if (const auto StateIt = States.find(Key); StateIt != States.end())
        {
            const bool PayloadAvailable = (Key.Kind != QueryKind::ProtocolCapability || Session.findProtocolCapability(Key).has_value()) && (Key.Kind != QueryKind::NominalInfoBuild || Session.layoutTable().findNominalInfo(Key.TargetType) != nullptr);
            INK_RETURN_IF(StateIt->second == QueryStatus::Completed && localInputsComplete(Key) && PayloadAvailable, QueryEnterResult::CacheHitCompleted);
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
        Frame.WarningCountAtEntry = Frame.Candidate != nullptr ? Frame.Candidate->Warnings.size() : 0U;
        Frame.Pending.Version = NextVersion++;
        Frame.Pending.State = QueryStatus::InProgress;
        Frame.Pending.Inputs.Consumer = Key;
        if (CallerReads != nullptr && !CallerReads->Edges.empty() && CallerReads->Edges.back().Callee == Key)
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

        if (Outcome == QueryOutcome::Success || Outcome == QueryOutcome::SuccessShareable)
        {
            const bool HasPrivateWarnings = Frame.Candidate != nullptr && Frame.Candidate->Warnings.size() > Frame.WarningCountAtEntry;
            const bool ShareGlobally = Outcome == QueryOutcome::SuccessShareable && !HasPrivateWarnings && !Frame.ReadTentativeState && Frame.Pending.Inputs.Complete;
            if (Frame.Candidate != nullptr && !ShareGlobally)
            {
                Frame.Pending.State = QueryStatus::Completed;
                auto& Slot = TentativeResults[Frame.Candidate][Key];
                if (Slot.Version != 0U)
                {
                    Session.finishQueryWrites(Slot.Version, false);
                }
                Slot = std::move(Frame.Pending);
                if (!ActiveStack.empty())
                {
                    ActiveStack.back().ReadTentativeState = true;
                }
                return QueryStatus::Completed;
            }
            Session.finishQueryWrites(Frame.Pending.Version, true);
            publishFrameEdges(Key, Frame.Pending.Inputs);
            States[Key] = QueryStatus::Completed;
            return QueryStatus::Completed;
        }

        if (Outcome == QueryOutcome::PendingExpansion || (!HardErrorOccurred && hasPendingExpansionWait() && (Outcome == QueryOutcome::Failure || Outcome == QueryOutcome::SubstitutionFailure)))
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
        if (Inputs.FileReads.empty())
        {
            FileReads.erase(Owner);
        }
        else
        {
            FileReads[Owner] = Inputs.FileReads;
        }
        CompleteInputs[Owner] = Inputs.Complete;
        if (!SpeculativeTrialLogs.empty())
        {
            SpeculativeTrialLogs.back()->push_back(Owner);
        }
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

    void QueryEngine::recordLookupProbe(LookupProbe Probe)
    {
        if (auto* Reads = currentReads())
        {
            Reads->Probes.push_back(std::move(Probe));
        }
    }

    void QueryEngine::sealLookupProbes(const std::function<std::optional<std::uint64_t>(std::span<const LookupDeclaration>)>& Digest)
    {
        for (auto& [Owner, Probes] : LookupProbes)
        {
            for (auto& Probe : Probes)
            {
                if (Probe.PendingDeclarations.empty())
                {
                    continue;
                }
                const auto Declarations = std::exchange(Probe.PendingDeclarations, {});
                const auto Hash = Digest(Declarations);
                if (Hash)
                {
                    Probe.ResultHash = *Hash;
                }
                else
                {
                    CompleteInputs[Owner] = false;
                }
            }
        }
    }

    void QueryEngine::recordFileRead(FileReadRef Ref)
    {
        if (auto* Reads = currentReads())
        {
            Reads->FileReads.push_back(Ref);
        }
    }

    bool QueryEngine::candidateNeedsRetry(const CandidateDiagnostics& Candidate) const noexcept
    {
        return InvalidatedCandidates.contains(&Candidate);
    }

    void QueryEngine::discardCandidateEffects(CandidateDiagnostics& Candidate)
    {
        InvalidatedCandidates.erase(&Candidate);
        CandidateReads.erase(&Candidate);
        finishCandidateResults(Candidate, false);
        if (CandidateTasksHandler)
        {
            CandidateTasksHandler(&Candidate, false);
        }
        Candidate.Warnings.clear();
        Candidate.Failures.clear();
    }

    bool QueryEngine::finishCandidateEffects(CandidateDiagnostics& Candidate, bool Selected)
    {
        if (Session.options().Cancel.isCancelled() || candidateNeedsRetry(Candidate))
        {
            discardCandidateEffects(Candidate);
            return false;
        }
        finishCandidateReads(Candidate, Selected);
        finishCandidateResults(Candidate, Selected);
        if (CandidateTasksHandler)
        {
            CandidateTasksHandler(&Candidate, Selected);
        }
        if (Selected)
        {
            DiagEmitter.commitCandidateWarnings(Candidate);
        }
        return true;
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

    bool QueryEngine::localInputsComplete(const QueryKey& Key) const noexcept
    {
        const auto Found = CompleteInputs.find(Key);
        return Found != CompleteInputs.end() && Found->second;
    }

    bool QueryEngine::dependenciesComplete(const QueryKey& Key) const noexcept
    {
        // Same-session cache hits can use the observed DefIds before sealing.
        // Revalidation across sessions requires every probe to have a stable digest.
        INK_RETURN_IF(!localInputsComplete(Key), false);
        for (const auto& Probe : lookupProbesOf(Key))
        {
            INK_RETURN_IF(!Probe.PendingDeclarations.empty(), false);
        }
        return true;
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
        Session.driverCallbacks().InstantiatorInvalidator = std::move(Callback);
    }

    void QueryEngine::setCandidateTasksHandler(std::function<void(const CandidateDiagnostics*, bool)> Callback)
    {
        CandidateTasksHandler = std::move(Callback);
    }

    void QueryEngine::invalidateSessionCacheForKey(const QueryKey& Key)
    {
        const ModuleId TargetMod{Key.TargetDef.ModuleIndex};
        const bool IsImmutableMetadataDecl = Key.TargetDef.valid() && Key.InstanceKey == nullptr && Session.getModule(TargetMod) != nullptr && Session.getSourceModule(TargetMod) == nullptr;
        switch (Key.Kind)
        {
        case QueryKind::ExpandDeclScope:
        case QueryKind::DeclShapeView:
            if (!IsImmutableMetadataDecl)
            {
                Session.invalidateExpandedContainer(Key.TargetDef, Key.InstanceKey);
            }
            break;
        case QueryKind::AttributeDefRegister:
        case QueryKind::DecoratorDefRegister:
            if (!IsImmutableMetadataDecl)
            {
                Session.invalidateAttributeOrDecoratorDef(Key.TargetDef);
            }
            break;
        case QueryKind::BuiltinAttrDecode:
            if (!IsImmutableMetadataDecl)
            {
                Session.invalidateDecodedAttrs(InstantiatedDeclKey{Key.TargetDef, Key.InstanceKey});
            }
            break;
        case QueryKind::GlobalDeclType:
            if (!IsImmutableMetadataDecl)
            {
                Session.invalidateGlobalDeclType(InstantiatedDeclKey{Key.TargetDef, Key.InstanceKey});
            }
            break;
        case QueryKind::TypeAliasExpand:
        case QueryKind::DeclSignature:
        case QueryKind::EnumDiscriminant:
            if (!IsImmutableMetadataDecl)
            {
                Session.invalidateDeclDetails(InstantiatedDeclKey{Key.TargetDef, Key.InstanceKey});
            }
            break;
        case QueryKind::NominalInfoBuild:
        case QueryKind::ClassOrInterfaceHierarchy:
        case QueryKind::TypeLayoutCompute:
            // The worklist handles these together with the HIR cascade.
            break;
        case QueryKind::FfiSafetyCheck:
            Session.invalidateFfiSafety(Key.TargetType);
            break;
        case QueryKind::MaterializeSharedType:
        case QueryKind::MaterializeOwnedType:
            Session.invalidateMaterializeType(Key);
            break;
        case QueryKind::ExtendValidate:
            if (!IsImmutableMetadataDecl)
            {
                Session.invalidateValidatedExtend(Key.TargetDef);
            }
            break;
        case QueryKind::GlobalInitValue:
            if (!IsImmutableMetadataDecl)
            {
                Session.invalidateGlobalInit(Key.TargetDef, Key.InstanceKey);
            }
            break;
        case QueryKind::ComptimeConstEval:
            if (!IsImmutableMetadataDecl)
            {
                Session.invalidateComptimeConstVal(Key.TargetDef, Key.InstanceKey);
            }
            break;
        case QueryKind::CtorDelegationTarget:
            Session.invalidateCtorDelegationTarget(InstantiatedDeclKey{Key.TargetDef, Key.InstanceKey});
            break;
        case QueryKind::LowerFuncBody:
            Session.invalidateLoweredBody(Key.Body);
            break;
        case QueryKind::ProtocolCapability:
            Session.invalidateProtocolCapability(Key);
            break;
        case QueryKind::ReflectTypeInfo:
            Session.invalidateReflectTypeInfo(Key.TargetType);
            break;
        case QueryKind::NegativeNameProbe:
            break;
        }
        if (const auto& InstantiatorInvalidator = Session.driverCallbacks().InstantiatorInvalidator)
        {
            InstantiatorInvalidator(Key);
        }
    }

    void QueryEngine::invalidatePendingCandidates(std::span<const QueryKey> ChangedRoots, const std::unordered_set<QueryKey, QueryKeyHash>& Invalidated)
    {
        INK_RETURN_IF(CandidateReads.empty() && TentativeResults.empty());

        // Version zero reads the committed graph. Each nonzero version belongs
        // to exactly one producer, including after transfer to an outer probe.
        const std::unordered_set<QueryKey, QueryKeyHash> Roots(ChangedRoots.begin(), ChangedRoots.end());
        using Candidate = const CandidateDiagnostics*;
        std::unordered_map<std::size_t, std::vector<Candidate>> Readers;
        std::queue<Candidate> Pending;
        const auto Retry = [&](Candidate Owner)
        {
            if (InvalidatedCandidates.insert(Owner).second)
            {
                Pending.push(Owner);
            }
        };
        const auto Index = [&](Candidate Owner, const CandidateReadSet& Inputs)
        {
            for (const auto& Edge : Inputs.Edges)
            {
                if (Edge.Version != 0U)
                {
                    Readers[Edge.Version].push_back(Owner);
                }
                else if (Invalidated.contains(Edge.Callee))
                {
                    Retry(Owner);
                }
            }
        };
        for (const auto& [Owner, Reads] : CandidateReads)
        {
            Index(Owner, Reads);
        }
        for (const auto& [Owner, Results] : TentativeResults)
        {
            for (const auto& [Key, Result] : Results)
            {
                // Only the changed input and cleared HIR facts invalidate all
                // versions. A committed reader's siblings may have other inputs.
                const bool HirFact = Key.Kind == QueryKind::TypeLayoutCompute || Key.Kind == QueryKind::NominalInfoBuild || Key.Kind == QueryKind::ClassOrInterfaceHierarchy;
                if (Roots.contains(Key) || (HirFact && Invalidated.contains(Key)))
                {
                    Retry(Owner);
                }
                Index(Owner, Result.Inputs);
            }
        }
        while (!Pending.empty())
        {
            const auto Owner = Pending.front();
            Pending.pop();
            CandidateReads.erase(Owner);
            auto Results = TentativeResults.extract(Owner);
            if (Results.empty())
            {
                continue;
            }
            for (const auto& Result : std::views::values(Results.mapped()))
            {
                Session.finishQueryWrites(Result.Version, false);
                if (const auto Found = Readers.find(Result.Version); Found != Readers.end())
                {
                    for (const auto Reader : Found->second)
                    {
                        Retry(Reader);
                    }
                }
            }
        }
    }

    std::size_t QueryEngine::invalidateQueriesReadingFile(FileReadRef Changed)
    {
        return invalidateQueriesReadingFiles({&Changed, 1U});
    }

    std::size_t QueryEngine::invalidateQueriesReadingFiles(std::span<const FileReadRef> Changed)
    {
        std::unordered_map<ModuleId, std::unordered_set<std::size_t>> ChangedFiles;
        for (const auto Ref : Changed)
        {
            ChangedFiles[Ref.ConsumingModule].insert(Ref.Index);
        }
        std::vector<QueryKey> Roots;
        for (const auto& [Key, Reads] : FileReads)
        {
            for (const auto Read : Reads)
            {
                const auto Files = ChangedFiles.find(Read.ConsumingModule);
                if (Files != ChangedFiles.end() && Files->second.contains(Read.Index))
                {
                    Roots.push_back(Key);
                    break;
                }
            }
        }
        invalidateSubgraphs(Roots);
        return Roots.size();
    }

    void QueryEngine::invalidateSubgraph(const QueryKey& ChangedRoot)
    {
        invalidateSubgraphs({&ChangedRoot, 1U});
    }

    void QueryEngine::invalidateSubgraphs(std::span<const QueryKey> ChangedRoots)
    {
        INK_RETURN_IF(ChangedRoots.empty());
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
        for (const auto& Root : ChangedRoots)
        {
            Enqueue(Root);
        }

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
            invalidateSessionCacheForKey(Current);
        }
        invalidatePendingCandidates(ChangedRoots, Visited);
    }

    void QueryEngine::invalidateQueriesForAddedName(ModuleId TargetModule, core::Name AddedName, std::span<const hir::DefId> ExistingOverloads)
    {
        std::vector<QueryKey> DependentsToInvalidate;
        const auto CollectDependents = [&](const QueryKey& Key)
        {
            if (const auto It = ReverseDependencyGraph.find(Key); It != ReverseDependencyGraph.end())
            {
                DependentsToInvalidate.insert(DependentsToInvalidate.end(), It->second.begin(), It->second.end());
            }
        };

        QueryKey NegProbe;
        NegProbe.Kind = QueryKind::NegativeNameProbe;
        NegProbe.QueryingModule = TargetModule;
        NegProbe.ProbedName = AddedName;
        CollectDependents(NegProbe);

        for (const hir::DefId Overload : ExistingOverloads)
        {
            CollectDependents(QueryKey::makeDecl(QueryKind::DeclSignature, Overload));
            CollectDependents(QueryKey::makeBody(BodyLookupKey{Overload}));
            CollectDependents(QueryKey::makeDecl(QueryKind::ComptimeConstEval, Overload));
            CollectDependents(QueryKey::makeDecl(QueryKind::GlobalDeclType, Overload));
        }

        invalidateSubgraphs(DependentsToInvalidate);
    }

    bool QueryEngine::hasActiveDeferTrap() const noexcept
    {
        return !DeferTraps.empty();
    }

    bool QueryEngine::hasPendingExpansionWait() const noexcept
    {
        return !DeferTraps.empty() && !DeferTraps.back()->empty();
    }

    void QueryEngine::recordExpansionWait(std::span<const std::uint32_t> Producers, ScopeId UseScope, core::Name Name, HygieneId RefHygiene, core::SourceId Source, core::SourceRange Span, std::optional<ModuleId> QualifiedModule)
    {
        INK_RETURN_IF(DeferTraps.empty() || Producers.empty());
        ExpansionWaitRecord& Top = *DeferTraps.back();
        for (const std::uint32_t Producer : Producers)
        {
            if (!std::ranges::contains(Top.PendingProducers, Producer))
            {
                Top.PendingProducers.push_back(Producer);
            }
        }
        std::ranges::sort(Top.PendingProducers);
        Top.Sites.push_back(ExpansionWaitSite{std::vector<std::uint32_t>(Producers.begin(), Producers.end()), UseScope, Name, RefHygiene, Source, Span, QualifiedModule});
    }

    ExpansionDeferTrap::ExpansionDeferTrap(QueryEngine& Engine) noexcept
        : Engine(Engine)
    {
        Engine.DeferTraps.push_back(&Record);
    }

    ExpansionDeferTrap::~ExpansionDeferTrap() noexcept
    {
        INK_CHECK(!Engine.DeferTraps.empty() && Engine.DeferTraps.back() == &Record);
        if (!Engine.DeferTraps.empty())
        {
            Engine.DeferTraps.pop_back();
        }
    }

    SpeculativeTrialGuard::SpeculativeTrialGuard(QueryEngine& Engine) noexcept
        : Engine(Engine)
    {
        Engine.SpeculativeTrialLogs.push_back(&CommittedDuringTrial);
    }

    SpeculativeTrialGuard::~SpeculativeTrialGuard() noexcept
    {
        rollbackAll();
        if (!Engine.SpeculativeTrialLogs.empty() && Engine.SpeculativeTrialLogs.back() == &CommittedDuringTrial)
        {
            Engine.SpeculativeTrialLogs.pop_back();
        }
    }

    void SpeculativeTrialGuard::rollbackAll()
    {
        INK_RETURN_IF(RolledBack);
        RolledBack = true;
        if (!Engine.SpeculativeTrialLogs.empty() && Engine.SpeculativeTrialLogs.back() == &CommittedDuringTrial)
        {
            Engine.SpeculativeTrialLogs.pop_back();
        }
        for (const QueryKey& Key : CommittedDuringTrial)
        {
            if (Engine.States.contains(Key))
            {
                Engine.invalidateSubgraph(Key);
            }
        }
        CommittedDuringTrial.clear();
    }

    ExpansionQuery::ExpansionQuery(QueryEngine& Engine, const QueryKey& Key, core::SourceId Source)
        : Engine(Engine),
          Guard(Engine, Key, Source, {})
    {
        if (Guard.enterResult() == QueryEnterResult::Entered)
        {
            pause();
        }
    }

    ExpansionQuery::~ExpansionQuery()
    {
        if (Parked)
        {
            resume();
        }
    }

    void ExpansionQuery::pause()
    {
        INK_CHECK(!Parked && !Engine.ActiveStack.empty());
        auto& Frame = Engine.ActiveStack.back();
        INK_CHECK(Frame.Key.Kind == QueryKind::ExpandDeclScope && Frame.Candidate == nullptr);
        Failed |= Engine.DiagEmitter.hardErrorCount() > Frame.HardErrorCountAtEntry;
        Engine.ActiveIndices.erase(Frame.Key);
        Parked.emplace(std::move(Frame));
        Engine.ActiveStack.pop_back();
    }

    void ExpansionQuery::resume()
    {
        INK_CHECK(Parked && !Engine.ActiveIndices.contains(Parked->Key));
        Parked->HardErrorCountAtEntry = Engine.DiagEmitter.hardErrorCount();
        Engine.ActiveIndices.emplace(Parked->Key, Engine.ActiveStack.size());
        Engine.ActiveStack.push_back(std::move(*Parked));
        Parked.reset();
    }

    QueryStatus ExpansionQuery::finish(bool Success)
    {
        resume();
        return Guard.finish(Success && !Failed ? QueryOutcome::Success : QueryOutcome::Failure);
    }

    QueryGuard::QueryGuard(QueryEngine& Engine, const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan, const QueryGuard* QualificationReader)
        : Engine(Engine),
          Key(Key),
          Result(Engine.tryBeginQuery(Key, TriggerSource, TriggerSpan, QualificationReader ? &QualificationReader->Key : nullptr)),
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
