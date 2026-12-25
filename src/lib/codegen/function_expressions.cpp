#include "ink/codegen/function_emitter.h"

#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/CFG.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Intrinsics.h>

#include <algorithm>

namespace ink::codegen
{
    namespace
    {
        bool isFloatType(const hir::SemType& Info) noexcept
        {
            return Info.Kind == hir::SemTypeKind::Float32 || Info.Kind == hir::SemTypeKind::Float64;
        }
    } // namespace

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
                const auto* Ref = static_cast<const hir::HirSlotRefExpr*>(PlaceExpr);
                if (Ref->Slot.valid() && Ref->Slot.Index < CurrentSlotAllocas.size())
                {
                    return ResultAddress{CurrentSlotAllocas[Ref->Slot.Index], CurrentSlotAligns[Ref->Slot.Index]};
                }
                return {};
            }

        case hir::HirExprKind::GlobalRef:
            {
                const auto* G = static_cast<const hir::HirGlobalRefExpr*>(PlaceExpr);
                const auto* Hdr = Session.findLoadedDeclHeader(G->GlobalDef);
                const bool IsFfi = Hdr != nullptr && Hdr->DecodedAttrs != nullptr && (Hdr->DecodedAttrs->IsLinkImport || Hdr->DecodedAttrs->IsLinkExport);
                const std::string Name = Mangler.mangleGlobalVar(G->GlobalDef, G->HostInstance);
                llvm::GlobalVariable* GV = LlvmMod.getNamedGlobal(formatAotLlvmGlobalName(Name, IsFfi));
                if (GV == nullptr)
                {
                    Failed = true;
                    return {};
                }
                return ResultAddress{GV, GV->getAlign().valueOrOne()};
            }

        case hir::HirExprKind::Conditional:
            return ResultAddress{emitConditional(*static_cast<const hir::HirConditionalExpr*>(PlaceExpr), true, Builder).Value, llvm::Align(1U)};

        case hir::HirExprKind::StmtExpr:
            {
                const auto* SE = static_cast<const hir::HirStmtExpr*>(PlaceExpr);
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
                const auto* D = static_cast<const hir::HirDerefExpr*>(PlaceExpr);
                llvm::Value* PtrVal = emitRvalue(D->PtrExpr, Builder);
                return ResultAddress{PtrVal, alignmentOfType(D->type())};
            }

        default:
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
            fail(Expr->source(), Expr->span(), "invalid expression type");
            return ExpressionStatus::Failed;
        }
        const auto Result = emitExpressionImpl(Expr, Builder);
        if (!Failed && Builder.GetInsertBlock()->getTerminator())
        {
            return ExpressionStatus::Terminated;
        }
        if (Failed || Result.Status == ExpressionStatus::Failed)
        {
            fail(Expr->source(), Expr->span(), "unsupported or invalid HIR expression");
            return ExpressionStatus::Failed;
        }
        return Result;
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitExpressionImpl(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder)
    {
        switch (Expr->kind())
        {
        case hir::HirExprKind::ConstVal:
            return Globals.lowerConstantValue(static_cast<const hir::HirConstValExpr*>(Expr)->Value, Expr->type());

        case hir::HirExprKind::SlotRef:
        case hir::HirExprKind::GlobalRef:
        case hir::HirExprKind::Deref:
            {
                const ResultAddress Addr = emitPlaceAddr(Expr, Builder);
                if (Addr.Address == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
                {
                    return nullptr;
                }
                llvm::Type* LoadTy = Abi.lowerStorageType(Expr->type());
                if (!LoadTy || !LoadTy->isSized())
                {
                    return nullptr;
                }
                return Builder.CreateAlignedLoad(LoadTy, Addr.Address, Addr.GuaranteedAlign);
            }

        case hir::HirExprKind::MoveSlot:
            {
                const auto* M = static_cast<const hir::HirMoveSlotExpr*>(Expr);
                if (!M->Slot.valid() || M->Slot.Index >= CurrentSlotAllocas.size())
                {
                    return nullptr;
                }
                llvm::Type* LoadTy = Abi.lowerStorageType(M->type());
                if (!LoadTy || !LoadTy->isSized() || !CurrentSlotAllocas[M->Slot.Index])
                {
                    return nullptr;
                }
                return Builder.CreateAlignedLoad(LoadTy, CurrentSlotAllocas[M->Slot.Index], CurrentSlotAligns[M->Slot.Index]);
            }

        case hir::HirExprKind::FuncRef:
            {
                const auto* F = static_cast<const hir::HirFuncRefExpr*>(Expr);
                const sema::SemFunctionDetail* FnDetail = Session.findFunctionDetail(F->FuncDef, F->InstanceKey);
                if (FnDetail == nullptr)
                {
                    Failed = true;
                    return nullptr;
                }
                return getOrDeclareFunction(F->FuncDef, F->InstanceKey, FnDetail->Signature.CanonicalSig, sema::MachineLinkageKind::ExternalDecl);
            }

        case hir::HirExprKind::AddressOf:
            return emitPlaceAddr(static_cast<const hir::HirAddressOfExpr*>(Expr)->PlaceExpr, Builder).Address;

        case hir::HirExprKind::BindRef:
            {
                llvm::Value* Address = emitPlaceAddr(static_cast<const hir::HirBindRefExpr*>(Expr)->TargetPlace, Builder).Address;
                if (Address == nullptr && Builder.GetInsertBlock()->getTerminator() == nullptr)
                {
                    Failed = true;
                }
                return Address;
            }

        case hir::HirExprKind::UnaryArith:
            return emitUnaryArith(*static_cast<const hir::HirUnaryArithExpr*>(Expr), Builder);

        case hir::HirExprKind::BinaryArith:
            return emitBinaryArith(*static_cast<const hir::HirBinaryArithExpr*>(Expr), Builder);

        case hir::HirExprKind::ShortCircuitLogical:
            {
                const auto* L = static_cast<const hir::HirShortCircuitLogicalExpr*>(Expr);
                llvm::LLVMContext& Ctx = Abi.llvmContext();
                llvm::Value* LhsVal = emitRvalue(L->Lhs, Builder);
                if (LhsVal == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
                {
                    return nullptr;
                }
                llvm::Value* LhsI1 = convertStorageBoolToI1(LhsVal, Builder);
                llvm::BasicBlock* LhsDoneBB = Builder.GetInsertBlock();
                llvm::BasicBlock* RhsBB = llvm::BasicBlock::Create(Ctx, L->IsLogicalOr ? "lor.rhs" : "land.rhs", ActiveFunction);
                llvm::BasicBlock* EndBB = llvm::BasicBlock::Create(Ctx, L->IsLogicalOr ? "lor.end" : "land.end", ActiveFunction);

                if (L->IsLogicalOr)
                {
                    Builder.CreateCondBr(LhsI1, EndBB, RhsBB);
                }
                else
                {
                    Builder.CreateCondBr(LhsI1, RhsBB, EndBB);
                }

                Builder.SetInsertPoint(RhsBB);
                llvm::Value* RhsVal = emitRvalue(L->Rhs, Builder);
                llvm::BasicBlock* RhsDoneBB = Builder.GetInsertBlock();
                if (!RhsVal && !RhsDoneBB->getTerminator())
                {
                    return nullptr;
                }
                llvm::Value* RhsI1 = RhsVal ? convertStorageBoolToI1(RhsVal, Builder) : nullptr;
                const bool RhsNormal = RhsDoneBB->getTerminator() == nullptr;
                if (RhsNormal)
                {
                    Builder.CreateBr(EndBB);
                }

                Builder.SetInsertPoint(EndBB);
                llvm::PHINode* Phi = Builder.CreatePHI(llvm::Type::getInt1Ty(Ctx), RhsNormal ? 2U : 1U, "logic.res");
                Phi->addIncoming(L->IsLogicalOr ? llvm::ConstantInt::getTrue(Ctx) : llvm::ConstantInt::getFalse(Ctx), LhsDoneBB);
                if (RhsNormal)
                {
                    Phi->addIncoming(RhsI1, RhsDoneBB);
                }
                return convertI1ToStorageBool(Phi, Builder);
            }

        case hir::HirExprKind::Cast:
            return emitCast(*static_cast<const hir::HirCastExpr*>(Expr), Builder);

        case hir::HirExprKind::CheckCast:
            return emitCheckCast(*static_cast<const hir::HirCheckCastExpr*>(Expr), Builder);

        case hir::HirExprKind::Call:
            return emitCall(*static_cast<const hir::HirCallExpr*>(Expr), Builder);

        case hir::HirExprKind::Conditional:
            return emitConditional(*static_cast<const hir::HirConditionalExpr*>(Expr), false, Builder);

        case hir::HirExprKind::StmtExpr:
            {
                const auto* SE = static_cast<const hir::HirStmtExpr*>(Expr);
                ExpressionResult Result = ExpressionStatus::Failed;
                const auto EvaluateResult = [&]()
                {
                    Result = SE->ResultExpr ? emitExpression(SE->ResultExpr, Builder) : ExpressionResult(ExpressionStatus::Void);
                };
                emitBlock(SE->Block, Builder, EvaluateResult);
                return Result;
            }

        case hir::HirExprKind::Trap:
            emitTrap(static_cast<const hir::HirTrapExpr*>(Expr)->TrapKind, Builder);
            return nullptr;

        default:
            return nullptr;
        }
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitConditional(const hir::HirConditionalExpr& Expr, bool AsPlace, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* Test = emitRvalue(Expr.Cond, Builder);
        if (!Test || Builder.GetInsertBlock()->getTerminator())
        {
            return nullptr;
        }
        auto& Ctx = Abi.llvmContext();
        auto* Then = llvm::BasicBlock::Create(Ctx, "cond.then", ActiveFunction);
        auto* Else = llvm::BasicBlock::Create(Ctx, "cond.else", ActiveFunction);
        auto* Merge = llvm::BasicBlock::Create(Ctx, "cond.end", ActiveFunction);
        Builder.CreateCondBr(convertStorageBoolToI1(Test, Builder), Then, Else);
        llvm::Type* ResultType = AsPlace ? llvm::PointerType::getUnqual(Ctx) : Abi.lowerStorageType(Expr.type());
        if (!ResultType)
        {
            return nullptr;
        }
        auto* Phi = ResultType->isVoidTy() ? nullptr : llvm::PHINode::Create(ResultType, 2U, AsPlace ? "cond.addr" : "cond.val", Merge);
        const auto EmitArm = [&](llvm::BasicBlock* Block, const hir::HirExpr* Arm)
        {
            Builder.SetInsertPoint(Block);
            if (!Arm)
            {
                Failed = true;
                return;
            }
            // A diverging arm has no place, but its call/trap must still be evaluated.
            const bool HasPlace = Arm->category() != hir::PlaceCategory::Rvalue;
            const auto Result = AsPlace && HasPlace ? ExpressionResult(emitPlaceAddr(Arm, Builder).Address) : emitExpression(Arm, Builder);
            auto* Value = Result.Value;
            if (Builder.GetInsertBlock()->getTerminator())
            {
                return;
            }
            if (Phi)
            {
                if (!Value || Value->getType() != ResultType || (AsPlace && !HasPlace))
                {
                    Failed = true;
                    Builder.CreateUnreachable();
                    return;
                }
                Phi->addIncoming(Value, Builder.GetInsertBlock());
            }
            Builder.CreateBr(Merge);
        };
        EmitArm(Then, Expr.ThenExpr);
        EmitArm(Else, Expr.ElseExpr);
        Builder.SetInsertPoint(Merge);
        if (llvm::pred_empty(Merge))
        {
            if (Phi)
            {
                Phi->eraseFromParent();
            }
            Builder.CreateUnreachable();
            return nullptr;
        }
        if (!Phi)
        {
            return ExpressionStatus::Void;
        }
        return Phi;
    }

    llvm::Value* FunctionEmitter::emitUnaryArith(const hir::HirUnaryArithExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* Operand = emitRvalue(Expr.Operand, Builder);
        if (Operand == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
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
                return Builder.CreateFNeg(Operand, "fneg");
            }
            // Wrapping two's-complement negation: sub 0, x without nsw!
            return Builder.CreateSub(llvm::ConstantInt::get(Operand->getType(), 0U), Operand, "neg", false, false);
        case hir::HirUnaryOpKind::BitNot:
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
        if (Lhs == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return nullptr;
        }
        llvm::Value* Rhs = emitRvalue(Expr.Rhs, Builder);
        if (Rhs == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return nullptr;
        }

        return emitBinaryOperation(Expr.Op, Expr.Lhs->type(), Expr.Rhs->type(), Lhs, Rhs, Builder);
    }

    llvm::Value* FunctionEmitter::emitBinaryOperation(hir::HirBinaryOpKind Op, hir::TypeId LhsType, hir::TypeId RhsType, llvm::Value* Lhs, llvm::Value* Rhs, llvm::IRBuilder<>& Builder)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        const hir::SemType& LhsInfo = Session.typeTable().get(LhsType);
        const hir::SemType& RhsInfo = Session.typeTable().get(RhsType);

        const bool Shift = Op == hir::HirBinaryOpKind::Shl || Op == hir::HirBinaryOpKind::Shr;
        if ((Shift && (!Lhs->getType()->isIntegerTy() || !Rhs->getType()->isIntegerTy())) || (!Shift && Lhs->getType() != Rhs->getType()) || (!Lhs->getType()->isIntegerTy() && !Lhs->getType()->isPointerTy() && !Lhs->getType()->isFloatingPointTy()))
        {
            return nullptr;
        }
        // Floating-point operations (strict IEEE 754, no FMA contraction, ordered comparisons except !=).
        if (isFloatType(LhsInfo))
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

        // Pointer / function / bool / char comparisons.
        if (LhsInfo.Kind == hir::SemTypeKind::Pointer || LhsInfo.Kind == hir::SemTypeKind::Function)
        {
            switch (Op)
            {
            case hir::HirBinaryOpKind::Eq:
                return convertI1ToStorageBool(Builder.CreateICmpEQ(Lhs, Rhs), Builder);
            case hir::HirBinaryOpKind::Ne:
                return convertI1ToStorageBool(Builder.CreateICmpNE(Lhs, Rhs), Builder);
            case hir::HirBinaryOpKind::Lt:
                return convertI1ToStorageBool(Builder.CreateICmpULT(Lhs, Rhs), Builder);
            case hir::HirBinaryOpKind::Le:
                return convertI1ToStorageBool(Builder.CreateICmpULE(Lhs, Rhs), Builder);
            case hir::HirBinaryOpKind::Gt:
                return convertI1ToStorageBool(Builder.CreateICmpUGT(Lhs, Rhs), Builder);
            case hir::HirBinaryOpKind::Ge:
                return convertI1ToStorageBool(Builder.CreateICmpUGE(Lhs, Rhs), Builder);
            default:
                return nullptr;
            }
        }

        const bool IsSigned = hir::isSignedIntegerType(LhsInfo);

        switch (Op)
        {
        // Wrapping two's-complement arithmetic: NEVER set nsw/nuw!
        case hir::HirBinaryOpKind::Add:
            return Builder.CreateAdd(Lhs, Rhs, "add", false, false);
        case hir::HirBinaryOpKind::Sub:
            return Builder.CreateSub(Lhs, Rhs, "sub", false, false);
        case hir::HirBinaryOpKind::Mul:
            return Builder.CreateMul(Lhs, Rhs, "mul", false, false);
        case hir::HirBinaryOpKind::BitAnd:
            return Builder.CreateAnd(Lhs, Rhs, "and");
        case hir::HirBinaryOpKind::BitOr:
            return Builder.CreateOr(Lhs, Rhs, "or");
        case hir::HirBinaryOpKind::BitXor:
            return Builder.CreateXor(Lhs, Rhs, "xor");

        case hir::HirBinaryOpKind::Div:
        case hir::HirBinaryOpKind::Mod:
            {
                const bool IsMod = Op == hir::HirBinaryOpKind::Mod;
                llvm::Type* IntTy = Lhs->getType();
                llvm::Constant* Zero = llvm::ConstantInt::get(IntTy, 0U);
                llvm::Value* IsZero = Builder.CreateICmpEQ(Rhs, Zero, "div.iszero");

                llvm::BasicBlock* TrapBB = llvm::BasicBlock::Create(Ctx, "div.trap", ActiveFunction);
                llvm::BasicBlock* NonZeroBB = llvm::BasicBlock::Create(Ctx, "div.nonzero", ActiveFunction);
                Builder.CreateCondBr(IsZero, TrapBB, NonZeroBB);

                Builder.SetInsertPoint(TrapBB);
                emitTrap(hir::HirTrapKind::DivideByZero, Builder);

                Builder.SetInsertPoint(NonZeroBB);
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

        case hir::HirBinaryOpKind::Shl:
        case hir::HirBinaryOpKind::Shr:
            {
                const bool IsShl = Op == hir::HirBinaryOpKind::Shl;
                llvm::Type* LhsTy = Lhs->getType();
                llvm::Type* RhsTy = Rhs->getType();
                const unsigned LhsBits = LhsTy->getIntegerBitWidth();
                const unsigned RhsBits = RhsTy->getIntegerBitWidth();

                // Negative shift check when right operand is signed.
                if (hir::isSignedIntegerType(RhsInfo))
                {
                    llvm::Value* IsNeg = Builder.CreateICmpSLT(Rhs, llvm::ConstantInt::get(RhsTy, 0U), "shift.isneg");
                    llvm::BasicBlock* TrapBB = llvm::BasicBlock::Create(Ctx, "shift.trap", ActiveFunction);
                    llvm::BasicBlock* NonNegBB = llvm::BasicBlock::Create(Ctx, "shift.nonneg", ActiveFunction);
                    Builder.CreateCondBr(IsNeg, TrapBB, NonNegBB);

                    Builder.SetInsertPoint(TrapBB);
                    emitTrap(hir::HirTrapKind::NegativeShift, Builder);

                    Builder.SetInsertPoint(NonNegBB);
                }

                // Compare shift count against W in rhs width (or wider if rhs is narrower than W).
                const unsigned CmpBits = std::max(RhsBits, 32U);
                llvm::Type* CmpTy = llvm::IntegerType::get(Ctx, CmpBits);
                llvm::Value* RhsCmp = RhsBits == CmpBits ? Rhs : Builder.CreateZExt(Rhs, CmpTy);
                llvm::Value* Overshift = Builder.CreateICmpUGE(RhsCmp, llvm::ConstantInt::get(CmpTy, LhsBits), "shift.overshift");

                llvm::BasicBlock* OverBB = llvm::BasicBlock::Create(Ctx, "shift.over", ActiveFunction);
                llvm::BasicBlock* InRangeBB = llvm::BasicBlock::Create(Ctx, "shift.inrange", ActiveFunction);
                llvm::BasicBlock* MergeBB = llvm::BasicBlock::Create(Ctx, "shift.end", ActiveFunction);
                Builder.CreateCondBr(Overshift, OverBB, InRangeBB);

                Builder.SetInsertPoint(OverBB);
                llvm::Value* OverVal = (!IsShl && IsSigned) ? Builder.CreateAShr(Lhs, llvm::ConstantInt::get(LhsTy, LhsBits - 1U), "shift.signfill") : llvm::ConstantInt::get(LhsTy, 0U);
                Builder.CreateBr(MergeBB);

                Builder.SetInsertPoint(InRangeBB);
                llvm::Value* ShiftAmt = Rhs;
                if (RhsBits < LhsBits)
                {
                    ShiftAmt = Builder.CreateZExt(Rhs, LhsTy);
                }
                else if (RhsBits > LhsBits)
                {
                    ShiftAmt = Builder.CreateTrunc(Rhs, LhsTy);
                }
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

        case hir::HirBinaryOpKind::Eq:
            return convertI1ToStorageBool(Builder.CreateICmpEQ(Lhs, Rhs), Builder);
        case hir::HirBinaryOpKind::Ne:
            return convertI1ToStorageBool(Builder.CreateICmpNE(Lhs, Rhs), Builder);
        case hir::HirBinaryOpKind::Lt:
            return convertI1ToStorageBool(IsSigned ? Builder.CreateICmpSLT(Lhs, Rhs) : Builder.CreateICmpULT(Lhs, Rhs), Builder);
        case hir::HirBinaryOpKind::Le:
            return convertI1ToStorageBool(IsSigned ? Builder.CreateICmpSLE(Lhs, Rhs) : Builder.CreateICmpULE(Lhs, Rhs), Builder);
        case hir::HirBinaryOpKind::Gt:
            return convertI1ToStorageBool(IsSigned ? Builder.CreateICmpSGT(Lhs, Rhs) : Builder.CreateICmpUGT(Lhs, Rhs), Builder);
        case hir::HirBinaryOpKind::Ge:
            return convertI1ToStorageBool(IsSigned ? Builder.CreateICmpSGE(Lhs, Rhs) : Builder.CreateICmpUGE(Lhs, Rhs), Builder);
        }
        return nullptr;
    }

    llvm::Value* FunctionEmitter::emitCast(const hir::HirCastExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* Val = emitRvalue(Expr.Operand, Builder);
        if (Val == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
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
            {
                if (!SrcTy->isIntegerTy() || !DstTy->isIntegerTy())
                {
                    return nullptr;
                }
                const unsigned SrcBits = SrcTy->getIntegerBitWidth();
                const unsigned DstBits = DstTy->getIntegerBitWidth();
                if (SrcBits == DstBits)
                {
                    return Val;
                }
                if (DstBits < SrcBits)
                {
                    return Builder.CreateTrunc(Val, DstTy);
                }
                return hir::isSignedIntegerType(SrcInfo) ? Builder.CreateSExt(Val, DstTy) : Builder.CreateZExt(Val, DstTy);
            }

        case hir::HirCastKind::FloatExtendOrTrunc:
            if (!SrcTy->isFloatingPointTy() || !DstTy->isFloatingPointTy())
            {
                return nullptr;
            }
            if (Val->getType() == DstTy)
            {
                return Val;
            }
            return DstTy->isDoubleTy() ? Builder.CreateFPExt(Val, DstTy) : Builder.CreateFPTrunc(Val, DstTy);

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
            {
                llvm::Value* I1 = convertStorageBoolToI1(Val, Builder);
                return Builder.CreateZExt(I1, DstTy);
            }

        case hir::HirCastKind::CharToInt:
            if (!SrcTy->isIntegerTy(32U) || !DstTy->isIntegerTy())
            {
                return nullptr;
            }
            {
                const unsigned DstBits = DstTy->getIntegerBitWidth();
                if (DstBits == 32U)
                {
                    return Val;
                }
                return DstBits < 32U ? Builder.CreateTrunc(Val, DstTy) : Builder.CreateZExt(Val, DstTy);
            }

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
        if (Val == nullptr || Builder.GetInsertBlock()->getTerminator() != nullptr)
        {
            return nullptr;
        }

        llvm::LLVMContext& Ctx = Abi.llvmContext();
        if (Expr.Operand->type() != Expr.TargetType)
        {
            Failed = true;
            return nullptr;
        }
        if (Val->getType()->isPointerTy())
        {
            llvm::Value* IsNull = Builder.CreateICmpEQ(Val, llvm::ConstantPointerNull::get(llvm::PointerType::getUnqual(Ctx)));
            llvm::BasicBlock* FailBB = llvm::BasicBlock::Create(Ctx, "checkcast.fail", ActiveFunction);
            llvm::BasicBlock* OkBB = llvm::BasicBlock::Create(Ctx, "checkcast.ok", ActiveFunction);
            Builder.CreateCondBr(IsNull, FailBB, OkBB);
            Builder.SetInsertPoint(FailBB);
            emitTrap(hir::HirTrapKind::CheckCastFailed, Builder);
            Builder.SetInsertPoint(OkBB);
            return Val;
        }

        return Val;
    }
} // namespace ink::codegen
