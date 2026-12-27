#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/well_known_items.h"
#include "ink/sema/types/type_key_encoder.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>

namespace ink::codegen
{
    namespace
    {
        llvm::Value* buildOptionalHandleResult(AbiLowering& Abi, hir::TypeId OptType, llvm::Value* HandlePtr, llvm::IRBuilder<>& Builder, const sema::SemaSession& Session)
        {
            auto& Ctx = Abi.llvmContext();
            auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
            auto* OptStorageTy = Abi.lowerStorageType(OptType);
            auto* OptAlloca = Builder.CreateAlloca(OptStorageTy, nullptr, "rtti.opt");
            const auto* OptLayout = Session.layoutTable().findLayout(OptType);
            const llvm::Align OptAlign(OptLayout && OptLayout->ByteAlign > 0U ? OptLayout->ByteAlign : Session.target().pointerAlignment());
            OptAlloca->setAlignment(OptAlign);
            Builder.CreateAlignedStore(llvm::Constant::getNullValue(OptStorageTy), OptAlloca, OptAlign);

            llvm::Value* IsNonNull = Builder.CreateICmpNE(HandlePtr, llvm::ConstantPointerNull::get(PtrTy), "rtti.has");
            // Field 0 is OptionalStorage[T] union (offset 0, pointer payload); Field 1 is engaged: bool (offset OptLayout->Fields[1].ByteOffset).
            const std::uint64_t EngagedOff = (OptLayout && OptLayout->Fields.size() >= 2U) ? OptLayout->Fields[1].ByteOffset : Session.target().pointerByteWidth();
            auto* PtrSlot = OptAlloca;
            Builder.CreateAlignedStore(HandlePtr, PtrSlot, llvm::Align(Session.target().pointerAlignment()));
            auto* EngagedPtr = Builder.CreateConstInBoundsGEP1_64(llvm::Type::getInt8Ty(Ctx), OptAlloca, EngagedOff, "rtti.engaged.ptr");
            Builder.CreateAlignedStore(Builder.CreateZExt(IsNonNull, llvm::Type::getInt8Ty(Ctx)), EngagedPtr, llvm::Align(1U));
            return Builder.CreateAlignedLoad(OptStorageTy, OptAlloca, OptAlign, "rtti.opt.val");
        }

        llvm::Value* buildOptionalBoolResult(AbiLowering& Abi, hir::TypeId OptType, llvm::Value* TagStateByte, llvm::IRBuilder<>& Builder, const sema::SemaSession& Session)
        {
            auto& Ctx = Abi.llvmContext();
            auto* I8Ty = llvm::Type::getInt8Ty(Ctx);
            auto* OptStorageTy = Abi.lowerStorageType(OptType);
            auto* OptAlloca = Builder.CreateAlloca(OptStorageTy, nullptr, "rtti.optbool");
            const auto* OptLayout = Session.layoutTable().findLayout(OptType);
            const llvm::Align OptAlign(OptLayout && OptLayout->ByteAlign > 0U ? OptLayout->ByteAlign : 1U);
            OptAlloca->setAlignment(OptAlign);
            Builder.CreateAlignedStore(llvm::Constant::getNullValue(OptStorageTy), OptAlloca, OptAlign);

            // TagStateByte: 0 = none, 1 = false, 2 = true.
            llvm::Value* HasVal = Builder.CreateICmpNE(TagStateByte, llvm::ConstantInt::get(I8Ty, 0U), "rtti.has_tag");
            llvm::Value* IsSigned = Builder.CreateICmpEQ(TagStateByte, llvm::ConstantInt::get(I8Ty, 2U), "rtti.is_signed");
            Builder.CreateAlignedStore(Builder.CreateZExt(IsSigned, I8Ty), OptAlloca, llvm::Align(1U));
            const std::uint64_t EngagedOff = (OptLayout && OptLayout->Fields.size() >= 2U) ? OptLayout->Fields[1].ByteOffset : 1U;
            auto* EngagedPtr = Builder.CreateConstInBoundsGEP1_64(I8Ty, OptAlloca, EngagedOff, "rtti.engaged.ptr");
            Builder.CreateAlignedStore(Builder.CreateZExt(HasVal, I8Ty), EngagedPtr, llvm::Align(1U));
            return Builder.CreateAlignedLoad(OptStorageTy, OptAlloca, OptAlign, "rtti.optbool.val");
        }
    } // namespace

    llvm::Function* FunctionEmitter::getOrEmitRttiKeyEqHelper()
    {
        constexpr llvm::StringRef HelperName = "__ink_rtti_key_eq";
        if (auto* Existing = LlvmMod.getFunction(HelperName))
        {
            return Existing;
        }
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* I1Ty = llvm::Type::getInt1Ty(Ctx);
        auto* I8Ty = llvm::Type::getInt8Ty(Ctx);
        auto* KeyTy = Globals.rttiKeySliceType();

        auto* FnTy = llvm::FunctionType::get(I1Ty, {PtrTy, PtrTy}, false);
        auto* Fn = llvm::Function::Create(FnTy, llvm::GlobalValue::InternalLinkage, HelperName, &LlvmMod);
        Fn->addFnAttr(llvm::Attribute::NoUnwind);

        auto* EntryBB = llvm::BasicBlock::Create(Ctx, "entry", Fn);
        auto* HashBB = llvm::BasicBlock::Create(Ctx, "check.hash", Fn);
        auto* LenBB = llvm::BasicBlock::Create(Ctx, "check.len", Fn);
        auto* LoopCondBB = llvm::BasicBlock::Create(Ctx, "loop.cond", Fn);
        auto* LoopBodyBB = llvm::BasicBlock::Create(Ctx, "loop.body", Fn);
        auto* RetTrueBB = llvm::BasicBlock::Create(Ctx, "ret.true", Fn);
        auto* RetFalseBB = llvm::BasicBlock::Create(Ctx, "ret.false", Fn);

        llvm::IRBuilder<> B(EntryBB);
        llvm::Value* A = Fn->getArg(0U);
        llvm::Value* BP = Fn->getArg(1U);
        B.CreateCondBr(B.CreateICmpEQ(A, BP), RetTrueBB, HashBB);

        B.SetInsertPoint(HashBB);
        llvm::Value* HA = B.CreateLoad(llvm::Type::getInt64Ty(Ctx), B.CreateStructGEP(KeyTy, A, 2U));
        llvm::Value* HB = B.CreateLoad(llvm::Type::getInt64Ty(Ctx), B.CreateStructGEP(KeyTy, BP, 2U));
        B.CreateCondBr(B.CreateICmpEQ(HA, HB), LenBB, RetFalseBB);

        B.SetInsertPoint(LenBB);
        llvm::Value* LA = B.CreateLoad(USizeTy, B.CreateStructGEP(KeyTy, A, 1U));
        llvm::Value* LB = B.CreateLoad(USizeTy, B.CreateStructGEP(KeyTy, BP, 1U));
        llvm::Value* DataA = B.CreateLoad(PtrTy, B.CreateStructGEP(KeyTy, A, 0U));
        llvm::Value* DataB = B.CreateLoad(PtrTy, B.CreateStructGEP(KeyTy, BP, 0U));
        B.CreateCondBr(B.CreateICmpEQ(LA, LB), LoopCondBB, RetFalseBB);

        B.SetInsertPoint(LoopCondBB);
        auto* IdxPhi = B.CreatePHI(USizeTy, 2U, "idx");
        IdxPhi->addIncoming(llvm::ConstantInt::get(USizeTy, 0U), LenBB);
        B.CreateCondBr(B.CreateICmpULT(IdxPhi, LA), LoopBodyBB, RetTrueBB);

        B.SetInsertPoint(LoopBodyBB);
        llvm::Value* ByteA = B.CreateLoad(I8Ty, B.CreateInBoundsGEP(I8Ty, DataA, IdxPhi));
        llvm::Value* ByteB = B.CreateLoad(I8Ty, B.CreateInBoundsGEP(I8Ty, DataB, IdxPhi));
        llvm::Value* NextIdx = B.CreateAdd(IdxPhi, llvm::ConstantInt::get(USizeTy, 1U));
        IdxPhi->addIncoming(NextIdx, LoopBodyBB);
        B.CreateCondBr(B.CreateICmpEQ(ByteA, ByteB), LoopCondBB, RetFalseBB);

        B.SetInsertPoint(RetTrueBB);
        B.CreateRet(llvm::ConstantInt::getTrue(Ctx));
        B.SetInsertPoint(RetFalseBB);
        B.CreateRet(llvm::ConstantInt::getFalse(Ctx));
        return Fn;
    }

