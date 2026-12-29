#ifndef INK_HIR_TARGET_ABI_H
#define INK_HIR_TARGET_ABI_H

#include "ink/hir/layout.h"
#include "ink/hir/types.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace ink::hir
{
    enum class LoweredParamRole : std::uint8_t
    {
        SretPointer,
        ClosureEnvPtr,
        DirectScalarOrPtr,
        InRegPadding,
        IndirectByValPtr,
        IndirectCallerCopyPtr,
        IndirectOwnedParamPtr,
        IndirectTransferParamPtr,
        DirectAggregate,
        DirectInRegHvaAggregate,
        ExpandedStackAggregate,
    };

    enum class LoweredReturnRole : std::uint8_t
    {
        Void,
        DirectScalarOrPtr,
        DirectAggregate,
        IndirectSret,
    };

    struct ScalarExtension
    {
            bool SignExt = false;
            bool ZeroExt = false;
    };

    ScalarExtension scalarExtension(const target::TargetContext& Target, AbiKind Abi, SemTypeKind Kind, std::uint32_t Width) noexcept;

    struct PhysicalByteRange
    {
            std::uint64_t ObjectOffset = 0;
            std::uint64_t ComponentOffset = 0;
            std::uint64_t ByteCount = 0;

            constexpr bool operator==(const PhysicalByteRange& Other) const noexcept = default;
    };

    struct PhysicalType
    {
            enum class Kind : std::uint8_t
            {
                Void,
                Integer,
                Float,
                Pointer,
                Vector,
                Array,
                Aggregate,
                Storage,
            };

            Kind Form = Kind::Void;
            std::uint32_t BitWidth = 0;
            std::uint64_t ElementCount = 0;
            bool IsPacked = false;
            TypeId StorageType;
            std::vector<PhysicalType> Elements;
            std::vector<PhysicalByteRange> ObjectBytes;
    };

    struct PhysicalParam
    {
            PhysicalType Type;
            LoweredParamRole Role = LoweredParamRole::DirectScalarOrPtr;
            TypeId StorageType;
            std::uint64_t ExplicitAlign = 0;
            bool SignExt = false;
            bool ZeroExt = false;
            bool InReg = false;
    };

    struct PhysicalArgMapping
    {
            std::uint32_t FirstPhysicalArgIndex = 0;
            std::uint32_t PhysicalArgCount = 1;
    };

    struct PhysicalFuncAbi
    {
            AbiKind CallingConv = AbiKind::Ink;
            bool IsCVariadic = false;
            LoweredReturnRole ReturnRole = LoweredReturnRole::Void;
            PhysicalType ReturnType;
            ScalarExtension ReturnAttrs;
            std::uint64_t Win32ParamStackBytes = 0;
            std::vector<PhysicalParam> Params;
            std::optional<PhysicalArgMapping> ReceiverMapping;
            std::vector<PhysicalArgMapping> ParamMappings;
    };

    struct PhysicalCallAbi
    {
            PhysicalFuncAbi Fixed;
            std::vector<PhysicalParam> VariadicParams;
            std::vector<PhysicalArgMapping> VariadicMappings;
    };

    // A missing parameter index denotes the return value.
    struct UnmappedUnionTail
    {
            TypeId Type;
            std::optional<std::size_t> ParameterIndex;
    };

    class TargetAbiClassifier final
    {
        public:
            TargetAbiClassifier(const TypeTable& Types, const LayoutTable& Layouts);

            std::optional<PhysicalFuncAbi> classifyFunctionSignature(const SemFuncSig& Sig, bool HasClosureEnvParam) const;
            std::optional<UnmappedUnionTail> findUnmappedUnionTail(const SemFuncSig& Sig) const;
            std::optional<PhysicalFuncAbi> classifyInterfaceSlotSignature(const SemFuncSig& StaticMethodSig) const;
            std::optional<PhysicalCallAbi> classifyCallSignature(const SemFuncSig& Sig, bool HasClosureEnvParam, std::span<const TypeId> PromotedVariadicTypes) const;

        private:
            struct ArgumentState;
            struct AggregateClassification;
            struct ExternalAggregateHelper;

            friend std::optional<bool> usesIndirectSretReturn(const TypeTable&, const LayoutTable&, const SemFuncSig&) noexcept;

            AggregateClassification classifyInkAggregate(const TypeLayout& Layout) const;
            AggregateClassification classifyExternalAggregate(const SemFuncSig& Sig, const TypeLayout& Layout, ArgumentState* State, bool IsVariadicTail) const;
            std::optional<PhysicalArgMapping> appendParam(const SemFuncSig& Sig, TypeId Type, ArgumentState& State, std::vector<PhysicalParam>& Params, std::uint32_t IndexBase, bool IsVariadicTail) const;
            std::optional<PhysicalFuncAbi> classifyFixed(const SemFuncSig& Sig, bool HasClosureEnvParam, ArgumentState& State) const;
            std::optional<PhysicalParam> classifyScalarParam(const SemType& Entry, AbiKind Abi, bool IsVariadicTail, ArgumentState& State) const;
            bool classifyReturn(const SemFuncSig& Sig, PhysicalFuncAbi& Out, ArgumentState& State) const;

            const TypeTable& Types;
            const LayoutTable& Layouts;
    };
} // namespace ink::hir

#endif
