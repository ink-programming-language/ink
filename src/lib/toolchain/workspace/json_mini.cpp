#include "json_mini.h"

#include "ink/core/support/unicode.h"

#include <charconv>
#include <string>

namespace ink::toolchain::workspace::detail
{
    namespace
    {
        int hexVal(char Ch) noexcept
        {
            if (Ch >= '0' && Ch <= '9')
            {
                return Ch - '0';
            }
            if (Ch >= 'a' && Ch <= 'f')
            {
                return 10 + (Ch - 'a');
            }
            if (Ch >= 'A' && Ch <= 'F')
            {
                return 10 + (Ch - 'A');
            }
            return -1;
        }

        class JsonParser final
        {
            public:
                explicit JsonParser(std::string_view Text)
                    : Text(Text)
                {
                }

                std::expected<JsonValue, std::string> parse()
                {
                    skipWs();
                    auto Val = parseValue();
                    if (!Val)
                    {
                        return std::unexpected(std::move(Val.error()));
                    }
                    skipWs();
                    if (Pos != Text.size())
                    {
                        return std::unexpected("unexpected trailing characters in JSON");
                    }
                    return Val;
                }

            private:
                std::string_view Text;
                std::size_t Pos = 0U;

                bool eof() const noexcept
                {
                    return Pos >= Text.size();
                }

                char peek() const noexcept
                {
                    return eof() ? '\0' : Text[Pos];
                }

                void skipWs() noexcept
                {
                    while (!eof() && (Text[Pos] == ' ' || Text[Pos] == '\t' || Text[Pos] == '\r' || Text[Pos] == '\n'))
                    {
                        ++Pos;
                    }
                }

                std::expected<std::string, std::string> parseString()
                {
                    if (peek() != '"')
                    {
                        return std::unexpected("expected '\"' to start JSON string");
                    }
                    ++Pos;
                    std::string Out;
                    while (!eof())
                    {
                        const char Ch = Text[Pos++];
                        if (Ch == '"')
                        {
                            return Out;
                        }
                        if (Ch == '\\')
                        {
                            if (eof())
                            {
                                return std::unexpected("unterminated JSON escape");
                            }
                            const char Esc = Text[Pos++];
                            switch (Esc)
                            {
                            case '"':
                                Out.push_back('"');
                                break;
                            case '\\':
                                Out.push_back('\\');
                                break;
                            case '/':
                                Out.push_back('/');
                                break;
                            case 'b':
                                Out.push_back('\b');
                                break;
                            case 'f':
                                Out.push_back('\f');
                                break;
                            case 'n':
                                Out.push_back('\n');
                                break;
                            case 'r':
                                Out.push_back('\r');
                                break;
                            case 't':
                                Out.push_back('\t');
                                break;
                            case 'u':
                                {
                                    if (Pos + 4U > Text.size())
                                    {
                                        return std::unexpected("truncated JSON \\u escape");
                                    }
                                    char32_t Code = 0U;
                                    for (int I = 0; I < 4; ++I)
                                    {
                                        const int V = hexVal(Text[Pos++]);
                                        if (V < 0)
                                        {
                                            return std::unexpected("invalid hex digit in JSON \\u escape");
                                        }
                                        Code = (Code << 4U) | static_cast<char32_t>(V);
                                    }
                                    if (Code >= 0xD800U && Code <= 0xDBFFU)
                                    {
                                        if (Pos + 6U > Text.size() || Text[Pos] != '\\' || Text[Pos + 1U] != 'u')
                                        {
                                            return std::unexpected("unpaired high surrogate in JSON string");
                                        }
                                        Pos += 2U;
                                        char32_t Low = 0U;
                                        for (int I = 0; I < 4; ++I)
                                        {
                                            const int V = hexVal(Text[Pos++]);
                                            if (V < 0)
                                            {
                                                return std::unexpected("invalid low surrogate hex digit");
                                            }
                                            Low = (Low << 4U) | static_cast<char32_t>(V);
                                        }
                                        if (Low < 0xDC00U || Low > 0xDFFFU)
                                        {
                                            return std::unexpected("invalid low surrogate in JSON string");
                                        }
                                        Code = 0x10000U + (((Code - 0xD800U) << 10U) | (Low - 0xDC00U));
                                    }
                                    if (!core::isUnicodeScalarValue(Code))
                                    {
                                        return std::unexpected("invalid unicode scalar in JSON string");
                                    }
                                    core::appendUtf8(Out, Code);
                                    break;
                                }
                            default:
                                return std::unexpected("invalid escape sequence in JSON string");
                            }
                            continue;
                        }
                        if (static_cast<unsigned char>(Ch) < 0x20U)
                        {
                            return std::unexpected("unescaped control character in JSON string");
                        }
                        Out.push_back(Ch);
                    }
                    return std::unexpected("unterminated JSON string");
                }

