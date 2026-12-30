#include "ink/target/target_context.h"

#include <algorithm>
#include <bit>
#include <utility>

namespace ink::target
{
    namespace
    {
        struct RiscVAbiEntry
        {
                std::string_view Name;
                TargetArch Arch;
                bool Supported;
                bool HardFloatDouble;
        };

        constexpr RiscVAbiEntry RiscVAbis[] = {
            {"ilp32", TargetArch::RiscV32, true, false},
            {"ilp32d", TargetArch::RiscV32, true, true},
            {"ilp32f", TargetArch::RiscV32, false, false},
            {"ilp32e", TargetArch::RiscV32, false, false},
            {"lp64", TargetArch::RiscV64, true, false},
            {"lp64d", TargetArch::RiscV64, true, true},
            {"lp64f", TargetArch::RiscV64, false, false},
            {"lp64q", TargetArch::RiscV64, false, false},
        };

        constexpr const RiscVAbiEntry* findRiscVAbi(std::string_view Flag) noexcept
        {
            for (const auto& Entry : RiscVAbis)
            {
                if (Entry.Name == Flag)
                {
                    return &Entry;
                }
            }
            return nullptr;
        }
    } // namespace

    bool isSupportedRiscVAbiForArch(TargetArch Arch, std::string_view Flag) noexcept
    {
        const auto* Entry = findRiscVAbi(Flag);
        return Entry != nullptr && Entry->Supported && Entry->Arch == Arch;
    }

    bool isRiscVHardFloatDoubleAbiName(std::string_view Flag) noexcept
    {
        const auto* Entry = findRiscVAbi(Flag);
        return Entry != nullptr && Entry->HardFloatDouble;
    }

    RiscVAbiValidation validateRiscVAbiFlags(TargetArch Arch, std::span<const std::string> AbiFlags) noexcept
    {
        if (Arch != TargetArch::RiscV32 && Arch != TargetArch::RiscV64)
        {
            return {};
        }
        RiscVAbiValidation Result;
        for (const std::string& Flag : AbiFlags)
        {
            if (findRiscVAbi(Flag) == nullptr)
            {
                continue;
            }
            if (!Result.ExplicitAbi.empty() && Result.ExplicitAbi != Flag)
            {
                Result.Conflicting = true;
                Result.ExplicitAbi = {};
                return Result;
            }
            Result.ExplicitAbi = Flag;
        }
        if (!Result.ExplicitAbi.empty() && !isSupportedRiscVAbiForArch(Arch, Result.ExplicitAbi))
        {
            Result.Unsupported = true;
        }
        return Result;
    }

    TargetContext TargetContext::native()
    {
        static_assert(validate(hostPointerWidth(), hostByteOrder(), hostArch(), hostOS(), TargetBackend::AOT, hostAbiEnvironment()).has_value());
        TargetContextMetadata Metadata;
        Metadata.AbiEnvironment = std::string(hostAbiEnvironment());
        Metadata.Cpu = std::string(defaultCpuForArch(hostArch()));
        return TargetContext(hostPointerWidth(), hostByteOrder(), hostArch(), hostOS(), true, std::move(Metadata));
    }

    std::expected<TargetContext, TargetValidationError> TargetContext::tryCreate(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool SupportsCVariadic, TargetContextMetadata Metadata)
    {
        if (const auto Result = validate(Width, Order, Arch, OS, Metadata.Backend, Metadata.AbiEnvironment); !Result)
        {
            return std::unexpected(Result.error());
        }
        return TargetContext(Width, Order, Arch, OS, SupportsCVariadic, std::move(Metadata));
    }

    std::expected<TargetContext, TargetValidationError> TargetContext::tryCreate(TargetArch Arch, TargetOS OS, ByteOrder Order, bool SupportsCVariadic, TargetContextMetadata Metadata)
    {
        const auto Width = defaultPointerWidth(Arch);
        if (!Width)
        {
            return std::unexpected(Arch == TargetArch::Unknown ? TargetValidationError::InvalidPointerWidth : TargetValidationError::InvalidArchitecture);
        }
        return tryCreate(*Width, Order, Arch, OS, SupportsCVariadic, std::move(Metadata));
    }

    TargetContext::TargetContext(PointerWidth Width, ByteOrder Order, TargetArch Arch, TargetOS OS, bool SupportsCVariadic, TargetContextMetadata Metadata)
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

    std::string_view TargetContext::riscvAbiName() const noexcept
    {
        if (!isRiscV() || Order != ByteOrder::LittleEndian)
        {
            return {};
        }
        const RiscVAbiValidation Check = validateRiscVAbiFlags(Arch, AbiFlags);
        if (Check.Conflicting || Check.Unsupported)
        {
            return {};
        }
        if (!Check.ExplicitAbi.empty())
        {
            return Check.ExplicitAbi;
        }
        const bool HasDoubleFloat = std::binary_search(EnabledFeatures.begin(), EnabledFeatures.end(), std::string_view("d"));
        if (Arch == TargetArch::RiscV64)
        {
            return HasDoubleFloat ? "lp64d" : "lp64";
        }
        return HasDoubleFloat ? "ilp32d" : "ilp32";
    }

    bool TargetContext::isRiscVHardFloatDoubleAbi() const noexcept
    {
        return isRiscVHardFloatDoubleAbiName(riscvAbiName());
    }

    bool TargetContext::supportsCallingConvention(CallingConvention Convention) const noexcept
    {
        if (isRiscV())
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

    bool TargetContext::isNativeAbiCompatible() const noexcept
    {
        return Arch != TargetArch::Unknown && OS != TargetOS::Unknown && Width == hostPointerWidth() && Order == hostByteOrder() && Arch == hostArch() && OS == hostOS() && Backend == TargetBackend::AOT && AbiEnvironment == hostAbiEnvironment() && AbiFlags.empty();
    }

    std::uint64_t TargetContext::integerAlignment(std::uint32_t Bits) const noexcept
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

    std::uint64_t TargetContext::maxAlignment() const noexcept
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

    bool TargetContext::supportsOverAlignedByValCAbi(std::uint64_t Align) const noexcept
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

    bool TargetContext::needsParamStackBytes(CallingConvention Conv) const noexcept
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

    std::string TargetContext::decorateExternalSymbol(std::string_view RawName, CallingConvention Conv, bool IsFunction, std::uint64_t Win32ParamStackBytes) const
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

    std::string TargetContext::formatTriple() const
    {
        const std::string_view ArchStr = targetArchTripleName(Arch, Order);
        if (ArchStr.empty())
        {
            return {};
        }
        const std::string_view Env = AbiEnvironment.empty() ? defaultAbiEnvironmentForOS(OS) : std::string_view(AbiEnvironment);
        switch (OS)
        {
        case TargetOS::Windows:
            return std::string(ArchStr) + "-pc-windows-" + std::string(Env);
        case TargetOS::MacOS:
            return std::string(ArchStr) + "-apple-darwin";
        case TargetOS::Linux:
            return std::string(ArchStr) + "-unknown-linux-" + std::string(Env);
        case TargetOS::None:
            return std::string(ArchStr) + "-unknown-none-elf";
        case TargetOS::Unknown:
            return {};
        }
        return {};
    }

    std::vector<std::string> TargetContext::normalizeSortedUnique(std::vector<std::string> Items)
    {
        std::sort(Items.begin(), Items.end());
        Items.erase(std::unique(Items.begin(), Items.end()), Items.end());
        return Items;
    }
} // namespace ink::target
