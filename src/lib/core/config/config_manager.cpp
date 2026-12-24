#include "ink/core/config/config_manager.h"
#include "ink/core/config.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/numeric/numeric_literal.h"

#include <cstdlib>
#include <iterator>
#include <optional>
#include <string_view>
#include <utility>

namespace ink::core
{
    namespace
    {
        const detail::ConfigEntry& findConfig(ConfigKind Kind)
        {
            const auto Index = static_cast<std::size_t>(Kind);
            if (Index >= std::size(detail::ConfigEntries))
            {
                DiagnosticEngine{}.reportICE<DiagnosticKind::ConfigNotFound>({}, Index);
            }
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

        template <std::unsigned_integral T>
        T readUnsigned(ConfigKind Kind)
        {
            const detail::ConfigEntry& Entry = findConfig(Kind);
            if (const auto EnvironmentValue = readRawEnvironment(Entry.EnvironmentName))
            {
                if (const auto Value = parseUnsignedDecimal<T>(*EnvironmentValue))
                {
                    return *Value;
                }
            }
            const auto DefaultValue = parseUnsignedDecimal<T>(Entry.DefaultValue);
            if (!DefaultValue)
            {
                DiagnosticEngine{}.reportICE<DiagnosticKind::ConfigInvalidSizeDefault>({}, Entry.EnvironmentName, Entry.DefaultValue);
            }
            return *DefaultValue;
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

    std::string ConfigManager::read(ConfigKind Kind)
    {
        const detail::ConfigEntry& Entry = findConfig(Kind);
        if (auto EnvironmentValue = readRawEnvironment(Entry.EnvironmentName))
        {
            return std::move(*EnvironmentValue);
        }
        return std::string(Entry.DefaultValue);
    }

    std::size_t ConfigManager::readSize(ConfigKind Kind)
    {
        return readUnsigned<std::size_t>(Kind);
    }

    std::uint64_t ConfigManager::readUInt64(ConfigKind Kind)
    {
        return readUnsigned<std::uint64_t>(Kind);
    }

    Version ConfigManager::readVersion(ConfigKind Kind)
    {
        const detail::ConfigEntry& Entry = findConfig(Kind);
        if (const auto EnvironmentValue = readRawEnvironment(Entry.EnvironmentName))
        {
            if (const auto Value = Version::parse(*EnvironmentValue))
            {
                return *Value;
            }
        }
        const auto DefaultValue = Version::parse(Entry.DefaultValue);
        if (!DefaultValue)
        {
            DiagnosticEngine{}.reportICE<DiagnosticKind::ConfigInvalidVersionDefault>({}, Entry.EnvironmentName, Entry.DefaultValue);
        }
        return *DefaultValue;
    }
} // namespace ink::core
