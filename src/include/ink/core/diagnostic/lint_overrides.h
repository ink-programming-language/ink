#ifndef INK_CORE_DIAGNOSTIC_LINT_OVERRIDES_H
#define INK_CORE_DIAGNOSTIC_LINT_OVERRIDES_H

#include <cstdint>
#include <string>

namespace ink::core
{
    enum class LintOverrideLevel : std::uint8_t
    {
        Allow,
        Warn,
        Deny,
    };

    struct LintOverrideEntry
    {
            std::string LintName;
            LintOverrideLevel Level = LintOverrideLevel::Warn;
    };
} // namespace ink::core

#endif
