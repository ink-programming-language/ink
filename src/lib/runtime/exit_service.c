#include "ink/runtime/runtime.h"

#include <stdlib.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef DWORD InkThreadId;
static SRWLOCK ExitLock = SRWLOCK_INIT;
static CONDITION_VARIABLE ExitCond = CONDITION_VARIABLE_INIT;

static InkThreadId currentThreadId(void)
{
    return GetCurrentThreadId();
}

static bool threadIdsEqual(InkThreadId Left, InkThreadId Right)
{
    return Left == Right;
}

static void lockExit(void)
{
    AcquireSRWLockExclusive(&ExitLock);
}

static void unlockExit(void)
{
    ReleaseSRWLockExclusive(&ExitLock);
}

static void waitExitDrain(void)
{
    SleepConditionVariableSRW(&ExitCond, &ExitLock, INFINITE, 0);
}

static void broadcastExitDrain(void)
{
    WakeAllConditionVariable(&ExitCond);
}
#else
#include <pthread.h>
typedef pthread_t InkThreadId;
static pthread_mutex_t ExitLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ExitCond = PTHREAD_COND_INITIALIZER;

static InkThreadId currentThreadId(void)
{
    return pthread_self();
}

static bool threadIdsEqual(InkThreadId Left, InkThreadId Right)
{
    return pthread_equal(Left, Right) != 0;
}

static void lockExit(void)
{
    pthread_mutex_lock(&ExitLock);
}

static void unlockExit(void)
{
    pthread_mutex_unlock(&ExitLock);
}

static void waitExitDrain(void)
{
    pthread_cond_wait(&ExitCond, &ExitLock);
}

static void broadcastExitDrain(void)
{
    pthread_cond_broadcast(&ExitCond);
}
#endif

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
static InkThreadId DrainerThread;

static void (*HostPreDrainFn)(void*) = NULL;
static void (*HostPostDrainFn)(void*) = NULL;
static void* HostUserData = NULL;

static void atexitDrainCallback(void)
{
    __ink_exit_service_drain();
}

void __ink_exit_service_set_host_hooks(void (*PreDrainFn)(void*), void (*PostDrainFn)(void*), void* UserData)
{
    lockExit();
    HostPreDrainFn = PreDrainFn;
    HostPostDrainFn = PostDrainFn;
    HostUserData = UserData;
    if (!AtexitRegistered && (PreDrainFn != NULL || PostDrainFn != NULL))
    {
        if (atexit(atexitDrainCallback) == 0)
        {
            AtexitRegistered = true;
        }
    }
    unlockExit();
}

bool __ink_exit_service_is_draining(void)
{
    lockExit();
    const bool Draining = (ExitState != INK_EXIT_OPEN);
    unlockExit();
    return Draining;
}

void __ink_exit_service_drain(void)
{
    const InkThreadId Self = currentThreadId();
    void (*PreDrain)(void*) = NULL;
    void (*PostDrain)(void*) = NULL;
    void* UserData = NULL;

    lockExit();
    if (ExitState == INK_EXIT_DRAINED)
    {
        unlockExit();
        return;
    }
    if (ExitState == INK_EXIT_DRAINING)
    {
        if (HasDrainerThread && threadIdsEqual(DrainerThread, Self))
        {
            unlockExit();
            return;
        }
        while (ExitState != INK_EXIT_DRAINED)
        {
            waitExitDrain();
        }
        unlockExit();
        return;
    }
    ExitState = INK_EXIT_DRAINING;
    HasDrainerThread = true;
    DrainerThread = Self;
    PreDrain = HostPreDrainFn;
    PostDrain = HostPostDrainFn;
    UserData = HostUserData;
    unlockExit();

    if (PreDrain != NULL)
    {
        PreDrain(UserData);
    }

    for (;;)
    {
        lockExit();
        InkExitEntry* Entry = ExitHead;
        if (Entry == NULL)
        {
            unlockExit();
            break;
        }
        ExitHead = Entry->Previous;
        unlockExit();
        Entry->Drop(Entry->Object);
        free(Entry);
    }

    if (PostDrain != NULL)
    {
        PostDrain(UserData);
    }

    lockExit();
    HostPreDrainFn = NULL;
    HostPostDrainFn = NULL;
    HostUserData = NULL;
    HasDrainerThread = false;
    ExitState = INK_EXIT_DRAINED;
    broadcastExitDrain();
    unlockExit();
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
    lockExit();
    if (ExitState != INK_EXIT_OPEN)
    {
        unlockExit();
        free(Entry);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!AtexitRegistered)
    {
        if (atexit(atexitDrainCallback) != 0)
        {
            unlockExit();
            free(Entry);
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        AtexitRegistered = true;
    }
    Entry->Previous = ExitHead;
    Entry->Object = Object;
    Entry->Drop = Drop;
    ExitHead = Entry;
    unlockExit();
}
