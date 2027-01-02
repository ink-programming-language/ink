#include "ink/sema/comptime/comptime_alloc_table.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"

#include <algorithm>
#include <bit>
#include <climits>
#include <cstring>
#include <limits>
#include <unordered_set>
#include <utility>

namespace ink::sema
{
    namespace
    {
        // Cap eager dense host backing so synthetic target-sized locals fall back to sparse object slots.
        constexpr std::uint64_t MaxDenseScalarBackingBytes = 128ULL * 1024ULL * 1024ULL;
        constexpr std::uint64_t MaxDenseObjectElements = 1ULL * 1024ULL * 1024ULL;

        template <core::DiagnosticKind Kind, typename... Args>
        core::Diagnostic makeError(core::SourceId Source, core::SourceRange Span, Args&&... Arguments)
        {
            return core::makeDiagnosticBuilder<Kind>(Span, std::forward<Args>(Arguments)...).source(Source).build();
        }

        std::vector<std::uint64_t> fullPathKey(std::uint64_t SlotIdx, std::span<const std::uint64_t> SubPath)
        {
            std::vector<std::uint64_t> Key;
            Key.reserve(1U + SubPath.size());
            Key.push_back(SlotIdx);
            Key.insert(Key.end(), SubPath.begin(), SubPath.end());
            return Key;
        }

        bool isPrefixOf(std::span<const std::uint64_t> Prefix, std::span<const std::uint64_t> Full) noexcept
        {
            return Prefix.size() <= Full.size() && std::equal(Prefix.begin(), Prefix.end(), Full.begin());
        }

        bool implementsInterface(const hir::LayoutTable& Layouts, hir::TypeId ImplType, hir::TypeId InterfaceType) noexcept
        {
            INK_RETURN_IF(ImplType == InterfaceType, true);
            return Layouts.findInterfaceTable(ImplType, InterfaceType) != nullptr;
        }
    } // namespace

    ComptimeAllocTable::ComptimeAllocTable(const hir::TypeTable& Types, const hir::LayoutTable& Layouts, std::uint64_t MaxHeapBytes, std::uint64_t MaxHeapSlots)
        : Types(Types),
          Layouts(Layouts),
          MaxHeapBytes(MaxHeapBytes),
          MaxHeapSlots(MaxHeapSlots)
    {
    }

    std::uint64_t ComptimeAllocTable::allocateGeneration() noexcept
    {
        return NextGeneration++;
    }

    std::uint32_t ComptimeAllocTable::markEvaluationEpoch() const noexcept
    {
        return NextAllocId;
    }

    const ComptimeAllocBlock* ComptimeAllocTable::findBlock(std::uint32_t AllocId) const noexcept
    {
        const auto It = Blocks.find(AllocId);
        return It == Blocks.end() ? nullptr : &It->second;
    }

    ComptimeAllocBlock* ComptimeAllocTable::findMutableBlock(std::uint32_t AllocId) noexcept
    {
        const auto It = Blocks.find(AllocId);
        return It == Blocks.end() ? nullptr : &It->second;
    }

    std::optional<std::uint64_t> ComptimeAllocTable::byteSizeOfType(hir::TypeId Type) const noexcept
    {
        INK_RETURN_IF(!Types.contains(Type), std::nullopt);
        if (const auto* Layout = Layouts.findLayout(Type))
        {
            return Layout->ByteSize;
        }
        const auto& Info = Types.get(Type);
        if (const auto Prim = hir::primitiveLayout(Types, Info, Types.target()))
        {
            return Prim->first;
        }
        if (Info.Kind == hir::SemTypeKind::Slice || Info.Kind == hir::SemTypeKind::String)
        {
            return 2ULL * static_cast<std::uint64_t>(Types.target().pointerByteWidth());
        }
        if (Info.Kind == hir::SemTypeKind::Array)
        {
            const auto Elem = byteSizeOfType(Info.ElementType);
            INK_RETURN_IF(!Elem, std::nullopt);
            INK_RETURN_IF(Info.ArrayCount == 0U, 0ULL);
            INK_RETURN_IF(*Elem > UINT64_MAX / Info.ArrayCount, std::nullopt);
            return *Elem * Info.ArrayCount;
        }
        if (Info.Kind == hir::SemTypeKind::Void)
        {
            return 0ULL;
        }
        return std::nullopt;
    }

    std::optional<std::uint64_t> ComptimeAllocTable::byteAlignOfType(hir::TypeId Type) const noexcept
    {
        INK_RETURN_IF(!Types.contains(Type), std::nullopt);
        if (const auto* Layout = Layouts.findLayout(Type))
        {
            return Layout->ByteAlign;
        }
        const auto& Info = Types.get(Type);
        if (const auto Prim = hir::primitiveLayout(Types, Info, Types.target()))
        {
            return Prim->second;
        }
        if (Info.Kind == hir::SemTypeKind::Slice || Info.Kind == hir::SemTypeKind::String)
        {
            return Types.target().pointerAlignment();
        }
        if (Info.Kind == hir::SemTypeKind::Array)
        {
            return byteAlignOfType(Info.ElementType);
        }
        if (Info.Kind == hir::SemTypeKind::Void)
        {
            return 1ULL;
        }
        return std::nullopt;
    }

    bool ComptimeAllocTable::isScalarType(hir::TypeId Type) const noexcept
    {
        INK_RETURN_IF(!Types.contains(Type), false);
        const auto& Info = Types.get(Type);
        switch (Info.Kind)
        {
        case hir::SemTypeKind::Bool:
        case hir::SemTypeKind::Char:
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
        case hir::SemTypeKind::ISize:
        case hir::SemTypeKind::USize:
        case hir::SemTypeKind::Float32:
        case hir::SemTypeKind::Float64:
            return true;
        default:
            return false;
        }
    }

    bool ComptimeAllocTable::isScalarRegionType(hir::TypeId Type, hir::TypeId& OutLeafType, std::uint64_t& OutLeafBytes, std::uint64_t& OutLeafCount) const noexcept
    {
        OutLeafCount = 1U;
        hir::TypeId Cur = Type;
        while (Types.contains(Cur) && Types.get(Cur).Kind == hir::SemTypeKind::Array)
        {
            const auto& Arr = Types.get(Cur);
            INK_RETURN_IF(Arr.ArrayCount == 0U || (OutLeafCount > 0U && Arr.ArrayCount > UINT64_MAX / OutLeafCount), false);
            OutLeafCount *= Arr.ArrayCount;
            Cur = Arr.ElementType;
        }
        INK_RETURN_IF(!isScalarType(Cur), false);
        const auto LeafSize = byteSizeOfType(Cur);
        INK_RETURN_IF(!LeafSize || *LeafSize == 0U, false);
        OutLeafType = Cur;
        OutLeafBytes = *LeafSize;
        return true;
    }

    bool ComptimeAllocTable::decodeScalarBytes(hir::TypeId Type, std::span<const std::uint8_t> Bytes, ComptimeValue& Out) const noexcept
    {
        INK_RETURN_IF(!Types.contains(Type), false);
        const auto& Info = Types.get(Type);
        const auto Expected = byteSizeOfType(Type);
        INK_RETURN_IF(!Expected || Bytes.size() < *Expected || *Expected == 0U || *Expected > 8U, false);
        const bool LittleEndian = Types.target().byteOrder() == target::ByteOrder::LittleEndian;
        std::uint64_t Raw = 0U;
        for (std::size_t I = 0; I < *Expected; ++I)
        {
            const std::size_t Shift = (LittleEndian ? I : (*Expected - 1U - I)) * CHAR_BIT;
            Raw |= static_cast<std::uint64_t>(Bytes[I]) << Shift;
        }
        switch (Info.Kind)
        {
        case hir::SemTypeKind::Bool:
            Out = ComptimeValue::makeBool(Type, (Raw & 1U) != 0U);
            return true;
        case hir::SemTypeKind::Char:
            Out = ComptimeValue::makeChar(Type, static_cast<char32_t>(Raw));
            return true;
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::ISize:
            {
                const auto Width = hir::integerBitWidth(Info, Types.target());
                auto Bits = core::IntegerBits::fromUnsigned(Width, Raw);
                INK_RETURN_IF(!Bits, false);
                Out = ComptimeValue::makeSignedInt(Type, std::move(*Bits));
                return true;
            }
        case hir::SemTypeKind::UInt:
        case hir::SemTypeKind::USize:
            {
                const auto Width = hir::integerBitWidth(Info, Types.target());
                auto Bits = core::IntegerBits::fromUnsigned(Width, Raw);
                INK_RETURN_IF(!Bits, false);
                Out = ComptimeValue::makeUnsignedInt(Type, std::move(*Bits));
                return true;
            }
        case hir::SemTypeKind::Float32:
            Out = ComptimeValue::makeFloat32Bits(Type, static_cast<std::uint32_t>(Raw));
            return true;
        case hir::SemTypeKind::Float64:
            Out = ComptimeValue::makeFloat64Bits(Type, Raw);
            return true;
        default:
            return false;
        }
    }

    bool ComptimeAllocTable::encodeScalarBytes(const ComptimeValue& Value, std::span<std::uint8_t> OutBytes) const noexcept
    {
        INK_RETURN_IF(!Types.contains(Value.Type), false);
        const auto Expected = byteSizeOfType(Value.Type);
        INK_RETURN_IF(!Expected || OutBytes.size() < *Expected || *Expected == 0U || *Expected > 8U, false);
        std::uint64_t Raw = 0U;
        switch (Value.Kind)
        {
        case ComptimeValueKind::Bool:
            Raw = Value.boolValue() ? 1U : 0U;
            break;
        case ComptimeValueKind::Char:
            Raw = static_cast<std::uint64_t>(Value.charValue());
            break;
        case ComptimeValueKind::SignedInt:
        case ComptimeValueKind::UnsignedInt:
            {
                const auto Bits = Value.intValue().tryGetUInt64();
                INK_RETURN_IF(!Bits, false);
                Raw = *Bits;
                break;
            }
        case ComptimeValueKind::Float32:
            Raw = Value.Float32Bits;
            break;
        case ComptimeValueKind::Float64:
            Raw = Value.Float64Bits;
            break;
        default:
            return false;
        }
        const bool LittleEndian = Types.target().byteOrder() == target::ByteOrder::LittleEndian;
        for (std::size_t I = 0; I < *Expected; ++I)
        {
            const std::size_t Shift = (LittleEndian ? I : (*Expected - 1U - I)) * CHAR_BIT;
            OutBytes[I] = static_cast<std::uint8_t>((Raw >> Shift) & 0xFFU);
        }
        return true;
    }

    bool ComptimeAllocTable::computeScalarLinearIndex(const ComptimeAllocBlock& Block, std::uint64_t SlotIdx, std::span<const std::uint64_t> SubPath, std::uint64_t& OutLeafIndex) const noexcept
    {
        INK_RETURN_IF(!Block.IsScalarRegion || SlotIdx >= Block.Capacity, false);
        std::uint64_t Linear = SlotIdx * Block.ScalarLeafCountPerElem;
        hir::TypeId Cur = Block.ElementType;
        std::uint64_t Stride = Block.ScalarLeafCountPerElem;
        for (const std::uint64_t Step : SubPath)
        {
            INK_RETURN_IF(!Types.contains(Cur) || Types.get(Cur).Kind != hir::SemTypeKind::Array, false);
            const auto& Arr = Types.get(Cur);
            INK_RETURN_IF(Arr.ArrayCount == 0U || Step >= Arr.ArrayCount, false);
            Stride /= Arr.ArrayCount;
            Linear += Step * Stride;
            Cur = Arr.ElementType;
        }
        // A singleton array has stride one too, but still requires aggregate encoding.
        INK_RETURN_IF(Stride != 1U || Cur != Block.ScalarLeafType, false);
        OutLeafIndex = Linear;
        return true;
    }

