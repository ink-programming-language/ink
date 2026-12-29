#ifndef INK_CODEGEN_CODEGEN_OPTIONS_H
#define INK_CODEGEN_CODEGEN_OPTIONS_H

#include "ink/target/target_context.h"

#include <cstdint>
#include <optional>
#include <string_view>

namespace ink::codegen
{
    enum class DebugInfoLevel : std::uint8_t
    {
#define INK_DEBUG_INFO_LEVEL(Name, Id, Spelling, ...) Name = Id,
#include "ink/codegen/codegen_options.def"
#undef INK_DEBUG_INFO_LEVEL
    };

    enum class CodeGenOptLevel : std::uint8_t
    {
#define INK_CODEGEN_OPT_LEVEL(Name, Id, Spelling, ...) Name = Id,
#include "ink/codegen/codegen_options.def"
#undef INK_CODEGEN_OPT_LEVEL
    };

    enum class RelocModelKind : std::uint8_t
    {
        Default = 0,
#define INK_RELOC_MODEL(Name, Id, Spelling, ...) Name = Id,
#include "ink/codegen/codegen_options.def"
#undef INK_RELOC_MODEL
    };

    enum class CodeModelKind : std::uint8_t
    {
        Default = 0,
#define INK_CODE_MODEL(Name, Id, Spelling, ...) Name = Id,
#include "ink/codegen/codegen_options.def"
#undef INK_CODE_MODEL
    };

    constexpr std::string_view debugInfoLevelName(DebugInfoLevel Value) noexcept
    {
        switch (Value)
        {
#define INK_DEBUG_INFO_LEVEL(Name, Id, Spelling, ...) \
    case DebugInfoLevel::Name:                        \
        return Spelling;
#include "ink/codegen/codegen_options.def"
#undef INK_DEBUG_INFO_LEVEL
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
#undef INK_CODEGEN_OPT_LEVEL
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
#undef INK_RELOC_MODEL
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
#undef INK_CODE_MODEL
        }
        return {};
    }

    constexpr std::optional<CodeGenOptLevel> parseCodeGenOptLevel(std::string_view Text) noexcept
    {
#define INK_CODEGEN_OPT_LEVEL(Name, Id, Spelling, LlvmLevel) \
    if (Text == Spelling)                                    \
        return CodeGenOptLevel::Name;
#include "ink/codegen/codegen_options.def"
#undef INK_CODEGEN_OPT_LEVEL
        return std::nullopt;
    }

    constexpr std::optional<DebugInfoLevel> parseDebugInfoLevel(std::string_view Text) noexcept
    {
        if (Text == "line-tables")
        {
            return DebugInfoLevel::LineTablesOnly;
        }
#define INK_DEBUG_INFO_LEVEL(Name, Id, Spelling, ...) \
    if (Text == Spelling)                             \
        return DebugInfoLevel::Name;
#include "ink/codegen/codegen_options.def"
#undef INK_DEBUG_INFO_LEVEL
        return std::nullopt;
    }

    constexpr std::optional<RelocModelKind> parseRelocModelKind(std::string_view Text) noexcept
    {
        if (Text == "default")
        {
            return RelocModelKind::Default;
        }
#define INK_RELOC_MODEL(Name, Id, Spelling, ...) \
    if (Text == Spelling)                        \
        return RelocModelKind::Name;
#include "ink/codegen/codegen_options.def"
#undef INK_RELOC_MODEL
        return std::nullopt;
    }

    constexpr std::optional<CodeModelKind> parseCodeModelKind(std::string_view Text) noexcept
    {
        if (Text == "default")
        {
            return CodeModelKind::Default;
        }
#define INK_CODE_MODEL(Name, Id, Spelling, ...) \
    if (Text == Spelling)                       \
        return CodeModelKind::Name;
#include "ink/codegen/codegen_options.def"
#undef INK_CODE_MODEL
        return std::nullopt;
    }

    constexpr RelocModelKind resolveDefaultRelocModel(RelocModelKind Requested, const target::TargetContext& Target) noexcept
    {
        if (Requested != RelocModelKind::Default)
        {
            return Requested;
        }
        if (Target.os() == target::TargetOS::Linux || Target.os() == target::TargetOS::MacOS || Target.arch() == target::TargetArch::X86_64 || Target.arch() == target::TargetArch::AArch64 || Target.arch() == target::TargetArch::RiscV64)
        {
            return RelocModelKind::PIC;
        }
        return RelocModelKind::Static;
    }
} // namespace ink::codegen

#endif
