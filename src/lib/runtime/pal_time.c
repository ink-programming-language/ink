#include "ink/runtime/runtime.h"
#include "os_sync.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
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
    const uint64_t Ticks = ((uint64_t)Ft.dwHighDateTime << 32U) | (uint64_t)Ft.dwLowDateTime;
    // Windows FILETIME epoch is 1601-01-01; Unix epoch is 1970-01-01 (11644473600 seconds later).
    const uint64_t UnixEpochTicks = 116444736000000000ULL;
    if (Ticks >= UnixEpochTicks)
    {
        const uint64_t Delta = Ticks - UnixEpochTicks;
        if (OutSecs != NULL)
        {
            *OutSecs = (int64_t)(Delta / 10000000ULL);
        }
        if (OutNanos != NULL)
        {
            *OutNanos = (uint32_t)((Delta % 10000000ULL) * 100ULL);
        }
    }
    else
    {
        const uint64_t Delta = UnixEpochTicks - Ticks;
        const uint64_t Secs = Delta / 10000000ULL;
        const uint64_t Rem = Delta % 10000000ULL;
        if (Rem == 0U)
        {
            if (OutSecs != NULL)
            {
                *OutSecs = -(int64_t)Secs;
            }
            if (OutNanos != NULL)
            {
                *OutNanos = 0U;
            }
        }
        else
        {
            if (OutSecs != NULL)
            {
                *OutSecs = -(int64_t)(Secs + 1ULL);
            }
            if (OutNanos != NULL)
            {
                *OutNanos = (uint32_t)((10000000ULL - Rem) * 100ULL);
            }
        }
    }
#else
    struct timespec Ts;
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
    uint64_t Ms = Nanoseconds / 1000000ULL;
    if (Ms == 0U && Nanoseconds > 0U)
    {
        Ms = 1U;
    }
    while (Ms > 0U)
    {
        const DWORD Slice = Ms > 0x7FFFFFFFULL ? 0x7FFFFFFFU : (DWORD)Ms;
        Sleep(Slice);
        Ms -= (uint64_t)Slice;
    }
#else
    struct timespec Req;
    struct timespec Rem;
    Req.tv_sec = (time_t)(Nanoseconds / 1000000000ULL);
    Req.tv_nsec = (long)(Nanoseconds % 1000000000ULL);
    while (nanosleep(&Req, &Rem) != 0 && errno == EINTR)
    {
        Req = Rem;
    }
#endif
}