                std::expected<JsonValue, std::string> parseValue()
                {
                    skipWs();
                    if (eof())
                    {
                        return std::unexpected("unexpected end of JSON input");
                    }
                    const char Ch = peek();
                    if (Ch == '"')
                    {
                        auto Str = parseString();
                        if (!Str)
                        {
                            return std::unexpected(std::move(Str.error()));
                        }
                        return JsonValue{std::move(*Str)};
                    }
                    if (Ch == '{')
                    {
                        ++Pos;
                        JsonObject Obj;
                        skipWs();
                        if (peek() == '}')
                        {
                            ++Pos;
                            return JsonValue{std::move(Obj)};
                        }
                        while (true)
                        {
                            skipWs();
                            auto Key = parseString();
                            if (!Key)
                            {
                                return std::unexpected(std::move(Key.error()));
                            }
                            skipWs();
                            if (peek() != ':')
                            {
                                return std::unexpected("expected ':' in JSON object");
                            }
                            ++Pos;
                            auto Val = parseValue();
                            if (!Val)
                            {
                                return std::unexpected(std::move(Val.error()));
                            }
                            if (Obj.contains(*Key))
                            {
                                return std::unexpected("duplicate JSON object key '" + *Key + "'");
                            }
                            Obj.emplace(std::move(*Key), std::move(*Val));
                            skipWs();
                            if (peek() == ',')
                            {
                                ++Pos;
                                continue;
                            }
                            if (peek() == '}')
                            {
                                ++Pos;
                                break;
                            }
                            return std::unexpected("expected ',' or '}' in JSON object");
                        }
                        return JsonValue{std::move(Obj)};
                    }
                    if (Ch == '[')
                    {
                        ++Pos;
                        JsonArray Arr;
                        skipWs();
                        if (peek() == ']')
                        {
                            ++Pos;
                            return JsonValue{std::move(Arr)};
                        }
                        while (true)
                        {
                            auto Elem = parseValue();
                            if (!Elem)
                            {
                                return std::unexpected(std::move(Elem.error()));
                            }
                            Arr.push_back(std::move(*Elem));
                            skipWs();
                            if (peek() == ',')
                            {
                                ++Pos;
                                continue;
                            }
                            if (peek() == ']')
                            {
                                ++Pos;
                                break;
                            }
                            return std::unexpected("expected ',' or ']' in JSON array");
                        }
                        return JsonValue{std::move(Arr)};
                    }
                    if (Text.substr(Pos).starts_with("true"))
                    {
                        Pos += 4U;
                        return JsonValue{true};
                    }
                    if (Text.substr(Pos).starts_with("false"))
                    {
                        Pos += 5U;
                        return JsonValue{false};
                    }
                    if (Text.substr(Pos).starts_with("null"))
                    {
                        Pos += 4U;
                        return JsonValue{nullptr};
                    }
                    if (Ch == '-' || (Ch >= '0' && Ch <= '9'))
                    {
                        const std::size_t Start = Pos;
                        if (Ch == '-')
                        {
                            ++Pos;
                        }
                        while (!eof() && Text[Pos] >= '0' && Text[Pos] <= '9')
                        {
                            ++Pos;
                        }
                        std::int64_t Num = 0;
                        const std::string_view Slice = Text.substr(Start, Pos - Start);
                        const auto [EndPtr, Ec] = std::from_chars(Slice.data(), Slice.data() + Slice.size(), Num);
                        if (Ec != std::errc{} || EndPtr != Slice.data() + Slice.size())
                        {
                            return std::unexpected("invalid JSON integer literal");
                        }
                        return JsonValue{Num};
                    }
                    return std::unexpected("unexpected token in JSON");
                }
        };

