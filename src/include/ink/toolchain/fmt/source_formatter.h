#ifndef INK_TOOLCHAIN_FMT_SOURCE_FORMATTER_H
#define INK_TOOLCHAIN_FMT_SOURCE_FORMATTER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/source/source_range.h"
#include "ink/core/source/text_edit.h"
#include "ink/toolchain/fmt/format_config.h"

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::fmt
{
    struct FormatResult
    {
            bool Succeeded = false;
            bool Changed = false;
            std::string FormattedUtf8;
            std::vector<core::TextEdit> Edits;
    };

    class SourceFormatter final
    {
        public:
            explicit SourceFormatter(FormatConfig Config = {});

            const FormatConfig& config() const noexcept
            {
                return Config;
            }

            static std::expected<FormatConfig, core::Diagnostic> loadConfig(std::string_view ConfigPath);
            static std::optional<std::string> discoverConfigFile(std::string_view StartPath);
            static std::string buildUnifiedDiff(std::string_view PathLabel, std::string_view Original, std::string_view Formatted);

            FormatResult formatSource(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics, core::SourceId Source, std::optional<core::SourceRange> RestrictRange = std::nullopt) const;

        private:
            FormatConfig Config;
    };
} // namespace ink::toolchain::fmt

#endif
