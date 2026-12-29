#ifndef INK_SEMA_FLOW_FLOW_ANALYZER_H
#define INK_SEMA_FLOW_FLOW_ANALYZER_H

#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/sema/session/query_key.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    enum class SlotState : std::uint8_t
    {
        Uninitialized,
        DeadAfterMaybeInit,
        MovedFrom,
        Initialized,
        MaybeInitialized,
    };

    // Each fixed projection has a single parent type, so a component can
    // represent a field, tuple element or constant array index unambiguously.
    struct ObjectPath
    {
            hir::LocalSlotId Slot;
            hir::DefId Global;
            std::vector<std::uint64_t> Components;
            bool UnknownSuffix = false;

            bool operator==(const ObjectPath&) const noexcept = default;
            bool operator<(const ObjectPath& Other) const noexcept
            {
                return std::tie(Slot.Index, Global.ModuleIndex, Global.LocalDefIndex, Components, UnknownSuffix) < std::tie(Other.Slot.Index, Other.Global.ModuleIndex, Other.Global.LocalDefIndex, Other.Components, Other.UnknownSuffix);
            }
            bool contains(const ObjectPath& Other) const noexcept;
    };

    // An origin and its invalidating edge travel together. Joining independent
    // sets of aliases and moves would pair events from incompatible branches.
    struct BorrowAlternative
    {
            ObjectPath Target;
            const hir::HirExpr* Origin = nullptr;
            const hir::HirExpr* InvalidatedBy = nullptr;
            bool Fixed = false;
            bool RebindOnRebuild = false;
            const hir::HirDerefExpr* CleanupAccess = nullptr;

            bool operator==(const BorrowAlternative&) const noexcept = default;
            bool operator<(const BorrowAlternative& Other) const noexcept
            {
                return std::tie(Target, Origin, InvalidatedBy, Fixed, RebindOnRebuild, CleanupAccess) < std::tie(Other.Target, Other.Origin, Other.InvalidatedBy, Other.Fixed, Other.RebindOnRebuild, Other.CleanupAccess);
            }
    };

    // A missing root denotes an unknown address. Each table is conditional
    // on a single selected origin, never a product of all pointer choices.
    using AddressSet = std::set<ObjectPath>;
    using AddressTable = std::map<std::uint32_t, AddressSet>;

    struct RestorationCheck
    {
            const hir::HirExpr* Origin;
            ObjectPath Path;
            bool Uncertain = false;

            bool operator==(const RestorationCheck&) const noexcept = default;
            bool operator<(const RestorationCheck& Other) const noexcept
            {
                return std::tie(Path, Origin, Uncertain) < std::tie(Other.Path, Other.Origin, Other.Uncertain);
            }
    };

    struct FlowState
    {
            std::vector<SlotState> LocalSlotStates;
            bool IsDiverged = false;
            // Only three states are possible for a first-stage field. A join
            // with one initialized predecessor keeps MayInit but loses MustInit.
            std::vector<SlotState> ConstructorFields;
            // A local retains its complete allocation only if all incoming
            // paths agree. Owner fields must be restored after release.
            std::map<ObjectPath, const hir::HirExpr*> FullBuffers;
            std::set<ObjectPath> InvalidBuffers;
            std::set<std::pair<std::uint32_t, std::uint32_t>> PendingLoopMoves;
            std::unordered_map<std::uint32_t, std::set<BorrowAlternative>> Borrows;
            std::map<ObjectPath, AddressTable> SourceBorrows;
            AddressTable Addresses;
            std::map<std::uint32_t, std::map<ObjectPath, AddressTable>> RelatedAddresses;
            std::map<RestorationCheck, AddressTable> PendingRestorations;
            std::set<std::uint32_t> ManuallyDestroyed;
            // Each pair describes a concrete acquisition on a reachable path.
            std::map<ObjectPath, std::set<ObjectPath>> GuardOwners;

            bool operator==(const FlowState& Other) const noexcept = default;
            static SlotState joinSlot(SlotState Left, SlotState Right) noexcept;
            static FlowState join(const FlowState& Left, const FlowState& Right);
    };

    class FlowAnalyzer final
    {
        public:
            using ProtocolLookup = std::function<std::optional<bool>(ProtocolOpKind, hir::TypeId, core::SourceId, core::SourceRange)>;
            using BodyLookup = std::function<const hir::HirFuncBody*(hir::ResolvedMethodRef, core::SourceId, core::SourceRange)>;
            explicit FlowAnalyzer(SemaSession& Session, ProtocolLookup QueryProtocol = {}, BodyLookup LookupBody = {});

            // Reserve crossing call storage while the builder still accepts slots.
            // The fixed-point pass publishes only prefixes reached by control flow.
            void prepareCoroutine(hir::HirBuilder& Builder, const hir::HirBlockStmt& Root);
            bool analyzeFunction(hir::MutableHirFuncBody& MutableBody, const std::function<bool(std::uint64_t)>& OriginalInitialized = {});
            bool verifyNoDelegationCycle(std::span<const hir::DefId> Declarations);

        private:
            using DeclaringHost = std::variant<std::monostate, const hir::HirBlockStmt*, const hir::HirForClassicStmt*, const hir::HirSwitchStmt*>;

            struct JumpTargets
            {
                    std::unordered_map<std::uint32_t, FlowState> States;

                    void record(std::uint32_t TargetId, const FlowState& State);
                    void consume(std::uint32_t TargetId, FlowState& State);
            };

            struct JumpAccumulator
            {
                    JumpTargets Breaks;
                    JumpTargets Continues;

                    void merge(const JumpAccumulator& Other);
            };

            struct LoopSummary
            {
                    bool Valid = false;
                    FlowState Entry;
                    FlowState Head;
                    FlowState Exit;
                    JumpAccumulator Jumps;
            };

            struct DeferBoundary
            {
                    hir::CleanupScopeId Scope;
                    const hir::HirDeferRegStmt* Registration = nullptr;
                    const FlowState* RegistrationSnapshot = nullptr;
                    std::unordered_set<std::uint32_t> LocalTargets;
                    std::unordered_set<std::uint32_t> ReportedUninitCaptures;
                    std::vector<hir::LocalSlotId> CapturedOuterSlots;
            };

            void analyzeLoop(const hir::HirStmt* Loop, std::uint32_t Target, const hir::HirExpr* Cond, bool AlwaysTrue, const hir::HirBlockStmt* LoopBody, const hir::HirBlockStmt* Step, bool PostTest, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void finishLoopEdge(std::uint32_t Target, FlowState& State, core::SourceRange Span, bool Diagnose);
            void enterScope(hir::CleanupScopeId Scope, FlowState& State, DeclaringHost Host);
            bool isDeclaredWithin(hir::LocalSlotId Slot, hir::CleanupScopeId Boundary) const;
            bool recordDeferOuterCapture(hir::LocalSlotId Slot);
            void analyzeSlotUse(const hir::HirExpr& Expr, hir::LocalSlotId Slot, FlowState& State, bool EmitDiags);
            void diagnoseSlotReadState(hir::LocalSlotId Slot, SlotState State, core::SourceId Source, core::SourceRange Span);

            void analyzeBlock(const hir::HirBlockStmt* Block, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags, const hir::HirExpr* Result = nullptr, std::vector<const hir::HirSlotRefExpr*>* AssignmentBases = nullptr);
            void analyzeStmt(const hir::HirStmt* Stmt, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            bool isConstructorSelf(const hir::HirExpr* Expr) const;
            bool analyzeFieldInit(const hir::HirAssignStmt& Assign, FlowState& State, bool EmitDiags);
            void verifyConstructorExit(const FlowState& State, core::SourceRange Span);
            void analyzeAssignment(const hir::HirAssignStmt& Assign, FlowState& State, bool EmitDiags);
            std::optional<ObjectPath> resolveFixedPlace(const hir::HirExpr* Place) const;
            std::optional<ObjectPath> resolveFixedAddress(const hir::HirExpr* Address) const;
            bool isUnionMember(const ObjectPath& Path) const;
            void checkCasRetry(const hir::HirExpr* Cond, const hir::HirBlockStmt* LoopBody, const hir::HirBlockStmt* Step) const;
            void transferGuard(const ObjectPath& Destination, const hir::HirExpr* Value, FlowState& State) const;
            void updateGuardCall(const hir::HirCallExpr& Call, FlowState& State) const;
            void checkGuardCleanup(hir::LocalSlotId Slot, FlowState& State, bool EmitDiags);
            void applyScopeExit(hir::CleanupScopeId From, hir::CleanupScopeId To, FlowState& State, core::SourceRange Exit, bool EmitDiags);
            void collectDestructorReads(hir::LocalSlotId Slot, const hir::HirExpr* Value);
            void checkDestructorReads(hir::LocalSlotId Slot, const FlowState& State);
            bool analyzeBindingValue(hir::LocalSlotId Slot, const hir::HirExpr* Value, FlowState& State, bool EmitDiags);
            void collectBorrowRequirements(const hir::HirBlockStmt& Root);
            void recordBorrow(hir::LocalSlotId Slot, const hir::HirExpr* Value, FlowState& State);
            void invalidateBorrows(const ObjectPath& Path, const hir::HirExpr& Move, FlowState& State, bool WholeBinding, const AddressTable* Related = nullptr);
            void restoreWholeSlotBorrows(hir::LocalSlotId Slot, FlowState& State, const hir::HirExpr* SelectedAddress = nullptr);
            void checkAliasUse(const hir::HirExpr* Access, const FlowState& State, bool EmitDiags);
            void updateRestoration(const hir::HirExpr& Expr, FlowState& State, bool EmitDiags);
            AddressSet possibleLocations(const hir::HirExpr* Expr, const AddressTable& Addresses, bool IsPlace = false) const;
            bool restrictLocations(AddressTable& Addresses, const hir::HirExpr* Expr, bool IsPlace, const AddressSet& Selected, const FlowState& State) const;
            void recordLocation(hir::LocalSlotId Slot, const hir::HirExpr* Value, FlowState& State);
            void forgetLocation(std::uint32_t Slot, FlowState& State);
            void verifyRestoration(hir::CleanupScopeId Scope, FlowState& State, core::SourceRange Exit, bool EmitDiags, hir::LocalSlotId Drop = {});
            void enterAssignmentMethod();
            void recordAssignmentWrite(const ObjectPath& Target, const hir::HirExpr* Value, FlowState& State, const hir::HirPlacementNewExpr* Placement = nullptr);
            void recordIndirectWrite(const hir::HirExpr* Target, const hir::HirExpr* Value, FlowState& State, const hir::HirPlacementNewExpr* Placement = nullptr);
            void trackAssignmentLifetime(const hir::HirExpr& Expr, FlowState& State, bool EmitDiags);
            void verifyAssignmentExit(const FlowState& State, core::SourceRange Exit);
            void patchSlotAssignment(const hir::HirAssignStmt& Assign, hir::LocalSlotId Slot, SlotState Before, SlotState AtLocation);
            void planAssignment(const hir::HirAssignStmt& Assign, hir::AssignmentMode Mode, hir::DropFlagId TargetFlag = {}, bool NeedsOwnedSlot = false);
            bool analyzeInitializers(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements, DeclaringHost Host, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeSwitch(const hir::HirSwitchStmt& Switch, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            struct SuspensionPrefix
            {
                    struct PartialAssignment
                    {
                            const hir::HirAssignStmt* Assign;
                            std::size_t Begin;
                            std::size_t End;
                    };

                    std::vector<hir::LocalSlotId> Pending;
                    std::vector<hir::LocalSlotId> PartialHosts;
                    std::vector<PartialAssignment> PartialWrites;
                    std::vector<const hir::HirExpr*> Places;
                    std::vector<hir::HirSuspendCleanup> Cleanup;
            };
            struct SuspensionState
            {
                    bool Reached = false;
                    std::vector<hir::LocalSlotId> Initialized;
                    std::vector<hir::HirSuspendCleanup> Cleanup;
            };
            class SuspensionPlanner;
            class SuspensionLiveness;
            void recordSuspension(std::uint32_t Id, const FlowState& State, core::SourceRange Span, hir::LocalSlotId Task = {});
            void finalizeSuspensions();
            void analyzeReturn(const hir::HirReturnStmt& Return, FlowState& State, bool EmitDiags);
            void analyzeJump(const hir::HirJumpStmt& Jump, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeDeferRegistration(const hir::HirDeferRegStmt& Registration, const FlowState& Snapshot);
            void analyzeExpr(const hir::HirExpr* Expr, FlowState& State, bool EmitDiags, std::vector<const hir::HirSlotRefExpr*>* AssignmentBases = nullptr);
            void retainCallBorrow(const hir::HirExpr* Place);
            hir::DropFlagId ensureDropFlag(hir::LocalSlotId Slot);

            struct SlotMetaState
            {
                    const hir::HirDeferRegStmt* ActiveDefer = nullptr;
                    bool ReadOrBorrowed = false;
                    bool ScopeEntered = false;
                    bool UnreachableInit = false;
                    std::uint32_t LoopDepth = 0;
                    DeclaringHost Host{};
                    hir::DropFlagId AllocatedDropFlag;
            };

            SemaSession& Session;
            ProtocolLookup QueryProtocol;
            BodyLookup LookupBody;
            hir::MutableHirFuncBody* Body = nullptr;
            hir::CleanupScopeId ActiveScope;
            std::vector<std::uint32_t> DeferEnds;
            std::vector<SuspensionState> RecordedSuspensions;
            std::vector<SuspensionPrefix> SuspensionPrefixes;
            hir::TypeId BodyResultType;
            hir::LocalSlotId ConstructorSelf;
            hir::LocalSlotId AssignmentSelf;
            hir::LocalSlotId AssignmentSource;
            bool CheckingExitBorrows = false;
            // A single check may have mutually exclusive originating slots. Keep
            // its alternatives separate even when they have a common pointee.
            std::unordered_map<const hir::HirDerefExpr*, std::set<std::uint32_t>> RequiredFactsByCheck;
            std::unordered_set<std::uint32_t> RequiredBorrowSlots;
            std::unordered_map<const hir::HirStmt*, std::vector<std::uint32_t>> ExpiringBorrowSlots;
            std::unordered_set<std::uint32_t> DestructorSlots;
            std::unordered_map<const hir::HirExpr*, std::vector<std::pair<const hir::HirExpr*, const hir::HirDerefExpr*>>> DestructorReads;
            std::unordered_set<const hir::HirExpr*> ReportedAliasUses;
            std::unordered_map<std::uint32_t, ObjectPath> FixedAddresses;
            std::set<std::uint32_t> RequiredLocationSlots;
            bool TrackAddressChoices = false;
            hir::TypeId ConstructedType;
            bool HadError = false;
            std::vector<std::uint32_t> ActiveLoops;
            std::vector<DeferBoundary> DeferBoundaries;
            std::vector<hir::LocalSlotId> BoundSlots;
            std::vector<hir::LocalSlotId> ActiveCallBorrows;
            std::unordered_map<const hir::HirStmt*, LoopSummary> LoopSummaries;
            std::vector<std::vector<hir::LocalSlotId>> SlotsByScope;
            std::vector<SlotMetaState> Slots;
            std::unordered_set<const hir::HirAssignStmt*> ReachedAssigns;
    };
} // namespace ink::sema

#endif
