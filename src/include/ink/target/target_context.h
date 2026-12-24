#ifndef INK_TARGET_TARGET_CONTEXT_H
#define INK_TARGET_TARGET_CONTEXT_H

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace ink::target
{
    enum class ByteOrder : std::uint8_t
    {
        LittleEndian,
        BigEndian,
    };

    enum class PointerWidth : std::uint8_t
    {
        Bits32 = 32,
        Bits64 = 64,
    };

    enum class TargetArch : std::uint8_t
    {
        Unknown,
        X86,
        X86_64,
        AArch64,
        RiscV32,
        RiscV64,
    };

    enum class TargetOS : std::uint8_t
    {
        Unknown,
        Windows,
        Linux,
        MacOS,
        None,
    };

    enum class TargetBackend : std::uint8_t
    {
        AOT,
    };

    enum class CallingConvention : std::uint8_t
    {
        Ink,
        DefaultC,
        CDecl,
        StdCall,
        FastCall,
        VectorCall,
    };

    constexpr std::array<TargetOS, 5> allTargetOSes() noexcept
    {
        return {TargetOS::Unknown, TargetOS::Windows, TargetOS::Linux, TargetOS::MacOS, TargetOS::None};
    }

    constexpr std::array<TargetArch, 6> allTargetArches() noexcept
    {
        return {TargetArch::Unknown, TargetArch::X86, TargetArch::X86_64, TargetArch::AArch64, TargetArch::RiscV32, TargetArch::RiscV64};
    }

    constexpr std::array<TargetBackend, 1> allTargetBackends() noexcept
    {
        return {TargetBackend::AOT};
    }

    constexpr std::array<ByteOrder, 2> allByteOrders() noexcept
    {
        return {ByteOrder::LittleEndian, ByteOrder::BigEndian};
    }

    constexpr std::string_view targetOSName(TargetOS OS) noexcept
    {
        switch (OS)
        {
        case TargetOS::Unknown:
            return "Unknown";
        case TargetOS::Windows:
            return "Windows";
        case TargetOS::Linux:
            return "Linux";
        case TargetOS::MacOS:
            return "MacOS";
        case TargetOS::None:
            return "None";
        }
        return "Unknown";
    }

    constexpr std::string_view targetArchName(TargetArch Arch) noexcept
    {
        switch (Arch)
        {
        case TargetArch::Unknown:
            return "Unknown";
        case TargetArch::X86:
            return "X86";
        case TargetArch::X86_64:
            return "X86_64";
        case TargetArch::AArch64:
            return "AArch64";
        case TargetArch::RiscV32:
            return "RiscV32";
        case TargetArch::RiscV64:
            return "RiscV64";
        }
        return "Unknown";
    }

    constexpr std::string_view targetBackendName(TargetBackend Backend) noexcept
    {
        switch (Backend)
        {
        case TargetBackend::AOT:
            return "AOT";
        }
        return "AOT";
    }

    constexpr std::string_view byteOrderName(ByteOrder Order) noexcept
    {
        switch (Order)
        {
        case ByteOrder::LittleEndian:
            return "LittleEndian";
        case ByteOrder::BigEndian:
            return "BigEndian";
        }
        return "LittleEndian";
    }

    struct TargetContextMetadata
    {
            TargetBackend Backend = TargetBackend::AOT;
            std::string AbiEnvironment;
            // Canonicalized to sorted unique entries upon TargetContext construction.
            std::vector<std::string> AbiFlags;
            std::string Cpu;
            // Preserves caller order (e.g. "+avx2", "-sse4a") because later flags may override earlier ones.
            std::vector<std::string> MachineFeatures;
            // Canonicalized to sorted unique entries upon TargetContext construction.
            std::vector<std::string> EnabledFeatures;
    };

    class TargetContext final
    {
        public:
            TargetContext(PointerWidth Width, ByteOrder Order)
                : TargetContext(Width, Order, TargetArch::Unknown, TargetOS::Unknown, true, {})
            {
            }

            TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool SupportsCVariadic = true)
                : TargetContext(Width, Order, Arch, OS, SupportsCVariadic, {})
            {
            }

            TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool SupportsCVariadic, TargetContextMetadata Metadata)
                : Width(Width),
                  Order(Order),
                  Arch(Arch),
                  OS(OS),
                  Backend(Metadata.Backend),
                  AllowsCVariadic(SupportsCVariadic),
                  AbiEnvironment(std::move(Metadata.AbiEnvironment)),
                  AbiFlags(normalizeSortedUnique(std::move(Metadata.AbiFlags))),
                  Cpu(std::move(Metadata.Cpu)),
                  MachineFeatures(std::move(Metadata.MachineFeatures)),
                  EnabledFeatures(normalizeSortedUnique(std::move(Metadata.EnabledFeatures)))
            {
            }

            static TargetContext native()
            {
                TargetContextMetadata Metadata;
#if defined(_WIN32)
#if defined(_MSC_VER)
                Metadata.AbiEnvironment = "msvc";
#else
                Metadata.AbiEnvironment = "gnu";
#endif
#elif defined(__linux__) && !defined(__ANDROID__)
#if defined(__GLIBC__)
                Metadata.AbiEnvironment = "gnu";
#else
                Metadata.AbiEnvironment = "musl";
#endif
#endif
                return TargetContext(hostPointerWidth(), hostByteOrder(), hostArch(), hostOS(), true, std::move(Metadata));
            }

            // Checks that pointer width agrees with known 32-bit / 64-bit architectures.
            bool isValid() const noexcept
            {
                switch (Arch)
                {
                case TargetArch::Unknown:
                    return true;
                case TargetArch::X86:
                case TargetArch::RiscV32:
                    return Width == PointerWidth::Bits32;
                case TargetArch::X86_64:
                case TargetArch::AArch64:
                case TargetArch::RiscV64:
                    return Width == PointerWidth::Bits64;
                }
                return false;
            }

            TargetArch arch() const noexcept
            {
                return Arch;
            }

            TargetOS os() const noexcept
            {
                return OS;
            }

            TargetBackend backend() const noexcept
            {
                return Backend;
            }

            std::string_view abiEnvironment() const noexcept
            {
                return AbiEnvironment;
            }

            // Sorted and deduplicated ABI flags.
            std::span<const std::string> abiFlags() const noexcept
            {
                return AbiFlags;
            }

            std::string_view cpu() const noexcept
            {
                return Cpu;
            }

            // Order-preserving backend machine feature directives (e.g. "+avx2", "-sse4a").
            std::span<const std::string> machineFeatures() const noexcept
            {
                return MachineFeatures;
            }

            // Sorted and deduplicated feature names (suitable for std::binary_search).
            std::span<const std::string> enabledFeatures() const noexcept
            {
                return EnabledFeatures;
            }

            bool supportsCVariadic() const noexcept
            {
                return supportsVariadicCallingConvention(CallingConvention::DefaultC);
            }

            std::uint32_t cIntBitWidth() const noexcept
            {
                return isNativeAbiCompatible() ? static_cast<std::uint32_t>(sizeof(int) * 8U) : 32U;
            }

            std::size_t cIntByteWidth() const noexcept
            {
                return static_cast<std::size_t>(cIntBitWidth() / 8U);
            }

            static constexpr bool isVariadicCapableCallingConvention(CallingConvention Convention) noexcept
            {
                return Convention == CallingConvention::DefaultC || Convention == CallingConvention::CDecl;
            }

            bool supportsCallingConvention(CallingConvention Convention) const noexcept
            {
                if (Convention != CallingConvention::Ink && (Arch == TargetArch::RiscV32 || Arch == TargetArch::RiscV64))
                {
                    return false;
                }
                switch (Convention)
                {
                case CallingConvention::Ink:
                    return true;
                case CallingConvention::DefaultC:
                    return true;
                case CallingConvention::CDecl:
                    return Arch == TargetArch::X86 || (Arch == TargetArch::X86_64 && OS == TargetOS::Windows);
                case CallingConvention::StdCall:
                case CallingConvention::FastCall:
                    return Arch == TargetArch::X86;
                case CallingConvention::VectorCall:
                    return (Arch == TargetArch::X86 || Arch == TargetArch::X86_64) && OS == TargetOS::Windows;
                }
                return false;
            }

            bool supportsVariadicCallingConvention(CallingConvention Convention) const noexcept
            {
                return AllowsCVariadic && isVariadicCapableCallingConvention(Convention) && supportsCallingConvention(Convention);
            }

            PointerWidth pointerWidth() const noexcept
            {
                return Width;
            }

            std::size_t pointerByteWidth() const noexcept
            {
                return static_cast<std::size_t>(Width) / 8U;
            }

            std::uint64_t pointerAlignment() const noexcept
            {
                return isNativeAbiCompatible() ? alignof(void*) : static_cast<std::uint64_t>(pointerByteWidth());
            }

            std::size_t functionPointerByteWidth() const noexcept
            {
                return isNativeAbiCompatible() ? sizeof(void (*)()) : pointerByteWidth();
            }

            std::uint64_t functionPointerAlignment() const noexcept
            {
                return isNativeAbiCompatible() ? alignof(void (*)()) : static_cast<std::uint64_t>(functionPointerByteWidth());
            }

            std::uint64_t maximumPointerSizeValue() const noexcept
            {
                return Width == PointerWidth::Bits32 ? std::numeric_limits<std::uint32_t>::max() : std::numeric_limits<std::uint64_t>::max();
            }

            ByteOrder byteOrder() const noexcept
            {
                return Order;
            }

            bool isNativeAbiCompatible() const noexcept
            {
                return Width == hostPointerWidth() && Order == hostByteOrder() && Arch == hostArch() && OS == hostOS() && Backend == TargetBackend::AOT;
            }

            // Native scalar alignment is part of the target ABI, independent of pointer width.
            // Windows MSVC x86-32 and RISC-V ILP32 align 64-bit scalars to 8 bytes rather than 4.
            std::uint64_t integerAlignment(std::uint32_t Bits) const noexcept
            {
                if (Bits == 0U)
                {
                    return 1U;
                }
                const std::uint64_t Bytes = (static_cast<std::uint64_t>(Bits) + 7U) / 8U;
                if (isNativeAbiCompatible() && Bits > 32U && Bits <= 64U)
                {
                    return alignof(std::uint64_t);
                }
                std::uint64_t Maximum = Width == PointerWidth::Bits64 ? 16U : static_cast<std::uint64_t>(pointerByteWidth());
                if (Width == PointerWidth::Bits32 && ((Arch == TargetArch::X86 && OS == TargetOS::Windows) || Arch == TargetArch::RiscV32))
                {
                    Maximum = 8U;
                }
                std::uint64_t Alignment = 1U;
                while (Alignment < Bytes && Alignment < Maximum)
                {
                    Alignment *= 2U;
                }
                return Alignment;
            }

            std::uint64_t floatAlignment(std::uint32_t Bits) const noexcept
            {
                if (isNativeAbiCompatible() && Bits == 64U)
                {
                    return alignof(double);
                }
                if (isNativeAbiCompatible() && Bits == 32U)
                {
                    return alignof(float);
                }
                return integerAlignment(Bits);
            }

            std::uint64_t maxAlignment() const noexcept
            {
                if (OS == TargetOS::Windows)
                {
                    return 8192U;
                }
                if (OS == TargetOS::MacOS || Width == PointerWidth::Bits32)
                {
                    return std::uint64_t{1U} << 28U;
                }
                return std::uint64_t{1U} << 29U;
            }

            bool supportsOverAlignedByValCAbi(std::uint64_t Align) const noexcept
            {
                if (Align == 0U || !std::has_single_bit(Align) || Align > maxAlignment())
                {
                    return false;
                }
                if (!supportsCallingConvention(CallingConvention::DefaultC))
                {
                    return false;
                }
                if (Arch == TargetArch::Unknown || OS == TargetOS::Unknown || OS == TargetOS::None)
                {
                    return Align <= std::max(pointerAlignment(), integerAlignment(64U));
                }
                return true;
            }

            // Precondition: callers should verify supportsCallingConvention(Conv) before decorating.
            std::string decorateExternalSymbol(std::string_view RawName, CallingConvention Conv, bool IsFunction, std::uint64_t Win32ParamStackBytes = 0U) const
            {
                if (Conv == CallingConvention::Ink)
                {
                    return std::string(RawName);
                }
                const bool WindowsX86 = OS == TargetOS::Windows && Arch == TargetArch::X86;
                if (OS == TargetOS::MacOS || (WindowsX86 && (!IsFunction || Conv == CallingConvention::DefaultC || Conv == CallingConvention::CDecl)))
                {
                    return "_" + std::string(RawName);
                }
                if (WindowsX86 && (Conv == CallingConvention::StdCall || Conv == CallingConvention::FastCall))
                {
                    const char Prefix = Conv == CallingConvention::StdCall ? '_' : '@';
                    return Prefix + std::string(RawName) + "@" + std::to_string(Win32ParamStackBytes);
                }
                if (IsFunction && Conv == CallingConvention::VectorCall && OS == TargetOS::Windows && (Arch == TargetArch::X86 || Arch == TargetArch::X86_64))
                {
                    return std::string(RawName) + "@@" + std::to_string(Win32ParamStackBytes);
                }
                return std::string(RawName);
            }

            bool operator==(const TargetContext& Other) const noexcept = default;

        private:
            static constexpr PointerWidth hostPointerWidth() noexcept
            {
                static_assert(sizeof(void*) == 4 || sizeof(void*) == 8);
                return sizeof(void*) == 4 ? PointerWidth::Bits32 : PointerWidth::Bits64;
            }

            static constexpr ByteOrder hostByteOrder() noexcept
            {
                static_assert(std::endian::native == std::endian::little || std::endian::native == std::endian::big);
                return std::endian::native == std::endian::little ? ByteOrder::LittleEndian : ByteOrder::BigEndian;
            }

            static constexpr TargetArch hostArch() noexcept
            {
#if defined(_M_X64) || defined(__x86_64__)
                return TargetArch::X86_64;
#elif defined(_M_IX86) || defined(__i386__)
                return TargetArch::X86;
#elif defined(_M_ARM64) || defined(__aarch64__)
                return TargetArch::AArch64;
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 64)
                return TargetArch::RiscV64;
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 32)
                return TargetArch::RiscV32;
#else
                return TargetArch::Unknown;
#endif
            }

            static constexpr TargetOS hostOS() noexcept
            {
#if defined(_WIN32)
                return TargetOS::Windows;
#elif defined(__APPLE__) && TARGET_OS_OSX
                return TargetOS::MacOS;
#elif defined(__linux__) && !defined(__ANDROID__)
                return TargetOS::Linux;
#else
                return TargetOS::Unknown;
#endif
            }

            static std::vector<std::string> normalizeSortedUnique(std::vector<std::string> Items)
            {
                std::sort(Items.begin(), Items.end());
                Items.erase(std::unique(Items.begin(), Items.end()), Items.end());
                return Items;
            }

            PointerWidth Width;
            ByteOrder Order;
            TargetArch Arch;
            TargetOS OS;
            TargetBackend Backend;
            bool AllowsCVariadic;
            std::string AbiEnvironment;
            std::vector<std::string> AbiFlags;
            std::string Cpu;
            std::vector<std::string> MachineFeatures;
            std::vector<std::string> EnabledFeatures;
    };
} // namespace ink::target

#endif
