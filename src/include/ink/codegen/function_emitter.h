#ifndef INK_CODEGEN_FUNCTION_EMITTER_H
#define INK_CODEGEN_FUNCTION_EMITTER_H

#include "ink/codegen/abi_lowering.h"
#include "ink/codegen/global_data_emitter.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"

#include <llvm/ADT/STLFunctionalExtras.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Value.h>
#include <llvm/Support/Alignment.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ink::codegen
{
    class DebugInfoEmitter;
    class FunctionEmitter;

    class LexicalCleanupStack final
    {
        public:
            explicit LexicalCleanupStack(const hir::HirFuncBody& Body);

            void enterScope(hir::CleanupScopeId Scope);
            void recordDefer(hir::CleanupScopeId Scope, std::uint32_t ActionIndex);
            void leaveScope(hir::CleanupScopeId Scope);
            void emitCleanupChain(FunctionEmitter& Emitter, llvm::IRBuilder<>& IrBuilder, hir::CleanupScopeId FromScope, hir::CleanupScopeId StopBeforeScope);

        private:
            const hir::HirFuncBody& Body;
            std::vector<std::size_t> DeferPrefixEnds;
    };

    struct AssignmentAddress;

    struct ResultAddress
    {
            llvm::Value* Address = nullptr;
            llvm::Align GuaranteedAlign{1U};
            llvm::Value* InterfaceTable = nullptr;
            const AssignmentAddress* Pending = nullptr;
    };

    class FunctionEmitter final
    {
        public:
            FunctionEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, AbiLowering& Abi, GlobalDataEmitter& Globals, DebugInfoEmitter* DebugInfo = nullptr);

            llvm::Function* getOrDeclareFunction(hir::DefId FuncDef, const hir::MonomorphKey* Instance, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None, bool HasClosureEnvParam = false, frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Public, std::string_view LlvmNameOverride = {});
            bool emitFunctionBody(const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Public);
            bool emitGlobalAllocatorBridge(const sema::ResolvedGlobalAllocator& Allocator);
            bool emitPendingRuntimeThunks();
            bool emitPendingClosureAndFuncThunks();
            llvm::Function* getOrDeclareTrapFunction();
            llvm::Function* getOrDeclareRuntime(const hir::RuntimeEntry& Entry);
            const std::optional<core::Diagnostic>& error() const noexcept
            {
                return Error;
            }

        private:
            friend class LexicalCleanupStack;
            friend std::expected<void, core::Diagnostic> emitCheckedModules(llvm::Module&, sema::SemaSession&, const sema::SymbolMangler&, const sema::SemaCompileOutput&, std::span<const inkmeta::NativeProviderBinding>, DebugInfoEmitter*, std::vector<inkmeta::GeneratedLinkSymbol>*);

            bool checkFunctionBody(const hir::HirFuncBody& Body);
            bool emitDeclaredBody(llvm::Function& Fn, const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage);

            struct LoopJumpTargets
            {
                    llvm::BasicBlock* BreakBlock = nullptr;
                    llvm::BasicBlock* ContinueBlock = nullptr;
            };

            enum class ExpressionStatus : std::uint8_t
            {
                Value,
                Void,
                Terminated,
                Failed,
            };

            struct ExpressionResult
            {
                    ExpressionStatus Status;
                    llvm::Value* Value = nullptr;

                    ExpressionResult(llvm::Value* Value)
                        : Status(Value ? ExpressionStatus::Value : ExpressionStatus::Failed),
                          Value(Value)
                    {
                    }

                    ExpressionResult(ExpressionStatus Status)
                        : Status(Status)
                    {
                    }

                    bool stopsControlFlow() const noexcept
                    {
                        return Status == ExpressionStatus::Terminated || Status == ExpressionStatus::Failed;
                    }
            };

            void fail(core::SourceId Source, core::SourceRange Span, std::string Reason);
            void fail(const hir::HirExpr& Expr, std::string Reason);
            void fail(const hir::HirStmt& Stmt, std::string Reason);
            [[nodiscard]] ExpressionResult failExpression(const hir::HirExpr& Expr, std::string Reason);
            ResultAddress slotAddress(hir::LocalSlotId Slot) const noexcept;
            void allocateEntryFrameSlots(const hir::HirFuncBody& Body, const LoweredFuncAbi& LoweredAbi, llvm::Function& Fn, llvm::IRBuilder<>& EntryBuilder);
            void emitScope(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements, llvm::IRBuilder<>& Builder, llvm::function_ref<void()> BeforeCleanup);
            void emitBlock(const hir::HirBlockStmt* Block, llvm::IRBuilder<>& Builder, llvm::function_ref<void()> BeforeCleanup = {});
            void emitStmt(const hir::HirStmt* Stmt, llvm::IRBuilder<>& Builder);
            void emitDropFlagStore(hir::DropFlagId Flag, bool Value, llvm::IRBuilder<>& Builder) const;
            void emitSlotInit(const hir::HirSlotInitStmt& Init, llvm::IRBuilder<>& Builder);
            void emitAssign(const hir::HirAssignStmt& Assign, llvm::IRBuilder<>& Builder);
            bool emitUpdate(hir::TypeId Type, const hir::AssignmentUpdate& Update, ResultAddress Src, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            bool canEmit(const llvm::IRBuilder<>& Builder) const;
            void branchIfOpen(llvm::BasicBlock* Destination, llvm::IRBuilder<>& Builder) const;
            void emitLoopConditionBranch(const hir::HirExpr* Condition, std::span<const hir::StmtTemporaryCleanup> Temporaries, llvm::BasicBlock* BodyBB, llvm::BasicBlock* ExitBB, llvm::IRBuilder<>& Builder);
            void emitIf(const hir::HirIfStmt& If, llvm::IRBuilder<>& Builder);
            void emitWhile(const hir::HirWhileStmt& Loop, llvm::IRBuilder<>& Builder);
            void emitDoWhile(const hir::HirDoWhileStmt& Loop, llvm::IRBuilder<>& Builder);
            void emitForClassic(const hir::HirForClassicStmt& Loop, llvm::IRBuilder<>& Builder);
            void emitSwitch(const hir::HirSwitchStmt& Switch, llvm::IRBuilder<>& Builder);
            void emitSwitchDispatch(const hir::HirSwitchStmt& Switch, llvm::IRBuilder<>& Builder);
            void emitReturn(const hir::HirReturnStmt& Ret, llvm::IRBuilder<>& Builder);
            void emitJump(const hir::HirJumpStmt& Jump, llvm::IRBuilder<>& Builder);
            void emitTrap(hir::HirTrapKind TrapKind, llvm::IRBuilder<>& Builder);
            void emitTrapIf(llvm::Value* Condition, hir::HirTrapKind TrapKind, llvm::StringRef TrapName, llvm::StringRef ContinueName, llvm::IRBuilder<>& Builder);
            ResultAddress emitPlaceAddr(const hir::HirExpr* PlaceExpr, llvm::IRBuilder<>& Builder);
            ExpressionResult emitExpression(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder);
            ExpressionResult emitExpressionImpl(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitRvalue(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder);
            ExpressionResult emitConditional(const hir::HirConditionalExpr& Expr, bool AsPlace, llvm::IRBuilder<>& Builder, ResultAddress Dest = {});
            llvm::Value* emitUnaryArith(const hir::HirUnaryArithExpr& Expr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitBinaryArith(const hir::HirBinaryArithExpr& Expr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitBinaryOperation(hir::HirBinaryOpKind Op, hir::TypeId LhsType, hir::TypeId RhsType, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder);
            llvm::Value* emitFloatBinaryOp(hir::HirBinaryOpKind Op, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder);
            llvm::Value* emitGuardedDivRem(bool IsMod, bool IsSigned, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder);
            llvm::Value* emitGuardedShift(bool IsShl, bool IsSigned, const hir::SemType& RhsInfo, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder);
            llvm::Value* emitCast(const hir::HirCastExpr& Expr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitCheckCast(const hir::HirCheckCastExpr& Expr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitTypeDescEquals(llvm::Value* DescA, llvm::Value* DescB, llvm::IRBuilder<>& Builder);
            llvm::Value* emitLookupInterfaceInIndex(llvm::Value* IfaceIndexPtr, llvm::Value* TargetIfaceDesc, llvm::IRBuilder<>& Builder);
            llvm::Value* emitEffectiveInterfaceTable(llvm::Value* DataPtr, llvm::Value* StaticITablePtr, hir::TypeId TargetIface, llvm::IRBuilder<>& Builder);
            std::pair<llvm::Value*, llvm::Value*> emitLiveTypeMatch(llvm::Value* DataPtr, llvm::Value* StaticITable, hir::TypeId Source, hir::TypeId Target, llvm::IRBuilder<>& Builder);
            std::pair<llvm::Value*, llvm::Value*> emitDynamicTypeMatch(llvm::Value* LiveTypeDesc, llvm::Value* LiveIfaceIndex, hir::TypeId TargetElem, llvm::IRBuilder<>& Builder);
            llvm::Value* emitMakeInterfaceFatPtr(const hir::HirCastExpr& Expr, llvm::Value* SrcVal, llvm::IRBuilder<>& Builder);
            llvm::Value* emitParentInterfaceUpcast(const hir::HirCastExpr& Expr, llvm::Value* SrcVal, llvm::IRBuilder<>& Builder);
            llvm::Value* emitDynamicCastOrTest(const hir::HirCastExpr& Expr, bool IsTestOnly, llvm::IRBuilder<>& Builder);
            llvm::Value* emitDynamicCheckCast(const hir::HirCheckCastExpr& Expr, llvm::IRBuilder<>& Builder);
            void emitPolymorphicDrop(hir::TypeId Type, ResultAddress Addr, llvm::IRBuilder<>& Builder);
            void emitRollbackClassVptr(const hir::HirRollbackClassVptrStmt& Stmt, llvm::IRBuilder<>& Builder);
            bool emitMakeClosure(const hir::HirMakeClosureExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            llvm::Value* emitClosureToFuncPtr(const hir::HirCastExpr& Expr, llvm::IRBuilder<>& Builder);
            bool emitFuncNameToFuncValue(const hir::HirCastExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            bool emitFuncPtrToFuncValue(const hir::HirCastExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            bool emitEraseClosureToFuncValue(const hir::HirCastExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            bool emitForwardingCall(llvm::Function& WrapperFn, const LoweredFuncAbi& WrapperAbi, llvm::Value* TargetCallee, const hir::SemFuncSig& TargetSig, bool TargetHasClosureEnv, llvm::Value* EnvPtr, llvm::IRBuilder<>& Builder, llvm::function_ref<void(llvm::IRBuilder<>&)> AfterCallBeforeRet = {});
            ResultAddress temporaryStorage(hir::TypeId Type, llvm::StringRef Name);
            ResultAddress resolveDestination(const hir::HirDestination& Dest, llvm::IRBuilder<>& Builder);
            bool emitCopy(hir::TypeId Type, ResultAddress Src, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            void emitTemporaryCleanups(std::span<const hir::StmtTemporaryCleanup> Items, llvm::IRBuilder<>& Builder);
            void emitSlotCleanup(hir::LocalSlotId Slot, hir::DropFlagId Flag, std::span<const hir::PartialMovePath> Exclusions, llvm::IRBuilder<>& Builder);
            ExpressionResult emitCallPayload(const hir::HirCallPayload& Expr, const hir::HirExpr* Site, ResultAddress Receiver, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            llvm::Value* partialMoveIndex(const hir::PartialMoveStep& Step, llvm::IRBuilder<>& Builder);
            ResultAddress projectStorage(hir::TypeId& Type, ResultAddress Address, std::span<const hir::PartialMoveStep> Path, llvm::IRBuilder<>& Builder, bool CheckBounds);
            void emitDrop(hir::TypeId Type, ResultAddress Addr, llvm::IRBuilder<>& Builder, std::span<const hir::PartialMovePath> Exclusions = {});
            ResultAddress fieldAddress(hir::TypeId Type, ResultAddress Base, std::size_t Index, llvm::IRBuilder<>& Builder);
            bool emitConstruct(const hir::HirConstructExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            bool emitConstructPlan(const hir::HirExpr& Expr, const hir::ConstructPlan& Plan, std::span<const hir::HirExpr* const> Args, std::span<const std::uint32_t> Map, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            ExpressionResult emitNew(const hir::HirExpr& Expr, const hir::ConstructPlan& Plan, const hir::HirExpr* Placement, std::span<const hir::HirExpr* const> Args, std::span<const std::uint32_t> Map, llvm::IRBuilder<>& Builder);
            ExpressionResult emitDelete(const hir::HirHeapDeleteExpr& Expr, llvm::IRBuilder<>& Builder);
            ExpressionResult emitBuffer(const hir::HirCallExpr& Expr, const hir::HirIntrinsicCallTarget& Target, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            ExpressionResult emitComptimeTypeQuery(const hir::HirComptimeTypeQueryExpr& Expr, llvm::IRBuilder<>& Builder);
            ExpressionResult emitDynamicReflectQuery(const hir::HirDynamicReflectQueryExpr& Expr, llvm::IRBuilder<>& Builder);
            ExpressionResult emitOptionalResult(const hir::HirExpr& Expr, llvm::Value* Payload, llvm::Value* Engaged, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            ExpressionResult emitRuntimeReflectOp(const hir::HirCallExpr& Expr, const hir::HirIntrinsicCallTarget& Target, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            llvm::Function* getOrEmitRttiKeyEqHelper();
            llvm::Function* getOrEmitRttiStrEqHelper();
            llvm::Function* getOrEmitRttiFindFieldHelper();
            llvm::Function* getOrEmitRttiFindMethodHelper();
            llvm::Function* getOrEmitRttiFindTagHelper();
            llvm::Function* getOrEmitRttiHandleEqHelper();
            bool emitArrayConstruct(const hir::HirConstructExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            bool emitRange(std::uint64_t Count, llvm::Type* IndexType, llvm::IRBuilder<>& Builder, llvm::function_ref<bool(llvm::Value*)> EmitElement);
            ResultAddress emitArrayIndex(const hir::HirArrayOrSliceIndexExpr& Expr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitArrayView(const hir::HirCastExpr& Expr, llvm::IRBuilder<>& Builder);
            ResultAddress emitAggregateSource(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder);
            bool emitInto(const hir::HirExpr* Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            ExpressionResult emitCall(const hir::HirCallExpr& Expr, llvm::IRBuilder<>& Builder, ResultAddress Dest = {});
            llvm::Value* packComponent(ResultAddress Storage, const hir::PhysicalType& Component, llvm::IRBuilder<>& Builder);
            bool unpackComponent(llvm::Value* Value, ResultAddress Storage, const hir::PhysicalType& Component, llvm::IRBuilder<>& Builder);
            llvm::Value* packReturn(ResultAddress Storage, llvm::IRBuilder<>& Builder);
            bool unpackReturn(llvm::Value* Value, ResultAddress Storage, const hir::PhysicalType& Physical, llvm::IRBuilder<>& Builder);

            llvm::Value* convertStorageBoolToI1(llvm::Value* Val, llvm::IRBuilder<>& Builder) const;
            llvm::Value* convertI1ToStorageBool(llvm::Value* Val, llvm::IRBuilder<>& Builder) const;
            llvm::Align alignmentOfType(hir::TypeId Type) const noexcept;

            llvm::Module& LlvmMod;
            sema::SemaSession& Session;
            const sema::SymbolMangler& Mangler;
            AbiLowering& Abi;
            GlobalDataEmitter& Globals;
            DebugInfoEmitter* DebugInfo = nullptr;
            llvm::DISubprogram* CurrentSubprogram = nullptr;
            bool Failed = false;
            std::optional<core::Diagnostic> Error;

            struct CoroutineLoweringPlan;
            CoroutineLoweringPlan* Coroutine = nullptr;
            bool emitCoroutineBody(llvm::Function& Factory, const hir::HirFuncBody& Body);
            bool isTransferReservation(const hir::HirReservation& Reservation) const;
            void emitCoroutineReturn(const hir::HirReturnStmt* Return, llvm::IRBuilder<>& Builder);
            bool emitGeneratorNext(const hir::HirGeneratorNextExpr& Next, ResultAddress Dest, llvm::IRBuilder<>& Builder);
            ExpressionResult emitAwait(const hir::HirAwaitExpr& Await, bool AsPlace, llvm::IRBuilder<>& Builder);
            void emitYield(const hir::HirYieldStmt& Yield, llvm::IRBuilder<>& Builder);
            void emitCancellation(std::uint32_t Id, llvm::IRBuilder<>& Builder);
            void finishCoroutine(std::uint8_t Status, ResultAddress Value, hir::TypeId Type, llvm::IRBuilder<>& Builder);
            const hir::HirFuncBody* ActiveBody = nullptr;
            llvm::Function* AllocatorBridgeAlloc = nullptr;
            llvm::Function* AllocatorBridgeFree = nullptr;
            std::optional<LexicalCleanupStack> Cleanups;
            LoweredFuncAbi ActiveAbi;
            llvm::Function* ActiveFunction = nullptr;
            std::vector<ResultAddress> CurrentSlots;
            std::vector<llvm::Value*> CurrentDropFlagAllocas;
            std::unordered_map<std::uint32_t, LoopJumpTargets> JumpTargetsById;
    };
} // namespace ink::codegen

#endif
