include "llvm/Option/OptParser.td"

def Repeatable : OptionFlag;

// The canonical spelling takes a separate value. The joined and alternate
// spellings produce the same option ID and preserve the original value.
multiclass LongValue<string name, string param, string help, string alt = ""> {
    def NAME : Separate<["--"], name>, MetaVarName<param>, HelpText<help>;
    def : Joined<["--"], name # "=">, Alias<!cast<Option>(NAME)>;
    if !ne(alt, "") then {
        def : Separate<["--"], alt>, Alias<!cast<Option>(NAME)>;
        def : Joined<["--"], alt # "=">, Alias<!cast<Option>(NAME)>;
    }
}

// Recognize a value attached to a flag so the driver can issue a precise
// diagnostic for --help=... and other known switches.
multiclass LongFlag<string name, string help, string shortName = ""> {
    def NAME : Flag<["--"], name>, HelpText<help>;
    def : Joined<["--"], name # "=">, Alias<!cast<Option>(NAME)>;
    if !ne(shortName, "") then
        def : Flag<["-"], shortName>, Alias<!cast<Option>(NAME)>;
}

let Flags = [Repeatable] in defm Emit : LongValue<"emit", "kinds", "Comma-separated outputs">;
defm Crate : LongValue<"crate-type", "type", "Output kind">;
defm Target : LongValue<"target", "triple", "Target triple">;
defm Cpu : LongValue<"target-cpu", "cpu", "Target CPU", "cpu">;
let Flags = [Repeatable] in defm TargetFeature : LongValue<"target-feature", "features", "Comma-separated machine features, e.g. +avx2,-fma">;
let Flags = [Repeatable] in defm Feature : LongValue<"feature", "name", "User feature, optionally followed by =true or =false">;
let Flags = [Repeatable] in defm Config : LongValue<"config", "K=V", "Preprocessor config override">;
defm BuildMode : LongValue<"build-mode", "mode", "Build mode (debug or release)">;
defm InkVersion : LongValue<"ink-version", "semver", "Override ink.version">;
defm AbiEnvironment : LongValue<"abi-env", "env", "Target ABI environment">;
let Flags = [Repeatable] in defm AbiFlag : LongValue<"abi-flag", "flag", "Target ABI flag">;
def Optimize : JoinedOrSeparate<["-"], "O">, MetaVarName<"level">, HelpText<"Optimization level">;
def DebugShort : Flag<["-"], "g">, HelpText<"Emit full debug info">;
defm DebugInfo : LongValue<"debug-info", "level", "Debug info level (none, line-tables, full)">;
defm RelocModel : LongValue<"reloc-model", "model", "Relocation model">;
defm CodeModel : LongValue<"code-model", "model", "Code model">;
def Output : Separate<["-"], "o">, MetaVarName<"path">, HelpText<"Primary output path">;
defm OutputDir : LongValue<"out-dir", "dir", "Directory for other outputs">;
defm OutputInkMeta : LongValue<"output-inkmeta", "path", "Explicit .inkmeta output path">;
defm NoIncremental : LongFlag<"no-incremental", "Disable same-package incremental reuse">;
defm Package : LongValue<"package-name", "name", "Package name", "package">;
defm PackageVersion : LongValue<"package-version", "semver", "Package semantic version">;
defm PackageRoot : LongValue<"package-root", "dir", "Package source root (required for multiple inputs, requires --package-name)">;
let Flags = [Repeatable] in defm Extern : LongValue<"extern", "PKG=PATH", "Direct dependency .inkmeta">;
let Flags = [Repeatable] in defm ExternTransitive : LongValue<"extern-transitive", "PKG=PATH", "Transitive dependency .inkmeta">;
let Flags = [Repeatable] in defm ResourceRoot : LongValue<"resource-root", "PKG=DIR", "Resource root for dependency compile-time readFile">;
let Flags = [Repeatable] in def SearchDir : JoinedOrSeparate<["-"], "L">, MetaVarName<"dir">, HelpText<"Additional search path ([KIND=]DIR)">;
let Flags = [Repeatable] in def LinkLib : JoinedOrSeparate<["-"], "l">, MetaVarName<"lib">, HelpText<"Native link library ([KIND=]NAME)">;
defm NoCore : LongFlag<"no-core", "Disable automatic loading of std.core">;
defm BootstrapMode : LongValue<"bootstrap-mode", "mode", "Bootstrap standard library build mode">;
defm Sysroot : LongValue<"sysroot", "dir", "Explicit Ink sysroot directory">;
defm NativeToolchain : LongValue<"native-toolchain", "path", "Native toolchain specification path">;
defm Linker : LongValue<"linker", "choice", "Linker choice (lld, system, or path)">;
let Flags = [Repeatable] in defm LinkArg : LongValue<"link-arg", "arg", "Pass raw argument to native linker">;
defm AllowComptimeAbsIo : LongFlag<"allow-comptime-abs-io", "Allow compile-time absolute path I/O">;
defm AllowComptimeOutsideIo : LongFlag<"allow-comptime-outside-io", "Allow compile-time file I/O outside package root">;
defm ComptimeMaxSteps : LongValue<"comptime-max-steps", "N", "Override compile-time evaluation step limit">;
defm ComptimeMaxCallDepth : LongValue<"comptime-max-call-depth", "N", "Override compile-time call depth limit">;
defm ComptimeMaxHeapBytes : LongValue<"comptime-max-heap-bytes", "N", "Override compile-time heap byte limit">;
defm ComptimeMaxHeapSlots : LongValue<"comptime-max-heap-slots", "N", "Override compile-time heap slot limit">;
defm TemplateMaxDepth : LongValue<"template-max-depth", "N", "Override template instantiation depth limit">;
defm PreprocMaxDepth : LongValue<"preproc-max-depth", "N", "Override preprocessor nesting depth limit">;
defm ParserMaxDepth : LongValue<"parser-max-depth", "N", "Override parser nesting depth limit">;
defm Verbose : LongFlag<"verbose", "Enable verbose logging", "v">;
defm LogFile : LongValue<"log-file", "path", "Write logs and timings to file">;
defm TimePasses : LongFlag<"time-passes", "Report elapsed time for compilation phases">;
defm Verify : LongFlag<"verify-diagnostics", "Verify inline // expected-* diagnostic markers">;
let Flags = [Repeatable] in defm Limit : LongValue<"config-limit", "K=V", "Override a request config limit">;
let Flags = [Repeatable] in def Allow : Separate<["-"], "A">, MetaVarName<"lint">, HelpText<"Allow lint">;
let Flags = [Repeatable] in def Warn : Separate<["-"], "W">, MetaVarName<"lint">, HelpText<"Warn on lint">;
let Flags = [Repeatable] in def Deny : Separate<["-"], "D">, MetaVarName<"lint">, HelpText<"Deny lint">;
defm ErrorFormat : LongValue<"error-format", "format", "Diagnostic format">;
defm Color : LongValue<"color", "policy", "Color policy">;
defm Help : LongFlag<"help", "Show this help message", "h">;
defm Version : LongFlag<"version", "Show compiler version", "V">;
