#ifndef INK_CORE_SUPPORT_BYTE_IO_H
#define INK_CORE_SUPPORT_BYTE_IO_H

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::core
{
    template <std::unsigned_integral T>
    constexpr std::array<std::uint8_t, sizeof(T)> littleEndianBytes(T Value) noexcept
    {
        std::array<std::uint8_t, sizeof(T)> Bytes{};
        for (std::size_t I = 0; I < Bytes.size(); ++I)
        {
            Bytes[I] = static_cast<std::uint8_t>(Value >> (I * 8U));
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
        if (ByteCount == 0U || ByteCount > Bytes.size())
        {
            return false;
        }
        if (ByteCount < Bytes.size() && (Value >> (ByteCount * 8U)) != 0U)
        {
            return false;
        }
        Out.insert(Out.end(), Bytes.begin(), Bytes.begin() + ByteCount);
        return true;
    }

    inline void appendLeb128(std::vector<std::uint8_t>& Out, std::uint64_t Value)
    {
        do
        {
            std::uint8_t Byte = static_cast<std::uint8_t>(Value & 0x7FU);
            Value >>= 7U;
            if (Value != 0U)
            {
                Byte |= 0x80U;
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

            std::optional<std::uint8_t> readByte() noexcept
            {
                if (Offset >= Data.size())
                {
                    return std::nullopt;
                }
                return Data[Offset++];
            }

            std::optional<std::uint64_t> readLeb128() noexcept
            {
                std::uint64_t Value = 0;
                unsigned Shift = 0;
                for (int I = 0; I < 10; ++I)
                {
                    const auto Byte = readByte();
                    if (!Byte.has_value())
                    {
                        return std::nullopt;
                    }
                    // A tenth byte carries only bit 63. Reject non-minimal encodings as well.
                    if ((Shift == 63U && *Byte > 1U) || (Shift != 0U && *Byte == 0U))
                    {
                        return std::nullopt;
                    }
                    Value |= static_cast<std::uint64_t>(*Byte & 0x7FU) << Shift;
                    if ((*Byte & 0x80U) == 0U)
                    {
                        return Value;
                    }
                    Shift += 7U;
                }
                return std::nullopt;
            }

            std::optional<std::uint32_t> readLeb32() noexcept
            {
                const auto Value = readLeb128();
                if (!Value || *Value > UINT32_MAX)
                {
                    return std::nullopt;
                }
                return static_cast<std::uint32_t>(*Value);
            }

            std::optional<std::span<const std::uint8_t>> readFramedBytes() noexcept
            {
                const auto Len = readLeb128();
                if (!Len.has_value() || *Len > Data.size() - Offset)
                {
                    return std::nullopt;
                }
                const std::span<const std::uint8_t> Slice = Data.subspan(Offset, static_cast<std::size_t>(*Len));
                Offset += static_cast<std::size_t>(*Len);
                return Slice;
            }

            std::optional<std::string> readFramedString()
            {
                const auto Bytes = readFramedBytes();
                if (!Bytes.has_value())
                {
                    return std::nullopt;
                }
                return std::string(reinterpret_cast<const char*>(Bytes->data()), Bytes->size());
            }

            std::optional<std::uint64_t> readLittleEndian(std::size_t ByteCount) noexcept
            {
                if (ByteCount == 0U || ByteCount > 8U || ByteCount > Data.size() - Offset)
                {
                    return std::nullopt;
                }
                std::uint64_t Value = 0;
                for (std::size_t I = 0; I < ByteCount; ++I)
                {
                    Value |= static_cast<std::uint64_t>(Data[Offset + I]) << (I * 8U);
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
