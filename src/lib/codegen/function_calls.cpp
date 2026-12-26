#include "ink/codegen/function_emitter.h"

#include "ink/sema/session/sem_decl.h"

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
                return failExpression(Expr, "missing function detail for direct call target");
            }
            CallSig = FnDetail->Signature.CanonicalSig;
            IsNoReturn |= FnDetail->IsNoReturn;
            auto* Target = getOrDeclareFunction(Direct->Callee, Direct->Instance, CallSig, sema::MachineLinkageKind::ExternalDecl);
            if (!Target)
            {
                return failExpression(Expr, "cannot resolve direct call target declaration");
            }
            IsNoReturn |= Target->doesNotReturn();
            CalleeVal = Target;
        }
        else if (Indirect && Indirect->isSingleSlot())
        {
            const auto CalleeRes = emitExpression(Indirect->Callee, Builder);
            if (CalleeRes.Status == ExpressionStatus::Terminated)
            {
                return CalleeRes;
            }
            if (!CalleeRes.Value)
            {
                return failExpression(Expr, "invalid indirect call callee expression");
            }
            CalleeVal = CalleeRes.Value;
            const hir::SemType& FnTyInfo = Session.typeTable().get(Indirect->Callee->type());
            if (FnTyInfo.Kind != hir::SemTypeKind::Function || FnTyInfo.FuncSig == nullptr || !hir::isSingleSlotFunction(*FnTyInfo.FuncSig) || !CalleeVal->getType()->isPointerTy())
            {
                return failExpression(Expr, "indirect call callee must be a single-slot function pointer");
            }
            CallSig = *FnTyInfo.FuncSig;
        }
        else
        {
            return failExpression(Expr, "unsupported HIR call dispatch");
        }

        if (Expr.ParamToEvalOrderMap.size() != CallSig.Params.size() || (!CallSig.IsCVariadic && !Expr.VariadicEvalIndices.empty()))
        {
            return failExpression(Expr, "call argument mapping does not match the target signature");
        }

        // Evaluate in source order before rearranging arguments for the ABI.
        std::vector<llvm::Value*> EvalVals;
        EvalVals.reserve(Expr.OrderedEvalArgs.size());
        for (const hir::HirExpr* ArgExpr : Expr.OrderedEvalArgs)
        {
            const auto ArgRes = emitExpression(ArgExpr, Builder);
            if (ArgRes.Status == ExpressionStatus::Terminated)
            {
                return ArgRes;
            }
            if (!ArgRes.Value)
            {
                return failExpression(Expr, "failed to lower call argument expression");
            }
            EvalVals.push_back(ArgRes.Value);
        }

        // Argument side effects precede the null function pointer trap.
        if (Indirect)
        {
            emitTrapIf(Builder.CreateIsNull(CalleeVal), hir::HirTrapKind::NullFuncCall, "fncall.null", "fncall.ok", Builder);
        }

        std::vector<hir::TypeId> PromotedVariadicTypes;
        PromotedVariadicTypes.reserve(Expr.VariadicEvalIndices.size());
        for (const std::uint32_t VarIdx : Expr.VariadicEvalIndices)
        {
            if (VarIdx >= Expr.OrderedEvalArgs.size())
            {
                return failExpression(Expr, "variadic argument index out of range");
            }
            PromotedVariadicTypes.push_back(Expr.OrderedEvalArgs[VarIdx]->type());
        }

        const auto Lowered = Abi.lowerCallSignature(CallSig, false, PromotedVariadicTypes);
        if (!Lowered)
        {
            return failExpression(Expr, "cannot lower call site ABI signature");
        }
        const LoweredCallAbi& CallAbi = *Lowered;
        if (CallAbi.Fixed.HasSretParam || CallAbi.Fixed.HasClosureEnvParam || CallAbi.Fixed.ReceiverMapping.has_value())
        {
            return failExpression(Expr, "unsupported Stage 1 sret/closure/receiver call lowering");
        }

        std::vector<llvm::Value*> LlvmArgs;
        LlvmArgs.reserve(CallSig.Params.size() + Expr.VariadicEvalIndices.size());

        for (std::size_t P = 0U; P < CallSig.Params.size(); ++P)
        {
            const std::uint32_t EvalIdx = Expr.ParamToEvalOrderMap[P];
            if (EvalIdx >= EvalVals.size() || P >= CallAbi.Fixed.ParamMappings.size() || CallAbi.Fixed.ParamMappings[P].LlvmArgCount != 1U || CallAbi.Fixed.ParamMappings[P].Role != hir::LoweredParamRole::DirectScalarOrPtr)
            {
                return failExpression(Expr, "unsupported or mismatched call parameter ABI mapping");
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
                return failExpression(Expr, "unsupported variadic argument ABI mapping");
            }
            const std::uint32_t VarPhysIdx = CallAbi.VariadicMappings[V].FirstLlvmArgIndex - FixedParamCount;
            if (VarPhysIdx >= CallAbi.VariadicParams.size() || CallAbi.VariadicMappings[V].CoercedTypes.size() != 1U)
            {
                return failExpression(Expr, "variadic argument physical mapping out of range");
            }
            llvm::Value* ArgVal = EvalVals[EvalIdx];
            const hir::TypeId ArgTy = Expr.OrderedEvalArgs[EvalIdx]->type();
            if (Abi.isBoolCAbiScalar(ArgTy, CallAbi.VariadicParams[VarPhysIdx]))
            {
                ArgVal = convertStorageBoolToI1(ArgVal, Builder);
            }
            if (ArgVal == nullptr || ArgVal->getType() != CallAbi.VariadicMappings[V].CoercedTypes[0])
            {
                return failExpression(Expr, "variadic call argument LLVM type mismatches ABI type");
            }
            LlvmArgs.push_back(ArgVal);
        }

        if (CallAbi.Fixed.LlvmFuncType->getNumParams() != CallSig.Params.size() || (!CallAbi.Fixed.LlvmFuncType->isVarArg() && LlvmArgs.size() != CallSig.Params.size()))
        {
            return failExpression(Expr, "call argument count mismatches lowered LLVM signature");
        }
        for (unsigned I = 0U; I < CallSig.Params.size(); ++I)
        {
            if (CallAbi.Fixed.LlvmFuncType->getParamType(I) != LlvmArgs[I]->getType())
            {
                return failExpression(Expr, "call argument LLVM type mismatches parameter type");
            }
        }
        llvm::CallInst* CallInst = Builder.CreateCall(CallAbi.Fixed.LlvmFuncType, CalleeVal, LlvmArgs);
        Abi.applyCallAttributes(*CallInst, CallAbi);
        if (IsNoReturn)
        {
            CallInst->setDoesNotReturn();
            Builder.CreateUnreachable();
            return ExpressionStatus::Terminated;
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
