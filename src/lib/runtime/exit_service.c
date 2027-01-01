#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <stdlib.h>

static InkOsLock ExitLock = INK_OS_LOCK_INIT;
static InkOsCond ExitCond = INK_OS_COND_INIT;
static InkOsOnce AtexitOnce = INK_OS_ONCE_INIT;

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
static uint64_t ExitDrainEpoch = 0ULL;
static bool HasDrainerThread = false;
static InkOsThreadId DrainerThread;

static void (*HostPreDrainFn)(void*) = NULL;
static void (*HostPostDrainFn)(void*) = NULL;
static void* HostUserData = NULL;

typedef struct InkLateCleanupEntry
{
        struct InkLateCleanupEntry* Next;
        void (*Fn)(void);
} InkLateCleanupEntry;

static InkLateCleanupEntry* LateCleanupHead = NULL;

static void atexitDrainCallback(void)
{
    __ink_exit_service_drain();
    for (;;)
    {
        osLockAcquire(&ExitLock);
        InkLateCleanupEntry* Entry = LateCleanupHead;
        if (Entry == NULL)
        {
            osLockRelease(&ExitLock);
            break;
        }
        LateCleanupHead = Entry->Next;
        osLockRelease(&ExitLock);
        Entry->Fn();
        free(Entry);
    }
}

static void registerAtexitOnce(void)
{
    if (atexit(atexitDrainCallback) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
}

void inkExitRegisterLateCleanup(void (*Fn)(void))
{
    if (Fn == NULL)
    {
        return;
    }
    osCallOnce(&AtexitOnce, registerAtexitOnce);
    InkLateCleanupEntry* Entry = (InkLateCleanupEntry*)malloc(sizeof(*Entry));
    if (Entry == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    osLockAcquire(&ExitLock);
    Entry->Next = LateCleanupHead;
    Entry->Fn = Fn;
    LateCleanupHead = Entry;
    osLockRelease(&ExitLock);
}

void __ink_exit_service_set_host_hooks(void (*PreDrainFn)(void*), void (*PostDrainFn)(void*), void* UserData)
{
    if (PreDrainFn != NULL || PostDrainFn != NULL)
    {
        // Register outside ExitLock to avoid AB-BA lock inversion with CRT atexit lock.
        osCallOnce(&AtexitOnce, registerAtexitOnce);
    }
    osLockAcquire(&ExitLock);
    if (ExitState != INK_EXIT_OPEN)
    {
        // Clearing hooks after drain is a benign no-op; installing new hooks during/after drain is invalid.
        if (PreDrainFn != NULL || PostDrainFn != NULL)
        {
            osLockRelease(&ExitLock);
            __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
        }
        osLockRelease(&ExitLock);
        return;
    }
    HostPreDrainFn = PreDrainFn;
    HostPostDrainFn = PostDrainFn;
    HostUserData = UserData;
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
        const uint64_t TargetEpoch = ExitDrainEpoch;
        while (ExitState == INK_EXIT_DRAINING && ExitDrainEpoch == TargetEpoch)
        {
            osCondWait(&ExitCond, &ExitLock);
        }
        osLockRelease(&ExitLock);
        return;
    }
    ExitState = INK_EXIT_DRAINING;
    ++ExitDrainEpoch;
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

void __ink_exit_service_reset(void)
{
    osLockAcquire(&ExitLock);
    if (ExitState == INK_EXIT_DRAINED && ExitHead == NULL)
    {
        ExitState = INK_EXIT_OPEN;
    }
    osLockRelease(&ExitLock);
}

void __ink_register_global_dtor(void* Object, void (*Drop)(void*))
{
    if (Drop == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    // Register outside ExitLock to avoid AB-BA lock inversion with CRT atexit lock.
    osCallOnce(&AtexitOnce, registerAtexitOnce);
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
    Entry->Previous = ExitHead;
    Entry->Object = Object;
    Entry->Drop = Drop;
    ExitHead = Entry;
    osLockRelease(&ExitLock);
}
