#include "ink/sema/comptime/comptime_value.h"

#include "ink/core/support/core_define.h"

#include "ink/core/support/hash.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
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

    ComptimeValue ComptimeValue::makeClosureEntry(hir::TypeId Type, hir::TypeId ClosureType, hir::TypeId TargetFuncType) noexcept
    {
        return ComptimeValue{ComptimeValueKind::ClosureEntry, Type, ComptimeClosureEntry{ClosureType, TargetFuncType}};
    }

    ComptimeValue ComptimeValue::makeGlobalAddr(hir::TypeId Type, hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance, std::uint64_t ByteOffset) noexcept
    {
        return ComptimeValue{ComptimeValueKind::StaticGlobalAddr, Type, ComptimeGlobalAddr{GlobalDef, HostInstance, ByteOffset}};
    }

    ComptimeValue ComptimeValue::makeGlobalSlice(hir::TypeId Type, hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance, std::uint64_t Length, std::uint64_t Offset) noexcept
    {
        return ComptimeValue{ComptimeValueKind::StaticGlobalSlice, Type, ComptimeGlobalSlice{GlobalDef, HostInstance, Length, Offset}};
    }

    ComptimeValue ComptimeValue::makeUninitialized(hir::TypeId Type) noexcept
    {
        return ComptimeValue{ComptimeValueKind::Uninitialized, Type, std::monostate{}};
    }

    ComptimeValue ComptimeValue::makeAggregate(hir::TypeId Type, std::vector<ComptimeValue> Elements)
    {
        return ComptimeValue{ComptimeValueKind::Aggregate, Type, std::monostate{}, std::move(Elements)};
    }

    ComptimeValue ComptimeValue::makeRepeatedArray(hir::TypeId Type, ComptimeValue Element)
    {
        auto Result = makeAggregate(Type, {});
        Result.IsArrayRepeat = true;
        Result.Elements.push_back(std::move(Element));
        return Result;
    }

    ComptimeValue ComptimeValue::makeUnion(hir::TypeId Type, std::uint32_t FieldIndex, ComptimeValue FieldValue)
    {
        ComptimeValue Value{ComptimeValueKind::Union, Type, std::monostate{}};
        Value.ActiveUnionFieldIndex = FieldIndex;
        Value.Elements.push_back(std::move(FieldValue));
        return Value;
    }

    namespace
    {
        // Typed floats compare bitwise so -0.0 and +0.0 remain distinct.
        std::size_t constantHash(const ComptimeValue& Value)
        {
            const auto Seed = core::hashCombine(Value.Type.Index, static_cast<std::size_t>(Value.Kind));
            switch (Value.Kind)
            {
            case ComptimeValueKind::Aggregate:
            case ComptimeValueKind::Union:
                {
                    auto Hash = core::hashCombine(core::hashCombine(Seed, Value.ActiveUnionFieldIndex), Value.IsArrayRepeat);
                    for (const auto& Element : Value.Elements)
                    {
                        Hash = core::hashCombine(Hash, constantHash(Element));
                    }
                    return Hash;
                }
            case ComptimeValueKind::Uninitialized:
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
            case ComptimeValueKind::ClosureEntry:
                {
                    const ComptimeClosureEntry Entry = Value.closureEntryValue();
                    return core::hashCombine(core::hashCombine(Seed, Entry.ClosureType.Index), Entry.TargetFuncType.Index);
                }
            case ComptimeValueKind::StaticGlobalAddr:
                {
                    const ComptimeGlobalAddr Addr = Value.globalAddrValue();
                    const auto Symbol = core::hashCombine(hir::DefIdHash{}(Addr.GlobalDef), std::hash<const hir::MonomorphKey*>{}(Addr.HostInstance));
                    return core::hashCombine(core::hashCombine(Seed, Symbol), std::hash<std::uint64_t>{}(Addr.ByteOffset));
                }
            case ComptimeValueKind::StaticGlobalSlice:
                {
                    const auto Slice = Value.globalSliceValue();
                    const auto Symbol = core::hashCombine(hir::DefIdHash{}(Slice.GlobalDef), std::hash<const hir::MonomorphKey*>{}(Slice.HostInstance));
                    const auto Range = core::hashCombine(std::hash<std::uint64_t>{}(Slice.Length), std::hash<std::uint64_t>{}(Slice.Offset));
                    return core::hashCombine(core::hashCombine(Seed, Symbol), Range);
                }
            }
            INK_PANIC("invalid constant kind");
        }

        bool equalConstants(const ComptimeValue& Left, const ComptimeValue& Right)
        {
            INK_RETURN_IF(Left.Kind != Right.Kind || Left.Type != Right.Type, false);
            switch (Left.Kind)
            {
            case ComptimeValueKind::Aggregate:
            case ComptimeValueKind::Union:
                return Left.IsArrayRepeat == Right.IsArrayRepeat && Left.ActiveUnionFieldIndex == Right.ActiveUnionFieldIndex && std::ranges::equal(Left.Elements, Right.Elements, equalConstants);
            case ComptimeValueKind::Uninitialized:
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
            case ComptimeValueKind::ClosureEntry:
                return Left.closureEntryValue() == Right.closureEntryValue();
            case ComptimeValueKind::StaticGlobalAddr:
                return Left.globalAddrValue() == Right.globalAddrValue();
            case ComptimeValueKind::StaticGlobalSlice:
                return Left.globalSliceValue() == Right.globalSliceValue();
            }
            INK_PANIC("invalid constant kind");
        }
    } // namespace

    bool ComptimeValue::hasUniformElements() const
    {
        return !Elements.empty() && std::all_of(Elements.begin() + 1, Elements.end(), [&](const ComptimeValue& Element)
                                                {
                                                    return equalConstants(Elements.front(), Element);
                                                });
    }

    std::optional<hir::GenericArg> ConstValPool::internValueArgument(const hir::TypeTable& Types, ComptimeValue Value)
    {
        // Normalize physical children bottom-up. A repeated array can have
        // more logical elements than the host could ever materialize.
        const auto Normalize = [&](this auto&& Self, ComptimeValue& Item) -> bool
        {
            INK_RETURN_IF(!Types.contains(Item.Type), false);
            const auto& Type = Types.get(Item.Type);
            INK_RETURN_IF(Item.IsArrayRepeat && (Type.Kind != hir::SemTypeKind::Array || Type.ArrayCount == 0U), false);
            if (Type.Kind == hir::SemTypeKind::Array)
            {
                INK_RETURN_IF(Item.Kind != ComptimeValueKind::Aggregate || Item.Elements.size() != (Item.IsArrayRepeat ? 1U : Type.ArrayCount), false);
            }
            for (auto& Element : Item.Elements)
            {
                INK_RETURN_IF(Type.Kind == hir::SemTypeKind::Array && Element.Type != Type.ElementType, false);
                INK_RETURN_IF(!Self(Element), false);
            }
            if (Type.Kind == hir::SemTypeKind::Array && !Item.IsArrayRepeat && Item.hasUniformElements())
            {
                Item.Elements.resize(1U);
                Item.IsArrayRepeat = true;
            }
            return true;
        };
        INK_RETURN_IF(!Normalize(Value), std::nullopt);
        const auto Type = Value.Type;
        return hir::GenericArg::makeValue(Type, intern(std::move(Value)));
    }

    hir::ConstValId ConstValPool::intern(ComptimeValue Value)
    {
        const auto Hash = constantHash(Value);
        const auto [First, Last] = ByHash.equal_range(Hash);
        for (auto It = First; It != Last; ++It)
        {
            INK_RETURN_IF(equalConstants(get(It->second), Value), It->second);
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
