#ifndef INK_SEMA_COMPTIME_COMPTIME_EVALUATOR_H
#define INK_SEMA_COMPTIME_COMPTIME_EVALUATOR_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/types.h"
#include "ink/sema/comptime/comptime_alloc_table.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/comptime/sandbox_file_reader.h"
#include "ink/sema/comptime/value_materializer.h"
#include "ink/sema/session/query_key.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/sema_services.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    struct PendingAssignmentDestination
    {
            ConstPtrVal Target;
            const hir::AssignmentPlan* Plan = nullptr;
    };

    using EvalDestination = std::variant<std::monostate, ConstPtrVal, PendingAssignmentDestination>;

    struct InitializedDestination
    {
            ConstPtrVal Address;
    };

    using EvalResult = std::variant<std::monostate, ComptimeValue, InitializedDestination>;

    struct PreparedArgument
    {
            hir::LocalSlotId Parameter;
            std::variant<ComptimeValue, ConstPtrVal, InitializedDestination> Payload;
            bool TakesAllocationOwnership = false;
            std::uint32_t OwnedAllocId = ComptimeValue::InvalidIndex;
    };

    struct ComptimeFrame
    {
            const hir::HirFuncBody* Function = nullptr;
            std::vector<std::uint32_t> LocalSlotAllocIds;
            std::vector<bool> OwnsLocalAllocation;
            std::vector<std::uint32_t> WritableOriginalSlots;
            std::vector<ConstPtrVal> ProtectedAssignmentTargets;
            std::vector<std::uint8_t> DropFlags;
            std::vector<std::uint8_t> CleanupObligations;
            std::vector<std::size_t> DeferPrefixEnds;
            std::optional<ConstPtrVal> SretDestination;
            std::optional<ConstPtrVal> MoveAssignSource;
            bool CheckMoveAssignContract = false;
            core::SourceId CallSource;
            core::SourceRange CallSpan;
    };

    enum class PersistentComptimeVarState : std::uint8_t
    {
        Uninitialized = 0,
        Initialized,
        MovedOut,
    };

    struct PersistentComptimeVarEntry
    {
            std::uint64_t OuterComptimeVarKey = 0;
            std::uint32_t AllocId = 0;
            hir::TypeId VarType;
            std::uint64_t ExpansionBoundary = 0;
            bool HasCleanupObligation = false;
            bool IsConst = false;
            std::uint64_t ValueVersion = 0;
            PersistentComptimeVarState State = PersistentComptimeVarState::Uninitialized;
    };

    struct LexicalBlockComptimeScope
    {
            std::uint32_t BlockEpoch = 0;
            std::vector<PersistentComptimeVarEntry> VarsInDeclOrder;
    };

    struct ComptimeEvalHooks
    {
            std::function<const hir::HirFuncBody*(hir::DefId, const hir::MonomorphKey*, core::SourceId, core::SourceRange)> DemandFunctionBody;
            std::function<std::optional<hir::ConstValId>(hir::DefId, const hir::MonomorphKey*, core::SourceId, core::SourceRange)> DemandComptimeConst;
            StaticSourceCheck IsStaticGlobalSource;
            std::function<std::optional<bool>(ProtocolOpKind, hir::TypeId, ModuleId, ModuleId, core::SourceId, core::SourceRange)> QueryProtocol;
            std::function<ExpansionResult<ComptimeValue>(hir::TypeId, core::SourceId, core::SourceRange)> BuildReflectTypeInfo;
            std::function<ExpansionResult<ComptimeValue>(hir::TypeId, core::SourceId, core::SourceRange)> BuildDeclShape;
            std::function<ExpansionResult<ComptimeValue>(const hir::HirEvalQuoteExpr&, const std::function<ExpansionResult<ComptimeValue>(std::size_t)>&, const std::function<std::expected<std::vector<ComptimeValue>, core::Diagnostic>(const ComptimeValue&, hir::TypeId, core::SourceId, core::SourceRange)>&, core::SourceId, core::SourceRange)> EvalQuote;
            std::function<ExpansionResult<hir::TypeId>(const hir::HirConstructMetaTypeExpr&, std::span<const ComptimeValue>, core::SourceId, core::SourceRange)> ConstructMetaType;
    };

    class ComptimeEvaluator final : public ExpansionBudget
    {
        public:
            explicit ComptimeEvaluator(SemaSession& Session, ComptimeEvalHooks Hooks = {});

            void setHooks(ComptimeEvalHooks NewHooks);

            // Check whether a resolved callable target may be invoked at compile time (before body lookup).
            std::optional<core::Diagnostic> checkCallableEligibility(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId CallSource, core::SourceRange CallSpan, bool EmitDiag = false) const;

            ExpansionResult<EvalResult> evaluateExpr(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, EvalDestination Destination = {}, std::span<const hir::StmtTemporaryCleanup> StmtTemps = {});
            ExpansionResult<hir::ConstValId> evaluateExprToConstVal(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, hir::TypeId ExpectedType, core::SourceId Source, core::SourceRange Span, std::span<const hir::StmtTemporaryCleanup> StmtTemps = {});
            ExpansionResult<EvalResult> invokeFunction(const hir::HirFuncBody* Body, std::vector<PreparedArgument>&& Args, core::SourceId CallSource, core::SourceRange CallSpan, std::optional<ConstPtrVal> Destination = std::nullopt);
            ExpansionResult<hir::ConstValId> evaluateAndMaterialize(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, hir::TypeId ExpectedType, MaterializeTargetKind TargetKind, core::SourceId Source, core::SourceRange Span, std::span<const hir::StmtTemporaryCleanup> StmtTemps = {}, bool* OutAlreadyDiagnosed = nullptr);
            bool executeExpansionComptimeBlock(const hir::HirFuncBody* OwningBody, const hir::HirBlockStmt* Block, core::SourceId Source, core::SourceRange Span);
            std::optional<ComptimeValue> invokeDecoratorFunction(const hir::HirFuncBody* Body, std::span<const ComptimeValue> Args, core::SourceId CallSource, core::SourceRange CallSpan);
            ExpansionResult<bool> evaluateIterableElements(const hir::HirFuncBody* SetupBody, const hir::HirExpr* SourceExpr, hir::ResolvedMethodRef IterMethod, hir::TypeId IterType, hir::ResolvedMethodRef NextMethod, hir::TypeId OptionalType, hir::ResolvedMethodRef HasValueMethod, hir::ResolvedMethodRef TakeMethod, hir::TypeId ElementType, core::SourceId Source, core::SourceRange Span, bool Borrow, const std::function<bool(const ComptimeValue&)>& Visit);

            void beginExpansionBudgetScope(std::uint64_t PreviousSteps = 0) noexcept override;
            std::uint64_t endExpansionBudgetScope() noexcept override;
            std::optional<core::Diagnostic> consumeExpansionStep(core::SourceId Source, core::SourceRange Span) override;
            EvalBudgetCheckpoint saveBudget() const override;
            void restoreBudget(const EvalBudgetCheckpoint& Checkpoint) override;

            std::uint32_t beginLexicalBlockHeapScope() noexcept;
            std::uint32_t registerPersistentComptimeVar(std::uint64_t OuterComptimeVarKey, std::uint64_t ExpansionBoundary, hir::TypeId VarType, bool IsConst, core::SourceId Source, core::SourceRange Span);
            std::uint64_t replaceExpansionBoundary(std::uint64_t NewBoundary) noexcept
            {
                const auto Previous = ActiveExpansionBoundary;
                ActiveExpansionBoundary = NewBoundary;
                return Previous;
            }

            std::optional<core::Diagnostic> initializePersistent(std::uint64_t Key, const ComptimeValue& Value, core::SourceId Source, core::SourceRange Span);
            PersistentComptimeVarEntry persistentBinding(std::uint64_t OuterComptimeVarKey) const;
            std::expected<ComptimeValue, core::Diagnostic> readPersistentComptimeVarSnapshot(std::uint64_t OuterComptimeVarKey, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> commitPersistentWrite(std::uint64_t OuterComptimeVarKey, const InitializedDestination& Written, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> endLexicalBlockHeapScopeAndVerify(std::uint32_t BlockEpoch);

            const ComptimeAllocTable& allocTable() const noexcept
            {
                return Ledger;
            }

            ComptimeAllocTable& mutableAllocTable() noexcept
            {
                return Ledger;
            }

            const SandboxFileReader& fileReader() const noexcept;

        private:
            enum class ControlFlowKind : std::uint8_t
            {
                Normal,
                Return,
                Break,
                Continue,
            };

            struct ControlSignal
            {
                    ControlFlowKind Kind = ControlFlowKind::Normal;
                    std::uint32_t JumpTargetId = 0;
                    EvalResult ReturnValue;
            };

            void popEvaluationFrame(std::size_t FrameIdx, core::SourceId Source, core::SourceRange Span, bool PopBudget);
            std::size_t pushEvaluationFrame(const hir::HirFuncBody* OwningBody, core::SourceId Source, core::SourceRange Span);
            ExpansionResult<hir::ConstValId> evaluateConstantInFrame(const hir::HirFuncBody* OwningBody, const hir::HirExpr* Expr, hir::TypeId ExpectedType, std::optional<MaterializeTargetKind> TargetKind, core::SourceId Source, core::SourceRange Span, std::span<const hir::StmtTemporaryCleanup> StmtTemps, bool* OutAlreadyDiagnosed);
            std::optional<core::Diagnostic> stepAndCheckBudget(core::SourceId Source, core::SourceRange Span, std::uint64_t Count = 1U);
            std::optional<core::Diagnostic> checkOriginalSlotAccess(const ComptimeFrame& Frame, const ConstPtrVal& Address, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> checkProtectedAssignmentTargets(const ConstPtrVal& Address, core::SourceId Source, core::SourceRange Span) const;
            std::vector<std::uint32_t> collectLivePersistentRoots() const;

            std::expected<ConstPtrVal, core::Diagnostic> evalPlace(std::size_t FrameIdx, const hir::HirExpr* Expr, bool AllowUninitUnionLeaf = false);
            ExpansionResult<EvalResult> evalExprInFrame(std::size_t FrameIdx, const hir::HirExpr* Expr, EvalDestination Destination);
            ExpansionResult<EvalResult> evalPlaceReadExpr(std::size_t FrameIdx, const hir::HirExpr* Expr, const EvalDestination& Destination);
            ExpansionResult<EvalResult> evalSliceRangeExpr(std::size_t FrameIdx, const hir::HirSliceRangeExpr& SliceE, const EvalDestination& Destination);
            ExpansionResult<EvalResult> evalMoveSlotExpr(std::size_t FrameIdx, const hir::HirMoveSlotExpr& Move, const EvalDestination& Destination);
            ExpansionResult<EvalResult> evalMovePlaceExpr(std::size_t FrameIdx, const hir::HirMovePlaceExpr& MoveP, const EvalDestination& Destination);
            ExpansionResult<EvalResult> evalHeapNewExpr(std::size_t FrameIdx, const hir::HirHeapNewExpr& New, const EvalDestination& Destination);
            ExpansionResult<EvalResult> evalPlacementNewExpr(std::size_t FrameIdx, const hir::HirPlacementNewExpr& PlaceNew, const EvalDestination& Destination);
            ExpansionResult<EvalResult> evalHeapDeleteExpr(std::size_t FrameIdx, const hir::HirHeapDeleteExpr& Del);
            ExpansionResult<EvalResult> evalComptimeTypeQueryExpr(std::size_t FrameIdx, const hir::HirComptimeTypeQueryExpr& Query, const EvalDestination& Destination);
            ExpansionResult<ComptimeValue> evalValueInFrame(std::size_t FrameIdx, const hir::HirExpr* Expr);
            ExpansionResult<EvalResult> evalCallExpr(std::size_t FrameIdx, const hir::HirCallExpr& Call, EvalDestination Destination);
            ExpansionResult<EvalResult> evalIntrinsicCall(std::size_t FrameIdx, const hir::HirCallExpr& Call, const hir::HirIntrinsicCallTarget& Intrinsic, EvalDestination Destination);
            ExpansionResult<EvalResult> initializeValue(std::size_t FrameIdx, const hir::HirExpr* Arg, const ConstPtrVal& To, core::SourceId Src, core::SourceRange Spn);
            ExpansionResult<EvalResult> evalConstructExpr(std::size_t FrameIdx, const hir::HirConstructExpr& Ctor, EvalDestination Destination);
            ExpansionResult<ComptimeValue> applyBinaryOp(hir::HirBinaryOpKind Op, hir::TypeId ResultType, const ComptimeValue& LhsVal, const ComptimeValue& RhsVal, core::SourceId Src, core::SourceRange Spn);
            ExpansionResult<ComptimeValue> evalBinaryOp(std::size_t FrameIdx, const hir::HirBinaryArithExpr& Bin);
            ExpansionResult<ComptimeValue> evalUnaryOp(std::size_t FrameIdx, const hir::HirUnaryArithExpr& Un);
            std::expected<ComptimeValue, core::Diagnostic> arraySliceView(const ConstPtrVal& Place, hir::TypeId ArrayType, hir::TypeId SliceType, core::SourceId Src, core::SourceRange Spn);
            ExpansionResult<EvalResult> evalCastExpr(std::size_t FrameIdx, const hir::HirCastExpr& Cast, EvalDestination Destination);
            std::optional<core::Diagnostic> runCopyValue(std::size_t FrameIdx, const ConstPtrVal& SrcPtr, const ConstPtrVal& DstPtr, hir::TypeId Type, bool IsBaseSubobject, std::uint32_t OuterTargetAllocId, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> runDropInPlace(std::size_t FrameIdx, const ConstPtrVal& TargetPtr, hir::TypeId Type, bool CheckUnionNontrivial, core::SourceId Source, core::SourceRange Span, bool KeepTarget = false);
            std::optional<core::Diagnostic> executeAssignUpdate(std::size_t FrameIdx, const ConstPtrVal& TargetPtr, const hir::AssignmentUpdate& Update, EvalResult& RhsVal, const std::optional<ConstPtrVal>& RhsPlace, hir::TypeId TargetType, core::SourceId Source, core::SourceRange Span);

            ExpansionResult<ControlSignal> executeStmt(std::size_t FrameIdx, const hir::HirStmt* Stmt);
            ExpansionResult<ControlSignal> executeSlotInitStmt(std::size_t FrameIdx, const hir::HirSlotInitStmt& Init);
            bool assignmentTargetLive(std::size_t FrameIdx, const ConstPtrVal& Target, const hir::AssignmentPlan& Plan) const;
            ConstPtrVal selectAssignmentDestination(std::size_t FrameIdx, const PendingAssignmentDestination& Pending);
            ExpansionResult<ControlSignal> executeAssignStmt(std::size_t FrameIdx, const hir::HirAssignStmt& Assign);
            ExpansionResult<ControlSignal> executeExprStmt(std::size_t FrameIdx, const hir::HirExprStmt& ExprStmt);
            ExpansionResult<ControlSignal> executeIfStmt(std::size_t FrameIdx, const hir::HirIfStmt& If);
            ExpansionResult<ControlSignal> executeWhileStmt(std::size_t FrameIdx, const hir::HirWhileStmt& W);
            ExpansionResult<ControlSignal> executeDoWhileStmt(std::size_t FrameIdx, const hir::HirDoWhileStmt& DW);
            ExpansionResult<ControlSignal> executeForClassicStmt(std::size_t FrameIdx, const hir::HirForClassicStmt& For);
            ExpansionResult<ControlSignal> executeSwitchStmt(std::size_t FrameIdx, const hir::HirSwitchStmt& Sw);
            ExpansionResult<ControlSignal> executeReturnStmt(std::size_t FrameIdx, const hir::HirReturnStmt& Ret);
            ExpansionResult<ControlSignal> executeBlock(std::size_t FrameIdx, const hir::HirBlockStmt* Block, const std::function<std::optional<std::variant<core::Diagnostic, PendingExpansionWait>>()>& BeforeUnwind = {});
            std::optional<core::Diagnostic> cleanupStmtTemporaries(std::size_t FrameIdx, std::span<const hir::StmtTemporaryCleanup> Temps, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> unwindScopes(std::size_t FrameIdx, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope, bool IncludeStopScope, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> retireScopeLocals(std::size_t FrameIdx, hir::CleanupScopeId Scope, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> materializeStringBytes(const ComptimeValue& Val, std::string& Out, core::SourceId Source, core::SourceRange Span) const;
            std::expected<bool, core::Diagnostic> compareValuesEqual(const ComptimeValue& Left, const ComptimeValue& Right, core::SourceId Source, core::SourceRange Span) const;
            std::expected<std::optional<bool>, core::Diagnostic> comparePointers(hir::HirBinaryOpKind Op, const ConstPtrVal& Left, const ConstPtrVal& Right, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> verifySlotCleanupObligation(std::size_t FrameIdx, hir::LocalSlotId Slot, std::span<const hir::PartialMovePath> Exclusions, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> verifyNoLeakedFrameResources(std::uint32_t EpochMark);
            void cleanupUncommittedArgs(std::vector<PreparedArgument>& Args);
            const hir::HirFuncBody* resolveAndCheckBody(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, core::SourceId CallSource, core::SourceRange CallSpan, std::optional<core::Diagnostic>& OutError);

            SemaSession& Session;
            ComptimeEvalHooks Hooks;
            ComptimeAllocTable Ledger;
            ValueMaterializer Materializer;
            std::vector<EvalBudgetFrame> BudgetStack;
            std::uint64_t ExpansionSteps = 0;
            std::size_t ExpansionScopeDepth = 0;
            std::vector<LexicalBlockComptimeScope> LexicalBlockScopes;
            std::uint64_t ActiveExpansionBoundary = 0U;
            std::unordered_map<std::uint64_t, std::uint32_t> PersistentComptimeVarAllocIds;
            std::unordered_map<InstantiatedDeclKey, std::uint32_t, InstantiatedDeclKeyHash> ComptimeReadonlyCopySlots;
            std::deque<ComptimeFrame> CallStack;
    };
} // namespace ink::sema

#endif
