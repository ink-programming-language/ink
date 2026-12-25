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

            void analyzeLoop(const hir::HirStmt* Loop, std::uint32_t Target, const hir::HirExpr* Cond, bool AlwaysTrue, const hir::HirBlockStmt* LoopBody, const hir::HirBlockStmt* Step, bool PostTest, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void enterScope(hir::CleanupScopeId Scope, FlowState& State, const hir::HirBlockStmt* Block);
            void collectAssignmentsAndCaptures(const hir::HirStmt& Root, std::unordered_set<std::uint32_t>* Captures);

            void analyzeBlock(const hir::HirBlockStmt* Block, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeStmt(const hir::HirStmt* Stmt, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeAssignment(const hir::HirAssignStmt& Assign, FlowState& State, bool EmitDiags);
            void patchSlotAssignment(const hir::HirAssignStmt& Assign, hir::LocalSlotId Slot, SlotState Before);
            bool analyzeInitializers(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeSwitch(const hir::HirSwitchStmt& Switch, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeReturn(const hir::HirReturnStmt& Return, FlowState& State, bool EmitDiags);
            void analyzeJump(const hir::HirJumpStmt& Jump, FlowState& State, JumpAccumulator& Jumps, bool EmitDiags);
            void analyzeDeferRegistration(const hir::HirDeferRegStmt& Registration, const FlowState& Snapshot);
            void analyzeExpr(const hir::HirExpr* Expr, FlowState& State, bool EmitDiags, bool IsWriteTarget = false);
            hir::DropFlagId ensureDropFlag(hir::LocalSlotId Slot);

            SemaSession& Session;
            hir::MutableHirFuncBody* Body = nullptr;
            bool HadError = false;
            std::uint32_t ActiveLoopDepth = 0;
            std::uint32_t ActiveDeferDepth = 0;
            std::unordered_map<const hir::HirStmt*, LoopSummary> LoopSummaries;
            std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> SlotsByScope;
            std::vector<bool> SlotReadOrBorrowed;
            std::vector<std::uint32_t> SlotLoopDepth;
            std::vector<const hir::HirBlockStmt*> SlotDeclaringBlock;
            std::vector<hir::DropFlagId> AllocatedDropFlags;
            std::vector<const hir::HirAssignStmt*> AllAssignStmts;
            std::unordered_set<const hir::HirAssignStmt*> ReachedAssigns;
    };
} // namespace ink::sema

#endif
