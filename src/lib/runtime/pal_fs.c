#include "ink/runtime/runtime.h"
#include "pal_utf.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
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

static void setFsErr(int32_t* OutErr, int32_t Code)
{
    if (OutErr != NULL)
    {
        *OutErr = Code;
    }
}

#if defined(_WIN32)
static void filetimeToUnix(FILETIME Ft, int64_t* OutSecs, uint32_t* OutNanos)
{
    const uint64_t Ticks = ((uint64_t)Ft.dwHighDateTime << 32U) | (uint64_t)Ft.dwLowDateTime;
    const uint64_t UnixEpochTicks = 116444736000000000ULL;
    if (Ticks >= UnixEpochTicks)
    {
        const uint64_t Delta = Ticks - UnixEpochTicks;
        *OutSecs = (int64_t)(Delta / 10000000ULL);
        *OutNanos = (uint32_t)((Delta % 10000000ULL) * 100ULL);
    }
    else
    {
        *OutSecs = 0;
        *OutNanos = 0U;
    }
}

static uint32_t winAttrToFileType(DWORD Attr)
{
    if ((Attr & FILE_ATTRIBUTE_REPARSE_POINT) != 0U)
    {
        return INK_FS_TYPE_SYMLINK;
    }
    if ((Attr & FILE_ATTRIBUTE_DIRECTORY) != 0U)
    {
        return INK_FS_TYPE_DIR;
    }
    return INK_FS_TYPE_FILE;
}
#endif

int64_t __ink_fs_open(const uint8_t* PathPtr, size_t PathLen, uint32_t Flags, uint32_t Mode, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
#if defined(_WIN32)
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
#else
        setFsErr(OutErr, EINVAL);
#endif
        return -1;
    }
#if defined(_WIN32)
    (void)Mode;
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    DWORD Access = 0U;
    if ((Flags & INK_FS_OPEN_READ) != 0U)
    {
        Access |= GENERIC_READ;
    }
    if ((Flags & INK_FS_OPEN_APPEND) != 0U)
    {
        Access |= FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES;
    }
    else if ((Flags & INK_FS_OPEN_WRITE) != 0U)
    {
        Access |= GENERIC_WRITE;
    }
    DWORD Disposition = OPEN_EXISTING;
    if ((Flags & INK_FS_OPEN_CREATE_NEW) != 0U)
    {
        Disposition = CREATE_NEW;
    }
    else if ((Flags & INK_FS_OPEN_CREATE) != 0U && (Flags & INK_FS_OPEN_TRUNCATE) != 0U)
    {
        Disposition = CREATE_ALWAYS;
    }
    else if ((Flags & INK_FS_OPEN_CREATE) != 0U)
    {
        Disposition = OPEN_ALWAYS;
    }
    else if ((Flags & INK_FS_OPEN_TRUNCATE) != 0U)
    {
        Disposition = TRUNCATE_EXISTING;
    }
    const DWORD Share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE Handle = CreateFileW(Wide, Access, Share, NULL, Disposition, FILE_ATTRIBUTE_NORMAL, NULL);
    const DWORD Err = Handle == INVALID_HANDLE_VALUE ? GetLastError() : 0U;
    free(Wide);
    if (Handle == INVALID_HANDLE_VALUE)
    {
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    return (int64_t)(intptr_t)Handle;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        setFsErr(OutErr, EINVAL);
        return -1;
    }
    int OpenFlags = 0;
    const bool WantRead = (Flags & INK_FS_OPEN_READ) != 0U;
    const bool WantWrite = (Flags & INK_FS_OPEN_WRITE) != 0U || (Flags & INK_FS_OPEN_APPEND) != 0U;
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
    const mode_t Perm = Mode == 0U ? 0666 : (mode_t)Mode;
    int Fd = -1;
    do
    {
        Fd = open(Path, OpenFlags, Perm);
    } while (Fd < 0 && errno == EINTR);
    const int SavedErr = Fd < 0 ? errno : 0;
    free(Path);
    if (Fd < 0)
    {
        setFsErr(OutErr, SavedErr);
        return -1;
    }
    return (int64_t)Fd;
#endif
}

