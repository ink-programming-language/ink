#ifndef INK_LIB_RUNTIME_PAL_INTERNAL_H
#define INK_LIB_RUNTIME_PAL_INTERNAL_H

#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#define INK_OS_EINVAL ((int32_t)ERROR_INVALID_PARAMETER)
#define INK_OS_ENOMEM ((int32_t)ERROR_OUTOFMEMORY)
#define INK_OS_EBADF ((int32_t)ERROR_INVALID_HANDLE)
#else
#include <fcntl.h>
#include <unistd.h>
#define INK_OS_EINVAL ((int32_t)EINVAL)
#define INK_OS_ENOMEM ((int32_t)ENOMEM)
#define INK_OS_EBADF ((int32_t)EBADF)
#endif

// Standard buffer-query status codes across PAL modules.
enum InkPalBufStatus
{
    INK_PAL_BUF_DIR_TOO_SMALL = -2,
    INK_PAL_BUF_TOO_SMALL = -1,
    INK_PAL_BUF_ERR = 0,
    INK_PAL_BUF_OK = 1,
};

enum InkStdioMode
{
    INK_STDIO_INHERIT = 0,
    INK_STDIO_NULL = 1,
    INK_STDIO_PIPED = 2,
};

enum InkPollEventBits
{
    INK_POLL_EVENT_READ = 1U,
    INK_POLL_EVENT_WRITE = 2U,
    INK_POLL_EVENT_ERR = 4U,
};

enum InkSeekWhence
{
    INK_SEEK_START = 0U,
    INK_SEEK_CURRENT = 1U,
    INK_SEEK_END = 2U,
};

static inline void palSetErr(int32_t* OutErr, int32_t Err)
{
    if (OutErr != NULL)
    {
        *OutErr = Err;
    }
}

#if defined(_WIN32)
static const uint64_t INK_FILETIME_TICKS_PER_SEC = 10000000ULL;
static const uint64_t INK_FILETIME_UNIX_EPOCH_TICKS = 116444736000000000ULL;
static const uint64_t INK_NS_PER_FILETIME_TICK = 100ULL;

static inline void palFiletimeToUnix(FILETIME Ft, int64_t* OutSecs, uint32_t* OutNanos)
{
    const uint64_t Ticks = ((uint64_t)Ft.dwHighDateTime << 32U) | (uint64_t)Ft.dwLowDateTime;
    if (Ticks >= INK_FILETIME_UNIX_EPOCH_TICKS)
    {
        const uint64_t Delta = Ticks - INK_FILETIME_UNIX_EPOCH_TICKS;
        if (OutSecs != NULL)
        {
            *OutSecs = (int64_t)(Delta / INK_FILETIME_TICKS_PER_SEC);
        }
        if (OutNanos != NULL)
        {
            *OutNanos = (uint32_t)((Delta % INK_FILETIME_TICKS_PER_SEC) * INK_NS_PER_FILETIME_TICK);
        }
    }
    else
    {
        const uint64_t Delta = INK_FILETIME_UNIX_EPOCH_TICKS - Ticks;
        const uint64_t Secs = Delta / INK_FILETIME_TICKS_PER_SEC;
        const uint64_t Rem = Delta % INK_FILETIME_TICKS_PER_SEC;
        if (Rem == 0ULL)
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
                *OutNanos = (uint32_t)((INK_FILETIME_TICKS_PER_SEC - Rem) * INK_NS_PER_FILETIME_TICK);
            }
        }
    }
}

static inline int64_t palHandleToI64(HANDLE H)
{
    if (H == NULL || H == INVALID_HANDLE_VALUE)
    {
        return -1;
    }
    return (int64_t)(uintptr_t)H;
}

static inline HANDLE palI64ToHandle(int64_t Raw)
{
    if (Raw < 0)
    {
        return INVALID_HANDLE_VALUE;
    }
    return (HANDLE)(uintptr_t)Raw;
}

