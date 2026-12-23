#ifndef INK_TARGET_TARGET_CONTEXT_H
#define INK_TARGET_TARGET_CONTEXT_H

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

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

    struct TargetContextMetadata
    {
            TargetBackend Backend = TargetBackend::AOT;
            std::string AbiEnvironment;
            std::vector<std::string> AbiFlags;
            std::string Cpu;
            std::vector<std::string> MachineFeatures;
            std::vector<std::string> EnabledFeatures;
    };

    class TargetContext final
    {
        public:
            TargetContext(PointerWidth Width, ByteOrder Order)
                : TargetContext(Width, Order, TargetArch::Unknown, TargetOS::Unknown, false, true, {})
            {
            }

            TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool SupportsCVariadic = true)
                : TargetContext(Width, Order, Arch, OS, false, SupportsCVariadic, {})
            {
            }

            TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool SupportsCVariadic, TargetContextMetadata Metadata)
                : TargetContext(Width, Order, Arch, OS, false, SupportsCVariadic, std::move(Metadata))
            {
            }

            static TargetContext native()
            {
                static_assert(sizeof(void*) == 4 || sizeof(void*) == 8);
                const PointerWidth NativePointerWidth = sizeof(void*) == 4 ? PointerWidth::Bits32 : PointerWidth::Bits64;
                const std::uint16_t NativeValue = 1;
                std::uint8_t FirstByte = 0;
                std::memcpy(&FirstByte, &NativeValue, sizeof(FirstByte));
#if defined(_M_X64) || defined(__x86_64__)
                constexpr TargetArch NativeArch = TargetArch::X86_64;
#elif defined(_M_IX86) || defined(__i386__)
                constexpr TargetArch NativeArch = TargetArch::X86;
#elif defined(_M_ARM64) || defined(__aarch64__)
                constexpr TargetArch NativeArch = TargetArch::AArch64;
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 64)
                constexpr TargetArch NativeArch = TargetArch::RiscV64;
#elif defined(__riscv) && defined(__riscv_xlen) && (__riscv_xlen == 32)
                constexpr TargetArch NativeArch = TargetArch::RiscV32;
#else
                constexpr TargetArch NativeArch = TargetArch::Unknown;
#endif
#if defined(_WIN32)
                constexpr TargetOS NativeOS = TargetOS::Windows;
#elif defined(__APPLE__)
                constexpr TargetOS NativeOS = TargetOS::MacOS;
#elif defined(__linux__)
                constexpr TargetOS NativeOS = TargetOS::Linux;
#else
                constexpr TargetOS NativeOS = TargetOS::Unknown;
#endif
                TargetContextMetadata Metadata;
                Metadata.Backend = TargetBackend::AOT;
#if defined(_WIN32)
#if defined(_MSC_VER)
                Metadata.AbiEnvironment = "msvc";
#else
                Metadata.AbiEnvironment = "gnu";
#endif
#elif defined(__linux__)
#if defined(__GLIBC__)
                Metadata.AbiEnvironment = "gnu";
#else
                Metadata.AbiEnvironment = "musl";
