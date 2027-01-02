#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_internal.h"
#include "pal_utf.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <dlfcn.h>
#include <unistd.h>
#endif

static INK_THREAD_LOCAL uint8_t LastDylibErrBuf[512];
static INK_THREAD_LOCAL size_t LastDylibErrLen = 0U;

static void clearLastDylibErr(void)
{
    LastDylibErrLen = 0U;
}

static void setLastDylibErrText(const char* Msg)
{
    if (Msg == NULL || Msg[0] == '\0')
    {
        LastDylibErrLen = 0U;
        return;
    }
    size_t Len = strlen(Msg);
    if (Len > sizeof(LastDylibErrBuf))
    {
        Len = sizeof(LastDylibErrBuf);
        while (Len > 0U && ((uint8_t)Msg[Len] & 0xC0U) == 0x80U)
        {
            --Len;
        }
    }
    memcpy(LastDylibErrBuf, Msg, Len);
    LastDylibErrLen = Len;
}

static void setLastDylibErrOs(int32_t OsErr)
{
    if (OsErr == 0)
    {
        LastDylibErrLen = 0U;
        return;
    }
    LastDylibErrLen = __ink_os_err_message(OsErr, LastDylibErrBuf, sizeof(LastDylibErrBuf));
}

size_t __ink_dylib_last_error(uint8_t* OutBuf, size_t OutCap)
{
    if (OutBuf == NULL || OutCap == 0U || LastDylibErrLen == 0U)
    {
        return 0U;
    }
    size_t Copy = LastDylibErrLen;
    if (Copy > OutCap)
    {
        Copy = OutCap;
        while (Copy > 0U && (LastDylibErrBuf[Copy] & 0xC0U) == 0x80U)
        {
            --Copy;
        }
    }
    if (Copy > 0U)
    {
        memcpy(OutBuf, LastDylibErrBuf, Copy);
    }
    return Copy;
}

void* __ink_dylib_open(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    clearLastDylibErr();
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        setLastDylibErrText("empty dynamic library path");
        return NULL;
    }
#if defined(_WIN32)
    wchar_t StackWide[320];
    int32_t ConvErr = 0;
    wchar_t* Wide = palUtf8ToWideBuf(PathPtr, PathLen, StackWide, sizeof(StackWide) / sizeof(StackWide[0]), &ConvErr);
    if (Wide == NULL)
    {
        const int32_t Err = ConvErr != 0 ? ConvErr : INK_OS_EINVAL;
        palSetErr(OutErr, Err);
        setLastDylibErrOs(Err);
        return NULL;
    }
    HMODULE Mod = LoadLibraryW(Wide);
    const DWORD Err = Mod == NULL ? GetLastError() : 0U;
    palFreeWideBuf(Wide, StackWide);
    palSetErr(OutErr, (int32_t)Err);
    if (Mod == NULL)
    {
        setLastDylibErrOs((int32_t)Err);
    }
    return (void*)Mod;
#else
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        const int32_t Err = ConvErr != 0 ? ConvErr : INK_OS_EINVAL;
        palSetErr(OutErr, Err);
        setLastDylibErrOs(Err);
        return NULL;
    }
    // Clear any stale dlerror state before calling dlopen.
    (void)dlerror();
    errno = 0;
    void* Handle = dlopen(Path, RTLD_NOW | RTLD_LOCAL);
    if (Handle == NULL)
    {
        const int SavedErrno = errno;
        const char* DlMsg = dlerror();
        setLastDylibErrText(DlMsg);
        int Err = 0;
        if (DlMsg != NULL)
        {
            if (strstr(DlMsg, "No such file") != NULL || strstr(DlMsg, "cannot open shared object") != NULL || strstr(DlMsg, "image not found") != NULL || strstr(DlMsg, "not found") != NULL)
            {
                Err = ENOENT;
            }
            else if (strstr(DlMsg, "Permission denied") != NULL)
            {
                Err = EACCES;
            }
            else if (strstr(DlMsg, "cannot allocate") != NULL || strstr(DlMsg, "Out of memory") != NULL)
            {
                Err = ENOMEM;
            }
        }
        if (Err == 0)
        {
            if (strchr(Path, '/') != NULL)
            {
                if (access(Path, F_OK) != 0)
                {
                    Err = errno != 0 ? errno : ENOENT;
                }
                else if (access(Path, R_OK) != 0)
                {
                    Err = errno != 0 ? errno : EACCES;
                }
                else
                {
                    Err = SavedErrno != 0 ? SavedErrno : EINVAL;
                }
            }
            else
            {
                Err = SavedErrno != 0 ? SavedErrno : EINVAL;
            }
        }
        palSetErr(OutErr, Err);
    }
    palFreeCStrBuf(Path, StackPath);
    return Handle;
#endif
}

int32_t __ink_dylib_symbol_checked(void* Lib, const uint8_t* NamePtr, size_t NameLen, void** OutSym, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    clearLastDylibErr();
    if (OutSym != NULL)
    {
        *OutSym = NULL;
    }
    if (Lib == NULL || NamePtr == NULL || NameLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        setLastDylibErrText("invalid dynamic library handle or empty symbol name");
        return -1;
    }
    char StackName[256];
    int32_t ConvErr = 0;
    char* Name = palUtf8ToCStrBuf(NamePtr, NameLen, StackName, sizeof(StackName), &ConvErr);
    if (Name == NULL)
    {
        const int32_t Err = ConvErr != 0 ? ConvErr : INK_OS_EINVAL;
        palSetErr(OutErr, Err);
        setLastDylibErrText("symbol name contains interior NUL byte or allocation failed");
        return -1;
    }
#if defined(_WIN32)
    SetLastError(0U);
    void* Sym = (void*)GetProcAddress((HMODULE)Lib, Name);
    const DWORD Err = Sym == NULL ? GetLastError() : 0U;
    palFreeCStrBuf(Name, StackName);
    if (Sym == NULL)
    {
        const int32_t Code = Err != 0U ? (int32_t)Err : ERROR_PROC_NOT_FOUND;
        palSetErr(OutErr, Code);
        setLastDylibErrOs(Code);
        return -1;
    }
    if (OutSym != NULL)
    {
        *OutSym = Sym;
    }
    return 0;
#else
    (void)dlerror();
    void* Sym = dlsym(Lib, Name);
    const char* DlMsg = dlerror();
    palFreeCStrBuf(Name, StackName);
    if (DlMsg != NULL)
    {
        setLastDylibErrText(DlMsg);
        palSetErr(OutErr, ENOENT);
        return -1;
    }
    if (OutSym != NULL)
    {
        *OutSym = Sym;
    }
    return 0;
#endif
}

void* __ink_dylib_symbol(void* Lib, const uint8_t* NamePtr, size_t NameLen)
{
    void* Sym = NULL;
    int32_t Err = 0;
    if (__ink_dylib_symbol_checked(Lib, NamePtr, NameLen, &Sym, &Err) != 0)
    {
        return NULL;
    }
    return Sym;
}

void __ink_dylib_close(void* Lib)
{
    if (Lib == NULL)
    {
        return;
    }
#if defined(_WIN32)
    FreeLibrary((HMODULE)Lib);
#else
    dlclose(Lib);
#endif
}
