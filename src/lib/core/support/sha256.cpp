#include "ink/core/support/sha256.h"

#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <bit>
#include <climits>
#include <cstddef>
#include <fstream>

namespace ink::core
{
    namespace
    {
        constexpr std::size_t BlockBytes = 64U;
        constexpr std::size_t LengthOffset = BlockBytes - sizeof(std::uint64_t);
        constexpr std::size_t BlockWords = BlockBytes / sizeof(std::uint32_t);
        using HashState = std::array<std::uint32_t, Sha256Digest{}.size() / sizeof(std::uint32_t)>;

        constexpr std::array<std::uint32_t, 64> RoundConstants = {
            0x428a2f98U,
            0x71374491U,
            0xb5c0fbcfU,
            0xe9b5dba5U,
            0x3956c25bU,
            0x59f111f1U,
            0x923f82a4U,
            0xab1c5ed5U,
            0xd807aa98U,
            0x12835b01U,
            0x243185beU,
            0x550c7dc3U,
            0x72be5d74U,
            0x80deb1feU,
            0x9bdc06a7U,
            0xc19bf174U,
            0xe49b69c1U,
            0xefbe4786U,
            0x0fc19dc6U,
            0x240ca1ccU,
            0x2de92c6fU,
            0x4a7484aaU,
            0x5cb0a9dcU,
            0x76f988daU,
            0x983e5152U,
            0xa831c66dU,
            0xb00327c8U,
            0xbf597fc7U,
            0xc6e00bf3U,
            0xd5a79147U,
            0x06ca6351U,
            0x14292967U,
            0x27b70a85U,
            0x2e1b2138U,
            0x4d2c6dfcU,
            0x53380d13U,
            0x650a7354U,
            0x766a0abbU,
            0x81c2c92eU,
            0x92722c85U,
            0xa2bfe8a1U,
            0xa81a664bU,
            0xc24b8b70U,
            0xc76c51a3U,
            0xd192e819U,
            0xd6990624U,
            0xf40e3585U,
            0x106aa070U,
            0x19a4c116U,
            0x1e376c08U,
            0x2748774cU,
            0x34b0bcb5U,
            0x391c0cb3U,
            0x4ed8aa4aU,
            0x5b9cca4fU,
            0x682e6ff3U,
            0x748f82eeU,
            0x78a5636fU,
            0x84c87814U,
            0x8cc70208U,
            0x90befffaU,
            0xa4506cebU,
            0xbef9a3f7U,
            0xc67178f2U,
        };

        constexpr std::uint32_t loadBigEndian32(const std::uint8_t* Ptr) noexcept
        {
            return (static_cast<std::uint32_t>(Ptr[0]) << 24U) | (static_cast<std::uint32_t>(Ptr[1]) << 16U) | (static_cast<std::uint32_t>(Ptr[2]) << 8U) | static_cast<std::uint32_t>(Ptr[3]);
        }

        void compressBlock(HashState& State, const std::uint8_t Block[BlockBytes]) noexcept
        {
            std::array<std::uint32_t, RoundConstants.size()> W{};
            for (std::size_t I = 0; I < BlockWords; ++I)
            {
                W[I] = loadBigEndian32(Block + I * sizeof(std::uint32_t));
            }
            for (std::size_t I = BlockWords; I < W.size(); ++I)
            {
                const std::uint32_t S0 = std::rotr(W[I - 15U], 7) ^ std::rotr(W[I - 15U], 18) ^ (W[I - 15U] >> 3U);
                const std::uint32_t S1 = std::rotr(W[I - 2U], 17) ^ std::rotr(W[I - 2U], 19) ^ (W[I - 2U] >> 10U);
                W[I] = W[I - 16U] + S0 + W[I - 7U] + S1;
            }

            std::uint32_t A = State[0];
            std::uint32_t B = State[1];
            std::uint32_t C = State[2];
            std::uint32_t D = State[3];
            std::uint32_t E = State[4];
            std::uint32_t F = State[5];
            std::uint32_t G = State[6];
            std::uint32_t H = State[7];

            for (std::size_t I = 0; I < RoundConstants.size(); ++I)
            {
                const std::uint32_t S1 = std::rotr(E, 6) ^ std::rotr(E, 11) ^ std::rotr(E, 25);
                const std::uint32_t Ch = (E & F) ^ ((~E) & G);
                const std::uint32_t Temp1 = H + S1 + Ch + RoundConstants[I] + W[I];
                const std::uint32_t S0 = std::rotr(A, 2) ^ std::rotr(A, 13) ^ std::rotr(A, 22);
                const std::uint32_t Maj = (A & B) ^ (A & C) ^ (B & C);
                const std::uint32_t Temp2 = S0 + Maj;

                H = G;
                G = F;
                F = E;
                E = D + Temp1;
                D = C;
                C = B;
                B = A;
                A = Temp1 + Temp2;
            }

            State[0] += A;
            State[1] += B;
            State[2] += C;
            State[3] += D;
            State[4] += E;
            State[5] += F;
            State[6] += G;
            State[7] += H;
        }

