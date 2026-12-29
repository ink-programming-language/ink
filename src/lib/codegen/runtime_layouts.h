#ifndef INK_CODEGEN_RUNTIME_LAYOUTS_H
#define INK_CODEGEN_RUNTIME_LAYOUTS_H

#include "ink/codegen/abi_lowering.h"
#include "ink/hir/target_helpers.h"
#include "ink/target/target_context.h"

#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Module.h>

#include <algorithm>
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

    inline std::uint64_t funcValueStorageBytes(const target::TargetContext& Target) noexcept
    {
        return std::max<std::uint64_t>(Target.pointerByteWidth(), Target.functionPointerByteWidth());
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

    namespace FuncDispatchTableField
    {
        inline constexpr unsigned Invoke = 0U;
        inline constexpr unsigned Destroy = 1U;
        inline constexpr unsigned TakeInvoke = 2U;
    } // namespace FuncDispatchTableField

    namespace TypeDescField
    {
        inline constexpr unsigned Kind = 0U;
        inline constexpr unsigned Base = 1U;
        inline constexpr unsigned Hash = 2U;
        inline constexpr unsigned Key = 3U;
    } // namespace TypeDescField

    namespace IfaceIndexHeaderField
    {
        inline constexpr unsigned Count = 0U;
        inline constexpr unsigned Entries = 1U;
    } // namespace IfaceIndexHeaderField

    namespace IfaceIndexEntryField
    {
        inline constexpr unsigned IfaceDesc = 0U;
        inline constexpr unsigned ITable = 1U;
    } // namespace IfaceIndexEntryField

    namespace VTableHeaderField
    {
        inline constexpr unsigned TypeDesc = 0U;
        inline constexpr unsigned Rtti = 1U;
        inline constexpr unsigned IfaceIndex = 2U;
        inline constexpr unsigned Size = 3U;
        inline constexpr unsigned Align = 4U;
        inline constexpr unsigned DropInPlace = 5U;
        inline constexpr unsigned DeleteThunk = 6U;
    } // namespace VTableHeaderField

    namespace RttiKeySliceField
    {
        inline constexpr unsigned Data = 0U;
        inline constexpr unsigned Len = 1U;
        inline constexpr unsigned Hash = 2U;
    } // namespace RttiKeySliceField

    namespace RttiTypeMetaField
    {
        inline constexpr unsigned Name = 0U;
        inline constexpr unsigned TypeKind = 1U;
        inline constexpr unsigned Size = 2U;
        inline constexpr unsigned Align = 3U;
        inline constexpr unsigned BaseTypeRtti = 4U;
        inline constexpr unsigned DirectIfacesPtr = 5U;
        inline constexpr unsigned DirectIfacesLen = 6U;
        inline constexpr unsigned AllIfacesPtr = 7U;
        inline constexpr unsigned AllIfacesLen = 8U;
        inline constexpr unsigned FieldsPtr = 9U;
        inline constexpr unsigned FieldsLen = 10U;
        inline constexpr unsigned MethodsPtr = 11U;
        inline constexpr unsigned MethodsLen = 12U;
        inline constexpr unsigned TagStorageSignedState = 13U;
        inline constexpr unsigned VariantsPtr = 14U;
        inline constexpr unsigned VariantsLen = 15U;
        inline constexpr unsigned TagsPtr = 16U;
        inline constexpr unsigned TagsLen = 17U;
        inline constexpr unsigned SelfTypeKey = 18U;
    } // namespace RttiTypeMetaField

    namespace RttiFieldMetaField
    {
        inline constexpr unsigned Name = 0U;
        inline constexpr unsigned Offset = 1U;
        inline constexpr unsigned Size = 2U;
        inline constexpr unsigned EffectiveAlign = 3U;
        inline constexpr unsigned FieldTypeRtti = 4U;
        inline constexpr unsigned Flags = 5U;
        inline constexpr unsigned TagsPtr = 6U;
        inline constexpr unsigned TagsLen = 7U;
        inline constexpr unsigned QueryHostKey = 8U;
        inline constexpr unsigned OwnerKey = 9U;
        inline constexpr unsigned FieldTypeKey = 10U;
    } // namespace RttiFieldMetaField

    namespace RttiFieldFlagBit
    {
        inline constexpr unsigned IsPublic = 0U;
        inline constexpr unsigned IsConst = 1U;
        inline constexpr unsigned IsMutable = 2U;
        inline constexpr unsigned IsPacked = 3U;
        inline constexpr unsigned IsRef = 4U;
    } // namespace RttiFieldFlagBit

    namespace RttiMethodMetaField
    {
        inline constexpr unsigned SourceIfaceRtti = 0U;
        inline constexpr unsigned Name = 1U;
        inline constexpr unsigned Flags = 2U;
        inline constexpr unsigned ParamCount = 3U;
        inline constexpr unsigned TagsPtr = 4U;
        inline constexpr unsigned TagsLen = 5U;
        inline constexpr unsigned QueryHostKey = 6U;
        inline constexpr unsigned DeclIdentityKey = 7U;
        inline constexpr unsigned SourceIfaceKey = 8U;
    } // namespace RttiMethodMetaField

    namespace RttiMethodFlagBit
    {
        inline constexpr unsigned IsPublic = 0U;
        inline constexpr unsigned IsStatic = 1U;
        inline constexpr unsigned IsVirtual = 2U;
    } // namespace RttiMethodFlagBit

    namespace RttiVariantMetaField
    {
        inline constexpr unsigned Name = 0U;
        inline constexpr unsigned IsSigned = 1U;
        inline constexpr unsigned SignedVal = 2U;
        inline constexpr unsigned UnsignedVal = 3U;
        inline constexpr unsigned TagsPtr = 4U;
        inline constexpr unsigned TagsLen = 5U;
        inline constexpr unsigned EnumKey = 6U;
    } // namespace RttiVariantMetaField

    namespace RttiTagMetaField
    {
        inline constexpr unsigned Name = 0U;
        inline constexpr unsigned TagTypeRtti = 1U;
        inline constexpr unsigned RawDataPtr = 2U;
        inline constexpr unsigned TargetKey = 3U;
        inline constexpr unsigned TargetKind = 4U;
        inline constexpr unsigned RecordTypeKey = 5U;
        inline constexpr unsigned TypeOccurrence = 6U;
    } // namespace RttiTagMetaField

    inline llvm::FunctionCallee getOrDeclareMemcmp(llvm::Module& Mod, llvm::Type* SizeTy)
    {
        auto* Sig = AbiLowering::nativeFunctionType(Mod.getContext(), hir::MemoryCompare.Signature, SizeTy->getIntegerBitWidth());
        return Mod.getOrInsertFunction(hir::MemoryCompare.SymbolName, Sig);
    }
} // namespace ink::codegen

#endif
