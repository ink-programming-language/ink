#include "ink/toolchain/cli/option_parser.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"

#include <algorithm>
#include <charconv>
#include <sstream>

namespace ink::toolchain::cli
{
    namespace
    {
        template <typename UnsignedT>
        std::expected<UnsignedT, core::Diagnostic> parseUnsignedInRange(std::string_view Raw, std::string_view Flag, UnsignedT Min, UnsignedT Max)
        {
            UnsignedT Value = 0U;
            const auto [End, Ec] = std::from_chars(Raw.data(), Raw.data() + Raw.size(), Value);
            if (Ec != std::errc{} || End != Raw.data() + Raw.size() || Raw.empty())
            {
                return std::unexpected(invalidOption(Flag, "invalid integer '" + std::string(Raw) + "'"));
            }
            if (Value < Min || Value > Max)
            {
                return std::unexpected(invalidOption(Flag, "value '" + std::string(Raw) + "' out of range"));
            }
            return Value;
        }
    } // namespace

    std::expected<std::pair<std::string, std::string>, core::Diagnostic> splitKeyValue(std::string_view Raw, std::string_view Flag, std::string_view ExpectedFormat)
    {
        const std::size_t Eq = Raw.find('=');
        if (Eq == std::string_view::npos || Eq == 0U || Eq + 1U >= Raw.size())
        {
            return std::unexpected(invalidOption(Flag, "expected " + std::string(ExpectedFormat)));
        }
        return std::make_pair(std::string(Raw.substr(0U, Eq)), std::string(Raw.substr(Eq + 1U)));
    }

    OptionParser::OptionParser(std::string UsageLine, std::string Description)
        : UsageLine(std::move(UsageLine)),
          Description(std::move(Description))
    {
    }

    OptionParser& OptionParser::helpSection(std::string_view Heading)
    {
        HelpSections.push_back(HelpSection{std::string(Heading), {}});
        return *this;
    }

    OptionParser& OptionParser::subcommand(std::string_view Name, std::string_view Help)
    {
        if (HelpSections.empty())
        {
            HelpSections.push_back(HelpSection{"Subcommands:", {}});
        }
        HelpSections.back().Entries.push_back(HelpEntry{std::string(Name), std::string(Help)});
        return *this;
    }

    std::vector<std::string> OptionParser::splitSpellings(std::string_view Names)
    {
        std::vector<std::string> Out;
        while (!Names.empty())
        {
            const std::size_t Comma = Names.find(',');
            std::string_view Part = Comma == std::string_view::npos ? Names : Names.substr(0U, Comma);
            while (!Part.empty() && Part.front() == ' ')
            {
                Part.remove_prefix(1U);
            }
            while (!Part.empty() && Part.back() == ' ')
            {
                Part.remove_suffix(1U);
            }
            if (!Part.empty())
            {
                Out.emplace_back(Part);
            }
            if (Comma == std::string_view::npos)
            {
                break;
            }
            Names.remove_prefix(Comma + 1U);
        }
        return Out;
    }

    std::string OptionParser::primarySpelling(std::string_view Names)
    {
        const auto List = splitSpellings(Names);
        if (List.empty())
        {
            return {};
        }
        for (const auto& Name : List)
        {
            if (Name.starts_with("--"))
            {
                return Name;
            }
        }
        return List.front();
    }

    OptionParser& OptionParser::flag(std::string_view Names, bool& Out, std::string_view Help)
    {
        return flag(Names, [&Out]() -> std::expected<void, core::Diagnostic>
                    {
                        Out = true;
                        return {};
                    },
                    Help);
    }

    OptionParser& OptionParser::flag(std::string_view Names, std::function<std::expected<void, core::Diagnostic>()> OnFlag, std::string_view Help)
    {
        OptionSpec Spec;
        Spec.Spellings = splitSpellings(Names);
        Spec.Help = std::string(Help);
        Spec.Kind = OptionKind::Flag;
        Spec.FlagCallback = std::move(OnFlag);
        Specs.push_back(std::move(Spec));
        return *this;
    }

