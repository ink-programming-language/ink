#include "ink/runtime/runtime.h"
#include "pal_internal.h"
#include "pal_utf.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <winioctl.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

enum
{
    INK_FS_OPEN_READ = 1U << 0U,
    INK_FS_OPEN_WRITE = 1U << 1U,
    INK_FS_OPEN_APPEND = 1U << 2U,
    INK_FS_OPEN_CREATE = 1U << 3U,
    INK_FS_OPEN_CREATE_NEW = 1U << 4U,
    INK_FS_OPEN_TRUNCATE = 1U << 5U,
};

enum
{
    INK_FS_TYPE_OTHER = 0U,
    INK_FS_TYPE_FILE = 1U,
    INK_FS_TYPE_DIR = 2U,
    INK_FS_TYPE_SYMLINK = 3U,
};

typedef struct InkFsMetadata
{
        uint64_t Size;
        uint32_t FileType;
        uint32_t Readonly;
        int64_t ModifiedSecs;
        uint32_t ModifiedNanos;
        uint32_t Pad0;
        int64_t CreatedSecs;
        uint32_t CreatedNanos;
        uint32_t Pad1;
        int64_t AccessedSecs;
        uint32_t AccessedNanos;
        uint32_t Pad2;
} InkFsMetadata;

_Static_assert(sizeof(InkFsMetadata) == 64U, "InkFsMetadata size must match std.fs.RawFsMetadata (64 bytes)");
_Static_assert(offsetof(InkFsMetadata, Size) == 0U, "InkFsMetadata.Size offset");
_Static_assert(offsetof(InkFsMetadata, FileType) == 8U, "InkFsMetadata.FileType offset");
_Static_assert(offsetof(InkFsMetadata, Readonly) == 12U, "InkFsMetadata.Readonly offset");
_Static_assert(offsetof(InkFsMetadata, ModifiedSecs) == 16U, "InkFsMetadata.ModifiedSecs offset");
_Static_assert(offsetof(InkFsMetadata, ModifiedNanos) == 24U, "InkFsMetadata.ModifiedNanos offset");
_Static_assert(offsetof(InkFsMetadata, CreatedSecs) == 32U, "InkFsMetadata.CreatedSecs offset");
_Static_assert(offsetof(InkFsMetadata, CreatedNanos) == 40U, "InkFsMetadata.CreatedNanos offset");
_Static_assert(offsetof(InkFsMetadata, AccessedSecs) == 48U, "InkFsMetadata.AccessedSecs offset");
_Static_assert(offsetof(InkFsMetadata, AccessedNanos) == 56U, "InkFsMetadata.AccessedNanos offset");

#if defined(_WIN32)
// Mirrors WinNT REPARSE_DATA_BUFFER (unavailable without the Windows DDK).
typedef struct InkWinReparseDataBuffer
{
        ULONG ReparseTag;
        USHORT ReparseDataLength;
        USHORT Reserved;
        union
        {
                struct
                {
                        USHORT SubstituteNameOffset;
                        USHORT SubstituteNameLength;
                        USHORT PrintNameOffset;
                        USHORT PrintNameLength;
                        ULONG Flags;
                        WCHAR PathBuffer[1];
                } SymbolicLinkReparseBuffer;
                struct
                {
                        USHORT SubstituteNameOffset;
                        USHORT SubstituteNameLength;
                        USHORT PrintNameOffset;
                        USHORT PrintNameLength;
                        WCHAR PathBuffer[1];
                } MountPointReparseBuffer;
                struct
                {
                        UCHAR DataBuffer[1];
                } GenericReparseBuffer;
        } Data;
} InkWinReparseDataBuffer;

static bool winIsSymlinkReparseTag(DWORD Tag)
{
    return Tag == IO_REPARSE_TAG_SYMLINK || Tag == IO_REPARSE_TAG_MOUNT_POINT;
}

