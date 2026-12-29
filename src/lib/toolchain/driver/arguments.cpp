#include "ink/toolchain/driver/arguments.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/cli/response_file.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::toolchain::driver
{
    namespace
    {
        using Status = std::expected<void, core::Diagnostic>;

        Status invalid(std::string_view Name, std::string Reason)
        {
            return std::unexpected(cli::invalidOption(Name, std::move(Reason)));
        }

        Status setRequiredPath(std::optional<std::filesystem::path>& Destination, std::string_view Flag, std::string_view Value)
        {
            INK_RETURN_IF(Value.empty(), invalid(Flag, "option requires a value"));
            INK_TRY_ASSIGN(Destination, cli::parsePath(Value, Flag));
            return {};
        }

        std::string buildEmitHelp()
        {
            std::string Help = "Comma-separated outputs:";
            for (const auto& Desc : emitDescriptors())
            {
                if (Desc.Stage != EmitStage::Unsupported)
                {
                    Help.push_back(' ');
                    Help.append(Desc.Name);
                }
            }
            Help.append(" (repeatable)");
            return Help;
        }

        std::string buildCrateHelp()
        {
            std::string Help = "Output kind:";
            for (const auto& Desc : crateDescriptors())
            {
                if (Desc.Supported)
                {
                    Help.push_back(' ');
                    Help.append(Desc.Name);
                }
            }
            return Help;
        }

        std::string buildBootstrapHelp()
        {
            std::string Help = "Bootstrap standard library build mode:";
            for (const auto Mode : {DriverBootstrapMode::BuildingBuiltin, DriverBootstrapMode::BuildingCore, DriverBootstrapMode::BuildingStdConcurrency})
            {
                Help.push_back(' ');
                Help.append(bootstrapModeName(Mode));
            }
            return Help;
        }

        cli::OptionParser buildDriverParser(DriverCompileRequest& Request, cli::CommonOptions& Common)
        {
            cli::OptionParser Parser("Usage: " + std::string(CompilerName) + " [options] <input.ink>...");
            cli::registerCommonOptions(Parser, Common);
            registerTargetSpecOptions(Parser, Request.TargetInput, true);

            CodegenOptionBindings CodegenBindings;
            CodegenBindings.SupportShortDebugFlag = true;
            CodegenBindings.SetOptLevel = [&Request](codegen::CodeGenOptLevel Level)
            {
                Request.OptLevel = Level;
            };
            CodegenBindings.SetDebugInfo = [&Request](codegen::DebugInfoLevel Level)
            {
                Request.DebugInfo = Level;
            };
            CodegenBindings.SetRelocModel = [&Request](codegen::RelocModelKind Model)
            {
                Request.RelocModel = Model;
            };
            CodegenBindings.SetCodeModel = [&Request](codegen::CodeModelKind Model)
            {
                Request.CodeModel = Model;
            };
            registerCodegenOptions(Parser, std::move(CodegenBindings));

            Parser.value("--emit", "<kinds>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--emit", "option requires a value"));
                             for (;;)
                             {
                                 const auto Comma = Value.find(',');
                                 const auto Part = Value.substr(0U, Comma);
                                 INK_RETURN_IF(Part.empty(), invalid("--emit", "empty list element"));
                                 const auto Kind = parseEmitKind(Part);
                                 INK_RETURN_IF(!Kind || describeEmit(*Kind)->Stage == EmitStage::Unsupported, invalid("--emit", "unsupported output kind '" + std::string(Part) + "'"));
                                 if (!std::ranges::contains(Request.EmitKinds, *Kind))
                                 {
                                     Request.EmitKinds.push_back(*Kind);
                                 }
                                 INK_RETURN_IF(Comma == Value.npos, {});
                                 Value.remove_prefix(Comma + 1U);
                             }
                         },
                         buildEmitHelp());
            Parser.value("--crate-type", "<type>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--crate-type", "option requires a value"));
                             const auto Type = parseCrateType(Value);
                             INK_RETURN_IF(!Type || !supportsCrateType(*Type), invalid("--crate-type", "unsupported crate type '" + std::string(Value) + "'"));
                             Request.OutputCrateType = *Type;
                             Request.HasExplicitCrateType = true;
                             return {};
                         },
                         buildCrateHelp());
            Parser.value("--feature", "<name>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--feature", "option requires a value"));
                             const auto Separator = Value.find('=');
                             const auto Setting = Separator == Value.npos ? std::string_view("true") : Value.substr(Separator + 1U);
                             INK_RETURN_UNEXPECTED_IF(Separator == 0U || (Setting != "true" && Setting != "false"), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--feature", "expected NAME[=true|false]"));
                             Request.Features.emplace_back(Value.substr(0U, Separator), Setting == "true");
                             return {};
                         },
                         "User feature, optionally followed by =true or =false (repeatable)");
            Parser.value("--config", "<K=V>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--config", "option requires a value"));
                             INK_TRY_ASSIGN(auto Parsed, parseConfigOverride(Value));
                             Request.ConfigEntries.push_back(DriverConfigEntry{std::move(Parsed.Key), std::move(Parsed.Value)});
                             return {};
                         },
                         "Preprocessor config override (repeatable)");
            Parser.value("--build-mode", "<mode>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--build-mode", "option requires a value"));
                             const auto Mode = parseDriverBuildMode(Value);
                             INK_RETURN_IF(!Mode, invalid("--build-mode", "unsupported build mode '" + std::string(Value) + "'"));
                             Request.BuildMode = *Mode;
                             return {};
                         },
                         "Build mode (debug or release)");
            Parser.value("--ink-version", "<semver>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--ink-version", "option requires a value"));
                             Request.ExplicitInkVersion = std::string(Value);
                             return {};
                         },
                         "Override ink.version");
            Parser.value("-o", "<path>", [&Request](std::string_view Value) -> Status
                         {
                             return setRequiredPath(Request.OutputFile, "-o", Value);
                         },
                         "Primary output path");
            Parser.value("--out-dir", "<dir>", [&Request](std::string_view Value) -> Status
                         {
                             return setRequiredPath(Request.OutDir, "--out-dir", Value);
                         },
                         "Directory for other outputs");
            Parser.value("--output-inkmeta", "<path>", [&Request](std::string_view Value) -> Status
                         {
                             return setRequiredPath(Request.OutputInkMetaFile, "--output-inkmeta", Value);
                         },
                         "Explicit .inkmeta output path");
            Parser.flag("--no-incremental", [&Request]() -> Status
                        {
                            Request.EnableIncremental = false;
                            return {};
                        },
                        "Disable same-package incremental reuse");
            Parser.value("--package-name,--package", "<name>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--package-name", "option requires a value"));
                             Request.PackageName = Value;
                             return {};
                         },
                         "Package name");
            Parser.value("--package-version", "<semver>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--package-version", "option requires a value"));
                             Request.PackageSemVer = std::string(Value);
                             return {};
                         },
                         "Package semantic version");
            Parser.value("--package-root", "<dir>", [&Request](std::string_view Value) -> Status
                         {
                             return setRequiredPath(Request.PackageRoot, "--package-root", Value);
                         },
                         "Package source root (required for multiple inputs, requires --package-name)");
            Parser.value("--extern", "<PKG=PATH>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--extern", "option requires a value"));
                             const auto Eq = Value.find('=');
                             INK_RETURN_IF(Eq == Value.npos || Eq == 0U || Eq + 1U >= Value.size(), invalid("--extern", "expected PKG=PATH"));
                             std::optional<std::filesystem::path> MetaPath;
                             INK_TRY(setRequiredPath(MetaPath, "--extern", Value.substr(Eq + 1U)));
                             Request.ExternDeps.push_back(DriverExternDep{std::string(Value.substr(0U, Eq)), std::move(*MetaPath), true});
                             return {};
                         },
                         "Direct dependency .inkmeta (repeatable)");
            Parser.value("--extern-transitive", "<PKG=PATH>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--extern-transitive", "option requires a value"));
                             const auto Eq = Value.find('=');
                             INK_RETURN_IF(Eq == Value.npos || Eq == 0U || Eq + 1U >= Value.size(), invalid("--extern-transitive", "expected PKG=PATH"));
                             std::optional<std::filesystem::path> MetaPath;
                             INK_TRY(setRequiredPath(MetaPath, "--extern-transitive", Value.substr(Eq + 1U)));
                             Request.ExternDeps.push_back(DriverExternDep{std::string(Value.substr(0U, Eq)), std::move(*MetaPath), false});
                             return {};
                         },
                         "Transitive dependency .inkmeta (repeatable)");
            Parser.value("--resource-root", "<PKG=DIR>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--resource-root", "option requires a value"));
                             const auto Eq = Value.find('=');
                             INK_RETURN_IF(Eq == Value.npos || Eq == 0U || Eq + 1U >= Value.size(), invalid("--resource-root", "expected PKG=DIR"));
                             std::optional<std::filesystem::path> DirPath;
                             INK_TRY(setRequiredPath(DirPath, "--resource-root", Value.substr(Eq + 1U)));
                             Request.ResourceRoots.emplace_back(std::string(Value.substr(0U, Eq)), std::move(*DirPath));
                             return {};
                         },
                         "Resource root for dependency compile-time readFile (repeatable)");
            Parser.value("-L", "<dir>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("-L", "option requires a value"));
                             std::string Kind = "all";
                             std::string_view DirText = Value;
                             if (const auto Eq = Value.find('='); Eq != Value.npos && Eq > 0U)
                             {
                                 const std::string_view Prefix = Value.substr(0U, Eq);
                                 if (Prefix == "meta" || Prefix == "native" || Prefix == "all")
                                 {
                                     Kind = std::string(Prefix);
                                     DirText = Value.substr(Eq + 1U);
                                 }
                             }
                             INK_RETURN_IF(DirText.empty(), invalid("-L", "expected [KIND=]DIR"));
                             std::optional<std::filesystem::path> DirPath;
                             INK_TRY(setRequiredPath(DirPath, "-L", DirText));
                             Request.SearchDirs.push_back(DriverSearchPath{std::move(Kind), std::move(*DirPath)});
                             return {};
                         },
                         "Additional search path ([KIND=]DIR) (repeatable)", true);
            Parser.value("-l", "<lib>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("-l", "option requires a value"));
                             std::string Kind;
                             std::string_view NameText = Value;
                             if (const auto Eq = Value.find('='); Eq != Value.npos && Eq > 0U)
                             {
                                 const std::string_view Prefix = Value.substr(0U, Eq);
                                 INK_RETURN_IF(Prefix != "static" && Prefix != "dylib" && Prefix != "framework", invalid("-l", "unsupported library kind '" + std::string(Prefix) + "'"));
                                 Kind = std::string(Prefix);
                                 NameText = Value.substr(Eq + 1U);
                             }
                             INK_RETURN_IF(NameText.empty(), invalid("-l", "expected [KIND=]NAME"));
                             Request.NativeLibs.push_back(DriverNativeLib{std::move(Kind), std::string(NameText)});
                             return {};
                         },
                         "Native link library ([KIND=]NAME) (repeatable)", true);
            Parser.flag("--no-core", [&Request]() -> Status
                        {
                            INK_RETURN_IF(Request.BootstrapMode != DriverBootstrapMode::Normal && Request.BootstrapMode != DriverBootstrapMode::NoCore, invalid("--no-core", "cannot be combined with --bootstrap-mode"));
                            Request.BootstrapMode = DriverBootstrapMode::NoCore;
                            return {};
                        },
                        "Disable automatic loading of std.core");
            Parser.value("--bootstrap-mode", "<mode>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--bootstrap-mode", "option requires a value"));
                             INK_RETURN_IF(Request.BootstrapMode == DriverBootstrapMode::NoCore, invalid("--bootstrap-mode", "cannot be combined with --no-core"));
                             const auto Mode = parseBootstrapMode(Value);
                             INK_RETURN_IF(!Mode, invalid("--bootstrap-mode", "unsupported bootstrap mode '" + std::string(Value) + "'"));
                             Request.BootstrapMode = *Mode;
                             return {};
                         },
                         buildBootstrapHelp());
            Parser.value("--sysroot", "<dir>", [&Request](std::string_view Value) -> Status
                         {
                             return setRequiredPath(Request.ExplicitSysroot, "--sysroot", Value);
                         },
                         "Explicit Ink sysroot directory");
            Parser.value("--native-toolchain", "<path>", [&Request](std::string_view Value) -> Status
                         {
                             return setRequiredPath(Request.NativeToolchainPath, "--native-toolchain", Value);
                         },
                         "Native toolchain specification path");
            Parser.value("--linker", "<choice>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--linker", "option requires a value"));
                             Request.LinkerChoice = std::string(Value);
                             return {};
                         },
                         "Linker choice (lld, system, or path)");
            Parser.value("--link-arg", "<arg>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--link-arg", "option requires a value"));
                             Request.LinkerArgs.emplace_back(Value);
                             return {};
                         },
                         "Pass raw argument to native linker (repeatable)");
            Parser.flag("--allow-comptime-abs-io", Request.AllowComptimeAbsIo, "Allow compile-time absolute path I/O");
            Parser.flag("--allow-comptime-outside-io", Request.AllowComptimeOutsideIo, "Allow compile-time file I/O outside package root");
            Parser.flag("--time-passes", Request.TimePasses, "Report elapsed time for compilation phases");
            Parser.flag("--verify-diagnostics", Request.VerifyDiagnostics, "Verify inline // expected-* diagnostic markers");
            Parser.value("--config-limit", "<K=V>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("--config-limit", "option requires a value"));
                             return Request.LimitOverrides.parseAndAddOverride(Value);
                         },
                         "Override a request config limit (repeatable)");

