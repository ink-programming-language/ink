#ifndef INK_CORE_SUPPORT_EXPECTED_H
#define INK_CORE_SUPPORT_EXPECTED_H

#include <expected>
#include <utility>

#define INK_DETAIL_EXPECTED_CONCAT_IMPL(Left, Right) Left##Right
#define INK_DETAIL_EXPECTED_CONCAT(Left, Right) INK_DETAIL_EXPECTED_CONCAT_IMPL(Left, Right)
#define INK_DETAIL_EXPECTED_UNIQUE_NAME(Prefix) INK_DETAIL_EXPECTED_CONCAT(Prefix, __LINE__)

#define INK_DETAIL_TRY(Temp, ...)                                                   \
    do                                                                              \
    {                                                                               \
        auto&& Temp = (__VA_ARGS__);                                                \
        if (!Temp.has_value())                                                      \
        {                                                                           \
            return ::std::unexpected(::std::forward<decltype(Temp)>(Temp).error()); \
        }                                                                           \
    } while (false)

#define INK_DETAIL_TRY_ASSIGN(Temp, Declaration, ...)                           \
    auto&& Temp = (__VA_ARGS__);                                                \
    if (!Temp.has_value())                                                      \
    {                                                                           \
        return ::std::unexpected(::std::forward<decltype(Temp)>(Temp).error()); \
    }                                                                           \
    Declaration = *::std::forward<decltype(Temp)>(Temp)

// Evaluates a std::expected expression once and returns std::unexpected on failure.
#define INK_TRY(...) INK_DETAIL_TRY(INK_DETAIL_EXPECTED_UNIQUE_NAME(InkTryResult), __VA_ARGS__)

// Evaluates a std::expected expression once, returning std::unexpected on failure or assigning its value.
#define INK_TRY_ASSIGN(Declaration, ...) INK_DETAIL_TRY_ASSIGN(INK_DETAIL_EXPECTED_UNIQUE_NAME(InkTryResult), Declaration, __VA_ARGS__)

#endif
