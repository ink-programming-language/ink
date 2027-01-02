#ifndef INK_CODEGEN_RUNTIME_LAYOUTS_H
#define INK_CODEGEN_RUNTIME_LAYOUTS_H

#include "ink/codegen/abi_lowering.h"
#include "ink/hir/layout.h"
#include "ink/hir/reflection_layout.h"
#include "ink/hir/target_helpers.h"
#include "ink/target/target_context.h"

#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>

#include <array>
#include <cstdint>
#include <utility>

namespace ink::codegen
{
    inline std::uint64_t stringStaticTagBit(const target::TargetContext& Target) noexcept
    {
        const unsigned PointerBits = static_cast<unsigned>(Target.pointerWidth());
        return std::uint64_t{1U} << (PointerBits - 1U);
    }

    inline std::uint64_t stringInlineTagBit(const target::TargetContext& Target) noexcept
    {
        const unsigned PointerBits = static_cast<unsigned>(Target.pointerWidth());
        return std::uint64_t{1U} << (PointerBits - 2U);
    }

    inline std::uint64_t stringNonHeapTagMask(const target::TargetContext& Target) noexcept
    {
        return stringStaticTagBit(Target) | stringInlineTagBit(Target);
    }

    inline std::uint64_t stringLengthMask(const target::TargetContext& Target) noexcept
    {
        return stringInlineTagBit(Target) - std::uint64_t{1U};
    }

    inline unsigned stringInlineLenShift(const target::TargetContext& Target) noexcept
    {
        return static_cast<unsigned>(Target.pointerWidth()) - 8U;
    }

    using hir::funcValueStorageBytes;
    namespace RttiFieldFlagBit = hir::RttiFieldFlagBit;
    namespace RttiFieldMetaField = hir::RttiFieldMetaField;
    using hir::RttiHandleKind;
    namespace RttiKeySliceField = hir::RttiKeySliceField;
    namespace RttiMethodFlagBit = hir::RttiMethodFlagBit;
    namespace RttiMethodMetaField = hir::RttiMethodMetaField;
    namespace RttiTagMetaField = hir::RttiTagMetaField;
    namespace RttiTypeMetaField = hir::RttiTypeMetaField;
    namespace RttiVariantMetaField = hir::RttiVariantMetaField;
    using hir::RuntimeStructSlotType;
    using hir::TagStorageSignedState;

    struct RuntimeStructTypes
    {
            llvm::Type* Ptr = nullptr;
            llvm::Type* USize = nullptr;
            llvm::Type* I8 = nullptr;
            llvm::Type* I32 = nullptr;
            llvm::Type* I64 = nullptr;
            llvm::Type* Str = nullptr;
            llvm::Type* KeySlice = nullptr;
            llvm::Type* ByteSlice = nullptr;

            llvm::Type* resolve(RuntimeStructSlotType Kind) const noexcept
            {
                switch (Kind)
                {
                case RuntimeStructSlotType::Ptr:
                    return Ptr;
                case RuntimeStructSlotType::USize:
                    return USize;
                case RuntimeStructSlotType::I8:
                    return I8;
                case RuntimeStructSlotType::I32:
                    return I32;
                case RuntimeStructSlotType::I64:
                    return I64;
                case RuntimeStructSlotType::Str:
                    return Str;
                case RuntimeStructSlotType::KeySlice:
                    return KeySlice;
                case RuntimeStructSlotType::ByteSlice:
                    return ByteSlice;
                }
                return Ptr;
            }
    };

    template <std::size_t N>
    inline llvm::StructType* buildRuntimeStructType(llvm::LLVMContext& Ctx, const RuntimeStructTypes& Types, const std::array<RuntimeStructSlotType, N>& Slots)
    {
        std::array<llvm::Type*, N> Elements{};
        for (std::size_t I = 0U; I < N; ++I)
        {
            Elements[I] = Types.resolve(Slots[I]);
        }
        return llvm::StructType::get(Ctx, Elements, false);
    }

    namespace StringField
    {
        inline constexpr unsigned Data = 0U;
        inline constexpr unsigned TaggedLen = 1U;
    } // namespace StringField