#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) \
    Parser.value("--" CliFlag, "<N>", [&Request](std::string_view Value) -> Status {                            \
        INK_RETURN_IF(Value.empty(), invalid("--" CliFlag, "option requires a value"));                         \
        return Request.LimitOverrides.set(core::ConfigKind::Kind, std::string(Value));                          \
    },                                                                                                          \
                 "Override " CliFlag " resource limit");
#include "ink/core/config/config.def"
#undef INK_CONFIG_LIMIT

            Parser.value("-A", "<lint>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("-A", "option requires a value"));
                             Request.LintOverrides.push_back({std::string(Value), core::LintOverrideLevel::Allow});
                             return {};
                         },
                         "Allow lint (repeatable)");
            Parser.value("-W", "<lint>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("-W", "option requires a value"));
                             Request.LintOverrides.push_back({std::string(Value), core::LintOverrideLevel::Warn});
                             return {};
                         },
                         "Warn on lint (repeatable)");
            Parser.value("-D", "<lint>", [&Request](std::string_view Value) -> Status
                         {
                             INK_RETURN_IF(Value.empty(), invalid("-D", "option requires a value"));
                             Request.LintOverrides.push_back({std::string(Value), core::LintOverrideLevel::Deny});
                             return {};
                         },
                         "Deny lint (repeatable)");
            return Parser;
        }
    } // namespace

    std::expected<DriverCompileRequest, core::Diagnostic> parseDriverArguments(std::span<const std::string_view> RawArgs, std::optional<std::filesystem::path> ExecutablePath, core::DiagnosticOutputStyle* ParsedStyle, core::ColorPolicy* ParsedColor)
    {
        DriverCompileRequest Request;
        Request.ExecutablePath = std::move(ExecutablePath);
        Request.EnvInkSysroot = readSysrootEnvironment();
        Request.Environment = core::ConfigEnvironmentSnapshot::captureCurrentEnvironment();

        cli::CommonOptions Common;
        cli::OptionParser Parser = buildDriverParser(Request, Common);

        static constexpr std::string_view SkipFlags[] = {"--link-arg"};
        cli::prescanDiagnosticFormat(RawArgs, Common.ErrorStyle, Common.Color, SkipFlags);
        if (ParsedStyle)
        {
            *ParsedStyle = Common.ErrorStyle;
        }
        if (ParsedColor)
        {
            *ParsedColor = Common.Color;
        }

        const auto TakesSeparateValue = [&Parser](std::string_view Arg) -> bool
        {
            return Parser.takesSeparateValue(Arg);
        };
        std::vector<std::string> Expanded;
        if (auto ExpandRes = cli::ResponseFileExpander::expandInto(RawArgs, Expanded, TakesSeparateValue); !ExpandRes)
        {
            cli::prescanDiagnosticFormat(Expanded, Common.ErrorStyle, Common.Color, SkipFlags);
            if (ParsedStyle)
            {
                *ParsedStyle = Common.ErrorStyle;
            }
            if (ParsedColor)
            {
                *ParsedColor = Common.Color;
            }
            return std::unexpected(std::move(ExpandRes.error()));
        }

        cli::OptionParseOptions ParseOpts;
        ParseOpts.CaptureDoubleDashTail = false;
        ParseOpts.AllowBareDashPositional = false;
        auto Parsed = Parser.parse(Expanded, ParseOpts);
        Request.DiagStyle = Common.ErrorStyle;
        Request.Color = Common.Color;
        Request.Verbose = Common.Verbose;
        Request.ShowHelp = Common.ShowHelp;
        Request.ShowVersion = Common.ShowVersion;
        if (Common.LogFile.has_value())
        {
            Request.LogFile = core::validatedPath(*Common.LogFile);
        }
        if (ParsedStyle)
        {
            *ParsedStyle = Request.DiagStyle;
        }
        if (ParsedColor)
        {
            *ParsedColor = Request.Color;
        }
        if (!Parsed)
        {
            return std::unexpected(std::move(Parsed.error()));
        }

        for (const std::string& Input : Parsed->Positionals)
        {
            auto Path = core::pathFromUtf8(Input);
            INK_RETURN_UNEXPECTED_IF(!Path || Path->empty(), cli::invalidOption(Input, "invalid input file name"));
            Request.InputFiles.push_back(std::move(*Path));
        }
        INK_TRY(Common.validate(Request.TimePasses));
        return Request;
    }

    std::string buildHelpText()
    {
        DriverCompileRequest Dummy;
        cli::CommonOptions Common;
        return buildDriverParser(Dummy, Common).helpText();
    }
} // namespace ink::toolchain::driver
