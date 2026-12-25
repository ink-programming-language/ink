#ifndef INK_SEMA_COMPTIME_COMPTIME_VALUE_H
#define INK_SEMA_COMPTIME_COMPTIME_VALUE_H

#include "ink/core/numeric/integer_bits.h"
#include "ink/hir/types.h"

#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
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
        UntypedInt,
        Float32,
        Float64,
        UntypedFloat,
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

    struct ComptimeFloatPayload
    {
            double Value = 0.0;
            std::string OriginalLiteral;
            bool IsSingleLiteral = false;
    };

    struct ComptimeValue
    {
            ComptimeValueKind Kind = ComptimeValueKind::Void;
            hir::TypeId Type;
            bool BoolVal = false;
            char32_t CharVal = 0;
            core::IntegerBits IntVal;
            float Float32Val = 0.0F;
            double Float64Val = 0.0;
            ComptimeFloatPayload UntypedFloatVal;
            std::string StringVal;
            hir::TypeId MetaTypeVal;
            ComptimeFuncSym FuncSymVal;
            ComptimeGlobalAddr GlobalAddrVal;

            static ComptimeValue makeVoid(hir::TypeId Type) noexcept;
            static ComptimeValue makeBool(hir::TypeId Type, bool Value) noexcept;
            static ComptimeValue makeChar(hir::TypeId Type, char32_t Value) noexcept;
            static ComptimeValue makeSignedInt(hir::TypeId Type, core::IntegerBits Value) noexcept;
            static ComptimeValue makeUnsignedInt(hir::TypeId Type, core::IntegerBits Value) noexcept;
            static ComptimeValue makeUntypedInt(hir::TypeId Type, core::IntegerBits Value) noexcept;
            static ComptimeValue makeFloat32(hir::TypeId Type, float Value) noexcept;
            static ComptimeValue makeFloat64(hir::TypeId Type, double Value) noexcept;
            static ComptimeValue makeUntypedFloat(hir::TypeId Type, double Value, std::string OriginalLiteral, bool IsSingleLiteral);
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

    class SandboxFileReader final
    {
        public:
            SandboxFileReader() = default;
    };
} // namespace ink::sema

#endif
