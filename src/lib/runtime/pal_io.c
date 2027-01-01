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
        return INK_IO_ERR_BROKEN_PIPE;
    case ERROR_INVALID_PARAMETER:
    case ERROR_INVALID_HANDLE:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_DIRECTORY:
    case ERROR_DIR_NOT_EMPTY:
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
    case EINVAL:
    case EBADF:
    case ENOTSOCK:
    case ENAMETOOLONG:
    case EISDIR:
    case ENOTDIR:
    case ENOTEMPTY:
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
