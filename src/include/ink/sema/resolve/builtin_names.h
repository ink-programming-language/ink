#ifndef INK_SEMA_RESOLVE_BUILTIN_NAMES_H
#define INK_SEMA_RESOLVE_BUILTIN_NAMES_H

#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/types.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>

namespace ink::sema
{
    using core::BuiltinModule;
    using core::BuiltinModulePath;
    using core::BuiltinPackage;

    inline std::string builtinStringPath()
    {
        std::string Path(BuiltinModulePath);
        Path.push_back('.');
        Path.append(hir::describeBuiltin(hir::BuiltinType::String).Name);
        return Path;
    }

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
        constexpr std::string_view Delimiter = "__";
        return Name.size() > 2U * Delimiter.size() && Name.starts_with(Delimiter) && Name.ends_with(Delimiter);
    }

    inline constexpr bool isKnownProtocolName(std::string_view Name) noexcept
    {
        return std::ranges::contains(ProtocolNames, Name);
    }

    inline std::optional<BuiltinTypeConstructor> builtinConstructor(std::string_view Name) noexcept
    {
        for (const auto& Entry : BuiltinConstructors)
        {
            INK_RETURN_IF(Entry.Name == Name, Entry.Kind);
        }
        return std::nullopt;
    }
} // namespace ink::sema

#endif
