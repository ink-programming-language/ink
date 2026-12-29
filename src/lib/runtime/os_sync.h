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

static inline void osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis)
{
    const DWORD Timeout = Millis > 0xFFFFFFFEULL ? 0xFFFFFFFEU : (DWORD)Millis;
    SleepConditionVariableSRW(Cond, Lock, Timeout, 0);
}

static inline void osCondSignalOne(InkOsCond* Cond)
{
    WakeConditionVariable(Cond);
}

static inline void osCondSignalAll(InkOsCond* Cond)
{
    WakeAllConditionVariable(Cond);
}

static BOOL CALLBACK osInitQpcFrequency(PINIT_ONCE InitOnce, PVOID Parameter, PVOID* Context)
{
    (void)InitOnce;
    (void)Context;
    QueryPerformanceFrequency((LARGE_INTEGER*)Parameter);
    return TRUE;
}

static inline uint64_t osMonotonicNowNs(void)
{
    static INIT_ONCE FreqOnce = INIT_ONCE_STATIC_INIT;
    static LARGE_INTEGER Freq = {0};
    InitOnceExecuteOnce(&FreqOnce, osInitQpcFrequency, &Freq, NULL);
    LARGE_INTEGER Counter = {0};
    QueryPerformanceCounter(&Counter);
    const uint64_t Sec = (uint64_t)Counter.QuadPart / (uint64_t)Freq.QuadPart;
    const uint64_t Rem = (uint64_t)Counter.QuadPart % (uint64_t)Freq.QuadPart;
    return Sec * 1000000000ULL + (Rem * 1000000000ULL) / (uint64_t)Freq.QuadPart;
}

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

static inline void osLockInit(InkOsLock* Lock)
{
    if (pthread_mutex_init(Lock, NULL) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
}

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

static inline void osCondInit(InkOsCond* Cond)
{
    pthread_condattr_t Attr;
    pthread_condattr_init(&Attr);
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
    pthread_condattr_setclock(&Attr, CLOCK_MONOTONIC);
#endif
    const int Rc = pthread_cond_init(Cond, &Attr);
    pthread_condattr_destroy(&Attr);
    if (Rc != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
}

static inline void osCondDestroy(InkOsCond* Cond)
{
    pthread_cond_destroy(Cond);
}

static inline void osCondWait(InkOsCond* Cond, InkOsLock* Lock)
{
    pthread_cond_wait(Cond, Lock);
}

static inline void osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis)
{
    struct timespec Ts;
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
    clock_gettime(CLOCK_MONOTONIC, &Ts);
#else
    clock_gettime(CLOCK_REALTIME, &Ts);
#endif
    const uint64_t AddSec = Millis / 1000ULL;
    const uint64_t AddNs = (Millis % 1000ULL) * 1000000ULL;
    Ts.tv_sec += (time_t)AddSec;
    Ts.tv_nsec += (long)AddNs;
    if (Ts.tv_nsec >= 1000000000L)
    {
        Ts.tv_sec += 1;
        Ts.tv_nsec -= 1000000000L;
    }
    pthread_cond_timedwait(Cond, Lock, &Ts);
}

static inline void osCondSignalOne(InkOsCond* Cond)
{
    pthread_cond_signal(Cond);
}

static inline void osCondSignalAll(InkOsCond* Cond)
{
    pthread_cond_broadcast(Cond);
}

static inline uint64_t osMonotonicNowNs(void)
{
    struct timespec Ts;
    clock_gettime(CLOCK_MONOTONIC, &Ts);
    return (uint64_t)Ts.tv_sec * 1000000000ULL + (uint64_t)Ts.tv_nsec;
}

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
