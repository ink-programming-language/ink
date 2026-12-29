#include "ink/toolchain/formats/toml_codec.h"

#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"

#include <algorithm>
#include <charconv>
#include <span>
#include <unordered_set>

namespace ink::toolchain::formats
{
    namespace
    {
        constexpr std::size_t MaxTomlNestingDepth = 128U;

        bool isBareKeyChar(unsigned char Ch) noexcept
        {
            return (Ch >= 'A' && Ch <= 'Z') || (Ch >= 'a' && Ch <= 'z') || (Ch >= '0' && Ch <= '9') || Ch == '_' || Ch == '-';
        }

        bool isValidBareKey(std::string_view Key) noexcept
        {
            if (Key.empty())
            {
                return false;
            }
            for (const char Ch : Key)
            {
                if (!isBareKeyChar(static_cast<unsigned char>(Ch)))
                {
                    return false;
                }
            }
            return true;
        }

        void serializeTomlValueInline(const TomlValue& Value, std::string& Out);

        void serializeTomlInlineTable(const TomlTable& Table, std::string& Out)
        {
            Out.push_back('{');
            bool First = true;
            for (const auto& [Key, Val] : Table)
            {
                if (!First)
                {
                    Out.append(", ");
                }
                else
                {
                    Out.push_back(' ');
                    First = false;
                }
                Out.append(formatCanonicalTomlKey(Key));
                Out.append(" = ");
                serializeTomlValueInline(Val, Out);
            }
            if (!First)
            {
                Out.push_back(' ');
            }
            Out.push_back('}');
        }

        void serializeTomlValueInline(const TomlValue& Value, std::string& Out)
        {
            switch (Value.kind())
            {
            case TomlValue::Kind::String:
                Out.append(formatCanonicalTomlString(*Value.asString()));
                break;
            case TomlValue::Kind::Integer:
                Out.append(std::to_string(*Value.asInteger()));
                break;
            case TomlValue::Kind::Bool:
                Out.append(*Value.asBool() ? "true" : "false");
                break;
            case TomlValue::Kind::Array:
                {
                    Out.push_back('[');
                    const auto& Arr = *Value.asArray();
                    for (std::size_t I = 0U; I < Arr.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            Out.append(", ");
                        }
                        serializeTomlValueInline(Arr[I], Out);
                    }
                    Out.push_back(']');
                    break;
                }
            case TomlValue::Kind::Table:
                serializeTomlInlineTable(*Value.asTable(), Out);
                break;
            }
        }

        void appendTablePath(std::span<const std::string> Path, std::string& Out)
        {
            for (std::size_t I = 0U; I < Path.size(); ++I)
            {
                if (I > 0U)
                {
                    Out.push_back('.');
                }
                Out.append(formatCanonicalTomlKey(Path[I]));
            }
        }

