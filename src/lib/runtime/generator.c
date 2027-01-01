#include "task_internal.h"

// ============================================================================
// Synchronous Generator runtime helpers for std.iter
// ============================================================================

uint8_t __ink_generator_sync_next(void* Frame, const InkGeneratorDispatch* Dispatch, void* Out)
{
    if (Frame == NULL || Dispatch == NULL)
    {
        return INK_GEN_EXHAUSTED;
    }
    if (Dispatch->set_active == NULL || Dispatch->resume == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkDriverRecord* Saved = inkTaskGetCurrentDriver();
    if (Saved != NULL)
    {
        inkTaskSetCurrentDriver(NULL);
    }
    Dispatch->set_active(Frame, 1U);
    const uint8_t Status = Dispatch->resume(Frame, NULL, Out);
    Dispatch->set_active(Frame, 0U);
    if (Saved != NULL)
    {
        inkTaskSetCurrentDriver(Saved);
    }
    return Status;
}

void __ink_generator_destroy(void* Frame, const InkGeneratorDispatch* Dispatch)
{
    if (Frame == NULL || Dispatch == NULL)
    {
        return;
    }
    if (Dispatch->destroy != NULL)
    {
        inkInvokeOutsideDriver(Dispatch->destroy, Frame);
    }
}
