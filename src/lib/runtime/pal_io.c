#include "ink/runtime/runtime.h"
#include "pal_internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <io.h>
#include <winerror.h>
#else
#include <signal.h>
#include <unistd.h>

static void palIgnoreSigpipeCallback(void)
{
    (void)signal(SIGPIPE, SIG_IGN);
}

void palIgnoreSigpipeOnce(void)
{
    static InkOsOnce SigpipeOnce = INK_OS_ONCE_INIT;
    osCallOnce(&SigpipeOnce, palIgnoreSigpipeCallback);
}
#endif

// IoErrorKind discriminant values matching std.io.IoErrorKind.
enum
{
    INK_IO_ERR_NOT_FOUND = 0,
    INK_IO_ERR_PERMISSION_DENIED = 1,
    INK_IO_ERR_CONNECTION_REFUSED = 2,
    INK_IO_ERR_CONNECTION_RESET = 3,
    INK_IO_ERR_CONNECTION_ABORTED = 4,
    INK_IO_ERR_NOT_CONNECTED = 5,
    INK_IO_ERR_ADDR_IN_USE = 6,
    INK_IO_ERR_ADDR_NOT_AVAILABLE = 7,
    INK_IO_ERR_BROKEN_PIPE = 8,
    INK_IO_ERR_ALREADY_EXISTS = 9,
    INK_IO_ERR_WOULD_BLOCK = 10,
    INK_IO_ERR_INVALID_INPUT = 11,
    INK_IO_ERR_INVALID_DATA = 12,
    INK_IO_ERR_TIMED_OUT = 13,
    INK_IO_ERR_WRITE_ZERO = 14,
    INK_IO_ERR_INTERRUPTED = 15,
    INK_IO_ERR_UNEXPECTED_EOF = 16,
    INK_IO_ERR_UNSUPPORTED = 17,
    INK_IO_ERR_OUT_OF_MEMORY = 18,
    INK_IO_ERR_OTHER = 19,
    INK_IO_ERR_DIRECTORY_NOT_EMPTY = 20,
    INK_IO_ERR_IS_A_DIRECTORY = 21,
    INK_IO_ERR_NOT_A_DIRECTORY = 22,
    INK_IO_ERR_STORAGE_FULL = 23,
    INK_IO_ERR_READ_ONLY_FILESYSTEM = 24,
    INK_IO_ERR_FILE_TOO_LARGE = 25,
    INK_IO_ERR_CROSSES_DEVICES = 26,
};

