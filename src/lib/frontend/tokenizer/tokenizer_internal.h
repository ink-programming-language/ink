#ifndef INK_LIB_FRONTEND_TOKENIZER_TOKENIZER_INTERNAL_H
#define INK_LIB_FRONTEND_TOKENIZER_TOKENIZER_INTERNAL_H

#include "ink/frontend/tokenizer/tokenizer.h"

namespace ink::frontend::tokenizer::detail
{
    using Normalizer = bool(std::string_view, std::string&);

    std::size_t xidContinueEnd(std::string_view Text, std::size_t Offset) noexcept;

    // Accept the registration result separately so oversized sources need no backing allocation in boundary tests.
    std::expected<TokenizedBuffer, core::SourceRegistrationError> tokenizeRegisteredSource(FrontendContext& Context, std::expected<core::SourceId, core::SourceRegistrationError> Registered, const TokenizeOptions& Options);

    // Only isolated tests replace the external normalization operation or the checked source length.
    void scanForTesting(const core::SourceBuffer& Source, core::DiagnosticEngine& Diagnostics, std::size_t ByteLength, Normalizer& Normalize);
} // namespace ink::frontend::tokenizer::detail

#endif
