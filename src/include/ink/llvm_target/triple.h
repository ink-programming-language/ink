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
        const bool IsRiscV = Arch == TargetArch::RiscV32 || Arch == TargetArch::RiscV64;
        const bool DesktopOnly = OS == TargetOS::Windows || OS == TargetOS::MacOS;
        return !(DesktopOnly && (IsRiscV || !Triple.isLittleEndian()));
    }

    inline TripleAbiEnvironment explicitAbiEnvironmentFromTriple(const llvm::Triple& Triple) noexcept
    {
        switch (Triple.getEnvironment())
        {
        case llvm::Triple::MSVC:
            return {"msvc", false};
        case llvm::Triple::GNU:
            return {"gnu", false};
        case llvm::Triple::Musl:
            return {"musl", false};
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
        if (TripleStr.empty() || Target.arch() == TargetArch::Unknown || Target.backend() != target::TargetBackend::AOT || !Target.abiFlags().empty() || Target.cpu().empty())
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
} // namespace ink::llvm_target

#endif
