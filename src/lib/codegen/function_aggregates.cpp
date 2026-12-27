#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"

#include <llvm/IR/Constants.h>

namespace ink::codegen
{
    namespace
    {
        ResultAddress entryStorage(llvm::Function& Fn, llvm::Type* Type, llvm::Align Alignment, llvm::StringRef Name)
        {
            // Reserve space once per invocation, including for calls inside loops.
            llvm::IRBuilder<> Entry(&Fn.getEntryBlock(), Fn.getEntryBlock().begin());
            auto* Slot = Entry.CreateAlloca(Type, nullptr, Name);
            Slot->setAlignment(Alignment);
            return {Slot, Alignment};
        }

        ResultAddress offsetAddress(ResultAddress Address, std::uint64_t Offset, llvm::IRBuilder<>& Builder)
        {
            INK_RETURN_IF(Offset == 0U, Address);
            return {Builder.CreateConstGEP1_64(Builder.getInt8Ty(), Address.Address, Offset), llvm::commonAlignment(Address.GuaranteedAlign, Offset)};
        }

        // The classifier supplies a byte-specific bijection. No integer shifts,
        // pointer casts or reads of padding are needed on either byte order.
        void copyComponent(ResultAddress Storage, ResultAddress Component, std::span<const hir::PhysicalByteRange> Ranges, bool Pack, llvm::IRBuilder<>& Builder)
        {
            for (const auto& Range : Ranges)
            {
                const auto Object = offsetAddress(Storage, Range.ObjectOffset, Builder);
                const auto Physical = offsetAddress(Component, Range.ComponentOffset, Builder);
                const auto Source = Pack ? Object : Physical;
                const auto Dest = Pack ? Physical : Object;
                Builder.CreateMemCpy(Dest.Address, Dest.GuaranteedAlign, Source.Address, Source.GuaranteedAlign, Range.ByteCount);
            }
        }

        bool splitReturn(const hir::PhysicalType& Physical)
        {
            return Physical.Form == hir::PhysicalType::Kind::Aggregate && Physical.ObjectBytes.empty();
        }
    } // namespace

    ResultAddress FunctionEmitter::temporaryStorage(hir::TypeId Type, llvm::StringRef Name)
    {
        auto* StorageTy = Abi.lowerStorageType(Type);
        INK_RETURN_IF(!ActiveFunction || !StorageTy || !StorageTy->isSized(), ResultAddress{});
        return entryStorage(*ActiveFunction, StorageTy, alignmentOfType(Type), Name);
    }

    ResultAddress FunctionEmitter::resolveDestination(const hir::HirDestination& Dest, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(Dest.isSlot(), slotAddress(Dest.slotId()));
        return Dest.isPlace() ? emitPlaceAddr(Dest.placeExpr(), Builder) : ResultAddress{};
    }

