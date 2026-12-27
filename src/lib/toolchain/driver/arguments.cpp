#include "ink/toolchain/driver/arguments.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "response_file.h"

#include <llvm/Option/Arg.h>
#include <llvm/Option/ArgList.h>
#include <llvm/Option/OptTable.h>
#include <llvm/Option/Option.h>

#include <algorithm>
#include <iterator>

namespace ink::toolchain::driver
{
    namespace
    {
        using llvm::opt::DefaultVis;
        using llvm::opt::Option;

        constexpr unsigned Repeatable = llvm::opt::RenderSeparate << 1;
        enum OptionId : unsigned
        {
            OptINVALID = 0,
#define OPTION(...) LLVM_MAKE_OPT_ID_WITH_ID_PREFIX(Opt, __VA_ARGS__),
#include "driver_options.inc"
#undef OPTION
        };

#define OPTTABLE_STR_TABLE_CODE
#include "driver_options.inc"
#undef OPTTABLE_STR_TABLE_CODE
#define OPTTABLE_PREFIXES_TABLE_CODE
#include "driver_options.inc"
#undef OPTTABLE_PREFIXES_TABLE_CODE

        constexpr llvm::opt::OptTable::Info DriverOptionInfos[] = {
#define OPTION(...) LLVM_CONSTRUCT_OPT_INFO_WITH_ID_PREFIX(Opt, __VA_ARGS__),
#include "driver_options.inc"
#undef OPTION
        };

        class DriverOptTable final : public llvm::opt::GenericOptTable
        {
            public:
                DriverOptTable()
                    : GenericOptTable(OptionStrTable, OptionPrefixesTable, DriverOptionInfos)
                {
                }
        };

        const DriverOptTable& driverOptions()
        {
            static const DriverOptTable Table;
            return Table;
        }

        template <typename T>
        struct Choice
        {
                std::string_view Name;
                T Value;
        };

        constexpr Choice<core::DiagnosticOutputStyle> ErrorFormats[] = {
            {"human", core::DiagnosticOutputStyle::Human},
            {"short", core::DiagnosticOutputStyle::Short},
            {"json", core::DiagnosticOutputStyle::JsonLines},
            {"sarif", core::DiagnosticOutputStyle::Sarif210},
        };

        constexpr Choice<core::ColorPolicy> ColorPolicies[] = {
            {"auto", core::ColorPolicy::Auto},
            {"always", core::ColorPolicy::Always},
            {"never", core::ColorPolicy::Never},
        };

        using Status = std::expected<void, core::Diagnostic>;

