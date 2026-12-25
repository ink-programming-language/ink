#ifndef INK_CORE_SUPPORT_HASH_H
#define INK_CORE_SUPPORT_HASH_H

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace ink::core
{
    // Process-local hash tables only. Persistent keys have their own byte protocols.
    constexpr std::size_t hashCombine(std::size_t Seed, std::size_t Value) noexcept
    {
        return Seed ^ (Value + static_cast<std::size_t>(0x9e3779b97f4a7c15ULL) + (Seed << 6U) + (Seed >> 2U));
    }

    struct TransparentStringHash
    {
            using is_transparent = void;

            std::size_t operator()(std::string_view Value) const noexcept
            {
                return std::hash<std::string_view>{}(Value);
            }

            std::size_t operator()(const std::string& Value) const noexcept
            {
                return std::hash<std::string_view>{}(Value);
            }

            std::size_t operator()(const char* Value) const noexcept
            {
                return std::hash<std::string_view>{}(Value);
            }
    };
} // namespace ink::core

#endif
