#ifndef INK_CORE_SUPPORT_EXPECTED_H
#define INK_CORE_SUPPORT_EXPECTED_H

#include "ink/core/support/macro_utils.h"

#include <expected>
#include <utility>

// Construct the error only when the condition holds, in every build mode.
#define INK_RETURN_UNEXPECTED_IF(Condition, ...)   \
    do                                             \
    {                                              \
        if (static_cast<bool>(Condition))          \
        {                                          \
            return ::std::unexpected(__VA_ARGS__); \
        }                                          \
    } while (false)

#define INK_DETAIL_TRY(Temp, ...) \
    auto&& Temp = (__VA_ARGS__);  \
    INK_RETURN_UNEXPECTED_IF(!Temp.has_value(), ::std::forward<decltype(Temp)>(Temp).error())

#define INK_DETAIL_TRY_ASSIGN(Temp, Declaration, ...) \
    INK_DETAIL_TRY(Temp, __VA_ARGS__);                \
    Declaration = *::std::forward<decltype(Temp)>(Temp)

// Evaluates a std::expected expression once and returns std::unexpected on failure.
#define INK_TRY(...)                                                       \
    do                                                                     \
    {                                                                      \
        INK_DETAIL_TRY(INK_DETAIL_UNIQUE_NAME(InkTryResult), __VA_ARGS__); \
    } while (false)

// Evaluates a std::expected expression once, returning std::unexpected on failure or assigning its value.
// Expands to multiple statements so a new declaration remains in scope. Use braces and one invocation per line.
#define INK_TRY_ASSIGN(Declaration, ...) INK_DETAIL_TRY_ASSIGN(INK_DETAIL_UNIQUE_NAME(InkTryResult), Declaration, __VA_ARGS__)

#endif
