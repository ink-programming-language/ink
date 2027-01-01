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

size_t __ink_cstr_len(const uint8_t* Ptr)
{
    if (Ptr == NULL)
    {
        return 0U;
    }
    return strlen((const char*)Ptr);
}

void* __ink_dylib_open(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    HMODULE Mod = LoadLibraryW(Wide);
    const DWORD Err = Mod == NULL ? GetLastError() : 0U;
    free(Wide);
    palSetErr(OutErr, (int32_t)Err);
    return (void*)Mod;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    errno = 0;
    void* Handle = dlopen(Path, RTLD_NOW | RTLD_LOCAL);
    if (Handle == NULL)
    {
        int Err = errno;
        if (Err == 0)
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
                Err = EINVAL;
            }
        }
        palSetErr(OutErr, Err);
    }
    free(Path);
    return Handle;
#endif
}

void* __ink_dylib_symbol(void* Lib, const uint8_t* NamePtr, size_t NameLen)
{
    if (Lib == NULL || NamePtr == NULL || NameLen == 0U)
    {
        return NULL;
    }
    // Reject embedded NUL bytes and SIZE_MAX overflow via palUtf8ToCStrAlloc.
    char* Name = palUtf8ToCStrAlloc(NamePtr, NameLen);
    if (Name == NULL)
    {
        return NULL;
    }
#if defined(_WIN32)
    void* Sym = (void*)GetProcAddress((HMODULE)Lib, Name);
#else
    void* Sym = dlsym(Lib, Name);
#endif
    free(Name);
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
