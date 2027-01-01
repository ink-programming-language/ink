#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_internal.h"

#include <limits.h>

#if !defined(_WIN32)
#include <errno.h>
#include <time.h>
#endif

uint64_t __ink_time_monotonic_ns(void)
{
    return osMonotonicNowNs();
}

void __ink_time_system_now(int64_t* OutSecs, uint32_t* OutNanos)
{
#if defined(_WIN32)
    FILETIME Ft;
    GetSystemTimeAsFileTime(&Ft);
    palFiletimeToUnix(Ft, OutSecs, OutNanos);
#else
    struct timespec Ts = {0, 0};
    clock_gettime(CLOCK_REALTIME, &Ts);
    if (OutSecs != NULL)
    {
        *OutSecs = (int64_t)Ts.tv_sec;
    }
    if (OutNanos != NULL)
    {
        *OutNanos = (uint32_t)Ts.tv_nsec;
    }
#endif
}

void __ink_time_sleep_ns(uint64_t Nanoseconds)
{
    if (Nanoseconds == 0U)
    {
        return;
    }
#if defined(_WIN32)
    // Always round up so sleep never returns earlier than requested due to sub-ms truncation.
    uint64_t Ms = (Nanoseconds / INK_NS_PER_MS) + ((Nanoseconds % INK_NS_PER_MS) != 0ULL ? 1ULL : 0ULL);
    while (Ms > 0ULL)
    {
        const DWORD Slice = Ms > 0x7FFFFFFFULL ? 0x7FFFFFFFU : (DWORD)Ms;
        Sleep(Slice);
        Ms -= (uint64_t)Slice;
    }
#else
    uint64_t RemainingSec = Nanoseconds / INK_NS_PER_SEC;
    long RemainingNsec = (long)(Nanoseconds % INK_NS_PER_SEC);
    const uint64_t MaxSec = sizeof(time_t) == 4U ? (uint64_t)INT32_MAX : (uint64_t)INT64_MAX;
    while (RemainingSec > 0ULL || RemainingNsec > 0L)
    {
        const uint64_t SliceSec = RemainingSec > MaxSec ? MaxSec : RemainingSec;
        struct timespec Req;
        struct timespec Rem = {0, 0};
        Req.tv_sec = (time_t)SliceSec;
        Req.tv_nsec = RemainingNsec;
        RemainingSec -= SliceSec;
        RemainingNsec = 0L;
        while (nanosleep(&Req, &Rem) != 0 && errno == EINTR)
        {
            Req = Rem;
        }
    }
#endif
}
