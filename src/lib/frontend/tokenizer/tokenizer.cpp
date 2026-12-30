#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/numeric/numeric_literal.h"
#include "ink/core/support/ascii.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "ink/frontend/tokenizer/unicode.h"
#include "tokenizer_internal.h"

#include <cstdint>
#include <optional>
#include <utility>

namespace ink::frontend::tokenizer
{
    namespace
    {
        using core::DiagnosticKind;
        using core::digitValue;

        constexpr std::string_view Utf8Bom = "\xEF\xBB\xBF";
        constexpr std::string_view LineCommentStart = "//";
        constexpr std::string_view BlockCommentStart = "/*";
        constexpr std::string_view BlockCommentEnd = "*/";
        constexpr std::string_view MultilineDelimiter = "\"\"\"";

        struct DefaultNormalizer final
        {
                bool operator()(std::string_view Input, std::string& Output) const
                {
                    return unicode::normalizeNfc(Input, Output);
                }
        };

        template <typename NormalizeFn, bool AlwaysInvokeNormalizer>
        class Scanner final
        {
            public:
                Scanner(const core::SourceBuffer& Buffer, core::DiagnosticEngine& Diagnostics, std::vector<Token>& Tokens, TokenPayloadArena& Payloads, LineCommentReceiver* LineComments, TriviaReceiver* Trivia, NormalizeFn Normalize)
                    : Source(Buffer.text()),
                      SourceIdValue(Buffer.id()),
                      Tokens(Tokens),
                      Payloads(Payloads),
                      Diagnostics(Diagnostics),
                      LineComments(LineComments),
                      Trivia(Trivia),
                      Normalize(Normalize)
                {
                }