    OptionParser& OptionParser::optionalValueFlag(std::string_view Names, std::string_view MetaVar, std::function<std::expected<void, core::Diagnostic>(std::optional<std::string_view>)> OnFlag, std::string_view Help)
    {
        OptionSpec Spec;
        Spec.Spellings = splitSpellings(Names);
        Spec.MetaVar = std::string(MetaVar);
        Spec.Help = std::string(Help);
        Spec.Kind = OptionKind::OptionalValueFlag;
        Spec.OptionalValueCallback = std::move(OnFlag);
        Specs.push_back(std::move(Spec));
        return *this;
    }

    OptionParser& OptionParser::value(std::string_view Names, std::string_view MetaVar, std::function<std::expected<void, core::Diagnostic>(std::string_view)> OnValue, std::string_view Help, bool AllowJoinedShort)
    {
        OptionSpec Spec;
        Spec.Spellings = splitSpellings(Names);
        Spec.MetaVar = std::string(MetaVar);
        Spec.Help = std::string(Help);
        Spec.Kind = OptionKind::Value;
        Spec.AllowJoinedShort = AllowJoinedShort;
        Spec.ValueCallback = std::move(OnValue);
        Specs.push_back(std::move(Spec));
        return *this;
    }

    OptionParser& OptionParser::string(std::string_view Names, std::string_view MetaVar, std::string& Out, std::string_view Help, bool AllowJoinedShort)
    {
        return value(Names, MetaVar, [&Out](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         Out = std::string(Raw);
                         return {};
                     },
                     Help, AllowJoinedShort);
    }

