#include "os_sync.h"

#include <limits.h>

enum
{
    INK_MS_PER_SEC = 1000ULL,
    INK_NS_PER_MS = 1000000ULL,
    INK_NS_PER_SEC = 1000000000ULL,
};

#if defined(_WIN32)
static BOOL CALLBACK osInitQpcFrequency(PINIT_ONCE InitOnce, PVOID Parameter, PVOID* Context)
{
    (void)InitOnce;
    (void)Context;
    QueryPerformanceFrequency((LARGE_INTEGER*)Parameter);
    return TRUE;
}

void osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis)
{
    const DWORD Timeout = Millis > 0xFFFFFFFEULL ? 0xFFFFFFFEU : (DWORD)Millis;
    SleepConditionVariableSRW(Cond, Lock, Timeout, 0);
}

uint64_t osMonotonicNowNs(void)
{
    static INIT_ONCE FreqOnce = INIT_ONCE_STATIC_INIT;
    static LARGE_INTEGER Freq = {0};
    InitOnceExecuteOnce(&FreqOnce, osInitQpcFrequency, &Freq, NULL);
    LARGE_INTEGER Counter = {0};
    QueryPerformanceCounter(&Counter);
    const uint64_t Sec = (uint64_t)Counter.QuadPart / (uint64_t)Freq.QuadPart;
    const uint64_t Rem = (uint64_t)Counter.QuadPart % (uint64_t)Freq.QuadPart;
    return Sec * INK_NS_PER_SEC + (Rem * INK_NS_PER_SEC) / (uint64_t)Freq.QuadPart;
}
#else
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

void osCondWaitMs(InkOsCond* Cond, InkOsLock* Lock, uint64_t Millis)
{
    struct timespec Ts;
#if defined(CLOCK_MONOTONIC) && !defined(__APPLE__)
    clock_gettime(CLOCK_MONOTONIC, &Ts);
#else
    clock_gettime(CLOCK_REALTIME, &Ts);
#endif
    const uint64_t MaxSignedSec = sizeof(time_t) == 4U ? (uint64_t)INT32_MAX : (uint64_t)INT64_MAX;
    const uint64_t CurSec = Ts.tv_sec > 0 ? (uint64_t)Ts.tv_sec : 0ULL;
    const uint64_t MaxAddSec = CurSec + 1ULL < MaxSignedSec ? (MaxSignedSec - CurSec - 1ULL) : 0ULL;
    const uint64_t RawAddSec = Millis / INK_MS_PER_SEC;
    const uint64_t AddSec = RawAddSec > MaxAddSec ? MaxAddSec : RawAddSec;
    const uint64_t AddNs = RawAddSec > MaxAddSec ? 0ULL : (Millis % INK_MS_PER_SEC) * INK_NS_PER_MS;
    Ts.tv_sec += (time_t)AddSec;
    Ts.tv_nsec += (long)AddNs;
    if (Ts.tv_nsec >= (long)INK_NS_PER_SEC)
    {
        Ts.tv_sec += 1;
        Ts.tv_nsec -= (long)INK_NS_PER_SEC;
    }
    pthread_cond_timedwait(Cond, Lock, &Ts);
}

uint64_t osMonotonicNowNs(void)
{
    struct timespec Ts;
    clock_gettime(CLOCK_MONOTONIC, &Ts);
    return (uint64_t)Ts.tv_sec * INK_NS_PER_SEC + (uint64_t)Ts.tv_nsec;
}
#endif
