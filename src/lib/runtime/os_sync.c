#include "os_sync.h"

#include <limits.h>

static InkOsLock ThreadIdLock = INK_OS_LOCK_INIT;
static uint64_t NextThreadUniqueId = 1ULL;
static INK_THREAD_LOCAL uint64_t CachedUniqueThreadId = 0ULL;

uint64_t osUniqueThreadId(void)
{
    if (CachedUniqueThreadId == 0ULL)
    {
        osLockAcquire(&ThreadIdLock);
        CachedUniqueThreadId = NextThreadUniqueId++;
        osLockRelease(&ThreadIdLock);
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

static LARGE_INTEGER QpcFreq = {0};
static InkOsOnce QpcFreqOnce = INK_OS_ONCE_INIT;

static void initQpcFreq(void)
{
    QueryPerformanceFrequency(&QpcFreq);
}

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

uint64_t osMonotonicNowNs(void)
{
    osCallOnce(&QpcFreqOnce, initQpcFreq);
    LARGE_INTEGER Counter = {0};
    QueryPerformanceCounter(&Counter);
    const uint64_t Freq = (uint64_t)QpcFreq.QuadPart;
    if (Freq == 0ULL)
    {
        return 0ULL;
    }
    const uint64_t Sec = (uint64_t)Counter.QuadPart / Freq;
    const uint64_t Rem = (uint64_t)Counter.QuadPart % Freq;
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
        return (int32_t)GetLastError();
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

bool osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis)
{
#if defined(__APPLE__)
    const uint64_t MaxSignedSec = sizeof(time_t) == 4U ? (uint64_t)INT32_MAX : (uint64_t)INT64_MAX;
    struct timespec Rel;
    const uint64_t RawSec = Millis / INK_MS_PER_SEC;
    if (RawSec >= MaxSignedSec)
    {
        Rel.tv_sec = (time_t)MaxSignedSec;
        Rel.tv_nsec = 0;
    }
    else
    {
        Rel.tv_sec = (time_t)RawSec;
        Rel.tv_nsec = (long)((Millis % INK_MS_PER_SEC) * INK_NS_PER_MS);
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
    const uint64_t MaxSignedSec = sizeof(time_t) == 4U ? (uint64_t)INT32_MAX : (uint64_t)INT64_MAX;
    const uint64_t CurSec = Ts.tv_sec > 0 ? (uint64_t)Ts.tv_sec : 0ULL;
    const uint64_t MaxAddSec = CurSec + 1ULL < MaxSignedSec ? (MaxSignedSec - CurSec - 1ULL) : 0ULL;
    const uint64_t RawAddSec = Millis / INK_MS_PER_SEC;
    const bool Clamped = (CurSec + 1ULL >= MaxSignedSec) || (RawAddSec > MaxAddSec);
    const uint64_t AddSec = Clamped ? MaxAddSec : RawAddSec;
    const uint64_t AddNs = Clamped ? 0ULL : (Millis % INK_MS_PER_SEC) * INK_NS_PER_MS;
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
