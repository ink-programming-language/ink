#ifndef INK_SEMA_RESOLVE_BUILTIN_NAMES_H
#define INK_SEMA_RESOLVE_BUILTIN_NAMES_H

#include "ink/core/name/name_pool.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace ink::sema
{
    inline constexpr std::string_view BuiltinModulePath = "std.builtin";
    inline constexpr auto BuiltinPackage = BuiltinModulePath.substr(0, BuiltinModulePath.find('.'));
    inline constexpr auto BuiltinModule = BuiltinModulePath.substr(BuiltinPackage.size() + 1U);

    inline auto builtinModuleSegments()
    {
        auto& Names = core::NamePool::instance();
        return std::array{Names.intern(BuiltinPackage), Names.intern(BuiltinModule)};
    }

    inline constexpr std::string_view ProtocolNames[] = {
        "__construct__",
        "__init__",
        "__deinit__",
        "__copy__",
        "__assign__",
        "__move_assign__",
        "__add__",
        "__sub__",
        "__mul__",
        "__div__",
        "__mod__",
        "__neg__",
        "__pos__",
        "__bitand__",
        "__bitor__",
        "__bitxor__",
        "__bitnot__",
        "__shl__",
        "__shr__",
        "__deref__",
        "__iadd__",
        "__isub__",
        "__imul__",
        "__idiv__",
        "__imod__",
        "__ibitand__",
        "__ibitor__",
        "__ibitxor__",
        "__ishl__",
        "__ishr__",
        "__eq__",
        "__lt__",
        "__le__",
        "__gt__",
        "__ge__",
        "__call__",
        "__getitem__",
        "__setitem__",
        "__cast_from__",
        "__contains__",
        "__iter__",
        "__iter_ref__",
        "__iter_mut__",
        "__next__",
        "__list_builder__",
        "__list_push__",
        "__list_finish__",
        "__map_builder__",
        "__map_insert__",
        "__map_finish__",
    };

    inline constexpr bool isReservedProtocolName(std::string_view Name) noexcept
    {
        return Name.size() >= 5U && Name.starts_with("__") && Name.ends_with("__");
    }

    inline constexpr bool isKnownProtocolName(std::string_view Name) noexcept
    {
        return std::ranges::find(ProtocolNames, Name) != std::end(ProtocolNames);
    }

    enum class BuiltinTypeConstructor : std::uint8_t
    {
        Array,
        Slice,
        MutSlice,
        Tuple,
        Code,
    };

    struct BuiltinConstructorDescriptor
    {
            std::string_view Name;
            BuiltinTypeConstructor Kind;
    };

    inline constexpr BuiltinConstructorDescriptor BuiltinConstructors[] = {
        {"array", BuiltinTypeConstructor::Array},
        {"slice", BuiltinTypeConstructor::Slice},
        {"mut_slice", BuiltinTypeConstructor::MutSlice},
        {"tuple", BuiltinTypeConstructor::Tuple},
        {"Code", BuiltinTypeConstructor::Code},
    };

    inline std::optional<BuiltinTypeConstructor> builtinConstructor(std::string_view Name) noexcept
    {
        for (const auto& Entry : BuiltinConstructors)
        {
            if (Entry.Name == Name)
            {
                return Entry.Kind;
            }
        }
        return std::nullopt;
    }
} // namespace ink::sema

#endif
