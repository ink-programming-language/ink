#include "ink/core/support/hash.h"
#include "ink/hir/types.h"

#include "ink/core/support/core_define.h"
#include "ink/hir/hir_arena.h"

#include <algorithm>
#include <queue>
#include <unordered_set>

namespace ink::hir
{
    namespace
    {
        constexpr TypeFlags StructuralFlagMask = ~TypeFlags::IsFfiSafe;
        constexpr TypeFlags ImmutableNominalKindFlags = TypeFlags::IsClass | TypeFlags::IsInterface | TypeFlags::IsOpaqueFfi;
        constexpr TypeFlags PreservedNominalFlags = ImmutableNominalKindFlags | TypeFlags::IsFfiSafe;
    } // namespace

    bool GenericArg::operator==(const GenericArg& Other) const noexcept
    {
        if (kind() != Other.kind())
        {
            return false;
        }
        switch (kind())
        {
        case GenericArgKind::Type:
            return typeArg() == Other.typeArg();
        case GenericArgKind::Value:
            return std::get<GenericValueArg>(Payload) == std::get<GenericValueArg>(Other.Payload);
        case GenericArgKind::Pack:
            {
                const auto Left = packElements();
                const auto Right = Other.packElements();
                if (Left.size() != Right.size())
                {
                    return false;
                }
                for (std::size_t Index = 0; Index < Left.size(); ++Index)
                {
                    if (!(Left[Index] == Right[Index]))
                    {
                        return false;
                    }
                }
                return true;
            }
        }
        return false;
    }

    std::size_t GenericArg::hash() const noexcept
    {
        std::size_t Seed = static_cast<std::size_t>(kind());
        switch (kind())
        {
        case GenericArgKind::Type:
            return core::hashCombine(Seed, typeArg().Index);
        case GenericArgKind::Value:
            Seed = core::hashCombine(Seed, valueType().Index);
            return core::hashCombine(Seed, valueArg().Index);
        case GenericArgKind::Pack:
            {
                const auto Elements = packElements();
                Seed = core::hashCombine(Seed, Elements.size());
                for (const GenericArg& Element : Elements)
                {
                    Seed = core::hashCombine(Seed, Element.hash());
                }
                return Seed;
            }
        }
        return Seed;
    }

    bool MonomorphKey::operator==(const MonomorphKey& Other) const noexcept
    {
        if (TemplateDef != Other.TemplateDef)
        {
            return false;
        }
        if ((ParentInstance == nullptr) != (Other.ParentInstance == nullptr))
        {
            return false;
        }
        if (ParentInstance != nullptr && ParentInstance != Other.ParentInstance && !(*ParentInstance == *Other.ParentInstance))
        {
            return false;
        }
        if (CanonicalArgs.size() != Other.CanonicalArgs.size() || ForwardModes.size() != Other.ForwardModes.size())
        {
            return false;
        }
        for (std::size_t Index = 0; Index < CanonicalArgs.size(); ++Index)
        {
            if (!(CanonicalArgs[Index] == Other.CanonicalArgs[Index]))
            {
                return false;
            }
        }
        for (std::size_t Index = 0; Index < ForwardModes.size(); ++Index)
        {
            if (ForwardModes[Index] != Other.ForwardModes[Index])
            {
                return false;
            }
        }
        return true;
    }

    std::size_t MonomorphKey::hash() const noexcept
    {
        std::size_t Seed = core::hashCombine(TemplateDef.ModuleIndex, TemplateDef.LocalDefIndex);
        Seed = core::hashCombine(Seed, ParentInstance != nullptr ? ParentInstance->hash() : 0U);
        Seed = core::hashCombine(Seed, CanonicalArgs.size());
        for (const GenericArg& Arg : CanonicalArgs)
        {
            Seed = core::hashCombine(Seed, Arg.hash());
        }
        Seed = core::hashCombine(Seed, ForwardModes.size());
        for (ForwardMode Mode : ForwardModes)
        {
            Seed = core::hashCombine(Seed, static_cast<std::size_t>(Mode));
        }
        return Seed;
    }

    TypeTable::TypeTable(HirArena& Arena, const target::TargetContext& Target)
        : TypeTable(Arena, Target, hashSemTypeStructure)
    {
    }

