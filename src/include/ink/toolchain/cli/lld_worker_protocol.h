#ifndef INK_TOOLCHAIN_CLI_LLD_WORKER_PROTOCOL_H
#define INK_TOOLCHAIN_CLI_LLD_WORKER_PROTOCOL_H

#include "ink/core/support/byte_io.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::cli
{
    inline constexpr std::size_t LldWorkerHeaderBytes = 9U;

    struct LldWorkerResult
    {
            std::uint32_t ReturnCode = 1U;
            bool CanRunAgain = false;
            std::string Diagnostics;
    };

    inline std::optional<std::vector<std::uint8_t>> encodeLldWorkerResult(const LldWorkerResult& Result)
    {
        if (Result.Diagnostics.size() > 0xFFFFFFFFULL)
        {
            return std::nullopt;
        }
        std::vector<std::uint8_t> Payload;
        Payload.reserve(LldWorkerHeaderBytes + Result.Diagnostics.size());
        if (!core::appendLittleEndian(Payload, Result.ReturnCode, 4U))
        {
            return std::nullopt;
        }
        Payload.push_back(Result.CanRunAgain ? 1U : 0U);
        if (!core::appendLittleEndian(Payload, static_cast<std::uint32_t>(Result.Diagnostics.size()), 4U))
        {
            return std::nullopt;
        }
        Payload.insert(Payload.end(), Result.Diagnostics.begin(), Result.Diagnostics.end());
        return Payload;
    }

    inline std::optional<LldWorkerResult> decodeLldWorkerResult(std::span<const std::uint8_t> Payload)
    {
        if (Payload.size() < LldWorkerHeaderBytes)
        {
            return std::nullopt;
        }
        core::ByteReader Reader(Payload);
        const auto ReturnCode = Reader.readLittleEndian(4U);
        const auto CanRunAgain = Reader.readByte();
        const auto DiagLen = Reader.readLittleEndian(4U);
        if (!ReturnCode || !CanRunAgain || !DiagLen || Payload.size() != LldWorkerHeaderBytes + static_cast<std::size_t>(*DiagLen))
        {
            return std::nullopt;
        }
        LldWorkerResult Out;
        Out.ReturnCode = static_cast<std::uint32_t>(*ReturnCode);
        Out.CanRunAgain = (*CanRunAgain == 1U);
        Out.Diagnostics.assign(reinterpret_cast<const char*>(Payload.data() + LldWorkerHeaderBytes), static_cast<std::size_t>(*DiagLen));
        return Out;
    }
} // namespace ink::toolchain::cli

#endif
