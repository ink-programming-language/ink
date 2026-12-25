#include "ink/core/support/hash.h"
#include "ink/sema/query/query_engine.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <queue>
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
    } // namespace

    struct QueryContinuation
    {
            std::uint32_t Step = 0;
    };

    namespace
    {
        std::string describeQueryKey(const SemaSession& Session, const QueryKey& Key)
        {
            auto DeclLabel = [&Session](hir::DefId Def) -> std::string
            {
                if (const SemDeclHeader* Header = Session.findLoadedDeclHeader(Def))
                {
                    const std::string_view Name = core::NamePool::instance().text(Header->Name);
                    if (!Name.empty())
                    {
                        return std::string(Name);
                    }
                }
                return "def(" + std::to_string(Def.ModuleIndex) + ":" + std::to_string(Def.LocalDefIndex) + ")";
            };

            switch (Key.Kind)
            {
            case QueryKind::ExpandDeclScope:
                return "expand(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::DeclShapeView:
                return "declShape(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::AttributeDefRegister:
                return "attribute(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::DecoratorDefRegister:
                return "decorator(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::BuiltinAttrDecode:
                return "attrDecode(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::TypeAliasExpand:
                return "using(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::DeclSignature:
                return "signature(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::NominalInfoBuild:
                return "nominal(type#" + std::to_string(Key.TargetType.Index) + ")";
            case QueryKind::ExtendValidate:
                return "extend(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::ClassOrInterfaceHierarchy:
                return "hierarchy(type#" + std::to_string(Key.TargetType.Index) + ")";
            case QueryKind::EnumDiscriminant:
                return "enumVariant(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::TypeLayoutCompute:
                return "layout(type#" + std::to_string(Key.TargetType.Index) + ")";
            case QueryKind::FfiSafetyCheck:
                return "ffi(type#" + std::to_string(Key.TargetType.Index) + ")";
            case QueryKind::GlobalDeclType:
                return "globalType(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::GlobalInitValue:
                return "globalInit(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::ComptimeConstEval:
                return "comptimeConst(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::CtorDelegationTarget:
                return "ctorDelegation(" + DeclLabel(Key.TargetDef) + ")";
            case QueryKind::LowerFuncBody:
                return "lowerBody(" + DeclLabel(Key.Body.OwnerDef) + ")";
            case QueryKind::ProtocolCapability:
                return "protocol(type#" + std::to_string(Key.TargetType.Index) + ")";
            case QueryKind::ReflectTypeInfo:
                return "typeInfo(type#" + std::to_string(Key.TargetType.Index) + ")";
            case QueryKind::NegativeNameProbe:
                return "probe(" + std::string(core::NamePool::instance().text(Key.ProbedName)) + ")";
            }
            return "query";
        }
    } // namespace

    bool QueryKey::operator==(const QueryKey& Other) const noexcept
    {
        if (Kind != Other.Kind)
        {
            return false;
        }
        switch (Kind)
        {
        case QueryKind::LowerFuncBody:
            return Body == Other.Body;
        case QueryKind::NegativeNameProbe:
            return QueryingModule == Other.QueryingModule && ProbedName == Other.ProbedName;
        case QueryKind::ProtocolCapability:
            return TargetType == Other.TargetType && QueryingModule == Other.QueryingModule && TemplateDefModule == Other.TemplateDefModule && SubOpCode == Other.SubOpCode;
        case QueryKind::NominalInfoBuild:
        case QueryKind::ClassOrInterfaceHierarchy:
        case QueryKind::TypeLayoutCompute:
        case QueryKind::FfiSafetyCheck:
        case QueryKind::ReflectTypeInfo:
            return TargetType == Other.TargetType;
        case QueryKind::ExtendValidate:
            return TargetDef == Other.TargetDef && TargetType == Other.TargetType && InstanceKey == Other.InstanceKey && QueryingModule == Other.QueryingModule;
        default:
            return TargetDef == Other.TargetDef && InstanceKey == Other.InstanceKey;
        }
    }

    std::size_t QueryKey::hash() const noexcept
    {
        std::size_t Seed = static_cast<std::size_t>(Kind);
        switch (Kind)
        {
        case QueryKind::LowerFuncBody:
            return core::hashCombine(Seed, BodyLookupKeyHash{}(Body));
        case QueryKind::NegativeNameProbe:
            Seed = core::hashCombine(Seed, QueryingModule.Index);
            return core::hashCombine(Seed, ProbedName.index());
        case QueryKind::ProtocolCapability:
            Seed = core::hashCombine(Seed, TargetType.Index);
            Seed = core::hashCombine(Seed, QueryingModule.Index);
            Seed = core::hashCombine(Seed, TemplateDefModule.Index);
            return core::hashCombine(Seed, SubOpCode);
        case QueryKind::NominalInfoBuild:
        case QueryKind::ClassOrInterfaceHierarchy:
        case QueryKind::TypeLayoutCompute:
        case QueryKind::FfiSafetyCheck:
        case QueryKind::ReflectTypeInfo:
            return core::hashCombine(Seed, TargetType.Index);
        case QueryKind::ExtendValidate:
            Seed = core::hashCombine(Seed, hir::DefIdHash{}(TargetDef));
            Seed = core::hashCombine(Seed, TargetType.Index);
            Seed = core::hashCombine(Seed, std::hash<const hir::MonomorphKey*>{}(InstanceKey));
            return core::hashCombine(Seed, QueryingModule.Index);
        default:
            Seed = core::hashCombine(Seed, hir::DefIdHash{}(TargetDef));
            return core::hashCombine(Seed, std::hash<const hir::MonomorphKey*>{}(InstanceKey));
        }
    }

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
        if (Session.options().Cancel.isCancelled())
        {
            return QueryEnterResult::Cancelled;
        }

        recordDependency(Key, TriggerSource, TriggerSpan);

        if (const auto ActiveIt = ActiveIndices.find(Key); ActiveIt != ActiveIndices.end())
        {
            const std::size_t FirstIndex = ActiveIt->second;
            for (std::size_t Index = FirstIndex; Index < ActiveStack.size(); ++Index)
            {
                ActiveStack[Index].PoisonedByCycle = true;
            }
            reportCycleFrom(FirstIndex, Key, TriggerSource, TriggerSpan);
            return QueryEnterResult::CycleDetected;
        }

        const auto CandStack = DiagEmitter.candidateStack();
        for (std::size_t I = CandStack.size(); I > 0U; --I)
        {
            const CandidateDiagnostics* Candidate = CandStack[I - 1U];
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
                return QueryEnterResult::CacheHitCompleted;
            }
            if (TentIt->second.State == QueryStatus::Failed)
            {
                return QueryEnterResult::CacheHitFailed;
            }
            break;
        }

        if (const auto StateIt = States.find(Key); StateIt != States.end())
        {
            if (StateIt->second == QueryStatus::Completed && dependenciesComplete(Key))
            {
                return QueryEnterResult::CacheHitCompleted;
            }
            if (StateIt->second == QueryStatus::Failed && dependenciesComplete(Key))
            {
                return QueryEnterResult::CacheHitFailed;
            }
            // A query that saw unresolved inputs can serve its original caller,
            // but cannot be reused by a later reader.
            invalidateSubgraph(Key);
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

        const std::size_t Index = ActiveStack.size();
        ActiveStack.push_back(std::move(Frame));
        ActiveIndices[Key] = Index;
        if (DiagEmitter.currentCandidate() == nullptr)
        {
            States[Key] = QueryStatus::InProgress;
        }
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
            if (const auto It = States.find(Key); It != States.end() && It->second == QueryStatus::InProgress)
            {
                States.erase(It);
            }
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
                if (const auto It = States.find(Key); It != States.end() && It->second == QueryStatus::InProgress)
                {
                    States.erase(It);
                }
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
            if (const auto It = States.find(Key); It != States.end() && It->second == QueryStatus::InProgress)
            {
                States.erase(It);
            }
            return QueryStatus::NotStarted;
        }

        if (Outcome == QueryOutcome::SubstitutionFailure || Frame.Candidate != nullptr)
        {
            Session.finishQueryWrites(Frame.Pending.Version, false);
            if (auto* Caller = currentReads())
            {
                mergeReads(*Caller, Frame.Pending.Inputs);
            }
            if (const auto It = States.find(Key); It != States.end() && It->second == QueryStatus::InProgress)
            {
                States.erase(It);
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
            static_cast<void>(DiagEmitter.emitError<core::DiagnosticKind::SemaGlobalInitCycle>(TriggerSource, TriggerSpan, Notes, CyclePath));
            break;
        case QueryKind::ExpandDeclScope:
        case QueryKind::DeclShapeView:
        case QueryKind::AttributeDefRegister:
        case QueryKind::DecoratorDefRegister:
        case QueryKind::BuiltinAttrDecode:
            static_cast<void>(DiagEmitter.emitError<core::DiagnosticKind::SemaExpansionOrderCycle>(TriggerSource, TriggerSpan, Notes, CyclePath));
            break;
        case QueryKind::ProtocolCapability:
            static_cast<void>(DiagEmitter.emitError<core::DiagnosticKind::SemaProtocolQueryCycle>(TriggerSource, TriggerSpan, Notes, CyclePath));
            break;
        case QueryKind::TypeAliasExpand:
            static_cast<void>(DiagEmitter.emitError<core::DiagnosticKind::SemaTypeAliasCycle>(TriggerSource, TriggerSpan, Notes, CyclePath));
            break;
        case QueryKind::EnumDiscriminant:
            static_cast<void>(DiagEmitter.emitError<core::DiagnosticKind::SemaEnumDiscriminantCycle>(TriggerSource, TriggerSpan, Notes, CyclePath));
            break;
        case QueryKind::TypeLayoutCompute:
            static_cast<void>(DiagEmitter.emitError<core::DiagnosticKind::SemaRecursiveValueLayoutCycle>(TriggerSource, TriggerSpan, Notes, CyclePath));
            break;
        case QueryKind::ClassOrInterfaceHierarchy:
            {
                bool IsInterface = false;
                if (RepeatedKey.TargetType.valid() && RepeatedKey.TargetType.Index < Session.typeTable().typeCount())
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
                    static_cast<void>(DiagEmitter.emitError<core::DiagnosticKind::SemaInterfaceInheritanceCycle>(TriggerSource, TriggerSpan, Notes, CyclePath));
                }
                else
                {
                    static_cast<void>(DiagEmitter.emitError<core::DiagnosticKind::SemaClassInheritanceCycle>(TriggerSource, TriggerSpan, Notes, CyclePath));
                }
                break;
            }
        default:
            static_cast<void>(DiagEmitter.emitError<core::DiagnosticKind::SemaDependencyCycle>(TriggerSource, TriggerSpan, Notes, CyclePath));
            break;
        }
    }

    void QueryEngine::removeEdgesFrom(const QueryKey& Owner)
    {
        const auto Found = DependencyGraph.find(Owner);
        if (Found == DependencyGraph.end())
        {
            return;
        }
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
            if (std::ranges::find(Dependents, Owner) == Dependents.end())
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
        if (!ActiveStack.empty() && ActiveStack.back().Candidate == Candidate)
        {
            return &ActiveStack.back().Pending.Inputs;
        }
        return Candidate != nullptr ? &CandidateReads[Candidate] : nullptr;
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
        finishCandidateReads(Candidate, Selected);
        finishCandidateResults(Candidate, Selected);
        if (Selected)
        {
            DiagEmitter.commitCandidateWarnings(Candidate);
        }
    }

    void QueryEngine::finishCandidateReads(const CandidateDiagnostics& Candidate, bool Selected)
    {
        // Rejected candidates affect overload selection too. Their tentative
        // queries will be discarded, so transfer those transitive reads here
        // while stripping edges pointing to discarded tentative keys.
        auto Reads = CandidateReads.extract(&Candidate);
        if (auto* Dest = currentReads())
        {
            std::unordered_set<QueryKey, QueryKeyHash> DiscardedTentativeKeys;
            const auto TentMapIt = !Selected ? TentativeResults.find(&Candidate) : TentativeResults.end();
            if (!Selected && TentMapIt != TentativeResults.end())
            {
                DiscardedTentativeKeys.reserve(TentMapIt->second.size());
                for (const auto& [Key, Result] : TentMapIt->second)
                {
                    static_cast<void>(Result);
                    DiscardedTentativeKeys.insert(Key);
                }
            }
            const auto* Excluded = DiscardedTentativeKeys.empty() ? nullptr : &DiscardedTentativeKeys;
            if (!Reads.empty())
            {
                mergeReads(*Dest, Reads.mapped(), Excluded);
            }
            if (!Selected && TentMapIt != TentativeResults.end())
            {
                for (const auto& [Key, Result] : TentMapIt->second)
                {
                    static_cast<void>(Key);
                    mergeReads(*Dest, Result.Inputs, Excluded);
                }
            }
        }
    }

    void QueryEngine::finishCandidateResults(const CandidateDiagnostics& Candidate, bool Selected)
    {
        auto Found = TentativeResults.extract(&Candidate);
        if (Found.empty())
        {
            return;
        }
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
        return Found != FileReads.end() ? std::span<const FileReadRef>(Found->second) : std::span<const FileReadRef>{};
    }

    std::span<const LookupProbe> QueryEngine::lookupProbesOf(const QueryKey& Key) const noexcept
    {
        const auto Found = LookupProbes.find(Key);
        return Found != LookupProbes.end() ? std::span<const LookupProbe>(Found->second) : std::span<const LookupProbe>{};
    }

    bool QueryEngine::dependenciesComplete(const QueryKey& Key) const noexcept
    {
        const auto Found = CompleteInputs.find(Key);
        return Found != CompleteInputs.end() && Found->second;
    }

    QueryStatus QueryEngine::statusOf(const QueryKey& Key) const noexcept
    {
        if (ActiveIndices.contains(Key))
        {
            return QueryStatus::InProgress;
        }
        const auto CandStack = DiagEmitter.candidateStack();
        for (std::size_t I = CandStack.size(); I > 0U; --I)
        {
            if (const auto CandIt = TentativeResults.find(CandStack[I - 1U]); CandIt != TentativeResults.end())
            {
                if (const auto TentIt = CandIt->second.find(Key); TentIt != CandIt->second.end())
                {
                    return TentIt->second.State;
                }
            }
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
        const auto CandStack = DiagEmitter.candidateStack();
        for (std::size_t I = CandStack.size(); I > 0U; --I)
        {
            if (const auto CandIt = TentativeResults.find(CandStack[I - 1U]); CandIt != TentativeResults.end())
            {
                if (const auto TentIt = CandIt->second.find(Key); TentIt != CandIt->second.end())
                {
                    return TentIt->second.Version;
                }
            }
        }
        return 0U;
    }

    std::span<const QueryEdge> QueryEngine::dependenciesOf(const QueryKey& Key) const noexcept
    {
        const auto Found = DependencyGraph.find(Key);
        return Found != DependencyGraph.end() ? std::span<const QueryEdge>(Found->second) : std::span<const QueryEdge>{};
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
            Session.invalidateHierarchy(Key.TargetType);
            break;
        case QueryKind::TypeLayoutCompute:
            Session.invalidateLayout(Key.TargetType);
            break;
        case QueryKind::FfiSafetyCheck:
            Session.invalidateFfiSafety(Key.TargetType);
            break;
        case QueryKind::ExtendValidate:
            Session.invalidateValidatedExtend(Key.TargetDef);
            break;
        case QueryKind::GlobalInitValue:
            Session.invalidateMaterializedGlobalInit(Key.TargetDef, Key.InstanceKey);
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
        std::queue<QueryKey> Worklist;
        std::unordered_set<QueryKey, QueryKeyHash> Visited;
        Worklist.push(ChangedRoot);
        Visited.insert(ChangedRoot);

        while (!Worklist.empty())
        {
            const QueryKey Current = Worklist.front();
            Worklist.pop();

            if (const auto RevIt = ReverseDependencyGraph.find(Current); RevIt != ReverseDependencyGraph.end())
            {
                const std::vector<QueryKey> Dependents = RevIt->second;
                for (const QueryKey& Dependent : Dependents)
                {
                    if (Visited.insert(Dependent).second)
                    {
                        Worklist.push(Dependent);
                    }
                }
            }

            removeEdgesFrom(Current);
            States.erase(Current);
            LookupProbes.erase(Current);
            FileReads.erase(Current);
            CompleteInputs.erase(Current);
            invalidateSessionCacheForKey(Current);
        }
    }

    QueryGuard::QueryGuard(QueryEngine& Engine, const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan) noexcept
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
