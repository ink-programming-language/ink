#ifndef INK_HIR_TYPES_H
#define INK_HIR_TYPES_H

#include "ink/core/support/index_id.h"
#include "ink/core/name/name.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/target/target_context.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::hir
{
    class HirArena;
    class LayoutTable;

    using TypeId = core::IndexId<struct TypeIdTag>;

    struct DefId
    {
            static constexpr std::uint32_t InvalidIndex = 0xFFFF'FFFFU;
            std::uint32_t ModuleIndex = InvalidIndex;
            std::uint32_t LocalDefIndex = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return ModuleIndex != InvalidIndex && LocalDefIndex != InvalidIndex;
            }

            constexpr std::uint64_t packed() const noexcept
            {
                return (static_cast<std::uint64_t>(ModuleIndex) << 32U) | LocalDefIndex;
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
        for (const auto& Entry : Abis)
        {
            if (!Entry.Key.empty() && Entry.Key == Name)
            {
                return Entry.Kind;
            }
        }
        return std::nullopt;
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

    struct GenericArg
    {
            bool IsPack = false;
            bool IsValue = false;
            TypeId TypeArg;
            TypeId ValueType;
            ConstValId ValueArg;
            std::span<const GenericArg> PackElements;

            bool operator==(const GenericArg& Other) const noexcept;
            std::size_t hash() const noexcept;
    };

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
            frontend::ast::FuncTypeSpelling Spelling = frontend::ast::FuncTypeSpelling::Func;
            bool IsCVariadic = false;
            TypeId ReceiverType;
            std::span<const SemFuncParam> Params;
            TypeId ReturnType;
    };

    constexpr bool isSingleSlotFunction(const SemFuncSig& Sig) noexcept
    {
        return Sig.Spelling == frontend::ast::FuncTypeSpelling::FuncPtr || Sig.Abi != AbiKind::Ink;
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
            frontend::ast::CodeSlotKind CodeKind = frontend::ast::CodeSlotKind::Expr;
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

    class TypeTable final
    {
        public:
            TypeTable(HirArena& Arena, const target::TargetContext& Target);
            TypeTable(HirArena&, const target::TargetContext&&) = delete;

            TypeTable(const TypeTable&) = delete;
            TypeTable& operator=(const TypeTable&) = delete;

            const target::TargetContext& target() const noexcept;

            TypeId lookupBuiltin(std::string_view Name) const noexcept;
            static std::string_view builtinName(const SemType& Type) noexcept;
            TypeId builtinError() const noexcept;
            TypeId builtinVoid() const noexcept;
            TypeId builtinBool() const noexcept;
            TypeId builtinChar() const noexcept;
            TypeId builtinString() const noexcept;
            TypeId builtinMetaType() const noexcept;
            TypeId builtinComptimeInt() const noexcept;
            TypeId builtinComptimeFloat() const noexcept;
            TypeId builtinUntypedNullptr() const noexcept;
            TypeId builtinCodeFragment(frontend::ast::CodeSlotKind Kind) const noexcept;
            TypeId builtinInt(std::uint16_t Bits, bool IsSigned) const noexcept;
            TypeId builtinSizeInt(bool IsSigned) const noexcept;
            TypeId builtinFloat(std::uint16_t Bits) const noexcept;

            TypeId internPointer(TypeId Pointee, bool IsConst);
            TypeId internReference(TypeId Referent, bool IsConst);
            TypeId internSlice(TypeId Element, bool IsMut);
            TypeId internArray(TypeId Element, std::uint64_t Count);
            TypeId internTuple(std::span<const TypeId> Elements);
            TypeId internFunc(const SemFuncSig& Sig);
            TypeId internNominal(DefId Decl, TypeFlags InitialFlags);
            void bindTaskTemplate(DefId Decl);
            bool isTaskInstance(TypeId Type) const noexcept;
            void bindGeneratorTemplate(DefId Decl, bool IsAsync);
            bool isGeneratorInstance(TypeId Type, bool IsAsync) const noexcept;
            TypeId internNominalInstance(DefId NominalDef, const MonomorphKey& InstanceOrEnclosingKey, TypeFlags InitialFlags);
            TypeId internClosure(DefId ClosureDef, const MonomorphKey* EnclosingInstance, std::span<const FieldMeta> Captures, const SemFuncSig& CallSig, bool IsComptimeLambda);

            void bindBuiltinStringDef(DefId StringDecl) noexcept;
            void bindBuiltinSliceDefs(DefId SliceDecl, DefId MutSliceDecl) noexcept;
            void updateNominalFlags(TypeId NominalType, TypeFlags Flags) noexcept;
            void setFfiSafeFlag(TypeId Type, bool IsFfiSafe) noexcept;
            const SemType& get(TypeId Id) const noexcept;
            std::uint32_t typeCount() const noexcept;
            bool requiresTargetLayout(TypeId Type) const noexcept;
            void cacheTypeKey(TypeId Id, std::vector<std::uint8_t> KeyBytes, std::uint64_t Hash64);
            std::span<const std::uint8_t> findCachedTypeKey(TypeId Id) const noexcept;
            std::uint64_t findCachedTypeKeyHash64(TypeId Id) const noexcept;

        private:
            friend class LayoutTable;
            friend struct TypeTableTestAccess;

            using StructuralHash = std::size_t (*)(const SemType&) noexcept;
            TypeTable(HirArena& Arena, const target::TargetContext& Target, StructuralHash HashStructure);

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
            const StructuralHash HashStructure;
#define INK_BUILTIN_TYPE(Stem, Kind, Name, Visible, Width, Flags) TypeId Stem##TypeId;
#include "ink/hir/builtin_types.def"
#undef INK_BUILTIN_TYPE
            std::array<TypeId, frontend::ast::CodeSlotKindCount> CodeFragmentTypeIds{};
            std::deque<SemType> Types;
            std::unordered_map<std::size_t, std::vector<TypeId>> TypesByStructureHash;
            std::unordered_map<std::uint32_t, std::vector<TypeId>> DependentCompoundTypes;
            std::deque<std::vector<std::uint8_t>> CachedTypeKeys;
            std::deque<std::uint64_t> CachedTypeKeyHashes;
    };
} // namespace ink::hir

#endif