int32_t __ink_fs_close(int64_t Handle, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (Handle < 0)
    {
        return 0;
    }
#if defined(_WIN32)
    HANDLE WinHandle = (HANDLE)(intptr_t)Handle;
    if (!CloseHandle(WinHandle))
    {
        setFsErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return 0;
#else
    if (close((int)Handle) != 0)
    {
        setFsErr(OutErr, errno);
        return -1;
    }
    return 0;
#endif
}

ptrdiff_t __ink_fs_read(int64_t Handle, uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (Handle < 0 || Buf == NULL)
    {
#if defined(_WIN32)
        setFsErr(OutErr, (int32_t)ERROR_INVALID_HANDLE);
#else
        setFsErr(OutErr, EBADF);
#endif
        return -1;
    }
#if defined(_WIN32)
    const DWORD Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFFU : (DWORD)Len;
    DWORD ReadBytes = 0U;
    if (!ReadFile((HANDLE)(intptr_t)Handle, Buf, Chunk, &ReadBytes, NULL))
    {
        const DWORD Err = GetLastError();
        if (Err == ERROR_BROKEN_PIPE || Err == ERROR_HANDLE_EOF)
        {
            return 0;
        }
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    return (ptrdiff_t)ReadBytes;
#else
    for (;;)
    {
        const ssize_t Res = read((int)Handle, Buf, Len);
        if (Res < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            setFsErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)Res;
    }
#endif
}

ptrdiff_t __ink_fs_write(int64_t Handle, const uint8_t* Buf, size_t Len, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (Len == 0U)
    {
        return 0;
    }
    if (Handle < 0 || Buf == NULL)
    {
#if defined(_WIN32)
        setFsErr(OutErr, (int32_t)ERROR_INVALID_HANDLE);
#else
        setFsErr(OutErr, EBADF);
#endif
        return -1;
    }
#if defined(_WIN32)
    const DWORD Chunk = Len > 0x7FFFFFFFU ? 0x7FFFFFFFU : (DWORD)Len;
    DWORD Written = 0U;
    if (!WriteFile((HANDLE)(intptr_t)Handle, Buf, Chunk, &Written, NULL))
    {
        setFsErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return (ptrdiff_t)Written;
#else
    for (;;)
    {
        const ssize_t Res = write((int)Handle, Buf, Len);
        if (Res < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            setFsErr(OutErr, errno);
            return -1;
        }
        return (ptrdiff_t)Res;
    }
#endif
}

int64_t __ink_fs_seek(int64_t Handle, int64_t Offset, uint32_t Whence, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (Handle < 0 || Whence > 2U)
    {
#if defined(_WIN32)
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
#else
        setFsErr(OutErr, EINVAL);
#endif
        return -1;
    }
#if defined(_WIN32)
    const DWORD Method = Whence == 0U ? FILE_BEGIN : (Whence == 1U ? FILE_CURRENT : FILE_END);
    LARGE_INTEGER Dist;
    Dist.QuadPart = Offset;
    LARGE_INTEGER Pos;
    Pos.QuadPart = 0;
    if (!SetFilePointerEx((HANDLE)(intptr_t)Handle, Dist, &Pos, Method))
    {
        setFsErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return (int64_t)Pos.QuadPart;
#else
    const int PosixWhence = Whence == 0U ? SEEK_SET : (Whence == 1U ? SEEK_CUR : SEEK_END);
    const off_t Pos = lseek((int)Handle, (off_t)Offset, PosixWhence);
    if (Pos == (off_t)-1)
    {
        setFsErr(OutErr, errno);
        return -1;
    }
    return (int64_t)Pos;
#endif
}

int32_t __ink_fs_flush(int64_t Handle, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    (void)Handle;
    return 0;
}

int32_t __ink_fs_sync(int64_t Handle, uint8_t DataOnly, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (Handle < 0)
    {
#if defined(_WIN32)
        setFsErr(OutErr, (int32_t)ERROR_INVALID_HANDLE);
#else
        setFsErr(OutErr, EBADF);
#endif
        return -1;
    }
#if defined(_WIN32)
    (void)DataOnly;
    if (!FlushFileBuffers((HANDLE)(intptr_t)Handle))
    {
        setFsErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return 0;
#else
    int Res = 0;
#if defined(__linux__)
    Res = DataOnly != 0U ? fdatasync((int)Handle) : fsync((int)Handle);
#else
    (void)DataOnly;
    Res = fsync((int)Handle);
#endif
    if (Res != 0)
    {
        setFsErr(OutErr, errno);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_set_len(int64_t Handle, uint64_t Size, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (Handle < 0)
    {
#if defined(_WIN32)
        setFsErr(OutErr, (int32_t)ERROR_INVALID_HANDLE);
#else
        setFsErr(OutErr, EBADF);
#endif
        return -1;
    }
#if defined(_WIN32)
    FILE_END_OF_FILE_INFO Info;
    Info.EndOfFile.QuadPart = (LONGLONG)Size;
    if (!SetFileInformationByHandle((HANDLE)(intptr_t)Handle, FileEndOfFileInfo, &Info, (DWORD)sizeof(Info)))
    {
        setFsErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return 0;
#else
    int Res = 0;
    do
    {
        Res = ftruncate((int)Handle, (off_t)Size);
    } while (Res != 0 && errno == EINTR);
    if (Res != 0)
    {
        setFsErr(OutErr, errno);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_stat(const uint8_t* PathPtr, size_t PathLen, uint8_t FollowLinks, void* OutMetaRaw, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U || OutMetaRaw == NULL)
    {
#if defined(_WIN32)
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
#else
        setFsErr(OutErr, EINVAL);
#endif
        return -1;
    }
    InkFsMetadata* Meta = (InkFsMetadata*)OutMetaRaw;
    memset(Meta, 0, sizeof(*Meta));
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    if (FollowLinks != 0U)
    {
        HANDLE H = CreateFileW(Wide, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (H != INVALID_HANDLE_VALUE)
        {
            BY_HANDLE_FILE_INFORMATION Info;
            const BOOL Ok = GetFileInformationByHandle(H, &Info);
            const DWORD Err = Ok ? 0U : GetLastError();
            CloseHandle(H);
            free(Wide);
            if (!Ok)
            {
                setFsErr(OutErr, (int32_t)Err);
                return -1;
            }
            Meta->Size = ((uint64_t)Info.nFileSizeHigh << 32U) | (uint64_t)Info.nFileSizeLow;
            Meta->FileType = (Info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U ? INK_FS_TYPE_DIR : INK_FS_TYPE_FILE;
            Meta->Readonly = (Info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0U ? 1U : 0U;
            filetimeToUnix(Info.ftLastWriteTime, &Meta->ModifiedSecs, &Meta->ModifiedNanos);
            filetimeToUnix(Info.ftCreationTime, &Meta->CreatedSecs, &Meta->CreatedNanos);
            filetimeToUnix(Info.ftLastAccessTime, &Meta->AccessedSecs, &Meta->AccessedNanos);
            return 0;
        }
    }
    WIN32_FILE_ATTRIBUTE_DATA AttrData;
    const BOOL Ok = GetFileAttributesExW(Wide, GetFileExInfoStandard, &AttrData);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(Wide);
    if (!Ok)
    {
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    Meta->Size = ((uint64_t)AttrData.nFileSizeHigh << 32U) | (uint64_t)AttrData.nFileSizeLow;
    Meta->FileType = winAttrToFileType(AttrData.dwFileAttributes);
    Meta->Readonly = (AttrData.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0U ? 1U : 0U;
    filetimeToUnix(AttrData.ftLastWriteTime, &Meta->ModifiedSecs, &Meta->ModifiedNanos);
    filetimeToUnix(AttrData.ftCreationTime, &Meta->CreatedSecs, &Meta->CreatedNanos);
    filetimeToUnix(AttrData.ftLastAccessTime, &Meta->AccessedSecs, &Meta->AccessedNanos);
    return 0;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        setFsErr(OutErr, EINVAL);
        return -1;
    }
    struct stat St;
    const int Res = FollowLinks != 0U ? stat(Path, &St) : lstat(Path, &St);
    const int SavedErr = Res != 0 ? errno : 0;
    free(Path);
    if (Res != 0)
    {
        setFsErr(OutErr, SavedErr);
        return -1;
    }
    Meta->Size = (uint64_t)St.st_size;
    if (S_ISLNK(St.st_mode))
    {
        Meta->FileType = INK_FS_TYPE_SYMLINK;
    }
    else if (S_ISDIR(St.st_mode))
    {
        Meta->FileType = INK_FS_TYPE_DIR;
    }
    else if (S_ISREG(St.st_mode))
    {
        Meta->FileType = INK_FS_TYPE_FILE;
    }
    else
    {
        Meta->FileType = INK_FS_TYPE_OTHER;
    }
    Meta->Readonly = (St.st_mode & 0222) == 0 ? 1U : 0U;
#if defined(__APPLE__)
    Meta->ModifiedSecs = (int64_t)St.st_mtimespec.tv_sec;
    Meta->ModifiedNanos = (uint32_t)St.st_mtimespec.tv_nsec;
    Meta->CreatedSecs = (int64_t)St.st_birthtimespec.tv_sec;
    Meta->CreatedNanos = (uint32_t)St.st_birthtimespec.tv_nsec;
    Meta->AccessedSecs = (int64_t)St.st_atimespec.tv_sec;
    Meta->AccessedNanos = (uint32_t)St.st_atimespec.tv_nsec;
#else
    Meta->ModifiedSecs = (int64_t)St.st_mtim.tv_sec;
    Meta->ModifiedNanos = (uint32_t)St.st_mtim.tv_nsec;
    Meta->CreatedSecs = (int64_t)St.st_ctim.tv_sec;
    Meta->CreatedNanos = (uint32_t)St.st_ctim.tv_nsec;
    Meta->AccessedSecs = (int64_t)St.st_atim.tv_sec;
    Meta->AccessedNanos = (uint32_t)St.st_atim.tv_nsec;
#endif
    return 0;
#endif
}

int32_t __ink_fs_fstat(int64_t Handle, void* OutMetaRaw, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (Handle < 0 || OutMetaRaw == NULL)
    {
#if defined(_WIN32)
        setFsErr(OutErr, (int32_t)ERROR_INVALID_HANDLE);
#else
        setFsErr(OutErr, EBADF);
#endif
        return -1;
    }
    InkFsMetadata* Meta = (InkFsMetadata*)OutMetaRaw;
    memset(Meta, 0, sizeof(*Meta));
#if defined(_WIN32)
    BY_HANDLE_FILE_INFORMATION Info;
    if (!GetFileInformationByHandle((HANDLE)(intptr_t)Handle, &Info))
    {
        setFsErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    Meta->Size = ((uint64_t)Info.nFileSizeHigh << 32U) | (uint64_t)Info.nFileSizeLow;
    Meta->FileType = (Info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U ? INK_FS_TYPE_DIR : INK_FS_TYPE_FILE;
    Meta->Readonly = (Info.dwFileAttributes & FILE_ATTRIBUTE_READONLY) != 0U ? 1U : 0U;
    filetimeToUnix(Info.ftLastWriteTime, &Meta->ModifiedSecs, &Meta->ModifiedNanos);
    filetimeToUnix(Info.ftCreationTime, &Meta->CreatedSecs, &Meta->CreatedNanos);
    filetimeToUnix(Info.ftLastAccessTime, &Meta->AccessedSecs, &Meta->AccessedNanos);
    return 0;
#else
    struct stat St;
    if (fstat((int)Handle, &St) != 0)
    {
        setFsErr(OutErr, errno);
        return -1;
    }
    Meta->Size = (uint64_t)St.st_size;
    Meta->FileType = S_ISDIR(St.st_mode) ? INK_FS_TYPE_DIR : (S_ISREG(St.st_mode) ? INK_FS_TYPE_FILE : INK_FS_TYPE_OTHER);
    Meta->Readonly = (St.st_mode & 0222) == 0 ? 1U : 0U;
#if defined(__APPLE__)
    Meta->ModifiedSecs = (int64_t)St.st_mtimespec.tv_sec;
    Meta->ModifiedNanos = (uint32_t)St.st_mtimespec.tv_nsec;
    Meta->CreatedSecs = (int64_t)St.st_birthtimespec.tv_sec;
    Meta->CreatedNanos = (uint32_t)St.st_birthtimespec.tv_nsec;
    Meta->AccessedSecs = (int64_t)St.st_atimespec.tv_sec;
    Meta->AccessedNanos = (uint32_t)St.st_atimespec.tv_nsec;
#else
    Meta->ModifiedSecs = (int64_t)St.st_mtim.tv_sec;
    Meta->ModifiedNanos = (uint32_t)St.st_mtim.tv_nsec;
    Meta->CreatedSecs = (int64_t)St.st_ctim.tv_sec;
    Meta->CreatedNanos = (uint32_t)St.st_ctim.tv_nsec;
    Meta->AccessedSecs = (int64_t)St.st_atim.tv_sec;
    Meta->AccessedNanos = (uint32_t)St.st_atim.tv_nsec;
#endif
    return 0;
#endif
}

int32_t __ink_fs_mkdir(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    const BOOL Ok = CreateDirectoryW(Wide, NULL);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(Wide);
    if (!Ok)
    {
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        setFsErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = mkdir(Path, 0777);
    const int SavedErr = Res != 0 ? errno : 0;
    free(Path);
    if (Res != 0)
    {
        setFsErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_remove_file(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    const BOOL Ok = DeleteFileW(Wide);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(Wide);
    if (!Ok)
    {
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        setFsErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = unlink(Path);
    const int SavedErr = Res != 0 ? errno : 0;
    free(Path);
    if (Res != 0)
    {
        setFsErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_remove_dir(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    const BOOL Ok = RemoveDirectoryW(Wide);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(Wide);
    if (!Ok)
    {
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        setFsErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = rmdir(Path);
    const int SavedErr = Res != 0 ? errno : 0;
    free(Path);
    if (Res != 0)
    {
        setFsErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_rename(const uint8_t* OldPtr, size_t OldLen, const uint8_t* NewPtr, size_t NewLen, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* OldW = palUtf8ToWideAlloc(OldPtr, OldLen);
    wchar_t* NewW = palUtf8ToWideAlloc(NewPtr, NewLen);
    if (OldW == NULL || NewW == NULL)
    {
        free(OldW);
        free(NewW);
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    const BOOL Ok = MoveFileExW(OldW, NewW, MOVEFILE_REPLACE_EXISTING);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(OldW);
    free(NewW);
    if (!Ok)
    {
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* OldP = palUtf8ToCStrAlloc(OldPtr, OldLen);
    char* NewP = palUtf8ToCStrAlloc(NewPtr, NewLen);
    if (OldP == NULL || NewP == NULL)
    {
        free(OldP);
        free(NewP);
        setFsErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = rename(OldP, NewP);
    const int SavedErr = Res != 0 ? errno : 0;
    free(OldP);
    free(NewP);
    if (Res != 0)
    {
        setFsErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_copy(const uint8_t* SrcPtr, size_t SrcLen, const uint8_t* DstPtr, size_t DstLen, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* SrcW = palUtf8ToWideAlloc(SrcPtr, SrcLen);
    wchar_t* DstW = palUtf8ToWideAlloc(DstPtr, DstLen);
    if (SrcW == NULL || DstW == NULL)
    {
        free(SrcW);
        free(DstW);
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    const BOOL Ok = CopyFileW(SrcW, DstW, FALSE);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(SrcW);
    free(DstW);
    if (!Ok)
    {
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    int32_t Err = 0;
    const int64_t InH = __ink_fs_open(SrcPtr, SrcLen, INK_FS_OPEN_READ, 0U, &Err);
    if (InH < 0)
    {
        setFsErr(OutErr, Err);
        return -1;
    }
    const int64_t OutH = __ink_fs_open(DstPtr, DstLen, INK_FS_OPEN_WRITE | INK_FS_OPEN_CREATE | INK_FS_OPEN_TRUNCATE, 0666U, &Err);
    if (OutH < 0)
    {
        __ink_fs_close(InH, NULL);
        setFsErr(OutErr, Err);
        return -1;
    }
    uint8_t Buf[16384];
    for (;;)
    {
        const ptrdiff_t N = __ink_fs_read(InH, Buf, sizeof(Buf), &Err);
        if (N < 0)
        {
            __ink_fs_close(InH, NULL);
            __ink_fs_close(OutH, NULL);
            setFsErr(OutErr, Err);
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
                setFsErr(OutErr, Err != 0 ? Err : EIO);
                return -1;
            }
            Off += (size_t)W;
        }
    }
    __ink_fs_close(InH, NULL);
    return __ink_fs_close(OutH, OutErr);
#endif
}

int32_t __ink_fs_symlink(const uint8_t* TargetPtr, size_t TargetLen, const uint8_t* LinkPtr, size_t LinkLen, uint8_t IsDir, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* TargetW = palUtf8ToWideAlloc(TargetPtr, TargetLen);
    wchar_t* LinkW = palUtf8ToWideAlloc(LinkPtr, LinkLen);
    if (TargetW == NULL || LinkW == NULL)
    {
        free(TargetW);
        free(LinkW);
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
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
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    (void)IsDir;
    char* TargetP = palUtf8ToCStrAlloc(TargetPtr, TargetLen);
    char* LinkP = palUtf8ToCStrAlloc(LinkPtr, LinkLen);
    if (TargetP == NULL || LinkP == NULL)
    {
        free(TargetP);
        free(LinkP);
        setFsErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = symlink(TargetP, LinkP);
    const int SavedErr = Res != 0 ? errno : 0;
    free(TargetP);
    free(LinkP);
    if (Res != 0)
    {
        setFsErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_hard_link(const uint8_t* SrcPtr, size_t SrcLen, const uint8_t* DstPtr, size_t DstLen, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* SrcW = palUtf8ToWideAlloc(SrcPtr, SrcLen);
    wchar_t* DstW = palUtf8ToWideAlloc(DstPtr, DstLen);
    if (SrcW == NULL || DstW == NULL)
    {
        free(SrcW);
        free(DstW);
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    const BOOL Ok = CreateHardLinkW(DstW, SrcW, NULL);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(SrcW);
    free(DstW);
    if (!Ok)
    {
        setFsErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* SrcP = palUtf8ToCStrAlloc(SrcPtr, SrcLen);
    char* DstP = palUtf8ToCStrAlloc(DstPtr, DstLen);
    if (SrcP == NULL || DstP == NULL)
    {
        free(SrcP);
        free(DstP);
        setFsErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = link(SrcP, DstP);
    const int SavedErr = Res != 0 ? errno : 0;
    free(SrcP);
    free(DstP);
    if (Res != 0)
    {
        setFsErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_fs_read_link(const uint8_t* PathPtr, size_t PathLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
#if defined(_WIN32)
    return __ink_fs_canonicalize(PathPtr, PathLen, OutBuf, OutCap, OutLen, OutErr);
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        setFsErr(OutErr, EINVAL);
        return 0;
    }
    char Tmp[4096];
    const ssize_t N = readlink(Path, Tmp, sizeof(Tmp));
    const int SavedErr = N < 0 ? errno : 0;
    free(Path);
    if (N < 0)
    {
        setFsErr(OutErr, SavedErr);
        return 0;
    }
    return palCopyBytesToOut((const uint8_t*)Tmp, (size_t)N, OutBuf, OutCap, OutLen);
#endif
}

int32_t __ink_fs_canonicalize(const uint8_t* PathPtr, size_t PathLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return 0;
    }
    HANDLE H = CreateFileW(Wide, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    const DWORD OpenErr = H == INVALID_HANDLE_VALUE ? GetLastError() : 0U;
    free(Wide);
    if (H == INVALID_HANDLE_VALUE)
    {
        setFsErr(OutErr, (int32_t)OpenErr);
        return 0;
    }
    const DWORD Needed = GetFinalPathNameByHandleW(H, NULL, 0, FILE_NAME_NORMALIZED);
    if (Needed == 0U)
    {
        setFsErr(OutErr, (int32_t)GetLastError());
        CloseHandle(H);
        return 0;
    }
    wchar_t* ResW = (wchar_t*)malloc(((size_t)Needed + 1U) * sizeof(wchar_t));
    if (ResW == NULL)
    {
        CloseHandle(H);
        setFsErr(OutErr, (int32_t)ERROR_OUTOFMEMORY);
        return 0;
    }
    const DWORD Written = GetFinalPathNameByHandleW(H, ResW, Needed, FILE_NAME_NORMALIZED);
    const DWORD Err = Written == 0U ? GetLastError() : 0U;
    CloseHandle(H);
    if (Written == 0U)
    {
        free(ResW);
        setFsErr(OutErr, (int32_t)Err);
        return 0;
    }
    const wchar_t* Clean = ResW;
    int CleanLen = (int)Written;
    if (CleanLen >= 4 && Clean[0] == L'\\' && Clean[1] == L'\\' && Clean[2] == L'?' && Clean[3] == L'\\')
    {
        Clean += 4;
        CleanLen -= 4;
    }
    const int32_t Status = palWideToUtf8Buf(Clean, CleanLen, OutBuf, OutCap, OutLen);
    free(ResW);
    return Status;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        setFsErr(OutErr, EINVAL);
        return 0;
    }
    char* Resolved = realpath(Path, NULL);
    const int SavedErr = Resolved == NULL ? errno : 0;
    free(Path);
    if (Resolved == NULL)
    {
        setFsErr(OutErr, SavedErr);
        return 0;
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
#endif
} InkDirIter;

void* __ink_fs_dir_open(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
#if defined(_WIN32)
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
#else
        setFsErr(OutErr, EINVAL);
#endif
        return NULL;
    }
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        setFsErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return NULL;
    }
    const size_t WLen = wcslen(Wide);
    wchar_t* Pattern = (wchar_t*)malloc((WLen + 3U) * sizeof(wchar_t));
    if (Pattern == NULL)
    {
        free(Wide);
        setFsErr(OutErr, (int32_t)ERROR_OUTOFMEMORY);
        return NULL;
    }
    memcpy(Pattern, Wide, WLen * sizeof(wchar_t));
    size_t Pos = WLen;
    if (Pos > 0U && Pattern[Pos - 1U] != L'\\' && Pattern[Pos - 1U] != L'/')
    {
        Pattern[Pos++] = L'\\';
    }
    Pattern[Pos++] = L'*';
    Pattern[Pos] = L'\0';
    free(Wide);

    InkDirIter* Iter = (InkDirIter*)calloc(1U, sizeof(InkDirIter));
    if (Iter == NULL)
    {
        free(Pattern);
        setFsErr(OutErr, (int32_t)ERROR_OUTOFMEMORY);
        return NULL;
    }
    Iter->FindHandle = FindFirstFileW(Pattern, &Iter->FindData);
    const DWORD Err = Iter->FindHandle == INVALID_HANDLE_VALUE ? GetLastError() : 0U;
    free(Pattern);
    if (Iter->FindHandle == INVALID_HANDLE_VALUE)
    {
        free(Iter);
        setFsErr(OutErr, (int32_t)Err);
        return NULL;
    }
    Iter->HasBuffered = true;
    Iter->Done = false;
    return Iter;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        setFsErr(OutErr, EINVAL);
        return NULL;
    }
    DIR* Dir = opendir(Path);
    const int SavedErr = Dir == NULL ? errno : 0;
    free(Path);
    if (Dir == NULL)
    {
        setFsErr(OutErr, SavedErr);
        return NULL;
    }
    InkDirIter* Iter = (InkDirIter*)calloc(1U, sizeof(InkDirIter));
    if (Iter == NULL)
    {
        closedir(Dir);
        setFsErr(OutErr, ENOMEM);
        return NULL;
    }
    Iter->Dir = Dir;
    return Iter;
#endif
}

int32_t __ink_fs_dir_next(void* IterRaw, uint8_t* OutNameBuf, size_t NameCap, size_t* OutNameLen, uint32_t* OutFileType, int32_t* OutErr)
{
    setFsErr(OutErr, 0);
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
                setFsErr(OutErr, (int32_t)Err);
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
            *OutFileType = winAttrToFileType(Iter->FindData.dwFileAttributes);
        }
        const int32_t Status = palWideToUtf8Buf(Name, -1, OutNameBuf, NameCap, OutNameLen);
        if (Status == -1)
        {
            return -2; // Buffer too small; caller retries without advancing.
        }
        Iter->HasBuffered = false;
        return Status == 1 ? 1 : -1;
    }
    return 0;
#else
    for (;;)
    {
        errno = 0;
        struct dirent* Ent = readdir(Iter->Dir);
        if (Ent == NULL)
        {
            if (errno != 0)
            {
                setFsErr(OutErr, errno);
                return -1;
            }
            return 0;
        }
        const char* Name = Ent->d_name;
        if ((Name[0] == '.' && Name[1] == '\0') || (Name[0] == '.' && Name[1] == '.' && Name[2] == '\0'))
        {
            continue;
        }
        if (OutFileType != NULL)
        {
#if defined(DT_REG)
            switch (Ent->d_type)
            {
            case DT_REG:
                *OutFileType = INK_FS_TYPE_FILE;
                break;
            case DT_DIR:
                *OutFileType = INK_FS_TYPE_DIR;
                break;
            case DT_LNK:
                *OutFileType = INK_FS_TYPE_SYMLINK;
                break;
            default:
                *OutFileType = INK_FS_TYPE_OTHER;
                break;
            }
#else
            *OutFileType = INK_FS_TYPE_OTHER;
#endif
        }
        const size_t NLen = strlen(Name);
        if (OutNameLen != NULL)
        {
            *OutNameLen = NLen;
        }
        if (OutNameBuf != NULL && NameCap > 0U)
        {
            const size_t Copy = NLen < NameCap ? NLen : NameCap;
            memcpy(OutNameBuf, Name, Copy);
        }
        return 1;
    }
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
    if (Iter->Dir != NULL)
    {
        closedir(Iter->Dir);
    }
#endif
    free(Iter);
}
