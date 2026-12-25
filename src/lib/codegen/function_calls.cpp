#include "ink/codegen/function_emitter.h"

#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/Constants.h>

namespace ink::codegen
{
    FunctionEmitter::ExpressionResult FunctionEmitter::emitCall(const hir::HirCallExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* CalleeVal = nullptr;
        hir::SemFuncSig CallSig;
        bool IsNoReturn = Expr.IsNoReturn;

        const auto* Indirect = Expr.indirectTarget();
        if (const auto* Direct = Expr.directTarget())
        {
            const sema::SemFunctionDetail* FnDetail = Session.findFunctionDetail(Direct->Callee, Direct->Instance);
            if (FnDetail == nullptr)
            {
                fail(Expr.source(), Expr.span(), "missing function detail for direct call target");
                return ExpressionResult::failed();
            }
            CallSig = FnDetail->Signature.CanonicalSig;
            IsNoReturn |= FnDetail->IsNoReturn;
            auto* Target = getOrDeclareFunction(Direct->Callee, Direct->Instance, CallSig, sema::MachineLinkageKind::ExternalDecl);
            if (!Target)
            {
                fail(Expr.source(), Expr.span(), "cannot resolve direct call target declaration");
                return ExpressionResult::failed();
            }
            IsNoReturn |= Target->doesNotReturn();
            CalleeVal = Target;
        }
        else if (Indirect && Indirect->isSingleSlot())
        {
            const auto CalleeRes = emitExpression(Indirect->Callee, Builder);
            if (CalleeRes.Status == ExpressionStatus::Terminated || Builder.GetInsertBlock()->getTerminator() != nullptr)
            {
                return ExpressionResult::terminated();
            }
            if (CalleeRes.Status != ExpressionStatus::Value || CalleeRes.Value == nullptr)
            {
                fail(Expr.source(), Expr.span(), "invalid indirect call callee expression");
                return ExpressionResult::failed();
            }
            CalleeVal = CalleeRes.Value;
            const hir::SemType& FnTyInfo = Session.typeTable().get(Indirect->Callee->type());
            if (FnTyInfo.Kind != hir::SemTypeKind::Function || FnTyInfo.FuncSig == nullptr || !hir::isSingleSlotFunction(*FnTyInfo.FuncSig) || !CalleeVal->getType()->isPointerTy())
            {
                fail(Expr.source(), Expr.span(), "indirect call callee must be a single-slot function pointer");
                return ExpressionResult::failed();
            }
            CallSig = *FnTyInfo.FuncSig;
        }
        else
        {
            fail(Expr.source(), Expr.span(), "unsupported HIR call dispatch");
            return ExpressionResult::failed();
        }

        // Evaluate all arguments in exact left-to-right OrderedEvalArgs order!
        std::vector<llvm::Value*> EvalVals;
        EvalVals.reserve(Expr.OrderedEvalArgs.size());
        for (const hir::HirExpr* ArgExpr : Expr.OrderedEvalArgs)
        {
            const auto ArgRes = emitExpression(ArgExpr, Builder);
            if (ArgRes.Status == ExpressionStatus::Terminated || Builder.GetInsertBlock()->getTerminator() != nullptr)
            {
                return ExpressionResult::terminated();
            }
            if (ArgRes.Status != ExpressionStatus::Value || ArgRes.Value == nullptr)
            {
                fail(Expr.source(), Expr.span(), "failed to lower call argument expression");
                return ExpressionResult::failed();
            }
            EvalVals.push_back(ArgRes.Value);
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
                fail(Expr.source(), Expr.span(), "variadic argument index out of range");
                return ExpressionResult::failed();
            }
            PromotedVariadicTypes.push_back(Expr.OrderedEvalArgs[VarIdx]->type());
        }

        const auto Lowered = Abi.lowerCallSignature(CallSig, false, PromotedVariadicTypes);
        if (!Lowered || CalleeVal == nullptr)
        {
            fail(Expr.source(), Expr.span(), "cannot lower call site ABI signature");
            return ExpressionResult::failed();
        }
        const LoweredCallAbi& CallAbi = *Lowered;
        if (CallAbi.Fixed.HasSretParam || CallAbi.Fixed.HasClosureEnvParam || CallAbi.Fixed.ReceiverMapping.has_value())
        {
            fail(Expr.source(), Expr.span(), "unsupported Stage 1 sret/closure/receiver call lowering");
            return ExpressionResult::failed();
        }

        std::vector<llvm::Value*> LlvmArgs;
        LlvmArgs.reserve(CallSig.Params.size() + Expr.VariadicEvalIndices.size());