    llvm::Function* FunctionEmitter::getOrEmitRttiStrEqHelper()
    {
        constexpr llvm::StringRef HelperName = "__ink_rtti_str_eq";
        if (auto* Existing = LlvmMod.getFunction(HelperName))
        {
            return Existing;
        }
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* I1Ty = llvm::Type::getInt1Ty(Ctx);
        auto* I8Ty = llvm::Type::getInt8Ty(Ctx);
        auto* StrTy = Abi.lowerStorageType(Session.typeTable().builtinString());

        auto* FnTy = llvm::FunctionType::get(I1Ty, {PtrTy, PtrTy}, false);
        auto* Fn = llvm::Function::Create(FnTy, llvm::GlobalValue::InternalLinkage, HelperName, &LlvmMod);
        Fn->addFnAttr(llvm::Attribute::NoUnwind);

        auto* EntryBB = llvm::BasicBlock::Create(Ctx, "entry", Fn);
        auto* LoopCondBB = llvm::BasicBlock::Create(Ctx, "loop.cond", Fn);
        auto* LoopBodyBB = llvm::BasicBlock::Create(Ctx, "loop.body", Fn);
        auto* RetTrueBB = llvm::BasicBlock::Create(Ctx, "ret.true", Fn);
        auto* RetFalseBB = llvm::BasicBlock::Create(Ctx, "ret.false", Fn);

        llvm::IRBuilder<> B(EntryBB);
        const unsigned PtrBits = static_cast<unsigned>(Session.target().pointerWidth());
        const std::uint64_t LenMask = (std::uint64_t{1U} << (PtrBits - 1U)) - 1U;
        llvm::Value* MaskVal = llvm::ConstantInt::get(USizeTy, LenMask);

        llvm::Value* A = Fn->getArg(0U);
        llvm::Value* BP = Fn->getArg(1U);
        llvm::Value* DataA = B.CreateLoad(PtrTy, B.CreateStructGEP(StrTy, A, 0U));
        llvm::Value* LenA = B.CreateAnd(B.CreateLoad(USizeTy, B.CreateStructGEP(StrTy, A, 1U)), MaskVal);
        llvm::Value* DataB = B.CreateLoad(PtrTy, B.CreateStructGEP(StrTy, BP, 0U));
        llvm::Value* LenB = B.CreateAnd(B.CreateLoad(USizeTy, B.CreateStructGEP(StrTy, BP, 1U)), MaskVal);
        B.CreateCondBr(B.CreateICmpEQ(LenA, LenB), LoopCondBB, RetFalseBB);

        B.SetInsertPoint(LoopCondBB);
        auto* IdxPhi = B.CreatePHI(USizeTy, 2U, "idx");
        IdxPhi->addIncoming(llvm::ConstantInt::get(USizeTy, 0U), EntryBB);
        B.CreateCondBr(B.CreateICmpULT(IdxPhi, LenA), LoopBodyBB, RetTrueBB);

        B.SetInsertPoint(LoopBodyBB);
        llvm::Value* ByteA = B.CreateLoad(I8Ty, B.CreateInBoundsGEP(I8Ty, DataA, IdxPhi));
        llvm::Value* ByteB = B.CreateLoad(I8Ty, B.CreateInBoundsGEP(I8Ty, DataB, IdxPhi));
        llvm::Value* NextIdx = B.CreateAdd(IdxPhi, llvm::ConstantInt::get(USizeTy, 1U));
        IdxPhi->addIncoming(NextIdx, LoopBodyBB);
        B.CreateCondBr(B.CreateICmpEQ(ByteA, ByteB), LoopCondBB, RetFalseBB);

        B.SetInsertPoint(RetTrueBB);
        B.CreateRet(llvm::ConstantInt::getTrue(Ctx));
        B.SetInsertPoint(RetFalseBB);
        B.CreateRet(llvm::ConstantInt::getFalse(Ctx));
        return Fn;
    }