    namespace SliceField
    {
        inline constexpr unsigned Data = 0U;
        inline constexpr unsigned Len = 1U;
    } // namespace SliceField

#define INK_FUNC_DISPATCH_TABLE_FIELDS(F) \
    F(Invoke, Ptr)                        \
    F(Destroy, Ptr)                       \
    F(TakeInvoke, Ptr)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(FuncDispatchTableField, INK_FUNC_DISPATCH_TABLE_FIELDS)

#define INK_TYPE_DESC_FIELDS(F) \
    F(Kind, I32)                \
    F(Base, Ptr)                \
    F(Hash, I64)                \
    F(Key, ByteSlice)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(TypeDescField, INK_TYPE_DESC_FIELDS)

#define INK_IFACE_INDEX_HEADER_FIELDS(F) \
    F(Count, USize)                      \
    F(Entries, Ptr)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(IfaceIndexHeaderField, INK_IFACE_INDEX_HEADER_FIELDS)

#define INK_IFACE_INDEX_ENTRY_FIELDS(F) \
    F(IfaceDesc, Ptr)                   \
    F(ITable, Ptr)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(IfaceIndexEntryField, INK_IFACE_INDEX_ENTRY_FIELDS)

#define INK_VTABLE_HEADER_FIELDS(F) \
    F(TypeDesc, Ptr)                \
    F(Rtti, Ptr)                    \
    F(IfaceIndex, Ptr)              \
    F(Size, USize)                  \
    F(Align, USize)                 \
    F(DropInPlace, Ptr)             \
    F(DeleteThunk, Ptr)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(VTableHeaderField, INK_VTABLE_HEADER_FIELDS)

    inline std::pair<llvm::Value*, llvm::Value*> emitStringDataAndLenFromAddr(llvm::IRBuilder<>& Builder, const target::TargetContext& Target, llvm::Type* StrTy, llvm::Value* StrAddr)
    {
        auto* SizeTy = llvm::Type::getIntNTy(Builder.getContext(), static_cast<unsigned>(Target.pointerWidth()));
        auto* PtrTy = llvm::PointerType::getUnqual(Builder.getContext());
        const llvm::Align PtrAlign(Target.pointerAlignment());
        auto* DataField = Builder.CreateAlignedLoad(PtrTy, Builder.CreateStructGEP(StrTy, StrAddr, StringField::Data), PtrAlign, "str.ptr");
        auto* TaggedLen = Builder.CreateAlignedLoad(SizeTy, Builder.CreateStructGEP(StrTy, StrAddr, StringField::TaggedLen), PtrAlign, "str.tlen");
        auto* InlineBit = llvm::ConstantInt::get(SizeTy, stringInlineTagBit(Target));
        auto* IsInline = Builder.CreateICmpNE(Builder.CreateAnd(TaggedLen, InlineBit), llvm::ConstantInt::get(SizeTy, 0U), "str.is_inline");
        auto* InlineLen = Builder.CreateAnd(Builder.CreateLShr(TaggedLen, stringInlineLenShift(Target)), llvm::ConstantInt::get(SizeTy, 0x3FU), "str.ilen");
        auto* ExtLen = Builder.CreateAnd(TaggedLen, llvm::ConstantInt::get(SizeTy, stringLengthMask(Target)), "str.elen");
        auto* Len = Builder.CreateSelect(IsInline, InlineLen, ExtLen, "str.len");
        auto* Data = Builder.CreateSelect(IsInline, StrAddr, DataField, "str.data");
        return {Data, Len};
    }

    inline llvm::FunctionCallee getOrDeclareMemcmp(llvm::Module& Mod, const target::TargetContext& Target)
    {
        const unsigned PointerBits = static_cast<unsigned>(Target.pointerWidth());
        auto* Sig = AbiLowering::nativeFunctionType(Mod.getContext(), hir::MemoryCompare.Signature, PointerBits);
        auto Callee = Mod.getOrInsertFunction(hir::MemoryCompare.SymbolName, Sig);
        if (auto* Fn = llvm::dyn_cast<llvm::Function>(Callee.getCallee()))
        {
            Fn->setCallingConv(AbiLowering::toLlvmCallingConv(hir::MemoryCompare.Signature.Abi));
            AbiLowering::applyNativeExtensions(*Fn, hir::MemoryCompare.Signature, Target);
            Fn->addFnAttr(llvm::Attribute::NoUnwind);
            Fn->addFnAttr(llvm::Attribute::WillReturn);
            Fn->setMemoryEffects(llvm::MemoryEffects::readOnly());
        }
        return Callee;
    }

    inline llvm::CallInst* emitMemcmpCall(llvm::IRBuilder<>& Builder, llvm::Module& Mod, const target::TargetContext& Target, llvm::Value* Lhs, llvm::Value* Rhs, llvm::Value* Len)
    {
        auto Memcmp = getOrDeclareMemcmp(Mod, Target);
        auto* Call = Builder.CreateCall(Memcmp, {Lhs, Rhs, Len});
        Call->setCallingConv(AbiLowering::toLlvmCallingConv(hir::MemoryCompare.Signature.Abi));
        AbiLowering::applyNativeExtensions(*Call, hir::MemoryCompare.Signature, Target);
        return Call;
    }
} // namespace ink::codegen

#endif
