#ifndef INK_SEMA_COMPTIME_COMPTIME_VALUE_H
#define INK_SEMA_COMPTIME_COMPTIME_VALUE_H

#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/core_define.h"
#include "ink/hir/types.h"

#include <bit>
#include <cstdint>
#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    struct OptionalRepresentation
    {
            static constexpr std::size_t Storage = 0U;
            static constexpr std::size_t Engaged = 1U;
            static constexpr std::size_t FieldCount = 2U;
            static constexpr std::uint32_t Empty = 0U;
            static constexpr std::uint32_t Item = 1U;
    };

    enum class PtrOriginKind : std::uint8_t
    {
        Null,
        ComptimeLocal,
        ComptimeHeap,
        StaticGlobal,
        FunctionSym,
        ComptimeReadonlyCopy,
        ReadonlySequence,
        StaticReadonlyBytes,
        AttrRecordSlot,
        RetainedStringBytes,
    };

    enum class ComptimeAllocKind : std::uint8_t
    {
        LocalSlot = 0,
        SingleObject,
        RawBuffer,
        DynamicArray,
        DynamicString,
        ClosureEnv,
    };

    enum class SlotEndKind : std::uint8_t
    {
        MoveSlot,
        ExplicitDrop,
        MovePlace,
        Other,
    };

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
        ClosureEntry,
        StaticGlobalAddr,
        StaticGlobalSlice,
        Uninitialized,
        Aggregate,
        Union,
        Pointer,
        SliceView,
        FuncValue,
        CodeFragment,
        RuntimeTypeInfoVal,
        AttrInfoHandle,
        UntypedFloatLiteral,
    };

    struct ComptimeFuncSym
    {
            hir::DefId FuncDef;
            const hir::MonomorphKey* InstanceKey = nullptr;

            bool operator==(const ComptimeFuncSym&) const noexcept = default;
    };

    struct ComptimeClosureEntry
    {
            hir::TypeId ClosureType;
            hir::TypeId TargetFuncType;

            bool operator==(const ComptimeClosureEntry&) const noexcept = default;
    };

    struct ComptimeGlobalAddr
    {
            hir::DefId GlobalDef;
            const hir::MonomorphKey* HostInstance = nullptr;
            std::uint64_t ByteOffset = 0;

            bool operator==(const ComptimeGlobalAddr&) const noexcept = default;
    };

    // A slice preserves the original array identity. Its offset and length
    // are element counts, independent of the host address space.
    struct ComptimeGlobalSlice
    {
            hir::DefId GlobalDef;
            const hir::MonomorphKey* HostInstance = nullptr;
            std::uint64_t Length = 0;
            std::uint64_t Offset = 0;

            bool operator==(const ComptimeGlobalSlice&) const noexcept = default;
    };

    struct BorrowGenerationHop
    {
            std::uint32_t AllocId = 0;
            std::uint64_t SubobjectOrdinal = 0;
            std::uint64_t ExpectedGeneration = 0;

            bool operator==(const BorrowGenerationHop&) const noexcept = default;
    };

    struct PtrPosition
    {
            bool UsesLogicalSlot = false;
            std::uint64_t ByteOffset = 0;
            std::uint64_t SlotIndex = 0;
            std::vector<std::uint64_t> SubobjectPath;
            std::uint64_t InnerByteOffset = 0;
            bool IsRawOffset = false;

            // On a layout-free parent the first laid-out child starts a new addressing domain.
            hir::TypeId ByteDomainType;
            std::size_t ByteDomainDepth = 0;
            std::optional<std::uint64_t> LogicalArrayLength;

            std::uint64_t offsetInDomain() const noexcept
            {
                if (!UsesLogicalSlot)
                {
                    return ByteOffset;
                }
                if (SubobjectPath.empty())
                {
                    return SlotIndex;
                }
                return LogicalArrayLength ? SubobjectPath.back() : static_cast<std::uint64_t>(IsRawOffset);
            }

            std::size_t domainDepth() const noexcept
            {
                return UsesLogicalSlot ? SubobjectPath.size() - LogicalArrayLength.has_value() : ByteDomainDepth;
            }

            bool operator==(const PtrPosition&) const noexcept = default;
    };

    struct ConstPtrVal
    {
            PtrOriginKind Origin = PtrOriginKind::Null;
            std::uint32_t AllocOrBlobId = 0;
            hir::DefId TargetSymbolDef;
            const hir::MonomorphKey* TargetInstance = nullptr;
            std::optional<ComptimeClosureEntry> ClosureEntry;
            hir::TypeId TargetInterfaceType;
            hir::TypeId InterfaceImplType;
            std::uint64_t ExpectedInterfaceViewGeneration = 0;
            hir::TypeId StaticClassViewType;
            PtrPosition Position;
            std::vector<BorrowGenerationHop> BorrowChain;
            bool IsReadonly = true;
            bool IsNull = false;

            static ConstPtrVal makeNull(bool IsReadonly = true) noexcept
            {
                ConstPtrVal Result;
                Result.Origin = PtrOriginKind::Null;
                Result.IsReadonly = IsReadonly;
                Result.IsNull = true;
                return Result;
            }

            bool isNull() const noexcept
            {
                return Origin == PtrOriginKind::Null || IsNull;
            }
    };

    struct ComptimeValue
    {
            static constexpr std::uint32_t InvalidIndex = std::numeric_limits<std::uint32_t>::max();
            using PayloadType = std::variant<std::monostate, bool, char32_t, core::IntegerBits, float, double, std::string, hir::TypeId, ComptimeFuncSym, ComptimeClosureEntry, ComptimeGlobalAddr, ComptimeGlobalSlice>;

            ComptimeValueKind Kind = ComptimeValueKind::Uninitialized;
            hir::TypeId Type;
            PayloadType Payload;
            // Aggregates store logical children in declaration order. Union snapshots
            // contain only the active child, independently of its declaration index.
            std::vector<ComptimeValue> Elements{};
            std::uint32_t ActiveUnionFieldIndex = InvalidIndex;
            // Nonempty array repeats store one element. The array type owns
            // the count, so even a target-sized constant takes bounded space.
            bool IsArrayRepeat = false;

            // Exact IEEE-754 bit patterns so signaling/quiet NaN payloads survive evaluation untouched.
            std::uint32_t Float32Bits = 0;
            std::uint64_t Float64Bits = 0;
            // Node-level object lifetime, interface view generation, mutability and Stage 1 state.
            std::uint64_t ObjectGeneration = 0;
            std::uint64_t InterfaceViewGeneration = 0;
            bool IsReadonly = false;
            bool UnderStage1Construction = false;
            bool PendingOuterReady = false;
            std::uint32_t PendingOuterTargetAllocId = InvalidIndex;
            std::uint32_t BlobOrFragmentId = InvalidIndex;
            bool IsDynamicStringHeap = false;
            std::uint32_t DynamicStringAllocId = InvalidIndex;
            ConstPtrVal PtrPayload;
            std::uint64_t SliceLen = 0;
            ConstPtrVal ClosureEnvPtr;
            std::shared_ptr<ComptimeValue> InlineClosureEnv;
            hir::TypeId DynamicClassType;
            std::optional<std::uint32_t> HiddenStageViewIndex;
            std::uint32_t HiddenAttrRecordSlotId = InvalidIndex;
            hir::DefId HiddenBoundMemberDef;
            hir::TypeId HiddenBoundOwnerType;
            const hir::MonomorphKey* HiddenBoundMemberInstance = nullptr;
            std::shared_ptr<const std::vector<std::uint8_t>> PackedElements;

            bool hasUniformElements() const;

            // The caller checks the logical bound against the array type.
            const ComptimeValue* projectedElement(std::uint64_t Index) const noexcept
            {
                const auto Physical = IsArrayRepeat ? 0U : Index;
                return Physical < Elements.size() ? &Elements[Physical] : nullptr;
            }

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
                return std::bit_cast<float>(Float32Bits);
            }

            double float64Value() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::Float64);
                return std::bit_cast<double>(Float64Bits);
            }

            std::uint32_t float32Bits() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::Float32);
                return Float32Bits;
            }

            std::uint64_t float64Bits() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::Float64);
                return Float64Bits;
            }

            const std::string& stringValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::String || Kind == ComptimeValueKind::UntypedFloatLiteral);
                return std::get<std::string>(Payload);
            }

            hir::TypeId metaTypeValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::MetaType || Kind == ComptimeValueKind::RuntimeTypeInfoVal);
                return std::get<hir::TypeId>(Payload);
            }

            ComptimeFuncSym funcSymValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::FuncSym);
                return std::get<ComptimeFuncSym>(Payload);
            }

            ComptimeClosureEntry closureEntryValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::ClosureEntry);
                return std::get<ComptimeClosureEntry>(Payload);
            }

            ComptimeGlobalAddr globalAddrValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::StaticGlobalAddr);
                return std::get<ComptimeGlobalAddr>(Payload);
            }

            ComptimeGlobalSlice globalSliceValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::StaticGlobalSlice);
                return std::get<ComptimeGlobalSlice>(Payload);
            }

            const ConstPtrVal& ptrValue() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::Pointer || Kind == ComptimeValueKind::SliceView || Kind == ComptimeValueKind::FuncValue);
                return PtrPayload;
            }

            std::uint32_t codeFragmentIndex() const noexcept
            {
                INK_CHECK(Kind == ComptimeValueKind::CodeFragment);
                return BlobOrFragmentId;
            }

            static ComptimeValue makeVoid(hir::TypeId Type) noexcept;
            static ComptimeValue makeBool(hir::TypeId Type, bool Value) noexcept;
            static ComptimeValue makeChar(hir::TypeId Type, char32_t Value) noexcept;
            static ComptimeValue makeSignedInt(hir::TypeId Type, core::IntegerBits Value) noexcept;
            static ComptimeValue makeUnsignedInt(hir::TypeId Type, core::IntegerBits Value) noexcept;
            static ComptimeValue makeFloat32(hir::TypeId Type, float Value) noexcept;
            static ComptimeValue makeFloat64(hir::TypeId Type, double Value) noexcept;
            static ComptimeValue makeFloat32Bits(hir::TypeId Type, std::uint32_t Bits) noexcept;
            static ComptimeValue makeFloat64Bits(hir::TypeId Type, std::uint64_t Bits) noexcept;
            static ComptimeValue makeUntypedFloatLiteral(hir::TypeId Type, std::string RawText);
            static ComptimeValue makeString(hir::TypeId Type, std::string Value);
            static ComptimeValue makeReadonlyBlobString(hir::TypeId Type, std::uint32_t BlobId, std::string Text);
            static ComptimeValue makeDynamicString(hir::TypeId Type, std::uint32_t HeapAllocId);
            static ComptimeValue makeNullPtr(hir::TypeId Type) noexcept;
            static ComptimeValue makeMetaType(hir::TypeId Type, hir::TypeId TargetType) noexcept;
            static ComptimeValue makeRuntimeTypeInfo(hir::TypeId Type, hir::TypeId TargetType) noexcept;
            static ComptimeValue makeCodeFragment(hir::TypeId Type, std::uint32_t FragmentIndex) noexcept;
            static ComptimeValue makeAttrInfoHandle(hir::TypeId Type, std::uint32_t AttrSlotId) noexcept;
            static ComptimeValue makeFuncSym(hir::TypeId Type, hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey = nullptr) noexcept;
            static ComptimeValue makeClosureEntry(hir::TypeId Type, hir::TypeId ClosureType, hir::TypeId TargetFuncType) noexcept;
            static ComptimeValue makeGlobalAddr(hir::TypeId Type, hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance = nullptr, std::uint64_t ByteOffset = 0) noexcept;
            static ComptimeValue makeGlobalSlice(hir::TypeId Type, hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance, std::uint64_t Length, std::uint64_t Offset = 0) noexcept;
            static ComptimeValue makePointer(hir::TypeId Type, ConstPtrVal Ptr);
            static ComptimeValue makeSliceView(hir::TypeId Type, ConstPtrVal BasePtr, std::uint64_t Length);
            static ComptimeValue makeFuncValue(hir::TypeId Type, ConstPtrVal EntryPtr, ConstPtrVal EnvPtr = {}, std::shared_ptr<ComptimeValue> InlineEnv = {});
            static ComptimeValue makeUninitialized(hir::TypeId Type) noexcept;
            static ComptimeValue makeAggregate(hir::TypeId Type, std::vector<ComptimeValue> Elements);
            static ComptimeValue makePackedAggregate(hir::TypeId Type, std::shared_ptr<const std::vector<std::uint8_t>> PackedBytes);
            static ComptimeValue makeRepeatedArray(hir::TypeId Type, ComptimeValue Element);
            static ComptimeValue makeOptional(const SemaSession& Session, hir::TypeId Type, std::optional<ComptimeValue> Payload);
            static ComptimeValue makeUnion(hir::TypeId Type, std::uint32_t FieldIndex, ComptimeValue FieldValue);
    };

    // Backing store shared by ComptimeReadonlyCopy, ReadonlySequence and RetainedStringBytes.
    struct ComptimeReadonlySlot
    {
            hir::TypeId ElementType;
            std::vector<ComptimeValue> Elements;
            std::shared_ptr<const std::vector<std::uint8_t>> PackedElements;
            std::uint64_t LogicalLength = 0;
            std::uint32_t OriginalAllocId = ComptimeValue::InvalidIndex;
    };

    class ConstValPool final
    {
        public:
            ConstValPool() = default;

            hir::ConstValId intern(ComptimeValue Value);
            // Generic arguments canonicalize storage before HIR compares pool IDs.
            std::optional<hir::GenericArg> internValueArgument(const hir::TypeTable& Types, ComptimeValue Value);
            const ComptimeValue& get(hir::ConstValId Id) const noexcept;
            std::uint32_t size() const noexcept;

            std::uint32_t internReadonlyBytes(std::vector<std::uint8_t> Bytes);
            std::span<const std::uint8_t> getReadonlyBytes(std::uint32_t BlobId) const noexcept;
            std::uint32_t readonlyBlobCount() const noexcept;

            std::uint32_t internReadonlySlot(ComptimeReadonlySlot Slot);
            std::uint32_t retainStringBytes(std::uint32_t OriginalAllocId, ComptimeReadonlySlot Slot);
            std::optional<std::uint32_t> findRetainedStringSlot(std::uint32_t OriginalAllocId) const noexcept;
            const ComptimeReadonlySlot& getReadonlySlot(std::uint32_t SlotId) const noexcept;
            std::uint32_t readonlySlotCount() const noexcept;

            std::uint32_t allocateAttrRecordSlot(ComptimeValue RecordVal);
            const ComptimeValue& getAttrRecordSlot(std::uint32_t SlotId) const noexcept;
            std::uint32_t attrRecordSlotCount() const noexcept;

        private:
            std::deque<ComptimeValue> Values;
            std::unordered_multimap<std::size_t, hir::ConstValId> ByHash;
            std::deque<std::vector<std::uint8_t>> ReadonlyBlobs;
            std::unordered_map<std::string_view, std::uint32_t> ReadonlyBlobDedup;
            std::deque<ComptimeReadonlySlot> ReadonlySlots;
            std::unordered_map<std::uint32_t, std::uint32_t> RetainedSlotByAlloc;
            std::deque<ComptimeValue> AttrRecordSlots;
    };
} // namespace ink::sema

#endif
