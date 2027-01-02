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

#if (target.os == TargetOS.Windows)
public comptime const CURRENT_PLATFORM: Platform = Platform.Windows;
public comptime const IS_WINDOWS: bool = true;
public comptime const LINE_ENDING: string = "\r\n";
public comptime const PATH_SEPARATOR: char = ';';
public comptime const EXE_SUFFIX: string = ".exe";
public comptime const DLL_PREFIX: string = "";
public comptime const DLL_SUFFIX: string = ".dll";
#elif (target.os == TargetOS.Linux)
public comptime const CURRENT_PLATFORM: Platform = Platform.Linux;
public comptime const IS_WINDOWS: bool = false;
public comptime const LINE_ENDING: string = "\n";
public comptime const PATH_SEPARATOR: char = ':';
public comptime const EXE_SUFFIX: string = "";
public comptime const DLL_PREFIX: string = "lib";
public comptime const DLL_SUFFIX: string = ".so";
#elif (target.os == TargetOS.MacOS)
public comptime const CURRENT_PLATFORM: Platform = Platform.MacOS;
public comptime const IS_WINDOWS: bool = false;
public comptime const LINE_ENDING: string = "\n";
public comptime const PATH_SEPARATOR: char = ':';
public comptime const EXE_SUFFIX: string = "";
public comptime const DLL_PREFIX: string = "lib";
public comptime const DLL_SUFFIX: string = ".dylib";
#else
public comptime const CURRENT_PLATFORM: Platform = Platform.Unknown;
public comptime const IS_WINDOWS: bool = false;
public comptime const LINE_ENDING: string = "\n";
public comptime const PATH_SEPARATOR: char = ':';
public comptime const EXE_SUFFIX: string = "";
public comptime const DLL_PREFIX: string = "lib";
public comptime const DLL_SUFFIX: string = ".so";
#endif

#if (target.arch == TargetArch.X86_64)
public comptime const CURRENT_ARCH: Arch = Arch.X86_64;
#elif (target.arch == TargetArch.AArch64)
public comptime const CURRENT_ARCH: Arch = Arch.AArch64;
#elif (target.arch == TargetArch.X86)
public comptime const CURRENT_ARCH: Arch = Arch.X86;
#elif (target.arch == TargetArch.RiscV32)
public comptime const CURRENT_ARCH: Arch = Arch.RiscV32;
#elif (target.arch == TargetArch.RiscV64)
public comptime const CURRENT_ARCH: Arch = Arch.RiscV64;
#else
public comptime const CURRENT_ARCH: Arch = Arch.Unknown;
#endif

#if (target.pointerWidth == 64)
public comptime const POINTER_BITS: usize = 64;
#else
public comptime const POINTER_BITS: usize = 32;
#endif

public comptime const IS_LITTLE_ENDIAN: bool = true;

public func osPlatform() -> Platform {
    return CURRENT_PLATFORM;
}

public func isWindowsHost() -> bool {
    return IS_WINDOWS;
}

public func isLittleEndian() -> bool {
    return IS_LITTLE_ENDIAN;
}

public func pointerBits() -> usize {
    return POINTER_BITS;
}

public func lineEnding() -> string {
    return LINE_ENDING;
}

public func pathSeparator() -> char {
    return PATH_SEPARATOR;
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
    return CURRENT_ARCH;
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
    return EXE_SUFFIX;
}

public func dllPrefix() -> string {
    return DLL_PREFIX;
}

public func dllSuffix() -> string {
    return DLL_SUFFIX;
}

public func cpuCount() -> usize {
    return rtOsCpuCount();
}
