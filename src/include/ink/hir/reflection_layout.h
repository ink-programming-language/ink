#ifndef INK_HIR_REFLECTION_LAYOUT_H
#define INK_HIR_REFLECTION_LAYOUT_H

#include "ink/target/target_context.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace ink::hir
{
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

    enum class RttiRecordKind : std::uint8_t
    {
        KeySlice = 0U,
        TypeMeta = 1U,
        FieldMeta = 2U,
        MethodMeta = 3U,
        VariantMeta = 4U,
        TagMeta = 5U,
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

    struct RttiFieldLayout
    {
            std::uint64_t ByteOffset = 0U;
            std::uint64_t ByteSize = 0U;
            std::uint64_t ByteAlign = 1U;
    };

    struct RttiRecordLayout
    {
            std::uint64_t ByteSize = 0U;
            std::uint64_t ByteAlign = 1U;
            std::vector<RttiFieldLayout> Fields;
    };

#define INK_HIR_DEFINE_RUNTIME_LAYOUT(NamespaceName, FieldListMacro)                 \
    namespace NamespaceName                                                          \
    {                                                                                \
        enum Index : unsigned                                                        \
        {                                                                            \
            FieldListMacro(INK_HIR_LAYOUT_ENUM_ITEM) FieldCount                      \
        };                                                                           \
        inline constexpr std::array<RuntimeStructSlotType, FieldCount> SlotTypes = { \
            FieldListMacro(INK_HIR_LAYOUT_SLOT_ITEM)};                               \
    }
#define INK_HIR_LAYOUT_ENUM_ITEM(Name, SlotType) Name,
#define INK_HIR_LAYOUT_SLOT_ITEM(Name, SlotType) RuntimeStructSlotType::SlotType,

#define INK_HIR_RTTI_KEY_SLICE_FIELDS(F) \
    F(Data, Ptr)                         \
    F(Len, USize)                        \
    F(Hash, I64)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(RttiKeySliceField, INK_HIR_RTTI_KEY_SLICE_FIELDS)

#define INK_HIR_RTTI_TYPE_META_FIELDS(F) \
    F(Name, Str)                         \
    F(TypeKind, I32)                     \
    F(Size, USize)                       \
    F(Align, USize)                      \
    F(BaseTypeRtti, Ptr)                 \
    F(DirectIfacesPtr, Ptr)              \
    F(DirectIfacesLen, USize)            \
    F(AllIfacesPtr, Ptr)                 \
    F(AllIfacesLen, USize)               \
    F(FieldsPtr, Ptr)                    \
    F(FieldsLen, USize)                  \
    F(MethodsPtr, Ptr)                   \
    F(MethodsLen, USize)                 \
    F(TagStorageSignedState, I8)         \
    F(VariantsPtr, Ptr)                  \
    F(VariantsLen, USize)                \
    F(TagsPtr, Ptr)                      \
    F(TagsLen, USize)                    \
    F(SelfTypeKey, KeySlice)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(RttiTypeMetaField, INK_HIR_RTTI_TYPE_META_FIELDS)

#define INK_HIR_RTTI_FIELD_META_FIELDS(F) \
    F(Name, Str)                          \
    F(Offset, USize)                      \
    F(Size, USize)                        \
    F(EffectiveAlign, USize)              \
    F(FieldTypeRtti, Ptr)                 \
    F(Flags, I8)                          \
    F(TagsPtr, Ptr)                       \
    F(TagsLen, USize)                     \
    F(QueryHostKey, KeySlice)             \
    F(OwnerKey, KeySlice)                 \
    F(FieldTypeKey, KeySlice)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(RttiFieldMetaField, INK_HIR_RTTI_FIELD_META_FIELDS)

    namespace RttiFieldFlagBit
    {
        inline constexpr unsigned IsPublic = 0U;
        inline constexpr unsigned IsConst = 1U;
        inline constexpr unsigned IsMutable = 2U;
        inline constexpr unsigned IsPacked = 3U;
        inline constexpr unsigned IsRef = 4U;
    } // namespace RttiFieldFlagBit

#define INK_HIR_RTTI_METHOD_META_FIELDS(F) \
    F(SourceIfaceRtti, Ptr)                \
    F(Name, Str)                           \
    F(Flags, I8)                           \
    F(ParamCount, USize)                   \
    F(TagsPtr, Ptr)                        \
    F(TagsLen, USize)                      \
    F(QueryHostKey, KeySlice)              \
    F(DeclIdentityKey, KeySlice)           \
    F(SourceIfaceKey, KeySlice)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(RttiMethodMetaField, INK_HIR_RTTI_METHOD_META_FIELDS)

    namespace RttiMethodFlagBit
    {
        inline constexpr unsigned IsPublic = 0U;
        inline constexpr unsigned IsStatic = 1U;
        inline constexpr unsigned IsVirtual = 2U;
    } // namespace RttiMethodFlagBit

#define INK_HIR_RTTI_VARIANT_META_FIELDS(F) \
    F(Name, Str)                            \
    F(IsSigned, I8)                         \
    F(SignedVal, I64)                       \
    F(UnsignedVal, I64)                     \
    F(TagsPtr, Ptr)                         \
    F(TagsLen, USize)                       \
    F(EnumKey, KeySlice)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(RttiVariantMetaField, INK_HIR_RTTI_VARIANT_META_FIELDS)

#define INK_HIR_RTTI_TAG_META_FIELDS(F) \
    F(Name, Str)                        \
    F(TagTypeRtti, Ptr)                 \
    F(RawDataPtr, Ptr)                  \
    F(TargetKey, KeySlice)              \
    F(TargetKind, I8)                   \
    F(RecordTypeKey, KeySlice)          \
    F(TypeOccurrence, I32)
    INK_HIR_DEFINE_RUNTIME_LAYOUT(RttiTagMetaField, INK_HIR_RTTI_TAG_META_FIELDS)

    inline constexpr std::span<const RuntimeStructSlotType> rttiRecordSlots(RttiRecordKind Kind) noexcept
    {
        switch (Kind)
        {
        case RttiRecordKind::KeySlice:
            return RttiKeySliceField::SlotTypes;
        case RttiRecordKind::TypeMeta:
            return RttiTypeMetaField::SlotTypes;
        case RttiRecordKind::FieldMeta:
            return RttiFieldMetaField::SlotTypes;
        case RttiRecordKind::MethodMeta:
            return RttiMethodMetaField::SlotTypes;
        case RttiRecordKind::VariantMeta:
            return RttiVariantMetaField::SlotTypes;
        case RttiRecordKind::TagMeta:
            return RttiTagMetaField::SlotTypes;
        }
        return {};
    }

    inline std::optional<RttiRecordLayout> computeRuntimeStructLayout(const target::TargetContext& Target, std::span<const RuntimeStructSlotType> Slots)
    {
        const std::uint64_t PtrSize = Target.pointerByteWidth();
        const std::uint64_t PtrAlign = Target.pointerAlignment();
        const std::uint64_t I32Align = Target.integerAlignment(32U);
        const std::uint64_t I64Align = Target.integerAlignment(64U);
        const std::uint64_t MaxSigned = Target.maximumSignedPointerSizeValue();
        if (PtrSize == 0U || PtrAlign == 0U || I32Align == 0U || I64Align == 0U)
        {
            return std::nullopt;
        }

        const auto AlignUp = [&](std::uint64_t Value, std::uint64_t Align) noexcept -> std::optional<std::uint64_t>
        {
            if (Align <= 1U)
            {
                return Value;
            }
            const std::uint64_t Rem = Value % Align;
            if (Rem == 0U)
            {
                return Value;
            }
            const std::uint64_t Pad = Align - Rem;
            if (Pad > MaxSigned - Value)
            {
                return std::nullopt;
            }
            return Value + Pad;
        };

        auto SlotMetrics = [&](RuntimeStructSlotType Kind) -> std::optional<std::pair<std::uint64_t, std::uint64_t>>
        {
            switch (Kind)
            {
            case RuntimeStructSlotType::Ptr:
            case RuntimeStructSlotType::USize:
                return std::pair<std::uint64_t, std::uint64_t>{PtrSize, PtrAlign};
            case RuntimeStructSlotType::I8:
                return std::pair<std::uint64_t, std::uint64_t>{1U, 1U};
            case RuntimeStructSlotType::I32:
                return std::pair<std::uint64_t, std::uint64_t>{4U, I32Align};
            case RuntimeStructSlotType::I64:
                return std::pair<std::uint64_t, std::uint64_t>{8U, I64Align};
            case RuntimeStructSlotType::Str:
            case RuntimeStructSlotType::ByteSlice:
                if (PtrSize > MaxSigned / 2U)
                {
                    return std::nullopt;
                }
                return std::pair<std::uint64_t, std::uint64_t>{PtrSize * 2U, PtrAlign};
            case RuntimeStructSlotType::KeySlice:
                {
                    auto KeyLayout = computeRuntimeStructLayout(Target, RttiKeySliceField::SlotTypes);
                    if (!KeyLayout)
                    {
                        return std::nullopt;
                    }
                    return std::pair<std::uint64_t, std::uint64_t>{KeyLayout->ByteSize, KeyLayout->ByteAlign};
                }
            }
            return std::nullopt;
        };

        RttiRecordLayout Result;
        Result.Fields.reserve(Slots.size());
        std::uint64_t Offset = 0U;
        std::uint64_t MaxAlign = 1U;
        for (const RuntimeStructSlotType Slot : Slots)
        {
            const auto Metrics = SlotMetrics(Slot);
            if (!Metrics)
            {
                return std::nullopt;
            }
            const auto Aligned = AlignUp(Offset, Metrics->second);
            if (!Aligned || Metrics->first > MaxSigned - *Aligned)
            {
                return std::nullopt;
            }
            Result.Fields.push_back(RttiFieldLayout{.ByteOffset = *Aligned, .ByteSize = Metrics->first, .ByteAlign = Metrics->second});
            Offset = *Aligned + Metrics->first;
            MaxAlign = std::max(MaxAlign, Metrics->second);
        }
        const auto FinalSize = AlignUp(Offset, MaxAlign);
        if (!FinalSize)
        {
            return std::nullopt;
        }
        Result.ByteSize = *FinalSize;
        Result.ByteAlign = MaxAlign;
        return Result;
    }

    inline std::optional<RttiRecordLayout> computeRttiRecordLayout(const target::TargetContext& Target, RttiRecordKind Kind)
    {
        return computeRuntimeStructLayout(Target, rttiRecordSlots(Kind));
    }
} // namespace ink::hir

#endif
