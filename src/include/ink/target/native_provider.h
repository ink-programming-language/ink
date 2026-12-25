#ifndef INK_TARGET_NATIVE_PROVIDER_H
#define INK_TARGET_NATIVE_PROVIDER_H

#include <cstdint>
#include <string>
#include <vector>

namespace ink::target
{
    enum class NativeProviderKind : std::uint8_t
    {
        Static = 0,
        Dylib,
    };

    struct NativeProviderSpec
    {
            std::string Target;
            std::string Library;
            NativeProviderKind Kind = NativeProviderKind::Static;
            std::vector<std::string> Symbols;

            bool operator==(const NativeProviderSpec& Other) const = default;
    };
} // namespace ink::target

#endif
