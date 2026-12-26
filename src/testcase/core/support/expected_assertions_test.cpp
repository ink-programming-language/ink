#include "../../diagnostic_coverage.h"
#include "../../expected_assertions.h"
#include "ink/core/diagnostic/diagnostic_builder.h"

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>

#include <expected>
#include <memory>
#include <string>

namespace ink::test
{
    namespace
    {
        std::expected<int, core::Diagnostic> invalidCondition()
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::PreprocessorInvalidCondition>({}, "missing operand"));
        }

        void assertFailedAssignment()
        {
            INK_ASSERT_OK_AND_ASSIGN(const int Value, invalidCondition());
            ADD_FAILURE() << "unexpectedly extracted " << Value;
        }
    } // namespace

    // Extract a move-only value once, borrow an lvalue without moving it, and assign an existing variable.
    TEST(ExpectedAssertionsTest, AssignsOnceAndPreservesValueCategory)
    {
        int Evaluations = 0;
        INK_ASSERT_OK_AND_ASSIGN(auto Ptr, std::expected<std::unique_ptr<int>, std::string>(std::make_unique<int>(++Evaluations)));
        ASSERT_NE(Ptr, nullptr);
        EXPECT_EQ(*Ptr, 1);
        EXPECT_EQ(Evaluations, 1);

        std::expected<std::unique_ptr<int>, std::string> Result(std::move(Ptr));
        INK_ASSERT_OK_AND_ASSIGN(const auto& Borrowed, Result);
        EXPECT_EQ(&Borrowed, &*Result);
        INK_ASSERT_OK_AND_ASSIGN(Ptr, std::move(Result));
        ASSERT_NE(Ptr, nullptr);
        EXPECT_EQ(*Ptr, 1);
    }

    // A failed extraction must stop the current function and show both the original expression and the formatted error.
    TEST(ExpectedAssertionsTest, StopsBeforeExtractionAndReportsTheDiagnostic)
    {
        EXPECT_FATAL_FAILURE(assertFailedAssignment(), "invalidCondition() failed with INK-PP0004 invalid preprocessor condition: missing operand");
    }

    // An unexpected success or mismatched kind must fail at the assertion without dereferencing a missing error.
    TEST(ExpectedAssertionsTest, RejectsSuccessAndMismatchedDiagnostics)
    {
        EXPECT_FATAL_FAILURE(INK_ASSERT_ERROR_DIAGNOSTIC((std::expected<void, core::Diagnostic>{}), InvalidCharacter), "unexpected success, expected INK-T0004");
        EXPECT_FATAL_FAILURE(INK_ASSERT_ERROR_DIAGNOSTIC(invalidCondition(), InvalidCharacter), "expected INK-T0004, got INK-PP0004 invalid preprocessor condition: missing operand");
    }
} // namespace ink::test
