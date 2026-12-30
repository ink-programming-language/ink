#ifndef INK_CODEGEN_RUNTIME_LAYOUTS_H
#define INK_CODEGEN_RUNTIME_LAYOUTS_H

#include "ink/codegen/abi_lowering.h"
#include "ink/hir/layout.h"
#include "ink/hir/target_helpers.h"
#include "ink/target/target_context.h"

#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>

#include <algorithm>
#include <array>
#include <cstdint>

namespace ink::codegen
{
    inline std::uint64_t stringLengthMask(const target::TargetContext& Target) noexcept
    {
        return Target.maximumSignedPointerSizeValue();
    }

    inline std::uint64_t stringStaticTagBit(const target::TargetContext& Target) noexcept
    {
        const unsigned PointerBits = static_cast<unsigned>(Target.pointerWidth());
        return std::uint64_t{1U} << (PointerBits - 1U);
    }

    using hir::funcValueStorageBytes;

    enum class TagStorageSignedState : std::uint8_t
    {
        None = 0U,
        Unsigned = 1U,
        Signed = 2U,
    };

    enum class RttiHandleKind : std::uint8_t
    {
        Type = 0U,
        Field = 1U,
        Method = 2U,
        Variant = 3U,
        Tag = 4U,
    };

    enum class RuntimeStructSlotType : std::uint8_t
    {
        Ptr,
        USize,
        I8,
        I32,
        I64,
        Str,
        KeySlice,
        ByteSlice,
    };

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

#define INK_DEFINE_RUNTIME_LAYOUT(NamespaceName, FieldListMacro)                     \
    namespace NamespaceName                                                          \
    {                                                                                \
        enum Index : unsigned                                                        \
        {                                                                            \
            FieldListMacro(INK_LAYOUT_ENUM_ITEM) FieldCount                          \
        };                                                                           \
        inline constexpr std::array<RuntimeStructSlotType, FieldCount> SlotTypes = { \
            FieldListMacro(INK_LAYOUT_SLOT_ITEM)};                                   \
    }
#define INK_LAYOUT_ENUM_ITEM(Name, SlotType) Name,
#define INK_LAYOUT_SLOT_ITEM(Name, SlotType) RuntimeStructSlotType::SlotType,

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
    INK_DEFINE_RUNTIME_LAYOUT(FuncDispatchTableField, INK_FUNC_DISPATCH_TABLE_FIELDS)

#define INK_TYPE_DESC_FIELDS(F) \
    F(Kind, I32)                \
    F(Base, Ptr)                \
    F(Hash, I64)                \
    F(Key, ByteSlice)
    INK_DEFINE_RUNTIME_LAYOUT(TypeDescField, INK_TYPE_DESC_FIELDS)

#define INK_IFACE_INDEX_HEADER_FIELDS(F) \
    F(Count, USize)                      \
    F(Entries, Ptr)
    INK_DEFINE_RUNTIME_LAYOUT(IfaceIndexHeaderField, INK_IFACE_INDEX_HEADER_FIELDS)

#define INK_IFACE_INDEX_ENTRY_FIELDS(F) \
    F(IfaceDesc, Ptr)                   \
    F(ITable, Ptr)
    INK_DEFINE_RUNTIME_LAYOUT(IfaceIndexEntryField, INK_IFACE_INDEX_ENTRY_FIELDS)

#define INK_VTABLE_HEADER_FIELDS(F) \
    F(TypeDesc, Ptr)                \
    F(Rtti, Ptr)                    \
    F(IfaceIndex, Ptr)              \
    F(Size, USize)                  \
    F(Align, USize)                 \
    F(DropInPlace, Ptr)             \
    F(DeleteThunk, Ptr)
    INK_DEFINE_RUNTIME_LAYOUT(VTableHeaderField, INK_VTABLE_HEADER_FIELDS)

#define INK_RTTI_KEY_SLICE_FIELDS(F) \
    F(Data, Ptr)                     \
    F(Len, USize)                    \
    F(Hash, I64)
    INK_DEFINE_RUNTIME_LAYOUT(RttiKeySliceField, INK_RTTI_KEY_SLICE_FIELDS)

#define INK_RTTI_TYPE_META_FIELDS(F) \
    F(Name, Str)                     \
    F(TypeKind, I32)                 \
    F(Size, USize)                   \
    F(Align, USize)                  \
    F(BaseTypeRtti, Ptr)             \
    F(DirectIfacesPtr, Ptr)          \
    F(DirectIfacesLen, USize)        \
    F(AllIfacesPtr, Ptr)             \
    F(AllIfacesLen, USize)           \
    F(FieldsPtr, Ptr)                \
    F(FieldsLen, USize)              \
    F(MethodsPtr, Ptr)               \
    F(MethodsLen, USize)             \
    F(TagStorageSignedState, I8)     \
    F(VariantsPtr, Ptr)              \
    F(VariantsLen, USize)            \
    F(TagsPtr, Ptr)                  \
    F(TagsLen, USize)                \
    F(SelfTypeKey, KeySlice)
    INK_DEFINE_RUNTIME_LAYOUT(RttiTypeMetaField, INK_RTTI_TYPE_META_FIELDS)

#define INK_RTTI_FIELD_META_FIELDS(F) \
    F(Name, Str)                      \
    F(Offset, USize)                  \
    F(Size, USize)                    \
    F(EffectiveAlign, USize)          \
    F(FieldTypeRtti, Ptr)             \
    F(Flags, I8)                      \
    F(TagsPtr, Ptr)                   \
    F(TagsLen, USize)                 \
    F(QueryHostKey, KeySlice)         \
    F(OwnerKey, KeySlice)             \
    F(FieldTypeKey, KeySlice)
    INK_DEFINE_RUNTIME_LAYOUT(RttiFieldMetaField, INK_RTTI_FIELD_META_FIELDS)

