#include "tokenizer_internal.h"
#include "ink/core/config/numeric_literal.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/support/unicode.h"
#include "ink/frontend/tokenizer/unicode.h"

#include <optional>
#include <utility>

namespace ink::frontend::tokenizer
{
    namespace
    {
        using core::DiagnosticKind;

        bool isDecimal(char Character) noexcept
        {
            return Character >= '0' && Character <= '9';
        }

        int digitValue(char Character) noexcept
        {
            if (isDecimal(Character))
            {
                return Character - '0';
            }
            if (Character >= 'a' && Character <= 'f')
            {
                return Character - 'a' + 10;
            }
            if (Character >= 'A' && Character <= 'F')
            {
                return Character - 'A' + 10;
            }
            return -1;
        }

        std::size_t xidContinueEnd(std::string_view Text, std::size_t Offset) noexcept
        {
            while (Offset < Text.size())
            {
                const auto Next = core::decodeUtf8(Text, Offset);
                if (!Next.Valid || !unicode::isXidContinue(Next.Value))
                {
                    break;
                }
                Offset += Next.Length;
            }
            return Offset;
        }

        class Scanner
        {
            public:
                Scanner(const core::SourceBuffer& Buffer, core::DiagnosticEngine& Diagnostics, std::vector<Token>& Tokens, LineCommentReceiver* LineComments, detail::Normalizer& Normalize = unicode::normalizeNfc)
                    : Source(Buffer.text()),
                      SourceIdValue(Buffer.id()),
                      Tokens(Tokens),
                      Diagnostics(Diagnostics),
                      LineComments(LineComments),
                      Normalize(Normalize)
                {
                }

                bool run(std::size_t ByteLength)
                {
                    // Validate the entire buffer first, including bytes hidden in comments
                    // and raw literals. Scanning then only visits valid scalar boundaries.
                    if (!validateSource(ByteLength))
                    {
                        return false;
                    }
                    while (Position < Source.size())
                    {
                        const char Character = Source[Position];
                        if (Character == ' ' || Character == '\t' || isNewline())
                        {
                            ++Position;
                            continue;
                        }
                        if (startsWith("//"))
                        {
                            const std::size_t Start = Position;
                            Position += 2;
                            while (Position < Source.size() && !isNewline())
                            {
                                ++Position;
                            }
                            if (LineComments != nullptr)
                            {
                                LineComments->onLineComment(SourceIdValue, core::SourceRange::fromByteOffsets(Start, Position));
                            }
                            continue;
                        }
                        if (startsWith("/*"))
                        {
                            const std::size_t Start = Position;
                            const std::size_t End = Source.find("*/", Position + 2);
                            if (End == std::string::npos)
                            {
                                return fail<DiagnosticKind::UnterminatedBlockComment>(Start, Source.size());
                            }
                            Position = End + 2;
                            continue;
                        }
                        const bool Raw = (Character == 'r' || Character == 'R') && Position + 1 < Source.size() && (Source[Position + 1] == '"' || Source[Position + 1] == '\'');
                        if (Raw || Character == '"' || Character == '\'')
                        {
                            if (!scanLiteral(Raw))
                            {
                                return false;
                            }
                            continue;
                        }
                        if (isDecimal(Character))
                        {
                            if (!scanNumber())
                            {
                                return false;
                            }
                            continue;
                        }
                        const bool Hash = Character == '#';
                        const auto Rest = std::string_view(Source).substr(Position + (Hash ? 1U : 0U));
                        if (const std::size_t Length = identifierPrefixLength(Rest))
                        {
                            if (!scanIdentifier(Length, Hash))
                            {
                                return false;
                            }
                            continue;
                        }
                        if (const auto Kind = matchSymbolPrefix(std::string_view(Source).substr(Position)))
                        {
                            const std::size_t Start = Position;
                            Position += tokenSpelling(*Kind).size();
                            emit(*Kind, Start);
                            continue;
                        }
                        return fail<DiagnosticKind::InvalidCharacter>(Position, Position + core::decodeUtf8(Source, Position).Length);
                    }
                    emit(TokenKind::EndOfFile, Position);
                    return true;
                }

            private:
                template <DiagnosticKind Kind>
                bool fail(std::size_t Start, std::size_t End)
                {
                    Diagnostics.report<Kind>(SourceIdValue, core::SourceRange::fromByteOffsets(Start, End));
                    return false;
                }

