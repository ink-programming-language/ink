#ifndef INK_TOOLCHAIN_CLI_OPTION_PARSER_H
#define INK_TOOLCHAIN_CLI_OPTION_PARSER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/lint_overrides.h"
#include "ink/core/support/hex.h"
#include "ink/toolchain/cli/arguments.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ink::toolchain::cli
{
    std::expected<std::pair<std::string, std::string>, core::Diagnostic> splitKeyValue(std::string_view Raw, std::string_view Flag, std::string_view ExpectedFormat = "KEY=VALUE");

    struct OptionParseOptions
    {
            bool StopAtFirstPositional = false;
            bool CaptureDoubleDashTail = true;
            bool AllowUnknownOptions = false;
            bool AllowBareDashPositional = true;
    };

    struct OptionParseResult
    {
            std::vector<std::string> Positionals;
            std::vector<std::string> PassthroughArgs;
            std::vector<std::string> UnknownArgs;
            std::size_t NextIndex = 0U;
            bool SawDoubleDash = false;
    };

    // Declarative table-driven CLI option parser shared across all Ink command-line tools.
    class OptionParser final
    {
        public:
            explicit OptionParser(std::string UsageLine = {}, std::string Description = {});

            // Add a named help section (e.g. "Subcommands:") and entries rendered by helpText().
            OptionParser& helpSection(std::string_view Heading);
            OptionParser& subcommand(std::string_view Name, std::string_view Help);

            // Names accepts comma-separated spellings, e.g. "-p,--package" or "--target-cpu,--cpu".
            OptionParser& flag(std::string_view Names, bool& Out, std::string_view Help = {});
            OptionParser& flag(std::string_view Names, std::function<std::expected<void, core::Diagnostic>()> OnFlag, std::string_view Help = {});
            OptionParser& optionalValueFlag(std::string_view Names, std::string_view MetaVar, std::function<std::expected<void, core::Diagnostic>(std::optional<std::string_view>)> OnFlag, std::string_view Help = {});
            OptionParser& value(std::string_view Names, std::string_view MetaVar, std::function<std::expected<void, core::Diagnostic>(std::string_view)> OnValue, std::string_view Help = {}, bool AllowJoinedShort = false);

            OptionParser& string(std::string_view Names, std::string_view MetaVar, std::string& Out, std::string_view Help = {}, bool AllowJoinedShort = false);
            OptionParser& nonEmptyString(std::string_view Names, std::string_view MetaVar, std::string& Out, std::string_view Help = {}, bool AllowJoinedShort = false);
            OptionParser& optionalString(std::string_view Names, std::string_view MetaVar, std::optional<std::string>& Out, std::string_view Help = {}, bool AllowJoinedShort = false);
            OptionParser& optionalNonEmptyString(std::string_view Names, std::string_view MetaVar, std::optional<std::string>& Out, std::string_view Help = {}, bool AllowJoinedShort = false);
            OptionParser& optionalPath(std::string_view Names, std::string_view MetaVar, std::optional<std::filesystem::path>& Out, std::string_view Help = {});
            OptionParser& requiredPath(std::string_view Names, std::string_view MetaVar, std::optional<std::filesystem::path>& Out, std::string_view Help = {});
            OptionParser& optionalBoolFlag(std::string_view Names, std::string_view MetaVar, bool& Out, std::string_view Help = {});
            OptionParser& optionalBoolFlag(std::string_view Names, std::string_view MetaVar, std::optional<bool>& Out, std::string_view Help = {});
            OptionParser& repeatableString(std::string_view Names, std::string_view MetaVar, std::vector<std::string>& Out, std::string_view Help = {}, bool AllowJoinedShort = false);

            template <std::size_t ByteCount>
            OptionParser& hexBytes(std::string_view Names, std::string_view MetaVar, std::optional<std::array<std::uint8_t, ByteCount>>& Out, std::string_view Help = {})
            {
                std::string Primary = primarySpelling(Names);
                return value(Names, MetaVar, [&Out, Primary = std::move(Primary)](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                             {
                                 auto Parsed = core::parseFixedHex<ByteCount>(Raw);
                                 if (!Parsed)
                                 {
                                     return std::unexpected(invalidOption(Primary, "expected " + std::to_string(ByteCount * 2U) + "-character hex digest"));
                                 }
                                 Out = *Parsed;
                                 return {};
                             },
                             Help);
            }
            OptionParser& commaList(std::string_view Names, std::string_view MetaVar, std::vector<std::string>& Out, std::string_view Help = {}, bool RejectEmpty = false);
            OptionParser& keyValue(std::string_view Names, std::string_view MetaVar, std::vector<std::pair<std::string, std::string>>& Out, std::string_view Help = {});
            OptionParser& keyValueMap(std::string_view Names, std::string_view MetaVar, std::unordered_map<std::string, std::string>& Out, std::string_view Help = {});
            OptionParser& uint32(std::string_view Names, std::string_view MetaVar, std::uint32_t& Out, std::string_view Help = {}, std::uint32_t Min = 0U, std::uint32_t Max = std::numeric_limits<std::uint32_t>::max());
            OptionParser& optionalUint32(std::string_view Names, std::string_view MetaVar, std::optional<std::uint32_t>& Out, std::string_view Help = {}, std::uint32_t Min = 0U, std::uint32_t Max = std::numeric_limits<std::uint32_t>::max());
            OptionParser& uint64(std::string_view Names, std::string_view MetaVar, std::uint64_t& Out, std::string_view Help = {}, std::uint64_t Min = 0U, std::uint64_t Max = std::numeric_limits<std::uint64_t>::max());
            OptionParser& optionalSize(std::string_view Names, std::string_view MetaVar, std::optional<std::size_t>& Out, std::string_view Help = {}, std::size_t Min = 0U, std::size_t Max = std::numeric_limits<std::size_t>::max());

            template <typename T, std::size_t N>
            OptionParser& choice(std::string_view Names, std::string_view MetaVar, const Choice<T> (&Table)[N], T& Out, std::string_view Help = {})
            {
                return choice(Names, MetaVar, std::span<const Choice<T>>(Table, N), Out, Help);
            }

            template <typename T>
            OptionParser& choice(std::string_view Names, std::string_view MetaVar, std::span<const Choice<T>> Table, T& Out, std::string_view Help = {})
            {
                std::vector<Choice<T>> Owned(Table.begin(), Table.end());
                std::string PrimaryFlag = primarySpelling(Names);
                return value(Names, MetaVar, [Owned = std::move(Owned), &Out, PrimaryFlag = std::move(PrimaryFlag)](std::string_view Raw) -> std::expected<void, core::Diagnostic>
                             {
                                 for (const auto& Entry : Owned)
                                 {
                                     if (Entry.Name == Raw)
                                     {
                                         Out = Entry.Value;
                                         return {};
                                     }
                                 }
                                 return std::unexpected(invalidOption(PrimaryFlag, "unsupported value '" + std::string(Raw) + "'"));
                             },
                             Help);
            }

            bool takesSeparateValue(std::string_view Argument) const noexcept;

            std::expected<OptionParseResult, core::Diagnostic> parse(std::span<const std::string> Args, OptionParseOptions Options = {}) const;
            std::expected<OptionParseResult, core::Diagnostic> parse(std::span<const std::string_view> Args, OptionParseOptions Options = {}) const;

            std::string helpText() const;

        private:
            enum class OptionKind : std::uint8_t
            {
                Flag,
                Value,
                OptionalValueFlag,
            };

            struct OptionSpec
            {
                    std::vector<std::string> Spellings;
                    std::string MetaVar;
                    std::string Help;
                    OptionKind Kind = OptionKind::Flag;
                    bool AllowJoinedShort = false;
                    std::function<std::expected<void, core::Diagnostic>()> FlagCallback;
                    std::function<std::expected<void, core::Diagnostic>(std::string_view)> ValueCallback;
                    std::function<std::expected<void, core::Diagnostic>(std::optional<std::string_view>)> OptionalValueCallback;
            };

            struct HelpEntry
            {
                    std::string Name;
                    std::string Help;
            };

            struct HelpSection
            {
                    std::string Heading;
                    std::vector<HelpEntry> Entries;
            };

            template <typename StringT>
            std::expected<OptionParseResult, core::Diagnostic> parseRange(std::span<const StringT> Args, OptionParseOptions Options) const;

            static std::string primarySpelling(std::string_view Names);
            static std::vector<std::string> splitSpellings(std::string_view Names);
            const OptionSpec* findExact(std::string_view Spelling) const noexcept;
            const OptionSpec* findJoinedShort(std::string_view Arg, std::string_view& OutPrefix, std::string_view& OutValue) const noexcept;

            std::string UsageLine;
            std::string Description;
            std::vector<HelpSection> HelpSections;
            std::vector<OptionSpec> Specs;
    };

    void registerCommonOptions(OptionParser& Parser, CommonOptions& Common);
    void registerLintOverrideOptions(OptionParser& Parser, std::vector<core::LintOverrideEntry>& Out, bool IncludeLongAliases = true);

    enum class CommonOptionAction : std::uint8_t
    {
        Continue,
        ShowHelp,
        ShowVersion,
    };

    std::expected<CommonOptionAction, core::Diagnostic> evaluateCommonOptions(const CommonOptions& Common, bool Timings = false);
    std::expected<void, core::Diagnostic> validatePositionalCount(std::span<const std::string> Positionals, std::size_t Min, std::size_t Max, std::string_view CommandName, std::string_view MissingMessage);

    struct SubcommandDispatch
    {
            std::string_view Name;
            std::span<const std::string> Args;
    };

    std::expected<std::optional<SubcommandDispatch>, core::Diagnostic> parseSubcommandHead(const OptionParser& HeadParser, const CommonOptions& Common, std::span<const std::string> Args, CommonOptionAction& OutAction);

    // SSOT flag descriptors for ink-fmt shared between standalone `ink-fmt` and `ink fmt` dispatch.
    struct FmtCliOptionNames
    {
            static constexpr std::string_view Check = "--check";
            static constexpr std::string_view Diff = "--diff";
            static constexpr std::string_view Stdin = "--stdin";
            static constexpr std::string_view Config = "--config";
            static constexpr std::string_view Range = "--range";
            static constexpr std::string_view IndentWidth = "--indent-width";
            static constexpr std::string_view MaxWidth = "--max-width";
            static constexpr std::string_view BraceStyle = "--brace-style";
    };

    void registerFmtForwardOptions(OptionParser& Parser, std::vector<std::string>& ForwardArgs, bool& OutPassThrough);

    // Pre-scan raw arguments (before response file expansion) for --error-format / --color so early errors honor them.
    // SkipValueFlags lists exact flags (such as "--link-arg") whose separate next argument is an opaque passthrough value.
    void prescanDiagnosticFormat(std::span<const std::string_view> Args, core::DiagnosticOutputStyle& OutStyle, core::ColorPolicy& OutColor, std::span<const std::string_view> SkipValueFlags = {}) noexcept;
    void prescanDiagnosticFormat(std::span<const std::string> Args, core::DiagnosticOutputStyle& OutStyle, core::ColorPolicy& OutColor, std::span<const std::string_view> SkipValueFlags = {}) noexcept;
} // namespace ink::toolchain::cli

#endif
