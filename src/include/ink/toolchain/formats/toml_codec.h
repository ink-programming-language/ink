#ifndef INK_TOOLCHAIN_FORMATS_TOML_CODEC_H
#define INK_TOOLCHAIN_FORMATS_TOML_CODEC_H

#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ink::toolchain::formats
{
    struct TomlValue;

    using TomlTable = std::map<std::string, TomlValue, std::less<>>;
    using TomlArray = std::vector<TomlValue>;

    struct TomlValue
    {
            enum class Kind : std::uint8_t
            {
                String,
                Integer,
                Bool,
                Array,
                Table,
            };

            std::variant<std::string, std::int64_t, bool, TomlArray, TomlTable> Storage;
            bool IsInlineTable = false;
            bool IsArrayOfTables = false;
            std::size_t Line = 1U;

            Kind kind() const noexcept
            {
                return static_cast<Kind>(Storage.index());
            }

            bool isString() const noexcept
            {
                return std::holds_alternative<std::string>(Storage);
            }

            bool isInteger() const noexcept
            {
                return std::holds_alternative<std::int64_t>(Storage);
            }

            bool isBool() const noexcept
            {
                return std::holds_alternative<bool>(Storage);
            }

            bool isArray() const noexcept
            {
                return std::holds_alternative<TomlArray>(Storage);
            }

            bool isTable() const noexcept
            {
                return std::holds_alternative<TomlTable>(Storage);
            }

            const std::string* asString() const noexcept
            {
                return std::get_if<std::string>(&Storage);
            }

            const std::int64_t* asInteger() const noexcept
            {
                return std::get_if<std::int64_t>(&Storage);
            }

            const bool* asBool() const noexcept
            {
                return std::get_if<bool>(&Storage);
            }

            const TomlArray* asArray() const noexcept
            {
                return std::get_if<TomlArray>(&Storage);
            }

            const TomlTable* asTable() const noexcept
            {
                return std::get_if<TomlTable>(&Storage);
            }

            TomlArray* asArrayMut() noexcept
            {
                return std::get_if<TomlArray>(&Storage);
            }

            TomlTable* asTableMut() noexcept
            {
                return std::get_if<TomlTable>(&Storage);
            }
    };

    struct TomlParseError
    {
            std::size_t Line = 1U;
            std::string Message;
    };

    // Strict UTF-8 (no BOM) TOML parser with zero exceptions.
    std::expected<TomlTable, TomlParseError> parseToml(std::string_view Text);

    // Canonical TOML basic-string encoder (escapes '"' -> '\"', '\' -> '\\', control chars -> '\uXXXX' lowercase hex).
    std::string formatCanonicalTomlString(std::string_view Text);

    // Canonical TOML key encoder (bare key when valid ASCII [A-Za-z0-9_-]+, otherwise canonical basic string).
    std::string formatCanonicalTomlKey(std::string_view Key);

    // Serializes a parsed TomlTable back to canonical UTF-8 TOML text.
    std::string serializeToml(const TomlTable& Root);

    // Returns the first key in Table not listed in Allowed, or std::nullopt if all keys are allowed.
    std::optional<std::string_view> findUnexpectedTomlKey(const TomlTable& Table, std::span<const std::string_view> Allowed) noexcept;

    // Validates strict UTF-8 without BOM.
    std::expected<void, std::string> validateStrictUtf8NoBom(std::string_view Text);
} // namespace ink::toolchain::formats

#endif
