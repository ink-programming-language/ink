#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <errno.h>
#include <stdlib.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

// Internal mutex-condvar hook implemented in mutex.c.
extern bool inkMutexCondWait(void* RawMutex, InkOsCond* Cond, bool HasTimeout, uint64_t Millis);

size_t __ink_arc_inc(size_t* Counter)
{
#if defined(_WIN32)
#if defined(_WIN64)
    return (size_t)InterlockedIncrement64((volatile LONG64*)Counter) - 1U;
#else
    return (size_t)InterlockedIncrement((volatile LONG*)Counter) - 1U;
#endif
#else
    return __atomic_fetch_add(Counter, 1U, __ATOMIC_RELAXED);
#endif
}

size_t __ink_arc_dec(size_t* Counter)
{
#if defined(_WIN32)
#if defined(_WIN64)
    return (size_t)InterlockedDecrement64((volatile LONG64*)Counter) + 1U;
#else
    return (size_t)InterlockedDecrement((volatile LONG*)Counter) + 1U;
#endif
#else
    return __atomic_fetch_sub(Counter, 1U, __ATOMIC_ACQ_REL);
#endif
}

size_t __ink_arc_load(const size_t* Counter)
{
#if defined(_WIN32)
#if defined(_WIN64)
    return (size_t)InterlockedCompareExchange64((volatile LONG64*)Counter, 0, 0);
#else
    return (size_t)InterlockedCompareExchange((volatile LONG*)Counter, 0, 0);
#endif
#else
    return __atomic_load_n(Counter, __ATOMIC_ACQUIRE);
#endif
}

