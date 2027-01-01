#include "ink/codegen/function_emitter.h"

#include "runtime_layouts.h"

#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/CFG.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Intrinsics.h>

#include <algorithm>
#include <limits>

namespace ink::codegen
{
    ResultAddress FunctionEmitter::emitPlaceAddr(const hir::HirExpr* PlaceExpr, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(PlaceExpr == nullptr, {});

        switch (PlaceExpr->kind())
        {
        case hir::HirExprKind::ConstVal:
            {
                // A local comptime const has no linkable declaration. Only
                // address uses need static storage for this frozen snapshot.
                const auto* Snapshot = hir::cast<hir::HirConstValExpr>(PlaceExpr);
                auto* Initializer = PlaceExpr->category() == hir::PlaceCategory::ConstPlace ? Globals.lowerConstantValue(Snapshot->Value, PlaceExpr->type()) : nullptr;
                if (!Initializer)
                {
                    fail(*PlaceExpr, "invalid immutable constant place");
                    return {};
                }
                const auto Alignment = alignmentOfType(PlaceExpr->type());
                auto* Storage = new llvm::GlobalVariable(LlvmMod, Initializer->getType(), true, llvm::GlobalValue::PrivateLinkage, Initializer, ".ink.snapshot");
                Storage->setAlignment(Alignment);
                return {Storage, Alignment};
            }
        case hir::HirExprKind::ArrayOrSliceIndex:
            return emitArrayIndex(*hir::cast<hir::HirArrayOrSliceIndexExpr>(PlaceExpr), Builder);
        case hir::HirExprKind::TupleElement:
            {
                const auto& Item = *hir::cast<hir::HirTupleElementExpr>(PlaceExpr);
                return fieldAddress(Item.Base->type(), emitAggregateSource(Item.Base, Builder), Item.ElementIndex, Builder);
            }
        case hir::HirExprKind::Await:
            {
                const auto* Await = hir::cast<hir::HirAwaitExpr>(PlaceExpr);
                llvm::Value* Val = emitAwait(*Await, true, Builder).Value;
                INK_RETURN_IF(!Val, {});
                const llvm::Align AccessAlign = PlaceExpr->isUnalignedPacked() ? llvm::Align(1U) : alignmentOfType(PlaceExpr->type());
                if (Val->getType()->isStructTy() && hir::hasTypeFlag(Session.typeTable().get(Await->type()).Flags, hir::TypeFlags::IsInterface))
                {
                    auto* DataPtr = Builder.CreateExtractValue(Val, 0U, "await.iface.data");
                    auto* ITablePtr = Builder.CreateExtractValue(Val, 1U, "await.iface.itable");
                    return ResultAddress{DataPtr, AccessAlign, ITablePtr};
                }
                return ResultAddress{Val, AccessAlign};
            }
        case hir::HirExprKind::FieldAccess:
            {
                const auto& Field = *hir::cast<hir::HirFieldAccessExpr>(PlaceExpr);
                return fieldAddress(Field.Base->type(), emitAggregateSource(Field.Base, Builder), Field.FieldIndex, Builder);
            }
        case hir::HirExprKind::SlotRef:
            {
                const auto* Ref = hir::cast<hir::HirSlotRefExpr>(PlaceExpr);
                const ResultAddress Addr = slotAddress(Ref->Slot);
                if (!Addr.Address)
                {
                    fail(*PlaceExpr, "invalid local slot reference");
                }
                return Addr;
            }

        case hir::HirExprKind::GlobalRef:
            {
                const auto* G = hir::cast<hir::HirGlobalRefExpr>(PlaceExpr);
                llvm::GlobalVariable* GV = Globals.resolveDeclaredGlobal(G->GlobalDef, G->HostInstance);
                if (GV == nullptr)
                {
                    fail(*PlaceExpr, "undeclared global variable reference");
                    return {};
                }
                return ResultAddress{GV, GV->getAlign().valueOrOne()};
            }

        case hir::HirExprKind::Conditional:
            {
                const auto* Cond = hir::cast<hir::HirConditionalExpr>(PlaceExpr);
                llvm::Value* Val = emitConditional(*Cond, true, Builder).Value;
                INK_RETURN_IF(!Val, {});
                const llvm::Align AccessAlign = PlaceExpr->isUnalignedPacked() ? llvm::Align(1U) : alignmentOfType(PlaceExpr->type());
                if (Val->getType()->isStructTy() && hir::hasTypeFlag(Session.typeTable().get(Cond->type()).Flags, hir::TypeFlags::IsInterface))
                {
                    auto* DataPtr = Builder.CreateExtractValue(Val, 0U, "cond.iface.data");
                    auto* ITablePtr = Builder.CreateExtractValue(Val, 1U, "cond.iface.itable");
                    return ResultAddress{DataPtr, AccessAlign, ITablePtr};
                }
                return ResultAddress{Val, AccessAlign};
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
                INK_RETURN_IF(PtrVal == nullptr, {});
                const llvm::Align AccessAlign = D->isUnalignedPacked() ? llvm::Align(1U) : alignmentOfType(D->type());
                if (PtrVal->getType()->isStructTy() && hir::hasTypeFlag(Session.typeTable().get(D->type()).Flags, hir::TypeFlags::IsInterface))
                {
                    auto* DataPtr = Builder.CreateExtractValue(PtrVal, 0U, "deref.iface.data");
                    auto* ITablePtr = Builder.CreateExtractValue(PtrVal, 1U, "deref.iface.itable");
                    return ResultAddress{DataPtr, AccessAlign, ITablePtr};
                }
                return ResultAddress{PtrVal, AccessAlign};
            }

        default:
            fail(*PlaceExpr, "unsupported place expression");
            return {};
        }
    }