        void serializeTomlTableSection(const TomlTable& Table, std::vector<std::string>& Path, std::string& Out)
        {
            if (!Path.empty())
            {
                bool HasDirectEntries = false;
                for (const auto& [Key, Val] : Table)
                {
                    static_cast<void>(Key);
                    if ((!Val.isTable() || Val.IsInlineTable) && !(Val.isArray() && Val.IsArrayOfTables))
                    {
                        HasDirectEntries = true;
                        break;
                    }
                }
                if (HasDirectEntries || Table.empty())
                {
                    if (!Out.empty())
                    {
                        Out.push_back('\n');
                    }
                    Out.push_back('[');
                    appendTablePath(Path, Out);
                    Out.append("]\n");
                }
            }
            for (const auto& [Key, Val] : Table)
            {
                if ((Val.isTable() && !Val.IsInlineTable) || (Val.isArray() && Val.IsArrayOfTables))
                {
                    continue;
                }
                Out.append(formatCanonicalTomlKey(Key));
                Out.append(" = ");
                serializeTomlValueInline(Val, Out);
                Out.push_back('\n');
            }
            for (const auto& [Key, Val] : Table)
            {
                if (Val.isTable() && !Val.IsInlineTable)
                {
                    Path.push_back(Key);
                    serializeTomlTableSection(*Val.asTable(), Path, Out);
                    Path.pop_back();
                }
                else if (Val.isArray() && Val.IsArrayOfTables)
                {
                    Path.push_back(Key);
                    for (const auto& Elem : *Val.asArray())
                    {
                        if (!Elem.isTable())
                        {
                            continue;
                        }
                        if (!Out.empty())
                        {
                            Out.push_back('\n');
                        }
                        Out.append("[[");
                        appendTablePath(Path, Out);
                        Out.append("]]\n");
                        for (const auto& [SubKey, SubVal] : *Elem.asTable())
                        {
                            if ((SubVal.isTable() && !SubVal.IsInlineTable) || (SubVal.isArray() && SubVal.IsArrayOfTables))
                            {
                                continue;
                            }
                            Out.append(formatCanonicalTomlKey(SubKey));
                            Out.append(" = ");
                            serializeTomlValueInline(SubVal, Out);
                            Out.push_back('\n');
                        }
                        for (const auto& [SubKey, SubVal] : *Elem.asTable())
                        {
                            if (SubVal.isTable() && !SubVal.IsInlineTable)
                            {
                                Path.push_back(SubKey);
                                serializeTomlTableSection(*SubVal.asTable(), Path, Out);
                                Path.pop_back();
                            }
                        }
                    }
                    Path.pop_back();
                }
            }
        }

        bool isTomlControlChar(char32_t Cp) noexcept
        {
            return (Cp <= 0x08U) || (Cp >= 0x0AU && Cp <= 0x1FU) || Cp == 0x7FU;
        }

        class TomlParser final
        {
            public:
                explicit TomlParser(std::string_view Input)
                    : Input(Input)
                {
                }

                std::expected<TomlTable, TomlParseError> parseDocument()
                {
                    if (auto Utf8 = validateStrictUtf8NoBom(Input); !Utf8)
                    {
                        return fail(std::move(Utf8.error()));
                    }
                    TomlTable Root;
                    TomlTable* CurrentTable = &Root;
                    std::unordered_set<std::string> DefinedTables;

                    while (true)
                    {
                        skipWhitespaceAndComments(true);
                        if (eof())
                        {
                            break;
                        }
                        const char Ch = peek();
                        if (Ch == '[')
                        {
                            const bool IsArrayTable = peek(1U) == '[';
                            advance();
                            if (IsArrayTable)
                            {
                                advance();
                            }
                            skipHorizontalWhitespace();
                            auto Path = parseKeyPath();
                            if (!Path)
                            {
                                return std::unexpected(std::move(Path.error()));
                            }
                            skipHorizontalWhitespace();
                            if (IsArrayTable)
                            {
                                if (peek() != ']' || peek(1U) != ']')
                                {
                                    return fail("expected ']]' to close array-of-tables header");
                                }
                                advance();
                                advance();
                            }
                            else
                            {
                                if (peek() != ']')
                                {
                                    return fail("expected ']' to close table header");
                                }
                                advance();
                            }
                            if (auto End = expectLineEnd(); !End)
                            {
                                return std::unexpected(std::move(End.error()));
                            }

                            auto Target = navigateHeader(Root, *Path, IsArrayTable, DefinedTables);
                            if (!Target)
                            {
                                return std::unexpected(std::move(Target.error()));
                            }
                            CurrentTable = *Target;
                        }
                        else
                        {
                            auto KeyPath = parseKeyPath();
                            if (!KeyPath)
                            {
                                return std::unexpected(std::move(KeyPath.error()));
                            }
                            skipHorizontalWhitespace();
                            if (peek() != '=')
                            {
                                return fail("expected '=' after key");
                            }
                            advance();
                            skipHorizontalWhitespace();
                            auto Value = parseValue(0U);
                            if (!Value)
                            {
                                return std::unexpected(std::move(Value.error()));
                            }
                            if (auto End = expectLineEnd(); !End)
                            {
                                return std::unexpected(std::move(End.error()));
                            }
                            if (auto Ins = insertKeyValue(*CurrentTable, *KeyPath, std::move(*Value)); !Ins)
                            {
                                return std::unexpected(std::move(Ins.error()));
                            }
                        }
                    }
                    return Root;
                }

