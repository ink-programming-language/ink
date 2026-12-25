#include "ink/codegen/codegen_options.h"

namespace ink::test::standalone
{
    int verifyCodegenOptionsHeaderStandalone() noexcept
    {
        return static_cast<int>(codegen::CodeGenOptLevel::O2) + static_cast<int>(codegen::DebugInfoLevel::None);
    }
} // namespace ink::test::standalone