#endif
#endif
                return TargetContext(NativePointerWidth, FirstByte == 1 ? ByteOrder::LittleEndian : ByteOrder::BigEndian, NativeArch, NativeOS, true, true, std::move(Metadata));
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

            std::span<const std::string> abiFlags() const noexcept
            {
                return AbiFlags;
            }

            std::string_view cpu() const noexcept
            {
                return Cpu;
            }

            std::span<const std::string> machineFeatures() const noexcept
            {
                return MachineFeatures;
            }

            std::span<const std::string> enabledFeatures() const noexcept
            {
                return EnabledFeatures;
            }

            bool supportsCVariadic() const noexcept
            {
                return SupportsCVariadic;
            }

            std::uint32_t cIntBitWidth() const noexcept
            {
                return NativeAbiCompatible ? static_cast<std::uint32_t>(sizeof(int) * 8U) : 32U;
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
                if (Convention == CallingConvention::Ink)
                {
                    return true;
                }
                if (Backend != TargetBackend::AOT)
                {
                    return false;
                }
                if (Arch == TargetArch::RiscV32 || Arch == TargetArch::RiscV64)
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
                return SupportsCVariadic && isVariadicCapableCallingConvention(Convention) && supportsCallingConvention(Convention);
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
                return NativeAbiCompatible ? alignof(void*) : static_cast<std::uint64_t>(pointerByteWidth());
            }

            std::size_t functionPointerByteWidth() const noexcept
            {
                return NativeAbiCompatible ? sizeof(void (*)()) : pointerByteWidth();
            }

            std::uint64_t functionPointerAlignment() const noexcept
            {
                return NativeAbiCompatible ? alignof(void (*)()) : static_cast<std::uint64_t>(functionPointerByteWidth());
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
                return NativeAbiCompatible;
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
                if (NativeAbiCompatible && Bits > 32U && Bits <= 64U)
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
                if (NativeAbiCompatible && Bits == 64U)
                {
                    return alignof(double);
                }
                if (NativeAbiCompatible && Bits == 32U)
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

            std::string decorateExternalSymbol(std::string_view RawName, CallingConvention Conv, bool IsFunction, std::uint64_t Win32ParamStackBytes = 0U) const
            {
                if (Conv == CallingConvention::Ink)
                {
                    return std::string(RawName);
                }
                if (OS == TargetOS::MacOS)
                {
                    std::string Decorated;
                    Decorated.reserve(RawName.size() + 1U);
                    Decorated.push_back('_');
                    Decorated.append(RawName);
                    return Decorated;
                }
                if (OS == TargetOS::Windows && Arch == TargetArch::X86)
                {
                    if (!IsFunction || Conv == CallingConvention::DefaultC || Conv == CallingConvention::CDecl)
                    {
                        std::string Decorated;
                        Decorated.reserve(RawName.size() + 1U);
                        Decorated.push_back('_');
                        Decorated.append(RawName);
                        return Decorated;
                    }
                    if (Conv == CallingConvention::StdCall)
                    {
                        std::string Decorated;
                        Decorated.push_back('_');
                        Decorated.append(RawName);
                        Decorated.push_back('@');
                        Decorated.append(std::to_string(Win32ParamStackBytes));
                        return Decorated;
                    }
                    if (Conv == CallingConvention::FastCall)
                    {
                        std::string Decorated;
                        Decorated.push_back('@');
                        Decorated.append(RawName);
                        Decorated.push_back('@');
                        Decorated.append(std::to_string(Win32ParamStackBytes));
                        return Decorated;
                    }
                    if (Conv == CallingConvention::VectorCall)
                    {
                        std::string Decorated(RawName);
                        Decorated.append("@@");
                        Decorated.append(std::to_string(Win32ParamStackBytes));
                        return Decorated;
                    }
                }
                if (OS == TargetOS::Windows && Arch == TargetArch::X86_64)
                {
                    if (IsFunction && Conv == CallingConvention::VectorCall)
                    {
                        std::string Decorated(RawName);
                        Decorated.append("@@");
                        Decorated.append(std::to_string(Win32ParamStackBytes));
                        return Decorated;
                    }
                    return std::string(RawName);
                }
                return std::string(RawName);
            }

            bool operator==(const TargetContext& Other) const noexcept
            {
                return Width == Other.Width && Order == Other.Order && Arch == Other.Arch && OS == Other.OS && Backend == Other.Backend && NativeAbiCompatible == Other.NativeAbiCompatible && SupportsCVariadic == Other.SupportsCVariadic && AbiEnvironment == Other.AbiEnvironment && AbiFlags == Other.AbiFlags && Cpu == Other.Cpu && MachineFeatures == Other.MachineFeatures && EnabledFeatures == Other.EnabledFeatures;
            }

            bool operator!=(const TargetContext& Other) const noexcept
            {
                return !(*this == Other);
            }

        private:
            static std::vector<std::string> normalizeSortedUnique(std::vector<std::string> Items)
            {
                std::sort(Items.begin(), Items.end());
                Items.erase(std::unique(Items.begin(), Items.end()), Items.end());
                return Items;
            }

            TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool NativeAbiCompatible, bool SupportsCVariadic, TargetContextMetadata Metadata)
                : Width(Width),
                  Order(Order),
                  Arch(Arch),
                  OS(OS),
                  Backend(Metadata.Backend),
                  NativeAbiCompatible(NativeAbiCompatible),
                  SupportsCVariadic(SupportsCVariadic),
                  AbiEnvironment(std::move(Metadata.AbiEnvironment)),
                  AbiFlags(normalizeSortedUnique(std::move(Metadata.AbiFlags))),
                  Cpu(std::move(Metadata.Cpu)),
                  MachineFeatures(std::move(Metadata.MachineFeatures)),
                  EnabledFeatures(normalizeSortedUnique(std::move(Metadata.EnabledFeatures)))
            {
            }

            PointerWidth Width;
            ByteOrder Order;
            TargetArch Arch;
            TargetOS OS;
            TargetBackend Backend;
            bool NativeAbiCompatible;
            bool SupportsCVariadic;
            std::string AbiEnvironment;
            std::vector<std::string> AbiFlags;
            std::string Cpu;
            std::vector<std::string> MachineFeatures;
            std::vector<std::string> EnabledFeatures;
    };
} // namespace ink::target

#endif