            private:
                std::string_view Input;
                std::size_t Pos = 0U;
                std::size_t Line = 1U;

                bool eof() const noexcept
                {
                    return Pos >= Input.size();
                }

                char peek(std::size_t Offset = 0U) const noexcept
                {
                    const std::size_t Index = Pos + Offset;
                    return Index < Input.size() ? Input[Index] : '\0';
                }

                char advance() noexcept
                {
                    if (eof())
                    {
                        return '\0';
                    }
                    const char Ch = Input[Pos++];
                    if (Ch == '\n')
                    {
                        ++Line;
                    }
                    return Ch;
                }

                std::unexpected<TomlParseError> fail(std::string Message) const
                {
                    return std::unexpected(TomlParseError{Line, std::move(Message)});
                }

                void skipHorizontalWhitespace() noexcept
                {
                    while (!eof() && (peek() == ' ' || peek() == '\t'))
                    {
                        advance();
                    }
                }

                void skipComment() noexcept
                {
                    if (peek() == '#')
                    {
                        while (!eof() && peek() != '\n' && peek() != '\r')
                        {
                            advance();
                        }
                    }
                }

                void skipWhitespaceAndComments(bool AllowNewlines) noexcept
                {
                    while (!eof())
                    {
                        const char Ch = peek();
                        if (Ch == ' ' || Ch == '\t')
                        {
                            advance();
                        }
                        else if (AllowNewlines && (Ch == '\n' || Ch == '\r'))
                        {
                            advance();
                        }
                        else if (Ch == '#')
                        {
                            skipComment();
                        }
                        else
                        {
                            break;
                        }
                    }
                }

                std::expected<void, TomlParseError> expectLineEnd()
                {
                    skipHorizontalWhitespace();
                    skipComment();
                    if (eof())
                    {
                        return {};
                    }
                    if (peek() == '\r')
                    {
                        advance();
                        if (peek() == '\n')
                        {
                            advance();
                            return {};
                        }
                        return fail("bare carriage return is not allowed in TOML");
                    }
                    if (peek() == '\n')
                    {
                        advance();
                        return {};
                    }
                    return fail("unexpected trailing token on line");
                }