    TypeTable::TypeTable(HirArena& Arena, const target::TargetContext& Target, StructuralHash HashStructure)
        : Arena(Arena),
          Target(Target),
          HashStructure(HashStructure)
    {
        auto AddBuiltin = [this](SemTypeKind Kind, TypeFlags Flags, std::uint16_t BitWidth = 0U, frontend::ast::CodeSlotKind CodeKind = frontend::ast::CodeSlotKind::Expr) -> TypeId
        {
            SemType Entry;
            Entry.Kind = Kind;
            Entry.Flags = Flags;
            Entry.BitWidth = BitWidth;
            Entry.CodeKind = CodeKind;
            return addTypeEntry(Entry);
        };

        const TypeFlags ScalarFlags = TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop;
        const TypeFlags ComptimeScalarFlags = TypeFlags::IsComptimeOnly | TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop;
        const std::uint16_t PtrBits = static_cast<std::uint16_t>(Target.pointerByteWidth() * 8U);

#define INK_BUILTIN_TYPE(Stem, Kind, Name, Visible, Width, Flags) Stem##TypeId = AddBuiltin(SemTypeKind::Kind, Flags, SemTypeKind::Kind == SemTypeKind::ISize || SemTypeKind::Kind == SemTypeKind::USize ? PtrBits : Width);
#include "ink/hir/builtin_types.def"
#undef INK_BUILTIN_TYPE

        for (std::size_t SlotIndex = 0; SlotIndex < CodeFragmentTypeIds.size(); ++SlotIndex)
        {
            const auto SlotKind = static_cast<frontend::ast::CodeSlotKind>(SlotIndex);
            CodeFragmentTypeIds[SlotIndex] = AddBuiltin(SemTypeKind::CodeFragment, ComptimeScalarFlags, 0U, SlotKind);
        }

        INK_CHECK(Types.size() == std::size(BuiltinTypes) + CodeFragmentTypeIds.size());
        for (std::size_t Index = 0U; Index < std::size(BuiltinTypes); ++Index)
        {
            INK_CHECK(Types[Index].Kind == BuiltinTypes[Index].Kind);
        }
    }

    const target::TargetContext& TypeTable::target() const noexcept
    {
        return Target;
    }

    TypeId TypeTable::lookupBuiltin(std::string_view Name) const noexcept
    {
        for (std::uint32_t I = 0; I < std::size(BuiltinTypes); ++I)
        {
            if (BuiltinTypes[I].Visible && Name == BuiltinTypes[I].Name)
            {
                return TypeId{I};
            }
        }
        return {};
    }

    std::string_view TypeTable::builtinName(const SemType& Type) noexcept
    {
        for (const auto& Entry : BuiltinTypes)
        {
            if (Entry.Kind == Type.Kind && (Entry.FixedWidth == 0U || Entry.FixedWidth == Type.BitWidth))
            {
                return Entry.Name;
            }
        }
        return {};
    }

    TypeId TypeTable::builtinError() const noexcept
    {
        return ErrorTypeId;
    }

    TypeId TypeTable::builtinVoid() const noexcept
    {
        return VoidTypeId;
    }

    TypeId TypeTable::builtinBool() const noexcept
    {
        return BoolTypeId;
    }

    TypeId TypeTable::builtinChar() const noexcept
    {
        return CharTypeId;
    }

    TypeId TypeTable::builtinString() const noexcept
    {
        return StringTypeId;
    }

    TypeId TypeTable::builtinMetaType() const noexcept
    {
        return MetaTypeId;
    }

    TypeId TypeTable::builtinComptimeInt() const noexcept
    {
        return ComptimeIntTypeId;
    }

    TypeId TypeTable::builtinComptimeFloat() const noexcept
    {
        return ComptimeFloatTypeId;
    }

    TypeId TypeTable::builtinUntypedNullptr() const noexcept
    {
        return UntypedNullptrTypeId;
    }

