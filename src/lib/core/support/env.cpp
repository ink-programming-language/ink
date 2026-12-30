#include "ink/core/support/env.h"

#include "ink/core/config.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"

#include <cstdlib>
#include <string>

#if INK_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace ink::core
{
    std::optional<std::string> readEnvUtf8Raw(std::string_view Name)
    {
        INK_RETURN_IF(Name.empty(), std::nullopt);
#if INK_PLATFORM_WINDOWS
        const auto WideName = wideFromUtf8(Name);
        INK_RETURN_IF(!WideName, std::nullopt);
        SetLastError(ERROR_SUCCESS);
        const DWORD Needed = GetEnvironmentVariableW(WideName->c_str(), nullptr, 0U);
        if (Needed == 0U)
        {
            if (GetLastError() == ERROR_ENVVAR_NOT_FOUND)
            {
                return std::nullopt;
            }
            return std::string{};
        }
        std::wstring Buffer(static_cast<std::size_t>(Needed), L'\0');
        const DWORD Written = GetEnvironmentVariableW(WideName->c_str(), Buffer.data(), Needed);
        if (Written == 0U && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        {
            return std::nullopt;
        }
        Buffer.resize(static_cast<std::size_t>(Written));
        auto Utf8 = wideToUtf8(Buffer);
        INK_RETURN_IF(!Utf8, std::nullopt);
        return std::move(*Utf8);
#else
        const std::string NameStr(Name);
        const char* Value = std::getenv(NameStr.c_str());
        INK_RETURN_IF(Value == nullptr, std::nullopt);
        return std::string(Value);
#endif
    }

    std::optional<std::string> readEnvUtf8(std::string_view Name)
    {
        auto Raw = readEnvUtf8Raw(Name);
        INK_RETURN_IF(!Raw || Raw->empty(), std::nullopt);
        return Raw;
    }

    std::expected<std::optional<std::filesystem::path>, std::string> resolveDefaultInkHomeDir()
    {
        if (const auto InkHome = readEnvUtf8("INK_HOME"); InkHome.has_value())
        {
            auto Home = pathFromUtf8(*InkHome);
            INK_RETURN_UNEXPECTED_IF(!Home || Home->empty(), "invalid INK_HOME");
            return std::move(*Home);
        }
#if INK_PLATFORM_WINDOWS
        const auto UserHome = readEnvUtf8("USERPROFILE");
#else
        const auto UserHome = readEnvUtf8("HOME");
#endif
        if (UserHome.has_value())
        {
            if (auto Home = pathFromUtf8(*UserHome); Home && !Home->empty())
            {
                return *Home / ".ink";
            }
        }
        return std::nullopt;
    }
} // namespace ink::core
