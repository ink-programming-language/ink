#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <stdalign.h>
#include <string.h>

typedef struct InkMutexState
{
        InkOsLock StateLock;
        InkOsCond StateCond;
        InkOsThreadId OwnerThread;
        uint32_t Magic;
        uint32_t Waiters;
        uint32_t CondWaiters;
        uint8_t Locked;
} InkMutexState;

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

static InkMutexState* requireValidMutexState(void* Raw)
{
    InkMutexState* M = asMutexState(Raw);
    if (M->Magic != INK_MUTEX_MAGIC)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    return M;
}

void __ink_mutex_init(void* RawMutex)
{
    InkMutexState* M = asMutexState(RawMutex);
    memset(M, 0, sizeof(*M));
    osLockInit(&M->StateLock);
    osCondInit(&M->StateCond);
    M->Magic = INK_MUTEX_MAGIC;
    M->Locked = 0U;
    M->Waiters = 0U;
    M->CondWaiters = 0U;
}

void __ink_mutex_destroy(void* RawMutex)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    osLockAcquire(&M->StateLock);
    const bool Busy = (M->Locked != 0U || M->Waiters != 0U || M->CondWaiters != 0U);
    if (!Busy)
    {
        M->Magic = 0U;
    }
    osLockRelease(&M->StateLock);
    if (Busy)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    osCondDestroy(&M->StateCond);
    osLockDestroy(&M->StateLock);
}

void __ink_mutex_lock(void* RawMutex)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    const InkOsThreadId Self = osCurrentThreadId();
    osLockAcquire(&M->StateLock);
    if (M->Locked != 0U && osThreadEq(M->OwnerThread, Self))
    {
        osLockRelease(&M->StateLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    while (M->Locked != 0U)
    {
        ++M->Waiters;
        osCondWait(&M->StateCond, &M->StateLock);
        --M->Waiters;
    }
    M->Locked = 1U;
    M->OwnerThread = Self;
    osLockRelease(&M->StateLock);
}

bool __ink_mutex_try_lock(void* RawMutex)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    const InkOsThreadId Self = osCurrentThreadId();
    bool Acquired = false;
    osLockAcquire(&M->StateLock);
    if (M->Locked == 0U)
    {
        M->Locked = 1U;
        M->OwnerThread = Self;
        Acquired = true;
    }
    osLockRelease(&M->StateLock);
    return Acquired;
}

void __ink_mutex_unlock(void* RawMutex)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    const InkOsThreadId Self = osCurrentThreadId();
    osLockAcquire(&M->StateLock);
    if (M->Locked == 0U || !osThreadEq(M->OwnerThread, Self))
    {
        osLockRelease(&M->StateLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    M->Locked = 0U;
    if (M->Waiters > 0U)
    {
        osCondSignalOne(&M->StateCond);
    }
    osLockRelease(&M->StateLock);
}

bool inkMutexCondWait(void* RawMutex, InkOsCond* Cond, bool HasTimeout, uint64_t Millis)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    const InkOsThreadId Self = osCurrentThreadId();
    osLockAcquire(&M->StateLock);
    if (M->Locked == 0U || !osThreadEq(M->OwnerThread, Self))
    {
        osLockRelease(&M->StateLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    // Release logical ownership while holding StateLock so no wakeup is lost before waiting on Cond,
    // and track CondWaiters so __ink_mutex_destroy cannot destroy StateLock while waiting.
    M->Locked = 0U;
    if (M->Waiters > 0U)
    {
        osCondSignalOne(&M->StateCond);
    }
    ++M->CondWaiters;
    bool Notified = true;
    if (HasTimeout)
    {
        Notified = osCondWaitMs(Cond, &M->StateLock, Millis);
    }
    else
    {
        osCondWait(Cond, &M->StateLock);
    }
    --M->CondWaiters;
    while (M->Locked != 0U)
    {
        ++M->Waiters;
        osCondWait(&M->StateCond, &M->StateLock);
        --M->Waiters;
    }
    M->Locked = 1U;
    M->OwnerThread = Self;
    osLockRelease(&M->StateLock);
    return Notified;
}
