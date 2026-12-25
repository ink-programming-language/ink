#ifndef INK_TARGET_NATIVE_PROVIDER_H
#define INK_TARGET_NATIVE_PROVIDER_H

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ink::target
{
    enum class NativeProviderKind : std::uint8_t
    {
        Static = 0,
        Dylib,
    };

    constexpr std::string_view nativeProviderKindName(NativeProviderKind Kind) noexcept
    {
        switch (Kind)
        {
        case NativeProviderKind::Static:
            return "static";
        case NativeProviderKind::Dylib:
            return "dylib";
        }
        return "";
    }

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
