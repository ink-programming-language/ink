#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "runtime_layouts.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/sem_decl.h"

#include <algorithm>

namespace ink::codegen
{
    bool FunctionEmitter::emitUpdate(hir::TypeId Type, const hir::AssignmentUpdate& Update, ResultAddress Src, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        using enum hir::AssignmentUpdateKind;
        INK_RETURN_IF(!Src.Address || !Dest.Address || !canEmit(Builder), false);
        switch (Update.Kind)
        {
        case CopyAssign:
        case MoveAssign:
            {
                const auto Ref = Update.Method;
                const auto* Detail = Session.findFunctionDetail(Ref.MethodDef, Ref.InstanceKey);
                INK_RETURN_IF(!Detail, false);
                const auto& Sig = Detail->Signature.CanonicalSig;
                auto* Fn = getOrDeclareFunction(Ref.MethodDef, Ref.InstanceKey, Sig, sema::MachineLinkageKind::ExternalDecl);
                const auto Call = Abi.lowerCallSignature(Sig, false);
                INK_RETURN_IF(!Fn || !Call || !Call->Fixed.ReceiverMapping || Call->Fixed.ParamMappings.size() != 1U || Call->Fixed.LlvmFuncType->getNumParams() != 2U, false);
                const auto Receiver = Call->Fixed.ReceiverMapping->FirstLlvmArgIndex;
                const auto Source = Call->Fixed.ParamMappings.front().FirstLlvmArgIndex;
                INK_RETURN_IF(Receiver >= 2U || Source >= 2U || Receiver == Source, false);
                llvm::Value* Args[2];
                Args[Receiver] = Dest.Address;
                Args[Source] = Src.Address;
                auto* Invoke = Builder.CreateCall(Fn, Args);
                Abi.applyCallAttributes(*Invoke, *Call);
                if (Detail->IsNoReturn)
                {
                    Builder.CreateUnreachable();
                }
                return true;
            }
        case Elementwise:
            {
                const auto& Value = Session.typeTable().get(Type);
                if (Value.Kind == hir::SemTypeKind::Array)
                {
                    const auto* Element = Session.layoutTable().findLayout(Value.ElementType);
                    INK_RETURN_IF(!Element || Update.Elements.size() != 1U, false);
                    const auto Step = [&](llvm::Value* Index)
                    {
                        const auto From = arrayElement(Src, Index, Element->ByteSize, Builder);
                        const auto To = arrayElement(Dest, Index, Element->ByteSize, Builder);
                        return emitUpdate(Value.ElementType, Update.Elements.front(), From, To, Builder);
                    };
                    return emitRange(Value.ArrayCount, Abi.pointerSizedIntType(), Builder, Step);
                }
                const auto* Layout = Session.layoutTable().findLayout(Type);
                INK_RETURN_IF(!Layout || Layout->IsUnion, false);
                auto Children = Update.Elements;
                std::size_t First = 0U;
                if (const auto* Info = Session.layoutTable().findNominalInfo(Type); Info && Info->DirectBaseType.valid())
                {
                    INK_RETURN_IF(Children.empty() || !emitUpdate(Info->DirectBaseType, Children.front(), Src, Dest, Builder), false);
                    Children = Children.subspan(1U);
                    First = Info->DirectFieldStartIndex;
                }
                INK_RETURN_IF(Layout->Fields.size() != First + Children.size(), false);
                for (std::size_t I = First; I < Layout->Fields.size() && canEmit(Builder); ++I)
                {
                    const auto From = fieldAddress(Type, Src, I, Builder);
                    const auto To = fieldAddress(Type, Dest, I, Builder);
                    INK_RETURN_IF(!emitUpdate(Layout->Fields[I].FieldType, Children[I - First], From, To, Builder), false);
                }
                return true;
            }
        case BuiltinCopy:
        case BuiltinMove:
        case TrivialBitwiseStore:
        case UnalignedPackedScalarOp:
            {
                // Copy before dropping the old value so x = x and aliases of
                // the same string retain a valid source throughout the copy.
                if (Update.Kind == BuiltinCopy)
                {
                    const auto Temp = temporaryStorage(Type, "assign.copy");
                    INK_RETURN_IF(!emitCopy(Type, Src, Temp, Builder), false);
                    Src = Temp;
                }
                auto* Storage = Abi.lowerStorageType(Type);
                INK_RETURN_IF(!Storage || !Storage->isSized(), false);
                auto* New = Builder.CreateAlignedLoad(Storage, Src.Address, Src.GuaranteedAlign);
                if (Update.Kind == BuiltinCopy || Update.Kind == BuiltinMove)
                {
                    emitDrop(Type, Dest, Builder);
                    INK_RETURN_IF(!canEmit(Builder), false);
                    if (Update.Kind == BuiltinMove)
                    {
                        // A moved subobject may still be visited by the
                        // enclosing aggregate's statement cleanup. Neutralize
                        // string, two-slot func, and non-trivial closure state.
                        const auto NeutralizeMoved = [&](auto&& Self, hir::TypeId MovedTy, ResultAddress MovedAddr) -> void
                        {
                            const auto& MovedInfo = Session.typeTable().get(MovedTy);
                            if (hir::hasTypeFlag(MovedInfo.Flags, hir::TypeFlags::HasTrivialDrop))
                            {
                                return;
                            }
                            if (MovedTy == Session.typeTable().builtinString())
                            {
                                Builder.CreateAlignedStore(Globals.emitStaticStringConstant(""), MovedAddr.Address, MovedAddr.GuaranteedAlign);
                                return;
                            }
                            if (MovedInfo.Kind == hir::SemTypeKind::Function && MovedInfo.FuncSig != nullptr && !hir::isSingleSlotFunction(*MovedInfo.FuncSig))
                            {
                                const std::uint64_t StorageBytes = funcValueStorageBytes(Session.target());
                                auto* VTableSlot = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), MovedAddr.Address, StorageBytes);
                                Builder.CreateAlignedStore(llvm::ConstantPointerNull::get(Builder.getPtrTy()), VTableSlot, llvm::Align(Session.target().pointerAlignment()));
                                return;
                            }
                            if (MovedInfo.Kind == hir::SemTypeKind::Closure)
                            {
                                if (const auto* MovedLayout = Session.layoutTable().findLayout(MovedTy))
                                {
                                    for (std::size_t F = 0U; F < MovedLayout->Fields.size(); ++F)
                                    {
                                        if (!MovedLayout->Fields[F].IsRef)
                                        {
                                            Self(Self, MovedLayout->Fields[F].FieldType, fieldAddress(MovedTy, MovedAddr, F, Builder));
                                        }
                                    }
                                }
                            }
                        };
                        NeutralizeMoved(NeutralizeMoved, Type, Src);
                    }
                }
                Builder.CreateAlignedStore(New, Dest.Address, Dest.GuaranteedAlign);
                return true;
            }
        case None:
            return false;
        }
        return false;
    }

    void FunctionEmitter::emitAssign(const hir::HirAssignStmt& Assign, llvm::IRBuilder<>& Builder)
    {
        using enum hir::AssignmentMode;
        const auto& Plan = Assign.Plan;
        const auto Invalid = [&]()
        {
            if (canEmit(Builder))
            {
                fail(Assign, "assignment plan does not match operand storage or transfer mode");
            }
        };
        INK_RETURN_IF(!Assign.Target || !Assign.Value || Assign.Mode == Undetermined, Invalid());
        const auto Dest = emitPlaceAddr(Assign.Target, Builder);
        INK_RETURN_IF(!canEmit(Builder));
        INK_RETURN_IF(!Dest.Address, Invalid());
        if (Assign.Mode == Unreachable)
        {
            emitExpression(Assign.Value, Builder);
            return Invalid();
        }
        const auto Type = Assign.Target->type();
        auto* Storage = Abi.lowerStorageType(Type);
        INK_RETURN_IF(!Storage || !Storage->isSized(), Invalid());
        const bool Conditional = Assign.Mode == ConditionalInitOrUpdate;
        const bool Init = Assign.Mode == FirstOrRebuildInit;
        INK_RETURN_IF((Init || Conditional) != (Plan.Init != hir::AssignmentInitKind::None) || Init != (Plan.Update.Kind == hir::AssignmentUpdateKind::None), Invalid());
        auto Flag = Plan.TargetDropFlag;
        if (!Flag.valid() && Assign.Target->kind() == hir::HirExprKind::SlotRef)
        {
            const auto Slot = hir::cast<hir::HirSlotRefExpr>(Assign.Target)->Slot;
            INK_RETURN_IF(Slot.Index >= ActiveBody->LocalSlots.size(), Invalid());
            Flag = ActiveBody->LocalSlots[Slot.Index].DropFlag;
        }
        INK_RETURN_IF((Conditional && !Flag.valid()) || (Flag.valid() && Flag.Index >= CurrentDropFlagAllocas.size()), Invalid());
        const auto ReadFlag = [&]()
        {
            return Builder.CreateAlignedLoad(Builder.getInt1Ty(), CurrentDropFlagAllocas[Flag.Index], llvm::Align(1U));
        };
        if (Assign.isCompoundAssign())
        {
            INK_RETURN_IF(Assign.Mode != Update, Invalid());
            // Preserve the target address but read its old value only after
            // RHS evaluation, which may itself have mutated that location.
            auto* Rhs = emitRvalue(Assign.Value, Builder);
            INK_RETURN_IF(!Rhs, Invalid());
            auto* Old = Builder.CreateAlignedLoad(Storage, Dest.Address, Dest.GuaranteedAlign);
            auto* New = emitBinaryOperation(*Assign.CompoundOp, Type, Assign.Value->type(), Old, Rhs, Builder);
            INK_RETURN_IF(!New || New->getType() != Storage, Invalid());
            if (Type == Session.typeTable().builtinString())
            {
                emitDrop(Type, Dest, Builder);
                if (Assign.Value->category() == hir::PlaceCategory::Rvalue && Assign.Value->kind() != hir::HirExprKind::ConstVal)
                {
                    const auto Temp = temporaryStorage(Type, "assign.rhs");
                    Builder.CreateAlignedStore(Rhs, Temp.Address, Temp.GuaranteedAlign);
                    emitDrop(Type, Temp, Builder);
                }
            }
            INK_RETURN_IF(!canEmit(Builder));
            Builder.CreateAlignedStore(New, Dest.Address, Dest.GuaranteedAlign);
        }
        else if (!Plan.OwnedSourceSlot.valid() && ((Init && Plan.Init == hir::AssignmentInitKind::Direct) || (!Init && (Plan.Update.Kind == hir::AssignmentUpdateKind::TrivialBitwiseStore || Plan.Update.Kind == hir::AssignmentUpdateKind::UnalignedPackedScalarOp))))
        {
            INK_RETURN_IF(Assign.Value->type() != Type || !emitInto(Assign.Value, Dest, Builder), Invalid());
        }
        else
        {
            ResultAddress Src;
            hir::DropFlagId OwnedFlag;
            if (Plan.OwnedSourceSlot.valid())
            {
                INK_RETURN_IF(Plan.OwnedSourceSlot.Index >= ActiveBody->LocalSlots.size(), Invalid());
                const auto& Slot = ActiveBody->LocalSlots[Plan.OwnedSourceSlot.Index];
                INK_RETURN_IF(Slot.Kind != hir::LocalSlotKind::StmtTemporary || Slot.Type != Assign.Value->type(), Invalid());
                Src = slotAddress(Slot.Id);
                OwnedFlag = Slot.DropFlag;
                AssignmentAddress Choice;
                if (Conditional || (Init && Flag.valid()))
                {
                    llvm::IRBuilder<> Entry(&ActiveFunction->getEntryBlock(), ActiveFunction->getEntryBlock().begin());
                    Choice = {Dest.Address, CurrentDropFlagAllocas[Flag.Index], Entry.CreateAlloca(Builder.getPtrTy(), nullptr, "assign.address")};
                    Src.Pending = &Choice;
                    Src.GuaranteedAlign = std::min(Src.GuaranteedAlign, Dest.GuaranteedAlign);
                }
                // An await inside a field initializer emits its cancellation
                // edge here. It needs the same address selected for the RHS.
                CurrentSlots[Slot.Id.Index].Pending = Src.Pending;
                const auto Completed = emitInto(Assign.Value, Src, Builder);
                CurrentSlots[Slot.Id.Index].Pending = nullptr;
                INK_RETURN_IF(!Completed, Invalid());
                Src = selectedResultAddress(Src, Builder);
                emitDropFlagStore(OwnedFlag, true, Builder);
            }
            else
            {
                Src = emitAggregateSource(Assign.Value, Builder);
            }
            INK_RETURN_IF(!Src.Address || !canEmit(Builder), Invalid());
            llvm::BasicBlock* UpdateBlock = nullptr;
            llvm::BasicBlock* Done = nullptr;
            if (Conditional)
            {
                // Do not reuse the earlier address-selection test. A nested
                // argument may have moved the target while constructing Src.
                auto* InitBlock = llvm::BasicBlock::Create(Builder.getContext(), "assign.init", ActiveFunction);
                UpdateBlock = llvm::BasicBlock::Create(Builder.getContext(), "assign.update", ActiveFunction);
                Done = llvm::BasicBlock::Create(Builder.getContext(), "assign.done", ActiveFunction);
                Builder.CreateCondBr(ReadFlag(), UpdateBlock, InitBlock);
                Builder.SetInsertPoint(InitBlock);
            }
            if (Init || Conditional)
            {
                if (Plan.Init == hir::AssignmentInitKind::Copy)
                {
                    INK_RETURN_IF(!emitCopy(Type, Src, Dest, Builder), Invalid());
                }
                else
                {
                    INK_RETURN_IF(Plan.Init != hir::AssignmentInitKind::Direct, Invalid());
                    const auto Size = LlvmMod.getDataLayout().getTypeAllocSize(Storage).getFixedValue();
                    Builder.CreateMemMove(Dest.Address, Dest.GuaranteedAlign, Src.Address, Src.GuaranteedAlign, Size);
                    emitDropFlagStore(OwnedFlag, false, Builder);
                }
                if (Conditional)
                {
                    branchIfOpen(Done, Builder);
                    Builder.SetInsertPoint(UpdateBlock);
                }
            }
            INK_RETURN_IF(!Init && !emitUpdate(Type, Plan.Update, Src, Dest, Builder), Invalid());
            if (Conditional)
            {
                branchIfOpen(Done, Builder);
                Builder.SetInsertPoint(Done);
            }
        }
        INK_RETURN_IF(!canEmit(Builder));
        emitDropFlagStore(Flag, true, Builder);
        emitTemporaryCleanups(Assign.StmtTemporaries, Builder);
    }
} // namespace ink::codegen
