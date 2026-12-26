#include "ink/core/config/config_manager.h"
#include "ink/core/config.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/support/core_define.h"

#include <cstdlib>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

namespace ink::core
{
    namespace
    {
        const detail::ConfigEntry& findConfig(ConfigKind Kind)
        {
            const auto Index = static_cast<std::size_t>(Kind);
            INK_REPORT_ICE_IF(Index >= std::size(detail::ConfigEntries), DiagnosticEngine{}, DiagnosticKind::ConfigNotFound, {}, Index);
            return detail::ConfigEntries[Index];
        }

        std::optional<std::string> readRawEnvironment(const char* Name)
        {
#if INK_COMPILER_MSVC_ABI
            char* Buffer = nullptr;
            std::size_t Length = 0;
            if (_dupenv_s(&Buffer, &Length, Name) != 0 || Buffer == nullptr)
            {
                return std::nullopt;
            }
            std::string Result(Buffer);
            std::free(Buffer);
            return Result;
#else
            const char* EnvironmentValue = std::getenv(Name);
            if (EnvironmentValue == nullptr)
            {
                return std::nullopt;
            }
            return std::string(EnvironmentValue);
#endif
        }
    } // namespace

    const char* ConfigManager::environmentName(ConfigKind Kind)
    {
        return findConfig(Kind).EnvironmentName;
    }

    std::string_view ConfigManager::defaultValue(ConfigKind Kind)
    {
        return findConfig(Kind).DefaultValue;
    }

    std::optional<std::string> ConfigManager::captureEnvironmentValue(ConfigKind Kind)
    {
        return readRawEnvironment(findConfig(Kind).EnvironmentName);
    }
} // namespace ink::core
