#include "os_sync.h"

#include <limits.h>

static InkAtomicU64 NextThreadUniqueId = {1};
static INK_THREAD_LOCAL uint64_t CachedUniqueThreadId = 0ULL;

uint64_t osUniqueThreadId(void)
{
    if (CachedUniqueThreadId == 0ULL)
    {
        CachedUniqueThreadId = inkAtomicFetchAddU64Relaxed(&NextThreadUniqueId, 1ULL);
    }
    return CachedUniqueThreadId;
}

#if defined(_WIN32)
static BOOL CALLBACK osCallOnceTrampoline(PINIT_ONCE InitOnce, PVOID Parameter, PVOID* Context)
{
    (void)InitOnce;
    (void)Context;
    void (*Fn)(void) = (void (*)(void))Parameter;
    Fn();
    return TRUE;
}

void osCallOnce(InkOsOnce* Once, void (*InitFn)(void))
{
    InitOnceExecuteOnce(Once, osCallOnceTrampoline, (PVOID)InitFn, NULL);
}

static InkAtomicU64 CachedQpcFreq = {0};

bool osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis)
{
    uint64_t Remaining = Millis;
    for (;;)
    {
        const DWORD Slice = Remaining > 0xFFFFFFFEULL ? 0xFFFFFFFEU : (DWORD)Remaining;
        const BOOL Ok = SleepConditionVariableSRW(Cond, Lock, Slice, 0);
        if (Ok)
        {
            return true;
        }
        const DWORD Err = GetLastError();
        if (Err != ERROR_TIMEOUT)
        {
            return true;
        }
        if (Remaining <= (uint64_t)Slice)
        {
            return false;
        }
        Remaining -= (uint64_t)Slice;
    }
}

bool osCondWaitNs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Nanos)
{
    if (Nanos == 0ULL)
    {
        return osCondWaitMs(Cond, Lock, 0ULL);
    }
    const uint64_t Millis = Nanos > UINT64_MAX - (INK_NS_PER_MS - 1ULL) ? (UINT64_MAX / INK_NS_PER_MS) : (Nanos + (INK_NS_PER_MS - 1ULL)) / INK_NS_PER_MS;
    return osCondWaitMs(Cond, Lock, Millis);
}

uint64_t osMonotonicNowNs(void)
{
    uint64_t Freq = inkAtomicLoadU64Acquire(&CachedQpcFreq);
    if (Freq == 0ULL)
    {
        LARGE_INTEGER QpcFreq = {0};
        QueryPerformanceFrequency(&QpcFreq);
        Freq = (uint64_t)QpcFreq.QuadPart;
        if (Freq == 0ULL)
        {
            return 0ULL;
        }
        inkAtomicStoreU64Release(&CachedQpcFreq, Freq);
    }
    LARGE_INTEGER Counter = {0};
    QueryPerformanceCounter(&Counter);
    const uint64_t Ticks = (uint64_t)Counter.QuadPart;
    // Fast path for the standard 10 MHz Windows 10+ QPC frequency: single multiply, zero divisions.
    if (Freq == 10000000ULL)
    {
        return Ticks * 100ULL;
    }
    const uint64_t Sec = Ticks / Freq;
    const uint64_t Rem = Ticks % Freq;
    return Sec * INK_NS_PER_SEC + (Rem * INK_NS_PER_SEC) / Freq;
}

int32_t osThreadCreate(InkOsThread* OutThread, InkOsThreadFn Entry, void* Arg)
{
    HANDLE H = CreateThread(NULL, 0, Entry, Arg, 0, NULL);
    if (H == NULL)
    {
        return (int32_t)GetLastError();
    }
    *OutThread = H;
    return 0;
}

