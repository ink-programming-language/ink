#ifndef INK_CORE_SOURCE_TEXT_EDIT_H
#define INK_CORE_SOURCE_TEXT_EDIT_H

#include "ink/core/source/source_range.h"

#include <string>

namespace ink::core
{
    struct TextEdit
    {
            SourceRange Span;
            std::string Replacement;

            bool operator==(const TextEdit& Other) const noexcept = default;
    };
} // namespace ink::core

#endif
