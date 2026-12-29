#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <stdlib.h>

static InkOsLock ExitLock = INK_OS_LOCK_INIT;
static InkOsCond ExitCond = INK_OS_COND_INIT;

typedef struct InkExitEntry
{
        struct InkExitEntry* Previous;
        void* Object;
        void (*Drop)(void*);
} InkExitEntry;

enum InkExitState
{
    INK_EXIT_OPEN = 0,
    INK_EXIT_DRAINING = 1,
    INK_EXIT_DRAINED = 2,
};

static InkExitEntry* ExitHead = NULL;
static enum InkExitState ExitState = INK_EXIT_OPEN;
static bool AtexitRegistered = false;
static bool HasDrainerThread = false;
static InkOsThreadId DrainerThread;

static void (*HostPreDrainFn)(void*) = NULL;
static void (*HostPostDrainFn)(void*) = NULL;
static void* HostUserData = NULL;

static void atexitDrainCallback(void)
{
    __ink_exit_service_drain();
}

void __ink_exit_service_set_host_hooks(void (*PreDrainFn)(void*), void (*PostDrainFn)(void*), void* UserData)
{
    osLockAcquire(&ExitLock);
    HostPreDrainFn = PreDrainFn;
    HostPostDrainFn = PostDrainFn;
    HostUserData = UserData;
    if (!AtexitRegistered && (PreDrainFn != NULL || PostDrainFn != NULL))
    {
        if (atexit(atexitDrainCallback) != 0)
        {
            osLockRelease(&ExitLock);
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        AtexitRegistered = true;
    }
    osLockRelease(&ExitLock);
}

bool __ink_exit_service_is_draining(void)
{
    osLockAcquire(&ExitLock);
    const bool Draining = (ExitState != INK_EXIT_OPEN);
    osLockRelease(&ExitLock);
    return Draining;
}

void __ink_exit_service_drain(void)
{
    const InkOsThreadId Self = osCurrentThreadId();
    void (*PreDrain)(void*) = NULL;
    void (*PostDrain)(void*) = NULL;
    void* UserData = NULL;

    osLockAcquire(&ExitLock);
    if (ExitState == INK_EXIT_DRAINED)
    {
        osLockRelease(&ExitLock);
        return;
    }
    if (ExitState == INK_EXIT_DRAINING)
    {
        if (HasDrainerThread && osThreadEq(DrainerThread, Self))
        {
            osLockRelease(&ExitLock);
            return;
        }
        while (ExitState != INK_EXIT_DRAINED)
        {
            osCondWait(&ExitCond, &ExitLock);
        }
        osLockRelease(&ExitLock);
        return;
    }
    ExitState = INK_EXIT_DRAINING;
    HasDrainerThread = true;
    DrainerThread = Self;
    PreDrain = HostPreDrainFn;
    PostDrain = HostPostDrainFn;
    UserData = HostUserData;
    osLockRelease(&ExitLock);

    if (PreDrain != NULL)
    {
        PreDrain(UserData);
    }

    for (;;)
    {
        osLockAcquire(&ExitLock);
        InkExitEntry* Entry = ExitHead;
        if (Entry == NULL)
        {
            osLockRelease(&ExitLock);
            break;
        }
        ExitHead = Entry->Previous;
        osLockRelease(&ExitLock);
        Entry->Drop(Entry->Object);
        free(Entry);
    }

    if (PostDrain != NULL)
    {
        PostDrain(UserData);
    }

    osLockAcquire(&ExitLock);
    HostPreDrainFn = NULL;
    HostPostDrainFn = NULL;
    HostUserData = NULL;
    HasDrainerThread = false;
    ExitState = INK_EXIT_DRAINED;
    osCondSignalAll(&ExitCond);
    osLockRelease(&ExitLock);
}

void __ink_register_global_dtor(void* Object, void (*Drop)(void*))
{
    if (Drop == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkExitEntry* Entry = (InkExitEntry*)malloc(sizeof(*Entry));
    if (Entry == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    osLockAcquire(&ExitLock);
    if (ExitState != INK_EXIT_OPEN)
    {
        osLockRelease(&ExitLock);
        free(Entry);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!AtexitRegistered)
    {
        if (atexit(atexitDrainCallback) != 0)
        {
            osLockRelease(&ExitLock);
            free(Entry);
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        AtexitRegistered = true;
    }
    Entry->Previous = ExitHead;
    Entry->Object = Object;
    Entry->Drop = Drop;
    ExitHead = Entry;
    osLockRelease(&ExitLock);
}
