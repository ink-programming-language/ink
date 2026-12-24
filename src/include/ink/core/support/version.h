#ifndef INK_CORE_SUPPORT_VERSION_H
#define INK_CORE_SUPPORT_VERSION_H

#include "ink/core/numeric/numeric_literal.h"

#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>

namespace ink::core
{
    // Numeric version components displayed as Major.Minor.Patch.
    class Version final
    {
        private:
            template <typename SelfType>
            using ComponentReturnType = std::conditional_t<std::is_lvalue_reference_v<SelfType>, std::conditional_t<std::is_const_v<std::remove_reference_t<SelfType>>, const std::uint32_t&, std::uint32_t&>, std::uint32_t>;

        public:
            constexpr explicit Version(std::uint32_t Major = 0, std::uint32_t Minor = 0, std::uint32_t Patch = 0) noexcept
                : Major(Major),
                  Minor(Minor),
                  Patch(Patch)
            {
            }

            template <typename SelfType>
            constexpr ComponentReturnType<SelfType> getMajor(this SelfType&& Self) noexcept
            {
                return Self.Major;
            }

            template <typename SelfType>
            constexpr ComponentReturnType<SelfType> getMinor(this SelfType&& Self) noexcept
            {
                return Self.Minor;
            }

            template <typename SelfType>
            constexpr ComponentReturnType<SelfType> getPatch(this SelfType&& Self) noexcept
            {
                return Self.Patch;
            }

            // Each component is an unsigned decimal uint32_t; all three components must be present.
            static constexpr std::optional<Version> parse(std::string_view Text) noexcept
            {
                std::uint32_t Components[3] = {};
                for (std::uint32_t Index = 0; Index < 3; ++Index)
                {
                    const auto Separator = Text.find('.');
                    if ((Index < 2 && Separator == std::string_view::npos) || (Index == 2 && Separator != std::string_view::npos))
                    {
                        return std::nullopt;
                    }
                    const auto Component = Index < 2 ? Text.substr(0, Separator) : Text;
                    const auto Parsed = parseUnsignedDecimal<std::uint32_t>(Component);
                    if (!Parsed)
                    {
                        return std::nullopt;
                    }
                    Components[Index] = *Parsed;
                    if (Index < 2)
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
