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
#include <utility>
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

    // Validates un-narrowed source byte length before invoking a registration callback.
    template <typename RegisterFn>
    std::expected<core::SourceId, core::SourceRegistrationError> registerSourceIfRepresentable(std::size_t ByteLength, RegisterFn&& Register)
    {
        if (const auto Check = core::SourceManager::checkSourceLength(ByteLength); !Check.has_value())
        {
            return std::unexpected(Check.error());
        }
        return std::forward<RegisterFn>(Register)();
    }

    // Owns the source buffer and decoded values. Global encoding validation runs
    // first. Subsequent failures retain the completed prefix without an EOF/error token.
    class TokenizedBuffer
    {
        public:
            const std::string& source() const noexcept;
            const std::string& sourceName() const noexcept;
            core::SourceId sourceId() const noexcept;
            const std::vector<std::size_t>& lineStarts() const noexcept;
            std::string_view raw(const Token& Token) const noexcept;
            std::size_t lineNumber(std::size_t ByteOffset) const noexcept;
            bool isRegisteredWith(const core::SourceManager& Sources) const noexcept;

            const std::vector<Token>& tokens() const noexcept
            {
                return Tokens;
            }

            bool succeeded() const noexcept
            {
                return Succeeded;
            }

        private:
            TokenizedBuffer() = default;

            std::shared_ptr<const core::SourceBuffer> Source;
            std::vector<Token> Tokens;
            bool Succeeded = false;

            friend class Tokenizer;
            friend TokenizedBuffer tokenizeSourceWithSyntheticLengthForTesting(frontend::FrontendContext& Context, core::SourceId Source, std::size_t SyntheticByteLength, const TokenizeOptions& Options);
    };

    class Tokenizer
    {
        public:
            explicit Tokenizer(frontend::FrontendContext& Context);
            TokenizedBuffer tokenize(std::string Source, const TokenizeOptions& Options = {}) const;
            std::expected<TokenizedBuffer, core::SourceRegistrationError> tryTokenize(std::string Source, const TokenizeOptions& Options = {}) const;
            TokenizedBuffer tokenizeSource(core::SourceId Source, const TokenizeOptions& Options = {}) const;

        private:
            frontend::FrontendContext& Context;
    };

    TokenizedBuffer tokenize(frontend::FrontendContext& Context, std::string Source, const TokenizeOptions& Options = {});
    std::expected<TokenizedBuffer, core::SourceRegistrationError> tryTokenize(frontend::FrontendContext& Context, std::string Source, const TokenizeOptions& Options = {});
    TokenizedBuffer tokenizeSource(frontend::FrontendContext& Context, core::SourceId Source, const TokenizeOptions& Options = {});

    // Fault-injection hook used by isolated death tests to verify the internal INK-T0022 source-length invariant.
    TokenizedBuffer tokenizeSourceWithSyntheticLengthForTesting(frontend::FrontendContext& Context, core::SourceId Source, std::size_t SyntheticByteLength, const TokenizeOptions& Options = {});
} // namespace ink::frontend::tokenizer

#endif
