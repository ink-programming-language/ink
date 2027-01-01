#include "ink/runtime/runtime.h"
#include "ink/runtime/trap_event.h"
#include "os_sync.h"
#include "pal_internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#else
extern char** environ;
#endif
#endif

#ifndef INK_ENABLE_TRAP_TEST_EVENT
#define INK_ENABLE_TRAP_TEST_EVENT 1
#endif

#if INK_ENABLE_TRAP_TEST_EVENT
static bool parseUnsignedDecimal(const char* Text, uint64_t* OutValue)
{
    if (Text == NULL || Text[0] == '\0')
    {
        return false;
    }
    uint64_t Value = 0U;
    for (const unsigned char* Cursor = (const unsigned char*)Text; *Cursor != '\0'; ++Cursor)
    {
        if (*Cursor < '0' || *Cursor > '9')
        {
            return false;
        }
        const uint64_t Digit = (uint64_t)(*Cursor - '0');
        if (Value > (UINT64_MAX - Digit) / 10U)
        {
            return false;
        }
        Value = Value * 10U + Digit;
    }
    *OutValue = Value;
    return true;
}

#if !defined(_WIN32)
// Cache INK_TEST_EVENT_FD at single-threaded process startup so __ink_trap never races
// with concurrent setenv()/unsetenv() mutating process environ.
static int CachedTrapEventFd = -1;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void
cacheTrapEventFdAtStartup(void)
{
    const char* EnvFd = NULL;
    char** EnvList =
#if defined(__APPLE__)
        (*_NSGetEnviron());
#else
        environ;
#endif
    const size_t KeyLen = sizeof(INK_TEST_EVENT_ENV_POSIX) - 1U;
    if (EnvList != NULL)
    {
        for (size_t I = 0U; EnvList[I] != NULL; ++I)
        {
            const char* Entry = EnvList[I];
            size_t Match = 0U;
            while (Match < KeyLen && Entry[Match] == INK_TEST_EVENT_ENV_POSIX[Match])
            {
                ++Match;
            }
            if (Match == KeyLen && Entry[KeyLen] == '=')
            {
                EnvFd = Entry + KeyLen + 1U;
                break;
            }
        }
    }
    uint64_t RawFd = 0U;
    if (EnvFd != NULL && parseUnsignedDecimal(EnvFd, &RawFd) && RawFd > 0U && RawFd <= (uint64_t)INT32_MAX)
    {
        CachedTrapEventFd = (int)RawFd;
    }
}
#endif

static void emitTrapTestEvent(uint32_t KindCode)
{
    uint8_t Packet[INK_TRAP_EVENT_PACKET_BYTES];
    Packet[0] = INK_TRAP_EVENT_MAGIC_0;
    Packet[1] = INK_TRAP_EVENT_MAGIC_1;
    Packet[2] = INK_TRAP_EVENT_MAGIC_2;
    Packet[3] = INK_TRAP_EVENT_MAGIC_3;
    Packet[4] = (uint8_t)(KindCode & 0xFFU);
    Packet[5] = (uint8_t)((KindCode >> 8U) & 0xFFU);
    Packet[6] = (uint8_t)((KindCode >> 16U) & 0xFFU);
    Packet[7] = (uint8_t)((KindCode >> 24U) & 0xFFU);

#if defined(_WIN32)
    char EnvBuf[64];
    const DWORD Len = GetEnvironmentVariableA(INK_TEST_EVENT_ENV_WIN, EnvBuf, (DWORD)sizeof(EnvBuf));
    uint64_t RawHandle = 0U;
    if (Len > 0U && Len < sizeof(EnvBuf) && parseUnsignedDecimal(EnvBuf, &RawHandle) && RawHandle != 0U && RawHandle <= (uint64_t)UINTPTR_MAX)
    {
        HANDLE Pipe = (HANDLE)(uintptr_t)RawHandle;
        size_t WrittenTotal = 0U;
        while (WrittenTotal < sizeof(Packet))
        {
            DWORD Written = 0U;
            if (!WriteFile(Pipe, Packet + WrittenTotal, (DWORD)(sizeof(Packet) - WrittenTotal), &Written, NULL) || Written == 0U)
            {
                break;
            }
            WrittenTotal += (size_t)Written;
        }
    }
#else
    const int Fd = CachedTrapEventFd;
    if (Fd > 0)
    {
        palIgnoreSigpipeOnce();
        size_t WrittenTotal = 0U;
        while (WrittenTotal < sizeof(Packet))
        {
            const ssize_t Res = write(Fd, Packet + WrittenTotal, sizeof(Packet) - WrittenTotal);
            if (Res < 0)
            {
                if (errno == EINTR)
                {
                    continue;
                }
                break;
            }
            if (Res == 0)
            {
                break;
            }
            WrittenTotal += (size_t)Res;
        }
    }
#endif
}
#endif

INK_RUNTIME_NORETURN void __ink_trap(uint32_t KindCode)
{
#if INK_ENABLE_TRAP_TEST_EVENT
    emitTrapTestEvent(KindCode);
#endif
    // Use an unmistakable non-zero trap exit code (200 + code) via _Exit so normal atexit handlers do NOT run.
    const int Code = KindCode < (uint32_t)INK_TRAP_EXIT_CODE_SPAN ? (INK_TRAP_EXIT_CODE_BASE + (int)KindCode) : INK_TRAP_EXIT_CODE_CAP;
    _Exit(Code);
}
