// std.platform — Lightweight host platform, CPU architecture, and hardware concurrency queries.

#[abi("C"), linkImport("__ink_os_platform_id")]
private func rtOsPlatformId() -> u32;

#[abi("C"), linkImport("__ink_os_arch_id")]
private func rtOsArchId() -> u32;

#[abi("C"), linkImport("__ink_os_cpu_count")]
private func rtOsCpuCount() -> usize;

public enum Platform {
    case Unknown = 0, Windows = 1, Linux = 2, MacOS = 3;
}

public enum Arch {
    case Unknown = 0, X86_64 = 1, AArch64 = 2, X86 = 3, Arm = 4;
}

public func osPlatform() -> Platform {
    switch (rtOsPlatformId()) {
        case 1: { return Platform.Windows; }
        case 2: { return Platform.Linux; }
        case 3: { return Platform.MacOS; }
        default: { return Platform.Unknown; }
    }
}

public func isWindowsHost() -> bool {
    return osPlatform() == Platform.Windows;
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
    switch (rtOsArchId()) {
        case 1: { return Arch.X86_64; }
        case 2: { return Arch.AArch64; }
        case 3: { return Arch.X86; }
        case 4: { return Arch.Arm; }
        default: { return Arch.Unknown; }
    }
}

public func archName() -> string {
    switch (arch()) {
        case Arch.X86_64: { return "x86_64"; }
        case Arch.AArch64: { return "aarch64"; }
        case Arch.X86: { return "x86"; }
        case Arch.Arm: { return "arm"; }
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