                std::expected<std::string, TomlParseError> parseBasicString(bool Multiline)
                {
                    std::string Out;
                    if (Multiline)
                    {
                        if (peek() == '\r' && peek(1U) == '\n')
                        {
                            advance();
                            advance();
                        }
                        else if (peek() == '\n')
                        {
                            advance();
                        }
                    }
                    while (!eof())
                    {
                        if (Multiline && peek() == '"' && peek(1U) == '"' && peek(2U) == '"')
                        {
                            advance();
                            advance();
                            advance();
                            while (peek() == '"')
                            {
                                Out.push_back(advance());
                            }
                            return Out;
                        }
                        if (!Multiline && peek() == '"')
                        {
                            advance();
                            return Out;
                        }
                        if (peek() == '\\')
                        {
                            advance();
                            if (eof())
                            {
                                return fail("unterminated escape sequence in string");
                            }
                            const char Esc = advance();
                            switch (Esc)
                            {
                            case '"':
                                Out.push_back('"');
                                break;
                            case '\\':
                                Out.push_back('\\');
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
                            case 'U':
                                {
                                    const std::size_t Digits = Esc == 'u' ? 4U : 8U;
                                    char32_t Cp = 0U;
                                    for (std::size_t I = 0U; I < Digits; ++I)
                                    {
                                        if (eof())
                                        {
                                            return fail("truncated unicode escape in string");
                                        }
                                        const int V = core::hexDigitValue(advance());
                                        if (V < 0)
                                        {
                                            return fail("invalid hex digit in unicode escape");
                                        }
                                        Cp = (Cp << 4U) | static_cast<char32_t>(V);
                                    }
                                    if (!core::isUnicodeScalarValue(Cp))
                                    {
                                        return fail("invalid unicode scalar value in escape sequence");
                                    }
                                    core::appendUtf8(Out, Cp);
                                    break;
                                }
                            case ' ':
                            case '\t':
                            case '\r':
                            case '\n':
                                if (!Multiline)
                                {
                                    return fail("line-ending backslash is only valid in multiline basic strings");
                                }
                                if (Esc == ' ' || Esc == '\t')
                                {
                                    skipHorizontalWhitespace();
                                    if (peek() == '\r' && peek(1U) == '\n')
                                    {
                                        advance();
                                        advance();
                                    }
                                    else if (peek() == '\n')
                                    {
                                        advance();
                                    }
                                    else
                                    {
                                        return fail("invalid line-ending backslash escape");
                                    }
                                }
                                else if (Esc == '\r')
                                {
                                    if (peek() == '\n')
                                    {
                                        advance();
                                    }
                                }
                                while (!eof() && (peek() == ' ' || peek() == '\t' || peek() == '\r' || peek() == '\n'))
                                {
                                    advance();
                                }
                                break;
                            default:
                                return fail(std::string("unsupported string escape '\\") + Esc + "'");
                            }
                            continue;
                        }
                        if (!Multiline && (peek() == '\n' || peek() == '\r'))
                        {
                            return fail("unterminated basic string");
                        }
                        const auto Dec = core::decodeUtf8(Input, Pos);
                        if (!Dec.Valid)
                        {
                            return fail("invalid UTF-8 inside string");
                        }
                        if (!Multiline && isTomlControlChar(Dec.Value))
                        {
                            return fail("unescaped control character in basic string");
                        }
                        if (Multiline && isTomlControlChar(Dec.Value) && Dec.Value != U'\n' && Dec.Value != U'\r')
                        {
                            return fail("unescaped control character in multiline basic string");
                        }
                        Out.append(Input.substr(Pos, Dec.Length));
                        for (std::size_t I = 0U; I < Dec.Length; ++I)
                        {
                            advance();
                        }
                    }
                    return fail("unterminated string literal");
                }

                std::expected<std::string, TomlParseError> parseLiteralString(bool Multiline)
                {
                    std::string Out;
                    if (Multiline)
                    {
                        if (peek() == '\r' && peek(1U) == '\n')
                        {
                            advance();
                            advance();
                        }
                        else if (peek() == '\n')
                        {
                            advance();
                        }
                    }
                    while (!eof())
                    {
                        if (Multiline && peek() == '\'' && peek(1U) == '\'' && peek(2U) == '\'')
                        {
                            advance();
                            advance();
                            advance();
                            while (peek() == '\'')
                            {
                                Out.push_back(advance());
                            }
                            return Out;
                        }
                        if (!Multiline && peek() == '\'')
                        {
                            advance();
                            return Out;
                        }
                        if (!Multiline && (peek() == '\n' || peek() == '\r'))
                        {
                            return fail("unterminated literal string");
                        }
                        const auto Dec = core::decodeUtf8(Input, Pos);
                        if (!Dec.Valid)
                        {
                            return fail("invalid UTF-8 inside literal string");
                        }
                        if (isTomlControlChar(Dec.Value) && !(Multiline && (Dec.Value == U'\n' || Dec.Value == U'\r')))
                        {
                            return fail("control character not allowed in literal string");
                        }
                        Out.append(Input.substr(Pos, Dec.Length));
                        for (std::size_t I = 0U; I < Dec.Length; ++I)
                        {
                            advance();
                        }
                    }
                    return fail("unterminated literal string");
                }

