#include "response_file.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/unicode.h"

#include <fstream>

namespace ink::toolchain::driver
{
    namespace
    {
        using Status = std::expected<void, core::Diagnostic>;

        core::Diagnostic makeFailure(std::string File, std::string Reason)
        {
            return core::makeDiagnostic<core::DiagnosticKind::DriverResponseFileFailed>({}, std::move(File), std::move(Reason));
        }

        Status failure(std::string File, std::string Reason)
        {
            return std::unexpected(makeFailure(std::move(File), std::move(Reason)));
        }

        auto onFailure(std::string_view File, std::string_view Prefix, std::string_view Reference)
        {
            return [File, Prefix, Reference](auto&&)
            {
                return makeFailure(std::string(File), std::string(Prefix) + std::string(Reference));
            };
        }

        class ResponseReader final
        {
            public:
                ResponseReader(const ArgumentConsumer& Consume, std::size_t MaxDepth, const ArgumentExpandPredicate& CanExpand, std::optional<std::filesystem::path> WorkingDir)
                    : Consume(Consume),
                      MaxDepth(MaxDepth),
                      CanExpand(CanExpand),
                      WorkingDir(std::move(WorkingDir))
                {
                }

                Status expand(std::string_view Arg, std::size_t Position, bool AllowExpand = true)
                {
                    const bool ExpandAllowed = AllowExpand && (!CanExpand || CanExpand(Arg));
                    if (!ExpandAllowed || Arg.size() < 2 || !Arg.starts_with('@'))
                    {
                        return Consume(Arg);
                    }
                    const auto Reference = Active.empty() ? "argument " + std::to_string(Position) : pathToUtf8(Active.back()) + " at byte " + std::to_string(Position);
                    const auto Name = Arg.substr(1);
                    INK_TRY_ASSIGN(auto Path, pathFromUtf8(Name).transform_error(onFailure("<response file>", "invalid UTF-8 path referenced by ", Reference)));
                    if (!Active.empty())
                    {
                        Path = Active.back().parent_path() / Path;
                    }
                    else if (WorkingDir.has_value() && Path.is_relative())
                    {
                        Path = *WorkingDir / Path;
                    }
                    const auto FileName = pathToUtf8(Path);
                    if (Active.size() >= MaxDepth)
                    {
                        return failure(FileName, "response file nesting depth limit exceeded at " + Reference);
                    }
                    std::error_code Error;
                    if (!std::filesystem::is_regular_file(Path, Error) || Error)
                    {
                        return failure(FileName, "could not open response file referenced by " + Reference);
                    }
                    const auto FileSize = std::filesystem::file_size(Path, Error);
                    if (!Error && FileSize > ResponseFileExpander::DefaultMaxFileBytes)
                    {
                        return failure(FileName, "response file exceeds maximum size limit referenced by " + Reference);
                    }
                    for (const auto& Ancestor : Active)
                    {
                        if (std::filesystem::equivalent(Path, Ancestor, Error))
                        {
                            return failure(FileName, "cyclic response file inclusion at " + Reference);
                        }
                        if (Error)
                        {
                            return failure(FileName, "unable to compare response files at " + Reference);
                        }
                    }
                    std::ifstream File(Path, std::ios::binary);
                    if (!File)
                    {
                        return failure(FileName, "could not open response file referenced by " + Reference);
                    }
                    std::string Content;
                    char Block[8192];
                    while (File)
                    {
                        File.read(Block, sizeof(Block));
                        const auto ReadBytes = static_cast<std::size_t>(File.gcount());
                        if (ReadBytes > ResponseFileExpander::DefaultMaxFileBytes - Content.size())
                        {
                            return failure(FileName, "response file exceeds maximum size limit referenced by " + Reference);
                        }
                        Content.append(Block, ReadBytes);
                    }
                    if (!File.eof() || File.bad())
                    {
                        return failure(FileName, "I/O error reading response file referenced by " + Reference);
                    }
                    for (std::size_t I = 0; I < Content.size();)
                    {
                        const auto Decoded = core::decodeUtf8(Content, I);
                        if (!Decoded.Valid || Decoded.Value == 0)
                        {
                            return failure(FileName, "invalid UTF-8 argument at byte " + std::to_string(I) + " in response file referenced by " + Reference);
                        }
                        I += Decoded.Length;
                    }
                    Active.push_back(std::move(Path));
                    auto Result = tokenize(Content);
                    Active.pop_back();
                    return Result;
                }