    OptionParser& OptionParser::nonEmptyString(std::string_view Names, std::string_view MetaVar, std::string& Out, std::string_view Help, bool AllowJoinedShort)
    {
        std::string Primary = primarySpelling(Names);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary)](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         if (Raw.empty())
                         {
                             return std::unexpected(invalidOption(Primary, "option requires a value"));
                         }
                         Out = std::string(Raw);
                         return {};
                     },
                     Help, AllowJoinedShort);
    }

    OptionParser& OptionParser::optionalString(std::string_view Names, std::string_view MetaVar, std::optional<std::string>& Out, std::string_view Help, bool AllowJoinedShort)
    {
        return value(Names, MetaVar, [&Out](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         Out = std::string(Raw);
                         return {};
                     },
                     Help, AllowJoinedShort);
    }

    OptionParser& OptionParser::optionalNonEmptyString(std::string_view Names, std::string_view MetaVar, std::optional<std::string>& Out, std::string_view Help, bool AllowJoinedShort)
    {
        std::string Primary = primarySpelling(Names);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary)](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         if (Raw.empty())
                         {
                             return std::unexpected(invalidOption(Primary, "option requires a value"));
                         }
                         Out = std::string(Raw);
                         return {};
                     },
                     Help, AllowJoinedShort);
    }

    OptionParser& OptionParser::optionalPath(std::string_view Names, std::string_view MetaVar, std::optional<std::filesystem::path>& Out, std::string_view Help)
    {
        std::string Primary = primarySpelling(Names);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary)](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         INK_TRY_ASSIGN(auto Parsed, parsePath(Raw, Primary));
                         Out = std::move(Parsed);
                         return {};
                     },
                     Help);
    }

    OptionParser& OptionParser::requiredPath(std::string_view Names, std::string_view MetaVar, std::optional<std::filesystem::path>& Out, std::string_view Help)
    {
        std::string Primary = primarySpelling(Names);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary)](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         if (Raw.empty())
                         {
                             return std::unexpected(invalidOption(Primary, "option requires a value"));
                         }
                         INK_TRY_ASSIGN(auto Parsed, parsePath(Raw, Primary));
                         Out = std::move(Parsed);
                         return {};
                     },
                     Help);
    }

    OptionParser& OptionParser::optionalBoolFlag(std::string_view Names, std::string_view MetaVar, bool& Out, std::string_view Help)
    {
        std::string Primary = primarySpelling(Names);
        return optionalValueFlag(Names, MetaVar, [&Out, Primary = std::move(Primary)](std::optional<std::string_view> Value) -> std::expected<void, core::Diagnostic>
                                 {
                                     if (!Value.has_value() || *Value == "true")
                                     {
                                         Out = true;
                                         return {};
                                     }
                                     if (*Value == "false")
                                     {
                                         Out = false;
                                         return {};
                                     }
                                     return std::unexpected(invalidOption(Primary, "expected true or false"));
                                 },
                                 Help);
    }

    OptionParser& OptionParser::optionalBoolFlag(std::string_view Names, std::string_view MetaVar, std::optional<bool>& Out, std::string_view Help)
    {
        std::string Primary = primarySpelling(Names);
        return optionalValueFlag(Names, MetaVar, [&Out, Primary = std::move(Primary)](std::optional<std::string_view> Value) -> std::expected<void, core::Diagnostic>
                                 {
                                     if (!Value.has_value() || *Value == "true")
                                     {
                                         Out = true;
                                         return {};
                                     }
                                     if (*Value == "false")
                                     {
                                         Out = false;
                                         return {};
                                     }
                                     return std::unexpected(invalidOption(Primary, "expected true or false"));
                                 },
                                 Help);
    }

    OptionParser& OptionParser::repeatableString(std::string_view Names, std::string_view MetaVar, std::vector<std::string>& Out, std::string_view Help, bool AllowJoinedShort)
    {
        return value(Names, MetaVar, [&Out](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         Out.emplace_back(Raw);
                         return {};
                     },
                     Help, AllowJoinedShort);
    }

    OptionParser& OptionParser::commaList(std::string_view Names, std::string_view MetaVar, std::vector<std::string>& Out, std::string_view Help, bool RejectEmpty)
    {
        std::string Primary = primarySpelling(Names);
        return value(Names, MetaVar, [&Out, RejectEmpty, Primary = std::move(Primary)](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         std::string_view Rest = Raw;
                         for (;;)
                         {
                             const std::size_t Comma = Rest.find(',');
                             const std::string_view Part = Comma == std::string_view::npos ? Rest : Rest.substr(0U, Comma);
                             if (Part.empty())
                             {
                                 if (RejectEmpty)
                                 {
                                     return std::unexpected(invalidOption(Primary, "empty list element"));
                                 }
                             }
                             else
                             {
                                 Out.emplace_back(Part);
                             }
                             if (Comma == std::string_view::npos)
                             {
                                 break;
                             }
                             Rest.remove_prefix(Comma + 1U);
                         }
                         return {};
                     },
                     Help);
    }

    OptionParser& OptionParser::keyValue(std::string_view Names, std::string_view MetaVar, std::vector<std::pair<std::string, std::string>>& Out, std::string_view Help)
    {
        std::string Primary = primarySpelling(Names);
        std::string Expected(MetaVar.empty() ? std::string_view("KEY=VALUE") : MetaVar);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary), Expected = std::move(Expected)](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         INK_TRY_ASSIGN(auto Pair, splitKeyValue(Raw, Primary, Expected));
                         Out.push_back(std::move(Pair));
                         return {};
                     },
                     Help);
    }

    OptionParser& OptionParser::keyValueMap(std::string_view Names, std::string_view MetaVar, std::unordered_map<std::string, std::string>& Out, std::string_view Help)
    {
        std::string Primary = primarySpelling(Names);
        std::string Expected(MetaVar.empty() ? std::string_view("KEY=VALUE") : MetaVar);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary), Expected = std::move(Expected)](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         INK_TRY_ASSIGN(auto Pair, splitKeyValue(Raw, Primary, Expected));
                         Out.insert_or_assign(std::move(Pair.first), std::move(Pair.second));
                         return {};
                     },
                     Help);
    }

    OptionParser& OptionParser::uint32(std::string_view Names, std::string_view MetaVar, std::uint32_t& Out, std::string_view Help, std::uint32_t Min, std::uint32_t Max)
    {
        std::string Primary = primarySpelling(Names);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary), Min, Max](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         INK_TRY_ASSIGN(const auto Parsed, parseUnsignedInRange<std::uint32_t>(Raw, Primary, Min, Max));
                         Out = Parsed;
                         return {};
                     },
                     Help);
    }

    OptionParser& OptionParser::optionalUint32(std::string_view Names, std::string_view MetaVar, std::optional<std::uint32_t>& Out, std::string_view Help, std::uint32_t Min, std::uint32_t Max)
    {
        std::string Primary = primarySpelling(Names);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary), Min, Max](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         INK_TRY_ASSIGN(const auto Parsed, parseUnsignedInRange<std::uint32_t>(Raw, Primary, Min, Max));
                         Out = Parsed;
                         return {};
                     },
                     Help);
    }

    OptionParser& OptionParser::uint64(std::string_view Names, std::string_view MetaVar, std::uint64_t& Out, std::string_view Help, std::uint64_t Min, std::uint64_t Max)
    {
        std::string Primary = primarySpelling(Names);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary), Min, Max](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         INK_TRY_ASSIGN(const auto Parsed, parseUnsignedInRange<std::uint64_t>(Raw, Primary, Min, Max));
                         Out = Parsed;
                         return {};
                     },
                     Help);
    }

    OptionParser& OptionParser::optionalSize(std::string_view Names, std::string_view MetaVar, std::optional<std::size_t>& Out, std::string_view Help, std::size_t Min, std::size_t Max)
    {
        std::string Primary = primarySpelling(Names);
        return value(Names, MetaVar, [&Out, Primary = std::move(Primary), Min, Max](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                     {
                         INK_TRY_ASSIGN(const auto Parsed, parseUnsignedInRange<std::size_t>(Raw, Primary, Min, Max));
                         Out = Parsed;
                         return {};
                     },
                     Help);
    }

    const OptionParser::OptionSpec* OptionParser::findExact(std::string_view Spelling) const noexcept
    {
        for (const auto& Spec : Specs)
        {
            for (const auto& Candidate : Spec.Spellings)
            {
                if (Candidate == Spelling)
                {
                    return &Spec;
                }
            }
        }
        return nullptr;
    }

    const OptionParser::OptionSpec* OptionParser::findJoinedShort(std::string_view Arg, std::string_view& OutPrefix, std::string_view& OutValue) const noexcept
    {
        if (Arg.size() < 3U || !Arg.starts_with('-') || Arg.starts_with("--"))
        {
            return nullptr;
        }
        for (const auto& Spec : Specs)
        {
            if (Spec.Kind != OptionKind::Value || !Spec.AllowJoinedShort)
            {
                continue;
            }
            for (const auto& Candidate : Spec.Spellings)
            {
                if (Candidate.starts_with('-') && !Candidate.starts_with("--") && Arg.size() > Candidate.size() && Arg.starts_with(Candidate))
                {
                    OutPrefix = Candidate;
                    OutValue = Arg.substr(Candidate.size());
                    return &Spec;
                }
            }
        }
        return nullptr;
    }

    bool OptionParser::takesSeparateValue(std::string_view Argument) const noexcept
    {
        const auto [Flag, InlineVal] = splitFlag(Argument);
        if (InlineVal.has_value())
        {
            return false;
        }
        const OptionSpec* Spec = findExact(Flag);
        return Spec != nullptr && Spec->Kind == OptionKind::Value;
    }

    template <typename StringT>
    std::expected<OptionParseResult, core::Diagnostic> OptionParser::parseRange(std::span<const StringT> Args, OptionParseOptions Options) const
    {
        OptionParseResult Result;
        std::size_t I = 0U;
        for (; I < Args.size(); ++I)
        {
            const std::string_view Arg(Args[I]);
            if (Arg.contains('\0'))
            {
                return std::unexpected(invalidOption(Arg, "argument contains a null byte"));
            }
            if (Arg == "--")
            {
                Result.SawDoubleDash = true;
                ++I;
                if (Options.CaptureDoubleDashTail)
                {
                    for (; I < Args.size(); ++I)
                    {
                        Result.PassthroughArgs.emplace_back(Args[I]);
                    }
                }
                else
                {
                    for (; I < Args.size(); ++I)
                    {
                        Result.Positionals.emplace_back(Args[I]);
                    }
                }
                break;
            }
            if (!Arg.starts_with('-') || (Options.AllowBareDashPositional && Arg == "-"))
            {
                if (Options.StopAtFirstPositional)
                {
                    break;
                }
                Result.Positionals.emplace_back(Arg);
                continue;
            }

            const auto [Flag, InlineVal] = splitFlag(Arg);
            const OptionSpec* Spec = findExact(Flag);
            if (Spec != nullptr)
            {
                if (Spec->Kind == OptionKind::Flag)
                {
                    if (InlineVal.has_value())
                    {
                        return std::unexpected(invalidOption(Flag, "option takes no value"));
                    }
                    INK_TRY(Spec->FlagCallback());
                    continue;
                }
                if (Spec->Kind == OptionKind::OptionalValueFlag)
                {
                    INK_TRY(Spec->OptionalValueCallback(InlineVal));
                    continue;
                }
                std::string_view Val;
                if (InlineVal.has_value())
                {
                    Val = *InlineVal;
                }
                else
                {
                    if (I + 1U >= Args.size())
                    {
                        return std::unexpected(invalidOption(Flag, "option requires a value"));
                    }
                    Val = Args[++I];
                }
                INK_TRY(Spec->ValueCallback(Val));
                continue;
            }

            std::string_view ShortPrefix;
            std::string_view JoinedValue;
            if (const OptionSpec* JoinedSpec = findJoinedShort(Arg, ShortPrefix, JoinedValue); JoinedSpec != nullptr)
            {
                INK_TRY(JoinedSpec->ValueCallback(JoinedValue));
                continue;
            }

            if (Options.AllowUnknownOptions)
            {
                Result.UnknownArgs.emplace_back(Arg);
                continue;
            }
            return std::unexpected(invalidOption(Flag, "unknown option"));
        }
        Result.NextIndex = I;
        return Result;
    }

    std::expected<OptionParseResult, core::Diagnostic> OptionParser::parse(std::span<const std::string> Args, OptionParseOptions Options) const
    {
        return parseRange(Args, Options);
    }

    std::expected<OptionParseResult, core::Diagnostic> OptionParser::parse(std::span<const std::string_view> Args, OptionParseOptions Options) const
    {
        return parseRange(Args, Options);
    }

    std::string OptionParser::helpText() const
    {
        std::ostringstream Out;
        if (!UsageLine.empty())
        {
            Out << UsageLine << "\n";
        }
        if (!Description.empty())
        {
            Out << Description << "\n";
        }
        for (const auto& Section : HelpSections)
        {
            if (Section.Entries.empty())
            {
                continue;
            }
            Out << "\n"
                << Section.Heading << "\n";
            std::size_t MaxName = 0U;
            for (const auto& Entry : Section.Entries)
            {
                MaxName = std::max(MaxName, Entry.Name.size() + 2U);
            }
            const std::size_t PadWidth = std::min<std::size_t>(MaxName + 2U, 42U);
            for (const auto& Entry : Section.Entries)
            {
                const std::string Left = "  " + Entry.Name;
                Out << Left;
                if (!Entry.Help.empty())
                {
                    if (Left.size() + 2U <= PadWidth)
                    {
                        Out << std::string(PadWidth - Left.size(), ' ');
                    }
                    else
                    {
                        Out << "  ";
                    }
                    Out << Entry.Help;
                }
                Out << "\n";
            }
        }
        if (!Specs.empty())
        {
            if (!HelpSections.empty())
            {
                Out << "\n";
            }
            Out << "Options:\n";
            std::vector<std::pair<std::string, std::string_view>> Rows;
            Rows.reserve(Specs.size());
            std::size_t MaxLeft = 0U;
            for (const auto& Spec : Specs)
            {
                std::string Left = "  ";
                for (std::size_t I = 0U; I < Spec.Spellings.size(); ++I)
                {
                    if (I > 0U)
                    {
                        Left.append(", ");
                    }
                    Left.append(Spec.Spellings[I]);
                }
                if (!Spec.MetaVar.empty())
                {
                    Left.push_back(' ');
                    Left.append(Spec.MetaVar);
                }
                MaxLeft = std::max(MaxLeft, Left.size());
                Rows.emplace_back(std::move(Left), Spec.Help);
            }
            const std::size_t PadWidth = std::min<std::size_t>(MaxLeft + 2U, 42U);
            for (const auto& [Left, Help] : Rows)
            {
                Out << Left;
                if (!Help.empty())
                {
                    if (Left.size() + 2U <= PadWidth)
                    {
                        Out << std::string(PadWidth - Left.size(), ' ');
                    }
                    else
                    {
                        Out << "  ";
                    }
                    Out << Help;
                }
                Out << "\n";
            }
        }
        return std::move(Out).str();
    }

    void registerCommonOptions(OptionParser& Parser, CommonOptions& Common)
    {
        Parser.choice("--error-format", "<human|short|json|sarif>", ErrorFormats, Common.ErrorStyle, "Diagnostic output format");
        Parser.choice("--color", "<auto|always|never>", ColorPolicies, Common.Color, "Color policy");
        Parser.value("--log-file", "<PATH>", [&Common](std::string_view Value) -> std::expected<void, core::Diagnostic>
                     {
                         if (Value.empty() || !core::pathFromUtf8(Value))
                         {
                             return std::unexpected(invalidOption("--log-file", "expected a non-empty UTF-8 log file path"));
                         }
                         Common.LogFile = std::string(Value);
                         return {};
                     },
                     "Write logs/timings to file");
        Parser.flag("-v,--verbose", Common.Verbose, "Enable verbose logging");
        Parser.flag("-h,--help", Common.ShowHelp, "Show help");
        Parser.flag("-V,--version", Common.ShowVersion, "Show version");
    }

    void registerLintOverrideOptions(OptionParser& Parser, std::vector<core::LintOverrideEntry>& Out, bool IncludeLongAliases)
    {
        auto RegisterLevel = [&](std::string_view Names, std::string_view PrimaryFlag, core::LintOverrideLevel Level, std::string_view Help)
        {
            Parser.value(Names, "<RULE>", [&Out, Flag = std::string(PrimaryFlag), Level](std::string_view Value) -> std::expected<void, core::Diagnostic>
                         {
                             if (Value.empty())
                             {
                                 return std::unexpected(invalidOption(Flag, "option requires a value"));
                             }
                             Out.push_back(core::LintOverrideEntry{std::string(Value), Level});
                             return {};
                         },
                         Help);
        };
        RegisterLevel(IncludeLongAliases ? "-A,--allow" : "-A", "-A", core::LintOverrideLevel::Allow, "Allow (suppress) lint rule (repeatable)");
        RegisterLevel(IncludeLongAliases ? "-W,--warn" : "-W", "-W", core::LintOverrideLevel::Warn, "Warn on lint rule (repeatable)");
        RegisterLevel(IncludeLongAliases ? "-D,--deny" : "-D", "-D", core::LintOverrideLevel::Deny, "Deny lint rule (error, repeatable)");
    }

    std::expected<CommonOptionAction, core::Diagnostic> evaluateCommonOptions(const CommonOptions& Common, bool Timings)
    {
        INK_TRY(Common.validate(Timings));
        if (Common.ShowHelp)
        {
            return CommonOptionAction::ShowHelp;
        }
        if (Common.ShowVersion)
        {
            return CommonOptionAction::ShowVersion;
        }
        return CommonOptionAction::Continue;
    }

    std::expected<void, core::Diagnostic> validatePositionalCount(std::span<const std::string> Positionals, std::size_t Min, std::size_t Max, std::string_view CommandName, std::string_view MissingMessage)
    {
        if (Positionals.size() < Min)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, std::string(CommandName), std::string(MissingMessage)));
        }
        if (Positionals.size() > Max)
        {
            return std::unexpected(invalidOption(Positionals[Max], "unexpected positional argument"));
        }
        return {};
    }

    std::expected<std::optional<SubcommandDispatch>, core::Diagnostic> parseSubcommandHead(const OptionParser& HeadParser, const CommonOptions& Common, std::span<const std::string> Args, CommonOptionAction& OutAction)
    {
        OutAction = CommonOptionAction::Continue;
        INK_TRY_ASSIGN(const auto HeadRes, HeadParser.parse(Args, OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false}));
        INK_TRY_ASSIGN(OutAction, evaluateCommonOptions(Common));
        if (OutAction != CommonOptionAction::Continue || HeadRes.NextIndex >= Args.size())
        {
            return std::nullopt;
        }
        return SubcommandDispatch{Args[HeadRes.NextIndex], Args.subspan(HeadRes.NextIndex + 1U)};
    }

    void registerFmtForwardOptions(OptionParser& Parser, std::vector<std::string>& ForwardArgs, bool& OutPassThrough)
    {
        auto ForwardFlag = [&ForwardArgs](std::string_view Name, bool* MarkPassThrough = nullptr)
        {
            return [&ForwardArgs, Flag = std::string(Name), MarkPassThrough]() -> std::expected<void, core::Diagnostic>
            {
                if (MarkPassThrough != nullptr)
                {
                    *MarkPassThrough = true;
                }
                ForwardArgs.push_back(Flag);
                return {};
            };
        };
        auto ForwardValue = [&ForwardArgs](std::string_view Name)
        {
            return [&ForwardArgs, Flag = std::string(Name)](std::string_view Val) -> std::expected<void, core::Diagnostic>
            {
                ForwardArgs.push_back(Flag);
                ForwardArgs.emplace_back(Val);
                return {};
            };
        };

        Parser.flag("-h,--help", ForwardFlag("--help", &OutPassThrough));
        Parser.flag("-V,--version", ForwardFlag("--version", &OutPassThrough));
        Parser.flag("-v,--verbose", ForwardFlag("--verbose"));
        Parser.value("--error-format", "<FMT>", ForwardValue("--error-format"));
        Parser.value("--color", "<POLICY>", ForwardValue("--color"));
        Parser.value("--log-file", "<PATH>", ForwardValue("--log-file"));
        Parser.flag(FmtCliOptionNames::Stdin, ForwardFlag(FmtCliOptionNames::Stdin, &OutPassThrough));
        Parser.flag(FmtCliOptionNames::Check, ForwardFlag(FmtCliOptionNames::Check));
        Parser.flag(FmtCliOptionNames::Diff, ForwardFlag(FmtCliOptionNames::Diff));
        Parser.value(FmtCliOptionNames::Config, "<PATH>", ForwardValue(FmtCliOptionNames::Config));
        Parser.value(FmtCliOptionNames::Range, "<RANGE>", ForwardValue(FmtCliOptionNames::Range));
        Parser.value(FmtCliOptionNames::IndentWidth, "<N>", ForwardValue(FmtCliOptionNames::IndentWidth));
        Parser.value(FmtCliOptionNames::MaxWidth, "<N>", ForwardValue(FmtCliOptionNames::MaxWidth));
        Parser.value(FmtCliOptionNames::BraceStyle, "<STYLE>", ForwardValue(FmtCliOptionNames::BraceStyle));
    }

    namespace
    {
        template <typename StringT>
        void prescanDiagnosticFormatRange(std::span<const StringT> Args, core::DiagnosticOutputStyle& OutStyle, core::ColorPolicy& OutColor, std::span<const std::string_view> SkipValueFlags) noexcept
        {
            for (std::size_t I = 0U; I < Args.size(); ++I)
            {
                const std::string_view Arg(Args[I]);
                if (Arg == "--")
                {
                    break;
                }
                if (std::ranges::contains(SkipValueFlags, Arg))
                {
                    ++I;
                    continue;
                }
                const auto [Flag, InlineVal] = splitFlag(Arg);
                if (Flag != "--error-format" && Flag != "--color")
                {
                    continue;
                }
                std::string_view Value;
                if (InlineVal.has_value())
                {
                    Value = *InlineVal;
                }
                else if (I + 1U < Args.size())
                {
                    Value = Args[++I];
                }
                else
                {
                    break;
                }
                if (Flag == "--error-format")
                {
                    for (const auto& Entry : ErrorFormats)
                    {
                        if (Entry.Name == Value)
                        {
                            OutStyle = Entry.Value;
                            break;
                        }
                    }
                }
                else
                {
                    for (const auto& Entry : ColorPolicies)
                    {
                        if (Entry.Name == Value)
                        {
                            OutColor = Entry.Value;
                            break;
                        }
                    }
                }
            }
        }
    } // namespace

    void prescanDiagnosticFormat(std::span<const std::string_view> Args, core::DiagnosticOutputStyle& OutStyle, core::ColorPolicy& OutColor, std::span<const std::string_view> SkipValueFlags) noexcept
    {
        prescanDiagnosticFormatRange(Args, OutStyle, OutColor, SkipValueFlags);
    }

    void prescanDiagnosticFormat(std::span<const std::string> Args, core::DiagnosticOutputStyle& OutStyle, core::ColorPolicy& OutColor, std::span<const std::string_view> SkipValueFlags) noexcept
    {
        prescanDiagnosticFormatRange(Args, OutStyle, OutColor, SkipValueFlags);
    }
} // namespace ink::toolchain::cli