    llvm::Function* FunctionEmitter::getOrEmitRttiFindFieldHelper()
    {
        constexpr llvm::StringRef HelperName = "__ink_rtti_find_field";
        if (auto* Existing = LlvmMod.getFunction(HelperName))
        {
            return Existing;
        }
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* MetaTy = Globals.rttiTypeMetadataType();
        auto* FieldMetaTy = Globals.rttiFieldMetadataType();
        auto* StrEqFn = getOrEmitRttiStrEqHelper();

        // Returns ptr to matching RuntimeFieldMetadata (reverse scan len-1..0), or null.
        auto* FnTy = llvm::FunctionType::get(PtrTy, {PtrTy, PtrTy}, false);
        auto* Fn = llvm::Function::Create(FnTy, llvm::GlobalValue::InternalLinkage, HelperName, &LlvmMod);
        Fn->addFnAttr(llvm::Attribute::NoUnwind);

        auto* EntryBB = llvm::BasicBlock::Create(Ctx, "entry", Fn);
        auto* LoopCondBB = llvm::BasicBlock::Create(Ctx, "loop.cond", Fn);
        auto* LoopBodyBB = llvm::BasicBlock::Create(Ctx, "loop.body", Fn);
        auto* FoundBB = llvm::BasicBlock::Create(Ctx, "found", Fn);
        auto* NotFoundBB = llvm::BasicBlock::Create(Ctx, "notfound", Fn);

        llvm::IRBuilder<> B(EntryBB);
        llvm::Value* RttiPtr = Fn->getArg(0U);
        llvm::Value* NamePtr = Fn->getArg(1U);
        llvm::Value* FieldsPtr = B.CreateLoad(PtrTy, B.CreateStructGEP(MetaTy, RttiPtr, 9U));
        llvm::Value* FieldsLen = B.CreateLoad(USizeTy, B.CreateStructGEP(MetaTy, RttiPtr, 10U));
        B.CreateBr(LoopCondBB);

        B.SetInsertPoint(LoopCondBB);
        auto* RemPhi = B.CreatePHI(USizeTy, 2U, "rem");
        RemPhi->addIncoming(FieldsLen, EntryBB);
        B.CreateCondBr(B.CreateICmpNE(RemPhi, llvm::ConstantInt::get(USizeTy, 0U)), LoopBodyBB, NotFoundBB);

        B.SetInsertPoint(LoopBodyBB);
        llvm::Value* Idx = B.CreateSub(RemPhi, llvm::ConstantInt::get(USizeTy, 1U));
        RemPhi->addIncoming(Idx, LoopBodyBB);
        llvm::Value* HandleSlotPtr = B.CreateInBoundsGEP(PtrTy, FieldsPtr, Idx);
        llvm::Value* FieldMetaPtr = B.CreateLoad(PtrTy, HandleSlotPtr);
        llvm::Value* FieldNamePtr = B.CreateStructGEP(FieldMetaTy, FieldMetaPtr, 0U);
        llvm::Value* Match = B.CreateCall(StrEqFn, {FieldNamePtr, NamePtr});
        B.CreateCondBr(Match, FoundBB, LoopCondBB);

        B.SetInsertPoint(FoundBB);
        B.CreateRet(FieldMetaPtr);
        B.SetInsertPoint(NotFoundBB);
        B.CreateRet(llvm::ConstantPointerNull::get(PtrTy));
        return Fn;
    }

    llvm::Function* FunctionEmitter::getOrEmitRttiFindMethodHelper()
    {
        constexpr llvm::StringRef HelperName = "__ink_rtti_find_method";
        if (auto* Existing = LlvmMod.getFunction(HelperName))
        {
            return Existing;
        }
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* MetaTy = Globals.rttiTypeMetadataType();
        auto* MethodMetaTy = Globals.rttiMethodMetadataType();
        auto* StrEqFn = getOrEmitRttiStrEqHelper();
        auto* KeyEqFn = getOrEmitRttiKeyEqHelper();

        // Args: (rttiPtr, nameStrPtr, optIfaceKeySlicePtr [null for unqualified]) -> matching RuntimeMethodMetadata* or null.
        auto* FnTy = llvm::FunctionType::get(PtrTy, {PtrTy, PtrTy, PtrTy}, false);
        auto* Fn = llvm::Function::Create(FnTy, llvm::GlobalValue::InternalLinkage, HelperName, &LlvmMod);
        Fn->addFnAttr(llvm::Attribute::NoUnwind);

        auto* EntryBB = llvm::BasicBlock::Create(Ctx, "entry", Fn);
        auto* LoopCondBB = llvm::BasicBlock::Create(Ctx, "loop.cond", Fn);
        auto* LoopBodyBB = llvm::BasicBlock::Create(Ctx, "loop.body", Fn);
        auto* CheckIfaceBB = llvm::BasicBlock::Create(Ctx, "check.iface", Fn);
        auto* StepBB = llvm::BasicBlock::Create(Ctx, "step", Fn);
        auto* FoundBB = llvm::BasicBlock::Create(Ctx, "found", Fn);
        auto* NotFoundBB = llvm::BasicBlock::Create(Ctx, "notfound", Fn);

        llvm::IRBuilder<> B(EntryBB);
        llvm::Value* RttiPtr = Fn->getArg(0U);
        llvm::Value* NamePtr = Fn->getArg(1U);
        llvm::Value* FilterIfaceKey = Fn->getArg(2U);
        llvm::Value* HasFilter = B.CreateICmpNE(FilterIfaceKey, llvm::ConstantPointerNull::get(PtrTy));
        llvm::Value* MethodsPtr = B.CreateLoad(PtrTy, B.CreateStructGEP(MetaTy, RttiPtr, 11U));
        llvm::Value* MethodsLen = B.CreateLoad(USizeTy, B.CreateStructGEP(MetaTy, RttiPtr, 12U));
        B.CreateBr(LoopCondBB);

        B.SetInsertPoint(LoopCondBB);
        auto* IdxPhi = B.CreatePHI(USizeTy, 2U, "idx");
        IdxPhi->addIncoming(llvm::ConstantInt::get(USizeTy, 0U), EntryBB);
        B.CreateCondBr(B.CreateICmpULT(IdxPhi, MethodsLen), LoopBodyBB, NotFoundBB);

        B.SetInsertPoint(LoopBodyBB);
        llvm::Value* HandleSlotPtr = B.CreateInBoundsGEP(PtrTy, MethodsPtr, IdxPhi);
        llvm::Value* MethodMetaPtr = B.CreateLoad(PtrTy, HandleSlotPtr);
        llvm::Value* MethodNamePtr = B.CreateStructGEP(MethodMetaTy, MethodMetaPtr, 1U);
        llvm::Value* NameOk = B.CreateCall(StrEqFn, {MethodNamePtr, NamePtr});
        B.CreateCondBr(NameOk, CheckIfaceBB, StepBB);

        B.SetInsertPoint(CheckIfaceBB);
        auto* IfaceTestBB = llvm::BasicBlock::Create(Ctx, "iface.test", Fn);
        B.CreateCondBr(HasFilter, IfaceTestBB, FoundBB);

        B.SetInsertPoint(IfaceTestBB);
        llvm::Value* SrcIfaceKeyPtr = B.CreateStructGEP(MethodMetaTy, MethodMetaPtr, 8U);
        llvm::Value* IfaceOk = B.CreateCall(KeyEqFn, {SrcIfaceKeyPtr, FilterIfaceKey});
        B.CreateCondBr(IfaceOk, FoundBB, StepBB);

        B.SetInsertPoint(StepBB);
        llvm::Value* NextIdx = B.CreateAdd(IdxPhi, llvm::ConstantInt::get(USizeTy, 1U));
        IdxPhi->addIncoming(NextIdx, StepBB);
        B.CreateBr(LoopCondBB);

        B.SetInsertPoint(FoundBB);
        B.CreateRet(MethodMetaPtr);
        B.SetInsertPoint(NotFoundBB);
        B.CreateRet(llvm::ConstantPointerNull::get(PtrTy));
        return Fn;
    }

