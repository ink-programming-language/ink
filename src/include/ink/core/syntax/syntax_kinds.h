#ifndef INK_CORE_SYNTAX_SYNTAX_KINDS_H
#define INK_CORE_SYNTAX_SYNTAX_KINDS_H

#include "ink/core/support/enum_codec.h"

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>

namespace ink::core
{
    enum class CodeSlotKind : std::uint8_t
    {
#define INK_CODE_SLOT(Name) Name,
#include "ink/core/syntax/code_slot.def"
#undef INK_CODE_SLOT
    };

    inline constexpr std::string_view CodeSlotKindNames[] = {
#define INK_CODE_SLOT(Name) #Name,
#include "ink/core/syntax/code_slot.def"
#undef INK_CODE_SLOT
    };

    inline constexpr EnumEntry<CodeSlotKind> CodeSlotKindEntries[] = {
#define INK_CODE_SLOT(Name) {CodeSlotKind::Name, #Name},
#include "ink/core/syntax/code_slot.def"
#undef INK_CODE_SLOT
    };

    inline constexpr std::size_t CodeSlotKindCount = std::size(CodeSlotKindNames);

    consteval auto inkEnumSpec(std::type_identity<CodeSlotKind>, DefaultEnumTag) noexcept
    {
        return makeEnumSpec(CodeSlotKindEntries, "unknown");
    }

    constexpr std::string_view codeSlotKindName(CodeSlotKind Kind) noexcept
    {
        return enumName(Kind);
    }

    enum class FuncTypeSpelling : std::uint8_t
    {
        Func,
        FuncPtr,
    };

    enum class BuildMode : std::uint8_t
    {
        Debug = 0,
        Release = 1,
    };

    inline constexpr EnumEntry<BuildMode> BuildModeEntries[] = {
        {BuildMode::Debug, "Debug"},
        {BuildMode::Release, "Release"},
    };

    inline constexpr EnumEntry<BuildMode> BuildModeCliEntries[] = {
        {BuildMode::Debug, "debug"},
        {BuildMode::Release, "release"},
    };

    consteval auto inkEnumSpec(std::type_identity<BuildMode>, DefaultEnumTag) noexcept
    {
        return makeEnumSpec(BuildModeEntries, "Debug");
    }

    consteval auto inkEnumSpec(std::type_identity<BuildMode>, CliEnumTag) noexcept
    {
        return makeEnumSpec(BuildModeCliEntries, "debug");
    }

    // Canonical enum spelling used by the preprocessor grammar (`BuildMode.Debug` / `BuildMode.Release`).
    constexpr std::string_view buildModeName(BuildMode Mode) noexcept
    {
        return enumName(Mode);
    }

    // Lowercase CLI and manifest spelling (`debug` / `release`).
    constexpr std::string_view buildModeCliName(BuildMode Mode) noexcept
    {
        return enumName<CliEnumTag>(Mode);
    }

    constexpr std::optional<BuildMode> parseBuildMode(std::string_view Text) noexcept
    {
        return parseEnum<BuildMode, CliEnumTag>(Text);
    }
} // namespace ink::core

#endif
