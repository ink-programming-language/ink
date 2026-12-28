#ifndef INK_SEMA_COMPTIME_COMPTIME_ALLOC_TABLE_H
#define INK_SEMA_COMPTIME_COMPTIME_ALLOC_TABLE_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/layout.h"
#include "ink/hir/types.h"
#include "ink/sema/comptime/comptime_value.h"

#include <cstdint>
#include <set>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    struct ComptimeAllocBlock
    {
            std::uint32_t AllocId = 0;
            std::uint32_t OwnerEpoch = 0;
            PtrOriginKind Origin = PtrOriginKind::ComptimeLocal;
            ComptimeAllocKind AllocKind = ComptimeAllocKind::LocalSlot;
            hir::TypeId ElementType;
            std::uint64_t Capacity = 0;
            std::uint64_t ElementByteSize = 0;
            std::uint64_t ChargedBytes = 0;
            std::uint64_t RootGeneration = 0;
            bool IsLogicalSlotStorage = false;
            bool IsScalarRegion = false;
            hir::TypeId ScalarLeafType;
            std::uint64_t ScalarLeafBytes = 0;
            std::uint64_t ScalarLeafCountPerElem = 1;
            bool IsReadonly = false;
            bool IsSealedString = false;
            std::vector<bool> InitBitmap;
            std::vector<std::uint8_t> ScalarBytes;
            std::map<std::vector<std::uint64_t>, std::uint64_t> BorrowedGenerations;
            std::map<std::vector<std::uint64_t>, SlotEndKind> EndedSlots;
            std::map<std::vector<std::uint64_t>, ComptimeValue> SparseSubobjects;
            std::unordered_map<std::uint64_t, ComptimeValue> ObjectSlots;
            core::SourceId AllocSource;
            core::SourceRange AllocSpan;
    };

    class ComptimeAllocTable final
    {
        public:
            ComptimeAllocTable(const hir::TypeTable& Types, const hir::LayoutTable& Layouts, std::uint64_t MaxHeapBytes, std::uint64_t MaxHeapSlots);

            const hir::TypeTable& types() const noexcept
            {
                return Types;
            }

            const hir::LayoutTable& layouts() const noexcept
            {
                return Layouts;
            }

            void trackProjectedOwner(ConstPtrVal& Ptr, ComptimeAllocBlock& Block, ComptimeValue& Node);
            std::uint64_t allocateGeneration() noexcept;
            std::uint32_t markEvaluationEpoch() const noexcept;
            std::uint64_t liveHeapBytes() const noexcept
            {
                return LiveHeapBytes;
            }

            std::uint64_t liveHeapSlots() const noexcept
            {
                return LiveHeapSlots;
            }

            std::uint64_t maxHeapBytes() const noexcept
            {
                return MaxHeapBytes;
            }

            std::uint64_t maxHeapSlots() const noexcept
            {
                return MaxHeapSlots;
            }

            const ComptimeAllocBlock* findBlock(std::uint32_t AllocId) const noexcept;
            ComptimeAllocBlock* findMutableBlock(std::uint32_t AllocId) noexcept;

            std::uint32_t allocateLocalSlot(hir::TypeId Type, bool IsReadonly, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> releaseLocalSlot(std::uint32_t AllocId, core::SourceId Source, core::SourceRange Span);
            std::expected<std::uint32_t, core::Diagnostic> allocateHeapBlock(ComptimeAllocKind AllocKind, hir::TypeId ElemType, std::uint64_t Count, core::SourceId Source, core::SourceRange Span);
            std::expected<std::uint32_t, core::Diagnostic> allocateDynamicString(std::string_view Utf8Bytes, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> freeHeapBlock(std::uint32_t AllocId, ComptimeAllocKind ExpectedKind, core::SourceId Source, core::SourceRange Span);

            ConstPtrVal makeRootPtr(std::uint32_t AllocId, bool IsReadonly);
            std::expected<ConstPtrVal, core::Diagnostic> projectField(const ConstPtrVal& Base, hir::TypeId OwnerType, std::uint32_t FieldIndex, hir::TypeId FieldType, bool ReadonlyAccess, bool AllowUninitUnionLeaf, core::SourceId Source, core::SourceRange Span);
            std::expected<ConstPtrVal, core::Diagnostic> projectTupleElement(const ConstPtrVal& Base, hir::TypeId TupleType, std::uint32_t ElemIndex, hir::TypeId ElemType, bool ReadonlyAccess, core::SourceId Source, core::SourceRange Span);
            std::expected<ConstPtrVal, core::Diagnostic> projectIndex(const ConstPtrVal& Base, hir::TypeId ContainerType, std::uint64_t Index, std::uint64_t BoundLength, bool IsSliceBase, bool ReadonlyAccess, core::SourceId Source, core::SourceRange Span);
            std::expected<ConstPtrVal, core::Diagnostic> stepPointer(const ConstPtrVal& Ptr, hir::TypeId ElemType, std::int64_t Delta, core::SourceId Source, core::SourceRange Span, const ConstValPool* Pool = nullptr);
            bool containsSliceRange(const ConstPtrVal& Base, hir::TypeId ElementType, std::uint64_t Count, core::SourceId Source, core::SourceRange Span, const ConstValPool& Pool);
            std::expected<ConstPtrVal, core::Diagnostic> bindInterfaceView(const ConstPtrVal& ObjectPtr, hir::TypeId ImplType, hir::TypeId InterfaceType, bool IsReadonly, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> checkMutableAccess(const ConstPtrVal& Ptr, core::SourceId Source, core::SourceRange Span) const;

            std::expected<ComptimeValue, core::Diagnostic> readAt(const ConstPtrVal& Ptr, hir::TypeId ExpectedType, const ConstValPool& Pool, core::SourceId Source, core::SourceRange Span) const;
            std::optional<core::Diagnostic> writeAt(const ConstPtrVal& Ptr, ComptimeValue Value, bool RequireUninitialized, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> writeAtPlacement(const ConstPtrVal& Ptr, ComptimeValue Value, bool IsDirectUnionFieldAddr, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> preparePlacementTarget(ConstPtrVal& Ptr, hir::TypeId ConstructedType, bool IsDirectUnionFieldAddr, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> markSlotDeinited(const ConstPtrVal& Ptr, SlotEndKind End, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> swapSlots(const ConstPtrVal& Left, const ConstPtrVal& Right, hir::TypeId ElemType, core::SourceId Source, core::SourceRange Span);
            std::expected<ComptimeValue, core::Diagnostic> takeBufferElement(const ConstPtrVal& BufBase, std::uint64_t BufLen, std::uint64_t Index, hir::TypeId ExpectedElemType, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> validateBorrowChain(const ConstPtrVal& Ptr, core::SourceId Source, core::SourceRange Span) const;
            bool isSlotInitialized(const ConstPtrVal& Ptr) const noexcept;
            std::optional<hir::TypeId> dynamicClassTypeAt(const ConstPtrVal& Ptr) const noexcept;
            std::optional<std::uint32_t> activeUnionFieldAt(const ConstPtrVal& Ptr) const noexcept;
            std::optional<core::Diagnostic> setUnderStage1Construction(const ConstPtrVal& Ptr, bool UnderStage1, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> setNodeReadonly(const ConstPtrVal& Ptr, bool Readonly, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> completeBaseCopy(const ConstPtrVal& Ptr, hir::TypeId Derived, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> setPendingOuterReady(const ConstPtrVal& Ptr, std::uint32_t OuterTargetAllocId, core::SourceId Source, core::SourceRange Span);
            void clearPendingOuterReady(std::uint32_t OuterTargetAllocId) noexcept;
            std::optional<core::Diagnostic> rollbackClassVptr(const ConstPtrVal& Ptr, hir::TypeId TargetBaseClass, core::SourceId Source, core::SourceRange Span);
            std::optional<core::Diagnostic> installClassVptr(const ConstPtrVal& Ptr, hir::TypeId DynamicClassType, core::SourceId Source, core::SourceRange Span);

            std::optional<std::string> readDynamicStringBytes(std::uint32_t AllocId) const;
            void releaseSealedStringAlloc(std::uint32_t AllocId) noexcept;
            std::optional<std::uint64_t> activeByteSizeOf(const ConstPtrVal& Ptr, const ConstValPool* Pool = nullptr) const noexcept;
            std::optional<std::uint64_t> byteSizeOfType(hir::TypeId Type) const noexcept;
            std::optional<std::uint64_t> byteAlignOfType(hir::TypeId Type) const noexcept;
            bool isScalarType(hir::TypeId Type) const noexcept;
            bool decodeScalarBytes(hir::TypeId Type, std::span<const std::uint8_t> Bytes, ComptimeValue& Out) const noexcept;
            bool encodeScalarBytes(const ComptimeValue& Value, std::span<std::uint8_t> OutBytes) const noexcept;

            std::optional<core::Diagnostic> verifyNoUnfreedHeapBlocks(std::uint32_t EpochMark, std::span<const std::uint32_t> PersistentRootAllocIds);

        private:
            std::optional<core::Diagnostic> validateBlockAndPath(const ConstPtrVal& Ptr, bool RequireInitialized, bool AllowRawOffset, core::SourceId Source, core::SourceRange Span) const;
            const ComptimeValue* locateNodeConst(const ComptimeAllocBlock& Block, std::uint64_t SlotIdx, std::span<const std::uint64_t> Path, bool CheckUnionActive, std::optional<core::Diagnostic>* OutDiag, core::SourceId Source, core::SourceRange Span) const;
            ComptimeValue* locateNodeMutable(ComptimeAllocBlock& Block, std::uint64_t SlotIdx, std::span<const std::uint64_t> Path, bool CreateMissing, bool AllowInactiveUnionLeaf, std::optional<core::Diagnostic>* OutDiag, core::SourceId Source, core::SourceRange Span);
            void refreshSubtreeGenerations(ComptimeValue& Node, bool RefreshSelfObject, bool RefreshSelfInterface) noexcept;
            bool resolveRawByteOffsetToPath(const ComptimeAllocBlock& Block, hir::TypeId RootType, std::uint64_t Offset, hir::TypeId GoalType, std::vector<std::uint64_t>& OutPath) const;
            bool computeScalarLinearIndex(const ComptimeAllocBlock& Block, std::uint64_t SlotIdx, std::span<const std::uint64_t> SubPath, std::uint64_t& OutLeafIndex) const noexcept;
            bool isScalarRegionType(hir::TypeId Type, hir::TypeId& OutLeafType, std::uint64_t& OutLeafBytes, std::uint64_t& OutLeafCount) const noexcept;

            const hir::TypeTable& Types;
            const hir::LayoutTable& Layouts;
            std::uint64_t NextGeneration = 1;
            std::uint64_t MaxHeapBytes = 0;
            std::uint64_t MaxHeapSlots = 0;
            std::uint64_t LiveHeapBytes = 0;
            std::uint64_t LiveHeapSlots = 0;
            // Epochs and pointer provenance use monotonic IDs, independent of the lifetime of the payload.
            void projectAddress(PtrPosition& Position, hir::TypeId ChildType, std::uint64_t Index, std::uint64_t ByteDelta, std::optional<std::uint64_t> ArrayLength = std::nullopt) const;
            std::uint32_t NextAllocId = 0;
            std::unordered_map<std::uint32_t, ComptimeAllocBlock> Blocks;
            std::set<std::uint32_t> UnsealedHeapBlocks;
    };
} // namespace ink::sema

#endif
