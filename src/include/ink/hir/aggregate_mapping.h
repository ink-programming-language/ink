#ifndef INK_HIR_AGGREGATE_MAPPING_H
#define INK_HIR_AGGREGATE_MAPPING_H

#include "ink/hir/target_abi.h"

namespace ink::hir
{
    // Verify the ordered components of one direct argument or return value
    // before exposing the byte ranges to backend loads and stores.
    bool verifyAggregateMapping(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type, AbiKind Abi, std::span<const PhysicalType> Components);
} // namespace ink::hir

#endif
