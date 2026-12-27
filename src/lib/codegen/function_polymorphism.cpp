#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/target_helpers.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>

namespace ink::codegen
{
    namespace
    {
        constexpr unsigned TypeDescKindField = 0U;
        constexpr unsigned TypeDescBaseField = 1U;
        constexpr unsigned TypeDescHashField = 2U;
        constexpr unsigned TypeDescKeyField = 3U;

        constexpr unsigned VTableTypeDescField = 0U;
        constexpr unsigned VTableIfaceIndexField = 2U;
        constexpr unsigned VTableDropInPlaceField = 5U;
        constexpr unsigned VTableDeleteThunkField = 6U;

        llvm::FunctionCallee getOrDeclareMemcmp(llvm::Module& Mod, llvm::Type* SizeTy)
        {
            auto* Sig = AbiLowering::nativeFunctionType(Mod.getContext(), hir::MemoryCompare.Signature, SizeTy->getIntegerBitWidth());
            return Mod.getOrInsertFunction(hir::MemoryCompare.SymbolName, Sig);
        }
    } // namespace

    llvm::Value* FunctionEmitter::emitTypeDescEquals(llvm::Value* DescA, llvm::Value* DescB, llvm::IRBuilder<>& Builder)
    {
        auto& Ctx = Abi.llvmContext();
        auto* DescTy = Globals.typeDescStructType();
        auto* USizeTy = Abi.pointerSizedIntType();
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());

        auto* SameAddr = Builder.CreateICmpEQ(DescA, DescB, "tdesc.same_addr");
        auto* EntryBB = Builder.GetInsertBlock();
        auto* SlowBB = llvm::BasicBlock::Create(Ctx, "tdesc.slow", ActiveFunction);
        auto* HashEqBB = llvm::BasicBlock::Create(Ctx, "tdesc.hash_eq", ActiveFunction);
        auto* LenEqBB = llvm::BasicBlock::Create(Ctx, "tdesc.len_eq", ActiveFunction);
        auto* MemcmpBB = llvm::BasicBlock::Create(Ctx, "tdesc.memcmp", ActiveFunction);
        auto* DoneBB = llvm::BasicBlock::Create(Ctx, "tdesc.eq.done", ActiveFunction);
        Builder.CreateCondBr(SameAddr, DoneBB, SlowBB);

        Builder.SetInsertPoint(SlowBB);
        auto* HashPtrA = Builder.CreateStructGEP(DescTy, DescA, TypeDescHashField);
        auto* HashPtrB = Builder.CreateStructGEP(DescTy, DescB, TypeDescHashField);
        auto* HashA = Builder.CreateAlignedLoad(Builder.getInt64Ty(), HashPtrA, llvm::Align(8U));
        auto* HashB = Builder.CreateAlignedLoad(Builder.getInt64Ty(), HashPtrB, llvm::Align(8U));
        Builder.CreateCondBr(Builder.CreateICmpEQ(HashA, HashB), HashEqBB, DoneBB);

        Builder.SetInsertPoint(HashEqBB);
        auto* KeySliceTy = DescTy->getElementType(TypeDescKeyField);
        auto* KeyA = Builder.CreateAlignedLoad(KeySliceTy, Builder.CreateStructGEP(DescTy, DescA, TypeDescKeyField), PtrAlign);
        auto* KeyB = Builder.CreateAlignedLoad(KeySliceTy, Builder.CreateStructGEP(DescTy, DescB, TypeDescKeyField), PtrAlign);
        auto* LenA = Builder.CreateExtractValue(KeyA, 1U);
        auto* LenB = Builder.CreateExtractValue(KeyB, 1U);
        Builder.CreateCondBr(Builder.CreateICmpEQ(LenA, LenB), LenEqBB, DoneBB);

        Builder.SetInsertPoint(LenEqBB);
        auto* ZeroLen = Builder.CreateICmpEQ(LenA, llvm::ConstantInt::get(USizeTy, 0U));
        Builder.CreateCondBr(ZeroLen, DoneBB, MemcmpBB);

        Builder.SetInsertPoint(MemcmpBB);
        auto Memcmp = getOrDeclareMemcmp(LlvmMod, USizeTy);
        auto* BytesEq = Builder.CreateICmpEQ(Builder.CreateCall(Memcmp, {Builder.CreateExtractValue(KeyA, 0U), Builder.CreateExtractValue(KeyB, 0U), LenA}), Builder.getInt32(0));
        Builder.CreateBr(DoneBB);

