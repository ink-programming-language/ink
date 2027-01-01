// std.platform — Lightweight host platform, CPU architecture, and hardware concurrency queries.
// OS and architecture are resolved at compile time via target.os / target.arch (zero FFI overhead).

#[abi("C"), linkImport("__ink_os_cpu_count")]
private func rtOsCpuCount() -> usize;

public enum Platform {
    case Unknown = 0, Windows = 1, Linux = 2, MacOS = 3;
}

public enum Arch {
    case Unknown = 0, X86_64 = 1, AArch64 = 2, X86 = 3, Arm = 4, RiscV32 = 5, RiscV64 = 6;
}

public func osPlatform() -> Platform {
    #if (target.os == TargetOS.Windows)
    return Platform.Windows;
    #elif (target.os == TargetOS.Linux)
    return Platform.Linux;
    #elif (target.os == TargetOS.MacOS)
    return Platform.MacOS;
    #else
    return Platform.Unknown;
    #endif
}

public func isWindowsHost() -> bool {
    #if (target.os == TargetOS.Windows)
    return true;
    #else
    return false;
    #endif
}

public func osName() -> string {
    switch (osPlatform()) {
        case Platform.Windows: { return "windows"; }
        case Platform.Linux: { return "linux"; }
        case Platform.MacOS: { return "macos"; }
        case Platform.Unknown: { return "unknown"; }
    }
}

public func osFamily() -> string {
    switch (osPlatform()) {
        case Platform.Windows: { return "windows"; }
        case Platform.Linux, Platform.MacOS: { return "unix"; }
        case Platform.Unknown: { return "unknown"; }
    }
}

public func arch() -> Arch {
    #if (target.arch == TargetArch.X86_64)
    return Arch.X86_64;
    #elif (target.arch == TargetArch.AArch64)
    return Arch.AArch64;
    #elif (target.arch == TargetArch.X86)
    return Arch.X86;
    #elif (target.arch == TargetArch.RiscV32)
    return Arch.RiscV32;
    #elif (target.arch == TargetArch.RiscV64)
    return Arch.RiscV64;
    #else
    return Arch.Unknown;
    #endif
}

public func archName() -> string {
    switch (arch()) {
        case Arch.X86_64: { return "x86_64"; }
        case Arch.AArch64: { return "aarch64"; }
        case Arch.X86: { return "x86"; }
        case Arch.Arm: { return "arm"; }
        case Arch.RiscV32: { return "riscv32"; }
        case Arch.RiscV64: { return "riscv64"; }
        case Arch.Unknown: { return "unknown"; }
    }
}

public func exeSuffix() -> string {
    return if (osPlatform() == Platform.Windows) ".exe" else "";
}

public func dllPrefix() -> string {
    return if (osPlatform() == Platform.Windows) "" else "lib";
}

public func dllSuffix() -> string {
    switch (osPlatform()) {
        case Platform.Windows: { return ".dll"; }
        case Platform.MacOS: { return ".dylib"; }
        default: { return ".so"; }
    }
}

public func cpuCount() -> usize {
    return rtOsCpuCount();
}
