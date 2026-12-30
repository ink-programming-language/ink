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
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth, DefaultCpu, TripleName) Name,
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
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth, DefaultCpu, TripleName) TargetArch::Name,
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
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth, DefaultCpu, TripleName) \
    case TargetArch::Name:                                                           \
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
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth, DefaultCpu, TripleName) \
    case TargetArch::Name:                                                           \
        return DefaultPointerWidth;
#include "ink/target/target.def"
#undef INK_TARGET_ARCH
        }
        return std::nullopt;
    }

    constexpr std::string_view defaultCpuForArch(TargetArch Arch) noexcept
    {
        switch (Arch)
        {
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth, DefaultCpu, TripleName) \
    case TargetArch::Name:                                                           \
        return DefaultCpu;
#include "ink/target/target.def"
#undef INK_TARGET_ARCH
        }
        return {};
    }

    constexpr std::string_view targetArchTripleName(TargetArch Arch, ByteOrder Order = ByteOrder::LittleEndian) noexcept
    {
        if (Arch == TargetArch::AArch64 && Order == ByteOrder::BigEndian)
        {
            return "aarch64_be";
        }
        switch (Arch)
        {
#define INK_TARGET_ARCH(Name, Spelling, DefaultPointerWidth, DefaultCpu, TripleName) \
    case TargetArch::Name:                                                           \
        return TripleName;
#include "ink/target/target.def"
#undef INK_TARGET_ARCH
        }
        return {};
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

    struct RiscVAbiValidation
    {
            std::string_view ExplicitAbi;
            bool Conflicting = false;
            bool Unsupported = false;
    };

    bool isSupportedRiscVAbiForArch(TargetArch Arch, std::string_view Flag) noexcept;
    bool isRiscVHardFloatDoubleAbiName(std::string_view Flag) noexcept;
    RiscVAbiValidation validateRiscVAbiFlags(TargetArch Arch, std::span<const std::string> AbiFlags) noexcept;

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
            static TargetContext native();

            // An explicit pointer width also permits a target with unknown architecture.
            [[nodiscard]] static std::expected<TargetContext, TargetValidationError> tryCreate(PointerWidth Width, ByteOrder Order, TargetArch Arch = TargetArch::Unknown, TargetOS OS = TargetOS::Unknown, bool SupportsCVariadic = true, TargetContextMetadata Metadata = {});

            // Derive the pointer width from the same table used for explicit-width validation.
            [[nodiscard]] static std::expected<TargetContext, TargetValidationError> tryCreate(TargetArch Arch, TargetOS OS, ByteOrder Order = ByteOrder::LittleEndian, bool SupportsCVariadic = true, TargetContextMetadata Metadata = {});

            TargetArch arch() const noexcept
            {
                return Arch;
            }

            bool isRiscV() const noexcept
            {
                return Arch == TargetArch::RiscV32 || Arch == TargetArch::RiscV64;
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

            std::string_view riscvAbiName() const noexcept;
            bool isRiscVHardFloatDoubleAbi() const noexcept;
            bool supportsCallingConvention(CallingConvention Convention) const noexcept;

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

            std::uint64_t maximumSignedPointerSizeValue() const noexcept
            {
                return Width == PointerWidth::Bits32 ? static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) : static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
            }

            ByteOrder byteOrder() const noexcept
            {
                return Order;
            }

            bool isNativeAbiCompatible() const noexcept;

            // Scalar alignment is a pure function of target attributes, independent of host compiler flags.
            // Windows MSVC x86-32 and RISC-V ILP32 align 64-bit scalars to 8 bytes rather than 4.
            std::uint64_t integerAlignment(std::uint32_t Bits) const noexcept;

            std::uint64_t floatAlignment(std::uint32_t Bits) const noexcept
            {
                return integerAlignment(Bits);
            }

            std::uint64_t maxAlignment() const noexcept;
            bool supportsOverAlignedByValCAbi(std::uint64_t Align) const noexcept;
            bool needsParamStackBytes(CallingConvention Conv) const noexcept;

            // Precondition: callers should verify supportsCallingConvention(Conv) before decorating.
            std::string decorateExternalSymbol(std::string_view RawName, CallingConvention Conv, bool IsFunction, std::uint64_t Win32ParamStackBytes = 0U) const;
            std::string formatTriple() const;

            bool operator==(const TargetContext& Other) const noexcept = default;

        private:
            TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool SupportsCVariadic, TargetContextMetadata Metadata);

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

            static std::vector<std::string> normalizeSortedUnique(std::vector<std::string> Items);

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