bool __ink_arc_try_inc_nonzero(size_t* Counter)
{
#if defined(_WIN32)
    for (;;)
    {
        const size_t Cur = __ink_arc_load(Counter);
        if (Cur == 0U)
        {
            return false;
        }
#if defined(_WIN64)
        if ((size_t)InterlockedCompareExchange64((volatile LONG64*)Counter, (LONG64)(Cur + 1U), (LONG64)Cur) == Cur)
        {
            return true;
        }
#else
        if ((size_t)InterlockedCompareExchange((volatile LONG*)Counter, (LONG)(Cur + 1U), (LONG)Cur) == Cur)
        {
            return true;
        }
#endif
    }
#else
    size_t Cur = __atomic_load_n(Counter, __ATOMIC_RELAXED);
    while (Cur != 0U)
    {
        if (__atomic_compare_exchange_n(Counter, &Cur, Cur + 1U, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        {
            return true;
        }
    }
    return false;
#endif
}

typedef struct InkThreadStart
{
        void (*Entry)(void*);
        void* Arg;
} InkThreadStart;

typedef struct InkThreadHandle
{
        InkOsThread OsHandle;
        bool Active;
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
    if (OutErr != NULL)
    {
        *OutErr = 0;
    }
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
        if (OutErr != NULL)
        {
#if defined(_WIN32)
            *OutErr = (int32_t)ERROR_OUTOFMEMORY;
#else
            *OutErr = ENOMEM;
#endif
        }
        return NULL;
    }
    Start->Entry = Entry;
    Start->Arg = Arg;
    if (!osThreadCreate(&Handle->OsHandle, inkThreadTrampoline, Start))
    {
        free(Start);
        free(Handle);
        if (OutErr != NULL)
        {
#if defined(_WIN32)
            *OutErr = (int32_t)GetLastError();
#else
            *OutErr = EAGAIN;
#endif
        }
        return NULL;
    }
    Handle->Active = true;
    return Handle;
}

int32_t __ink_thread_join(void* HandleRaw)
{
    if (HandleRaw == NULL)
    {
        return -1;
    }
    InkThreadHandle* Handle = (InkThreadHandle*)HandleRaw;
    if (Handle->Active)
    {
        osThreadJoin(Handle->OsHandle);
        Handle->Active = false;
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
    if (Handle->Active)
    {
#if defined(_WIN32)
        CloseHandle(Handle->OsHandle);
#else
        pthread_detach(Handle->OsHandle);
#endif
        Handle->Active = false;
    }
    free(Handle);
}

uint64_t __ink_thread_current_id(void)
{
#if defined(_WIN32)
    return (uint64_t)GetCurrentThreadId();
#else
    return (uint64_t)(uintptr_t)pthread_self();
#endif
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
    pthread_rwlock_destroy(&Rw->Lock);
#endif
    free(Rw);
}

void __ink_rwlock_read_lock(void* RwRaw)
{
    InkRwLock* Rw = (InkRwLock*)RwRaw;
#if defined(_WIN32)
    AcquireSRWLockShared(&Rw->Lock);
#else
    pthread_rwlock_rdlock(&Rw->Lock);
#endif
}

bool __ink_rwlock_try_read_lock(void* RwRaw)
{
    InkRwLock* Rw = (InkRwLock*)RwRaw;
#if defined(_WIN32)
    return TryAcquireSRWLockShared(&Rw->Lock) != 0;
#else
    return pthread_rwlock_tryrdlock(&Rw->Lock) == 0;
#endif
}

void __ink_rwlock_read_unlock(void* RwRaw)
{
    InkRwLock* Rw = (InkRwLock*)RwRaw;
#if defined(_WIN32)
    ReleaseSRWLockShared(&Rw->Lock);
#else
    pthread_rwlock_unlock(&Rw->Lock);
#endif
}

void __ink_rwlock_write_lock(void* RwRaw)
{
    InkRwLock* Rw = (InkRwLock*)RwRaw;
#if defined(_WIN32)
    AcquireSRWLockExclusive(&Rw->Lock);
#else
    pthread_rwlock_wrlock(&Rw->Lock);
#endif
}

bool __ink_rwlock_try_write_lock(void* RwRaw)
{
    InkRwLock* Rw = (InkRwLock*)RwRaw;
#if defined(_WIN32)
    return TryAcquireSRWLockExclusive(&Rw->Lock) != 0;
#else
    return pthread_rwlock_trywrlock(&Rw->Lock) == 0;
#endif
}

void __ink_rwlock_write_unlock(void* RwRaw)
{
    InkRwLock* Rw = (InkRwLock*)RwRaw;
#if defined(_WIN32)
    ReleaseSRWLockExclusive(&Rw->Lock);
#else
    pthread_rwlock_unlock(&Rw->Lock);
#endif
}

typedef struct InkCondvar
{
        InkOsCond Cond;
} InkCondvar;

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
    osCondDestroy(&Cv->Cond);
    free(Cv);
}

void __ink_condvar_wait(void* CvRaw, void* RawMutex)
{
    InkCondvar* Cv = (InkCondvar*)CvRaw;
    (void)inkMutexCondWait(RawMutex, &Cv->Cond, false, 0ULL);
}

bool __ink_condvar_wait_ms(void* CvRaw, void* RawMutex, uint64_t Millis)
{
    InkCondvar* Cv = (InkCondvar*)CvRaw;
    return inkMutexCondWait(RawMutex, &Cv->Cond, true, Millis);
}

void __ink_condvar_notify_one(void* CvRaw)
{
    InkCondvar* Cv = (InkCondvar*)CvRaw;
    osCondSignalOne(&Cv->Cond);
}

void __ink_condvar_notify_all(void* CvRaw)
{
    InkCondvar* Cv = (InkCondvar*)CvRaw;
    osCondSignalAll(&Cv->Cond);
}

uint64_t __ink_tls_create(void)
{
#if defined(_WIN32)
    const DWORD Key = TlsAlloc();
    if (Key == TLS_OUT_OF_INDEXES)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return (uint64_t)Key;
#else
    pthread_key_t Key;
    if (pthread_key_create(&Key, NULL) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return (uint64_t)Key;
#endif
}

void __ink_tls_destroy(uint64_t Key)
{
#if defined(_WIN32)
    TlsFree((DWORD)Key);
#else
    pthread_key_delete((pthread_key_t)Key);
#endif
}

void* __ink_tls_get(uint64_t Key)
{
#if defined(_WIN32)
    return TlsGetValue((DWORD)Key);
#else
    return pthread_getspecific((pthread_key_t)Key);
#endif
}

void __ink_tls_set(uint64_t Key, void* Value)
{
#if defined(_WIN32)
    TlsSetValue((DWORD)Key, Value);
#else
    pthread_setspecific((pthread_key_t)Key, Value);
#endif
}