        std::optional<std::vector<std::uint8_t>> decodeHexBytes(std::string_view Text, bool AllowUpper)
        {
            INK_RETURN_IF((Text.size() % HexDigitsPerByte) != 0U, std::nullopt);
            std::vector<std::uint8_t> Out;
            Out.reserve(Text.size() / HexDigitsPerByte);
            for (std::size_t I = 0U; I < Text.size(); I += HexDigitsPerByte)
            {
                const int Hi = AllowUpper ? hexDigitValue(Text[I]) : lowerHexDigitValue(Text[I]);
                const int Lo = AllowUpper ? hexDigitValue(Text[I + 1U]) : lowerHexDigitValue(Text[I + 1U]);
                INK_RETURN_IF(Hi < 0 || Lo < 0, std::nullopt);
                Out.push_back(static_cast<std::uint8_t>((Hi << HexDigitBits) | Lo));
            }
            return Out;
        }
    } // namespace

    Sha256Hasher::Sha256Hasher() noexcept
        : State({
              0x6a09e667U,
              0xbb67ae85U,
              0x3c6ef372U,
              0xa54ff53aU,
              0x510e527fU,
              0x9b05688cU,
              0x1f83d9abU,
              0x5be0cd19U,
          })
    {
    }

    void Sha256Hasher::update(std::span<const std::uint8_t> Data) noexcept
    {
        TotalBytes += static_cast<std::uint64_t>(Data.size());
        std::size_t Offset = 0;
        if (BufferedBytes != 0U)
        {
            const std::size_t Copy = std::min(BlockBytes - BufferedBytes, Data.size());
            for (std::size_t I = 0; I < Copy; ++I)
            {
                Buffer[BufferedBytes + I] = Data[I];
            }
            BufferedBytes += Copy;
            Offset += Copy;
            if (BufferedBytes == BlockBytes)
            {
                compressBlock(State, Buffer.data());
                BufferedBytes = 0;
            }
        }
        while (Data.size() - Offset >= BlockBytes)
        {
            compressBlock(State, Data.data() + Offset);
            Offset += BlockBytes;
        }
        while (Offset < Data.size())
        {
            Buffer[BufferedBytes++] = Data[Offset++];
        }
    }

    void Sha256Hasher::update(std::string_view Text) noexcept
    {
        update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
    }

    Sha256Digest Sha256Hasher::finalize() noexcept
    {
        std::array<std::uint8_t, BlockBytes> Tail{};
        for (std::size_t I = 0; I < BufferedBytes; ++I)
        {
            Tail[I] = Buffer[I];
        }
        Tail[BufferedBytes] = 0x80U;
        if (BufferedBytes >= LengthOffset)
        {
            compressBlock(State, Tail.data());
            Tail.fill(0U);
        }
        const std::uint64_t BitLength = TotalBytes * CHAR_BIT;
        for (std::size_t I = 0; I < sizeof(BitLength); ++I)
        {
            Tail[LengthOffset + I] = static_cast<std::uint8_t>(BitLength >> ((sizeof(BitLength) - 1U - I) * CHAR_BIT));
        }
        compressBlock(State, Tail.data());

        Sha256Digest Out{};
        for (std::size_t I = 0; I < State.size(); ++I)
        {
            Out[I * 4U + 0U] = static_cast<std::uint8_t>((State[I] >> 24U) & 0xFFU);
            Out[I * 4U + 1U] = static_cast<std::uint8_t>((State[I] >> 16U) & 0xFFU);
            Out[I * 4U + 2U] = static_cast<std::uint8_t>((State[I] >> 8U) & 0xFFU);
            Out[I * 4U + 3U] = static_cast<std::uint8_t>(State[I] & 0xFFU);
        }
        return Out;
    }

    Sha256Digest sha256(std::span<const std::uint8_t> Data) noexcept
    {
        Sha256Hasher Hasher;
        Hasher.update(Data);
        return Hasher.finalize();
    }

    Sha256Digest sha256(std::string_view Text) noexcept
    {
        Sha256Hasher Hasher;
        Hasher.update(Text);
        return Hasher.finalize();
    }

    std::expected<Sha256Digest, std::error_code> sha256File(const std::filesystem::path& Path)
    {
        std::ifstream In(Path, std::ios::binary);
        if (!In.is_open())
        {
            return std::unexpected(std::make_error_code(std::errc::no_such_file_or_directory));
        }
        Sha256Hasher Hasher;
        std::array<char, 8192> Chunk{};
        while (In)
        {
            In.read(Chunk.data(), static_cast<std::streamsize>(Chunk.size()));
            const auto Count = static_cast<std::size_t>(In.gcount());
            if (Count > 0U)
            {
                Hasher.update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Chunk.data()), Count));
            }
        }
        if (In.bad())
        {
            return std::unexpected(std::make_error_code(std::errc::io_error));
        }
        return Hasher.finalize();
    }

    std::string toLowerHex(std::span<const std::uint8_t> Data)
    {
        std::string Out;
        Out.reserve(Data.size() * HexDigitsPerByte);
        for (const std::uint8_t Byte : Data)
        {
            appendLowerHexByte(Out, Byte);
        }
        return Out;
    }

    std::optional<std::vector<std::uint8_t>> fromLowerHex(std::string_view Text)
    {
        return decodeHexBytes(Text, false);
    }

    std::optional<std::vector<std::uint8_t>> fromHex(std::string_view Text)
    {
        return decodeHexBytes(Text, true);
    }
} // namespace ink::core
