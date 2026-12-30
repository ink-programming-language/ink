#include "ink/core/support/file_update.h"

#include "ink/core/support/file_io.h"
#include "ink/core/support/native_path.h"

#include <array>
#include <atomic>
#include <chrono>
#include <fstream>
#include <string_view>

namespace ink::core
{
    namespace
    {
        namespace fs = std::filesystem;

        constexpr std::string_view StagePrefix = ".ink-stage-";
        constexpr std::string_view StageNextName = "next";
        constexpr std::string_view StagePreviousName = "previous";
        constexpr std::string_view StageContentsName = "contents";
        constexpr unsigned MaxStageCreateAttempts = 64U;
        constexpr std::size_t CompareBufferBytes = 8192U;
    } // namespace

    std::expected<fs::path, std::error_code> createSiblingStage(const fs::path& Destination)
    {
        static std::atomic<std::uint64_t> Sequence{0};
        const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        for (unsigned Attempt = 0; Attempt != MaxStageCreateAttempts; ++Attempt)
        {
            auto Candidate = Destination.parent_path() / (std::string(StagePrefix) + std::to_string(currentProcessId()) + "-" + std::to_string(Stamp) + "-" + std::to_string(Sequence.fetch_add(1U)));
            std::error_code Ec;
            if (fs::create_directory(Candidate, Ec))
            {
                return Candidate;
            }
            if (Ec && Ec != std::errc::file_exists)
            {
                return std::unexpected(Ec);
            }
        }
        return std::unexpected(std::make_error_code(std::errc::file_exists));
    }

    std::expected<void, std::string> publishStagedDirectory(const fs::path& Stage, const fs::path& Destination, bool ReplaceExisting)
    {
        std::error_code Ec;
        if (Stage.parent_path() != Destination.parent_path() || Stage == Destination || !Stage.filename().native().starts_with(fs::path(StagePrefix).native()))
        {
            return std::unexpected("expected a temporary sibling of the destination");
        }
        const auto Backup = Stage / StagePreviousName;
        const auto Discard = [&](std::error_code Error)
        {
            std::error_code Ignored;
            fs::remove_all(Stage, Ignored);
            return std::unexpected(Error.message());
        };
        if (ReplaceExisting)
        {
            fs::rename(Destination, Backup, Ec);
            if (Ec)
            {
                return Discard(Ec);
            }
        }
        fs::rename(Stage / StageNextName, Destination, Ec);
        if (Ec)
        {
            const auto Failure = Ec;
            if (ReplaceExisting)
            {
                fs::rename(Backup, Destination, Ec);
                if (Ec)
                {
                    return std::unexpected(Failure.message() + ". Previous contents retained at " + pathToUtf8(Backup).value_or("<invalid path>"));
                }
            }
            return Discard(Failure);
        }
        fs::remove_all(Stage, Ec);
        if (Ec)
        {
            return std::unexpected("published, but could not remove staging directory: " + Ec.message());
        }
        return {};
    }

    std::expected<void, std::error_code> replaceUnchangedFile(const fs::path& Path, std::string_view Original, std::string_view Replacement)
    {
        std::error_code Ec;
        const auto Target = fs::canonical(Path, Ec);
        if (Ec)
        {
            return std::unexpected(Ec);
        }
        const auto Status = fs::status(Target, Ec);
        if (Ec || !fs::is_regular_file(Status))
        {
            return std::unexpected(Ec ? Ec : std::make_error_code(std::errc::invalid_argument));
        }
        const auto Stage = createSiblingStage(Target);
        if (!Stage)
        {
            return std::unexpected(Stage.error());
        }
        struct Cleanup
        {
                fs::path Dir;

                ~Cleanup()
                {
                    std::error_code Ignored;
                    fs::remove_all(Dir, Ignored);
                }
        };
        const Cleanup Guard{*Stage};
        const auto Temp = *Stage / StageContentsName;
        std::ofstream Out(Temp, std::ios::binary | std::ios::noreplace);
        Out.write(Replacement.data(), static_cast<std::streamsize>(Replacement.size()));
        Out.close();
        if (!Out.good())
        {
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
        fs::permissions(Temp, Status.permissions(), Ec);
        if (Ec)
        {
            return std::unexpected(Ec);
        }
        std::ifstream Current(Target, std::ios::binary);
        std::array<char, CompareBufferBytes> Buffer;
        while (Current)
        {
            Current.read(Buffer.data(), Buffer.size());
            const std::string_view Chunk(Buffer.data(), static_cast<std::size_t>(Current.gcount()));
            if (!Original.starts_with(Chunk))
            {
                return std::unexpected(std::make_error_code(std::errc::state_not_recoverable));
            }
            Original.remove_prefix(Chunk.size());
        }
        if (Current.bad() || !Current.eof())
        {
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
        if (!Original.empty())
        {
            return std::unexpected(std::make_error_code(std::errc::state_not_recoverable));
        }
        Current.close();
        if (!atomicReplaceFile(Temp, Target, Ec))
        {
            return std::unexpected(Ec ? Ec : std::make_error_code(std::errc::io_error));
        }
        return {};
    }
} // namespace ink::core
