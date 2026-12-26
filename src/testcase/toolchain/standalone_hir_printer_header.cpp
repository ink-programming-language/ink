#include "ink/toolchain/inspect/hir_printer.h"

namespace ink::test::standalone
{
    bool verifyHirPrinterHeaderStandalone() noexcept
    {
        const toolchain::inspect::HirPrintOptions Opts;
        return Opts.IncludeLocalSlots && Opts.IncludeCleanupScopes && !Opts.IncludeSpans;
    }
} // namespace ink::test::standalone
