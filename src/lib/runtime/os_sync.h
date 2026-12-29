#ifndef INK_LIB_RUNTIME_OS_SYNC_H
#define INK_LIB_RUNTIME_OS_SYNC_H

#include "ink/runtime/runtime.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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

#define INK_OS_LOCK_INIT SRWLOCK_INIT
#define INK_OS_COND_INIT CONDITION_VARIABLE_INIT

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

static inline void osCondDestroy(InkOsCond* Cond)
{
    (void)Cond;
}

static inline void osCondWait(InkOsCond* Cond, InkOsLock* Lock)
{
    SleepConditionVariableSRW(Cond, Lock, INFINITE, 0);
}

void osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis);

static inline void osCondSignalOne(InkOsCond* Cond)
{
    WakeConditionVariable(Cond);
}

static inline void osCondSignalAll(InkOsCond* Cond)
{
    WakeAllConditionVariable(Cond);
}

uint64_t osMonotonicNowNs(void);

static inline bool osThreadCreate(InkOsThread* OutThread, InkOsThreadFn Entry, void* Arg)
{
    *OutThread = CreateThread(NULL, 0, Entry, Arg, 0, NULL);
    return *OutThread != NULL;
}

static inline void osThreadJoin(InkOsThread Thread)
{
    WaitForSingleObject(Thread, INFINITE);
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

#define INK_OS_LOCK_INIT PTHREAD_MUTEX_INITIALIZER
#define INK_OS_COND_INIT PTHREAD_COND_INITIALIZER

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

static inline void osCondDestroy(InkOsCond* Cond)
{
    pthread_cond_destroy(Cond);
}

static inline void osCondWait(InkOsCond* Cond, InkOsLock* Lock)
{
    pthread_cond_wait(Cond, Lock);
}

void osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis);

static inline void osCondSignalOne(InkOsCond* Cond)
{
    pthread_cond_signal(Cond);
}

static inline void osCondSignalAll(InkOsCond* Cond)
{
    pthread_cond_broadcast(Cond);
}

uint64_t osMonotonicNowNs(void);

static inline bool osThreadCreate(InkOsThread* OutThread, InkOsThreadFn Entry, void* Arg)
{
    return pthread_create(OutThread, NULL, Entry, Arg) == 0;
}

static inline void osThreadJoin(InkOsThread Thread)
{
    pthread_join(Thread, NULL);
}
#endif

#endif
