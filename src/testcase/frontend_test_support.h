#ifndef INK_TESTCASE_FRONTEND_TEST_SUPPORT_H
#define INK_TESTCASE_FRONTEND_TEST_SUPPORT_H

#include "diagnostic_coverage.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/unicode.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/tokenizer.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <utility>

namespace ink::frontend::test
{
    inline std::string utf8(std::u8string_view Text)
    {
        return std::string(reinterpret_cast<const char*>(Text.data()), Text.size());
    }

    inline std::string utf8(char32_t Value)
    {
        std::string Result;
        core::appendUtf8(Result, Value);
        return Result;
    }

    inline tokenizer::TokenizedBuffer tokenizeMemory(FrontendContext& Context, std::string Source, const tokenizer::TokenizeOptions& Options = {})
    {
        auto Result = tokenizer::tryTokenize(Context, std::move(Source), Options);
        EXPECT_TRUE(Result.has_value());
        if (!Result.has_value())
        {
            INK_PANIC("tokenizeMemory failed unexpectedly");
        }
        return std::move(*Result);
    }

    class FrontendTestFixture : public testing::Test
    {
        protected:
            FrontendTestFixture()
                : Context(Sources, DiagnosticEngine)
            {
                DiagnosticEngine.addConsumer(Diagnostics);
            }

            core::SourceManager Sources;
            core::DiagnosticEngine DiagnosticEngine;
            FrontendContext Context;
            core::CollectingDiagnosticConsumer Diagnostics;
    };
} // namespace ink::frontend::test

#endif
