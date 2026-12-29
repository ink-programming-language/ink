#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/env.h"
#include "ink/core/support/macro_utils.h"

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
        return readEnvUtf8Raw(findConfig(Kind).EnvironmentName);
    }
} // namespace ink::core