int32_t osThreadJoin(InkOsThread Thread)
{
    const DWORD Res = WaitForSingleObject(Thread, INFINITE);
    if (Res != WAIT_OBJECT_0)
    {
        const DWORD Err = Res == WAIT_FAILED ? GetLastError() : ERROR_INVALID_HANDLE;
        if (Res != WAIT_FAILED)
        {
            CloseHandle(Thread);
        }
        return (int32_t)Err;
    }
    CloseHandle(Thread);
    return 0;
}
#else
void osCallOnce(InkOsOnce* Once, void (*InitFn)(void))
{
    pthread_once(Once, InitFn);
}

void osLockInit(InkOsLock* Lock)
{
    if (pthread_mutex_init(Lock, NULL) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
}

void osCondInit(InkOsCond* Cond)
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

void osCondInitPlain(InkOsCond* Cond)
{
    if (pthread_cond_init(Cond, NULL) != 0)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
}

bool osCondWaitNs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Nanos)
{
#if defined(__APPLE__)
    const uint64_t MaxSignedSec = (uint64_t)INT32_MAX;
    struct timespec Rel;
    const uint64_t RawSec = Nanos / INK_NS_PER_SEC;
    if (RawSec >= MaxSignedSec)
    {
        Rel.tv_sec = (time_t)MaxSignedSec;
        Rel.tv_nsec = 0;
    }
    else
    {
        Rel.tv_sec = (time_t)RawSec;
        Rel.tv_nsec = (long)(Nanos % INK_NS_PER_SEC);
    }
    const int Rc = pthread_cond_timedwait_relative_np(Cond, Lock, &Rel);
    return Rc != ETIMEDOUT;
#else
    struct timespec Ts = {0, 0};
#if defined(CLOCK_MONOTONIC)
    clock_gettime(CLOCK_MONOTONIC, &Ts);
#else
    clock_gettime(CLOCK_REALTIME, &Ts);
#endif
    const uint64_t MaxDeltaSec = (uint64_t)INT32_MAX;
    const uint64_t CurSec = Ts.tv_sec > 0 ? (uint64_t)Ts.tv_sec : 0ULL;
    const uint64_t MaxAddSec = sizeof(time_t) == 4U ? (CurSec + 1ULL < MaxDeltaSec ? (MaxDeltaSec - CurSec - 1ULL) : 0ULL) : MaxDeltaSec;
    const uint64_t RawAddSec = Nanos / INK_NS_PER_SEC;
    const bool Clamped = (sizeof(time_t) == 4U && CurSec + 1ULL >= MaxDeltaSec) || (RawAddSec > MaxAddSec);
    const uint64_t AddSec = Clamped ? MaxAddSec : RawAddSec;
    const uint64_t AddNs = Clamped ? 0ULL : (Nanos % INK_NS_PER_SEC);
    Ts.tv_sec += (time_t)AddSec;
    Ts.tv_nsec += (long)AddNs;
    if (Ts.tv_nsec >= (long)INK_NS_PER_SEC)
    {
        Ts.tv_sec += 1;
        Ts.tv_nsec -= (long)INK_NS_PER_SEC;
    }
    const int Rc = pthread_cond_timedwait(Cond, Lock, &Ts);
    return Rc != ETIMEDOUT;
#endif
}

bool osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis)
{
    const uint64_t Nanos = Millis > UINT64_MAX / INK_NS_PER_MS ? UINT64_MAX : Millis * INK_NS_PER_MS;
    return osCondWaitNs(Cond, Lock, Nanos);
}

uint64_t osMonotonicNowNs(void)
{
    struct timespec Ts = {0, 0};
    clock_gettime(CLOCK_MONOTONIC, &Ts);
    return (uint64_t)Ts.tv_sec * INK_NS_PER_SEC + (uint64_t)Ts.tv_nsec;
}

int32_t osThreadCreate(InkOsThread* OutThread, InkOsThreadFn Entry, void* Arg)
{
    return (int32_t)pthread_create(OutThread, NULL, Entry, Arg);
}

int32_t osThreadJoin(InkOsThread Thread)
{
    return (int32_t)pthread_join(Thread, NULL);
}
#endif
