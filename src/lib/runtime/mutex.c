#include "ink/runtime/runtime.h"

#include <stdalign.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef struct InkMutexState
{
        SRWLOCK StateLock;
        CONDITION_VARIABLE StateCond;
        DWORD OwnerThread;
        uint32_t Magic;
        uint32_t Waiters;
        uint8_t Locked;
} InkMutexState;

typedef DWORD InkMutexThreadId;

static InkMutexThreadId currentMutexThread(void)
{
    return GetCurrentThreadId();
}

static bool sameMutexThread(InkMutexThreadId Left, InkMutexThreadId Right)
{
    return Left == Right;
}
#else
#include <pthread.h>

typedef struct InkMutexState
{
        pthread_mutex_t StateLock;
        pthread_cond_t StateCond;
        pthread_t OwnerThread;
        uint32_t Magic;
        uint32_t Waiters;
        uint8_t Locked;
} InkMutexState;

typedef pthread_t InkMutexThreadId;

static InkMutexThreadId currentMutexThread(void)
{
    return pthread_self();
}

static bool sameMutexThread(InkMutexThreadId Left, InkMutexThreadId Right)
{
    return pthread_equal(Left, Right) != 0;
}
#endif

_Static_assert(sizeof(InkMutexState) <= INK_MUTEX_STORAGE_BYTES, "InkMutexState exceeds INK_MUTEX_STORAGE_BYTES");
_Static_assert(alignof(InkMutexState) <= INK_MUTEX_STORAGE_ALIGN, "InkMutexState alignment exceeds INK_MUTEX_STORAGE_ALIGN");

enum
{
    INK_MUTEX_MAGIC = 0x494D5458U,
};

static InkMutexState* asMutexState(void* Raw)
{
    if (Raw == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    return (InkMutexState*)Raw;
}

void __ink_mutex_init(void* RawMutex)
{
    InkMutexState* M = asMutexState(RawMutex);
    memset(M, 0, sizeof(*M));
#if defined(_WIN32)
    InitializeSRWLock(&M->StateLock);
    InitializeConditionVariable(&M->StateCond);
#else
    if (pthread_mutex_init(&M->StateLock, NULL) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    if (pthread_cond_init(&M->StateCond, NULL) != 0)
    {
        pthread_mutex_destroy(&M->StateLock);
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
#endif
    M->Magic = INK_MUTEX_MAGIC;
    M->Locked = 0U;
    M->Waiters = 0U;
}

void __ink_mutex_destroy(void* RawMutex)
{
    InkMutexState* M = asMutexState(RawMutex);
    if (M->Magic != INK_MUTEX_MAGIC)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#if defined(_WIN32)
    AcquireSRWLockExclusive(&M->StateLock);
    const bool Busy = (M->Locked != 0U || M->Waiters != 0U);
    if (!Busy)
    {
        M->Magic = 0U;
    }
    ReleaseSRWLockExclusive(&M->StateLock);
    if (Busy)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#else
    pthread_mutex_lock(&M->StateLock);
    const bool Busy = (M->Locked != 0U || M->Waiters != 0U);
    if (!Busy)
    {
        M->Magic = 0U;
    }
    pthread_mutex_unlock(&M->StateLock);
    if (Busy)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    pthread_cond_destroy(&M->StateCond);
    pthread_mutex_destroy(&M->StateLock);
#endif
}

void __ink_mutex_lock(void* RawMutex)
{
    InkMutexState* M = asMutexState(RawMutex);
    if (M->Magic != INK_MUTEX_MAGIC)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    const InkMutexThreadId Self = currentMutexThread();
#if defined(_WIN32)
    AcquireSRWLockExclusive(&M->StateLock);
    if (M->Locked != 0U && sameMutexThread(M->OwnerThread, Self))
    {
        ReleaseSRWLockExclusive(&M->StateLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    while (M->Locked != 0U)
    {
        ++M->Waiters;
        SleepConditionVariableSRW(&M->StateCond, &M->StateLock, INFINITE, 0);
        --M->Waiters;
    }
    M->Locked = 1U;
    M->OwnerThread = Self;
    ReleaseSRWLockExclusive(&M->StateLock);
#else
    pthread_mutex_lock(&M->StateLock);
    if (M->Locked != 0U && sameMutexThread(M->OwnerThread, Self))
    {
        pthread_mutex_unlock(&M->StateLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    while (M->Locked != 0U)
    {
        ++M->Waiters;
        pthread_cond_wait(&M->StateCond, &M->StateLock);
        --M->Waiters;
    }
    M->Locked = 1U;
    M->OwnerThread = Self;
    pthread_mutex_unlock(&M->StateLock);
#endif
}

bool __ink_mutex_try_lock(void* RawMutex)
{
    InkMutexState* M = asMutexState(RawMutex);
    if (M->Magic != INK_MUTEX_MAGIC)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    const InkMutexThreadId Self = currentMutexThread();
    bool Acquired = false;
#if defined(_WIN32)
    AcquireSRWLockExclusive(&M->StateLock);
    if (M->Locked == 0U)
    {
        M->Locked = 1U;
        M->OwnerThread = Self;
        Acquired = true;
    }
    ReleaseSRWLockExclusive(&M->StateLock);
#else
    pthread_mutex_lock(&M->StateLock);
    if (M->Locked == 0U)
    {
        M->Locked = 1U;
        M->OwnerThread = Self;
        Acquired = true;
    }
    pthread_mutex_unlock(&M->StateLock);
#endif
    return Acquired;
}

void __ink_mutex_unlock(void* RawMutex)
{
    InkMutexState* M = asMutexState(RawMutex);
    if (M->Magic != INK_MUTEX_MAGIC)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    const InkMutexThreadId Self = currentMutexThread();
#if defined(_WIN32)
    AcquireSRWLockExclusive(&M->StateLock);
    if (M->Locked == 0U || !sameMutexThread(M->OwnerThread, Self))
    {
        ReleaseSRWLockExclusive(&M->StateLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    M->Locked = 0U;
    if (M->Waiters > 0U)
    {
        WakeConditionVariable(&M->StateCond);
    }
    ReleaseSRWLockExclusive(&M->StateLock);
#else
    pthread_mutex_lock(&M->StateLock);
    if (M->Locked == 0U || !sameMutexThread(M->OwnerThread, Self))
    {
        pthread_mutex_unlock(&M->StateLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    M->Locked = 0U;
    if (M->Waiters > 0U)
    {
        pthread_cond_signal(&M->StateCond);
    }
    pthread_mutex_unlock(&M->StateLock);
#endif
}