uint32_t __ink_os_err_to_io_kind(int32_t OsErr)
{
#if defined(_WIN32)
    switch ((DWORD)OsErr)
    {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
    case ERROR_BAD_NETPATH:
    case ERROR_BAD_NET_NAME:
    case WSAHOST_NOT_FOUND:
    case WSANO_DATA:
        return INK_IO_ERR_NOT_FOUND;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
    case ERROR_PRIVILEGE_NOT_HELD:
    case WSAEACCES:
        return INK_IO_ERR_PERMISSION_DENIED;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
        return INK_IO_ERR_ALREADY_EXISTS;
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA:
    case ERROR_PIPE_NOT_CONNECTED:
        return INK_IO_ERR_BROKEN_PIPE;
    case ERROR_DIR_NOT_EMPTY:
        return INK_IO_ERR_DIRECTORY_NOT_EMPTY;
    case ERROR_DIRECTORY:
        return INK_IO_ERR_NOT_A_DIRECTORY;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return INK_IO_ERR_STORAGE_FULL;
    case ERROR_WRITE_PROTECT:
        return INK_IO_ERR_READ_ONLY_FILESYSTEM;
    case ERROR_NOT_SAME_DEVICE:
        return INK_IO_ERR_CROSSES_DEVICES;
    case ERROR_INVALID_PARAMETER:
    case ERROR_INVALID_HANDLE:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_NOT_A_REPARSE_POINT:
    case ERROR_FILENAME_EXCED_RANGE:
    case WSAEINVAL:
    case WSAENOTSOCK:
        return INK_IO_ERR_INVALID_INPUT;
    case ERROR_INVALID_DATA:
    case ERROR_NO_UNICODE_TRANSLATION:
        return INK_IO_ERR_INVALID_DATA;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return INK_IO_ERR_OUT_OF_MEMORY;
    case ERROR_NOT_SUPPORTED:
    case ERROR_CALL_NOT_IMPLEMENTED:
    case WSAEOPNOTSUPP:
        return INK_IO_ERR_UNSUPPORTED;
    case ERROR_SEM_TIMEOUT:
    case WAIT_TIMEOUT:
    case WSAETIMEDOUT:
        return INK_IO_ERR_TIMED_OUT;
    case WSAEWOULDBLOCK:
    case WSATRY_AGAIN:
        return INK_IO_ERR_WOULD_BLOCK;
    case WSAEADDRINUSE:
        return INK_IO_ERR_ADDR_IN_USE;
    case WSAEADDRNOTAVAIL:
        return INK_IO_ERR_ADDR_NOT_AVAILABLE;
    case WSAECONNABORTED:
        return INK_IO_ERR_CONNECTION_ABORTED;
    case WSAECONNRESET:
        return INK_IO_ERR_CONNECTION_RESET;
    case WSAENOTCONN:
        return INK_IO_ERR_NOT_CONNECTED;
    case WSAECONNREFUSED:
        return INK_IO_ERR_CONNECTION_REFUSED;
    case ERROR_OPERATION_ABORTED:
    case WSAEINTR:
        return INK_IO_ERR_INTERRUPTED;
    default:
        return INK_IO_ERR_OTHER;
    }
#else
    switch (OsErr)
    {
    case ENOENT:
        return INK_IO_ERR_NOT_FOUND;
    case EACCES:
    case EPERM:
        return INK_IO_ERR_PERMISSION_DENIED;
    case ECONNREFUSED:
        return INK_IO_ERR_CONNECTION_REFUSED;
    case ECONNRESET:
        return INK_IO_ERR_CONNECTION_RESET;
    case ECONNABORTED:
        return INK_IO_ERR_CONNECTION_ABORTED;
    case ENOTCONN:
        return INK_IO_ERR_NOT_CONNECTED;
    case EADDRINUSE:
        return INK_IO_ERR_ADDR_IN_USE;
    case EADDRNOTAVAIL:
        return INK_IO_ERR_ADDR_NOT_AVAILABLE;
    case EPIPE:
        return INK_IO_ERR_BROKEN_PIPE;
    case EEXIST:
        return INK_IO_ERR_ALREADY_EXISTS;
    case EAGAIN:
#if defined(EWOULDBLOCK) && EWOULDBLOCK != EAGAIN
    case EWOULDBLOCK:
#endif
        return INK_IO_ERR_WOULD_BLOCK;
    case ENOTEMPTY:
        return INK_IO_ERR_DIRECTORY_NOT_EMPTY;
    case EISDIR:
        return INK_IO_ERR_IS_A_DIRECTORY;
    case ENOTDIR:
        return INK_IO_ERR_NOT_A_DIRECTORY;
    case ENOSPC:
#if defined(EDQUOT)
    case EDQUOT:
#endif
        return INK_IO_ERR_STORAGE_FULL;
    case EROFS:
        return INK_IO_ERR_READ_ONLY_FILESYSTEM;
    case EFBIG:
        return INK_IO_ERR_FILE_TOO_LARGE;
    case EXDEV:
        return INK_IO_ERR_CROSSES_DEVICES;
    case EINVAL:
    case EBADF:
    case ENOTSOCK:
    case ENAMETOOLONG:
        return INK_IO_ERR_INVALID_INPUT;
#if defined(EILSEQ)
    case EILSEQ:
        return INK_IO_ERR_INVALID_DATA;
#endif
    case ETIMEDOUT:
        return INK_IO_ERR_TIMED_OUT;
    case EINTR:
        return INK_IO_ERR_INTERRUPTED;
    case ENOSYS:
    case EOPNOTSUPP:
#if defined(ENOTSUP) && ENOTSUP != EOPNOTSUPP
    case ENOTSUP:
#endif
        return INK_IO_ERR_UNSUPPORTED;
    case ENOMEM:
        return INK_IO_ERR_OUT_OF_MEMORY;
    default:
        return INK_IO_ERR_OTHER;
    }
#endif
}

