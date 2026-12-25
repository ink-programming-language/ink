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

        bool requiresInPlaceStorageImpl(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type, std::unordered_set<std::uint32_t>& Visiting) noexcept
        {
            if (!Type.valid() || !Visiting.insert(Type.Index).second)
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
                    if (Layouts.findClassVTable(Type) != nullptr)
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

    LayoutTable::LayoutTable(const TypeTable& Types)
        : Arena(Types.Arena),
          Target(Types.Target),
          Types(Types)
    {
    }

    void LayoutTable::storeNominalInfo(TypeId Type, NominalTypeInfo Info)
    {
        INK_CHECK(Type.valid());
        Info.Type = Type;
        Info.DirectParentInterfaces = Arena.copySlice(Info.DirectParentInterfaces);
        Info.EnumVariants = Arena.copySlice(Info.EnumVariants);
        Info.Fields = Arena.copySlice(Info.Fields);
        Info.CompleteInitHookChain = Arena.copySlice(Info.CompleteInitHookChain);
        NominalInfos[Type.Index] = Info;
    }

    void LayoutTable::storeLayout(TypeId Type, TypeLayout Layout)
    {
        INK_CHECK(Type.valid());
        Layout.Type = Type;
        Layout.Fields = Arena.copySlice(Layout.Fields);
        Layouts[Type.Index] = Layout;
    }

    void LayoutTable::storeClassVTable(TypeId ClassType, VTableLayout VTable)
    {
        INK_CHECK(ClassType.valid());
        VTable.ClassType = ClassType;
        VTable.VirtualIntroDecls = Arena.copySlice(VTable.VirtualIntroDecls);
        VTable.MethodSlots = Arena.copySlice(VTable.MethodSlots);
        VTable.ImplementedInterfaces = Arena.copySlice(VTable.ImplementedInterfaces);
        ClassVTables[ClassType.Index] = VTable;
    }

    void LayoutTable::storeInterfaceTable(TypeId ImplType, TypeId InterfaceType, InterfaceTableLayout ITable)
    {
        INK_CHECK(ImplType.valid() && InterfaceType.valid());
        ITable.ImplType = ImplType;
        ITable.InterfaceType = InterfaceType;
        ITable.DirectParentInterfaces = Arena.copySlice(ITable.DirectParentInterfaces);
        ITable.MethodImplSlots = Arena.copySlice(ITable.MethodImplSlots);
        InterfaceTables[packInterfaceTableKey(ImplType, InterfaceType)] = ITable;
    }

    const NominalTypeInfo* LayoutTable::findNominalInfo(TypeId Type) const noexcept
    {
        if (!Type.valid())
        {
            return nullptr;
        }
        const auto Found = NominalInfos.find(Type.Index);
        return Found != NominalInfos.end() ? &Found->second : nullptr;
    }

    const TypeLayout* LayoutTable::findLayout(TypeId Type) const noexcept
    {
        if (!Type.valid())
        {
            return nullptr;
        }
        const auto Found = Layouts.find(Type.Index);
        return Found != Layouts.end() ? &Found->second : nullptr;
    }

    const VTableLayout* LayoutTable::findClassVTable(TypeId ClassType) const noexcept
    {
        if (!ClassType.valid())
        {
            return nullptr;
        }
        const auto Found = ClassVTables.find(ClassType.Index);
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
        Layouts.erase(Type.Index);
    }

    void LayoutTable::invalidateType(TypeId Type) noexcept
    {
        if (!Type.valid())
        {
            return;
        }
        NominalInfos.erase(Type.Index);
        invalidateLayout(Type);
        ClassVTables.erase(Type.Index);
        for (auto It = InterfaceTables.begin(); It != InterfaceTables.end();)
        {
            if (It->second.ImplType == Type || It->second.InterfaceType == Type)
            {
                It = InterfaceTables.erase(It);
            }
            else
            {
                ++It;
            }
        }
    }

    bool requiresInPlaceStorage(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type) noexcept
    {
        std::unordered_set<std::uint32_t> Visiting;
        return requiresInPlaceStorageImpl(Types, Layouts, Type, Visiting);
    }

    std::optional<std::uint64_t> computeWin32ParamStackBytes(const target::TargetContext& Target, const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept
    {
        if (!Target.needsParamStackBytes(toCallingConvention(Sig.Abi)))
        {
            return std::uint64_t{0U};
        }

        const std::uint64_t SlotWidth = static_cast<std::uint64_t>(Target.pointerByteWidth());
        if (SlotWidth == 0U)
        {
            return std::nullopt;
        }
        constexpr std::uint64_t MaxU64 = std::numeric_limits<std::uint64_t>::max();
        std::uint64_t Total = 0U;

        auto SizeOfParam = [&Target, &Types, &Layouts](TypeId ParamType) -> std::optional<std::uint64_t>
        {
            if (const TypeLayout* Layout = Layouts.findLayout(ParamType))
            {
                return Layout->ByteSize;
            }
            const SemType& Entry = Types.get(ParamType);
            switch (Entry.Kind)
            {
            case SemTypeKind::Bool:
                return std::uint64_t{1U};
            case SemTypeKind::Char:
                return std::uint64_t{4U};
            case SemTypeKind::Int:
            case SemTypeKind::UInt:
            case SemTypeKind::Float32:
            case SemTypeKind::Float64:
                return static_cast<std::uint64_t>(Entry.BitWidth) / 8U;
            case SemTypeKind::ISize:
            case SemTypeKind::USize:
            case SemTypeKind::Pointer:
            case SemTypeKind::Reference:
                return static_cast<std::uint64_t>(Target.pointerByteWidth());
            case SemTypeKind::Function:
                if (Entry.FuncSig != nullptr && (Entry.FuncSig->Spelling == frontend::ast::FuncTypeSpelling::FuncPtr || Entry.FuncSig->Abi != AbiKind::Ink))
                {
                    return static_cast<std::uint64_t>(Target.functionPointerByteWidth());
                }
                return std::nullopt;
            default:
                return std::nullopt;
            }
        };

        for (const SemFuncParam& Param : Sig.Params)
        {
            const std::optional<std::uint64_t> ParamSize = SizeOfParam(Param.Type);
            if (!ParamSize.has_value())
            {
                return std::nullopt;
            }
            const std::uint64_t Remainder = *ParamSize % SlotWidth;
            const std::uint64_t Padding = Remainder == 0U ? 0U : (SlotWidth - Remainder);
            if (Padding > MaxU64 - *ParamSize)
            {
                return std::nullopt;
            }
            const std::uint64_t Rounded = *ParamSize + Padding;
            if (Rounded > MaxU64 - Total)
            {
                return std::nullopt;
            }
            Total += Rounded;
        }
        return Total;
    }
} // namespace ink::hir
