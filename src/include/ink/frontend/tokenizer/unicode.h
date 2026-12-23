#ifndef INK_FRONTEND_TOKENIZER_UNICODE_H
#define INK_FRONTEND_TOKENIZER_UNICODE_H

#include <optional>
#include <string>
#include <string_view>

namespace ink::frontend::tokenizer::unicode
{
    bool isXidStart(char32_t Value) noexcept;
    bool isXidContinue(char32_t Value) noexcept;
    bool normalizeNfc(std::string_view Source, std::string& Output);
    // ASCII case-insensitive, but spaces and hyphens must match exactly.
    std::optional<char32_t> lookupName(std::string_view Name);
    void appendUtf8(std::string& Output, char32_t Value);
} // namespace ink::frontend::tokenizer::unicode

#endif