    llvm::Value* FunctionEmitter::emitRvalue(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder)
    {
        const auto Result = emitExpression(Expr, Builder);
        if (Result.Status == ExpressionStatus::Void)
        {
            fail(*Expr, "expected a value from a void expression");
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
        INK_RETURN_IF(Builder.GetInsertBlock()->getTerminator(), ExpressionStatus::Terminated);
        INK_RETURN_IF(!Session.typeTable().contains(Expr->type()), failExpression(*Expr, "invalid expression type"));
        // Normalize control flow here, including terminators emitted by statement cleanups.
        const auto Result = emitExpressionImpl(Expr, Builder);
        INK_RETURN_IF(!Failed && Builder.GetInsertBlock()->getTerminator(), ExpressionStatus::Terminated);
        INK_RETURN_IF(Failed || Result.Status == ExpressionStatus::Failed, failExpression(*Expr, "unsupported or invalid HIR expression"));
        return Result;
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitExpressionImpl(const hir::HirExpr* Expr, llvm::IRBuilder<>& Builder)
    {
        switch (Expr->kind())
        {
        case hir::HirExprKind::ConstVal:
            return Globals.lowerConstantValue(hir::cast<hir::HirConstValExpr>(Expr)->Value, Expr->type());

        case hir::HirExprKind::HeapNew:
            {
                const auto& New = *hir::cast<hir::HirHeapNewExpr>(Expr);
                return emitNew(New, New.Plan, nullptr, New.OrderedEvalArgs, New.ParamToEvalOrderMap, Builder);
            }
        case hir::HirExprKind::PlacementNew:
            {
                const auto& New = *hir::cast<hir::HirPlacementNewExpr>(Expr);
                INK_RETURN_IF(!New.PlacementAddress, failExpression(New, "missing placement address"));
                return emitNew(New, New.Plan, New.PlacementAddress, New.OrderedEvalArgs, New.ParamToEvalOrderMap, Builder);
            }
        case hir::HirExprKind::HeapDelete:
            return emitDelete(*hir::cast<hir::HirHeapDeleteExpr>(Expr), Builder);
        case hir::HirExprKind::ExplicitDeinit:
            {
                const auto* Place = hir::cast<hir::HirExplicitDeinitExpr>(Expr)->PlaceExpr;
                INK_RETURN_IF(!Place || Place->category() != hir::PlaceCategory::MutablePlace || Place->isUnalignedPacked(), failExpression(*Expr, "explicit destruction requires an aligned mutable place"));
                const auto Address = emitPlaceAddr(Place, Builder);
                INK_RETURN_IF(Builder.GetInsertBlock()->getTerminator(), ExpressionStatus::Terminated);
                INK_RETURN_IF(!Address.Address, ExpressionStatus::Failed);
                const auto& PlaceInfo = Session.typeTable().get(Place->type());
                if (hir::hasTypeFlag(PlaceInfo.Flags, hir::TypeFlags::IsClass | hir::TypeFlags::IsInterface))
                {
                    emitPolymorphicDrop(Place->type(), Address, Builder);
                }
                else
                {
                    emitDrop(Place->type(), Address, Builder);
                }
                return ExpressionStatus::Void;
            }

        case hir::HirExprKind::GeneratorNext:
            {
                const auto Dest = temporaryStorage(Expr->type(), "next.task");
                INK_RETURN_IF(!emitGeneratorNext(*hir::cast<hir::HirGeneratorNextExpr>(Expr), Dest, Builder), ExpressionStatus::Failed);
                return Builder.CreateAlignedLoad(Abi.lowerStorageType(Expr->type()), Dest.Address, Dest.GuaranteedAlign);
            }
        case hir::HirExprKind::Construct:
            {
                const auto& Ctor = *hir::cast<hir::HirConstructExpr>(Expr);
                auto Addr = resolveDestination(Ctor.Destination, Builder);
                if (!Addr.Address)
                {
                    Addr = temporaryStorage(Expr->type(), "constructed");
                }
                INK_RETURN_IF(!emitConstruct(Ctor, Addr, Builder), ExpressionStatus::Failed);
                return Builder.CreateAlignedLoad(Abi.lowerStorageType(Expr->type()), Addr.Address, Addr.GuaranteedAlign);
            }
        case hir::HirExprKind::FieldAccess:
        case hir::HirExprKind::TupleElement:
        case hir::HirExprKind::ArrayOrSliceIndex:
        case hir::HirExprKind::SlotRef:
        case hir::HirExprKind::GlobalRef:
        case hir::HirExprKind::Deref:
            {
                const ResultAddress Addr = emitPlaceAddr(Expr, Builder);
                INK_RETURN_IF(Builder.GetInsertBlock()->getTerminator() != nullptr, ExpressionStatus::Terminated);
                INK_RETURN_IF(Addr.Address == nullptr, ExpressionStatus::Failed);
                llvm::Type* LoadTy = Abi.lowerStorageType(Expr->type());
                INK_RETURN_IF(!LoadTy || !LoadTy->isSized(), failExpression(*Expr, "missing sized storage type for load"));
                return Builder.CreateAlignedLoad(LoadTy, Addr.Address, Addr.GuaranteedAlign);
            }

        case hir::HirExprKind::MovePlace:
            {
                const auto* Move = hir::cast<hir::HirMovePlaceExpr>(Expr);
                const ResultAddress Addr = emitPlaceAddr(Move->PlaceExpr, Builder);
                llvm::Type* Storage = Abi.lowerStorageType(Move->type());
                INK_RETURN_IF(!Addr.Address || !Storage || !Storage->isSized(), failExpression(*Expr, "manual move requires addressable sized storage"));
                // Reconstruction remains the caller's responsibility. The host still owns its drop flag.
                return Builder.CreateAlignedLoad(Storage, Addr.Address, Addr.GuaranteedAlign);
            }

        case hir::HirExprKind::MoveSlot:
            {
                const auto* M = hir::cast<hir::HirMoveSlotExpr>(Expr);
                auto Addr = slotAddress(M->Slot);
                INK_RETURN_IF(!Addr.Address, failExpression(*Expr, "invalid local slot in move expression"));
                auto Type = ActiveBody->LocalSlots[M->Slot.Index].Type;
                if (M->PartialMovePath.empty())
                {
                    emitDropFlagStore(ActiveBody->LocalSlots[M->Slot.Index].DropFlag, false, Builder);
                }
                else
                {
                    Addr = projectStorage(Type, Addr, M->PartialMovePath, Builder, true);
                    INK_RETURN_IF(!Addr.Address || Type != M->type(), failExpression(*Expr, "invalid partial move projection"));
                }
                llvm::Type* LoadTy = Abi.lowerStorageType(M->type());
                INK_RETURN_IF(!LoadTy || !LoadTy->isSized(), failExpression(*Expr, "missing sized storage type for move"));
                return Builder.CreateAlignedLoad(LoadTy, Addr.Address, Addr.GuaranteedAlign);
            }

        case hir::HirExprKind::FuncRef:
            {
                const auto* F = hir::cast<hir::HirFuncRefExpr>(Expr);
                const sema::SemFunctionDetail* FnDetail = Session.findFunctionDetail(F->FuncDef, F->InstanceKey);
                INK_RETURN_IF(FnDetail == nullptr, failExpression(*Expr, "missing function detail for function reference"));
                return getOrDeclareFunction(F->FuncDef, F->InstanceKey, FnDetail->Signature.CanonicalSig, sema::MachineLinkageKind::ExternalDecl);
            }

        case hir::HirExprKind::AddressOf:
            {
                const auto Place = emitPlaceAddr(hir::cast<hir::HirAddressOfExpr>(Expr)->PlaceExpr, Builder);
                INK_RETURN_IF(Builder.GetInsertBlock()->getTerminator() != nullptr, ExpressionStatus::Terminated);
                INK_RETURN_IF(Place.Address == nullptr, ExpressionStatus::Failed);
                if (Place.InterfaceTable != nullptr)
                {
                    auto* FatTy = Abi.lowerStorageType(Expr->type());
                    INK_RETURN_IF(!FatTy || !FatTy->isStructTy(), failExpression(*Expr, "invalid interface address-of type"));
                    llvm::Value* Fat = llvm::PoisonValue::get(FatTy);
                    Fat = Builder.CreateInsertValue(Fat, Place.Address, 0U);
                    return Builder.CreateInsertValue(Fat, Place.InterfaceTable, 1U);
                }
                return Place.Address;
            }

        case hir::HirExprKind::BindRef:
            {
                const auto Place = emitPlaceAddr(hir::cast<hir::HirBindRefExpr>(Expr)->TargetPlace, Builder);
                INK_RETURN_IF(Builder.GetInsertBlock()->getTerminator() != nullptr, ExpressionStatus::Terminated);
                INK_RETURN_IF(Place.Address == nullptr, failExpression(*Expr, "invalid reference binding target place"));
                if (Place.InterfaceTable != nullptr)
                {
                    auto* FatTy = Abi.lowerStorageType(Expr->type());
                    INK_RETURN_IF(!FatTy || !FatTy->isStructTy(), failExpression(*Expr, "invalid interface reference binding type"));
                    llvm::Value* Fat = llvm::PoisonValue::get(FatTy);
                    Fat = Builder.CreateInsertValue(Fat, Place.Address, 0U);
                    return Builder.CreateInsertValue(Fat, Place.InterfaceTable, 1U);
                }
                return Place.Address;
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
                INK_RETURN_IF(LhsRes.stopsControlFlow(), LhsRes);
                INK_RETURN_IF(!LhsRes.Value, ExpressionStatus::Failed);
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
                INK_RETURN_IF(RhsRes.Status == ExpressionStatus::Failed, RhsRes);
                INK_RETURN_IF(RhsRes.Status == ExpressionStatus::Void, failExpression(*Expr, "logical rhs did not produce a boolean value"));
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

        case hir::HirExprKind::MakeClosure:
            {
                const auto* Closure = hir::cast<hir::HirMakeClosureExpr>(Expr);
                const auto Dest = Closure->Destination.isNone() ? temporaryStorage(Closure->type(), "closure.tmp") : resolveDestination(Closure->Destination, Builder);
                INK_RETURN_IF(!Dest.Address || !emitMakeClosure(*Closure, Dest, Builder), ExpressionStatus::Failed);
                return Builder.CreateAlignedLoad(Abi.lowerStorageType(Closure->type()), Dest.Address, Dest.GuaranteedAlign);
            }

        case hir::HirExprKind::Cast:
            return emitCast(*hir::cast<hir::HirCastExpr>(Expr), Builder);

        case hir::HirExprKind::CheckCast:
            return emitCheckCast(*hir::cast<hir::HirCheckCastExpr>(Expr), Builder);

        case hir::HirExprKind::Await:
            return emitAwait(*hir::cast<hir::HirAwaitExpr>(Expr), false, Builder);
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

        case hir::HirExprKind::ComptimeTypeQuery:
            return emitComptimeTypeQuery(*hir::cast<hir::HirComptimeTypeQueryExpr>(Expr), Builder);

        case hir::HirExprKind::DynamicReflectQuery:
            return emitDynamicReflectQuery(*hir::cast<hir::HirDynamicReflectQueryExpr>(Expr), Builder);

        case hir::HirExprKind::SliceRange:
            {
                const auto* SR = hir::cast<hir::HirSliceRangeExpr>(Expr);
                const auto& BaseInfo = Session.typeTable().get(SR->Base->type());
                auto& Ctx = Abi.llvmContext();
                auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
                auto* USizeTy = Abi.pointerSizedIntType();
                llvm::Value* BasePtr = nullptr;
                llvm::Value* BaseLen = nullptr;
                if (BaseInfo.Kind == hir::SemTypeKind::Slice)
                {
                    llvm::Value* SliceVal = emitRvalue(SR->Base, Builder);
                    INK_RETURN_IF(!SliceVal, ExpressionStatus::Failed);
                    BasePtr = Builder.CreateExtractValue(SliceVal, 0U, "srange.data");
                    BaseLen = Builder.CreateExtractValue(SliceVal, 1U, "srange.len");
                }
                else
                {
                    const ResultAddress BaseAddr = emitPlaceAddr(SR->Base, Builder);
                    INK_RETURN_IF(!BaseAddr.Address, ExpressionStatus::Failed);
                    BasePtr = BaseAddr.Address;
                    BaseLen = llvm::ConstantInt::get(USizeTy, BaseInfo.ArrayCount);
                }
                llvm::Value* StartVal = llvm::ConstantInt::get(USizeTy, 0U);
                if (SR->StartExpr)
                {
                    StartVal = emitRvalue(SR->StartExpr, Builder);
                    INK_RETURN_IF(!StartVal, ExpressionStatus::Failed);
                }
                llvm::Value* EndVal = BaseLen;
                if (SR->EndExpr)
                {
                    EndVal = emitRvalue(SR->EndExpr, Builder);
                    INK_RETURN_IF(!EndVal, ExpressionStatus::Failed);
                    if (SR->Inclusive)
                    {
                        llvm::Value* MaxVal = llvm::ConstantInt::get(USizeTy, ~std::uint64_t{0U});
                        llvm::Value* Over = Builder.CreateICmpEQ(EndVal, MaxVal, "srange.ovf");
                        auto* TrapBB = llvm::BasicBlock::Create(Ctx, "srange.ovf.trap", ActiveFunction);
                        auto* ContBB = llvm::BasicBlock::Create(Ctx, "srange.ovf.ok", ActiveFunction);
                        Builder.CreateCondBr(Over, TrapBB, ContBB);
                        Builder.SetInsertPoint(TrapBB);
                        emitTrap(hir::HirTrapKind::BoundsCheck, Builder);
                        Builder.SetInsertPoint(ContBB);
                        EndVal = Builder.CreateAdd(EndVal, llvm::ConstantInt::get(USizeTy, 1U), "srange.end.inc");
                    }
                }
                llvm::Value* BadBounds = Builder.CreateOr(Builder.CreateICmpUGT(StartVal, EndVal), Builder.CreateICmpUGT(EndVal, BaseLen), "srange.bad");
                auto* TrapBB = llvm::BasicBlock::Create(Ctx, "srange.trap", ActiveFunction);
                auto* OkBB = llvm::BasicBlock::Create(Ctx, "srange.ok", ActiveFunction);
                Builder.CreateCondBr(BadBounds, TrapBB, OkBB);
                Builder.SetInsertPoint(TrapBB);
                emitTrap(hir::HirTrapKind::BoundsCheck, Builder);
                Builder.SetInsertPoint(OkBB);
                llvm::Value* NewLen = Builder.CreateSub(EndVal, StartVal, "srange.newlen");
                auto* ElemStorageTy = Abi.lowerStorageType(BaseInfo.ElementType);
                INK_RETURN_IF(!ElemStorageTy || !ElemStorageTy->isSized(), failExpression(*Expr, "unsized slice element"));
                llvm::Value* IsEmpty = Builder.CreateICmpEQ(NewLen, llvm::ConstantInt::get(USizeTy, 0U), "srange.empty");
                auto* EmptyBB = llvm::BasicBlock::Create(Ctx, "srange.zero", ActiveFunction);
                auto* NonEmptyBB = llvm::BasicBlock::Create(Ctx, "srange.nonempty", ActiveFunction);
                auto* DoneBB = llvm::BasicBlock::Create(Ctx, "srange.done", ActiveFunction);
                Builder.CreateCondBr(IsEmpty, EmptyBB, NonEmptyBB);

                Builder.SetInsertPoint(EmptyBB);
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(NonEmptyBB);
                llvm::Value* ShiftedPtr = Builder.CreateInBoundsGEP(ElemStorageTy, BasePtr, StartVal, "srange.ptr");
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(DoneBB);
                auto* FinalPtr = Builder.CreatePHI(PtrTy, 2U, "srange.final_ptr");
                FinalPtr->addIncoming(llvm::ConstantPointerNull::get(PtrTy), EmptyBB);
                FinalPtr->addIncoming(ShiftedPtr, NonEmptyBB);
                auto* SliceTy = Abi.lowerStorageType(SR->type());
                llvm::Value* Out = llvm::PoisonValue::get(SliceTy);
                Out = Builder.CreateInsertValue(Out, FinalPtr, 0U);
                Out = Builder.CreateInsertValue(Out, NewLen, 1U);
                return Out;
            }

        case hir::HirExprKind::Trap:
            emitTrap(hir::cast<hir::HirTrapExpr>(Expr)->TrapKind, Builder);
            return ExpressionStatus::Terminated;

        default:
            return failExpression(*Expr, "unsupported HIR expression");
        }
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitConditional(const hir::HirConditionalExpr& Expr, bool AsPlace, llvm::IRBuilder<>& Builder, ResultAddress Dest)
    {
        const auto TestRes = emitExpression(Expr.Cond, Builder);
        INK_RETURN_IF(TestRes.stopsControlFlow(), TestRes);
        INK_RETURN_IF(!TestRes.Value, ExpressionStatus::Failed);
        auto& Ctx = Abi.llvmContext();
        auto* Then = llvm::BasicBlock::Create(Ctx, "cond.then", ActiveFunction);
        auto* Else = llvm::BasicBlock::Create(Ctx, "cond.else", ActiveFunction);
        auto* Merge = llvm::BasicBlock::Create(Ctx, "cond.end", ActiveFunction);
        Builder.CreateCondBr(convertStorageBoolToI1(TestRes.Value, Builder), Then, Else);
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        const bool IsInterfacePlace = AsPlace && hir::hasTypeFlag(Session.typeTable().get(Expr.type()).Flags, hir::TypeFlags::IsInterface);
        llvm::Type* ResultType = AsPlace ? (IsInterfacePlace ? static_cast<llvm::Type*>(llvm::StructType::get(Ctx, {PtrTy, PtrTy}, false)) : static_cast<llvm::Type*>(PtrTy)) : Abi.lowerStorageType(Expr.type());
        INK_RETURN_IF(!ResultType, failExpression(Expr, "missing storage type for conditional expression"));
        auto* Phi = ResultType->isVoidTy() || Dest.Address ? nullptr : llvm::PHINode::Create(ResultType, 2U, AsPlace ? "cond.addr" : "cond.val", Merge);
        const auto EmitArm = [&](llvm::BasicBlock* Block, const hir::HirExpr* Arm)
        {
            Builder.SetInsertPoint(Block);
            if (!Arm)
            {
                fail(Expr, "missing conditional expression branch");
                return;
            }
            if (Dest.Address && Arm->type() == Expr.type())
            {
                if (emitInto(Arm, Dest, Builder))
                {
                    branchIfOpen(Merge, Builder);
                }
                return;
            }
            // A diverging arm has no place, but its call/trap must still be evaluated.
            const bool HasPlace = Arm->category() != hir::PlaceCategory::Rvalue;
            llvm::Value* Value = nullptr;
            if (AsPlace && HasPlace)
            {
                const ResultAddress Place = emitPlaceAddr(Arm, Builder);
                if (IsInterfacePlace)
                {
                    if (Place.Address && Place.InterfaceTable)
                    {
                        Value = llvm::PoisonValue::get(ResultType);
                        Value = Builder.CreateInsertValue(Value, Place.Address, 0U, "cond.iface.data");
                        Value = Builder.CreateInsertValue(Value, Place.InterfaceTable, 1U, "cond.iface.itable");
                    }
                }
                else
                {
                    Value = Place.Address;
                }
            }
            else
            {
                Value = emitExpression(Arm, Builder).Value;
            }
            INK_RETURN_IF(!canEmit(Builder));
            if (Phi)
            {
                if (!Value || Value->getType() != ResultType || (AsPlace && !HasPlace))
                {
                    fail(*Arm, "conditional branch type mismatch");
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
        INK_RETURN_IF(!Phi, ExpressionStatus::Void);
        return Phi;
    }

    llvm::Value* FunctionEmitter::emitUnaryArith(const hir::HirUnaryArithExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        llvm::Value* Operand = emitRvalue(Expr.Operand, Builder);
        INK_RETURN_IF(!Operand, nullptr);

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
                    fail(Expr, "expected floating-point operand for unary negation");
                    return nullptr;
                }
                return Builder.CreateFNeg(Operand, "fneg");
            }
            if (!Operand->getType()->isIntegerTy())
            {
                fail(Expr, "expected integer operand for unary negation");
                return nullptr;
            }
            return Builder.CreateNeg(Operand, "neg");
        case hir::HirUnaryOpKind::BitNot:
            if (!Operand->getType()->isIntegerTy())
            {
                fail(Expr, "expected integer operand for bitwise not");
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
        if (Expr.Lhs->type() == Session.typeTable().builtinString())
        {
            auto* StorageTy = Abi.lowerStorageType(Expr.Lhs->type());
            INK_RETURN_IF(!StorageTy, nullptr);
            ResultAddress LhsSlot;
            bool OwnsLhsTemp = false;
            if (Expr.Lhs->category() != hir::PlaceCategory::Rvalue)
            {
                // Preserve the left place address and defer loading the live
                // string descriptor until after RHS evaluation (emit.md#arch-codegen-functions).
                LhsSlot = emitPlaceAddr(Expr.Lhs, Builder);
                INK_RETURN_IF(!LhsSlot.Address || !canEmit(Builder), nullptr);
            }
            else
            {
                LhsSlot = temporaryStorage(Expr.Lhs->type(), "string.lhs.temp");
                INK_RETURN_IF(!LhsSlot.Address || !emitInto(Expr.Lhs, LhsSlot, Builder), nullptr);
                OwnsLhsTemp = (Expr.Lhs->kind() != hir::HirExprKind::ConstVal);
            }
            llvm::Value* Rhs = emitRvalue(Expr.Rhs, Builder);
            if (!Rhs || !canEmit(Builder))
            {
                if (OwnsLhsTemp && canEmit(Builder))
                {
                    emitDrop(Expr.Lhs->type(), LhsSlot, Builder);
                }
                return nullptr;
            }
            llvm::Value* Lhs = Builder.CreateAlignedLoad(StorageTy, LhsSlot.Address, LhsSlot.GuaranteedAlign, "string.lhs.val");
            auto* Result = emitBinaryOperation(Expr.Op, Expr.Lhs->type(), Expr.Rhs->type(), Lhs, Rhs, Builder);
            if (Result)
            {
                if (Expr.Rhs->category() == hir::PlaceCategory::Rvalue && Expr.Rhs->kind() != hir::HirExprKind::ConstVal)
                {
                    const auto Slot = temporaryStorage(Expr.Rhs->type(), "string.rhs.temp");
                    Builder.CreateAlignedStore(Rhs, Slot.Address, Slot.GuaranteedAlign);
                    emitDrop(Expr.Rhs->type(), Slot, Builder);
                }
                if (OwnsLhsTemp)
                {
                    emitDrop(Expr.Lhs->type(), LhsSlot, Builder);
                }
            }
            return Result;
        }
        llvm::Value* Lhs = emitRvalue(Expr.Lhs, Builder);
        INK_RETURN_IF(!Lhs, nullptr);
        llvm::Value* Rhs = emitRvalue(Expr.Rhs, Builder);
        INK_RETURN_IF(!Rhs, nullptr);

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
        INK_RETURN_IF(!IsSigned, IsMod ? Builder.CreateURem(Lhs, Rhs, "urem") : Builder.CreateUDiv(Lhs, Rhs, "udiv"));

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
        const unsigned CmpBits = std::max<unsigned>(RhsBits, std::numeric_limits<decltype(LhsBits)>::digits);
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
            INK_RETURN_IF(!LhsTy->isIntegerTy() || !RhsTy->isIntegerTy(), nullptr);
            return emitGuardedShift(Op == hir::HirBinaryOpKind::Shl, IsSigned, Session.typeTable().get(RhsType), Lhs, Rhs, Builder);
        }
        INK_RETURN_IF(LhsTy != RhsTy, nullptr);
        if (LhsInfo.Kind == hir::SemTypeKind::String)
        {
            INK_RETURN_IF(LhsTy != Abi.lowerStorageType(LhsType), nullptr);
            if (Op == hir::HirBinaryOpKind::Add)
            {
                auto* Concat = getOrDeclareRuntime(hir::runtime::StringConcat);
                INK_RETURN_IF(!Concat, nullptr);
                const auto Left = temporaryStorage(LhsType, "string.left");
                const auto Right = temporaryStorage(LhsType, "string.right");
                const auto Out = temporaryStorage(LhsType, "string.concat");
                Builder.CreateAlignedStore(Lhs, Left.Address, Left.GuaranteedAlign);
                Builder.CreateAlignedStore(Rhs, Right.Address, Right.GuaranteedAlign);
                Builder.CreateCall(Concat, {Out.Address, Left.Address, Right.Address});
                return Builder.CreateAlignedLoad(Lhs->getType(), Out.Address, Out.GuaranteedAlign);
            }
            // Compare bytes up to the shorter logical length (handles static, heap, and inline SSO strings).
            // The tag bits and trailing sentinel do not participate; embedded NULs do.
            const auto LeftSlot = temporaryStorage(LhsType, "string.cmp.lhs");
            const auto RightSlot = temporaryStorage(RhsType, "string.cmp.rhs");
            Builder.CreateAlignedStore(Lhs, LeftSlot.Address, LeftSlot.GuaranteedAlign);
            Builder.CreateAlignedStore(Rhs, RightSlot.Address, RightSlot.GuaranteedAlign);
            const auto [LeftData, LeftSize] = emitStringDataAndLenFromAddr(Builder, Session.target(), Lhs->getType(), LeftSlot.Address);
            const auto [RightData, RightSize] = emitStringDataAndLenFromAddr(Builder, Session.target(), Rhs->getType(), RightSlot.Address);
            auto* Size = Abi.pointerSizedIntType();
            auto* ZeroSize = llvm::ConstantInt::get(Size, 0U);
            if (Op == hir::HirBinaryOpKind::Eq || Op == hir::HirBinaryOpKind::Ne)
            {
                auto& Ctx = Abi.llvmContext();
                auto* SameLen = Builder.CreateICmpEQ(LeftSize, RightSize, "str.eq.len");
                auto* CheckEmptyBB = llvm::BasicBlock::Create(Ctx, "str.eq.empty", ActiveFunction);
                auto* MemcmpBB = llvm::BasicBlock::Create(Ctx, "str.eq.memcmp", ActiveFunction);
                auto* DoneBB = llvm::BasicBlock::Create(Ctx, "str.eq.done", ActiveFunction);
                auto* EntryBB = Builder.GetInsertBlock();
                Builder.CreateCondBr(SameLen, CheckEmptyBB, DoneBB);

                Builder.SetInsertPoint(CheckEmptyBB);
                auto* IsEmpty = Builder.CreateICmpEQ(LeftSize, ZeroSize, "str.eq.zero");
                Builder.CreateCondBr(IsEmpty, DoneBB, MemcmpBB);

                Builder.SetInsertPoint(MemcmpBB);
                auto* Cmp = emitMemcmpCall(Builder, LlvmMod, Session.target(), LeftData, RightData, LeftSize);
                auto* BytesEq = Builder.CreateICmpEQ(Cmp, Builder.getInt32(0), "str.eq.bytes");
                Builder.CreateBr(DoneBB);

                Builder.SetInsertPoint(DoneBB);
                auto* EqPhi = Builder.CreatePHI(Builder.getInt1Ty(), 3U, "str.eq");
                EqPhi->addIncoming(Builder.getFalse(), EntryBB);
                EqPhi->addIncoming(Builder.getTrue(), CheckEmptyBB);
                EqPhi->addIncoming(BytesEq, MemcmpBB);
                llvm::Value* Res = Op == hir::HirBinaryOpKind::Eq ? static_cast<llvm::Value*>(EqPhi) : Builder.CreateNot(EqPhi, "str.ne");
                return convertI1ToStorageBool(Res, Builder);
            }
            auto* Shorter = Builder.CreateICmpULT(LeftSize, RightSize);
            auto* Common = Builder.CreateSelect(Shorter, LeftSize, RightSize);
            auto& Ctx = Abi.llvmContext();
            auto* NonZero = Builder.CreateICmpNE(Common, ZeroSize, "str.cmp.nz");
            auto* EntryBB = Builder.GetInsertBlock();
            auto* MemcmpBB = llvm::BasicBlock::Create(Ctx, "str.cmp.memcmp", ActiveFunction);
            auto* DoneBB = llvm::BasicBlock::Create(Ctx, "str.cmp.done", ActiveFunction);
            Builder.CreateCondBr(NonZero, MemcmpBB, DoneBB);
            Builder.SetInsertPoint(MemcmpBB);
            auto* CmpRaw = emitMemcmpCall(Builder, LlvmMod, Session.target(), LeftData, RightData, Common);
            Builder.CreateBr(DoneBB);
            Builder.SetInsertPoint(DoneBB);
            auto* Bytes = Builder.CreatePHI(Builder.getInt32Ty(), 2U, "str.cmp.bytes");
            Bytes->addIncoming(Builder.getInt32(0), EntryBB);
            Bytes->addIncoming(CmpRaw, MemcmpBB);
            auto* BySize = Builder.CreateSelect(Shorter, llvm::ConstantInt::getSigned(Builder.getInt32Ty(), -1), Builder.CreateZExt(Builder.CreateICmpUGT(LeftSize, RightSize), Builder.getInt32Ty()));
            auto* Order = Builder.CreateSelect(Builder.CreateIsNull(Bytes), BySize, Bytes);
            const auto I32 = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
            return emitBinaryOperation(Op, I32, I32, Order, Builder.getInt32(0U), Builder);
        }
        INK_RETURN_IF(hir::isFloatType(LhsInfo), LhsTy->isFloatingPointTy() ? emitFloatBinaryOp(Op, Lhs, Rhs, Builder) : nullptr);
        if (LhsInfo.Kind == hir::SemTypeKind::Pointer && LhsTy->isStructTy() && (Op == hir::HirBinaryOpKind::Eq || Op == hir::HirBinaryOpKind::Ne))
        {
            // Interface pointers compare their underlying data_ptr (slot 0).
            auto* LeftData = Builder.CreateExtractValue(Lhs, 0U, "iptr.lhs");
            auto* RightData = Builder.CreateExtractValue(Rhs, 0U, "iptr.rhs");
            const auto Pred = Op == hir::HirBinaryOpKind::Eq ? llvm::CmpInst::ICMP_EQ : llvm::CmpInst::ICMP_NE;
            return convertI1ToStorageBool(Builder.CreateICmp(Pred, LeftData, RightData), Builder);
        }
        INK_RETURN_IF(!LhsTy->isIntegerTy() && !LhsTy->isPointerTy(), nullptr);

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

        INK_RETURN_IF(!LhsTy->isIntegerTy(), nullptr);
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
        INK_RETURN_IF(Expr.CastKind == hir::HirCastKind::ArrayToSliceView, emitArrayView(Expr, Builder));
        if (Expr.CastKind == hir::HirCastKind::DynamicCastPtr)
        {
            return emitDynamicCastOrTest(Expr, false, Builder);
        }
        if (Expr.CastKind == hir::HirCastKind::DynamicTypeTestIs)
        {
            return emitDynamicCastOrTest(Expr, true, Builder);
        }
        if (Expr.CastKind == hir::HirCastKind::ClassValueSliceCopy)
        {
            const auto SrcAddr = emitAggregateSource(Expr.Operand, Builder);
            const auto Dest = temporaryStorage(Expr.type(), "slice.copy");
            INK_RETURN_IF(!SrcAddr.Address || !Dest.Address || !emitCopy(Expr.type(), SrcAddr, Dest, Builder), nullptr);
            return Builder.CreateAlignedLoad(Abi.lowerStorageType(Expr.type()), Dest.Address, Dest.GuaranteedAlign);
        }
        if (Expr.CastKind == hir::HirCastKind::ClosureToFuncPtr)
        {
            return emitClosureToFuncPtr(Expr, Builder);
        }
        if (Expr.CastKind == hir::HirCastKind::FuncNameToFuncValue || Expr.CastKind == hir::HirCastKind::FuncPtrToFuncValue || Expr.CastKind == hir::HirCastKind::EraseClosureToFuncValue)
        {
            const auto Dest = temporaryStorage(Expr.type(), "fnval.tmp");
            INK_RETURN_IF(!Dest.Address, nullptr);
            const bool Ok = Expr.CastKind == hir::HirCastKind::FuncNameToFuncValue ? emitFuncNameToFuncValue(Expr, Dest, Builder) : (Expr.CastKind == hir::HirCastKind::FuncPtrToFuncValue ? emitFuncPtrToFuncValue(Expr, Dest, Builder) : emitEraseClosureToFuncValue(Expr, Dest, Builder));
            INK_RETURN_IF(!Ok || !canEmit(Builder), nullptr);
            return Builder.CreateAlignedLoad(Abi.lowerStorageType(Expr.type()), Dest.Address, Dest.GuaranteedAlign);
        }
        llvm::Value* Val = emitRvalue(Expr.Operand, Builder);
        INK_RETURN_IF(!Val, nullptr);

        const hir::SemType& SrcInfo = Session.typeTable().get(Expr.Operand->type());
        const hir::SemType& DstInfo = Session.typeTable().get(Expr.type());
        llvm::Type* DstTy = Abi.lowerStorageType(Expr.type());

        INK_RETURN_IF(!DstTy || !DstTy->isSized(), nullptr);
        auto* SrcTy = Val->getType();
        switch (Expr.CastKind)
        {
        case hir::HirCastKind::IntExtendOrTrunc:
        case hir::HirCastKind::EnumToInt:
            INK_RETURN_IF(!SrcTy->isIntegerTy() || !DstTy->isIntegerTy(), nullptr);
            if (const auto* Layout = Session.layoutTable().findLayout(Expr.Operand->type()); Layout && Layout->EnumStorageType.valid())
            {
                return Builder.CreateIntCast(Val, DstTy, hir::isSignedIntegerType(Session.typeTable().get(Layout->EnumStorageType)));
            }
            return Builder.CreateIntCast(Val, DstTy, hir::isSignedIntegerType(SrcInfo));

        case hir::HirCastKind::FloatExtendOrTrunc:
            INK_RETURN_IF(!SrcTy->isFloatingPointTy() || !DstTy->isFloatingPointTy(), nullptr);
            return Builder.CreateFPCast(Val, DstTy);

        case hir::HirCastKind::IntToFloat:
            INK_RETURN_IF(!SrcTy->isIntegerTy() || !DstTy->isFloatingPointTy(), nullptr);
            return hir::isSignedIntegerType(SrcInfo) ? Builder.CreateSIToFP(Val, DstTy) : Builder.CreateUIToFP(Val, DstTy);

        case hir::HirCastKind::FloatToIntSaturating:
            INK_RETURN_IF(!SrcTy->isFloatingPointTy() || !DstTy->isIntegerTy(), nullptr);
            {
                const llvm::Intrinsic::ID Id = hir::isSignedIntegerType(DstInfo) ? llvm::Intrinsic::fptosi_sat : llvm::Intrinsic::fptoui_sat;
                llvm::Function* SatFn = llvm::Intrinsic::getOrInsertDeclaration(&LlvmMod, Id, {DstTy, Val->getType()});
                return Builder.CreateCall(SatFn, {Val});
            }

        case hir::HirCastKind::BoolToInt:
            INK_RETURN_IF(!SrcTy->isIntegerTy(hir::BoolStorageBits) || !DstTy->isIntegerTy(), nullptr);
            return Builder.CreateZExt(convertStorageBoolToI1(Val, Builder), DstTy);

        case hir::HirCastKind::CharToInt:
            INK_RETURN_IF(!SrcTy->isIntegerTy(hir::CharStorageBits) || !DstTy->isIntegerTy(), nullptr);
            return Builder.CreateZExtOrTrunc(Val, DstTy);

        case hir::HirCastKind::U8ToChar:
            INK_RETURN_IF(!SrcTy->isIntegerTy(hir::describeBuiltin(hir::BuiltinType::U8).FixedWidth) || !DstTy->isIntegerTy(hir::CharStorageBits), nullptr);
            return Builder.CreateZExt(Val, DstTy);

        case hir::HirCastKind::BitCast:
            INK_RETURN_IF(!llvm::CastInst::isBitCastable(SrcTy, DstTy), nullptr);
            return Builder.CreateBitCast(Val, DstTy);

        case hir::HirCastKind::PtrToAddr:
            if (SrcTy->isStructTy() && DstTy->isIntegerTy())
            {
                return Builder.CreatePtrToInt(Builder.CreateExtractValue(Val, 0U, "iptr.data"), DstTy);
            }
            INK_RETURN_IF(!SrcTy->isPointerTy() || !DstTy->isIntegerTy(), nullptr);
            return Builder.CreatePtrToInt(Val, DstTy);

        case hir::HirCastKind::AddrToPtr:
            INK_RETURN_IF(!SrcTy->isIntegerTy() || !DstTy->isPointerTy(), nullptr);
            return Builder.CreateIntToPtr(Val, DstTy);

        case hir::HirCastKind::ExtractPtrData:
            if (SrcTy->isStructTy() && DstTy->isPointerTy())
            {
                return Builder.CreateExtractValue(Val, 0U, "iptr.data");
            }
            return SrcTy->isPointerTy() && DstTy->isPointerTy() && SrcTy == DstTy ? Val : nullptr;

        case hir::HirCastKind::PtrBitCast:
            return SrcTy->isPointerTy() && DstTy->isPointerTy() && SrcTy == DstTy ? Val : nullptr;

        case hir::HirCastKind::ExplicitConstCast:
        case hir::HirCastKind::ImplicitAddConst:
        case hir::HirCastKind::ClassPtrOrRefUpcast:
            return SrcTy == DstTy ? Val : nullptr;

        case hir::HirCastKind::MakeInterfaceFatPtr:
            return emitMakeInterfaceFatPtr(Expr, Val, Builder);

        case hir::HirCastKind::ParentInterfaceUpcast:
            return emitParentInterfaceUpcast(Expr, Val, Builder);

        default:
            return nullptr;
        }
    }

    llvm::Value* FunctionEmitter::emitCheckCast(const hir::HirCheckCastExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        if (Expr.Operand->type() != Expr.type())
        {
            return emitDynamicCheckCast(Expr, Builder);
        }
        llvm::Value* Val = emitRvalue(Expr.Operand, Builder);
        INK_RETURN_IF(!Val, nullptr);
        if (Val->getType()->isPointerTy())
        {
            emitTrapIf(Builder.CreateIsNull(Val), hir::HirTrapKind::CheckCastFailed, "checkcast.fail", "checkcast.ok", Builder);
        }
        else if (Val->getType()->isStructTy() && Session.typeTable().get(Expr.type()).Kind == hir::SemTypeKind::Pointer)
        {
            auto* DataPtr = Builder.CreateExtractValue(Val, 0U, "checkcast.data");
            emitTrapIf(Builder.CreateIsNull(DataPtr), hir::HirTrapKind::CheckCastFailed, "checkcast.fail", "checkcast.ok", Builder);
        }

        return Val;
    }
} // namespace ink::codegen
