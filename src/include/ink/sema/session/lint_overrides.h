#ifndef INK_SEMA_SESSION_LINT_OVERRIDES_H
#define INK_SEMA_SESSION_LINT_OVERRIDES_H

#include <cstdint>
#include <string>

namespace ink::sema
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
} // namespace ink::sema

#endif