static size_t copyUtf8Truncated(const uint8_t* Src, size_t SrcLen, uint8_t* OutBuf, size_t OutCap)
{
    if (SrcLen <= OutCap)
    {
        memcpy(OutBuf, Src, SrcLen);
        return SrcLen;
    }
    // Truncate cleanly on a UTF-8 codepoint boundary.
    size_t Len = OutCap;
    while (Len > 0U && (Src[Len] & 0xC0U) == 0x80U)
    {
        --Len;
    }
    if (Len > 0U)
    {
        memcpy(OutBuf, Src, Len);
    }
    return Len;
}

size_t __ink_os_err_message(int32_t OsErr, uint8_t* OutBuf, size_t OutCap)
{
    if (OutBuf == NULL || OutCap == 0U)
    {
        return 0U;
    }
#if defined(_WIN32)
    LPWSTR Wide = NULL;
    const DWORD WLen = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)OsErr, 0, (LPWSTR)&Wide, 0, NULL);
    if (WLen == 0U || Wide == NULL)
    {
        if (Wide != NULL)
        {
            LocalFree(Wide);
        }
        const int N = snprintf((char*)OutBuf, OutCap, "os error %d", (int)OsErr);
        return N > 0 ? ((size_t)N < OutCap ? (size_t)N : OutCap - 1U) : 0U;
    }
    DWORD Trim = WLen;
    while (Trim > 0U && (Wide[Trim - 1U] == L'\r' || Wide[Trim - 1U] == L'\n' || Wide[Trim - 1U] == L' '))
    {
        --Trim;
    }
    size_t ResultLen = 0U;
    if (Trim > 0U)
    {
        const int CapInt = OutCap > (size_t)INT32_MAX ? INT32_MAX : (int)OutCap;
        const int Direct = WideCharToMultiByte(CP_UTF8, 0, Wide, (int)Trim, (char*)OutBuf, CapInt, NULL, NULL);
        if (Direct > 0)
        {
            ResultLen = (size_t)Direct;
        }
        else if (GetLastError() == ERROR_INSUFFICIENT_BUFFER)
        {
            const int Needed = WideCharToMultiByte(CP_UTF8, 0, Wide, (int)Trim, NULL, 0, NULL, NULL);
            if (Needed > 0)
            {
                uint8_t* Tmp = (uint8_t*)malloc((size_t)Needed);
                if (Tmp != NULL)
                {
                    const int Written = WideCharToMultiByte(CP_UTF8, 0, Wide, (int)Trim, (char*)Tmp, Needed, NULL, NULL);
                    if (Written > 0)
                    {
                        ResultLen = copyUtf8Truncated(Tmp, (size_t)Written, OutBuf, OutCap);
                    }
                    free(Tmp);
                }
            }
        }
    }
    LocalFree(Wide);
    return ResultLen;
#else
    char MsgBuf[256];
    MsgBuf[0] = '\0';
    const char* Msg = NULL;
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
    Msg = strerror_r(OsErr, MsgBuf, sizeof(MsgBuf));
#else
    if (strerror_r(OsErr, MsgBuf, sizeof(MsgBuf)) == 0)
    {
        Msg = MsgBuf;
    }
#endif
    if (Msg == NULL || Msg[0] == '\0')
    {
        const int N = snprintf((char*)OutBuf, OutCap, "os error %d", (int)OsErr);
        return N > 0 ? ((size_t)N < OutCap ? (size_t)N : OutCap - 1U) : 0U;
    }
    return copyUtf8Truncated((const uint8_t*)Msg, strlen(Msg), OutBuf, OutCap);
#endif
}

#if defined(_WIN32)
static InkOsLock WinConsoleInLock = INK_OS_LOCK_INIT;
static uint8_t WinConsoleInPending[16];
static size_t WinConsoleInPendingOff = 0U;
static size_t WinConsoleInPendingLen = 0U;
static wchar_t WinConsoleInHighSurrogate = 0U;

static size_t winUtf8ChunkBoundary(const uint8_t* Buf, size_t MaxLen)
{
    if (MaxLen == 0U)
    {
        return 0U;
    }
    size_t End = MaxLen;
    // Do not split inside a trailing multi-byte UTF-8 sequence when chunking console output.
    size_t Back = 0U;
    while (Back < 4U && Back < End && (Buf[End - 1U - Back] & 0xC0U) == 0x80U)
    {
        ++Back;
    }
    if (Back < End)
    {
        const uint8_t Lead = Buf[End - 1U - Back];
        size_t Expected = 1U;
        if ((Lead & 0xE0U) == 0xC0U)
        {
            Expected = 2U;
        }
        else if ((Lead & 0xF0U) == 0xE0U)
        {
            Expected = 3U;
        }
        else if ((Lead & 0xF8U) == 0xF0U)
        {
            Expected = 4U;
        }
        if (Back + 1U < Expected && End > Back + 1U)
        {
            End -= (Back + 1U);
        }
    }
    return End;
}

