#include "ink/hir/layout.h"

#include "ink/core/support/core_define.h"
#include "ink/core/support/expected.h"
#include "ink/hir/hir_arena.h"

#include <algorithm>
#include <limits>
#include <queue>
#include <unordered_set>

namespace ink::hir
{
    namespace
    {
        std::uint64_t packInterfaceTableKey(TypeId ImplType, TypeId InterfaceType) noexcept
        {
            return (static_cast<std::uint64_t>(ImplType.Index) << 32U) | static_cast<std::uint64_t>(InterfaceType.Index);
        }

        bool hasByValueLayoutDependency(const TypeTable& Types, TypeId Dependent) noexcept
        {
            if (!Dependent.valid() || Dependent.Index >= Types.typeCount())
            {
                return true;
            }
            switch (Types.get(Dependent).Kind)
            {
            case SemTypeKind::Pointer:
            case SemTypeKind::Reference:
            case SemTypeKind::Slice:
            case SemTypeKind::Function:
                return false;
            default:
                return true;
            }
        }

        bool sameFieldLayout(const FieldLayout& Lhs, const FieldLayout& Rhs) noexcept
        {
            return Lhs.FieldDef == Rhs.FieldDef && Lhs.OwnerType == Rhs.OwnerType && Lhs.Name == Rhs.Name && Lhs.FieldType == Rhs.FieldType && Lhs.ByteOffset == Rhs.ByteOffset && Lhs.ByteSize == Rhs.ByteSize && Lhs.EffectiveAlign == Rhs.EffectiveAlign && Lhs.IsConst == Rhs.IsConst && Lhs.IsRef == Rhs.IsRef && Lhs.IsMutableAttr == Rhs.IsMutableAttr;
        }

