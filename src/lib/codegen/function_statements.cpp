#include "ink/codegen/function_emitter.h"

#include <llvm/IR/Constants.h>

namespace ink::codegen
{
    void FunctionEmitter::emitScope(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements, llvm::IRBuilder<>& Builder, llvm::function_ref<void()> BeforeCleanup)
    {
        const auto CanContinue = [&]()
        {
            return !Failed && Builder.GetInsertBlock()->getTerminator() == nullptr;
        };
        Cleanups->enterScope(Scope);
        for (const hir::HirStmt* Stmt : Statements)
        {
            if (!CanContinue())
            {
                break;
            }
            emitStmt(Stmt, Builder);
        }

        // A statement expression consumes its result while the block's locals are still live.
        if (BeforeCleanup && CanContinue())
        {
            BeforeCleanup();
        }
        if (CanContinue() && Scope.valid() && Scope.Index < ActiveBody->CleanupScopes.size())
        {
            Cleanups->emitCleanupChain(*this, Builder, Scope, ActiveBody->CleanupScopes[Scope.Index].Parent);
        }
        Cleanups->leaveScope(Scope);
    }

    void FunctionEmitter::emitBlock(const hir::HirBlockStmt* Block, llvm::IRBuilder<>& Builder, llvm::function_ref<void()> BeforeCleanup)
    {
        if (Block != nullptr && !Failed && !Builder.GetInsertBlock()->getTerminator())
        {
            emitScope(Block->Scope, Block->Statements, Builder, BeforeCleanup);
        }
    }

    void FunctionEmitter::emitStmt(const hir::HirStmt* Stmt, llvm::IRBuilder<>& Builder)
    {
        if (Stmt == nullptr)
        {
            return;
        }
        switch (Stmt->kind())
        {
        case hir::HirStmtKind::Block:
            return emitBlock(static_cast<const hir::HirBlockStmt*>(Stmt), Builder);
        case hir::HirStmtKind::SlotInit:
            return emitSlotInit(static_cast<const hir::HirSlotInitStmt&>(*Stmt), Builder);
        case hir::HirStmtKind::Assign:
            return emitAssign(static_cast<const hir::HirAssignStmt&>(*Stmt), Builder);
        case hir::HirStmtKind::Expr:
            emitExpression(static_cast<const hir::HirExprStmt&>(*Stmt).Expr, Builder);
            return;
        case hir::HirStmtKind::SetDropFlag:
            {
                const auto& Set = static_cast<const hir::HirSetDropFlagStmt&>(*Stmt);
                if (Set.Flag.valid() && Set.Flag.Index < CurrentDropFlagAllocas.size())
                {
                    Builder.CreateAlignedStore(Builder.getInt1(Set.Value), CurrentDropFlagAllocas[Set.Flag.Index], llvm::Align(1U));
                }
                return;
            }
        case hir::HirStmtKind::If:
            return emitIf(static_cast<const hir::HirIfStmt&>(*Stmt), Builder);
        case hir::HirStmtKind::While:
            return emitWhile(static_cast<const hir::HirWhileStmt&>(*Stmt), Builder);
        case hir::HirStmtKind::DoWhile:
            return emitDoWhile(static_cast<const hir::HirDoWhileStmt&>(*Stmt), Builder);
        case hir::HirStmtKind::ForClassic:
            {
                const auto& Loop = static_cast<const hir::HirForClassicStmt&>(*Stmt);
                const auto EmitLoop = [&]()
                {
                    emitForClassic(Loop, Builder);
                };
                return emitScope(Loop.InitScope, Loop.InitStmts, Builder, EmitLoop);
            }
        case hir::HirStmtKind::Switch:
            {
                const auto& Switch = static_cast<const hir::HirSwitchStmt&>(*Stmt);
                if (Switch.IsStringSwitch)
                {
                    fail(Switch.source(), Switch.span(), "string switch lowering is not supported");
                    return;
                }
                const auto EmitSwitch = [&]()
                {
                    emitSwitch(Switch, Builder);
                };
                return emitScope(Switch.InitScope, Switch.InitStmts, Builder, EmitSwitch);
            }
        case hir::HirStmtKind::Return:
            return emitReturn(static_cast<const hir::HirReturnStmt&>(*Stmt), Builder);
        case hir::HirStmtKind::Break:
        case hir::HirStmtKind::Continue:
            return emitJump(static_cast<const hir::HirJumpStmt&>(*Stmt), Builder);
        case hir::HirStmtKind::DeferReg:
            {
                const auto& Defer = static_cast<const hir::HirDeferRegStmt&>(*Stmt);
                Cleanups->recordDefer(Defer.Scope, Defer.ActionIndex);
                return;
            }
        case hir::HirStmtKind::Unreachable:
            Builder.CreateUnreachable();
            return;
        default:
            fail(Stmt->source(), Stmt->span(), "unsupported HIR statement");
            return;
        }
    }

