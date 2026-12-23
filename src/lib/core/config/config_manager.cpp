#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_engine.h"

#include <charconv>
#include <cstdlib>
#include <optional>
#include <string_view>
#include <system_error>
#include <unordered_map>

namespace ink::core
{
    namespace
    {
        struct ConfigEntry
        {
                const char* EnvironmentName;
                std::string_view DefaultValue;
        };

        const ConfigEntry& findConfig(ConfigKind Kind)
        {
            static const std::unordered_map<ConfigKind, ConfigEntry> Configs = {
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue) {ConfigKind::Kind, {EnvironmentName, DefaultValue}},
#include "ink/core/config/config.def"
#undef INK_CONFIG
            };
            const auto Entry = Configs.find(Kind);
            if (Entry == Configs.end())
            {
                DiagnosticEngine{}.report<DiagnosticKind::ConfigNotFound>({}, static_cast<std::size_t>(Kind));
            }
            return Entry->second;
        }

        std::optional<std::string> readRawEnvironment(const char* Name)
        {
#ifdef _MSC_VER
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

        template <typename UnsignedType>
        std::optional<UnsignedType> parseUnsignedDecimal(std::string_view Text)
        {
            if (Text.empty())
            {
                return std::nullopt;
            }
            for (const char Ch : Text)
            {
                if (Ch < '0' || Ch > '9')
                {
                    return std::nullopt;
                }
            }
            UnsignedType Value = 0;
            const auto Result = std::from_chars(Text.data(), Text.data() + Text.size(), Value);
            if (Result.ec != std::errc{} || Result.ptr != Text.data() + Text.size())
            {
                return std::nullopt;
            }
            return Value;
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
        const ConfigEntry& Entry = findConfig(Kind);
        if (auto EnvironmentValue = readRawEnvironment(Entry.EnvironmentName))
        {
            return std::move(*EnvironmentValue);
        }
        return std::string(Entry.DefaultValue);
    }

    std::size_t ConfigManager::readSize(ConfigKind Kind)
    {
        const ConfigEntry& Entry = findConfig(Kind);
        if (const auto EnvironmentValue = readRawEnvironment(Entry.EnvironmentName))
        {
            if (const auto Value = parseUnsignedDecimal<std::size_t>(*EnvironmentValue))
            {
                return *Value;
            }
        }
        const auto DefaultValue = parseUnsignedDecimal<std::size_t>(Entry.DefaultValue);
        if (!DefaultValue)
        {
            DiagnosticEngine{}.report<DiagnosticKind::ConfigInvalidSizeDefault>({}, Entry.EnvironmentName, Entry.DefaultValue);
        }
        return *DefaultValue;
    }

    std::uint64_t ConfigManager::readUInt64(ConfigKind Kind)
    {
        const ConfigEntry& Entry = findConfig(Kind);
        if (const auto EnvironmentValue = readRawEnvironment(Entry.EnvironmentName))
        {
            if (const auto Value = parseUnsignedDecimal<std::uint64_t>(*EnvironmentValue))
            {
                return *Value;
            }
        }
        const auto DefaultValue = parseUnsignedDecimal<std::uint64_t>(Entry.DefaultValue);
        if (!DefaultValue)
        {
            DiagnosticEngine{}.report<DiagnosticKind::ConfigInvalidSizeDefault>({}, Entry.EnvironmentName, Entry.DefaultValue);
        }
        return *DefaultValue;
    }

    Version ConfigManager::readVersion(ConfigKind Kind)
    {
        const ConfigEntry& Entry = findConfig(Kind);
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
            DiagnosticEngine{}.report<DiagnosticKind::ConfigInvalidVersionDefault>({}, Entry.EnvironmentName, Entry.DefaultValue);
        }
        return *DefaultValue;
    }
} // namespace ink::core
