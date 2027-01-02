#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_internal.h"

#include <stdalign.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <pthread.h>
#include <sched.h>
#endif

// Single allocation combining thread entry trampoline parameters and OS thread handle.
typedef struct InkThreadRecord
{
        InkOsThread OsHandle;
        void (*Entry)(void*);
        void* Arg;
        InkAtomicU32 RefCount;
} InkThreadRecord;

static void releaseThreadRecord(InkThreadRecord* Rec)
{
    if (inkAtomicFetchSubU32AcqRel(&Rec->RefCount, 1U) == 1U)
    {
        free(Rec);
    }
}

static INK_OS_THREAD_RETURN inkThreadTrampoline(INK_OS_THREAD_ARG Raw)
{
    InkThreadRecord* Rec = (InkThreadRecord*)Raw;
    void (*Entry)(void*) = Rec->Entry;
    void* Arg = Rec->Arg;
    releaseThreadRecord(Rec);
    Entry(Arg);
    return INK_OS_THREAD_RETVAL;
}

void* __ink_thread_spawn(void (*Entry)(void*), void* Arg, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Entry == NULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    InkThreadRecord* Rec = (InkThreadRecord*)calloc(1U, sizeof(InkThreadRecord));
    if (Rec == NULL)
    {
        palSetErr(OutErr, INK_OS_ENOMEM);
        return NULL;
    }
    Rec->Entry = Entry;
    Rec->Arg = Arg;
    // RefCount = 2: one held by the caller handle, one held by the spawned thread until trampoline extracts args.
    inkAtomicInitU32(&Rec->RefCount, 2U);
    const int32_t Err = osThreadCreate(&Rec->OsHandle, inkThreadTrampoline, Rec);
    if (Err != 0)
    {
        free(Rec);
        palSetErr(OutErr, Err);
        return NULL;
    }
    return Rec;
}

int32_t __ink_thread_join(void* HandleRaw)
{
    if (HandleRaw == NULL)
    {
        return INK_OS_EINVAL;
    }
    InkThreadRecord* Rec = (InkThreadRecord*)HandleRaw;
    const int32_t Err = osThreadJoin(Rec->OsHandle);
    releaseThreadRecord(Rec);
    return Err;
}

void __ink_thread_detach(void* HandleRaw)
{
    if (HandleRaw == NULL)
    {
        return;
    }
    InkThreadRecord* Rec = (InkThreadRecord*)HandleRaw;
    osThreadDetach(Rec->OsHandle);
    releaseThreadRecord(Rec);
}

uint64_t __ink_thread_current_id(void)
{
    return osUniqueThreadId();
}

void __ink_thread_yield(void)
{
#if defined(_WIN32)
    SwitchToThread();
#else
    sched_yield();
#endif
}

// ============================================================================
// RwLock (supports both zero-alloc inline storage and heap-allocated C API)
// ============================================================================

enum
{
    INK_RWLOCK_MAGIC = 0x4952574CU,
};

typedef struct InkRwLock
{
#if defined(_WIN32)
        SRWLOCK Lock;
#else
        pthread_rwlock_t Lock;
#endif
        InkAtomicU32 Magic;
        InkAtomicU32 WriteLocked;
        InkAtomicU32 ReaderCount;
        InkAtomicU64 WriterTid;
} InkRwLock;

_Static_assert(sizeof(InkRwLock) <= INK_RWLOCK_STORAGE_BYTES, "InkRwLock exceeds INK_RWLOCK_STORAGE_BYTES");
_Static_assert(alignof(InkRwLock) <= INK_RWLOCK_STORAGE_ALIGN, "InkRwLock alignment exceeds INK_RWLOCK_STORAGE_ALIGN");