static inline HMODULE palLoadSystemLibrary(const wchar_t* Name)
{
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif
    return LoadLibraryExW(Name, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
}

// Growable UTF-16 buffer builder with checked reallocations.
typedef struct PalWideBuf
{
        wchar_t* Data;
        size_t Len;
        size_t Cap;
} PalWideBuf;

static inline bool palWideBufReserve(PalWideBuf* B, size_t Extra)
{
    if (Extra > SIZE_MAX - B->Len)
    {
        return false;
    }
    const size_t Needed = B->Len + Extra;
    if (Needed <= B->Cap)
    {
        return true;
    }
    size_t NextCap = B->Cap == 0U ? 64U : B->Cap;
    while (NextCap < Needed)
    {
        if (NextCap > SIZE_MAX / 2U)
        {
            NextCap = Needed;
            break;
        }
        NextCap *= 2U;
    }
    if (NextCap > SIZE_MAX / sizeof(wchar_t))
    {
        return false;
    }
    wchar_t* Next = (wchar_t*)realloc(B->Data, NextCap * sizeof(wchar_t));
    if (Next == NULL)
    {
        return false;
    }
    B->Data = Next;
    B->Cap = NextCap;
    return true;
}

static inline bool palWideBufPush(PalWideBuf* B, wchar_t Ch)
{
    if (!palWideBufReserve(B, 1U))
    {
        return false;
    }
    B->Data[B->Len++] = Ch;
    return true;
}

static inline bool palWideBufAppend(PalWideBuf* B, const wchar_t* Src, size_t Count)
{
    if (Count == 0U)
    {
        return true;
    }
    if (!palWideBufReserve(B, Count))
    {
        return false;
    }
    memcpy(B->Data + B->Len, Src, Count * sizeof(wchar_t));
    B->Len += Count;
    return true;
}

static inline void palWideBufFree(PalWideBuf* B)
{
    free(B->Data);
    B->Data = NULL;
    B->Len = 0U;
    B->Cap = 0U;
}

static inline ptrdiff_t palReadWinHandle(HANDLE Handle, uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    if (Len == 0U)
    {
        return 0;
    }
    if (Buf == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    const DWORD Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFFU : (DWORD)Len;
    DWORD ReadBytes = 0U;
    if (!ReadFile(Handle, Buf, Chunk, &ReadBytes, NULL))
    {
        const DWORD Err = GetLastError();
        if (Err == ERROR_BROKEN_PIPE || Err == ERROR_HANDLE_EOF)
        {
            return 0;
        }
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return (ptrdiff_t)ReadBytes;
}

static inline ptrdiff_t palWriteWinHandle(HANDLE Handle, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    if (Len == 0U)
    {
        return 0;
    }
    if (Buf == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    const DWORD Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFFU : (DWORD)Len;
    DWORD Written = 0U;
    if (!WriteFile(Handle, Buf, Chunk, &Written, NULL))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return (ptrdiff_t)Written;
}
#else
#include <limits.h>

static inline int palI64ToPosixFd(int64_t Raw)
{
    if (Raw < 0 || Raw > (int64_t)INT_MAX)
    {
        return -1;
    }
    return (int)Raw;
}

void palIgnoreSigpipeOnce(void);

static inline void palSetCloexec(int Fd)
{
    const int Flags = fcntl(Fd, F_GETFD);
    if (Flags >= 0)
    {
        (void)fcntl(Fd, F_SETFD, Flags | FD_CLOEXEC);
    }
}

static inline ptrdiff_t palReadPosixFd(int Fd, uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    if (Len == 0U)
    {
        return 0;
    }
    if (Buf == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    const size_t Chunk = Len > (size_t)INT_MAX ? (size_t)INT_MAX : Len;
    for (;;)
    {
        const ssize_t Res = read(Fd, Buf, Chunk);
        if (Res < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            palSetErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)Res;
    }
}

static inline ptrdiff_t palWritePosixFd(int Fd, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    if (Len == 0U)
    {
        return 0;
    }
    if (Buf == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    palIgnoreSigpipeOnce();
    const size_t Chunk = Len > (size_t)INT_MAX ? (size_t)INT_MAX : Len;
    for (;;)
    {
        const ssize_t Res = write(Fd, Buf, Chunk);
        if (Res < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            palSetErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)Res;
    }
}
#endif

// Shared POSIX process-environment mutex (implemented in pal_env.c, consumed by pal_proc.c).
void palEnvLock(void);
void palEnvUnlock(void);

// Internal Winsock readiness & reactor helpers (implemented in pal_net.c / task_reactor.c).
bool palNetEnsureReady(void);
void palNetCloseRawNoReactor(int64_t Sock);
void inkReactorNotifySocketClosing(int64_t Sock);
int32_t palNetPollOnce(int64_t Sock, uint32_t Events, int32_t TimeoutMs, uint32_t* OutRevents, int32_t* OutErr);
#if defined(_WIN32)
bool palNetCreateLoopbackPair(int64_t* OutReadSock, int64_t* OutWriteSock);
void palNetWakeLoopback(int64_t WriteSock);
void palNetDrainLoopback(int64_t ReadSock);
int32_t palNetWsaPollMany(void* Pfds, uint32_t Count, int32_t TimeoutMs, int32_t* OutErr);
#endif

#endif
