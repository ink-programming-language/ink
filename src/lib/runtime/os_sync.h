#ifndef INK_LIB_RUNTIME_OS_SYNC_H
#define INK_LIB_RUNTIME_OS_SYNC_H

#include "ink/runtime/runtime.h"
#include "os_atomic.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define INK_MS_PER_SEC 1000ULL
#define INK_NS_PER_MS 1000000ULL
#define INK_NS_PER_SEC 1000000000ULL

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#define INK_THREAD_LOCAL __declspec(thread)
typedef DWORD InkOsThreadId;
typedef HANDLE InkOsThread;
typedef SRWLOCK InkOsLock;
typedef CONDITION_VARIABLE InkOsCond;
typedef INIT_ONCE InkOsOnce;

#define INK_OS_LOCK_INIT SRWLOCK_INIT
#define INK_OS_COND_INIT CONDITION_VARIABLE_INIT
#define INK_OS_ONCE_INIT INIT_ONCE_STATIC_INIT

typedef DWORD(WINAPI* InkOsThreadFn)(LPVOID);
#define INK_OS_THREAD_RETURN DWORD WINAPI
#define INK_OS_THREAD_ARG LPVOID
#define INK_OS_THREAD_RETVAL 0

static inline InkOsThreadId osCurrentThreadId(void)
{
    return GetCurrentThreadId();
}

static inline bool osThreadEq(InkOsThreadId Left, InkOsThreadId Right)
{
    return Left == Right;
}

static inline void osLockInit(InkOsLock* Lock)
{
    InitializeSRWLock(Lock);
}

static inline void osLockDestroy(InkOsLock* Lock)
{
    (void)Lock;
}

static inline void osLockAcquire(InkOsLock* Lock)
{
    AcquireSRWLockExclusive(Lock);
}

static inline void osLockRelease(InkOsLock* Lock)
{
    ReleaseSRWLockExclusive(Lock);
}

static inline void osCondInit(InkOsCond* Cond)
{
    InitializeConditionVariable(Cond);
}

static inline void osCondInitPlain(InkOsCond* Cond)
{
    InitializeConditionVariable(Cond);
}

static inline void osCondDestroy(InkOsCond* Cond)
{
    (void)Cond;
}

static inline void osCondWait(InkOsCond* Cond, InkOsLock* Lock)
{
    SleepConditionVariableSRW(Cond, Lock, INFINITE, 0);
}

// Returns true if woken by signal/spurious wakeup, false if the OS wait timed out.
bool osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis);
bool osCondWaitNs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Nanos);

static inline void osCondSignalOne(InkOsCond* Cond)
{
    WakeConditionVariable(Cond);
}

static inline void osCondSignalAll(InkOsCond* Cond)
{
    WakeAllConditionVariable(Cond);
}

void osCallOnce(InkOsOnce* Once, void (*InitFn)(void));
uint64_t osMonotonicNowNs(void);
uint64_t osUniqueThreadId(void);

// Returns 0 on success, or OS error code on failure.
int32_t osThreadCreate(InkOsThread* OutThread, InkOsThreadFn Entry, void* Arg);

// Returns 0 on success, or OS error code on failure.
int32_t osThreadJoin(InkOsThread Thread);

static inline void osThreadDetach(InkOsThread Thread)
{
    CloseHandle(Thread);
}
#else
#include <errno.h>
#include <pthread.h>
#include <time.h>

#define INK_THREAD_LOCAL _Thread_local
typedef pthread_t InkOsThreadId;
typedef pthread_t InkOsThread;
typedef pthread_mutex_t InkOsLock;
typedef pthread_cond_t InkOsCond;
typedef pthread_once_t InkOsOnce;

#define INK_OS_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
// NOTE: INK_OS_COND_INIT uses CLOCK_REALTIME on Linux; use osCondInit() for any condvar used with osCondWaitMs()/Ns().
#define INK_OS_COND_INIT PTHREAD_COND_INITIALIZER
#define INK_OS_ONCE_INIT PTHREAD_ONCE_INIT

typedef void* (*InkOsThreadFn)(void*);
#define INK_OS_THREAD_RETURN void*
#define INK_OS_THREAD_ARG void*
#define INK_OS_THREAD_RETVAL NULL

static inline InkOsThreadId osCurrentThreadId(void)
{
    return pthread_self();
}

static inline bool osThreadEq(InkOsThreadId Left, InkOsThreadId Right)
{
    return pthread_equal(Left, Right) != 0;
}

void osLockInit(InkOsLock* Lock);

static inline void osLockDestroy(InkOsLock* Lock)
{
    pthread_mutex_destroy(Lock);
}

static inline void osLockAcquire(InkOsLock* Lock)
{
    pthread_mutex_lock(Lock);
}

static inline void osLockRelease(InkOsLock* Lock)
{
    pthread_mutex_unlock(Lock);
}

void osCondInit(InkOsCond* Cond);
void osCondInitPlain(InkOsCond* Cond);

static inline int osCondDestroyChecked(InkOsCond* Cond)
{
    return pthread_cond_destroy(Cond);
}

static inline void osCondDestroy(InkOsCond* Cond)
{
    (void)pthread_cond_destroy(Cond);
}

static inline void osCondWait(InkOsCond* Cond, InkOsLock* Lock)
{
    pthread_cond_wait(Cond, Lock);
}

// Returns true if woken by signal/spurious wakeup, false if the OS wait timed out.
// Requires Cond initialized via osCondInit().
bool osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis);
bool osCondWaitNs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Nanos);

static inline void osCondSignalOne(InkOsCond* Cond)
{
    pthread_cond_signal(Cond);
}

static inline void osCondSignalAll(InkOsCond* Cond)
{
    pthread_cond_broadcast(Cond);
}

void osCallOnce(InkOsOnce* Once, void (*InitFn)(void));
uint64_t osMonotonicNowNs(void);
uint64_t osUniqueThreadId(void);

// Returns 0 on success, or POSIX errno code on failure.
int32_t osThreadCreate(InkOsThread* OutThread, InkOsThreadFn Entry, void* Arg);

// Returns 0 on success, or POSIX errno code on failure.
int32_t osThreadJoin(InkOsThread Thread);

static inline void osThreadDetach(InkOsThread Thread)
{
    (void)pthread_detach(Thread);
}
#endif

// Shared condvar state used by both inline and heap-allocated Condvars (pal_sync.c & mutex.c).
typedef struct InkCondvarState
{
        InkOsLock Lock;
        InkOsCond Cond;
        InkAtomicU32 Waiters;
        InkAtomicU32 Magic;
} InkCondvarState;

enum
{
    INK_CONDVAR_MAGIC = 0x49435652U,
};

// Internal mutex-condvar hook implemented in mutex.c and consumed by pal_sync.c.
bool inkMutexCondWait(void* RawMutex, InkCondvarState* Cv, bool HasTimeout, uint64_t Nanos);

#endif
