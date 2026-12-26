#include "ink/inkmeta/build_types.h"

#include "ink/core/support/byte_io.h"
#include "ink/core/support/sha256.h"

#include <algorithm>
#include <cstddef>
#include <string_view>
#include <tuple>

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

        bool sameProvider(const NativeProviderBinding* Left, const NativeProviderBinding* Right)
        {
            return *Left == *Right;
        }

        std::vector<const NativeProviderBinding*> canonicalizeProviders(const std::vector<NativeProviderBinding>& Providers)
        {
            std::vector<const NativeProviderBinding*> Sorted;
            Sorted.reserve(Providers.size());
            for (const NativeProviderBinding& Binding : Providers)
            {
                Sorted.push_back(&Binding);
            }
            // The canonical order uses the serialized provider name, independent of the enum value.
            const auto SortKey = [](const NativeProviderBinding* Binding)
            {
                return std::tuple<std::string_view, std::string_view, std::string_view>{Binding->SymbolName, target::nativeProviderKindName(Binding->ProviderKind), Binding->LibraryName};
            };
            std::ranges::sort(Sorted, {}, SortKey);
            const auto Duplicates = std::ranges::unique(Sorted, sameProvider);
            Sorted.erase(Duplicates.begin(), Duplicates.end());
            return Sorted;
        }
    } // namespace

    bool BackendBuildKey::operator==(const BackendBuildKey& Other) const
    {
        if (CompilerVersion != Other.CompilerVersion || LlvmVersion != Other.LlvmVersion || TargetTriple != Other.TargetTriple || Cpu != Other.Cpu || MachineFeatures != Other.MachineFeatures || OptLevel != Other.OptLevel || RelocModel != Other.RelocModel || CodeModel != Other.CodeModel || DebugInfo != Other.DebugInfo || DisableFmaContraction != Other.DisableFmaContraction)
        {
            return false;
        }
        if (NativeProviders == Other.NativeProviders)
        {
            return true;
        }
        return std::ranges::equal(canonicalizeProviders(NativeProviders), canonicalizeProviders(Other.NativeProviders), sameProvider);
    }

    std::array<std::uint8_t, 32> BackendBuildKey::canonicalDigest() const
    {
        std::vector<std::uint8_t> Payload;
        appendLenPrefixed(Payload, "ink-backend-build-key-v3");
        appendLenPrefixed(Payload, CompilerVersion);
        appendLenPrefixed(Payload, LlvmVersion);
        appendLenPrefixed(Payload, TargetTriple);
        appendLenPrefixed(Payload, Cpu);

        appendLength(Payload, MachineFeatures.size());
        for (const std::string& Feat : MachineFeatures)
        {
            appendLenPrefixed(Payload, Feat);
        }

        appendLenPrefixed(Payload, codegen::codeGenOptLevelName(OptLevel));
        appendLenPrefixed(Payload, codegen::relocModelKindName(RelocModel));
        appendLenPrefixed(Payload, codegen::codeModelKindName(CodeModel));
        appendLenPrefixed(Payload, codegen::debugInfoLevelName(DebugInfo));
        Payload.push_back(DisableFmaContraction ? 1U : 0U);

        const auto SortedProviders = canonicalizeProviders(NativeProviders);
        appendLength(Payload, SortedProviders.size());
        for (const NativeProviderBinding* Binding : SortedProviders)
        {
            appendLenPrefixed(Payload, Binding->SymbolName);
            appendLenPrefixed(Payload, target::nativeProviderKindName(Binding->ProviderKind));
            appendLenPrefixed(Payload, Binding->LibraryName);
        }
        return core::sha256(Payload);
    }

    std::string BackendBuildKey::canonicalDigestHex() const
    {
        return core::toLowerHex(canonicalDigest());
    }
} // namespace ink::inkmeta
