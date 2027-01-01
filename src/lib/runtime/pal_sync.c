#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_internal.h"

#include <stdlib.h>

#if !defined(_WIN32)
#include <pthread.h>
#include <sched.h>
#endif

typedef struct InkThreadStart
{
        void (*Entry)(void*);
        void* Arg;
} InkThreadStart;

typedef struct InkThreadHandle
{
        InkOsThread OsHandle;
        InkOsThreadId ThreadId;
} InkThreadHandle;

static INK_OS_THREAD_RETURN inkThreadTrampoline(INK_OS_THREAD_ARG Raw)
{
    InkThreadStart* Start = (InkThreadStart*)Raw;
    void (*Entry)(void*) = Start->Entry;
    void* Arg = Start->Arg;
    free(Start);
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
    InkThreadStart* Start = (InkThreadStart*)malloc(sizeof(InkThreadStart));
    InkThreadHandle* Handle = (InkThreadHandle*)calloc(1U, sizeof(InkThreadHandle));
    if (Start == NULL || Handle == NULL)
    {
        free(Start);
        free(Handle);
        palSetErr(OutErr, INK_OS_ENOMEM);
        return NULL;
    }
    Start->Entry = Entry;
    Start->Arg = Arg;
    const int32_t Err = osThreadCreate(&Handle->OsHandle, inkThreadTrampoline, Start);
    if (Err != 0)
    {
        free(Start);
        free(Handle);
        palSetErr(OutErr, Err);
        return NULL;
    }
    return Handle;
}

int32_t __ink_thread_join(void* HandleRaw)
{
    if (HandleRaw == NULL)
    {
        return INK_OS_EINVAL;
    }
    InkThreadHandle* Handle = (InkThreadHandle*)HandleRaw;
    const int32_t Err = osThreadJoin(Handle->OsHandle);
    if (Err != 0)
    {
        return Err;
    }
    free(Handle);
    return 0;
}

void __ink_thread_detach(void* HandleRaw)
{
    if (HandleRaw == NULL)
    {
        return;
    }
    InkThreadHandle* Handle = (InkThreadHandle*)HandleRaw;
    osThreadDetach(Handle->OsHandle);
    free(Handle);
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

typedef struct InkRwLock
{
#if defined(_WIN32)
        SRWLOCK Lock;
#else
        pthread_rwlock_t Lock;
#endif
} InkRwLock;

static InkRwLock* requireRwLock(void* RwRaw)
{
    if (RwRaw == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    return (InkRwLock*)RwRaw;
}

void* __ink_rwlock_create(void)
{
    InkRwLock* Rw = (InkRwLock*)calloc(1U, sizeof(InkRwLock));
    if (Rw == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
#if defined(_WIN32)
    InitializeSRWLock(&Rw->Lock);
#else
    if (pthread_rwlock_init(&Rw->Lock, NULL) != 0)
    {
        free(Rw);
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
#endif
    return Rw;
}

void __ink_rwlock_destroy(void* RwRaw)
{
    if (RwRaw == NULL)
    {
        return;
    }
    InkRwLock* Rw = (InkRwLock*)RwRaw;
#if !defined(_WIN32)
    if (pthread_rwlock_destroy(&Rw->Lock) != 0)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#endif
    free(Rw);
}

void __ink_rwlock_read_lock(void* RwRaw)
{
    InkRwLock* Rw = requireRwLock(RwRaw);
#if defined(_WIN32)
    AcquireSRWLockShared(&Rw->Lock);
#else
    if (pthread_rwlock_rdlock(&Rw->Lock) != 0)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#endif
}

bool __ink_rwlock_try_read_lock(void* RwRaw)
{
    InkRwLock* Rw = requireRwLock(RwRaw);
#if defined(_WIN32)
    return TryAcquireSRWLockShared(&Rw->Lock) != 0;
#else
    const int Rc = pthread_rwlock_tryrdlock(&Rw->Lock);
    if (Rc == 0)
    {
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
#if defined(_WIN32)
    AcquireSRWLockExclusive(&Rw->Lock);
#else
    if (pthread_rwlock_wrlock(&Rw->Lock) != 0)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#endif
}

bool __ink_rwlock_try_write_lock(void* RwRaw)
{
    InkRwLock* Rw = requireRwLock(RwRaw);
#if defined(_WIN32)
    return TryAcquireSRWLockExclusive(&Rw->Lock) != 0;
#else
    const int Rc = pthread_rwlock_trywrlock(&Rw->Lock);
    if (Rc == 0)
    {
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
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&Rw->Lock);
#else
    if (pthread_rwlock_unlock(&Rw->Lock) != 0)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#endif
}

typedef struct InkCondvar
{
        InkOsCond Cond;
} InkCondvar;

static InkCondvar* requireCondvar(void* CvRaw)
{
    if (CvRaw == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    return (InkCondvar*)CvRaw;
}

void* __ink_condvar_create(void)
{
    InkCondvar* Cv = (InkCondvar*)calloc(1U, sizeof(InkCondvar));
    if (Cv == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    osCondInit(&Cv->Cond);
    return Cv;
}

void __ink_condvar_destroy(void* CvRaw)
{
    if (CvRaw == NULL)
    {
        return;
    }
    InkCondvar* Cv = (InkCondvar*)CvRaw;
#if !defined(_WIN32)
    if (osCondDestroyChecked(&Cv->Cond) != 0)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
#else
    osCondDestroy(&Cv->Cond);
#endif
    free(Cv);
}

void __ink_condvar_wait(void* CvRaw, void* RawMutex)
{
    InkCondvar* Cv = requireCondvar(CvRaw);
    (void)inkMutexCondWait(RawMutex, &Cv->Cond, false, 0ULL);
}

bool __ink_condvar_wait_ms(void* CvRaw, void* RawMutex, uint64_t Millis)
{
    InkCondvar* Cv = requireCondvar(CvRaw);
    return inkMutexCondWait(RawMutex, &Cv->Cond, true, Millis);
}

void __ink_condvar_notify_one(void* CvRaw)
{
    InkCondvar* Cv = requireCondvar(CvRaw);
    osCondSignalOne(&Cv->Cond);
}

void __ink_condvar_notify_all(void* CvRaw)
{
    InkCondvar* Cv = requireCondvar(CvRaw);
    osCondSignalAll(&Cv->Cond);
}

// Encode OS TLS keys as (raw_key + 1) so 0 is strictly reserved as an invalid/empty sentinel.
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

void __ink_tls_destroy(uint64_t Key)
{
    if (Key == 0ULL)
    {
        return;
    }
#if defined(_WIN32)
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
