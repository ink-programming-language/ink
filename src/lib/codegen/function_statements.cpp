#include "ink/codegen/function_emitter.h"

#include "ink/codegen/debug_info_emitter.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"

#include <llvm/IR/CFG.h>
#include <llvm/IR/Constants.h>

namespace ink::codegen
{
    namespace
    {
        bool enterBlockOrErase(llvm::BasicBlock* Block, llvm::IRBuilder<>& Builder)
        {
            if (llvm::pred_empty(Block))
            {
                Block->eraseFromParent();
                return false;
            }
            Builder.SetInsertPoint(Block);
            return true;
        }
    } // namespace

    void FunctionEmitter::emitScope(hir::CleanupScopeId Scope, std::span<const hir::HirStmt* const> Statements, llvm::IRBuilder<>& Builder, llvm::function_ref<void()> BeforeCleanup)
    {
        Cleanups->enterScope(Scope);
        for (const hir::HirStmt* Stmt : Statements)
        {
            if (!canEmit(Builder))
            {
                break;
            }
            emitStmt(Stmt, Builder);
        }

        // A statement expression consumes its result while the block's locals are still live.
        if (BeforeCleanup && canEmit(Builder))
        {
            BeforeCleanup();
        }
        if (canEmit(Builder) && Scope.valid() && Scope.Index < ActiveBody->CleanupScopes.size())
        {
            Cleanups->emitCleanupChain(*this, Builder, Scope, ActiveBody->CleanupScopes[Scope.Index].Parent);
        }
        Cleanups->leaveScope(Scope);
    }

    void FunctionEmitter::emitBlock(const hir::HirBlockStmt* Block, llvm::IRBuilder<>& Builder, llvm::function_ref<void()> BeforeCleanup)
    {
        INK_RETURN_IF(!Block || !canEmit(Builder));
        if (Block->BreakTargetId == 0U)
        {
            return emitScope(Block->Scope, Block->Statements, Builder, BeforeCleanup);
        }

        // An unrolled loop binds a separate block exit for the whole group and for each iteration.
        if (JumpTargetsById.contains(Block->BreakTargetId))
        {
            fail(*Block, "duplicate active block break target");
            return;
        }
        auto* Exit = llvm::BasicBlock::Create(Builder.getContext(), "block.end", ActiveFunction);
        JumpTargetsById.emplace(Block->BreakTargetId, LoopJumpTargets{Exit, nullptr});
        emitScope(Block->Scope, Block->Statements, Builder, BeforeCleanup);
        JumpTargetsById.erase(Block->BreakTargetId);
        branchIfOpen(Exit, Builder);
        enterBlockOrErase(Exit, Builder);
    }

