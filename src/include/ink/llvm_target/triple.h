#ifndef INK_LLVM_TARGET_TRIPLE_H
#define INK_LLVM_TARGET_TRIPLE_H

#include "ink/target/target_context.h"

#include <llvm/TargetParser/Triple.h>

#include <string_view>

namespace ink::llvm_target
{
    using target::TargetArch;
    using target::TargetOS;

    struct TripleAbiEnvironment
    {
            std::string_view Explicit;
            bool Unsupported = false;
    };

    inline TargetArch archFromTriple(const llvm::Triple& Triple) noexcept
    {
        switch (Triple.getArch())
        {
        case llvm::Triple::x86_64:
            return TargetArch::X86_64;
        case llvm::Triple::x86:
            return TargetArch::X86;
        case llvm::Triple::aarch64:
        case llvm::Triple::aarch64_be:
            return TargetArch::AArch64;
        case llvm::Triple::riscv64:
            return TargetArch::RiscV64;
        case llvm::Triple::riscv32:
            return TargetArch::RiscV32;
        default:
            return TargetArch::Unknown;
        }
    }

    inline TargetOS osFromTriple(const llvm::Triple& Triple) noexcept
    {
        if (Triple.isOSWindows())
        {
            return TargetOS::Windows;
        }
        if (Triple.isMacOSX())
        {
            return TargetOS::MacOS;
        }
        if (Triple.isOSLinux())
        {
            return TargetOS::Linux;
        }
        if (Triple.getOS() == llvm::Triple::UnknownOS)
        {
            const llvm::StringRef Name = Triple.getOSName();
            return (Name.empty() || Name == "unknown" || Name == "none") ? TargetOS::None : TargetOS::Unknown;
        }
        return TargetOS::Unknown;
    }

    inline bool isSupportedTargetTriple(const llvm::Triple& Triple) noexcept
    {
        const TargetArch Arch = archFromTriple(Triple);
        const TargetOS OS = osFromTriple(Triple);
        if (Arch == TargetArch::Unknown || OS == TargetOS::Unknown)
        {
            return false;
        }
        // An explicit object format may override LLVM's default for the OS.
        // Ink's decoration rules and output suffixes require the platform format.
        if (OS == TargetOS::Windows || OS == TargetOS::MacOS)
        {
            if (!Triple.isLittleEndian() || Arch == TargetArch::RiscV32 || Arch == TargetArch::RiscV64)
            {
                return false;
            }
            return OS == TargetOS::Windows ? Triple.isOSBinFormatCOFF() : Triple.isOSBinFormatMachO();
        }
        return Triple.isOSBinFormatELF();
    }

    inline TripleAbiEnvironment explicitAbiEnvironmentFromTriple(const llvm::Triple& Triple) noexcept
    {
        switch (Triple.getEnvironment())
        {
        case llvm::Triple::MSVC:
            return {target::MsvcAbiEnvironment, false};
        case llvm::Triple::GNU:
            return {target::GnuAbiEnvironment, false};
        case llvm::Triple::Musl:
            return {target::MuslAbiEnvironment, false};
        case llvm::Triple::UnknownEnvironment:
            {
                const llvm::StringRef EnvName = Triple.getEnvironmentName();
                if (EnvName.empty() || EnvName == "unknown")
                {
                    return {{}, false};
                }
                return {{}, true};
            }
        default:
            return {{}, true};
        }
    }

    using target::defaultAbiEnvironmentForOS;
    using target::isValidAbiEnvironmentForOS;

    inline bool matchesTargetTriple(const target::TargetContext& Target, std::string_view TripleStr)
    {
        const bool IsRiscV = Target.arch() == TargetArch::RiscV32 || Target.arch() == TargetArch::RiscV64;
        const bool AllowedAbiFlags = Target.abiFlags().empty() || (IsRiscV && !Target.riscvAbiName().empty());
        if (TripleStr.empty() || Target.arch() == TargetArch::Unknown || Target.backend() != target::TargetBackend::AOT || !AllowedAbiFlags || Target.cpu().empty())
        {
            return false;
        }
        const llvm::Triple Triple(llvm::Triple::normalize(TripleStr));
        if (!isSupportedTargetTriple(Triple) || Target.arch() != archFromTriple(Triple) || Target.os() != osFromTriple(Triple) || (Target.byteOrder() == target::ByteOrder::LittleEndian) != Triple.isLittleEndian())
        {
            return false;
        }
        const TripleAbiEnvironment EnvInfo = explicitAbiEnvironmentFromTriple(Triple);
        if (EnvInfo.Unsupported)
        {
            return false;
        }
        const std::string_view TargetEnv = Target.abiEnvironment();
        if (!isValidAbiEnvironmentForOS(Target.os(), TargetEnv))
        {
            return false;
        }
        if (!EnvInfo.Explicit.empty())
        {
            return TargetEnv == EnvInfo.Explicit;
        }
        return TargetEnv == defaultAbiEnvironmentForOS(Target.os());
    }

    inline std::string canonicalTripleString(const target::TargetContext& Target)
    {
        std::string ArchPart;
        switch (Target.arch())
        {
        case TargetArch::X86_64:
            ArchPart = "x86_64";
            break;
        case TargetArch::X86:
            ArchPart = "i686";
            break;
        case TargetArch::AArch64:
            ArchPart = Target.byteOrder() == target::ByteOrder::BigEndian ? "aarch64_be" : "aarch64";
            break;
        case TargetArch::RiscV64:
            ArchPart = "riscv64";
            break;
        case TargetArch::RiscV32:
            ArchPart = "riscv32";
            break;
        case TargetArch::Unknown:
            return {};
        }

        const std::string_view Env = Target.abiEnvironment().empty() ? defaultAbiEnvironmentForOS(Target.os()) : Target.abiEnvironment();
        std::string Raw;
        switch (Target.os())
        {
        case TargetOS::Windows:
            Raw = ArchPart + "-pc-windows-" + std::string(Env.empty() ? target::MsvcAbiEnvironment : Env);
            break;
        case TargetOS::Linux:
            Raw = ArchPart + "-unknown-linux-" + std::string(Env.empty() ? target::GnuAbiEnvironment : Env);
            break;
        case TargetOS::MacOS:
            Raw = ArchPart + "-apple-darwin";
            break;
        case TargetOS::None:
            Raw = ArchPart + "-unknown-none-elf";
            break;
        case TargetOS::Unknown:
            return {};
        }
        return llvm::Triple::normalize(Raw);
    }
} // namespace ink::llvm_target

#endif
