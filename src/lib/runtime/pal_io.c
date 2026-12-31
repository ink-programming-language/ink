#include "ink/runtime/runtime.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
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
        return INK_IO_ERR_NOT_FOUND;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION:
    case 10013: // WSAEACCES
        return INK_IO_ERR_PERMISSION_DENIED;
    case ERROR_ALREADY_EXISTS:
    case ERROR_FILE_EXISTS:
        return INK_IO_ERR_ALREADY_EXISTS;
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA:
        return INK_IO_ERR_BROKEN_PIPE;
    case ERROR_INVALID_PARAMETER:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_DIRECTORY:
    case 10022: // WSAEINVAL
        return INK_IO_ERR_INVALID_INPUT;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return INK_IO_ERR_OUT_OF_MEMORY;
    case ERROR_NOT_SUPPORTED:
    case ERROR_CALL_NOT_IMPLEMENTED:
        return INK_IO_ERR_UNSUPPORTED;
    case ERROR_SEM_TIMEOUT:
    case WAIT_TIMEOUT:
    case 10060: // WSAETIMEDOUT
        return INK_IO_ERR_TIMED_OUT;
    case 10035: // WSAEWOULDBLOCK
        return INK_IO_ERR_WOULD_BLOCK;
    case 10048: // WSAEADDRINUSE
        return INK_IO_ERR_ADDR_IN_USE;
    case 10049: // WSAEADDRNOTAVAIL
        return INK_IO_ERR_ADDR_NOT_AVAILABLE;
    case 10053: // WSAECONNABORTED
        return INK_IO_ERR_CONNECTION_ABORTED;
    case 10054: // WSAECONNRESET
        return INK_IO_ERR_CONNECTION_RESET;
    case 10057: // WSAENOTCONN
        return INK_IO_ERR_NOT_CONNECTED;
    case 10061: // WSAECONNREFUSED
        return INK_IO_ERR_CONNECTION_REFUSED;
    case 10004: // WSAEINTR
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
    case ENAMETOOLONG:
    case EISDIR:
    case ENOTDIR:
        return INK_IO_ERR_INVALID_INPUT;
    case ETIMEDOUT:
        return INK_IO_ERR_TIMED_OUT;
    case EINTR:
        return INK_IO_ERR_INTERRUPTED;
    case ENOSYS:
    case EOPNOTSUPP:
        return INK_IO_ERR_UNSUPPORTED;
    case ENOMEM:
        return INK_IO_ERR_OUT_OF_MEMORY;
    default:
        return INK_IO_ERR_OTHER;
    }
#endif
}

size_t __ink_os_err_message(int32_t OsErr, uint8_t* OutBuf, size_t OutCap)
{
    if (OutBuf == NULL || OutCap == 0U)
    {
        return 0U;
    }
#if defined(_WIN32)
    wchar_t Wide[256];
    const DWORD WLen = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)OsErr, 0, Wide, (DWORD)(sizeof(Wide) / sizeof(Wide[0])), NULL);
    if (WLen == 0U)
    {
        const int N = snprintf((char*)OutBuf, OutCap, "os error %d", (int)OsErr);
        return N > 0 ? ((size_t)N < OutCap ? (size_t)N : OutCap - 1U) : 0U;
    }
    DWORD Trim = WLen;
    while (Trim > 0U && (Wide[Trim - 1U] == L'\r' || Wide[Trim - 1U] == L'\n' || Wide[Trim - 1U] == L' '))
    {
        --Trim;
    }
    const int Utf8Len = WideCharToMultiByte(CP_UTF8, 0, Wide, (int)Trim, (char*)OutBuf, (int)OutCap, NULL, NULL);
    return Utf8Len > 0 ? (size_t)Utf8Len : 0U;
#else
    const char* Msg = strerror(OsErr);
    if (Msg == NULL)
    {
        return 0U;
    }
    const size_t Len = strlen(Msg);
    const size_t CopyLen = Len < OutCap ? Len : OutCap;
    memcpy(OutBuf, Msg, CopyLen);
    return CopyLen;
#endif
}

ptrdiff_t __ink_io_stdin_read(uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    if (OutErr != NULL)
    {
        *OutErr = 0;
    }
    if (Len == 0U)
    {
        return 0;
    }
#if defined(_WIN32)
    HANDLE Handle = GetStdHandle(STD_INPUT_HANDLE);
    if (Handle == NULL || Handle == INVALID_HANDLE_VALUE)
    {
        if (OutErr != NULL)
        {
            *OutErr = (int32_t)GetLastError();
        }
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
        if (OutErr != NULL)
        {
            *OutErr = (int32_t)Err;
        }
        return -1;
    }
    return (ptrdiff_t)ReadBytes;
#else
    for (;;)
    {
        const ssize_t Res = read(STDIN_FILENO, Buf, Len);
        if (Res < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            if (OutErr != NULL)
            {
                *OutErr = errno;
            }
            return -1;
        }
        return (ptrdiff_t)Res;
    }
#endif
}

static ptrdiff_t writeStdStream(bool IsErr, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    if (OutErr != NULL)
    {
        *OutErr = 0;
    }
    if (Len == 0U)
    {
        return 0;
    }
#if defined(_WIN32)
    HANDLE Handle = GetStdHandle(IsErr ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    if (Handle == NULL || Handle == INVALID_HANDLE_VALUE)
    {
        if (OutErr != NULL)
        {
            *OutErr = (int32_t)GetLastError();
        }
        return -1;
    }
    const DWORD Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFFU : (DWORD)Len;
    DWORD Written = 0U;
    if (!WriteFile(Handle, Buf, Chunk, &Written, NULL))
    {
        if (OutErr != NULL)
        {
            *OutErr = (int32_t)GetLastError();
        }
        return -1;
    }
    return (ptrdiff_t)Written;
#else
    const int Fd = IsErr ? STDERR_FILENO : STDOUT_FILENO;
    for (;;)
    {
        const ssize_t Res = write(Fd, Buf, Len);
        if (Res < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            if (OutErr != NULL)
            {
                *OutErr = errno;
            }
            return -1;
        }
        return (ptrdiff_t)Res;
    }
#endif
}

ptrdiff_t __ink_io_stdout_write(const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    return writeStdStream(false, Buf, Len, OutErr);
}

int32_t __ink_io_stdout_flush(int32_t* OutErr)
{
    if (OutErr != NULL)
    {
        *OutErr = 0;
    }
    fflush(stdout);
    return 0;
}

ptrdiff_t __ink_io_stderr_write(const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    return writeStdStream(true, Buf, Len, OutErr);
}

int32_t __ink_io_stderr_flush(int32_t* OutErr)
{
    if (OutErr != NULL)
    {
        *OutErr = 0;
    }
    fflush(stderr);
    return 0;
}

bool __ink_io_is_tty(uint32_t StreamId)
{
#if defined(_WIN32)
    DWORD StdId = STD_OUTPUT_HANDLE;
    if (StreamId == 0U)
    {
        StdId = STD_INPUT_HANDLE;
    }
    else if (StreamId == 2U)
    {
        StdId = STD_ERROR_HANDLE;
    }
    HANDLE Handle = GetStdHandle(StdId);
    if (Handle == NULL || Handle == INVALID_HANDLE_VALUE)
    {
        return false;
    }
    DWORD Mode = 0U;
    return GetConsoleMode(Handle, &Mode) != 0;
#else
    const int Fd = StreamId == 0U ? STDIN_FILENO : (StreamId == 2U ? STDERR_FILENO : STDOUT_FILENO);
    return isatty(Fd) != 0;
#endif
}
