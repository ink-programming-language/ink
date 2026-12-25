#include "ink/toolchain/driver/driver_options.h"

namespace ink::test::standalone
{
    bool verifyDriverOptionsHeaderStandalone() noexcept
    {
        return toolchain::driver::parseCrateType("bin").has_value() && toolchain::driver::parseCrateType("lib").has_value() && toolchain::driver::parseEmitKind("inkmeta").has_value();
    }
} // namespace ink::test::standalone
