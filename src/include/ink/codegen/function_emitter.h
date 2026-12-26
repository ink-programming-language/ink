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

    struct ResultAddress
    {
            llvm::Value* Address = nullptr;
            llvm::Align GuaranteedAlign{1U};
            llvm::Value* InterfaceTable = nullptr;
    };

    class FunctionEmitter final
    {
        public:
            FunctionEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, AbiLowering& Abi, GlobalDataEmitter& Globals);

            llvm::Function* getOrDeclareFunction(hir::DefId FuncDef, const hir::MonomorphKey* Instance, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage, std::uint32_t WrapLayerDepth = 0, hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None, bool HasClosureEnvParam = false, frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Public);
            bool emitFunctionBody(const hir::HirFuncBody& Body, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Public);
            llvm::Function* getOrDeclareTrapFunction();
            const std::optional<core::Diagnostic>& error() const noexcept
            {
                return Error;
            }

        private:
            friend class LexicalCleanupStack;
            friend std::expected<void, core::Diagnostic> emitCheckedModules(llvm::Module&, sema::SemaSession&, const sema::SymbolMangler&, const sema::SemaCompileOutput&);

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
            bool canEmit(const llvm::IRBuilder<>& Builder) const;
            void branchIfOpen(llvm::BasicBlock* Destination, llvm::IRBuilder<>& Builder) const;
            void emitLoopConditionBranch(const hir::HirExpr* Condition, llvm::BasicBlock* BodyBB, llvm::BasicBlock* ExitBB, llvm::IRBuilder<>& Builder);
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
            ExpressionResult emitConditional(const hir::HirConditionalExpr& Expr, bool AsPlace, llvm::IRBuilder<>& Builder);
            llvm::Value* emitUnaryArith(const hir::HirUnaryArithExpr& Expr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitBinaryArith(const hir::HirBinaryArithExpr& Expr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitBinaryOperation(hir::HirBinaryOpKind Op, hir::TypeId LhsType, hir::TypeId RhsType, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder);
            llvm::Value* emitFloatBinaryOp(hir::HirBinaryOpKind Op, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder);
            llvm::Value* emitGuardedDivRem(bool IsMod, bool IsSigned, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder);
            llvm::Value* emitGuardedShift(bool IsShl, bool IsSigned, const hir::SemType& RhsInfo, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder);
            llvm::Value* emitCast(const hir::HirCastExpr& Expr, llvm::IRBuilder<>& Builder);
            llvm::Value* emitCheckCast(const hir::HirCheckCastExpr& Expr, llvm::IRBuilder<>& Builder);
            ExpressionResult emitCall(const hir::HirCallExpr& Expr, llvm::IRBuilder<>& Builder);

            llvm::Value* convertStorageBoolToI1(llvm::Value* Val, llvm::IRBuilder<>& Builder) const;
            llvm::Value* convertI1ToStorageBool(llvm::Value* Val, llvm::IRBuilder<>& Builder) const;
            llvm::Align alignmentOfType(hir::TypeId Type) const noexcept;

            llvm::Module& LlvmMod;
            sema::SemaSession& Session;
            const sema::SymbolMangler& Mangler;
            AbiLowering& Abi;
            GlobalDataEmitter& Globals;
            bool Failed = false;
            std::optional<core::Diagnostic> Error;

            const hir::HirFuncBody* ActiveBody = nullptr;
            std::optional<LexicalCleanupStack> Cleanups;
            LoweredFuncAbi ActiveAbi;
            llvm::Function* ActiveFunction = nullptr;
            std::vector<ResultAddress> CurrentSlots;
            std::vector<llvm::Value*> CurrentDropFlagAllocas;
            std::unordered_map<std::uint32_t, LoopJumpTargets> JumpTargetsById;
    };
} // namespace ink::codegen

#endif