                bool run(std::size_t ByteLength)
                {
                    // Validate the entire buffer first, including bytes hidden in comments
                    // and raw literals. Scanning then only visits valid scalar boundaries.
                    INK_RETURN_IF(!validateSource(ByteLength), false);
                    Tokens.reserve(Source.size() / 4U + 16U);
                    while (Position < Source.size())
                    {
                        const char Character = Source[Position];
                        if (Character == ' ' || Character == '\t')
                        {
                            if (Trivia != nullptr)
                            {
                                const std::size_t Start = Position;
                                while (Position < Source.size() && (Source[Position] == ' ' || Source[Position] == '\t'))
                                {
                                    ++Position;
                                }
                                Trivia->onTrivia(SourceIdValue, TriviaToken{TriviaKind::Whitespace, core::SourceRange::fromByteOffsets(Start, Position)});
                            }
                            else
                            {
                                ++Position;
                            }
                            continue;
                        }
                        if (isNewline())
                        {
                            const std::size_t Start = Position;
                            if (Source[Position] == '\r' && Position + 1U < Source.size() && Source[Position + 1U] == '\n')
                            {
                                Position += 2U;
                            }
                            else
                            {
                                ++Position;
                            }
                            if (Trivia != nullptr)
                            {
                                Trivia->onTrivia(SourceIdValue, TriviaToken{TriviaKind::Newline, core::SourceRange::fromByteOffsets(Start, Position)});
                            }
                            continue;
                        }
                        if (startsWith(LineCommentStart))
                        {
                            const std::size_t Start = Position;
                            Position += LineCommentStart.size();
                            while (Position < Source.size() && !isNewline())
                            {
                                ++Position;
                            }
                            const auto Span = core::SourceRange::fromByteOffsets(Start, Position);
                            if (LineComments != nullptr)
                            {
                                LineComments->onLineComment(SourceIdValue, Span);
                            }
                            if (Trivia != nullptr)
                            {
                                Trivia->onTrivia(SourceIdValue, TriviaToken{TriviaKind::LineComment, Span});
                            }
                            continue;
                        }
                        if (startsWith(BlockCommentStart))
                        {
                            const std::size_t Start = Position;
                            const std::size_t End = Source.find(BlockCommentEnd, Position + BlockCommentStart.size());
                            INK_RETURN_IF(End == std::string_view::npos, fail<DiagnosticKind::UnterminatedBlockComment>(Start, Source.size()));
                            Position = End + BlockCommentEnd.size();
                            if (Trivia != nullptr)
                            {
                                Trivia->onTrivia(SourceIdValue, TriviaToken{TriviaKind::BlockComment, core::SourceRange::fromByteOffsets(Start, Position)});
                            }
                            continue;
                        }
                        const bool Raw = (Character == 'r' || Character == 'R') && Position + 1 < Source.size() && (Source[Position + 1] == '"' || Source[Position + 1] == '\'');
                        if (Raw || Character == '"' || Character == '\'')
                        {
                            const char Quote = Raw ? Source[Position + 1] : Character;
                            const bool Ok = Quote == '\'' ? scanCharLiteral(Raw) : scanStringLiteral(Raw);
                            INK_RETURN_IF(!Ok, false);
                            continue;
                        }
                        if (core::isAsciiDigit(Character))
                        {
                            INK_RETURN_IF(!scanNumber(), false);
                            continue;
                        }
                        const bool Hash = Character == '#';
                        const auto FirstByte = static_cast<unsigned char>(Character);
                        if (Hash || Character == '_' || !core::isAscii(FirstByte) || unicode::isXidStart(FirstByte))
                        {
                            const auto Rest = Source.substr(Position + (Hash ? 1U : 0U));
                            if (const std::size_t Length = identifierPrefixLength(Rest))
                            {
                                INK_RETURN_IF(!scanIdentifier(Length, Hash), false);
                                continue;
                            }
                        }
                        if (const auto Kind = matchSymbolPrefix(Source.substr(Position)))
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
                    INK_REPORT_ICE_IF(!core::SourceManager::isRepresentableSourceLength(ByteLength), Diagnostics, DiagnosticKind::SourceTooLarge, SourceIdValue, {});
                    INK_RETURN_IF(Source.starts_with(Utf8Bom), fail<DiagnosticKind::UnexpectedBom>(0U, Utf8Bom.size()));
                    for (std::size_t Cursor = 0; Cursor < Source.size();)
                    {
                        const auto Byte = static_cast<unsigned char>(Source[Cursor]);
                        if (core::isAscii(Byte))
                        {
                            INK_RETURN_IF(Byte == 0U, fail<DiagnosticKind::NullInSource>(Cursor, Cursor + 1U));
                            ++Cursor;
                            continue;
                        }
                        const core::Utf8DecodeResult Decoded = core::decodeUtf8(Source, Cursor);
                        INK_RETURN_IF(!Decoded.Valid, fail<DiagnosticKind::InvalidUtf8>(Cursor, Cursor + Decoded.Length));
                        Cursor += Decoded.Length;
                    }
                    return true;
                }

                bool startsWith(std::string_view Text) const noexcept
                {
                    return Source.substr(Position).starts_with(Text);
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

                void emit(TokenKind Kind, std::size_t Start, std::uint8_t Flags = 0U, std::uint32_t Payload = 0U)
                {
                    const std::uint32_t PrePruneOrdinal = static_cast<std::uint32_t>(Tokens.size());
                    Tokens.push_back(Token{Kind, Flags, core::SourceRange::fromByteOffsets(Start, Position), PrePruneOrdinal, Payload});
                }

                bool emitDirective(std::string_view Name, std::size_t Start)
                {
                    const auto Directive = lookupDirective(Name);
                    INK_RETURN_IF(!Directive, fail<DiagnosticKind::UnknownDirective>(Start, Position));
                    emit(*Directive, Start);
                    return true;
                }

                bool scanIdentifier(std::size_t Length, bool Hash)
                {
                    const std::size_t Start = Position;
                    Position += Length + (Hash ? 1U : 0U);
                    const std::string_view RawText = Source.substr(Start, Position - Start);
                    if constexpr (!AlwaysInvokeNormalizer)
                    {
                        if (core::isAllAscii(RawText))
                        {
                            INK_RETURN_IF(Hash, emitDirective(RawText, Start));
                            emit(classifyIdentifier(RawText), Start);
                            return true;
                        }
                    }
                    std::string Name;
                    INK_REPORT_ICE_IF(!Normalize(RawText, Name), Diagnostics, DiagnosticKind::NormalizationFailed, SourceIdValue, core::SourceRange::fromByteOffsets(Start, Position));
                    INK_RETURN_IF(Hash, emitDirective(Name, Start));
                    const TokenKind Kind = classifyIdentifier(Name);
                    if (Kind == TokenKind::Identifier && Name != RawText)
                    {
                        emit(Kind, Start, Token::HasSidePayloadFlag, Payloads.append(Name));
                    }
                    else
                    {
                        emit(Kind, Start);
                    }
                    return true;
                }

                void consumeDecimalDigits(std::size_t& Cursor) const noexcept
                {
                    while (Cursor < Source.size() && core::isAsciiDigit(Source[Cursor]))
                    {
                        ++Cursor;
                    }
                }

                bool consumeExponentDigits(std::size_t& Cursor) const noexcept
                {
                    if (Cursor < Source.size() && (Source[Cursor] == '+' || Source[Cursor] == '-'))
                    {
                        ++Cursor;
                    }
                    const std::size_t DigitsStart = Cursor;
                    consumeDecimalDigits(Cursor);
                    return Cursor != DigitsStart;
                }

                std::optional<std::size_t> matchHexExponentEnd(std::size_t Offset) const noexcept
                {
                    INK_RETURN_IF(Offset >= Source.size() || (Source[Offset] != 'p' && Source[Offset] != 'P'), std::nullopt);
                    std::size_t Cursor = Offset + 1;
                    return consumeExponentDigits(Cursor) ? std::optional{Cursor} : std::nullopt;
                }

                bool scanNumber()
                {
                    const std::size_t Start = Position;
                    const core::NumericBase Base = core::numericBase(Source.substr(Start));
                    bool Floating = false;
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
                        INK_RETURN_IF(Position < Source.size() && core::isAsciiDigit(Source[Position]), fail<DiagnosticKind::DigitOutOfRange>(Start, detail::xidContinueEnd(Source, Position)));
                        INK_RETURN_IF(Position == DigitsStart, fail<DiagnosticKind::MissingBaseDigits>(Start, detail::xidContinueEnd(Source, Position)));
                        if (Base == core::NumericBase::Hexadecimal && Position < Source.size())
                        {
                            if (const auto ExpEnd = matchHexExponentEnd(Position))
                            {
                                return fail<DiagnosticKind::HexadecimalFloat>(Start, detail::xidContinueEnd(Source, *ExpEnd));
                            }
                            if (Source[Position] == '.' && Position + 1 < Source.size() && core::isAsciiDigit(Source[Position + 1]))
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
                                return fail<DiagnosticKind::HexadecimalFloat>(Start, detail::xidContinueEnd(Source, Cursor));
                            }
                        }
                    }
                    else
                    {
                        consumeDecimalDigits(Position);
                        if (Position + 1 < Source.size() && Source[Position] == '.' && core::isAsciiDigit(Source[Position + 1]))
                        {
                            Floating = true;
                            ++Position;
                            consumeDecimalDigits(Position);
                        }
                        if (Position < Source.size() && (Source[Position] == 'e' || Source[Position] == 'E'))
                        {
                            Floating = true;
                            ++Position;
                            INK_RETURN_IF(!consumeExponentDigits(Position), fail<DiagnosticKind::MissingExponentDigits>(Start, detail::xidContinueEnd(Source, Position)));
                        }
                    }
                    const std::size_t TailEnd = detail::xidContinueEnd(Source, Position);
                    INK_RETURN_IF(TailEnd != Position, fail<DiagnosticKind::InvalidNumericSuffix>(Start, TailEnd));
                    emit(Floating ? TokenKind::FloatLiteral : TokenKind::IntegerLiteral, Start, Token::makeNumericFlags(Base));
                    return true;
                }

