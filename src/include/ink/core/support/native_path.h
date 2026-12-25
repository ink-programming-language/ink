#ifndef INK_CORE_SUPPORT_NATIVE_PATH_H
#define INK_CORE_SUPPORT_NATIVE_PATH_H

#include <filesystem>
#include <expected>
#include <system_error>
#include <string>
#include <string_view>

namespace ink::core
{
    // Empty input is valid. Reject embedded NULs and malformed Unicode, even on byte-oriented hosts.
    std::expected<std::filesystem::path, std::errc> pathFromUtf8(std::string_view Text);
    std::expected<std::string, std::errc> pathToUtf8(const std::filesystem::path& Path);

#if defined(_WIN32)
    std::expected<std::wstring, std::errc> wideFromUtf8(std::string_view Text);
    std::expected<std::string, std::errc> wideToUtf8(std::wstring_view Text);
#endif
} // namespace ink::core

#endif
