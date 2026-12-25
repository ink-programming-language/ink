#include "ink/toolchain/demangle/symbol_demangler.h"

#include <gtest/gtest.h>

namespace ink::toolchain::demangle::test
{
    // A consumer linking only ink::demangle can decode captured function and platform-independent LEB128 array keys with no frontend or LLVM.
    TEST(DemangleClientTest, StandaloneWireKeys)
    {
        const auto Function = SymbolDemangler::parse("_INKv2_fn_27_1503016d000846756e6374696f6e016601016d0100000203000000");
        ASSERT_TRUE(Function);
        EXPECT_EQ(Function->QualifiedName, "m.f");
        constexpr std::string_view Array = "_INKv2_td_5_0403270302";
        const auto Decoded = SymbolDemangler::parse(Array);
        ASSERT_TRUE(Decoded);
        EXPECT_EQ(Decoded->QualifiedName, "array[i32, 2]");
    }
} // namespace ink::toolchain::demangle::test
