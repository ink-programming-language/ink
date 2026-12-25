#include "ink/sema/comptime/comptime_value.h"

#include "ink/core/support/core_define.h"

#include "ink/core/support/hash.h"

#include <bit>
#include <functional>
#include <utility>

namespace ink::sema
{
    ComptimeValue ComptimeValue::makeVoid(hir::TypeId Type) noexcept
    {
        return ComptimeValue{ComptimeValueKind::Void, Type, std::monostate{}};
    }

    ComptimeValue ComptimeValue::makeBool(hir::TypeId Type, bool BoolValue) noexcept
    {
        return ComptimeValue{ComptimeValueKind::Bool, Type, BoolValue};
    }

    ComptimeValue ComptimeValue::makeChar(hir::TypeId Type, char32_t CharValue) noexcept
    {
        return ComptimeValue{ComptimeValueKind::Char, Type, CharValue};
    }

    ComptimeValue ComptimeValue::makeSignedInt(hir::TypeId Type, core::IntegerBits IntValue) noexcept
    {
        return ComptimeValue{ComptimeValueKind::SignedInt, Type, std::move(IntValue)};
    }

    ComptimeValue ComptimeValue::makeUnsignedInt(hir::TypeId Type, core::IntegerBits IntValue) noexcept
    {
        return ComptimeValue{ComptimeValueKind::UnsignedInt, Type, std::move(IntValue)};
    }

    ComptimeValue ComptimeValue::makeFloat32(hir::TypeId Type, float FloatValue) noexcept
    {
        return ComptimeValue{ComptimeValueKind::Float32, Type, FloatValue};
    }

    ComptimeValue ComptimeValue::makeFloat64(hir::TypeId Type, double FloatValue) noexcept
    {
        return ComptimeValue{ComptimeValueKind::Float64, Type, FloatValue};
    }

    ComptimeValue ComptimeValue::makeString(hir::TypeId Type, std::string StringValue)
    {
        return ComptimeValue{ComptimeValueKind::String, Type, std::move(StringValue)};
    }

    ComptimeValue ComptimeValue::makeNullPtr(hir::TypeId Type) noexcept
    {
        return ComptimeValue{ComptimeValueKind::NullPtr, Type, std::monostate{}};
    }

    ComptimeValue ComptimeValue::makeMetaType(hir::TypeId Type, hir::TypeId TargetType) noexcept
    {
        return ComptimeValue{ComptimeValueKind::MetaType, Type, TargetType};
    }

    ComptimeValue ComptimeValue::makeFuncSym(hir::TypeId Type, hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey) noexcept
    {
        return ComptimeValue{ComptimeValueKind::FuncSym, Type, ComptimeFuncSym{FuncDef, InstanceKey}};
    }

    ComptimeValue ComptimeValue::makeGlobalAddr(hir::TypeId Type, hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance) noexcept
    {
        return ComptimeValue{ComptimeValueKind::StaticGlobalAddr, Type, ComptimeGlobalAddr{GlobalDef, HostInstance}};
    }