    void FunctionEmitter::emitSlotInit(const hir::HirSlotInitStmt& Init, llvm::IRBuilder<>& Builder)
    {
        if (!Init.Slot.valid() || Init.Slot.Index >= CurrentSlotAllocas.size() || !CurrentSlotAllocas[Init.Slot.Index])
        {
            Failed = true;
            return;
        }
        llvm::Value* SlotPtr = CurrentSlotAllocas[Init.Slot.Index];
        const llvm::Align SlotAlign = CurrentSlotAligns[Init.Slot.Index];
        llvm::Value* Val = emitRvalue(Init.InitValue, Builder);
        if (Val != nullptr && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            if (Val->getType() != Abi.lowerStorageType(ActiveBody->LocalSlots[Init.Slot.Index].Type))
            {
                Failed = true;
                return;
            }
            Builder.CreateAlignedStore(Val, SlotPtr, SlotAlign);
        }
    }

    void FunctionEmitter::emitAssign(const hir::HirAssignStmt& Assign, llvm::IRBuilder<>& Builder)
    {
        const ResultAddress Dest = emitPlaceAddr(Assign.Target, Builder);
        if (Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return;
        }
        if (Dest.Address == nullptr)
        {
            Failed = true;
            return;
        }
        // The RHS can alias the target. Preserve its address but fetch its value only after RHS evaluation.
        llvm::Value* Val = emitRvalue(Assign.Value, Builder);
        if (Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return;
        }
        if (Assign.isCompoundAssign() && Val != nullptr)
        {
            const auto Op = hir::compoundAssignToBinaryOp(Assign.Op);
            if (!Op)
            {
                Failed = true;
                return;
            }
            auto* Storage = Abi.lowerStorageType(Assign.Target->type());
            if (!Storage || !Storage->isSized())
            {
                Failed = true;
                return;
            }
            llvm::Value* Lhs = Builder.CreateAlignedLoad(Storage, Dest.Address, Dest.GuaranteedAlign);
            Val = emitBinaryOperation(hir::mapBinaryOp(*Op), Assign.Target->type(), Assign.Value->type(), Lhs, Val, Builder);
        }
        if (Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            if (Val == nullptr || Val->getType() != Abi.lowerStorageType(Assign.Target->type()))
            {
                Failed = true;
                return;
            }
            Builder.CreateAlignedStore(Val, Dest.Address, Dest.GuaranteedAlign);
        }
    }

    void FunctionEmitter::emitIf(const hir::HirIfStmt& If, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Value* CondVal = emitRvalue(If.Cond, Builder);
        if (CondVal == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return;
        }
        llvm::Value* CondI1 = convertStorageBoolToI1(CondVal, Builder);
        llvm::BasicBlock* ThenBB = llvm::BasicBlock::Create(Ctx, "if.then", ActiveFunction);
        llvm::BasicBlock* ElseBB = If.ElseBlock != nullptr ? llvm::BasicBlock::Create(Ctx, "if.else", ActiveFunction) : nullptr;
        llvm::BasicBlock* MergeBB = llvm::BasicBlock::Create(Ctx, "if.end", ActiveFunction);

        Builder.CreateCondBr(CondI1, ThenBB, ElseBB != nullptr ? ElseBB : MergeBB);

        Builder.SetInsertPoint(ThenBB);
        emitBlock(If.ThenBlock, Builder);
        if (Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(MergeBB);
        }

        if (ElseBB != nullptr)
        {
            Builder.SetInsertPoint(ElseBB);
            emitBlock(If.ElseBlock, Builder);
            if (Builder.GetInsertBlock()->getTerminator() == nullptr)
            {
                Builder.CreateBr(MergeBB);
            }
        }

        Builder.SetInsertPoint(MergeBB);
    }

    void FunctionEmitter::emitWhile(const hir::HirWhileStmt& Loop, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::BasicBlock* CondBB = llvm::BasicBlock::Create(Ctx, "while.cond", ActiveFunction);
        llvm::BasicBlock* BodyBB = llvm::BasicBlock::Create(Ctx, "while.body", ActiveFunction);
        llvm::BasicBlock* ExitBB = llvm::BasicBlock::Create(Ctx, "while.end", ActiveFunction);

        Builder.CreateBr(CondBB);
        Builder.SetInsertPoint(CondBB);
        llvm::Value* CondVal = emitRvalue(Loop.Cond, Builder);
        if (CondVal != nullptr && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateCondBr(convertStorageBoolToI1(CondVal, Builder), BodyBB, ExitBB);
        }

        JumpTargetsById[Loop.LoopTargetId] = LoopJumpTargets{ExitBB, CondBB, Loop.OuterScope};
        Builder.SetInsertPoint(BodyBB);
        emitBlock(Loop.BodyBlock, Builder);
        if (Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(CondBB);
        }
        JumpTargetsById.erase(Loop.LoopTargetId);

        Builder.SetInsertPoint(ExitBB);
    }

