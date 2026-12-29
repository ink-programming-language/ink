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
            std::uint32_t RemainingFastCallRegs = 0U;
            std::uint32_t RemainingGP = 6U;
            std::uint32_t RemainingSSE = 8U;
            std::uint32_t RemainingRiscVFP = 0U;
            std::uint32_t RemainingVectorCallRegs = 6U;
            std::uint32_t PreassignedVectorScalars = 0U;
            UnmappedUnionTail UnsupportedTail;
    };

    struct TargetAbiClassifier::AggregateClassification
    {
            LoweredParamRole ParamRole = LoweredParamRole::IndirectCallerCopyPtr;
            std::vector<PhysicalType> Components;
            std::uint64_t StackAlign = 0U;
            bool InReg = false;
            bool AddPadding = false;
            bool HasUnmappedUnionTail = false;
    };
} // namespace ink::hir

#endif
