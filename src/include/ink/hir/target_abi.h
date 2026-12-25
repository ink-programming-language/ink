#ifndef INK_HIR_TARGET_ABI_H
#define INK_HIR_TARGET_ABI_H

#include "ink/hir/layout.h"
#include "ink/hir/types.h"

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

    struct LoweredReturnAttr
    {
            bool SignExt = false;
            bool ZeroExt = false;
    };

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
            LoweredReturnAttr ReturnAttrs;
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

    class TargetAbiClassifier final
    {
        public:
            TargetAbiClassifier(const TypeTable& Types, const LayoutTable& Layouts);

            std::optional<PhysicalFuncAbi> classifyFunctionSignature(const SemFuncSig& Sig, bool HasClosureEnvParam) const;
            std::optional<PhysicalFuncAbi> classifyInterfaceSlotSignature(const SemFuncSig& StaticMethodSig) const;
            std::optional<PhysicalCallAbi> classifyCallSignature(const SemFuncSig& Sig, bool HasClosureEnvParam, std::span<const TypeId> PromotedVariadicTypes) const;

        private:
            struct ArgumentState;
            struct InkAggregateClassification;

            friend bool usesIndirectSretReturn(const target::TargetContext&, const TypeTable&, const LayoutTable&, const SemFuncSig&) noexcept;

            InkAggregateClassification classifyInkAggregate(TypeId Type, bool IsReturn) const;
            std::optional<PhysicalFuncAbi> classifyFixed(const SemFuncSig& Sig, bool HasClosureEnvParam, ArgumentState& State) const;
            PhysicalParam classifyScalarParam(TypeId Type, AbiKind Abi, bool IsVariadicTail, ArgumentState& State) const;
            void classifyReturn(const SemFuncSig& Sig, PhysicalFuncAbi& Out, ArgumentState& State) const;

            const TypeTable& Types;
            const LayoutTable& Layouts;
    };
} // namespace ink::hir

#endif
