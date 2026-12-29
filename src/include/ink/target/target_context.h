#ifndef INK_TARGET_TARGET_CONTEXT_H
#define INK_TARGET_TARGET_CONTEXT_H

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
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
    inline constexpr std::uint32_t BitsPerByte = std::numeric_limits<std::uint8_t>::digits;

    constexpr std::uint64_t bytesForBits(std::uint32_t Bits) noexcept
    {
        return (static_cast<std::uint64_t>(Bits) + BitsPerByte - 1U) / BitsPerByte;
    }

    enum class ByteOrder : std::uint8_t
    {
#define INK_BYTE_ORDER(Name, Spelling) Name,
#include "ink/target/target.def"
#undef INK_BYTE_ORDER
    };

    enum class PointerWidth : std::uint8_t
    {
        Bits32 = 32,
        Bits64 = 64,
    };

    enum class TargetArch : std::uint8_t
    {
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth) Name,
#include "ink/target/target.def"
#undef INK_TARGET_ARCH
    };

    enum class TargetOS : std::uint8_t
    {
#define INK_TARGET_OS(Name, Spelling) Name,
#include "ink/target/target.def"
#undef INK_TARGET_OS
    };

    enum class TargetBackend : std::uint8_t
    {
#define INK_TARGET_BACKEND(Name, Spelling) Name,
#include "ink/target/target.def"
#undef INK_TARGET_BACKEND
    };

    enum class CallingConvention : std::uint8_t
    {
#define INK_CALLING_CONVENTION(Name, Spelling) Name,
#include "ink/target/target.def"
#undef INK_CALLING_CONVENTION
    };

    enum class TargetValidationError : std::uint8_t
    {
        InvalidPointerWidth,
        ArchPointerWidthMismatch,
        InvalidArchitecture,
        InvalidOS,
        InvalidByteOrder,
        InvalidBackend,
        InvalidAbiEnvironment,
    };

    constexpr auto allTargetOSes() noexcept
    {
        return std::array{
#define INK_TARGET_OS(Name, Spelling) TargetOS::Name,
#include "ink/target/target.def"
#undef INK_TARGET_OS
        };
    }

    constexpr auto allTargetArches() noexcept
    {
        return std::array{
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth) TargetArch::Name,
#include "ink/target/target.def"
#undef INK_TARGET_ARCH
        };
    }

    constexpr auto allTargetBackends() noexcept
    {
        return std::array{
#define INK_TARGET_BACKEND(Name, Spelling) TargetBackend::Name,
#include "ink/target/target.def"
#undef INK_TARGET_BACKEND
        };
    }

    constexpr auto allByteOrders() noexcept
    {
        return std::array{
#define INK_BYTE_ORDER(Name, Spelling) ByteOrder::Name,
#include "ink/target/target.def"
#undef INK_BYTE_ORDER
        };
    }

    constexpr auto allCallingConventions() noexcept
    {
        return std::array{
#define INK_CALLING_CONVENTION(Name, Spelling) CallingConvention::Name,
#include "ink/target/target.def"
#undef INK_CALLING_CONVENTION
        };
    }

    // Canonical enum names are part of the preprocessor language grammar and .inkmeta target digest contract.
    constexpr std::string_view targetOSName(TargetOS OS) noexcept
    {
        switch (OS)
        {
#define INK_TARGET_OS(Name, Spelling) \
    case TargetOS::Name:              \
        return Spelling;
#include "ink/target/target.def"
#undef INK_TARGET_OS
        }
        return "Unknown";
    }

    constexpr std::string_view targetArchName(TargetArch Arch) noexcept
    {
        switch (Arch)
        {
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth) \
    case TargetArch::Name:                                   \
        return Spelling;
#include "ink/target/target.def"
#undef INK_TARGET_ARCH
        }
        return "Unknown";
    }

    constexpr std::string_view targetBackendName(TargetBackend Backend) noexcept
    {
        switch (Backend)
        {
#define INK_TARGET_BACKEND(Name, Spelling) \
    case TargetBackend::Name:              \
        return Spelling;
#include "ink/target/target.def"
#undef INK_TARGET_BACKEND
        }
        return "AOT";
    }

    constexpr std::string_view byteOrderName(ByteOrder Order) noexcept
    {
        switch (Order)
        {
#define INK_BYTE_ORDER(Name, Spelling) \
    case ByteOrder::Name:              \
        return Spelling;
#include "ink/target/target.def"
#undef INK_BYTE_ORDER
        }
        return "LittleEndian";
    }

    constexpr std::string_view callingConventionName(CallingConvention Convention) noexcept
    {
        switch (Convention)
        {
#define INK_CALLING_CONVENTION(Name, Spelling) \
    case CallingConvention::Name:              \
        return Spelling;
#include "ink/target/target.def"
#undef INK_CALLING_CONVENTION
        }
        return "Ink";
    }

    constexpr std::optional<PointerWidth> defaultPointerWidth(TargetArch Arch) noexcept
    {
        switch (Arch)
        {
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth) \
    case TargetArch::Name:                                   \
        return DefaultPointerWidth;
#include "ink/target/target.def"
#undef INK_TARGET_ARCH
        }
        return std::nullopt;
    }

    constexpr bool isValidPointerWidth(PointerWidth Width) noexcept
    {
        return Width == PointerWidth::Bits32 || Width == PointerWidth::Bits64;
    }

    inline constexpr std::string_view MsvcAbiEnvironment = "msvc";
    inline constexpr std::string_view GnuAbiEnvironment = "gnu";
    inline constexpr std::string_view MuslAbiEnvironment = "musl";

    constexpr std::string_view defaultAbiEnvironmentForOS(TargetOS OS) noexcept
    {
        switch (OS)
        {
        case TargetOS::Windows:
            return MsvcAbiEnvironment;
        case TargetOS::Linux:
            return GnuAbiEnvironment;
        default:
            return {};
        }
    }

    constexpr bool isValidAbiEnvironmentForOS(TargetOS OS, std::string_view Env) noexcept
    {
        switch (OS)
        {
        case TargetOS::Windows:
            return Env == MsvcAbiEnvironment || Env == GnuAbiEnvironment;
        case TargetOS::Linux:
            return Env == GnuAbiEnvironment || Env == MuslAbiEnvironment;
        case TargetOS::MacOS:
        case TargetOS::None:
            return Env.empty();
        default:
            return false;
        }
    }

    constexpr std::string_view defaultCpuForArch(TargetArch Arch) noexcept
    {
        switch (Arch)
        {
        case TargetArch::X86_64:
            return "x86-64";
        case TargetArch::X86:
            return "pentium4";
        case TargetArch::AArch64:
            return "generic";
        case TargetArch::RiscV64:
            return "generic-rv64";
        case TargetArch::RiscV32:
            return "generic-rv32";
        case TargetArch::Unknown:
            return {};
        }
        return {};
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
            // Minimal LLVM-free host baseline: carries host pointer width, byte order, arch, OS, ABI environment, and default CPU,
            // leaving EnabledFeatures empty. Callers needing full LLVM CPU default feature sets must resolve via TargetSpecResolver::resolve({}).
            static TargetContext native()
            {
                static_assert(validate(hostPointerWidth(), hostByteOrder(), hostArch(), hostOS(), TargetBackend::AOT, hostAbiEnvironment()).has_value());
                TargetContextMetadata Metadata;
                Metadata.AbiEnvironment = std::string(hostAbiEnvironment());
                Metadata.Cpu = std::string(defaultCpuForArch(hostArch()));
                return TargetContext(hostPointerWidth(), hostByteOrder(), hostArch(), hostOS(), true, std::move(Metadata));
            }

            // An explicit pointer width also permits a target with unknown architecture.
            [[nodiscard]] static std::expected<TargetContext, TargetValidationError> tryCreate(PointerWidth Width, ByteOrder Order, TargetArch Arch = TargetArch::Unknown, TargetOS OS = TargetOS::Unknown, bool SupportsCVariadic = true, TargetContextMetadata Metadata = {})
            {
                if (const auto Result = validate(Width, Order, Arch, OS, Metadata.Backend, Metadata.AbiEnvironment); !Result)
                {
                    return std::unexpected(Result.error());
                }
                return TargetContext(Width, Order, Arch, OS, SupportsCVariadic, std::move(Metadata));
            }

            // Derive the pointer width from the same table used for explicit-width validation.
            [[nodiscard]] static std::expected<TargetContext, TargetValidationError> tryCreate(TargetArch Arch, TargetOS OS, ByteOrder Order = ByteOrder::LittleEndian, bool SupportsCVariadic = true, TargetContextMetadata Metadata = {})
            {
                const auto Width = defaultPointerWidth(Arch);
                if (!Width)
                {
                    return std::unexpected(Arch == TargetArch::Unknown ? TargetValidationError::InvalidPointerWidth : TargetValidationError::InvalidArchitecture);
                }
                return tryCreate(*Width, Order, Arch, OS, SupportsCVariadic, std::move(Metadata));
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
                return AllowsCVariadic;
            }

            std::uint32_t cIntBitWidth() const noexcept
            {
                return 32U;
            }

            std::size_t cIntByteWidth() const noexcept
            {
                return static_cast<std::size_t>(cIntBitWidth() / BitsPerByte);
            }

            static constexpr bool isVariadicCapableCallingConvention(CallingConvention Convention) noexcept
            {
                return Convention == CallingConvention::DefaultC || Convention == CallingConvention::CDecl;
            }

            std::string_view riscvAbiName() const noexcept
            {
                if ((Arch != TargetArch::RiscV32 && Arch != TargetArch::RiscV64) || Order != ByteOrder::LittleEndian)
                {
                    return {};
                }
                const bool Is64 = (Arch == TargetArch::RiscV64);
                std::string_view Explicit;
                for (const std::string& Flag : AbiFlags)
                {
                    if (Flag == "ilp32" || Flag == "ilp32d" || Flag == "ilp32f" || Flag == "ilp32e" || Flag == "lp64" || Flag == "lp64d" || Flag == "lp64f" || Flag == "lp64q")
                    {
                        if (!Explicit.empty() && Explicit != Flag)
                        {
                            return {};
                        }
                        Explicit = Flag;
                    }
                }
                if (!Explicit.empty())
                {
                    if (Is64)
                    {
                        return (Explicit == "lp64" || Explicit == "lp64d") ? Explicit : std::string_view{};
                    }
                    return (Explicit == "ilp32" || Explicit == "ilp32d") ? Explicit : std::string_view{};
                }
                const bool HasDoubleFloat = std::ranges::contains(EnabledFeatures, "d");
                if (Is64)
                {
                    return HasDoubleFloat ? "lp64d" : "lp64";
                }
                return HasDoubleFloat ? "ilp32d" : "ilp32";
            }

            bool isRiscVHardFloatDoubleAbi() const noexcept
            {
                const std::string_view Abi = riscvAbiName();
                return Abi == "ilp32d" || Abi == "lp64d";
            }

            bool supportsCallingConvention(CallingConvention Convention) const noexcept
            {
                if (Arch == TargetArch::RiscV32 || Arch == TargetArch::RiscV64)
                {
                    if (Convention == CallingConvention::Ink)
                    {
                        return true;
                    }
                    if (Convention == CallingConvention::DefaultC)
                    {
                        return !riscvAbiName().empty();
                    }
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
                return static_cast<std::size_t>(Width) / BitsPerByte;
            }

            std::uint64_t pointerAlignment() const noexcept
            {
                return static_cast<std::uint64_t>(pointerByteWidth());
            }

            std::size_t functionPointerByteWidth() const noexcept
            {
                return pointerByteWidth();
            }

            std::uint64_t functionPointerAlignment() const noexcept
            {
                return static_cast<std::uint64_t>(functionPointerByteWidth());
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
                return Arch != TargetArch::Unknown && OS != TargetOS::Unknown && Width == hostPointerWidth() && Order == hostByteOrder() && Arch == hostArch() && OS == hostOS() && Backend == TargetBackend::AOT && AbiEnvironment == hostAbiEnvironment() && AbiFlags.empty();
            }

            // Scalar alignment is a pure function of target attributes, independent of host compiler flags.
            // Windows MSVC x86-32 and RISC-V ILP32 align 64-bit scalars to 8 bytes rather than 4.
            std::uint64_t integerAlignment(std::uint32_t Bits) const noexcept
            {
                if (Bits == 0U)
                {
                    return 1U;
                }
                const std::uint64_t Bytes = bytesForBits(Bits);
                std::uint64_t Maximum = Width == PointerWidth::Bits64 ? 16U : static_cast<std::uint64_t>(pointerByteWidth());
                if (Width == PointerWidth::Bits32 && ((Arch == TargetArch::X86 && OS == TargetOS::Windows) || Arch == TargetArch::RiscV32))
                {
                    Maximum = 8U;
                }
                return std::min(std::bit_ceil(Bytes), Maximum);
            }

            std::uint64_t floatAlignment(std::uint32_t Bits) const noexcept
            {
                return integerAlignment(Bits);
            }

            std::uint64_t maxAlignment() const noexcept
            {
                static constexpr std::uint64_t CoffMaxAlignment = 8192U;
                static constexpr std::uint64_t MachOMaxAlignment = std::uint64_t{1U} << 28U;
                static constexpr std::uint64_t Elf32MaxAlignment = std::uint64_t{1U} << 28U;
                static constexpr std::uint64_t Elf64MaxAlignment = std::uint64_t{1U} << 29U;
                if (OS == TargetOS::Windows)
                {
                    return CoffMaxAlignment;
                }
                if (OS == TargetOS::MacOS)
                {
                    return MachOMaxAlignment;
                }
                return Width == PointerWidth::Bits32 ? Elf32MaxAlignment : Elf64MaxAlignment;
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

            bool needsParamStackBytes(CallingConvention Conv) const noexcept
            {
                if (OS != TargetOS::Windows)
                {
                    return false;
                }
                if (Conv == CallingConvention::VectorCall)
                {
                    return Arch == TargetArch::X86 || Arch == TargetArch::X86_64;
                }
                return Arch == TargetArch::X86 && (Conv == CallingConvention::StdCall || Conv == CallingConvention::FastCall);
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
                    std::string Result;
                    Result.reserve(RawName.size() + 1U);
                    Result.push_back('_');
                    Result.append(RawName);
                    return Result;
                }
                if (IsFunction && needsParamStackBytes(Conv))
                {
                    const std::string Suffix = std::to_string(Win32ParamStackBytes);
                    std::string Result;
                    Result.reserve(RawName.size() + Suffix.size() + 2U);
                    if (Conv != CallingConvention::VectorCall)
                    {
                        Result.push_back(Conv == CallingConvention::StdCall ? '_' : '@');
                    }
                    Result.append(RawName);
                    Result.append(Conv == CallingConvention::VectorCall ? "@@" : "@");
                    Result.append(Suffix);
                    return Result;
                }
                return std::string(RawName);
            }

            bool operator==(const TargetContext& Other) const noexcept = default;

        private:
            TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool SupportsCVariadic, TargetContextMetadata Metadata)
                : Width(Width),
                  Order(Order),
                  Arch(Arch),
                  OS(OS),
                  Backend(Metadata.Backend),
                  AllowsCVariadic(false),
                  AbiEnvironment(std::move(Metadata.AbiEnvironment)),
                  AbiFlags(normalizeSortedUnique(std::move(Metadata.AbiFlags))),
                  Cpu(std::move(Metadata.Cpu)),
                  MachineFeatures(std::move(Metadata.MachineFeatures)),
                  EnabledFeatures(normalizeSortedUnique(std::move(Metadata.EnabledFeatures)))
            {
                AllowsCVariadic = SupportsCVariadic && supportsCallingConvention(CallingConvention::DefaultC);
            }

            static constexpr std::expected<void, TargetValidationError> validate(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, TargetBackend Backend, std::string_view AbiEnvironment = {}) noexcept
            {
                if (!isValidPointerWidth(Width))
                {
                    return std::unexpected(TargetValidationError::InvalidPointerWidth);
                }
                if (!std::ranges::contains(allTargetArches(), Arch))
                {
                    return std::unexpected(TargetValidationError::InvalidArchitecture);
                }
                if (const auto ExpectedWidth = defaultPointerWidth(Arch); ExpectedWidth && Width != *ExpectedWidth)
                {
                    return std::unexpected(TargetValidationError::ArchPointerWidthMismatch);
                }
                if (!std::ranges::contains(allTargetOSes(), OS))
                {
                    return std::unexpected(TargetValidationError::InvalidOS);
                }
                if (!std::ranges::contains(allByteOrders(), Order))
                {
                    return std::unexpected(TargetValidationError::InvalidByteOrder);
                }
                if (!std::ranges::contains(allTargetBackends(), Backend))
                {
                    return std::unexpected(TargetValidationError::InvalidBackend);
                }
                if (!AbiEnvironment.empty() && !isValidAbiEnvironmentForOS(OS, AbiEnvironment))
                {
                    return std::unexpected(TargetValidationError::InvalidAbiEnvironment);
                }
                return {};
            }

            static constexpr PointerWidth hostPointerWidth() noexcept
            {
                constexpr auto Width = static_cast<PointerWidth>(sizeof(void*) * BitsPerByte);
                static_assert(isValidPointerWidth(Width));
                return Width;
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

            static constexpr std::string_view hostAbiEnvironment() noexcept
            {
#if defined(_WIN32)
#if defined(_MSC_VER)
                return MsvcAbiEnvironment;
#else
                return GnuAbiEnvironment;
#endif
#elif defined(__linux__) && !defined(__ANDROID__)
#if defined(__GLIBC__)
                return GnuAbiEnvironment;
#else
                return MuslAbiEnvironment;
#endif
#else
                return {};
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