                std::expected<std::string, TomlParseError> parseSingleKey()
                {
                    if (eof())
                    {
                        return fail("expected TOML key");
                    }
                    if (peek() == '"')
                    {
                        advance();
                        return parseBasicString(false);
                    }
                    if (peek() == '\'')
                    {
                        advance();
                        return parseLiteralString(false);
                    }
                    const std::size_t Start = Pos;
                    while (!eof() && isBareKeyChar(static_cast<unsigned char>(peek())))
                    {
                        advance();
                    }
                    if (Pos == Start)
                    {
                        return fail("expected bare or quoted TOML key");
                    }
                    return std::string(Input.substr(Start, Pos - Start));
                }

                std::expected<std::vector<std::string>, TomlParseError> parseKeyPath()
                {
                    std::vector<std::string> Parts;
                    while (true)
                    {
                        auto Part = parseSingleKey();
                        if (!Part)
                        {
                            return std::unexpected(std::move(Part.error()));
                        }
                        Parts.push_back(std::move(*Part));
                        skipHorizontalWhitespace();
                        if (peek() == '.')
                        {
                            advance();
                            skipHorizontalWhitespace();
                            continue;
                        }
                        break;
                    }
                    return Parts;
                }

                std::expected<TomlValue, TomlParseError> parseValue(std::size_t Depth)
                {
                    if (Depth > MaxTomlNestingDepth)
                    {
                        return fail("TOML nesting depth limit exceeded");
                    }
                    const std::size_t ValLine = Line;
                    if (eof())
                    {
                        return fail("expected TOML value");
                    }
                    const char Ch = peek();
                    if (Ch == '"')
                    {
                        const bool Multiline = peek(1U) == '"' && peek(2U) == '"';
                        advance();
                        if (Multiline)
                        {
                            advance();
                            advance();
                        }
                        auto Str = parseBasicString(Multiline);
                        if (!Str)
                        {
                            return std::unexpected(std::move(Str.error()));
                        }
                        TomlValue V;
                        V.Storage = std::move(*Str);
                        V.Line = ValLine;
                        return V;
                    }
                    if (Ch == '\'')
                    {
                        const bool Multiline = peek(1U) == '\'' && peek(2U) == '\'';
                        advance();
                        if (Multiline)
                        {
                            advance();
                            advance();
                        }
                        auto Str = parseLiteralString(Multiline);
                        if (!Str)
                        {
                            return std::unexpected(std::move(Str.error()));
                        }
                        TomlValue V;
                        V.Storage = std::move(*Str);
                        V.Line = ValLine;
                        return V;
                    }
                    if (Ch == '[')
                    {
                        advance();
                        TomlArray Arr;
                        while (true)
                        {
                            skipWhitespaceAndComments(true);
                            if (eof())
                            {
                                return fail("unterminated array");
                            }
                            if (peek() == ']')
                            {
                                advance();
                                break;
                            }
                            auto Elem = parseValue(Depth + 1U);
                            if (!Elem)
                            {
                                return std::unexpected(std::move(Elem.error()));
                            }
                            Arr.push_back(std::move(*Elem));
                            skipWhitespaceAndComments(true);
                            if (peek() == ',')
                            {
                                advance();
                                continue;
                            }
                            if (peek() == ']')
                            {
                                advance();
                                break;
                            }
                            return fail("expected ',' or ']' in array");
                        }
                        TomlValue V;
                        V.Storage = std::move(Arr);
                        V.Line = ValLine;
                        return V;
                    }
                    if (Ch == '{')
                    {
                        advance();
                        TomlTable Tab;
                        bool ExpectAnother = false;
                        while (true)
                        {
                            skipHorizontalWhitespace();
                            if (eof())
                            {
                                return fail("unterminated inline table");
                            }
                            if (peek() == '}')
                            {
                                if (ExpectAnother)
                                {
                                    return fail("trailing comma is not allowed in inline table");
                                }
                                advance();
                                break;
                            }
                            auto KeyPath = parseKeyPath();
                            if (!KeyPath)
                            {
                                return std::unexpected(std::move(KeyPath.error()));
                            }
                            skipHorizontalWhitespace();
                            if (peek() != '=')
                            {
                                return fail("expected '=' inside inline table");
                            }
                            advance();
                            skipHorizontalWhitespace();
                            auto Val = parseValue(Depth + 1U);
                            if (!Val)
                            {
                                return std::unexpected(std::move(Val.error()));
                            }
                            if (auto Ins = insertKeyValue(Tab, *KeyPath, std::move(*Val)); !Ins)
                            {
                                return std::unexpected(std::move(Ins.error()));
                            }
                            skipHorizontalWhitespace();
                            if (peek() == ',')
                            {
                                advance();
                                ExpectAnother = true;
                                continue;
                            }
                            if (peek() == '}')
                            {
                                advance();
                                break;
                            }
                            return fail("expected ',' or '}' in inline table");
                        }
                        TomlValue V;
                        V.Storage = std::move(Tab);
                        V.IsInlineTable = true;
                        V.Line = ValLine;
                        return V;
                    }
                    if (Input.substr(Pos).starts_with("true") && (Pos + 4U >= Input.size() || !isBareKeyChar(static_cast<unsigned char>(Input[Pos + 4U]))))
                    {
                        Pos += 4U;
                        TomlValue V;
                        V.Storage = true;
                        V.Line = ValLine;
                        return V;
                    }
                    if (Input.substr(Pos).starts_with("false") && (Pos + 5U >= Input.size() || !isBareKeyChar(static_cast<unsigned char>(Input[Pos + 5U]))))
                    {
                        Pos += 5U;
                        TomlValue V;
                        V.Storage = false;
                        V.Line = ValLine;
                        return V;
                    }
                    if (Ch == '+' || Ch == '-' || (Ch >= '0' && Ch <= '9'))
                    {
                        return parseInteger(ValLine);
                    }
                    return fail("unexpected token while parsing TOML value");
                }

