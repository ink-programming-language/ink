#include "ink/hir/layout.h"

#include "ink/core/support/core_define.h"
#include "ink/hir/hir_arena.h"

#include <limits>
#include <unordered_set>

namespace ink::hir
{
    namespace
    {
        std::uint64_t packInterfaceTableKey(TypeId ImplType, TypeId InterfaceType) noexcept
        {
            return (static_cast<std::uint64_t>(ImplType.Index) << 32U) | static_cast<std::uint64_t>(InterfaceType.Index);
        }

        bool requiresInPlaceStorageImpl(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type, std::unordered_set<TypeId>& Visiting) noexcept
        {
            if (!Type.valid() || Type.Index >= Types.typeCount() || !Visiting.insert(Type).second)
            {
                return false;
            }
            const SemType& Entry = Types.get(Type);
            if (hasTypeFlag(Entry.Flags, TypeFlags::IsNonMovable))
            {
                return true;
            }
            switch (Entry.Kind)
            {
            case SemTypeKind::Pointer:
            case SemTypeKind::Reference:
            case SemTypeKind::Slice:
            case SemTypeKind::Function:
                return false;
            case SemTypeKind::Array:
                return requiresInPlaceStorageImpl(Types, Layouts, Entry.ElementType, Visiting);
            case SemTypeKind::Tuple:
                for (TypeId Elem : Entry.TupleElements)
                {
                    if (requiresInPlaceStorageImpl(Types, Layouts, Elem, Visiting))
                    {
                        return true;
                    }
                }
                return false;
            case SemTypeKind::Closure:
                for (const FieldMeta& Capture : Entry.ClosureCaptures)
                {
                    if (!Capture.IsRef && requiresInPlaceStorageImpl(Types, Layouts, Capture.FieldType, Visiting))
                    {
                        return true;
                    }
                }
                return false;
            case SemTypeKind::Nominal:
            case SemTypeKind::NominalInstance:
                {
                    if (hasTypeFlag(Entry.Flags, TypeFlags::IsClass) || Layouts.findClassVTable(Type) != nullptr)
                    {
                        return true;
                    }
                    if (const NominalTypeInfo* Info = Layouts.findNominalInfo(Type))
                    {
                        if (Info->HasUserConstructor || Info->HasUserCopyCtor || !Info->CompleteInitHookChain.empty())
                        {
                            return true;
                        }
                        if (Info->DirectBaseType.valid() && requiresInPlaceStorageImpl(Types, Layouts, Info->DirectBaseType, Visiting))
                        {
                            return true;
                        }
                        for (const FieldMeta& Field : Info->Fields)
                        {
                            if (!Field.IsRef && requiresInPlaceStorageImpl(Types, Layouts, Field.FieldType, Visiting))
                            {
                                return true;
                            }
                        }
                    }
                    return false;
                }
            default:
                return false;
            }
        }
    } // namespace

    LayoutTable::LayoutTable(HirArena& Arena, const TypeTable& Types)
        : Arena(Arena),
          Types(Types)
    {
    }

    void LayoutTable::storeNominalInfo(TypeId Type, NominalTypeInfo Info)
    {
        INK_CHECK(Type.valid());
        // Nominal metadata changes invalidate this type and all dependent layouts/vtables/itables.
        invalidateTypeAndDependents(Type);
        Info.Type = Type;
        Info.DirectParentInterfaces = Arena.copySlice(Info.DirectParentInterfaces);
        Info.EnumVariants = Arena.copySlice(Info.EnumVariants);
        Info.Fields = Arena.copySlice(Info.Fields);
        Info.CompleteInitHookChain = Arena.copySlice(Info.CompleteInitHookChain);
        NominalInfos[Type] = Info;
        ++Generation;
    }

    void LayoutTable::storeLayout(TypeId Type, TypeLayout Layout)
    {
        INK_CHECK(Type.valid());
        Layout.Type = Type;
        Layout.Fields = Arena.copySlice(Layout.Fields);
        Layouts[Type] = Layout;
        ++Generation;
    }

    void LayoutTable::storeClassVTable(TypeId ClassType, VTableLayout VTable)
    {
        INK_CHECK(ClassType.valid());
        VTable.ClassType = ClassType;
        VTable.VirtualIntroDecls = Arena.copySlice(VTable.VirtualIntroDecls);
        VTable.MethodSlots = Arena.copySlice(VTable.MethodSlots);
        VTable.ImplementedInterfaces = Arena.copySlice(VTable.ImplementedInterfaces);
        ClassVTables[ClassType] = VTable;
        ++Generation;
    }

    void LayoutTable::storeInterfaceTable(TypeId ImplType, TypeId InterfaceType, InterfaceTableLayout ITable)
    {
        INK_CHECK(ImplType.valid() && InterfaceType.valid());
        ITable.ImplType = ImplType;
        ITable.InterfaceType = InterfaceType;
        ITable.DirectParentInterfaces = Arena.copySlice(ITable.DirectParentInterfaces);
        ITable.MethodImplSlots = Arena.copySlice(ITable.MethodImplSlots);
        InterfaceTables[packInterfaceTableKey(ImplType, InterfaceType)] = ITable;
        ++Generation;
    }