    llvm::Function* FunctionEmitter::getOrEmitRttiFindTagHelper()
    {
        constexpr llvm::StringRef HelperName = "__ink_rtti_find_tag";
        if (auto* Existing = LlvmMod.getFunction(HelperName))
        {
            return Existing;
        }
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* TagMetaTy = Globals.rttiTagMetadataType();
        auto* KeyEqFn = getOrEmitRttiKeyEqHelper();

        // Args: (tagsHandleArrayPtr, tagsLen, expectedRecordKeySlicePtr) -> rawDataPtr or null.
        auto* FnTy = llvm::FunctionType::get(PtrTy, {PtrTy, USizeTy, PtrTy}, false);
        auto* Fn = llvm::Function::Create(FnTy, llvm::GlobalValue::InternalLinkage, HelperName, &LlvmMod);
        Fn->addFnAttr(llvm::Attribute::NoUnwind);

        auto* EntryBB = llvm::BasicBlock::Create(Ctx, "entry", Fn);
        auto* LoopCondBB = llvm::BasicBlock::Create(Ctx, "loop.cond", Fn);
        auto* LoopBodyBB = llvm::BasicBlock::Create(Ctx, "loop.body", Fn);
        auto* FoundBB = llvm::BasicBlock::Create(Ctx, "found", Fn);
        auto* NotFoundBB = llvm::BasicBlock::Create(Ctx, "notfound", Fn);

        llvm::IRBuilder<> B(EntryBB);
        llvm::Value* TagsPtr = Fn->getArg(0U);
        llvm::Value* TagsLen = Fn->getArg(1U);
        llvm::Value* TargetKey = Fn->getArg(2U);
        B.CreateBr(LoopCondBB);

        B.SetInsertPoint(LoopCondBB);
        auto* IdxPhi = B.CreatePHI(USizeTy, 2U, "idx");
        IdxPhi->addIncoming(llvm::ConstantInt::get(USizeTy, 0U), EntryBB);
        B.CreateCondBr(B.CreateICmpULT(IdxPhi, TagsLen), LoopBodyBB, NotFoundBB);

        B.SetInsertPoint(LoopBodyBB);
        llvm::Value* TagMetaPtr = B.CreateLoad(PtrTy, B.CreateInBoundsGEP(PtrTy, TagsPtr, IdxPhi));
        llvm::Value* RecKeyPtr = B.CreateStructGEP(TagMetaTy, TagMetaPtr, 5U);
        llvm::Value* NextIdx = B.CreateAdd(IdxPhi, llvm::ConstantInt::get(USizeTy, 1U));
        IdxPhi->addIncoming(NextIdx, LoopBodyBB);
        llvm::Value* Match = B.CreateCall(KeyEqFn, {RecKeyPtr, TargetKey});
        B.CreateCondBr(Match, FoundBB, LoopCondBB);

        B.SetInsertPoint(FoundBB);
        llvm::Value* RawData = B.CreateLoad(PtrTy, B.CreateStructGEP(TagMetaTy, TagMetaPtr, 2U));
        B.CreateRet(RawData);

        B.SetInsertPoint(NotFoundBB);
        B.CreateRet(llvm::ConstantPointerNull::get(PtrTy));
        return Fn;
    }