                std::expected<TomlValue, TomlParseError> parseInteger(std::size_t ValLine)
                {
                    const std::size_t Start = Pos;
                    std::string Cleaned;
                    if (peek() == '+' || peek() == '-')
                    {
                        if (peek() == '-')
                        {
                            Cleaned.push_back('-');
                        }
                        advance();
                    }
                    bool LastWasUnderscore = false;
                    std::size_t DigitCount = 0U;
                    char FirstDigit = '\0';
                    while (!eof())
                    {
                        const char Ch = peek();
                        if (Ch >= '0' && Ch <= '9')
                        {
                            if (DigitCount == 0U)
                            {
                                FirstDigit = Ch;
                            }
                            Cleaned.push_back(Ch);
                            ++DigitCount;
                            LastWasUnderscore = false;
                            advance();
                        }
                        else if (Ch == '_')
                        {
                            if (DigitCount == 0U || LastWasUnderscore)
                            {
                                return fail("invalid underscore placement in integer");
                            }
                            LastWasUnderscore = true;
                            advance();
                        }
                        else if (Ch == '.' || Ch == 'e' || Ch == 'E')
                        {
                            return fail("floating-point literals are not supported in TOML schema");
                        }
                        else
                        {
                            break;
                        }
                    }
                    if (DigitCount == 0U || LastWasUnderscore)
                    {
                        return fail("invalid integer literal '" + std::string(Input.substr(Start, Pos - Start)) + "'");
                    }
                    if (DigitCount > 1U && FirstDigit == '0')
                    {
                        return fail("leading zeros are not allowed in TOML integers");
                    }
                    std::int64_t Parsed = 0;
                    const auto [EndPtr, Ec] = std::from_chars(Cleaned.data(), Cleaned.data() + Cleaned.size(), Parsed);
                    if (Ec != std::errc{} || EndPtr != Cleaned.data() + Cleaned.size())
                    {
                        return fail("integer literal out of 64-bit signed range");
                    }
                    TomlValue V;
                    V.Storage = Parsed;
                    V.Line = ValLine;
                    return V;
                }

