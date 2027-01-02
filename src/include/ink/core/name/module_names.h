#ifndef INK_CORE_NAME_MODULE_NAMES_H
#define INK_CORE_NAME_MODULE_NAMES_H

#include "ink/core/support/ascii.h"

#include <string_view>

namespace ink::core
{
    inline constexpr std::string_view BuiltinModulePath = "std.builtin";
    inline constexpr auto BuiltinPackage = BuiltinModulePath.substr(0, BuiltinModulePath.find('.'));
    inline constexpr auto BuiltinModule = BuiltinModulePath.substr(BuiltinPackage.size() + 1U);
    inline constexpr std::string_view CoreModulePath = "std.core";
    inline constexpr auto CoreModule = CoreModulePath.substr(BuiltinPackage.size() + 1U);
    inline constexpr std::string_view AtomicModulePath = "std.atomic";
    inline constexpr std::string_view PlatformModulePath = "std.platform";
    inline constexpr std::string_view DebugModulePath = "std.debug";
    inline constexpr std::string_view ConcurrencyModulePath = "std.concurrency";
    inline constexpr std::string_view TaskModulePath = "std.task";
    inline constexpr std::string_view TaskSyncModulePath = "std.task.sync";
    inline constexpr std::string_view IterModulePath = "std.iter";
    inline constexpr std::string_view CollectionsModulePath = "std.collections";

    inline constexpr std::string_view DirectoryModuleFile = "mod.ink";
    inline constexpr auto DirectoryModuleName = DirectoryModuleFile.substr(0, DirectoryModuleFile.find('.'));

    inline constexpr std::string_view DefaultPackageSemVer = "0.1.0";
    inline constexpr std::string_view ManifestFileName = "ink.toml";
    inline constexpr std::string_view LockfileFileName = "ink.lock";
    inline constexpr std::string_view FormatConfigFileName = ".inkfmt.toml";
} // namespace ink::core

#endif
