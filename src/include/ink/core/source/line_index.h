#ifndef INK_CORE_SOURCE_LINE_INDEX_H
#define INK_CORE_SOURCE_LINE_INDEX_H

#include <cstddef>
#include <string_view>
#include <vector>

namespace ink::core
{
    // Includes byte zero. A CRLF pair is one line break, as are standalone CR and LF.
    std::vector<std::size_t> computeLineStarts(std::string_view Text);
} // namespace ink::core

#endif
