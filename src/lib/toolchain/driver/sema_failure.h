#ifndef INK_LIB_TOOLCHAIN_DRIVER_SEMA_FAILURE_H
#define INK_LIB_TOOLCHAIN_DRIVER_SEMA_FAILURE_H

#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/sema/driver/sema_driver.h"

#include <optional>
#include <string_view>

namespace ink::toolchain::driver
{
    // Failures outside the source diagnostic stream must bypass marker matching.
    std::optional<int> reportSemaFailure(core::DiagnosticEngine& Diagnostics, const sema::SemaCompileOutput& Output, std::string_view Triple);
} // namespace ink::toolchain::driver

#endif