        Builder.SetInsertPoint(DoneBB);
        auto* Result = Builder.CreatePHI(Builder.getInt1Ty(), 5U, "tdesc.eq");
        Result->addIncoming(Builder.getTrue(), EntryBB);
        Result->addIncoming(Builder.getFalse(), SlowBB);
        Result->addIncoming(Builder.getFalse(), HashEqBB);
        Result->addIncoming(Builder.getTrue(), LenEqBB);
        Result->addIncoming(BytesEq, MemcmpBB);
        return Result;
    }

    llvm::Value* FunctionEmitter::emitLookupInterfaceInIndex(llvm::Value* IfaceIndexPtr, llvm::Value* TargetIfaceDesc, llvm::IRBuilder<>& Builder)
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* HeaderTy = Globals.interfaceIndexHeaderType();
        auto* EntryTy = Globals.interfaceIndexEntryType();
        auto* DescTy = Globals.typeDescStructType();
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
        auto* Zero = llvm::ConstantInt::get(USizeTy, 0U);
        auto* One = llvm::ConstantInt::get(USizeTy, 1U);

        auto* Count = Builder.CreateAlignedLoad(USizeTy, Builder.CreateStructGEP(HeaderTy, IfaceIndexPtr, 0U), PtrAlign, "iidx.count");
        auto* Entries = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, IfaceIndexPtr, 1U), PtrAlign, "iidx.entries");
        auto* TargetHash = Builder.CreateAlignedLoad(Builder.getInt64Ty(), Builder.CreateStructGEP(DescTy, TargetIfaceDesc, TypeDescHashField), llvm::Align(8U));
        auto* KeySliceTy = DescTy->getElementType(TypeDescKeyField);
        auto* TargetKey = Builder.CreateAlignedLoad(KeySliceTy, Builder.CreateStructGEP(DescTy, TargetIfaceDesc, TypeDescKeyField), PtrAlign);
        auto* TargetPtr = Builder.CreateExtractValue(TargetKey, 0U);
        auto* TargetLen = Builder.CreateExtractValue(TargetKey, 1U);

        auto* EntryBB = Builder.GetInsertBlock();
        auto* LoopCondBB = llvm::BasicBlock::Create(Ctx, "iidx.cond", ActiveFunction);
        auto* LoopBodyBB = llvm::BasicBlock::Create(Ctx, "iidx.body", ActiveFunction);
        auto* HashCmpEqBB = llvm::BasicBlock::Create(Ctx, "iidx.hash_eq", ActiveFunction);
        auto* MemcmpBB = llvm::BasicBlock::Create(Ctx, "iidx.memcmp", ActiveFunction);
        auto* KeyCmpDoneBB = llvm::BasicBlock::Create(Ctx, "iidx.key_done", ActiveFunction);
        auto* NextIterBB = llvm::BasicBlock::Create(Ctx, "iidx.next", ActiveFunction);
        auto* FoundBB = llvm::BasicBlock::Create(Ctx, "iidx.found", ActiveFunction);
        auto* DoneBB = llvm::BasicBlock::Create(Ctx, "iidx.done", ActiveFunction);
        Builder.CreateBr(LoopCondBB);

        Builder.SetInsertPoint(LoopCondBB);
        auto* Lo = Builder.CreatePHI(USizeTy, 2U, "iidx.lo");
        auto* Hi = Builder.CreatePHI(USizeTy, 2U, "iidx.hi");
        Lo->addIncoming(Zero, EntryBB);
        Hi->addIncoming(Count, EntryBB);
        Builder.CreateCondBr(Builder.CreateICmpULT(Lo, Hi), LoopBodyBB, DoneBB);

        Builder.SetInsertPoint(LoopBodyBB);
        auto* Mid = Builder.CreateAdd(Lo, Builder.CreateLShr(Builder.CreateSub(Hi, Lo), One), "iidx.mid");
        auto* EntryPtr = Builder.CreateInBoundsGEP(EntryTy, Entries, Mid);
        auto* EntryDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(EntryTy, EntryPtr, 0U), PtrAlign);
        auto* EntryHash = Builder.CreateAlignedLoad(Builder.getInt64Ty(), Builder.CreateStructGEP(DescTy, EntryDesc, TypeDescHashField), llvm::Align(8U));
        auto* HashEq = Builder.CreateICmpEQ(EntryHash, TargetHash);
        auto* HashLt = Builder.CreateICmpULT(EntryHash, TargetHash);
        Builder.CreateCondBr(HashEq, HashCmpEqBB, NextIterBB);

        Builder.SetInsertPoint(HashCmpEqBB);
        auto* EntryKey = Builder.CreateAlignedLoad(KeySliceTy, Builder.CreateStructGEP(DescTy, EntryDesc, TypeDescKeyField), PtrAlign);
        auto* EntryKeyPtr = Builder.CreateExtractValue(EntryKey, 0U);
        auto* EntryKeyLen = Builder.CreateExtractValue(EntryKey, 1U);
        auto* MinLen = Builder.CreateSelect(Builder.CreateICmpULT(EntryKeyLen, TargetLen), EntryKeyLen, TargetLen);
        Builder.CreateCondBr(Builder.CreateICmpEQ(MinLen, Zero), KeyCmpDoneBB, MemcmpBB);

        Builder.SetInsertPoint(MemcmpBB);
        auto Memcmp = getOrDeclareMemcmp(LlvmMod, USizeTy);
        auto* RawCmp = Builder.CreateCall(Memcmp, {EntryKeyPtr, TargetPtr, MinLen});
        Builder.CreateBr(KeyCmpDoneBB);

        Builder.SetInsertPoint(KeyCmpDoneBB);
        auto* ByteCmp = Builder.CreatePHI(Builder.getInt32Ty(), 2U, "iidx.bcmp");
        ByteCmp->addIncoming(Builder.getInt32(0), HashCmpEqBB);
        ByteCmp->addIncoming(RawCmp, MemcmpBB);
        auto* BytesZero = Builder.CreateICmpEQ(ByteCmp, Builder.getInt32(0));
        auto* ExactMatch = Builder.CreateAnd(BytesZero, Builder.CreateICmpEQ(EntryKeyLen, TargetLen));
        auto* KeyLt = Builder.CreateSelect(BytesZero, Builder.CreateICmpULT(EntryKeyLen, TargetLen), Builder.CreateICmpSLT(ByteCmp, Builder.getInt32(0)));
        Builder.CreateCondBr(ExactMatch, FoundBB, NextIterBB);

        Builder.SetInsertPoint(FoundBB);
        auto* FoundTable = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(EntryTy, EntryPtr, 1U), PtrAlign, "iidx.itable");
        Builder.CreateBr(DoneBB);

        Builder.SetInsertPoint(NextIterBB);
        auto* IsLess = Builder.CreatePHI(Builder.getInt1Ty(), 2U, "iidx.lt");
        IsLess->addIncoming(HashLt, LoopBodyBB);
        IsLess->addIncoming(KeyLt, KeyCmpDoneBB);
        auto* NextLo = Builder.CreateSelect(IsLess, Builder.CreateAdd(Mid, One), Lo);
        auto* NextHi = Builder.CreateSelect(IsLess, Hi, Mid);
        Lo->addIncoming(NextLo, NextIterBB);
        Hi->addIncoming(NextHi, NextIterBB);
        Builder.CreateBr(LoopCondBB);

        Builder.SetInsertPoint(DoneBB);
        auto* Result = Builder.CreatePHI(PtrTy, 2U, "iidx.res");
        Result->addIncoming(llvm::ConstantPointerNull::get(PtrTy), LoopCondBB);
        Result->addIncoming(FoundTable, FoundBB);
        return Result;
    }

    llvm::Value* FunctionEmitter::emitEffectiveInterfaceTable(llvm::Value* DataPtr, llvm::Value* StaticITablePtr, hir::TypeId TargetIface, llvm::IRBuilder<>& Builder)
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* HeaderTy = Globals.vtableHeaderType();
        auto* DescTy = Globals.typeDescStructType();
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());

        auto* StaticDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, StaticITablePtr, VTableTypeDescField), PtrAlign, "eff.static_desc");
        auto* Kind = Builder.CreateAlignedLoad(Builder.getInt32Ty(), Builder.CreateStructGEP(DescTy, StaticDesc, TypeDescKindField), llvm::Align(4U), "eff.kind");
        auto* IsClass = Builder.CreateICmpEQ(Kind, Builder.getInt32(static_cast<std::uint32_t>(sema::ReflectTypeKind::Class)));

        auto* EntryBB = Builder.GetInsertBlock();
        auto* ClassBB = llvm::BasicBlock::Create(Ctx, "eff.class", ActiveFunction);
        auto* LookupBB = llvm::BasicBlock::Create(Ctx, "eff.lookup", ActiveFunction);
        auto* DoneBB = llvm::BasicBlock::Create(Ctx, "eff.done", ActiveFunction);
        Builder.CreateCondBr(IsClass, ClassBB, DoneBB);

        Builder.SetInsertPoint(ClassBB);
        auto* LiveVPtr = Builder.CreateAlignedLoad(PtrTy, DataPtr, PtrAlign, "eff.live_vptr");
        auto* LiveDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableTypeDescField), PtrAlign, "eff.live_desc");
        auto* SameDescPtr = Builder.CreateICmpEQ(StaticDesc, LiveDesc);
        Builder.CreateCondBr(SameDescPtr, DoneBB, LookupBB);

        Builder.SetInsertPoint(LookupBB);
        auto* LiveIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableIfaceIndexField), PtrAlign, "eff.live_idx");
        auto* TargetIfaceDesc = Globals.getOrEmitTypeDescriptor(TargetIface);
        INK_RETURN_IF(!TargetIfaceDesc, nullptr);
        auto* LookedUp = emitLookupInterfaceInIndex(LiveIndex, TargetIfaceDesc, Builder);
        auto* LookupDoneBB = Builder.GetInsertBlock();
        Builder.CreateBr(DoneBB);

        Builder.SetInsertPoint(DoneBB);
        auto* Result = Builder.CreatePHI(PtrTy, 3U, "eff.itable");
        Result->addIncoming(StaticITablePtr, EntryBB);
        Result->addIncoming(StaticITablePtr, ClassBB);
        Result->addIncoming(LookedUp, LookupDoneBB);
        return Result;
    }

    std::pair<llvm::Value*, llvm::Value*> FunctionEmitter::emitDynamicTypeMatch(llvm::Value* LiveTypeDesc, llvm::Value* LiveIfaceIndex, hir::TypeId TargetElem, llvm::IRBuilder<>& Builder)
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* TargetDesc = Globals.getOrEmitTypeDescriptor(TargetElem);
        if (!TargetDesc)
        {
            return {nullptr, nullptr};
        }
        const auto& TargetInfo = Session.typeTable().get(TargetElem);
        if (hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::IsInterface))
        {
            auto* FoundITable = emitLookupInterfaceInIndex(LiveIfaceIndex, TargetDesc, Builder);
            auto* Matched = Builder.CreateIsNotNull(FoundITable, "dyn.iface_match");
            return {Matched, FoundITable};
        }
        if (hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::IsClass))
        {
            auto* DescTy = Globals.typeDescStructType();
            const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
            auto* EntryBB = Builder.GetInsertBlock();
            auto* LoopBB = llvm::BasicBlock::Create(Ctx, "dyn.cls.loop", ActiveFunction);
            auto* CheckBB = llvm::BasicBlock::Create(Ctx, "dyn.cls.check", ActiveFunction);
            auto* StepBB = llvm::BasicBlock::Create(Ctx, "dyn.cls.step", ActiveFunction);
            auto* DoneBB = llvm::BasicBlock::Create(Ctx, "dyn.cls.done", ActiveFunction);
            Builder.CreateBr(LoopBB);

            Builder.SetInsertPoint(LoopBB);
            auto* Cur = Builder.CreatePHI(PtrTy, 2U, "dyn.cls.cur");
            Cur->addIncoming(LiveTypeDesc, EntryBB);
            Builder.CreateCondBr(Builder.CreateIsNull(Cur), DoneBB, CheckBB);

            Builder.SetInsertPoint(CheckBB);
            auto* Eq = emitTypeDescEquals(Cur, TargetDesc, Builder);
            auto* CheckDoneBB = Builder.GetInsertBlock();
            Builder.CreateCondBr(Eq, DoneBB, StepBB);

            Builder.SetInsertPoint(StepBB);
            auto* Base = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(DescTy, Cur, TypeDescBaseField), PtrAlign, "dyn.cls.base");
            Cur->addIncoming(Base, StepBB);
            Builder.CreateBr(LoopBB);

            Builder.SetInsertPoint(DoneBB);
            auto* Matched = Builder.CreatePHI(Builder.getInt1Ty(), 2U, "dyn.cls.match");
            Matched->addIncoming(Builder.getFalse(), LoopBB);
            Matched->addIncoming(Builder.getTrue(), CheckDoneBB);
            return {Matched, nullptr};
        }
        return {emitTypeDescEquals(LiveTypeDesc, TargetDesc, Builder), nullptr};
    }

    llvm::Value* FunctionEmitter::emitMakeInterfaceFatPtr(const hir::HirCastExpr& Expr, llvm::Value* SrcVal, llvm::IRBuilder<>& Builder)
    {
        const auto& SrcInfo = Session.typeTable().get(Expr.Operand->type());
        const auto& DstInfo = Session.typeTable().get(Expr.type());
        const bool IsPtr = SrcInfo.Kind == hir::SemTypeKind::Pointer;
        const hir::TypeId SrcElem = SrcInfo.ElementType;
        const hir::TypeId TargetIface = DstInfo.ElementType;
        auto* FatTy = Abi.lowerStorageType(Expr.type());
        INK_RETURN_IF(!FatTy || !FatTy->isStructTy(), nullptr);

        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
        const bool SrcIsClass = hir::hasTypeFlag(Session.typeTable().get(SrcElem).Flags, hir::TypeFlags::IsClass);

        const auto MakeNonNull = [&]() -> llvm::Value*
        {
            llvm::Value* ITable = nullptr;
            if (SrcIsClass)
            {
                auto* HeaderTy = Globals.vtableHeaderType();
                auto* LiveVPtr = Builder.CreateAlignedLoad(PtrTy, SrcVal, PtrAlign, "mkiface.vptr");
                auto* LiveIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableIfaceIndexField), PtrAlign);
                auto* TargetDesc = Globals.getOrEmitTypeDescriptor(TargetIface);
                INK_RETURN_IF(!TargetDesc, nullptr);
                ITable = emitLookupInterfaceInIndex(LiveIndex, TargetDesc, Builder);
            }
            else
            {
                ITable = Globals.getOrEmitInterfaceTable(SrcElem, TargetIface);
                INK_RETURN_IF(!ITable, nullptr);
            }
            llvm::Value* Fat = llvm::PoisonValue::get(FatTy);
            Fat = Builder.CreateInsertValue(Fat, SrcVal, 0U);
            return Builder.CreateInsertValue(Fat, ITable, 1U);
        };

        if (!IsPtr)
        {
            return MakeNonNull();
        }
        auto* NullBB = Builder.GetInsertBlock();
        auto* NonNullBB = llvm::BasicBlock::Create(Ctx, "mkiface.nonnull", ActiveFunction);
        auto* DoneBB = llvm::BasicBlock::Create(Ctx, "mkiface.done", ActiveFunction);
        Builder.CreateCondBr(Builder.CreateIsNull(SrcVal), DoneBB, NonNullBB);

        Builder.SetInsertPoint(NonNullBB);
        auto* Built = MakeNonNull();
        INK_RETURN_IF(!Built, nullptr);
        auto* NonNullEndBB = Builder.GetInsertBlock();
        Builder.CreateBr(DoneBB);

        Builder.SetInsertPoint(DoneBB);
        auto* Result = Builder.CreatePHI(FatTy, 2U, "mkiface.res");
        Result->addIncoming(llvm::Constant::getNullValue(FatTy), NullBB);
        Result->addIncoming(Built, NonNullEndBB);
        return Result;
    }

    llvm::Value* FunctionEmitter::emitParentInterfaceUpcast(const hir::HirCastExpr& Expr, llvm::Value* SrcVal, llvm::IRBuilder<>& Builder)
    {
        const auto& SrcInfo = Session.typeTable().get(Expr.Operand->type());
        const auto& DstInfo = Session.typeTable().get(Expr.type());
        const bool IsPtr = SrcInfo.Kind == hir::SemTypeKind::Pointer;
        const hir::TypeId TargetIface = DstInfo.ElementType;
        auto* FatTy = Abi.lowerStorageType(Expr.type());
        INK_RETURN_IF(!FatTy || !FatTy->isStructTy(), nullptr);

        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* HeaderTy = Globals.vtableHeaderType();
        auto* DescTy = Globals.typeDescStructType();
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
        auto* TargetDesc = Globals.getOrEmitTypeDescriptor(TargetIface);
        INK_RETURN_IF(!TargetDesc, nullptr);

        auto* DataPtr = Builder.CreateExtractValue(SrcVal, 0U, "upcast.data");
        auto* SrcITable = Builder.CreateExtractValue(SrcVal, 1U, "upcast.itable");

        const auto MakeNonNull = [&]() -> llvm::Value*
        {
            auto* StaticDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, SrcITable, VTableTypeDescField), PtrAlign);
            auto* Kind = Builder.CreateAlignedLoad(Builder.getInt32Ty(), Builder.CreateStructGEP(DescTy, StaticDesc, TypeDescKindField), llvm::Align(4U));
            auto* IsClass = Builder.CreateICmpEQ(Kind, Builder.getInt32(static_cast<std::uint32_t>(sema::ReflectTypeKind::Class)));
            auto* NonClassBB = llvm::BasicBlock::Create(Ctx, "upcast.nonclass", ActiveFunction);
            auto* ClassBB = llvm::BasicBlock::Create(Ctx, "upcast.class", ActiveFunction);
            auto* LookupBB = llvm::BasicBlock::Create(Ctx, "upcast.lookup", ActiveFunction);
            Builder.CreateCondBr(IsClass, ClassBB, NonClassBB);

            Builder.SetInsertPoint(NonClassBB);
            auto* StaticIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, SrcITable, VTableIfaceIndexField), PtrAlign);
            Builder.CreateBr(LookupBB);

            Builder.SetInsertPoint(ClassBB);
            auto* LiveVPtr = Builder.CreateAlignedLoad(PtrTy, DataPtr, PtrAlign);
            auto* LiveIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableIfaceIndexField), PtrAlign);
            Builder.CreateBr(LookupBB);

            Builder.SetInsertPoint(LookupBB);
            auto* EffectiveIndex = Builder.CreatePHI(PtrTy, 2U, "upcast.idx");
            EffectiveIndex->addIncoming(StaticIndex, NonClassBB);
            EffectiveIndex->addIncoming(LiveIndex, ClassBB);
            auto* ParentTable = emitLookupInterfaceInIndex(EffectiveIndex, TargetDesc, Builder);
            llvm::Value* Fat = llvm::PoisonValue::get(FatTy);
            Fat = Builder.CreateInsertValue(Fat, DataPtr, 0U);
            return Builder.CreateInsertValue(Fat, ParentTable, 1U);
        };

        if (!IsPtr)
        {
            return MakeNonNull();
        }
        auto* NullBB = Builder.GetInsertBlock();
        auto* NonNullBB = llvm::BasicBlock::Create(Ctx, "upcast.nonnull", ActiveFunction);
        auto* DoneBB = llvm::BasicBlock::Create(Ctx, "upcast.done", ActiveFunction);
        Builder.CreateCondBr(Builder.CreateIsNull(DataPtr), DoneBB, NonNullBB);

        Builder.SetInsertPoint(NonNullBB);
        auto* Built = MakeNonNull();
        INK_RETURN_IF(!Built, nullptr);
        auto* NonNullEndBB = Builder.GetInsertBlock();
        Builder.CreateBr(DoneBB);

        Builder.SetInsertPoint(DoneBB);
        auto* Result = Builder.CreatePHI(FatTy, 2U, "upcast.res");
        Result->addIncoming(llvm::Constant::getNullValue(FatTy), NullBB);
        Result->addIncoming(Built, NonNullEndBB);
        return Result;
    }

    llvm::Value* FunctionEmitter::emitDynamicCastOrTest(const hir::HirCastExpr& Expr, bool IsTestOnly, llvm::IRBuilder<>& Builder)
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* HeaderTy = Globals.vtableHeaderType();
        auto* DescTy = Globals.typeDescStructType();
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());

        const hir::TypeId SrcType = Expr.Operand->type();
        const auto& SrcInfo = Session.typeTable().get(SrcType);
        const bool SrcIsPtr = SrcInfo.Kind == hir::SemTypeKind::Pointer;
        const bool SrcIsRef = SrcInfo.Kind == hir::SemTypeKind::Reference;
        const hir::TypeId SrcElem = (SrcIsPtr || SrcIsRef) ? SrcInfo.ElementType : SrcType;
        const auto& SrcElemInfo = Session.typeTable().get(SrcElem);
        const bool SrcElemIsClass = hir::hasTypeFlag(SrcElemInfo.Flags, hir::TypeFlags::IsClass);
        const bool SrcElemIsIface = hir::hasTypeFlag(SrcElemInfo.Flags, hir::TypeFlags::IsInterface);

        const hir::TypeId TargetElem = Expr.TestedTargetType.valid() ? Expr.TestedTargetType : Session.typeTable().get(Expr.type()).ElementType;
        const bool TargetElemIsIface = hir::hasTypeFlag(Session.typeTable().get(TargetElem).Flags, hir::TypeFlags::IsInterface);
        auto* DstTy = Abi.lowerStorageType(Expr.type());
        INK_RETURN_IF(!DstTy, nullptr);

        llvm::Value* SrcVal = nullptr;
        llvm::Value* DataPtr = nullptr;
        llvm::Value* StaticITable = nullptr;
        if (SrcIsPtr || SrcIsRef)
        {
            SrcVal = emitRvalue(Expr.Operand, Builder);
            INK_RETURN_IF(!SrcVal, nullptr);
            if (SrcElemIsIface)
            {
                DataPtr = Builder.CreateExtractValue(SrcVal, 0U, "dyn.data");
                StaticITable = Builder.CreateExtractValue(SrcVal, 1U, "dyn.itable");
            }
            else
            {
                DataPtr = SrcVal;
            }
        }
        else
        {
            // Concrete non-pointer value (e.g. `val is Type`): evaluate operand and check static type.
            if (SrcElemIsClass)
            {
                const auto Addr = emitAggregateSource(Expr.Operand, Builder);
                INK_RETURN_IF(!Addr.Address, nullptr);
                DataPtr = Addr.Address;
            }
            else
            {
                SrcVal = emitRvalue(Expr.Operand, Builder);
                INK_RETURN_IF(!SrcVal, nullptr);
            }
        }

        const auto EvalNonNull = [&]() -> llvm::Value*
        {
            llvm::Value* LiveDesc = nullptr;
            llvm::Value* LiveIndex = nullptr;
            if (SrcElemIsIface)
            {
                auto* StaticDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, StaticITable, VTableTypeDescField), PtrAlign);
                auto* Kind = Builder.CreateAlignedLoad(Builder.getInt32Ty(), Builder.CreateStructGEP(DescTy, StaticDesc, TypeDescKindField), llvm::Align(4U));
                auto* IsClass = Builder.CreateICmpEQ(Kind, Builder.getInt32(static_cast<std::uint32_t>(sema::ReflectTypeKind::Class)));
                auto* NonClassBB = llvm::BasicBlock::Create(Ctx, "dyn.nonclass", ActiveFunction);
                auto* ClassBB = llvm::BasicBlock::Create(Ctx, "dyn.class", ActiveFunction);
                auto* ReadyBB = llvm::BasicBlock::Create(Ctx, "dyn.ready", ActiveFunction);
                Builder.CreateCondBr(IsClass, ClassBB, NonClassBB);

                Builder.SetInsertPoint(NonClassBB);
                auto* StaticIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, StaticITable, VTableIfaceIndexField), PtrAlign);
                Builder.CreateBr(ReadyBB);

                Builder.SetInsertPoint(ClassBB);
                auto* LiveVPtr = Builder.CreateAlignedLoad(PtrTy, DataPtr, PtrAlign);
                auto* ClassDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableTypeDescField), PtrAlign);
                auto* ClassIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableIfaceIndexField), PtrAlign);
                Builder.CreateBr(ReadyBB);

                Builder.SetInsertPoint(ReadyBB);
                auto* DescPhi = Builder.CreatePHI(PtrTy, 2U, "dyn.desc");
                DescPhi->addIncoming(StaticDesc, NonClassBB);
                DescPhi->addIncoming(ClassDesc, ClassBB);
                auto* IndexPhi = Builder.CreatePHI(PtrTy, 2U, "dyn.idx");
                IndexPhi->addIncoming(StaticIndex, NonClassBB);
                IndexPhi->addIncoming(ClassIndex, ClassBB);
                LiveDesc = DescPhi;
                LiveIndex = IndexPhi;
            }
            else if (SrcElemIsClass)
            {
                auto* LiveVPtr = Builder.CreateAlignedLoad(PtrTy, DataPtr, PtrAlign, "dyn.vptr");
                LiveDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableTypeDescField), PtrAlign);
                LiveIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableIfaceIndexField), PtrAlign);
            }
            else
            {
                LiveDesc = Globals.getOrEmitTypeDescriptor(SrcElem);
                LiveIndex = Globals.getOrEmitInterfaceIndex(SrcElem);
                INK_RETURN_IF(!LiveDesc || !LiveIndex, nullptr);
            }

            const auto [Matched, FoundITable] = emitDynamicTypeMatch(LiveDesc, LiveIndex, TargetElem, Builder);
            INK_RETURN_IF(!Matched, nullptr);
            if (IsTestOnly)
            {
                return convertI1ToStorageBool(Matched, Builder);
            }
            llvm::Value* SuccessVal = DataPtr;
            if (TargetElemIsIface)
            {
                llvm::Value* Fat = llvm::PoisonValue::get(DstTy);
                Fat = Builder.CreateInsertValue(Fat, DataPtr, 0U);
                SuccessVal = Builder.CreateInsertValue(Fat, FoundITable, 1U);
            }
            return Builder.CreateSelect(Matched, SuccessVal, llvm::Constant::getNullValue(DstTy), "dyncast.sel");
        };

        if (!SrcIsPtr)
        {
            return EvalNonNull();
        }
        auto* NullBB = Builder.GetInsertBlock();
        auto* NonNullBB = llvm::BasicBlock::Create(Ctx, "dyn.nonnull", ActiveFunction);
        auto* DoneBB = llvm::BasicBlock::Create(Ctx, "dyn.done", ActiveFunction);
        Builder.CreateCondBr(Builder.CreateIsNull(DataPtr), DoneBB, NonNullBB);

        Builder.SetInsertPoint(NonNullBB);
        auto* NonNullRes = EvalNonNull();
        INK_RETURN_IF(!NonNullRes, nullptr);
        auto* NonNullEndBB = Builder.GetInsertBlock();
        Builder.CreateBr(DoneBB);

        Builder.SetInsertPoint(DoneBB);
        auto* Result = Builder.CreatePHI(DstTy, 2U, "dyn.res");
        Result->addIncoming(IsTestOnly ? convertI1ToStorageBool(Builder.getFalse(), Builder) : llvm::Constant::getNullValue(DstTy), NullBB);
        Result->addIncoming(NonNullRes, NonNullEndBB);
        return Result;
    }

    llvm::Value* FunctionEmitter::emitDynamicCheckCast(const hir::HirCheckCastExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        const auto& DstInfo = Session.typeTable().get(Expr.type());
        INK_RETURN_IF(DstInfo.Kind != hir::SemTypeKind::Pointer, nullptr);
        // Reuse emitDynamicCastOrTest logic by constructing a synthetic cast view on stack.
        const auto& SrcInfo = Session.typeTable().get(Expr.Operand->type());
        INK_RETURN_IF(SrcInfo.Kind != hir::SemTypeKind::Pointer, nullptr);

        // Emit dynamic cast into a temporary HirCastExpr via HirBuilder? We don't need a new HIR node;
        // emit null-checked match directly.
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* HeaderTy = Globals.vtableHeaderType();
        auto* DescTy = Globals.typeDescStructType();
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
        const hir::TypeId SrcElem = SrcInfo.ElementType;
        const hir::TypeId TargetElem = DstInfo.ElementType;
        const bool SrcElemIsClass = hir::hasTypeFlag(Session.typeTable().get(SrcElem).Flags, hir::TypeFlags::IsClass);
        const bool SrcElemIsIface = hir::hasTypeFlag(Session.typeTable().get(SrcElem).Flags, hir::TypeFlags::IsInterface);
        const bool TargetElemIsIface = hir::hasTypeFlag(Session.typeTable().get(TargetElem).Flags, hir::TypeFlags::IsInterface);
        auto* DstTy = Abi.lowerStorageType(Expr.type());
        INK_RETURN_IF(!DstTy, nullptr);

        auto* SrcVal = emitRvalue(Expr.Operand, Builder);
        INK_RETURN_IF(!SrcVal, nullptr);
        llvm::Value* DataPtr = SrcElemIsIface ? Builder.CreateExtractValue(SrcVal, 0U) : SrcVal;
        llvm::Value* StaticITable = SrcElemIsIface ? Builder.CreateExtractValue(SrcVal, 1U) : nullptr;

        emitTrapIf(Builder.CreateIsNull(DataPtr), hir::HirTrapKind::CheckCastFailed, "chkcast.null", "chkcast.nonnull", Builder);

        llvm::Value* LiveDesc = nullptr;
        llvm::Value* LiveIndex = nullptr;
        if (SrcElemIsIface)
        {
            auto* StaticDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, StaticITable, VTableTypeDescField), PtrAlign);
            auto* Kind = Builder.CreateAlignedLoad(Builder.getInt32Ty(), Builder.CreateStructGEP(DescTy, StaticDesc, TypeDescKindField), llvm::Align(4U));
            auto* IsClass = Builder.CreateICmpEQ(Kind, Builder.getInt32(static_cast<std::uint32_t>(sema::ReflectTypeKind::Class)));
            auto* NonClassBB = llvm::BasicBlock::Create(Ctx, "chkcast.nonclass", ActiveFunction);
            auto* ClassBB = llvm::BasicBlock::Create(Ctx, "chkcast.class", ActiveFunction);
            auto* ReadyBB = llvm::BasicBlock::Create(Ctx, "chkcast.ready", ActiveFunction);
            Builder.CreateCondBr(IsClass, ClassBB, NonClassBB);

            Builder.SetInsertPoint(NonClassBB);
            auto* StaticIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, StaticITable, VTableIfaceIndexField), PtrAlign);
            Builder.CreateBr(ReadyBB);

            Builder.SetInsertPoint(ClassBB);
            auto* LiveVPtr = Builder.CreateAlignedLoad(PtrTy, DataPtr, PtrAlign);
            auto* ClassDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableTypeDescField), PtrAlign);
            auto* ClassIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableIfaceIndexField), PtrAlign);
            Builder.CreateBr(ReadyBB);

            Builder.SetInsertPoint(ReadyBB);
            auto* DescPhi = Builder.CreatePHI(PtrTy, 2U);
            DescPhi->addIncoming(StaticDesc, NonClassBB);
            DescPhi->addIncoming(ClassDesc, ClassBB);
            auto* IndexPhi = Builder.CreatePHI(PtrTy, 2U);
            IndexPhi->addIncoming(StaticIndex, NonClassBB);
            IndexPhi->addIncoming(ClassIndex, ClassBB);
            LiveDesc = DescPhi;
            LiveIndex = IndexPhi;
        }
        else if (SrcElemIsClass)
        {
            auto* LiveVPtr = Builder.CreateAlignedLoad(PtrTy, DataPtr, PtrAlign);
            LiveDesc = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableTypeDescField), PtrAlign);
            LiveIndex = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, LiveVPtr, VTableIfaceIndexField), PtrAlign);
        }
        else
        {
            LiveDesc = Globals.getOrEmitTypeDescriptor(SrcElem);
            LiveIndex = Globals.getOrEmitInterfaceIndex(SrcElem);
            INK_RETURN_IF(!LiveDesc || !LiveIndex, nullptr);
        }

        const auto [Matched, FoundITable] = emitDynamicTypeMatch(LiveDesc, LiveIndex, TargetElem, Builder);
        INK_RETURN_IF(!Matched, nullptr);
        emitTrapIf(Builder.CreateNot(Matched), hir::HirTrapKind::CheckCastFailed, "chkcast.mismatch", "chkcast.ok", Builder);
        if (TargetElemIsIface)
        {
            llvm::Value* Fat = llvm::PoisonValue::get(DstTy);
            Fat = Builder.CreateInsertValue(Fat, DataPtr, 0U);
            return Builder.CreateInsertValue(Fat, FoundITable, 1U);
        }
        return DataPtr;
    }

    void FunctionEmitter::emitPolymorphicDrop(hir::TypeId Type, ResultAddress Addr, llvm::IRBuilder<>& Builder)
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* HeaderTy = Globals.vtableHeaderType();
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
        const auto& T = Session.typeTable().get(Type);
        llvm::Value* TablePtr = nullptr;
        if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface))
        {
            INK_RETURN_IF(!Addr.InterfaceTable);
            TablePtr = emitEffectiveInterfaceTable(Addr.Address, Addr.InterfaceTable, Type, Builder);
        }
        else
        {
            TablePtr = Builder.CreateAlignedLoad(PtrTy, Addr.Address, PtrAlign, "drop.vptr");
        }
        INK_RETURN_IF(!TablePtr);
        auto* DropPtr = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, TablePtr, VTableDropInPlaceField), PtrAlign, "drop.fn");
        auto* DropFnTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), {PtrTy}, false);
        Builder.CreateCall(DropFnTy, DropPtr, {Addr.Address});
    }

    void FunctionEmitter::emitRollbackClassVptr(const hir::HirRollbackClassVptrStmt& Stmt, llvm::IRBuilder<>& Builder)
    {
        const auto Addr = slotAddress(Stmt.SelfSlot);
        if (!Addr.Address)
        {
            fail(Stmt, "invalid self slot in vptr rollback");
            return;
        }
        auto* PtrTy = llvm::PointerType::getUnqual(Abi.llvmContext());
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
        auto* SelfObj = Builder.CreateAlignedLoad(PtrTy, Addr.Address, Addr.GuaranteedAlign);
        auto* BaseVTable = Globals.getOrEmitClassVTable(Stmt.TargetBaseClass);
        if (!BaseVTable)
        {
            fail(Stmt, "missing base class vtable for rollback");
            return;
        }
        Builder.CreateAlignedStore(BaseVTable, SelfObj, PtrAlign);
    }

    bool FunctionEmitter::emitPendingRuntimeThunks()
    {
        std::size_t DropCursor = 0U;
        std::size_t DeleteCursor = 0U;
        std::size_t DefaultCursor = 0U;
        std::size_t SlotCursor = 0U;

        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());

        while (DropCursor < Globals.pendingDropThunks().size() || DeleteCursor < Globals.pendingDeleteThunks().size() || DefaultCursor < Globals.pendingDefaultAdapters().size() || SlotCursor < Globals.pendingSlotAdapters().size())
        {
            while (DropCursor < Globals.pendingDropThunks().size())
            {
                const auto Item = Globals.pendingDropThunks()[DropCursor++];
                if (!Item.Fn || !Item.Fn->empty())
                {
                    continue;
                }
                ActiveBody = nullptr;
                ActiveFunction = Item.Fn;
                CurrentSlots.clear();
                CurrentDropFlagAllocas.clear();
                llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Ctx, "entry", Item.Fn));
                emitDrop(Item.Type, {Item.Fn->getArg(0U), alignmentOfType(Item.Type)}, Builder);
                if (canEmit(Builder))
                {
                    Builder.CreateRetVoid();
                }
                ActiveFunction = nullptr;
                INK_RETURN_IF(Failed, false);
            }

            while (DeleteCursor < Globals.pendingDeleteThunks().size())
            {
                const auto Item = Globals.pendingDeleteThunks()[DeleteCursor++];
                if (!Item.Fn || !Item.Fn->empty())
                {
                    continue;
                }
                const auto* Layout = Session.layoutTable().findLayout(Item.Type);
                INK_RETURN_IF(!Layout, false);
                ActiveBody = nullptr;
                ActiveFunction = Item.Fn;
                CurrentSlots.clear();
                CurrentDropFlagAllocas.clear();
                llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Ctx, "entry", Item.Fn));
                if (!hir::hasTypeFlag(Session.typeTable().get(Item.Type).Flags, hir::TypeFlags::HasTrivialDrop))
                {
                    auto* DropFn = Globals.getOrDeclareDropInPlaceThunk(Item.Type);
                    INK_RETURN_IF(!DropFn, false);
                    Builder.CreateCall(DropFn, {Item.Fn->getArg(0U)});
                }
                auto* FreeFn = getOrDeclareRuntime(hir::runtime::HeapFree);
                INK_RETURN_IF(!FreeFn, false);
                freeHeapStorage(FreeFn, Abi.pointerSizedIntType(), *Layout, Item.Fn->getArg(0U), Builder);
                Builder.CreateRetVoid();
                ActiveFunction = nullptr;
                INK_RETURN_IF(Failed, false);
            }

            while (DefaultCursor < Globals.pendingDefaultAdapters().size())
            {
                const auto Item = Globals.pendingDefaultAdapters()[DefaultCursor++];
                if (!Item.Fn || !Item.Fn->empty())
                {
                    continue;
                }
                const auto* DefaultDetail = Session.findFunctionDetail(Item.MethodDef);
                INK_RETURN_IF(!DefaultDetail, false);
                llvm::Function* DefaultFn = Globals.findDeclaredFunction({Item.MethodDef, nullptr, 0U, hir::SynthLifecycleTag::None});
                if (!DefaultFn)
                {
                    const auto Mangled = Mangler.mangleFunctionSymbol(Item.MethodDef, nullptr);
                    DefaultFn = !Mangled.empty() ? LlvmMod.getFunction(formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi)) : nullptr;
                }
                INK_RETURN_IF(!DefaultFn, false);

                const auto SlotAbi = Abi.lowerInterfaceSlotSignature(Item.SlotSig);
                const auto DefaultAbi = Abi.lowerFunctionSignature(DefaultDetail->Signature.CanonicalSig, false);
                auto* StaticITable = Globals.getOrEmitInterfaceTable(Item.ImplType, Item.DefaultOriginInterface);
                INK_RETURN_IF(!SlotAbi || !DefaultAbi || !StaticITable || !SlotAbi->ReceiverMapping || !DefaultAbi->ReceiverMapping, false);

                ActiveBody = nullptr;
                ActiveFunction = Item.Fn;
                CurrentSlots.clear();
                CurrentDropFlagAllocas.clear();
                llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Ctx, "entry", Item.Fn));

                std::vector<llvm::Value*> CallArgs(DefaultAbi->Physical.Params.size(), nullptr);
                if (DefaultAbi->HasSretParam)
                {
                    INK_RETURN_IF(!SlotAbi->HasSretParam, false);
                    CallArgs[DefaultAbi->SretArgIndex] = Item.Fn->getArg(SlotAbi->SretArgIndex);
                }

                // Pack { data_ptr, StaticITable(ImplType, DefaultOriginInterface) } for default method's interface self.
                auto* FatTy = llvm::StructType::get(Ctx, {PtrTy, PtrTy}, false);
                auto* FatAlloca = Builder.CreateAlloca(FatTy, nullptr, "default.self");
                FatAlloca->setAlignment(PtrAlign);
                llvm::Value* FatVal = llvm::PoisonValue::get(FatTy);
                FatVal = Builder.CreateInsertValue(FatVal, Item.Fn->getArg(SlotAbi->ReceiverMapping->FirstLlvmArgIndex), 0U);
                FatVal = Builder.CreateInsertValue(FatVal, StaticITable, 1U);
                Builder.CreateAlignedStore(FatVal, FatAlloca, PtrAlign);

                const auto& RecvMap = *DefaultAbi->ReceiverMapping;
                if (RecvMap.Role == hir::LoweredParamRole::IndirectOwnedParamPtr || RecvMap.Role == hir::LoweredParamRole::IndirectCallerCopyPtr || RecvMap.Role == hir::LoweredParamRole::IndirectByValPtr)
                {
                    CallArgs[RecvMap.FirstLlvmArgIndex] = FatAlloca;
                }
                else
                {
                    for (std::uint32_t Part = 0U; Part < RecvMap.LlvmArgCount; ++Part)
                    {
                        const auto Idx = RecvMap.FirstLlvmArgIndex + Part;
                        CallArgs[Idx] = packComponent({FatAlloca, PtrAlign}, DefaultAbi->Physical.Params[Idx].Type, Builder);
                        INK_RETURN_IF(!CallArgs[Idx], false);
                    }
                }

                INK_RETURN_IF(SlotAbi->ParamMappings.size() != DefaultAbi->ParamMappings.size(), false);
                for (std::size_t P = 0U; P < SlotAbi->ParamMappings.size(); ++P)
                {
                    const auto& SrcMap = SlotAbi->ParamMappings[P];
                    const auto& DstMap = DefaultAbi->ParamMappings[P];
                    INK_RETURN_IF(SrcMap.LlvmArgCount != DstMap.LlvmArgCount, false);
                    for (std::uint32_t K = 0U; K < SrcMap.LlvmArgCount; ++K)
                    {
                        CallArgs[DstMap.FirstLlvmArgIndex + K] = Item.Fn->getArg(SrcMap.FirstLlvmArgIndex + K);
                    }
                }

                auto* Call = Builder.CreateCall(DefaultFn, CallArgs);
                LoweredCallAbi CallAbi{.Fixed = *DefaultAbi};
                Abi.applyCallAttributes(*Call, CallAbi);
                if (DefaultFn->doesNotReturn())
                {
                    Call->setDoesNotReturn();
                    Builder.CreateUnreachable();
                }
                else if (DefaultAbi->LlvmFuncType->getReturnType()->isVoidTy())
                {
                    Builder.CreateRetVoid();
                }
                else
                {
                    Builder.CreateRet(Call);
                }
                ActiveFunction = nullptr;
                INK_RETURN_IF(Failed, false);
            }

            while (SlotCursor < Globals.pendingSlotAdapters().size())
            {
                const auto Item = Globals.pendingSlotAdapters()[SlotCursor++];
                if (!Item.Fn || !Item.Fn->empty())
                {
                    continue;
                }
                const auto* ImplDetail = Session.findFunctionDetail(Item.ImplMethod.MethodDef, Item.ImplMethod.InstanceKey);
                llvm::Function* ImplFn = Globals.findDeclaredFunction({Item.ImplMethod.MethodDef, Item.ImplMethod.InstanceKey, 0U, hir::SynthLifecycleTag::None});
                if (!ImplFn)
                {
                    const auto Mangled = Mangler.mangleFunctionSymbol(Item.ImplMethod.MethodDef, Item.ImplMethod.InstanceKey);
                    ImplFn = !Mangled.empty() ? LlvmMod.getFunction(formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi)) : nullptr;
                }
                INK_RETURN_IF(!ImplDetail || !ImplFn, false);

                const auto SlotAbi = Abi.lowerInterfaceSlotSignature(Item.SlotSig);
                const auto ImplAbi = Abi.lowerFunctionSignature(ImplDetail->Signature.CanonicalSig, false);
                INK_RETURN_IF(!SlotAbi || !ImplAbi || !SlotAbi->ReceiverMapping || !ImplAbi->ReceiverMapping, false);

                ActiveBody = nullptr;
                ActiveFunction = Item.Fn;
                CurrentSlots.clear();
                CurrentDropFlagAllocas.clear();
                llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Ctx, "entry", Item.Fn));

                std::vector<llvm::Value*> CallArgs(ImplAbi->Physical.Params.size(), nullptr);
                if (ImplAbi->HasSretParam)
                {
                    INK_RETURN_IF(!SlotAbi->HasSretParam, false);
                    CallArgs[ImplAbi->SretArgIndex] = Item.Fn->getArg(SlotAbi->SretArgIndex);
                }
                CallArgs[ImplAbi->ReceiverMapping->FirstLlvmArgIndex] = Item.Fn->getArg(SlotAbi->ReceiverMapping->FirstLlvmArgIndex);
                INK_RETURN_IF(SlotAbi->ParamMappings.size() != ImplAbi->ParamMappings.size(), false);
                for (std::size_t P = 0U; P < SlotAbi->ParamMappings.size(); ++P)
                {
                    const auto& SrcMap = SlotAbi->ParamMappings[P];
                    const auto& DstMap = ImplAbi->ParamMappings[P];
                    INK_RETURN_IF(SrcMap.LlvmArgCount != DstMap.LlvmArgCount, false);
                    for (std::uint32_t K = 0U; K < SrcMap.LlvmArgCount; ++K)
                    {
                        CallArgs[DstMap.FirstLlvmArgIndex + K] = Item.Fn->getArg(SrcMap.FirstLlvmArgIndex + K);
                    }
                }
                auto* Call = Builder.CreateCall(ImplFn, CallArgs);
                LoweredCallAbi CallAbi{.Fixed = *ImplAbi};
                Abi.applyCallAttributes(*Call, CallAbi);
                if (ImplFn->doesNotReturn())
                {
                    Call->setDoesNotReturn();
                    Builder.CreateUnreachable();
                }
                else if (ImplAbi->LlvmFuncType->getReturnType()->isVoidTy())
                {
                    Builder.CreateRetVoid();
                }
                else
                {
                    Builder.CreateRet(Call);
                }
                ActiveFunction = nullptr;
                INK_RETURN_IF(Failed, false);
            }
        }
        return true;
    }
} // namespace ink::codegen
