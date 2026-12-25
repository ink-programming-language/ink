#ifndef INK_SEMA_QUERY_QUERY_ENGINE_H
#define INK_SEMA_QUERY_QUERY_ENGINE_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/types.h"
#include "ink/sema/diagnostics/sfinae_trap.h"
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
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class SemaDiagEmitter;
    struct QueryContinuation;

    enum class QueryKind : std::uint8_t
    {
        ExpandDeclScope,
        DeclShapeView,
        AttributeDefRegister,
        DecoratorDefRegister,
        BuiltinAttrDecode,
        TypeAliasExpand,
        DeclSignature,
        NominalInfoBuild,
        ExtendValidate,
        ClassOrInterfaceHierarchy,
        EnumDiscriminant,
        TypeLayoutCompute,
        FfiSafetyCheck,
        GlobalDeclType,
        GlobalInitValue,
        ComptimeConstEval,
        CtorDelegationTarget,
        LowerFuncBody,
        ProtocolCapability,
        ReflectTypeInfo,
        NegativeNameProbe,
    };

    enum class ProtocolOpKind : std::uint8_t
    {
        CopyConstructible = 0,
        CopyAssignable = 1,
        HasEq = 2,
        HasLt = 3,
        HasLe = 4,
        HasGt = 5,
        HasGe = 6,
        MoveAssignable = 7,
    };

    struct QueryKey
    {
            QueryKind Kind = QueryKind::DeclSignature;
            hir::DefId TargetDef;
            hir::TypeId TargetType;
            const hir::MonomorphKey* InstanceKey = nullptr;
            ModuleId QueryingModule;
            ModuleId TemplateDefModule;
            core::Name ProbedName = core::NAME_None;
            std::uint8_t SubOpCode = 0;
            BodyLookupKey Body;

            static constexpr QueryKey makeDecl(QueryKind K, hir::DefId Def, const hir::MonomorphKey* Inst = nullptr) noexcept
            {
                QueryKey Key;
                Key.Kind = K;
                Key.TargetDef = Def;
                Key.InstanceKey = Inst;
                if (K == QueryKind::LowerFuncBody)
                {
                    Key.Body = BodyLookupKey{Def, Inst, 0U, hir::SynthLifecycleTag::None};
                }
                return Key;
            }

            static constexpr QueryKey makeType(QueryKind K, hir::TypeId Type) noexcept
            {
                QueryKey Key;
                Key.Kind = K;
                Key.TargetType = Type;
                return Key;
            }

            bool operator==(const QueryKey& Other) const noexcept;
            std::size_t hash() const noexcept;
    };

    struct QueryKeyHash
    {
            std::size_t operator()(const QueryKey& Key) const noexcept
            {
                return Key.hash();
            }
    };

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

    struct LookupProbe
    {
            std::string TargetModule;
            core::Name ProbedName = core::NAME_None;
            LookupProbeKind Kind = LookupProbeKind::Name;
            bool Found = false;
            std::uint64_t ResultHash = 0;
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

    class QueryEngine final
    {
        public:
            QueryEngine(SemaSession& Session, SemaDiagEmitter& DiagEmitter);
            ~QueryEngine();

            QueryEngine(const QueryEngine&) = delete;
            QueryEngine& operator=(const QueryEngine&) = delete;

            QueryEnterResult tryBeginQuery(const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void recordDependency(const QueryKey& Target, core::SourceId UseSource, core::SourceRange UseSpan, bool Complete = true);
            void recordNegativeNameProbe(ModuleId TargetModule, core::Name Name, core::SourceId UseSource, core::SourceRange UseSpan);
            void recordLookupProbe(const LookupProbe& Probe);
            void recordFileRead(FileReadRef Ref);
            void finishCandidateEffects(CandidateDiagnostics& Candidate, bool Selected);
            std::span<const FileReadRef> fileReadsOf(const QueryKey& Key) const noexcept;
            std::span<const LookupProbe> lookupProbesOf(const QueryKey& Key) const noexcept;
            bool dependenciesComplete(const QueryKey& Key) const noexcept;

            QueryStatus statusOf(const QueryKey& Key) const noexcept;
            bool isActiveOnStack(const QueryKey& Key) const noexcept;
            std::size_t currentWriteVersion() const noexcept;
            std::size_t visibleVersion(const QueryKey& Key) const noexcept;
            bool isInExpansionDeferTrap() const noexcept;
            void recordExpansionWait(const PendingExpansionWait& Wait);
            const PendingExpansionWait* pendingExpansion() const noexcept;
            std::span<const QueryEdge> dependenciesOf(const QueryKey& Key) const noexcept;
            const std::unordered_map<QueryKey, std::vector<QueryEdge>, QueryKeyHash>& allDependencies() const noexcept;
            void setInstantiatorInvalidator(std::function<void(const QueryKey&)> Callback);
            void invalidateSubgraph(const QueryKey& ChangedRoot);

        private:
            void finishCandidateReads(const CandidateDiagnostics& Candidate, bool Selected);
            void finishCandidateResults(const CandidateDiagnostics& Candidate, bool Selected);
            friend class ExpansionDeferTrap;
            friend class QueryGuard;

            QueryStatus finishQuery(const QueryKey& Key, QueryOutcome Outcome);

            struct ActiveFrame
            {
                    QueryKey Key;
                    core::SourceId TriggerSource;
                    core::SourceRange TriggerSpan;
                    std::uint64_t HardErrorCountAtEntry = 0;
                    bool PoisonedByCycle = false;
                    const CandidateDiagnostics* Candidate = nullptr;
                    TentativeQueryResult Pending;
                    std::unique_ptr<QueryContinuation> Continuation;
            };

            CandidateReadSet* currentReads();
            void reportCycleFrom(std::size_t FirstIndex, const QueryKey& RepeatedKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            void removeEdgesFrom(const QueryKey& Owner);
            void publishFrameEdges(const QueryKey& Owner, const CandidateReadSet& Inputs);
            void invalidateSessionCacheForKey(const QueryKey& Key);

            SemaSession& Session;
            SemaDiagEmitter& DiagEmitter;
            std::vector<std::optional<PendingExpansionWait>> ExpansionWaitStack;
            std::function<void(const QueryKey&)> InstantiatorInvalidator;
            std::deque<ActiveFrame> ActiveStack;
            std::unordered_map<QueryKey, std::size_t, QueryKeyHash> ActiveIndices;
            std::unordered_map<QueryKey, QueryStatus, QueryKeyHash> States;
            std::unordered_map<QueryKey, std::vector<QueryEdge>, QueryKeyHash> DependencyGraph;
            std::unordered_map<QueryKey, std::vector<QueryKey>, QueryKeyHash> ReverseDependencyGraph;
            std::unordered_map<QueryKey, std::vector<LookupProbe>, QueryKeyHash> LookupProbes;
            std::unordered_map<QueryKey, std::vector<FileReadRef>, QueryKeyHash> FileReads;
            std::unordered_map<QueryKey, bool, QueryKeyHash> CompleteInputs;
            std::unordered_map<const CandidateDiagnostics*, CandidateReadSet> CandidateReads;
            std::size_t NextVersion = 1;
            std::unordered_map<const CandidateDiagnostics*, std::unordered_map<QueryKey, TentativeQueryResult, QueryKeyHash>> TentativeResults;
    };

    class ExpansionDeferTrap final
    {
        public:
            explicit ExpansionDeferTrap(QueryEngine& Engine) noexcept;
            ~ExpansionDeferTrap() noexcept;

            ExpansionDeferTrap(const ExpansionDeferTrap&) = delete;
            ExpansionDeferTrap& operator=(const ExpansionDeferTrap&) = delete;

            std::optional<PendingExpansionWait> takeWait() noexcept;

        private:
            QueryEngine& Engine;
    };

    class QueryGuard final
    {
        public:
            QueryGuard(QueryEngine& Engine, const QueryKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan) noexcept;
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
} // namespace ink::sema

#endif
