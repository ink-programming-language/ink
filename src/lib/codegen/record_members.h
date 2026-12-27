#ifndef INK_CODEGEN_RECORD_MEMBERS_H
#define INK_CODEGEN_RECORD_MEMBERS_H

#include "ink/hir/layout.h"

#include <cstddef>
#include <cstdint>

namespace ink::codegen
{
    // LLVM records are packed. Insert only the gaps in the target layout,
    // keeping the semantic field index independent of the physical member index.
    template <typename Container, typename FieldFn, typename PaddingFn>
    bool appendRecordMembers(const hir::TypeLayout& Layout, Container& Members, FieldFn FieldValue, PaddingFn PaddingValue)
    {
        std::uint64_t End = 0U;
        for (std::size_t I = 0; I < Layout.Fields.size(); ++I)
        {
            const auto& Field = Layout.Fields[I];
            if (Field.ByteOffset < End || Field.ByteOffset > Layout.ByteSize || Field.ByteSize > Layout.ByteSize - Field.ByteOffset)
            {
                return false;
            }
            if (Field.ByteOffset > End)
            {
                Members.push_back(PaddingValue(Field.ByteOffset - End));
            }
            auto* Value = FieldValue(I, Field);
            if (!Value)
            {
                return false;
            }
            Members.push_back(Value);
            End = Field.ByteOffset + Field.ByteSize;
        }
        if (End < Layout.ByteSize)
        {
            Members.push_back(PaddingValue(Layout.ByteSize - End));
        }
        return true;
    }
} // namespace ink::codegen

#endif
