#include "ink/core/support/env.h"

#include "ink/core/config.h"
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
} // namespace ink::core
