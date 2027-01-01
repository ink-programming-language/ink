#include "os_sync.h"

// Kept in a minimal translation unit so synchronous generators (generator.c) do not
// pull in the async LocalExecutor object when statically linking.
struct InkDriverRecord;

static INK_THREAD_LOCAL struct InkDriverRecord* CurrentDriver = NULL;

struct InkDriverRecord* inkTaskGetCurrentDriver(void)
{
    return CurrentDriver;
}

void inkTaskSetCurrentDriver(struct InkDriverRecord* Driver)
{
    CurrentDriver = Driver;
}

void* __ink_current_driver(void)
{
    return CurrentDriver;
}
