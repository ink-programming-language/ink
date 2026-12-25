#include "ink/toolchain/driver/driver_options.h"

namespace ink::test::standalone
{
    bool verifyDriverOptionsHeaderStandalone() noexcept
    {
        return toolchain::driver::parseCrateType("exe").has_value();
    }
} // namespace ink::test::standalone
