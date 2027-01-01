#include "ink/runtime/runtime.h"
#include "pal_internal.h"
#include "pal_utf.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <dlfcn.h>
#include <unistd.h>
#endif

void* __ink_dylib_open(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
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
    HMODULE Mod = LoadLibraryW(Wide);
    const DWORD Err = Mod == NULL ? GetLastError() : 0U;
    palFreeWideBuf(Wide, StackWide);
    palSetErr(OutErr, (int32_t)Err);
    return (void*)Mod;
#else
    char StackPath[512];
    int32_t ConvErr = 0;
    char* Path = palUtf8ToCStrBuf(PathPtr, PathLen, StackPath, sizeof(StackPath), &ConvErr);
    if (Path == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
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

void* __ink_dylib_symbol(void* Lib, const uint8_t* NamePtr, size_t NameLen)
{
    if (Lib == NULL || NamePtr == NULL || NameLen == 0U)
    {
        return NULL;
    }
    char StackName[256];
    char* Name = palUtf8ToCStrBuf(NamePtr, NameLen, StackName, sizeof(StackName), NULL);
    if (Name == NULL)
    {
        return NULL;
    }
#if defined(_WIN32)
    void* Sym = (void*)GetProcAddress((HMODULE)Lib, Name);
#else
    void* Sym = dlsym(Lib, Name);
#endif
    palFreeCStrBuf(Name, StackName);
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
