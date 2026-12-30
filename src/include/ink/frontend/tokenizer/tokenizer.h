#ifndef INK_FRONTEND_TOKENIZER_TOKENIZER_H
#define INK_FRONTEND_TOKENIZER_TOKENIZER_H

#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/token.h"

#include <cstddef>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ink::frontend::tokenizer
{
    struct LineCommentRecord
    {
            core::SourceId Source;
            core::SourceRange Span;

            bool operator==(const LineCommentRecord& Other) const noexcept = default;
    };

    class LineCommentReceiver
    {
        public:
            virtual ~LineCommentReceiver() = default;
            virtual void onLineComment(core::SourceId Source, core::SourceRange Span) = 0;
    };

    class CollectingLineCommentReceiver final : public LineCommentReceiver
    {
        public:
            void onLineComment(core::SourceId Source, core::SourceRange Span) override
            {
                Comments.push_back({Source, Span});
            }

            const std::vector<LineCommentRecord>& comments() const noexcept
            {
                return Comments;
            }

            std::vector<LineCommentRecord> takeComments() noexcept
            {
                return std::move(Comments);
            }

            void clear() noexcept
            {
                Comments.clear();
            }

        private:
            std::vector<LineCommentRecord> Comments;
    };

    enum class TriviaKind : std::uint8_t
    {
        Whitespace,
        Newline,
        LineComment,
        BlockComment,
    };

    struct TriviaToken
    {
            TriviaKind Kind = TriviaKind::Whitespace;
            core::SourceRange Span;

            bool operator==(const TriviaToken& Other) const noexcept = default;
    };

    class TriviaReceiver
    {
        public:
            virtual ~TriviaReceiver() = default;
            virtual void onTrivia(core::SourceId Source, TriviaToken Piece) = 0;
    };

    class CollectingTriviaReceiver final : public TriviaReceiver
    {
        public:
            void onTrivia(core::SourceId Source, TriviaToken Piece) override
            {
                (void)Source;
                Pieces.push_back(Piece);
            }

            const std::vector<TriviaToken>& trivia() const noexcept
            {
                return Pieces;
            }

            std::vector<TriviaToken> takeTrivia() noexcept
            {
                return std::move(Pieces);
            }

            void clear() noexcept
            {
                Pieces.clear();
            }

        private:
            std::vector<TriviaToken> Pieces;
    };

    struct TokenizeOptions
    {
            LineCommentReceiver* LineComments = nullptr;
            TriviaReceiver* Trivia = nullptr;
    };

    // Immutable side-table for decoded string literals and NFC-modified identifiers, shared across stages.
    class TokenPayloadArena final
    {
        public:
            std::uint32_t append(std::string_view Text)
            {
                const std::uint32_t Index = static_cast<std::uint32_t>(Entries.size());
                const std::size_t Offset = Bytes.size();
                Bytes.append(Text);
                Entries.push_back(Entry{Offset, Text.size()});
                return Index;
            }

            std::string_view get(std::uint32_t Index) const noexcept
            {
                INK_RETURN_IF(Index >= Entries.size(), {});
                const Entry& Item = Entries[Index];
                return std::string_view(Bytes.data() + Item.Offset, Item.Length);
            }

            bool empty() const noexcept
            {
                return Entries.empty();
            }

        private:
            struct Entry
            {
                    std::size_t Offset = 0;
                    std::size_t Length = 0;
            };

            std::string Bytes;
            std::vector<Entry> Entries;
    };

    // Both stages own their tokens and keep the original source and payload arena alive.
    // The distinct result types prevent passing an unpruned stream to the parser.
    class TokenBuffer
    {
        public:
            const std::string& source() const noexcept;
            const std::string& sourceName() const noexcept;
            core::SourceId sourceId() const noexcept;
            const core::SourceBuffer* sourceBuffer() const noexcept
            {
                return Source.get();
            }

            std::string_view raw(const Token& Token) const noexcept;
            std::string_view identifierText(const Token& Entry) const noexcept;
            std::string_view stringText(const Token& Entry) const noexcept;

            static std::string_view resolveIdentifierText(const Token& Entry, std::string_view RawText, const TokenPayloadArena* Payloads) noexcept;
            static std::string_view resolveStringText(const Token& Entry, std::string_view RawText, const TokenPayloadArena* Payloads) noexcept;

            StringMode stringMode(const Token& Entry) const noexcept
            {
                return Entry.stringMode();
            }

            core::NumericBase numericBase(const Token& Entry) const noexcept
            {
                return Entry.numericBase();
            }

            char32_t charValue(const Token& Entry) const noexcept
            {
                return Entry.charValue();
            }

            bool charIsRaw(const Token& Entry) const noexcept
            {
                return Entry.charIsRaw();
            }

            const std::shared_ptr<const TokenPayloadArena>& payloadArena() const noexcept
            {
                return Payloads;
            }

            std::shared_ptr<const core::SourceBuffer> registeredSource(const core::SourceManager& Sources) const noexcept;
            bool isRegisteredWith(const core::SourceManager& Sources) const noexcept
            {
                return registeredSource(Sources) != nullptr;
            }

            const std::vector<Token>& tokens() const noexcept
            {
                return Tokens;
            }

            bool succeeded() const noexcept
            {
                return Succeeded;
            }

        protected:
            TokenBuffer() = default;
            TokenBuffer(const TokenBuffer&) = default;
            TokenBuffer(TokenBuffer&&) noexcept = default;
            TokenBuffer& operator=(const TokenBuffer&) = default;
            TokenBuffer& operator=(TokenBuffer&&) noexcept = default;
            ~TokenBuffer() = default;

            std::shared_ptr<const core::SourceBuffer> Source;
            std::shared_ptr<const TokenPayloadArena> Payloads;
            std::vector<Token> Tokens;
            bool Succeeded = false;
    };

    // Global encoding validation runs first. Subsequent failures retain the completed prefix without an EOF/error token.
    class TokenizedBuffer final : public TokenBuffer
    {
        private:
            TokenizedBuffer() = default;
            friend TokenizedBuffer tokenizeSource(FrontendContext& Context, core::SourceId Source, const TokenizeOptions& Options);
    };

    std::expected<TokenizedBuffer, core::SourceRegistrationError> tryTokenize(FrontendContext& Context, std::string Source, const TokenizeOptions& Options = {});
    TokenizedBuffer tokenizeSource(FrontendContext& Context, core::SourceId Source, const TokenizeOptions& Options = {});
    // Tokenizes an in-memory source string using an isolated ephemeral frontend context (discarding diagnostics).
    std::expected<TokenizedBuffer, core::SourceRegistrationError> tokenizeInMemory(std::string VirtualName, std::string SourceText, const TokenizeOptions& Options = {});
} // namespace ink::frontend::tokenizer

#endif