                bool scanEscape(char32_t& Value, bool& ProducesScalar)
                {
                    const std::size_t Start = Position++;
                    INK_RETURN_IF(Position == Source.size(), fail<DiagnosticKind::InvalidEscape>(Start, Position));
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
                            Value = Value * static_cast<unsigned>(core::NumericBase::Octal) + Source[Position++] - '0';
                        }
                        return Value <= UINT8_MAX || fail<DiagnosticKind::OctalEscapeOutOfRange>(Start, Position);
                    }
                    if (Character == 'x' || Character == 'u' || Character == 'U')
                    {
                        const unsigned Digits = Character == 'x' ? 2 : Character == 'u' ? 4
                                                                                        : 8;
                        Value = 0;
                        for (unsigned Count = 0; Count < Digits; ++Count)
                        {
                            const int Digit = Position < Source.size() ? digitValue(Source[Position]) : -1;
                            INK_RETURN_IF(Digit < 0, fail<DiagnosticKind::InvalidEscape>(Start, Position));
                            ++Position;
                            Value = (Value << 4U) | static_cast<char32_t>(Digit);
                        }
                        return core::isUnicodeScalarValue(Value) || fail<DiagnosticKind::InvalidUnicodeScalar>(Start, Position);
                    }
                    if (Character == 'N')
                    {
                        INK_RETURN_IF(Position == Source.size() || Source[Position] != '{', fail<DiagnosticKind::InvalidNamedEscape>(Start, Position));
                        const std::size_t NameStart = ++Position;
                        while (Position < Source.size() && Source[Position] != '}' && Source[Position] != '"' && Source[Position] != '\'' && !isNewline())
                        {
                            ++Position;
                        }
                        INK_RETURN_IF(Position == Source.size() || Source[Position] != '}' || Position == NameStart, fail<DiagnosticKind::InvalidNamedEscape>(Start, Position));
                        const std::string_view Name = Source.substr(NameStart, Position - NameStart);
                        ++Position;
                        const std::optional<char32_t> NamedValue = unicode::lookupName(Name);
                        INK_RETURN_IF(!NamedValue, fail<DiagnosticKind::UnknownUnicodeName>(Start, Position));
                        Value = *NamedValue;
                        return core::isUnicodeScalarValue(Value) || fail<DiagnosticKind::InvalidUnicodeScalar>(Start, Position);
                    }
                    // Include the whole offending scalar in the diagnostic range.
                    Position += core::decodeUtf8(Source, Position - 1).Length - 1;
                    return fail<DiagnosticKind::InvalidEscape>(Start, Position);
                }

