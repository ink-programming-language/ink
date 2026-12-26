#ifndef INK_CORE_SUPPORT_MACRO_UTILS_H
#define INK_CORE_SUPPORT_MACRO_UTILS_H

#define INK_DETAIL_CONCAT_IMPL(Left, Right) Left##Right
#define INK_DETAIL_CONCAT(Left, Right) INK_DETAIL_CONCAT_IMPL(Left, Right)

// Keep names stable across translation units. Expand a given prefix only once per line in the same scope.
#define INK_DETAIL_UNIQUE_NAME(Prefix) INK_DETAIL_CONCAT(Prefix, __LINE__)

// Evaluate the condition once and the return expression only on the taken path.
// Omit the expression in void functions. Parenthesize conditions with unprotected commas.
#define INK_RETURN_IF(Condition, ...)     \
    do                                    \
    {                                     \
        if (static_cast<bool>(Condition)) \
        {                                 \
            return __VA_ARGS__;           \
        }                                 \
    } while (false)

#endif