    void FunctionEmitter::emitDoWhile(const hir::HirDoWhileStmt& Loop, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::BasicBlock* BodyBB = llvm::BasicBlock::Create(Ctx, "do.body", ActiveFunction);
        llvm::BasicBlock* CondBB = llvm::BasicBlock::Create(Ctx, "do.cond", ActiveFunction);
        llvm::BasicBlock* ExitBB = llvm::BasicBlock::Create(Ctx, "do.end", ActiveFunction);

        Builder.CreateBr(BodyBB);
        JumpTargetsById[Loop.LoopTargetId] = LoopJumpTargets{ExitBB, CondBB, Loop.OuterScope};
        Builder.SetInsertPoint(BodyBB);
        emitBlock(Loop.BodyBlock, Builder);
        if (Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(CondBB);
        }
        JumpTargetsById.erase(Loop.LoopTargetId);

        Builder.SetInsertPoint(CondBB);
        llvm::Value* CondVal = emitRvalue(Loop.Cond, Builder);
        if (CondVal != nullptr && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateCondBr(convertStorageBoolToI1(CondVal, Builder), BodyBB, ExitBB);
        }

        Builder.SetInsertPoint(ExitBB);
    }

    void FunctionEmitter::emitForClassic(const hir::HirForClassicStmt& Loop, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::BasicBlock* CondBB = llvm::BasicBlock::Create(Ctx, "for.cond", ActiveFunction);
        llvm::BasicBlock* BodyBB = llvm::BasicBlock::Create(Ctx, "for.body", ActiveFunction);
        llvm::BasicBlock* StepBB = llvm::BasicBlock::Create(Ctx, "for.step", ActiveFunction);
        llvm::BasicBlock* ExitBB = llvm::BasicBlock::Create(Ctx, "for.end", ActiveFunction);

        Builder.CreateBr(CondBB);
        Builder.SetInsertPoint(CondBB);
        if (Loop.Cond != nullptr)
        {
            llvm::Value* CondVal = emitRvalue(Loop.Cond, Builder);
            if (CondVal != nullptr && Builder.GetInsertBlock()->getTerminator() == nullptr)
            {
                Builder.CreateCondBr(convertStorageBoolToI1(CondVal, Builder), BodyBB, ExitBB);
            }
        }
        else
        {
            Builder.CreateBr(BodyBB);
        }

        JumpTargetsById[Loop.LoopTargetId] = LoopJumpTargets{ExitBB, StepBB, Loop.InitScope};
        Builder.SetInsertPoint(BodyBB);
        emitBlock(Loop.BodyBlock, Builder);
        if (Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(StepBB);
        }
        JumpTargetsById.erase(Loop.LoopTargetId);

        Builder.SetInsertPoint(StepBB);
        if (Loop.StepBlock != nullptr)
        {
            emitBlock(Loop.StepBlock, Builder);
        }
        if (Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(CondBB);
        }

        Builder.SetInsertPoint(ExitBB);
    }