    void FunctionEmitter::emitStmt(const hir::HirStmt* Stmt, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(Stmt == nullptr);
        if (DebugInfo != nullptr && DebugInfo->enabled() && CurrentSubprogram != nullptr)
        {
            if (auto* Loc = DebugInfo->locationFor(CurrentSubprogram, Stmt->source(), Stmt->span(), Stmt->origin()))
            {
                Builder.SetCurrentDebugLocation(Loc);
            }
        }
        switch (Stmt->kind())
        {
        case hir::HirStmtKind::Block:
            return emitBlock(hir::cast<hir::HirBlockStmt>(Stmt), Builder);
        case hir::HirStmtKind::SlotInit:
            return emitSlotInit(*hir::cast<hir::HirSlotInitStmt>(Stmt), Builder);
        case hir::HirStmtKind::Assign:
            return emitAssign(*hir::cast<hir::HirAssignStmt>(Stmt), Builder);
        case hir::HirStmtKind::Expr:
            {
                const auto& ExprStmt = *hir::cast<hir::HirExprStmt>(Stmt);
                emitExpression(ExprStmt.Expr, Builder);
                emitTemporaryCleanups(ExprStmt.StmtTemporaries, Builder);
                return;
            }
        case hir::HirStmtKind::SetDropFlag:
            {
                const auto& Set = *hir::cast<hir::HirSetDropFlagStmt>(Stmt);
                return emitDropFlagStore(Set.Flag, Set.Value, Builder);
            }
        case hir::HirStmtKind::If:
            return emitIf(*hir::cast<hir::HirIfStmt>(Stmt), Builder);
        case hir::HirStmtKind::While:
            return emitWhile(*hir::cast<hir::HirWhileStmt>(Stmt), Builder);
        case hir::HirStmtKind::DoWhile:
            return emitDoWhile(*hir::cast<hir::HirDoWhileStmt>(Stmt), Builder);
        case hir::HirStmtKind::ForClassic:
            {
                const auto& Loop = *hir::cast<hir::HirForClassicStmt>(Stmt);
                const auto EmitLoop = [&]()
                {
                    emitForClassic(Loop, Builder);
                };
                return emitScope(Loop.InitScope, Loop.InitStmts, Builder, EmitLoop);
            }
        case hir::HirStmtKind::Switch:
            {
                const auto& Switch = *hir::cast<hir::HirSwitchStmt>(Stmt);
                const auto EmitSwitch = [&]()
                {
                    emitSwitch(Switch, Builder);
                };
                return emitScope(Switch.InitScope, Switch.InitStmts, Builder, EmitSwitch);
            }
        case hir::HirStmtKind::Yield:
            return emitYield(*hir::cast<hir::HirYieldStmt>(Stmt), Builder);
        case hir::HirStmtKind::Return:
            return emitReturn(*hir::cast<hir::HirReturnStmt>(Stmt), Builder);
        case hir::HirStmtKind::Break:
        case hir::HirStmtKind::Continue:
            return emitJump(*hir::cast<hir::HirJumpStmt>(Stmt), Builder);
        case hir::HirStmtKind::DeferReg:
            {
                const auto& Defer = *hir::cast<hir::HirDeferRegStmt>(Stmt);
                if (Defer.Scope.Index >= ActiveBody->CleanupScopes.size() || Defer.ActionIndex >= ActiveBody->CleanupScopes[Defer.Scope.Index].Actions.size() || ActiveBody->CleanupScopes[Defer.Scope.Index].Actions[Defer.ActionIndex].Kind != hir::CleanupActionKind::DeferStmtBlock)
                {
                    fail(Defer, "defer registration must identify a deferred statement");
                    return;
                }
                Cleanups->recordDefer(Defer.Scope, Defer.ActionIndex);
                return;
            }
        case hir::HirStmtKind::RollbackClassVptr:
            emitRollbackClassVptr(*hir::cast<hir::HirRollbackClassVptrStmt>(Stmt), Builder);
            return;
        case hir::HirStmtKind::Unreachable:
            Builder.CreateUnreachable();
            return;
        default:
            fail(*Stmt, "unsupported HIR statement");
            return;
        }
    }

    void FunctionEmitter::emitDropFlagStore(hir::DropFlagId Flag, bool Value, llvm::IRBuilder<>& Builder) const
    {
        if (Flag.valid() && Flag.Index < CurrentDropFlagAllocas.size() && CurrentDropFlagAllocas[Flag.Index])
        {
            Builder.CreateAlignedStore(Builder.getInt1(Value), CurrentDropFlagAllocas[Flag.Index], llvm::Align(1U));
        }
    }

    void FunctionEmitter::emitSlotInit(const hir::HirSlotInitStmt& Init, llvm::IRBuilder<>& Builder)
    {
        const ResultAddress Addr = slotAddress(Init.Slot);
        if (!Addr.Address)
        {
            fail(Init, "invalid local slot in slot initialization");
            return;
        }
        INK_RETURN_IF(!emitInto(Init.InitValue, Addr, Builder));
        const auto& Slot = ActiveBody->LocalSlots[Init.Slot.Index];
        emitDropFlagStore(Slot.DropFlag, true, Builder);
        emitTemporaryCleanups(Init.StmtTemporaries, Builder);
    }

    void FunctionEmitter::branchIfOpen(llvm::BasicBlock* Destination, llvm::IRBuilder<>& Builder) const
    {
        if (canEmit(Builder))
        {
            Builder.CreateBr(Destination);
        }
    }

