#ifndef INK_LLVM_TARGET_TRIPLE_H
#define INK_LLVM_TARGET_TRIPLE_H

#include "ink/target/target_context.h"

#include <llvm/TargetParser/Triple.h>

namespace ink::llvm_target
{
    using target::TargetArch;
    using target::TargetOS;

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
} // namespace ink::llvm_target

#endif
