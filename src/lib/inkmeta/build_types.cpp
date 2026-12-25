#include "ink/inkmeta/build_types.h"

#include "ink/core/support/byte_io.h"

#include <llvm/ADT/StringExtras.h>
#include <llvm/Support/SHA256.h>

#include <cstddef>
#include <string_view>

namespace ink::inkmeta
{
    namespace
    {
        void appendLength(std::vector<std::uint8_t>& Out, std::uint64_t Length)
        {
            const auto Bytes = core::littleEndianBytes(Length);
            Out.insert(Out.end(), Bytes.begin(), Bytes.end());
        }

        void appendLenPrefixed(std::vector<std::uint8_t>& Out, std::string_view Text)
        {
            appendLength(Out, Text.size());
            Out.insert(Out.end(), Text.begin(), Text.end());
        }
    } // namespace

    std::array<std::uint8_t, 32> BackendBuildKey::canonicalDigest() const
    {
        std::vector<std::uint8_t> Payload;
        appendLenPrefixed(Payload, "ink-backend-build-key-v2");
        appendLenPrefixed(Payload, CompilerVersion);
        appendLenPrefixed(Payload, LlvmVersion);
        appendLenPrefixed(Payload, TargetTriple);
        appendLenPrefixed(Payload, Cpu);

        appendLength(Payload, MachineFeatures.size());
        for (const std::string& Feat : MachineFeatures)
        {
            appendLenPrefixed(Payload, Feat);
        }

        Payload.push_back(static_cast<std::uint8_t>(OptLevel));
        Payload.push_back(static_cast<std::uint8_t>(RelocModel));
        Payload.push_back(static_cast<std::uint8_t>(CodeModel));
        Payload.push_back(static_cast<std::uint8_t>(DebugInfo));
        Payload.push_back(DisableFmaContraction ? 1U : 0U);
        appendLength(Payload, NativeProviders.size());
        for (const NativeProviderBinding& Binding : NativeProviders)
        {
            appendLenPrefixed(Payload, Binding.SymbolName);
            Payload.push_back(static_cast<std::uint8_t>(Binding.ProviderKind));
            appendLenPrefixed(Payload, Binding.LibraryName);
        }
        return llvm::SHA256::hash(Payload);
    }

    std::string BackendBuildKey::canonicalDigestHex() const
    {
        return llvm::toHex(canonicalDigest(), true);
    }
} // namespace ink::inkmeta