    void FunctionEmitter::emitLoopConditionBranch(const hir::HirExpr* Condition, std::span<const hir::StmtTemporaryCleanup> Temporaries, llvm::BasicBlock* BodyBB, llvm::BasicBlock* ExitBB, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* CondVal = emitRvalue(Condition, Builder);
        INK_RETURN_IF(!CondVal);
        llvm::Value* CondI1 = convertStorageBoolToI1(CondVal, Builder);
        emitTemporaryCleanups(Temporaries, Builder);
        INK_RETURN_IF(!canEmit(Builder));
        // Constant-true loops have no exit edge unless the body branches out.
        if (const auto* CondConst = llvm::dyn_cast<llvm::ConstantInt>(CondI1); CondConst != nullptr && CondConst->isOne())
        {
            Builder.CreateBr(BodyBB);
            return;
        }
        Builder.CreateCondBr(CondI1, BodyBB, ExitBB);
    }

    void FunctionEmitter::emitIf(const hir::HirIfStmt& If, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Value* CondVal = emitRvalue(If.Cond, Builder);
        INK_RETURN_IF(!CondVal);
        llvm::Value* CondI1 = convertStorageBoolToI1(CondVal, Builder);
        emitTemporaryCleanups(If.CondTemporaries, Builder);
        INK_RETURN_IF(!canEmit(Builder));
        llvm::BasicBlock* ThenBB = llvm::BasicBlock::Create(Ctx, "if.then", ActiveFunction);
        llvm::BasicBlock* ElseBB = If.ElseBlock != nullptr ? llvm::BasicBlock::Create(Ctx, "if.else", ActiveFunction) : nullptr;
        llvm::BasicBlock* MergeBB = llvm::BasicBlock::Create(Ctx, "if.end", ActiveFunction);

        Builder.CreateCondBr(CondI1, ThenBB, ElseBB != nullptr ? ElseBB : MergeBB);

        Builder.SetInsertPoint(ThenBB);
        emitBlock(If.ThenBlock, Builder);
        branchIfOpen(MergeBB, Builder);

        if (ElseBB != nullptr)
        {
            Builder.SetInsertPoint(ElseBB);
            emitBlock(If.ElseBlock, Builder);
            branchIfOpen(MergeBB, Builder);
        }

        enterBlockOrErase(MergeBB, Builder);
    }

    void FunctionEmitter::emitWhile(const hir::HirWhileStmt& Loop, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::BasicBlock* CondBB = llvm::BasicBlock::Create(Ctx, "while.cond", ActiveFunction);
        llvm::BasicBlock* BodyBB = llvm::BasicBlock::Create(Ctx, "while.body", ActiveFunction);
        llvm::BasicBlock* ExitBB = llvm::BasicBlock::Create(Ctx, "while.end", ActiveFunction);

        Builder.CreateBr(CondBB);
        Builder.SetInsertPoint(CondBB);
        emitLoopConditionBranch(Loop.Cond, Loop.CondTemporaries, BodyBB, ExitBB, Builder);

        JumpTargetsById[Loop.LoopTargetId] = LoopJumpTargets{ExitBB, CondBB};
        Builder.SetInsertPoint(BodyBB);
        emitBlock(Loop.BodyBlock, Builder);
        branchIfOpen(CondBB, Builder);
        JumpTargetsById.erase(Loop.LoopTargetId);

        enterBlockOrErase(ExitBB, Builder);
    }

    void FunctionEmitter::emitDoWhile(const hir::HirDoWhileStmt& Loop, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::BasicBlock* BodyBB = llvm::BasicBlock::Create(Ctx, "do.body", ActiveFunction);
        llvm::BasicBlock* CondBB = llvm::BasicBlock::Create(Ctx, "do.cond", ActiveFunction);
        llvm::BasicBlock* ExitBB = llvm::BasicBlock::Create(Ctx, "do.end", ActiveFunction);

        Builder.CreateBr(BodyBB);
        JumpTargetsById[Loop.LoopTargetId] = LoopJumpTargets{ExitBB, CondBB};
        Builder.SetInsertPoint(BodyBB);
        emitBlock(Loop.BodyBlock, Builder);
        branchIfOpen(CondBB, Builder);
        JumpTargetsById.erase(Loop.LoopTargetId);

        if (enterBlockOrErase(CondBB, Builder))
        {
            emitLoopConditionBranch(Loop.Cond, Loop.CondTemporaries, BodyBB, ExitBB, Builder);
        }

        enterBlockOrErase(ExitBB, Builder);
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
            emitLoopConditionBranch(Loop.Cond, Loop.CondTemporaries, BodyBB, ExitBB, Builder);
        }
        else
        {
            Builder.CreateBr(BodyBB);
        }

