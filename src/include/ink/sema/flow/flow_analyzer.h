#ifndef INK_SEMA_FLOW_FLOW_ANALYZER_H
#define INK_SEMA_FLOW_FLOW_ANALYZER_H

#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"

#include <cstdint>
#include <span>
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

    struct FlowState
    {
            std::vector<SlotState> LocalSlotStates;
            bool IsDiverged = false;

            bool operator==(const FlowState& Other) const noexcept = default;
            static SlotState joinSlot(SlotState Left, SlotState Right) noexcept;
            static FlowState join(const FlowState& Left, const FlowState& Right);
    };

    class FlowAnalyzer final
    {
        public:
            explicit FlowAnalyzer(SemaSession& Session);

            bool analyzeFunction(hir::MutableHirFuncBody& MutableBody);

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
            void enterScope(hir::CleanupScopeId Scope, FlowState& State, DeclaringHost Host);
            bool isDeclaredWithin(hir::LocalSlotId Slot, hir::CleanupScopeId Boundary) const;
            bool recordDeferOuterCapture(hir::LocalSlotId Slot);
            void analyzeSlotUse(const hir::HirExpr& Expr, hir::LocalSlotId Slot, FlowState& State, bool EmitDiags);
            void diagnoseSlotReadState(hir::LocalSlotId Slot, SlotState State, core::SourceId Source, core::SourceRange Span);

            void analyzeBlock(const hir::HirBlockStmt* Block, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeStmt(const hir::HirStmt* Stmt, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeAssignment(const hir::HirAssignStmt& Assign, FlowState& State, bool EmitDiags);
            void patchSlotAssignment(const hir::HirAssignStmt& Assign, hir::LocalSlotId Slot, SlotState Before);
            bool analyzeInitializers(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements, DeclaringHost Host, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeSwitch(const hir::HirSwitchStmt& Switch, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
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
            hir::MutableHirFuncBody* Body = nullptr;
            bool HadError = false;
            std::uint32_t ActiveLoopDepth = 0;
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
