#include "ink/hir/layout.h"

#include "ink/core/support/core_define.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_arena.h"

#include <algorithm>
#include <limits>
#include <queue>
#include <unordered_set>

namespace ink::hir
{
    namespace
    {
        bool hasByValueLayoutDependency(const TypeTable& Types, TypeId Dependent) noexcept
        {
            INK_RETURN_IF(!Types.contains(Dependent), true);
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

        bool sameTypeLayout(const TypeLayout& Lhs, const TypeLayout& Rhs) noexcept
        {
            return Lhs.ByteSize == Rhs.ByteSize && Lhs.ByteAlign == Rhs.ByteAlign && Lhs.RequiredAlign == Rhs.RequiredAlign && Lhs.IsPacked == Rhs.IsPacked && Lhs.IsReprC == Rhs.IsReprC && Lhs.IsUnion == Rhs.IsUnion && Lhs.EnumStorageType == Rhs.EnumStorageType && std::ranges::equal(Lhs.Fields, Rhs.Fields);
        }

        bool requiresInPlaceStorageImpl(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type, std::unordered_set<TypeId>& Visiting) noexcept
        {
            INK_RETURN_IF(!Types.contains(Type) || !Visiting.insert(Type).second, false);
            const SemType& Entry = Types.get(Type);
            INK_RETURN_IF(hasTypeFlag(Entry.Flags, TypeFlags::IsNonMovable), true);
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
                    INK_RETURN_IF(requiresInPlaceStorageImpl(Types, Layouts, Elem, Visiting), true);
                }
                return false;
            case SemTypeKind::Closure:
                for (const FieldMeta& Capture : Entry.ClosureCaptures)
                {
                    INK_RETURN_IF(!Capture.IsRef && requiresInPlaceStorageImpl(Types, Layouts, Capture.FieldType, Visiting), true);
                }
                return false;
            case SemTypeKind::Nominal:
            case SemTypeKind::NominalInstance:
                {
                    INK_RETURN_IF(hasTypeFlag(Entry.Flags, TypeFlags::IsClass) || Layouts.findClassVTable(Type) != nullptr, true);
                    if (const NominalTypeInfo* Info = Layouts.findNominalInfo(Type))
                    {
                        INK_RETURN_IF(Info->HasUserConstructor || Info->HasUserCopyCtor || !Info->CompleteInitHookChain.empty(), true);
                        INK_RETURN_IF(Info->DirectBaseType.valid() && requiresInPlaceStorageImpl(Types, Layouts, Info->DirectBaseType, Visiting), true);
                        for (const FieldMeta& Field : Info->Fields)
                        {
                            INK_RETURN_IF(!Field.IsRef && requiresInPlaceStorageImpl(Types, Layouts, Field.FieldType, Visiting), true);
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
        INK_RETURN_IF(Found == NominalDependencies.end());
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
            INK_RETURN_IF(!Dep.valid() || Dep == Type);
            if (!std::ranges::contains(Deps, Dep))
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

    std::vector<TypeId> LayoutTable::collectLayoutDependents(TypeId Root) const
    {
        std::vector<TypeId> Result;
        INK_RETURN_IF(!Root.valid(), Result);
        std::unordered_set<TypeId> Visited;
        std::queue<TypeId> Worklist;
        Visited.insert(Root);
        Worklist.push(Root);
        while (!Worklist.empty())
        {
            const TypeId Current = Worklist.front();
            Worklist.pop();
            if (Current == Root || hasByValueLayoutDependency(Types, Current))
            {
                Result.push_back(Current);
            }
            for (const TypeId Dep : Types.directDependentTypes(Current))
            {
                if (Visited.insert(Dep).second)
                {
                    Worklist.push(Dep);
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

    void LayoutTable::storeNominalInfo(TypeId Type, NominalTypeInfo Info, bool PreserveLayouts)
    {
        INK_CHECK(Type.valid());
        if (!PreserveLayouts)
        {
            // A forward reference is already part of its owner's logical field table.
            // Completing its definition must not erase that table, even across a cycle.
            if (NominalInfos.contains(Type))
            {
                invalidateTypeAndDependents(Type);
            }
            else if (!Layouts.empty())
            {
                invalidateLayout(Type);
            }
        }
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
            eraseLayouts(Type, false);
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
        INK_RETURN_IF(!Type.valid(), nullptr);
        const auto Found = NominalInfos.find(Type);
        return Found != NominalInfos.end() ? &Found->second : nullptr;
    }

    bool LayoutTable::isDerivedOrSameClass(TypeId Candidate, TypeId Base) const noexcept
    {
        INK_RETURN_IF(!Candidate.valid() || !Base.valid(), false);
        hir::TypeId Cur = Candidate;
        for (std::size_t Depth = 0U; Depth < 1024U && Cur.valid(); ++Depth)
        {
            INK_RETURN_IF(Cur == Base, true);
            const auto* Info = findNominalInfo(Cur);
            Cur = Info ? Info->DirectBaseType : TypeId{};
        }
        return false;
    }

    ClosureStorageMode LayoutTable::closureStorageMode(hir::TypeId ClosureType) const noexcept
    {
        if (!ClosureType.valid() || !Types.contains(ClosureType))
        {
            return ClosureStorageMode::ZeroCapture;
        }
        const auto& Info = Types.get(ClosureType);
        if (Info.Kind != hir::SemTypeKind::Closure || Info.ClosureCaptures.empty())
        {
            return ClosureStorageMode::ZeroCapture;
        }
        const auto* Layout = findLayout(ClosureType);
        if (!Layout)
        {
            return ClosureStorageMode::Heap;
        }
        const std::uint64_t StorageBytes = std::max<std::uint64_t>(Types.target().pointerByteWidth(), Types.target().functionPointerByteWidth());
        const std::uint64_t StorageAlign = std::max<std::uint64_t>(Types.target().pointerAlignment(), Types.target().functionPointerAlignment());
        return (Layout->ByteSize <= StorageBytes && Layout->ByteAlign <= StorageAlign) ? ClosureStorageMode::Inline : ClosureStorageMode::Heap;
    }

    const TypeLayout* LayoutTable::findLayout(TypeId Type) const noexcept
    {
        INK_RETURN_IF(!Type.valid() || (Type.Index < Types.typeCount() && !Types.requiresTargetLayout(Type)), nullptr);
        const auto Found = Layouts.find(Type);
        return Found != Layouts.end() ? &Found->second : nullptr;
    }

    const VTableLayout* LayoutTable::findClassVTable(TypeId ClassType) const noexcept
    {
        INK_RETURN_IF(!ClassType.valid(), nullptr);
        const auto Found = ClassVTables.find(ClassType);
        return Found != ClassVTables.end() ? &Found->second : nullptr;
    }

    const InterfaceTableLayout* LayoutTable::findInterfaceTable(TypeId ImplType, TypeId InterfaceType) const noexcept
    {
        INK_RETURN_IF(!ImplType.valid() || !InterfaceType.valid(), nullptr);
        const auto Found = InterfaceTables.find(packInterfaceTableKey(ImplType, InterfaceType));
        return Found != InterfaceTables.end() ? &Found->second : nullptr;
    }

    std::vector<TypeId> LayoutTable::eraseLayouts(TypeId Type, bool IncludeRoot)
    {
        auto Affected = collectLayoutDependents(Type);
        bool Changed = false;
        for (const TypeId Dependent : Affected)
        {
            if (IncludeRoot || Dependent != Type)
            {
                Changed = Layouts.erase(Dependent) > 0U || Changed;
            }
        }
        if (IncludeRoot && Changed)
        {
            ++Generation;
        }
        return Affected;
    }

    std::vector<TypeId> LayoutTable::invalidateLayout(TypeId Type)
    {
        return eraseLayouts(Type, true);
    }

    void LayoutTable::invalidateType(TypeId Type) noexcept
    {
        INK_RETURN_IF(!Type.valid());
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

    std::vector<TypeId> LayoutTable::invalidateTypeAndDependents(TypeId Type)
    {
        auto Affected = collectLayoutDependents(Type);
        for (const TypeId Dependent : Affected)
        {
            invalidateType(Dependent);
        }
        return Affected;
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

    std::optional<std::pair<std::uint64_t, std::uint64_t>> primitiveLayout(const TypeTable& Types, const SemType& Value, const target::TargetContext& Target) noexcept
    {
        const auto PrimSize = primitiveByteSize(Value, Target);
        INK_RETURN_IF(!PrimSize, std::nullopt);
        std::uint64_t ByteSize = *PrimSize;
        std::uint64_t ByteAlign = 1U;
        switch (Value.Kind)
        {
        case SemTypeKind::Bool:
            break;
        case SemTypeKind::Char:
        case SemTypeKind::Int:
        case SemTypeKind::UInt:
            ByteAlign = Target.integerAlignment(Value.BitWidth);
            break;
        case SemTypeKind::Float32:
        case SemTypeKind::Float64:
            ByteAlign = Target.floatAlignment(Value.BitWidth);
            break;
        case SemTypeKind::Function:
            ByteAlign = Target.functionPointerAlignment();
            break;
        case SemTypeKind::Pointer:
        case SemTypeKind::Reference:
            if (isInterfaceHandle(Types, Value))
            {
                ByteSize = static_cast<std::uint64_t>(Target.pointerByteWidth()) * 2U;
            }
            [[fallthrough]];
        default:
            ByteAlign = Target.pointerAlignment();
            break;
        }
        return std::pair<std::uint64_t, std::uint64_t>{ByteSize, ByteAlign};
    }

    std::expected<std::uint64_t, ParamStackBytesError> computeWin32ParamStackBytes(const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept
    {
        const target::TargetContext& Target = Types.target();
        const target::CallingConvention Conv = toCallingConvention(Sig.Abi);
        INK_RETURN_UNEXPECTED_IF(!Target.supportsCallingConvention(Conv), ParamStackBytesError::UnsupportedCallingConvention);
        INK_RETURN_IF(!Target.needsParamStackBytes(Conv), std::uint64_t{0U});

        const std::uint64_t SlotWidth = static_cast<std::uint64_t>(Target.pointerByteWidth());
        INK_RETURN_UNEXPECTED_IF(SlotWidth == 0U, ParamStackBytesError::UnsupportedCallingConvention);
        constexpr std::uint64_t MaxU64 = std::numeric_limits<std::uint64_t>::max();
        std::uint64_t Total = 0U;

        auto SizeOfParam = [&Target, &Types, &Layouts](TypeId ParamType) -> std::expected<std::uint64_t, ParamStackBytesError>
        {
            INK_RETURN_UNEXPECTED_IF(!Types.contains(ParamType), ParamStackBytesError::InvalidType);
            const SemType& Entry = Types.get(ParamType);
            INK_RETURN_UNEXPECTED_IF(Entry.Kind == SemTypeKind::Void || Entry.Kind == SemTypeKind::Error || hasTypeFlag(Entry.Flags, TypeFlags::IsComptimeOnly), ParamStackBytesError::InvalidType);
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
            INK_RETURN_UNEXPECTED_IF(Padding > MaxU64 - ParamSize, ParamStackBytesError::Overflow);
            const std::uint64_t Rounded = ParamSize + Padding;
            INK_RETURN_UNEXPECTED_IF(Rounded > MaxU64 - Total, ParamStackBytesError::Overflow);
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
