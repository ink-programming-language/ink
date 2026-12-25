#ifndef INK_CORE_SUPPORT_SHA256_H
#define INK_CORE_SUPPORT_SHA256_H

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::core
{
    std::array<std::uint8_t, 32> sha256(std::span<const std::uint8_t> Data) noexcept;
    std::string toLowerHex(std::span<const std::uint8_t> Data);
    std::optional<std::vector<std::uint8_t>> fromLowerHex(std::string_view Text);
} // namespace ink::core

#endif
