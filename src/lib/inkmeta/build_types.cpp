#include "ink/inkmeta/build_types.h"

#include "ink/core/support/byte_io.h"
#include "ink/core/support/macro_utils.h"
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
        std::vector<std::string_view> canonicalizeMachineFeatures(const std::vector<std::string>& Features)
        {
            std::vector<std::string_view> Sorted;
            Sorted.reserve(Features.size());
            for (const std::string& Feat : Features)
            {
                Sorted.push_back(Feat);
            }
            std::ranges::sort(Sorted);
            const auto Duplicates = std::ranges::unique(Sorted);
            Sorted.erase(Duplicates.begin(), Duplicates.end());
            return Sorted;
        }
    } // namespace

    bool BackendBuildKey::operator==(const BackendBuildKey& Other) const
    {
        INK_RETURN_IF(CompilerVersion != Other.CompilerVersion || LlvmVersion != Other.LlvmVersion || TargetTriple != Other.TargetTriple || Cpu != Other.Cpu || OptLevel != Other.OptLevel || RelocModel != Other.RelocModel || CodeModel != Other.CodeModel || DebugInfo != Other.DebugInfo || DisableFmaContraction != Other.DisableFmaContraction, false);
        if (MachineFeatures != Other.MachineFeatures)
        {
            INK_RETURN_IF(canonicalizeMachineFeatures(MachineFeatures) != canonicalizeMachineFeatures(Other.MachineFeatures), false);
        }
        INK_RETURN_IF(NativeProviders == Other.NativeProviders, true);
        return std::ranges::equal(canonicalizeProviders(NativeProviders), canonicalizeProviders(Other.NativeProviders), sameProvider);
    }

    core::Sha256Digest BackendBuildKey::canonicalDigest() const
    {
        std::vector<std::uint8_t> Payload;
        appendLenPrefixed(Payload, "ink-backend-build-key-v3");
        appendLenPrefixed(Payload, CompilerVersion);
        appendLenPrefixed(Payload, LlvmVersion);
        appendLenPrefixed(Payload, TargetTriple);
        appendLenPrefixed(Payload, Cpu);

        const auto SortedFeatures = canonicalizeMachineFeatures(MachineFeatures);
        appendLength(Payload, SortedFeatures.size());
        for (const std::string_view Feat : SortedFeatures)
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