    void FunctionEmitter::emitSwitch(const hir::HirSwitchStmt& Switch, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Value* Scrutinee = emitRvalue(Switch.Scrutinee, Builder);
        if (Scrutinee == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return;
        }

        if (!Scrutinee->getType()->isIntegerTy())
        {
            fail(Switch.source(), Switch.span(), "switch scrutinee must have integer storage");
            return;
        }
        const hir::SemType& ScrutInfo = Session.typeTable().get(Switch.Scrutinee->type());
        const bool IsSigned = hir::isSignedIntegerType(ScrutInfo);
        llvm::BasicBlock* ExitBB = llvm::BasicBlock::Create(Ctx, "switch.end", ActiveFunction);
        llvm::BasicBlock* DefaultBB = Switch.DefaultBlock != nullptr ? llvm::BasicBlock::Create(Ctx, "switch.default", ActiveFunction) : ExitBB;

        std::vector<llvm::BasicBlock*> ArmBBs;
        ArmBBs.reserve(Switch.Arms.size());
        for (std::size_t I = 0U; I < Switch.Arms.size(); ++I)
        {
            ArmBBs.push_back(llvm::BasicBlock::Create(Ctx, "switch.arm." + std::to_string(I), ActiveFunction));
        }

        // Build dispatch chain supporting both single values and closed ranges.
        for (std::size_t I = 0U; I < Switch.Arms.size(); ++I)
        {
            for (const hir::HirSwitchPattern& Pat : Switch.Arms[I].Patterns)
            {
                llvm::Value* MatchCond = nullptr;
                if (Pat.Kind == hir::SwitchPatternKind::SingleValue)
                {
                    llvm::Constant* C = Globals.lowerConstantValue(Pat.LowOrSingle, Switch.Scrutinee->type());
                    if (!C || C->getType() != Scrutinee->getType())
                    {
                        Failed = true;
                        return;
                    }
                    MatchCond = Builder.CreateICmpEQ(Scrutinee, C, "sw.eq");
                }
                else
                {
                    llvm::Constant* Lo = Globals.lowerConstantValue(Pat.LowOrSingle, Switch.Scrutinee->type());
                    llvm::Constant* Hi = Globals.lowerConstantValue(Pat.HighBound, Switch.Scrutinee->type());
                    if (!Lo || !Hi || Lo->getType() != Scrutinee->getType() || Hi->getType() != Scrutinee->getType())
                    {
                        Failed = true;
                        return;
                    }
                    llvm::Value* Ge = IsSigned ? Builder.CreateICmpSGE(Scrutinee, Lo) : Builder.CreateICmpUGE(Scrutinee, Lo);
                    llvm::Value* Le = IsSigned ? Builder.CreateICmpSLE(Scrutinee, Hi) : Builder.CreateICmpULE(Scrutinee, Hi);
                    MatchCond = Builder.CreateAnd(Ge, Le, "sw.inrange");
                }
                llvm::BasicBlock* NextTestBB = llvm::BasicBlock::Create(Ctx, "switch.next", ActiveFunction);
                Builder.CreateCondBr(MatchCond, ArmBBs[I], NextTestBB);
                Builder.SetInsertPoint(NextTestBB);
            }
        }
        Builder.CreateBr(DefaultBB);

        JumpTargetsById[Switch.SwitchTargetId] = LoopJumpTargets{ExitBB, nullptr, Switch.ScrutineeScope};
        for (std::size_t I = 0U; I < Switch.Arms.size(); ++I)
        {
            Builder.SetInsertPoint(ArmBBs[I]);
            emitBlock(Switch.Arms[I].Body, Builder);
            if (Builder.GetInsertBlock()->getTerminator() == nullptr)
            {
                Builder.CreateBr(ExitBB);
            }
        }
        if (Switch.DefaultBlock != nullptr)
        {
            Builder.SetInsertPoint(DefaultBB);
            emitBlock(Switch.DefaultBlock, Builder);
            if (Builder.GetInsertBlock()->getTerminator() == nullptr)
            {
                Builder.CreateBr(ExitBB);
            }
        }
        JumpTargetsById.erase(Switch.SwitchTargetId);

        Builder.SetInsertPoint(ExitBB);
    }

    void FunctionEmitter::emitReturn(const hir::HirReturnStmt& Ret, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* RetVal = nullptr;
        if (Ret.Value != nullptr)
        {
            RetVal = emitExpression(Ret.Value, Builder).Value;
            if (Builder.GetInsertBlock()->getTerminator() != nullptr)
            {
                return;
            }
        }

        Cleanups->emitCleanupChain(*this, Builder, Ret.FromScope, {});
        if (Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return;
        }

        if (ActiveFunction->getReturnType()->isVoidTy())
        {
            if (RetVal)
            {
                Failed = true;
                return;
            }
            Builder.CreateRetVoid();
        }
        else if (RetVal != nullptr)
        {
            if (Abi.isBoolCAbiReturn(ActiveBody->Signature.ReturnType, ActiveAbi.Physical))
            {
                RetVal = convertStorageBoolToI1(RetVal, Builder);
            }
            if (RetVal->getType() != ActiveFunction->getReturnType())
            {
                Failed = true;
                return;
            }
            Builder.CreateRet(RetVal);
        }
        else
        {
            Failed = true;
            Builder.CreateUnreachable();
        }
    }

    void FunctionEmitter::emitJump(const hir::HirJumpStmt& Jump, llvm::IRBuilder<>& Builder)
    {
        const auto It = JumpTargetsById.find(Jump.TargetLoopOrSwitchId);
        if (It == JumpTargetsById.end())
        {
            Failed = true;
            return;
        }
        // Deferred bodies may introduce more targets and rehash the table.
        auto* Dest = Jump.kind() == hir::HirStmtKind::Continue ? It->second.ContinueBlock : It->second.BreakBlock;
        if (!Dest)
        {
            Failed = true;
            return;
        }
        Cleanups->emitCleanupChain(*this, Builder, Jump.FromScope, Jump.TargetScope);
        if (Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(Dest);
        }
    }
} // namespace ink::codegen