static ptrdiff_t palWriteWinConsole(HANDLE Handle, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    // Cap each WriteConsoleW call well below Windows conhost's 32-64 KB heap limit.
    const size_t ChunkCap = 8192U;
    size_t Take = Len > ChunkCap ? winUtf8ChunkBoundary(Buf, ChunkCap) : Len;
    if (Take == 0U)
    {
        Take = Len < ChunkCap ? Len : ChunkCap;
    }
    wchar_t WideBuf[8192];
    const int WLen = MultiByteToWideChar(CP_UTF8, 0, (const char*)Buf, (int)Take, WideBuf, (int)(sizeof(WideBuf) / sizeof(WideBuf[0])));
    if (WLen <= 0)
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    DWORD WrittenChars = 0U;
    if (!WriteConsoleW(Handle, WideBuf, (DWORD)WLen, &WrittenChars, NULL))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return (ptrdiff_t)Take;
}

static ptrdiff_t palReadWinConsole(HANDLE Handle, uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    osLockAcquire(&WinConsoleInLock);
    if (WinConsoleInPendingOff < WinConsoleInPendingLen)
    {
        const size_t Avail = WinConsoleInPendingLen - WinConsoleInPendingOff;
        const size_t Copy = Avail < Len ? Avail : Len;
        memcpy(Buf, WinConsoleInPending + WinConsoleInPendingOff, Copy);
        WinConsoleInPendingOff += Copy;
        if (WinConsoleInPendingOff == WinConsoleInPendingLen)
        {
            WinConsoleInPendingOff = 0U;
            WinConsoleInPendingLen = 0U;
        }
        osLockRelease(&WinConsoleInLock);
        return (ptrdiff_t)Copy;
    }

    // Reserve enough room to encode into UTF-8; read up to min(256, max(1, Len / 4)) UTF-16 code units.
    DWORD ReadCharsCap = (DWORD)(Len / 4U);
    if (ReadCharsCap == 0U)
    {
        ReadCharsCap = 1U;
    }
    if (ReadCharsCap > 256U)
    {
        ReadCharsCap = 256U;
    }
    wchar_t WideBuf[257];
    size_t StartIdx = 0U;
    if (WinConsoleInHighSurrogate != 0U)
    {
        WideBuf[0] = WinConsoleInHighSurrogate;
        WinConsoleInHighSurrogate = 0U;
        StartIdx = 1U;
    }
    DWORD ReadChars = 0U;
    if (!ReadConsoleW(Handle, WideBuf + StartIdx, ReadCharsCap, &ReadChars, NULL))
    {
        const DWORD Err = GetLastError();
        if (StartIdx == 1U)
        {
            WinConsoleInHighSurrogate = WideBuf[0];
        }
        osLockRelease(&WinConsoleInLock);
        if (Err == ERROR_BROKEN_PIPE || Err == ERROR_HANDLE_EOF)
        {
            return 0;
        }
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    size_t TotalWide = StartIdx + (size_t)ReadChars;
    if (TotalWide == 0U)
    {
        osLockRelease(&WinConsoleInLock);
        return 0;
    }
    if (TotalWide > 0U && WideBuf[TotalWide - 1U] >= 0xD800U && WideBuf[TotalWide - 1U] <= 0xDBFFU)
    {
        WinConsoleInHighSurrogate = WideBuf[TotalWide - 1U];
        --TotalWide;
        if (TotalWide == 0U)
        {
            osLockRelease(&WinConsoleInLock);
            return palReadWinConsole(Handle, Buf, Len, OutErr);
        }
    }
    if (Len >= TotalWide * 3U)
    {
        const int OutBytes = WideCharToMultiByte(CP_UTF8, 0, WideBuf, (int)TotalWide, (char*)Buf, (int)Len, NULL, NULL);
        osLockRelease(&WinConsoleInLock);
        if (OutBytes < 0)
        {
            palSetErr(OutErr, (int32_t)GetLastError());
            return -1;
        }
        return (ptrdiff_t)OutBytes;
    }
    // Small caller buffer (Len < 4): convert single code point into pending scratch buffer.
    const int OutBytes = WideCharToMultiByte(CP_UTF8, 0, WideBuf, (int)TotalWide, (char*)WinConsoleInPending, (int)sizeof(WinConsoleInPending), NULL, NULL);
    if (OutBytes <= 0)
    {
        osLockRelease(&WinConsoleInLock);
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    const size_t Copy = (size_t)OutBytes < Len ? (size_t)OutBytes : Len;
    memcpy(Buf, WinConsoleInPending, Copy);
    if (Copy < (size_t)OutBytes)
    {
        WinConsoleInPendingOff = Copy;
        WinConsoleInPendingLen = (size_t)OutBytes;
    }
    osLockRelease(&WinConsoleInLock);
    return (ptrdiff_t)Copy;
}
#endif

ptrdiff_t __ink_io_stdin_read(uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
#if defined(_WIN32)
    HANDLE Handle = GetStdHandle(STD_INPUT_HANDLE);
    if (Handle == NULL)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    if (Handle == INVALID_HANDLE_VALUE)
    {
        const DWORD Err = GetLastError();
        palSetErr(OutErr, Err != 0U ? (int32_t)Err : INK_OS_EBADF);
        return -1;
    }
    DWORD ConsoleMode = 0U;
    if (GetConsoleMode(Handle, &ConsoleMode) != 0)
    {
        return palReadWinConsole(Handle, Buf, Len, OutErr);
    }
    return palReadWinHandle(Handle, Buf, Len, OutErr);
#else
    return palReadPosixFd(STDIN_FILENO, Buf, Len, OutErr);
#endif
}

static ptrdiff_t writeStdStream(bool IsErr, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
#if defined(_WIN32)
    HANDLE Handle = GetStdHandle(IsErr ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    if (Handle == NULL)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    if (Handle == INVALID_HANDLE_VALUE)
    {
        const DWORD Err = GetLastError();
        palSetErr(OutErr, Err != 0U ? (int32_t)Err : INK_OS_EBADF);
        return -1;
    }
    DWORD ConsoleMode = 0U;
    if (GetConsoleMode(Handle, &ConsoleMode) != 0)
    {
        return palWriteWinConsole(Handle, Buf, Len, OutErr);
    }
    return palWriteWinHandle(Handle, Buf, Len, OutErr);
#else
    return palWritePosixFd(IsErr ? STDERR_FILENO : STDOUT_FILENO, Buf, Len, OutErr);
#endif
}

ptrdiff_t __ink_io_stdout_write(const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    return writeStdStream(false, Buf, Len, OutErr);
}

int32_t __ink_io_stdout_flush(int32_t* OutErr)
{
    // PAL stdout writes directly to OS handles/fds (no C stdio buffering), so flush is a no-op.
    palSetErr(OutErr, 0);
    return 0;
}

ptrdiff_t __ink_io_stderr_write(const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    return writeStdStream(true, Buf, Len, OutErr);
}

int32_t __ink_io_stderr_flush(int32_t* OutErr)
{
    // PAL stderr writes directly to OS handles/fds (no C stdio buffering), so flush is a no-op.
    palSetErr(OutErr, 0);
    return 0;
}

bool __ink_io_is_tty(uint32_t StreamId)
{
#if defined(_WIN32)
    DWORD StdId = 0U;
    if (StreamId == 0U)
    {
        StdId = STD_INPUT_HANDLE;
    }
    else if (StreamId == 1U)
    {
        StdId = STD_OUTPUT_HANDLE;
    }
    else if (StreamId == 2U)
    {
        StdId = STD_ERROR_HANDLE;
    }
    else
    {
        return false;
    }
    HANDLE Handle = GetStdHandle(StdId);
    if (Handle == NULL || Handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    DWORD Mode = 0U;
    return GetConsoleMode(Handle, &Mode) != 0;
#else
    if (StreamId > 2U)
    {
        return false;
    }
    const int Fd = StreamId == 0U ? STDIN_FILENO : (StreamId == 1U ? STDOUT_FILENO : STDERR_FILENO);
    return isatty(Fd) != 0;
#endif
}
