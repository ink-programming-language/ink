#ifndef INK_TESTCASE_EXPECTED_ASSERTIONS_H
#define INK_TESTCASE_EXPECTED_ASSERTIONS_H

#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/support/macro_utils.h"

#include <gtest/gtest.h>

#include <string>
#include <utility>

namespace ink::test::detail
{
    inline std::string describeError(const core::Diagnostic& Error)
    {
        return std::string(Error.code()) + " " + core::formatDiagnosticMessage(Error).Message;
    }

    template <typename ErrorType>
    std::string describeError(const ErrorType& Error)
    {
        if constexpr (requires { std::string(Error.Message); })
        {
            if (auto Text = std::string(Error.Message); !Text.empty())
            {
                return Text;
            }
        }
        return ::testing::PrintToString(Error);
    }
} // namespace ink::test::detail

#define INK_DETAIL_ASSERT_OK_AND_ASSIGN(Temp, Declaration, ...)                                        \
    auto&& Temp = (__VA_ARGS__);                                                                       \
    if (!Temp.has_value())                                                                             \
    {                                                                                                  \
        FAIL() << #__VA_ARGS__ << " failed with " << ::ink::test::detail::describeError(Temp.error()); \
    }                                                                                                  \
    Declaration = *::std::forward<decltype(Temp)>(Temp)

// Fatal assertions return from the current void test or helper. Use braces and one invocation per line.
#define INK_ASSERT_OK_AND_ASSIGN(Declaration, ...) INK_DETAIL_ASSERT_OK_AND_ASSIGN(INK_DETAIL_UNIQUE_NAME(InkAssertResult), Declaration, __VA_ARGS__)

#endif
