#ifndef INK_CORE_SUPPORT_NATIVE_PATH_H
#define INK_CORE_SUPPORT_NATIVE_PATH_H

#include "ink/core/config.h"
#include "ink/core/support/file_update.h"

#include <cstdint>
#include <expected>
#include <filesystem>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace ink::core
{
    // Only for existing disk files. Virtual sources keep their logical identity.
    class PhysicalFileSet final
    {
        public:
            std::expected<bool, std::error_code> insert(const std::filesystem::path& Path);

        private:
            std::set<std::pair<std::uintmax_t, std::uintmax_t>> Identities;
            std::vector<std::filesystem::path> Paths;
            std::vector<std::size_t> Unidentified;
    };

    // Empty input is valid. Reject embedded NULs and malformed Unicode, even on byte-oriented hosts.
    std::expected<std::filesystem::path, std::errc> pathFromUtf8(std::string_view Text);
    // Only for internally produced paths and command arguments already checked for UTF-8 and embedded NUL.
    // Use pathFromUtf8 and propagate its error for environment values, file contents and other external inputs.
    std::filesystem::path validatedPath(std::string_view Text);
    std::expected<std::string, std::errc> pathToUtf8(const std::filesystem::path& Path);

#if INK_PLATFORM_WINDOWS
    std::expected<std::wstring, std::errc> wideFromUtf8(std::string_view Text);
    std::expected<std::string, std::errc> wideToUtf8(std::wstring_view Text);
#endif
} // namespace ink::core

#endif