static InkRwLock* requireRwLock(void* RwRaw)
{
    if (RwRaw == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    InkRwLock* Rw = (InkRwLock*)RwRaw;
    if (inkAtomicLoadU32Acquire(&Rw->Magic) != INK_RWLOCK_MAGIC)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    return Rw;
}

void __ink_rwlock_init(void* RawRw)
{
    if (RawRw == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    InkRwLock* Rw = (InkRwLock*)RawRw;
    memset(Rw, 0, sizeof(*Rw));
#if defined(_WIN32)
    InitializeSRWLock(&Rw->Lock);
#else
    if (pthread_rwlock_init(&Rw->Lock, NULL) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
#endif
    inkAtomicInitU32(&Rw->WriteLocked, 0U);
    inkAtomicInitU32(&Rw->ReaderCount, 0U);
    inkAtomicInitU64(&Rw->WriterTid, 0ULL);
    inkAtomicStoreU32Release(&Rw->Magic, INK_RWLOCK_MAGIC);
}

void __ink_rwlock_destroy_inline(void* RawRw)
{
    if (RawRw == NULL)
    {
        return;
    }
    InkRwLock* Rw = (InkRwLock*)RawRw;
    uint32_t Expected = INK_RWLOCK_MAGIC;
    if (!inkAtomicCasU32AcqRel(&Rw->Magic, &Expected, 0U))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#if defined(_WIN32)
    // Atomically verify zero active readers/writers without adding any atomic RMW on read_lock/unlock.
    if (TryAcquireSRWLockExclusive(&Rw->Lock) == 0)
    {
        inkAtomicStoreU32Release(&Rw->Magic, INK_RWLOCK_MAGIC);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    ReleaseSRWLockExclusive(&Rw->Lock);
#else
    if (pthread_rwlock_destroy(&Rw->Lock) != 0)
    {
        inkAtomicStoreU32Release(&Rw->Magic, INK_RWLOCK_MAGIC);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#endif
}

void* __ink_rwlock_create(void)
{
    InkRwLock* Rw = (InkRwLock*)malloc(sizeof(InkRwLock));
    if (Rw == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    __ink_rwlock_init(Rw);
    return Rw;
}

void __ink_rwlock_destroy(void* RwRaw)
{
    if (RwRaw == NULL)
    {
        return;
    }
    __ink_rwlock_destroy_inline(RwRaw);
    free(RwRaw);
}

void __ink_rwlock_read_lock(void* RwRaw)
{
    InkRwLock* Rw = requireRwLock(RwRaw);
    const uint64_t Self = osUniqueThreadId();
    if (inkAtomicLoadU64Acquire(&Rw->WriterTid) == Self)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#if defined(_WIN32)
    AcquireSRWLockShared(&Rw->Lock);
#else
    if (pthread_rwlock_rdlock(&Rw->Lock) != 0)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#endif
    (void)inkAtomicFetchAddU32AcqRel(&Rw->ReaderCount, 1U);
}

bool __ink_rwlock_try_read_lock(void* RwRaw)
{
    InkRwLock* Rw = requireRwLock(RwRaw);
#if defined(_WIN32)
    if (TryAcquireSRWLockShared(&Rw->Lock) != 0)
    {
        (void)inkAtomicFetchAddU32AcqRel(&Rw->ReaderCount, 1U);
        return true;
    }
    return false;
#else
    const int Rc = pthread_rwlock_tryrdlock(&Rw->Lock);
    if (Rc == 0)
    {
        (void)inkAtomicFetchAddU32AcqRel(&Rw->ReaderCount, 1U);
        return true;
    }
    if (Rc == EBUSY || Rc == EAGAIN)
    {
        return false;
    }
    __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
#endif
}

void __ink_rwlock_read_unlock(void* RwRaw)
{
    InkRwLock* Rw = requireRwLock(RwRaw);
    if (inkAtomicLoadU32Acquire(&Rw->WriteLocked) != 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    uint32_t Readers = inkAtomicLoadU32Acquire(&Rw->ReaderCount);
    for (;;)
    {
        if (Readers == 0U)
        {
            __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
        }
        if (inkAtomicCasU32AcqRel(&Rw->ReaderCount, &Readers, Readers - 1U))
        {
            break;
        }
    }
#if defined(_WIN32)
    ReleaseSRWLockShared(&Rw->Lock);
#else
    if (pthread_rwlock_unlock(&Rw->Lock) != 0)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#endif
}

void __ink_rwlock_write_lock(void* RwRaw)
{
    InkRwLock* Rw = requireRwLock(RwRaw);
    const uint64_t Self = osUniqueThreadId();
    if (inkAtomicLoadU64Acquire(&Rw->WriterTid) == Self)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#if defined(_WIN32)
    AcquireSRWLockExclusive(&Rw->Lock);
#else
    if (pthread_rwlock_wrlock(&Rw->Lock) != 0)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#endif
    inkAtomicStoreU64Release(&Rw->WriterTid, Self);
    inkAtomicStoreU32Release(&Rw->WriteLocked, 1U);
}

bool __ink_rwlock_try_write_lock(void* RwRaw)
{
    InkRwLock* Rw = requireRwLock(RwRaw);
    const uint64_t Self = osUniqueThreadId();
#if defined(_WIN32)
    if (TryAcquireSRWLockExclusive(&Rw->Lock) != 0)
    {
        inkAtomicStoreU64Release(&Rw->WriterTid, Self);
        inkAtomicStoreU32Release(&Rw->WriteLocked, 1U);
        return true;
    }
    return false;
#else
    const int Rc = pthread_rwlock_trywrlock(&Rw->Lock);
    if (Rc == 0)
    {
        inkAtomicStoreU64Release(&Rw->WriterTid, Self);
        inkAtomicStoreU32Release(&Rw->WriteLocked, 1U);
        return true;
    }
    if (Rc == EBUSY)
    {
        return false;
    }
    __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
#endif
}

void __ink_rwlock_write_unlock(void* RwRaw)
{
    InkRwLock* Rw = requireRwLock(RwRaw);
    const uint64_t Self = osUniqueThreadId();
    if (inkAtomicLoadU32Acquire(&Rw->WriteLocked) == 0U || inkAtomicLoadU64Acquire(&Rw->WriterTid) != Self)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    inkAtomicStoreU64Release(&Rw->WriterTid, 0ULL);
    inkAtomicStoreU32Release(&Rw->WriteLocked, 0U);
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&Rw->Lock);
#else
    if (pthread_rwlock_unlock(&Rw->Lock) != 0)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#endif
}

// ============================================================================
// Condvar (supports both zero-alloc inline storage and heap-allocated C API)
// ============================================================================

_Static_assert(sizeof(InkCondvarState) <= INK_CONDVAR_STORAGE_BYTES, "InkCondvarState exceeds INK_CONDVAR_STORAGE_BYTES");
_Static_assert(alignof(InkCondvarState) <= INK_CONDVAR_STORAGE_ALIGN, "InkCondvarState alignment exceeds INK_CONDVAR_STORAGE_ALIGN");

static InkCondvarState* requireCondvar(void* CvRaw)
{
    if (CvRaw == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    InkCondvarState* Cv = (InkCondvarState*)CvRaw;
    if (inkAtomicLoadU32Acquire(&Cv->Magic) != INK_CONDVAR_MAGIC)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    return Cv;
}

void __ink_condvar_init(void* RawCv)
{
    if (RawCv == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    InkCondvarState* Cv = (InkCondvarState*)RawCv;
    memset(Cv, 0, sizeof(*Cv));
    osLockInit(&Cv->Lock);
    osCondInit(&Cv->Cond);
    inkAtomicInitU32(&Cv->Waiters, 0U);
    inkAtomicStoreU32Release(&Cv->Magic, INK_CONDVAR_MAGIC);
}

void __ink_condvar_destroy_inline(void* RawCv)
{
    if (RawCv == NULL)
    {
        return;
    }
    InkCondvarState* Cv = (InkCondvarState*)RawCv;
    uint32_t Expected = INK_CONDVAR_MAGIC;
    if (!inkAtomicCasU32AcqRel(&Cv->Magic, &Expected, 0U))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    osLockAcquire(&Cv->Lock);
    const bool Busy = inkAtomicLoadU32Acquire(&Cv->Waiters) != 0U;
    osLockRelease(&Cv->Lock);
    if (Busy)
    {
        inkAtomicStoreU32Release(&Cv->Magic, INK_CONDVAR_MAGIC);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#if !defined(_WIN32)
    if (osCondDestroyChecked(&Cv->Cond) != 0)
    {
        inkAtomicStoreU32Release(&Cv->Magic, INK_CONDVAR_MAGIC);
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#else
    osCondDestroy(&Cv->Cond);
#endif
    osLockDestroy(&Cv->Lock);
}

void* __ink_condvar_create(void)
{
    InkCondvarState* Cv = (InkCondvarState*)malloc(sizeof(InkCondvarState));
    if (Cv == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    __ink_condvar_init(Cv);
    return Cv;
}

void __ink_condvar_destroy(void* CvRaw)
{
    if (CvRaw == NULL)
    {
        return;
    }
    __ink_condvar_destroy_inline(CvRaw);
    free(CvRaw);
}

void __ink_condvar_wait(void* CvRaw, void* RawMutex)
{
    InkCondvarState* Cv = requireCondvar(CvRaw);
    (void)inkMutexCondWait(RawMutex, Cv, false, 0ULL);
}

bool __ink_condvar_wait_ms(void* CvRaw, void* RawMutex, uint64_t Millis)
{
    InkCondvarState* Cv = requireCondvar(CvRaw);
    const uint64_t Nanos = Millis > UINT64_MAX / INK_NS_PER_MS ? UINT64_MAX : Millis * INK_NS_PER_MS;
    return inkMutexCondWait(RawMutex, Cv, true, Nanos);
}

bool __ink_condvar_wait_ns(void* CvRaw, void* RawMutex, uint64_t Nanos)
{
    InkCondvarState* Cv = requireCondvar(CvRaw);
    return inkMutexCondWait(RawMutex, Cv, true, Nanos);
}

void __ink_condvar_notify_one(void* CvRaw)
{
    InkCondvarState* Cv = requireCondvar(CvRaw);
    if (inkAtomicLoadU32SeqCst(&Cv->Waiters) == 0U)
    {
        return;
    }
    osLockAcquire(&Cv->Lock);
    if (inkAtomicLoadU32Acquire(&Cv->Waiters) > 0U)
    {
        osCondSignalOne(&Cv->Cond);
    }
    osLockRelease(&Cv->Lock);
}

void __ink_condvar_notify_all(void* CvRaw)
{
    InkCondvarState* Cv = requireCondvar(CvRaw);
    if (inkAtomicLoadU32SeqCst(&Cv->Waiters) == 0U)
    {
        return;
    }
    osLockAcquire(&Cv->Lock);
    if (inkAtomicLoadU32Acquire(&Cv->Waiters) > 0U)
    {
        osCondSignalAll(&Cv->Cond);
    }
    osLockRelease(&Cv->Lock);
}

// ============================================================================
// Lock-free Thread-Local Storage (TLS / FLS on Windows, pthread_key on POSIX)
// ============================================================================
// On Windows:
// - Keys without destructors use native lock-free TlsAlloc/TlsGetValue/TlsSetValue
//   encoded as (tls_index + 1) with bit 63 == 0.
// - Keys with destructors use a refcounted InkFlsKeyControl encoded with bit 63 == 1.
//   Zero global locks on get/set; destroying the key marks Alive = 0 BEFORE FlsFree so
//   FlsFree frees wrapper slots without invoking user destructors cross-thread (matching
//   POSIX pthread_key_delete semantics).

#if defined(_WIN32)
#define INK_TLS_DTOR_KEY_TAG (1ULL << 63U)

typedef struct InkFlsKeyControl
{
        DWORD FlsIndex;
        InkOsLock LifecycleLock;
        InkAtomicU32 Alive;
        InkAtomicSize RefCount;
        void (*Dtor)(void*);
} InkFlsKeyControl;

typedef struct InkFlsSlot
{
        InkFlsKeyControl* Ctrl;
        void* Value;
} InkFlsSlot;

static void flsControlRelease(InkFlsKeyControl* Ctrl)
{
    if (inkAtomicFetchSubSizeAcqRel(&Ctrl->RefCount, 1U) == 1U)
    {
        osLockDestroy(&Ctrl->LifecycleLock);
        free(Ctrl);
    }
}

static VOID WINAPI inkFlsDestructorBridge(PVOID Data)
{
    if (Data == NULL)
    {
        return;
    }
    InkFlsSlot* Slot = (InkFlsSlot*)Data;
    InkFlsKeyControl* Ctrl = Slot->Ctrl;
    void* Val = Slot->Value;
    // Synchronize Alive check + FlsSetValue(NULL) against __ink_tls_destroy's Alive=0 barrier
    // before FlsFree so a recycled FLS index in another key can never be clobbered.
    osLockAcquire(&Ctrl->LifecycleLock);
    const bool KeyAlive = inkAtomicLoadU32Acquire(&Ctrl->Alive) != 0U;
    void (*Dtor)(void*) = KeyAlive ? Ctrl->Dtor : NULL;
    if (KeyAlive)
    {
        (void)FlsSetValue(Ctrl->FlsIndex, NULL);
    }
    osLockRelease(&Ctrl->LifecycleLock);
    free(Slot);
    if (Dtor != NULL && Val != NULL)
    {
        Dtor(Val);
    }
    flsControlRelease(Ctrl);
}
#endif

uint64_t __ink_tls_create(void)
{
#if defined(_WIN32)
    const DWORD Key = TlsAlloc();
    if (Key == TLS_OUT_OF_INDEXES)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return (uint64_t)Key + 1ULL;
#else
    pthread_key_t Key;
    if (pthread_key_create(&Key, NULL) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return (uint64_t)Key + 1ULL;
#endif
}

uint64_t __ink_tls_create_with_dtor(void (*Dtor)(void*))
{
    if (Dtor == NULL)
    {
        return __ink_tls_create();
    }
#if defined(_WIN32)
    InkFlsKeyControl* Ctrl = (InkFlsKeyControl*)malloc(sizeof(InkFlsKeyControl));
    if (Ctrl == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    const DWORD FlsKey = FlsAlloc(inkFlsDestructorBridge);
    if (FlsKey == FLS_OUT_OF_INDEXES)
    {
        free(Ctrl);
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    Ctrl->FlsIndex = FlsKey;
    osLockInit(&Ctrl->LifecycleLock);
    inkAtomicInitU32(&Ctrl->Alive, 1U);
    inkAtomicInitSize(&Ctrl->RefCount, 1U);
    Ctrl->Dtor = Dtor;
    return INK_TLS_DTOR_KEY_TAG | (uint64_t)(uintptr_t)Ctrl;
#else
    pthread_key_t Key;
    if (pthread_key_create(&Key, Dtor) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return (uint64_t)Key + 1ULL;
#endif
}

void __ink_tls_destroy(uint64_t Key)
{
    if (Key == 0ULL)
    {
        return;
    }
#if defined(_WIN32)
    if ((Key & INK_TLS_DTOR_KEY_TAG) != 0ULL)
    {
        InkFlsKeyControl* Ctrl = (InkFlsKeyControl*)(uintptr_t)(Key & ~INK_TLS_DTOR_KEY_TAG);
        // Mark Alive=0 under LifecycleLock and release BEFORE FlsFree:
        // 1) Any exiting thread currently calling FlsSetValue(NULL) finishes before FlsFree runs.
        // 2) FlsFree synchronously invokes inkFlsDestructorBridge on this thread, which safely
        //    acquires LifecycleLock, observes Alive==0, skips FlsSetValue, and frees slots.
        osLockAcquire(&Ctrl->LifecycleLock);
        inkAtomicStoreU32Release(&Ctrl->Alive, 0U);
        osLockRelease(&Ctrl->LifecycleLock);
        FlsFree(Ctrl->FlsIndex);
        flsControlRelease(Ctrl);
        return;
    }
    if (Key - 1ULL > (uint64_t)UINT32_MAX)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    TlsFree((DWORD)(Key - 1ULL));
#else
    pthread_key_delete((pthread_key_t)(Key - 1ULL));
#endif
}

void* __ink_tls_get(uint64_t Key)
{
    if (Key == 0ULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#if defined(_WIN32)
    if ((Key & INK_TLS_DTOR_KEY_TAG) != 0ULL)
    {
        const InkFlsKeyControl* Ctrl = (const InkFlsKeyControl*)(uintptr_t)(Key & ~INK_TLS_DTOR_KEY_TAG);
        const InkFlsSlot* Slot = (const InkFlsSlot*)FlsGetValue(Ctrl->FlsIndex);
        return Slot != NULL ? Slot->Value : NULL;
    }
    if (Key - 1ULL > (uint64_t)UINT32_MAX)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    return TlsGetValue((DWORD)(Key - 1ULL));
#else
    return pthread_getspecific((pthread_key_t)(Key - 1ULL));
#endif
}

void __ink_tls_set(uint64_t Key, void* Value)
{
    if (Key == 0ULL)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#if defined(_WIN32)
    if ((Key & INK_TLS_DTOR_KEY_TAG) != 0ULL)
    {
        InkFlsKeyControl* Ctrl = (InkFlsKeyControl*)(uintptr_t)(Key & ~INK_TLS_DTOR_KEY_TAG);
        InkFlsSlot* Slot = (InkFlsSlot*)FlsGetValue(Ctrl->FlsIndex);
        if (Value == NULL)
        {
            if (Slot != NULL)
            {
                Slot->Value = NULL;
            }
            return;
        }
        if (Slot == NULL)
        {
            Slot = (InkFlsSlot*)malloc(sizeof(InkFlsSlot));
            if (Slot == NULL)
            {
                __ink_trap(INK_TRAP_OUT_OF_MEMORY);
            }
            inkAtomicFetchAddSizeRelaxed(&Ctrl->RefCount, 1U);
            Slot->Ctrl = Ctrl;
            Slot->Value = Value;
            if (!FlsSetValue(Ctrl->FlsIndex, Slot))
            {
                free(Slot);
                flsControlRelease(Ctrl);
                __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
            }
        }
        else
        {
            Slot->Value = Value;
        }
        return;
    }
    if (Key - 1ULL > (uint64_t)UINT32_MAX)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!TlsSetValue((DWORD)(Key - 1ULL), Value))
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#else
    if (pthread_setspecific((pthread_key_t)(Key - 1ULL), Value) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
#endif
}
