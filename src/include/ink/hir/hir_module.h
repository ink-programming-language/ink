#ifndef INK_HIR_HIR_MODULE_H
#define INK_HIR_HIR_MODULE_H

#include "ink/core/support/enum_codec.h"
#include "ink/core/support/index_id.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/core/support/symbol_format.h"
#include "ink/hir/types.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace ink::hir
{
    class HirBlockStmt;
    class HirExpr;

    enum class PlaceCategory : std::uint8_t
    {
        MutablePlace,
        ConstPlace,
        Rvalue,
    };

    struct HirOriginId
    {
            std::uint32_t Index = 0;

            constexpr bool operator==(const HirOriginId& Other) const noexcept = default;
    };

    using LocalSlotId = core::IndexId<struct LocalSlotIdTag>;

    using DropFlagId = core::IndexId<struct DropFlagIdTag>;

    using CleanupScopeId = core::IndexId<struct CleanupScopeIdTag>;

    enum class LocalSlotKind : std::uint8_t
    {
        Param,
        ReceiverSelf,
        ClosureEnv,
        SretTarget,
        LocalVar,
        StmtTemporary,
        ScopeTemporary,
        AwaitTask,
        OuterComptimeVar,
    };

    inline constexpr core::EnumEntry<LocalSlotKind> LocalSlotKindEntries[] = {
        {LocalSlotKind::Param, "param"},
        {LocalSlotKind::ReceiverSelf, "self"},
        {LocalSlotKind::ClosureEnv, "closure_env"},
        {LocalSlotKind::SretTarget, "sret"},
        {LocalSlotKind::LocalVar, "local"},
        {LocalSlotKind::StmtTemporary, "stmt_temp"},
        {LocalSlotKind::ScopeTemporary, "scope_temp"},
        {LocalSlotKind::AwaitTask, "await_task"},
        {LocalSlotKind::OuterComptimeVar, "outer_comptime"},
    };

    consteval auto inkEnumSpec(std::type_identity<LocalSlotKind>, core::DefaultEnumTag) noexcept
    {
        return core::makeEnumSpec(LocalSlotKindEntries, "slot");
    }

    constexpr std::string_view slotKindName(LocalSlotKind Kind) noexcept
    {
        return core::enumName(Kind);
    }

    struct HirLocalSlot
    {
            LocalSlotId Id;
            LocalSlotKind Kind = LocalSlotKind::LocalVar;
            core::Name Name = core::NAME_None;
            TypeId Type;
            bool IsMutable = false;
            bool IsReferenceBinding = false;
            DropFlagId DropFlag;
            core::SourceId Source;
            std::uint64_t OuterComptimeVarKey = 0;
            std::uint64_t AllowLintMask = 0;
            CleanupScopeId DeclarationScope;
            core::SourceRange Span;
            HirOriginId Origin;
    };

    enum class PartialMoveStepKind : std::uint8_t
    {
        FieldOrTuple,
        ConstArrayIndex,
        DynamicArrayIndex,
    };

    struct PartialMoveStep
    {
            PartialMoveStepKind Kind = PartialMoveStepKind::FieldOrTuple;
            std::uint32_t FieldOrTupleOrdinal = 0;
            std::uint64_t ConstArrayIndex = 0;
            LocalSlotId DynamicIndexSlot;
    };

    struct PartialMovePath
    {
            std::span<const PartialMoveStep> Steps;
    };

    struct StmtTemporaryCleanup
    {
            LocalSlotId Slot;
            DropFlagId ConditionFlag;
            std::span<const PartialMovePath> PartialMoveExclusions;
    };

    enum class CleanupActionKind : std::uint8_t
    {
        DropSlotUnconditional,
        DropSlotIfFlagged,
        DropSlotWithPartialExclusion,
        DeferStmtBlock,
        Inactive,
    };

    struct HirCleanupAction
    {
            CleanupActionKind Kind = CleanupActionKind::DropSlotUnconditional;
            LocalSlotId TargetSlot;
            DropFlagId ConditionFlag;
            std::span<const PartialMovePath> PartialMoveExclusions;
            const HirBlockStmt* DeferBody = nullptr;
            core::SourceId Source;
            core::SourceRange Span;
            HirOriginId Origin;
    };

    enum class CleanupScopeFlags : std::uint8_t
    {
        None = 0U,
        LoopBody = 1U << 0U,
        DeferBoundary = 1U << 1U,
    };

    constexpr CleanupScopeFlags operator|(CleanupScopeFlags Left, CleanupScopeFlags Right) noexcept
    {
        return static_cast<CleanupScopeFlags>(static_cast<std::uint8_t>(Left) | static_cast<std::uint8_t>(Right));
    }

    constexpr CleanupScopeFlags operator&(CleanupScopeFlags Left, CleanupScopeFlags Right) noexcept
    {
        return static_cast<CleanupScopeFlags>(static_cast<std::uint8_t>(Left) & static_cast<std::uint8_t>(Right));
    }

    constexpr bool hasCleanupScopeFlag(CleanupScopeFlags Value, CleanupScopeFlags Flag) noexcept
    {
        return (static_cast<std::uint8_t>(Value) & static_cast<std::uint8_t>(Flag)) != 0U;
    }

    struct HirCleanupScopeMeta
    {
            CleanupScopeId Id;
            CleanupScopeId Parent;
            bool IsLoopBodyScope = false;
            bool IsDeferBoundary = false;
    };

    struct HirCleanupScope : HirCleanupScopeMeta
    {
            std::span<const HirCleanupAction> Actions;
    };

    enum class InlineHintKind : std::uint8_t
    {
        None,
        Hint,
        Always,
        Never,
    };

    inline constexpr core::EnumEntry<InlineHintKind> InlineHintKindEntries[] = {
        {InlineHintKind::None, {}},
        {InlineHintKind::Hint, "inline"},
        {InlineHintKind::Always, "inline_always"},
        {InlineHintKind::Never, "inline_never"},
    };

    consteval auto inkEnumSpec(std::type_identity<InlineHintKind>, core::DefaultEnumTag) noexcept
    {
        return core::makeEnumSpec(InlineHintKindEntries);
    }

    constexpr std::string_view inlineHintName(InlineHintKind Hint) noexcept
    {
        return core::enumName(Hint);
    }

    enum class SynthLifecycleTag : std::uint8_t
    {
        None,
        DefaultCtor,
        MemberwiseCopyCtor,
        MemberwiseCopyAssign,
        MemberwiseMoveAssign,
        DropInPlace,
        DynamicGlobalInit,
    };

    constexpr std::optional<core::symbol::SynthTag> toSymbolSynthTag(SynthLifecycleTag Tag) noexcept
    {
        switch (Tag)
        {
        case SynthLifecycleTag::None:
            return core::symbol::SynthTag::None;
        case SynthLifecycleTag::DefaultCtor:
            return core::symbol::SynthTag::DefaultCtor;
        case SynthLifecycleTag::MemberwiseCopyCtor:
            return core::symbol::SynthTag::MemberwiseCopyCtor;
        case SynthLifecycleTag::MemberwiseCopyAssign:
            return core::symbol::SynthTag::MemberwiseCopyAssign;
        case SynthLifecycleTag::MemberwiseMoveAssign:
            return core::symbol::SynthTag::MemberwiseMoveAssign;
        case SynthLifecycleTag::DropInPlace:
            return std::nullopt;
        case SynthLifecycleTag::DynamicGlobalInit:
            return core::symbol::SynthTag::DynamicGlobalInit;
        }
        return std::nullopt;
    }

    constexpr std::string_view synthLifecycleTagName(SynthLifecycleTag Tag) noexcept
    {
        if (const auto SymbolTag = toSymbolSynthTag(Tag))
        {
            return core::symbol::synthTagName(*SymbolTag);
        }
        return Tag == SynthLifecycleTag::DropInPlace ? "drop_in_place" : "";
    }

    enum class SuspendCleanupKind : std::uint8_t
    {
        Scope,
        Temporary,
        PendingArg,
        ArgumentStorage,
        InitializedPart,
        Allocation,
    };

    struct HirSuspendCleanup
    {
            SuspendCleanupKind Kind = SuspendCleanupKind::Scope;
            CleanupScopeId Scope;
            std::uint32_t DeferEnd = 0;
            StmtTemporaryCleanup Value;
            PartialMovePath Part;
    };

    struct HirSuspendPoint
    {
            bool IsReachable = false;
            std::span<const LocalSlotId> LiveSlots;
            std::span<const DropFlagId> LiveFlags;
            std::span<const HirExpr* const> SavedPlaces;
            std::span<const LocalSlotId> PendingArgs;
            std::span<const HirSuspendCleanup> Cleanup;
    };

    enum class CoroutineKind : std::uint8_t
    {
        Async,
        Generator,
        AsyncGenerator,
    };

    struct HirCoroutineInfo
    {
            CoroutineKind Kind = CoroutineKind::Async;
            TypeId BodyResultType;
            TypeId ElementType;

            constexpr bool isAsync() const noexcept
            {
                return Kind == CoroutineKind::Async || Kind == CoroutineKind::AsyncGenerator;
            }

            constexpr bool isGenerator() const noexcept
            {
                return Kind == CoroutineKind::Generator || Kind == CoroutineKind::AsyncGenerator;
            }
    };

    enum class ReservationKind : std::uint8_t
    {
        Receiver,
        Argument,
        Allocation,
    };

    struct HirReservation
    {
            const HirExpr* Owner = nullptr;
            ReservationKind Kind = ReservationKind::Argument;
            std::optional<std::uint32_t> EvalIndex;
            LocalSlotId Slot;
    };

    struct HirCoroutinePlan : HirCoroutineInfo
    {
            ResolvedMethodRef HandleCtor;
            std::span<const HirReservation> Reservations;
            std::span<const HirSuspendPoint> SuspendPoints;
    };

    struct HirFunctionHeader
    {
            DefId OwnerDef;
            const MonomorphKey* InstanceKey = nullptr;
            SemFuncSig Signature;
            bool IsComptimeOnly = false;
            bool IsNoReturn = false;
            bool IsDelegatingConstructor = false;
            bool HasClosureEnvParam = false;
            std::uint64_t InheritedAllowLintMask = 0;
            core::SourceId Source;
            core::SourceRange Span;
            HirOriginId Origin{};
            std::uint32_t WrapLayerDepth = 0;
            SynthLifecycleTag SynthTag = SynthLifecycleTag::None;
            InlineHintKind InlineHint = InlineHintKind::None;
            bool IsCold = false;
    };

    struct HirFuncBody : HirFunctionHeader
    {
            const HirCoroutinePlan* CoroutinePlan = nullptr;
            std::span<const HirLocalSlot> LocalSlots;
            std::uint32_t DropFlagCount = 0;
            CleanupScopeId ParamCleanupScope;
            std::span<const HirCleanupScope> CleanupScopes;
            const HirBlockStmt* RootBlock = nullptr;
            bool IsFinalized = false;
    };

    enum class GlobalInitKind : std::uint8_t
    {
        StaticMaterialized,
        DynamicRuntime,
        ExternImport,
    };

    struct HirGlobalVar
    {
            static constexpr std::uint32_t InvalidFieldOrdinal = std::numeric_limits<std::uint32_t>::max();

            DefId GlobalDef;
            const MonomorphKey* HostInstanceKey = nullptr;
            std::uint32_t DirectFieldOrdinal = InvalidFieldOrdinal;
            TypeId Type;
            std::uint64_t ExplicitAlign = 0;
            GlobalInitKind InitKind = GlobalInitKind::StaticMaterialized;
            bool IsConst = false;
            bool HasInteriorMutability = false;
            bool IsLinkImport = false;
            bool IsLinkExport = false;
            bool NeedsExitDestructor = false;
            AbiKind LinkAbi = AbiKind::Ink;
            ConstValId MaterializedInit;
            const HirFuncBody* DynamicInitBody = nullptr;
    };

    struct HirDynamicInitEntry
    {
            DefId TargetDecl;
            const MonomorphKey* InstanceKey = nullptr;
            std::uint32_t ExpandedOrder = 0;
    };

    struct HirInitHookEntry
    {
            DefId HookFuncDef;
            std::uint32_t OwnerModuleIndex = 0;
            std::int64_t Priority = 0;
            std::uint32_t ExpandedOrder = 0;
    };

    struct HirInstanceAction
    {
            DefId TargetDecl;
            std::uint32_t ExpandedOrder = 0;
            std::string MangledActionSymbol;
            std::optional<std::int64_t> Priority;
    };

    struct HirInstanceStartupPlan
    {
            std::string CanonicalModulePath;
            std::vector<std::uint8_t> HostPathBytes;
            std::vector<HirInstanceAction> Actions;
    };

    class HirModule final
    {
        public:
            explicit HirModule(std::uint32_t ModuleId, std::string CanonicalPath);

            std::uint32_t moduleId() const noexcept;
            std::string_view canonicalPath() const noexcept;

            void addConcreteFunction(const HirFuncBody* Body);
            void addGlobalVar(const HirGlobalVar& Global);
            void addDynamicInitEntry(const HirDynamicInitEntry& Entry);
            void addInitHook(const HirInitHookEntry& Hook);

            std::span<const HirFuncBody* const> functions() const noexcept;
            std::span<const HirGlobalVar> globals() const noexcept;
            std::span<const HirDynamicInitEntry> dynamicInitEntries() const noexcept;
            std::span<const HirInitHookEntry> initHooks() const noexcept;

        private:
            std::uint32_t ModuleIndex = 0;
            std::string CanonicalModulePath;
            std::vector<const HirFuncBody*> Functions;
            std::unordered_set<const HirFuncBody*> AddedFunctions;
            std::vector<HirGlobalVar> Globals;
            std::vector<HirDynamicInitEntry> DynamicInitEntries;
            std::vector<HirInitHookEntry> InitHooks;
    };

    static_assert(std::is_trivially_destructible_v<HirLocalSlot>);
    static_assert(std::is_trivially_destructible_v<PartialMoveStep>);
    static_assert(std::is_trivially_destructible_v<PartialMovePath>);
    static_assert(std::is_trivially_destructible_v<StmtTemporaryCleanup>);
    static_assert(std::is_trivially_destructible_v<HirCleanupAction>);
    static_assert(std::is_trivially_destructible_v<HirCleanupScope>);
    static_assert(std::is_trivially_destructible_v<HirSuspendCleanup>);
    static_assert(std::is_trivially_destructible_v<HirSuspendPoint>);
    static_assert(std::is_trivially_destructible_v<HirReservation>);
    static_assert(std::is_trivially_destructible_v<HirCoroutinePlan>);
    static_assert(std::is_trivially_destructible_v<HirFuncBody>);
} // namespace ink::hir

#endif
