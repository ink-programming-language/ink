#include "ink/target/target_context.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <type_traits>
#include <vector>

namespace ink::target::test
{
    static_assert(!std::is_default_constructible_v<TargetContext>);
    static_assert(!std::is_constructible_v<TargetContext, PointerWidth, ByteOrder>);
    static_assert(!std::is_constructible_v<TargetContext, PointerWidth, ByteOrder, TargetArch, TargetOS>);
    static_assert(!std::is_constructible_v<TargetContext, PointerWidth, ByteOrder, TargetArch, TargetOS, bool, TargetContextMetadata>);
    static_assert(allTargetOSes().size() == 5U);
    static_assert(allTargetArches().size() == 6U);
    static_assert(allTargetBackends().size() == 1U);
    static_assert(allByteOrders().size() == 2U);
    static_assert(allCallingConventions().size() == 6U);

    // 32-bit and 64-bit explicit targets report target-proportional pointer layouts and accurate 64-bit scalar alignments across MSVC Win32, RISC-V ILP32, and Linux i386.
    TEST(TargetContextTest, ReportsTargetPointerAndScalarLayoutsAcrossTargetMatrix)
    {
        const auto Target32 = TargetContext::tryCreate(PointerWidth::Bits32, ByteOrder::LittleEndian);
        ASSERT_TRUE(Target32);
        EXPECT_EQ(Target32->pointerWidth(), PointerWidth::Bits32);
        EXPECT_EQ(Target32->pointerByteWidth(), 4U);
        EXPECT_EQ(Target32->pointerAlignment(), 4U);
        EXPECT_EQ(Target32->functionPointerByteWidth(), 4U);
        EXPECT_EQ(Target32->functionPointerAlignment(), 4U);
        EXPECT_EQ(Target32->integerAlignment(32U), 4U);
        EXPECT_EQ(Target32->integerAlignment(64U), 4U);
        EXPECT_EQ(Target32->floatAlignment(64U), 4U);

        const auto LinuxX86 = TargetContext::tryCreate(TargetArch::X86, TargetOS::Linux);
        ASSERT_TRUE(LinuxX86);
        EXPECT_EQ(LinuxX86->integerAlignment(64U), 4U);
        EXPECT_EQ(LinuxX86->floatAlignment(64U), 4U);

        const auto WinX86 = TargetContext::tryCreate(TargetArch::X86, TargetOS::Windows);
        ASSERT_TRUE(WinX86);
        EXPECT_EQ(WinX86->integerAlignment(32U), 4U);
        EXPECT_EQ(WinX86->integerAlignment(64U), 8U);
        EXPECT_EQ(WinX86->floatAlignment(32U), 4U);
        EXPECT_EQ(WinX86->floatAlignment(64U), 8U);

        const auto RiscV32 = TargetContext::tryCreate(TargetArch::RiscV32, TargetOS::Linux);
        ASSERT_TRUE(RiscV32);
        EXPECT_EQ(RiscV32->pointerByteWidth(), 4U);
        EXPECT_EQ(RiscV32->integerAlignment(64U), 8U);
        EXPECT_EQ(RiscV32->floatAlignment(64U), 8U);

        const auto Target64 = TargetContext::tryCreate(PointerWidth::Bits64, ByteOrder::LittleEndian);
        ASSERT_TRUE(Target64);
        EXPECT_EQ(Target64->pointerWidth(), PointerWidth::Bits64);
        EXPECT_EQ(Target64->pointerByteWidth(), 8U);
        EXPECT_EQ(Target64->pointerAlignment(), 8U);
        EXPECT_EQ(Target64->functionPointerByteWidth(), 8U);
        EXPECT_EQ(Target64->functionPointerAlignment(), 8U);
        EXPECT_EQ(Target64->integerAlignment(64U), 8U);
        EXPECT_EQ(Target64->floatAlignment(64U), 8U);

        const auto RiscV64 = TargetContext::tryCreate(TargetArch::RiscV64, TargetOS::Linux);
        ASSERT_TRUE(RiscV64);
        EXPECT_EQ(RiscV64->pointerByteWidth(), 8U);
        EXPECT_EQ(RiscV64->integerAlignment(64U), 8U);
        EXPECT_EQ(RiscV64->floatAlignment(64U), 8U);
    }