        bool sameTypeLayout(const TypeLayout& Lhs, const TypeLayout& Rhs) noexcept
        {
            return Lhs.ByteSize == Rhs.ByteSize && Lhs.ByteAlign == Rhs.ByteAlign && Lhs.RequiredAlign == Rhs.RequiredAlign && Lhs.IsPacked == Rhs.IsPacked && Lhs.IsReprC == Rhs.IsReprC && Lhs.EnumStorageType == Rhs.EnumStorageType && std::ranges::equal(Lhs.Fields, Rhs.Fields, sameFieldLayout);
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

    void LayoutTable::clearNominalDependencies(TypeId Type) noexcept
    {
        const auto Found = NominalDependencies.find(Type);
        if (Found == NominalDependencies.end())
        {
            return;
        }
        for (const TypeId Dependency : Found->second)
        {
            if (const auto RevIt = NominalDependents.find(Dependency); RevIt != NominalDependents.end())
            {
                auto& List = RevIt->second;
                List.erase(std::remove(List.begin(), List.end(), Type), List.end());
                if (List.empty())
                {
                    NominalDependents.erase(RevIt);
                }
            }
        }
        NominalDependencies.erase(Found);
    }

    void LayoutTable::registerNominalDependencies(TypeId Type, const NominalTypeInfo& Info)
    {
        clearNominalDependencies(Type);
        std::vector<TypeId> Deps;
        const auto AddDep = [&](TypeId Dep)
        {
            if (!Dep.valid() || Dep == Type)
            {
                return;
            }
            if (std::find(Deps.begin(), Deps.end(), Dep) == Deps.end())
            {
                Deps.push_back(Dep);
                NominalDependents[Dep].push_back(Type);
            }
        };
        AddDep(Info.DirectBaseType);
        for (const TypeId Iface : Info.DirectParentInterfaces)
        {
            AddDep(Iface);
        }
        AddDep(Info.EnumTagType);
        for (const FieldMeta& Field : Info.Fields)
        {
            AddDep(Field.FieldType);
        }
        if (!Deps.empty())
        {
            NominalDependencies[Type] = std::move(Deps);
        }
    }

    std::vector<TypeId> LayoutTable::collectAllDependents(TypeId Root) const
    {
        std::vector<TypeId> Result;
        if (!Root.valid())
        {
            return Result;
        }
        std::unordered_set<TypeId> Visited;
        std::queue<TypeId> Worklist;
        Visited.insert(Root);
        Worklist.push(Root);
        while (!Worklist.empty())
        {
            const TypeId Current = Worklist.front();
            Worklist.pop();
            Result.push_back(Current);
            if (Current.Index < Types.typeCount())
            {
                for (const TypeId Dep : Types.collectDependentTypes(Current))
                {
                    if (Visited.insert(Dep).second)
                    {
                        Worklist.push(Dep);
                    }
                }
            }
            if (const auto NomIt = NominalDependents.find(Current); NomIt != NominalDependents.end())
            {
                for (const TypeId Dep : NomIt->second)
                {
                    if (Visited.insert(Dep).second)
                    {
                        Worklist.push(Dep);
                    }
                }
            }
        }
        return Result;
    }

    void LayoutTable::storeNominalInfo(TypeId Type, NominalTypeInfo Info)
    {
        INK_CHECK(Type.valid());
        // Nominal metadata changes invalidate this type and all structural and nominal dependents.
        invalidateTypeAndDependents(Type);
        Info.Type = Type;
        Info.DirectParentInterfaces = Arena.copySlice(Info.DirectParentInterfaces);
        Info.EnumVariants = Arena.copySlice(Info.EnumVariants);
        Info.Fields = Arena.copySlice(Info.Fields);
        Info.CompleteInitHookChain = Arena.copySlice(Info.CompleteInitHookChain);
        NominalInfos[Type] = Info;
        registerNominalDependencies(Type, Info);
        ++Generation;
    }

    void LayoutTable::storeLayout(TypeId Type, TypeLayout Layout)
    {
        INK_CHECK(Type.valid());
        const auto Existing = Layouts.find(Type);
        if (Existing != Layouts.end() && !sameTypeLayout(Existing->second, Layout))
        {
            for (const TypeId Dependent : collectAllDependents(Type))
            {
                if (Dependent != Type && hasByValueLayoutDependency(Types, Dependent))
                {
                    Layouts.erase(Dependent);
                }
            }
        }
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
        if (!Type.valid() || (Type.Index < Types.typeCount() && !Types.requiresTargetLayout(Type)))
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

    void LayoutTable::invalidateLayout(TypeId Type)
    {
        bool Changed = Layouts.erase(Type) > 0U;
        for (const TypeId Dependent : collectAllDependents(Type))
        {
            if (Dependent != Type && hasByValueLayoutDependency(Types, Dependent))
            {
                Changed = Layouts.erase(Dependent) > 0U || Changed;
            }
        }
        if (Changed)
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
        clearNominalDependencies(Type);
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
        invalidateType(Type);
        for (const TypeId Dependent : collectAllDependents(Type))
        {
            if (Dependent != Type && hasByValueLayoutDependency(Types, Dependent))
            {
                invalidateType(Dependent);
            }
        }
    }

    std::uint64_t LayoutTable::generation() const noexcept
    {
        return Generation + Types.flagGeneration();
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

        auto AddParamSize = [&](TypeId ParamType) -> std::expected<void, ParamStackBytesError>
        {
            INK_TRY_ASSIGN(const auto ParamSize, SizeOfParam(ParamType));
            const std::uint64_t Remainder = ParamSize % SlotWidth;
            const std::uint64_t Padding = Remainder == 0U ? 0U : (SlotWidth - Remainder);
            if (Padding > MaxU64 - ParamSize)
            {
                return std::unexpected(ParamStackBytesError::Overflow);
            }
            const std::uint64_t Rounded = ParamSize + Padding;
            if (Rounded > MaxU64 - Total)
            {
                return std::unexpected(ParamStackBytesError::Overflow);
            }
            Total += Rounded;
            return {};
        };

        if (Sig.ReceiverType.valid())
        {
            INK_TRY(AddParamSize(Sig.ReceiverType));
        }
        for (const SemFuncParam& Param : Sig.Params)
        {
            INK_TRY(AddParamSize(Param.Type));
        }
        return Total;
    }
} // namespace ink::hir
