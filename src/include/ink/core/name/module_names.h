#ifndef INK_CORE_NAME_MODULE_NAMES_H
#define INK_CORE_NAME_MODULE_NAMES_H

#include <string_view>

namespace ink::core
{
    inline constexpr std::string_view BuiltinModulePath = "std.builtin";
    inline constexpr auto BuiltinPackage = BuiltinModulePath.substr(0, BuiltinModulePath.find('.'));
    inline constexpr auto BuiltinModule = BuiltinModulePath.substr(BuiltinPackage.size() + 1U);
    inline constexpr std::string_view CoreModulePath = "std.core";
    inline constexpr auto CoreModule = CoreModulePath.substr(BuiltinPackage.size() + 1U);
    inline constexpr std::string_view ConcurrencyModulePath = "std.concurrency";

    inline constexpr std::string_view DirectoryModuleFile = "mod.ink";
    inline constexpr auto DirectoryModuleName = DirectoryModuleFile.substr(0, DirectoryModuleFile.find('.'));

    inline bool asciiCaseInsensitiveEquals(std::string_view Left, std::string_view Right) noexcept
    {
        if (Left.size() != Right.size())
        {
            return false;
        }
        for (std::size_t I = 0; I < Left.size(); ++I)
        {
            const unsigned char A = static_cast<unsigned char>(Left[I]);
            const unsigned char B = static_cast<unsigned char>(Right[I]);
            const unsigned char LowA = (A >= 'A' && A <= 'Z') ? static_cast<unsigned char>(A - 'A' + 'a') : A;
            const unsigned char LowB = (B >= 'A' && B <= 'Z') ? static_cast<unsigned char>(B - 'A' + 'a') : B;
            if (LowA != LowB)
            {
                return false;
            }
        }
        return true;
    }

} // namespace ink::core

#endif