                static std::string joinPathKey(std::span<const std::string> Path)
                {
                    std::string Key;
                    for (std::size_t I = 0U; I < Path.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            Key.push_back('\0');
                        }
                        Key.append(Path[I]);
                    }
                    return Key;
                }

                std::expected<void, TomlParseError> insertKeyValue(TomlTable& Target, std::span<const std::string> Path, TomlValue Value)
                {
                    TomlTable* Cur = &Target;
                    for (std::size_t I = 0U; I + 1U < Path.size(); ++I)
                    {
                        const std::string& Seg = Path[I];
                        auto It = Cur->find(Seg);
                        if (It == Cur->end())
                        {
                            TomlValue Sub;
                            Sub.Storage = TomlTable{};
                            Sub.Line = Line;
                            It = Cur->emplace(Seg, std::move(Sub)).first;
                        }
                        if (!It->second.isTable() || It->second.IsInlineTable)
                        {
                            return fail("cannot extend non-table or inline table key '" + Seg + "'");
                        }
                        Cur = It->second.asTableMut();
                    }
                    const std::string& Leaf = Path.back();
                    if (Cur->contains(Leaf))
                    {
                        return fail("duplicate TOML key '" + Leaf + "'");
                    }
                    Cur->emplace(Leaf, std::move(Value));
                    return {};
                }

