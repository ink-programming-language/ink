#ifndef INK_HIR_LAYOUT_H
#define INK_HIR_LAYOUT_H

#include "ink/hir/types.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace ink::hir
{
    struct EnumVariantMeta
    {
            DefId VariantDef;
            core::Name Name = core::NAME_None;
            bool IsSigned = false;
            std::uint64_t DiscriminantBits = 0;
    };

    struct NominalTypeInfo
    {
            TypeId Type;
            TypeId DirectBaseType;
            std::span<const TypeId> DirectParentInterfaces;
            TypeId EnumTagType;
            std::span<const EnumVariantMeta> EnumVariants;
            std::span<const FieldMeta> Fields;
            std::uint32_t DirectFieldStartIndex = 0;
            std::span<const ResolvedMethodRef> CompleteInitHookChain;
            ResolvedMethodRef CopyCtor;
            ResolvedMethodRef CopyAssign;
            ResolvedMethodRef MoveAssign;
            ResolvedMethodRef LayerDeinit;
            ResolvedMethodRef DropInPlace;
            bool HasUserConstructor = false;
            bool HasUserCopyCtor = false;
            bool HasUserCopyAssign = false;
            bool HasUserMoveAssign = false;
            bool HasUserDeinit = false;
            bool HasSynthesizedCopyCtor = false;
            bool HasSynthesizedCopyAssign = false;
            bool HasSynthesizedMoveAssign = false;
            bool IsUnion = false;
    };

    struct FieldLayout
    {
            DefId FieldDef;
            TypeId OwnerType;
            core::Name Name = core::NAME_None;
            TypeId FieldType;
            std::uint64_t ByteOffset = 0;
            std::uint64_t ByteSize = 0;
            std::uint64_t EffectiveAlign = 1;
            bool IsConst = false;
            bool IsRef = false;
            bool IsMutableAttr = false;

            constexpr bool operator==(const FieldLayout&) const noexcept = default;
    };

    struct TypeLayout
    {
            TypeId Type;
            std::uint64_t ByteSize = 0;
            std::uint64_t ByteAlign = 1;
            std::uint64_t RequiredAlign = 1;
            bool IsPacked = false;
            bool IsReprC = false;
            TypeId EnumStorageType;
            std::span<const FieldLayout> Fields;
            bool IsUnion = false;
    };

    struct VTableLayout
    {
            TypeId ClassType;
            std::span<const ResolvedMethodRef> VirtualIntroDecls;
            std::span<const ResolvedMethodRef> MethodSlots;
            std::span<const TypeId> ImplementedInterfaces;
    };

    struct InterfaceMethodSlotEntry
    {
            ResolvedMethodRef ImplMethod;
            bool IsAdoptedDefault = false;
            TypeId DefaultOriginInterface;
    };

    constexpr std::uint64_t packInterfaceTableKey(TypeId ImplType, TypeId InterfaceType) noexcept
    {
        return (static_cast<std::uint64_t>(ImplType.Index) << 32U) | static_cast<std::uint64_t>(InterfaceType.Index);
    }

    struct InterfaceTableLayout
    {
            TypeId ImplType;
            TypeId InterfaceType;
            std::span<const TypeId> DirectParentInterfaces;
            std::span<const InterfaceMethodSlotEntry> MethodImplSlots;
    };

    enum class ParamStackBytesError : std::uint8_t
    {
        UnsupportedCallingConvention,
        InvalidType,
        MissingLayout,
        Overflow,
    };

    inline std::uint64_t funcValueStorageBytes(const target::TargetContext& Target) noexcept
    {
        return std::max<std::uint64_t>(Target.pointerByteWidth(), Target.functionPointerByteWidth());
    }

    inline std::uint64_t funcValueStorageAlign(const target::TargetContext& Target) noexcept
    {
        return std::max<std::uint64_t>(Target.pointerAlignment(), Target.functionPointerAlignment());
    }

    enum class ClosureStorageMode : std::uint8_t
    {
        ZeroCapture,
        Inline,
        Heap,
    };

    class LayoutTable final
    {
        public:
            LayoutTable(HirArena& Arena, const TypeTable& Types);

            LayoutTable(const LayoutTable&) = delete;
            LayoutTable& operator=(const LayoutTable&) = delete;

            void storeNominalInfo(TypeId Type, NominalTypeInfo Info, bool PreserveLayouts = false);
            void storeLayout(TypeId Type, TypeLayout Layout);
            void storeClassVTable(TypeId ClassType, VTableLayout VTable);
            void storeInterfaceTable(TypeId ImplType, TypeId InterfaceType, InterfaceTableLayout ITable);

            const NominalTypeInfo* findNominalInfo(TypeId Type) const noexcept;
            bool isDerivedOrSameClass(TypeId Candidate, TypeId Base) const noexcept;
            const TypeLayout* findLayout(TypeId Type) const noexcept;
            ClosureStorageMode closureStorageMode(TypeId ClosureType) const noexcept;
            const VTableLayout* findClassVTable(TypeId ClassType) const noexcept;
            const InterfaceTableLayout* findInterfaceTable(TypeId ImplType, TypeId InterfaceType) const noexcept;
            // Report the entire affected set so owners can invalidate matching query keys.
            std::vector<TypeId> invalidateLayout(TypeId Type);
            void invalidateType(TypeId Type) noexcept;
            std::vector<TypeId> invalidateTypeAndDependents(TypeId Type);
            std::uint64_t generation() const noexcept;

        private:
            void clearNominalDependencies(TypeId Type) noexcept;
            void registerNominalDependencies(TypeId Type, const NominalTypeInfo& Info);
            std::vector<TypeId> collectLayoutDependents(TypeId Root) const;
            std::vector<TypeId> eraseLayouts(TypeId Type, bool IncludeRoot);

            HirArena& Arena;
            const TypeTable& Types;
            std::uint64_t Generation = 0U;
            std::unordered_map<TypeId, NominalTypeInfo> NominalInfos;
            std::unordered_map<TypeId, TypeLayout> Layouts;
            std::unordered_map<TypeId, VTableLayout> ClassVTables;
            std::unordered_map<std::uint64_t, InterfaceTableLayout> InterfaceTables;
            std::unordered_map<TypeId, std::vector<TypeId>> NominalDependencies;
            std::unordered_map<TypeId, std::vector<TypeId>> NominalDependents;
    };

    std::optional<std::pair<std::uint64_t, std::uint64_t>> primitiveLayout(const TypeTable& Types, const SemType& Value, const target::TargetContext& Target) noexcept;

    bool requiresInPlaceStorage(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type) noexcept;

    std::optional<bool> usesIndirectSretReturn(const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept;

    std::expected<std::uint64_t, ParamStackBytesError> computeWin32ParamStackBytes(const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept;
} // namespace ink::hir

#endif
