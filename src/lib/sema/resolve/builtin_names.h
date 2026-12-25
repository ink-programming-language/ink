#ifndef INK_LIB_SEMA_RESOLVE_BUILTIN_NAMES_H
#define INK_LIB_SEMA_RESOLVE_BUILTIN_NAMES_H

#include "ink/core/name/name_pool.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_type.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace ink::sema
{
    inline constexpr std::string_view BuiltinModulePath = "std.builtin";
    inline constexpr auto BuiltinPackage = BuiltinModulePath.substr(0, BuiltinModulePath.find('.'));
    inline constexpr auto BuiltinModule = BuiltinModulePath.substr(BuiltinPackage.size() + 1U);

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

    // Accept a short name or the exact builtin module qualifier. Callers still
    // validate suffixes and resolve the leaf in the relevant namespace.
    inline bool isBuiltinQualifier(const frontend::ast::DeclName* Package, const frontend::ast::DeclName* Module) noexcept
    {
        const auto& Names = core::NamePool::instance();
        return Package && Module && Package->isIdentifier() && Module->isIdentifier() && Names.text(Package->identifier()) == BuiltinPackage && Names.text(Module->identifier()) == BuiltinModule;
    }

    inline bool isBuiltinTypePath(std::span<const frontend::ast::TypeSegment> Path) noexcept
    {
        return Path.size() == 1U || (Path.size() == 3U && isBuiltinQualifier(Path[0].name(), Path[1].name()));
    }

    inline core::Name attributeLeafName(const frontend::ast::MetaPath& Path) noexcept
    {
        const auto Segments = Path.Segments;
        const bool Qualified = Segments.size() == 3U && isBuiltinQualifier(&Segments[0], &Segments[1]);
        return (Segments.size() == 1U || Qualified) && Segments.back().isIdentifier() ? Segments.back().identifier() : core::NAME_None;
    }
} // namespace ink::sema

#endif
