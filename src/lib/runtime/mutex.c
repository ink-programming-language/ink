#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <stdalign.h>
#include <string.h>

// Fast non-recursive contract-checked mutex:
// - Uncontended lock/unlock: single atomic CAS with zero OS lock acquisitions.
// - Contended slow path: parks on SlowLock/SlowCond only when State == CONTENDED.
// - Magic is atomic and re-validated under SlowLock during destruction to prevent races.

enum
{
    INK_MUTEX_MAGIC = 0x494D5458U,
    INK_MUTEX_UNLOCKED = 0U,
    INK_MUTEX_LOCKED = 1U,
    INK_MUTEX_CONTENDED = 2U,
    INK_MUTEX_DESTROYED = 3U,
};

typedef struct InkMutexState
{
        InkAtomicU32 State;
        InkAtomicU32 Magic;
        InkAtomicU32 CondWaiters;
        uint32_t SlowWaiters;
        InkAtomicU64 OwnerTid;
        InkOsLock SlowLock;
        InkOsCond SlowCond;
} InkMutexState;

_Static_assert(sizeof(InkMutexState) <= INK_MUTEX_STORAGE_BYTES, "InkMutexState exceeds INK_MUTEX_STORAGE_BYTES");
_Static_assert(alignof(InkMutexState) <= INK_MUTEX_STORAGE_ALIGN, "InkMutexState alignment exceeds INK_MUTEX_STORAGE_ALIGN");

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
    if (inkAtomicLoadU32Acquire(&M->Magic) != INK_MUTEX_MAGIC)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    return M;
}

void __ink_mutex_init(void* RawMutex)
{
    InkMutexState* M = asMutexState(RawMutex);
    memset(M, 0, sizeof(*M));
    inkAtomicInitU32(&M->State, INK_MUTEX_UNLOCKED);
    inkAtomicInitU32(&M->CondWaiters, 0U);
    inkAtomicInitU64(&M->OwnerTid, 0ULL);
    M->SlowWaiters = 0U;
    osLockInit(&M->SlowLock);
    osCondInitPlain(&M->SlowCond);
    inkAtomicStoreU32Release(&M->Magic, INK_MUTEX_MAGIC);
}

