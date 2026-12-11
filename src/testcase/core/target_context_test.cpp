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
        EXPECT_EQ(Native.cIntBitWidth(), static_cast<std::uint32_t>(sizeof(int) * 8U));
        EXPECT_EQ(Native.cIntByteWidth(), sizeof(int));
    }

    // Target calling convention queries separate target-level support from C variadic eligibility across Windows x86, Windows x64, Linux x64, AArch64, and InkVM.
    TEST(TargetContextTest, EnforcesTargetCallingConventionAndVariadicSupportMatrix)
    {
        EXPECT_TRUE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::FastCall));
        EXPECT_FALSE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::VectorCall));

        constexpr TargetContext WinX86(PointerWidth::Bits32, ByteOrder::LittleEndian, TargetArch::X86, TargetOS::Windows);
        EXPECT_EQ(WinX86.cIntBitWidth(), 32U);
        EXPECT_EQ(WinX86.cIntByteWidth(), 4U);
        EXPECT_TRUE(WinX86.supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(WinX86.supportsCallingConvention(CallingConvention::CDecl));
        EXPECT_TRUE(WinX86.supportsCallingConvention(CallingConvention::StdCall));
        EXPECT_TRUE(WinX86.supportsCallingConvention(CallingConvention::FastCall));
        EXPECT_TRUE(WinX86.supportsCallingConvention(CallingConvention::VectorCall));
        EXPECT_TRUE(WinX86.supportsVariadicCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(WinX86.supportsVariadicCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(WinX86.supportsVariadicCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(WinX86.supportsVariadicCallingConvention(CallingConvention::FastCall));
        EXPECT_FALSE(WinX86.supportsVariadicCallingConvention(CallingConvention::VectorCall));

        constexpr TargetContext WinX64(PointerWidth::Bits64, ByteOrder::LittleEndian, TargetArch::X86_64, TargetOS::Windows);
        EXPECT_TRUE(WinX64.supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(WinX64.supportsCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(WinX64.supportsCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(WinX64.supportsCallingConvention(CallingConvention::FastCall));
        EXPECT_TRUE(WinX64.supportsCallingConvention(CallingConvention::VectorCall));
        EXPECT_TRUE(WinX64.supportsVariadicCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(WinX64.supportsVariadicCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(WinX64.supportsVariadicCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(WinX64.supportsVariadicCallingConvention(CallingConvention::FastCall));
        EXPECT_FALSE(WinX64.supportsVariadicCallingConvention(CallingConvention::VectorCall));

        constexpr TargetContext LinuxX64(PointerWidth::Bits64, ByteOrder::LittleEndian, TargetArch::X86_64, TargetOS::Linux);
        EXPECT_TRUE(LinuxX64.supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(LinuxX64.supportsCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(LinuxX64.supportsCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(LinuxX64.supportsCallingConvention(CallingConvention::FastCall));
        EXPECT_FALSE(LinuxX64.supportsCallingConvention(CallingConvention::VectorCall));
        EXPECT_TRUE(LinuxX64.supportsVariadicCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(LinuxX64.supportsVariadicCallingConvention(CallingConvention::CDecl));

        constexpr TargetContext LinuxArm64(PointerWidth::Bits64, ByteOrder::LittleEndian, TargetArch::AArch64, TargetOS::Linux);
        EXPECT_TRUE(LinuxArm64.supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(LinuxArm64.supportsCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(LinuxArm64.supportsCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(LinuxArm64.supportsCallingConvention(CallingConvention::FastCall));
        EXPECT_FALSE(LinuxArm64.supportsCallingConvention(CallingConvention::VectorCall));
        EXPECT_TRUE(LinuxArm64.supportsVariadicCallingConvention(CallingConvention::DefaultC));

        constexpr TargetContext InkVM = TargetContext::inkVM();
        EXPECT_EQ(InkVM.arch(), TargetArch::InkVM);
        EXPECT_EQ(InkVM.os(), TargetOS::None);
        EXPECT_FALSE(InkVM.supportsCVariadic());
        EXPECT_TRUE(InkVM.supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(InkVM.supportsCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(InkVM.supportsCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(InkVM.supportsCallingConvention(CallingConvention::FastCall));
        EXPECT_FALSE(InkVM.supportsCallingConvention(CallingConvention::VectorCall));
        EXPECT_FALSE(InkVM.supportsVariadicCallingConvention(CallingConvention::DefaultC));
    }
} // namespace ink::target::test
