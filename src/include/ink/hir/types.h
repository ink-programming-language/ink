#ifndef INK_HIR_TYPES_H
#define INK_HIR_TYPES_H

#include "ink/core/name/name.h"
#include "ink/core/support/enum_codec.h"
#include "ink/core/support/index_id.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/syntax/syntax_kinds.h"
#include "ink/target/target_context.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <variant>
#include <vector>

namespace ink::hir
{
    class HirArena;

    using TypeId = core::IndexId<struct TypeIdTag>;

    enum class Qualifier : std::uint8_t
    {
        Mut = 0,
        Const = 1,
    };

    enum class Signedness : std::uint8_t
    {
        Unsigned = 0,
        Signed = 1,
    };

    struct DefId
    {
            static constexpr std::uint32_t InvalidIndex = std::numeric_limits<std::uint32_t>::max();
            std::uint32_t ModuleIndex = InvalidIndex;
            std::uint32_t LocalDefIndex = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return ModuleIndex != InvalidIndex && LocalDefIndex != InvalidIndex;
            }

            constexpr std::uint64_t packed() const noexcept
            {
                return (static_cast<std::uint64_t>(ModuleIndex) << std::numeric_limits<decltype(LocalDefIndex)>::digits) | LocalDefIndex;
            }

            constexpr bool operator==(const DefId& Other) const noexcept = default;
    };

    struct DefIdHash
    {
            std::size_t operator()(const DefId& Id) const noexcept
            {
                return std::hash<std::uint64_t>{}(Id.packed());
            }
    };

    using ConstValId = core::IndexId<struct ConstValIdTag>;

    enum class SemTypeKind : std::uint8_t
    {
        Void,
        Bool,
        Char,
        Int,
        UInt,
        ISize,
        USize,
        Float32,
        Float64,
        ComptimeInt,
        ComptimeFloat,
        UntypedNullptr,
        String,
        MetaType,
        CodeFragment,
        Pointer,
        Reference,
        Slice,
        Array,
        Tuple,
        Function,
        Nominal,
        NominalInstance,
        Closure,
        Error,
    };

    enum class AbiKind : std::uint8_t
    {
#define INK_ABI(Kind, Display, Key, Target) Kind,
#include "ink/hir/abi.def"
#undef INK_ABI
    };

    struct AbiDescriptor
    {
            AbiKind Kind;
            std::string_view DisplayName;
            std::string_view Key;
            target::CallingConvention Convention;
    };

    inline constexpr AbiDescriptor Abis[] = {
#define INK_ABI(Kind, Display, Key, Target) {AbiKind::Kind, Display, Key, target::CallingConvention::Target},
#include "ink/hir/abi.def"
#undef INK_ABI
    };

    constexpr const AbiDescriptor& describeAbi(AbiKind Abi) noexcept
    {
        const auto Index = static_cast<std::size_t>(Abi);
        return Index < std::size(Abis) ? Abis[Index] : Abis[0];
    }

    constexpr std::optional<AbiKind> parseAbi(std::string_view Name) noexcept
    {
        INK_RETURN_IF(Name.empty(), std::nullopt);
        return core::parseEnumFromTable(Abis, Name, &AbiDescriptor::Kind, &AbiDescriptor::Key);
    }

    constexpr target::CallingConvention toCallingConvention(AbiKind Abi) noexcept
    {
        return describeAbi(Abi).Convention;
    }

    enum class ForwardMode : std::uint8_t
    {
        MutRef = 0,
        ConstRef = 1,
        OwnedRvalue = 2,
    };

    enum class GenericArgKind : std::uint8_t
    {
        Type = 0,
        Value = 1,
        Pack = 2,
    };

    struct GenericValueArg
    {
            TypeId ValueType;
            ConstValId ValueArg;

            constexpr bool operator==(const GenericValueArg& Other) const noexcept = default;
    };

    struct GenericArg
    {
            std::variant<TypeId, GenericValueArg, std::span<const GenericArg>> Payload{TypeId{}};

            static constexpr GenericArg makeType(TypeId Type) noexcept
            {
                return GenericArg{Type};
            }

            static constexpr GenericArg makeValue(TypeId ValueType, ConstValId ValueArg) noexcept
            {
                return GenericArg{GenericValueArg{ValueType, ValueArg}};
            }

            static constexpr GenericArg makePack(std::span<const GenericArg> Elements) noexcept
            {
                return GenericArg{Elements};
            }

            constexpr GenericArgKind kind() const noexcept
            {
                return static_cast<GenericArgKind>(Payload.index());
            }

            constexpr bool isType() const noexcept
            {
                return std::holds_alternative<TypeId>(Payload);
            }

            constexpr bool isValue() const noexcept
            {
                return std::holds_alternative<GenericValueArg>(Payload);
            }

            constexpr bool isPack() const noexcept
            {
                return std::holds_alternative<std::span<const GenericArg>>(Payload);
            }

            constexpr TypeId typeArg() const noexcept
            {
                return isType() ? std::get<TypeId>(Payload) : TypeId{};
            }

            constexpr TypeId valueType() const noexcept
            {
                return isValue() ? std::get<GenericValueArg>(Payload).ValueType : TypeId{};
            }

            constexpr ConstValId valueArg() const noexcept
            {
                return isValue() ? std::get<GenericValueArg>(Payload).ValueArg : ConstValId{};
            }

            constexpr std::span<const GenericArg> packElements() const noexcept
            {
                return isPack() ? std::get<std::span<const GenericArg>>(Payload) : std::span<const GenericArg>{};
            }

            bool operator==(const GenericArg& Other) const noexcept;
            std::size_t hash() const noexcept;
    };

    static_assert(std::is_trivially_destructible_v<GenericArg>);

    struct MonomorphKey
    {
            const MonomorphKey* ParentInstance = nullptr;
            DefId TemplateDef;
            std::span<const GenericArg> CanonicalArgs;
            std::span<const ForwardMode> ForwardModes;

            bool operator==(const MonomorphKey& Other) const noexcept;
            std::size_t hash() const noexcept;
    };

    struct MonomorphKeyHash
    {
            std::size_t operator()(const MonomorphKey& Key) const noexcept
            {
                return Key.hash();
            }
    };

    struct ResolvedMethodRef
    {
            DefId MethodDef;
            const MonomorphKey* InstanceKey = nullptr;

            constexpr bool valid() const noexcept
            {
                return MethodDef.valid();
            }

            constexpr bool operator==(const ResolvedMethodRef& Other) const noexcept = default;
    };

    struct SemFuncParam
    {
            TypeId Type;

            constexpr bool operator==(const SemFuncParam& Other) const noexcept = default;
    };

    struct SemFuncSig
    {
            AbiKind Abi = AbiKind::Ink;
            core::FuncTypeSpelling Spelling = core::FuncTypeSpelling::Func;
            bool IsCVariadic = false;
            TypeId ReceiverType;
            std::span<const SemFuncParam> Params;
            TypeId ReturnType;
    };

    constexpr bool isSingleSlotFunction(const SemFuncSig& Sig) noexcept
    {
        return Sig.Spelling == core::FuncTypeSpelling::FuncPtr || Sig.Abi != AbiKind::Ink;
    }

    enum class TypeFlags : std::uint16_t
    {
        None = 0,
        IsComptimeOnly = 1U << 0,
        IsUnmanaged = 1U << 1,
        IsNonMovable = 1U << 2,
        HasTrivialDrop = 1U << 3,
        IsFfiSafe = 1U << 4,
        HasInteriorMutability = 1U << 5,
        IsOpaqueFfi = 1U << 6,
        IsPlainUnion = 1U << 7,
        IsInterface = 1U << 8,
        IsClass = 1U << 9,
    };

    constexpr TypeFlags operator|(TypeFlags Left, TypeFlags Right) noexcept
    {
        return static_cast<TypeFlags>(static_cast<std::uint16_t>(Left) | static_cast<std::uint16_t>(Right));
    }

    constexpr TypeFlags operator&(TypeFlags Left, TypeFlags Right) noexcept
    {
        return static_cast<TypeFlags>(static_cast<std::uint16_t>(Left) & static_cast<std::uint16_t>(Right));
    }

    constexpr TypeFlags operator~(TypeFlags Value) noexcept
    {
        return static_cast<TypeFlags>(~static_cast<std::uint16_t>(Value));
    }

    constexpr TypeFlags& operator|=(TypeFlags& Left, TypeFlags Right) noexcept
    {
        Left = Left | Right;
        return Left;
    }

    constexpr TypeFlags& operator&=(TypeFlags& Left, TypeFlags Right) noexcept
    {
        Left = Left & Right;
        return Left;
    }

    constexpr bool hasTypeFlag(TypeFlags Value, TypeFlags Flag) noexcept
    {
        return (static_cast<std::uint16_t>(Value) & static_cast<std::uint16_t>(Flag)) != 0U;
    }

    struct FieldMeta
    {
            DefId FieldDef;
            TypeId OwnerType;
            core::Name Name = core::NAME_None;
            TypeId FieldType;
            std::uint64_t ExplicitAlign = 0;
            bool IsConst = false;
            bool IsRef = false;
            bool IsMutableAttr = false;

            constexpr bool operator==(const FieldMeta& Other) const noexcept = default;
    };

    struct SemType
    {
            SemTypeKind Kind = SemTypeKind::Error;
            TypeFlags Flags = TypeFlags::None;
            std::uint16_t BitWidth = 0;
            bool IsConstQual = false;
            bool IsComptimeLambda = false;
            core::CodeSlotKind CodeKind = core::CodeSlotKind::Expr;
            TypeId ElementType;
            std::uint64_t ArrayCount = 0;
            std::span<const TypeId> TupleElements;
            const SemFuncSig* FuncSig = nullptr;
            DefId NominalDef;
            const MonomorphKey* InstanceKey = nullptr;
            std::span<const FieldMeta> ClosureCaptures;
    };

    constexpr bool isSignedIntegerType(const SemType& Type) noexcept
    {
        return Type.Kind == SemTypeKind::Int || Type.Kind == SemTypeKind::ISize;
    }

    constexpr bool isUnsignedIntegerType(const SemType& Type) noexcept
    {
        return Type.Kind == SemTypeKind::UInt || Type.Kind == SemTypeKind::USize;
    }

    constexpr bool isIntegerType(const SemType& Type) noexcept
    {
        return isSignedIntegerType(Type) || isUnsignedIntegerType(Type);
    }

    constexpr bool isFloatType(const SemType& Type) noexcept
    {
        return Type.Kind == SemTypeKind::Float32 || Type.Kind == SemTypeKind::Float64;
    }

    constexpr bool isNumericScalarType(const SemType& Type) noexcept
    {
        return isIntegerType(Type) || isFloatType(Type);
    }

    constexpr std::uint32_t integerBitWidth(const SemType& Type, const target::TargetContext& Target) noexcept
    {
        switch (Type.Kind)
        {
        case SemTypeKind::Int:
        case SemTypeKind::UInt:
            return Type.BitWidth;
        case SemTypeKind::ISize:
        case SemTypeKind::USize:
            return static_cast<std::uint32_t>(Target.pointerWidth());
        default:
            return 0U;
        }
    }

    // Every type table starts with this same sequence, followed by one type per code slot.
    enum class BuiltinType : std::uint32_t
    {
#define INK_BUILTIN_TYPE(Stem, ...) Stem,
#include "ink/hir/builtin_types.def"
#undef INK_BUILTIN_TYPE
    };

    struct BuiltinTypeDescriptor
    {
            SemTypeKind Kind;
            std::string_view Name;
            bool Visible;
            std::uint16_t FixedWidth;
    };

    // Pointer-sized types get their actual width from the request target at registration.
    inline constexpr BuiltinTypeDescriptor BuiltinTypes[] = {
#define INK_BUILTIN_TYPE(Stem, Tag, Text, Visible, Width, Flags) {SemTypeKind::Tag, Text, Visible, Width},
#include "ink/hir/builtin_types.def"
#undef INK_BUILTIN_TYPE
    };

    constexpr const BuiltinTypeDescriptor& describeBuiltin(BuiltinType Type) noexcept
    {
        const auto Index = static_cast<std::size_t>(Type);
        return Index < std::size(BuiltinTypes) ? BuiltinTypes[Index] : BuiltinTypes[static_cast<std::size_t>(BuiltinType::Error)];
    }

    inline constexpr std::uint32_t BoolStorageBits = target::BitsPerByte;
    inline constexpr std::uint32_t CharStorageBits = describeBuiltin(BuiltinType::Char).FixedWidth;

    constexpr std::optional<std::uint64_t> primitiveByteSize(const SemType& Type, const target::TargetContext& Target) noexcept
    {
        switch (Type.Kind)
        {
        case SemTypeKind::Bool:
            return target::bytesForBits(BoolStorageBits);
        case SemTypeKind::Char:
            return target::bytesForBits(CharStorageBits);
        case SemTypeKind::Int:
        case SemTypeKind::UInt:
        case SemTypeKind::Float32:
        case SemTypeKind::Float64:
            return static_cast<std::uint64_t>(Type.BitWidth) / target::BitsPerByte;
        case SemTypeKind::ISize:
        case SemTypeKind::USize:
        case SemTypeKind::Pointer:
        case SemTypeKind::Reference:
            return static_cast<std::uint64_t>(Target.pointerByteWidth());
        case SemTypeKind::Function:
            INK_RETURN_IF(Type.FuncSig != nullptr && isSingleSlotFunction(*Type.FuncSig), static_cast<std::uint64_t>(Target.functionPointerByteWidth()));
            return std::nullopt;
        default:
            return std::nullopt;
        }
    }

    enum class GeneratorKind : std::uint8_t
    {
        Sync,
        Async,
    };

    class TypeTable final
    {
        public:
            TypeTable(HirArena& Arena, const target::TargetContext& Target);
            TypeTable(HirArena&, const target::TargetContext&&) = delete;

            TypeTable(const TypeTable&) = delete;
            TypeTable& operator=(const TypeTable&) = delete;

            const target::TargetContext& target() const noexcept;

            static constexpr TypeId builtin(BuiltinType Type) noexcept
            {
                const auto Index = static_cast<std::uint32_t>(Type);
                return TypeId{Index < std::size(BuiltinTypes) ? Index : static_cast<std::uint32_t>(BuiltinType::Error)};
            }

            TypeId lookupBuiltin(std::string_view Name) const noexcept;
            static std::string_view builtinName(const SemType& Type) noexcept;

            static constexpr TypeId builtinError() noexcept
            {
                return builtin(BuiltinType::Error);
            }

            static constexpr TypeId builtinVoid() noexcept
            {
                return builtin(BuiltinType::Void);
            }

            static constexpr TypeId builtinBool() noexcept
            {
                return builtin(BuiltinType::Bool);
            }

            static constexpr TypeId builtinChar() noexcept
            {
                return builtin(BuiltinType::Char);
            }

            static constexpr TypeId builtinString() noexcept
            {
                return builtin(BuiltinType::String);
            }

            static constexpr TypeId builtinMetaType() noexcept
            {
                return builtin(BuiltinType::Meta);
            }

            static constexpr TypeId builtinComptimeInt() noexcept
            {
                return builtin(BuiltinType::ComptimeInt);
            }

            static constexpr TypeId builtinComptimeFloat() noexcept
            {
                return builtin(BuiltinType::ComptimeFloat);
            }

            static constexpr TypeId builtinUntypedNullptr() noexcept
            {
                return builtin(BuiltinType::UntypedNullptr);
            }

            TypeId builtinCodeFragment(core::CodeSlotKind Kind) const noexcept;
            TypeId builtinInt(std::uint16_t Bits, Signedness Sign) const noexcept;

            static constexpr TypeId builtinSizeInt(Signedness Sign) noexcept
            {
                return builtin(Sign == Signedness::Signed ? BuiltinType::ISize : BuiltinType::USize);
            }

            TypeId builtinFloat(std::uint16_t Bits) const noexcept;

            TypeId internPointer(TypeId Pointee, Qualifier Qual);
            TypeId internReference(TypeId Referent, Qualifier Qual);
            TypeId internSlice(TypeId Element, Qualifier Qual);
            TypeId internArray(TypeId Element, std::uint64_t Count);
            TypeId internTuple(std::span<const TypeId> Elements);
            TypeId internFunc(const SemFuncSig& Sig);
            TypeId internNominal(DefId Decl, TypeFlags InitialFlags);
            std::optional<TypeId> findNominal(DefId Decl, const MonomorphKey* Instance = nullptr) const noexcept;
            void bindTaskTemplate(DefId Decl);
            bool isTaskInstance(TypeId Type) const noexcept;
            void bindGeneratorTemplate(DefId Decl, GeneratorKind Kind);
            bool isGeneratorInstance(TypeId Type, GeneratorKind Kind) const noexcept;
            const MonomorphKey* internMonomorphKey(const MonomorphKey& RawKey);
            const std::unordered_map<MonomorphKey, const MonomorphKey*, MonomorphKeyHash>& allInternedMonomorphKeys() const noexcept;
            TypeId internNominalInstance(DefId NominalDef, const MonomorphKey& InstanceOrEnclosingKey, TypeFlags InitialFlags);
            TypeId internClosure(DefId ClosureDef, const MonomorphKey* EnclosingInstance, std::span<const FieldMeta> Captures, const SemFuncSig& CallSig, bool IsComptimeLambda);

            void bindBuiltinStringDef(DefId StringDecl) noexcept;
            void bindBuiltinSliceDefs(DefId SliceDecl, DefId MutSliceDecl) noexcept;
            void bindRuntimeReflectHandle(DefId HandleDecl);
            bool isRuntimeReflectHandle(TypeId Type) const noexcept;
            void updateNominalFlags(TypeId NominalType, TypeFlags Flags) noexcept;
            void setFfiSafeFlag(TypeId Type, bool IsFfiSafe) noexcept;
            std::uint64_t flagGeneration() const noexcept;
            // Borrowed adjacency. Do not retain across type table mutations.
            std::span<const TypeId> directDependentTypes(TypeId Type) const noexcept;
            std::vector<TypeId> collectDependentTypes(TypeId RootType) const;
            bool contains(TypeId Id) const noexcept;
            const SemType& get(TypeId Id) const noexcept;
            std::uint32_t typeCount() const noexcept;
            bool requiresTargetLayout(TypeId Type) const noexcept;

        private:
            friend struct TypeTableTestAccess;

            using StructuralHash = std::size_t (*)(const SemType&) noexcept;
            TypeTable(HirArena& Arena, const target::TargetContext& Target, StructuralHash HashStructure);

            std::span<const GenericArg> deepCopyGenericArgs(std::span<const GenericArg> Args);
            TypeId addTypeEntry(const SemType& Entry);
            TypeId internStructuralType(SemType Candidate);
            void registerDependencies(TypeId Dependent, const SemType& Entry);
            TypeFlags computeCompoundFlags(const SemType& Entry, TypeFlags PreserveMask) const noexcept;
            static std::size_t hashSemTypeStructure(const SemType& Entry) noexcept;
            bool equalsSemTypeStructure(const SemType& Left, const SemType& Right) const noexcept;
            void propagateFlagsFrom(TypeId RootType) noexcept;

            HirArena& Arena;
            const target::TargetContext& Target;
            DefId BuiltinSliceDef;
            DefId BuiltinMutSliceDef;
            DefId TaskTemplateDef;
            DefId GeneratorTemplateDef;
            DefId AsyncGeneratorTemplateDef;
            std::vector<DefId> RuntimeReflectHandleDefs;
            const StructuralHash HashStructure;
            std::deque<SemType> Types;
            std::unordered_map<std::size_t, std::vector<TypeId>> TypesByStructureHash;
            std::unordered_map<TypeId, std::vector<TypeId>> DependentCompoundTypes;
            std::unordered_map<MonomorphKey, const MonomorphKey*, MonomorphKeyHash> InternedMonomorphKeys;
            std::uint64_t FlagGeneration = 0U;
    };

    inline bool isInterfaceHandle(const TypeTable& Types, const SemType& Entry) noexcept
    {
        return (Entry.Kind == SemTypeKind::Pointer || Entry.Kind == SemTypeKind::Reference) && Entry.ElementType.valid() && Types.contains(Entry.ElementType) && hasTypeFlag(Types.get(Entry.ElementType).Flags, TypeFlags::IsInterface);
    }

    inline bool isMovableType(const SemType& Entry) noexcept
    {
        return Entry.Kind != SemTypeKind::Void && Entry.Kind != SemTypeKind::Reference && !hasTypeFlag(Entry.Flags, TypeFlags::IsInterface | TypeFlags::IsOpaqueFfi | TypeFlags::IsNonMovable);
    }
} // namespace ink::hir

#endif
