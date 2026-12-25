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
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::Void;
        Value.Type = Type;
        return Value;
    }

    ComptimeValue ComptimeValue::makeBool(hir::TypeId Type, bool BoolValue) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::Bool;
        Value.Type = Type;
        Value.BoolVal = BoolValue;
        return Value;
    }

    ComptimeValue ComptimeValue::makeChar(hir::TypeId Type, char32_t CharValue) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::Char;
        Value.Type = Type;
        Value.CharVal = CharValue;
        return Value;
    }

    ComptimeValue ComptimeValue::makeSignedInt(hir::TypeId Type, core::IntegerBits IntValue) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::SignedInt;
        Value.Type = Type;
        Value.IntVal = IntValue;
        return Value;
    }

    ComptimeValue ComptimeValue::makeUnsignedInt(hir::TypeId Type, core::IntegerBits IntValue) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::UnsignedInt;
        Value.Type = Type;
        Value.IntVal = IntValue;
        return Value;
    }

    ComptimeValue ComptimeValue::makeUntypedInt(hir::TypeId Type, core::IntegerBits IntValue) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::UntypedInt;
        Value.Type = Type;
        Value.IntVal = IntValue;
        return Value;
    }

    ComptimeValue ComptimeValue::makeFloat32(hir::TypeId Type, float FloatValue) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::Float32;
        Value.Type = Type;
        Value.Float32Val = FloatValue;
        return Value;
    }

    ComptimeValue ComptimeValue::makeFloat64(hir::TypeId Type, double FloatValue) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::Float64;
        Value.Type = Type;
        Value.Float64Val = FloatValue;
        return Value;
    }

    ComptimeValue ComptimeValue::makeUntypedFloat(hir::TypeId Type, double FloatValue, std::string OriginalLiteral, bool IsSingleLiteral)
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::UntypedFloat;
        Value.Type = Type;
        Value.UntypedFloatVal = ComptimeFloatPayload{FloatValue, std::move(OriginalLiteral), IsSingleLiteral};
        return Value;
    }

    ComptimeValue ComptimeValue::makeString(hir::TypeId Type, std::string StringValue)
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::String;
        Value.Type = Type;
        Value.StringVal = std::move(StringValue);
        return Value;
    }

    ComptimeValue ComptimeValue::makeNullPtr(hir::TypeId Type) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::NullPtr;
        Value.Type = Type;
        return Value;
    }

    ComptimeValue ComptimeValue::makeMetaType(hir::TypeId Type, hir::TypeId TargetType) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::MetaType;
        Value.Type = Type;
        Value.MetaTypeVal = TargetType;
        return Value;
    }

    ComptimeValue ComptimeValue::makeFuncSym(hir::TypeId Type, hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::FuncSym;
        Value.Type = Type;
        Value.FuncSymVal = ComptimeFuncSym{FuncDef, InstanceKey};
        return Value;
    }

    ComptimeValue ComptimeValue::makeGlobalAddr(hir::TypeId Type, hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance) noexcept
    {
        ComptimeValue Value;
        Value.Kind = ComptimeValueKind::StaticGlobalAddr;
        Value.Type = Type;
        Value.GlobalAddrVal = ComptimeGlobalAddr{GlobalDef, HostInstance};
        return Value;
    }

    namespace
    {
        // Untyped floating literals still need their original spelling for
        // contextual conversion. Typed floats compare exactly, including -0.
        std::size_t constantHash(const ComptimeValue& Value)
        {
            const auto Seed = core::hashCombine(Value.Type.Index, static_cast<std::size_t>(Value.Kind));
            switch (Value.Kind)
            {
            case ComptimeValueKind::Void:
            case ComptimeValueKind::NullPtr:
                return Seed;
            case ComptimeValueKind::Bool:
                return core::hashCombine(Seed, Value.BoolVal);
            case ComptimeValueKind::Char:
                return core::hashCombine(Seed, Value.CharVal);
            case ComptimeValueKind::SignedInt:
            case ComptimeValueKind::UnsignedInt:
            case ComptimeValueKind::UntypedInt:
                return core::hashCombine(Seed, Value.IntVal.hash());
            case ComptimeValueKind::Float32:
                return core::hashCombine(Seed, std::bit_cast<std::uint32_t>(Value.Float32Val));
            case ComptimeValueKind::Float64:
                return core::hashCombine(Seed, std::hash<std::uint64_t>{}(std::bit_cast<std::uint64_t>(Value.Float64Val)));
            case ComptimeValueKind::UntypedFloat:
                return core::hashCombine(core::hashCombine(Seed, std::hash<std::string>{}(Value.UntypedFloatVal.OriginalLiteral)), std::hash<std::uint64_t>{}(std::bit_cast<std::uint64_t>(Value.UntypedFloatVal.Value)));
            case ComptimeValueKind::String:
                return core::hashCombine(Seed, std::hash<std::string>{}(Value.StringVal));
            case ComptimeValueKind::MetaType:
                return core::hashCombine(Seed, Value.MetaTypeVal.Index);
            case ComptimeValueKind::FuncSym:
                return core::hashCombine(core::hashCombine(Seed, hir::DefIdHash{}(Value.FuncSymVal.FuncDef)), std::hash<const hir::MonomorphKey*>{}(Value.FuncSymVal.InstanceKey));
            case ComptimeValueKind::StaticGlobalAddr:
                return core::hashCombine(core::hashCombine(Seed, hir::DefIdHash{}(Value.GlobalAddrVal.GlobalDef)), std::hash<const hir::MonomorphKey*>{}(Value.GlobalAddrVal.HostInstance));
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
                return Left.BoolVal == Right.BoolVal;
            case ComptimeValueKind::Char:
                return Left.CharVal == Right.CharVal;
            case ComptimeValueKind::SignedInt:
            case ComptimeValueKind::UnsignedInt:
            case ComptimeValueKind::UntypedInt:
                return Left.IntVal == Right.IntVal;
            case ComptimeValueKind::Float32:
                return std::bit_cast<std::uint32_t>(Left.Float32Val) == std::bit_cast<std::uint32_t>(Right.Float32Val);
            case ComptimeValueKind::Float64:
                return std::bit_cast<std::uint64_t>(Left.Float64Val) == std::bit_cast<std::uint64_t>(Right.Float64Val);
            case ComptimeValueKind::UntypedFloat:
                return Left.UntypedFloatVal.IsSingleLiteral == Right.UntypedFloatVal.IsSingleLiteral && Left.UntypedFloatVal.OriginalLiteral == Right.UntypedFloatVal.OriginalLiteral && std::bit_cast<std::uint64_t>(Left.UntypedFloatVal.Value) == std::bit_cast<std::uint64_t>(Right.UntypedFloatVal.Value);
            case ComptimeValueKind::String:
                return Left.StringVal == Right.StringVal;
            case ComptimeValueKind::MetaType:
                return Left.MetaTypeVal == Right.MetaTypeVal;
            case ComptimeValueKind::FuncSym:
                return Left.FuncSymVal.FuncDef == Right.FuncSymVal.FuncDef && Left.FuncSymVal.InstanceKey == Right.FuncSymVal.InstanceKey;
            case ComptimeValueKind::StaticGlobalAddr:
                return Left.GlobalAddrVal.GlobalDef == Right.GlobalAddrVal.GlobalDef && Left.GlobalAddrVal.HostInstance == Right.GlobalAddrVal.HostInstance;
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
