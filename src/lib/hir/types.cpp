#include "ink/core/support/hash.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/types.h"

#include "ink/core/support/core_define.h"
#include "ink/hir/hir_arena.h"

#include <algorithm>
#include <queue>
#include <tuple>
#include <unordered_set>

namespace ink::hir
{
    namespace
    {
        constexpr TypeFlags StructuralFlagMask = ~TypeFlags::IsFfiSafe;
        constexpr TypeFlags ImmutableNominalKindFlags = TypeFlags::IsClass | TypeFlags::IsInterface | TypeFlags::IsOpaqueFfi;
        constexpr TypeFlags PreservedNominalFlags = ImmutableNominalKindFlags | TypeFlags::IsFfiSafe;

        // Only session-local structural identity uses TypeId indices here.
        constexpr auto signatureIdentity(const SemFuncSig& Sig) noexcept
        {
            return std::tuple{Sig.Abi, Sig.Spelling, Sig.IsCVariadic, Sig.ReceiverType.Index, Sig.ReturnType.Index};
        }

        void forEachSignatureType(const SemFuncSig* Sig, auto&& Visitor)
        {
            INK_RETURN_IF(Sig == nullptr);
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
        }
    } // namespace

    bool GenericArg::operator==(const GenericArg& Other) const noexcept
    {
        INK_RETURN_IF(kind() != Other.kind(), false);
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
                INK_RETURN_IF(Left.size() != Right.size(), false);
                for (std::size_t Index = 0; Index < Left.size(); ++Index)
                {
                    INK_RETURN_IF(!(Left[Index] == Right[Index]), false);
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
        INK_RETURN_IF(TemplateDef != Other.TemplateDef, false);
        INK_RETURN_IF((ParentInstance == nullptr) != (Other.ParentInstance == nullptr), false);
        INK_RETURN_IF(ParentInstance != nullptr && ParentInstance != Other.ParentInstance && !(*ParentInstance == *Other.ParentInstance), false);
        INK_RETURN_IF(CanonicalArgs.size() != Other.CanonicalArgs.size() || ForwardModes.size() != Other.ForwardModes.size(), false);
        for (std::size_t Index = 0; Index < CanonicalArgs.size(); ++Index)
        {
            INK_RETURN_IF(!(CanonicalArgs[Index] == Other.CanonicalArgs[Index]), false);
        }
        for (std::size_t Index = 0; Index < ForwardModes.size(); ++Index)
        {
            INK_RETURN_IF(ForwardModes[Index] != Other.ForwardModes[Index], false);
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
        auto AddBuiltin = [this](SemTypeKind Kind, TypeFlags Flags, std::uint16_t BitWidth, frontend::ast::CodeSlotKind CodeKind = frontend::ast::CodeSlotKind::Expr)
        {
            SemType Entry;
            Entry.Kind = Kind;
            Entry.Flags = Flags;
            const bool PointerSized = Kind == SemTypeKind::ISize || Kind == SemTypeKind::USize;
            Entry.BitWidth = PointerSized ? static_cast<std::uint16_t>(this->Target.pointerWidth()) : BitWidth;
            Entry.CodeKind = CodeKind;
            addTypeEntry(Entry);
        };

        const TypeFlags ScalarFlags = TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop;
        const TypeFlags ComptimeScalarFlags = TypeFlags::IsComptimeOnly | TypeFlags::HasTrivialDrop;

#define INK_BUILTIN_TYPE(Stem, Kind, Name, Visible, Width, Flags) AddBuiltin(SemTypeKind::Kind, Flags, Width);
#include "ink/hir/builtin_types.def"
#undef INK_BUILTIN_TYPE

        for (std::size_t SlotIndex = 0; SlotIndex < frontend::ast::CodeSlotKindCount; ++SlotIndex)
        {
            const auto SlotKind = static_cast<frontend::ast::CodeSlotKind>(SlotIndex);
            AddBuiltin(SemTypeKind::CodeFragment, ComptimeScalarFlags, 0U, SlotKind);
        }

        INK_CHECK(Types.size() == std::size(BuiltinTypes) + frontend::ast::CodeSlotKindCount);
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
            INK_RETURN_IF(BuiltinTypes[I].Visible && Name == BuiltinTypes[I].Name, TypeId{I});
        }
        return {};
    }

    std::string_view TypeTable::builtinName(const SemType& Type) noexcept
    {
        for (const auto& Entry : BuiltinTypes)
        {
            INK_RETURN_IF(Entry.Kind == Type.Kind && (Entry.FixedWidth == 0U || Entry.FixedWidth == Type.BitWidth), Entry.Name);
        }
        return {};
    }

    TypeId TypeTable::builtinError() const noexcept
    {
        return builtin(BuiltinType::Error);
    }

    TypeId TypeTable::builtinVoid() const noexcept
    {
        return builtin(BuiltinType::Void);
    }

    TypeId TypeTable::builtinBool() const noexcept
    {
        return builtin(BuiltinType::Bool);
    }

    TypeId TypeTable::builtinChar() const noexcept
    {
        return builtin(BuiltinType::Char);
    }

    TypeId TypeTable::builtinString() const noexcept
    {
        return builtin(BuiltinType::String);
    }

    TypeId TypeTable::builtinMetaType() const noexcept
    {
        return builtin(BuiltinType::Meta);
    }

    TypeId TypeTable::builtinComptimeInt() const noexcept
    {
        return builtin(BuiltinType::ComptimeInt);
    }

    TypeId TypeTable::builtinComptimeFloat() const noexcept
    {
        return builtin(BuiltinType::ComptimeFloat);
    }

    TypeId TypeTable::builtinUntypedNullptr() const noexcept
    {
        return builtin(BuiltinType::UntypedNullptr);
    }

    TypeId TypeTable::builtinCodeFragment(frontend::ast::CodeSlotKind Kind) const noexcept
    {
        const auto Index = static_cast<std::uint32_t>(Kind);
        INK_CHECK(Index < frontend::ast::CodeSlotKindCount);
        return TypeId{static_cast<std::uint32_t>(std::size(BuiltinTypes)) + Index};
    }

    TypeId TypeTable::builtinInt(std::uint16_t Bits, Signedness Sign) const noexcept
    {
        const bool Signed = Sign == Signedness::Signed;
        switch (Bits)
        {
        case describeBuiltin(BuiltinType::I8).FixedWidth:
            return builtin(Signed ? BuiltinType::I8 : BuiltinType::U8);
        case describeBuiltin(BuiltinType::I16).FixedWidth:
            return builtin(Signed ? BuiltinType::I16 : BuiltinType::U16);
        case describeBuiltin(BuiltinType::I32).FixedWidth:
            return builtin(Signed ? BuiltinType::I32 : BuiltinType::U32);
        case describeBuiltin(BuiltinType::I64).FixedWidth:
            return builtin(Signed ? BuiltinType::I64 : BuiltinType::U64);
        default:
            return builtinError();
        }
    }

    TypeId TypeTable::builtinSizeInt(Signedness Sign) const noexcept
    {
        return builtin(Sign == Signedness::Signed ? BuiltinType::ISize : BuiltinType::USize);
    }

    TypeId TypeTable::builtinFloat(std::uint16_t Bits) const noexcept
    {
        switch (Bits)
        {
        case describeBuiltin(BuiltinType::F32).FixedWidth:
            return builtin(BuiltinType::F32);
        case describeBuiltin(BuiltinType::F64).FixedWidth:
            return builtin(BuiltinType::F64);
        default:
            return builtinError();
        }
    }

    std::span<const GenericArg> TypeTable::deepCopyGenericArgs(std::span<const GenericArg> Args)
    {
        const auto CopyArg = [this](const GenericArg& Arg)
        {
            return Arg.isPack() ? GenericArg::makePack(deepCopyGenericArgs(Arg.packElements())) : Arg;
        };
        return Arena.transformSlice(Args, CopyArg);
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
        Interned->CanonicalArgs = deepCopyGenericArgs(RawKey.CanonicalArgs);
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
                const auto HashFields = [&Seed](auto... Fields)
                {
                    ((Seed = core::hashCombine(Seed, static_cast<std::size_t>(Fields))), ...);
                };
                std::apply(HashFields, signatureIdentity(*Entry.FuncSig));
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
        INK_RETURN_IF(Left.Kind != Right.Kind, false);
        switch (Left.Kind)
        {
        case SemTypeKind::Pointer:
        case SemTypeKind::Reference:
        case SemTypeKind::Slice:
            return Left.ElementType == Right.ElementType && Left.IsConstQual == Right.IsConstQual;
        case SemTypeKind::Array:
            return Left.ElementType == Right.ElementType && Left.ArrayCount == Right.ArrayCount;
        case SemTypeKind::Tuple:
            return std::ranges::equal(Left.TupleElements, Right.TupleElements);
        case SemTypeKind::Function:
            {
                INK_RETURN_IF(Left.FuncSig == nullptr || Right.FuncSig == nullptr, Left.FuncSig == Right.FuncSig);
                const auto& L = *Left.FuncSig;
                const auto& R = *Right.FuncSig;
                return signatureIdentity(L) == signatureIdentity(R) && std::ranges::equal(L.Params, R.Params);
            }
        case SemTypeKind::Nominal:
            return Left.NominalDef == Right.NominalDef;
        case SemTypeKind::NominalInstance:
        case SemTypeKind::Closure:
            INK_RETURN_IF(Left.NominalDef != Right.NominalDef, false);
            INK_RETURN_IF((Left.InstanceKey == nullptr) != (Right.InstanceKey == nullptr), false);
            INK_RETURN_IF(Left.InstanceKey != nullptr && Left.InstanceKey != Right.InstanceKey && !(*Left.InstanceKey == *Right.InstanceKey), false);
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
            return contains(Id) ? Types[Id.Index].Flags : TypeFlags::None;
        };

        switch (Entry.Kind)
        {
        case SemTypeKind::Pointer:
        case SemTypeKind::Reference:
        case SemTypeKind::Slice:
            Computed = TypeFlags::HasTrivialDrop;
            if (hasTypeFlag(FlagsOf(Entry.ElementType), TypeFlags::IsComptimeOnly))
            {
                Computed |= TypeFlags::IsComptimeOnly;
            }
            else if (Entry.Kind == SemTypeKind::Pointer)
            {
                Computed |= TypeFlags::IsUnmanaged;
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
                    forEachSignatureType(Entry.FuncSig, [&](TypeId SigType)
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
                forEachSignatureType(Entry.FuncSig, [&](TypeId SigType)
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

        if (hasTypeFlag(Computed, TypeFlags::IsComptimeOnly | TypeFlags::IsNonMovable | TypeFlags::HasInteriorMutability))
        {
            Computed &= ~TypeFlags::IsUnmanaged;
        }
        return (Computed & StructuralFlagMask) | Preserved;
    }

    void TypeTable::registerDependencies(TypeId Dependent, const SemType& Entry)
    {
        auto AddDep = [this, Dependent](TypeId Child)
        {
            INK_RETURN_IF(!Child.valid());
            auto& List = DependentCompoundTypes[Child];
            // A newly interned parent registers all of its child edges in one batch.
            if (List.empty() || List.back() != Dependent)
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
            INK_RETURN_IF(Key == nullptr);
            if (Key->ParentInstance != nullptr)
            {
                Self(Self, Key->ParentInstance);
            }
            for (const GenericArg& Arg : Key->CanonicalArgs)
            {
                RegisterGenericArg(RegisterGenericArg, Arg);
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
            forEachSignatureType(Entry.FuncSig, AddDep);
            break;
        case SemTypeKind::NominalInstance:
            RegisterMonomorphKey(RegisterMonomorphKey, Entry.InstanceKey);
            break;
        case SemTypeKind::Closure:
            forEachSignatureType(Entry.FuncSig, AddDep);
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
            INK_RETURN_IF(equalsSemTypeStructure(Types[ExistingId.Index], Candidate), ExistingId);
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
        Candidate.BitWidth = static_cast<std::uint16_t>(Target.pointerWidth());
        return internStructuralType(Candidate);
    }

    TypeId TypeTable::internReference(TypeId Referent, Qualifier Qual)
    {
        SemType Candidate;
        Candidate.Kind = SemTypeKind::Reference;
        Candidate.ElementType = Referent;
        Candidate.IsConstQual = Qual == Qualifier::Const;
        Candidate.BitWidth = static_cast<std::uint16_t>(Target.pointerWidth());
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
        INK_RETURN_IF(!Decl.valid(), std::nullopt);
        SemType Probe;
        Probe.Kind = Instance != nullptr ? SemTypeKind::NominalInstance : SemTypeKind::Nominal;
        Probe.NominalDef = Decl;
        Probe.InstanceKey = Instance;
        const auto Found = TypesByStructureHash.find(HashStructure(Probe));
        INK_RETURN_IF(Found == TypesByStructureHash.end(), std::nullopt);
        for (TypeId ExistingId : Found->second)
        {
            INK_RETURN_IF(equalsSemTypeStructure(Types[ExistingId.Index], Probe), ExistingId);
        }
        return std::nullopt;
    }

    void TypeTable::bindTaskTemplate(DefId Decl)
    {
        TaskTemplateDef = Decl;
    }

    bool TypeTable::isTaskInstance(TypeId Type) const noexcept
    {
        INK_RETURN_IF(!TaskTemplateDef.valid() || !contains(Type), false);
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
        INK_RETURN_IF(!TargetTemplate.valid() || !contains(Type), false);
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
        Types[builtinString().Index].NominalDef = StringDecl;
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

    void TypeTable::bindRuntimeReflectHandle(DefId HandleDecl)
    {
        INK_RETURN_IF(!HandleDecl.valid());
        if (std::ranges::find(RuntimeReflectHandleDefs, HandleDecl) == RuntimeReflectHandleDefs.end())
        {
            RuntimeReflectHandleDefs.push_back(HandleDecl);
        }
    }

    bool TypeTable::isRuntimeReflectHandle(TypeId Type) const noexcept
    {
        INK_RETURN_IF(RuntimeReflectHandleDefs.empty() || !contains(Type), false);
        const SemType& Entry = Types[Type.Index];
        INK_RETURN_IF(Entry.Kind != SemTypeKind::Nominal || !Entry.NominalDef.valid(), false);
        return std::ranges::find(RuntimeReflectHandleDefs, Entry.NominalDef) != RuntimeReflectHandleDefs.end();
    }

    void TypeTable::updateNominalFlags(TypeId NominalType, TypeFlags Flags) noexcept
    {
        INK_CHECK(contains(NominalType));
        SemType& Entry = Types[NominalType.Index];
        INK_CHECK(Entry.Kind == SemTypeKind::Nominal || Entry.Kind == SemTypeKind::NominalInstance);
        const TypeFlags Preserved = Entry.Flags & PreservedNominalFlags;
        const TypeFlags NextFlags = (Flags & ~PreservedNominalFlags) | Preserved;
        INK_RETURN_IF(Entry.Flags == NextFlags);
        Entry.Flags = NextFlags;
        propagateFlagsFrom(NominalType);
        ++FlagGeneration;
    }

    void TypeTable::setFfiSafeFlag(TypeId Type, bool IsFfiSafe) noexcept
    {
        INK_CHECK(contains(Type));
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
            for (TypeId Dependent : directDependentTypes(Current))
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

    std::span<const TypeId> TypeTable::directDependentTypes(TypeId Type) const noexcept
    {
        const auto Found = DependentCompoundTypes.find(Type);
        return Found == DependentCompoundTypes.end() ? std::span<const TypeId>{} : std::span<const TypeId>(Found->second);
    }

    std::vector<TypeId> TypeTable::collectDependentTypes(TypeId RootType) const
    {
        std::vector<TypeId> Result;
        INK_RETURN_IF(!contains(RootType), Result);
        std::unordered_set<TypeId> Visited;
        std::queue<TypeId> Worklist;
        Visited.insert(RootType);
        Worklist.push(RootType);
        while (!Worklist.empty())
        {
            const TypeId Current = Worklist.front();
            Worklist.pop();
            Result.push_back(Current);
            for (TypeId Dependent : directDependentTypes(Current))
            {
                if (Visited.insert(Dependent).second)
                {
                    Worklist.push(Dependent);
                }
            }
        }
        return Result;
    }

    bool TypeTable::contains(TypeId Id) const noexcept
    {
        return Id.valid() && Id.Index < Types.size();
    }

    const SemType& TypeTable::get(TypeId Id) const noexcept
    {
        INK_CHECK(contains(Id));
        return Types[Id.Index];
    }

    std::uint32_t TypeTable::typeCount() const noexcept
    {
        return static_cast<std::uint32_t>(Types.size());
    }

    bool TypeTable::requiresTargetLayout(TypeId Type) const noexcept
    {
        INK_RETURN_IF(!contains(Type), false);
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