                bool validateSource(std::size_t ByteLength)
                {
                    if (!core::SourceManager::isRepresentableSourceLength(ByteLength))
                    {
                        Diagnostics.reportICE<DiagnosticKind::SourceTooLarge>(SourceIdValue, {});
                    }
                    for (std::size_t Cursor = 0; Cursor < Source.size();)
                    {
                        const core::Utf8DecodeResult Decoded = core::decodeUtf8(Source, Cursor);
                        if (!Decoded.Valid)
                        {
                            return fail<DiagnosticKind::InvalidUtf8>(Cursor, Cursor + Decoded.Length);
                        }
                        if (Decoded.Value == 0)
                        {
                            return fail<DiagnosticKind::NullInSource>(Cursor, Cursor + 1);
                        }
                        if (Cursor == 0 && Decoded.Value == 0xFEFF)
                        {
                            return fail<DiagnosticKind::UnexpectedBom>(0, Decoded.Length);
                        }
                        Cursor += Decoded.Length;
                    }
                    return true;
                }

                bool startsWith(std::string_view Text) const noexcept
                {
                    return std::string_view(Source).substr(Position, Text.size()) == Text;
                }

                bool isNewline() const noexcept
                {
                    return Position < Source.size() && (Source[Position] == '\r' || Source[Position] == '\n');
                }

                void consumeNewline() noexcept
                {
                    const char First = Source[Position++];
                    if (First == '\r' && Position < Source.size() && Source[Position] == '\n')
                    {
                        ++Position;
                    }
                }

                void emit(TokenKind Kind, std::size_t Start, TokenPayload Payload = {})
                {
                    const std::uint32_t PrePruneOrdinal = static_cast<std::uint32_t>(Tokens.size());
                    Tokens.push_back({Kind, core::SourceRange::fromByteOffsets(Start, Position), PrePruneOrdinal, std::move(Payload)});
                }

                bool scanIdentifier(std::size_t Length, bool Hash)
                {
                    const std::size_t Start = Position;
                    Position += Length + (Hash ? 1U : 0U);
                    std::string Name;
                    if (!Normalize(std::string_view(Source).substr(Start, Position - Start), Name))
                    {
                        Diagnostics.reportICE<DiagnosticKind::NormalizationFailed>(SourceIdValue, core::SourceRange::fromByteOffsets(Start, Position));
                    }
                    if (Hash)
                    {
                        const auto Directive = lookupDirective(Name);
                        if (!Directive)
                        {
                            return fail<DiagnosticKind::UnknownDirective>(Start, Position);
                        }
                        emit(*Directive, Start);
                        return true;
                    }
                    const TokenKind Kind = classifyIdentifier(Name);
                    if (Kind == TokenKind::Identifier)
                    {
                        emit(Kind, Start, IdentifierInfo{std::move(Name)});
                    }
                    else
                    {
                        emit(Kind, Start);
                    }
                    return true;
                }

                std::optional<std::size_t> matchHexExponentEnd(std::size_t Offset) const noexcept
                {
                    if (Offset >= Source.size() || (Source[Offset] != 'p' && Source[Offset] != 'P'))
                    {
                        return std::nullopt;
                    }
                    std::size_t Cursor = Offset + 1;
                    if (Cursor < Source.size() && (Source[Cursor] == '+' || Source[Cursor] == '-'))
                    {
                        ++Cursor;
                    }
                    const std::size_t ExpStart = Cursor;
                    while (Cursor < Source.size() && isDecimal(Source[Cursor]))
                    {
                        ++Cursor;
                    }
                    if (Cursor == ExpStart)
                    {
                        return std::nullopt;
                    }
                    return Cursor;
                }