    bool FunctionEmitter::emitInto(const hir::HirExpr* Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Expr || !Dest.Address || !canEmit(Builder), false);
        if (const auto* Next = hir::dynCast<hir::HirGeneratorNextExpr>(Expr))
        {
            return emitGeneratorNext(*Next, Dest, Builder);
        }
        if (const auto* Closure = hir::dynCast<hir::HirMakeClosureExpr>(Expr))
        {
            return emitMakeClosure(*Closure, Dest, Builder);
        }
        if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Expr))
        {
            if (Cast->CastKind == hir::HirCastKind::ClassValueSliceCopy)
            {
                const auto SrcAddr = emitAggregateSource(Cast->Operand, Builder);
                Dest = selectResultAddress(Dest, Builder);
                return SrcAddr.Address && Dest.Address && emitCopy(Expr->type(), SrcAddr, Dest, Builder);
            }
            if (Cast->CastKind == hir::HirCastKind::FuncNameToFuncValue)
            {
                return emitFuncNameToFuncValue(*Cast, Dest, Builder);
            }
            if (Cast->CastKind == hir::HirCastKind::FuncPtrToFuncValue)
            {
                return emitFuncPtrToFuncValue(*Cast, Dest, Builder);
            }
            if (Cast->CastKind == hir::HirCastKind::EraseClosureToFuncValue)
            {
                return emitEraseClosureToFuncValue(*Cast, Dest, Builder);
            }
        }
        if (Expr->kind() == hir::HirExprKind::Construct)
        {
            return emitConstruct(*hir::cast<hir::HirConstructExpr>(Expr), Dest, Builder);
        }
        if (Expr->kind() == hir::HirExprKind::Call)
        {
            return !emitCall(*hir::cast<hir::HirCallExpr>(Expr), Builder, Dest).stopsControlFlow();
        }
        if (const auto* Sequence = hir::dynCast<hir::HirStmtExpr>(Expr); Sequence && Sequence->ResultExpr)
        {
            bool Initialized = false;
            const auto Initialize = [&]()
            {
                Initialized = emitInto(Sequence->ResultExpr, Dest, Builder);
            };
            emitBlock(Sequence->Block, Builder, Initialize);
            return Initialized && canEmit(Builder);
        }
        if (Expr->kind() == hir::HirExprKind::Conditional && (Dest.Pending || hir::requiresInPlaceStorage(Abi.typeTable(), Abi.layoutTable(), Expr->type())))
        {
            return !emitConditional(*hir::cast<hir::HirConditionalExpr>(Expr), false, Builder, Dest).stopsControlFlow();
        }
        auto* Value = emitRvalue(Expr, Builder);
        INK_RETURN_IF(!Value || !canEmit(Builder), false);
        if (Value->getType() != Abi.lowerStorageType(Expr->type()))
        {
            fail(*Expr, "expression result does not match destination storage");
            return false;
        }
        Dest = selectResultAddress(Dest, Builder);
        Builder.CreateAlignedStore(Value, Dest.Address, Dest.GuaranteedAlign);
        return true;
    }

    llvm::Value* FunctionEmitter::packComponent(ResultAddress Storage, const hir::PhysicalType& Component, llvm::IRBuilder<>& Builder)
    {
        auto* Type = Abi.lowerPhysicalType(Component);
        INK_RETURN_IF(!Storage.Address || !Type || !Type->isSized(), nullptr);
        auto* Zero = llvm::Constant::getNullValue(Type);
        INK_RETURN_IF(Component.ObjectBytes.empty(), Zero);
        const auto& Layout = LlvmMod.getDataLayout();
        const auto& First = Component.ObjectBytes.front();
        if (Component.ObjectBytes.size() == 1U && First.ComponentOffset == 0U && First.ByteCount == Layout.getTypeStoreSize(Type))
        {
            const auto Source = offsetAddress(Storage, First.ObjectOffset, Builder);
            return Builder.CreateAlignedLoad(Type, Source.Address, Source.GuaranteedAlign);
        }
        const auto Temp = entryStorage(*ActiveFunction, Type, Layout.getABITypeAlign(Type), "abi.pack");
        Builder.CreateAlignedStore(Zero, Temp.Address, Temp.GuaranteedAlign);
        copyComponent(Storage, Temp, Component.ObjectBytes, true, Builder);
        return Builder.CreateAlignedLoad(Type, Temp.Address, Temp.GuaranteedAlign);
    }

    bool FunctionEmitter::unpackComponent(llvm::Value* Value, ResultAddress Storage, const hir::PhysicalType& Component, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Storage.Address || !Value || Value->getType() != Abi.lowerPhysicalType(Component), false);
        INK_RETURN_IF(Component.ObjectBytes.empty(), true);
        const auto& Layout = LlvmMod.getDataLayout();
        const auto& First = Component.ObjectBytes.front();
        if (Component.ObjectBytes.size() == 1U && First.ComponentOffset == 0U && First.ByteCount == Layout.getTypeStoreSize(Value->getType()))
        {
            const auto Destination = offsetAddress(Storage, First.ObjectOffset, Builder);
            Builder.CreateAlignedStore(Value, Destination.Address, Destination.GuaranteedAlign);
            return true;
        }
        const auto Temp = entryStorage(*ActiveFunction, Value->getType(), Layout.getABITypeAlign(Value->getType()), "abi.unpack");
        Builder.CreateAlignedStore(Value, Temp.Address, Temp.GuaranteedAlign);
        copyComponent(Storage, Temp, Component.ObjectBytes, false, Builder);
        return true;
    }

    llvm::Value* FunctionEmitter::packReturn(ResultAddress Storage, llvm::IRBuilder<>& Builder)
    {
        const auto& Physical = ActiveAbi.Physical.ReturnType;
        INK_RETURN_IF(!splitReturn(Physical), packComponent(Storage, Physical, Builder));
        llvm::Value* Result = llvm::PoisonValue::get(ActiveAbi.ReturnCoercedType);
        for (unsigned I = 0U; I < Physical.Elements.size(); ++I)
        {
            auto* Component = packComponent(Storage, Physical.Elements[I], Builder);
            INK_RETURN_IF(!Component, nullptr);
            Result = Builder.CreateInsertValue(Result, Component, I);
        }
        return Result;
    }

    bool FunctionEmitter::unpackReturn(llvm::Value* Value, ResultAddress Storage, const hir::PhysicalType& Physical, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!splitReturn(Physical), unpackComponent(Value, Storage, Physical, Builder));
        for (unsigned I = 0U; I < Physical.Elements.size(); ++I)
        {
            INK_RETURN_IF(!unpackComponent(Builder.CreateExtractValue(Value, I), Storage, Physical.Elements[I], Builder), false);
        }
        return true;
    }
} // namespace ink::codegen
