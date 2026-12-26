#ifndef INK_CORE_SUPPORT_OPTIONAL_H
#define INK_CORE_SUPPORT_OPTIONAL_H

#include "ink/core/support/macro_utils.h"

#include <optional>
#include <utility>

namespace ink::core::detail
{
    // Accept only optional results so that an expected error cannot be silently discarded.
    template <typename T>
    constexpr bool hasOptionalValue(const std::optional<T>& Value) noexcept
    {
        return Value.has_value();
    }
} // namespace ink::core::detail

#define INK_DETAIL_TRY_OPTIONAL_ASSIGN(Temp, Declaration, ...) \
    auto&& Temp = (__VA_ARGS__);                               \
    if (!::ink::core::detail::hasOptionalValue(Temp))          \
    {                                                          \
        return ::std::nullopt;                                 \
    }                                                          \
    Declaration = *::std::forward<decltype(Temp)>(Temp)

// Evaluate once, return nullopt on absence, otherwise declare or assign the contained value.
// Like INK_TRY_ASSIGN this expands to multiple statements. Use braces and one invocation per line.
#define INK_TRY_OPTIONAL_ASSIGN(Declaration, ...) INK_DETAIL_TRY_OPTIONAL_ASSIGN(INK_DETAIL_UNIQUE_NAME(InkOptionalResult), Declaration, __VA_ARGS__)

#endif