    // Native target context reports AOT backend and matches the host C ABI sizes and alignments for data and function pointers.
    TEST(TargetContextTest, NativeTargetMatchesHostDataAndFunctionPointerAbi)
    {
        const TargetContext Native = TargetContext::native();
        EXPECT_TRUE(Native.isNativeAbiCompatible());
        EXPECT_EQ(Native.backend(), TargetBackend::AOT);
        EXPECT_EQ(Native.pointerByteWidth(), sizeof(void*));
        EXPECT_EQ(Native.pointerAlignment(), alignof(void*));
        EXPECT_EQ(Native.functionPointerByteWidth(), sizeof(void (*)()));
        EXPECT_EQ(Native.functionPointerAlignment(), alignof(void (*)()));
        EXPECT_EQ(Native.cIntBitWidth(), static_cast<std::uint32_t>(sizeof(int) * 8U));
        EXPECT_EQ(Native.cIntByteWidth(), sizeof(int));
        EXPECT_TRUE(Native.supportsCallingConvention(CallingConvention::Ink));
    }

    // Target calling convention queries cover Ink ABI, C-family conventions, variadic eligibility, and RISC-V C ABI gating.
    TEST(TargetContextTest, EnforcesTargetCallingConventionAndVariadicSupportMatrix)
    {
        EXPECT_FALSE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::Ink));
        EXPECT_TRUE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::FastCall));
        EXPECT_FALSE(TargetContext::isVariadicCapableCallingConvention(CallingConvention::VectorCall));

        const auto WinX86 = TargetContext::tryCreate(TargetArch::X86, TargetOS::Windows);
        ASSERT_TRUE(WinX86);
        EXPECT_EQ(WinX86->cIntBitWidth(), 32U);
        EXPECT_EQ(WinX86->cIntByteWidth(), 4U);
        EXPECT_TRUE(WinX86->supportsCallingConvention(CallingConvention::Ink));
        EXPECT_TRUE(WinX86->supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(WinX86->supportsCallingConvention(CallingConvention::CDecl));
        EXPECT_TRUE(WinX86->supportsCallingConvention(CallingConvention::StdCall));
        EXPECT_TRUE(WinX86->supportsCallingConvention(CallingConvention::FastCall));
        EXPECT_TRUE(WinX86->supportsCallingConvention(CallingConvention::VectorCall));
        EXPECT_TRUE(WinX86->supportsCVariadic());
        EXPECT_FALSE(WinX86->supportsVariadicCallingConvention(CallingConvention::Ink));
        EXPECT_TRUE(WinX86->supportsVariadicCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(WinX86->supportsVariadicCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(WinX86->supportsVariadicCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(WinX86->supportsVariadicCallingConvention(CallingConvention::FastCall));
        EXPECT_FALSE(WinX86->supportsVariadicCallingConvention(CallingConvention::VectorCall));

        const auto NoVariadic = TargetContext::tryCreate(TargetArch::X86, TargetOS::Windows, ByteOrder::LittleEndian, false);
        ASSERT_TRUE(NoVariadic);
        EXPECT_NE(*WinX86, *NoVariadic);
        EXPECT_TRUE(NoVariadic->supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(NoVariadic->supportsCVariadic());
        EXPECT_FALSE(NoVariadic->supportsVariadicCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(NoVariadic->supportsVariadicCallingConvention(CallingConvention::CDecl));

        const auto WinX64 = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Windows);
        ASSERT_TRUE(WinX64);
        EXPECT_TRUE(WinX64->supportsCallingConvention(CallingConvention::Ink));
        EXPECT_TRUE(WinX64->supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(WinX64->supportsCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(WinX64->supportsCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(WinX64->supportsCallingConvention(CallingConvention::FastCall));
        EXPECT_TRUE(WinX64->supportsCallingConvention(CallingConvention::VectorCall));
        EXPECT_TRUE(WinX64->supportsVariadicCallingConvention(CallingConvention::DefaultC));
        EXPECT_TRUE(WinX64->supportsVariadicCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(WinX64->supportsVariadicCallingConvention(CallingConvention::VectorCall));

        const auto LinuxX64 = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux);
        ASSERT_TRUE(LinuxX64);
        EXPECT_TRUE(LinuxX64->supportsCallingConvention(CallingConvention::Ink));
        EXPECT_TRUE(LinuxX64->supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(LinuxX64->supportsCallingConvention(CallingConvention::CDecl));
        EXPECT_FALSE(LinuxX64->supportsCallingConvention(CallingConvention::StdCall));
        EXPECT_FALSE(LinuxX64->supportsCallingConvention(CallingConvention::FastCall));
        EXPECT_FALSE(LinuxX64->supportsCallingConvention(CallingConvention::VectorCall));
        EXPECT_TRUE(LinuxX64->supportsVariadicCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(LinuxX64->supportsVariadicCallingConvention(CallingConvention::CDecl));

        const auto LinuxArm64 = TargetContext::tryCreate(TargetArch::AArch64, TargetOS::Linux);
        ASSERT_TRUE(LinuxArm64);
        EXPECT_TRUE(LinuxArm64->supportsCallingConvention(CallingConvention::Ink));
        EXPECT_TRUE(LinuxArm64->supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(LinuxArm64->supportsCallingConvention(CallingConvention::CDecl));
        EXPECT_TRUE(LinuxArm64->supportsVariadicCallingConvention(CallingConvention::DefaultC));

        const auto RiscV32 = TargetContext::tryCreate(TargetArch::RiscV32, TargetOS::Linux);
        ASSERT_TRUE(RiscV32);
        const auto RiscV64 = TargetContext::tryCreate(TargetArch::RiscV64, TargetOS::Linux);
        ASSERT_TRUE(RiscV64);
        EXPECT_EQ(RiscV32->riscvAbiName(), "ilp32");
        EXPECT_EQ(RiscV64->riscvAbiName(), "lp64");
        for (const TargetContext& Target : {*RiscV32, *RiscV64})
        {
            EXPECT_EQ(Target.backend(), TargetBackend::AOT);
            EXPECT_TRUE(Target.supportsCallingConvention(CallingConvention::Ink));
            EXPECT_TRUE(Target.supportsCallingConvention(CallingConvention::DefaultC));
            EXPECT_FALSE(Target.supportsCallingConvention(CallingConvention::CDecl));
            EXPECT_TRUE(Target.supportsCVariadic());
            EXPECT_TRUE(Target.supportsVariadicCallingConvention(CallingConvention::DefaultC));
            const auto Disabled = TargetContext::tryCreate(Target.arch(), Target.os(), Target.byteOrder(), false);
            ASSERT_TRUE(Disabled);
            EXPECT_FALSE(Disabled->supportsCVariadic());
            EXPECT_FALSE(Disabled->supportsVariadicCallingConvention(CallingConvention::DefaultC));
        }

        // Unsupported RISC-V ABI flags (e.g. ilp32f / lp64q) reject DefaultC while preserving Ink ABI.
        TargetContextMetadata BadRvMeta;
        BadRvMeta.AbiFlags = {"lp64q"};
        const auto BadRv64 = TargetContext::tryCreate(TargetArch::RiscV64, TargetOS::Linux, ByteOrder::LittleEndian, true, BadRvMeta);
        ASSERT_TRUE(BadRv64);
        EXPECT_TRUE(BadRv64->riscvAbiName().empty());
        EXPECT_TRUE(BadRv64->supportsCallingConvention(CallingConvention::Ink));
        EXPECT_FALSE(BadRv64->supportsCallingConvention(CallingConvention::DefaultC));
        EXPECT_FALSE(BadRv64->supportsCVariadic());
    }

    // Target alignment queries enforce COFF/Mach-O/ELF maximum alignments and validate over-aligned by-value C ABI limits.
    TEST(TargetContextTest, ValidatesMaxAlignmentAndOverAlignedByValCAbiSupport)
    {
        const auto WinX64 = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Windows);
        ASSERT_TRUE(WinX64);
        EXPECT_EQ(WinX64->maxAlignment(), 8192U);
        EXPECT_TRUE(WinX64->supportsOverAlignedByValCAbi(64U));
        EXPECT_TRUE(WinX64->supportsOverAlignedByValCAbi(8192U));
        EXPECT_FALSE(WinX64->supportsOverAlignedByValCAbi(16384U));
        EXPECT_FALSE(WinX64->supportsOverAlignedByValCAbi(0U));
        EXPECT_FALSE(WinX64->supportsOverAlignedByValCAbi(3U));

        const auto LinuxX64 = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux);
        ASSERT_TRUE(LinuxX64);
        EXPECT_EQ(LinuxX64->maxAlignment(), std::uint64_t{1U} << 29U);
        EXPECT_TRUE(LinuxX64->supportsOverAlignedByValCAbi(64U));
        EXPECT_TRUE(LinuxX64->supportsOverAlignedByValCAbi(16384U));
        EXPECT_FALSE(LinuxX64->supportsOverAlignedByValCAbi(LinuxX64->maxAlignment() * 2U));

        const auto MacArm64 = TargetContext::tryCreate(TargetArch::AArch64, TargetOS::MacOS);
        ASSERT_TRUE(MacArm64);
        EXPECT_EQ(MacArm64->maxAlignment(), std::uint64_t{1U} << 28U);
        EXPECT_TRUE(MacArm64->supportsOverAlignedByValCAbi(64U));

        const auto RiscV64 = TargetContext::tryCreate(TargetArch::RiscV64, TargetOS::Linux);
        ASSERT_TRUE(RiscV64);
        EXPECT_TRUE(RiscV64->supportsOverAlignedByValCAbi(16U));

        const auto Unknown64 = TargetContext::tryCreate(PointerWidth::Bits64, ByteOrder::LittleEndian);
        ASSERT_TRUE(Unknown64);
        EXPECT_TRUE(Unknown64->supportsOverAlignedByValCAbi(8U));
        EXPECT_FALSE(Unknown64->supportsOverAlignedByValCAbi(64U));
    }

    // External symbol decoration follows ffi-link-symbol rules across Ink ABI, Mach-O, ELF, Windows x86-32, Windows x86-64, and Windows AArch64.
    TEST(TargetContextTest, DecoratesExternalSymbolsPerTargetAndCallingConvention)
    {
        const auto WinX86 = TargetContext::tryCreate(TargetArch::X86, TargetOS::Windows);
        ASSERT_TRUE(WinX86);
        EXPECT_EQ(WinX86->decorateExternalSymbol("foo", CallingConvention::Ink, true, 12U), "foo");
        EXPECT_EQ(WinX86->decorateExternalSymbol("counter", CallingConvention::Ink, false, 0U), "counter");
        EXPECT_EQ(WinX86->decorateExternalSymbol("counter", CallingConvention::DefaultC, false, 0U), "_counter");
        EXPECT_EQ(WinX86->decorateExternalSymbol("foo", CallingConvention::DefaultC, true, 12U), "_foo");
        EXPECT_EQ(WinX86->decorateExternalSymbol("foo", CallingConvention::CDecl, true, 12U), "_foo");
        EXPECT_EQ(WinX86->decorateExternalSymbol("foo", CallingConvention::StdCall, true, 12U), "_foo@12");
        EXPECT_EQ(WinX86->decorateExternalSymbol("foo", CallingConvention::FastCall, true, 8U), "@foo@8");
        EXPECT_EQ(WinX86->decorateExternalSymbol("foo", CallingConvention::VectorCall, true, 16U), "foo@@16");

        const auto WinX64 = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Windows);
        ASSERT_TRUE(WinX64);
        EXPECT_EQ(WinX64->decorateExternalSymbol("foo", CallingConvention::Ink, true, 16U), "foo");
        EXPECT_EQ(WinX64->decorateExternalSymbol("counter", CallingConvention::DefaultC, false, 0U), "counter");
        EXPECT_EQ(WinX64->decorateExternalSymbol("foo", CallingConvention::DefaultC, true, 16U), "foo");
        EXPECT_EQ(WinX64->decorateExternalSymbol("foo", CallingConvention::CDecl, true, 16U), "foo");
        EXPECT_EQ(WinX64->decorateExternalSymbol("foo", CallingConvention::VectorCall, true, 16U), "foo@@16");

        const auto WinArm64 = TargetContext::tryCreate(TargetArch::AArch64, TargetOS::Windows);
        ASSERT_TRUE(WinArm64);
        EXPECT_EQ(WinArm64->decorateExternalSymbol("foo", CallingConvention::DefaultC, true, 0U), "foo");
        EXPECT_EQ(WinArm64->decorateExternalSymbol("counter", CallingConvention::DefaultC, false, 0U), "counter");

        const auto MacArm64 = TargetContext::tryCreate(TargetArch::AArch64, TargetOS::MacOS);
        ASSERT_TRUE(MacArm64);
        EXPECT_EQ(MacArm64->decorateExternalSymbol("foo", CallingConvention::Ink, true, 0U), "foo");
        EXPECT_EQ(MacArm64->decorateExternalSymbol("foo", CallingConvention::DefaultC, true, 0U), "_foo");
        EXPECT_EQ(MacArm64->decorateExternalSymbol("counter", CallingConvention::DefaultC, false, 0U), "_counter");

        const auto LinuxX64 = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux);
        ASSERT_TRUE(LinuxX64);
        EXPECT_EQ(LinuxX64->decorateExternalSymbol("foo", CallingConvention::Ink, true, 0U), "foo");
        EXPECT_EQ(LinuxX64->decorateExternalSymbol("foo", CallingConvention::DefaultC, true, 0U), "foo");
        EXPECT_EQ(LinuxX64->decorateExternalSymbol("counter", CallingConvention::DefaultC, false, 0U), "counter");
    }

    // TargetContext stores and canonicalizes ABI environment, ABI flags, CPU, machine features, and enabled features for identity comparison.
    TEST(TargetContextTest, StoresNormalizedAbiAndMachineFeatureMetadata)
    {
        TargetContextMetadata FirstMeta;
        FirstMeta.Backend = TargetBackend::AOT;
        FirstMeta.AbiEnvironment = "gnu";
        FirstMeta.AbiFlags = {"lp64d", "hard-float", "lp64d"};
        FirstMeta.Cpu = "x86-64-v3";
        FirstMeta.MachineFeatures = {"+avx2", "-sse4a"};
        FirstMeta.EnabledFeatures = {"sse2", "avx2", "sse2"};

        TargetContextMetadata SecondMeta;
        SecondMeta.Backend = TargetBackend::AOT;
        SecondMeta.AbiEnvironment = "gnu";
        SecondMeta.AbiFlags = {"hard-float", "lp64d"};
        SecondMeta.Cpu = "x86-64-v3";
        SecondMeta.MachineFeatures = {"+avx2", "-sse4a"};
        SecondMeta.EnabledFeatures = {"avx2", "sse2"};

        const auto First = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux, ByteOrder::LittleEndian, true, FirstMeta);
        ASSERT_TRUE(First);
        const auto Second = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux, ByteOrder::LittleEndian, true, SecondMeta);
        ASSERT_TRUE(Second);

        EXPECT_EQ(*First, *Second);
        EXPECT_EQ(First->abiEnvironment(), "gnu");
        EXPECT_EQ(First->cpu(), "x86-64-v3");
        EXPECT_EQ(std::vector<std::string>(First->abiFlags().begin(), First->abiFlags().end()), (std::vector<std::string>{"hard-float", "lp64d"}));
        EXPECT_EQ(std::vector<std::string>(First->machineFeatures().begin(), First->machineFeatures().end()), (std::vector<std::string>{"+avx2", "-sse4a"}));
        EXPECT_EQ(std::vector<std::string>(First->enabledFeatures().begin(), First->enabledFeatures().end()), (std::vector<std::string>{"avx2", "sse2"}));

        SecondMeta.AbiEnvironment = "musl";
        const auto DifferentEnv = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux, ByteOrder::LittleEndian, true, SecondMeta);
        ASSERT_TRUE(DifferentEnv);
        EXPECT_NE(*First, *DifferentEnv);

        // Native target equality depends only on observable target attributes, not a hidden construction flag.
        const TargetContext Native = TargetContext::native();
        EXPECT_FALSE(Native.cpu().empty());
        TargetContextMetadata HostMeta;
        HostMeta.Backend = Native.backend();
        HostMeta.AbiEnvironment = std::string(Native.abiEnvironment());
        HostMeta.Cpu = std::string(Native.cpu());
        const auto ExplicitHost = TargetContext::tryCreate(Native.pointerWidth(), Native.byteOrder(), Native.arch(), Native.os(), Native.supportsCVariadic(), std::move(HostMeta));
        ASSERT_TRUE(ExplicitHost);
        EXPECT_EQ(Native, *ExplicitHost);
        EXPECT_EQ(Native.isNativeAbiCompatible(), ExplicitHost->isNativeAbiCompatible());

        // OS-specific ABI environment validation rejects mismatched environments directly in ink::target.
        TargetContextMetadata BadEnv;
        BadEnv.AbiEnvironment = "musl";
        EXPECT_EQ(TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Windows, ByteOrder::LittleEndian, true, BadEnv), std::unexpected(TargetValidationError::InvalidAbiEnvironment));
        BadEnv.AbiEnvironment = "msvc";
        EXPECT_EQ(TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux, ByteOrder::LittleEndian, true, BadEnv), std::unexpected(TargetValidationError::InvalidAbiEnvironment));
        BadEnv.AbiEnvironment = "gnu";
        EXPECT_EQ(TargetContext::tryCreate(TargetArch::AArch64, TargetOS::MacOS, ByteOrder::LittleEndian, true, BadEnv), std::unexpected(TargetValidationError::InvalidAbiEnvironment));
        EXPECT_EQ(TargetContext::tryCreate(TargetArch::RiscV64, TargetOS::None, ByteOrder::LittleEndian, true, BadEnv), std::unexpected(TargetValidationError::InvalidAbiEnvironment));

        // Enum stringification and pointer-size limits.
        EXPECT_EQ(targetOSName(TargetOS::Windows), "Windows");
        EXPECT_EQ(targetArchName(TargetArch::AArch64), "AArch64");
        EXPECT_EQ(targetBackendName(TargetBackend::AOT), "AOT");
        EXPECT_EQ(byteOrderName(ByteOrder::BigEndian), "BigEndian");
        const auto Big32 = TargetContext::tryCreate(PointerWidth::Bits32, ByteOrder::BigEndian);
        ASSERT_TRUE(Big32);
        EXPECT_EQ(Big32->maximumPointerSizeValue(), 0xFFFF'FFFFULL);
        const auto Little64 = TargetContext::tryCreate(PointerWidth::Bits64, ByteOrder::LittleEndian);
        ASSERT_TRUE(Little64);
        EXPECT_EQ(Little64->maximumPointerSizeValue(), 0xFFFF'FFFF'FFFF'FFFFULL);
    }

    // Freestanding TargetOS::None and BigEndian targets report coherent layout, alignment, and undecorated symbol names.
    TEST(TargetContextTest, SupportsFreestandingNoneOSAndBigEndianTargets)
    {
        const auto Freestanding64 = TargetContext::tryCreate(TargetArch::RiscV64, TargetOS::None, ByteOrder::BigEndian);
        ASSERT_TRUE(Freestanding64);
        EXPECT_EQ(Freestanding64->byteOrder(), ByteOrder::BigEndian);
        EXPECT_EQ(Freestanding64->os(), TargetOS::None);
        EXPECT_EQ(Freestanding64->pointerByteWidth(), 8U);
        EXPECT_EQ(Freestanding64->integerAlignment(64U), 8U);
        EXPECT_EQ(Freestanding64->floatAlignment(64U), 8U);
        EXPECT_GT(Freestanding64->maxAlignment(), 0U);
        EXPECT_EQ(Freestanding64->decorateExternalSymbol("entry", CallingConvention::Ink, true, 0U), "entry");
        EXPECT_EQ(targetOSName(TargetOS::None), "None");
        EXPECT_EQ(byteOrderName(ByteOrder::BigEndian), "BigEndian");

        const auto BigEndian32 = TargetContext::tryCreate(TargetArch::RiscV32, TargetOS::None, ByteOrder::BigEndian);
        ASSERT_TRUE(BigEndian32);
        EXPECT_EQ(BigEndian32->pointerByteWidth(), 4U);
        EXPECT_EQ(BigEndian32->integerAlignment(64U), 8U);
        EXPECT_FALSE(BigEndian32->supportsCallingConvention(CallingConvention::DefaultC));
    }

    // Native ABI compatibility rejects unknown targets, differing ABI environments, and non-empty ABI flags, while scalar alignments cover all bit widths deterministically.
    TEST(TargetContextTest, NativeAbiCompatibilityChecksUnknownAndAbiMetadataAndScalarAlignmentsAreDeterministic)
    {
        const auto Unknown32 = TargetContext::tryCreate(PointerWidth::Bits32, ByteOrder::LittleEndian);
        ASSERT_TRUE(Unknown32);
        const auto Unknown64 = TargetContext::tryCreate(PointerWidth::Bits64, ByteOrder::LittleEndian);
        ASSERT_TRUE(Unknown64);
        EXPECT_FALSE(Unknown32->isNativeAbiCompatible());
        EXPECT_FALSE(Unknown64->isNativeAbiCompatible());

        const TargetContext Native = TargetContext::native();
        if (Native.arch() != TargetArch::Unknown && Native.os() != TargetOS::Unknown)
        {
            EXPECT_TRUE(Native.isNativeAbiCompatible());

            if (Native.os() == TargetOS::Windows || Native.os() == TargetOS::Linux)
            {
                TargetContextMetadata WrongEnv;
                WrongEnv.Backend = Native.backend();
                if (Native.os() == TargetOS::Windows)
                {
                    WrongEnv.AbiEnvironment = Native.abiEnvironment() == "msvc" ? "gnu" : "msvc";
                }
                else
                {
                    WrongEnv.AbiEnvironment = Native.abiEnvironment() == "gnu" ? "musl" : "gnu";
                }
                const auto DifferentEnv = TargetContext::tryCreate(Native.pointerWidth(), Native.byteOrder(), Native.arch(), Native.os(), Native.supportsCVariadic(), std::move(WrongEnv));
                ASSERT_TRUE(DifferentEnv);
                EXPECT_FALSE(DifferentEnv->isNativeAbiCompatible());
            }

            TargetContextMetadata WithFlags;
            WithFlags.Backend = Native.backend();
            WithFlags.AbiEnvironment = std::string(Native.abiEnvironment());
            WithFlags.AbiFlags = {"soft-float"};
            const auto Flagged = TargetContext::tryCreate(Native.pointerWidth(), Native.byteOrder(), Native.arch(), Native.os(), Native.supportsCVariadic(), std::move(WithFlags));
            ASSERT_TRUE(Flagged);
            EXPECT_FALSE(Flagged->isNativeAbiCompatible());
        }

        const auto Linux64 = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux);
        ASSERT_TRUE(Linux64);
        EXPECT_EQ(Linux64->integerAlignment(0U), 1U);
        EXPECT_EQ(Linux64->integerAlignment(1U), 1U);
        EXPECT_EQ(Linux64->integerAlignment(8U), 1U);
        EXPECT_EQ(Linux64->integerAlignment(16U), 2U);
        EXPECT_EQ(Linux64->integerAlignment(24U), 4U);
        EXPECT_EQ(Linux64->integerAlignment(32U), 4U);
        EXPECT_EQ(Linux64->integerAlignment(64U), 8U);
        EXPECT_EQ(Linux64->integerAlignment(128U), 16U);
        EXPECT_EQ(Linux64->integerAlignment(256U), 16U);

        const auto Linux32 = TargetContext::tryCreate(TargetArch::X86, TargetOS::Linux);
        ASSERT_TRUE(Linux32);
        EXPECT_EQ(Linux32->integerAlignment(0U), 1U);
        EXPECT_EQ(Linux32->integerAlignment(1U), 1U);
        EXPECT_EQ(Linux32->integerAlignment(16U), 2U);
        EXPECT_EQ(Linux32->integerAlignment(24U), 4U);
        EXPECT_EQ(Linux32->integerAlignment(64U), 4U);
        EXPECT_EQ(Linux32->integerAlignment(128U), 4U);
    }

    // Values outside the registered target enums cannot be mistaken for their fallback spellings.
    TEST(TargetContextTest, RejectsUnregisteredPlatformAttributes)
    {
        const auto InvalidArch = static_cast<TargetArch>(255);
        EXPECT_EQ(TargetContext::tryCreate(InvalidArch, TargetOS::Linux), std::unexpected(TargetValidationError::InvalidArchitecture));
        EXPECT_EQ(TargetContext::tryCreate(PointerWidth::Bits64, ByteOrder::LittleEndian, InvalidArch), std::unexpected(TargetValidationError::InvalidArchitecture));
        EXPECT_EQ(TargetContext::tryCreate(TargetArch::X86_64, static_cast<TargetOS>(255)), std::unexpected(TargetValidationError::InvalidOS));
        EXPECT_EQ(TargetContext::tryCreate(PointerWidth::Bits32, static_cast<ByteOrder>(255)), std::unexpected(TargetValidationError::InvalidByteOrder));
        TargetContextMetadata Metadata;
        Metadata.Backend = static_cast<TargetBackend>(255);
        EXPECT_EQ(TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux, ByteOrder::LittleEndian, true, std::move(Metadata)), std::unexpected(TargetValidationError::InvalidBackend));
    }

    // Target enum tables, default pointer widths, checked factories, invalid cast widths, and order-sensitive machine features obey TargetContext invariants.
    TEST(TargetContextTest, ValidatesEnumTablesCheckedFactoriesAndMachineFeatureOrder)
    {
        for (const TargetOS OS : allTargetOSes())
        {
            EXPECT_FALSE(targetOSName(OS).empty());
        }
        for (const TargetArch Arch : allTargetArches())
        {
            EXPECT_FALSE(targetArchName(Arch).empty());
        }
        for (const TargetBackend Backend : allTargetBackends())
        {
            EXPECT_FALSE(targetBackendName(Backend).empty());
        }
        for (const ByteOrder Order : allByteOrders())
        {
            EXPECT_FALSE(byteOrderName(Order).empty());
        }
        for (const CallingConvention Convention : allCallingConventions())
        {
            EXPECT_FALSE(callingConventionName(Convention).empty());
        }
        EXPECT_EQ(callingConventionName(CallingConvention::Ink), "Ink");
        EXPECT_EQ(callingConventionName(CallingConvention::VectorCall), "VectorCall");

        EXPECT_FALSE(defaultPointerWidth(TargetArch::Unknown).has_value());
        EXPECT_EQ(defaultPointerWidth(TargetArch::X86), PointerWidth::Bits32);
        EXPECT_EQ(defaultPointerWidth(TargetArch::RiscV32), PointerWidth::Bits32);
        EXPECT_EQ(defaultPointerWidth(TargetArch::X86_64), PointerWidth::Bits64);
        EXPECT_EQ(defaultPointerWidth(TargetArch::AArch64), PointerWidth::Bits64);
        EXPECT_EQ(defaultPointerWidth(TargetArch::RiscV64), PointerWidth::Bits64);

        const auto InvalidWidth = static_cast<PointerWidth>(16U);
        EXPECT_FALSE(isValidPointerWidth(InvalidWidth));
        const auto BadWidthResult = TargetContext::tryCreate(InvalidWidth, ByteOrder::LittleEndian, TargetArch::Unknown, TargetOS::Unknown);
        ASSERT_FALSE(BadWidthResult.has_value());
        EXPECT_EQ(BadWidthResult.error(), TargetValidationError::InvalidPointerWidth);

        const auto MismatchResult = TargetContext::tryCreate(PointerWidth::Bits64, ByteOrder::LittleEndian, TargetArch::X86, TargetOS::Windows);
        ASSERT_FALSE(MismatchResult.has_value());
        EXPECT_EQ(MismatchResult.error(), TargetValidationError::ArchPointerWidthMismatch);

        EXPECT_EQ(TargetContext::tryCreate(PointerWidth::Bits32, ByteOrder::LittleEndian, TargetArch::X86_64, TargetOS::Linux), std::unexpected(TargetValidationError::ArchPointerWidthMismatch));

        const auto UnknownArchConvenience = TargetContext::tryCreate(TargetArch::Unknown, TargetOS::Linux);
        ASSERT_FALSE(UnknownArchConvenience.has_value());
        EXPECT_EQ(UnknownArchConvenience.error(), TargetValidationError::InvalidPointerWidth);

        const auto DerivedX64 = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux);
        ASSERT_TRUE(DerivedX64.has_value());
        EXPECT_EQ(DerivedX64->pointerWidth(), PointerWidth::Bits64);

        TargetContextMetadata MetaA;
        MetaA.MachineFeatures = {"+avx2", "-sse4a"};
        TargetContextMetadata MetaB;
        MetaB.MachineFeatures = {"-sse4a", "+avx2"};
        const auto TargetA = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux, ByteOrder::LittleEndian, true, std::move(MetaA));
        const auto TargetB = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Linux, ByteOrder::LittleEndian, true, std::move(MetaB));
        ASSERT_TRUE(TargetA.has_value());
        ASSERT_TRUE(TargetB.has_value());
        EXPECT_NE(*TargetA, *TargetB);
    }

    // TargetContext::formatTriple produces canonical triples for big-endian AArch64, freestanding targets, and default OS ABIs, and identifies RISC-V hard-float double ABIs.
    TEST(TargetContextTest, FormatsCanonicalTriplesAndRecognizesRiscVDoubleFloatAbis)
    {
        const auto Aarch64Be = TargetContext::tryCreate(TargetArch::AArch64, TargetOS::Linux, ByteOrder::BigEndian);
        ASSERT_TRUE(Aarch64Be);
        EXPECT_EQ(Aarch64Be->formatTriple(), "aarch64_be-unknown-linux-gnu");

        const auto RiscVFreestanding = TargetContext::tryCreate(TargetArch::RiscV64, TargetOS::None, ByteOrder::LittleEndian);
        ASSERT_TRUE(RiscVFreestanding);
        EXPECT_EQ(RiscVFreestanding->formatTriple(), "riscv64-unknown-none-elf");

        const auto WinX64 = TargetContext::tryCreate(TargetArch::X86_64, TargetOS::Windows);
        ASSERT_TRUE(WinX64);
        EXPECT_EQ(WinX64->formatTriple(), "x86_64-pc-windows-msvc");

        const auto MacArm64 = TargetContext::tryCreate(TargetArch::AArch64, TargetOS::MacOS);
        ASSERT_TRUE(MacArm64);
        EXPECT_EQ(MacArm64->formatTriple(), "aarch64-apple-darwin");

        const auto Unknown = TargetContext::tryCreate(PointerWidth::Bits64, ByteOrder::LittleEndian);
        ASSERT_TRUE(Unknown);
        EXPECT_TRUE(Unknown->formatTriple().empty());

        EXPECT_TRUE(isRiscVHardFloatDoubleAbiName("ilp32d"));
        EXPECT_TRUE(isRiscVHardFloatDoubleAbiName("lp64d"));
        EXPECT_FALSE(isRiscVHardFloatDoubleAbiName("ilp32f"));
        EXPECT_FALSE(isRiscVHardFloatDoubleAbiName("lp64"));
    }
} // namespace ink::target::test