        JumpTargetsById[Loop.LoopTargetId] = LoopJumpTargets{ExitBB, StepBB};
        Builder.SetInsertPoint(BodyBB);
        emitBlock(Loop.BodyBlock, Builder);
        branchIfOpen(StepBB, Builder);
        JumpTargetsById.erase(Loop.LoopTargetId);

        if (enterBlockOrErase(StepBB, Builder))
        {
            emitBlock(Loop.StepBlock, Builder);
            branchIfOpen(CondBB, Builder);
        }

        enterBlockOrErase(ExitBB, Builder);
    }

    void FunctionEmitter::emitSwitch(const hir::HirSwitchStmt& Switch, llvm::IRBuilder<>& Builder)
    {
        const bool HasDistinctScrutineeScope = Switch.ScrutineeScope.valid() && Switch.ScrutineeScope != Switch.InitScope && Switch.ScrutineeScope.Index < ActiveBody->CleanupScopes.size();
        INK_RETURN_IF(!HasDistinctScrutineeScope, emitSwitchDispatch(Switch, Builder));
        const auto Dispatch = [&]()
        {
            emitSwitchDispatch(Switch, Builder);
        };
        emitScope(Switch.ScrutineeScope, {}, Builder, Dispatch);
    }

    void FunctionEmitter::emitSwitchDispatch(const hir::HirSwitchStmt& Switch, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Value* Scrutinee = emitRvalue(Switch.Scrutinee, Builder);
        INK_RETURN_IF(!Scrutinee);

        if (Switch.IsStringSwitch ? Switch.Scrutinee->type() != Session.typeTable().builtinString() : !Scrutinee->getType()->isIntegerTy())
        {
            fail(Switch, "switch scrutinee storage disagrees with the switch domain");
            return;
        }
        hir::TypeId EffectiveScrutType = Switch.Scrutinee->type();
        if (const hir::TypeLayout* ScrutLayout = Session.layoutTable().findLayout(EffectiveScrutType); ScrutLayout != nullptr && ScrutLayout->EnumStorageType.valid())
        {
            EffectiveScrutType = ScrutLayout->EnumStorageType;
        }
        const hir::SemType& ScrutInfo = Session.typeTable().get(EffectiveScrutType);
        const bool IsSigned = hir::isSignedIntegerType(ScrutInfo);
        const bool EmitDefaultBody = Switch.DefaultBlock != nullptr && !Switch.CasesCoverFullDomain;
        llvm::BasicBlock* ExitBB = llvm::BasicBlock::Create(Ctx, "switch.end", ActiveFunction);
        llvm::BasicBlock* DefaultBB = EmitDefaultBody ? llvm::BasicBlock::Create(Ctx, "switch.default", ActiveFunction) : (Switch.CasesCoverFullDomain ? llvm::BasicBlock::Create(Ctx, "switch.unreachable", ActiveFunction) : ExitBB);

        std::vector<llvm::BasicBlock*> ArmBBs;
        ArmBBs.reserve(Switch.Arms.size());
        unsigned SingleCaseCount = 0U;
        bool HasRangePattern = false;
        for (std::size_t I = 0U; I < Switch.Arms.size(); ++I)
        {
            ArmBBs.push_back(llvm::BasicBlock::Create(Ctx, "switch.arm." + std::to_string(I), ActiveFunction));
            for (const hir::HirSwitchPattern& Pat : Switch.Arms[I].Patterns)
            {
                if (Pat.Kind == hir::SwitchPatternKind::SingleValue)
                {
                    ++SingleCaseCount;
                }
                else
                {
                    HasRangePattern = true;
                }
            }
        }

        llvm::BasicBlock* RangeDispatchBB = HasRangePattern ? llvm::BasicBlock::Create(Ctx, "switch.ranges", ActiveFunction) : DefaultBB;
        if (Switch.IsStringSwitch)
        {
            if (HasRangePattern)
            {
                fail(Switch, "a string case must be a single value");
                return;
            }
            for (std::size_t I = 0U; I < Switch.Arms.size(); ++I)
            {
                for (const auto& Pat : Switch.Arms[I].Patterns)
                {
                    auto* Constant = Globals.lowerConstantValue(Pat.LowOrSingle, EffectiveScrutType);
                    auto* Match = Constant ? emitBinaryOperation(hir::HirBinaryOpKind::Eq, EffectiveScrutType, EffectiveScrutType, Scrutinee, Constant, Builder) : nullptr;
                    if (!Match)
                    {
                        fail(Switch, "invalid string switch case");
                        return;
                    }
                    auto* Next = llvm::BasicBlock::Create(Ctx, "switch.string.next", ActiveFunction);
                    Builder.CreateCondBr(convertStorageBoolToI1(Match, Builder), ArmBBs[I], Next);
                    Builder.SetInsertPoint(Next);
                }
            }
            Builder.CreateBr(DefaultBB);
        }
        else if (SingleCaseCount > 0U)
        {
            llvm::SwitchInst* Sw = Builder.CreateSwitch(Scrutinee, RangeDispatchBB, SingleCaseCount);
            for (std::size_t I = 0U; I < Switch.Arms.size(); ++I)
            {
                for (const hir::HirSwitchPattern& Pat : Switch.Arms[I].Patterns)
                {
                    if (Pat.Kind != hir::SwitchPatternKind::SingleValue)
                    {
                        continue;
                    }
                    llvm::Constant* C = Globals.lowerConstantValue(Pat.LowOrSingle, Switch.Scrutinee->type());
                    auto* IntConst = llvm::dyn_cast_or_null<llvm::ConstantInt>(C);
                    if (IntConst == nullptr || IntConst->getType() != Scrutinee->getType())
                    {
                        fail(Switch, "switch case constant must match integer scrutinee type");
                        return;
                    }
                    Sw->addCase(IntConst, ArmBBs[I]);
                }
            }
        }
        else
        {
            Builder.CreateBr(RangeDispatchBB);
        }

        if (HasRangePattern)
        {
            Builder.SetInsertPoint(RangeDispatchBB);
            for (std::size_t I = 0U; I < Switch.Arms.size(); ++I)
            {
                for (const hir::HirSwitchPattern& Pat : Switch.Arms[I].Patterns)
                {
                    if (Pat.Kind == hir::SwitchPatternKind::SingleValue)
                    {
                        continue;
                    }
                    llvm::Constant* Lo = Globals.lowerConstantValue(Pat.LowOrSingle, Switch.Scrutinee->type());
                    llvm::Constant* Hi = Globals.lowerConstantValue(Pat.HighBound, Switch.Scrutinee->type());
                    if (!Lo || !Hi || Lo->getType() != Scrutinee->getType() || Hi->getType() != Scrutinee->getType())
                    {
                        fail(Switch, "switch range bounds must match integer scrutinee type");
                        return;
                    }
                    llvm::Value* Ge = IsSigned ? Builder.CreateICmpSGE(Scrutinee, Lo) : Builder.CreateICmpUGE(Scrutinee, Lo);
                    llvm::Value* Le = IsSigned ? Builder.CreateICmpSLE(Scrutinee, Hi) : Builder.CreateICmpULE(Scrutinee, Hi);
                    llvm::Value* MatchCond = Builder.CreateAnd(Ge, Le, "sw.inrange");
                    llvm::BasicBlock* NextTestBB = llvm::BasicBlock::Create(Ctx, "switch.next", ActiveFunction);
                    Builder.CreateCondBr(MatchCond, ArmBBs[I], NextTestBB);
                    Builder.SetInsertPoint(NextTestBB);
                }
            }
            Builder.CreateBr(DefaultBB);
        }

        JumpTargetsById[Switch.SwitchTargetId] = LoopJumpTargets{ExitBB, nullptr};
        for (std::size_t I = 0U; I < Switch.Arms.size(); ++I)
        {
            Builder.SetInsertPoint(ArmBBs[I]);
            emitBlock(Switch.Arms[I].Body, Builder);
            branchIfOpen(ExitBB, Builder);
        }
        if (EmitDefaultBody)
        {
            Builder.SetInsertPoint(DefaultBB);
            emitBlock(Switch.DefaultBlock, Builder);
            branchIfOpen(ExitBB, Builder);
        }
        else if (Switch.CasesCoverFullDomain)
        {
            Builder.SetInsertPoint(DefaultBB);
            Builder.CreateUnreachable();
        }
        JumpTargetsById.erase(Switch.SwitchTargetId);

        enterBlockOrErase(ExitBB, Builder);
    }

    void FunctionEmitter::emitReturn(const hir::HirReturnStmt& Ret, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(Coroutine, emitCoroutineReturn(&Ret, Builder));
        const bool Aggregate = ActiveAbi.HasSretParam || ActiveAbi.Physical.ReturnRole == hir::LoweredReturnRole::DirectAggregate;
        const auto Result = slotAddress(hir::LocalSlotId{0U});
        llvm::Value* RetVal = nullptr;
        if (Aggregate)
        {
            if (!Ret.Value || !Result.Address || Ret.Value->type() != ActiveBody->Signature.ReturnType)
            {
                fail(Ret, "missing or incompatible aggregate result");
                return;
            }
            const bool Ok = Ret.CopyCtorMethod.valid() ? emitCopy(Ret.Value->type(), emitPlaceAddr(Ret.Value, Builder), Result, Builder) : emitInto(Ret.Value, Result, Builder);
            INK_RETURN_IF(!canEmit(Builder));
            if (!Ok)
            {
                fail(Ret, "cannot initialize aggregate return slot");
                return;
            }
            if (Ret.TransferKind == hir::ReturnTransferKind::ImplicitMove && Ret.Value->kind() == hir::HirExprKind::SlotRef)
            {
                const auto Source = hir::cast<hir::HirSlotRefExpr>(Ret.Value)->Slot;
                if (Source.Index < ActiveBody->LocalSlots.size())
                {
                    emitDropFlagStore(ActiveBody->LocalSlots[Source.Index].DropFlag, false, Builder);
                }
            }
        }
        else if (Ret.Value != nullptr)
        {
            const auto Res = emitExpression(Ret.Value, Builder);
            INK_RETURN_IF(Res.stopsControlFlow());
            RetVal = Res.Value;
        }

        emitTemporaryCleanups(Ret.StmtTemporaries, Builder);
        INK_RETURN_IF(!canEmit(Builder));
        Cleanups->emitCleanupChain(*this, Builder, Ret.FromScope, {});
        INK_RETURN_IF(!canEmit(Builder));

        if (ActiveAbi.Physical.ReturnRole == hir::LoweredReturnRole::DirectAggregate)
        {
            RetVal = packReturn(Result, Builder);
        }
        if (ActiveFunction->getReturnType()->isVoidTy())
        {
            if (RetVal)
            {
                fail(Ret, "void function cannot return a value");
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
                fail(Ret, "return value LLVM type mismatches function signature");
                return;
            }
            Builder.CreateRet(RetVal);
        }
        else
        {
            fail(Ret, "non-void function missing return value");
            Builder.CreateUnreachable();
        }
    }

    void FunctionEmitter::emitJump(const hir::HirJumpStmt& Jump, llvm::IRBuilder<>& Builder)
    {
        const auto It = JumpTargetsById.find(Jump.TargetLoopOrSwitchId);
        if (It == JumpTargetsById.end())
        {
            fail(Jump, "missing loop or switch target for jump");
            return;
        }
        // Deferred bodies may introduce more targets and rehash the table.
        auto* Dest = Jump.kind() == hir::HirStmtKind::Continue ? It->second.ContinueBlock : It->second.BreakBlock;
        if (!Dest)
        {
            fail(Jump, "jump target does not support requested break/continue edge");
            return;
        }
        Cleanups->emitCleanupChain(*this, Builder, Jump.FromScope, Jump.TargetScope);
        branchIfOpen(Dest, Builder);
    }
} // namespace ink::codegen
