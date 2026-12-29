#ifndef INK_CORE_SUPPORT_FILE_IO_H
#define INK_CORE_SUPPORT_FILE_IO_H

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace ink::core
{
    unsigned long currentProcessId() noexcept;
    std::optional<std::filesystem::path> resolveExecutablePath(std::string_view FallbackArgv0 = {});
    std::string normalizeForwardSlashes(std::string Text);

    std::expected<std::string, std::error_code> readFileText(const std::filesystem::path& Path);
    std::expected<std::vector<std::uint8_t>, std::error_code> readFileBytes(const std::filesystem::path& Path);
    std::expected<void, std::error_code> writeFileBytes(const std::filesystem::path& Path, std::span<const std::uint8_t> Data);
    std::expected<void, std::error_code> writeFileText(const std::filesystem::path& Path, std::string_view Text);

    // Atomically replaces Destination with Source on the same filesystem.
    bool atomicReplaceFile(const std::filesystem::path& Source, const std::filesystem::path& Destination, std::error_code& Ec) noexcept;

    // Writes Data to a sibling temporary file and atomically replaces Path.
    std::expected<void, std::error_code> writeFileAtomic(const std::filesystem::path& Path, std::span<const std::uint8_t> Data);
    std::expected<void, std::error_code> writeFileAtomic(const std::filesystem::path& Path, std::string_view Text);
} // namespace ink::core

#endif
