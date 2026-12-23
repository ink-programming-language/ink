#ifndef INK_FRONTEND_TOKENIZER_TOKENIZER_H
#define INK_FRONTEND_TOKENIZER_TOKENIZER_H

#include "ink/core/source/source_manager.h"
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

        private:
            std::vector<LineCommentRecord> Comments;
    };

    struct TokenizeOptions
    {
            LineCommentReceiver* LineComments = nullptr;
    };

    // Both stages own their tokens and keep the original source alive. The distinct
    // result types prevent passing an unpruned stream to the parser.
    class TokenBuffer
    {
        public:
            const std::string& source() const noexcept;
            const std::string& sourceName() const noexcept;
            core::SourceId sourceId() const noexcept;
            std::string_view raw(const Token& Token) const noexcept;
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
            std::vector<Token> Tokens;
            bool Succeeded = false;
    };

    // Global encoding validation runs first. Subsequent failures retain the completed prefix without an EOF/error token.
    class TokenizedBuffer final : public TokenBuffer
    {
        public:
            const std::vector<std::size_t>& lineStarts() const noexcept;
            std::size_t lineNumber(std::size_t ByteOffset) const noexcept;

        private:
            TokenizedBuffer() = default;
            friend TokenizedBuffer tokenize(FrontendContext& Context, std::string Source, const TokenizeOptions& Options);
            friend TokenizedBuffer tokenizeSource(FrontendContext& Context, core::SourceId Source, const TokenizeOptions& Options);
    };

    TokenizedBuffer tokenize(FrontendContext& Context, std::string Source, const TokenizeOptions& Options = {});
    std::expected<TokenizedBuffer, core::SourceRegistrationError> tryTokenize(FrontendContext& Context, std::string Source, const TokenizeOptions& Options = {});
    TokenizedBuffer tokenizeSource(FrontendContext& Context, core::SourceId Source, const TokenizeOptions& Options = {});
} // namespace ink::frontend::tokenizer

#endif