    llvm::Function* FunctionEmitter::getOrEmitRttiHandleEqHelper()
    {
        constexpr llvm::StringRef HelperName = "__ink_rtti_handle_eq";
        if (auto* Existing = LlvmMod.getFunction(HelperName))
        {
            return Existing;
        }
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* I1Ty = llvm::Type::getInt1Ty(Ctx);
        auto* I8Ty = llvm::Type::getInt8Ty(Ctx);
        auto* KeyEqFn = getOrEmitRttiKeyEqHelper();
        auto* StrEqFn = getOrEmitRttiStrEqHelper();

        // Kind: 0=Type, 1=Field, 2=Method, 3=Variant, 4=Tag.
        auto* FnTy = llvm::FunctionType::get(I1Ty, {I8Ty, PtrTy, PtrTy}, false);
        auto* Fn = llvm::Function::Create(FnTy, llvm::GlobalValue::InternalLinkage, HelperName, &LlvmMod);
        Fn->addFnAttr(llvm::Attribute::NoUnwind);

        auto* EntryBB = llvm::BasicBlock::Create(Ctx, "entry", Fn);
        auto* DispatchBB = llvm::BasicBlock::Create(Ctx, "dispatch", Fn);
        auto* TypeBB = llvm::BasicBlock::Create(Ctx, "eq.type", Fn);
        auto* FieldBB = llvm::BasicBlock::Create(Ctx, "eq.field", Fn);
        auto* MethodBB = llvm::BasicBlock::Create(Ctx, "eq.method", Fn);
        auto* VariantBB = llvm::BasicBlock::Create(Ctx, "eq.variant", Fn);
        auto* TagBB = llvm::BasicBlock::Create(Ctx, "eq.tag", Fn);
        auto* RetTrueBB = llvm::BasicBlock::Create(Ctx, "ret.true", Fn);
        auto* RetFalseBB = llvm::BasicBlock::Create(Ctx, "ret.false", Fn);

        llvm::IRBuilder<> B(EntryBB);
        llvm::Value* Kind = Fn->getArg(0U);
        llvm::Value* A = Fn->getArg(1U);
        llvm::Value* BP = Fn->getArg(2U);
        auto* NullCheckBB = llvm::BasicBlock::Create(Ctx, "check.null", Fn);
        B.CreateCondBr(B.CreateICmpEQ(A, BP), RetTrueBB, NullCheckBB);

        B.SetInsertPoint(NullCheckBB);
        llvm::Value* EitherNull = B.CreateOr(B.CreateICmpEQ(A, llvm::ConstantPointerNull::get(PtrTy)), B.CreateICmpEQ(BP, llvm::ConstantPointerNull::get(PtrTy)));
        B.CreateCondBr(EitherNull, RetFalseBB, DispatchBB);

        B.SetInsertPoint(DispatchBB);
        auto* Sw = B.CreateSwitch(Kind, RetFalseBB, 5U);
        Sw->addCase(llvm::ConstantInt::get(I8Ty, 0U), TypeBB);
        Sw->addCase(llvm::ConstantInt::get(I8Ty, 1U), FieldBB);
        Sw->addCase(llvm::ConstantInt::get(I8Ty, 2U), MethodBB);
        Sw->addCase(llvm::ConstantInt::get(I8Ty, 3U), VariantBB);
        Sw->addCase(llvm::ConstantInt::get(I8Ty, 4U), TagBB);

        // 0: RuntimeTypeInfo -> selfTypeKey (field 18)
        B.SetInsertPoint(TypeBB);
        {
            auto* TMeta = Globals.rttiTypeMetadataType();
            B.CreateRet(B.CreateCall(KeyEqFn, {B.CreateStructGEP(TMeta, A, 18U), B.CreateStructGEP(TMeta, BP, 18U)}));
        }

        // 1: RuntimeFieldInfo -> queryHostKey (8) && ownerKey (9) && name (0)
        B.SetInsertPoint(FieldBB);
        {
            auto* FMeta = Globals.rttiFieldMetadataType();
            llvm::Value* HostOk = B.CreateCall(KeyEqFn, {B.CreateStructGEP(FMeta, A, 8U), B.CreateStructGEP(FMeta, BP, 8U)});
            llvm::Value* OwnerOk = B.CreateCall(KeyEqFn, {B.CreateStructGEP(FMeta, A, 9U), B.CreateStructGEP(FMeta, BP, 9U)});
            llvm::Value* NameOk = B.CreateCall(StrEqFn, {B.CreateStructGEP(FMeta, A, 0U), B.CreateStructGEP(FMeta, BP, 0U)});
            B.CreateRet(B.CreateAnd(B.CreateAnd(HostOk, OwnerOk), NameOk));
        }

        // 2: RuntimeMethodInfo -> queryHostKey (6) && declIdentityKey (7)
        B.SetInsertPoint(MethodBB);
        {
            auto* MMeta = Globals.rttiMethodMetadataType();
            llvm::Value* HostOk = B.CreateCall(KeyEqFn, {B.CreateStructGEP(MMeta, A, 6U), B.CreateStructGEP(MMeta, BP, 6U)});
            llvm::Value* DeclOk = B.CreateCall(KeyEqFn, {B.CreateStructGEP(MMeta, A, 7U), B.CreateStructGEP(MMeta, BP, 7U)});
            B.CreateRet(B.CreateAnd(HostOk, DeclOk));
        }

        // 3: RuntimeVariantInfo -> enumKey (6) && isSigned (1) && (signedVal/unsignedVal)
        B.SetInsertPoint(VariantBB);
        {
            auto* VMeta = Globals.rttiVariantMetadataType();
            llvm::Value* EnumOk = B.CreateCall(KeyEqFn, {B.CreateStructGEP(VMeta, A, 6U), B.CreateStructGEP(VMeta, BP, 6U)});
            llvm::Value* SignA = B.CreateLoad(I8Ty, B.CreateStructGEP(VMeta, A, 1U));
            llvm::Value* SignB = B.CreateLoad(I8Ty, B.CreateStructGEP(VMeta, BP, 1U));
            llvm::Value* ValA = B.CreateLoad(llvm::Type::getInt64Ty(Ctx), B.CreateStructGEP(VMeta, A, 3U));
            llvm::Value* ValB = B.CreateLoad(llvm::Type::getInt64Ty(Ctx), B.CreateStructGEP(VMeta, BP, 3U));
            B.CreateRet(B.CreateAnd(B.CreateAnd(EnumOk, B.CreateICmpEQ(SignA, SignB)), B.CreateICmpEQ(ValA, ValB)));
        }

        // 4: RuntimeTagInfo -> targetKind (4) && targetKey (3) && recordTypeKey (5) && typeOccurrence (6)
        B.SetInsertPoint(TagBB);
        {
            auto* TagMeta = Globals.rttiTagMetadataType();
            llvm::Value* KindOk = B.CreateICmpEQ(B.CreateLoad(I8Ty, B.CreateStructGEP(TagMeta, A, 4U)), B.CreateLoad(I8Ty, B.CreateStructGEP(TagMeta, BP, 4U)));
            llvm::Value* OccOk = B.CreateICmpEQ(B.CreateLoad(llvm::Type::getInt32Ty(Ctx), B.CreateStructGEP(TagMeta, A, 6U)), B.CreateLoad(llvm::Type::getInt32Ty(Ctx), B.CreateStructGEP(TagMeta, BP, 6U)));
            llvm::Value* TargetOk = B.CreateCall(KeyEqFn, {B.CreateStructGEP(TagMeta, A, 3U), B.CreateStructGEP(TagMeta, BP, 3U)});
            llvm::Value* RecOk = B.CreateCall(KeyEqFn, {B.CreateStructGEP(TagMeta, A, 5U), B.CreateStructGEP(TagMeta, BP, 5U)});
            B.CreateRet(B.CreateAnd(B.CreateAnd(KindOk, OccOk), B.CreateAnd(TargetOk, RecOk)));
        }

        B.SetInsertPoint(RetTrueBB);
        B.CreateRet(llvm::ConstantInt::getTrue(Ctx));
        B.SetInsertPoint(RetFalseBB);
        B.CreateRet(llvm::ConstantInt::getFalse(Ctx));
        return Fn;
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitComptimeTypeQuery(const hir::HirComptimeTypeQueryExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        if (Expr.QueryKind == hir::ComptimeTypeQueryKind::RuntimeTypeInfo)
        {
            INK_RETURN_IF(!Expr.TypeExpr || Expr.TypeExpr->kind() != hir::HirExprKind::ConstVal, failExpression(Expr, "runtimeTypeInfo requires constant type operand"));
            const auto& CV = Session.constValPool().get(static_cast<const hir::HirConstValExpr*>(Expr.TypeExpr)->Value);
            INK_RETURN_IF(CV.Kind != sema::ComptimeValueKind::MetaType, failExpression(Expr, "runtimeTypeInfo requires meta type value"));
            auto* RttiGV = Globals.getOrEmitRuntimeTypeMetadata(CV.metaTypeValue());
            INK_RETURN_IF(!RttiGV, failExpression(Expr, "missing runtime reflection metadata for target type"));
            auto* HandleTy = llvm::cast<llvm::StructType>(Abi.lowerStorageType(Expr.type()));
            llvm::Value* Handle = llvm::PoisonValue::get(HandleTy);
            return Builder.CreateInsertValue(Handle, RttiGV, 0U, "rtti.handle");
        }
        return failExpression(Expr, "compile-time type query cannot be lowered to runtime code");
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitDynamicReflectQuery(const hir::HirDynamicReflectQueryExpr& Expr, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Expr.Operand, failExpression(Expr, "missing dynamic reflection operand"));
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        const auto& OpType = Session.typeTable().get(Expr.Operand->type());

        llvm::Value* VTableHeaderPtr = nullptr;
        if (hir::hasTypeFlag(OpType.Flags, hir::TypeFlags::IsClass))
        {
            const ResultAddress ObjAddr = emitAggregateSource(Expr.Operand, Builder);
            INK_RETURN_IF(!ObjAddr.Address, ExpressionStatus::Failed);
            VTableHeaderPtr = Builder.CreateAlignedLoad(PtrTy, ObjAddr.Address, llvm::Align(Session.target().pointerAlignment()), "dyn.vptr");
        }
        else if (hir::hasTypeFlag(OpType.Flags, hir::TypeFlags::IsInterface))
        {
            const ResultAddress PlaceAddr = emitPlaceAddr(Expr.Operand, Builder);
            INK_RETURN_IF(!PlaceAddr.Address || !PlaceAddr.InterfaceTable, ExpressionStatus::Failed);
            VTableHeaderPtr = emitEffectiveInterfaceTable(PlaceAddr.Address, PlaceAddr.InterfaceTable, Expr.Operand->type(), Builder);
        }
        else if (OpType.Kind == hir::SemTypeKind::Pointer || OpType.Kind == hir::SemTypeKind::Reference)
        {
            const auto& Inner = Session.typeTable().get(OpType.ElementType);
            if (hir::hasTypeFlag(Inner.Flags, hir::TypeFlags::IsInterface))
            {
                llvm::Value* Fat = emitRvalue(Expr.Operand, Builder);
                INK_RETURN_IF(!Fat, ExpressionStatus::Failed);
                llvm::Value* DataPtr = Builder.CreateExtractValue(Fat, 0U, "dyn.idata");
                llvm::Value* StaticIT = Builder.CreateExtractValue(Fat, 1U, "dyn.itable");
                VTableHeaderPtr = emitEffectiveInterfaceTable(DataPtr, StaticIT, OpType.ElementType, Builder);
            }
            else if (hir::hasTypeFlag(Inner.Flags, hir::TypeFlags::IsClass))
            {
                llvm::Value* ObjPtr = emitRvalue(Expr.Operand, Builder);
                INK_RETURN_IF(!ObjPtr, ExpressionStatus::Failed);
                VTableHeaderPtr = Builder.CreateAlignedLoad(PtrTy, ObjPtr, llvm::Align(Session.target().pointerAlignment()), "dyn.vptr");
            }
        }
        INK_RETURN_IF(!VTableHeaderPtr, failExpression(Expr, "invalid polymorphic operand for dynamic reflection query"));

        auto* HeaderTy = Globals.vtableHeaderType();
        if (Expr.QueryKind == hir::DynamicReflectQueryKind::SizeOf)
        {
            return Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(HeaderTy, VTableHeaderPtr, 3U), "dyn.size");
        }
        if (Expr.QueryKind == hir::DynamicReflectQueryKind::AlignOf)
        {
            return Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(HeaderTy, VTableHeaderPtr, 4U), "dyn.align");
        }
        // DynamicReflectQueryKind::TypeOf -> optional[RuntimeTypeInfo]
        llvm::Value* RttiPtr = Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(HeaderTy, VTableHeaderPtr, 1U), "dyn.rtti");
        return buildOptionalHandleResult(Abi, Expr.type(), RttiPtr, Builder, Session);
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitRuntimeReflectOp(const hir::HirCallExpr& Expr, const hir::HirIntrinsicCallTarget& Target, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* I8Ty = llvm::Type::getInt8Ty(Ctx);
        auto* StrTy = Abi.lowerStorageType(Session.typeTable().builtinString());
        const auto Op = static_cast<hir::HirRuntimeReflectOpKind>(Target.SubOp);

        const auto StoreIfDest = [&](llvm::Value* Result) -> ExpressionResult
        {
            INK_RETURN_IF(!Result, ExpressionStatus::Failed);
            if (Dest.Address)
            {
                Dest = selectResultAddress(Dest, Builder);
                Builder.CreateAlignedStore(Result, Dest.Address, Dest.GuaranteedAlign);
            }
            return Result;
        };

        const auto ExtractHandleMetaPtr = [&](const hir::HirExpr* ArgExpr) -> llvm::Value*
        {
            INK_RETURN_IF(!ArgExpr, nullptr);
            const auto& ArgTy = Session.typeTable().get(ArgExpr->type());
            if (ArgTy.Kind == hir::SemTypeKind::Reference)
            {
                llvm::Value* RefPtr = emitRvalue(ArgExpr, Builder);
                INK_RETURN_IF(!RefPtr, nullptr);
                return Builder.CreateAlignedLoad(PtrTy, RefPtr, llvm::Align(Session.target().pointerAlignment()), "rtti.meta.ptr");
            }
            llvm::Value* Val = emitRvalue(ArgExpr, Builder);
            INK_RETURN_IF(!Val, nullptr);
            return Val->getType()->isStructTy() ? Builder.CreateExtractValue(Val, 0U, "rtti.meta.ptr") : Val;
        };

        const auto MakeSlice = [&](llvm::Value* DataPtr, llvm::Value* LenVal) -> llvm::Value*
        {
            auto* SliceTy = Abi.lowerStorageType(Expr.type());
            llvm::Value* Res = llvm::PoisonValue::get(SliceTy);
            Res = Builder.CreateInsertValue(Res, DataPtr, 0U);
            return Builder.CreateInsertValue(Res, LenVal, 1U);
        };

        const auto EmitTargetKeyGlobal = [&](hir::TypeId TargetType) -> llvm::GlobalVariable*
        {
            sema::TypeKeyEncoder Encoder(Session);
            const auto Enc = Encoder.encodeAndCacheType(TargetType);
            return Globals.getOrEmitKeySliceGlobal(Enc.Hash64, Enc.Bytes);
        };

        if (Op == hir::HirRuntimeReflectOpKind::HandleEqual)
        {
            INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "handle equality requires two operands"));
            llvm::Value* A = ExtractHandleMetaPtr(Expr.OrderedEvalArgs[0]);
            llvm::Value* BP = ExtractHandleMetaPtr(Expr.OrderedEvalArgs[1]);
            INK_RETURN_IF(!A || !BP, ExpressionStatus::Failed);
            std::uint8_t KindIdx = 0U;
            if (const auto WK = Session.wellKnownItems().identify(Session.typeTable().get(Target.TargetType).NominalDef))
            {
                if (*WK == sema::WellKnownItemKind::RuntimeFieldInfoStruct)
                {
                    KindIdx = 1U;
                }
                else if (*WK == sema::WellKnownItemKind::RuntimeMethodInfoStruct)
                {
                    KindIdx = 2U;
                }
                else if (*WK == sema::WellKnownItemKind::RuntimeVariantInfoStruct)
                {
                    KindIdx = 3U;
                }
                else if (*WK == sema::WellKnownItemKind::RuntimeTagInfoStruct)
                {
                    KindIdx = 4U;
                }
            }
            llvm::Value* EqI1 = Builder.CreateCall(getOrEmitRttiHandleEqHelper(), {llvm::ConstantInt::get(I8Ty, KindIdx), A, BP});
            return StoreIfDest(convertI1ToStorageBool(EqI1, Builder));
        }

        INK_RETURN_IF(Expr.OrderedEvalArgs.empty(), failExpression(Expr, "runtime reflection method missing receiver"));
        llvm::Value* SelfMeta = ExtractHandleMetaPtr(Expr.OrderedEvalArgs[0]);
        INK_RETURN_IF(!SelfMeta, ExpressionStatus::Failed);

        auto* TypeMetaTy = Globals.rttiTypeMetadataType();
        auto* FieldMetaTy = Globals.rttiFieldMetadataType();
        auto* MethodMetaTy = Globals.rttiMethodMetadataType();
        auto* VariantMetaTy = Globals.rttiVariantMetadataType();
        auto* TagMetaTy = Globals.rttiTagMetadataType();

        using enum hir::HirRuntimeReflectOpKind;
        switch (Op)
        {
        case TypeInfoName:
            return StoreIfDest(Builder.CreateLoad(StrTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 0U)));
        case TypeInfoKind:
            {
                auto* ResTy = Abi.lowerStorageType(Expr.type());
                llvm::Value* Raw = Builder.CreateLoad(llvm::Type::getInt32Ty(Ctx), Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 1U));
                return StoreIfDest(Builder.CreateIntCast(Raw, ResTy, false));
            }
        case TypeInfoSize:
            return StoreIfDest(Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 2U)));
        case TypeInfoAlign:
            return StoreIfDest(Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 3U)));
        case TypeInfoBaseType:
            return StoreIfDest(buildOptionalHandleResult(Abi, Expr.type(), Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 4U)), Builder, Session));
        case TypeInfoDirectInterfaces:
            return StoreIfDest(MakeSlice(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 5U)), Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 6U))));
        case TypeInfoAllInterfaces:
            return StoreIfDest(MakeSlice(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 7U)), Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 8U))));
        case TypeInfoFields:
            return StoreIfDest(MakeSlice(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 9U)), Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 10U))));
        case TypeInfoMethods:
            return StoreIfDest(MakeSlice(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 11U)), Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 12U))));
        case TypeInfoTagStorageIsSigned:
            return StoreIfDest(buildOptionalBoolResult(Abi, Expr.type(), Builder.CreateLoad(I8Ty, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 13U)), Builder, Session));
        case TypeInfoVariants:
            return StoreIfDest(MakeSlice(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 14U)), Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 15U))));
        case TypeInfoTags:
            return StoreIfDest(MakeSlice(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 16U)), Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 17U))));
        case TypeInfoFindField:
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "findField expects name argument"));
                llvm::Value* NamePtr = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!NamePtr, ExpressionStatus::Failed);
                llvm::Value* Found = Builder.CreateCall(getOrEmitRttiFindFieldHelper(), {SelfMeta, NamePtr});
                return StoreIfDest(buildOptionalHandleResult(Abi, Expr.type(), Found, Builder, Session));
            }
        case TypeInfoFindMethod:
        case TypeInfoFindMethodInInterface:
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "findMethod expects name argument"));
                llvm::Value* NamePtr = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!NamePtr, ExpressionStatus::Failed);
                llvm::Value* FilterKey = Op == TypeInfoFindMethodInInterface ? static_cast<llvm::Value*>(EmitTargetKeyGlobal(Target.TargetType)) : llvm::ConstantPointerNull::get(PtrTy);
                llvm::Value* Found = Builder.CreateCall(getOrEmitRttiFindMethodHelper(), {SelfMeta, NamePtr, FilterKey});
                return StoreIfDest(buildOptionalHandleResult(Abi, Expr.type(), Found, Builder, Session));
            }
        case TypeInfoFindTag:
            {
                llvm::Value* TagsPtr = Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 16U));
                llvm::Value* TagsLen = Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(TypeMetaTy, SelfMeta, 17U));
                return StoreIfDest(Builder.CreateCall(getOrEmitRttiFindTagHelper(), {TagsPtr, TagsLen, EmitTargetKeyGlobal(Target.TargetType)}));
            }

        case FieldName:
            return StoreIfDest(Builder.CreateLoad(StrTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 0U)));
        case FieldOffset:
            return StoreIfDest(Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 1U)));
        case FieldSize:
            return StoreIfDest(Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 2U)));
        case FieldAlign:
            return StoreIfDest(Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 3U)));
        case FieldType:
            return StoreIfDest(buildOptionalHandleResult(Abi, Expr.type(), Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 4U)), Builder, Session));
        case FieldIsPublic:
        case FieldIsConst:
        case FieldIsMutable:
        case FieldIsPacked:
        case FieldIsRef:
            {
                const unsigned Bit = Op == FieldIsPublic ? 0U : Op == FieldIsConst ? 1U
                                                            : Op == FieldIsMutable ? 2U
                                                            : Op == FieldIsPacked  ? 3U
                                                                                   : 4U;
                llvm::Value* Flags = Builder.CreateLoad(I8Ty, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 5U));
                llvm::Value* Masked = Builder.CreateICmpNE(Builder.CreateAnd(Flags, llvm::ConstantInt::get(I8Ty, 1ULL << Bit)), llvm::ConstantInt::get(I8Ty, 0U));
                return StoreIfDest(convertI1ToStorageBool(Masked, Builder));
            }
        case FieldTags:
            return StoreIfDest(MakeSlice(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 6U)), Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 7U))));
        case FieldFindTag:
            {
                llvm::Value* TagsPtr = Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 6U));
                llvm::Value* TagsLen = Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 7U));
                return StoreIfDest(Builder.CreateCall(getOrEmitRttiFindTagHelper(), {TagsPtr, TagsLen, EmitTargetKeyGlobal(Target.TargetType)}));
            }
        case FieldRawPtrConst:
        case FieldRawPtrMut:
            {
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "rawPtr expects obj argument"));
                llvm::Value* ObjPtr = emitRvalue(Expr.OrderedEvalArgs[1], Builder);
                INK_RETURN_IF(!ObjPtr, ExpressionStatus::Failed);
                llvm::Value* Offset = Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 1U));
                llvm::Value* Addr = Builder.CreateInBoundsGEP(I8Ty, ObjPtr, Offset, "rfield.raw");
                if (Op == FieldRawPtrMut)
                {
                    llvm::Value* Flags = Builder.CreateLoad(I8Ty, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 5U));
                    llvm::Value* IsConst = Builder.CreateICmpNE(Builder.CreateAnd(Flags, llvm::ConstantInt::get(I8Ty, 1U << 1U)), llvm::ConstantInt::get(I8Ty, 0U));
                    Addr = Builder.CreateSelect(IsConst, llvm::ConstantPointerNull::get(PtrTy), Addr);
                }
                return StoreIfDest(Addr);
            }
        case FieldGetPtr:
        case FieldGetMutPtr:
            {
                // Per arch-sema-reflect-field-access: ALWAYS evaluate receiver & obj argument first (preserving side effects/divergence!).
                INK_RETURN_IF(Expr.OrderedEvalArgs.size() != 2U, failExpression(Expr, "getPtr expects obj argument"));
                const auto ObjRes = emitExpression(Expr.OrderedEvalArgs[1], Builder);
                if (ObjRes.Status == ExpressionStatus::Terminated)
                {
                    return ExpressionStatus::Terminated;
                }
                INK_RETURN_IF(!ObjRes.Value, ExpressionStatus::Failed);
                llvm::Value* ObjPtr = ObjRes.Value;
                auto* RetStorageTy = Abi.lowerStorageType(Expr.type());
                INK_RETURN_IF(!RetStorageTy, failExpression(Expr, "cannot lower field pointer return type"));

                const auto& TargetInfo = Session.typeTable().get(Target.TargetType);
                if (hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi))
                {
                    // Non-by-value field targets (interface fat ptr / opaque FFI) always return canonical null without querying alignment.
                    return StoreIfDest(llvm::Constant::getNullValue(RetStorageTy));
                }
                const auto* TargetLayout = Session.findComputedLayout(Target.TargetType);
                const std::uint64_t ReqAlign = (TargetLayout && TargetLayout->ByteAlign > 0U) ? TargetLayout->ByteAlign : 1U;

                llvm::Value* Flags = Builder.CreateLoad(I8Ty, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 5U));
                llvm::Value* NotRef = Builder.CreateICmpEQ(Builder.CreateAnd(Flags, llvm::ConstantInt::get(I8Ty, 1U << 4U)), llvm::ConstantInt::get(I8Ty, 0U));
                llvm::Value* AccessOk = NotRef;
                if (Op == FieldGetMutPtr)
                {
                    llvm::Value* NotConst = Builder.CreateICmpEQ(Builder.CreateAnd(Flags, llvm::ConstantInt::get(I8Ty, 1U << 1U)), llvm::ConstantInt::get(I8Ty, 0U));
                    AccessOk = Builder.CreateAnd(AccessOk, NotConst);
                }
                llvm::Value* EffAlign = Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 3U));
                llvm::Value* AlignOk = Builder.CreateICmpUGE(EffAlign, llvm::ConstantInt::get(USizeTy, ReqAlign));
                llvm::Value* FieldTypeKeyPtr = Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 10U);
                llvm::Value* TypeOk = Builder.CreateCall(getOrEmitRttiKeyEqHelper(), {FieldTypeKeyPtr, EmitTargetKeyGlobal(Target.TargetType)});
                llvm::Value* AllOk = Builder.CreateAnd(Builder.CreateAnd(AccessOk, AlignOk), TypeOk);

                llvm::Value* Offset = Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(FieldMetaTy, SelfMeta, 1U));
                llvm::Value* Addr = Builder.CreateInBoundsGEP(I8Ty, ObjPtr, Offset, "rfield.ptr");
                return StoreIfDest(Builder.CreateSelect(AllOk, Addr, llvm::Constant::getNullValue(RetStorageTy)));
            }

        case MethodSourceInterface:
            return StoreIfDest(buildOptionalHandleResult(Abi, Expr.type(), Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(MethodMetaTy, SelfMeta, 0U)), Builder, Session));
        case MethodName:
            return StoreIfDest(Builder.CreateLoad(StrTy, Builder.CreateStructGEP(MethodMetaTy, SelfMeta, 1U)));
        case MethodIsPublic:
        case MethodIsStatic:
        case MethodIsVirtual:
            {
                const unsigned Bit = Op == MethodIsPublic ? 0U : Op == MethodIsStatic ? 1U
                                                                                      : 2U;
                llvm::Value* Flags = Builder.CreateLoad(I8Ty, Builder.CreateStructGEP(MethodMetaTy, SelfMeta, 2U));
                llvm::Value* Masked = Builder.CreateICmpNE(Builder.CreateAnd(Flags, llvm::ConstantInt::get(I8Ty, 1ULL << Bit)), llvm::ConstantInt::get(I8Ty, 0U));
                return StoreIfDest(convertI1ToStorageBool(Masked, Builder));
            }
        case MethodParamCount:
            return StoreIfDest(Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(MethodMetaTy, SelfMeta, 3U)));
        case MethodTags:
            return StoreIfDest(MakeSlice(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(MethodMetaTy, SelfMeta, 4U)), Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(MethodMetaTy, SelfMeta, 5U))));
        case MethodFindTag:
            {
                llvm::Value* TagsPtr = Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(MethodMetaTy, SelfMeta, 4U));
                llvm::Value* TagsLen = Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(MethodMetaTy, SelfMeta, 5U));
                return StoreIfDest(Builder.CreateCall(getOrEmitRttiFindTagHelper(), {TagsPtr, TagsLen, EmitTargetKeyGlobal(Target.TargetType)}));
            }

        case VariantName:
            return StoreIfDest(Builder.CreateLoad(StrTy, Builder.CreateStructGEP(VariantMetaTy, SelfMeta, 0U)));
        case VariantIsSigned:
            {
                llvm::Value* SignedByte = Builder.CreateLoad(I8Ty, Builder.CreateStructGEP(VariantMetaTy, SelfMeta, 1U));
                return StoreIfDest(convertI1ToStorageBool(Builder.CreateICmpNE(SignedByte, llvm::ConstantInt::get(I8Ty, 0U)), Builder));
            }
        case VariantSignedVal:
            return StoreIfDest(Builder.CreateLoad(llvm::Type::getInt64Ty(Ctx), Builder.CreateStructGEP(VariantMetaTy, SelfMeta, 2U)));
        case VariantUnsignedVal:
            return StoreIfDest(Builder.CreateLoad(llvm::Type::getInt64Ty(Ctx), Builder.CreateStructGEP(VariantMetaTy, SelfMeta, 3U)));
        case VariantTags:
            return StoreIfDest(MakeSlice(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(VariantMetaTy, SelfMeta, 4U)), Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(VariantMetaTy, SelfMeta, 5U))));
        case VariantFindTag:
            {
                llvm::Value* TagsPtr = Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(VariantMetaTy, SelfMeta, 4U));
                llvm::Value* TagsLen = Builder.CreateLoad(USizeTy, Builder.CreateStructGEP(VariantMetaTy, SelfMeta, 5U));
                return StoreIfDest(Builder.CreateCall(getOrEmitRttiFindTagHelper(), {TagsPtr, TagsLen, EmitTargetKeyGlobal(Target.TargetType)}));
            }

        case TagName:
            return StoreIfDest(Builder.CreateLoad(StrTy, Builder.CreateStructGEP(TagMetaTy, SelfMeta, 0U)));
        case TagType:
            return StoreIfDest(buildOptionalHandleResult(Abi, Expr.type(), Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TagMetaTy, SelfMeta, 1U)), Builder, Session));
        case TagRawData:
            return StoreIfDest(Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TagMetaTy, SelfMeta, 2U)));
        case TagAsPtr:
            {
                llvm::Value* RecKeyPtr = Builder.CreateStructGEP(TagMetaTy, SelfMeta, 5U);
                llvm::Value* Match = Builder.CreateCall(getOrEmitRttiKeyEqHelper(), {RecKeyPtr, EmitTargetKeyGlobal(Target.TargetType)});
                llvm::Value* RawData = Builder.CreateLoad(PtrTy, Builder.CreateStructGEP(TagMetaTy, SelfMeta, 2U));
                return StoreIfDest(Builder.CreateSelect(Match, RawData, llvm::ConstantPointerNull::get(PtrTy)));
            }
        case HandleEqual:
            break;
        }
        return failExpression(Expr, "unhandled runtime reflection operation");
    }
} // namespace ink::codegen