                bool scanNumber()
                {
                    const std::size_t Start = Position;
                    core::NumericBase Base = core::NumericBase::Decimal;
                    bool Floating = false;
                    if (Source[Position] == '0' && Position + 1 < Source.size())
                    {
                        switch (Source[Position + 1])
                        {
                        case 'b':
                        case 'B':
                            Base = core::NumericBase::Binary;
                            break;
                        case 'o':
                        case 'O':
                            Base = core::NumericBase::Octal;
                            break;
                        case 'x':
                        case 'X':
                            Base = core::NumericBase::Hexadecimal;
                            break;
                        default:
                            break;
                        }
                    }
                    if (Base != core::NumericBase::Decimal)
                    {
                        Position += core::NumericBasePrefixLength;
                        const std::size_t DigitsStart = Position;
                        while (Position < Source.size())
                        {
                            const int Digit = digitValue(Source[Position]);
                            if (Digit < 0 || static_cast<unsigned>(Digit) >= static_cast<unsigned>(Base))
                            {
                                break;
                            }
                            ++Position;
                        }
                        if (Position < Source.size() && isDecimal(Source[Position]))
                        {
                            return fail<DiagnosticKind::DigitOutOfRange>(Start, xidContinueEnd(Source, Position));
                        }
                        if (Position == DigitsStart)
                        {
                            return fail<DiagnosticKind::MissingBaseDigits>(Start, xidContinueEnd(Source, Position));
                        }
                        if (Base == core::NumericBase::Hexadecimal && Position < Source.size())
                        {
                            if (const auto ExpEnd = matchHexExponentEnd(Position))
                            {
                                return fail<DiagnosticKind::HexadecimalFloat>(Start, xidContinueEnd(Source, *ExpEnd));
                            }
                            if (Source[Position] == '.' && Position + 1 < Source.size() && isDecimal(Source[Position + 1]))
                            {
                                std::size_t Cursor = Position + 2;
                                while (Cursor < Source.size() && digitValue(Source[Cursor]) >= 0)
                                {
                                    ++Cursor;
                                }
                                if (const auto ExpEnd = matchHexExponentEnd(Cursor))
                                {
                                    Cursor = *ExpEnd;
                                }
                                return fail<DiagnosticKind::HexadecimalFloat>(Start, xidContinueEnd(Source, Cursor));
                            }
                        }
                    }
                    else
                    {
                        while (Position < Source.size() && isDecimal(Source[Position]))
                        {
                            ++Position;
                        }
                        if (Position + 1 < Source.size() && Source[Position] == '.' && isDecimal(Source[Position + 1]))
                        {
                            Floating = true;
                            ++Position;
                            while (Position < Source.size() && isDecimal(Source[Position]))
                            {
                                ++Position;
                            }
                        }
                        if (Position < Source.size() && (Source[Position] == 'e' || Source[Position] == 'E'))
                        {
                            Floating = true;
                            ++Position;
                            if (Position < Source.size() && (Source[Position] == '+' || Source[Position] == '-'))
                            {
                                ++Position;
                            }
                            const std::size_t ExponentStart = Position;
                            while (Position < Source.size() && isDecimal(Source[Position]))
                            {
                                ++Position;
                            }
                            if (Position == ExponentStart)
                            {
                                return fail<DiagnosticKind::MissingExponentDigits>(Start, xidContinueEnd(Source, Position));
                            }
                        }
                    }
                    const std::size_t TailEnd = xidContinueEnd(Source, Position);
                    if (TailEnd != Position)
                    {
                        return fail<DiagnosticKind::InvalidNumericSuffix>(Start, TailEnd);
                    }
                    emit(Floating ? TokenKind::FloatLiteral : TokenKind::IntegerLiteral, Start, NumericInfo{Base});
                    return true;
                }

