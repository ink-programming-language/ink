#ifndef INK_CODEGEN_CODEGEN_OPTIONS_H
#define INK_CODEGEN_CODEGEN_OPTIONS_H

#include <cstdint>
#include <optional>
#include <string_view>

namespace ink::codegen
{
    enum class DebugInfoLevel : std::uint8_t
    {
#define INK_DEBUG_INFO_LEVEL(Name, Id, Spelling, ...) Name = Id,
#include "ink/codegen/codegen_options.def"
    };

    enum class CodeGenOptLevel : std::uint8_t
    {
#define INK_CODEGEN_OPT_LEVEL(Name, Id, Spelling, ...) Name = Id,
#include "ink/codegen/codegen_options.def"
    };

    enum class RelocModelKind : std::uint8_t
    {
        Default = 0,
#define INK_RELOC_MODEL(Name, Id, Spelling, ...) Name = Id,
#include "ink/codegen/codegen_options.def"
    };

    enum class CodeModelKind : std::uint8_t
    {
        Default = 0,
#define INK_CODE_MODEL(Name, Id, Spelling, ...) Name = Id,
#include "ink/codegen/codegen_options.def"
    };

    constexpr std::string_view debugInfoLevelName(DebugInfoLevel Value) noexcept
    {
        switch (Value)
        {
#define INK_DEBUG_INFO_LEVEL(Name, Id, Spelling, ...) \
    case DebugInfoLevel::Name:                        \
        return Spelling;
#include "ink/codegen/codegen_options.def"
        }
        return {};
    }

    constexpr std::string_view codeGenOptLevelName(CodeGenOptLevel Value) noexcept
    {
        switch (Value)
        {
#define INK_CODEGEN_OPT_LEVEL(Name, Id, Spelling, ...) \
    case CodeGenOptLevel::Name:                        \
        return Spelling;
#include "ink/codegen/codegen_options.def"
        }
        return {};
    }

    constexpr std::string_view relocModelKindName(RelocModelKind Value) noexcept
    {
        switch (Value)
        {
        case RelocModelKind::Default:
            return "default";
#define INK_RELOC_MODEL(Name, Id, Spelling, ...) \
    case RelocModelKind::Name:                   \
        return Spelling;
#include "ink/codegen/codegen_options.def"
        }
        return {};
    }

    constexpr std::string_view codeModelKindName(CodeModelKind Value) noexcept
    {
        switch (Value)
        {
        case CodeModelKind::Default:
            return "default";
#define INK_CODE_MODEL(Name, Id, Spelling, ...) \
    case CodeModelKind::Name:                   \
        return Spelling;
#include "ink/codegen/codegen_options.def"
        }
        return {};
    }

    constexpr std::optional<CodeGenOptLevel> parseCodeGenOptLevel(std::string_view Text) noexcept
    {
#define INK_CODEGEN_OPT_LEVEL(Name, Id, Spelling, LlvmLevel) \
    if (Text == Spelling)                                    \
        return CodeGenOptLevel::Name;
#include "ink/codegen/codegen_options.def"
        return std::nullopt;
    }
} // namespace ink::codegen

#endif
