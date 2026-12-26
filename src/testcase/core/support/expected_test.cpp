#include "ink/core/support/expected.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>

namespace ink::core
{
    namespace
    {
        struct MoveOnlyError
        {
                std::unique_ptr<int> Code;
        };

        template <typename First, typename Second>
        std::expected<First, Second> makeExpected(First Value)
        {
            return Value;
        }

        constexpr std::expected<int, int> addChecked(std::expected<int, int> Left, std::expected<int, int> Right)
        {
            INK_TRY_ASSIGN(const int A, Left);
            INK_TRY_ASSIGN(const int B, Right);
            return A + B;
        }
    } // namespace

    // Verify INK_TRY evaluates its operand once and propagates both void and non-void failures without executing subsequent statements.
    TEST(ExpectedSupportTest, InkTryEvaluatesOnceAndPropagatesErrors)
    {
        int Evaluations = 0;
        const auto FailVoid = [&]() -> std::expected<void, std::string>
        {
            ++Evaluations;
            return std::unexpected(std::string("boom"));
        };
        const auto SucceedInt = [&]() -> std::expected<int, std::string>
        {
            ++Evaluations;
            return 7;
        };

        bool ReachedAfterFailure = false;
        const auto RunFailure = [&]() -> std::expected<int, std::string>
        {
            INK_TRY(SucceedInt());
            INK_TRY(FailVoid());
            ReachedAfterFailure = true;
            return 1;
        };

        const auto Result = RunFailure();
        ASSERT_FALSE(Result.has_value());
        EXPECT_EQ(Result.error(), "boom");
        EXPECT_EQ(Evaluations, 2);
        EXPECT_FALSE(ReachedAfterFailure);
    }

    // Verify INK_TRY_ASSIGN supports new declarations, existing target assignments, move-only values and errors, and template expressions with commas.
    TEST(ExpectedSupportTest, InkTryAssignSupportsMoveOnlyAndExistingTargets)
    {
        int Evaluations = 0;
        const auto MakePtr = [&](bool Succeed) -> std::expected<std::unique_ptr<int>, MoveOnlyError>
        {
            ++Evaluations;
            if (!Succeed)
            {
                return std::unexpected(MoveOnlyError{std::make_unique<int>(99)});
            }
            return std::make_unique<int>(42);
        };

        const auto RunSuccess = [&]() -> std::expected<int, MoveOnlyError>
        {
            INK_TRY_ASSIGN(auto ValuePtr, MakePtr(true));
            int Second = 0;
            INK_TRY_ASSIGN(Second, makeExpected<int, MoveOnlyError>(8));
            return *ValuePtr + Second;
        };

        const auto Ok = RunSuccess();
        ASSERT_TRUE(Ok.has_value());
        EXPECT_EQ(*Ok, 50);
        EXPECT_EQ(Evaluations, 1);

        const auto RunFailure = [&]() -> std::expected<int, MoveOnlyError>
        {
            INK_TRY_ASSIGN(auto ValuePtr, MakePtr(false));
            return *ValuePtr;
        };

        const auto Failed = RunFailure();
        ASSERT_FALSE(Failed.has_value());
        ASSERT_NE(Failed.error().Code, nullptr);
        EXPECT_EQ(*Failed.error().Code, 99);
        EXPECT_EQ(Evaluations, 2);
    }

    // Verify INK_TRY_ASSIGN works in constexpr functions for both success and error paths.
    TEST(ExpectedSupportTest, InkTryAssignWorksInConstexpr)
    {
        constexpr auto Sum = addChecked(10, 32);
        static_assert(Sum.has_value() && *Sum == 42);
        constexpr auto Err = addChecked(std::unexpected(-5), 32);
        static_assert(!Err.has_value() && Err.error() == -5);
        EXPECT_EQ(*Sum, 42);
        EXPECT_EQ(Err.error(), -5);
    }
} // namespace ink::core
