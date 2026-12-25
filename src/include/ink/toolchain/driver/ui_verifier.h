#ifndef INK_TOOLCHAIN_DRIVER_UI_VERIFIER_H
#define INK_TOOLCHAIN_DRIVER_UI_VERIFIER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/tokenizer/tokenizer.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ink::toolchain::driver
{
    struct ExpectedDiagnosticSpec
    {
            core::SourceId Source;
            core::SourceRange PrimaryRange;
            core::DiagnosticSeverity Severity = core::DiagnosticSeverity::Error;
            std::string ExpectedCode;
            std::optional<std::string> MessageSubstring;
            core::SourceRange MarkerSpan;
    };

    struct UiVerifyResult
    {
            bool Passed = false;
            std::vector<ExpectedDiagnosticSpec> Expectations;
            std::vector<core::Diagnostic> VerificationErrors;
    };

    class UiDiagnosticVerifier final
    {
        public:
            static std::vector<ExpectedDiagnosticSpec> parseExpectations(core::SourceId Source, std::span<const frontend::tokenizer::LineCommentRecord> LineComments, const core::SourceManager& Sources, std::vector<core::Diagnostic>& OutErrors);
            static UiVerifyResult verify(std::span<const ExpectedDiagnosticSpec> Expected, std::span<const core::Diagnostic> Actual, const core::SourceManager& Sources);
    };
} // namespace ink::toolchain::driver

#endif
