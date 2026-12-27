#ifndef INK_HIR_HIR_BUILDER_H
#define INK_HIR_HIR_BUILDER_H

#include "ink/hir/hir_arena.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/types.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace ink::hir
{
    class HirBuilder;

    enum class SlotBindingKind : std::uint8_t
    {
        Value,
        Reference,
    };

    enum class BoundsCheckMode : std::uint8_t
    {
        Checked,
        Unchecked,
    };

    enum class PackedAccess : std::uint8_t
    {
        Aligned,
        UnalignedPacked,
    };

    enum class SwitchDomainKind : std::uint8_t
    {
        Scalar,
        String,
    };

    enum class SwitchExhaustiveness : std::uint8_t
    {
        Partial,
        FullDomain,
    };

    struct HirSlotDesc
    {
            LocalSlotKind Kind = LocalSlotKind::LocalVar;
            core::Name Name = core::NAME_None;
            TypeId Type;
            Qualifier Mutability = Qualifier::Const;
            SlotBindingKind BindingKind = SlotBindingKind::Value;
            core::SourceRange Span;
            CleanupScopeId DeclarationScope;
            std::uint64_t AllowLintMask = 0;
            std::uint64_t OuterComptimeVarKey = 0;
    };

    class MutableHirFuncBody final
    {
        public:
            MutableHirFuncBody(const MutableHirFuncBody&) = delete;
            MutableHirFuncBody& operator=(const MutableHirFuncBody&) = delete;
            MutableHirFuncBody(MutableHirFuncBody&& Other) noexcept;
            MutableHirFuncBody& operator=(MutableHirFuncBody&&) = delete;
            ~MutableHirFuncBody();

            bool isValid() const noexcept;
            const HirFunctionHeader& header() const noexcept;
            CleanupScopeId paramCleanupScope() const noexcept;
            const HirBlockStmt* rootBlock() const noexcept;
            std::span<const HirStmt* const> blockStatements(const HirBlockStmt* Block) const noexcept;
            std::span<const HirAssignStmt* const> assignStmts() const noexcept;
            const HirLocalSlot& slot(LocalSlotId Slot) const noexcept;
            std::uint32_t slotCount() const noexcept;
            std::uint32_t scopeCount() const noexcept;
            HirCleanupScopeMeta scope(CleanupScopeId Scope) const noexcept;
            std::span<const HirCleanupAction> scopeActions(CleanupScopeId Scope) const noexcept;

            LocalSlotId allocateAssignmentTemporary(const HirAssignStmt& Assign);
            DropFlagId allocateDropFlagForSlot(LocalSlotId Slot);
            DropFlagId allocateStandaloneDropFlag();
            std::uint32_t registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action);
            void replaceCleanupAction(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action);
            const HirStmt* buildSetDropFlag(DropFlagId Flag, bool Value, core::SourceId Source, core::SourceRange Span, HirOriginId Origin);
            const HirExpr* buildCast(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceId Source, core::SourceRange Span, HirOriginId Origin, TypeId TestedTargetType = {});
            void prependStmtToBlock(const HirBlockStmt* Block, const HirStmt* Stmt);
            void prependStmtToSwitchInit(const HirSwitchStmt* SwitchStmt, const HirStmt* Stmt);
            void prependStmtToForInit(const HirForClassicStmt* ForStmt, const HirStmt* Stmt);
            void patchAssignStmt(const HirAssignStmt* Assign, AssignmentMode Mode, const AssignmentPlan& Plan, std::span<const StmtTemporaryCleanup> StmtTemporaries);
            const HirCoroutineInfo* coroutineInfo() const noexcept;
            std::size_t suspendPointCount() const noexcept;
            void setSuspendPoint(std::uint32_t SuspendId, const HirSuspendPoint& Point);
            void patchReturnTransfer(const HirReturnStmt* ReturnStmt, ReturnTransferKind TransferKind, ResolvedMethodRef CopyCtor = {});

        private:
            friend class HirBuilder;

            MutableHirFuncBody(HirBuilder& Owner, std::uint64_t Serial) noexcept;
            void verifyActive() const noexcept;

            std::uint64_t BuildSerial = 0;
            HirBuilder* Builder = nullptr;
    };

    class HirBuilder final
    {
        public:
            using OriginResolver = std::function<HirOriginId(core::SourceId, core::SourceRange, HirOriginId)>;

            HirBuilder(HirArena& Arena, TypeTable& Types, OriginResolver ResolveOrigin = {});
            ~HirBuilder();
            HirBuilder(const HirBuilder&) = delete;
            HirBuilder& operator=(const HirBuilder&) = delete;
            HirBuilder(HirBuilder&&) = delete;
            HirBuilder& operator=(HirBuilder&&) = delete;

            CleanupScopeId beginFunction(const HirFunctionHeader& Header, std::optional<HirCoroutineInfo> Coroutine = std::nullopt);
            void setHandleCtor(ResolvedMethodRef Ctor);
            bool beginDeserializedFunction(const HirFunctionHeader& Header, std::uint32_t ScopeCount, CleanupScopeId ParamCleanupScope);
            void defineDeserializedCleanupScope(CleanupScopeId Scope, CleanupScopeId Parent, CleanupScopeFlags Flags, std::span<const HirCleanupAction> Actions);
            void setCurrentSource(core::SourceId Source, HirOriginId Origin) noexcept;
            core::SourceId currentSource() const noexcept;
            HirOriginId currentOrigin() const noexcept;
            LocalSlotId allocateSlot(const HirSlotDesc& Desc);
            DropFlagId allocateDropFlagForSlot(LocalSlotId Slot);
            DropFlagId allocateStandaloneDropFlag();
            void setDeserializedDropFlagCount(std::uint32_t Count) noexcept;
            void bindDeserializedSlotDropFlag(LocalSlotId Slot, DropFlagId Flag) noexcept;

            CleanupScopeId pushCleanupScope(CleanupScopeId Parent, CleanupScopeFlags Flags = CleanupScopeFlags::None);
            std::uint32_t registerCleanupAction(CleanupScopeId Scope, const HirCleanupAction& Action);
            void replaceCleanupAction(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action);

            const HirExpr* buildConstVal(ConstValId Value, TypeId Type, PlaceCategory Category, core::SourceRange Span);
            const HirExpr* buildSlotRef(LocalSlotId Slot, TypeId Type, PlaceCategory Category, core::SourceRange Span);
            const HirExpr* buildGlobalRef(DefId GlobalDef, const MonomorphKey* HostInstance, TypeId Type, PlaceCategory Category, core::SourceRange Span);
            const HirExpr* buildFuncRef(DefId FuncDef, const MonomorphKey* InstanceKey, TypeId Type, core::SourceRange Span);
            const HirExpr* buildFieldAccess(const HirExpr* Base, std::uint32_t FieldIndex, TypeId FieldType, PlaceCategory Category, PackedAccess Access, core::SourceRange Span);
            const HirExpr* buildTupleElement(const HirExpr* Base, std::uint32_t ElementIndex, TypeId ElementType, PlaceCategory Category, PackedAccess Access, core::SourceRange Span);
            const HirExpr* buildArrayOrSliceIndex(const HirExpr* Base, const HirExpr* IndexExpr, TypeId ElementType, PlaceCategory Category, BoundsCheckMode BoundsCheck, PackedAccess Access, core::SourceRange Span);
            const HirExpr* buildSliceRange(const HirExpr* Base, const HirExpr* StartExpr, const HirExpr* EndExpr, bool Inclusive, TypeId SliceType, core::SourceRange Span);
            const HirExpr* buildDeref(const HirExpr* PtrExpr, TypeId PointeeType, PlaceCategory Category, core::SourceRange Span);
            const HirExpr* buildBindRef(const HirExpr* TargetPlace, Qualifier Qual, TypeId RefType, core::SourceRange Span);
            const HirExpr* buildAddressOf(const HirExpr* PlaceExpr, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr = false);
            const HirExpr* buildMoveSlot(LocalSlotId Slot, TypeId Type, core::SourceRange Span, std::span<const PartialMoveStep> PartialMovePath = {});
            const HirExpr* buildUnaryArith(HirUnaryOpKind Op, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildBinaryArith(HirBinaryOpKind Op, const HirExpr* Lhs, const HirExpr* Rhs, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildShortCircuitLogical(HirLogicalOpKind Op, const HirExpr* Lhs, const HirExpr* Rhs, core::SourceRange Span);
            const HirExpr* buildCast(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span, TypeId TestedTargetType = {});
            const HirExpr* buildCheckCast(const HirExpr* Operand, TypeId TargetType, core::SourceRange Span);
            const HirExpr* buildCall(const HirCallDesc& Descriptor);
            void registerReservation(const HirReservation& Reservation);
            const HirAwaitExpr* buildAwait(const HirExpr* Operand, LocalSlotId TaskSlot, TypeId ResultType, PlaceCategory Category, core::SourceRange Span);
            const HirGeneratorNextExpr* buildGeneratorNext(LocalSlotId SelfSlot, ResolvedMethodRef TaskCtor, ResolvedMethodRef EmptyCtor, ResolvedMethodRef ValueCtor, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildConstruct(const ConstructPlan& Plan, HirDestination Destination, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, core::SourceRange Span, ConstructArrayMode ArrayMode = ConstructArrayMode::Elements, std::span<const HirArrayProjection> ArrayProjections = {});
            const HirExpr* buildHeapNew(const ConstructPlan& Plan, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span);
            const HirExpr* buildPlacementNew(const ConstructPlan& Plan, const HirExpr* PlacementAddr, std::span<const HirExpr* const> OrderedEvalArgs, std::span<const std::uint32_t> ParamToEvalOrderMap, TypeId PtrType, core::SourceRange Span, bool IsDirectUnionFieldAddr = false);
            const HirExpr* buildHeapDelete(const HirExpr* PtrExpr, core::SourceRange Span);
            const HirExpr* buildMovePlace(const HirExpr* PlaceExpr, TypeId ValueType, core::SourceRange Span);
            const HirExpr* buildExplicitDeinit(const HirExpr* PlaceExpr, core::SourceRange Span);
            const HirExpr* buildMakeClosure(TypeId ClosureType, HirDestination Destination, std::span<const HirExpr* const> CaptureInits, core::SourceRange Span);
            const HirExpr* buildDynamicReflectQuery(DynamicReflectQueryKind QueryKind, const HirExpr* Operand, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildEvalQuote(frontend::ast::CodeSlotKind SlotKind, std::uint32_t QuoteTemplateId, std::span<const HirQuoteArg> OrderedArgs, TypeId ResultType, core::SourceRange Span);
            const HirExpr* buildConstructMetaType(const HirConstructMetaTypeDesc& Descriptor);
            const HirExpr* buildMetaTypeIs(const HirExpr* LhsTypeExpr, const HirExpr* RhsTypeExpr, core::SourceRange Span);
            const HirExpr* buildComptimeTypeQuery(ComptimeTypeQueryKind QueryKind, const HirExpr* TypeExpr, TypeId ResultType, std::uint32_t QueryingModuleIndex, std::optional<std::uint32_t> TemplateDefModuleIndex, core::SourceRange Span);
            const HirExpr* buildCompileDiag(bool IsWarning, const HirExpr* MessageExpr, core::SourceRange Span);
            const HirExpr* buildConditional(const HirExpr* Cond, const HirExpr* ThenExpr, const HirExpr* ElseExpr, TypeId ResultType, PlaceCategory Category, PackedAccess Access, core::SourceRange Span);
            const HirExpr* buildStmtExpr(const HirBlockStmt* Block, const HirExpr* ResultExpr, core::SourceRange Span);
            const HirExpr* buildTrap(HirTrapKind TrapKind, TypeId ResultType, core::SourceRange Span);

            const HirBlockStmt* buildBlock(CleanupScopeId Scope, std::span<const HirStmt* const> Statements, core::SourceRange Span, std::uint32_t BreakTargetId = 0);
            const HirStmt* buildSlotInit(LocalSlotId Slot, const HirExpr* InitValue, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, bool RetainDirectBorrow = false);
            const HirStmt* buildAssign(AssignmentMode Mode, const HirExpr* Target, const HirExpr* Value, TypeId OriginalSourceType, const AssignmentPlan& Plan, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, std::optional<HirBinaryOpKind> CompoundOp = std::nullopt, PlaceCategory OriginalSourceCategory = PlaceCategory::Rvalue, bool BorrowsOwnedSubobject = false);
            const HirStmt* buildExprStmt(const HirExpr* Expr, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span);
            const HirStmt* buildSetDropFlag(DropFlagId Flag, bool Value, core::SourceRange Span);
            const HirStmt* buildIf(const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, const HirBlockStmt* ThenBlock, const HirBlockStmt* ElseBlock, core::SourceRange Span);
            const HirStmt* buildSwitch(CleanupScopeId InitScope, std::span<const HirStmt* const> InitStmts, CleanupScopeId ScrutineeScope, const HirExpr* Scrutinee, SwitchDomainKind Domain, SwitchExhaustiveness Exhaustiveness, std::span<const HirSwitchArm> Arms, const HirBlockStmt* DefaultBlock, std::uint32_t SwitchTargetId, core::SourceRange Span);
            const HirStmt* buildWhile(CleanupScopeId OuterScope, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, const HirBlockStmt* BodyBlock, std::uint32_t LoopId, core::SourceRange Span);
            const HirStmt* buildDoWhile(CleanupScopeId OuterScope, const HirBlockStmt* BodyBlock, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, std::uint32_t LoopId, core::SourceRange Span);
            const HirStmt* buildForClassic(CleanupScopeId InitScope, std::span<const HirStmt* const> InitStmts, const HirExpr* Cond, std::span<const StmtTemporaryCleanup> CondTemporaries, bool CondIsLiteralTrue, const HirBlockStmt* BodyBlock, const HirBlockStmt* StepBlock, std::uint32_t LoopId, core::SourceRange Span);
            const HirYieldStmt* buildYield(const HirExpr* Value, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span);
            const HirStmt* buildReturn(CleanupScopeId FromScope, const HirExpr* Value, std::span<const StmtTemporaryCleanup> StmtTemporaries, core::SourceRange Span, ReturnTransferKind TransferKind = ReturnTransferKind::DirectOrCopy, ResolvedMethodRef CopyCtor = {});
            const HirStmt* buildJump(JumpKind Kind, CleanupScopeId FromScope, CleanupScopeId TargetScope, std::uint32_t TargetLoopOrSwitchId, core::SourceRange Span);
            const HirStmt* buildDeferReg(CleanupScopeId Scope, std::uint32_t ActionIndex, core::SourceRange Span);
            const HirStmt* buildRollbackClassVptr(LocalSlotId SelfSlot, TypeId TargetBaseClass, core::SourceRange Span);
            const HirStmt* buildUnreachable(core::SourceRange Span);

            MutableHirFuncBody sealBeforeFlow(const HirBlockStmt* RootBlock);
            const HirFuncBody* finalizeAfterFlow(MutableHirFuncBody&& MutableBody);
            const HirFuncBody* finishDeserializedFunction(const HirBlockStmt* RootBlock);
            void abandonDraft() noexcept;

        private:
            friend class MutableHirFuncBody;

            enum class DraftPhase : std::uint8_t
            {
                Idle,
                Building,
                FlowPatching,
                Deserializing,
            };

            bool hasCleanupScope(CleanupScopeId Scope) const noexcept;
            void requireBuildOrDeserializePhase() const noexcept;
            void requireBuildingPhase() const noexcept;
            void requireDeserializingPhase() const noexcept;

            template <HirExprKind Kind>
            auto* createExpr(TypeId Type, core::SourceRange Span, PlaceCategory Category = PlaceCategory::Rvalue, PackedAccess Access = PackedAccess::Aligned);

            template <HirStmtKind Kind>
            auto* createStmt(core::SourceRange Span);

            const HirExpr* createCastNode(HirCastKind CastKind, const HirExpr* Operand, TypeId ResultType, core::SourceId Source, core::SourceRange Span, HirOriginId Origin, TypeId TestedTargetType);
            const HirStmt* createSetDropFlagNode(DropFlagId Flag, bool Value, core::SourceId Source, core::SourceRange Span, HirOriginId Origin);
            DropFlagId allocateDropFlagForSlotImpl(LocalSlotId Slot);
            DropFlagId allocateStandaloneDropFlagImpl();
            std::uint32_t registerCleanupActionImpl(CleanupScopeId Scope, const HirCleanupAction& Action);
            void replaceCleanupActionImpl(CleanupScopeId Scope, std::uint32_t ActionIndex, const HirCleanupAction& Action);

            std::span<const PartialMovePath> deepCopyPartialMovePaths(std::span<const PartialMovePath> Paths);
            std::span<const StmtTemporaryCleanup> deepCopyStmtTemporaries(std::span<const StmtTemporaryCleanup> Temporaries);
            HirCleanupAction deepCopyCleanupAction(const HirCleanupAction& Action);
            AssignmentUpdate deepCopyAssignmentUpdate(const AssignmentUpdate& Update);
            AssignmentPlan deepCopyAssignmentPlan(const AssignmentPlan& Plan);
            ConstructPlan deepCopyConstructPlan(const ConstructPlan& Plan);
            SemFuncSig deepCopyFuncSig(const SemFuncSig& Sig);
            HirSuspendPoint deepCopySuspendPoint(const HirSuspendPoint& Point);
            void beginDraft(const HirFunctionHeader& Header, DraftPhase NewPhase);
            bool ownsMutableNodes(const HirBlockStmt* RootBlock) const;
            const HirFuncBody* freezeDraft();
            void resetDraftState() noexcept;
            HirOriginId originFor(core::SourceRange Span) const;

            // The writable slice belongs to an arena node, never to the caller.
            struct PendingStatements
            {
                    std::span<const HirStmt* const>* Slice = nullptr;
                    std::vector<const HirStmt*> Values;
            };

            void bindStatements(const HirStmt* Node, std::span<const HirStmt* const>& Slice, std::span<const HirStmt* const> Values);
            void prependStatement(const HirStmt* Node, const HirStmt* Stmt);

            std::uint64_t BuildSerial = 0;
            DraftPhase Phase = DraftPhase::Idle;
            HirFuncBody DraftStorage;

            HirArena& Arena;
            TypeTable& Types;
            OriginResolver ResolveOrigin;
            std::optional<HirCoroutinePlan> CurrentCoroutinePlan;
            std::vector<HirReservation> PendingReservations;
            std::vector<std::optional<HirSuspendPoint>> PendingSuspendPoints;
            core::SourceId CurrentSource;
            HirOriginId CurrentOrigin;
            std::deque<HirLocalSlot> PendingSlots;
            std::uint32_t PendingDropFlags = 0;
            std::deque<std::vector<HirCleanupAction>> PendingScopeActions;
            std::deque<HirCleanupScopeMeta> PendingScopes;
            std::vector<bool> DefinedDeserializedScopes;
            std::unordered_map<const HirStmt*, std::span<const HirStmt* const>*> StatementSlices;
            std::unordered_map<const HirStmt*, PendingStatements> MutatedStatements;
            std::vector<const HirStmt*> MutatedStatementOrder;
            std::unordered_map<const HirAssignStmt*, HirAssignStmt*> MutableAssignNodes;
            std::vector<const HirAssignStmt*> PendingAssignOrder;
            std::unordered_map<const HirReturnStmt*, HirReturnStmt*> MutableReturnNodes;
    };
} // namespace ink::hir

#endif
