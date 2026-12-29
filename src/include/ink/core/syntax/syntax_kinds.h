#ifndef INK_CORE_SYNTAX_SYNTAX_KINDS_H
#define INK_CORE_SYNTAX_SYNTAX_KINDS_H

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

    inline constexpr std::size_t CodeSlotKindCount = std::size(CodeSlotKindNames);

    constexpr std::string_view codeSlotKindName(CodeSlotKind Kind) noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        return Index < CodeSlotKindCount ? CodeSlotKindNames[Index] : "unknown";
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

    // Canonical enum spelling used by the preprocessor grammar (`BuildMode.Debug` / `BuildMode.Release`).
    constexpr std::string_view buildModeName(BuildMode Mode) noexcept
    {
        switch (Mode)
        {
        case BuildMode::Debug:
            return "Debug";
        case BuildMode::Release:
            return "Release";
        }
        return "Debug";
    }

    // Lowercase CLI and manifest spelling (`debug` / `release`).
    constexpr std::string_view buildModeCliName(BuildMode Mode) noexcept
    {
        return Mode == BuildMode::Release ? "release" : "debug";
    }

    constexpr std::optional<BuildMode> parseBuildMode(std::string_view Text) noexcept
    {
        if (Text == "debug")
        {
            return BuildMode::Debug;
        }
        if (Text == "release")
        {
            return BuildMode::Release;
        }
        return std::nullopt;
    }
} // namespace ink::core

#endif
