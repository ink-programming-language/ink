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
            return TargetOS::None;
        }
        return TargetOS::Unknown;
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

    inline std::string_view defaultAbiEnvironmentForOS(TargetOS OS) noexcept
    {
        switch (OS)
        {
        case TargetOS::Windows:
            return "msvc";
        case TargetOS::Linux:
            return "gnu";
        default:
            return {};
        }
    }

    inline bool isValidAbiEnvironmentForOS(TargetOS OS, std::string_view Env) noexcept
    {
        switch (OS)
        {
        case TargetOS::Windows:
            return Env == "msvc" || Env == "gnu";
        case TargetOS::Linux:
            return Env == "gnu" || Env == "musl";
        case TargetOS::MacOS:
        case TargetOS::None:
            return Env.empty();
        default:
            return false;
        }
    }

    inline bool matchesTargetTriple(const target::TargetContext& Target, std::string_view TripleStr)
    {
        if (TripleStr.empty() || Target.arch() == TargetArch::Unknown || Target.backend() != target::TargetBackend::AOT || !Target.abiFlags().empty() || Target.cpu().empty())
        {
            return false;
        }
        const llvm::Triple Triple(llvm::Triple::normalize(TripleStr));
        if (Target.arch() != archFromTriple(Triple) || Target.os() != osFromTriple(Triple) || (Target.byteOrder() == target::ByteOrder::LittleEndian) != Triple.isLittleEndian())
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
