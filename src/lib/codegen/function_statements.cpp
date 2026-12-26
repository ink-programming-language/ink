#include "ink/codegen/function_emitter.h"

#include "ink/hir/hir_visitor.h"

#include <llvm/IR/CFG.h>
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
        if (Block == nullptr || Failed || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return;
        }
        if (Block->BreakTargetId != 0U)
        {
            fail(Block->source(), Block->span(), "labeled block break lowering is not supported");
            return;
        }
        emitScope(Block->Scope, Block->Statements, Builder, BeforeCleanup);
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
            return emitBlock(hir::cast<hir::HirBlockStmt>(Stmt), Builder);
        case hir::HirStmtKind::SlotInit:
            return emitSlotInit(*hir::cast<hir::HirSlotInitStmt>(Stmt), Builder);
        case hir::HirStmtKind::Assign:
            return emitAssign(*hir::cast<hir::HirAssignStmt>(Stmt), Builder);
        case hir::HirStmtKind::Expr:
            {
                const auto& ExprStmt = *hir::cast<hir::HirExprStmt>(Stmt);
                if (!ExprStmt.StmtTemporaries.empty())
                {
                    fail(ExprStmt.source(), ExprStmt.span(), "statement temporary cleanup lowering is not supported");
                    return;
                }
                emitExpression(ExprStmt.Expr, Builder);
                return;
            }
        case hir::HirStmtKind::SetDropFlag:
            {
                const auto& Set = *hir::cast<hir::HirSetDropFlagStmt>(Stmt);
                if (Set.Flag.valid() && Set.Flag.Index < CurrentDropFlagAllocas.size())
                {
                    Builder.CreateAlignedStore(Builder.getInt1(Set.Value), CurrentDropFlagAllocas[Set.Flag.Index], llvm::Align(1U));
                }
                return;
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
            return emitReturn(*hir::cast<hir::HirReturnStmt>(Stmt), Builder);
        case hir::HirStmtKind::Break:
        case hir::HirStmtKind::Continue:
            return emitJump(*hir::cast<hir::HirJumpStmt>(Stmt), Builder);
        case hir::HirStmtKind::DeferReg:
            {
                const auto& Defer = *hir::cast<hir::HirDeferRegStmt>(Stmt);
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
        if (!Init.StmtTemporaries.empty())
        {
            fail(Init.source(), Init.span(), "statement temporary cleanup lowering is not supported");
            return;
        }
        if (!Init.Slot.valid() || Init.Slot.Index >= CurrentSlotAllocas.size() || !CurrentSlotAllocas[Init.Slot.Index])
        {
            fail(Init.source(), Init.span(), "invalid local slot in slot initialization");
            return;
        }
        llvm::Value* SlotPtr = CurrentSlotAllocas[Init.Slot.Index];
        const llvm::Align SlotAlign = CurrentSlotAligns[Init.Slot.Index];
        llvm::Value* Val = emitRvalue(Init.InitValue, Builder);
        if (!Failed && Val != nullptr && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            if (Val->getType() != Abi.lowerStorageType(ActiveBody->LocalSlots[Init.Slot.Index].Type))
            {
                fail(Init.source(), Init.span(), "slot initializer value type mismatch");
                return;
            }
            Builder.CreateAlignedStore(Val, SlotPtr, SlotAlign);
            const hir::DropFlagId SlotFlag = ActiveBody->LocalSlots[Init.Slot.Index].DropFlag;
            if (SlotFlag.valid() && SlotFlag.Index < CurrentDropFlagAllocas.size() && CurrentDropFlagAllocas[SlotFlag.Index] != nullptr)
            {
                Builder.CreateAlignedStore(Builder.getInt1(true), CurrentDropFlagAllocas[SlotFlag.Index], llvm::Align(1U));
            }
        }
    }

    void FunctionEmitter::emitAssign(const hir::HirAssignStmt& Assign, llvm::IRBuilder<>& Builder)
    {
        if (!Assign.StmtTemporaries.empty())
        {
            fail(Assign.source(), Assign.span(), "statement temporary cleanup lowering is not supported");
            return;
        }
        if (Assign.Mode == hir::AssignmentMode::Undetermined || (Assign.Plan.Init != hir::AssignmentInitKind::None && Assign.Plan.Init != hir::AssignmentInitKind::Direct) || (Assign.Plan.Update.Kind != hir::AssignmentUpdateKind::None && Assign.Plan.Update.Kind != hir::AssignmentUpdateKind::TrivialBitwiseStore))
        {
            fail(Assign.source(), Assign.span(), "non-trivial assignment plan lowering is not supported yet");
            return;
        }
        if (Assign.Target != nullptr && Assign.Target->type().valid() && Assign.Target->type().Index < Session.typeTable().typeCount() && !hir::hasTypeFlag(Session.typeTable().get(Assign.Target->type()).Flags, hir::TypeFlags::HasTrivialDrop))
        {
            fail(Assign.source(), Assign.span(), "non-trivial assignment drop lowering is not supported yet");
            return;
        }
        const ResultAddress Dest = emitPlaceAddr(Assign.Target, Builder);
        if (Failed || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return;
        }
        if (Dest.Address == nullptr)
        {
            fail(Assign.source(), Assign.span(), "invalid assignment target place");
            return;
        }
        // The RHS can alias the target. Preserve its address but fetch its value only after RHS evaluation.
        llvm::Value* Val = emitRvalue(Assign.Value, Builder);
        if (Failed || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return;
        }
        if (Assign.CompoundOp.has_value() && Val != nullptr)
        {
            auto* Storage = Abi.lowerStorageType(Assign.Target->type());
            if (!Storage || !Storage->isSized())
            {
                fail(Assign.source(), Assign.span(), "missing sized storage type for compound assignment");
                return;
            }
            llvm::Value* Lhs = Builder.CreateAlignedLoad(Storage, Dest.Address, Dest.GuaranteedAlign);
            Val = emitBinaryOperation(*Assign.CompoundOp, Assign.Target->type(), Assign.Value->type(), Lhs, Val, Builder);
        }
        if (!Failed && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            if (Val == nullptr || Val->getType() != Abi.lowerStorageType(Assign.Target->type()))
            {
                fail(Assign.source(), Assign.span(), "assignment value type mismatch");
                return;
            }
            Builder.CreateAlignedStore(Val, Dest.Address, Dest.GuaranteedAlign);
            hir::DropFlagId ActiveFlag = Assign.Plan.TargetDropFlag;
            if (!ActiveFlag.valid() && Assign.Target != nullptr && Assign.Target->kind() == hir::HirExprKind::SlotRef)
            {
                const hir::LocalSlotId TargetSlot = hir::cast<hir::HirSlotRefExpr>(Assign.Target)->Slot;
                if (TargetSlot.valid() && TargetSlot.Index < ActiveBody->LocalSlots.size())
                {
                    ActiveFlag = ActiveBody->LocalSlots[TargetSlot.Index].DropFlag;
                }
            }
            if (ActiveFlag.valid() && ActiveFlag.Index < CurrentDropFlagAllocas.size() && CurrentDropFlagAllocas[ActiveFlag.Index] != nullptr)
            {
                Builder.CreateAlignedStore(Builder.getInt1(true), CurrentDropFlagAllocas[ActiveFlag.Index], llvm::Align(1U));
            }
        }
    }

    void FunctionEmitter::emitIf(const hir::HirIfStmt& If, llvm::IRBuilder<>& Builder)
    {
        if (!If.CondTemporaries.empty())
        {
            fail(If.source(), If.span(), "condition temporary cleanup lowering is not supported");
            return;
        }
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Value* CondVal = emitRvalue(If.Cond, Builder);
        if (Failed || CondVal == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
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
        const bool ThenFallsThrough = !Failed && Builder.GetInsertBlock()->getTerminator() == nullptr;
        if (ThenFallsThrough)
        {
            Builder.CreateBr(MergeBB);
        }

        bool ElseFallsThrough = ElseBB == nullptr;
        if (ElseBB != nullptr)
        {
            Builder.SetInsertPoint(ElseBB);
            emitBlock(If.ElseBlock, Builder);
            ElseFallsThrough = !Failed && Builder.GetInsertBlock()->getTerminator() == nullptr;
            if (ElseFallsThrough)
            {
                Builder.CreateBr(MergeBB);
            }
        }

        if (!ThenFallsThrough && !ElseFallsThrough)
        {
            MergeBB->eraseFromParent();
            return;
        }

        Builder.SetInsertPoint(MergeBB);
    }

    void FunctionEmitter::emitWhile(const hir::HirWhileStmt& Loop, llvm::IRBuilder<>& Builder)
    {
        if (!Loop.CondTemporaries.empty())
        {
            fail(Loop.source(), Loop.span(), "condition temporary cleanup lowering is not supported");
            return;
        }
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::BasicBlock* CondBB = llvm::BasicBlock::Create(Ctx, "while.cond", ActiveFunction);
        llvm::BasicBlock* BodyBB = llvm::BasicBlock::Create(Ctx, "while.body", ActiveFunction);
        llvm::BasicBlock* ExitBB = llvm::BasicBlock::Create(Ctx, "while.end", ActiveFunction);

        Builder.CreateBr(CondBB);
        Builder.SetInsertPoint(CondBB);
        llvm::Value* CondVal = emitRvalue(Loop.Cond, Builder);
        if (!Failed && CondVal != nullptr && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            llvm::Value* CondI1 = convertStorageBoolToI1(CondVal, Builder);
            if (const auto* CondConst = llvm::dyn_cast<llvm::ConstantInt>(CondI1); CondConst != nullptr && CondConst->isOne())
            {
                Builder.CreateBr(BodyBB);
            }
            else
            {
                Builder.CreateCondBr(CondI1, BodyBB, ExitBB);
            }
        }

        JumpTargetsById[Loop.LoopTargetId] = LoopJumpTargets{ExitBB, CondBB, Loop.OuterScope};
        Builder.SetInsertPoint(BodyBB);
        emitBlock(Loop.BodyBlock, Builder);
        if (!Failed && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(CondBB);
        }
        JumpTargetsById.erase(Loop.LoopTargetId);

        if (llvm::pred_empty(ExitBB))
        {
            ExitBB->eraseFromParent();
            return;
        }
        Builder.SetInsertPoint(ExitBB);
    }

    void FunctionEmitter::emitDoWhile(const hir::HirDoWhileStmt& Loop, llvm::IRBuilder<>& Builder)
    {
        if (!Loop.CondTemporaries.empty())
        {
            fail(Loop.source(), Loop.span(), "condition temporary cleanup lowering is not supported");
            return;
        }
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::BasicBlock* BodyBB = llvm::BasicBlock::Create(Ctx, "do.body", ActiveFunction);
        llvm::BasicBlock* CondBB = llvm::BasicBlock::Create(Ctx, "do.cond", ActiveFunction);
        llvm::BasicBlock* ExitBB = llvm::BasicBlock::Create(Ctx, "do.end", ActiveFunction);

        Builder.CreateBr(BodyBB);
        JumpTargetsById[Loop.LoopTargetId] = LoopJumpTargets{ExitBB, CondBB, Loop.OuterScope};
        Builder.SetInsertPoint(BodyBB);
        emitBlock(Loop.BodyBlock, Builder);
        if (!Failed && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(CondBB);
        }
        JumpTargetsById.erase(Loop.LoopTargetId);

        if (llvm::pred_empty(CondBB))
        {
            CondBB->eraseFromParent();
        }
        else
        {
            Builder.SetInsertPoint(CondBB);
            llvm::Value* CondVal = emitRvalue(Loop.Cond, Builder);
            if (!Failed && CondVal != nullptr && Builder.GetInsertBlock()->getTerminator() == nullptr)
            {
                llvm::Value* CondI1 = convertStorageBoolToI1(CondVal, Builder);
                if (const auto* CondConst = llvm::dyn_cast<llvm::ConstantInt>(CondI1); CondConst != nullptr && CondConst->isOne())
                {
                    Builder.CreateBr(BodyBB);
                }
                else
                {
                    Builder.CreateCondBr(CondI1, BodyBB, ExitBB);
                }
            }
        }

        if (llvm::pred_empty(ExitBB))
        {
            ExitBB->eraseFromParent();
            return;
        }
        Builder.SetInsertPoint(ExitBB);
    }

    void FunctionEmitter::emitForClassic(const hir::HirForClassicStmt& Loop, llvm::IRBuilder<>& Builder)
    {
        if (!Loop.CondTemporaries.empty())
        {
            fail(Loop.source(), Loop.span(), "condition temporary cleanup lowering is not supported");
            return;
        }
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
            if (!Failed && CondVal != nullptr && Builder.GetInsertBlock()->getTerminator() == nullptr)
            {
                llvm::Value* CondI1 = convertStorageBoolToI1(CondVal, Builder);
                if (const auto* CondConst = llvm::dyn_cast<llvm::ConstantInt>(CondI1); CondConst != nullptr && CondConst->isOne())
                {
                    Builder.CreateBr(BodyBB);
                }
                else
                {
                    Builder.CreateCondBr(CondI1, BodyBB, ExitBB);
                }
            }
        }
        else
        {
            Builder.CreateBr(BodyBB);
        }

        JumpTargetsById[Loop.LoopTargetId] = LoopJumpTargets{ExitBB, StepBB, Loop.InitScope};
        Builder.SetInsertPoint(BodyBB);
        emitBlock(Loop.BodyBlock, Builder);
        if (!Failed && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(StepBB);
        }
        JumpTargetsById.erase(Loop.LoopTargetId);

        if (llvm::pred_empty(StepBB))
        {
            StepBB->eraseFromParent();
        }
        else
        {
            Builder.SetInsertPoint(StepBB);
            if (Loop.StepBlock != nullptr)
            {
                emitBlock(Loop.StepBlock, Builder);
            }
            if (!Failed && Builder.GetInsertBlock()->getTerminator() == nullptr)
            {
                Builder.CreateBr(CondBB);
            }
        }

        if (llvm::pred_empty(ExitBB))
        {
            ExitBB->eraseFromParent();
            return;
        }
        Builder.SetInsertPoint(ExitBB);
    }

    void FunctionEmitter::emitSwitch(const hir::HirSwitchStmt& Switch, llvm::IRBuilder<>& Builder)
    {
        const bool HasDistinctScrutineeScope = Switch.ScrutineeScope.valid() && Switch.ScrutineeScope != Switch.InitScope && Switch.ScrutineeScope.Index < ActiveBody->CleanupScopes.size();
        if (HasDistinctScrutineeScope)
        {
            Cleanups->enterScope(Switch.ScrutineeScope);
        }
        const auto FinishScrutineeScope = [&]()
        {
            if (HasDistinctScrutineeScope)
            {
                if (!Failed && Builder.GetInsertBlock()->getTerminator() == nullptr)
                {
                    Cleanups->emitCleanupChain(*this, Builder, Switch.ScrutineeScope, ActiveBody->CleanupScopes[Switch.ScrutineeScope.Index].Parent);
                }
                Cleanups->leaveScope(Switch.ScrutineeScope);
            }
        };

        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Value* Scrutinee = emitRvalue(Switch.Scrutinee, Builder);
        if (Failed || Scrutinee == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            FinishScrutineeScope();
            return;
        }

        if (!Scrutinee->getType()->isIntegerTy())
        {
            fail(Switch.source(), Switch.span(), "switch scrutinee must have integer storage");
            FinishScrutineeScope();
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
        if (SingleCaseCount > 0U)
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
                        fail(Switch.source(), Switch.span(), "switch case constant must match integer scrutinee type");
                        FinishScrutineeScope();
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
                        fail(Switch.source(), Switch.span(), "switch range bounds must match integer scrutinee type");
                        FinishScrutineeScope();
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

        JumpTargetsById[Switch.SwitchTargetId] = LoopJumpTargets{ExitBB, nullptr, Switch.ScrutineeScope};
        for (std::size_t I = 0U; I < Switch.Arms.size(); ++I)
        {
            Builder.SetInsertPoint(ArmBBs[I]);
            emitBlock(Switch.Arms[I].Body, Builder);
            if (!Failed && Builder.GetInsertBlock()->getTerminator() == nullptr)
            {
                Builder.CreateBr(ExitBB);
            }
        }
        if (EmitDefaultBody)
        {
            Builder.SetInsertPoint(DefaultBB);
            emitBlock(Switch.DefaultBlock, Builder);
            if (!Failed && Builder.GetInsertBlock()->getTerminator() == nullptr)
            {
                Builder.CreateBr(ExitBB);
            }
        }
        else if (Switch.CasesCoverFullDomain)
        {
            Builder.SetInsertPoint(DefaultBB);
            Builder.CreateUnreachable();
        }
        JumpTargetsById.erase(Switch.SwitchTargetId);

        if (llvm::pred_empty(ExitBB))
        {
            ExitBB->eraseFromParent();
            FinishScrutineeScope();
            return;
        }
        Builder.SetInsertPoint(ExitBB);
        FinishScrutineeScope();
    }

    void FunctionEmitter::emitReturn(const hir::HirReturnStmt& Ret, llvm::IRBuilder<>& Builder)
    {
        if (!Ret.StmtTemporaries.empty())
        {
            fail(Ret.source(), Ret.span(), "return temporary cleanup lowering is not supported");
            return;
        }
        llvm::Value* RetVal = nullptr;
        if (Ret.Value != nullptr)
        {
            const auto Res = emitExpression(Ret.Value, Builder);
            if (Failed || Res.Status == ExpressionStatus::Failed)
            {
                return;
            }
            if (Res.Status == ExpressionStatus::Terminated || Builder.GetInsertBlock()->getTerminator() != nullptr)
            {
                return;
            }
            RetVal = Res.Value;
        }

        Cleanups->emitCleanupChain(*this, Builder, Ret.FromScope, {});
        if (Failed || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return;
        }

        if (ActiveFunction->getReturnType()->isVoidTy())
        {
            if (RetVal)
            {
                fail(Ret.source(), Ret.span(), "void function cannot return a value");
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
                fail(Ret.source(), Ret.span(), "return value LLVM type mismatches function signature");
                return;
            }
            Builder.CreateRet(RetVal);
        }
        else
        {
            fail(Ret.source(), Ret.span(), "non-void function missing return value");
            Builder.CreateUnreachable();
        }
    }

    void FunctionEmitter::emitJump(const hir::HirJumpStmt& Jump, llvm::IRBuilder<>& Builder)
    {
        const auto It = JumpTargetsById.find(Jump.TargetLoopOrSwitchId);
        if (It == JumpTargetsById.end())
        {
            fail(Jump.source(), Jump.span(), "missing loop or switch target for jump");
            return;
        }
        // Deferred bodies may introduce more targets and rehash the table.
        auto* Dest = Jump.kind() == hir::HirStmtKind::Continue ? It->second.ContinueBlock : It->second.BreakBlock;
        if (!Dest)
        {
            fail(Jump.source(), Jump.span(), "jump target does not support requested break/continue edge");
            return;
        }
        Cleanups->emitCleanupChain(*this, Builder, Jump.FromScope, Jump.TargetScope);
        if (!Failed && Builder.GetInsertBlock()->getTerminator() == nullptr)
        {
            Builder.CreateBr(Dest);
        }
    }
} // namespace ink::codegen
