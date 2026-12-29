#ifndef INK_CORE_SUPPORT_BYTE_IO_H
#define INK_CORE_SUPPORT_BYTE_IO_H

#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"

#include <array>
#include <climits>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::core
{
    namespace detail
    {
        inline constexpr unsigned LebPayloadBits = 7U;
        inline constexpr std::uint8_t LebContinuation = 1U << LebPayloadBits;
        inline constexpr std::uint8_t LebPayloadMask = LebContinuation - 1U;
    } // namespace detail

    template <std::unsigned_integral T>
    constexpr std::array<std::uint8_t, sizeof(T)> littleEndianBytes(T Value) noexcept
    {
        std::array<std::uint8_t, sizeof(T)> Bytes{};
        for (std::size_t I = 0; I < Bytes.size(); ++I)
        {
            Bytes[I] = static_cast<std::uint8_t>(Value >> (I * CHAR_BIT));
        }
        return Bytes;
    }

    template <std::unsigned_integral T>
    void appendLittleEndian(std::string& Out, T Value)
    {
        const auto Bytes = littleEndianBytes(Value);
        Out.append(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
    }

    [[nodiscard]] inline bool appendLittleEndian(std::vector<std::uint8_t>& Out, std::uint64_t Value, std::size_t ByteCount)
    {
        const auto Bytes = littleEndianBytes(Value);
        INK_RETURN_IF(ByteCount == 0U || ByteCount > Bytes.size(), false);
        INK_RETURN_IF(ByteCount < Bytes.size() && (Value >> (ByteCount * CHAR_BIT)) != 0U, false);
        Out.insert(Out.end(), Bytes.begin(), Bytes.begin() + ByteCount);
        return true;
    }

    inline void appendLeb128(std::vector<std::uint8_t>& Out, std::uint64_t Value)
    {
        do
        {
            std::uint8_t Byte = static_cast<std::uint8_t>(Value & detail::LebPayloadMask);
            Value >>= detail::LebPayloadBits;
            if (Value != 0U)
            {
                Byte |= detail::LebContinuation;
            }
            Out.push_back(Byte);
        } while (Value != 0U);
    }

    inline void appendFramed(std::vector<std::uint8_t>& Out, std::span<const std::uint8_t> Data)
    {
        appendLeb128(Out, Data.size());
        Out.insert(Out.end(), Data.begin(), Data.end());
    }

    inline void appendFramedString(std::vector<std::uint8_t>& Out, std::string_view Text)
    {
        appendLeb128(Out, Text.size());
        Out.insert(Out.end(), Text.begin(), Text.end());
    }

    class ByteReader final
    {
        public:
            explicit ByteReader(std::span<const std::uint8_t> Data) noexcept
                : Data(Data)
            {
            }

            bool atEnd() const noexcept
            {
                return Offset >= Data.size();
            }

            std::size_t offset() const noexcept
            {
                return Offset;
            }

            std::optional<std::uint8_t> readByte() noexcept
            {
                INK_RETURN_IF(Offset >= Data.size(), std::nullopt);
                return Data[Offset++];
            }

            std::optional<std::uint64_t> readLeb128() noexcept
            {
                std::uint64_t Value = 0;
                for (unsigned Shift = 0; Shift < std::numeric_limits<std::uint64_t>::digits; Shift += detail::LebPayloadBits)
                {
                    INK_TRY_OPTIONAL_ASSIGN(const auto Byte, readByte());
                    // The final byte must fit the remaining bits and may not be redundant.
                    INK_RETURN_IF(Byte > (UINT64_MAX >> Shift) || (Shift != 0U && Byte == 0U), std::nullopt);
                    Value |= static_cast<std::uint64_t>(Byte & detail::LebPayloadMask) << Shift;
                    INK_RETURN_IF((Byte & detail::LebContinuation) == 0U, Value);
                }
                return std::nullopt;
            }

            std::optional<std::uint32_t> readLeb32() noexcept
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto Value, readLeb128());
                INK_RETURN_IF(Value > UINT32_MAX, std::nullopt);
                return static_cast<std::uint32_t>(Value);
            }

            std::optional<std::span<const std::uint8_t>> readFramedBytes() noexcept
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto Len, readLeb128());
                INK_RETURN_IF(Len > Data.size() - Offset, std::nullopt);
                const auto Slice = Data.subspan(Offset, static_cast<std::size_t>(Len));
                Offset += Slice.size();
                return Slice;
            }

            std::optional<std::string> readFramedString()
            {
                INK_TRY_OPTIONAL_ASSIGN(const auto Bytes, readFramedBytes());
                return std::string(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
            }

            std::optional<std::uint64_t> readLittleEndian(std::size_t ByteCount) noexcept
            {
                INK_RETURN_IF(ByteCount == 0U || ByteCount > sizeof(std::uint64_t) || ByteCount > Data.size() - Offset, std::nullopt);
                std::uint64_t Value = 0;
                for (std::size_t I = 0; I < ByteCount; ++I)
                {
                    Value |= static_cast<std::uint64_t>(Data[Offset + I]) << (I * CHAR_BIT);
                }
                Offset += ByteCount;
                return Value;
            }

        private:
            std::span<const std::uint8_t> Data;
            std::size_t Offset = 0;
    };
} // namespace ink::core

#endif