    std::uint32_t ComptimeAllocTable::allocateLocalSlot(hir::TypeId Type, bool IsReadonly, core::SourceId Source, core::SourceRange Span)
    {
        const auto Id = NextAllocId;
        ComptimeAllocBlock Block;
        Block.AllocId = Id;
        Block.OwnerEpoch = Id;
        Block.Origin = PtrOriginKind::ComptimeLocal;
        Block.AllocKind = ComptimeAllocKind::LocalSlot;
        Block.ElementType = Type;
        Block.Capacity = 1U;
        Block.RootGeneration = allocateGeneration();
        Block.IsReadonly = IsReadonly;
        Block.AllocSource = Source;
        Block.AllocSpan = Span;
        const bool ComptimeOnly = Types.contains(Type) && (!Types.requiresTargetLayout(Type) || hir::hasTypeFlag(Types.get(Type).Flags, hir::TypeFlags::IsComptimeOnly));
        Block.IsLogicalSlotStorage = ComptimeOnly;
        if (!ComptimeOnly)
        {
            Block.ElementByteSize = byteSizeOfType(Type).value_or(0U);
            hir::TypeId LeafType;
            std::uint64_t LeafBytes = 0U;
            std::uint64_t LeafCount = 0U;
            if (isScalarRegionType(Type, LeafType, LeafBytes, LeafCount) && LeafCount <= MaxDenseScalarBackingBytes / LeafBytes)
            {
                Block.IsScalarRegion = true;
                Block.ScalarLeafType = LeafType;
                Block.ScalarLeafBytes = LeafBytes;
                Block.ScalarLeafCountPerElem = LeafCount;
                Block.ScalarBytes.assign(static_cast<std::size_t>(LeafCount * LeafBytes), 0U);
                Block.InitBitmap.assign(static_cast<std::size_t>(LeafCount), false);
            }
            else
            {
                Block.InitBitmap.assign(1U, false);
            }
        }
        else
        {
            Block.InitBitmap.assign(1U, false);
        }
        Blocks.emplace(Id, std::move(Block));
        ++NextAllocId;
        return Id;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::releaseLocalSlot(std::uint32_t AllocId, core::SourceId Source, core::SourceRange Span)
    {
        auto* Block = findMutableBlock(AllocId);
        if (!Block || Block->AllocKind != ComptimeAllocKind::LocalSlot)
        {
            return makeError<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeAllocTable::releaseLocalSlot", "invalid or already released local slot");
        }
        Blocks.erase(AllocId);
        return std::nullopt;
    }

    std::expected<std::uint32_t, core::Diagnostic> ComptimeAllocTable::allocateHeapBlock(ComptimeAllocKind AllocKind, hir::TypeId ElemType, std::uint64_t Count, core::SourceId Source, core::SourceRange Span)
    {
        const std::uint64_t MaxSignedSize = Types.target().maximumSignedPointerSizeValue();
        const bool IsStringOrClosure = AllocKind == ComptimeAllocKind::DynamicString || AllocKind == ComptimeAllocKind::ClosureEnv;
        const bool IsLogical = !IsStringOrClosure && Types.contains(ElemType) && (!Types.requiresTargetLayout(ElemType) || hir::hasTypeFlag(Types.get(ElemType).Flags, hir::TypeFlags::IsComptimeOnly));

        std::uint64_t ElemSize = 0U;
        std::uint64_t ChargedBytes = 0U;
        if (IsLogical)
        {
            if (Count > MaxSignedSize || Count > MaxHeapSlots || LiveHeapSlots > MaxHeapSlots - Count)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeHeapSlotsExceeded>(Source, Span, MaxHeapSlots));
            }
        }
        else
        {
            if (AllocKind == ComptimeAllocKind::DynamicString)
            {
                ElemSize = 1U;
            }
            else
            {
                const auto Size = byteSizeOfType(ElemType);
                if (!Size)
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeAllocTable::allocateHeapBlock", "missing target layout for heap allocation"));
                }
                ElemSize = *Size;
            }
            if (Count > MaxSignedSize || (ElemSize > 0U && Count > MaxSignedSize / ElemSize))
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeHeapBytesExceeded>(Source, Span, MaxHeapBytes));
            }
            ChargedBytes = Count * ElemSize;
            if (ChargedBytes > MaxHeapBytes || LiveHeapBytes > MaxHeapBytes - ChargedBytes)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeHeapBytesExceeded>(Source, Span, MaxHeapBytes));
            }
        }

        const auto Id = NextAllocId;
        ComptimeAllocBlock Block;
        Block.AllocId = Id;
        Block.OwnerEpoch = Id;
        Block.Origin = PtrOriginKind::ComptimeHeap;
        Block.AllocKind = AllocKind;
        Block.ElementType = ElemType;
        Block.Capacity = Count;
        Block.ElementByteSize = ElemSize;
        Block.ChargedBytes = ChargedBytes;
        Block.RootGeneration = allocateGeneration();
        Block.IsLogicalSlotStorage = IsLogical;
        Block.AllocSource = Source;
        Block.AllocSpan = Span;

        if (!IsLogical)
        {
            LiveHeapBytes += ChargedBytes;
            hir::TypeId LeafType;
            std::uint64_t LeafBytes = 0U;
            std::uint64_t LeafCount = 0U;
            if (Count > 0U && isScalarRegionType(ElemType, LeafType, LeafBytes, LeafCount) && LeafCount <= UINT64_MAX / Count && (Count * LeafCount) <= MaxDenseScalarBackingBytes / LeafBytes)
            {
                Block.IsScalarRegion = true;
                Block.ScalarLeafType = LeafType;
                Block.ScalarLeafBytes = LeafBytes;
                Block.ScalarLeafCountPerElem = LeafCount;
                Block.ScalarBytes.assign(static_cast<std::size_t>(Count * LeafCount * LeafBytes), 0U);
                Block.InitBitmap.assign(static_cast<std::size_t>(Count * LeafCount), false);
            }
            else if (Count <= MaxDenseObjectElements)
            {
                Block.InitBitmap.assign(static_cast<std::size_t>(Count), false);
            }
        }
        else
        {
            LiveHeapSlots += Count;
            if (Count <= MaxDenseObjectElements)
            {
                Block.InitBitmap.assign(static_cast<std::size_t>(Count), false);
            }
        }

        UnsealedHeapBlocks.insert(Id);
        Blocks.emplace(Id, std::move(Block));
        ++NextAllocId;
        return Id;
    }

    std::expected<std::uint32_t, core::Diagnostic> ComptimeAllocTable::allocateDynamicString(std::string_view Utf8Bytes, core::SourceId Source, core::SourceRange Span)
    {
        const auto U8 = Types.builtinInt(8U, hir::Signedness::Unsigned);
        auto Alloc = allocateHeapBlock(ComptimeAllocKind::DynamicString, U8, static_cast<std::uint64_t>(Utf8Bytes.size()), Source, Span);
        if (!Alloc)
        {
            return std::unexpected(std::move(Alloc.error()));
        }
        auto* Block = findMutableBlock(*Alloc);
        Block->IsReadonly = true;
        if (!Utf8Bytes.empty())
        {
            std::memcpy(Block->ScalarBytes.data(), Utf8Bytes.data(), Utf8Bytes.size());
            std::fill(Block->InitBitmap.begin(), Block->InitBitmap.end(), true);
        }
        return *Alloc;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::freeHeapBlock(std::uint32_t AllocId, ComptimeAllocKind ExpectedKind, core::SourceId Source, core::SourceRange Span)
    {
        auto* Block = findMutableBlock(AllocId);
        if (!Block || Block->Origin != PtrOriginKind::ComptimeHeap || Block->AllocKind != ExpectedKind)
        {
            return makeError<core::DiagnosticKind::SemaComptimeInvalidHeapFree>(Source, Span);
        }
        if (ExpectedKind == ComptimeAllocKind::RawBuffer && Types.contains(Block->ElementType) && !hir::hasTypeFlag(Types.get(Block->ElementType).Flags, hir::TypeFlags::HasTrivialDrop))
        {
            for (const auto& [Idx, Val] : Block->ObjectSlots)
            {
                static_cast<void>(Idx);
                if (Val.Kind != ComptimeValueKind::Uninitialized)
                {
                    return makeError<core::DiagnosticKind::SemaComptimeInvalidHeapFree>(Source, Span);
                }
            }
        }
        if (!Block->IsSealedString)
        {
            if (Block->IsLogicalSlotStorage)
            {
                LiveHeapSlots = LiveHeapSlots >= Block->Capacity ? LiveHeapSlots - Block->Capacity : 0U;
            }
            else
            {
                LiveHeapBytes = LiveHeapBytes >= Block->ChargedBytes ? LiveHeapBytes - Block->ChargedBytes : 0U;
            }
        }
        UnsealedHeapBlocks.erase(AllocId);
        Blocks.erase(AllocId);
        return std::nullopt;
    }

    ConstPtrVal ComptimeAllocTable::makeRootPtr(std::uint32_t AllocId, bool IsReadonly)
    {
        auto* Block = findMutableBlock(AllocId);
        INK_CHECK(Block != nullptr);
        ConstPtrVal Ptr;
        Ptr.Origin = Block->Origin;
        Ptr.AllocOrBlobId = AllocId;
        Ptr.IsReadonly = IsReadonly || Block->IsReadonly;
        Ptr.Position.UsesLogicalSlot = Block->IsLogicalSlotStorage;
        Ptr.Position.ByteOffset = 0U;
        Ptr.Position.SlotIndex = 0U;
        Ptr.BorrowChain.push_back(BorrowGenerationHop{AllocId, 0U, Block->RootGeneration});
        if (Block->AllocKind == ComptimeAllocKind::RawBuffer || Block->AllocKind == ComptimeAllocKind::DynamicArray)
        {
            // Buffer/DynamicArray root pointers carry allocation-level provenance so initializing
            // slot 0 in place does not invalidate stepping `base.add(i)` across sibling slots.
            return Ptr;
        }
        if (!Block->IsScalarRegion)
        {
            auto [It, Inserted] = Block->ObjectSlots.try_emplace(0U, ComptimeValue::makeUninitialized(Block->ElementType));
            if (It->second.ObjectGeneration == 0U)
            {
                It->second.ObjectGeneration = allocateGeneration();
            }
            if (It->second.InterfaceViewGeneration == 0U)
            {
                It->second.InterfaceViewGeneration = allocateGeneration();
            }
            Ptr.BorrowChain.push_back(BorrowGenerationHop{AllocId, 0U, It->second.ObjectGeneration});
        }
        else if (Block->Capacity > 0U && Block->ScalarLeafCountPerElem == 1U)
        {
            const auto Key = fullPathKey(0U, {});
            auto [It, Inserted] = Block->BorrowedGenerations.try_emplace(Key, 0U);
            if (Inserted)
            {
                It->second = allocateGeneration();
            }
            Ptr.BorrowChain.push_back(BorrowGenerationHop{AllocId, 0U, It->second});
        }
        return Ptr;
    }

    void ComptimeAllocTable::projectAddress(PtrPosition& Position, hir::TypeId ChildType, std::uint64_t Index, std::uint64_t ByteDelta, std::optional<std::uint64_t> ArrayLength) const
    {
        Position.SubobjectPath.push_back(Index);
        if (!Position.UsesLogicalSlot)
        {
            Position.ByteOffset += ByteDelta;
            return;
        }
        Position.LogicalArrayLength = ArrayLength;
        if (Types.requiresTargetLayout(ChildType) && !hir::hasTypeFlag(Types.get(ChildType).Flags, hir::TypeFlags::IsComptimeOnly))
        {
            Position.UsesLogicalSlot = false;
            Position.ByteDomainType = ChildType;
            Position.ByteDomainDepth = Position.SubobjectPath.size();
            Position.LogicalArrayLength.reset();
            Position.ByteOffset = 0U;
        }
    }

    void ComptimeAllocTable::trackProjectedOwner(ConstPtrVal& Ptr, ComptimeAllocBlock& Block, ComptimeValue& Node)
    {
        // Raw pointers only track the allocation. A projection must include the
        // element lifetime before recording the generation of its subobject.
        if (Node.ObjectGeneration == 0U)
        {
            const auto It = Block.BorrowedGenerations.find(fullPathKey(Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath));
            Node.ObjectGeneration = It == Block.BorrowedGenerations.end() ? allocateGeneration() : It->second;
        }
        if (Ptr.BorrowChain.size() == 1U && Ptr.Position.SubobjectPath.empty())
        {
            Ptr.BorrowChain.push_back(BorrowGenerationHop{Ptr.AllocOrBlobId, Ptr.Position.SlotIndex, Node.ObjectGeneration});
        }
    }

    std::expected<ConstPtrVal, core::Diagnostic> ComptimeAllocTable::projectField(const ConstPtrVal& Base, hir::TypeId OwnerType, std::uint32_t FieldIndex, hir::TypeId FieldType, bool ReadonlyAccess, bool AllowUninitUnionLeaf, core::SourceId Source, core::SourceRange Span)
    {
        if (Base.isNull())
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
        }
        if (Base.Origin == PtrOriginKind::StaticGlobal || Base.Origin == PtrOriginKind::ComptimeReadonlyCopy)
        {
            const auto* Layout = Layouts.findLayout(OwnerType);
            const auto* Info = Layouts.findNominalInfo(OwnerType);
            const std::size_t FieldCount = Layout ? Layout->Fields.size() : (Info ? Info->Fields.size() : 0U);
            if (FieldIndex >= FieldCount)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            ConstPtrVal Out = Base;
            if (Layout && FieldIndex < Layout->Fields.size())
            {
                Out.Position.ByteOffset += Layout->Fields[FieldIndex].ByteOffset;
            }
            projectAddress(Out.Position, FieldType, FieldIndex, 0U);
            const bool FieldIsConst = Layout ? Layout->Fields[FieldIndex].IsConst : (Info && Info->Fields[FieldIndex].IsConst);
            Out.IsReadonly = Base.IsReadonly || ReadonlyAccess || FieldIsConst;
            return Out;
        }
        if (Base.Origin == PtrOriginKind::ReadonlySequence || Base.Origin == PtrOriginKind::AttrRecordSlot)
        {
            ConstPtrVal Out = Base;
            projectAddress(Out.Position, FieldType, FieldIndex, 0U);
            Out.IsReadonly = true;
            return Out;
        }
        if (const auto Err = validateBorrowChain(Base, Source, Span))
        {
            return std::unexpected(*Err);
        }
        auto* Block = findMutableBlock(Base.AllocOrBlobId);
        if (!Block)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span));
        }
        std::optional<core::Diagnostic> Diag;
        ComptimeValue* OwnerNode = locateNodeMutable(*Block, Base.Position.SlotIndex, Base.Position.SubobjectPath, true, false, &Diag, Source, Span);
        if (!OwnerNode)
        {
            return std::unexpected(Diag.value_or(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span)));
        }
        if (OwnerNode->PendingOuterReady)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span));
        }
        if (OwnerNode->Kind == ComptimeValueKind::Union && !OwnerNode->Type.valid() && OwnerType.valid())
        {
            OwnerNode->Type = OwnerType;
        }
        const auto* Info = Layouts.findNominalInfo(OwnerType);
        const auto* Layout = Layouts.findLayout(OwnerType);
        const bool IsUnion = (Info && Info->IsUnion) || (Layout && Layout->IsUnion);
        const bool FieldIsConst = Info && FieldIndex < Info->Fields.size() ? Info->Fields[FieldIndex].IsConst : false;
        const bool FieldIsMutable = Info && FieldIndex < Info->Fields.size() ? Info->Fields[FieldIndex].IsMutableAttr : false;

        if (IsUnion && !AllowUninitUnionLeaf)
        {
            if (OwnerNode->Kind != ComptimeValueKind::Union || OwnerNode->ActiveUnionFieldIndex != FieldIndex)
            {
                const std::string FieldName = (Info && FieldIndex < Info->Fields.size()) ? std::string(core::NamePool::instance().text(Info->Fields[FieldIndex].Name)) : ("field#" + std::to_string(FieldIndex));
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeInactiveUnionField>(Source, Span, FieldName));
            }
        }
        ConstPtrVal Out = Base;
        trackProjectedOwner(Out, *Block, *OwnerNode);

        ComptimeValue* Child = nullptr;
        if (OwnerNode->Kind == ComptimeValueKind::Aggregate && FieldIndex < OwnerNode->Elements.size())
        {
            Child = &OwnerNode->Elements[FieldIndex];
        }
        else if (IsUnion && OwnerNode->Kind == ComptimeValueKind::Union && OwnerNode->ActiveUnionFieldIndex == FieldIndex && !OwnerNode->Elements.empty())
        {
            Child = &OwnerNode->Elements.front();
        }
        projectAddress(Out.Position, FieldType, FieldIndex, !IsUnion && Layout && FieldIndex < Layout->Fields.size() ? Layout->Fields[FieldIndex].ByteOffset : 0U);
        std::uint64_t& Generation = Child ? Child->ObjectGeneration : Block->BorrowedGenerations[fullPathKey(Out.Position.SlotIndex, Out.Position.SubobjectPath)];
        if (Generation == 0U)
        {
            Generation = allocateGeneration();
        }
        Out.BorrowChain.push_back(BorrowGenerationHop{Base.AllocOrBlobId, FieldIndex, Generation});
        Out.IsReadonly = (Base.IsReadonly && (IsUnion || !FieldIsMutable)) || ReadonlyAccess || FieldIsConst || (Child && Child->IsReadonly);
        return Out;
    }

    std::expected<ConstPtrVal, core::Diagnostic> ComptimeAllocTable::projectTupleElement(const ConstPtrVal& Base, hir::TypeId TupleType, std::uint32_t ElemIndex, hir::TypeId ElemType, bool ReadonlyAccess, core::SourceId Source, core::SourceRange Span)
    {
        return projectField(Base, TupleType, ElemIndex, ElemType, ReadonlyAccess, false, Source, Span);
    }

    std::expected<ConstPtrVal, core::Diagnostic> ComptimeAllocTable::projectIndex(const ConstPtrVal& Base, hir::TypeId ContainerType, std::uint64_t Index, std::uint64_t BoundLength, bool IsSliceBase, bool ReadonlyAccess, core::SourceId Source, core::SourceRange Span)
    {
        if (Index >= BoundLength)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeIndexOutOfBounds>(Source, Span, std::to_string(Index), BoundLength));
        }
        if (Base.isNull())
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
        }
        const auto& Info = Types.get(ContainerType);
        const hir::TypeId ElemType = Info.ElementType;
        const std::uint64_t ElemStride = byteSizeOfType(ElemType).value_or(0U);

        if (Base.Origin == PtrOriginKind::StaticGlobal || Base.Origin == PtrOriginKind::ComptimeReadonlyCopy || Base.Origin == PtrOriginKind::StaticReadonlyBytes || Base.Origin == PtrOriginKind::ReadonlySequence || Base.Origin == PtrOriginKind::RetainedStringBytes)
        {
            ConstPtrVal Out = Base;
            if (IsSliceBase)
            {
                if (!Out.Position.SubobjectPath.empty() && Out.Position.LogicalArrayLength)
                {
                    Out.Position.SubobjectPath.back() += Index;
                    Out.Position.ByteOffset += Index * ElemStride;
                }
                else
                {
                    Out.Position.SlotIndex += Index;
                    Out.Position.ByteOffset += Index * ElemStride;
                }
            }
            else
            {
                projectAddress(Out.Position, ElemType, Index, Index * ElemStride, BoundLength);
            }
            Out.IsReadonly = Base.IsReadonly || ReadonlyAccess;
            return Out;
        }
        if (const auto Err = validateBorrowChain(Base, Source, Span))
        {
            return std::unexpected(*Err);
        }
        auto* Block = findMutableBlock(Base.AllocOrBlobId);
        if (!Block)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span));
        }

        ConstPtrVal Out = Base;
        Out.IsReadonly = Base.IsReadonly || ReadonlyAccess;
        if (IsSliceBase && Base.Position.SubobjectPath.empty())
        {
            Out.Position.SlotIndex += Index;
            if (!Out.Position.UsesLogicalSlot)
            {
                Out.Position.ByteOffset += Index * ElemStride;
            }
            if (Block->IsScalarRegion)
            {
                const auto Key = fullPathKey(Out.Position.SlotIndex, Out.Position.SubobjectPath);
                auto [It, Inserted] = Block->BorrowedGenerations.try_emplace(Key, 0U);
                if (Inserted)
                {
                    It->second = allocateGeneration();
                }
                if (Out.BorrowChain.size() >= 2U)
                {
                    Out.BorrowChain.back() = BorrowGenerationHop{Base.AllocOrBlobId, Out.Position.SlotIndex, It->second};
                }
                else
                {
                    Out.BorrowChain.push_back(BorrowGenerationHop{Base.AllocOrBlobId, Out.Position.SlotIndex, It->second});
                }
            }
            else if (const auto It = Block->ObjectSlots.find(Out.Position.SlotIndex); It != Block->ObjectSlots.end())
            {
                if (It->second.ObjectGeneration == 0U)
                {
                    It->second.ObjectGeneration = allocateGeneration();
                }
                if (Out.BorrowChain.size() >= 2U)
                {
                    Out.BorrowChain.back() = BorrowGenerationHop{Base.AllocOrBlobId, Out.Position.SlotIndex, It->second.ObjectGeneration};
                }
                else
                {
                    Out.BorrowChain.push_back(BorrowGenerationHop{Base.AllocOrBlobId, Out.Position.SlotIndex, It->second.ObjectGeneration});
                }
            }
            return Out;
        }

        if (IsSliceBase)
        {
            if (Index > Types.target().maximumSignedPointerSizeValue())
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            return stepPointer(Out, ElemType, static_cast<std::int64_t>(Index), Source, Span);
        }
        if (!Block->IsScalarRegion && Out.BorrowChain.size() == 1U && Out.Position.SubobjectPath.empty())
        {
            auto* Owner = locateNodeMutable(*Block, Out.Position.SlotIndex, {}, true, false, nullptr, Source, Span);
            INK_CHECK(Owner);
            trackProjectedOwner(Out, *Block, *Owner);
        }
        projectAddress(Out.Position, ElemType, Index, Index * ElemStride, BoundLength);
        if (Block->IsScalarRegion)
        {
            const auto Key = fullPathKey(Out.Position.SlotIndex, Out.Position.SubobjectPath);
            auto [It, Inserted] = Block->BorrowedGenerations.try_emplace(Key, 0U);
            if (Inserted)
            {
                It->second = allocateGeneration();
            }
            Out.BorrowChain.push_back(BorrowGenerationHop{Base.AllocOrBlobId, Out.Position.SubobjectPath.back(), It->second});
            return Out;
        }
        std::optional<core::Diagnostic> Diag;
        if (auto* Node = locateNodeMutable(*Block, Out.Position.SlotIndex, Out.Position.SubobjectPath, false, false, &Diag, Source, Span))
        {
            if (Node->ObjectGeneration == 0U)
            {
                Node->ObjectGeneration = allocateGeneration();
            }
            Out.BorrowChain.push_back(BorrowGenerationHop{Base.AllocOrBlobId, Out.Position.SubobjectPath.back(), Node->ObjectGeneration});
        }
        else
        {
            const auto Key = fullPathKey(Out.Position.SlotIndex, Out.Position.SubobjectPath);
            auto [It, Inserted] = Block->BorrowedGenerations.try_emplace(Key, 0U);
            if (Inserted)
            {
                It->second = allocateGeneration();
            }
            Out.BorrowChain.push_back(BorrowGenerationHop{Base.AllocOrBlobId, Out.Position.SubobjectPath.back(), It->second});
        }
        return Out;
    }

    bool ComptimeAllocTable::resolveRawByteOffsetToPath(const ComptimeAllocBlock& Block, hir::TypeId RootType, std::uint64_t Offset, hir::TypeId GoalType, std::vector<std::uint64_t>& OutPath) const
    {
        OutPath.clear();
        const auto GoalSize = byteSizeOfType(GoalType);
        const auto GoalAlign = byteAlignOfType(GoalType);
        INK_RETURN_IF(!GoalSize || !GoalAlign || *GoalAlign == 0U || (Offset % *GoalAlign) != 0U, false);

        hir::TypeId CurType = RootType;
        std::uint64_t CurOffset = Offset;
        while (true)
        {
            if (CurType == GoalType && CurOffset == 0U)
            {
                return true;
            }
            const auto& Info = Types.get(CurType);
            if (Info.Kind == hir::SemTypeKind::Array)
            {
                const auto ElemSize = byteSizeOfType(Info.ElementType);
                INK_RETURN_IF(!ElemSize || *ElemSize == 0U, false);
                const std::uint64_t Idx = CurOffset / *ElemSize;
                INK_RETURN_IF(Idx >= Info.ArrayCount, false);
                OutPath.push_back(Idx);
                CurOffset %= *ElemSize;
                CurType = Info.ElementType;
                continue;
            }
            const auto* Layout = Layouts.findLayout(CurType);
            INK_RETURN_IF(!Layout || Layout->IsUnion, false);
            bool Matched = false;
            for (std::uint32_t I = 0U; I < Layout->Fields.size(); ++I)
            {
                const auto& Field = Layout->Fields[I];
                if (!Field.IsRef && CurOffset >= Field.ByteOffset && CurOffset - Field.ByteOffset < Field.ByteSize)
                {
                    OutPath.push_back(I);
                    CurOffset -= Field.ByteOffset;
                    CurType = Field.FieldType;
                    Matched = true;
                    break;
                }
            }
            INK_RETURN_IF(!Matched, false);
        }
        static_cast<void>(Block);
    }

    bool ComptimeAllocTable::containsSliceRange(const ConstPtrVal& Base, hir::TypeId ElementType, std::uint64_t Count, core::SourceId Source, core::SourceRange Span, const ConstValPool& Pool)
    {
        const auto Stride = byteSizeOfType(ElementType).value_or(1U);
        if (Base.Position.IsRawOffset || !Stride || Count > Types.target().maximumSignedPointerSizeValue() / Stride)
        {
            return false;
        }
        if (!Base.Position.UsesLogicalSlot && Base.Position.ByteOffset % std::max<std::uint64_t>(1U, byteAlignOfType(ElementType).value_or(1U)) != 0U)
        {
            return false;
        }
        return stepPointer(Base, ElementType, static_cast<std::int64_t>(Count), Source, Span, &Pool).has_value();
    }

    std::expected<ConstPtrVal, core::Diagnostic> ComptimeAllocTable::stepPointer(const ConstPtrVal& Ptr, hir::TypeId ElemType, std::int64_t Delta, core::SourceId Source, core::SourceRange Span, const ConstValPool* Pool)
    {
        if (Ptr.isNull())
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
        }
        const auto AbsDelta = Delta < 0 ? static_cast<std::uint64_t>(-(Delta + 1)) + 1ULL : static_cast<std::uint64_t>(Delta);
        const auto Shift = [&](std::uint64_t Current, std::uint64_t Limit) -> std::optional<std::uint64_t>
        {
            if (Current > Limit || AbsDelta > (Delta < 0 ? Current : Limit - Current))
            {
                return std::nullopt;
            }
            return Delta < 0 ? Current - AbsDelta : Current + AbsDelta;
        };
        if (Delta == 0)
        {
            if (Ptr.Origin == PtrOriginKind::ComptimeLocal || Ptr.Origin == PtrOriginKind::ComptimeHeap)
            {
                if (const auto Err = validateBorrowChain(Ptr, Source, Span))
                {
                    return std::unexpected(*Err);
                }
            }
            return Ptr;
        }
        if (Ptr.Origin == PtrOriginKind::StaticReadonlyBytes || Ptr.Origin == PtrOriginKind::ReadonlySequence || Ptr.Origin == PtrOriginKind::RetainedStringBytes || Ptr.Origin == PtrOriginKind::ComptimeReadonlyCopy)
        {
            const auto Stride = byteSizeOfType(ElemType).value_or(0U);
            if (!Ptr.Position.SubobjectPath.empty() && Ptr.Position.LogicalArrayLength)
            {
                const auto Next = Shift(Ptr.Position.SubobjectPath.back(), *Ptr.Position.LogicalArrayLength);
                if (!Next)
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
                ConstPtrVal Out = Ptr;
                Out.Position.SubobjectPath.back() = *Next;
                Out.Position.IsRawOffset = *Next == *Ptr.Position.LogicalArrayLength;
                Out.Position.ByteOffset = Delta < 0 ? (Ptr.Position.ByteOffset - AbsDelta * Stride) : (Ptr.Position.ByteOffset + AbsDelta * Stride);
                return Out;
            }
            const auto Size = activeByteSizeOf(Ptr, Pool);
            const auto Count = Stride && Size ? *Size / Stride : (Pool && (Ptr.Origin == PtrOriginKind::ReadonlySequence || Ptr.Origin == PtrOriginKind::ComptimeReadonlyCopy) ? Pool->getReadonlySlot(Ptr.AllocOrBlobId).Elements.size() : 0U);
            const auto Next = Shift(Ptr.Position.SlotIndex, Count);
            if (!Next)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            ConstPtrVal Out = Ptr;
            Out.Position.SlotIndex = *Next;
            Out.Position.IsRawOffset = *Next == Count;
            Out.Position.ByteOffset = *Next * Stride;
            return Out;
        }
        if (Ptr.Origin != PtrOriginKind::ComptimeLocal && Ptr.Origin != PtrOriginKind::ComptimeHeap)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
        }
        if (const auto Err = validateBorrowChain(Ptr, Source, Span))
        {
            return std::unexpected(*Err);
        }
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span));
        }
        if (Ptr.Position.UsesLogicalSlot)
        {
            const auto& Pos = Ptr.Position;
            const auto Limit = Pos.SubobjectPath.empty() ? Block->Capacity : Pos.LogicalArrayLength.value_or(1U);
            const auto Next = Shift(Pos.offsetInDomain(), Limit);
            if (!Next)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            ConstPtrVal Out = Ptr;
            Out.Position.IsRawOffset = *Next == Limit;
            if (!Pos.SubobjectPath.empty())
            {
                if (Pos.LogicalArrayLength)
                {
                    Out.Position.SubobjectPath.back() = *Next;
                    if (!Out.Position.IsRawOffset)
                    {
                        std::optional<core::Diagnostic> Ignored;
                        if (auto* Node = locateNodeMutable(*Block, Pos.SlotIndex, Out.Position.SubobjectPath, false, false, &Ignored, Source, Span))
                        {
                            if (!Node->ObjectGeneration)
                            {
                                Node->ObjectGeneration = allocateGeneration();
                            }
                            Out.BorrowChain.back() = BorrowGenerationHop{Block->AllocId, *Next, Node->ObjectGeneration};
                        }
                    }
                }
                return Out;
            }
            Out.Position.SlotIndex = *Next;
            Out.BorrowChain.resize(1U);
            if (Out.Position.SlotIndex < Block->Capacity)
            {
                if (const auto It = Block->ObjectSlots.find(Out.Position.SlotIndex); It != Block->ObjectSlots.end() && It->second.ObjectGeneration != 0U)
                {
                    Out.BorrowChain.push_back(BorrowGenerationHop{Block->AllocId, Out.Position.SlotIndex, It->second.ObjectGeneration});
                }
            }
            return Out;
        }

        const auto StepElemSize = byteSizeOfType(ElemType);
        if (!StepElemSize || *StepElemSize == 0U)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
        }
        const bool Subdomain = Ptr.Position.ByteDomainType.valid();
        const auto DomainType = Subdomain ? Ptr.Position.ByteDomainType : Block->ElementType;
        const std::uint64_t TotalBytes = activeByteSizeOf(Ptr).value_or(0U);
        if (Ptr.Position.ByteOffset > TotalBytes || AbsDelta > TotalBytes / *StepElemSize)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
        }
        const std::uint64_t ByteDelta = AbsDelta * *StepElemSize;
        std::uint64_t NewByteOffset = 0U;
        if (Delta < 0)
        {
            if (ByteDelta > Ptr.Position.ByteOffset)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            NewByteOffset = Ptr.Position.ByteOffset - ByteDelta;
        }
        else
        {
            if (ByteDelta > TotalBytes - Ptr.Position.ByteOffset)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            NewByteOffset = Ptr.Position.ByteOffset + ByteDelta;
        }

        ConstPtrVal Out = Ptr;
        Out.Position.ByteOffset = NewByteOffset;
        Out.Position.SubobjectPath.resize(Ptr.Position.ByteDomainDepth);
        Out.BorrowChain.resize(1U);
        if (NewByteOffset == TotalBytes)
        {
            if (!Subdomain)
            {
                Out.Position.SlotIndex = Block->Capacity;
            }
            Out.Position.IsRawOffset = true;
            return Out;
        }
        const std::uint64_t SlotIdx = Subdomain ? Ptr.Position.SlotIndex : NewByteOffset / Block->ElementByteSize;
        const std::uint64_t OffsetInElem = Subdomain ? NewByteOffset : NewByteOffset % Block->ElementByteSize;
        Out.Position.SlotIndex = SlotIdx;
        std::vector<std::uint64_t> ResolvedPath;
        if (resolveRawByteOffsetToPath(*Block, DomainType, OffsetInElem, ElemType, ResolvedPath))
        {
            Out.Position.SubobjectPath.insert(Out.Position.SubobjectPath.end(), ResolvedPath.begin(), ResolvedPath.end());
            Out.Position.IsRawOffset = false;
            if (Block->IsScalarRegion)
            {
                const auto Key = fullPathKey(SlotIdx, Out.Position.SubobjectPath);
                auto [It, Inserted] = Block->BorrowedGenerations.try_emplace(Key, 0U);
                if (Inserted)
                {
                    It->second = allocateGeneration();
                }
                Out.BorrowChain.push_back(BorrowGenerationHop{Block->AllocId, Out.Position.SubobjectPath.empty() ? SlotIdx : Out.Position.SubobjectPath.back(), It->second});
            }
            else
            {
                std::optional<core::Diagnostic> Ignored;
                if (auto* SlotNode = locateNodeMutable(*Block, SlotIdx, {}, false, false, &Ignored, Source, Span))
                {
                    if (SlotNode->ObjectGeneration == 0U)
                    {
                        SlotNode->ObjectGeneration = allocateGeneration();
                    }
                    Out.BorrowChain.push_back(BorrowGenerationHop{Block->AllocId, SlotIdx, SlotNode->ObjectGeneration});
                    ComptimeValue* Cursor = SlotNode;
                    for (const std::uint64_t Step : Out.Position.SubobjectPath)
                    {
                        if (Cursor->Kind == ComptimeValueKind::Aggregate && Step < Cursor->Elements.size())
                        {
                            Cursor = &Cursor->Elements[static_cast<std::size_t>(Step)];
                            if (Cursor->ObjectGeneration == 0U)
                            {
                                Cursor->ObjectGeneration = allocateGeneration();
                            }
                            Out.BorrowChain.push_back(BorrowGenerationHop{Block->AllocId, Step, Cursor->ObjectGeneration});
                        }
                        else
                        {
                            break;
                        }
                    }
                }
            }
            return Out;
        }

        // Landed in padding or a non-unique offset: keep raw offset for further stepping and comparisons.
        Out.Position.IsRawOffset = true;
        return Out;
    }

    std::expected<ConstPtrVal, core::Diagnostic> ComptimeAllocTable::bindInterfaceView(const ConstPtrVal& ObjectPtr, hir::TypeId ImplType, hir::TypeId InterfaceType, bool IsReadonly, core::SourceId Source, core::SourceRange Span)
    {
        ConstPtrVal View = ObjectPtr;
        View.TargetInterfaceType = InterfaceType;
        View.InterfaceImplType = ImplType;
        View.IsReadonly = ObjectPtr.IsReadonly || IsReadonly;
        if (ObjectPtr.Origin == PtrOriginKind::ComptimeLocal || ObjectPtr.Origin == PtrOriginKind::ComptimeHeap)
        {
            if (const auto Err = validateBorrowChain(ObjectPtr, Source, Span))
            {
                return std::unexpected(*Err);
            }
            auto* Block = findMutableBlock(ObjectPtr.AllocOrBlobId);
            if (!Block)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span));
            }
            if (!Block->IsScalarRegion)
            {
                std::optional<core::Diagnostic> Diag;
                if (auto* Node = locateNodeMutable(*Block, ObjectPtr.Position.SlotIndex, ObjectPtr.Position.SubobjectPath, false, false, &Diag, Source, Span))
                {
                    if (Node->InterfaceViewGeneration == 0U)
                    {
                        Node->InterfaceViewGeneration = allocateGeneration();
                    }
                    View.ExpectedInterfaceViewGeneration = Node->InterfaceViewGeneration;
                }
            }
            else
            {
                const auto Key = fullPathKey(ObjectPtr.Position.SlotIndex, ObjectPtr.Position.SubobjectPath);
                auto [It, Inserted] = Block->BorrowedGenerations.try_emplace(Key, 0U);
                if (Inserted)
                {
                    It->second = allocateGeneration();
                }
                View.ExpectedInterfaceViewGeneration = It->second;
            }
        }
        return View;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::checkMutableAccess(const ConstPtrVal& Ptr, core::SourceId Source, core::SourceRange Span) const
    {
        if (Ptr.IsReadonly)
        {
            return makeError<core::DiagnosticKind::SemaComptimeReadonlyMutation>(Source, Span);
        }
        if (Ptr.Origin == PtrOriginKind::ComptimeLocal || Ptr.Origin == PtrOriginKind::ComptimeHeap)
        {
            const auto* Block = findBlock(Ptr.AllocOrBlobId);
            if (!Block)
            {
                return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
            }
            if (Block->IsReadonly)
            {
                return makeError<core::DiagnosticKind::SemaComptimeReadonlyMutation>(Source, Span);
            }
            if (!Block->IsScalarRegion)
            {
                if (const auto It = Block->ObjectSlots.find(Ptr.Position.SlotIndex); It != Block->ObjectSlots.end())
                {
                    const ComptimeValue* Cur = &It->second;
                    if (Cur->IsReadonly)
                    {
                        return makeError<core::DiagnosticKind::SemaComptimeReadonlyMutation>(Source, Span);
                    }
                    for (const std::uint64_t Step : Ptr.Position.SubobjectPath)
                    {
                        if (Cur->Kind == ComptimeValueKind::Aggregate && Step < Cur->Elements.size())
                        {
                            Cur = &Cur->Elements[static_cast<std::size_t>(Step)];
                            if (Cur->IsReadonly)
                            {
                                return makeError<core::DiagnosticKind::SemaComptimeReadonlyMutation>(Source, Span);
                            }
                        }
                        else if (Cur->Kind == ComptimeValueKind::Union && Cur->ActiveUnionFieldIndex == Step && !Cur->Elements.empty())
                        {
                            Cur = &Cur->Elements.front();
                            if (Cur->IsReadonly)
                            {
                                return makeError<core::DiagnosticKind::SemaComptimeReadonlyMutation>(Source, Span);
                            }
                        }
                        else
                        {
                            break;
                        }
                    }
                }
            }
        }
        return std::nullopt;
    }

    const ComptimeValue* ComptimeAllocTable::locateNodeConst(const ComptimeAllocBlock& Block, std::uint64_t SlotIdx, std::span<const std::uint64_t> Path, bool CheckUnionActive, std::optional<core::Diagnostic>* OutDiag, core::SourceId Source, core::SourceRange Span) const
    {
        if (!Path.empty())
        {
            if (const auto SparseIt = Block.SparseSubobjects.find(fullPathKey(SlotIdx, Path)); SparseIt != Block.SparseSubobjects.end())
            {
                return &SparseIt->second;
            }
        }
        const auto It = Block.ObjectSlots.find(SlotIdx);
        if (It == Block.ObjectSlots.end())
        {
            return nullptr;
        }
        const ComptimeValue* Cur = &It->second;
        for (const std::uint64_t Step : Path)
        {
            if (Cur->Kind == ComptimeValueKind::Aggregate)
            {
                if (Cur->IsArrayRepeat && !Cur->Elements.empty())
                {
                    Cur = &Cur->Elements.front();
                    continue;
                }
                if (Step >= Cur->Elements.size())
                {
                    return nullptr;
                }
                Cur = &Cur->Elements[static_cast<std::size_t>(Step)];
                continue;
            }
            if (Cur->Kind == ComptimeValueKind::Union)
            {
                if (CheckUnionActive && Cur->ActiveUnionFieldIndex != Step)
                {
                    if (OutDiag)
                    {
                        const auto* Info = Layouts.findNominalInfo(Cur->Type);
                        const std::string Name = (Info && Step < Info->Fields.size()) ? std::string(core::NamePool::instance().text(Info->Fields[static_cast<std::size_t>(Step)].Name)) : ("field#" + std::to_string(Step));
                        *OutDiag = makeError<core::DiagnosticKind::SemaComptimeInactiveUnionField>(Source, Span, Name);
                    }
                    return nullptr;
                }
                if (Cur->Elements.empty())
                {
                    return nullptr;
                }
                Cur = &Cur->Elements.front();
                continue;
            }
            return nullptr;
        }
        return Cur;
    }

    ComptimeValue* ComptimeAllocTable::locateNodeMutable(ComptimeAllocBlock& Block, std::uint64_t SlotIdx, std::span<const std::uint64_t> Path, bool CreateMissing, bool AllowInactiveUnionLeaf, std::optional<core::Diagnostic>* OutDiag, core::SourceId Source, core::SourceRange Span)
    {
        if (!Path.empty())
        {
            if (const auto SparseIt = Block.SparseSubobjects.find(fullPathKey(SlotIdx, Path)); SparseIt != Block.SparseSubobjects.end())
            {
                return &SparseIt->second;
            }
        }
        auto It = Block.ObjectSlots.find(SlotIdx);
        if (It == Block.ObjectSlots.end())
        {
            if (!CreateMissing)
            {
                return nullptr;
            }
            ComptimeValue Blank = ComptimeValue::makeUninitialized(Block.ElementType);
            Blank.ObjectGeneration = allocateGeneration();
            Blank.InterfaceViewGeneration = allocateGeneration();
            It = Block.ObjectSlots.emplace(SlotIdx, std::move(Blank)).first;
        }
        ComptimeValue* Cur = &It->second;
        for (std::size_t Depth = 0U; Depth < Path.size(); ++Depth)
        {
            const std::uint64_t Step = Path[Depth];
            const bool IsLeaf = Depth + 1U == Path.size();
            if (Cur->Kind == ComptimeValueKind::Uninitialized && CreateMissing)
            {
                if (!Types.contains(Cur->Type))
                {
                    return nullptr;
                }
                const auto& CurType = Types.get(Cur->Type);
                const auto* CurInfo = Layouts.findNominalInfo(Cur->Type);
                const auto* Layout = Layouts.findLayout(Cur->Type);
                if ((CurInfo && CurInfo->IsUnion) || (Layout && Layout->IsUnion))
                {
                    if (!AllowInactiveUnionLeaf && !IsLeaf)
                    {
                        return nullptr;
                    }
                    const auto* Info = Layouts.findNominalInfo(Cur->Type);
                    const hir::TypeId FieldTy = (Info && Step < Info->Fields.size()) ? Info->Fields[static_cast<std::size_t>(Step)].FieldType : hir::TypeId{};
                    Cur->Kind = ComptimeValueKind::Union;
                    Cur->ActiveUnionFieldIndex = static_cast<std::uint32_t>(Step);
                    Cur->Elements.clear();
                    Cur->Elements.push_back(ComptimeValue::makeUninitialized(FieldTy));
                    Cur->Elements.front().ObjectGeneration = allocateGeneration();
                    Cur->Elements.front().InterfaceViewGeneration = allocateGeneration();
                    Cur = &Cur->Elements.front();
                    continue;
                }
                if (CurType.Kind == hir::SemTypeKind::Array)
                {
                    if (CurType.ArrayCount > MaxDenseObjectElements)
                    {
                        hir::TypeId LeafTy = Cur->Type;
                        for (std::size_t K = Depth; K < Path.size(); ++K)
                        {
                            const auto& T = Types.get(LeafTy);
                            if (T.Kind == hir::SemTypeKind::Array && Path[K] < T.ArrayCount)
                            {
                                LeafTy = T.ElementType;
                            }
                            else if (T.Kind == hir::SemTypeKind::Tuple && Path[K] < T.TupleElements.size())
                            {
                                LeafTy = T.TupleElements[static_cast<std::size_t>(Path[K])];
                            }
                            else if (const auto* Info = Layouts.findNominalInfo(LeafTy); Info && Path[K] < Info->Fields.size())
                            {
                                LeafTy = Info->Fields[static_cast<std::size_t>(Path[K])].FieldType;
                            }
                            else
                            {
                                return nullptr;
                            }
                        }
                        const auto Key = fullPathKey(SlotIdx, Path);
                        auto [SparseIt, Inserted] = Block.SparseSubobjects.try_emplace(Key, ComptimeValue::makeUninitialized(LeafTy));
                        if (Inserted)
                        {
                            if (const auto GenIt = Block.BorrowedGenerations.find(Key); GenIt != Block.BorrowedGenerations.end())
                            {
                                SparseIt->second.ObjectGeneration = GenIt->second;
                            }
                            else
                            {
                                SparseIt->second.ObjectGeneration = allocateGeneration();
                            }
                            SparseIt->second.InterfaceViewGeneration = allocateGeneration();
                        }
                        return &SparseIt->second;
                    }
                    Cur->Kind = ComptimeValueKind::Aggregate;
                    Cur->Elements.resize(static_cast<std::size_t>(CurType.ArrayCount), ComptimeValue::makeUninitialized(CurType.ElementType));
                }
                else if (CurType.Kind == hir::SemTypeKind::Tuple)
                {
                    Cur->Kind = ComptimeValueKind::Aggregate;
                    Cur->Elements.reserve(CurType.TupleElements.size());
                    for (const auto ElemTy : CurType.TupleElements)
                    {
                        Cur->Elements.push_back(ComptimeValue::makeUninitialized(ElemTy));
                    }
                }
                else if (const auto* Info = Layouts.findNominalInfo(Cur->Type))
                {
                    Cur->Kind = ComptimeValueKind::Aggregate;
                    Cur->Elements.reserve(Info->Fields.size());
                    for (const auto& Field : Info->Fields)
                    {
                        Cur->Elements.push_back(ComptimeValue::makeUninitialized(Field.FieldType));
                    }
                }
                else
                {
                    return nullptr;
                }
            }

            if (Cur->Kind == ComptimeValueKind::Aggregate)
            {
                if (Cur->IsArrayRepeat && !Cur->Elements.empty())
                {
                    if (!CreateMissing)
                    {
                        return &Cur->Elements.front();
                    }
                    if (!Types.contains(Cur->Type))
                    {
                        return nullptr;
                    }
                    const auto Count = Types.get(Cur->Type).ArrayCount;
                    if (Count > MaxDenseObjectElements)
                    {
                        return nullptr;
                    }
                    ComptimeValue Elem = std::move(Cur->Elements.front());
                    Cur->IsArrayRepeat = false;
                    Cur->Elements.assign(static_cast<std::size_t>(Count), Elem);
                }
                if (Step >= Cur->Elements.size())
                {
                    return nullptr;
                }
                Cur = &Cur->Elements[static_cast<std::size_t>(Step)];
                continue;
            }
            if (Cur->Kind == ComptimeValueKind::Union)
            {
                if (Cur->ActiveUnionFieldIndex != Step)
                {
                    if (IsLeaf && AllowInactiveUnionLeaf)
                    {
                        const auto* Info = Layouts.findNominalInfo(Cur->Type);
                        const hir::TypeId FieldTy = (Info && Step < Info->Fields.size()) ? Info->Fields[static_cast<std::size_t>(Step)].FieldType : hir::TypeId{};
                        Cur->ActiveUnionFieldIndex = static_cast<std::uint32_t>(Step);
                        Cur->Elements.clear();
                        Cur->Elements.push_back(ComptimeValue::makeUninitialized(FieldTy));
                        Cur->Elements.front().ObjectGeneration = allocateGeneration();
                        Cur->Elements.front().InterfaceViewGeneration = allocateGeneration();
                    }
                    else
                    {
                        if (OutDiag)
                        {
                            const auto* Info = Layouts.findNominalInfo(Cur->Type);
                            const std::string Name = (Info && Step < Info->Fields.size()) ? std::string(core::NamePool::instance().text(Info->Fields[static_cast<std::size_t>(Step)].Name)) : ("field#" + std::to_string(Step));
                            *OutDiag = makeError<core::DiagnosticKind::SemaComptimeInactiveUnionField>(Source, Span, Name);
                        }
                        return nullptr;
                    }
                }
                if (Cur->Elements.empty())
                {
                    return nullptr;
                }
                Cur = &Cur->Elements.front();
                continue;
            }
            return nullptr;
        }
        return Cur;
    }

    void ComptimeAllocTable::refreshSubtreeGenerations(ComptimeValue& Node, bool RefreshSelfObject, bool RefreshSelfInterface) noexcept
    {
        if (RefreshSelfObject)
        {
            Node.ObjectGeneration = allocateGeneration();
        }
        if (RefreshSelfInterface)
        {
            Node.InterfaceViewGeneration = allocateGeneration();
        }
        for (auto& Child : Node.Elements)
        {
            refreshSubtreeGenerations(Child, true, true);
        }
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::validateBorrowChain(const ConstPtrVal& Ptr, core::SourceId Source, core::SourceRange Span) const
    {
        if (Ptr.Origin != PtrOriginKind::ComptimeLocal && Ptr.Origin != PtrOriginKind::ComptimeHeap)
        {
            return std::nullopt;
        }
        const auto* Block = findBlock(Ptr.AllocOrBlobId);
        if (!Block)
        {
            return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
        }
        if (!Ptr.BorrowChain.empty())
        {
            if (Ptr.BorrowChain[0].AllocId != Block->AllocId || Ptr.BorrowChain[0].ExpectedGeneration != Block->RootGeneration)
            {
                return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
            }
        }
        if (Block->IsScalarRegion)
        {
            if (Ptr.BorrowChain.size() >= 2U && !Ptr.Position.IsRawOffset)
            {
                const auto Key = fullPathKey(Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath);
                const auto It = Block->BorrowedGenerations.find(Key);
                if (It == Block->BorrowedGenerations.end() || It->second != Ptr.BorrowChain.back().ExpectedGeneration)
                {
                    return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
                }
                if (Ptr.TargetInterfaceType.valid() && Ptr.ExpectedInterfaceViewGeneration != 0U && It->second != Ptr.ExpectedInterfaceViewGeneration)
                {
                    return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
                }
            }
            return std::nullopt;
        }

        if (Ptr.BorrowChain.size() >= 2U && !Ptr.Position.IsRawOffset)
        {
            const auto It = Block->ObjectSlots.find(Ptr.Position.SlotIndex);
            if (It == Block->ObjectSlots.end())
            {
                const auto Key = fullPathKey(Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath);
                const auto GenIt = Block->BorrowedGenerations.find(Key);
                if (GenIt == Block->BorrowedGenerations.end() || GenIt->second != Ptr.BorrowChain.back().ExpectedGeneration)
                {
                    return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
                }
                return std::nullopt;
            }
            const ComptimeValue* Cur = &It->second;
            if (Cur->ObjectGeneration != 0U && Cur->ObjectGeneration != Ptr.BorrowChain[1].ExpectedGeneration)
            {
                return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
            }
            for (std::size_t I = 0U; I < Ptr.Position.SubobjectPath.size(); ++I)
            {
                const std::uint64_t Step = Ptr.Position.SubobjectPath[I];
                if (Cur->Kind == ComptimeValueKind::Aggregate && Step < Cur->Elements.size())
                {
                    Cur = &Cur->Elements[static_cast<std::size_t>(Step)];
                }
                else if (Cur->Kind == ComptimeValueKind::Union && Cur->ActiveUnionFieldIndex == Step && !Cur->Elements.empty())
                {
                    Cur = &Cur->Elements.front();
                }
                else
                {
                    const auto Key = fullPathKey(Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath);
                    if (const auto SparseIt = Block->SparseSubobjects.find(Key); SparseIt != Block->SparseSubobjects.end())
                    {
                        if (SparseIt->second.ObjectGeneration != 0U && SparseIt->second.ObjectGeneration != Ptr.BorrowChain.back().ExpectedGeneration)
                        {
                            return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
                        }
                        return std::nullopt;
                    }
                    const auto GenIt = Block->BorrowedGenerations.find(Key);
                    if (GenIt == Block->BorrowedGenerations.end() || GenIt->second != Ptr.BorrowChain.back().ExpectedGeneration)
                    {
                        return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
                    }
                    return std::nullopt;
                }
                const std::size_t HopIdx = I + 2U;
                if (HopIdx < Ptr.BorrowChain.size() && Cur->ObjectGeneration != 0U && Cur->ObjectGeneration != Ptr.BorrowChain[HopIdx].ExpectedGeneration)
                {
                    return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
                }
            }
            if (Ptr.TargetInterfaceType.valid())
            {
                if (Ptr.ExpectedInterfaceViewGeneration != 0U && Cur->InterfaceViewGeneration != Ptr.ExpectedInterfaceViewGeneration)
                {
                    return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
                }
                const hir::TypeId ActiveType = Cur->DynamicClassType.valid() ? Cur->DynamicClassType : Ptr.InterfaceImplType;
                if (ActiveType.valid() && !implementsInterface(Layouts, ActiveType, Ptr.TargetInterfaceType))
                {
                    return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
                }
            }
            if (Ptr.StaticClassViewType.valid() && Cur->DynamicClassType.valid() && !Layouts.isDerivedOrSameClass(Cur->DynamicClassType, Ptr.StaticClassViewType))
            {
                return makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span);
            }
        }
        return std::nullopt;
    }

    std::expected<ComptimeValue, core::Diagnostic> ComptimeAllocTable::readAt(const ConstPtrVal& Ptr, hir::TypeId ExpectedType, const ConstValPool& Pool, core::SourceId Source, core::SourceRange Span) const
    {
        if (Ptr.isNull())
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
        }

        // Readonly pool-backed origins.
        if (Ptr.Origin == PtrOriginKind::StaticReadonlyBytes)
        {
            const auto Bytes = Pool.getReadonlyBytes(Ptr.AllocOrBlobId);
            const auto Size = byteSizeOfType(ExpectedType);
            if (!Size || Ptr.Position.ByteOffset > Bytes.size() || *Size > Bytes.size() - Ptr.Position.ByteOffset)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            ComptimeValue Out;
            if (!decodeScalarBytes(ExpectedType, Bytes.subspan(static_cast<std::size_t>(Ptr.Position.ByteOffset), static_cast<std::size_t>(*Size)), Out))
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeAllocTable::readAt", "failed to decode StaticReadonlyBytes"));
            }
            return Out;
        }
        if (Ptr.Origin == PtrOriginKind::ReadonlySequence || Ptr.Origin == PtrOriginKind::RetainedStringBytes || Ptr.Origin == PtrOriginKind::ComptimeReadonlyCopy)
        {
            const auto& Slot = Pool.getReadonlySlot(Ptr.AllocOrBlobId);
            if (Slot.PackedElements)
            {
                const auto Size = byteSizeOfType(ExpectedType);
                if (!Size || Ptr.Position.ByteOffset > Slot.PackedElements->size() || *Size > Slot.PackedElements->size() - Ptr.Position.ByteOffset)
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
                ComptimeValue Out;
                if (!decodeScalarBytes(ExpectedType, std::span<const std::uint8_t>(*Slot.PackedElements).subspan(static_cast<std::size_t>(Ptr.Position.ByteOffset), static_cast<std::size_t>(*Size)), Out))
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeAllocTable::readAt", "failed to decode PackedElements"));
                }
                return Out;
            }
            if (Ptr.Position.IsRawOffset || Ptr.Position.SlotIndex >= Slot.Elements.size())
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            const ComptimeValue* Cur = &Slot.Elements[static_cast<std::size_t>(Ptr.Position.SlotIndex)];
            for (const std::uint64_t Step : Ptr.Position.SubobjectPath)
            {
                if (Cur->Kind == ComptimeValueKind::Aggregate)
                {
                    if (Cur->PackedElements)
                    {
                        if (Step >= Cur->PackedElements->size())
                        {
                            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                        }
                        const auto Byte = (*Cur->PackedElements)[static_cast<std::size_t>(Step)];
                        return ComptimeValue::makeUnsignedInt(ExpectedType, *core::IntegerBits::fromUnsigned(8U, Byte));
                    }
                    const auto* Next = Cur->projectedElement(Step);
                    if (!Next)
                    {
                        return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                    }
                    Cur = Next;
                }
                else if (Cur->Kind == ComptimeValueKind::Union && Cur->ActiveUnionFieldIndex == Step && !Cur->Elements.empty())
                {
                    Cur = &Cur->Elements.front();
                }
                else
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
            }
            return *Cur;
        }
        if (Ptr.Origin == PtrOriginKind::AttrRecordSlot)
        {
            if (Ptr.Position.IsRawOffset || Ptr.AllocOrBlobId >= Pool.attrRecordSlotCount())
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            const ComptimeValue* Cur = &Pool.getAttrRecordSlot(Ptr.AllocOrBlobId);
            for (const std::uint64_t Step : Ptr.Position.SubobjectPath)
            {
                if (Cur->Kind == ComptimeValueKind::Aggregate && Step < Cur->Elements.size())
                {
                    Cur = &Cur->Elements[static_cast<std::size_t>(Step)];
                }
                else
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
            }
            return *Cur;
        }

        if (const auto Err = validateBorrowChain(Ptr, Source, Span))
        {
            return std::unexpected(*Err);
        }
        const auto* Block = findBlock(Ptr.AllocOrBlobId);
        if (!Block)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Source, Span));
        }
        if (Ptr.Position.IsRawOffset)
        {
            const auto ReqSize = byteSizeOfType(ExpectedType);
            const auto* ExpLayout = Layouts.findLayout(ExpectedType);
            const std::uint64_t ReqAlign = (ExpLayout && ExpLayout->ByteAlign > 0U) ? ExpLayout->ByteAlign : 1U;
            const std::uint64_t TotalBytes = Block->ElementByteSize * Block->Capacity;
            if (!ReqSize || *ReqSize == 0U || Ptr.Position.ByteOffset % ReqAlign != 0U || Ptr.Position.ByteOffset > TotalBytes || *ReqSize > TotalBytes - Ptr.Position.ByteOffset)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            if (Block->IsScalarRegion)
            {
                const std::uint64_t FirstLeaf = Ptr.Position.ByteOffset / Block->ScalarLeafBytes;
                const std::uint64_t LastLeaf = (Ptr.Position.ByteOffset + *ReqSize - 1U) / Block->ScalarLeafBytes;
                for (std::uint64_t L = FirstLeaf; L <= LastLeaf; ++L)
                {
                    if (L >= Block->InitBitmap.size() || !Block->InitBitmap[static_cast<std::size_t>(L)])
                    {
                        return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span));
                    }
                }
                ComptimeValue Out;
                if (!decodeScalarBytes(ExpectedType, std::span<const std::uint8_t>(Block->ScalarBytes).subspan(static_cast<std::size_t>(Ptr.Position.ByteOffset), static_cast<std::size_t>(*ReqSize)), Out))
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
                return Out;
            }
            if (Block->ElementByteSize == 0U)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            const std::uint64_t ElemIdx = Ptr.Position.ByteOffset / Block->ElementByteSize;
            const std::uint64_t LocalOff = Ptr.Position.ByteOffset % Block->ElementByteSize;
            if (ElemIdx >= Block->Capacity || *ReqSize > Block->ElementByteSize - LocalOff)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
            }
            const auto SlotIt = Block->ObjectSlots.find(ElemIdx);
            if (SlotIt == Block->ObjectSlots.end() || SlotIt->second.Kind == ComptimeValueKind::Uninitialized)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span));
            }
            std::function<std::expected<ComptimeValue, core::Diagnostic>(const ComptimeValue&, std::uint64_t)> ReadFromNode = [&](const ComptimeValue& Node, std::uint64_t Offset) -> std::expected<ComptimeValue, core::Diagnostic>
            {
                if (Node.Kind == ComptimeValueKind::Uninitialized)
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span));
                }
                const auto* NodeLayout = Layouts.findLayout(Node.Type);
                if (Node.Kind == ComptimeValueKind::Aggregate && NodeLayout && !NodeLayout->Fields.empty())
                {
                    for (std::size_t I = 0U; I < NodeLayout->Fields.size() && I < Node.Elements.size(); ++I)
                    {
                        const auto& F = NodeLayout->Fields[I];
                        if (Offset >= F.ByteOffset && Offset + *ReqSize <= F.ByteOffset + F.ByteSize)
                        {
                            return ReadFromNode(Node.Elements[I], Offset - F.ByteOffset);
                        }
                    }
                    // Byte falls in inter-field or tail padding -> INK-S0905.
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
                if (Node.Kind == ComptimeValueKind::Aggregate && Types.get(Node.Type).Kind == hir::SemTypeKind::Array)
                {
                    const auto ElemSz = byteSizeOfType(Types.get(Node.Type).ElementType);
                    if (!ElemSz || *ElemSz == 0U)
                    {
                        return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                    }
                    const std::uint64_t Idx = Offset / *ElemSz;
                    const std::uint64_t SubOff = Offset % *ElemSz;
                    const auto* Child = Node.projectedElement(Idx);
                    if (!Child || *ReqSize > *ElemSz - SubOff)
                    {
                        return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                    }
                    return ReadFromNode(*Child, SubOff);
                }
                if (Node.Kind == ComptimeValueKind::Union && !Node.Elements.empty() && NodeLayout && Node.ActiveUnionFieldIndex < NodeLayout->Fields.size())
                {
                    const auto& F = NodeLayout->Fields[Node.ActiveUnionFieldIndex];
                    if (Offset >= F.ByteOffset && Offset + *ReqSize <= F.ByteOffset + F.ByteSize)
                    {
                        return ReadFromNode(Node.Elements.front(), Offset - F.ByteOffset);
                    }
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
                const auto LeafSz = byteSizeOfType(Node.Type);
                if (!LeafSz || Offset > *LeafSz || *ReqSize > *LeafSz - Offset)
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
                std::vector<std::uint8_t> Buf(static_cast<std::size_t>(*LeafSz), 0U);
                if (!encodeScalarBytes(Node, Buf))
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
                ComptimeValue Out;
                if (!decodeScalarBytes(ExpectedType, std::span<const std::uint8_t>(Buf).subspan(static_cast<std::size_t>(Offset), static_cast<std::size_t>(*ReqSize)), Out))
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
                return Out;
            };
            return ReadFromNode(SlotIt->second, LocalOff);
        }
        if (Ptr.Position.SlotIndex >= Block->Capacity)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
        }

        if (Block->IsScalarRegion)
        {
            std::uint64_t LeafIdx = 0U;
            if (computeScalarLinearIndex(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, LeafIdx))
            {
                if (LeafIdx >= Block->InitBitmap.size() || !Block->InitBitmap[static_cast<std::size_t>(LeafIdx)])
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span));
                }
                ComptimeValue Out;
                const std::uint64_t ByteOff = LeafIdx * Block->ScalarLeafBytes;
                if (!decodeScalarBytes(Block->ScalarLeafType, std::span<const std::uint8_t>(Block->ScalarBytes).subspan(static_cast<std::size_t>(ByteOff), static_cast<std::size_t>(Block->ScalarLeafBytes)), Out))
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeAllocTable::readAt", "scalar decode mismatch"));
                }
                return Out;
            }
            // Reading a whole nested scalar array from ScalarBytes.
            hir::TypeId SubType = Block->ElementType;
            std::uint64_t LinearBase = Ptr.Position.SlotIndex * Block->ScalarLeafCountPerElem;
            std::uint64_t Stride = Block->ScalarLeafCountPerElem;
            for (const std::uint64_t Step : Ptr.Position.SubobjectPath)
            {
                const auto& Arr = Types.get(SubType);
                if (Arr.Kind != hir::SemTypeKind::Array || Step >= Arr.ArrayCount)
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span));
                }
                Stride /= Arr.ArrayCount;
                LinearBase += Step * Stride;
                SubType = Arr.ElementType;
            }
            for (std::uint64_t I = 0U; I < Stride; ++I)
            {
                if (!Block->InitBitmap[static_cast<std::size_t>(LinearBase + I)])
                {
                    return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span));
                }
            }
            const auto Reconstruct = [&, &Table = *this](this auto&& Self, hir::TypeId Ty, std::uint64_t StartLeaf, std::uint64_t LeafCount) -> ComptimeValue
            {
                const auto& Info = Table.Types.get(Ty);
                if (Info.Kind != hir::SemTypeKind::Array)
                {
                    ComptimeValue Leaf;
                    Table.decodeScalarBytes(Ty, std::span<const std::uint8_t>(Block->ScalarBytes).subspan(static_cast<std::size_t>(StartLeaf * Block->ScalarLeafBytes), static_cast<std::size_t>(Block->ScalarLeafBytes)), Leaf);
                    return Leaf;
                }
                std::vector<ComptimeValue> Items;
                Items.reserve(static_cast<std::size_t>(Info.ArrayCount));
                const std::uint64_t ChildLeaves = Info.ArrayCount > 0U ? LeafCount / Info.ArrayCount : 0U;
                for (std::uint64_t I = 0U; I < Info.ArrayCount; ++I)
                {
                    Items.push_back(Self(Info.ElementType, StartLeaf + I * ChildLeaves, ChildLeaves));
                }
                return ComptimeValue::makeAggregate(Ty, std::move(Items));
            };
            return Reconstruct(SubType, LinearBase, Stride);
        }

        std::optional<core::Diagnostic> Diag;
        const ComptimeValue* Node = locateNodeConst(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, true, &Diag, Source, Span);
        if (!Node)
        {
            return std::unexpected(Diag.value_or(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span)));
        }
        if (Node->Kind == ComptimeValueKind::Uninitialized || Node->UnderStage1Construction || Node->PendingOuterReady)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span));
        }
        return *Node;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::writeAt(const ConstPtrVal& Ptr, ComptimeValue Value, bool RequireUninitialized, core::SourceId Source, core::SourceRange Span)
    {
        if (Ptr.isNull() || Ptr.Position.IsRawOffset)
        {
            return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
        }
        if (const auto Err = validateBorrowChain(Ptr, Source, Span))
        {
            return Err;
        }
        if (const auto Err = checkMutableAccess(Ptr, Source, Span))
        {
            return Err;
        }
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block || Ptr.Position.SlotIndex >= Block->Capacity)
        {
            return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
        }

        const auto Key = fullPathKey(Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath);
        if (Block->IsScalarRegion)
        {
            std::uint64_t LeafIdx = 0U;
            if (computeScalarLinearIndex(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, LeafIdx))
            {
                const bool WasInit = LeafIdx < Block->InitBitmap.size() && Block->InitBitmap[static_cast<std::size_t>(LeafIdx)];
                if (RequireUninitialized && WasInit)
                {
                    return makeError<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Source, Span, "slot");
                }
                const std::uint64_t ByteOff = LeafIdx * Block->ScalarLeafBytes;
                if (!encodeScalarBytes(Value, std::span<std::uint8_t>(Block->ScalarBytes).subspan(static_cast<std::size_t>(ByteOff), static_cast<std::size_t>(Block->ScalarLeafBytes))))
                {
                    return makeError<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeAllocTable::writeAt", "scalar encode mismatch");
                }
                Block->InitBitmap[static_cast<std::size_t>(LeafIdx)] = true;
                if (!WasInit)
                {
                    if (const auto EndIt = Block->EndedSlots.find(Key); EndIt != Block->EndedSlots.end())
                    {
                        const bool PreserveMoveSlotGen = EndIt->second == SlotEndKind::MoveSlot && Ptr.Position.SubobjectPath.empty();
                        Block->EndedSlots.erase(EndIt);
                        if (!PreserveMoveSlotGen)
                        {
                            if (auto GenIt = Block->BorrowedGenerations.find(Key); GenIt != Block->BorrowedGenerations.end())
                            {
                                GenIt->second = allocateGeneration();
                            }
                        }
                    }
                }
                return std::nullopt;
            }

            // Writing an entire nested scalar array into ScalarBytes.
            hir::TypeId SubType = Block->ElementType;
            std::uint64_t LinearBase = Ptr.Position.SlotIndex * Block->ScalarLeafCountPerElem;
            std::uint64_t Stride = Block->ScalarLeafCountPerElem;
            for (const std::uint64_t Step : Ptr.Position.SubobjectPath)
            {
                const auto& Arr = Types.get(SubType);
                if (Arr.Kind != hir::SemTypeKind::Array || Step >= Arr.ArrayCount)
                {
                    return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
                }
                Stride /= Arr.ArrayCount;
                LinearBase += Step * Stride;
                SubType = Arr.ElementType;
            }
            const auto WriteArray = [&, &Table = *this](this auto&& Self, const ComptimeValue& CurVal, hir::TypeId Ty, std::uint64_t StartLeaf, std::uint64_t LeafCount) -> bool
            {
                const auto& Info = Table.Types.get(Ty);
                if (Info.Kind != hir::SemTypeKind::Array)
                {
                    const bool Ok = Table.encodeScalarBytes(CurVal, std::span<std::uint8_t>(Block->ScalarBytes).subspan(static_cast<std::size_t>(StartLeaf * Block->ScalarLeafBytes), static_cast<std::size_t>(Block->ScalarLeafBytes)));
                    if (Ok)
                    {
                        Block->InitBitmap[static_cast<std::size_t>(StartLeaf)] = true;
                    }
                    return Ok;
                }
                if (CurVal.Kind != ComptimeValueKind::Aggregate)
                {
                    return false;
                }
                const std::uint64_t ChildLeaves = Info.ArrayCount > 0U ? LeafCount / Info.ArrayCount : 0U;
                for (std::uint64_t I = 0U; I < Info.ArrayCount; ++I)
                {
                    const auto* Elem = CurVal.projectedElement(I);
                    INK_RETURN_IF(!Elem || !Self(*Elem, Info.ElementType, StartLeaf + I * ChildLeaves, ChildLeaves), false);
                }
                return true;
            };
            if (!WriteArray(Value, SubType, LinearBase, Stride))
            {
                return makeError<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Source, Span, "ComptimeAllocTable::writeAt", "nested scalar array encode failed");
            }
            return std::nullopt;
        }

        std::optional<core::Diagnostic> Diag;
        ComptimeValue* Node = locateNodeMutable(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, true, false, &Diag, Source, Span);
        if (!Node)
        {
            return Diag.value_or(makeError<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Source, Span, "slot"));
        }
        const bool WasInit = Node->Kind != ComptimeValueKind::Uninitialized;
        if (RequireUninitialized && WasInit)
        {
            return makeError<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Source, Span, "slot");
        }

        const auto EndIt = Block->EndedSlots.find(Key);
        const bool WasEnded = EndIt != Block->EndedSlots.end();
        const bool PreserveMoveSlotGen = !WasInit && WasEnded && EndIt->second == SlotEndKind::MoveSlot && Ptr.Position.SubobjectPath.empty();
        if (WasEnded)
        {
            Block->EndedSlots.erase(EndIt);
        }

        std::uint64_t InheritedGen = Node->ObjectGeneration;
        if (InheritedGen == 0U && !WasEnded)
        {
            if (const auto GenIt = Block->BorrowedGenerations.find(Key); GenIt != Block->BorrowedGenerations.end())
            {
                InheritedGen = GenIt->second;
            }
        }
        const std::uint64_t KeepObjGen = ((WasInit || PreserveMoveSlotGen || !WasEnded) && InheritedGen != 0U) ? InheritedGen : allocateGeneration();
        const std::uint64_t KeepIfaceGen = ((WasInit || !WasEnded) && Node->InterfaceViewGeneration != 0U) ? Node->InterfaceViewGeneration : allocateGeneration();
        const bool KeepReadonly = Node->IsReadonly;
        const hir::TypeId KeepDynamicClass = WasInit && Node->DynamicClassType.valid() ? Node->DynamicClassType : Value.DynamicClassType;

        // Union whole-value write checks active field overwrite preconditions.
        if (WasInit && Node->Kind == ComptimeValueKind::Union && Value.Kind == ComptimeValueKind::Union && Node->ActiveUnionFieldIndex != Value.ActiveUnionFieldIndex)
        {
            const auto* Info = Layouts.findNominalInfo(Node->Type);
            if (Info && Node->ActiveUnionFieldIndex < Info->Fields.size())
            {
                const auto OldFieldType = Info->Fields[Node->ActiveUnionFieldIndex].FieldType;
                if (!hir::hasTypeFlag(Types.get(OldFieldType).Flags, hir::TypeFlags::HasTrivialDrop))
                {
                    return makeError<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Source, Span, "union");
                }
            }
        }

        ComptimeValue OldNode = WasInit && !WasEnded ? std::move(*Node) : ComptimeValue{};
        *Node = std::move(Value);
        Node->ObjectGeneration = KeepObjGen;
        Node->InterfaceViewGeneration = KeepIfaceGen;
        Node->IsReadonly = KeepReadonly;
        if (KeepDynamicClass.valid())
        {
            Node->DynamicClassType = KeepDynamicClass;
        }
        if (WasInit && !WasEnded)
        {
            const auto SyncSubtree = [&Table = *this](this auto&& Self, const ComptimeValue& OldCur, ComptimeValue& NewCur, bool IsRoot) -> void
            {
                const bool SameLiveShape = OldCur.Kind != ComptimeValueKind::Uninitialized && OldCur.Kind == NewCur.Kind && OldCur.Type == NewCur.Type;
                if (!IsRoot)
                {
                    NewCur.ObjectGeneration = (SameLiveShape && OldCur.ObjectGeneration != 0U) ? OldCur.ObjectGeneration : Table.allocateGeneration();
                    NewCur.InterfaceViewGeneration = (SameLiveShape && OldCur.InterfaceViewGeneration != 0U) ? OldCur.InterfaceViewGeneration : Table.allocateGeneration();
                }
                const bool SameUnionActive = NewCur.Kind != ComptimeValueKind::Union || OldCur.ActiveUnionFieldIndex == NewCur.ActiveUnionFieldIndex;
                if (SameLiveShape && SameUnionActive && OldCur.Elements.size() == NewCur.Elements.size())
                {
                    for (std::size_t I = 0U; I < NewCur.Elements.size(); ++I)
                    {
                        Self(OldCur.Elements[I], NewCur.Elements[I], false);
                    }
                }
                else
                {
                    Table.refreshSubtreeGenerations(NewCur, false, false);
                }
            };
            SyncSubtree(OldNode, *Node, true);
        }
        else
        {
            refreshSubtreeGenerations(*Node, false, false);
        }
        if (Ptr.Position.SubobjectPath.empty() && Ptr.Position.SlotIndex < Block->InitBitmap.size())
        {
            Block->InitBitmap[static_cast<std::size_t>(Ptr.Position.SlotIndex)] = true;
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::writeAtPlacement(const ConstPtrVal& Ptr, ComptimeValue Value, bool IsDirectUnionFieldAddr, core::SourceId Source, core::SourceRange Span)
    {
        if (Ptr.isNull() || Ptr.Position.IsRawOffset)
        {
            return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
        }
        if (const auto Err = validateBorrowChain(Ptr, Source, Span))
        {
            return Err;
        }
        if (const auto Err = checkMutableAccess(Ptr, Source, Span))
        {
            return Err;
        }
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block || Ptr.Position.SlotIndex >= Block->Capacity)
        {
            return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
        }
        if (Block->IsScalarRegion)
        {
            const auto Key = fullPathKey(Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath);
            Block->EndedSlots.erase(Key);
            if (auto Err = writeAt(Ptr, std::move(Value), false, Source, Span))
            {
                return Err;
            }
            // Placement new over a scalar slot always issues a fresh generation after the write succeeds.
            if (auto GenIt = Block->BorrowedGenerations.find(Key); GenIt != Block->BorrowedGenerations.end())
            {
                GenIt->second = allocateGeneration();
            }
            return std::nullopt;
        }

        // Check parent union active field overwrite rules when placement-constructing a union field.
        if (!Ptr.Position.SubobjectPath.empty())
        {
            const std::span<const std::uint64_t> ParentPath(Ptr.Position.SubobjectPath.data(), Ptr.Position.SubobjectPath.size() - 1U);
            const std::uint64_t LeafFieldIdx = Ptr.Position.SubobjectPath.back();
            std::optional<core::Diagnostic> ParentDiag;
            if (ComptimeValue* Parent = locateNodeMutable(*Block, Ptr.Position.SlotIndex, ParentPath, true, false, &ParentDiag, Source, Span))
            {
                const auto* ParentInfo = Layouts.findNominalInfo(Parent->Type);
                const auto* ParentLayout = Layouts.findLayout(Parent->Type);
                if ((ParentInfo && ParentInfo->IsUnion) || (ParentLayout && ParentLayout->IsUnion))
                {
                    if (Parent->Kind == ComptimeValueKind::Union && Parent->ActiveUnionFieldIndex != ComptimeValue::InvalidIndex && !Parent->Elements.empty() && Parent->Elements.front().Kind != ComptimeValueKind::Uninitialized)
                    {
                        const auto* Info = Layouts.findNominalInfo(Parent->Type);
                        if (Info && Parent->ActiveUnionFieldIndex < Info->Fields.size())
                        {
                            const auto ActiveType = Info->Fields[Parent->ActiveUnionFieldIndex].FieldType;
                            if (!hir::hasTypeFlag(Types.get(ActiveType).Flags, hir::TypeFlags::HasTrivialDrop))
                            {
                                return makeError<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Source, Span, "union");
                            }
                        }
                    }
                    Parent->Kind = ComptimeValueKind::Union;
                    Parent->ActiveUnionFieldIndex = static_cast<std::uint32_t>(LeafFieldIdx);
                    Value.ObjectGeneration = allocateGeneration();
                    Value.InterfaceViewGeneration = allocateGeneration();
                    refreshSubtreeGenerations(Value, false, false);
                    Parent->Elements.clear();
                    Parent->Elements.push_back(std::move(Value));
                    if (ParentPath.empty() && Ptr.Position.SlotIndex < Block->InitBitmap.size())
                    {
                        Block->InitBitmap[static_cast<std::size_t>(Ptr.Position.SlotIndex)] = true;
                    }
                    return std::nullopt;
                }
            }
        }

        std::optional<core::Diagnostic> Diag;
        ComptimeValue* Node = locateNodeMutable(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, true, IsDirectUnionFieldAddr, &Diag, Source, Span);
        if (!Node)
        {
            return Diag.value_or(makeError<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Source, Span, "placement"));
        }
        if (Node->Kind != ComptimeValueKind::Uninitialized && Types.contains(Node->Type) && !hir::hasTypeFlag(Types.get(Node->Type).Flags, hir::TypeFlags::HasTrivialDrop))
        {
            return makeError<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Source, Span, "live nontrivial object");
        }
        const auto Key = fullPathKey(Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath);
        Block->EndedSlots.erase(Key);
        const bool KeepReadonly = Node->IsReadonly;
        *Node = std::move(Value);
        Node->ObjectGeneration = allocateGeneration();
        Node->InterfaceViewGeneration = allocateGeneration();
        Node->IsReadonly = KeepReadonly;
        refreshSubtreeGenerations(*Node, false, false);
        if (Ptr.Position.SubobjectPath.empty() && Ptr.Position.SlotIndex < Block->InitBitmap.size())
        {
            Block->InitBitmap[static_cast<std::size_t>(Ptr.Position.SlotIndex)] = true;
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::preparePlacementTarget(ConstPtrVal& Ptr, hir::TypeId ConstructedType, bool IsDirectUnionFieldAddr, core::SourceId Source, core::SourceRange Span)
    {
        if (Ptr.isNull() || Ptr.Position.IsRawOffset)
        {
            return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
        }
        if (const auto Err = validateBorrowChain(Ptr, Source, Span))
        {
            return Err;
        }
        if (const auto Err = checkMutableAccess(Ptr, Source, Span))
        {
            return Err;
        }
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block || Ptr.Position.SlotIndex >= Block->Capacity)
        {
            return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
        }
        if (Block->IsScalarRegion)
        {
            return std::nullopt;
        }
        if (!Ptr.Position.SubobjectPath.empty())
        {
            const std::span<const std::uint64_t> ParentPath(Ptr.Position.SubobjectPath.data(), Ptr.Position.SubobjectPath.size() - 1U);
            const std::uint64_t LeafFieldIdx = Ptr.Position.SubobjectPath.back();
            std::optional<core::Diagnostic> ParentDiag;
            if (ComptimeValue* Parent = locateNodeMutable(*Block, Ptr.Position.SlotIndex, ParentPath, true, false, &ParentDiag, Source, Span))
            {
                const auto* ParentInfo = Layouts.findNominalInfo(Parent->Type);
                const auto* ParentLayout = Layouts.findLayout(Parent->Type);
                if (Parent->Kind == ComptimeValueKind::Union || (ParentInfo && ParentInfo->IsUnion) || (ParentLayout && ParentLayout->IsUnion))
                {
                    if (Parent->Kind == ComptimeValueKind::Union && Parent->ActiveUnionFieldIndex != ComptimeValue::InvalidIndex && !Parent->Elements.empty() && Parent->Elements.front().Kind != ComptimeValueKind::Uninitialized)
                    {
                        hir::TypeId ActiveType;
                        if (ParentInfo && Parent->ActiveUnionFieldIndex < ParentInfo->Fields.size())
                        {
                            ActiveType = ParentInfo->Fields[Parent->ActiveUnionFieldIndex].FieldType;
                        }
                        else if (Parent->Elements.front().Type.valid())
                        {
                            ActiveType = Parent->Elements.front().Type;
                        }
                        if (ActiveType.valid() && Types.contains(ActiveType) && !hir::hasTypeFlag(Types.get(ActiveType).Flags, hir::TypeFlags::HasTrivialDrop))
                        {
                            return makeError<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Source, Span, "union");
                        }
                    }
                    Parent->Kind = ComptimeValueKind::Union;
                    Parent->ActiveUnionFieldIndex = static_cast<std::uint32_t>(LeafFieldIdx);
                    ComptimeValue Blank = ComptimeValue::makeUninitialized(ConstructedType);
                    Blank.ObjectGeneration = allocateGeneration();
                    Blank.InterfaceViewGeneration = allocateGeneration();
                    Parent->Elements.clear();
                    Parent->Elements.push_back(std::move(Blank));
                    if (Ptr.BorrowChain.size() >= Ptr.Position.SubobjectPath.size() + 2U)
                    {
                        Ptr.BorrowChain.back().ExpectedGeneration = Parent->Elements.front().ObjectGeneration;
                    }
                    return std::nullopt;
                }
            }
        }
        static_cast<void>(IsDirectUnionFieldAddr);
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::markSlotDeinited(const ConstPtrVal& Ptr, SlotEndKind End, core::SourceId Source, core::SourceRange Span)
    {
        if (Ptr.isNull() || Ptr.Position.IsRawOffset)
        {
            return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
        }
        if (const auto Err = validateBorrowChain(Ptr, Source, Span))
        {
            return Err;
        }
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block || Ptr.Position.SlotIndex >= Block->Capacity)
        {
            return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
        }

        const auto Key = fullPathKey(Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath);
        if (Block->IsScalarRegion)
        {
            std::uint64_t LeafIdx = 0U;
            if (computeScalarLinearIndex(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, LeafIdx))
            {
                if (LeafIdx >= Block->InitBitmap.size() || !Block->InitBitmap[static_cast<std::size_t>(LeafIdx)])
                {
                    return makeError<core::DiagnosticKind::SemaComptimeInvalidDrop>(Source, Span);
                }
                Block->InitBitmap[static_cast<std::size_t>(LeafIdx)] = false;
                Block->EndedSlots[Key] = End;
                return std::nullopt;
            }
            // Mark entire scalar subarray deinited.
            hir::TypeId SubType = Block->ElementType;
            std::uint64_t LinearBase = Ptr.Position.SlotIndex * Block->ScalarLeafCountPerElem;
            std::uint64_t Stride = Block->ScalarLeafCountPerElem;
            for (const std::uint64_t Step : Ptr.Position.SubobjectPath)
            {
                const auto& Arr = Types.get(SubType);
                Stride /= Arr.ArrayCount;
                LinearBase += Step * Stride;
                SubType = Arr.ElementType;
            }
            for (std::uint64_t I = 0U; I < Stride; ++I)
            {
                Block->InitBitmap[static_cast<std::size_t>(LinearBase + I)] = false;
            }
            Block->EndedSlots[Key] = End;
            for (auto& [PathKey, Gen] : Block->BorrowedGenerations)
            {
                if (isPrefixOf(Key, PathKey) && (PathKey.size() > Key.size() || End != SlotEndKind::MoveSlot))
                {
                    Gen = allocateGeneration();
                }
            }
            return std::nullopt;
        }

        std::optional<core::Diagnostic> Diag;
        ComptimeValue* Node = locateNodeMutable(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, false, false, &Diag, Source, Span);
        if (!Node || Node->Kind == ComptimeValueKind::Uninitialized)
        {
            return makeError<core::DiagnosticKind::SemaComptimeInvalidDrop>(Source, Span);
        }

        const hir::TypeId SavedType = Node->Type;
        const std::uint64_t SavedObjGen = Node->ObjectGeneration;
        const bool SavedReadonly = Node->IsReadonly;

        // Refresh all descendant generations and interface view generation; keep target's own ObjectGeneration until rebuild.
        refreshSubtreeGenerations(*Node, false, true);
        Node->Kind = ComptimeValueKind::Uninitialized;
        Node->Payload = std::monostate{};
        Node->Elements.clear();
        Node->PackedElements.reset();
        Node->ActiveUnionFieldIndex = ComptimeValue::InvalidIndex;
        Node->DynamicClassType = {};
        Node->Type = SavedType;
        Node->ObjectGeneration = SavedObjGen;
        Node->InterfaceViewGeneration = allocateGeneration();
        Node->IsReadonly = SavedReadonly;
        Block->EndedSlots[Key] = End;
        if (Ptr.Position.SubobjectPath.empty() && Ptr.Position.SlotIndex < Block->InitBitmap.size())
        {
            Block->InitBitmap[static_cast<std::size_t>(Ptr.Position.SlotIndex)] = false;
        }
        // Moving out an active union field clears its parent's active field index.
        if (End == SlotEndKind::MovePlace && !Ptr.Position.SubobjectPath.empty())
        {
            const std::span<const std::uint64_t> ParentPath(Ptr.Position.SubobjectPath.data(), Ptr.Position.SubobjectPath.size() - 1U);
            if (ComptimeValue* Parent = locateNodeMutable(*Block, Ptr.Position.SlotIndex, ParentPath, false, false, nullptr, Source, Span))
            {
                if (Parent->Kind == ComptimeValueKind::Union)
                {
                    Parent->ActiveUnionFieldIndex = ComptimeValue::InvalidIndex;
                    Parent->Elements.clear();
                }
            }
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::swapSlots(const ConstPtrVal& Left, const ConstPtrVal& Right, hir::TypeId ElemType, core::SourceId Source, core::SourceRange Span)
    {
        if (Left.isNull() || Right.isNull() || Left.Position.IsRawOffset || Right.Position.IsRawOffset)
        {
            return makeError<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Source, Span);
        }
        if (const auto Err = validateBorrowChain(Left, Source, Span))
        {
            return Err;
        }
        if (const auto Err = validateBorrowChain(Right, Source, Span))
        {
            return Err;
        }
        if (const auto Err = checkMutableAccess(Left, Source, Span))
        {
            return Err;
        }
        if (const auto Err = checkMutableAccess(Right, Source, Span))
        {
            return Err;
        }
        // Self-swap is a no-op and preserves all generations.
        if (Left.Origin == Right.Origin && Left.AllocOrBlobId == Right.AllocOrBlobId && Left.Position.SlotIndex == Right.Position.SlotIndex && Left.Position.SubobjectPath == Right.Position.SubobjectPath)
        {
            return std::nullopt;
        }

        const ConstValPool EmptyPool;
        auto LeftVal = readAt(Left, ElemType, EmptyPool, Source, Span);
        if (!LeftVal)
        {
            return LeftVal.error();
        }
        auto RightVal = readAt(Right, ElemType, EmptyPool, Source, Span);
        if (!RightVal)
        {
            return RightVal.error();
        }

        if (const auto Err = writeAt(Left, std::move(*RightVal), false, Source, Span))
        {
            return Err;
        }
        if (const auto Err = writeAt(Right, std::move(*LeftVal), false, Source, Span))
        {
            return Err;
        }

        // Refresh all inline subobject and scalar-region generations on both swapped slots, preserving root generations.
        const auto RefreshInlineBorrows = [&](const ConstPtrVal& Target)
        {
            auto* Block = findMutableBlock(Target.AllocOrBlobId);
            if (!Block)
            {
                return;
            }
            const auto Prefix = fullPathKey(Target.Position.SlotIndex, Target.Position.SubobjectPath);
            for (auto& [PathKey, Gen] : Block->BorrowedGenerations)
            {
                if (isPrefixOf(Prefix, PathKey) && PathKey.size() > Prefix.size())
                {
                    Gen = allocateGeneration();
                }
            }
            if (!Block->IsScalarRegion)
            {
                if (auto* Node = locateNodeMutable(*Block, Target.Position.SlotIndex, Target.Position.SubobjectPath, false, false, nullptr, Source, Span))
                {
                    refreshSubtreeGenerations(*Node, false, false);
                }
            }
        };
        RefreshInlineBorrows(Left);
        RefreshInlineBorrows(Right);
        return std::nullopt;
    }

    std::expected<ComptimeValue, core::Diagnostic> ComptimeAllocTable::takeBufferElement(const ConstPtrVal& BufBase, std::uint64_t BufLen, std::uint64_t Index, hir::TypeId ExpectedElemType, core::SourceId Source, core::SourceRange Span)
    {
        if (BufBase.isNull() || BufBase.Origin != PtrOriginKind::ComptimeHeap || BufBase.Position.SlotIndex != 0U || !BufBase.Position.SubobjectPath.empty() || BufBase.Position.ByteOffset != 0U)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeInvalidBufferTake>(Source, Span, "buffer must be a complete allocation from allocBuffer"));
        }
        if (const auto Err = validateBorrowChain(BufBase, Source, Span))
        {
            return std::unexpected(*Err);
        }
        if (const auto Err = checkMutableAccess(BufBase, Source, Span))
        {
            return std::unexpected(*Err);
        }
        const auto* Block = findBlock(BufBase.AllocOrBlobId);
        if (!Block || Block->AllocKind != ComptimeAllocKind::RawBuffer || Block->Capacity != BufLen || Block->ElementType != ExpectedElemType)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeInvalidBufferTake>(Source, Span, "buffer does not match full RawBuffer capacity or element type"));
        }
        if (Index >= BufLen)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeIndexOutOfBounds>(Source, Span, std::to_string(Index), BufLen));
        }

        ConstPtrVal ElemPtr = BufBase;
        ElemPtr.Position.SlotIndex = Index;
        if (!Block->IsLogicalSlotStorage)
        {
            ElemPtr.Position.ByteOffset = Index * Block->ElementByteSize;
        }
        ElemPtr.BorrowChain.resize(1U);
        if (!Block->IsScalarRegion)
        {
            const auto It = Block->ObjectSlots.find(Index);
            if (It == Block->ObjectSlots.end() || It->second.Kind == ComptimeValueKind::Uninitialized)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span));
            }
            if (It->second.DynamicClassType.valid() && It->second.DynamicClassType != ExpectedElemType)
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaComptimeInvalidBufferTake>(Source, Span, "dynamic class type does not match target element type"));
            }
            if (It->second.ObjectGeneration != 0U)
            {
                ElemPtr.BorrowChain.push_back(BorrowGenerationHop{Block->AllocId, Index, It->second.ObjectGeneration});
            }
        }
        const ConstValPool EmptyPool;
        auto Val = readAt(ElemPtr, ExpectedElemType, EmptyPool, Source, Span);
        if (!Val)
        {
            return std::unexpected(std::move(Val.error()));
        }
        if (const auto Err = markSlotDeinited(ElemPtr, SlotEndKind::MovePlace, Source, Span))
        {
            return std::unexpected(*Err);
        }
        return *Val;
    }

    bool ComptimeAllocTable::isSlotInitialized(const ConstPtrVal& Ptr) const noexcept
    {
        INK_RETURN_IF(Ptr.isNull() || Ptr.Position.IsRawOffset, false);
        INK_RETURN_IF(Ptr.Origin != PtrOriginKind::ComptimeLocal && Ptr.Origin != PtrOriginKind::ComptimeHeap, true);
        const auto* Block = findBlock(Ptr.AllocOrBlobId);
        INK_RETURN_IF(!Block || Ptr.Position.SlotIndex >= Block->Capacity, false);
        if (Block->IsScalarRegion)
        {
            std::uint64_t LeafIdx = 0U;
            if (computeScalarLinearIndex(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, LeafIdx))
            {
                return LeafIdx < Block->InitBitmap.size() && Block->InitBitmap[static_cast<std::size_t>(LeafIdx)];
            }
            hir::TypeId SubType = Block->ElementType;
            std::uint64_t LinearBase = Ptr.Position.SlotIndex * Block->ScalarLeafCountPerElem;
            std::uint64_t Stride = Block->ScalarLeafCountPerElem;
            for (const std::uint64_t Step : Ptr.Position.SubobjectPath)
            {
                const auto& Arr = Types.get(SubType);
                INK_RETURN_IF(Arr.Kind != hir::SemTypeKind::Array || Step >= Arr.ArrayCount, false);
                Stride /= Arr.ArrayCount;
                LinearBase += Step * Stride;
                SubType = Arr.ElementType;
            }
            for (std::uint64_t I = 0U; I < Stride; ++I)
            {
                INK_RETURN_IF(!Block->InitBitmap[static_cast<std::size_t>(LinearBase + I)], false);
            }
            return true;
        }
        const auto* Node = locateNodeConst(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, true, nullptr, {}, {});
        return Node != nullptr && Node->Kind != ComptimeValueKind::Uninitialized;
    }

    std::optional<hir::TypeId> ComptimeAllocTable::dynamicClassTypeAt(const ConstPtrVal& Ptr) const noexcept
    {
        INK_RETURN_IF(Ptr.Origin != PtrOriginKind::ComptimeLocal && Ptr.Origin != PtrOriginKind::ComptimeHeap, std::nullopt);
        const auto* Block = findBlock(Ptr.AllocOrBlobId);
        INK_RETURN_IF(!Block || Block->IsScalarRegion, std::nullopt);
        const auto* Node = locateNodeConst(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, false, nullptr, {}, {});
        return (Node && Node->DynamicClassType.valid()) ? std::optional(Node->DynamicClassType) : std::nullopt;
    }

    std::optional<std::uint32_t> ComptimeAllocTable::activeUnionFieldAt(const ConstPtrVal& Ptr) const noexcept
    {
        INK_RETURN_IF(Ptr.Origin != PtrOriginKind::ComptimeLocal && Ptr.Origin != PtrOriginKind::ComptimeHeap, std::nullopt);
        const auto* Block = findBlock(Ptr.AllocOrBlobId);
        INK_RETURN_IF(!Block || Block->IsScalarRegion, std::nullopt);
        const auto* Node = locateNodeConst(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, false, nullptr, {}, {});
        if (Node && Node->Kind == ComptimeValueKind::Union && Node->ActiveUnionFieldIndex != ComptimeValue::InvalidIndex)
        {
            return Node->ActiveUnionFieldIndex;
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::setUnderStage1Construction(const ConstPtrVal& Ptr, bool UnderStage1, core::SourceId Source, core::SourceRange Span)
    {
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block || Block->IsScalarRegion)
        {
            return std::nullopt;
        }
        if (auto* Node = locateNodeMutable(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, true, false, nullptr, Source, Span))
        {
            Node->UnderStage1Construction = UnderStage1;
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::setNodeReadonly(const ConstPtrVal& Ptr, bool Readonly, core::SourceId Source, core::SourceRange Span)
    {
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block)
        {
            return std::nullopt;
        }
        if (Ptr.Position.SubobjectPath.empty())
        {
            Block->IsReadonly = Readonly;
        }
        if (!Block->IsScalarRegion)
        {
            if (auto* Node = locateNodeMutable(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, false, false, nullptr, Source, Span))
            {
                Node->IsReadonly = Readonly;
            }
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::completeBaseCopy(const ConstPtrVal& Ptr, hir::TypeId Derived, core::SourceId Source, core::SourceRange Span)
    {
        const auto* Info = Layouts.findNominalInfo(Derived);
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        auto* Node = Block ? locateNodeMutable(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, false, false, nullptr, Source, Span) : nullptr;
        if (!Info || !Node || Node->Kind != ComptimeValueKind::Aggregate || Node->Elements.size() != Info->DirectFieldStartIndex)
        {
            return makeError<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Source, Span);
        }
        Node->Type = Derived;
        Node->DynamicClassType = Derived;
        Node->PendingOuterReady = false;
        Node->PendingOuterTargetAllocId = ComptimeValue::InvalidIndex;
        for (const auto& Field : Info->Fields.subspan(Info->DirectFieldStartIndex))
        {
            Node->Elements.push_back(ComptimeValue::makeUninitialized(Field.FieldType));
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::setPendingOuterReady(const ConstPtrVal& Ptr, std::uint32_t OuterTargetAllocId, core::SourceId Source, core::SourceRange Span)
    {
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block || Block->IsScalarRegion)
        {
            return std::nullopt;
        }
        if (auto* Node = locateNodeMutable(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, false, false, nullptr, Source, Span))
        {
            Node->PendingOuterReady = true;
            Node->PendingOuterTargetAllocId = OuterTargetAllocId;
        }
        return std::nullopt;
    }

    void ComptimeAllocTable::clearPendingOuterReady(std::uint32_t OuterTargetAllocId) noexcept
    {
        const auto ClearTree = [&](this auto&& Self, ComptimeValue& Node) -> void
        {
            if (Node.PendingOuterReady && Node.PendingOuterTargetAllocId == OuterTargetAllocId)
            {
                Node.PendingOuterReady = false;
                Node.PendingOuterTargetAllocId = ComptimeValue::InvalidIndex;
            }
            for (auto& Child : Node.Elements)
            {
                Self(Child);
            }
        };
        if (auto* Block = findMutableBlock(OuterTargetAllocId))
        {
            for (auto& [Idx, Node] : Block->ObjectSlots)
            {
                static_cast<void>(Idx);
                ClearTree(Node);
            }
        }
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::rollbackClassVptr(const ConstPtrVal& Ptr, hir::TypeId TargetBaseClass, core::SourceId Source, core::SourceRange Span)
    {
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block || Block->IsScalarRegion)
        {
            return std::nullopt;
        }
        if (auto* Node = locateNodeMutable(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, false, false, nullptr, Source, Span))
        {
            Node->DynamicClassType = TargetBaseClass;
        }
        return std::nullopt;
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::installClassVptr(const ConstPtrVal& Ptr, hir::TypeId DynamicClassType, core::SourceId Source, core::SourceRange Span)
    {
        auto* Block = findMutableBlock(Ptr.AllocOrBlobId);
        if (!Block || Block->IsScalarRegion)
        {
            return std::nullopt;
        }
        if (auto* Node = locateNodeMutable(*Block, Ptr.Position.SlotIndex, Ptr.Position.SubobjectPath, true, false, nullptr, Source, Span))
        {
            Node->DynamicClassType = DynamicClassType;
        }
        return std::nullopt;
    }

    std::optional<std::string> ComptimeAllocTable::readDynamicStringBytes(std::uint32_t AllocId) const
    {
        const auto* Block = findBlock(AllocId);
        INK_RETURN_IF(!Block || Block->AllocKind != ComptimeAllocKind::DynamicString, std::nullopt);
        return std::string(reinterpret_cast<const char*>(Block->ScalarBytes.data()), Block->ScalarBytes.size());
    }

    void ComptimeAllocTable::releaseSealedStringAlloc(std::uint32_t AllocId) noexcept
    {
        auto* Block = findMutableBlock(AllocId);
        if (!Block || Block->IsSealedString || Block->AllocKind != ComptimeAllocKind::DynamicString)
        {
            return;
        }
        UnsealedHeapBlocks.erase(AllocId);
        Block->IsSealedString = true;
        LiveHeapBytes = LiveHeapBytes >= Block->ChargedBytes ? LiveHeapBytes - Block->ChargedBytes : 0U;
    }

    std::optional<std::uint64_t> ComptimeAllocTable::activeByteSizeOf(const ConstPtrVal& Ptr, const ConstValPool* Pool) const noexcept
    {
        switch (Ptr.Origin)
        {
        case PtrOriginKind::ComptimeLocal:
        case PtrOriginKind::ComptimeHeap:
            if (const auto* Block = findBlock(Ptr.AllocOrBlobId); Block)
            {
                if (Ptr.Position.ByteDomainType.valid())
                {
                    return byteSizeOfType(Ptr.Position.ByteDomainType);
                }
                return Block->Capacity * Block->ElementByteSize;
            }
            return std::nullopt;
        case PtrOriginKind::StaticReadonlyBytes:
            return Pool ? std::optional(static_cast<std::uint64_t>(Pool->getReadonlyBytes(Ptr.AllocOrBlobId).size())) : std::nullopt;
        case PtrOriginKind::ReadonlySequence:
        case PtrOriginKind::RetainedStringBytes:
        case PtrOriginKind::ComptimeReadonlyCopy:
            if (Pool)
            {
                const auto& Slot = Pool->getReadonlySlot(Ptr.AllocOrBlobId);
                if (Slot.PackedElements)
                {
                    return static_cast<std::uint64_t>(Slot.PackedElements->size());
                }
                const auto ElemSize = byteSizeOfType(Slot.ElementType).value_or(0U);
                return static_cast<std::uint64_t>(Slot.Elements.size()) * ElemSize;
            }
            return std::nullopt;
        default:
            return std::nullopt;
        }
    }

    std::optional<core::Diagnostic> ComptimeAllocTable::verifyNoUnfreedHeapBlocks(std::uint32_t EpochMark, std::span<const std::uint32_t> PersistentRootAllocIds)
    {
        if (UnsealedHeapBlocks.lower_bound(EpochMark) == UnsealedHeapBlocks.end())
        {
            return std::nullopt;
        }
        std::unordered_set<std::uint32_t> Reachable;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> Worklist;

        const auto Enqueue = [&](std::uint32_t AllocId, std::uint32_t RootEpoch)
        {
            const auto* Block = findBlock(AllocId);
            if (!Block)
            {
                return;
            }
            if (Reachable.insert(AllocId).second)
            {
                Worklist.emplace_back(AllocId, RootEpoch);
            }
        };

        for (const std::uint32_t RootId : PersistentRootAllocIds)
        {
            if (const auto* Block = findBlock(RootId); Block)
            {
                Enqueue(RootId, Block->OwnerEpoch);
            }
        }

        const auto VisitValue = [&](this auto&& Self, const ComptimeValue& Val, std::uint32_t RootEpoch) -> void
        {
            if (Val.Kind == ComptimeValueKind::String && Val.IsDynamicStringHeap && Val.DynamicStringAllocId != ComptimeValue::InvalidIndex)
            {
                Enqueue(Val.DynamicStringAllocId, RootEpoch);
            }
            if (Val.Kind == ComptimeValueKind::Pointer || Val.Kind == ComptimeValueKind::SliceView || Val.Kind == ComptimeValueKind::FuncValue)
            {
                if (Val.PtrPayload.Origin == PtrOriginKind::ComptimeHeap || Val.PtrPayload.Origin == PtrOriginKind::ComptimeLocal)
                {
                    Enqueue(Val.PtrPayload.AllocOrBlobId, RootEpoch);
                }
                if (Val.ClosureEnvPtr.Origin == PtrOriginKind::ComptimeHeap || Val.ClosureEnvPtr.Origin == PtrOriginKind::ComptimeLocal)
                {
                    Enqueue(Val.ClosureEnvPtr.AllocOrBlobId, RootEpoch);
                }
                if (Val.InlineClosureEnv)
                {
                    Self(*Val.InlineClosureEnv, RootEpoch);
                }
            }
            for (const auto& Child : Val.Elements)
            {
                Self(Child, RootEpoch);
            }
        };

        while (!Worklist.empty())
        {
            const auto [CurId, RootEpoch] = Worklist.back();
            Worklist.pop_back();
            auto* Block = findMutableBlock(CurId);
            if (!Block)
            {
                continue;
            }
            if (Block->Origin == PtrOriginKind::ComptimeHeap && RootEpoch < Block->OwnerEpoch)
            {
                Block->OwnerEpoch = RootEpoch;
            }
            for (const auto& [Idx, Node] : Block->ObjectSlots)
            {
                static_cast<void>(Idx);
                if (Node.Kind != ComptimeValueKind::Uninitialized)
                {
                    VisitValue(Node, RootEpoch);
                }
            }
        }

        for (auto It = UnsealedHeapBlocks.lower_bound(EpochMark); It != UnsealedHeapBlocks.end(); ++It)
        {
            const auto& Block = Blocks.find(*It)->second;
            if (Block.OwnerEpoch >= EpochMark && !Reachable.contains(Block.AllocId))
            {
                return makeError<core::DiagnosticKind::SemaComptimeHeapLeak>(Block.AllocSource, Block.AllocSpan);
            }
        }
        return std::nullopt;
    }
} // namespace ink::sema
