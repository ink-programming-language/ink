#include "parser_test_support.h"

#include <fstream>
#include <iterator>

namespace ink::frontend::parser::test
{
    namespace
    {
        std::string readInkSource(const char* Path)
        {
            std::ifstream Input(Path, std::ios::binary);
            EXPECT_TRUE(Input.is_open()) << Path;
            return std::string(std::istreambuf_iterator<char>(Input), std::istreambuf_iterator<char>());
        }
    } // namespace

    // Parse the shipped library itself, including conditional members and forwarded placement construction.
    TEST_F(ParserTest, ParsesOptionalFromBuiltinModule)
    {
        const auto Dump = dumpSource(readInkSource(INK_BUILTIN_PATH));
        EXPECT_NE(Dump.find("public optional "), std::string::npos);
        EXPECT_NE(Dump.find("OptionalStorage"), std::string::npos);
        EXPECT_NE(Dump.find("(ComptimeDeclIf type-member "), std::string::npos);
        EXPECT_NE(Dump.find("(Unary *const (Id T))"), std::string::npos);
        EXPECT_NE(Dump.find("(Expand (Forward (Id args)))"), std::string::npos);
    }

    // Check syntax only. Evaluating the assertions requires the Ink semantic and compile-time execution stages.
    TEST_F(ParserTest, ParsesOptionalComptimeChecks)
    {
        const auto Unit = parseSource(readInkSource(INK_OPTIONAL_TEST_PATH));
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_FALSE(Unit.Root->Items.empty());
        EXPECT_TRUE(ast::isa<ast::ComptimeBlockDecl>(Unit.Root->Items.back()));
    }
} // namespace ink::frontend::parser::test
