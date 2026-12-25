#include "ink/toolchain/driver/arguments.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "response_file.h"

#include <algorithm>

namespace ink::toolchain::driver
{
    namespace
    {
        enum class Option
        {
#define INK_DRIVER_OPTION(Id, ...) Id,
#include "options.def"
#undef INK_DRIVER_OPTION
        };

        enum class Form
        {
            Flag,
            Value,
            Joined,
        };

        enum class Repeat
        {
            Append,
            Replace,
        };

        struct OptionInfo
        {
                Option Id;
                std::string_view Spelling;
                std::string_view Alias;
                Form Argument;
                std::string_view ValueName;
                Repeat Repetition;
                std::string_view Help;
        };

        constexpr OptionInfo Options[] = {
#define INK_DRIVER_OPTION(Id, Name, Alias, Argument, ValueName, Repetition, Help) {Option::Id, Name, Alias, Form::Argument, ValueName, Repeat::Repetition, Help},
#include "options.def"
#undef INK_DRIVER_OPTION
        };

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

        Status invalid(std::string_view Name, std::string Reason)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Name), std::move(Reason)));
        }

        template <typename T, std::size_t N>
        Status setChoice(T& Destination, const Choice<T> (&Table)[N], const OptionInfo& Info, std::string_view Value)
        {
            for (const auto& Entry : Table)
            {
                if (Value == Entry.Name)
                {
                    Destination = Entry.Value;
                    return {};
                }
            }
            return invalid(Info.Spelling, "unsupported " + std::string(Info.ValueName) + " '" + std::string(Value) + "'");
        }

        Status setPath(std::optional<std::filesystem::path>& Destination, const OptionInfo& Info, std::string_view Value)
        {
            auto Path = pathFromUtf8(Value);
            if (!Path)
            {
                return invalid(Info.Spelling, "invalid UTF-8 path");
            }
            Destination = std::move(*Path);
            return {};
        }

        Status appendList(DriverCompileRequest& Request, const OptionInfo& Info, std::string_view Value)
        {
            for (;;)
            {
                const auto Comma = Value.find(',');
                const auto Part = Value.substr(0, Comma);
                if (Part.empty())
                {
                    return invalid(Info.Spelling, "empty list element");
                }
                if (Info.Id == Option::TargetFeature)
                {
                    Request.TargetInput.MachineFeatures.emplace_back(Part);
                }
                else
                {
                    const auto Kind = parseEmitKind(Part);
                    if (!Kind || describeEmit(*Kind)->Stage == EmitStage::Unsupported)
                    {
                        return invalid(Info.Spelling, "unsupported output kind '" + std::string(Part) + "'");
                    }
                    if (std::ranges::find(Request.EmitKinds, *Kind) == Request.EmitKinds.end())
                    {
                        Request.EmitKinds.push_back(*Kind);
                    }
                }
                if (Comma == Value.npos)
                {
                    return {};
                }
                Value.remove_prefix(Comma + 1U);
            }
        }

        Status applyOption(DriverCompileRequest& Request, const OptionInfo& Info, std::string_view Value)
        {
            if (Value.empty() && Info.Argument != Form::Flag)
            {
                return invalid(Info.Spelling, "option requires a value");
            }
            switch (Info.Id)
            {
            case Option::Help:
                Request.ShowHelp = true;
                break;
            case Option::Version:
                Request.ShowVersion = true;
                break;
            case Option::Verify:
                Request.VerifyDiagnostics = true;
                break;
            case Option::Optimize:
                {
                    const std::string OptSpelling = "O" + std::string(Value);
                    const auto Level = codegen::parseCodeGenOptLevel(OptSpelling);
                    if (!Level)
                    {
                        return invalid(Info.Spelling, "unsupported optimization level '" + std::string(Value) + "'");
                    }
                    Request.OptLevel = *Level;
                    break;
                }
            case Option::Output:
                return setPath(Request.OutputFile, Info, Value);
            case Option::OutputDir:
                return setPath(Request.OutDir, Info, Value);
            case Option::PackageRoot:
                return setPath(Request.PackageRoot, Info, Value);
            case Option::Sysroot:
                return setPath(Request.ExplicitSysroot, Info, Value);
            case Option::TargetFeature:
            case Option::Emit:
                return appendList(Request, Info, Value);
            case Option::Crate:
                {
                    const auto Type = parseCrateType(Value);
                    if (!Type || !supportsCrateType(*Type))
                    {
                        return invalid(Info.Spelling, "unsupported crate type '" + std::string(Value) + "'");
                    }
                    Request.OutputCrateType = *Type;
                    break;
                }
            case Option::Target:
                Request.TargetInput.Triple = Value;
                break;
            case Option::Cpu:
                Request.TargetInput.Cpu = Value;
                break;
            case Option::Feature:
                {
                    const auto Separator = Value.find('=');
                    const auto Setting = Separator == Value.npos ? std::string_view("true") : Value.substr(Separator + 1);
                    if (Separator == 0 || (Setting != "true" && Setting != "false"))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "--feature", "expected NAME[=true|false]"));
                    }
                    Request.Features.emplace_back(Value.substr(0, Separator), Setting == "true");
                    break;
                }
            case Option::AbiEnvironment:
                Request.TargetInput.AbiEnvironment = Value;
                break;
            case Option::AbiFlag:
                Request.TargetInput.AbiFlags.emplace_back(Value);
                break;
            case Option::Package:
                Request.PackageName = Value;
                break;
            case Option::Limit:
                return Request.LimitOverrides.parseAndAddOverride(Value);
            case Option::Allow:
            case Option::Warn:
            case Option::Deny:
                {
                    const auto Level = Info.Id == Option::Allow ? core::LintOverrideLevel::Allow : (Info.Id == Option::Warn ? core::LintOverrideLevel::Warn : core::LintOverrideLevel::Deny);
                    Request.LintOverrides.push_back({std::string(Value), Level});
                    break;
                }
            case Option::ErrorFormat:
                return setChoice(Request.DiagStyle, ErrorFormats, Info, Value);
            case Option::Color:
                return setChoice(Request.Color, ColorPolicies, Info, Value);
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
        const OptionInfo* Pending = nullptr;
        bool PositionalOnly = false;
        const auto CanExpand = [&](std::string_view) -> bool
        {
            return Pending == nullptr && !PositionalOnly;
        };
        const auto Consume = [&](std::string_view Arg) -> Status
        {
            if (Pending)
            {
                return applyOption(Request, *std::exchange(Pending, nullptr), Arg);
            }
            if (!PositionalOnly && Arg == "--")
            {
                PositionalOnly = true;
                return {};
            }
            if (PositionalOnly || !Arg.starts_with('-'))
            {
                auto Path = pathFromUtf8(Arg);
                if (!Path || Path->empty())
                {
                    return invalid(Arg, "invalid input file name");
                }
                Request.InputFiles.push_back(std::move(*Path));
                return {};
            }
            const auto Eq = Arg.starts_with("--") ? Arg.find('=') : Arg.npos;
            const auto Name = Arg.substr(0, Eq);
            for (const auto& Info : Options)
            {
                if (Info.Argument == Form::Joined && Arg.starts_with(Info.Spelling))
                {
                    const std::string_view Remainder = Arg.substr(Info.Spelling.size());
                    if (Remainder.empty())
                    {
                        Pending = &Info;
                        return {};
                    }
                    return applyOption(Request, Info, Remainder);
                }
                if (Name != Info.Spelling && Name != Info.Alias)
                {
                    continue;
                }
                if (Info.Argument == Form::Flag)
                {
                    return Eq == Arg.npos ? applyOption(Request, Info, {}) : invalid(Name, "option takes no value");
                }
                if (Eq != Arg.npos)
                {
                    return applyOption(Request, Info, Arg.substr(Eq + 1));
                }
                Pending = &Info;
                return {};
            }
            return invalid(Name, "unknown option");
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
        if (!Result)
        {
            return std::unexpected(std::move(Result.error()));
        }
        if (Pending)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Pending->Spelling), "option requires a value"));
        }
        return Request;
    }

    std::string buildHelpText()
    {
        std::string Text = "Usage: inkc [options] <input.ink>...\nOptions:\n";
        for (const auto& Info : Options)
        {
            std::string Name(Info.Spelling);
            if (!Info.Alias.empty())
            {
                Name += ", ";
                Name += Info.Alias;
            }
            if (Info.Argument != Form::Flag)
            {
                Name += Info.Argument == Form::Joined ? "<" : (Info.Spelling.starts_with("--") ? "=<" : " <");
                Name += Info.ValueName;
                Name += ">";
            }
            Text += "  " + Name + std::string(Name.size() < 30 ? 30 - Name.size() : 1, ' ');
            Text += Info.Help;
            const auto AppendChoice = [&](std::string_view ChoiceName)
            {
                Text += " ";
                Text += ChoiceName;
            };
            if (Info.Id == Option::ErrorFormat)
            {
                for (const auto& Entry : ErrorFormats)
                {
                    AppendChoice(Entry.Name);
                }
            }
            if (Info.Id == Option::Color)
            {
                for (const auto& Entry : ColorPolicies)
                {
                    AppendChoice(Entry.Name);
                }
            }
            if (Info.Id == Option::Optimize)
            {
#define INK_CODEGEN_OPT_LEVEL(Name, Id, Spelling, ...) AppendChoice(std::string_view(Spelling).starts_with('O') ? std::string_view(Spelling).substr(1U) : std::string_view(Spelling));
#include "ink/codegen/codegen_options.def"
            }
            if (Info.Id == Option::Emit)
            {
                for (const auto& Desc : emitDescriptors())
                {
                    if (Desc.Stage != EmitStage::Unsupported)
                    {
                        AppendChoice(Desc.Name);
                    }
                }
            }
            if (Info.Id == Option::Crate)
            {
                for (const auto& Desc : crateDescriptors())
                {
                    if (Desc.Supported)
                    {
                        AppendChoice(Desc.Name);
                    }
                }
            }
            if (Info.Repetition == Repeat::Append)
            {
                Text += " (repeatable)";
            }
            Text += '\n';
        }
        return Text;
    }
} // namespace ink::toolchain::driver
