#ifndef INK_CORE_SUPPORT_SHA256_H
#define INK_CORE_SUPPORT_SHA256_H

#include "ink/core/support/hex.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string_view>
#include <system_error>

namespace ink::core
{
    using Sha256Digest = std::array<std::uint8_t, 32>;
    inline constexpr std::size_t Sha256HexLength = Sha256Digest{}.size() * HexDigitsPerByte;

    class Sha256Hasher final
    {
        public:
            Sha256Hasher() noexcept;

            void update(std::span<const std::uint8_t> Data) noexcept;
            void update(std::string_view Text) noexcept;
            Sha256Digest finalize() noexcept;

        private:
            std::array<std::uint32_t, 8> State{};
            std::array<std::uint8_t, 64> Buffer{};
            std::size_t BufferedBytes = 0;
            std::uint64_t TotalBytes = 0;
    };

    Sha256Digest sha256(std::span<const std::uint8_t> Data) noexcept;
    Sha256Digest sha256(std::string_view Text) noexcept;
    std::expected<Sha256Digest, std::error_code> sha256File(const std::filesystem::path& Path);
} // namespace ink::core

#endif
