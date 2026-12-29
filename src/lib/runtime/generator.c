#include "task_internal.h"

// ============================================================================
// Synchronous Generator runtime helpers for std.iter
// ============================================================================

uint8_t __ink_generator_sync_next(void* Frame, const void* DispatchRaw, void* Out)
{
    if (Frame == NULL || DispatchRaw == NULL)
    {
        return INK_GEN_EXHAUSTED;
    }
    const InkGeneratorDispatch* Dispatch = (const InkGeneratorDispatch*)DispatchRaw;
    InkDriverRecord* Saved = inkTaskGetCurrentDriver();
    inkTaskSetCurrentDriver(NULL);
    Dispatch->set_active(Frame, 1U);
    const uint8_t Status = Dispatch->resume(Frame, NULL, Out);
    Dispatch->set_active(Frame, 0U);
    inkTaskSetCurrentDriver(Saved);
    return Status;
}

void __ink_generator_destroy(void* Frame, const void* DispatchRaw)
{
    if (Frame == NULL || DispatchRaw == NULL)
    {
        return;
    }
    const InkGeneratorDispatch* Dispatch = (const InkGeneratorDispatch*)DispatchRaw;
    if (Dispatch->destroy != NULL)
    {
        InkDriverRecord* Saved = inkTaskGetCurrentDriver();
        inkTaskSetCurrentDriver(NULL);
        Dispatch->destroy(Frame);
        inkTaskSetCurrentDriver(Saved);
    }
}