            private:
                const ArgumentConsumer& Consume;
                const std::size_t MaxDepth;
                const ArgumentExpandPredicate& CanExpand;
                const std::optional<std::filesystem::path> WorkingDir;
                std::vector<std::filesystem::path> Active;

                Status tokenize(std::string_view Content)
                {
                    constexpr std::string_view Whitespace = " \t\r\n";
                    std::size_t Pos = 0;
                    while ((Pos = Content.find_first_not_of(Whitespace, Pos)) != Content.npos)
                    {
                        const auto Start = Pos;
                        const bool StartsWithQuote = Content[Pos] == '"';
                        std::size_t Opening = Content.npos;
                        std::string Current;
                        while (Pos < Content.size())
                        {
                            const char Ch = Content[Pos++];
                            if (Ch == '"')
                            {
                                Opening = Opening == Content.npos ? Pos - 1 : Content.npos;
                            }
                            else if (Opening == Content.npos && Whitespace.find(Ch) != Whitespace.npos)
                            {
                                break;
                            }
                            else if (Opening != Content.npos && Ch == '\\' && Pos < Content.size() && (Content[Pos] == '"' || Content[Pos] == '\\'))
                            {
                                Current.push_back(Content[Pos++]);
                            }
                            else
                            {
                                Current.push_back(Ch);
                            }
                        }
                        if (Opening != Content.npos)
                        {
                            return failure(pathToUtf8(Active.back()), "unterminated double quote at byte " + std::to_string(Opening));
                        }
                        INK_TRY(expand(Current, Start, !StartsWithQuote));
                    }
                    return {};
                }
        };
    } // namespace

    std::expected<void, core::Diagnostic> forEachArgument(std::span<const std::string_view> RawArgs, const ArgumentConsumer& Consume, std::size_t MaxDepth, const ArgumentExpandPredicate& CanExpand, std::optional<std::filesystem::path> WorkingDir)
    {
        ResponseReader Reader(Consume, MaxDepth, CanExpand, std::move(WorkingDir));
        for (std::size_t I = 0; I < RawArgs.size(); ++I)
        {
            INK_TRY(Reader.expand(RawArgs[I], I + 1));
        }
        return {};
    }

    std::expected<std::vector<std::string>, core::Diagnostic> ResponseFileExpander::expand(std::span<const std::string_view> RawArgs, const PassthroughBoundaryPredicate& IsPassthroughBoundary, std::size_t MaxDepth, std::optional<std::filesystem::path> WorkingDir)
    {
        std::vector<std::string> Expanded;
        bool PositionalOnly = false;
        bool SkipNextExpand = false;
        const auto CanExpand = [&](std::string_view) -> bool
        {
            return !PositionalOnly && !SkipNextExpand;
        };
        const auto Append = [&](std::string_view Arg) -> Status
        {
            if (SkipNextExpand)
            {
                SkipNextExpand = false;
            }
            else if (!PositionalOnly)
            {
                if (Arg == "--")
                {
                    PositionalOnly = true;
                }
                else if (IsPassthroughBoundary && IsPassthroughBoundary(Arg))
                {
                    SkipNextExpand = true;
                }
            }
            Expanded.emplace_back(Arg);
            return {};
        };
        INK_TRY(forEachArgument(RawArgs, Append, MaxDepth, CanExpand, std::move(WorkingDir)));
        return Expanded;
    }

    std::expected<std::vector<std::string>, core::Diagnostic> ResponseFileExpander::expand(std::span<const std::string> RawArgs, const PassthroughBoundaryPredicate& IsPassthroughBoundary, std::size_t MaxDepth, std::optional<std::filesystem::path> WorkingDir)
    {
        const std::vector<std::string_view> Views(RawArgs.begin(), RawArgs.end());
        return expand(Views, IsPassthroughBoundary, MaxDepth, std::move(WorkingDir));
    }

    std::expected<std::vector<std::string>, core::Diagnostic> ResponseFileExpander::expand(std::span<const std::string_view> RawArgs, std::size_t MaxDepth, std::optional<std::filesystem::path> WorkingDir)
    {
        return expand(RawArgs, PassthroughBoundaryPredicate{}, MaxDepth, std::move(WorkingDir));
    }

    std::expected<std::vector<std::string>, core::Diagnostic> ResponseFileExpander::expand(std::span<const std::string> RawArgs, std::size_t MaxDepth, std::optional<std::filesystem::path> WorkingDir)
    {
        const std::vector<std::string_view> Views(RawArgs.begin(), RawArgs.end());
        return expand(Views, PassthroughBoundaryPredicate{}, MaxDepth, std::move(WorkingDir));
    }
} // namespace ink::toolchain::driver
