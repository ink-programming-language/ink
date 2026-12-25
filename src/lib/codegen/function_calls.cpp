#include "ink/codegen/function_emitter.h"

#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/Constants.h>

namespace ink::codegen
{
    FunctionEmitter::ExpressionResult FunctionEmitter::emitCall(const hir::HirCallExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* CalleeVal = nullptr;
        hir::SemFuncSig CallSig;
        bool IsNoReturn = false;

        const auto* Indirect = Expr.indirectTarget();
        if (const auto* Direct = Expr.directTarget())
        {
            const sema::SemFunctionDetail* FnDetail = Session.findFunctionDetail(Direct->Callee, Direct->Instance);
            if (FnDetail == nullptr)
            {
                Failed = true;
                return nullptr;
            }
            CallSig = FnDetail->Signature.CanonicalSig;
            IsNoReturn = FnDetail->IsNoReturn;
            auto* Target = getOrDeclareFunction(Direct->Callee, Direct->Instance, CallSig, sema::MachineLinkageKind::ExternalDecl);
            if (!Target)
            {
                return ExpressionStatus::Failed;
            }
            IsNoReturn |= Target->doesNotReturn();
            CalleeVal = Target;
        }
        else if (Indirect && Indirect->IsSingleSlot)
        {
            CalleeVal = emitRvalue(Indirect->Callee, Builder);
            if (CalleeVal == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
            {
                return nullptr;
            }
            const hir::SemType& FnTyInfo = Session.typeTable().get(Indirect->Callee->type());
            if (FnTyInfo.Kind != hir::SemTypeKind::Function || FnTyInfo.FuncSig == nullptr || !hir::isSingleSlotFunction(*FnTyInfo.FuncSig) || !CalleeVal->getType()->isPointerTy())
            {
                return nullptr;
            }
            CallSig = *FnTyInfo.FuncSig;
        }
        else
        {
            fail(Expr.source(), Expr.span(), "unsupported HIR call dispatch");
            return ExpressionStatus::Failed;
        }

        // Evaluate all arguments in exact left-to-right OrderedEvalArgs order!
        std::vector<llvm::Value*> EvalVals;
        EvalVals.reserve(Expr.OrderedEvalArgs.size());
        for (const hir::HirExpr* ArgExpr : Expr.OrderedEvalArgs)
        {
            llvm::Value* ArgVal = emitRvalue(ArgExpr, Builder);
            if (Builder.GetInsertBlock()->getTerminator() != nullptr)
            {
                return nullptr;
            }
            if (ArgVal == nullptr)
            {
                Failed = true;
                return nullptr;
            }
            EvalVals.push_back(ArgVal);
        }

        // Null function pointer check for indirect single-slot call AFTER evaluating args.
        if (Indirect)
        {
            llvm::LLVMContext& Ctx = Abi.llvmContext();
            llvm::Value* IsNull = Builder.CreateICmpEQ(CalleeVal, llvm::ConstantPointerNull::get(llvm::PointerType::getUnqual(Ctx)));
            llvm::BasicBlock* TrapBB = llvm::BasicBlock::Create(Ctx, "fncall.null", ActiveFunction);
            llvm::BasicBlock* OkBB = llvm::BasicBlock::Create(Ctx, "fncall.ok", ActiveFunction);
            Builder.CreateCondBr(IsNull, TrapBB, OkBB);
            Builder.SetInsertPoint(TrapBB);
            emitTrap(hir::HirTrapKind::NullFuncCall, Builder);
            Builder.SetInsertPoint(OkBB);
        }

        std::vector<hir::TypeId> PromotedVariadicTypes;
        PromotedVariadicTypes.reserve(Expr.VariadicEvalIndices.size());
        for (const std::uint32_t VarIdx : Expr.VariadicEvalIndices)
        {
            if (VarIdx >= Expr.OrderedEvalArgs.size())
            {
                return nullptr;
            }
            PromotedVariadicTypes.push_back(Expr.OrderedEvalArgs[VarIdx]->type());
        }

        const auto Lowered = Abi.lowerCallSignature(CallSig, PromotedVariadicTypes, false);
        if (!Lowered || CalleeVal == nullptr)
        {
            Failed = true;
            return nullptr;
        }
        const LoweredCallAbi& CallAbi = *Lowered;

        std::vector<llvm::Value*> LlvmArgs;
        LlvmArgs.reserve(CallSig.Params.size() + Expr.VariadicEvalIndices.size());

        for (std::size_t P = 0U; P < CallSig.Params.size(); ++P)
        {
            const std::uint32_t EvalIdx = P < Expr.ParamToEvalOrderMap.size() ? Expr.ParamToEvalOrderMap[P] : static_cast<std::uint32_t>(P);
            if (EvalIdx >= EvalVals.size() || P >= CallAbi.Fixed.ParamMappings.size() || CallAbi.Fixed.ParamMappings[P].LlvmArgCount != 1U)
            {
                return nullptr;
            }
            llvm::Value* ArgVal = EvalVals[EvalIdx];
            const std::uint32_t PhysIdx = CallAbi.Fixed.ParamMappings[P].FirstLlvmArgIndex;
            if (Abi.isBoolCAbiScalar(CallSig.Params[P].Type, CallAbi.Fixed.Physical.Params[PhysIdx]))
            {
                ArgVal = convertStorageBoolToI1(ArgVal, Builder);
            }
            LlvmArgs.push_back(ArgVal);
        }

        for (std::size_t V = 0U; V < Expr.VariadicEvalIndices.size(); ++V)
        {
            const std::uint32_t EvalIdx = Expr.VariadicEvalIndices[V];
            llvm::Value* ArgVal = EvalVals[EvalIdx];
            const hir::TypeId ArgTy = Expr.OrderedEvalArgs[EvalIdx]->type();
            if (V < CallAbi.VariadicParams.size() && Abi.isBoolCAbiScalar(ArgTy, CallAbi.VariadicParams[V]))
            {
                ArgVal = convertStorageBoolToI1(ArgVal, Builder);
            }
            LlvmArgs.push_back(ArgVal);
        }

        if (CallAbi.Fixed.LlvmFuncType->getNumParams() != CallSig.Params.size() || (!CallAbi.Fixed.LlvmFuncType->isVarArg() && LlvmArgs.size() != CallSig.Params.size()))
        {
            return nullptr;
        }
        for (unsigned I = 0U; I < CallSig.Params.size(); ++I)
        {
            if (CallAbi.Fixed.LlvmFuncType->getParamType(I) != LlvmArgs[I]->getType())
            {
                return nullptr;
            }
        }
        llvm::CallInst* CallInst = Builder.CreateCall(CallAbi.Fixed.LlvmFuncType, CalleeVal, LlvmArgs);
        Abi.applyCallAttributes(*CallInst, CallAbi);
        if (IsNoReturn)
        {
            CallInst->setDoesNotReturn();
            Builder.CreateUnreachable();
            return nullptr;
        }

        if (CallAbi.Fixed.LlvmFuncType->getReturnType()->isVoidTy())
        {
            return ExpressionStatus::Void;
        }
        llvm::Value* Res = CallInst;
        if (Abi.isBoolCAbiReturn(CallSig.ReturnType, CallAbi.Fixed.Physical))
        {
            Res = convertI1ToStorageBool(Res, Builder);
        }
        return Res;
    }
} // namespace ink::codegen