                bool scanEscape(char32_t& Value, bool& ProducesScalar)
                {
                    const std::size_t Start = Position++;
                    if (Position == Source.size())
                    {
                        return fail<DiagnosticKind::InvalidEscape>(Start, Position);
                    }
                    if (isNewline())
                    {
                        consumeNewline();
                        ProducesScalar = false;
                        return true;
                    }
                    const char Character = Source[Position++];
                    switch (Character)
                    {
                    case '\\':
                        Value = '\\';
                        return true;
                    case '\'':
                        Value = '\'';
                        return true;
                    case '"':
                        Value = '"';
                        return true;
                    case 'a':
                        Value = '\a';
                        return true;
                    case 'b':
                        Value = '\b';
                        return true;
                    case 'f':
                        Value = '\f';
                        return true;
                    case 'n':
                        Value = '\n';
                        return true;
                    case 'r':
                        Value = '\r';
                        return true;
                    case 't':
                        Value = '\t';
                        return true;
                    case 'v':
                        Value = '\v';
                        return true;
                    default:
                        break;
                    }
                    if (Character >= '0' && Character <= '7')
                    {
                        Value = Character - '0';
                        for (unsigned Count = 1; Count < 3 && Position < Source.size() && Source[Position] >= '0' && Source[Position] <= '7'; ++Count)
                        {
                            Value = Value * 8 + Source[Position++] - '0';
                        }
                        return Value <= 0xFF || fail<DiagnosticKind::OctalEscapeOutOfRange>(Start, Position);
                    }
                    if (Character == 'x' || Character == 'u' || Character == 'U')
                    {
                        const unsigned Digits = Character == 'x' ? 2 : Character == 'u' ? 4
                                                                                        : 8;
                        Value = 0;
                        for (unsigned Count = 0; Count < Digits; ++Count)
                        {
                            if (Position == Source.size() || digitValue(Source[Position]) < 0)
                            {
                                return fail<DiagnosticKind::InvalidEscape>(Start, Position);
                            }
                            Value = (Value << 4U) | static_cast<char32_t>(digitValue(Source[Position++]));
                        }
                        return core::isUnicodeScalarValue(Value) || fail<DiagnosticKind::InvalidUnicodeScalar>(Start, Position);
                    }
                    if (Character == 'N')
                    {
                        if (Position == Source.size() || Source[Position] != '{')
                        {
                            return fail<DiagnosticKind::InvalidNamedEscape>(Start, Position);
                        }
                        const std::size_t NameStart = ++Position;
                        while (Position < Source.size() && Source[Position] != '}' && Source[Position] != '"' && Source[Position] != '\'' && !isNewline())
                        {
                            Position += core::decodeUtf8(Source, Position).Length;
                        }
                        if (Position == Source.size() || Source[Position] != '}' || Position == NameStart)
                        {
                            return fail<DiagnosticKind::InvalidNamedEscape>(Start, Position);
                        }
                        const std::string_view Name = std::string_view(Source).substr(NameStart, Position - NameStart);
                        ++Position;
                        const std::optional<char32_t> NamedValue = unicode::lookupName(Name);
                        if (!NamedValue)
                        {
                            return fail<DiagnosticKind::UnknownUnicodeName>(Start, Position);
                        }
                        Value = *NamedValue;
                        return core::isUnicodeScalarValue(Value) || fail<DiagnosticKind::InvalidUnicodeScalar>(Start, Position);
                    }
                    // Include the whole offending scalar in the diagnostic range.
                    Position += core::decodeUtf8(Source, Position - 1).Length - 1;
                    return fail<DiagnosticKind::InvalidEscape>(Start, Position);
                }

                bool scanLiteral(bool Raw)
                {
                    const std::size_t Start = Position;
                    Position += Raw ? 1 : 0;
                    const char Quote = Source[Position];
                    const bool Character = Quote == '\'';
                    const bool Multiline = !Character && startsWith("\"\"\"");
                    const std::size_t DelimiterLength = Multiline ? 3 : 1;
                    Position += DelimiterLength;
                    std::string Decoded;
                    std::size_t ScalarCount = 0;
                    char32_t LastScalar = 0;
                    while (Position < Source.size())
                    {
                        if (Source[Position] == Quote && (!Multiline || startsWith("\"\"\"")))
                        {
                            Position += DelimiterLength;
                            if (Character)
                            {
                                if (ScalarCount != 1)
                                {
                                    return fail<DiagnosticKind::InvalidCharacterLength>(Start, Position);
                                }
                                emit(TokenKind::CharLiteral, Start, CharInfo{LastScalar, Raw});
                            }
                            else
                            {
                                const StringMode Mode = Multiline ? (Raw ? StringMode::RawMultiline : StringMode::EscapedMultiline) : (Raw ? StringMode::RawSingleLine : StringMode::EscapedSingleLine);
                                emit(TokenKind::StringLiteral, Start, StringInfo{Mode, std::move(Decoded)});
                            }
                            return true;
                        }
                        char32_t Value = 0;
                        bool ProducesScalar = true;
                        if (isNewline())
                        {
                            const std::size_t NewlineStart = Position;
                            consumeNewline();
                            if (!Multiline)
                            {
                                return fail<DiagnosticKind::NewlineInLiteral>(NewlineStart, Position);
                            }
                            Value = '\n';
                        }
                        else if (!Raw && Source[Position] == '\\')
                        {
                            if (!scanEscape(Value, ProducesScalar))
                            {
                                return false;
                            }
                        }
                        else
                        {
                            const core::Utf8DecodeResult Scalar = core::decodeUtf8(Source, Position);
                            Value = Scalar.Value;
                            Position += Scalar.Length;
                        }
                        if (ProducesScalar)
                        {
                            ++ScalarCount;
                            LastScalar = Value;
                            if (!Character)
                            {
                                unicode::appendUtf8(Decoded, Value);
                            }
                        }
                    }
                    return Character ? fail<DiagnosticKind::UnterminatedCharacter>(Start, Position) : fail<DiagnosticKind::UnterminatedString>(Start, Position);
                }

