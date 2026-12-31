#ifndef INK_CORE_DIAGNOSTIC_LINT_OVERRIDES_H
#define INK_CORE_DIAGNOSTIC_LINT_OVERRIDES_H

#include "ink/core/name/name.h"

#include <cstdint>
#include <string>
#include <vector>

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

    struct ExtensionAllowState
    {
            std::vector<Name> Names;
            bool AllowAll = false;
    };
} // namespace ink::core

#endif
