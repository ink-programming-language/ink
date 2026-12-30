#ifndef INK_CORE_SUPPORT_HASH_H
#define INK_CORE_SUPPORT_HASH_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

namespace ink::core
{
    inline constexpr std::uint64_t Fnv1a64OffsetBasis = 14695981039346656037ULL;
    inline constexpr std::uint64_t Fnv1a64Prime = 1099511628211ULL;

    constexpr std::uint64_t computeFnv1a64(std::span<const std::uint8_t> Bytes) noexcept
    {
        std::uint64_t Hash = Fnv1a64OffsetBasis;
        for (const std::uint8_t Byte : Bytes)
        {
            Hash ^= static_cast<std::uint64_t>(Byte);
            Hash *= Fnv1a64Prime;
        }
        return Hash;
    }

    constexpr std::uint64_t computeFnv1a64(std::string_view Text) noexcept
    {
        std::uint64_t Hash = Fnv1a64OffsetBasis;
        for (const char Ch : Text)
        {
            Hash ^= static_cast<std::uint64_t>(static_cast<unsigned char>(Ch));
            Hash *= Fnv1a64Prime;
        }
        return Hash;
    }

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