    TypeId TypeTable::builtinCodeFragment(frontend::ast::CodeSlotKind Kind) const noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        INK_CHECK(Index < CodeFragmentTypeIds.size());
        return CodeFragmentTypeIds[Index];
    }

    TypeId TypeTable::builtinInt(std::uint16_t Bits, Signedness Sign) const noexcept
    {
        const auto Tag = Sign == Signedness::Signed ? SemTypeKind::Int : SemTypeKind::UInt;
        for (std::uint32_t I = 0; I < std::size(BuiltinTypes); ++I)
        {
            if (BuiltinTypes[I].Kind == Tag && BuiltinTypes[I].FixedWidth == Bits)
            {
                return TypeId{I};
            }
        }
        return ErrorTypeId;
    }

    TypeId TypeTable::builtinSizeInt(Signedness Sign) const noexcept
    {
        return Sign == Signedness::Signed ? ISizeTypeId : USizeTypeId;
    }

    TypeId TypeTable::builtinFloat(std::uint16_t Bits) const noexcept
    {
        for (std::uint32_t I = 0; I < std::size(BuiltinTypes); ++I)
        {
            if ((BuiltinTypes[I].Kind == SemTypeKind::Float32 || BuiltinTypes[I].Kind == SemTypeKind::Float64) && BuiltinTypes[I].FixedWidth == Bits)
            {
                return TypeId{I};
            }
        }
        return ErrorTypeId;
    }

    GenericArg TypeTable::deepCopyGenericArg(const GenericArg& Arg)
    {
        if (!Arg.isPack())
        {
            return Arg;
        }
        const auto SourceElements = Arg.packElements();
        const auto Copied = Arena.allocateArray<GenericArg>(SourceElements.size());
        for (std::size_t Index = 0; Index < SourceElements.size(); ++Index)
        {
            Copied[Index] = deepCopyGenericArg(SourceElements[Index]);
        }
        return GenericArg::makePack(Copied);
    }

    const MonomorphKey* TypeTable::internMonomorphKey(const MonomorphKey& RawKey)
    {
        if (const auto Found = InternedMonomorphKeys.find(RawKey); Found != InternedMonomorphKeys.end())
        {
            return Found->second;
        }
        auto* Interned = Arena.create<MonomorphKey>();
        Interned->ParentInstance = RawKey.ParentInstance != nullptr ? internMonomorphKey(*RawKey.ParentInstance) : nullptr;
        Interned->TemplateDef = RawKey.TemplateDef;
        const auto CopiedArgs = Arena.allocateArray<GenericArg>(RawKey.CanonicalArgs.size());
        for (std::size_t Index = 0; Index < RawKey.CanonicalArgs.size(); ++Index)
        {
            CopiedArgs[Index] = deepCopyGenericArg(RawKey.CanonicalArgs[Index]);
        }
        Interned->CanonicalArgs = CopiedArgs;
        Interned->ForwardModes = Arena.copySlice(RawKey.ForwardModes);
        InternedMonomorphKeys[*Interned] = Interned;
        return Interned;
    }

    const std::unordered_map<MonomorphKey, const MonomorphKey*, MonomorphKeyHash>& TypeTable::allInternedMonomorphKeys() const noexcept
    {
        return InternedMonomorphKeys;
    }

    TypeId TypeTable::addTypeEntry(const SemType& Entry)
    {
        const TypeId Id{static_cast<std::uint32_t>(Types.size())};
        Types.push_back(Entry);
        return Id;
    }

    std::size_t TypeTable::hashSemTypeStructure(const SemType& Entry) noexcept
    {
        std::size_t Seed = static_cast<std::size_t>(Entry.Kind);
        switch (Entry.Kind)
        {
        case SemTypeKind::Pointer:
        case SemTypeKind::Reference:
        case SemTypeKind::Slice:
            Seed = core::hashCombine(Seed, Entry.ElementType.Index);
            Seed = core::hashCombine(Seed, static_cast<std::size_t>(Entry.IsConstQual));
            return Seed;
        case SemTypeKind::Array:
            Seed = core::hashCombine(Seed, Entry.ElementType.Index);
            Seed = core::hashCombine(Seed, static_cast<std::size_t>(Entry.ArrayCount));
            return Seed;
        case SemTypeKind::Tuple:
            Seed = core::hashCombine(Seed, Entry.TupleElements.size());
            for (TypeId Elem : Entry.TupleElements)
            {
                Seed = core::hashCombine(Seed, Elem.Index);
            }
            return Seed;
        case SemTypeKind::Function:
            if (Entry.FuncSig != nullptr)
            {
                Seed = core::hashCombine(Seed, static_cast<std::size_t>(Entry.FuncSig->Abi));
                Seed = core::hashCombine(Seed, static_cast<std::size_t>(Entry.FuncSig->Spelling));
                Seed = core::hashCombine(Seed, static_cast<std::size_t>(Entry.FuncSig->IsCVariadic));
                Seed = core::hashCombine(Seed, Entry.FuncSig->ReceiverType.Index);
                Seed = core::hashCombine(Seed, Entry.FuncSig->ReturnType.Index);
                Seed = core::hashCombine(Seed, Entry.FuncSig->Params.size());
                for (const SemFuncParam& Param : Entry.FuncSig->Params)
                {
                    Seed = core::hashCombine(Seed, Param.Type.Index);
                }
            }
            return Seed;
        case SemTypeKind::Nominal:
            Seed = core::hashCombine(Seed, Entry.NominalDef.ModuleIndex);
            Seed = core::hashCombine(Seed, Entry.NominalDef.LocalDefIndex);
            return Seed;
        case SemTypeKind::NominalInstance:
        case SemTypeKind::Closure:
            Seed = core::hashCombine(Seed, Entry.NominalDef.ModuleIndex);
            Seed = core::hashCombine(Seed, Entry.NominalDef.LocalDefIndex);
            Seed = core::hashCombine(Seed, Entry.InstanceKey != nullptr ? Entry.InstanceKey->hash() : 0U);
            return Seed;
        case SemTypeKind::Void:
        case SemTypeKind::Bool:
        case SemTypeKind::Char:
        case SemTypeKind::Int:
        case SemTypeKind::UInt:
        case SemTypeKind::ISize:
        case SemTypeKind::USize:
        case SemTypeKind::Float32:
        case SemTypeKind::Float64:
        case SemTypeKind::ComptimeInt:
        case SemTypeKind::ComptimeFloat:
        case SemTypeKind::UntypedNullptr:
        case SemTypeKind::String:
        case SemTypeKind::MetaType:
        case SemTypeKind::CodeFragment:
        case SemTypeKind::Error:
            Seed = core::hashCombine(Seed, Entry.BitWidth);
            Seed = core::hashCombine(Seed, static_cast<std::size_t>(Entry.CodeKind));
            return Seed;
        }
        return Seed;
    }

    bool TypeTable::equalsSemTypeStructure(const SemType& Left, const SemType& Right) const noexcept
    {
        if (Left.Kind != Right.Kind)
        {
            return false;
        }
        switch (Left.Kind)
        {
        case SemTypeKind::Pointer:
        case SemTypeKind::Reference:
        case SemTypeKind::Slice:
            return Left.ElementType == Right.ElementType && Left.IsConstQual == Right.IsConstQual;
        case SemTypeKind::Array:
            return Left.ElementType == Right.ElementType && Left.ArrayCount == Right.ArrayCount;
        case SemTypeKind::Tuple:
            if (Left.TupleElements.size() != Right.TupleElements.size())
            {
                return false;
            }
            for (std::size_t Index = 0; Index < Left.TupleElements.size(); ++Index)
            {
                if (Left.TupleElements[Index] != Right.TupleElements[Index])
                {
                    return false;
                }
            }
            return true;
        case SemTypeKind::Function:
            if (Left.FuncSig == nullptr || Right.FuncSig == nullptr)
            {
                return Left.FuncSig == Right.FuncSig;
            }
            if (Left.FuncSig->Abi != Right.FuncSig->Abi || Left.FuncSig->Spelling != Right.FuncSig->Spelling || Left.FuncSig->IsCVariadic != Right.FuncSig->IsCVariadic || Left.FuncSig->ReceiverType != Right.FuncSig->ReceiverType || Left.FuncSig->ReturnType != Right.FuncSig->ReturnType || Left.FuncSig->Params.size() != Right.FuncSig->Params.size())
            {
                return false;
            }
            for (std::size_t Index = 0; Index < Left.FuncSig->Params.size(); ++Index)
            {
                if (Left.FuncSig->Params[Index].Type != Right.FuncSig->Params[Index].Type)
                {
                    return false;
                }
            }
            return true;
        case SemTypeKind::Nominal:
            return Left.NominalDef == Right.NominalDef;
        case SemTypeKind::NominalInstance:
        case SemTypeKind::Closure:
            if (Left.NominalDef != Right.NominalDef)
            {
                return false;
            }
            if ((Left.InstanceKey == nullptr) != (Right.InstanceKey == nullptr))
            {
                return false;
            }
            if (Left.InstanceKey != nullptr && Left.InstanceKey != Right.InstanceKey && !(*Left.InstanceKey == *Right.InstanceKey))
            {
                return false;
            }
            return true;
        case SemTypeKind::Void:
        case SemTypeKind::Bool:
        case SemTypeKind::Char:
        case SemTypeKind::Int:
        case SemTypeKind::UInt:
        case SemTypeKind::ISize:
        case SemTypeKind::USize:
        case SemTypeKind::Float32:
        case SemTypeKind::Float64:
        case SemTypeKind::ComptimeInt:
        case SemTypeKind::ComptimeFloat:
        case SemTypeKind::UntypedNullptr:
        case SemTypeKind::String:
        case SemTypeKind::MetaType:
        case SemTypeKind::CodeFragment:
        case SemTypeKind::Error:
            return Left.BitWidth == Right.BitWidth && Left.CodeKind == Right.CodeKind;
        }
        return false;
    }

    TypeFlags TypeTable::computeCompoundFlags(const SemType& Entry, TypeFlags PreserveMask) const noexcept
    {
        const TypeFlags Preserved = Entry.Flags & PreserveMask;
        TypeFlags Computed = TypeFlags::None;

        auto FlagsOf = [this](TypeId Id) -> TypeFlags
        {
            return Id.valid() && Id.Index < Types.size() ? Types[Id.Index].Flags : TypeFlags::None;
        };

        auto ForEachSigType = [](const SemFuncSig* Sig, auto&& Visitor)
        {
            if (Sig == nullptr)
            {
                return;
            }
            if (Sig->ReceiverType.valid())
            {
                Visitor(Sig->ReceiverType);
            }
            if (Sig->ReturnType.valid())
            {
                Visitor(Sig->ReturnType);
            }
            for (const SemFuncParam& Param : Sig->Params)
            {
                if (Param.Type.valid())
                {
                    Visitor(Param.Type);
                }
            }
        };

        switch (Entry.Kind)
        {
        case SemTypeKind::Pointer:
        case SemTypeKind::Reference:
        case SemTypeKind::Slice:
            Computed = TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop;
            if (hasTypeFlag(FlagsOf(Entry.ElementType), TypeFlags::IsComptimeOnly))
            {
                Computed |= TypeFlags::IsComptimeOnly;
            }
            break;
        case SemTypeKind::Array:
            {
                const TypeFlags ElemFlags = FlagsOf(Entry.ElementType);
                if (hasTypeFlag(ElemFlags, TypeFlags::IsComptimeOnly))
                {
                    Computed |= TypeFlags::IsComptimeOnly;
                }
                if (hasTypeFlag(ElemFlags, TypeFlags::IsUnmanaged))
                {
                    Computed |= TypeFlags::IsUnmanaged;
                }
                if (hasTypeFlag(ElemFlags, TypeFlags::IsNonMovable))
                {
                    Computed |= TypeFlags::IsNonMovable;
                }
                if (hasTypeFlag(ElemFlags, TypeFlags::HasTrivialDrop))
                {
                    Computed |= TypeFlags::HasTrivialDrop;
                }
                if (hasTypeFlag(ElemFlags, TypeFlags::HasInteriorMutability))
                {
                    Computed |= TypeFlags::HasInteriorMutability;
                }
                break;
            }
        case SemTypeKind::Tuple:
            {
                bool AllUnmanaged = true;
                bool AllTrivialDrop = true;
                for (TypeId Elem : Entry.TupleElements)
                {
                    const TypeFlags ElemFlags = FlagsOf(Elem);
                    if (hasTypeFlag(ElemFlags, TypeFlags::IsComptimeOnly))
                    {
                        Computed |= TypeFlags::IsComptimeOnly;
                    }
                    if (hasTypeFlag(ElemFlags, TypeFlags::IsNonMovable))
                    {
                        Computed |= TypeFlags::IsNonMovable;
                    }
                    if (hasTypeFlag(ElemFlags, TypeFlags::HasInteriorMutability))
                    {
                        Computed |= TypeFlags::HasInteriorMutability;
                    }
                    if (!hasTypeFlag(ElemFlags, TypeFlags::IsUnmanaged))
                    {
                        AllUnmanaged = false;
                    }
                    if (!hasTypeFlag(ElemFlags, TypeFlags::HasTrivialDrop))
                    {
                        AllTrivialDrop = false;
                    }
                }
                if (AllUnmanaged)
                {
                    Computed |= TypeFlags::IsUnmanaged;
                }
                if (AllTrivialDrop)
                {
                    Computed |= TypeFlags::HasTrivialDrop;
                }
                break;
            }
        case SemTypeKind::Function:
            {
                if (Entry.FuncSig != nullptr)
                {
                    bool IsComptime = false;
                    ForEachSigType(Entry.FuncSig, [&](TypeId SigType)
                                   {
                                       if (hasTypeFlag(FlagsOf(SigType), TypeFlags::IsComptimeOnly))
                                       {
                                           IsComptime = true;
                                       }
                                   });
                    if (IsComptime)
                    {
                        Computed |= TypeFlags::IsComptimeOnly;
                    }
                    if (isSingleSlotFunction(*Entry.FuncSig))
                    {
                        Computed |= TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop;
                    }
                }
                break;
            }
        case SemTypeKind::Closure:
            {
                bool IsComptime = Entry.IsComptimeLambda;
                ForEachSigType(Entry.FuncSig, [&](TypeId SigType)
                               {
                                   if (hasTypeFlag(FlagsOf(SigType), TypeFlags::IsComptimeOnly))
                                   {
                                       IsComptime = true;
                                   }
                               });
                bool AllUnmanaged = true;
                bool AllTrivialDrop = true;
                for (const FieldMeta& Capture : Entry.ClosureCaptures)
                {
                    const TypeFlags CapFlags = FlagsOf(Capture.FieldType);
                    if (hasTypeFlag(CapFlags, TypeFlags::IsComptimeOnly))
                    {
                        IsComptime = true;
                    }
                    if (Capture.IsRef)
                    {
                        // A reference capture stores a borrowed pointer at runtime: unmanaged and trivially droppable.
                        continue;
                    }
                    if (hasTypeFlag(CapFlags, TypeFlags::IsNonMovable))
                    {
                        Computed |= TypeFlags::IsNonMovable;
                    }
                    if (hasTypeFlag(CapFlags, TypeFlags::HasInteriorMutability))
                    {
                        Computed |= TypeFlags::HasInteriorMutability;
                    }
                    if (!hasTypeFlag(CapFlags, TypeFlags::IsUnmanaged))
                    {
                        AllUnmanaged = false;
                    }
                    if (!hasTypeFlag(CapFlags, TypeFlags::HasTrivialDrop))
                    {
                        AllTrivialDrop = false;
                    }
                }
                if (IsComptime)
                {
                    Computed |= TypeFlags::IsComptimeOnly;
                }
                if (AllUnmanaged && !hasTypeFlag(Computed, TypeFlags::IsNonMovable))
                {
                    Computed |= TypeFlags::IsUnmanaged;
                }
                if (AllTrivialDrop)
                {
                    Computed |= TypeFlags::HasTrivialDrop;
                }
                break;
            }
        default:
            return Entry.Flags;
        }

        return (Computed & StructuralFlagMask) | Preserved;
    }

    void TypeTable::registerDependencies(TypeId Dependent, const SemType& Entry)
    {
        auto AddDep = [this, Dependent](TypeId Child)
        {
            if (!Child.valid())
            {
                return;
            }
            auto& List = DependentCompoundTypes[Child];
            if (std::ranges::find(List, Dependent) == List.end())
            {
                List.push_back(Dependent);
            }
        };

        auto RegisterGenericArg = [&](auto&& Self, const GenericArg& Arg) -> void
        {
            switch (Arg.kind())
            {
            case GenericArgKind::Type:
                AddDep(Arg.typeArg());
                break;
            case GenericArgKind::Value:
                AddDep(Arg.valueType());
                break;
            case GenericArgKind::Pack:
                for (const GenericArg& Elem : Arg.packElements())
                {
                    Self(Self, Elem);
                }
                break;
            }
        };

        auto RegisterMonomorphKey = [&](auto&& Self, const MonomorphKey* Key) -> void
        {
            if (Key == nullptr)
            {
                return;
            }
            if (Key->ParentInstance != nullptr)
            {
                Self(Self, Key->ParentInstance);
            }
            for (const GenericArg& Arg : Key->CanonicalArgs)
            {
                RegisterGenericArg(RegisterGenericArg, Arg);
            }
        };

        auto ForEachSigType = [&](const SemFuncSig* Sig)
        {
            if (Sig == nullptr)
            {
                return;
            }
            AddDep(Sig->ReceiverType);
            AddDep(Sig->ReturnType);
            for (const SemFuncParam& Param : Sig->Params)
            {
                AddDep(Param.Type);
            }
        };

        switch (Entry.Kind)
        {
        case SemTypeKind::Pointer:
        case SemTypeKind::Reference:
        case SemTypeKind::Slice:
        case SemTypeKind::Array:
            AddDep(Entry.ElementType);
            break;
        case SemTypeKind::Tuple:
            for (TypeId Elem : Entry.TupleElements)
            {
                AddDep(Elem);
            }
            break;
        case SemTypeKind::Function:
            ForEachSigType(Entry.FuncSig);
            break;
        case SemTypeKind::NominalInstance:
            RegisterMonomorphKey(RegisterMonomorphKey, Entry.InstanceKey);
            break;
        case SemTypeKind::Closure:
            ForEachSigType(Entry.FuncSig);
            RegisterMonomorphKey(RegisterMonomorphKey, Entry.InstanceKey);
            for (const FieldMeta& Capture : Entry.ClosureCaptures)
            {
                AddDep(Capture.FieldType);
            }
            break;
        default:
            break;
        }
    }

    TypeId TypeTable::internStructuralType(SemType Candidate)
    {
        auto& Bucket = TypesByStructureHash[HashStructure(Candidate)];
        for (TypeId ExistingId : Bucket)
        {
            if (equalsSemTypeStructure(Types[ExistingId.Index], Candidate))
            {
                return ExistingId;
            }
        }
        // Lookup borrows all slices and transient MonomorphKey pointers. Only a newly published type needs arena storage.
        if (Candidate.Kind == SemTypeKind::Tuple)
        {
            Candidate.TupleElements = Arena.copySlice(Candidate.TupleElements);
        }
        if (Candidate.FuncSig != nullptr)
        {
            auto* Sig = Arena.create<SemFuncSig>(*Candidate.FuncSig);
            Sig->Params = Arena.copySlice(Sig->Params);
            Candidate.FuncSig = Sig;
        }
        if (Candidate.Kind == SemTypeKind::Closure)
        {
            Candidate.ClosureCaptures = Arena.copySlice(Candidate.ClosureCaptures);
        }
        if (Candidate.InstanceKey != nullptr)
        {
            Candidate.InstanceKey = internMonomorphKey(*Candidate.InstanceKey);
        }
        Candidate.Flags = computeCompoundFlags(Candidate, TypeFlags::None);
        const TypeId NewId = addTypeEntry(Candidate);
        Bucket.push_back(NewId);
        registerDependencies(NewId, Types[NewId.Index]);
        return NewId;
    }

    TypeId TypeTable::internPointer(TypeId Pointee, Qualifier Qual)
    {
        SemType Candidate;
        Candidate.Kind = SemTypeKind::Pointer;
        Candidate.ElementType = Pointee;
        Candidate.IsConstQual = Qual == Qualifier::Const;
        Candidate.BitWidth = static_cast<std::uint16_t>(Target.pointerByteWidth() * 8U);
        return internStructuralType(Candidate);
    }

    TypeId TypeTable::internReference(TypeId Referent, Qualifier Qual)
    {
        SemType Candidate;
        Candidate.Kind = SemTypeKind::Reference;
        Candidate.ElementType = Referent;
        Candidate.IsConstQual = Qual == Qualifier::Const;
        Candidate.BitWidth = static_cast<std::uint16_t>(Target.pointerByteWidth() * 8U);
        return internStructuralType(Candidate);
    }

    TypeId TypeTable::internSlice(TypeId Element, Qualifier Qual)
    {
        SemType Candidate;
        Candidate.Kind = SemTypeKind::Slice;
        Candidate.ElementType = Element;
        Candidate.IsConstQual = Qual == Qualifier::Const;
        Candidate.NominalDef = Qual == Qualifier::Mut ? BuiltinMutSliceDef : BuiltinSliceDef;
        return internStructuralType(Candidate);
    }

    TypeId TypeTable::internArray(TypeId Element, std::uint64_t Count)
    {
        SemType Candidate;
        Candidate.Kind = SemTypeKind::Array;
        Candidate.ElementType = Element;
        Candidate.ArrayCount = Count;
        return internStructuralType(Candidate);
    }

    TypeId TypeTable::internTuple(std::span<const TypeId> Elements)
    {
        SemType Lookup;
        Lookup.Kind = SemTypeKind::Tuple;
        Lookup.TupleElements = Elements;
        return internStructuralType(Lookup);
    }

    TypeId TypeTable::internFunc(const SemFuncSig& Sig)
    {
        SemType Lookup;
        Lookup.Kind = SemTypeKind::Function;
        Lookup.FuncSig = &Sig;
        return internStructuralType(Lookup);
    }

    TypeId TypeTable::internNominal(DefId Decl, TypeFlags InitialFlags)
    {
        SemType Candidate;
        Candidate.Kind = SemTypeKind::Nominal;
        Candidate.NominalDef = Decl;
        Candidate.Flags = InitialFlags & StructuralFlagMask;
        return internStructuralType(Candidate);
    }

    std::optional<TypeId> TypeTable::findNominal(DefId Decl, const MonomorphKey* Instance) const noexcept
    {
        if (!Decl.valid())
        {
            return std::nullopt;
        }
        SemType Probe;
        Probe.Kind = Instance != nullptr ? SemTypeKind::NominalInstance : SemTypeKind::Nominal;
        Probe.NominalDef = Decl;
        Probe.InstanceKey = Instance;
        const auto Found = TypesByStructureHash.find(HashStructure(Probe));
        if (Found == TypesByStructureHash.end())
        {
            return std::nullopt;
        }
        for (TypeId ExistingId : Found->second)
        {
            if (equalsSemTypeStructure(Types[ExistingId.Index], Probe))
            {
                return ExistingId;
            }
        }
        return std::nullopt;
    }

    void TypeTable::bindTaskTemplate(DefId Decl)
    {
        TaskTemplateDef = Decl;
    }

    bool TypeTable::isTaskInstance(TypeId Type) const noexcept
    {
        if (!TaskTemplateDef.valid() || !Type.valid() || Type.Index >= Types.size())
        {
            return false;
        }
        const SemType& Entry = Types[Type.Index];
        return Entry.Kind == SemTypeKind::NominalInstance && Entry.NominalDef == TaskTemplateDef;
    }

    void TypeTable::bindGeneratorTemplate(DefId Decl, GeneratorKind Kind)
    {
        if (Kind == GeneratorKind::Async)
        {
            AsyncGeneratorTemplateDef = Decl;
        }
        else
        {
            GeneratorTemplateDef = Decl;
        }
    }

    bool TypeTable::isGeneratorInstance(TypeId Type, GeneratorKind Kind) const noexcept
    {
        const DefId TargetTemplate = Kind == GeneratorKind::Async ? AsyncGeneratorTemplateDef : GeneratorTemplateDef;
        if (!TargetTemplate.valid() || !Type.valid() || Type.Index >= Types.size())
        {
            return false;
        }
        const SemType& Entry = Types[Type.Index];
        return Entry.Kind == SemTypeKind::NominalInstance && Entry.NominalDef == TargetTemplate;
    }

    TypeId TypeTable::internNominalInstance(DefId NominalDef, const MonomorphKey& InstanceOrEnclosingKey, TypeFlags InitialFlags)
    {
        SemType Candidate;
        Candidate.Kind = SemTypeKind::NominalInstance;
        Candidate.NominalDef = NominalDef;
        Candidate.InstanceKey = &InstanceOrEnclosingKey;
        Candidate.Flags = InitialFlags & StructuralFlagMask;
        return internStructuralType(Candidate);
    }

    TypeId TypeTable::internClosure(DefId ClosureDef, const MonomorphKey* EnclosingInstance, std::span<const FieldMeta> Captures, const SemFuncSig& CallSig, bool IsComptimeLambda)
    {
        SemType Lookup;
        Lookup.Kind = SemTypeKind::Closure;
        Lookup.NominalDef = ClosureDef;
        Lookup.InstanceKey = EnclosingInstance;
        Lookup.FuncSig = &CallSig;
        Lookup.ClosureCaptures = Captures;
        Lookup.IsComptimeLambda = IsComptimeLambda;
        return internStructuralType(Lookup);
    }

    void TypeTable::bindBuiltinStringDef(DefId StringDecl) noexcept
    {
        Types[StringTypeId.Index].NominalDef = StringDecl;
    }

    void TypeTable::bindBuiltinSliceDefs(DefId SliceDecl, DefId MutSliceDecl) noexcept
    {
        BuiltinSliceDef = SliceDecl;
        BuiltinMutSliceDef = MutSliceDecl;
        for (SemType& Entry : Types)
        {
            if (Entry.Kind == SemTypeKind::Slice)
            {
                Entry.NominalDef = Entry.IsConstQual ? BuiltinSliceDef : BuiltinMutSliceDef;
            }
        }
    }

    void TypeTable::updateNominalFlags(TypeId NominalType, TypeFlags Flags) noexcept
    {
        INK_CHECK(NominalType.valid() && NominalType.Index < Types.size());
        SemType& Entry = Types[NominalType.Index];
        INK_CHECK(Entry.Kind == SemTypeKind::Nominal || Entry.Kind == SemTypeKind::NominalInstance);
        const TypeFlags Preserved = Entry.Flags & PreservedNominalFlags;
        const TypeFlags NextFlags = (Flags & ~PreservedNominalFlags) | Preserved;
        if (Entry.Flags == NextFlags)
        {
            return;
        }
        Entry.Flags = NextFlags;
        propagateFlagsFrom(NominalType);
        ++FlagGeneration;
    }

    void TypeTable::setFfiSafeFlag(TypeId Type, bool IsFfiSafe) noexcept
    {
        INK_CHECK(Type.valid() && Type.Index < Types.size());
        const TypeFlags Before = Types[Type.Index].Flags;
        if (IsFfiSafe)
        {
            Types[Type.Index].Flags |= TypeFlags::IsFfiSafe;
        }
        else
        {
            Types[Type.Index].Flags &= ~TypeFlags::IsFfiSafe;
        }
        if (Types[Type.Index].Flags != Before)
        {
            ++FlagGeneration;
        }
    }

    std::uint64_t TypeTable::flagGeneration() const noexcept
    {
        return FlagGeneration;
    }

    void TypeTable::propagateFlagsFrom(TypeId RootType) noexcept
    {
        std::queue<TypeId> Worklist;
        Worklist.push(RootType);
        while (!Worklist.empty())
        {
            const TypeId Current = Worklist.front();
            Worklist.pop();
            const auto Found = DependentCompoundTypes.find(Current);
            if (Found == DependentCompoundTypes.end())
            {
                continue;
            }
            for (TypeId Dependent : Found->second)
            {
                SemType& DepEntry = Types[Dependent.Index];
                const TypeFlags Updated = computeCompoundFlags(DepEntry, TypeFlags::IsFfiSafe);
                if (Updated != DepEntry.Flags)
                {
                    DepEntry.Flags = Updated;
                    Worklist.push(Dependent);
                }
            }
        }
    }

    std::vector<TypeId> TypeTable::collectDependentTypes(TypeId RootType) const
    {
        std::vector<TypeId> Result;
        if (!RootType.valid() || RootType.Index >= Types.size())
        {
            return Result;
        }
        std::unordered_set<TypeId> Visited;
        std::queue<TypeId> Worklist;
        Visited.insert(RootType);
        Worklist.push(RootType);
        while (!Worklist.empty())
        {
            const TypeId Current = Worklist.front();
            Worklist.pop();
            Result.push_back(Current);
            const auto Found = DependentCompoundTypes.find(Current);
            if (Found == DependentCompoundTypes.end())
            {
                continue;
            }
            for (TypeId Dependent : Found->second)
            {
                if (Visited.insert(Dependent).second)
                {
                    Worklist.push(Dependent);
                }
            }
        }
        return Result;
    }

    const SemType& TypeTable::get(TypeId Id) const noexcept
    {
        INK_CHECK(Id.valid() && Id.Index < Types.size());
        return Types[Id.Index];
    }

    std::uint32_t TypeTable::typeCount() const noexcept
    {
        return static_cast<std::uint32_t>(Types.size());
    }

    bool TypeTable::requiresTargetLayout(TypeId Type) const noexcept
    {
        if (!Type.valid() || Type.Index >= Types.size())
        {
            return false;
        }
        const SemType& Entry = Types[Type.Index];
        switch (Entry.Kind)
        {
        case SemTypeKind::Error:
        case SemTypeKind::Void:
        case SemTypeKind::ComptimeInt:
        case SemTypeKind::ComptimeFloat:
        case SemTypeKind::UntypedNullptr:
        case SemTypeKind::MetaType:
        case SemTypeKind::CodeFragment:
            return false;
        default:
            return !hasTypeFlag(Entry.Flags, TypeFlags::IsComptimeOnly) && !hasTypeFlag(Entry.Flags, TypeFlags::IsOpaqueFfi) && !hasTypeFlag(Entry.Flags, TypeFlags::IsInterface);
        }
    }
} // namespace ink::hir
