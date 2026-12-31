#ifndef INK_SEMA_QUERY_QUERY_ENGINE_H
#define INK_SEMA_QUERY_QUERY_ENGINE_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/types.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
#include "ink/sema/session/query_key.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class SemaDiagEmitter;

    enum class QueryStatus : std::uint8_t
    {
        NotStarted,
        InProgress,
        Completed,
        Failed,
    };

    enum class QueryOutcome : std::uint8_t
    {
        Success,
        SuccessShareable,
        PendingExpansion,
        SubstitutionFailure,
        Failure,
    };

    enum class QueryEnterResult : std::uint8_t
    {
        Entered,
        CacheHitCompleted,
        CacheHitFailed,
        CycleDetected,
        Cancelled,
    };

    enum class LookupProbeKind : std::uint8_t
    {
        Name,
        Wildcard,
        Directory,
        ExportName,
    };

    struct LookupDeclaration
    {
            hir::DefId Def;
            std::optional<std::uint64_t> ContentVersion;
    };

    struct LookupProbe
    {
            std::string TargetModule;
            core::Name ProbedName = core::NAME_None;
            LookupProbeKind Kind = LookupProbeKind::Name;
            bool Found = false;
            std::uint64_t ResultHash = 0;
            // Local identities only. Sealing replaces the observed set with its stable digest.
            std::vector<LookupDeclaration> PendingDeclarations;
    };

    struct FileReadRef
    {
            ModuleId ConsumingModule;
            std::size_t Index = 0;
    };

    struct QueryEdge
    {
            QueryKey Callee;
            core::SourceId TriggerSource;
            core::SourceRange TriggerSpan;
            std::size_t Version = 0;
    };

    struct CandidateReadSet
    {
            QueryKey Consumer;
            std::vector<QueryEdge> Edges;
            std::vector<LookupProbe> Probes;
            std::vector<FileReadRef> FileReads;
            bool Complete = true;
    };

    struct TentativeQueryResult
    {
            std::size_t Version = 0;
            QueryStatus State = QueryStatus::NotStarted;
            CandidateReadSet Inputs;
    };

    struct ExpansionWaitSite
    {
            std::vector<std::uint32_t> Producers;
            ScopeId UseScope;
            core::Name Name = core::NAME_None;
            HygieneId RefHygiene;
            core::SourceId Source;
            core::SourceRange Span;
            std::optional<ModuleId> QualifiedModule;
    };

    struct ExpansionWaitRecord
    {
            std::vector<std::uint32_t> PendingProducers;
            std::vector<ExpansionWaitSite> Sites;

            bool empty() const noexcept
            {
                return PendingProducers.empty();
            }
    };

    class ExpansionDeferTrap;
    class SpeculativeTrialGuard;

    class QueryEngine final
    {
        public:
            QueryEngine(SemaSession& Session, SemaDiagEmitter& DiagEmitter);
            ~QueryEngine();

            QueryEngine(const QueryEngine&) = delete;
            QueryEngine& operator=(const QueryEngine&) = delete;

            void recordDependency(const QueryKey& Target, core::SourceId UseSource, core::SourceRange UseSpan, bool Complete = true);
            void recordNegativeNameProbe(ModuleId TargetModule, core::Name Name, core::SourceId UseSource, core::SourceRange UseSpan);
            void recordLookupProbe(LookupProbe Probe);
            void sealLookupProbes(const std::function<std::optional<std::uint64_t>(std::span<const LookupDeclaration>)>& Digest);
            void recordFileRead(FileReadRef Ref);
            bool candidateNeedsRetry(const CandidateDiagnostics& Candidate) const noexcept;
            void discardCandidateEffects(CandidateDiagnostics& Candidate);
            bool finishCandidateEffects(CandidateDiagnostics& Candidate, bool Selected);
            std::span<const FileReadRef> fileReadsOf(const QueryKey& Key) const noexcept;
            std::span<const LookupProbe> lookupProbesOf(const QueryKey& Key) const noexcept;
            bool dependenciesComplete(const QueryKey& Key) const noexcept;

            QueryStatus statusOf(const QueryKey& Key) const noexcept;
            std::optional<QueryKey> currentQuery() const noexcept
            {
                return ActiveStack.empty() ? std::nullopt : std::optional{ActiveStack.back().Key};
            }
            bool isActiveOnStack(const QueryKey& Key) const noexcept;
            std::size_t currentWriteVersion() const noexcept;
            std::size_t visibleVersion(const QueryKey& Key) const noexcept;
            std::span<const QueryEdge> dependenciesOf(const QueryKey& Key) const noexcept;
            const std::unordered_map<QueryKey, std::vector<QueryEdge>, QueryKeyHash>& allDependencies() const noexcept;
            void setInstantiatorInvalidator(std::function<void(const QueryKey&)> Callback);
            void setCandidateTasksHandler(std::function<void(const CandidateDiagnostics*, bool Selected)> Callback);
            std::size_t invalidateQueriesReadingFile(FileReadRef Changed);
            void invalidateSubgraph(const QueryKey& ChangedRoot);
            void invalidateQueriesForAddedName(ModuleId TargetModule, core::Name AddedName, std::span<const hir::DefId> ExistingOverloads);

            bool hasActiveDeferTrap() const noexcept;
            bool hasPendingExpansionWait() const noexcept;
            void recordExpansionWait(std::span<const std::uint32_t> Producers, ScopeId UseScope = {}, core::Name Name = core::NAME_None, HygieneId RefHygiene = {}, core::SourceId Source = {}, core::SourceRange Span = {}, std::optional<ModuleId> QualifiedModule = std::nullopt);

        private:
            void finishCandidateReads(const CandidateDiagnostics& Candidate, bool Selected);
            void finishCandidateResults(const CandidateDiagnostics& Candidate, bool Selected);
            friend class QueryGuard;
            friend class ExpansionQuery;
            friend class ExpansionDeferTrap;
            friend class SpeculativeTrialGuard;
            friend struct QueryEngineTestAccess;

            QueryEnterResult tryBeginQuery(const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan, const QueryKey* QualificationReader = nullptr);
            QueryStatus finishQuery(const QueryKey& Key, QueryOutcome Outcome);

            struct ActiveFrame
            {
                    QueryKey Key;
                    core::SourceId TriggerSource;
                    core::SourceRange TriggerSpan;
                    std::uint64_t HardErrorCountAtEntry = 0;
                    std::size_t WarningCountAtEntry = 0;
                    bool ReadTentativeState = false;
                    bool PoisonedByCycle = false;
                    std::vector<std::size_t> ReportedCycleStarts;
                    const CandidateDiagnostics* Candidate = nullptr;
                    TentativeQueryResult Pending;
            };

            CandidateReadSet* currentReads();
            void erasePendingEdge(CandidateReadSet* Reads, const QueryKey& Callee) noexcept;
            const TentativeQueryResult* findVisibleTentative(const QueryKey& Key, const CandidateDiagnostics* ExcludedCandidate = nullptr) const noexcept;
            bool isKeyCommittedOrOuterTentative(const QueryKey& Key, const CandidateDiagnostics* ExcludedCandidate) const noexcept;
            void reportCycleFrom(std::size_t FirstIndex, const QueryKey& RepeatedKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void removeEdgesFrom(const QueryKey& Owner);
            void publishFrameEdges(const QueryKey& Owner, const CandidateReadSet& Inputs);
            bool localInputsComplete(const QueryKey& Key) const noexcept;
            bool fileReadUnchanged(FileReadRef Read);
            void invalidateSessionCacheForKey(const QueryKey& Key);
            std::size_t invalidateQueriesReadingFiles(std::span<const FileReadRef> Changed);
            void invalidateSubgraphs(std::span<const QueryKey> ChangedRoots);
            void invalidatePendingCandidates(std::span<const QueryKey> ChangedRoots, const std::unordered_set<QueryKey, QueryKeyHash>& Invalidated);

            SemaSession& Session;
            SemaDiagEmitter& DiagEmitter;
            std::deque<ActiveFrame> ActiveStack;
            std::unordered_map<QueryKey, std::size_t, QueryKeyHash> ActiveIndices;
            std::unordered_map<QueryKey, QueryStatus, QueryKeyHash> States;
            std::unordered_map<QueryKey, std::vector<QueryEdge>, QueryKeyHash> DependencyGraph;
            std::unordered_map<QueryKey, std::vector<QueryKey>, QueryKeyHash> ReverseDependencyGraph;
            std::unordered_map<QueryKey, std::vector<LookupProbe>, QueryKeyHash> LookupProbes;
            std::unordered_map<QueryKey, std::vector<FileReadRef>, QueryKeyHash> FileReads;
            std::unordered_map<QueryKey, bool, QueryKeyHash> CompleteInputs;
            std::unordered_map<const CandidateDiagnostics*, CandidateReadSet> CandidateReads;
            std::unordered_set<const CandidateDiagnostics*> InvalidatedCandidates;
            std::size_t NextVersion = 1;
            std::unordered_map<const CandidateDiagnostics*, std::unordered_map<QueryKey, TentativeQueryResult, QueryKeyHash>> TentativeResults;
            std::vector<ExpansionWaitRecord*> DeferTraps;
            std::vector<std::vector<QueryKey>*> SpeculativeTrialLogs;
            std::function<void(const CandidateDiagnostics*, bool)> CandidateTasksHandler;
    };

    class SpeculativeTrialGuard final
    {
        public:
            explicit SpeculativeTrialGuard(QueryEngine& Engine) noexcept;
            ~SpeculativeTrialGuard() noexcept;

            SpeculativeTrialGuard(const SpeculativeTrialGuard&) = delete;
            SpeculativeTrialGuard& operator=(const SpeculativeTrialGuard&) = delete;

            void rollbackAll();

        private:
            QueryEngine& Engine;
            std::vector<QueryKey> CommittedDuringTrial;
            bool RolledBack = false;
    };

    class ExpansionDeferTrap final
    {
        public:
            explicit ExpansionDeferTrap(QueryEngine& Engine) noexcept;
            ~ExpansionDeferTrap() noexcept;

            ExpansionDeferTrap(const ExpansionDeferTrap&) = delete;
            ExpansionDeferTrap& operator=(const ExpansionDeferTrap&) = delete;

            bool hasPendingWait() const noexcept
            {
                return !Record.empty();
            }

            const ExpansionWaitRecord& waitRecord() const noexcept
            {
                return Record;
            }

            ExpansionWaitRecord takeWaitRecord() noexcept
            {
                return std::move(Record);
            }

        private:
            QueryEngine& Engine;
            ExpansionWaitRecord Record;
    };

    class QueryGuard final
    {
        public:
            // A qualification graph holds all producer frames until the fixed point.
            // A sibling is read by its actual predecessor, not by the last frame pushed.
            QueryGuard(QueryEngine& Engine, const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan, const QueryGuard* QualificationReader = nullptr);
            ~QueryGuard() noexcept;

            QueryGuard(const QueryGuard&) = delete;
            QueryGuard& operator=(const QueryGuard&) = delete;

            QueryEnterResult enterResult() const noexcept;
            QueryStatus finish(QueryOutcome Outcome);

        private:
            QueryEngine& Engine;
            QueryKey Key;
            QueryEnterResult Result = QueryEnterResult::Entered;
            bool Finished = false;
    };

    // An SCC interleaves work on sibling module queries. Park each producer
    // between its turns so the query stack contains only the real call chain.
    class ExpansionQuery final
    {
        public:
            ExpansionQuery(QueryEngine& Engine, const QueryKey& Key, core::SourceId Source);
            ~ExpansionQuery();

            QueryEnterResult enterResult() const noexcept
            {
                return Guard.enterResult();
            }

            void pause();
            void resume();
            QueryStatus finish(bool Success);

        private:
            QueryEngine& Engine;
            QueryGuard Guard;
            std::optional<QueryEngine::ActiveFrame> Parked;
            bool Failed = false;
    };

    class ExpansionQueryScope final
    {
        public:
            explicit ExpansionQueryScope(ExpansionQuery* Query)
                : Query(Query)
            {
                if (Query)
                {
                    Query->resume();
                }
            }

            ~ExpansionQueryScope()
            {
                if (Query)
                {
                    Query->pause();
                }
            }

            ExpansionQueryScope(const ExpansionQueryScope&) = delete;
            ExpansionQueryScope& operator=(const ExpansionQueryScope&) = delete;

        private:
            ExpansionQuery* Query;
    };

    // Execute a query transaction whose versioned session writes always occur before Guard.finish().
    template <typename ReadCachedFn, typename ComputeFn, typename FallbackFn>
    auto runQuery(QueryEngine& Engine, const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan, ReadCachedFn&& ReadCached, ComputeFn&& Compute, FallbackFn&& OnFailure)
    {
        QueryGuard Guard(Engine, Key, TriggerSource, TriggerSpan);
        INK_RETURN_IF(Guard.enterResult() == QueryEnterResult::CacheHitCompleted, ReadCached());
        INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, OnFailure());
        const QueryOutcome Outcome = Compute();
        INK_RETURN_IF(Guard.finish(Outcome) != QueryStatus::Completed, OnFailure());
        return ReadCached();
    }
} // namespace ink::sema

#endif
