#include "ink/codegen/function_emitter.h"

#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/CFG.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Intrinsics.h>

#include <algorithm>

namespace ink::codegen
{
    ResultAddress FunctionEmitter::emitPlaceAddr(const hir::HirExpr* PlaceExpr, llvm::IRBuilder<>& Builder)
    {
        if (PlaceExpr == nullptr)
        {
            return {};
        }

        switch (PlaceExpr->kind())
        {
        case hir::HirExprKind::SlotRef:
            {
                const auto* Ref = hir::cast<hir::HirSlotRefExpr>(PlaceExpr);
                const ResultAddress Addr = slotAddress(Ref->Slot);
                if (!Addr.Address)
                {
                    fail(PlaceExpr->source(), PlaceExpr->span(), "invalid local slot reference");
                }
                return Addr;
            }

        case hir::HirExprKind::GlobalRef:
            {
                const auto* G = hir::cast<hir::HirGlobalRefExpr>(PlaceExpr);
                const sema::SemVarDetail* Detail = Session.findVarDetail(G->GlobalDef, G->HostInstance);
                const std::uint32_t FieldOrd = Detail != nullptr ? Detail->DirectFieldOrdinal : hir::HirGlobalVar::InvalidFieldOrdinal;
                const sema::MangledSymbol Mangled = Mangler.mangleGlobalVarSymbol(G->GlobalDef, G->HostInstance, FieldOrd);
                llvm::GlobalVariable* GV = !Mangled.empty() ? LlvmMod.getNamedGlobal(formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi)) : nullptr;
                if (GV == nullptr)
                {
                    fail(PlaceExpr->source(), PlaceExpr->span(), "undeclared global variable reference");
                    return {};
                }
                return ResultAddress{GV, GV->getAlign().valueOrOne()};
            }

        case hir::HirExprKind::Conditional:
            {
                const llvm::Align AccessAlign = PlaceExpr->isUnalignedPacked() ? llvm::Align(1U) : alignmentOfType(PlaceExpr->type());
                return ResultAddress{emitConditional(*hir::cast<hir::HirConditionalExpr>(PlaceExpr), true, Builder).Value, AccessAlign};
            }

        case hir::HirExprKind::StmtExpr:
            {
                const auto* SE = hir::cast<hir::HirStmtExpr>(PlaceExpr);
                ResultAddress Result;
                const auto EvaluateResult = [&]()
                {
                    Result = emitPlaceAddr(SE->ResultExpr, Builder);
                };
                emitBlock(SE->Block, Builder, EvaluateResult);
                return Result;
            }

        case hir::HirExprKind::Deref:
            {
                const auto* D = hir::cast<hir::HirDerefExpr>(PlaceExpr);
                llvm::Value* PtrVal = emitRvalue(D->PtrExpr, Builder);
                if (PtrVal == nullptr)
                {
                    return {};
                }
                const llvm::Align AccessAlign = D->isUnalignedPacked() ? llvm::Align(1U) : alignmentOfType(D->type());
                return ResultAddress{PtrVal, AccessAlign};
            }

        default:
            fail(PlaceExpr->source(), PlaceExpr->span(), "unsupported place expression");
            return {};
        }
    }

    llvm::Value* FunctionEmitter::emitRvalue(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder)
    {
        const auto Result = emitExpression(Expr, Builder);
        if (Result.Status == ExpressionStatus::Void)
        {
            fail(Expr->source(), Expr->span(), "expected a value from a void expression");
        }
        return Result.Value;
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitExpression(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder)
    {
        if (Failed || !Expr)
        {
            Failed = true;
            return ExpressionStatus::Failed;
        }
        if (Builder.GetInsertBlock()->getTerminator())
        {
            return ExpressionStatus::Terminated;
        }
        if (!Expr->type().valid() || Expr->type().Index >= Session.typeTable().typeCount())
        {
            return failExpression(*Expr, "invalid expression type");
        }
        // Normalize control flow here, including terminators emitted by statement cleanups.
        const auto Result = emitExpressionImpl(Expr, Builder);
        if (!Failed && Builder.GetInsertBlock()->getTerminator())
        {
            return ExpressionStatus::Terminated;
        }
        if (Failed || Result.Status == ExpressionStatus::Failed)
        {
            return failExpression(*Expr, "unsupported or invalid HIR expression");
        }
        return Result;
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitExpressionImpl(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder)
    {
        switch (Expr->kind())
        {
        case hir::HirExprKind::ConstVal:
            return Globals.lowerConstantValue(hir::cast<hir::HirConstValExpr>(Expr)->Value, Expr->type());

        case hir::HirExprKind::SlotRef:
        case hir::HirExprKind::GlobalRef:
        case hir::HirExprKind::Deref:
            {
                const ResultAddress Addr = emitPlaceAddr(Expr, Builder);
                if (Builder.GetInsertBlock()->getTerminator() != nullptr)
                {
                    return ExpressionStatus::Terminated;
                }
                if (Addr.Address == nullptr)
                {
                    return ExpressionStatus::Failed;
                }
                llvm::Type* LoadTy = Abi.lowerStorageType(Expr->type());
                if (!LoadTy || !LoadTy->isSized())
                {
                    return failExpression(*Expr, "missing sized storage type for load");
                }
                return Builder.CreateAlignedLoad(LoadTy, Addr.Address, Addr.GuaranteedAlign);
            }

        case hir::HirExprKind::MoveSlot:
            {
                const auto* M = hir::cast<hir::HirMoveSlotExpr>(Expr);
                if (!M->PartialMovePath.empty())
                {
                    return failExpression(*Expr, "partial move path lowering is not supported yet");
                }
                const ResultAddress Addr = slotAddress(M->Slot);
                if (!Addr.Address)
                {
                    return failExpression(*Expr, "invalid local slot in move expression");
                }
                llvm::Type* LoadTy = Abi.lowerStorageType(M->type());
                if (!LoadTy || !LoadTy->isSized())
                {
                    return failExpression(*Expr, "missing sized storage type for move");
                }
                return Builder.CreateAlignedLoad(LoadTy, Addr.Address, Addr.GuaranteedAlign);
            }

        case hir::HirExprKind::FuncRef:
            {
                const auto* F = hir::cast<hir::HirFuncRefExpr>(Expr);
                const sema::SemFunctionDetail* FnDetail = Session.findFunctionDetail(F->FuncDef, F->InstanceKey);
                if (FnDetail == nullptr)
                {
                    return failExpression(*Expr, "missing function detail for function reference");
                }
                return getOrDeclareFunction(F->FuncDef, F->InstanceKey, FnDetail->Signature.CanonicalSig, sema::MachineLinkageKind::ExternalDecl);
            }

        case hir::HirExprKind::AddressOf:
            return emitPlaceAddr(hir::cast<hir::HirAddressOfExpr>(Expr)->PlaceExpr, Builder).Address;

        case hir::HirExprKind::BindRef:
            {
                llvm::Value* Address = emitPlaceAddr(hir::cast<hir::HirBindRefExpr>(Expr)->TargetPlace, Builder).Address;
                if (Builder.GetInsertBlock()->getTerminator() != nullptr)
                {
                    return ExpressionStatus::Terminated;
                }
                if (Address == nullptr)
                {
                    return failExpression(*Expr, "invalid reference binding target place");
                }
                return Address;
            }

        case hir::HirExprKind::UnaryArith:
            return emitUnaryArith(*hir::cast<hir::HirUnaryArithExpr>(Expr), Builder);

        case hir::HirExprKind::BinaryArith:
            return emitBinaryArith(*hir::cast<hir::HirBinaryArithExpr>(Expr), Builder);

        case hir::HirExprKind::ShortCircuitLogical:
            {
                const auto* L = hir::cast<hir::HirShortCircuitLogicalExpr>(Expr);
                llvm::LLVMContext& Ctx = Abi.llvmContext();
                const auto LhsRes = emitExpression(L->Lhs, Builder);
                if (LhsRes.stopsControlFlow())
                {
                    return LhsRes;
                }
                if (!LhsRes.Value)
                {
                    return ExpressionStatus::Failed;
                }
                llvm::Value* LhsI1 = convertStorageBoolToI1(LhsRes.Value, Builder);
                llvm::BasicBlock* LhsDoneBB = Builder.GetInsertBlock();
                const bool IsLogicalOr = L->Op == hir::HirLogicalOpKind::Or;
                llvm::BasicBlock* RhsBB = llvm::BasicBlock::Create(Ctx, IsLogicalOr ? "lor.rhs" : "land.rhs", ActiveFunction);
                llvm::BasicBlock* EndBB = llvm::BasicBlock::Create(Ctx, IsLogicalOr ? "lor.end" : "land.end", ActiveFunction);

                if (IsLogicalOr)
                {
                    Builder.CreateCondBr(LhsI1, EndBB, RhsBB);
                }
                else
                {
                    Builder.CreateCondBr(LhsI1, RhsBB, EndBB);
                }

                Builder.SetInsertPoint(RhsBB);
                const auto RhsRes = emitExpression(L->Rhs, Builder);
                llvm::BasicBlock* RhsDoneBB = Builder.GetInsertBlock();
                if (RhsRes.Status == ExpressionStatus::Failed)
                {
                    return RhsRes;
                }
                if (RhsRes.Status == ExpressionStatus::Void)
                {
                    return failExpression(*Expr, "logical rhs did not produce a boolean value");
                }
                // A terminating RHS contributes no incoming edge to the result.
                llvm::Value* RhsI1 = nullptr;
                if (RhsRes.Value)
                {
                    RhsI1 = convertStorageBoolToI1(RhsRes.Value, Builder);
                    Builder.CreateBr(EndBB);
                }

                Builder.SetInsertPoint(EndBB);
                llvm::PHINode* Phi = Builder.CreatePHI(Builder.getInt1Ty(), RhsI1 ? 2U : 1U, "logic.res");
                Phi->addIncoming(Builder.getInt1(IsLogicalOr), LhsDoneBB);
                if (RhsI1)
                {
                    Phi->addIncoming(RhsI1, RhsDoneBB);
                }
                return convertI1ToStorageBool(Phi, Builder);
            }

        case hir::HirExprKind::Cast:
            return emitCast(*hir::cast<hir::HirCastExpr>(Expr), Builder);

        case hir::HirExprKind::CheckCast:
            return emitCheckCast(*hir::cast<hir::HirCheckCastExpr>(Expr), Builder);

        case hir::HirExprKind::Call:
            return emitCall(*hir::cast<hir::HirCallExpr>(Expr), Builder);

        case hir::HirExprKind::Conditional:
            return emitConditional(*hir::cast<hir::HirConditionalExpr>(Expr), false, Builder);

        case hir::HirExprKind::StmtExpr:
            {
                const auto* SE = hir::cast<hir::HirStmtExpr>(Expr);
                ExpressionResult Result = ExpressionStatus::Failed;
                const auto EvaluateResult = [&]()
                {
                    Result = SE->ResultExpr ? emitExpression(SE->ResultExpr, Builder) : ExpressionStatus::Void;
                };
                emitBlock(SE->Block, Builder, EvaluateResult);
                return Result;
            }

        case hir::HirExprKind::Trap:
            emitTrap(hir::cast<hir::HirTrapExpr>(Expr)->TrapKind, Builder);
            return ExpressionStatus::Terminated;

        default:
            return failExpression(*Expr, "unsupported HIR expression");
        }
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitConditional(const hir::HirConditionalExpr& Expr, bool AsPlace, llvm::IRBuilder<>& Builder)
    {
        const auto TestRes = emitExpression(Expr.Cond, Builder);
        if (TestRes.stopsControlFlow())
        {
            return TestRes;
        }
        if (!TestRes.Value)
        {
            return ExpressionStatus::Failed;
        }
        auto& Ctx = Abi.llvmContext();
        auto* Then = llvm::BasicBlock::Create(Ctx, "cond.then", ActiveFunction);
        auto* Else = llvm::BasicBlock::Create(Ctx, "cond.else", ActiveFunction);
        auto* Merge = llvm::BasicBlock::Create(Ctx, "cond.end", ActiveFunction);
        Builder.CreateCondBr(convertStorageBoolToI1(TestRes.Value, Builder), Then, Else);
        llvm::Type* ResultType = AsPlace ? llvm::PointerType::getUnqual(Ctx) : Abi.lowerStorageType(Expr.type());
        if (!ResultType)
        {
            return failExpression(Expr, "missing storage type for conditional expression");
        }
        auto* Phi = ResultType->isVoidTy() ? nullptr : llvm::PHINode::Create(ResultType, 2U, AsPlace ? "cond.addr" : "cond.val", Merge);
        const auto EmitArm = [&](llvm::BasicBlock* Block, const hir::HirExpr* Arm)
        {
            Builder.SetInsertPoint(Block);
            if (!Arm)
            {
                fail(Expr.source(), Expr.span(), "missing conditional expression branch");
                return;
            }
            // A diverging arm has no place, but its call/trap must still be evaluated.
            const bool HasPlace = Arm->category() != hir::PlaceCategory::Rvalue;
            auto* Value = AsPlace && HasPlace ? emitPlaceAddr(Arm, Builder).Address : emitExpression(Arm, Builder).Value;
            if (!canEmit(Builder))
            {
                return;
            }
            if (Phi)
            {
                if (!Value || Value->getType() != ResultType || (AsPlace && !HasPlace))
                {
                    fail(Arm->source(), Arm->span(), "conditional branch type mismatch");
                    Builder.CreateUnreachable();
                    return;
                }
                Phi->addIncoming(Value, Builder.GetInsertBlock());
            }
            Builder.CreateBr(Merge);
        };
        EmitArm(Then, Expr.ThenExpr);
        EmitArm(Else, Expr.ElseExpr);
        if (llvm::pred_empty(Merge))
        {
            Merge->eraseFromParent();
            return Failed ? ExpressionStatus::Failed : ExpressionStatus::Terminated;
        }
        Builder.SetInsertPoint(Merge);
        if (!Phi)
        {
            return ExpressionStatus::Void;
        }
        return Phi;
    }

    llvm::Value* FunctionEmitter::emitUnaryArith(const hir::HirUnaryArithExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* Operand = emitRvalue(Expr.Operand, Builder);
        if (!Operand)
        {
            return nullptr;
        }

        const hir::SemType& Info = Session.typeTable().get(Expr.type());
        switch (Expr.Op)
        {
        case hir::HirUnaryOpKind::Plus:
            return Operand;
        case hir::HirUnaryOpKind::Negate:
            if (isFloatType(Info))
            {
                if (!Operand->getType()->isFloatingPointTy())
                {
                    fail(Expr.source(), Expr.span(), "expected floating-point operand for unary negation");
                    return nullptr;
                }
                return Builder.CreateFNeg(Operand, "fneg");
            }
            if (!Operand->getType()->isIntegerTy())
            {
                fail(Expr.source(), Expr.span(), "expected integer operand for unary negation");
                return nullptr;
            }
            return Builder.CreateNeg(Operand, "neg");
        case hir::HirUnaryOpKind::BitNot:
            if (!Operand->getType()->isIntegerTy())
            {
                fail(Expr.source(), Expr.span(), "expected integer operand for bitwise not");
                return nullptr;
            }
            return Builder.CreateNot(Operand, "bitnot");
        case hir::HirUnaryOpKind::LogicalNot:
            {
                llvm::Value* I1 = convertStorageBoolToI1(Operand, Builder);
                return convertI1ToStorageBool(Builder.CreateNot(I1, "lnot"), Builder);
            }
        }
        return nullptr;
    }

    llvm::Value* FunctionEmitter::emitBinaryArith(const hir::HirBinaryArithExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* Lhs = emitRvalue(Expr.Lhs, Builder);
        if (!Lhs)
        {
            return nullptr;
        }
        llvm::Value* Rhs = emitRvalue(Expr.Rhs, Builder);
        if (!Rhs)
        {
            return nullptr;
        }

        return emitBinaryOperation(Expr.Op, Expr.Lhs->type(), Expr.Rhs->type(), Lhs, Rhs, Builder);
    }

    llvm::Value* FunctionEmitter::emitFloatBinaryOp(hir::HirBinaryOpKind Op, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder)
    {
        switch (Op)
        {
        case hir::HirBinaryOpKind::Add:
            return Builder.CreateFAdd(Lhs, Rhs, "fadd");
        case hir::HirBinaryOpKind::Sub:
            return Builder.CreateFSub(Lhs, Rhs, "fsub");
        case hir::HirBinaryOpKind::Mul:
            return Builder.CreateFMul(Lhs, Rhs, "fmul");
        case hir::HirBinaryOpKind::Div:
            return Builder.CreateFDiv(Lhs, Rhs, "fdiv");
        case hir::HirBinaryOpKind::Eq:
            return convertI1ToStorageBool(Builder.CreateFCmpOEQ(Lhs, Rhs, "feq"), Builder);
        case hir::HirBinaryOpKind::Ne:
            return convertI1ToStorageBool(Builder.CreateFCmpUNE(Lhs, Rhs, "fne"), Builder);
        case hir::HirBinaryOpKind::Lt:
            return convertI1ToStorageBool(Builder.CreateFCmpOLT(Lhs, Rhs, "flt"), Builder);
        case hir::HirBinaryOpKind::Le:
            return convertI1ToStorageBool(Builder.CreateFCmpOLE(Lhs, Rhs, "fle"), Builder);
        case hir::HirBinaryOpKind::Gt:
            return convertI1ToStorageBool(Builder.CreateFCmpOGT(Lhs, Rhs, "fgt"), Builder);
        case hir::HirBinaryOpKind::Ge:
            return convertI1ToStorageBool(Builder.CreateFCmpOGE(Lhs, Rhs, "fge"), Builder);
        default:
            return nullptr;
        }
    }

    llvm::Value* FunctionEmitter::emitGuardedDivRem(bool IsMod, bool IsSigned, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Type* IntTy = Lhs->getType();
        llvm::Constant* Zero = llvm::ConstantInt::get(IntTy, 0U);
        emitTrapIf(Builder.CreateIsNull(Rhs, "div.iszero"), hir::HirTrapKind::DivideByZero, "div.trap", "div.nonzero", Builder);
        if (!IsSigned)
        {
            return IsMod ? Builder.CreateURem(Lhs, Rhs, "urem") : Builder.CreateUDiv(Lhs, Rhs, "udiv");
        }

        // Signed division/remainder: MIN / -1 -> MIN, MIN % -1 -> 0 without UB!
        const unsigned Bits = IntTy->getIntegerBitWidth();
        llvm::Constant* MinVal = llvm::ConstantInt::get(Ctx, llvm::APInt::getSignedMinValue(Bits));
        llvm::Constant* NegOne = llvm::ConstantInt::get(IntTy, static_cast<std::uint64_t>(-1), true);
        llvm::Value* IsMin = Builder.CreateICmpEQ(Lhs, MinVal);
        llvm::Value* IsNegOne = Builder.CreateICmpEQ(Rhs, NegOne);
        llvm::Value* IsOverflow = Builder.CreateAnd(IsMin, IsNegOne, "sdiv.min_neg1");

        llvm::BasicBlock* OverflowBB = llvm::BasicBlock::Create(Ctx, "sdiv.overflow", ActiveFunction);
        llvm::BasicBlock* NormalBB = llvm::BasicBlock::Create(Ctx, "sdiv.normal", ActiveFunction);
        llvm::BasicBlock* MergeBB = llvm::BasicBlock::Create(Ctx, "sdiv.end", ActiveFunction);
        Builder.CreateCondBr(IsOverflow, OverflowBB, NormalBB);

        Builder.SetInsertPoint(OverflowBB);
        Builder.CreateBr(MergeBB);

        Builder.SetInsertPoint(NormalBB);
        llvm::Value* NormalVal = IsMod ? Builder.CreateSRem(Lhs, Rhs, "srem") : Builder.CreateSDiv(Lhs, Rhs, "sdiv");
        Builder.CreateBr(MergeBB);

        Builder.SetInsertPoint(MergeBB);
        llvm::PHINode* Phi = Builder.CreatePHI(IntTy, 2U, IsMod ? "srem.res" : "sdiv.res");
        Phi->addIncoming(IsMod ? Zero : MinVal, OverflowBB);
        Phi->addIncoming(NormalVal, NormalBB);
        return Phi;
    }

    llvm::Value* FunctionEmitter::emitGuardedShift(bool IsShl, bool IsSigned, const hir::SemType& RhsInfo, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Type* LhsTy = Lhs->getType();
        llvm::Type* RhsTy = Rhs->getType();
        const unsigned LhsBits = LhsTy->getIntegerBitWidth();
        const unsigned RhsBits = RhsTy->getIntegerBitWidth();

        if (hir::isSignedIntegerType(RhsInfo))
        {
            emitTrapIf(Builder.CreateIsNeg(Rhs, "shift.isneg"), hir::HirTrapKind::NegativeShift, "shift.trap", "shift.nonneg", Builder);
        }

        // Compare before narrowing the shift count so an overshift cannot wrap into range.
        const unsigned CmpBits = std::max(RhsBits, 32U);
        llvm::Type* CmpTy = llvm::IntegerType::get(Ctx, CmpBits);
        llvm::Value* RhsCmp = Builder.CreateZExt(Rhs, CmpTy);
        llvm::Value* Overshift = Builder.CreateICmpUGE(RhsCmp, llvm::ConstantInt::get(CmpTy, LhsBits), "shift.overshift");

        llvm::BasicBlock* OverBB = llvm::BasicBlock::Create(Ctx, "shift.over", ActiveFunction);
        llvm::BasicBlock* InRangeBB = llvm::BasicBlock::Create(Ctx, "shift.inrange", ActiveFunction);
        llvm::BasicBlock* MergeBB = llvm::BasicBlock::Create(Ctx, "shift.end", ActiveFunction);
        Builder.CreateCondBr(Overshift, OverBB, InRangeBB);

        Builder.SetInsertPoint(OverBB);
        llvm::Value* OverVal = (!IsShl && IsSigned) ? Builder.CreateAShr(Lhs, llvm::ConstantInt::get(LhsTy, LhsBits - 1U), "shift.signfill") : llvm::ConstantInt::get(LhsTy, 0U);
        Builder.CreateBr(MergeBB);

        Builder.SetInsertPoint(InRangeBB);
        llvm::Value* ShiftAmt = Builder.CreateZExtOrTrunc(Rhs, LhsTy);
        llvm::Value* NormalVal = nullptr;
        if (IsShl)
        {
            NormalVal = Builder.CreateShl(Lhs, ShiftAmt, "shl", false, false);
        }
        else if (IsSigned)
        {
            NormalVal = Builder.CreateAShr(Lhs, ShiftAmt, "ashr", false);
        }
        else
        {
            NormalVal = Builder.CreateLShr(Lhs, ShiftAmt, "lshr", false);
        }
        Builder.CreateBr(MergeBB);

        Builder.SetInsertPoint(MergeBB);
        llvm::PHINode* Phi = Builder.CreatePHI(LhsTy, 2U, "shift.res");
        Phi->addIncoming(OverVal, OverBB);
        Phi->addIncoming(NormalVal, InRangeBB);
        return Phi;
    }

    llvm::Value* FunctionEmitter::emitBinaryOperation(hir::HirBinaryOpKind Op, hir::TypeId LhsType, hir::TypeId RhsType, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder)
    {
        const hir::SemType& LhsInfo = Session.typeTable().get(LhsType);
        const auto* LhsTy = Lhs->getType();
        const auto* RhsTy = Rhs->getType();
        const bool IsSigned = hir::isSignedIntegerType(LhsInfo);

        // Only shifts allow operands of different widths.
        if (Op == hir::HirBinaryOpKind::Shl || Op == hir::HirBinaryOpKind::Shr)
        {
            if (!LhsTy->isIntegerTy() || !RhsTy->isIntegerTy())
            {
                return nullptr;
            }
            return emitGuardedShift(Op == hir::HirBinaryOpKind::Shl, IsSigned, Session.typeTable().get(RhsType), Lhs, Rhs, Builder);
        }
        if (LhsTy != RhsTy)
        {
            return nullptr;
        }
        if (hir::isFloatType(LhsInfo))
        {
            return LhsTy->isFloatingPointTy() ? emitFloatBinaryOp(Op, Lhs, Rhs, Builder) : nullptr;
        }
        if (!LhsTy->isIntegerTy() && !LhsTy->isPointerTy())
        {
            return nullptr;
        }

        // Pointers and function addresses use the same ordering as unsigned integers.
        const auto Compare = [&](llvm::CmpInst::Predicate Predicate)
        {
            const auto Effective = IsSigned ? llvm::ICmpInst::getSignedPredicate(Predicate) : Predicate;
            return convertI1ToStorageBool(Builder.CreateICmp(Effective, Lhs, Rhs), Builder);
        };
        switch (Op)
        {
        case hir::HirBinaryOpKind::Eq:
            return Compare(llvm::CmpInst::ICMP_EQ);
        case hir::HirBinaryOpKind::Ne:
            return Compare(llvm::CmpInst::ICMP_NE);
        case hir::HirBinaryOpKind::Lt:
            return Compare(llvm::CmpInst::ICMP_ULT);
        case hir::HirBinaryOpKind::Le:
            return Compare(llvm::CmpInst::ICMP_ULE);
        case hir::HirBinaryOpKind::Gt:
            return Compare(llvm::CmpInst::ICMP_UGT);
        case hir::HirBinaryOpKind::Ge:
            return Compare(llvm::CmpInst::ICMP_UGE);
        default:
            break;
        }

        if (!LhsTy->isIntegerTy())
        {
            return nullptr;
        }
        // Ink integer arithmetic wraps, so LLVM must not assume signed or unsigned overflow is impossible.
        switch (Op)
        {
        case hir::HirBinaryOpKind::Add:
            return Builder.CreateAdd(Lhs, Rhs, "add");
        case hir::HirBinaryOpKind::Sub:
            return Builder.CreateSub(Lhs, Rhs, "sub");
        case hir::HirBinaryOpKind::Mul:
            return Builder.CreateMul(Lhs, Rhs, "mul");
        case hir::HirBinaryOpKind::BitAnd:
            return Builder.CreateAnd(Lhs, Rhs, "and");
        case hir::HirBinaryOpKind::BitOr:
            return Builder.CreateOr(Lhs, Rhs, "or");
        case hir::HirBinaryOpKind::BitXor:
            return Builder.CreateXor(Lhs, Rhs, "xor");
        case hir::HirBinaryOpKind::Div:
        case hir::HirBinaryOpKind::Mod:
            return emitGuardedDivRem(Op == hir::HirBinaryOpKind::Mod, IsSigned, Lhs, Rhs, Builder);
        default:
            return nullptr;
        }
    }

    llvm::Value* FunctionEmitter::emitCast(const hir::HirCastExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* Val = emitRvalue(Expr.Operand, Builder);
        if (!Val)
        {
            return nullptr;
        }

        const hir::SemType& SrcInfo = Session.typeTable().get(Expr.Operand->type());
        const hir::SemType& DstInfo = Session.typeTable().get(Expr.type());
        llvm::Type* DstTy = Abi.lowerStorageType(Expr.type());

        if (!DstTy || !DstTy->isSized())
        {
            return nullptr;
        }
        auto* SrcTy = Val->getType();
        switch (Expr.CastKind)
        {
        case hir::HirCastKind::IntExtendOrTrunc:
            if (!SrcTy->isIntegerTy() || !DstTy->isIntegerTy())
            {
                return nullptr;
            }
            return Builder.CreateIntCast(Val, DstTy, hir::isSignedIntegerType(SrcInfo));

        case hir::HirCastKind::FloatExtendOrTrunc:
            if (!SrcTy->isFloatingPointTy() || !DstTy->isFloatingPointTy())
            {
                return nullptr;
            }
            return Builder.CreateFPCast(Val, DstTy);

        case hir::HirCastKind::IntToFloat:
            if (!SrcTy->isIntegerTy() || !DstTy->isFloatingPointTy())
            {
                return nullptr;
            }
            return hir::isSignedIntegerType(SrcInfo) ? Builder.CreateSIToFP(Val, DstTy) : Builder.CreateUIToFP(Val, DstTy);

        case hir::HirCastKind::FloatToIntSaturating:
            if (!SrcTy->isFloatingPointTy() || !DstTy->isIntegerTy())
            {
                return nullptr;
            }
            {
                const llvm::Intrinsic::ID Id = hir::isSignedIntegerType(DstInfo) ? llvm::Intrinsic::fptosi_sat : llvm::Intrinsic::fptoui_sat;
                llvm::Function* SatFn = llvm::Intrinsic::getOrInsertDeclaration(&LlvmMod, Id, {DstTy, Val->getType()});
                return Builder.CreateCall(SatFn, {Val});
            }

        case hir::HirCastKind::BoolToInt:
            if (!SrcTy->isIntegerTy(8U) || !DstTy->isIntegerTy())
            {
                return nullptr;
            }
            return Builder.CreateZExt(convertStorageBoolToI1(Val, Builder), DstTy);

        case hir::HirCastKind::CharToInt:
            if (!SrcTy->isIntegerTy(32U) || !DstTy->isIntegerTy())
            {
                return nullptr;
            }
            return Builder.CreateZExtOrTrunc(Val, DstTy);

        case hir::HirCastKind::U8ToChar:
            if (!SrcTy->isIntegerTy(8U) || !DstTy->isIntegerTy(32U))
            {
                return nullptr;
            }
            return Builder.CreateZExt(Val, DstTy);

        case hir::HirCastKind::BitCast:
            if (!llvm::CastInst::isBitCastable(SrcTy, DstTy))
            {
                return nullptr;
            }
            return Builder.CreateBitCast(Val, DstTy);

        case hir::HirCastKind::PtrToAddr:
            if (!SrcTy->isPointerTy() || !DstTy->isIntegerTy())
            {
                return nullptr;
            }
            return Builder.CreatePtrToInt(Val, DstTy);

        case hir::HirCastKind::AddrToPtr:
            if (!SrcTy->isIntegerTy() || !DstTy->isPointerTy())
            {
                return nullptr;
            }
            return Builder.CreateIntToPtr(Val, DstTy);

        case hir::HirCastKind::PtrBitCast:
            return SrcTy->isPointerTy() && DstTy->isPointerTy() && SrcTy == DstTy ? Val : nullptr;

        case hir::HirCastKind::ExplicitConstCast:
        case hir::HirCastKind::ImplicitAddConst:
            return SrcTy == DstTy ? Val : nullptr;

        default:
            return nullptr;
        }
    }

    llvm::Value* FunctionEmitter::emitCheckCast(const hir::HirCheckCastExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* Val = emitRvalue(Expr.Operand, Builder);
        if (!Val)
        {
            return nullptr;
        }

        if (Expr.Operand->type() != Expr.type())
        {
            fail(Expr.source(), Expr.span(), "unsupported runtime check_cast target type");
            return nullptr;
        }
        if (Val->getType()->isPointerTy())
        {
            emitTrapIf(Builder.CreateIsNull(Val), hir::HirTrapKind::CheckCastFailed, "checkcast.fail", "checkcast.ok", Builder);
        }

        return Val;
    }
} // namespace ink::codegen
