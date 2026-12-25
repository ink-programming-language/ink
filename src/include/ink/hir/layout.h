#ifndef INK_HIR_LAYOUT_H
#define INK_HIR_LAYOUT_H

#include "ink/hir/types.h"

#include <cstdint>
#include <optional>
#include <span>
#include <unordered_map>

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

    struct InterfaceTableLayout
    {
            TypeId ImplType;
            TypeId InterfaceType;
            std::span<const TypeId> DirectParentInterfaces;
            std::span<const InterfaceMethodSlotEntry> MethodImplSlots;
    };

    class LayoutTable final
    {
        public:
            explicit LayoutTable(const TypeTable& Types);

            LayoutTable(const LayoutTable&) = delete;
            LayoutTable& operator=(const LayoutTable&) = delete;

            void storeNominalInfo(TypeId Type, NominalTypeInfo Info);
            void storeLayout(TypeId Type, TypeLayout Layout);
            void storeClassVTable(TypeId ClassType, VTableLayout VTable);
            void storeInterfaceTable(TypeId ImplType, TypeId InterfaceType, InterfaceTableLayout ITable);

            const NominalTypeInfo* findNominalInfo(TypeId Type) const noexcept;
            const TypeLayout* findLayout(TypeId Type) const noexcept;
            const VTableLayout* findClassVTable(TypeId ClassType) const noexcept;
            const InterfaceTableLayout* findInterfaceTable(TypeId ImplType, TypeId InterfaceType) const noexcept;
            void invalidateLayout(TypeId Type) noexcept;
            void invalidateType(TypeId Type) noexcept;

        private:
            HirArena& Arena;
            const target::TargetContext& Target;
            const TypeTable& Types;
            std::unordered_map<std::uint32_t, NominalTypeInfo> NominalInfos;
            std::unordered_map<std::uint32_t, TypeLayout> Layouts;
            std::unordered_map<std::uint32_t, VTableLayout> ClassVTables;
            std::unordered_map<std::uint64_t, InterfaceTableLayout> InterfaceTables;
    };

    bool requiresInPlaceStorage(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type) noexcept;

    bool usesIndirectSretReturn(const target::TargetContext& Target, const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept;

    std::optional<std::uint64_t> computeWin32ParamStackBytes(const target::TargetContext& Target, const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept;
} // namespace ink::hir

#endif
