#ifndef INK_LIB_SEMA_RESOLVE_BUILTIN_NAMES_H
#define INK_LIB_SEMA_RESOLVE_BUILTIN_NAMES_H

#include <cstdint>
#include <optional>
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
} // namespace ink::sema

#endif
