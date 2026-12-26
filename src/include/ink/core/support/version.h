#ifndef INK_CORE_SUPPORT_VERSION_H
#define INK_CORE_SUPPORT_VERSION_H

#include "ink/core/numeric/numeric_literal.h"
#include "ink/core/support/macro_utils.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace ink::core
{
    // Numeric version components displayed as Major.Minor.Patch.
    class Version final
    {
        public:
            static constexpr std::size_t ComponentCount = 3U;

            constexpr explicit Version(std::uint32_t Major = 0, std::uint32_t Minor = 0, std::uint32_t Patch = 0) noexcept
                : Major(Major),
                  Minor(Minor),
                  Patch(Patch)
            {
            }

            constexpr std::uint32_t getMajor() const noexcept
            {
                return Major;
            }

            constexpr std::uint32_t getMinor() const noexcept
            {
                return Minor;
            }

            constexpr std::uint32_t getPatch() const noexcept
            {
                return Patch;
            }

            // Each component is an unsigned decimal uint32_t; all three components must be present.
            static constexpr std::optional<Version> parse(std::string_view Text) noexcept
            {
                std::uint32_t Components[ComponentCount] = {};
                for (std::size_t Index = 0; Index < ComponentCount; ++Index)
                {
                    const auto Separator = Text.find('.');
                    const bool Last = Index + 1U == ComponentCount;
                    INK_RETURN_IF(Last != (Separator == std::string_view::npos), std::nullopt);
                    const auto Parsed = parseUnsignedDecimal<std::uint32_t>(Text.substr(0, Separator));
                    INK_RETURN_IF(!Parsed, std::nullopt);
                    Components[Index] = *Parsed;
                    if (!Last)
                    {
                        Text.remove_prefix(Separator + 1);
                    }
                }
                return Version(Components[0], Components[1], Components[2]);
            }

            std::string toString() const
            {
                return std::to_string(Major) + "." + std::to_string(Minor) + "." + std::to_string(Patch);
            }

            constexpr auto operator<=>(const Version&) const noexcept = default;

        private:
            std::uint32_t Major;
            std::uint32_t Minor;
            std::uint32_t Patch;
    };
} // namespace ink::core

#endif
