#ifndef INK_LIB_TOOLCHAIN_DRIVER_RESPONSE_FILE_H
#define INK_LIB_TOOLCHAIN_DRIVER_RESPONSE_FILE_H

#include "ink/toolchain/driver/driver_options.h"

#include <functional>

namespace ink::toolchain::driver
{
    using ArgumentConsumer = std::function<std::expected<void, core::Diagnostic>(std::string_view)>;
    using ArgumentExpandPredicate = std::function<bool(std::string_view)>;

    // The argument view is valid only for the duration of the callback.
    std::expected<void, core::Diagnostic> forEachArgument(std::span<const std::string_view> RawArgs, const ArgumentConsumer& Consume, std::size_t MaxDepth = ResponseFileExpander::DefaultMaxDepth, const ArgumentExpandPredicate& CanExpand = {}, std::optional<std::filesystem::path> WorkingDir = std::nullopt);
} // namespace ink::toolchain::driver

#endif
