#include "ink/target/target_context.h"

#include <gtest/gtest.h>

#include <cstdint>

namespace ink::target::test
{
    // 32-bit and 64-bit explicit targets report target-proportional data pointer and function pointer widths and alignments without hardcoding 64-bit sizes.
    TEST(TargetContextTest, ReportsTargetPointerAndFunctionPointerLayoutsFor32And64BitTargets)
    {
        constexpr TargetContext Target32(PointerWidth::Bits32, ByteOrder::LittleEndian);
        EXPECT_EQ(Target32.pointerWidth(), PointerWidth::Bits32);
        EXPECT_EQ(Target32.pointerByteWidth(), 4U);
        EXPECT_EQ(Target32.pointerAlignment(), 4U);
        EXPECT_EQ(Target32.functionPointerByteWidth(), 4U);
        EXPECT_EQ(Target32.functionPointerAlignment(), 4U);
        EXPECT_EQ(Target32.integerAlignment(32), 4U);
        EXPECT_EQ(Target32.integerAlignment(64), 4U);

        constexpr TargetContext Target64(PointerWidth::Bits64, ByteOrder::LittleEndian);
        EXPECT_EQ(Target64.pointerWidth(), PointerWidth::Bits64);
        EXPECT_EQ(Target64.pointerByteWidth(), 8U);
        EXPECT_EQ(Target64.pointerAlignment(), 8U);
        EXPECT_EQ(Target64.functionPointerByteWidth(), 8U);
        EXPECT_EQ(Target64.functionPointerAlignment(), 8U);
        EXPECT_EQ(Target64.integerAlignment(64), 8U);
    }

    // Native target context reports the host C ABI sizes and alignments for both data pointers and C function pointers.
    TEST(TargetContextTest, NativeTargetMatchesHostDataAndFunctionPointerAbi)
    {
        const TargetContext Native = TargetContext::native();
        EXPECT_TRUE(Native.isNativeAbiCompatible());
        EXPECT_EQ(Native.pointerByteWidth(), sizeof(void*));
        EXPECT_EQ(Native.pointerAlignment(), alignof(void*));
        EXPECT_EQ(Native.functionPointerByteWidth(), sizeof(void (*)()));
        EXPECT_EQ(Native.functionPointerAlignment(), alignof(void (*)()));
    }
} // namespace ink::target::test
