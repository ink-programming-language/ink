#include "ink/sema/comptime/comptime_value.h"

#include "ink/core/support/core_define.h"
#include "ink/core/support/hash.h"
#include "ink/sema/session/sema_session.h"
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
        return makeFloat32Bits(Type, std::bit_cast<std::uint32_t>(FloatValue));
    }

    ComptimeValue ComptimeValue::makeFloat64(hir::TypeId Type, double FloatValue) noexcept
    {
        return makeFloat64Bits(Type, std::bit_cast<std::uint64_t>(FloatValue));
    }

    ComptimeValue ComptimeValue::makeFloat32Bits(hir::TypeId Type, std::uint32_t Bits) noexcept
    {
        ComptimeValue Value{ComptimeValueKind::Float32, Type, std::bit_cast<float>(Bits)};
        Value.Float32Bits = Bits;
        return Value;
    }

    ComptimeValue ComptimeValue::makeFloat64Bits(hir::TypeId Type, std::uint64_t Bits) noexcept
    {
        ComptimeValue Value{ComptimeValueKind::Float64, Type, std::bit_cast<double>(Bits)};
        Value.Float64Bits = Bits;
        return Value;
    }

    ComptimeValue ComptimeValue::makeUntypedFloatLiteral(hir::TypeId Type, std::string RawText)
    {
        return ComptimeValue{ComptimeValueKind::UntypedFloatLiteral, Type, std::move(RawText)};
    }

    ComptimeValue ComptimeValue::makeString(hir::TypeId Type, std::string StringValue)
    {
        return ComptimeValue{ComptimeValueKind::String, Type, std::move(StringValue)};
    }

    ComptimeValue ComptimeValue::makeReadonlyBlobString(hir::TypeId Type, std::uint32_t BlobId, std::string Text)
    {
        ComptimeValue Value{ComptimeValueKind::String, Type, std::move(Text)};
        Value.BlobOrFragmentId = BlobId;
        Value.IsDynamicStringHeap = false;
        Value.IsReadonly = true;
        return Value;
    }

    ComptimeValue ComptimeValue::makeDynamicString(hir::TypeId Type, std::uint32_t HeapAllocId)
    {
        ComptimeValue Value{ComptimeValueKind::String, Type, std::string{}};
        Value.IsDynamicStringHeap = true;
        Value.DynamicStringAllocId = HeapAllocId;
        return Value;
    }

    ComptimeValue ComptimeValue::makeNullPtr(hir::TypeId Type) noexcept
    {
        ComptimeValue Value{ComptimeValueKind::NullPtr, Type, std::monostate{}};
        Value.PtrPayload = ConstPtrVal::makeNull(true);
        return Value;
    }

    ComptimeValue ComptimeValue::makeMetaType(hir::TypeId Type, hir::TypeId TargetType) noexcept
    {
        return ComptimeValue{ComptimeValueKind::MetaType, Type, TargetType};
    }

    ComptimeValue ComptimeValue::makeRuntimeTypeInfo(hir::TypeId Type, hir::TypeId TargetType) noexcept
    {
        return ComptimeValue{ComptimeValueKind::RuntimeTypeInfoVal, Type, TargetType};
    }

    ComptimeValue ComptimeValue::makeCodeFragment(hir::TypeId Type, std::uint32_t FragmentIndex) noexcept
    {
        ComptimeValue Value{ComptimeValueKind::CodeFragment, Type, std::monostate{}};
        Value.BlobOrFragmentId = FragmentIndex;
        return Value;
    }

    ComptimeValue ComptimeValue::makeAttrInfoHandle(hir::TypeId Type, std::uint32_t AttrSlotId) noexcept
    {
        ComptimeValue Value{ComptimeValueKind::AttrInfoHandle, Type, std::monostate{}};
        Value.HiddenAttrRecordSlotId = AttrSlotId;
        return Value;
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

    ComptimeValue ComptimeValue::makePointer(hir::TypeId Type, ConstPtrVal Ptr)
    {
        ComptimeValue Value{ComptimeValueKind::Pointer, Type, std::monostate{}};
        Value.PtrPayload = std::move(Ptr);
        return Value;
    }

    ComptimeValue ComptimeValue::makeSliceView(hir::TypeId Type, ConstPtrVal BasePtr, std::uint64_t Length)
    {
        ComptimeValue Value{ComptimeValueKind::SliceView, Type, std::monostate{}};
        Value.PtrPayload = std::move(BasePtr);
        Value.SliceLen = Length;
        return Value;
    }

    ComptimeValue ComptimeValue::makeFuncValue(hir::TypeId Type, ConstPtrVal EntryPtr, ConstPtrVal EnvPtr, std::shared_ptr<ComptimeValue> InlineEnv)
    {
        ComptimeValue Value{ComptimeValueKind::FuncValue, Type, std::monostate{}};
        Value.PtrPayload = std::move(EntryPtr);
        Value.ClosureEnvPtr = std::move(EnvPtr);
        Value.InlineClosureEnv = std::move(InlineEnv);
        return Value;
    }

    ComptimeValue ComptimeValue::makeUninitialized(hir::TypeId Type) noexcept
    {
        return ComptimeValue{ComptimeValueKind::Uninitialized, Type, std::monostate{}};
    }

    ComptimeValue ComptimeValue::makeAggregate(hir::TypeId Type, std::vector<ComptimeValue> Elements)
    {
        return ComptimeValue{ComptimeValueKind::Aggregate, Type, std::monostate{}, std::move(Elements)};
    }

    ComptimeValue ComptimeValue::makePackedAggregate(hir::TypeId Type, std::shared_ptr<const std::vector<std::uint8_t>> PackedBytes)
    {
        ComptimeValue Value{ComptimeValueKind::Aggregate, Type, std::monostate{}};
        Value.PackedElements = std::move(PackedBytes);
        return Value;
    }

    ComptimeValue ComptimeValue::makeRepeatedArray(hir::TypeId Type, ComptimeValue Element)
    {
        auto Result = makeAggregate(Type, {});
        Result.IsArrayRepeat = true;
        Result.Elements.push_back(std::move(Element));
        return Result;
    }

    ComptimeValue ComptimeValue::makeOptional(const SemaSession& Session, hir::TypeId Type, std::optional<ComptimeValue> Payload)
    {
        using Rep = OptionalRepresentation;
        const auto& Types = Session.typeTable();
        const auto* Info = Session.layoutTable().findNominalInfo(Type);
        // Reflection can synthesize a purely compile-time optional before instance
        // expansion. Preserve the union and its active arm even without a layout.
        const auto StorageType = Info && Info->Fields.size() == Rep::FieldCount ? Info->Fields[Rep::Storage].FieldType : hir::TypeId{};
        std::vector<ComptimeValue> Fields(Rep::FieldCount);
        Fields[Rep::Engaged] = makeBool(Types.builtinBool(), Payload.has_value());
        Fields[Rep::Storage] = Payload ? makeUnion(StorageType, Rep::Item, std::move(*Payload)) : makeUnion(StorageType, Rep::Empty, makeUnsignedInt(Types.builtinInt(8U, hir::Signedness::Unsigned), *core::IntegerBits::fromUnsigned(8U, 0U)));
        return makeAggregate(Type, std::move(Fields));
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
        std::size_t hashPtrPosition(const PtrPosition& Pos) noexcept
        {
            auto Hash = core::hashCombine(static_cast<std::size_t>(Pos.UsesLogicalSlot), static_cast<std::size_t>(Pos.IsRawOffset));
            Hash = core::hashCombine(Hash, std::hash<std::uint64_t>{}(Pos.ByteOffset));
            Hash = core::hashCombine(Hash, std::hash<std::uint64_t>{}(Pos.SlotIndex));
            Hash = core::hashCombine(Hash, std::hash<std::uint64_t>{}(Pos.InnerByteOffset));
            for (const auto Step : Pos.SubobjectPath)
            {
                Hash = core::hashCombine(Hash, std::hash<std::uint64_t>{}(Step));
            }
            return Hash;
        }

        // Canonical pointer hash ignores transient borrow-chain generations.
        std::size_t hashConstPtr(const ConstPtrVal& Ptr) noexcept
        {
            if (Ptr.isNull())
            {
                return core::hashCombine(static_cast<std::size_t>(PtrOriginKind::Null), static_cast<std::size_t>(Ptr.IsReadonly));
            }
            auto Hash = core::hashCombine(static_cast<std::size_t>(Ptr.Origin), static_cast<std::size_t>(Ptr.AllocOrBlobId));
            Hash = core::hashCombine(Hash, hir::DefIdHash{}(Ptr.TargetSymbolDef));
            Hash = core::hashCombine(Hash, std::hash<const hir::MonomorphKey*>{}(Ptr.TargetInstance));
            if (Ptr.ClosureEntry)
            {
                Hash = core::hashCombine(Hash, Ptr.ClosureEntry->ClosureType.Index);
                Hash = core::hashCombine(Hash, Ptr.ClosureEntry->TargetFuncType.Index);
            }
            Hash = core::hashCombine(Hash, Ptr.TargetInterfaceType.Index);
            Hash = core::hashCombine(Hash, Ptr.InterfaceImplType.Index);
            Hash = core::hashCombine(Hash, Ptr.StaticClassViewType.Index);
            Hash = core::hashCombine(Hash, hashPtrPosition(Ptr.Position));
            return core::hashCombine(Hash, static_cast<std::size_t>(Ptr.IsReadonly));
        }

        bool equalConstPtr(const ConstPtrVal& Left, const ConstPtrVal& Right) noexcept
        {
            if (Left.isNull() && Right.isNull())
            {
                return Left.IsReadonly == Right.IsReadonly;
            }
            return Left.Origin == Right.Origin && Left.AllocOrBlobId == Right.AllocOrBlobId && Left.TargetSymbolDef == Right.TargetSymbolDef && Left.TargetInstance == Right.TargetInstance && Left.ClosureEntry == Right.ClosureEntry && Left.TargetInterfaceType == Right.TargetInterfaceType && Left.InterfaceImplType == Right.InterfaceImplType && Left.StaticClassViewType == Right.StaticClassViewType && Left.Position == Right.Position && Left.IsReadonly == Right.IsReadonly && Left.IsNull == Right.IsNull;
        }

        std::size_t hashHiddenIdentity(const ComptimeValue& Value) noexcept
        {
            auto Hash = core::hashCombine(Value.DynamicClassType.Index, Value.HiddenAttrRecordSlotId);
            Hash = core::hashCombine(Hash, Value.HiddenStageViewIndex.value_or(ComptimeValue::InvalidIndex));
            Hash = core::hashCombine(Hash, hir::DefIdHash{}(Value.HiddenBoundMemberDef));
            Hash = core::hashCombine(Hash, Value.HiddenBoundOwnerType.Index);
            return core::hashCombine(Hash, std::hash<const hir::MonomorphKey*>{}(Value.HiddenBoundMemberInstance));
        }

        bool equalHiddenIdentity(const ComptimeValue& Left, const ComptimeValue& Right) noexcept
        {
            return Left.DynamicClassType == Right.DynamicClassType && Left.HiddenStageViewIndex == Right.HiddenStageViewIndex && Left.HiddenAttrRecordSlotId == Right.HiddenAttrRecordSlotId && Left.HiddenBoundMemberDef == Right.HiddenBoundMemberDef && Left.HiddenBoundOwnerType == Right.HiddenBoundOwnerType && Left.HiddenBoundMemberInstance == Right.HiddenBoundMemberInstance;
        }

        // Typed floats compare bitwise so -0.0 and +0.0 remain distinct.
        // Hidden bindings, stage views, and attribute slots are part of canonical identity.
        std::size_t constantHash(const ComptimeValue& Value)
        {
            const auto Seed = core::hashCombine(core::hashCombine(Value.Type.Index, static_cast<std::size_t>(Value.Kind)), hashHiddenIdentity(Value));
            switch (Value.Kind)
            {
            case ComptimeValueKind::Aggregate:
            case ComptimeValueKind::Union:
                {
                    auto Hash = core::hashCombine(core::hashCombine(Seed, Value.ActiveUnionFieldIndex), Value.IsArrayRepeat);
                    if (Value.PackedElements)
                    {
                        const std::string_view View(reinterpret_cast<const char*>(Value.PackedElements->data()), Value.PackedElements->size());
                        Hash = core::hashCombine(Hash, std::hash<std::string_view>{}(View));
                    }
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
                return core::hashCombine(Seed, Value.Float32Bits);
            case ComptimeValueKind::Float64:
                return core::hashCombine(Seed, std::hash<std::uint64_t>{}(Value.Float64Bits));
            case ComptimeValueKind::String:
            case ComptimeValueKind::UntypedFloatLiteral:
                return core::hashCombine(Seed, std::hash<std::string>{}(Value.stringValue()));
            case ComptimeValueKind::MetaType:
            case ComptimeValueKind::RuntimeTypeInfoVal:
                return core::hashCombine(Seed, Value.metaTypeValue().Index);
            case ComptimeValueKind::CodeFragment:
                return core::hashCombine(Seed, Value.BlobOrFragmentId);
            case ComptimeValueKind::AttrInfoHandle:
                return Seed;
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
            case ComptimeValueKind::Pointer:
                return core::hashCombine(Seed, hashConstPtr(Value.PtrPayload));
            case ComptimeValueKind::SliceView:
                return core::hashCombine(core::hashCombine(Seed, hashConstPtr(Value.PtrPayload)), std::hash<std::uint64_t>{}(Value.SliceLen));
            case ComptimeValueKind::FuncValue:
                {
                    auto Hash = core::hashCombine(core::hashCombine(Seed, hashConstPtr(Value.PtrPayload)), hashConstPtr(Value.ClosureEnvPtr));
                    if (Value.InlineClosureEnv)
                    {
                        Hash = core::hashCombine(Hash, constantHash(*Value.InlineClosureEnv));
                    }
                    return Hash;
                }
            }
            INK_PANIC("invalid constant kind");
        }

        bool equalConstants(const ComptimeValue& Left, const ComptimeValue& Right)
        {
            INK_RETURN_IF(Left.Kind != Right.Kind || Left.Type != Right.Type || !equalHiddenIdentity(Left, Right), false);
            switch (Left.Kind)
            {
            case ComptimeValueKind::Aggregate:
            case ComptimeValueKind::Union:
                {
                    const bool SamePacked = static_cast<bool>(Left.PackedElements) == static_cast<bool>(Right.PackedElements) && (!Left.PackedElements || *Left.PackedElements == *Right.PackedElements);
                    return SamePacked && Left.IsArrayRepeat == Right.IsArrayRepeat && Left.ActiveUnionFieldIndex == Right.ActiveUnionFieldIndex && std::ranges::equal(Left.Elements, Right.Elements, equalConstants);
                }
            case ComptimeValueKind::Uninitialized:
            case ComptimeValueKind::Void:
            case ComptimeValueKind::NullPtr:
            case ComptimeValueKind::AttrInfoHandle:
                return true;
            case ComptimeValueKind::Bool:
                return Left.boolValue() == Right.boolValue();
            case ComptimeValueKind::Char:
                return Left.charValue() == Right.charValue();
            case ComptimeValueKind::SignedInt:
            case ComptimeValueKind::UnsignedInt:
                return Left.intValue() == Right.intValue();
            case ComptimeValueKind::Float32:
                return Left.Float32Bits == Right.Float32Bits;
            case ComptimeValueKind::Float64:
                return Left.Float64Bits == Right.Float64Bits;
            case ComptimeValueKind::String:
            case ComptimeValueKind::UntypedFloatLiteral:
                return Left.stringValue() == Right.stringValue();
            case ComptimeValueKind::MetaType:
            case ComptimeValueKind::RuntimeTypeInfoVal:
                return Left.metaTypeValue() == Right.metaTypeValue();
            case ComptimeValueKind::CodeFragment:
                return Left.BlobOrFragmentId == Right.BlobOrFragmentId;
            case ComptimeValueKind::FuncSym:
                return Left.funcSymValue() == Right.funcSymValue();
            case ComptimeValueKind::ClosureEntry:
                return Left.closureEntryValue() == Right.closureEntryValue();
            case ComptimeValueKind::StaticGlobalAddr:
                return Left.globalAddrValue() == Right.globalAddrValue();
            case ComptimeValueKind::StaticGlobalSlice:
                return Left.globalSliceValue() == Right.globalSliceValue();
            case ComptimeValueKind::Pointer:
                return equalConstPtr(Left.PtrPayload, Right.PtrPayload);
            case ComptimeValueKind::SliceView:
                return Left.SliceLen == Right.SliceLen && equalConstPtr(Left.PtrPayload, Right.PtrPayload);
            case ComptimeValueKind::FuncValue:
                {
                    const bool SameInline = static_cast<bool>(Left.InlineClosureEnv) == static_cast<bool>(Right.InlineClosureEnv) && (!Left.InlineClosureEnv || equalConstants(*Left.InlineClosureEnv, *Right.InlineClosureEnv));
                    return SameInline && equalConstPtr(Left.PtrPayload, Right.PtrPayload) && equalConstPtr(Left.ClosureEnvPtr, Right.ClosureEnvPtr);
                }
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
            if (Type.Kind == hir::SemTypeKind::Array && !Item.PackedElements)
            {
                INK_RETURN_IF(Item.Kind != ComptimeValueKind::Aggregate || Item.Elements.size() != (Item.IsArrayRepeat ? 1U : Type.ArrayCount), false);
            }
            for (auto& Element : Item.Elements)
            {
                INK_RETURN_IF(Type.Kind == hir::SemTypeKind::Array && Element.Type != Type.ElementType, false);
                INK_RETURN_IF(!Self(Element), false);
            }
            if (Type.Kind == hir::SemTypeKind::Array && !Item.IsArrayRepeat && !Item.PackedElements && Item.hasUniformElements())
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
        // Strip transient runtime tracking bits on interned immutable constants.
        Value.ObjectGeneration = 0U;
        Value.InterfaceViewGeneration = 0U;
        Value.UnderStage1Construction = false;
        Value.PendingOuterReady = false;
        Value.PendingOuterTargetAllocId = ComptimeValue::InvalidIndex;
        if (Value.Kind == ComptimeValueKind::String && !Value.IsDynamicStringHeap)
        {
            const auto& Text = Value.stringValue();
            if (Value.BlobOrFragmentId == ComptimeValue::InvalidIndex)
            {
                std::vector<std::uint8_t> Bytes(Text.begin(), Text.end());
                Value.BlobOrFragmentId = internReadonlyBytes(std::move(Bytes));
            }
        }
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

    std::uint32_t ConstValPool::internReadonlyBytes(std::vector<std::uint8_t> Bytes)
    {
        const std::string_view Key(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
        if (const auto Found = ReadonlyBlobDedup.find(Key); Found != ReadonlyBlobDedup.end())
        {
            return Found->second;
        }
        const auto Id = static_cast<std::uint32_t>(ReadonlyBlobs.size());
        ReadonlyBlobs.push_back(std::move(Bytes));
        const auto& Stored = ReadonlyBlobs.back();
        const std::string_view StoredKey(reinterpret_cast<const char*>(Stored.data()), Stored.size());
        ReadonlyBlobDedup.emplace(StoredKey, Id);
        return Id;
    }

    std::span<const std::uint8_t> ConstValPool::getReadonlyBytes(std::uint32_t BlobId) const noexcept
    {
        INK_CHECK(BlobId < ReadonlyBlobs.size());
        return ReadonlyBlobs[BlobId];
    }

    std::uint32_t ConstValPool::readonlyBlobCount() const noexcept
    {
        return static_cast<std::uint32_t>(ReadonlyBlobs.size());
    }

    std::uint32_t ConstValPool::internReadonlySlot(ComptimeReadonlySlot Slot)
    {
        const auto Id = static_cast<std::uint32_t>(ReadonlySlots.size());
        ReadonlySlots.push_back(std::move(Slot));
        return Id;
    }

    std::uint32_t ConstValPool::retainStringBytes(std::uint32_t OriginalAllocId, ComptimeReadonlySlot Slot)
    {
        if (const auto Found = RetainedSlotByAlloc.find(OriginalAllocId); Found != RetainedSlotByAlloc.end())
        {
            return Found->second;
        }
        Slot.OriginalAllocId = OriginalAllocId;
        const auto Id = static_cast<std::uint32_t>(ReadonlySlots.size());
        ReadonlySlots.push_back(std::move(Slot));
        RetainedSlotByAlloc.emplace(OriginalAllocId, Id);
        return Id;
    }

    std::optional<std::uint32_t> ConstValPool::findRetainedStringSlot(std::uint32_t OriginalAllocId) const noexcept
    {
        const auto Found = RetainedSlotByAlloc.find(OriginalAllocId);
        return Found != RetainedSlotByAlloc.end() ? std::optional(Found->second) : std::nullopt;
    }

    const ComptimeReadonlySlot& ConstValPool::getReadonlySlot(std::uint32_t SlotId) const noexcept
    {
        INK_CHECK(SlotId < ReadonlySlots.size());
        return ReadonlySlots[SlotId];
    }

    std::uint32_t ConstValPool::readonlySlotCount() const noexcept
    {
        return static_cast<std::uint32_t>(ReadonlySlots.size());
    }

    std::uint32_t ConstValPool::allocateAttrRecordSlot(ComptimeValue RecordVal)
    {
        RecordVal.IsReadonly = true;
        const auto Id = static_cast<std::uint32_t>(AttrRecordSlots.size());
        AttrRecordSlots.push_back(std::move(RecordVal));
        return Id;
    }

    const ComptimeValue& ConstValPool::getAttrRecordSlot(std::uint32_t SlotId) const noexcept
    {
        INK_CHECK(SlotId < AttrRecordSlots.size());
        return AttrRecordSlots[SlotId];
    }

    std::uint32_t ConstValPool::attrRecordSlotCount() const noexcept
    {
        return static_cast<std::uint32_t>(AttrRecordSlots.size());
    }
} // namespace ink::sema
