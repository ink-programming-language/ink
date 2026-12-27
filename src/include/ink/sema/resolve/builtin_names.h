#ifndef INK_SEMA_RESOLVE_BUILTIN_NAMES_H
#define INK_SEMA_RESOLVE_BUILTIN_NAMES_H

#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/types.h"
#include "ink/sema/resolve/operator_protocol.h"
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

    inline constexpr bool isReservedProtocolName(std::string_view Name) noexcept
    {
        constexpr std::string_view Delimiter = "__";
        return Name.size() > 2U * Delimiter.size() && Name.starts_with(Delimiter) && Name.ends_with(Delimiter);
    }

    inline constexpr bool isKnownProtocolName(std::string_view Name) noexcept
    {
        return findProtocolMethod(Name) != ProtocolMethod::Count;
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
