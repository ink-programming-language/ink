#ifndef INK_TOOLCHAIN_FORMATS_JSON_MINI_H
#define INK_TOOLCHAIN_FORMATS_JSON_MINI_H

#include <cstdint>
#include <expected>
#include <map>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace ink::toolchain::formats
{
    struct JsonValue;

    using JsonObject = std::map<std::string, JsonValue, std::less<>>;
    using JsonArray = std::vector<JsonValue>;

    struct JsonValue
    {
            std::variant<std::nullptr_t, bool, std::int64_t, double, std::string, JsonArray, JsonObject> Storage = nullptr;

            bool isNull() const noexcept
            {
                return std::holds_alternative<std::nullptr_t>(Storage);
            }

            bool isBool() const noexcept
            {
                return std::holds_alternative<bool>(Storage);
            }

            bool isInt() const noexcept
            {
                return std::holds_alternative<std::int64_t>(Storage);
            }

            bool isDouble() const noexcept
            {
                return std::holds_alternative<double>(Storage);
            }

            bool isString() const noexcept
            {
                return std::holds_alternative<std::string>(Storage);
            }

            bool isArray() const noexcept
            {
                return std::holds_alternative<JsonArray>(Storage);
            }

            bool isObject() const noexcept
            {
                return std::holds_alternative<JsonObject>(Storage);
            }

            const bool* asBool() const noexcept
            {
                return std::get_if<bool>(&Storage);
            }

            const std::int64_t* asInt() const noexcept
            {
                return std::get_if<std::int64_t>(&Storage);
            }

            const double* asDouble() const noexcept
            {
                return std::get_if<double>(&Storage);
            }

            const std::string* asString() const noexcept
            {
                return std::get_if<std::string>(&Storage);
            }

            const JsonArray* asArray() const noexcept
            {
                return std::get_if<JsonArray>(&Storage);
            }

            const JsonObject* asObject() const noexcept
            {
                return std::get_if<JsonObject>(&Storage);
            }
    };

    inline const JsonValue* findKey(const JsonObject& Obj, std::string_view Key) noexcept
    {
        const auto It = Obj.find(Key);
        return It == Obj.end() ? nullptr : &It->second;
    }

    inline const std::string* findString(const JsonObject& Obj, std::string_view Key) noexcept
    {
        const JsonValue* Value = findKey(Obj, Key);
        return Value != nullptr ? Value->asString() : nullptr;
    }

    inline std::string getStringOr(const JsonObject& Obj, std::string_view Key, std::string_view Default = {})
    {
        const std::string* Value = findString(Obj, Key);
        return Value != nullptr ? *Value : std::string(Default);
    }

    std::expected<JsonValue, std::string> parseJson(std::string_view Text);
    std::string serializeJson(const JsonValue& Value, bool Pretty = false);
} // namespace ink::toolchain::formats

#endif