        core::Diagnostic makeInvalid(std::string_view Name, std::string Reason)
        {
            return core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Name), std::move(Reason));
        }

        Status invalid(std::string_view Name, std::string Reason)
        {
            return std::unexpected(makeInvalid(Name, std::move(Reason)));
        }

        template <typename T, std::size_t N>
        Status setChoice(T& Destination, const Choice<T> (&Table)[N], const Option& Info, std::string_view Value)
        {
            const auto* Entry = std::ranges::find(Table, Value, &Choice<T>::Name);
            INK_RETURN_IF(Entry == std::end(Table), invalid(Info.getPrefixedName(), "unsupported " + Info.getMetaVar().str() + " '" + std::string(Value) + "'"));
            Destination = Entry->Value;
            return {};
        }

        Status setPath(std::optional<std::filesystem::path>& Destination, const Option& Info, std::string_view Value)
        {
            const auto MapError = [&](std::errc)
            {
                return makeInvalid(Info.getPrefixedName(), "invalid UTF-8 path");
            };
            INK_TRY_ASSIGN(Destination, pathFromUtf8(Value).transform_error(MapError));
            return {};
        }

        Status appendList(DriverCompileRequest& Request, const Option& Info, std::string_view Value)
        {
            for (;;)
            {
                const auto Comma = Value.find(',');
                const auto Part = Value.substr(0, Comma);
                INK_RETURN_IF(Part.empty(), invalid(Info.getPrefixedName(), "empty list element"));
                if (Info.getID() == OptTargetFeature)
                {
                    Request.TargetInput.MachineFeatures.emplace_back(Part);
                }
                else
                {
                    const auto Kind = parseEmitKind(Part);
                    INK_RETURN_IF(!Kind || describeEmit(*Kind)->Stage == EmitStage::Unsupported, invalid(Info.getPrefixedName(), "unsupported output kind '" + std::string(Part) + "'"));
                    if (!std::ranges::contains(Request.EmitKinds, *Kind))
                    {
                        Request.EmitKinds.push_back(*Kind);
                    }
                }
                INK_RETURN_IF(Comma == Value.npos, {});
                Value.remove_prefix(Comma + 1U);
            }
        }

        Status applyOption(DriverCompileRequest& Request, const Option& Info, std::string_view Value)
        {
            INK_RETURN_IF(Value.empty() && Info.getKind() != Option::FlagClass, invalid(Info.getPrefixedName(), "option requires a value"));
            switch (Info.getID())
            {
            case OptHelp:
                Request.ShowHelp = true;
                break;
            case OptVersion:
                Request.ShowVersion = true;
                break;
            case OptVerify:
                Request.VerifyDiagnostics = true;
                break;
            case OptOptimize:
                {
                    const std::string OptSpelling = "O" + std::string(Value);
                    const auto Level = codegen::parseCodeGenOptLevel(OptSpelling);
                    INK_RETURN_IF(!Level, invalid(Info.getPrefixedName(), "unsupported optimization level '" + std::string(Value) + "'"));
                    Request.OptLevel = *Level;
                    break;
                }
            case OptOutput:
                return setPath(Request.OutputFile, Info, Value);
            case OptOutputDir:
                return setPath(Request.OutDir, Info, Value);
            case OptPackageRoot:
                return setPath(Request.PackageRoot, Info, Value);
            case OptSysroot:
                return setPath(Request.ExplicitSysroot, Info, Value);
            case OptTargetFeature:
            case OptEmit:
                return appendList(Request, Info, Value);
            case OptCrate:
                {
                    const auto Type = parseCrateType(Value);
                    INK_RETURN_IF(!Type || !supportsCrateType(*Type), invalid(Info.getPrefixedName(), "unsupported crate type '" + std::string(Value) + "'"));
                    Request.OutputCrateType = *Type;
                    break;
                }
            case OptTarget:
                Request.TargetInput.Triple = Value;
                break;
            case OptCpu:
                Request.TargetInput.Cpu = Value;
                break;
            case OptFeature:
                {
                    const auto Separator = Value.find('=');
                    const auto Setting = Separator == Value.npos ? std::string_view("true") : Value.substr(Separator + 1);
                    INK_RETURN_UNEXPECTED_IF(Separator == 0 || (Setting != "true" && Setting != "false"), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--feature", "expected NAME[=true|false]"));
                    Request.Features.emplace_back(Value.substr(0, Separator), Setting == "true");
                    break;
                }
            case OptAbiEnvironment:
                Request.TargetInput.AbiEnvironment = Value;
                break;
            case OptAbiFlag:
                Request.TargetInput.AbiFlags.emplace_back(Value);
                break;
            case OptPackage:
                Request.PackageName = Value;
                break;
            case OptNoCore:
                INK_RETURN_IF(Request.BootstrapMode != DriverBootstrapMode::Normal && Request.BootstrapMode != DriverBootstrapMode::NoCore, invalid(Info.getPrefixedName(), "cannot be combined with --bootstrap-mode"));
                Request.BootstrapMode = DriverBootstrapMode::NoCore;
                break;
            case OptBootstrapMode:
                {
                    INK_RETURN_IF(Request.BootstrapMode == DriverBootstrapMode::NoCore, invalid(Info.getPrefixedName(), "cannot be combined with --no-core"));
                    const auto Mode = parseBootstrapMode(Value);
                    INK_RETURN_IF(!Mode, invalid(Info.getPrefixedName(), "unsupported bootstrap mode '" + std::string(Value) + "'"));
                    Request.BootstrapMode = *Mode;
                    break;
                }
            case OptLimit:
                return Request.LimitOverrides.parseAndAddOverride(Value);
            case OptAllow:
            case OptWarn:
            case OptDeny:
                {
                    const auto Level = Info.getID() == OptAllow ? core::LintOverrideLevel::Allow : (Info.getID() == OptWarn ? core::LintOverrideLevel::Warn : core::LintOverrideLevel::Deny);
                    Request.LintOverrides.push_back({std::string(Value), Level});
                    break;
                }
            case OptErrorFormat:
                return setChoice(Request.DiagStyle, ErrorFormats, Info, Value);
            case OptColor:
                return setChoice(Request.Color, ColorPolicies, Info, Value);
            default:
                return invalid(Info.getPrefixedName(), "unknown option");
            }
            return {};
        }
    } // namespace

    std::expected<DriverCompileRequest, core::Diagnostic> parseDriverArguments(std::span<const std::string_view> RawArgs, std::optional<std::filesystem::path> ExecutablePath, core::DiagnosticOutputStyle* ParsedStyle, core::ColorPolicy* ParsedColor)
    {
        DriverCompileRequest Request;
        Request.ExecutablePath = std::move(ExecutablePath);
        Request.EnvInkSysroot = readSysrootEnvironment();
        Request.Environment = core::ConfigEnvironmentSnapshot::captureCurrentEnvironment();
        std::optional<std::string> Pending;
        bool PositionalOnly = false;
        const auto CanExpand = [&](std::string_view) -> bool
        {
            return !Pending && !PositionalOnly;
        };
        const auto Consume = [&](std::string_view Arg) -> Status
        {
            INK_RETURN_IF(Arg.contains('\0'), invalid(Arg, "argument contains a null byte"));
            if (!Pending && !PositionalOnly && Arg == "--")
            {
                PositionalOnly = true;
                return {};
            }
            if (!Pending && (PositionalOnly || !Arg.starts_with('-')))
            {
                auto Path = pathFromUtf8(Arg);
                INK_RETURN_IF(!Path || Path->empty(), invalid(Arg, "invalid input file name"));
                Request.InputFiles.push_back(std::move(*Path));
                return {};
            }
            // Response files are expanded incrementally. Let LLVM tell us when the
            // next token is an option value, so even a leading '@' stays literal.
            const std::string Token(Arg);
            const char* Words[] = {Pending ? Pending->c_str() : nullptr, Token.c_str()};
            const llvm::opt::InputArgList Args(Words + (Pending ? 0 : 1), std::end(Words));
            unsigned Index = 0;
            const auto Parsed = driverOptions().ParseOneArg(Args, Index);
            if (!Parsed)
            {
                Pending = Token;
                return {};
            }
            const auto& Info = Parsed->getOption();
            if (Info.getID() == OptUNKNOWN || Info.getID() == OptINPUT)
            {
                const auto Eq = Arg.starts_with("--") ? Arg.find('=') : Arg.npos;
                return invalid(Arg.substr(0, Eq), "unknown option");
            }
            INK_RETURN_IF(Info.getKind() == Option::FlagClass && Parsed->getNumValues() != 0U, invalid(Info.getPrefixedName(), "option takes no value"));
            auto Result = applyOption(Request, Info, Parsed->getNumValues() == 0 ? std::string_view{} : Parsed->getValue());
            Pending.reset();
            return Result;
        };
        auto Result = forEachArgument(RawArgs, Consume, ResponseFileExpander::DefaultMaxDepth, CanExpand);
        if (ParsedStyle)
        {
            *ParsedStyle = Request.DiagStyle;
        }
        if (ParsedColor)
        {
            *ParsedColor = Request.Color;
        }
        INK_TRY(std::move(Result));
        INK_RETURN_UNEXPECTED_IF(Pending, makeInvalid(*Pending, "option requires a value"));
        return Request;
    }

    std::string buildHelpText()
    {
        constexpr std::size_t OptionNameWidth = 30;
        std::string Text = "Usage: " + std::string(CompilerName) + " [options] <input.ink>...\nOptions:\n";
        for (const auto& Row : DriverOptionInfos)
        {
            if (!Row.HelpText)
            {
                continue;
            }
            const auto Info = driverOptions().getOption(Row.ID);
            std::string Name = Info.getPrefixedName().str();
            for (const auto& Alias : DriverOptionInfos)
            {
                if (Alias.AliasID == Row.ID && Alias.Kind != Option::JoinedClass)
                {
                    Name += ", ";
                    Name += Alias.getPrefixedName(OptionStrTable);
                }
            }
            if (Row.MetaVar)
            {
                Name += Info.getKind() == Option::JoinedOrSeparateClass ? "<" : (Info.getPrefixedName().starts_with("--") ? "=<" : " <");
                Name += Row.MetaVar;
                Name += ">";
            }
            Text += "  " + Name + std::string(Name.size() < OptionNameWidth ? OptionNameWidth - Name.size() : 1, ' ');
            Text += Row.HelpText;
            const auto AppendChoice = [&](std::string_view ChoiceName)
            {
                Text += " ";
                Text += ChoiceName;
            };
            if (Info.getID() == OptErrorFormat)
            {
                for (const auto& Entry : ErrorFormats)
                {
                    AppendChoice(Entry.Name);
                }
            }
            if (Info.getID() == OptColor)
            {
                for (const auto& Entry : ColorPolicies)
                {
                    AppendChoice(Entry.Name);
                }
            }
            if (Info.getID() == OptOptimize)
            {
#define INK_CODEGEN_OPT_LEVEL(Name, Id, Spelling, ...) AppendChoice(std::string_view(Spelling).starts_with('O') ? std::string_view(Spelling).substr(1U) : std::string_view(Spelling));
#include "ink/codegen/codegen_options.def"
#undef INK_CODEGEN_OPT_LEVEL
            }
            if (Info.getID() == OptEmit)
            {
                for (const auto& Desc : emitDescriptors())
                {
                    if (Desc.Stage != EmitStage::Unsupported)
                    {
                        AppendChoice(Desc.Name);
                    }
                }
            }
            if (Info.getID() == OptCrate)
            {
                for (const auto& Desc : crateDescriptors())
                {
                    if (Desc.Supported)
                    {
                        AppendChoice(Desc.Name);
                    }
                }
            }
            if (Info.getID() == OptBootstrapMode)
            {
                for (const auto Mode : {DriverBootstrapMode::BuildingBuiltin, DriverBootstrapMode::BuildingCore, DriverBootstrapMode::BuildingStdConcurrency})
                {
                    AppendChoice(bootstrapModeName(Mode));
                }
            }
            if (Info.hasFlag(Repeatable))
            {
                Text += " (repeatable)";
            }
            Text += '\n';
        }
        return Text;
    }
} // namespace ink::toolchain::driver