static uint32_t winAttrTagToFileType(DWORD Attr, DWORD ReparseTag)
{
    if ((Attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0U && winIsSymlinkReparseTag(ReparseTag))
    {
        return INK_FS_TYPE_SYMLINK;
    }
    if ((Attr & FILE_ATTRIBUTE_DIRECTORY) != 0U)
    {
        return INK_FS_TYPE_DIR;
    }
    return INK_FS_TYPE_FILE;
}

static DWORD winQueryReparseTag(const wchar_t* WidePath)
{
    size_t Len = wcslen(WidePath);
    while (Len > 1U && (WidePath[Len - 1U] == L'\\' || WidePath[Len - 1U] == L'/'))
    {
        if (Len == 3U && WidePath[1] == L':')
        {
            break;
        }
        if (Len == 7U && WidePath[0] == L'\\' && WidePath[1] == L'\\' && WidePath[2] == L'?' && WidePath[3] == L'\\' && WidePath[5] == L':')
        {
            break;
        }
        // Preserve \\server\share\ root trailing separator.
        if (Len > 4U && (WidePath[0] == L'\\' || WidePath[0] == L'/') && (WidePath[1] == L'\\' || WidePath[1] == L'/') && WidePath[2] != L'?')
        {
            size_t Slashes = 0U;
            for (size_t K = 2U; K < Len - 1U; ++K)
            {
                if (WidePath[K] == L'\\' || WidePath[K] == L'/')
                {
                    ++Slashes;
                }
            }
            if (Slashes <= 1U)
            {
                break;
            }
        }
        --Len;
    }
    wchar_t StackTrim[320];
    wchar_t* Trimmed = NULL;
    const wchar_t* QueryPath = WidePath;
    if (WidePath[Len] != L'\0')
    {
        if (Len < (sizeof(StackTrim) / sizeof(StackTrim[0])))
        {
            memcpy(StackTrim, WidePath, Len * sizeof(wchar_t));
            StackTrim[Len] = L'\0';
            QueryPath = StackTrim;
        }
        else
        {
            Trimmed = (wchar_t*)malloc((Len + 1U) * sizeof(wchar_t));
            if (Trimmed != NULL)
            {
                memcpy(Trimmed, WidePath, Len * sizeof(wchar_t));
                Trimmed[Len] = L'\0';
                QueryPath = Trimmed;
            }
        }
    }
    WIN32_FIND_DATAW FindData;
    HANDLE Find = FindFirstFileExW(QueryPath, FindExInfoBasic, &FindData, FindExSearchNameMatch, NULL, 0U);
    free(Trimmed);
    if (Find == INVALID_HANDLE_VALUE)
    {
        return 0U;
    }
    FindClose(Find);
    return FindData.dwReserved0;
}

static void fillWinMetaFromHandleInfo(const BY_HANDLE_FILE_INFORMATION* Info, InkFsMetadata* Meta)
{
    Meta->Size = ((uint64_t)Info->nFileSizeHigh << 32U) | (uint64_t)Info->nFileSizeLow;
    Meta->FileType = (Info->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U ? INK_FS_TYPE_DIR : INK_FS_TYPE_FILE;
    Meta->Readonly = (Info->dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0U ? 1U : 0U;
    palFiletimeToUnix(Info->ftLastWriteTime, &Meta->ModifiedSecs, &Meta->ModifiedNanos);
    palFiletimeToUnix(Info->ftCreationTime, &Meta->CreatedSecs, &Meta->CreatedNanos);
    palFiletimeToUnix(Info->ftLastAccessTime, &Meta->AccessedSecs, &Meta->AccessedNanos);
}

static void fillWinMetaFromAttrData(const WIN32_FILE_ATTRIBUTE_DATA* AttrData, DWORD ReparseTag, InkFsMetadata* Meta)
{
    Meta->Size = ((uint64_t)AttrData->nFileSizeHigh << 32U) | (uint64_t)AttrData->nFileSizeLow;
    Meta->FileType = winAttrTagToFileType(AttrData->dwFileAttributes, ReparseTag);
    Meta->Readonly = (AttrData->dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0U ? 1U : 0U;
    palFiletimeToUnix(AttrData->ftLastWriteTime, &Meta->ModifiedSecs, &Meta->ModifiedNanos);
    palFiletimeToUnix(AttrData->ftCreationTime, &Meta->CreatedSecs, &Meta->CreatedNanos);
    palFiletimeToUnix(AttrData->ftLastAccessTime, &Meta->AccessedSecs, &Meta->AccessedNanos);
}

static int32_t winSinglePathOp(const uint8_t* PathPtr, size_t PathLen, BOOL (*Op)(const wchar_t*), int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    wchar_t StackWide[320];
    int32_t ConvErr = 0;
    wchar_t* Wide = palUtf8ToWideBuf(PathPtr, PathLen, StackWide, sizeof(StackWide) / sizeof(StackWide[0]), &ConvErr);
    if (Wide == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const BOOL Ok = Op(Wide);
    const DWORD Err = Ok ? 0U : GetLastError();
    palFreeWideBuf(Wide, StackWide);
    if (!Ok)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
}

static BOOL winCreateDirOp(const wchar_t* Path)
{
    return CreateDirectoryW(Path, NULL);
}

static int32_t winTwoPathOp(const uint8_t* FirstPtr, size_t FirstLen, const uint8_t* SecondPtr, size_t SecondLen, BOOL (*Op)(const wchar_t*, const wchar_t*), int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (FirstPtr == NULL || FirstLen == 0U || SecondPtr == NULL || SecondLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    wchar_t StackFirst[320];
    wchar_t StackSecond[320];
    int32_t ConvErr = 0;
    wchar_t* FirstW = palUtf8ToWideBuf(FirstPtr, FirstLen, StackFirst, sizeof(StackFirst) / sizeof(StackFirst[0]), &ConvErr);
    if (FirstW == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    wchar_t* SecondW = palUtf8ToWideBuf(SecondPtr, SecondLen, StackSecond, sizeof(StackSecond) / sizeof(StackSecond[0]), &ConvErr);
    if (SecondW == NULL)
    {
        palFreeWideBuf(FirstW, StackFirst);
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const BOOL Ok = Op(FirstW, SecondW);
    const DWORD Err = Ok ? 0U : GetLastError();
    palFreeWideBuf(FirstW, StackFirst);
    palFreeWideBuf(SecondW, StackSecond);
    if (!Ok)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
}

static BOOL winMoveReplaceOp(const wchar_t* OldW, const wchar_t* NewW)
{
    return MoveFileExW(OldW, NewW, MOVEFILE_REPLACE_EXISTING);
}

static BOOL winCopyOverwriteOp(const wchar_t* SrcW, const wchar_t* DstW)
{
    return CopyFileW(SrcW, DstW, FALSE);
}

static BOOL winHardLinkOp(const wchar_t* SrcW, const wchar_t* DstW)
{
    return CreateHardLinkW(DstW, SrcW, NULL);
}
#else
static uint32_t posixModeToFileType(mode_t Mode)
{
    if (S_ISLNK(Mode))
    {
        return INK_FS_TYPE_SYMLINK;
    }
    if (S_ISDIR(Mode))
    {
        return INK_FS_TYPE_DIR;
    }
    if (S_ISREG(Mode))
    {
        return INK_FS_TYPE_FILE;
    }
    return INK_FS_TYPE_OTHER;
}

static void fillPosixMetaFromStat(const struct stat* St, InkFsMetadata* Meta)
{
    Meta->Size = St->st_size >= 0 ? (uint64_t)St->st_size : 0ULL;
    Meta->FileType = posixModeToFileType(St->st_mode);
    Meta->Readonly = (St->st_mode & 0222) == 0 ? 1U : 0U;
#if defined(__APPLE__)
    Meta->ModifiedSecs = (int64_t)St->st_mtimespec.tv_sec;
    Meta->ModifiedNanos = (uint32_t)St->st_mtimespec.tv_nsec;
    Meta->CreatedSecs = (int64_t)St->st_birthtimespec.tv_sec;
    Meta->CreatedNanos = (uint32_t)St->st_birthtimespec.tv_nsec;
    Meta->AccessedSecs = (int64_t)St->st_atimespec.tv_sec;
    Meta->AccessedNanos = (uint32_t)St->st_atimespec.tv_nsec;
#else
    Meta->ModifiedSecs = (int64_t)St->st_mtim.tv_sec;
    Meta->ModifiedNanos = (uint32_t)St->st_mtim.tv_nsec;
    Meta->CreatedSecs = 0;
    Meta->CreatedNanos = 0U;
    Meta->AccessedSecs = (int64_t)St->st_atim.tv_sec;
    Meta->AccessedNanos = (uint32_t)St->st_atim.tv_nsec;
#endif
}

static int32_t posixSinglePathOp(const uint8_t* PathPtr, size_t PathLen, int (*Op)(const char*), int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const int Res = Op(Path);
    const int SavedErr = Res != 0 ? errno : 0;
    palFreeCStrBuf(Path, StackPath);
    if (Res != 0)
    {
        palSetErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
}

static int posixMkdirOp(const char* Path)
{
    return mkdir(Path, 0777);
}

static int32_t posixTwoPathOp(const uint8_t* FirstPtr, size_t FirstLen, const uint8_t* SecondPtr, size_t SecondLen, int (*Op)(const char*, const char*), int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (FirstPtr == NULL || FirstLen == 0U || SecondPtr == NULL || SecondLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    char StackFirst[512];
    char StackSecond[512];
    int32_t ConvErr = 0;
    char* FirstP = palUtf8ToCStrBuf(FirstPtr, FirstLen, StackFirst, sizeof(StackFirst), &ConvErr);
    if (FirstP == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    char* SecondP = palUtf8ToCStrBuf(SecondPtr, SecondLen, StackSecond, sizeof(StackSecond), &ConvErr);
    if (SecondP == NULL)
    {
        palFreeCStrBuf(FirstP, StackFirst);
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const int Res = Op(FirstP, SecondP);
    const int SavedErr = Res != 0 ? errno : 0;
    palFreeCStrBuf(FirstP, StackFirst);
    palFreeCStrBuf(SecondP, StackSecond);
    if (Res != 0)
    {
        palSetErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
}
#endif

int64_t __ink_fs_open(const uint8_t* PathPtr, size_t PathLen, uint32_t Flags, uint32_t Mode, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    (void)Mode;
    wchar_t StackWide[320];
    int32_t ConvErr = 0;
    wchar_t* Wide = palUtf8ToWideBuf(PathPtr, PathLen, StackWide, sizeof(StackWide) / sizeof(StackWide[0]), &ConvErr);
    if (Wide == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    DWORD Access = 0U;
    if ((Flags & INK_FS_OPEN_READ) != 0U)
    {
        Access |= GENERIC_READ;
    }
    const bool WantAppend = (Flags & INK_FS_OPEN_APPEND) != 0U;
    const bool WantTruncate = (Flags & INK_FS_OPEN_TRUNCATE) != 0U;
    if (WantAppend)
    {
        // On Windows, FILE_APPEND_DATA only appends atomically to EOF when FILE_WRITE_DATA is NOT set.
        Access |= FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | SYNCHRONIZE;
    }
    else if ((Flags & (INK_FS_OPEN_WRITE | INK_FS_OPEN_TRUNCATE)) != 0U)
    {
        Access |= GENERIC_WRITE;
    }
    if (Access == 0U)
    {
        Access = GENERIC_READ;
    }
    DWORD Disposition = OPEN_EXISTING;
    if ((Flags & INK_FS_OPEN_CREATE_NEW) != 0U)
    {
        Disposition = CREATE_NEW;
    }
    else if ((Flags & INK_FS_OPEN_CREATE) != 0U && WantTruncate)
    {
        Disposition = CREATE_ALWAYS;
    }
    else if ((Flags & INK_FS_OPEN_CREATE) != 0U)
    {
        Disposition = OPEN_ALWAYS;
    }
    else if (WantTruncate)
    {
        Disposition = TRUNCATE_EXISTING;
    }
    const DWORD Share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE Handle = INVALID_HANDLE_VALUE;
    DWORD Err = 0U;
    if (WantAppend && WantTruncate)
    {
        // Truncate/create via FILE_WRITE_DATA, then reopen without FILE_WRITE_DATA to preserve atomic EOF append.
        HANDLE TruncH = CreateFileW(Wide, FILE_WRITE_DATA | SYNCHRONIZE, Share, NULL, Disposition, FILE_ATTRIBUTE_NORMAL, NULL);
        if (TruncH == INVALID_HANDLE_VALUE)
        {
            Err = GetLastError();
        }
        else
        {
            CloseHandle(TruncH);
            Handle = CreateFileW(Wide, Access, Share, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
            Err = Handle == INVALID_HANDLE_VALUE ? GetLastError() : 0U;
        }
    }
    else
    {
        Handle = CreateFileW(Wide, Access, Share, NULL, Disposition, FILE_ATTRIBUTE_NORMAL, NULL);
        Err = Handle == INVALID_HANDLE_VALUE ? GetLastError() : 0U;
    }
    palFreeWideBuf(Wide, StackWide);
    if (Handle == INVALID_HANDLE_VALUE)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return palHandleToI64(Handle);
#else
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    int OpenFlags = 0;
    const bool WantRead = (Flags & INK_FS_OPEN_READ) != 0U;
    const bool WantWrite = (Flags & INK_FS_OPEN_WRITE) != 0U || (Flags & INK_FS_OPEN_APPEND) != 0U || (Flags & INK_FS_OPEN_TRUNCATE) != 0U;
    if (WantRead && WantWrite)
    {
        OpenFlags = O_RDWR;
    }
    else if (WantWrite)
    {
        OpenFlags = O_WRONLY;
    }
    else
    {
        OpenFlags = O_RDONLY;
    }
    if ((Flags & INK_FS_OPEN_APPEND) != 0U)
    {
        OpenFlags |= O_APPEND;
    }
    if ((Flags & INK_FS_OPEN_CREATE_NEW) != 0U)
    {
        OpenFlags |= O_CREAT | O_EXCL;
    }
    else if ((Flags & INK_FS_OPEN_CREATE) != 0U)
    {
        OpenFlags |= O_CREAT;
    }
    if ((Flags & INK_FS_OPEN_TRUNCATE) != 0U)
    {
        OpenFlags |= O_TRUNC;
    }
#ifdef O_CLOEXEC
    OpenFlags |= O_CLOEXEC;
#endif
    const mode_t Perm = Mode == 0U ? 0666 : (mode_t)Mode;
    int Fd = -1;
    do
    {
        Fd = open(Path, OpenFlags, Perm);
    } while (Fd < 0 && errno == EINTR);
    const int SavedErr = Fd < 0 ? errno : 0;
    palFreeCStrBuf(Path, StackPath);
    if (Fd < 0)
    {
        palSetErr(OutErr, SavedErr);
        return -1;
    }
#ifndef O_CLOEXEC
    palSetCloexec(Fd);
#endif
    return (int64_t)Fd;
#endif
}

int32_t __ink_fs_close(int64_t Handle, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Handle < 0)
    {
        return 0;
    }
#if defined(_WIN32)
    HANDLE WinHandle = palI64ToHandle(Handle);
    if (!CloseHandle(WinHandle))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return 0;
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    if (close(Fd) != 0)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    return 0;
#endif
}

ptrdiff_t __ink_fs_read(int64_t Handle, uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (Handle < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
#if defined(_WIN32)
    return palReadWinHandle(palI64ToHandle(Handle), Buf, Len, OutErr);
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    return palReadPosixFd(Fd, Buf, Len, OutErr);
#endif
}

ptrdiff_t __ink_fs_write(int64_t Handle, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (Handle < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
#if defined(_WIN32)
    return palWriteWinHandle(palI64ToHandle(Handle), Buf, Len, OutErr);
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    return palWritePosixFd(Fd, Buf, Len, OutErr);
#endif
}

int64_t __ink_fs_seek(int64_t Handle, int64_t Offset, uint32_t Whence, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Handle < 0 || Whence > INK_SEEK_END)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    const DWORD Method = Whence == INK_SEEK_START ? FILE_BEGIN : (Whence == INK_SEEK_CURRENT ? FILE_CURRENT : FILE_END);
    LARGE_INTEGER Dist;
    Dist.QuadPart = Offset;
    LARGE_INTEGER Pos;
    Pos.QuadPart = 0;
    if (!SetFilePointerEx(palI64ToHandle(Handle), Dist, &Pos, Method))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return (int64_t)Pos.QuadPart;
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    const int PosixWhence = Whence == INK_SEEK_START ? SEEK_SET : (Whence == INK_SEEK_CURRENT ? SEEK_CUR : SEEK_END);
    if ((int64_t)(off_t)Offset != Offset)
    {
        palSetErr(OutErr, EOVERFLOW);
        return -1;
    }
    const off_t Pos = lseek(Fd, (off_t)Offset, PosixWhence);
    if (Pos == (off_t)-1)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    return (int64_t)Pos;
#endif
}

int32_t __ink_fs_sync(int64_t Handle, uint8_t DataOnly, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Handle < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
#if defined(_WIN32)
    (void)DataOnly;
    if (!FlushFileBuffers(palI64ToHandle(Handle)))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return 0;
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    int Res = 0;
#if defined(__linux__)
    Res = DataOnly != 0U ? fdatasync(Fd) : fsync(Fd);
#else
    (void)DataOnly;
    Res = fsync(Fd);
#endif
    if (Res != 0)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_set_len(int64_t Handle, uint64_t Size, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Handle < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
#if defined(_WIN32)
    if (Size > (uint64_t)INT64_MAX)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    FILE_END_OF_FILE_INFO Info;
    Info.EndOfFile.QuadPart = (LONGLONG)Size;
    if (!SetFileInformationByHandle(palI64ToHandle(Handle), FileEndOfFileInfo, &Info, (DWORD)sizeof(Info)))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return 0;
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    if (Size > (uint64_t)INT64_MAX || (uint64_t)(off_t)Size != Size)
    {
        palSetErr(OutErr, EINVAL);
        return -1;
    }
    int Res = 0;
    do
    {
        Res = ftruncate(Fd, (off_t)Size);
    } while (Res != 0 && errno == EINTR);
    if (Res != 0)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    return 0;
#endif
}

#if !defined(_WIN32) && defined(__linux__) && defined(STATX_BASIC_STATS) && defined(STATX_BTIME)
static void fillPosixMetaFromStatx(const struct statx* Stx, InkFsMetadata* Meta)
{
    Meta->Size = Stx->stx_size;
    Meta->FileType = posixModeToFileType((mode_t)Stx->stx_mode);
    Meta->Readonly = (Stx->stx_mode & 0222U) == 0U ? 1U : 0U;
    Meta->ModifiedSecs = (int64_t)Stx->stx_mtime.tv_sec;
    Meta->ModifiedNanos = (uint32_t)Stx->stx_mtime.tv_nsec;
    if ((Stx->stx_mask & STATX_BTIME) != 0U)
    {
        Meta->CreatedSecs = (int64_t)Stx->stx_btime.tv_sec;
        Meta->CreatedNanos = (uint32_t)Stx->stx_btime.tv_nsec;
    }
    else
    {
        Meta->CreatedSecs = 0;
        Meta->CreatedNanos = 0U;
    }
    Meta->AccessedSecs = (int64_t)Stx->stx_atime.tv_sec;
    Meta->AccessedNanos = (uint32_t)Stx->stx_atime.tv_nsec;
}
#endif

int32_t __ink_fs_stat(const uint8_t* PathPtr, size_t PathLen, uint8_t FollowLinks, void* OutMetaRaw, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U || OutMetaRaw == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    InkFsMetadata* Meta = (InkFsMetadata*)OutMetaRaw;
    memset(Meta, 0, sizeof(*Meta));
#if defined(_WIN32)
    wchar_t StackWide[320];
    int32_t ConvErr = 0;
    wchar_t* Wide = palUtf8ToWideBuf(PathPtr, PathLen, StackWide, sizeof(StackWide) / sizeof(StackWide[0]), &ConvErr);
    if (Wide == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    WIN32_FILE_ATTRIBUTE_DATA AttrData;
    const BOOL AttrOk = GetFileAttributesExW(Wide, GetFileExInfoStandard, &AttrData);
    const DWORD AttrErr = AttrOk ? 0U : GetLastError();
    if (FollowLinks != 0U)
    {
        // Fast path: non-reparse files/directories need only a single GetFileAttributesExW syscall.
        if (AttrOk && (AttrData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0U)
        {
            palFreeWideBuf(Wide, StackWide);
            fillWinMetaFromAttrData(&AttrData, 0U, Meta);
            return 0;
        }
        // Reparse point (or AttrData failed due to sharing/access): follow via handle.
        HANDLE H = CreateFileW(Wide, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (H != INVALID_HANDLE_VALUE)
        {
            BY_HANDLE_FILE_INFORMATION Info;
            const BOOL Ok = GetFileInformationByHandle(H, &Info);
            const DWORD Err = Ok ? 0U : GetLastError();
            CloseHandle(H);
            palFreeWideBuf(Wide, StackWide);
            if (!Ok)
            {
                palSetErr(OutErr, (int32_t)Err);
                return -1;
            }
            fillWinMetaFromHandleInfo(&Info, Meta);
            return 0;
        }
        const DWORD OpenErr = GetLastError();
        if (AttrOk && (AttrData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U)
        {
            // Never return SYMLINK metadata for FollowLinks=1; only allow non-symlink reparse points (e.g. cloud placeholders).
            const DWORD Tag = winQueryReparseTag(Wide);
            if (!winIsSymlinkReparseTag(Tag) && (OpenErr == ERROR_ACCESS_DENIED || OpenErr == ERROR_SHARING_VIOLATION || OpenErr == ERROR_CANT_ACCESS_FILE))
            {
                palFreeWideBuf(Wide, StackWide);
                fillWinMetaFromAttrData(&AttrData, Tag, Meta);
                return 0;
            }
        }
        palFreeWideBuf(Wide, StackWide);
        palSetErr(OutErr, (int32_t)OpenErr);
        return -1;
    }
    if (!AttrOk)
    {
        palFreeWideBuf(Wide, StackWide);
        palSetErr(OutErr, (int32_t)AttrErr);
        return -1;
    }
    DWORD Tag = 0U;
    if ((AttrData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U)
    {
        Tag = winQueryReparseTag(Wide);
    }
    palFreeWideBuf(Wide, StackWide);
    fillWinMetaFromAttrData(&AttrData, Tag, Meta);
    return 0;
#else
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
#if defined(__linux__) && defined(STATX_BASIC_STATS) && defined(STATX_BTIME)
    struct statx Stx;
    if (statx(AT_FDCWD, Path, FollowLinks != 0U ? 0 : AT_SYMLINK_NOFOLLOW, STATX_BASIC_STATS | STATX_BTIME, &Stx) == 0)
    {
        fillPosixMetaFromStatx(&Stx, Meta);
        palFreeCStrBuf(Path, StackPath);
        return 0;
    }
    if (errno != ENOSYS && errno != EPERM)
    {
        const int SavedErr = errno;
        palFreeCStrBuf(Path, StackPath);
        palSetErr(OutErr, SavedErr);
        return -1;
    }
#endif
    struct stat St;
    const int Res = FollowLinks != 0U ? stat(Path, &St) : lstat(Path, &St);
    const int SavedErr = Res != 0 ? errno : 0;
    palFreeCStrBuf(Path, StackPath);
    if (Res != 0)
    {
        palSetErr(OutErr, SavedErr);
        return -1;
    }
    fillPosixMetaFromStat(&St, Meta);
    return 0;
#endif
}

int32_t __ink_fs_fstat(int64_t Handle, void* OutMetaRaw, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Handle < 0 || OutMetaRaw == NULL)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    InkFsMetadata* Meta = (InkFsMetadata*)OutMetaRaw;
    memset(Meta, 0, sizeof(*Meta));
#if defined(_WIN32)
    BY_HANDLE_FILE_INFORMATION Info;
    if (!GetFileInformationByHandle(palI64ToHandle(Handle), &Info))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    fillWinMetaFromHandleInfo(&Info, Meta);
    return 0;
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
#if defined(__linux__) && defined(STATX_BASIC_STATS) && defined(STATX_BTIME) && defined(AT_EMPTY_PATH)
    struct statx Stx;
    if (statx(Fd, "", AT_EMPTY_PATH, STATX_BASIC_STATS | STATX_BTIME, &Stx) == 0)
    {
        fillPosixMetaFromStatx(&Stx, Meta);
        return 0;
    }
    if (errno != ENOSYS && errno != EPERM)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
#endif
    struct stat St;
    if (fstat(Fd, &St) != 0)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    fillPosixMetaFromStat(&St, Meta);
    return 0;
#endif
}

int32_t __ink_fs_mkdir(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
#if defined(_WIN32)
    return winSinglePathOp(PathPtr, PathLen, winCreateDirOp, OutErr);
#else
    return posixSinglePathOp(PathPtr, PathLen, posixMkdirOp, OutErr);
#endif
}

int32_t __ink_fs_remove_file(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
#if defined(_WIN32)
    return winSinglePathOp(PathPtr, PathLen, DeleteFileW, OutErr);
#else
    return posixSinglePathOp(PathPtr, PathLen, unlink, OutErr);
#endif
}

int32_t __ink_fs_remove_dir(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
#if defined(_WIN32)
    return winSinglePathOp(PathPtr, PathLen, RemoveDirectoryW, OutErr);
#else
    return posixSinglePathOp(PathPtr, PathLen, rmdir, OutErr);
#endif
}

int32_t __ink_fs_rename(const uint8_t* OldPtr, size_t OldLen, const uint8_t* NewPtr, size_t NewLen, int32_t* OutErr)
{
#if defined(_WIN32)
    return winTwoPathOp(OldPtr, OldLen, NewPtr, NewLen, winMoveReplaceOp, OutErr);
#else
    return posixTwoPathOp(OldPtr, OldLen, NewPtr, NewLen, rename, OutErr);
#endif
}

#if defined(__APPLE__)
#include <copyfile.h>
#endif

int32_t __ink_fs_copy(const uint8_t* SrcPtr, size_t SrcLen, const uint8_t* DstPtr, size_t DstLen, int32_t* OutErr)
{
#if defined(_WIN32)
    return winTwoPathOp(SrcPtr, SrcLen, DstPtr, DstLen, winCopyOverwriteOp, OutErr);
#else
    palSetErr(OutErr, 0);
    if (SrcPtr == NULL || SrcLen == 0U || DstPtr == NULL || DstLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    int32_t Err = 0;
    const int64_t InH = __ink_fs_open(SrcPtr, SrcLen, INK_FS_OPEN_READ, 0U, &Err);
    if (InH < 0)
    {
        palSetErr(OutErr, Err);
        return -1;
    }
    struct stat SrcSt;
    if (fstat((int)InH, &SrcSt) != 0)
    {
        const int SavedErr = errno;
        __ink_fs_close(InH, NULL);
        palSetErr(OutErr, SavedErr);
        return -1;
    }
    if (S_ISDIR(SrcSt.st_mode))
    {
        __ink_fs_close(InH, NULL);
        palSetErr(OutErr, EISDIR);
        return -1;
    }
    char StackDst[512];
    int32_t ConvErr = 0;
    char* DstPath = palUtf8ToCStrBuf(DstPtr, DstLen, StackDst, sizeof(StackDst), &ConvErr);
    if (DstPath == NULL)
    {
        __ink_fs_close(InH, NULL);
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : EINVAL);
        return -1;
    }
    struct stat DstSt;
    if (stat(DstPath, &DstSt) == 0 && SrcSt.st_dev == DstSt.st_dev && SrcSt.st_ino == DstSt.st_ino)
    {
        palFreeCStrBuf(DstPath, StackDst);
        __ink_fs_close(InH, NULL);
        palSetErr(OutErr, EINVAL);
        return -1;
    }
    const mode_t Perm = (SrcSt.st_mode & 0777) != 0 ? (SrcSt.st_mode & 0777) : 0666;
    int OpenFlags = O_WRONLY | O_CREAT | O_TRUNC;
#ifdef O_CLOEXEC
    OpenFlags |= O_CLOEXEC;
#endif
    int OutFd = -1;
    do
    {
        OutFd = open(DstPath, OpenFlags, Perm);
    } while (OutFd < 0 && errno == EINTR);
    const int OutOpenErr = OutFd < 0 ? errno : 0;
    palFreeCStrBuf(DstPath, StackDst);
    if (OutFd < 0)
    {
        __ink_fs_close(InH, NULL);
        palSetErr(OutErr, OutOpenErr);
        return -1;
    }
#ifndef O_CLOEXEC
    palSetCloexec(OutFd);
#endif
    const int64_t OutH = (int64_t)OutFd;

    bool KernelCopied = false;
#if defined(__APPLE__)
    if (fcopyfile((int)InH, OutFd, NULL, COPYFILE_DATA) == 0)
    {
        KernelCopied = true;
    }
#elif defined(__linux__) && defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 27))
    {
        bool UseFallback = false;
        for (;;)
        {
            const ssize_t Copied = copy_file_range((int)InH, NULL, OutFd, NULL, (size_t)0x40000000U, 0U);
            if (Copied > 0)
            {
                continue;
            }
            if (Copied == 0)
            {
                KernelCopied = true;
                break;
            }
            if (errno == EINTR)
            {
                continue;
            }
            if (errno == EXDEV || errno == ENOSYS || errno == EINVAL || errno == EOPNOTSUPP || errno == EPERM)
            {
                UseFallback = true;
                break;
            }
            const int CopyErr = errno;
            __ink_fs_close(InH, NULL);
            __ink_fs_close(OutH, NULL);
            palSetErr(OutErr, CopyErr);
            return -1;
        }
        if (UseFallback)
        {
            (void)lseek((int)InH, 0, SEEK_SET);
            (void)lseek(OutFd, 0, SEEK_SET);
            (void)ftruncate(OutFd, 0);
        }
    }
#endif
    if (!KernelCopied)
    {
        uint8_t Buf[65536];
        for (;;)
        {
            const ptrdiff_t N = __ink_fs_read(InH, Buf, sizeof(Buf), &Err);
            if (N < 0)
            {
                __ink_fs_close(InH, NULL);
                __ink_fs_close(OutH, NULL);
                palSetErr(OutErr, Err);
                return -1;
            }
            if (N == 0)
            {
                break;
            }
            size_t Off = 0U;
            while (Off < (size_t)N)
            {
                const ptrdiff_t W = __ink_fs_write(OutH, Buf + Off, (size_t)N - Off, &Err);
                if (W <= 0)
                {
                    __ink_fs_close(InH, NULL);
                    __ink_fs_close(OutH, NULL);
                    palSetErr(OutErr, Err != 0 ? Err : EIO);
                    return -1;
                }
                Off += (size_t)W;
            }
        }
    }
    (void)fchmod(OutFd, SrcSt.st_mode & 0777);
    __ink_fs_close(InH, NULL);
    return __ink_fs_close(OutH, OutErr);
#endif
}

int32_t __ink_fs_symlink(const uint8_t* TargetPtr, size_t TargetLen, const uint8_t* LinkPtr, size_t LinkLen, uint8_t IsDir, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (TargetPtr == NULL || TargetLen == 0U || LinkPtr == NULL || LinkLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    wchar_t* TargetW = palUtf8ToWideAlloc(TargetPtr, TargetLen);
    wchar_t* LinkW = palUtf8ToWideAlloc(LinkPtr, LinkLen);
    if (TargetW == NULL || LinkW == NULL)
    {
        free(TargetW);
        free(LinkW);
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    // SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE == 0x2
    DWORD Flags = (IsDir != 0U ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0U) | 0x2U;
    BOOL Ok = CreateSymbolicLinkW(LinkW, TargetW, Flags);
    if (!Ok && GetLastError() == ERROR_INVALID_PARAMETER)
    {
        Ok = CreateSymbolicLinkW(LinkW, TargetW, IsDir != 0U ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0U);
    }
    const DWORD Err = Ok ? 0U : GetLastError();
    free(TargetW);
    free(LinkW);
    if (!Ok)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    (void)IsDir;
    return posixTwoPathOp(TargetPtr, TargetLen, LinkPtr, LinkLen, symlink, OutErr);
#endif
}

int32_t __ink_fs_hard_link(const uint8_t* SrcPtr, size_t SrcLen, const uint8_t* DstPtr, size_t DstLen, int32_t* OutErr)
{
#if defined(_WIN32)
    return winTwoPathOp(SrcPtr, SrcLen, DstPtr, DstLen, winHardLinkOp, OutErr);
#else
    return posixTwoPathOp(SrcPtr, SrcLen, DstPtr, DstLen, link, OutErr);
#endif
}

#if defined(_WIN32)
static bool winHasTrailingDotOrSpace(const wchar_t* Path, size_t Len)
{
    return Len > 0U && (Path[Len - 1U] == L' ' || Path[Len - 1U] == L'.');
}

static int32_t winEmitStrippedNtPath(const wchar_t* Raw, size_t RawWChars, uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    // Strip Windows extended/NT prefixes only when safe to reopen without \\?\ (< 248 chars, no trailing dot/space).
    const bool IsExtPrefix = RawWChars >= 4U && Raw[0] == L'\\' && (Raw[1] == L'\\' || Raw[1] == L'?') && Raw[2] == L'?' && Raw[3] == L'\\';
    if (IsExtPrefix)
    {
        if (RawWChars >= 8U && (Raw[4] == L'U' || Raw[4] == L'u') && (Raw[5] == L'N' || Raw[5] == L'n') && (Raw[6] == L'C' || Raw[6] == L'c') && Raw[7] == L'\\')
        {
            const size_t TailLen = RawWChars - 8U;
            if (TailLen + 2U < 248U && !winHasTrailingDotOrSpace(Raw + 8, TailLen))
            {
                wchar_t* Unc = (wchar_t*)malloc((TailLen + 2U) * sizeof(wchar_t));
                if (Unc == NULL)
                {
                    palSetErr(OutErr, INK_OS_ENOMEM);
                    return INK_PAL_BUF_ERR;
                }
                Unc[0] = L'\\';
                Unc[1] = L'\\';
                if (TailLen > 0U)
                {
                    memcpy(Unc + 2, Raw + 8, TailLen * sizeof(wchar_t));
                }
                const int32_t Status = palWideToUtf8Buf(Unc, (int)(TailLen + 2U), OutBuf, OutCap, OutLen);
                free(Unc);
                return Status;
            }
        }
        else if (RawWChars >= 6U && Raw[4] != L'\\' && Raw[5] == L':')
        {
            const size_t StrippedLen = RawWChars - 4U;
            if (StrippedLen < 248U && !winHasTrailingDotOrSpace(Raw + 4, StrippedLen))
            {
                return palWideToUtf8Buf(Raw + 4, (int)StrippedLen, OutBuf, OutCap, OutLen);
            }
        }
        // Normalize NT \??\ prefix to Win32 \\?\ so callers can pass the result back to CreateFileW.
        if (Raw[1] == L'?')
        {
            wchar_t* Fixed = (wchar_t*)malloc(RawWChars * sizeof(wchar_t));
            if (Fixed == NULL)
            {
                palSetErr(OutErr, INK_OS_ENOMEM);
                return INK_PAL_BUF_ERR;
            }
            memcpy(Fixed, Raw, RawWChars * sizeof(wchar_t));
            Fixed[1] = L'\\';
            const int32_t Status = palWideToUtf8Buf(Fixed, (int)RawWChars, OutBuf, OutCap, OutLen);
            free(Fixed);
            return Status;
        }
    }
    return palWideToUtf8Buf(Raw, (int)RawWChars, OutBuf, OutCap, OutLen);
}
#endif

int32_t __ink_fs_read_link(const uint8_t* PathPtr, size_t PathLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return INK_PAL_BUF_ERR;
    }
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return INK_PAL_BUF_ERR;
    }
    HANDLE H = CreateFileW(Wide, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    const DWORD OpenErr = H == INVALID_HANDLE_VALUE ? GetLastError() : 0U;
    free(Wide);
    if (H == INVALID_HANDLE_VALUE)
    {
        palSetErr(OutErr, (int32_t)OpenErr);
        return INK_PAL_BUF_ERR;
    }
    uint8_t* RawBuf = (uint8_t*)malloc(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    if (RawBuf == NULL)
    {
        CloseHandle(H);
        palSetErr(OutErr, INK_OS_ENOMEM);
        return INK_PAL_BUF_ERR;
    }
    DWORD Returned = 0U;
    const BOOL Ok = DeviceIoControl(H, FSCTL_GET_REPARSE_POINT, NULL, 0, RawBuf, MAXIMUM_REPARSE_DATA_BUFFER_SIZE, &Returned, NULL);
    const DWORD IoErr = Ok ? 0U : GetLastError();
    CloseHandle(H);
    if (!Ok)
    {
        free(RawBuf);
        palSetErr(OutErr, (int32_t)IoErr);
        return INK_PAL_BUF_ERR;
    }
    const InkWinReparseDataBuffer* Reparse = (const InkWinReparseDataBuffer*)RawBuf;
    const wchar_t* Target = NULL;
    size_t TargetWChars = 0U;
    if (Returned < offsetof(InkWinReparseDataBuffer, Data))
    {
        free(RawBuf);
        palSetErr(OutErr, (int32_t)ERROR_INVALID_DATA);
        return INK_PAL_BUF_ERR;
    }
    if (Reparse->ReparseTag == IO_REPARSE_TAG_SYMLINK)
    {
        const size_t PathBase = offsetof(InkWinReparseDataBuffer, Data.SymbolicLinkReparseBuffer.PathBuffer);
        if ((size_t)Returned < PathBase)
        {
            free(RawBuf);
            palSetErr(OutErr, (int32_t)ERROR_INVALID_DATA);
            return INK_PAL_BUF_ERR;
        }
        const USHORT Offset = Reparse->Data.SymbolicLinkReparseBuffer.PrintNameLength > 0U ? Reparse->Data.SymbolicLinkReparseBuffer.PrintNameOffset : Reparse->Data.SymbolicLinkReparseBuffer.SubstituteNameOffset;
        const USHORT ByteLen = Reparse->Data.SymbolicLinkReparseBuffer.PrintNameLength > 0U ? Reparse->Data.SymbolicLinkReparseBuffer.PrintNameLength : Reparse->Data.SymbolicLinkReparseBuffer.SubstituteNameLength;
        if ((Offset % sizeof(wchar_t)) != 0U || (ByteLen % sizeof(wchar_t)) != 0U || (size_t)Offset + (size_t)ByteLen > (size_t)Returned - PathBase)
        {
            free(RawBuf);
            palSetErr(OutErr, (int32_t)ERROR_INVALID_DATA);
            return INK_PAL_BUF_ERR;
        }
        Target = (const wchar_t*)(RawBuf + PathBase + Offset);
        TargetWChars = (size_t)ByteLen / sizeof(wchar_t);
    }
    else if (Reparse->ReparseTag == IO_REPARSE_TAG_MOUNT_POINT)
    {
        const size_t PathBase = offsetof(InkWinReparseDataBuffer, Data.MountPointReparseBuffer.PathBuffer);
        if ((size_t)Returned < PathBase)
        {
            free(RawBuf);
            palSetErr(OutErr, (int32_t)ERROR_INVALID_DATA);
            return INK_PAL_BUF_ERR;
        }
        const USHORT Offset = Reparse->Data.MountPointReparseBuffer.PrintNameLength > 0U ? Reparse->Data.MountPointReparseBuffer.PrintNameOffset : Reparse->Data.MountPointReparseBuffer.SubstituteNameOffset;
        const USHORT ByteLen = Reparse->Data.MountPointReparseBuffer.PrintNameLength > 0U ? Reparse->Data.MountPointReparseBuffer.PrintNameLength : Reparse->Data.MountPointReparseBuffer.SubstituteNameLength;
        if ((Offset % sizeof(wchar_t)) != 0U || (ByteLen % sizeof(wchar_t)) != 0U || (size_t)Offset + (size_t)ByteLen > (size_t)Returned - PathBase)
        {
            free(RawBuf);
            palSetErr(OutErr, (int32_t)ERROR_INVALID_DATA);
            return INK_PAL_BUF_ERR;
        }
        Target = (const wchar_t*)(RawBuf + PathBase + Offset);
        TargetWChars = (size_t)ByteLen / sizeof(wchar_t);
    }
    else
    {
        free(RawBuf);
        palSetErr(OutErr, (int32_t)ERROR_NOT_A_REPARSE_POINT);
        return INK_PAL_BUF_ERR;
    }
    const int32_t Status = winEmitStrippedNtPath(Target, TargetWChars, OutBuf, OutCap, OutLen, OutErr);
    if (Status == INK_PAL_BUF_ERR && OutErr != NULL && *OutErr == 0)
    {
        *OutErr = INK_OS_EINVAL;
    }
    free(RawBuf);
    return Status;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return INK_PAL_BUF_ERR;
    }
    size_t Cap = 256U;
    char* Buf = NULL;
    ssize_t N = -1;
    for (;;)
    {
        Buf = (char*)malloc(Cap);
        if (Buf == NULL)
        {
            free(Path);
            palSetErr(OutErr, ENOMEM);
            return INK_PAL_BUF_ERR;
        }
        N = readlink(Path, Buf, Cap);
        if (N < 0)
        {
            const int SavedErr = errno;
            free(Buf);
            free(Path);
            palSetErr(OutErr, SavedErr);
            return INK_PAL_BUF_ERR;
        }
        if ((size_t)N < Cap)
        {
            break;
        }
        free(Buf);
        if (Cap >= (size_t)64U * 1024U * 1024U)
        {
            free(Path);
            palSetErr(OutErr, ENAMETOOLONG);
            return INK_PAL_BUF_ERR;
        }
        Cap *= 2U;
    }
    free(Path);
    const int32_t Status = palCopyBytesToOut((const uint8_t*)Buf, (size_t)N, OutBuf, OutCap, OutLen);
    free(Buf);
    return Status;
#endif
}

int32_t __ink_fs_canonicalize(const uint8_t* PathPtr, size_t PathLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return INK_PAL_BUF_ERR;
    }
#if defined(_WIN32)
    wchar_t StackWide[320];
    int32_t ConvErr = 0;
    wchar_t* Wide = palUtf8ToWideBuf(PathPtr, PathLen, StackWide, sizeof(StackWide) / sizeof(StackWide[0]), &ConvErr);
    if (Wide == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return INK_PAL_BUF_ERR;
    }
    HANDLE H = CreateFileW(Wide, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    const DWORD OpenErr = H == INVALID_HANDLE_VALUE ? GetLastError() : 0U;
    palFreeWideBuf(Wide, StackWide);
    if (H == INVALID_HANDLE_VALUE)
    {
        palSetErr(OutErr, (int32_t)OpenErr);
        return INK_PAL_BUF_ERR;
    }
    wchar_t StackRes[320];
    wchar_t* ResW = StackRes;
    DWORD Cap = (DWORD)(sizeof(StackRes) / sizeof(StackRes[0]));
    DWORD Written = GetFinalPathNameByHandleW(H, ResW, Cap, FILE_NAME_NORMALIZED);
    if (Written == 0U)
    {
        const DWORD Err = GetLastError();
        CloseHandle(H);
        palSetErr(OutErr, (int32_t)Err);
        return INK_PAL_BUF_ERR;
    }
    if (Written >= Cap)
    {
        Cap = Written + 1U;
        for (;;)
        {
            ResW = (wchar_t*)malloc(((size_t)Cap + 1U) * sizeof(wchar_t));
            if (ResW == NULL)
            {
                CloseHandle(H);
                palSetErr(OutErr, INK_OS_ENOMEM);
                return INK_PAL_BUF_ERR;
            }
            Written = GetFinalPathNameByHandleW(H, ResW, Cap, FILE_NAME_NORMALIZED);
            if (Written == 0U)
            {
                const DWORD Err = GetLastError();
                free(ResW);
                CloseHandle(H);
                palSetErr(OutErr, (int32_t)Err);
                return INK_PAL_BUF_ERR;
            }
            if (Written < Cap)
            {
                break;
            }
            free(ResW);
            Cap = Written + 1U;
        }
    }
    CloseHandle(H);
    const int32_t Status = winEmitStrippedNtPath(ResW, (size_t)Written, OutBuf, OutCap, OutLen, OutErr);
    if (Status == INK_PAL_BUF_ERR && OutErr != NULL && *OutErr == 0)
    {
        *OutErr = INK_OS_EINVAL;
    }
    palFreeWideBuf(ResW, StackRes);
    return Status;
#else
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return INK_PAL_BUF_ERR;
    }
    char* Resolved = realpath(Path, NULL);
    const int SavedErr = Resolved == NULL ? errno : 0;
    palFreeCStrBuf(Path, StackPath);
    if (Resolved == NULL)
    {
        palSetErr(OutErr, SavedErr);
        return INK_PAL_BUF_ERR;
    }
    const int32_t Status = palCopyBytesToOut((const uint8_t*)Resolved, strlen(Resolved), OutBuf, OutCap, OutLen);
    free(Resolved);
    return Status;
#endif
}

typedef struct InkDirIter
{
#if defined(_WIN32)
        HANDLE FindHandle;
        WIN32_FIND_DATAW FindData;
        bool HasBuffered;
        bool Done;
#else
        DIR* Dir;
        char* PendingName;
        size_t PendingLen;
        uint32_t PendingType;
        bool HasPending;
#endif
} InkDirIter;

void* __ink_fs_dir_open(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
#if defined(_WIN32)
    wchar_t StackWide[320];
    int32_t ConvErr = 0;
    wchar_t* Wide = palUtf8ToWideBuf(PathPtr, PathLen, StackWide, sizeof(StackWide) / sizeof(StackWide[0]), &ConvErr);
    if (Wide == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return NULL;
    }
    const size_t WLen = wcslen(Wide);
    wchar_t StackPat[324];
    wchar_t* Pattern = NULL;
    if (WLen + 3U <= sizeof(StackPat) / sizeof(StackPat[0]))
    {
        Pattern = StackPat;
    }
    else
    {
        Pattern = (wchar_t*)malloc((WLen + 3U) * sizeof(wchar_t));
        if (Pattern == NULL)
        {
            palFreeWideBuf(Wide, StackWide);
            palSetErr(OutErr, INK_OS_ENOMEM);
            return NULL;
        }
    }
    memcpy(Pattern, Wide, WLen * sizeof(wchar_t));
    size_t Pos = WLen;
    // Preserve drive-relative "C:" -> "C:*" instead of turning it into root "C:\*".
    const bool IsBareDrive = (Pos == 2U && Pattern[1] == L':');
    if (Pos > 0U && !IsBareDrive && Pattern[Pos - 1U] != L'\\' && Pattern[Pos - 1U] != L'/')
    {
        Pattern[Pos++] = L'\\';
    }
    Pattern[Pos++] = L'*';
    Pattern[Pos] = L'\0';
    palFreeWideBuf(Wide, StackWide);

    InkDirIter* Iter = (InkDirIter*)calloc(1U, sizeof(InkDirIter));
    if (Iter == NULL)
    {
        palFreeWideBuf(Pattern, StackPat);
        palSetErr(OutErr, INK_OS_ENOMEM);
        return NULL;
    }
#ifndef FIND_FIRST_EX_LARGE_FETCH
#define FIND_FIRST_EX_LARGE_FETCH 0x00000002
#endif
    Iter->FindHandle = FindFirstFileExW(Pattern, FindExInfoBasic, &Iter->FindData, FindExSearchNameMatch, NULL, FIND_FIRST_EX_LARGE_FETCH);
    if (Iter->FindHandle == INVALID_HANDLE_VALUE && GetLastError() == ERROR_INVALID_PARAMETER)
    {
        Iter->FindHandle = FindFirstFileExW(Pattern, FindExInfoBasic, &Iter->FindData, FindExSearchNameMatch, NULL, 0U);
    }
    const DWORD Err = Iter->FindHandle == INVALID_HANDLE_VALUE ? GetLastError() : 0U;
    palFreeWideBuf(Pattern, StackPat);
    if (Iter->FindHandle == INVALID_HANDLE_VALUE)
    {
        if (Err == ERROR_FILE_NOT_FOUND)
        {
            Iter->HasBuffered = false;
            Iter->Done = true;
            return Iter;
        }
        free(Iter);
        palSetErr(OutErr, (int32_t)Err);
        return NULL;
    }
    Iter->HasBuffered = true;
    Iter->Done = false;
    return Iter;
#else
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return NULL;
    }
    DIR* Dir = opendir(Path);
    const int SavedErr = Dir == NULL ? errno : 0;
    palFreeCStrBuf(Path, StackPath);
    if (Dir == NULL)
    {
        palSetErr(OutErr, SavedErr);
        return NULL;
    }
    InkDirIter* Iter = (InkDirIter*)calloc(1U, sizeof(InkDirIter));
    if (Iter == NULL)
    {
        closedir(Dir);
        palSetErr(OutErr, ENOMEM);
        return NULL;
    }
    Iter->Dir = Dir;
    return Iter;
#endif
}

int32_t __ink_fs_dir_next(void* IterRaw, uint8_t* OutNameBuf, size_t NameCap, size_t* OutNameLen, uint32_t* OutFileType, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (OutNameLen != NULL)
    {
        *OutNameLen = 0U;
    }
    if (OutFileType != NULL)
    {
        *OutFileType = INK_FS_TYPE_OTHER;
    }
    if (IterRaw == NULL)
    {
        return 0;
    }
    InkDirIter* Iter = (InkDirIter*)IterRaw;
#if defined(_WIN32)
    while (!Iter->Done)
    {
        if (!Iter->HasBuffered)
        {
            if (!FindNextFileW(Iter->FindHandle, &Iter->FindData))
            {
                const DWORD Err = GetLastError();
                Iter->Done = true;
                if (Err == ERROR_NO_MORE_FILES)
                {
                    return 0;
                }
                palSetErr(OutErr, (int32_t)Err);
                return -1;
            }
            Iter->HasBuffered = true;
        }
        const wchar_t* Name = Iter->FindData.cFileName;
        if ((Name[0] == L'.' && Name[1] == L'\0') || (Name[0] == L'.' && Name[1] == L'.' && Name[2] == L'\0'))
        {
            Iter->HasBuffered = false;
            continue;
        }
        if (OutFileType != NULL)
        {
            *OutFileType = winAttrTagToFileType(Iter->FindData.dwFileAttributes, Iter->FindData.dwReserved0);
        }
        const int32_t Status = palWideToUtf8Buf(Name, -1, OutNameBuf, NameCap, OutNameLen);
        if (Status == INK_PAL_BUF_TOO_SMALL)
        {
            return INK_PAL_BUF_DIR_TOO_SMALL;
        }
        Iter->HasBuffered = false;
        if (Status != INK_PAL_BUF_OK)
        {
            palSetErr(OutErr, INK_OS_EINVAL);
            return -1;
        }
        return 1;
    }
    return 0;
#else
    if (!Iter->HasPending)
    {
        for (;;)
        {
            errno = 0;
            struct dirent* Ent = readdir(Iter->Dir);
            if (Ent == NULL)
            {
                if (errno != 0)
                {
                    palSetErr(OutErr, errno);
                    return -1;
                }
                return 0;
            }
            const char* Name = Ent->d_name;
            if ((Name[0] == '.' && Name[1] == '\0') || (Name[0] == '.' && Name[1] == '.' && Name[2] == '\0'))
            {
                continue;
            }
            uint32_t Type = INK_FS_TYPE_OTHER;
#if defined(DT_REG)
            switch (Ent->d_type)
            {
            case DT_REG:
                Type = INK_FS_TYPE_FILE;
                break;
            case DT_DIR:
                Type = INK_FS_TYPE_DIR;
                break;
            case DT_LNK:
                Type = INK_FS_TYPE_SYMLINK;
                break;
            case DT_UNKNOWN:
                {
                    struct stat St;
                    if (fstatat(dirfd(Iter->Dir), Name, &St, AT_SYMLINK_NOFOLLOW) == 0)
                    {
                        Type = posixModeToFileType(St.st_mode);
                    }
                    break;
                }
            default:
                Type = INK_FS_TYPE_OTHER;
                break;
            }
#else
            struct stat St;
            if (fstatat(dirfd(Iter->Dir), Name, &St, AT_SYMLINK_NOFOLLOW) == 0)
            {
                Type = posixModeToFileType(St.st_mode);
            }
#endif
            const size_t NLen = strlen(Name);
            if (OutFileType != NULL)
            {
                *OutFileType = Type;
            }
            if (OutNameLen != NULL)
            {
                *OutNameLen = NLen;
            }
            if (OutNameBuf == NULL || NameCap < NLen)
            {
                Iter->PendingName = (char*)malloc(NLen + 1U);
                if (Iter->PendingName == NULL)
                {
                    palSetErr(OutErr, ENOMEM);
                    return -1;
                }
                memcpy(Iter->PendingName, Name, NLen + 1U);
                Iter->PendingLen = NLen;
                Iter->PendingType = Type;
                Iter->HasPending = true;
                return INK_PAL_BUF_DIR_TOO_SMALL;
            }
            if (NLen > 0U)
            {
                memcpy(OutNameBuf, Name, NLen);
            }
            return 1;
        }
    }

    if (OutFileType != NULL)
    {
        *OutFileType = Iter->PendingType;
    }
    if (OutNameLen != NULL)
    {
        *OutNameLen = Iter->PendingLen;
    }
    if (OutNameBuf == NULL || NameCap < Iter->PendingLen)
    {
        return INK_PAL_BUF_DIR_TOO_SMALL;
    }
    if (Iter->PendingLen > 0U)
    {
        memcpy(OutNameBuf, Iter->PendingName, Iter->PendingLen);
    }
    free(Iter->PendingName);
    Iter->PendingName = NULL;
    Iter->PendingLen = 0U;
    Iter->HasPending = false;
    return 1;
#endif
}

void __ink_fs_dir_close(void* IterRaw)
{
    if (IterRaw == NULL)
    {
        return;
    }
    InkDirIter* Iter = (InkDirIter*)IterRaw;
#if defined(_WIN32)
    if (Iter->FindHandle != INVALID_HANDLE_VALUE)
    {
        FindClose(Iter->FindHandle);
    }
#else
    free(Iter->PendingName);
    if (Iter->Dir != NULL)
    {
        closedir(Iter->Dir);
    }
#endif
    free(Iter);
}

// ============================================================================
// TOCTOU-safe remove_dir_all (openat/O_NOFOLLOW/unlinkat on POSIX, native UTF-16 on Windows)
// ============================================================================

#if defined(_WIN32)
typedef struct WinDirNameList
{
        wchar_t** Items;
        size_t Count;
        size_t Cap;
} WinDirNameList;

static bool winDirNamePush(WinDirNameList* List, const wchar_t* Name)
{
    if (List->Count == List->Cap)
    {
        const size_t Next = List->Cap == 0U ? 16U : List->Cap * 2U;
        if (Next < List->Cap || Next > SIZE_MAX / sizeof(wchar_t*))
        {
            return false;
        }
        wchar_t** Grown = (wchar_t**)realloc(List->Items, Next * sizeof(wchar_t*));
        if (Grown == NULL)
        {
            return false;
        }
        List->Items = Grown;
        List->Cap = Next;
    }
    const size_t Len = wcslen(Name);
    wchar_t* Copy = (wchar_t*)malloc((Len + 1U) * sizeof(wchar_t));
    if (Copy == NULL)
    {
        return false;
    }
    memcpy(Copy, Name, (Len + 1U) * sizeof(wchar_t));
    List->Items[List->Count++] = Copy;
    return true;
}

static void winDirNameFree(WinDirNameList* List)
{
    for (size_t I = 0U; I < List->Count; ++I)
    {
        free(List->Items[I]);
    }
    free(List->Items);
    List->Items = NULL;
    List->Count = 0U;
    List->Cap = 0U;
}

static wchar_t* winJoinChildPath(const wchar_t* Dir, const wchar_t* Child)
{
    const size_t DLen = wcslen(Dir);
    const size_t CLen = wcslen(Child);
    const bool NeedSep = (DLen > 0U && Dir[DLen - 1U] != L'\\' && Dir[DLen - 1U] != L'/');
    wchar_t* Out = (wchar_t*)malloc((DLen + (NeedSep ? 1U : 0U) + CLen + 1U) * sizeof(wchar_t));
    if (Out == NULL)
    {
        return NULL;
    }
    memcpy(Out, Dir, DLen * sizeof(wchar_t));
    size_t Pos = DLen;
    if (NeedSep)
    {
        Out[Pos++] = L'\\';
    }
    memcpy(Out + Pos, Child, (CLen + 1U) * sizeof(wchar_t));
    return Out;
}

static int32_t winRemoveDirAllWide(const wchar_t* RootWide, int32_t* OutErr)
{
    // Iterative post-order stack holding at most 1 open FindHandle at a time (prevents handle exhaustion
    // and supports unpaired UTF-16 surrogates natively without UTF-8 round-tripping).
    typedef struct WinRemoveFrame
    {
            wchar_t* Path;
            bool ChildrenQueued;
    } WinRemoveFrame;

    size_t Cap = 16U;
    size_t Len = 0U;
    WinRemoveFrame* Stack = (WinRemoveFrame*)malloc(Cap * sizeof(WinRemoveFrame));
    if (Stack == NULL)
    {
        palSetErr(OutErr, INK_OS_ENOMEM);
        return -1;
    }
    const size_t RLen = wcslen(RootWide);
    wchar_t* RootCopy = (wchar_t*)malloc((RLen + 1U) * sizeof(wchar_t));
    if (RootCopy == NULL)
    {
        free(Stack);
        palSetErr(OutErr, INK_OS_ENOMEM);
        return -1;
    }
    memcpy(RootCopy, RootWide, (RLen + 1U) * sizeof(wchar_t));
    Stack[Len].Path = RootCopy;
    Stack[Len].ChildrenQueued = false;
    ++Len;

    int32_t Status = 0;
    while (Len > 0U && Status == 0)
    {
        WinRemoveFrame* Top = &Stack[Len - 1U];
        const DWORD Attr = GetFileAttributesW(Top->Path);
        if (Attr == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD Err = GetLastError();
            if (Err == ERROR_FILE_NOT_FOUND || Err == ERROR_PATH_NOT_FOUND)
            {
                free(Top->Path);
                --Len;
                continue;
            }
            palSetErr(OutErr, (int32_t)Err);
            Status = -1;
            break;
        }
        // Never descend into symlinks/junctions (reparse points).
        if ((Attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0U)
        {
            BOOL Ok = (Attr & FILE_ATTRIBUTE_DIRECTORY) != 0U ? RemoveDirectoryW(Top->Path) : DeleteFileW(Top->Path);
            if (!Ok && (Attr & FILE_ATTRIBUTE_READONLY) != 0U)
            {
                (void)SetFileAttributesW(Top->Path, Attr & ~FILE_ATTRIBUTE_READONLY);
                Ok = (Attr & FILE_ATTRIBUTE_DIRECTORY) != 0U ? RemoveDirectoryW(Top->Path) : DeleteFileW(Top->Path);
            }
            if (!Ok)
            {
                palSetErr(OutErr, (int32_t)GetLastError());
                Status = -1;
                break;
            }
            free(Top->Path);
            --Len;
            continue;
        }
        if ((Attr & FILE_ATTRIBUTE_DIRECTORY) == 0U)
        {
            BOOL Ok = DeleteFileW(Top->Path);
            if (!Ok && (Attr & FILE_ATTRIBUTE_READONLY) != 0U)
            {
                (void)SetFileAttributesW(Top->Path, Attr & ~FILE_ATTRIBUTE_READONLY);
                Ok = DeleteFileW(Top->Path);
            }
            if (!Ok)
            {
                palSetErr(OutErr, (int32_t)GetLastError());
                Status = -1;
                break;
            }
            free(Top->Path);
            --Len;
            continue;
        }
        if (Top->ChildrenQueued)
        {
            if (!RemoveDirectoryW(Top->Path))
            {
                if ((Attr & FILE_ATTRIBUTE_READONLY) != 0U)
                {
                    (void)SetFileAttributesW(Top->Path, Attr & ~FILE_ATTRIBUTE_READONLY);
                }
                if (!RemoveDirectoryW(Top->Path))
                {
                    palSetErr(OutErr, (int32_t)GetLastError());
                    Status = -1;
                    break;
                }
            }
            free(Top->Path);
            --Len;
            continue;
        }
        Top->ChildrenQueued = true;
        wchar_t* Pattern = winJoinChildPath(Top->Path, L"*");
        if (Pattern == NULL)
        {
            palSetErr(OutErr, INK_OS_ENOMEM);
            Status = -1;
            break;
        }
        WIN32_FIND_DATAW Fd;
        HANDLE Find = FindFirstFileExW(Pattern, FindExInfoBasic, &Fd, FindExSearchNameMatch, NULL, 0U);
        free(Pattern);
        if (Find == INVALID_HANDLE_VALUE)
        {
            const DWORD Err = GetLastError();
            if (Err == ERROR_FILE_NOT_FOUND || Err == ERROR_NO_MORE_FILES)
            {
                continue;
            }
            palSetErr(OutErr, (int32_t)Err);
            Status = -1;
            break;
        }
        WinDirNameList SubDirs = {NULL, 0U, 0U};
        do
        {
            if ((Fd.cFileName[0] == L'.' && Fd.cFileName[1] == L'\0') || (Fd.cFileName[0] == L'.' && Fd.cFileName[1] == L'.' && Fd.cFileName[2] == L'\0'))
            {
                continue;
            }
            wchar_t* ChildPath = winJoinChildPath(Top->Path, Fd.cFileName);
            if (ChildPath == NULL)
            {
                palSetErr(OutErr, INK_OS_ENOMEM);
                Status = -1;
                break;
            }
            const bool IsReparse = (Fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U;
            const bool IsDir = (Fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U;
            if (IsDir && !IsReparse)
            {
                if (!winDirNamePush(&SubDirs, ChildPath))
                {
                    free(ChildPath);
                    palSetErr(OutErr, INK_OS_ENOMEM);
                    Status = -1;
                    break;
                }
                free(ChildPath);
            }
            else
            {
                BOOL Ok = (IsDir && IsReparse) ? RemoveDirectoryW(ChildPath) : DeleteFileW(ChildPath);
                if (!Ok && (Fd.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0U)
                {
                    (void)SetFileAttributesW(ChildPath, Fd.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
                    Ok = (IsDir && IsReparse) ? RemoveDirectoryW(ChildPath) : DeleteFileW(ChildPath);
                }
                if (!Ok)
                {
                    palSetErr(OutErr, (int32_t)GetLastError());
                    free(ChildPath);
                    Status = -1;
                    break;
                }
                free(ChildPath);
            }
        } while (FindNextFileW(Find, &Fd));
        FindClose(Find);
        if (Status == 0)
        {
            for (size_t I = 0U; I < SubDirs.Count; ++I)
            {
                if (Len == Cap)
                {
                    const size_t Next = Cap * 2U;
                    WinRemoveFrame* Grown = (WinRemoveFrame*)realloc(Stack, Next * sizeof(WinRemoveFrame));
                    if (Grown == NULL)
                    {
                        palSetErr(OutErr, INK_OS_ENOMEM);
                        Status = -1;
                        break;
                    }
                    Stack = Grown;
                    Cap = Next;
                }
                Stack[Len].Path = SubDirs.Items[I];
                Stack[Len].ChildrenQueued = false;
                SubDirs.Items[I] = NULL;
                ++Len;
            }
        }
        winDirNameFree(&SubDirs);
    }
    for (size_t I = 0U; I < Len; ++I)
    {
        free(Stack[I].Path);
    }
    free(Stack);
    return Status;
}
#else
// TOCTOU-safe POSIX remove_dir_all using openat(O_NOFOLLOW | O_DIRECTORY) + unlinkat.
// Never follows symlinks and handles arbitrary non-UTF-8 byte filenames natively.
static int32_t posixRemoveDirContentsAt(int DirFd, int32_t* OutErr)
{
    const int DupFd = dup(DirFd);
    if (DupFd < 0)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    DIR* Dir = fdopendir(DupFd);
    if (Dir == NULL)
    {
        const int Err = errno;
        close(DupFd);
        palSetErr(OutErr, Err);
        return -1;
    }
    for (;;)
    {
        errno = 0;
        struct dirent* Ent = readdir(Dir);
        if (Ent == NULL)
        {
            if (errno != 0)
            {
                const int Err = errno;
                closedir(Dir);
                palSetErr(OutErr, Err);
                return -1;
            }
            break;
        }
        const char* Name = Ent->d_name;
        if ((Name[0] == '.' && Name[1] == '\0') || (Name[0] == '.' && Name[1] == '.' && Name[2] == '\0'))
        {
            continue;
        }
        // Try unlinking as non-directory first; if EISDIR/EPERM, descend via O_NOFOLLOW|O_DIRECTORY.
        if (unlinkat(DirFd, Name, 0) == 0)
        {
            continue;
        }
        if (errno == ENOENT)
        {
            continue;
        }
        if (errno != EISDIR && errno != EPERM)
        {
            const int Err = errno;
            closedir(Dir);
            palSetErr(OutErr, Err);
            return -1;
        }
        int SubFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW;
#ifdef O_CLOEXEC
        SubFlags |= O_CLOEXEC;
#endif
        const int SubFd = openat(DirFd, Name, SubFlags);
        if (SubFd < 0)
        {
            if (errno == ENOENT)
            {
                continue;
            }
            // If replaced by a symlink or non-directory in the meantime, unlink it directly.
            if (errno == ELOOP || errno == ENOTDIR)
            {
                if (unlinkat(DirFd, Name, 0) != 0 && errno != ENOENT)
                {
                    const int Err = errno;
                    closedir(Dir);
                    palSetErr(OutErr, Err);
                    return -1;
                }
                continue;
            }
            const int Err = errno;
            closedir(Dir);
            palSetErr(OutErr, Err);
            return -1;
        }
        if (posixRemoveDirContentsAt(SubFd, OutErr) != 0)
        {
            close(SubFd);
            closedir(Dir);
            return -1;
        }
        close(SubFd);
        if (unlinkat(DirFd, Name, AT_REMOVEDIR) != 0 && errno != ENOENT)
        {
            const int Err = errno;
            closedir(Dir);
            palSetErr(OutErr, Err);
            return -1;
        }
    }
    closedir(Dir);
    return 0;
}
#endif

int32_t __ink_fs_remove_dir_all(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    wchar_t StackWide[320];
    int32_t ConvErr = 0;
    wchar_t* Wide = palUtf8ToWideBuf(PathPtr, PathLen, StackWide, sizeof(StackWide) / sizeof(StackWide[0]), &ConvErr);
    if (Wide == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const int32_t Status = winRemoveDirAllWide(Wide, OutErr);
    palFreeWideBuf(Wide, StackWide);
    return Status;
#else
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    struct stat St;
    if (lstat(Path, &St) != 0)
    {
        const int Err = errno;
        palFreeCStrBuf(Path, StackPath);
        palSetErr(OutErr, Err);
        return -1;
    }
    if (!S_ISDIR(St.st_mode))
    {
        const int Rc = unlink(Path);
        const int Err = Rc != 0 ? errno : 0;
        palFreeCStrBuf(Path, StackPath);
        if (Rc != 0)
        {
            palSetErr(OutErr, Err);
            return -1;
        }
        return 0;
    }
    int OpenFlags = O_RDONLY | O_DIRECTORY | O_NOFOLLOW;
#ifdef O_CLOEXEC
    OpenFlags |= O_CLOEXEC;
#endif
    const int RootFd = open(Path, OpenFlags);
    if (RootFd < 0)
    {
        const int Err = errno;
        palFreeCStrBuf(Path, StackPath);
        palSetErr(OutErr, Err);
        return -1;
    }
    const int32_t ChildRes = posixRemoveDirContentsAt(RootFd, OutErr);
    close(RootFd);
    if (ChildRes != 0)
    {
        palFreeCStrBuf(Path, StackPath);
        return -1;
    }
    const int RmRes = rmdir(Path);
    const int RmErr = RmRes != 0 ? errno : 0;
    palFreeCStrBuf(Path, StackPath);
    if (RmRes != 0)
    {
        palSetErr(OutErr, RmErr);
        return -1;
    }
    return 0;
#endif
}

ptrdiff_t __ink_fs_read_at(int64_t Handle, uint64_t Offset, uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (Handle < 0 || Buf == NULL)
    {
        palSetErr(OutErr, Handle < 0 ? INK_OS_EBADF : INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    HANDLE WinH = palI64ToHandle(Handle);
    OVERLAPPED Ov;
    memset(&Ov, 0, sizeof(Ov));
    Ov.Offset = (DWORD)(Offset & 0xFFFFFFFFULL);
    Ov.OffsetHigh = (DWORD)(Offset >> 32U);
    const DWORD Chunk = Len > (size_t)0x7FFFFFFFU ? (DWORD)0x7FFFFFFFU : (DWORD)Len;
    DWORD ReadBytes = 0U;
    if (!ReadFile(WinH, Buf, Chunk, &ReadBytes, &Ov))
    {
        const DWORD Err = GetLastError();
        if (Err == ERROR_HANDLE_EOF)
        {
            return 0;
        }
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return (ptrdiff_t)ReadBytes;
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    if (Offset > (uint64_t)INT64_MAX || (uint64_t)(off_t)Offset != Offset)
    {
        palSetErr(OutErr, EOVERFLOW);
        return -1;
    }
    const size_t Chunk = Len > (size_t)INT_MAX ? (size_t)INT_MAX : Len;
    for (;;)
    {
        const ssize_t Res = pread(Fd, Buf, Chunk, (off_t)Offset);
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
#endif
}

ptrdiff_t __ink_fs_write_at(int64_t Handle, uint64_t Offset, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (Handle < 0 || Buf == NULL)
    {
        palSetErr(OutErr, Handle < 0 ? INK_OS_EBADF : INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    HANDLE WinH = palI64ToHandle(Handle);
    OVERLAPPED Ov;
    memset(&Ov, 0, sizeof(Ov));
    Ov.Offset = (DWORD)(Offset & 0xFFFFFFFFULL);
    Ov.OffsetHigh = (DWORD)(Offset >> 32U);
    const DWORD Chunk = Len > (size_t)0x7FFFFFFFU ? (DWORD)0x7FFFFFFFU : (DWORD)Len;
    DWORD Written = 0U;
    if (!WriteFile(WinH, Buf, Chunk, &Written, &Ov))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return (ptrdiff_t)Written;
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
    if (Offset > (uint64_t)INT64_MAX || (uint64_t)(off_t)Offset != Offset)
    {
        palSetErr(OutErr, EOVERFLOW);
        return -1;
    }
    palIgnoreSigpipeOnce();
    const size_t Chunk = Len > (size_t)INT_MAX ? (size_t)INT_MAX : Len;
    for (;;)
    {
        const ssize_t Res = pwrite(Fd, Buf, Chunk, (off_t)Offset);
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
#endif
}

int64_t __ink_fs_try_clone(int64_t Handle, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (Handle < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
#if defined(_WIN32)
    HANDLE DupH = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), palI64ToHandle(Handle), GetCurrentProcess(), &DupH, 0U, FALSE, DUPLICATE_SAME_ACCESS))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return palHandleToI64(DupH);
#else
    const int Fd = palI64ToPosixFd(Handle);
    if (Fd < 0)
    {
        palSetErr(OutErr, INK_OS_EBADF);
        return -1;
    }
#ifdef F_DUPFD_CLOEXEC
    const int DupFd = fcntl(Fd, F_DUPFD_CLOEXEC, 0);
#else
    const int DupFd = dup(Fd);
    if (DupFd >= 0)
    {
        palSetCloexec(DupFd);
    }
#endif
    if (DupFd < 0)
    {
        palSetErr(OutErr, errno);
        return -1;
    }
    return (int64_t)DupFd;
#endif
}

int32_t __ink_fs_set_readonly(const uint8_t* PathPtr, size_t PathLen, uint8_t Readonly, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    wchar_t StackWide[320];
    int32_t ConvErr = 0;
    wchar_t* Wide = palUtf8ToWideBuf(PathPtr, PathLen, StackWide, sizeof(StackWide) / sizeof(StackWide[0]), &ConvErr);
    if (Wide == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const DWORD Attr = GetFileAttributesW(Wide);
    if (Attr == INVALID_FILE_ATTRIBUTES)
    {
        const DWORD Err = GetLastError();
        palFreeWideBuf(Wide, StackWide);
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    const DWORD NextAttr = Readonly != 0U ? (Attr | FILE_ATTRIBUTE_READONLY) : (Attr & ~FILE_ATTRIBUTE_READONLY);
    const BOOL Ok = SetFileAttributesW(Wide, NextAttr);
    const DWORD Err = Ok ? 0U : GetLastError();
    palFreeWideBuf(Wide, StackWide);
    if (!Ok)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    struct stat St;
    if (stat(Path, &St) != 0)
    {
        const int Err = errno;
        palFreeCStrBuf(Path, StackPath);
        palSetErr(OutErr, Err);
        return -1;
    }
    const mode_t NextMode = Readonly != 0U ? (St.st_mode & ~(mode_t)(S_IWUSR | S_IWGRP | S_IWOTH)) : (St.st_mode | (mode_t)S_IWUSR);
    const int Rc = chmod(Path, NextMode);
    const int Err = Rc != 0 ? errno : 0;
    palFreeCStrBuf(Path, StackPath);
    if (Rc != 0)
    {
        palSetErr(OutErr, Err);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_set_mode(const uint8_t* PathPtr, size_t PathLen, uint32_t Mode, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    return __ink_fs_set_readonly(PathPtr, PathLen, (Mode & 0222U) == 0U ? 1U : 0U, OutErr);
#else
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const int Rc = chmod(Path, (mode_t)Mode);
    const int Err = Rc != 0 ? errno : 0;
    palFreeCStrBuf(Path, StackPath);
    if (Rc != 0)
    {
        palSetErr(OutErr, Err);
        return -1;
    }
    return 0;
#endif
}
