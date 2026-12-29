#ifndef INK_CORE_SUPPORT_FILE_UPDATE_H
#define INK_CORE_SUPPORT_FILE_UPDATE_H

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

namespace ink::core
{
    // Replace only an unchanged regular file. Stage beside its resolved target.
    std::expected<void, std::error_code> replaceUnchangedFile(const std::filesystem::path& Path, std::string_view Original, std::string_view Replacement);
    std::expected<std::filesystem::path, std::error_code> createSiblingStage(const std::filesystem::path& Destination);

    // Publish Stage/next beside Destination. On a failed restore Stage/previous remains available.
    std::expected<void, std::string> publishStagedDirectory(const std::filesystem::path& Stage, const std::filesystem::path& Destination, bool ReplaceExisting);
} // namespace ink::core

#endif
