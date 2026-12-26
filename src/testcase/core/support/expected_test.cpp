#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <utility>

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

    // INK_RETURN_IF evaluates the guard once and constructs the move-only pair only on the second call.
    TEST(MacroUtilsTest, ReturnIfEvaluatesOnceAndReturnsLazily)
    {
        int Checks = 0;
        int Constructions = 0;
        const auto Run = [&]() -> std::pair<int, std::unique_ptr<int>>
        {
            INK_RETURN_IF(++Checks == 2, std::pair{Checks, std::make_unique<int>(++Constructions)});
            return {};
        };

        EXPECT_EQ(Run().first, 0);
        EXPECT_EQ(Checks, 1);
        EXPECT_EQ(Constructions, 0);
        const auto Result = Run();
        EXPECT_EQ(Checks, 2);
        EXPECT_EQ(Result.first, 2);
        ASSERT_NE(Result.second, nullptr);
        EXPECT_EQ(*Result.second, 1);
        EXPECT_EQ(Constructions, 1);
    }

    // An omitted return expression exits a void function even when the guard appears inside a loop.
    TEST(MacroUtilsTest, ReturnIfExitsVoidFunction)
    {
        int Visited = 0;
        bool Completed = false;
        const auto Visit = [&](int Stop)
        {
            for (int Index = 0; Index < 3; ++Index)
            {
                INK_RETURN_IF(Index == Stop);
                ++Visited;
            }
            Completed = true;
        };
        Visit(1);
        EXPECT_EQ(Visited, 1);
        EXPECT_FALSE(Completed);
        Visited = 0;
        Visit(-1);
        EXPECT_EQ(Visited, 3);
        EXPECT_TRUE(Completed);
    }

    // Returning an error evaluates the guard once and builds the move-only error only on the failing path.
    TEST(ExpectedSupportTest, ReturnUnexpectedIfIsLazy)
    {
        int Checks = 0;
        int Errors = 0;
        const auto Run = [&](int Limit) -> std::expected<void, MoveOnlyError>
        {
            INK_RETURN_UNEXPECTED_IF(++Checks > Limit, MoveOnlyError{std::make_unique<int>(++Errors)});
            return {};
        };

        EXPECT_TRUE(Run(1).has_value());
        EXPECT_EQ(Checks, 1);
        EXPECT_EQ(Errors, 0);
        const auto Result = Run(1);
        ASSERT_FALSE(Result.has_value());
        ASSERT_NE(Result.error().Code, nullptr);
        EXPECT_EQ(*Result.error().Code, 1);
        EXPECT_EQ(Checks, 2);
        EXPECT_EQ(Errors, 1);
    }

    // Reference declarations alias the original values, and a failing const lvalue leaves the destination untouched.
    TEST(ExpectedSupportTest, TryAssignPreservesLvaluesAndSkipsAssignmentOnFailure)
    {
        std::expected<int, int> Input = 5;
        const std::expected<int, int>& ReadOnly = Input;
        const std::expected<int, int> Missing = std::unexpected(17);
        int Destination = 12;
        const auto Run = [&]() -> std::expected<void, int>
        {
            INK_TRY_ASSIGN(auto& Value, Input);
            INK_TRY_ASSIGN(const auto& Alias, ReadOnly);
            ++Value;
            EXPECT_EQ(&Alias, &Value);
            INK_TRY_ASSIGN(Destination, Missing);
            return {};
        };

        const auto Result = Run();
        ASSERT_FALSE(Result.has_value());
        EXPECT_EQ(Result.error(), 17);
        EXPECT_EQ(*Input, 6);
        EXPECT_EQ(Destination, 12);
    }

    // A present false or zero is propagated as a value, and only a missing optional stops constexpr evaluation.
    TEST(OptionalSupportTest, TryOptionalAssignDistinguishesAbsenceFromFalse)
    {
        constexpr auto Read = [](const std::optional<bool>& Input) -> std::optional<int>
        {
            INK_TRY_OPTIONAL_ASSIGN(const auto& Flag, Input);
            INK_TRY_OPTIONAL_ASSIGN(const auto Pair, std::optional<std::pair<int, int>>{{0, 1}});
            return Flag ? Pair.second : Pair.first;
        };
        static_assert(Read(false) == 0);
        static_assert(Read(true) == 1);
        static_assert(!Read(std::nullopt).has_value());
        EXPECT_EQ(Read(false), 0);
    }

    // An rvalue optional transfers ownership exactly once, and a later empty result preserves the existing target.
    TEST(OptionalSupportTest, TryOptionalAssignMovesOnlyOnSuccess)
    {
        int Evaluations = 0;
        std::unique_ptr<int> Destination;
        const auto Next = [&]() -> std::optional<std::unique_ptr<int>>
        {
            if (++Evaluations == 1)
            {
                return std::make_unique<int>(7);
            }
            return std::nullopt;
        };
        const auto Run = [&]() -> std::optional<int>
        {
            INK_TRY_OPTIONAL_ASSIGN(Destination, Next());
            return *Destination;
        };

        EXPECT_EQ(Run(), 7);
        EXPECT_EQ(Evaluations, 1);
        EXPECT_EQ(Run(), std::nullopt);
        EXPECT_EQ(Evaluations, 2);
        ASSERT_NE(Destination, nullptr);
        EXPECT_EQ(*Destination, 7);
    }
} // namespace ink::core