void __ink_mutex_destroy(void* RawMutex)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    osLockAcquire(&M->SlowLock);
    uint32_t ExpectedMagic = INK_MUTEX_MAGIC;
    if (!inkAtomicCasU32AcqRel(&M->Magic, &ExpectedMagic, 0U))
    {
        osLockRelease(&M->SlowLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    uint32_t ExpectedState = INK_MUTEX_UNLOCKED;
    const bool StateIdle = inkAtomicCasU32AcqRel(&M->State, &ExpectedState, INK_MUTEX_DESTROYED);
    const bool Busy = (!StateIdle || M->SlowWaiters != 0U || inkAtomicLoadU32Acquire(&M->CondWaiters) != 0U);
    if (Busy)
    {
        if (StateIdle)
        {
            inkAtomicStoreU32Release(&M->State, INK_MUTEX_UNLOCKED);
        }
        inkAtomicStoreU32Release(&M->Magic, INK_MUTEX_MAGIC);
        osLockRelease(&M->SlowLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    osLockRelease(&M->SlowLock);
    osCondDestroy(&M->SlowCond);
    osLockDestroy(&M->SlowLock);
}

void __ink_mutex_lock(void* RawMutex)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    const uint64_t Self = osUniqueThreadId();

    // Fast path: uncontended acquire via a single atomic CAS.
    uint32_t Expected = INK_MUTEX_UNLOCKED;
    if (inkAtomicCasU32AcqRel(&M->State, &Expected, INK_MUTEX_LOCKED))
    {
        inkAtomicStoreU64Release(&M->OwnerTid, Self);
        return;
    }
    if (Expected == INK_MUTEX_DESTROYED)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    // OwnerTid is cleared to 0 before State release, so observing OwnerTid == Self proves recursion.
    if (inkAtomicLoadU64Acquire(&M->OwnerTid) == Self)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }

    // Brief adaptive spin before parking on SlowLock/SlowCond.
    for (unsigned Spin = 0U; Spin < 32U; ++Spin)
    {
        inkCpuRelax();
        Expected = INK_MUTEX_UNLOCKED;
        if (inkAtomicCasU32AcqRel(&M->State, &Expected, INK_MUTEX_LOCKED))
        {
            inkAtomicStoreU64Release(&M->OwnerTid, Self);
            return;
        }
        if (Expected == INK_MUTEX_CONTENDED)
        {
            break;
        }
        if (Expected == INK_MUTEX_DESTROYED)
        {
            __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
        }
    }

    // Contended slow path.
    osLockAcquire(&M->SlowLock);
    if (inkAtomicLoadU32Acquire(&M->Magic) != INK_MUTEX_MAGIC)
    {
        osLockRelease(&M->SlowLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (inkAtomicLoadU64Acquire(&M->OwnerTid) == Self)
    {
        osLockRelease(&M->SlowLock);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    for (;;)
    {
        uint32_t Cur = inkAtomicLoadU32Acquire(&M->State);
        if (Cur == INK_MUTEX_DESTROYED)
        {
            osLockRelease(&M->SlowLock);
            __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
        }
        if (Cur == INK_MUTEX_UNLOCKED)
        {
            const uint32_t Desired = M->SlowWaiters > 0U ? INK_MUTEX_CONTENDED : INK_MUTEX_LOCKED;
            if (inkAtomicCasU32AcqRel(&M->State, &Cur, Desired))
            {
                inkAtomicStoreU64Release(&M->OwnerTid, Self);
                osLockRelease(&M->SlowLock);
                return;
            }
            continue;
        }
        if (Cur == INK_MUTEX_LOCKED)
        {
            if (!inkAtomicCasU32AcqRel(&M->State, &Cur, INK_MUTEX_CONTENDED))
            {
                continue;
            }
        }
        ++M->SlowWaiters;
        osCondWait(&M->SlowCond, &M->SlowLock);
        --M->SlowWaiters;
    }
}

bool __ink_mutex_try_lock(void* RawMutex)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    const uint64_t Self = osUniqueThreadId();
    uint32_t Expected = INK_MUTEX_UNLOCKED;
    if (inkAtomicCasU32AcqRel(&M->State, &Expected, INK_MUTEX_LOCKED))
    {
        inkAtomicStoreU64Release(&M->OwnerTid, Self);
        return true;
    }
    if (Expected == INK_MUTEX_DESTROYED)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    return false;
}

void __ink_mutex_unlock(void* RawMutex)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    const uint64_t Self = osUniqueThreadId();
    const uint32_t CurState = inkAtomicLoadU32Acquire(&M->State);
    if ((CurState != INK_MUTEX_LOCKED && CurState != INK_MUTEX_CONTENDED) || inkAtomicLoadU64Acquire(&M->OwnerTid) != Self)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    inkAtomicStoreU64Release(&M->OwnerTid, 0ULL);

    // Fast path: uncontended release via a single atomic CAS.
    uint32_t Expected = INK_MUTEX_LOCKED;
    if (inkAtomicCasU32AcqRel(&M->State, &Expected, INK_MUTEX_UNLOCKED))
    {
        return;
    }

    // Slow path: waiters exist (State == INK_MUTEX_CONTENDED).
    // Signal SlowCond BEFORE releasing SlowLock so a handoff thread that acquires the mutex
    // and destroys it (which acquires SlowLock) cannot destroy SlowCond before signal completes.
    osLockAcquire(&M->SlowLock);
    inkAtomicStoreU32Release(&M->State, INK_MUTEX_UNLOCKED);
    if (M->SlowWaiters > 0U)
    {
        osCondSignalOne(&M->SlowCond);
    }
    osLockRelease(&M->SlowLock);
}

bool inkMutexCondWait(void* RawMutex, InkCondvarState* Cv, bool HasTimeout, uint64_t Nanos)
{
    InkMutexState* M = requireValidMutexState(RawMutex);
    if (Cv == NULL || inkAtomicLoadU32Acquire(&Cv->Magic) != INK_CONDVAR_MAGIC)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    const uint64_t Self = osUniqueThreadId();
    const uint32_t CurState = inkAtomicLoadU32Acquire(&M->State);
    if ((CurState != INK_MUTEX_LOCKED && CurState != INK_MUTEX_CONTENDED) || inkAtomicLoadU64Acquire(&M->OwnerTid) != Self)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }

    // Track CondWaiters so __ink_mutex_destroy traps if invoked while sleeping on Cv.
    inkAtomicFetchAddU32AcqRel(&M->CondWaiters, 1U);

    // Acquire Cv->Lock BEFORE releasing M so any subsequent notifier (after acquiring M)
    // observes Waiters >= 1 and synchronizes on Cv->Lock before calling osCondSignal*.
    osLockAcquire(&Cv->Lock);
    inkAtomicFetchAddU32SeqCst(&Cv->Waiters, 1U);
    __ink_mutex_unlock(RawMutex);

    bool Notified = true;
    if (HasTimeout)
    {
        Notified = osCondWaitNs(&Cv->Cond, &Cv->Lock, Nanos);
    }
    else
    {
        osCondWait(&Cv->Cond, &Cv->Lock);
    }

    inkAtomicFetchSubU32AcqRel(&Cv->Waiters, 1U);
    osLockRelease(&Cv->Lock);

    __ink_mutex_lock(RawMutex);
    inkAtomicFetchSubU32AcqRel(&M->CondWaiters, 1U);
    return Notified;
}