    namespace RttiFieldFlagBit
    {
        inline constexpr unsigned IsPublic = 0U;
        inline constexpr unsigned IsConst = 1U;
        inline constexpr unsigned IsMutable = 2U;
        inline constexpr unsigned IsPacked = 3U;
        inline constexpr unsigned IsRef = 4U;
    } // namespace RttiFieldFlagBit

#define INK_RTTI_METHOD_META_FIELDS(F) \
    F(SourceIfaceRtti, Ptr)            \
    F(Name, Str)                       \
    F(Flags, I8)                       \
    F(ParamCount, USize)               \
    F(TagsPtr, Ptr)                    \
    F(TagsLen, USize)                  \
    F(QueryHostKey, KeySlice)          \
    F(DeclIdentityKey, KeySlice)       \
    F(SourceIfaceKey, KeySlice)
    INK_DEFINE_RUNTIME_LAYOUT(RttiMethodMetaField, INK_RTTI_METHOD_META_FIELDS)

    namespace RttiMethodFlagBit
    {
        inline constexpr unsigned IsPublic = 0U;
        inline constexpr unsigned IsStatic = 1U;
        inline constexpr unsigned IsVirtual = 2U;
    } // namespace RttiMethodFlagBit

#define INK_RTTI_VARIANT_META_FIELDS(F) \
    F(Name, Str)                        \
    F(IsSigned, I8)                     \
    F(SignedVal, I64)                   \
    F(UnsignedVal, I64)                 \
    F(TagsPtr, Ptr)                     \
    F(TagsLen, USize)                   \
    F(EnumKey, KeySlice)
    INK_DEFINE_RUNTIME_LAYOUT(RttiVariantMetaField, INK_RTTI_VARIANT_META_FIELDS)

#define INK_RTTI_TAG_META_FIELDS(F) \
    F(Name, Str)                    \
    F(TagTypeRtti, Ptr)             \
    F(RawDataPtr, Ptr)              \
    F(TargetKey, KeySlice)          \
    F(TargetKind, I8)               \
    F(RecordTypeKey, KeySlice)      \
    F(TypeOccurrence, I32)
    INK_DEFINE_RUNTIME_LAYOUT(RttiTagMetaField, INK_RTTI_TAG_META_FIELDS)

#undef INK_LAYOUT_SLOT_ITEM
#undef INK_LAYOUT_ENUM_ITEM
#undef INK_DEFINE_RUNTIME_LAYOUT

    inline llvm::FunctionCallee getOrDeclareMemcmp(llvm::Module& Mod, const target::TargetContext& Target)
    {
        const unsigned PointerBits = static_cast<unsigned>(Target.pointerWidth());
        auto* Sig = AbiLowering::nativeFunctionType(Mod.getContext(), hir::MemoryCompare.Signature, PointerBits);
        auto Callee = Mod.getOrInsertFunction(hir::MemoryCompare.SymbolName, Sig);
        if (auto* Fn = llvm::dyn_cast<llvm::Function>(Callee.getCallee()))
        {
            Fn->setCallingConv(AbiLowering::toLlvmCallingConv(hir::MemoryCompare.Signature.Abi));
            AbiLowering::applyNativeExtensions(*Fn, hir::MemoryCompare.Signature, Target);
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