                const std::string& Source;
                core::SourceId SourceIdValue;
                std::vector<Token>& Tokens;
                core::DiagnosticEngine& Diagnostics;
                LineCommentReceiver* LineComments;
                detail::Normalizer& Normalize;
                std::size_t Position = 0;
        };
    } // namespace

    std::size_t identifierPrefixLength(std::string_view Text) noexcept
    {
        const auto First = core::decodeUtf8(Text, 0);
        if (!First.Valid || (First.Value != '_' && !unicode::isXidStart(First.Value)))
        {
            return 0;
        }
        return xidContinueEnd(Text, First.Length);
    }

    TokenKind classifyIdentifier(std::string_view Normalized) noexcept
    {
        return Normalized == "_" ? TokenKind::Underscore : lookupKeyword(Normalized).value_or(TokenKind::Identifier);
    }

    const std::string& TokenBuffer::source() const noexcept
    {
        static const std::string Empty;
        return Source == nullptr ? Empty : Source->text();
    }

    const std::string& TokenBuffer::sourceName() const noexcept
    {
        static const std::string Empty;
        return Source == nullptr ? Empty : Source->name();
    }

    core::SourceId TokenBuffer::sourceId() const noexcept
    {
        return Source == nullptr ? core::SourceId{} : Source->id();
    }

    const std::vector<std::size_t>& TokenizedBuffer::lineStarts() const noexcept
    {
        static const std::vector<std::size_t> Empty;
        return Source == nullptr ? Empty : Source->lineStarts();
    }

    std::string_view TokenBuffer::raw(const Token& Entry) const noexcept
    {
        return core::sourceTextInRange(source(), Entry.Span);
    }

    std::size_t TokenizedBuffer::lineNumber(std::size_t ByteOffset) const noexcept
    {
        return Source == nullptr ? 0 : Source->lineNumber(ByteOffset);
    }

    std::shared_ptr<const core::SourceBuffer> TokenBuffer::registeredSource(const core::SourceManager& Sources) const noexcept
    {
        auto Registered = Sources.findSource(sourceId());
        if (Registered != Source)
        {
            return {};
        }
        return Registered;
    }

    std::expected<TokenizedBuffer, core::SourceRegistrationError> tryTokenize(FrontendContext& Context, std::string Source, const TokenizeOptions& Options)
    {
        const auto Registered = Context.sourceManager().tryAddSource("<memory>", std::move(Source));
        if (!Registered.has_value())
        {
            return std::unexpected(Registered.error());
        }
        return tokenizeSource(Context, *Registered, Options);
    }

    TokenizedBuffer tokenize(FrontendContext& Context, std::string Source, const TokenizeOptions& Options)
    {
        auto Result = tryTokenize(Context, std::move(Source), Options);
        if (!Result.has_value())
        {
            return TokenizedBuffer{};
        }
        return std::move(*Result);
    }

    TokenizedBuffer tokenizeSource(FrontendContext& Context, core::SourceId Source, const TokenizeOptions& Options)
    {
        TokenizedBuffer Result;
        Result.Source = Context.sourceManager().findSource(Source);
        if (Result.Source == nullptr)
        {
            Context.diagnosticEngine().reportICE<DiagnosticKind::TokenizerSourceNotFound>(Source, {});
        }
        // A line table can locate diagnostics but cannot supply a token stream, even for a zero-byte source.
        if (!Result.Source->hasSourceText())
        {
            return Result;
        }
        Result.Succeeded = Scanner(*Result.Source, Context.diagnosticEngine(), Result.Tokens, Options.LineComments).run(Result.Source->byteLength());
        return Result;
    }

    void detail::scanForTesting(const core::SourceBuffer& Source, core::DiagnosticEngine& Diagnostics, std::size_t ByteLength, Normalizer& Normalize)
    {
        std::vector<Token> Tokens;
        Scanner(Source, Diagnostics, Tokens, nullptr, Normalize).run(ByteLength);
    }
} // namespace ink::frontend::tokenizer