    namespace
    {
        // Typed floats compare bitwise so -0.0 and +0.0 remain distinct.
        std::size_t constantHash(const ComptimeValue& Value)
        {
            const auto Seed = core::hashCombine(Value.Type.Index, static_cast<std::size_t>(Value.Kind));
            switch (Value.Kind)
            {
            case ComptimeValueKind::Void:
            case ComptimeValueKind::NullPtr:
                return Seed;
            case ComptimeValueKind::Bool:
                return core::hashCombine(Seed, Value.boolValue());
            case ComptimeValueKind::Char:
                return core::hashCombine(Seed, Value.charValue());
            case ComptimeValueKind::SignedInt:
            case ComptimeValueKind::UnsignedInt:
                return core::hashCombine(Seed, Value.intValue().hash());
            case ComptimeValueKind::Float32:
                return core::hashCombine(Seed, std::bit_cast<std::uint32_t>(Value.float32Value()));
            case ComptimeValueKind::Float64:
                return core::hashCombine(Seed, std::hash<std::uint64_t>{}(std::bit_cast<std::uint64_t>(Value.float64Value())));
            case ComptimeValueKind::String:
                return core::hashCombine(Seed, std::hash<std::string>{}(Value.stringValue()));
            case ComptimeValueKind::MetaType:
                return core::hashCombine(Seed, Value.metaTypeValue().Index);
            case ComptimeValueKind::FuncSym:
                {
                    const ComptimeFuncSym Sym = Value.funcSymValue();
                    return core::hashCombine(core::hashCombine(Seed, hir::DefIdHash{}(Sym.FuncDef)), std::hash<const hir::MonomorphKey*>{}(Sym.InstanceKey));
                }
            case ComptimeValueKind::StaticGlobalAddr:
                {
                    const ComptimeGlobalAddr Addr = Value.globalAddrValue();
                    return core::hashCombine(core::hashCombine(Seed, hir::DefIdHash{}(Addr.GlobalDef)), std::hash<const hir::MonomorphKey*>{}(Addr.HostInstance));
                }
            }
            INK_PANIC("invalid constant kind");
        }

        bool equalConstants(const ComptimeValue& Left, const ComptimeValue& Right)
        {
            if (Left.Kind != Right.Kind || Left.Type != Right.Type)
            {
                return false;
            }
            switch (Left.Kind)
            {
            case ComptimeValueKind::Void:
            case ComptimeValueKind::NullPtr:
                return true;
            case ComptimeValueKind::Bool:
                return Left.boolValue() == Right.boolValue();
            case ComptimeValueKind::Char:
                return Left.charValue() == Right.charValue();
            case ComptimeValueKind::SignedInt:
            case ComptimeValueKind::UnsignedInt:
                return Left.intValue() == Right.intValue();
            case ComptimeValueKind::Float32:
                return std::bit_cast<std::uint32_t>(Left.float32Value()) == std::bit_cast<std::uint32_t>(Right.float32Value());
            case ComptimeValueKind::Float64:
                return std::bit_cast<std::uint64_t>(Left.float64Value()) == std::bit_cast<std::uint64_t>(Right.float64Value());
            case ComptimeValueKind::String:
                return Left.stringValue() == Right.stringValue();
            case ComptimeValueKind::MetaType:
                return Left.metaTypeValue() == Right.metaTypeValue();
            case ComptimeValueKind::FuncSym:
                {
                    const ComptimeFuncSym L = Left.funcSymValue();
                    const ComptimeFuncSym R = Right.funcSymValue();
                    return L.FuncDef == R.FuncDef && L.InstanceKey == R.InstanceKey;
                }
            case ComptimeValueKind::StaticGlobalAddr:
                {
                    const ComptimeGlobalAddr L = Left.globalAddrValue();
                    const ComptimeGlobalAddr R = Right.globalAddrValue();
                    return L.GlobalDef == R.GlobalDef && L.HostInstance == R.HostInstance;
                }
            }
            INK_PANIC("invalid constant kind");
        }
    } // namespace

    hir::ConstValId ConstValPool::intern(ComptimeValue Value)
    {
        const auto Hash = constantHash(Value);
        const auto [First, Last] = ByHash.equal_range(Hash);
        for (auto It = First; It != Last; ++It)
        {
            if (equalConstants(get(It->second), Value))
            {
                return It->second;
            }
        }
        const hir::ConstValId Id{static_cast<std::uint32_t>(Values.size())};
        Values.push_back(std::move(Value));
        ByHash.emplace(Hash, Id);
        return Id;
    }

    const ComptimeValue& ConstValPool::get(hir::ConstValId Id) const noexcept
    {
        INK_CHECK(Id.valid() && Id.Index < Values.size());
        return Values[Id.Index];
    }

    std::uint32_t ConstValPool::size() const noexcept
    {
        return static_cast<std::uint32_t>(Values.size());
    }
} // namespace ink::sema
