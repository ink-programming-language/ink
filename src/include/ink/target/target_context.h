#ifndef INK_TARGET_TARGET_CONTEXT_H
#define INK_TARGET_TARGET_CONTEXT_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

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
        InkVM,
    };

    enum class TargetOS : std::uint8_t
    {
        Unknown,
        Windows,
        Linux,
        MacOS,
        None,
    };

    enum class CallingConvention : std::uint8_t
    {
        DefaultC,
        CDecl,
        StdCall,
        FastCall,
        VectorCall,
    };

    class TargetContext final
    {
        public:
            constexpr TargetContext(PointerWidth Width, ByteOrder Order) noexcept
                : TargetContext(Width, Order, TargetArch::Unknown, TargetOS::Unknown, false, true)
            {
            }

            constexpr TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool SupportsCVariadic = true) noexcept
                : TargetContext(Width, Order, Arch, OS, false, SupportsCVariadic)
            {
            }

            static constexpr TargetContext inkVM() noexcept
            {
                return TargetContext(PointerWidth::Bits64, ByteOrder::LittleEndian, TargetArch::InkVM, TargetOS::None, false, false);
            }

            static TargetContext native() noexcept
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
                return TargetContext(NativePointerWidth, FirstByte == 1 ? ByteOrder::LittleEndian : ByteOrder::BigEndian, NativeArch, NativeOS, true, true);
            }

            constexpr TargetArch arch() const noexcept
            {
                return Arch;
            }

            constexpr TargetOS os() const noexcept
            {
                return OS;
            }

            constexpr bool supportsCVariadic() const noexcept
            {
                return SupportsCVariadic;
            }

            constexpr std::uint32_t cIntBitWidth() const noexcept
            {
                return NativeAbiCompatible ? static_cast<std::uint32_t>(sizeof(int) * 8U) : 32U;
            }

            constexpr std::size_t cIntByteWidth() const noexcept
            {
                return static_cast<std::size_t>(cIntBitWidth() / 8U);
            }

            static constexpr bool isVariadicCapableCallingConvention(CallingConvention Convention) noexcept
            {
                return Convention == CallingConvention::DefaultC || Convention == CallingConvention::CDecl;
            }

            constexpr bool supportsCallingConvention(CallingConvention Convention) const noexcept
            {
                switch (Convention)
                {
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

            constexpr bool supportsVariadicCallingConvention(CallingConvention Convention) const noexcept
            {
                return SupportsCVariadic && isVariadicCapableCallingConvention(Convention) && supportsCallingConvention(Convention);
            }

            constexpr PointerWidth pointerWidth() const noexcept
            {
                return Width;
            }

            constexpr std::size_t pointerByteWidth() const noexcept
            {
                return static_cast<std::size_t>(Width) / 8U;
            }

            constexpr std::uint64_t pointerAlignment() const noexcept
            {
                return NativeAbiCompatible ? alignof(void*) : static_cast<std::uint64_t>(pointerByteWidth());
            }

            constexpr std::size_t functionPointerByteWidth() const noexcept
            {
                return NativeAbiCompatible ? sizeof(void (*)()) : pointerByteWidth();
            }

            constexpr std::uint64_t functionPointerAlignment() const noexcept
            {
                return NativeAbiCompatible ? alignof(void (*)()) : static_cast<std::uint64_t>(functionPointerByteWidth());
            }

            constexpr std::uint64_t maximumPointerSizeValue() const noexcept
            {
                return Width == PointerWidth::Bits32 ? std::numeric_limits<std::uint32_t>::max() : std::numeric_limits<std::uint64_t>::max();
            }

            constexpr ByteOrder byteOrder() const noexcept
            {
                return Order;
            }

            constexpr bool isNativeAbiCompatible() const noexcept
            {
                return NativeAbiCompatible;
            }

            // Native scalar alignment is part of the target ABI, independent of
            // pointer width. Wide integers follow the supported LLVM native targets.
            constexpr std::uint64_t integerAlignment(std::uint32_t Bits) const noexcept
            {
                const std::uint64_t Bytes = (static_cast<std::uint64_t>(Bits) + 7) / 8;
                if (NativeAbiCompatible && Bits > 32 && Bits <= 64)
                {
                    return alignof(std::uint64_t);
                }
                const std::uint64_t Maximum = Width == PointerWidth::Bits64 ? 16 : pointerByteWidth();
                std::uint64_t Alignment = 1;
                while (Alignment < Bytes && Alignment < Maximum)
                {
                    Alignment *= 2;
                }
                return Alignment;
            }

            constexpr std::uint64_t floatAlignment(std::uint32_t Bits) const noexcept
            {
                return NativeAbiCompatible && Bits == 64 ? alignof(double) : NativeAbiCompatible && Bits == 32 ? alignof(float)
                                                                                                               : integerAlignment(Bits);
            }

            constexpr bool operator==(const TargetContext& Other) const noexcept
            {
                return Width == Other.Width && Order == Other.Order && Arch == Other.Arch && OS == Other.OS && NativeAbiCompatible == Other.NativeAbiCompatible && SupportsCVariadic == Other.SupportsCVariadic;
            }

            constexpr bool operator!=(const TargetContext& Other) const noexcept
            {
                return !(*this == Other);
            }

        private:
            constexpr TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool NativeAbiCompatible, bool SupportsCVariadic) noexcept
                : Width(Width),
                  Order(Order),
                  Arch(Arch),
                  OS(OS),
                  NativeAbiCompatible(NativeAbiCompatible),
                  SupportsCVariadic(SupportsCVariadic)
            {
            }

            PointerWidth Width;
            ByteOrder Order;
            TargetArch Arch;
            TargetOS OS;
            bool NativeAbiCompatible;
            bool SupportsCVariadic;
    };
} // namespace ink::target

#endif