        void writeIndent(std::string& Out, std::size_t Depth)
        {
            Out.append(Depth * 2U, ' ');
        }

        void serializeValue(const JsonValue& Value, std::string& Out, bool Pretty, std::size_t Depth)
        {
            if (Value.isNull())
            {
                Out.append("null");
            }
            else if (const auto* B = Value.asBool())
            {
                Out.append(*B ? "true" : "false");
            }
            else if (const auto* I = Value.asInt())
            {
                Out.append(std::to_string(*I));
            }
            else if (const auto* S = Value.asString())
            {
                Out.append(escapeJsonString(*S));
            }
            else if (const auto* Arr = Value.asArray())
            {
                if (Arr->empty())
                {
                    Out.append("[]");
                    return;
                }
                Out.push_back('[');
                for (std::size_t Idx = 0U; Idx < Arr->size(); ++Idx)
                {
                    if (Idx > 0U)
                    {
                        Out.push_back(',');
                    }
                    if (Pretty)
                    {
                        Out.push_back('\n');
                        writeIndent(Out, Depth + 1U);
                    }
                    serializeValue((*Arr)[Idx], Out, Pretty, Depth + 1U);
                }
                if (Pretty)
                {
                    Out.push_back('\n');
                    writeIndent(Out, Depth);
                }
                Out.push_back(']');
            }
            else if (const auto* Obj = Value.asObject())
            {
                if (Obj->empty())
                {
                    Out.append("{}");
                    return;
                }
                Out.push_back('{');
                std::size_t Idx = 0U;
                for (const auto& [K, V] : *Obj)
                {
                    if (Idx++ > 0U)
                    {
                        Out.push_back(',');
                    }
                    if (Pretty)
                    {
                        Out.push_back('\n');
                        writeIndent(Out, Depth + 1U);
                    }
                    Out.append(escapeJsonString(K));
                    Out.append(Pretty ? ": " : ":");
                    serializeValue(V, Out, Pretty, Depth + 1U);
                }
                if (Pretty)
                {
                    Out.push_back('\n');
                    writeIndent(Out, Depth);
                }
                Out.push_back('}');
            }
        }
    } // namespace

    std::expected<JsonValue, std::string> parseJson(std::string_view Text)
    {
        JsonParser Parser(Text);
        return Parser.parse();
    }

    std::string escapeJsonString(std::string_view Text)
    {
        static constexpr char Hex[] = "0123456789abcdef";
        std::string Out;
        Out.reserve(Text.size() + 2U);
        Out.push_back('"');
        for (const unsigned char Ch : Text)
        {
            switch (Ch)
            {
            case '"':
                Out.append("\\\"");
                break;
            case '\\':
                Out.append("\\\\");
                break;
            case '\b':
                Out.append("\\b");
                break;
            case '\f':
                Out.append("\\f");
                break;
            case '\n':
                Out.append("\\n");
                break;
            case '\r':
                Out.append("\\r");
                break;
            case '\t':
                Out.append("\\t");
                break;
            default:
                if (Ch < 0x20U)
                {
                    Out.append("\\u00");
                    Out.push_back(Hex[(Ch >> 4U) & 0x0FU]);
                    Out.push_back(Hex[Ch & 0x0FU]);
                }
                else
                {
                    Out.push_back(static_cast<char>(Ch));
                }
                break;
            }
        }
        Out.push_back('"');
        return Out;
    }

    std::string serializeJson(const JsonValue& Value, bool Pretty)
    {
        std::string Out;
        serializeValue(Value, Out, Pretty, 0U);
        return Out;
    }
} // namespace ink::toolchain::workspace::detail
