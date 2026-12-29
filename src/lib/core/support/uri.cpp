#include "ink/core/support/uri.h"

#include "ink/core/support/ascii.h"
#include "ink/core/support/hex.h"

#include <cctype>

namespace ink::core
{
    namespace
    {
        constexpr bool isAsciiLetter(char Ch) noexcept
        {
            return (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z');
        }

        constexpr bool isDrivePath(std::string_view Text) noexcept
        {
            return Text.size() >= 3U && isAsciiLetter(Text[0]) && Text[1] == ':' && (Text[2] == '/' || Text[2] == '\\');
        }
    } // namespace

    std::string percentDecode(std::string_view Input)
    {
        std::string Out;
        Out.reserve(Input.size());
        for (std::size_t I = 0U; I < Input.size(); ++I)
        {
            if (Input[I] == '%' && I + 2U < Input.size())
            {
                const int Hi = hexDigitValue(Input[I + 1U]);
                const int Lo = hexDigitValue(Input[I + 2U]);
                if (Hi >= 0 && Lo >= 0)
                {
                    Out.push_back(static_cast<char>((Hi << HexDigitBits) | Lo));
                    I += 2U;
                    continue;
                }
            }
            Out.push_back(Input[I]);
        }
        return Out;
    }

    std::string filePathToUri(std::string_view Path)
    {
        if (Path.starts_with("file://"))
        {
            return std::string(Path);
        }
        constexpr std::string_view ExtendedPrefix = "\\\\?\\";
        constexpr std::string_view UncPrefix = "UNC\\";
        const std::string_view ExtendedPath = Path.starts_with(ExtendedPrefix) ? Path.substr(ExtendedPrefix.size()) : std::string_view{};
        std::string Uri;
        if (ExtendedPath.size() >= UncPrefix.size() && asciiCaseInsensitiveEquals(ExtendedPath.substr(0U, UncPrefix.size()), UncPrefix))
        {
            Uri = "file://";
            Path = ExtendedPath.substr(UncPrefix.size());
        }
        else
        {
            if (isDrivePath(ExtendedPath))
            {
                Path = ExtendedPath;
            }
            if (isDrivePath(Path))
            {
                Uri = "file:///";
                Uri.append(Path.substr(0U, 2U));
                Path.remove_prefix(2U);
            }
            else if (Path.starts_with("\\\\") || Path.starts_with("//"))
            {
                Uri = "file:";
            }
            else if (Path.starts_with('/'))
            {
                Uri = "file://";
            }
        }

        for (const char Ch : Path)
        {
            if (isAsciiLetter(Ch) || (Ch >= '0' && Ch <= '9') || Ch == '-' || Ch == '.' || Ch == '_' || Ch == '~' || Ch == '/')
            {
                Uri.push_back(Ch);
            }
            else if (Ch == '\\')
            {
                Uri.push_back('/');
            }
            else
            {
                Uri.push_back('%');
                appendUpperHexByte(Uri, static_cast<std::uint8_t>(static_cast<unsigned char>(Ch)));
            }
        }
        return Uri;
    }

    std::optional<std::string> uriToFilePath(std::string_view Uri)
    {
        if (!Uri.starts_with("file://"))
        {
            return std::nullopt;
        }
        std::string_view Rest = Uri.substr(7U);
        if (Rest.starts_with("localhost/"))
        {
            Rest.remove_prefix(9U);
        }
        std::string Decoded = percentDecode(Rest);
        if (Decoded.size() >= 3U && Decoded[0] == '/' && isAsciiLetter(Decoded[1]) && Decoded[2] == ':')
        {
            Decoded.erase(0U, 1U);
            Decoded[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(Decoded[0])));
        }
        else if (!Rest.starts_with('/'))
        {
            Decoded.insert(0U, "//");
        }
        return Decoded;
    }
} // namespace ink::core