    const NominalTypeInfo* LayoutTable::findNominalInfo(TypeId Type) const noexcept
    {
        if (!Type.valid())
        {
            return nullptr;
        }
        const auto Found = NominalInfos.find(Type);
        return Found != NominalInfos.end() ? &Found->second : nullptr;
    }

    const TypeLayout* LayoutTable::findLayout(TypeId Type) const noexcept
    {
        if (!Type.valid())
        {
            return nullptr;
        }
        const auto Found = Layouts.find(Type);
        return Found != Layouts.end() ? &Found->second : nullptr;
    }

    const VTableLayout* LayoutTable::findClassVTable(TypeId ClassType) const noexcept
    {
        if (!ClassType.valid())
        {
            return nullptr;
        }
        const auto Found = ClassVTables.find(ClassType);
        return Found != ClassVTables.end() ? &Found->second : nullptr;
    }

    const InterfaceTableLayout* LayoutTable::findInterfaceTable(TypeId ImplType, TypeId InterfaceType) const noexcept
    {
        if (!ImplType.valid() || !InterfaceType.valid())
        {
            return nullptr;
        }
        const auto Found = InterfaceTables.find(packInterfaceTableKey(ImplType, InterfaceType));
        return Found != InterfaceTables.end() ? &Found->second : nullptr;
    }

    void LayoutTable::invalidateLayout(TypeId Type) noexcept
    {
        if (Layouts.erase(Type) > 0U)
        {
            ++Generation;
        }
    }

    void LayoutTable::invalidateType(TypeId Type) noexcept
    {
        if (!Type.valid())
        {
            return;
        }
        bool Changed = NominalInfos.erase(Type) > 0U;
        Changed = Layouts.erase(Type) > 0U || Changed;
        Changed = ClassVTables.erase(Type) > 0U || Changed;
        for (auto It = InterfaceTables.begin(); It != InterfaceTables.end();)
        {
            if (It->second.ImplType == Type || It->second.InterfaceType == Type)
            {
                It = InterfaceTables.erase(It);
                Changed = true;
            }
            else
            {
                ++It;
            }
        }
        if (Changed)
        {
            ++Generation;
        }
    }

    void LayoutTable::invalidateTypeAndDependents(TypeId Type)
    {
        for (const TypeId Dependent : Types.collectDependentTypes(Type))
        {
            invalidateType(Dependent);
        }
    }

    std::uint64_t LayoutTable::generation() const noexcept
    {
        return Generation;
    }

    bool requiresInPlaceStorage(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type) noexcept
    {
        std::unordered_set<TypeId> Visiting;
        return requiresInPlaceStorageImpl(Types, Layouts, Type, Visiting);
    }

    std::expected<std::uint64_t, ParamStackBytesError> computeWin32ParamStackBytes(const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept
    {
        const target::TargetContext& Target = Types.target();
        const target::CallingConvention Conv = toCallingConvention(Sig.Abi);
        if (!Target.supportsCallingConvention(Conv))
        {
            return std::unexpected(ParamStackBytesError::UnsupportedCallingConvention);
        }
        if (!Target.needsParamStackBytes(Conv))
        {
            return std::uint64_t{0U};
        }

        const std::uint64_t SlotWidth = static_cast<std::uint64_t>(Target.pointerByteWidth());
        if (SlotWidth == 0U)
        {
            return std::unexpected(ParamStackBytesError::UnsupportedCallingConvention);
        }
        constexpr std::uint64_t MaxU64 = std::numeric_limits<std::uint64_t>::max();
        std::uint64_t Total = 0U;

        auto SizeOfParam = [&Target, &Types, &Layouts](TypeId ParamType) -> std::expected<std::uint64_t, ParamStackBytesError>
        {
            if (!ParamType.valid() || ParamType.Index >= Types.typeCount())
            {
                return std::unexpected(ParamStackBytesError::InvalidType);
            }
            const SemType& Entry = Types.get(ParamType);
            if (Entry.Kind == SemTypeKind::Void || Entry.Kind == SemTypeKind::Error || hasTypeFlag(Entry.Flags, TypeFlags::IsComptimeOnly))
            {
                return std::unexpected(ParamStackBytesError::InvalidType);
            }
            if (const TypeLayout* Layout = Layouts.findLayout(ParamType))
            {
                return Layout->ByteSize;
            }
            if (const auto Primitive = primitiveByteSize(Entry, Target))
            {
                return *Primitive;
            }
            return std::unexpected(ParamStackBytesError::MissingLayout);
        };

        for (const SemFuncParam& Param : Sig.Params)
        {
            const auto ParamSize = SizeOfParam(Param.Type);
            if (!ParamSize)
            {
                return std::unexpected(ParamSize.error());
            }
            const std::uint64_t Remainder = *ParamSize % SlotWidth;
            const std::uint64_t Padding = Remainder == 0U ? 0U : (SlotWidth - Remainder);
            if (Padding > MaxU64 - *ParamSize)
            {
                return std::unexpected(ParamStackBytesError::Overflow);
            }
            const std::uint64_t Rounded = *ParamSize + Padding;
            if (Rounded > MaxU64 - Total)
            {
                return std::unexpected(ParamStackBytesError::Overflow);
            }
            Total += Rounded;
        }
        return Total;
    }
} // namespace ink::hir
