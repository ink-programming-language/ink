#ifndef INK_CORE_SUPPORT_SYMBOL_FORMAT_H
#define INK_CORE_SUPPORT_SYMBOL_FORMAT_H

#include "ink/core/support/byte_io.h"
#include "ink/core/support/macro_utils.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace ink::core::symbol
{
    inline constexpr std::string_view Prefix = "_INKv2_";
    inline constexpr std::string_view HashPrefix = "h_";
    inline constexpr std::size_t InlineLimit = 32U;
    inline constexpr std::uint8_t TypeKeyVersion = 0x03U;

    // These are wire values in v3 type keys. They are independent of the HIR enums.
    enum class TypeTag : std::uint8_t
    {
        BackReference = 0x00U,
        I8 = 0x01U,
        I16 = 0x02U,
        I32 = 0x03U,
        I64 = 0x04U,
        U8 = 0x05U,
        U16 = 0x06U,
        U32 = 0x07U,
        U64 = 0x08U,
        ISize = 0x09U,
        USize = 0x0AU,
        Float32 = 0x0BU,
        Float64 = 0x0CU,
        Bool = 0x0DU,
        Char = 0x0EU,
        Void = 0x0FU,
        String = 0x10U,
        MetaType = 0x11U,
        Pointer = 0x21U,
        ConstPointer = 0x22U,
        Reference = 0x23U,
        ConstReference = 0x24U,
        Slice = 0x25U,
        MutSlice = 0x26U,
        Array = 0x27U,
        Tuple = 0x28U,
        CodeFragment = 0x29U,
        Func = 0x2AU,
        FuncPtr = 0x2BU,
        Nominal = 0x30U,
    };

    enum class DeclTag : std::uint8_t
    {
        Struct = 0x01U,
        Class = 0x02U,
        Union = 0x03U,
        Enum = 0x04U,
        Interface = 0x05U,
        Attribute = 0x06U,
        Function = 0x07U,
        Extend = 0x08U,
        Closure = 0x09U,
        Decorator = 0x0AU,
        TypeAlias = 0x0BU,
        HostModule = 0x0CU,
    };

    constexpr bool isValidDeclTag(std::uint8_t Byte) noexcept
    {
        return Byte >= static_cast<std::uint8_t>(DeclTag::Struct) && Byte <= static_cast<std::uint8_t>(DeclTag::HostModule);
    }

    enum class GenericArgTag : std::uint8_t
    {
        Type = 0x00U,
        Value = 0x01U,
        Pack = 0x02U,
    };

    enum class ForwardModeTag : std::uint8_t
    {
        MutRef = 0x00U,
        ConstRef = 0x01U,
        OwnedRvalue = 0x02U,
    };

    enum class SynthTag : std::uint8_t
    {
        None = 0x00U,
        DefaultCtor = 0x01U,
        MemberwiseCopyCtor = 0x02U,
        MemberwiseCopyAssign = 0x03U,
        DynamicGlobalInit = 0x04U,
        MemberwiseMoveAssign = 0x05U,
    };

    constexpr bool isValidSynthTag(std::uint8_t Byte) noexcept
    {
        return Byte <= static_cast<std::uint8_t>(SynthTag::MemberwiseMoveAssign);
    }

    constexpr std::string_view synthTagName(SynthTag Tag) noexcept
    {
        switch (Tag)
        {
        case SynthTag::None:
            return "";
        case SynthTag::DefaultCtor:
            return "default_ctor";
        case SynthTag::MemberwiseCopyCtor:
            return "memberwise_copy_ctor";
        case SynthTag::MemberwiseCopyAssign:
            return "memberwise_copy_assign";
        case SynthTag::DynamicGlobalInit:
            return "dynamic_global_init";
        case SynthTag::MemberwiseMoveAssign:
            return "memberwise_move_assign";
        }
        return {};
    }

    enum class DispatchMode : std::uint8_t
    {
        Function = 0x00U,
        FuncPtrAdapter = 0x01U,
        Closure = 0x02U,
    };

    constexpr bool isValidDispatchMode(std::uint8_t Byte) noexcept
    {
        return Byte <= static_cast<std::uint8_t>(DispatchMode::Closure);
    }

    enum class GlobalFieldFlag : std::uint8_t
    {
        WholeGlobal = 0x00U,
        DirectField = 0x01U,
    };

    struct FixedInteger
    {
            TypeTag Tag;
            std::uint16_t BitWidth;
            bool IsSigned;
            std::string_view Name;
    };

    inline constexpr FixedInteger FixedIntegers[] = {
        {TypeTag::I8, 8U, true, "i8"},
        {TypeTag::I16, 16U, true, "i16"},
        {TypeTag::I32, 32U, true, "i32"},
        {TypeTag::I64, 64U, true, "i64"},
        {TypeTag::U8, 8U, false, "u8"},
        {TypeTag::U16, 16U, false, "u16"},
        {TypeTag::U32, 32U, false, "u32"},
        {TypeTag::U64, 64U, false, "u64"},
    };

    constexpr const FixedInteger* findFixedInteger(TypeTag Tag) noexcept
    {
        for (const auto& Integer : FixedIntegers)
        {
            INK_RETURN_IF(Integer.Tag == Tag, &Integer);
        }
        return nullptr;
    }

    constexpr const FixedInteger* findFixedInteger(std::uint16_t BitWidth, bool IsSigned) noexcept
    {
        for (const auto& Integer : FixedIntegers)
        {
            INK_RETURN_IF(Integer.BitWidth == BitWidth && Integer.IsSigned == IsSigned, &Integer);
        }
        return nullptr;
    }

    // Function, global and named dispatch payloads begin with the same pair of frames.
    struct Identity
    {
            std::span<const std::uint8_t> Declaration;
            std::span<const std::uint8_t> Instance;

            [[nodiscard]] bool appendTo(std::vector<std::uint8_t>& Out) const
            {
                INK_RETURN_IF(Declaration.empty() || Instance.empty(), false);
                appendFramed(Out, Declaration);
                appendFramed(Out, Instance);
                return true;
            }

            static std::optional<Identity> read(ByteReader& Reader) noexcept
            {
                const auto Decl = Reader.readFramedBytes();
                const auto Inst = Reader.readFramedBytes();
                INK_RETURN_IF(!Decl || !Inst || Decl->empty() || Inst->empty(), std::nullopt);
                return Identity{*Decl, *Inst};
            }
    };

    enum class EntityKind : std::uint8_t
    {
#define INK_SYMBOL_KIND(Name, Tag, Label) Name,
#include "ink/core/support/symbol_kinds.def"
#undef INK_SYMBOL_KIND
    };

    struct Entity
    {
            EntityKind Kind;
            std::string_view Tag;
            std::string_view Label;
    };

    inline constexpr Entity Entities[] = {
#define INK_SYMBOL_KIND(Name, Tag, Label) {EntityKind::Name, Tag, Label},
#include "ink/core/support/symbol_kinds.def"
#undef INK_SYMBOL_KIND
    };

    constexpr const Entity& describe(EntityKind Kind) noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        if (Index >= std::size(Entities))
        {
            return Entities[0U];
        }
        return Entities[Index];
    }

    constexpr std::optional<EntityKind> parseKindTag(std::string_view Tag) noexcept
    {
        for (const auto& Entry : Entities)
        {
            INK_RETURN_IF(Tag == Entry.Tag, Entry.Kind);
        }
        return std::nullopt;
    }
} // namespace ink::core::symbol

#endif
