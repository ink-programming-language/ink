#ifndef INK_TOOLCHAIN_CLI_RESPONSE_FILE_H
#define INK_TOOLCHAIN_CLI_RESPONSE_FILE_H

#include "ink/core/diagnostic/diagnostic.h"

#include <cstddef>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::cli
{
    using ArgumentConsumer = std::function<std::expected<void, core::Diagnostic>(std::string_view)>;
    using ArgumentExpandPredicate = std::function<bool(std::string_view)>;

    class ResponseFileExpander final
    {
        public:
            using PassthroughBoundaryPredicate = std::function<bool(std::string_view)>;

            static constexpr std::size_t DefaultMaxDepth = 16U;
            static constexpr std::size_t DefaultMaxFileBytes = 4U * 1024U * 1024U;

            // The argument view passed to Consume is valid only for the duration of the callback.
            static std::expected<void, core::Diagnostic> forEachArgument(std::span<const std::string_view> RawArgs, const ArgumentConsumer& Consume, std::size_t MaxDepth = DefaultMaxDepth, const ArgumentExpandPredicate& CanExpand = {}, std::optional<std::filesystem::path> WorkingDir = std::nullopt);

            static std::expected<void, core::Diagnostic> expandInto(std::span<const std::string_view> RawArgs, std::vector<std::string>& Out, const PassthroughBoundaryPredicate& IsPassthroughBoundary = {}, std::size_t MaxDepth = DefaultMaxDepth, std::optional<std::filesystem::path> WorkingDir = std::nullopt);
            static std::expected<std::vector<std::string>, core::Diagnostic> expand(std::span<const std::string_view> RawArgs, std::size_t MaxDepth = DefaultMaxDepth, std::optional<std::filesystem::path> WorkingDir = std::nullopt);
            static std::expected<std::vector<std::string>, core::Diagnostic> expand(std::span<const std::string> RawArgs, std::size_t MaxDepth = DefaultMaxDepth, std::optional<std::filesystem::path> WorkingDir = std::nullopt);
            static std::expected<std::vector<std::string>, core::Diagnostic> expand(std::span<const std::string_view> RawArgs, const PassthroughBoundaryPredicate& IsPassthroughBoundary, std::size_t MaxDepth = DefaultMaxDepth, std::optional<std::filesystem::path> WorkingDir = std::nullopt);
            static std::expected<std::vector<std::string>, core::Diagnostic> expand(std::span<const std::string> RawArgs, const PassthroughBoundaryPredicate& IsPassthroughBoundary, std::size_t MaxDepth = DefaultMaxDepth, std::optional<std::filesystem::path> WorkingDir = std::nullopt);
    };
} // namespace ink::toolchain::cli

#endif