                bool scanCharLiteral(bool Raw)
                {
                    const std::size_t Start = Position;
                    Position += Raw ? 2U : 1U;
                    std::size_t ScalarCount = 0;
                    char32_t LastScalar = 0;
                    while (Position < Source.size())
                    {
                        if (Source[Position] == '\'')
                        {
                            ++Position;
                            INK_RETURN_IF(ScalarCount != 1U, fail<DiagnosticKind::InvalidCharacterLength>(Start, Position));
                            emit(TokenKind::CharLiteral, Start, Token::makeCharFlags(Raw), static_cast<std::uint32_t>(LastScalar));
                            return true;
                        }
                        char32_t Value = 0;
                        bool ProducesScalar = true;
                        if (isNewline())
                        {
                            const std::size_t NewlineStart = Position;
                            consumeNewline();
                            return fail<DiagnosticKind::NewlineInLiteral>(NewlineStart, Position);
                        }
                        if (!Raw && Source[Position] == '\\')
                        {
                            INK_RETURN_IF(!scanEscape(Value, ProducesScalar), false);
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
                        }
                    }
                    return fail<DiagnosticKind::UnterminatedCharacter>(Start, Position);
                }

                bool scanStringLiteral(bool Raw)
                {
                    const std::size_t Start = Position;
                    Position += Raw ? 1U : 0U;
                    const bool Multiline = startsWith(MultilineDelimiter);
                    const std::size_t DelimiterLength = Multiline ? MultilineDelimiter.size() : 1U;
                    const StringMode Mode = Multiline ? (Raw ? StringMode::RawMultiline : StringMode::EscapedMultiline) : (Raw ? StringMode::RawSingleLine : StringMode::EscapedSingleLine);
                    Position += DelimiterLength;

                    const std::size_t ContentStart = Position;
                    std::size_t SegmentStart = Position;
                    bool UsesDecodedBuffer = false;
                    std::string Decoded;
                    const auto flushPending = [&](std::size_t EndOffset)
                    {
                        if (!UsesDecodedBuffer)
                        {
                            UsesDecodedBuffer = true;
                            Decoded.append(Source.data() + ContentStart, EndOffset - ContentStart);
                        }
                        else if (EndOffset > SegmentStart)
                        {
                            Decoded.append(Source.data() + SegmentStart, EndOffset - SegmentStart);
                        }
                    };

                    while (Position < Source.size())
                    {
                        const char Character = Source[Position];
                        if (Character == '"' && (!Multiline || startsWith(MultilineDelimiter)))
                        {
                            const std::size_t ContentEnd = Position;
                            Position += DelimiterLength;
                            if (UsesDecodedBuffer)
                            {
                                if (ContentEnd > SegmentStart)
                                {
                                    Decoded.append(Source.data() + SegmentStart, ContentEnd - SegmentStart);
                                }
                                emit(TokenKind::StringLiteral, Start, Token::makeStringFlags(Mode, true), Payloads.append(Decoded));
                            }
                            else
                            {
                                emit(TokenKind::StringLiteral, Start, Token::makeStringFlags(Mode, false));
                            }
                            return true;
                        }
                        if (Character == '\r' || Character == '\n')
                        {
                            if (!Multiline)
                            {
                                const std::size_t NewlineStart = Position;
                                consumeNewline();
                                return fail<DiagnosticKind::NewlineInLiteral>(NewlineStart, Position);
                            }
                            if (Character == '\n')
                            {
                                ++Position;
                                continue;
                            }
                            flushPending(Position);
                            consumeNewline();
                            Decoded.push_back('\n');
                            SegmentStart = Position;
                            continue;
                        }
                        if (!Raw && Character == '\\')
                        {
                            flushPending(Position);
                            char32_t Value = 0;
                            bool ProducesScalar = true;
                            INK_RETURN_IF(!scanEscape(Value, ProducesScalar), false);
                            if (ProducesScalar)
                            {
                                core::appendUtf8(Decoded, Value);
                            }
                            SegmentStart = Position;
                            continue;
                        }
                        ++Position;
                    }
                    return fail<DiagnosticKind::UnterminatedString>(Start, Position);
                }