                std::expected<TomlTable*, TomlParseError> navigateHeader(TomlTable& Root, std::span<const std::string> Path, bool IsArrayTable, std::unordered_set<std::string>& DefinedTables)
                {
                    TomlTable* Cur = &Root;
                    for (std::size_t I = 0U; I + 1U < Path.size(); ++I)
                    {
                        const std::string& Seg = Path[I];
                        auto It = Cur->find(Seg);
                        if (It == Cur->end())
                        {
                            TomlValue Sub;
                            Sub.Storage = TomlTable{};
                            Sub.Line = Line;
                            It = Cur->emplace(Seg, std::move(Sub)).first;
                        }
                        if (It->second.isTable())
                        {
                            if (It->second.IsInlineTable)
                            {
                                return fail("cannot reopen inline table '" + Seg + "'");
                            }
                            Cur = It->second.asTableMut();
                        }
                        else if (It->second.isArray() && It->second.IsArrayOfTables)
                        {
                            auto* Arr = It->second.asArrayMut();
                            if (Arr->empty() || !Arr->back().isTable())
                            {
                                return fail("invalid array-of-tables parent '" + Seg + "'");
                            }
                            Cur = Arr->back().asTableMut();
                        }
                        else
                        {
                            return fail("key '" + Seg + "' is not a table");
                        }
                    }

                    const std::string& Leaf = Path.back();
                    const std::string FullKey = joinPathKey(Path);
                    if (IsArrayTable)
                    {
                        auto It = Cur->find(Leaf);
                        if (It == Cur->end())
                        {
                            TomlValue ArrVal;
                            ArrVal.Storage = TomlArray{};
                            ArrVal.IsArrayOfTables = true;
                            ArrVal.Line = Line;
                            It = Cur->emplace(Leaf, std::move(ArrVal)).first;
                        }
                        if (!It->second.isArray() || !It->second.IsArrayOfTables)
                        {
                            return fail("cannot redefine '" + Leaf + "' as array of tables");
                        }
                        auto* Arr = It->second.asArrayMut();
                        TomlValue Elem;
                        Elem.Storage = TomlTable{};
                        Elem.Line = Line;
                        Arr->push_back(std::move(Elem));
                        return Arr->back().asTableMut();
                    }
                    else
                    {
                        if (!DefinedTables.insert(FullKey).second)
                        {
                            return fail("duplicate TOML table header '" + Leaf + "'");
                        }
                        auto It = Cur->find(Leaf);
                        if (It == Cur->end())
                        {
                            TomlValue TabVal;
                            TabVal.Storage = TomlTable{};
                            TabVal.Line = Line;
                            It = Cur->emplace(Leaf, std::move(TabVal)).first;
                        }
                        if (!It->second.isTable() || It->second.IsInlineTable)
                        {
                            return fail("cannot redefine non-table key '" + Leaf + "' as table");
                        }
                        return It->second.asTableMut();
                    }
                }
        };
    } // namespace

    std::expected<void, std::string> validateStrictUtf8NoBom(std::string_view Text)
    {
        if (Text.size() >= 3U && static_cast<unsigned char>(Text[0]) == 0xEFU && static_cast<unsigned char>(Text[1]) == 0xBBU && static_cast<unsigned char>(Text[2]) == 0xBFU)
        {
            return std::unexpected("UTF-8 BOM is forbidden in TOML files");
        }
        std::size_t Offset = 0U;
        while (Offset < Text.size())
        {
            const auto Dec = core::decodeUtf8(Text, Offset);
            if (!Dec.Valid || !core::isUnicodeScalarValue(Dec.Value))
            {
                return std::unexpected("invalid UTF-8 byte sequence at offset " + std::to_string(Offset));
            }
            Offset += Dec.Length;
        }
        return {};
    }

    std::expected<TomlTable, TomlParseError> parseToml(std::string_view Text)
    {
        TomlParser Parser(Text);
        return Parser.parseDocument();
    }

    std::string formatCanonicalTomlString(std::string_view Text)
    {
        std::string Out;
        Out.reserve(Text.size() + 2U);
        Out.push_back('"');
        std::size_t Offset = 0U;
        while (Offset < Text.size())
        {
            const auto Dec = core::decodeUtf8(Text, Offset);
            if (!Dec.Valid)
            {
                const unsigned char Byte = static_cast<unsigned char>(Text[Offset]);
                Out.append("\\u00");
                Out.push_back(core::LowerHexDigits[(Byte >> 4U) & 0x0FU]);
                Out.push_back(core::LowerHexDigits[Byte & 0x0FU]);
                ++Offset;
                continue;
            }
            if (Dec.Value == U'"')
            {
                Out.append("\\\"");
            }
            else if (Dec.Value == U'\\')
            {
                Out.append("\\\\");
            }
            else if (Dec.Value <= 0x1FU || Dec.Value == 0x7FU)
            {
                const std::uint32_t Cp = static_cast<std::uint32_t>(Dec.Value);
                Out.append("\\u");
                Out.push_back(core::LowerHexDigits[(Cp >> 12U) & 0x0FU]);
                Out.push_back(core::LowerHexDigits[(Cp >> 8U) & 0x0FU]);
                Out.push_back(core::LowerHexDigits[(Cp >> 4U) & 0x0FU]);
                Out.push_back(core::LowerHexDigits[Cp & 0x0FU]);
            }
            else
            {
                Out.append(Text.substr(Offset, Dec.Length));
            }
            Offset += Dec.Length;
        }
        Out.push_back('"');
        return Out;
    }

    std::string formatCanonicalTomlKey(std::string_view Key)
    {
        if (isValidBareKey(Key))
        {
            return std::string(Key);
        }
        return formatCanonicalTomlString(Key);
    }

    std::string serializeToml(const TomlTable& Root)
    {
        std::string Out;
        std::vector<std::string> Path;
        serializeTomlTableSection(Root, Path, Out);
        return Out;
    }

    std::optional<std::string_view> findUnexpectedTomlKey(const TomlTable& Table, std::span<const std::string_view> Allowed) noexcept
    {
        for (const auto& [Key, Val] : Table)
        {
            static_cast<void>(Val);
            if (!std::ranges::contains(Allowed, std::string_view(Key)))
            {
                return std::string_view(Key);
            }
        }
        return std::nullopt;
    }
} // namespace ink::toolchain::formats