        for (std::size_t P = 0U; P < CallSig.Params.size(); ++P)
        {
            const std::uint32_t EvalIdx = P < Expr.ParamToEvalOrderMap.size() ? Expr.ParamToEvalOrderMap[P] : static_cast<std::uint32_t>(P);
            if (EvalIdx >= EvalVals.size() || P >= CallAbi.Fixed.ParamMappings.size() || CallAbi.Fixed.ParamMappings[P].LlvmArgCount != 1U || CallAbi.Fixed.ParamMappings[P].Role != hir::LoweredParamRole::DirectScalarOrPtr)
            {
                fail(Expr.source(), Expr.span(), "unsupported or mismatched call parameter ABI mapping");
                return ExpressionResult::failed();
            }
            llvm::Value* ArgVal = EvalVals[EvalIdx];
            const std::uint32_t PhysIdx = CallAbi.Fixed.ParamMappings[P].FirstLlvmArgIndex;
            if (Abi.isBoolCAbiScalar(CallSig.Params[P].Type, CallAbi.Fixed.Physical.Params[PhysIdx]))
            {
                ArgVal = convertStorageBoolToI1(ArgVal, Builder);
            }
            LlvmArgs.push_back(ArgVal);
        }

        const auto FixedParamCount = static_cast<std::uint32_t>(CallAbi.Fixed.Physical.Params.size());
        for (std::size_t V = 0U; V < Expr.VariadicEvalIndices.size(); ++V)
        {
            const std::uint32_t EvalIdx = Expr.VariadicEvalIndices[V];
            if (V >= CallAbi.VariadicMappings.size() || CallAbi.VariadicMappings[V].LlvmArgCount != 1U || CallAbi.VariadicMappings[V].Role != hir::LoweredParamRole::DirectScalarOrPtr || CallAbi.VariadicMappings[V].FirstLlvmArgIndex < FixedParamCount)
            {
                fail(Expr.source(), Expr.span(), "unsupported variadic argument ABI mapping");
                return ExpressionResult::failed();
            }
            const std::uint32_t VarPhysIdx = CallAbi.VariadicMappings[V].FirstLlvmArgIndex - FixedParamCount;
            if (VarPhysIdx >= CallAbi.VariadicParams.size() || CallAbi.VariadicMappings[V].CoercedTypes.size() != 1U)
            {
                fail(Expr.source(), Expr.span(), "variadic argument physical mapping out of range");
                return ExpressionResult::failed();
            }
            llvm::Value* ArgVal = EvalVals[EvalIdx];
            const hir::TypeId ArgTy = Expr.OrderedEvalArgs[EvalIdx]->type();
            if (Abi.isBoolCAbiScalar(ArgTy, CallAbi.VariadicParams[VarPhysIdx]))
            {
                ArgVal = convertStorageBoolToI1(ArgVal, Builder);
            }
            if (ArgVal == nullptr || ArgVal->getType() != CallAbi.VariadicMappings[V].CoercedTypes[0])
            {
                fail(Expr.source(), Expr.span(), "variadic call argument LLVM type mismatches ABI type");
                return ExpressionResult::failed();
            }
            LlvmArgs.push_back(ArgVal);
        }

        if (CallAbi.Fixed.LlvmFuncType->getNumParams() != CallSig.Params.size() || (!CallAbi.Fixed.LlvmFuncType->isVarArg() && LlvmArgs.size() != CallSig.Params.size()))
        {
            fail(Expr.source(), Expr.span(), "call argument count mismatches lowered LLVM signature");
            return ExpressionResult::failed();
        }
        for (unsigned I = 0U; I < CallSig.Params.size(); ++I)
        {
            if (CallAbi.Fixed.LlvmFuncType->getParamType(I) != LlvmArgs[I]->getType())
            {
                fail(Expr.source(), Expr.span(), "call argument LLVM type mismatches parameter type");
                return ExpressionResult::failed();
            }
        }
        llvm::CallInst* CallInst = Builder.CreateCall(CallAbi.Fixed.LlvmFuncType, CalleeVal, LlvmArgs);
        Abi.applyCallAttributes(*CallInst, CallAbi);
        if (IsNoReturn)
        {
            CallInst->setDoesNotReturn();
            Builder.CreateUnreachable();
            return ExpressionResult::terminated();
        }

        if (CallAbi.Fixed.LlvmFuncType->getReturnType()->isVoidTy())
        {
            return ExpressionResult::voidResult();
        }
        llvm::Value* Res = CallInst;
        if (Abi.isBoolCAbiReturn(CallSig.ReturnType, CallAbi.Fixed.Physical))
        {
            Res = convertI1ToStorageBool(Res, Builder);
        }
        return Res;
    }
} // namespace ink::codegen