                std::string_view Source;
                core::SourceId SourceIdValue;
                std::vector<Token>& Tokens;
                TokenPayloadArena& Payloads;
                core::DiagnosticEngine& Diagnostics;
                LineCommentReceiver* LineComments;
                TriviaReceiver* Trivia;
                NormalizeFn Normalize;
                std::size_t Position = 0;
        };
    } // namespace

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

    std::string_view TokenBuffer::raw(const Token& Entry) const noexcept
    {
        return core::sourceTextInRange(source(), Entry.Span);
    }

    std::string_view TokenBuffer::resolveIdentifierText(const Token& Entry, std::string_view RawText, const TokenPayloadArena* Payloads) noexcept
    {
        INK_RETURN_IF(Entry.Kind != TokenKind::Identifier, {});
        INK_RETURN_IF(Entry.hasSidePayload(), Payloads != nullptr ? Payloads->get(Entry.payloadIndex()) : std::string_view{});
        return RawText;
    }

    std::string_view TokenBuffer::resolveStringText(const Token& Entry, std::string_view RawText, const TokenPayloadArena* Payloads) noexcept
    {
        INK_RETURN_IF(Entry.Kind != TokenKind::StringLiteral, {});
        INK_RETURN_IF(Entry.hasSidePayload(), Payloads != nullptr ? Payloads->get(Entry.payloadIndex()) : std::string_view{});
        const auto Mode = Entry.stringMode();
        const bool Raw = Mode == StringMode::RawSingleLine || Mode == StringMode::RawMultiline;
        const bool Multiline = Mode == StringMode::EscapedMultiline || Mode == StringMode::RawMultiline;
        const std::size_t Suffix = Multiline ? MultilineDelimiter.size() : 1U;
        const std::size_t Prefix = Suffix + (Raw ? 1U : 0U);
        INK_RETURN_IF(RawText.size() < Prefix + Suffix, {});
        return RawText.substr(Prefix, RawText.size() - Prefix - Suffix);
    }

    std::string_view TokenBuffer::identifierText(const Token& Entry) const noexcept
    {
        return resolveIdentifierText(Entry, raw(Entry), Payloads.get());
    }

    std::string_view TokenBuffer::stringText(const Token& Entry) const noexcept
    {
        return resolveStringText(Entry, raw(Entry), Payloads.get());
    }

    std::shared_ptr<const core::SourceBuffer> TokenBuffer::registeredSource(const core::SourceManager& Sources) const noexcept
    {
        INK_RETURN_IF(Source == nullptr, {});
        auto Registered = Sources.findSource(sourceId());
        INK_RETURN_IF(Registered != Source, {});
        return Registered;
    }

    std::expected<TokenizedBuffer, core::SourceRegistrationError> tryTokenize(FrontendContext& Context, std::string Source, const TokenizeOptions& Options)
    {
        return detail::tokenizeRegisteredSource(Context, Context.sourceManager().tryAddSource("<memory>", std::move(Source)), Options);
    }

    std::expected<TokenizedBuffer, core::SourceRegistrationError> tokenizeInMemory(std::string VirtualName, std::string SourceText, const TokenizeOptions& Options)
    {
        core::SourceManager LocalSources;
        core::CollectingDiagnosticConsumer Sink;
        core::DiagnosticEngine LocalDiag(LocalSources);
        core::ScopedDiagnosticConsumer Sub(LocalDiag, Sink);
        FrontendContext LocalFrontend(LocalSources, LocalDiag);
        return detail::tokenizeRegisteredSource(LocalFrontend, LocalSources.tryAddSource(std::move(VirtualName), std::move(SourceText)), Options);
    }

    std::expected<TokenizedBuffer, core::SourceRegistrationError> detail::tokenizeRegisteredSource(FrontendContext& Context, std::expected<core::SourceId, core::SourceRegistrationError> Registered, const TokenizeOptions& Options)
    {
        INK_TRY_ASSIGN(const auto Source, std::move(Registered));
        return tokenizeSource(Context, Source, Options);
    }

    TokenizedBuffer tokenizeSource(FrontendContext& Context, core::SourceId Source, const TokenizeOptions& Options)
    {
        TokenizedBuffer Result;
        Result.Source = Context.sourceManager().findSource(Source);
        INK_REPORT_ICE_IF(Result.Source == nullptr, Context.diagnosticEngine(), DiagnosticKind::TokenizerSourceNotFound, Source, {});
        // A line table can locate diagnostics but cannot supply a token stream, even for a zero-byte source.
        INK_RETURN_IF(!Result.Source->hasSourceText(), Result);
        TokenPayloadArena Payloads;
        Result.Succeeded = Scanner<DefaultNormalizer, false>(*Result.Source, Context.diagnosticEngine(), Result.Tokens, Payloads, Options.LineComments, Options.Trivia, DefaultNormalizer{}).run(Result.Source->byteLength());
        if (!Payloads.empty())
        {
            Result.Payloads = std::make_shared<const TokenPayloadArena>(std::move(Payloads));
        }
        return Result;
    }

    void detail::scanForTesting(const core::SourceBuffer& Source, core::DiagnosticEngine& Diagnostics, std::size_t ByteLength, Normalizer& Normalize)
    {
        std::vector<Token> Tokens;
        TokenPayloadArena Payloads;
        Scanner<Normalizer&, true>(Source, Diagnostics, Tokens, Payloads, nullptr, nullptr, Normalize).run(ByteLength);
    }
} // namespace ink::frontend::tokenizer
