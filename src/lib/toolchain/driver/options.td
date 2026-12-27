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
defm AbiEnvironment : LongValue<"abi-env", "env", "Target ABI environment">;
let Flags = [Repeatable] in defm AbiFlag : LongValue<"abi-flag", "flag", "Target ABI flag">;
def Optimize : JoinedOrSeparate<["-"], "O">, MetaVarName<"level">, HelpText<"Optimization level">;
def Output : Separate<["-"], "o">, MetaVarName<"path">, HelpText<"Primary output path">;
defm OutputDir : LongValue<"out-dir", "dir", "Directory for other outputs">;
defm Package : LongValue<"package-name", "name", "Package name", "package">;
defm PackageRoot : LongValue<"package-root", "dir", "Package source root (required for multiple inputs, requires --package-name)">;
defm NoCore : LongFlag<"no-core", "Disable automatic loading of std.core">;
defm BootstrapMode : LongValue<"bootstrap-mode", "mode", "Bootstrap standard library build mode">;
defm Sysroot : LongValue<"sysroot", "dir", "Explicit Ink sysroot directory">;
defm Verify : LongFlag<"verify-diagnostics", "Verify inline // expected-* diagnostic markers">;
let Flags = [Repeatable] in defm Limit : LongValue<"config-limit", "K=V", "Override a request config limit">;
let Flags = [Repeatable] in def Allow : Separate<["-"], "A">, MetaVarName<"lint">, HelpText<"Allow lint">;
let Flags = [Repeatable] in def Warn : Separate<["-"], "W">, MetaVarName<"lint">, HelpText<"Warn on lint">;
let Flags = [Repeatable] in def Deny : Separate<["-"], "D">, MetaVarName<"lint">, HelpText<"Deny lint">;
defm ErrorFormat : LongValue<"error-format", "format", "Diagnostic format">;
defm Color : LongValue<"color", "policy", "Color policy">;
defm Help : LongFlag<"help", "Show this help message", "h">;
defm Version : LongFlag<"version", "Show compiler version", "V">;
