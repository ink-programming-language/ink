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
} // namespace ink::core

#endif
