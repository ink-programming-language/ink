#include "ink/core/support/json_string.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/unicode.h"

namespace ink::core
{
    namespace
    {
        std::string encode(std::string_view Text, bool Quoted)
        {
            std::string Output;
            Output.reserve(Text.size() + 2U);
            if (Quoted)
            {
                Output.push_back('"');
            }
            for (std::size_t Offset = 0; Offset < Text.size();)
            {
                const auto Ch = static_cast<unsigned char>(Text[Offset]);
                if (!isAscii(Ch))
                {
                    const auto Scalar = decodeUtf8(Text, Offset);
                    if (Scalar.Valid)
                    {
                        Output.append(Text.substr(Offset, Scalar.Length));
                    }
                    else
                    {
                        // Paths and diagnostic arguments can originate outside validated source text.
                        Output += "\\uFFFD";
                    }
                    Offset += Scalar.Length;
                    continue;
                }
                ++Offset;
                switch (Ch)
                {
                case '"':
                    Output += "\\\"";
                    break;
                case '\\':
                    Output += "\\\\";
                    break;
                case '\b':
                    Output += "\\b";
                    break;
                case '\f':
                    Output += "\\f";
                    break;
                case '\n':
                    Output += "\\n";
                    break;
                case '\r':
                    Output += "\\r";
                    break;
                case '\t':
                    Output += "\\t";
                    break;
                default:
                    if (Ch < 0x20U)
                    {
                        Output += "\\u00";
                        appendUpperHexByte(Output, Ch);
                    }
                    else
                    {
                        Output.push_back(static_cast<char>(Ch));
                    }
                    break;
                }
            }
            if (Quoted)
            {
                Output.push_back('"');
            }
            return Output;
        }
    } // namespace

    std::string escapeJsonContent(std::string_view Text)
    {
        return encode(Text, false);
    }

    std::string quoteJsonString(std::string_view Text)
    {
        return encode(Text, true);
    }
} // namespace ink::core
