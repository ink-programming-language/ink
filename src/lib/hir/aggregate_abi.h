#ifndef INK_LIB_HIR_AGGREGATE_ABI_H
#define INK_LIB_HIR_AGGREGATE_ABI_H

#include "ink/hir/target_abi.h"

namespace ink::hir
{
    inline const SemType& abiStorageType(const TypeTable& Types, TypeId Type, const TypeLayout* Layout) noexcept
    {
        return Types.get(Layout && Types.contains(Layout->EnumStorageType) ? Layout->EnumStorageType : Type);
    }

    // The fixed signature and promoted variadic arguments share one allocation state.
    struct TargetAbiClassifier::ArgumentState
    {
            static constexpr std::uint32_t SysVGpRegCount = 6U;
            static constexpr std::uint32_t SysVSseRegCount = 8U;
            static constexpr std::uint32_t RiscVGpRegCount = 8U;
            static constexpr std::uint32_t RiscVFpRegCount = 8U;
            static constexpr std::uint32_t VectorCallRegCount = 6U;
            static constexpr std::uint32_t X86FastCallRegCount = 2U;

            std::uint32_t RemainingFastCallRegs = 0U;
            std::uint32_t RemainingGP = SysVGpRegCount;
            std::uint32_t RemainingSSE = SysVSseRegCount;
            std::uint32_t RemainingRiscVFP = 0U;
            std::uint32_t RemainingVectorCallRegs = VectorCallRegCount;
            std::uint32_t PreassignedVectorScalars = 0U;
            UnmappedUnionTail UnsupportedTail;

            static ArgumentState forSignature(const target::TargetContext& Target, AbiKind Abi) noexcept
            {
                ArgumentState State;
                if (Target.arch() == target::TargetArch::X86 && (Abi == AbiKind::FastCall || (Abi == AbiKind::VectorCall && Target.os() == target::TargetOS::Windows)))
                {
                    State.RemainingFastCallRegs = X86FastCallRegCount;
                }
                if (Target.isRiscV() && Abi != AbiKind::Ink)
                {
                    State.RemainingGP = RiscVGpRegCount;
                    State.RemainingRiscVFP = Target.isRiscVHardFloatDoubleAbi() ? RiscVFpRegCount : 0U;
                }
                return State;
            }
    };

    struct TargetAbiClassifier::AggregateClassification
    {
            LoweredParamRole ParamRole = LoweredParamRole::IndirectCallerCopyPtr;
            std::vector<PhysicalType> Components;
            std::uint64_t StackAlign = 0U;
            bool InReg = false;
            bool AddPadding = false;
            bool HasUnmappedUnionTail = false;
            bool ReturnIsPacked = false;
    };
} // namespace ink::hir

#endif
