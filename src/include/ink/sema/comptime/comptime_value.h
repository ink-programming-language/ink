#ifndef INK_SEMA_COMPTIME_COMPTIME_VALUE_H
#define INK_SEMA_COMPTIME_COMPTIME_VALUE_H

#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/core_define.h"
#include "ink/hir/types.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace ink::sema
{
    enum class ComptimeValueKind : std::uint8_t
    {
        Void,
        Bool,
        Char,
        SignedInt,
        UnsignedInt,
        Float32,
        Float64,
        String,
        NullPtr,
        MetaType,
        FuncSym,
        StaticGlobalAddr,
    };

    struct ComptimeFuncSym
    {
            hir::DefId FuncDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
    };

    struct ComptimeGlobalAddr
    {
            hir::DefId GlobalDef;
            const hir::MonomorphKey* HostInstance = nullptr;
    };

    struct ComptimeValue
    {
            using PayloadType = std::variant<std::monostate, bool, char32_t, core::IntegerBits, float, double, std::string, hir::TypeId, ComptimeFuncSym, ComptimeGlobalAddr>;

            ComptimeValueKind Kind = ComptimeValueKind::Void;
            hir::TypeId Type;
            PayloadType Payload;

            bool boolValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::Bool);
                return std::get<bool>(Payload);
            }

            char32_t charValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::Char);
                return std::get<char32_t>(Payload);
            }

            const core::IntegerBits& intValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::SignedInt || Kind == ComptimeValueKind::UnsignedInt);
                return std::get<core::IntegerBits>(Payload);
            }

            float float32Value() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::Float32);
                return std::get<float>(Payload);
            }

            double float64Value() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::Float64);
                return std::get<double>(Payload);
            }

            const std::string& stringValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::String);
                return std::get<std::string>(Payload);
            }

            hir::TypeId metaTypeValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::MetaType);
                return std::get<hir::TypeId>(Payload);
            }

            ComptimeFuncSym funcSymValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::FuncSym);
                return std::get<ComptimeFuncSym>(Payload);
            }

            ComptimeGlobalAddr globalAddrValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::StaticGlobalAddr);
                return std::get<ComptimeGlobalAddr>(Payload);
            }

            static ComptimeValue makeVoid(hir::TypeId Type) noexcept;
            static ComptimeValue makeBool(hir::TypeId Type, bool Value) noexcept;
            static ComptimeValue makeChar(hir::TypeId Type, char32_t Value) noexcept;
            static ComptimeValue makeSignedInt(hir::TypeId Type, core::IntegerBits Value) noexcept;
            static ComptimeValue makeUnsignedInt(hir::TypeId Type, core::IntegerBits Value) noexcept;
            static ComptimeValue makeFloat32(hir::TypeId Type, float Value) noexcept;
            static ComptimeValue makeFloat64(hir::TypeId Type, double Value) noexcept;
            static ComptimeValue makeString(hir::TypeId Type, std::string Value);
            static ComptimeValue makeNullPtr(hir::TypeId Type) noexcept;
            static ComptimeValue makeMetaType(hir::TypeId Type, hir::TypeId TargetType) noexcept;
            static ComptimeValue makeFuncSym(hir::TypeId Type, hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey = nullptr) noexcept;
            static ComptimeValue makeGlobalAddr(hir::TypeId Type, hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance = nullptr) noexcept;
    };

    class ConstValPool final
    {
        public:
            ConstValPool() = default;

            hir::ConstValId intern(ComptimeValue Value);
            const ComptimeValue& get(hir::ConstValId Id) const noexcept;
            std::uint32_t size() const noexcept;

        private:
            std::deque<ComptimeValue> Values;
            std::unordered_multimap<std::size_t, hir::ConstValId> ByHash;
    };
} // namespace ink::sema

#endif
