#include "ink/toolchain/demangle/symbol_demangler.h"

#include <gtest/gtest.h>

namespace ink::toolchain::demangle::test
{
    // A consumer linking only ink::demangle can decode captured function and array keys with no frontend or LLVM.
    TEST(DemangleClientTest, StandaloneWireKeys)
    {
        const auto Function = SymbolDemangler::parse("_INKv2_fn_27_1503016d000846756e6374696f6e016601016d0100000203000000");
        ASSERT_TRUE(Function);
        EXPECT_EQ(Function->QualifiedName, "m.f");
        constexpr std::string_view Array = "_INKv2_td_8_0703270302000000";
        EXPECT_FALSE(SymbolDemangler::parse(Array));
        EXPECT_FALSE(SymbolDemangler::parse(Array, nullptr, {.PointerByteWidth = 8U}));
        const auto Decoded = SymbolDemangler::parse(Array, nullptr, {.PointerByteWidth = 4U});
        ASSERT_TRUE(Decoded);
        EXPECT_EQ(Decoded->QualifiedName, "[2]i32");
    }
} // namespace ink::toolchain::demangle::test
