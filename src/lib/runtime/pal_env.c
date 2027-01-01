#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_internal.h"
#include "pal_utf.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <limits.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#else
extern char** environ;
#endif
#endif

static InkOsLock EnvLock = INK_OS_LOCK_INIT;

void palEnvLock(void)
{
    osLockAcquire(&EnvLock);
}

void palEnvUnlock(void)
{
    osLockRelease(&EnvLock);
}

int32_t __ink_env_get(const uint8_t* NamePtr, size_t NameLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
    if (NamePtr == NULL || NameLen == 0U)
    {
        return INK_PAL_BUF_ERR;
    }
#if defined(_WIN32)
    wchar_t* WideName = palUtf8ToWideAlloc(NamePtr, NameLen);
    if (WideName == NULL)
    {
        return INK_PAL_BUF_ERR;
    }
    DWORD Cap = 256U;
    wchar_t* ValW = NULL;
    DWORD Actual = 0U;
    for (;;)
    {
        ValW = (wchar_t*)malloc((size_t)Cap * sizeof(wchar_t));
        if (ValW == NULL)
        {
            free(WideName);
            return INK_PAL_BUF_ERR;
        }
        SetLastError(0U);
        Actual = GetEnvironmentVariableW(WideName, ValW, Cap);
        if (Actual == 0U)
        {
            const DWORD Err = GetLastError();
            free(ValW);
            free(WideName);
            if (Err == ERROR_ENVVAR_NOT_FOUND)
            {
                return INK_PAL_BUF_ERR;
            }
            return INK_PAL_BUF_OK; // Present with empty string.
        }
        if (Actual < Cap)
        {
            break;
        }
        free(ValW);
        Cap = Actual + 1U;
    }
    free(WideName);
    const int32_t Status = palWideToUtf8Buf(ValW, (int)Actual, OutBuf, OutCap, OutLen);
    free(ValW);
    return Status;
#else
    char* Name = palUtf8ToCStrAlloc(NamePtr, NameLen);
    if (Name == NULL)
    {
        return INK_PAL_BUF_ERR;
    }
    palEnvLock();
    const char* Val = getenv(Name);
    int32_t Status = INK_PAL_BUF_ERR;
    if (Val != NULL)
    {
        Status = palCopyBytesToOut((const uint8_t*)Val, strlen(Val), OutBuf, OutCap, OutLen);
    }
    palEnvUnlock();
    free(Name);
    return Status;
#endif
}

int32_t __ink_env_set(const uint8_t* NamePtr, size_t NameLen, const uint8_t* ValPtr, size_t ValLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (NamePtr == NULL || NameLen == 0U || (ValLen > 0U && ValPtr == NULL))
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    wchar_t* NameW = palUtf8ToWideAlloc(NamePtr, NameLen);
    wchar_t* ValW = palUtf8ToWideAlloc(ValPtr, ValLen);
    if (NameW == NULL || ValW == NULL)
    {
        free(NameW);
        free(ValW);
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    const BOOL Ok = SetEnvironmentVariableW(NameW, ValW);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(NameW);
    free(ValW);
    if (!Ok)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* Name = palUtf8ToCStrAlloc(NamePtr, NameLen);
    char* Val = palUtf8ToCStrAlloc(ValPtr, ValLen);
    if (Name == NULL || Val == NULL)
    {
        free(Name);
        free(Val);
        palSetErr(OutErr, EINVAL);
        return -1;
    }
    palEnvLock();
    const int Res = setenv(Name, Val, 1);
    const int SavedErr = Res != 0 ? errno : 0;
    palEnvUnlock();
    free(Name);
    free(Val);
    if (Res != 0)
    {
        palSetErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_env_remove(const uint8_t* NamePtr, size_t NameLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (NamePtr == NULL || NameLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    wchar_t* NameW = palUtf8ToWideAlloc(NamePtr, NameLen);
    if (NameW == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    const BOOL Ok = SetEnvironmentVariableW(NameW, NULL);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(NameW);
    if (!Ok && Err != ERROR_ENVVAR_NOT_FOUND)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* Name = palUtf8ToCStrAlloc(NamePtr, NameLen);
    if (Name == NULL)
    {
        palSetErr(OutErr, EINVAL);
        return -1;
    }
    palEnvLock();
    const int Res = unsetenv(Name);
    const int SavedErr = Res != 0 ? errno : 0;
    palEnvUnlock();
    free(Name);
    if (Res != 0)
    {
        palSetErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

typedef struct InkEnvPair
{
        uint8_t* Key;
        size_t KeyLen;
        uint8_t* Val;
        size_t ValLen;
} InkEnvPair;

typedef struct InkEnvList
{
        InkEnvPair* Items;
        size_t Count;
        size_t Cap;
} InkEnvList;

static void envListPush(InkEnvList* List, const uint8_t* K, size_t KLen, const uint8_t* V, size_t VLen)
{
    if (List->Count == List->Cap)
    {
        const size_t Next = List->Cap == 0U ? 32U : List->Cap * 2U;
        if (Next < List->Cap || Next > SIZE_MAX / sizeof(InkEnvPair))
        {
            return;
        }
        InkEnvPair* Grown = (InkEnvPair*)realloc(List->Items, Next * sizeof(InkEnvPair));
        if (Grown == NULL)
        {
            return;
        }
        List->Items = Grown;
        List->Cap = Next;
    }
    uint8_t* KCopy = (uint8_t*)malloc(KLen + 1U);
    uint8_t* VCopy = (uint8_t*)malloc(VLen + 1U);
    if (KCopy == NULL || VCopy == NULL)
    {
        free(KCopy);
        free(VCopy);
        return;
    }
    if (KLen > 0U)
    {
        memcpy(KCopy, K, KLen);
    }
    KCopy[KLen] = 0U;
    if (VLen > 0U)
    {
        memcpy(VCopy, V, VLen);
    }
    VCopy[VLen] = 0U;
    List->Items[List->Count].Key = KCopy;
    List->Items[List->Count].KeyLen = KLen;
    List->Items[List->Count].Val = VCopy;
    List->Items[List->Count].ValLen = VLen;
    ++List->Count;
}

void* __ink_env_list_create(void)
{
    InkEnvList* List = (InkEnvList*)calloc(1U, sizeof(InkEnvList));
    if (List == NULL)
    {
        return NULL;
    }
#if defined(_WIN32)
    LPWCH Block = GetEnvironmentStringsW();
    if (Block != NULL)
    {
        const wchar_t* Cur = Block;
        while (*Cur != L'\0')
        {
            const size_t EntryLen = wcslen(Cur);
            // Skip Windows internal drive-CWD entries such as "=C:=C:\path".
            if (Cur[0] != L'=')
            {
                const wchar_t* Eq = wcschr(Cur, L'=');
                if (Eq != NULL && Eq > Cur)
                {
                    const int KWideLen = (int)(Eq - Cur);
                    const int VWideLen = (int)(EntryLen - (size_t)(Eq - Cur) - 1U);
                    size_t KUtf8Len = 0U;
                    size_t VUtf8Len = 0U;
                    const int32_t KProbe = palWideToUtf8Buf(Cur, KWideLen, NULL, 0U, &KUtf8Len);
                    const int32_t VProbe = palWideToUtf8Buf(Eq + 1, VWideLen, NULL, 0U, &VUtf8Len);
                    if (KProbe != INK_PAL_BUF_ERR && VProbe != INK_PAL_BUF_ERR)
                    {
                        uint8_t* KBuf = (uint8_t*)malloc(KUtf8Len + 1U);
                        uint8_t* VBuf = (uint8_t*)malloc(VUtf8Len + 1U);
                        if (KBuf != NULL && VBuf != NULL)
                        {
                            if (palWideToUtf8Buf(Cur, KWideLen, KBuf, KUtf8Len, &KUtf8Len) == INK_PAL_BUF_OK && palWideToUtf8Buf(Eq + 1, VWideLen, VBuf, VUtf8Len, &VUtf8Len) == INK_PAL_BUF_OK)
                            {
                                envListPush(List, KBuf, KUtf8Len, VBuf, VUtf8Len);
                            }
                        }
                        free(KBuf);
                        free(VBuf);
                    }
                }
            }
            Cur += EntryLen + 1U;
        }
        FreeEnvironmentStringsW(Block);
    }
#else
    palEnvLock();
#if defined(__APPLE__)
    char** Env = *_NSGetEnviron();
#else
    char** Env = environ;
#endif
    if (Env != NULL)
    {
        for (size_t I = 0U; Env[I] != NULL; ++I)
        {
            const char* Entry = Env[I];
            const char* Eq = strchr(Entry, '=');
            if (Eq != NULL && Eq > Entry)
            {
                envListPush(List, (const uint8_t*)Entry, (size_t)(Eq - Entry), (const uint8_t*)(Eq + 1), strlen(Eq + 1));
            }
        }
    }
    palEnvUnlock();
#endif
    return List;
}

size_t __ink_env_list_count(void* ListRaw)
{
    return ListRaw != NULL ? ((InkEnvList*)ListRaw)->Count : 0U;
}

bool __ink_env_list_get(void* ListRaw, size_t Idx, const uint8_t** OutKey, size_t* OutKeyLen, const uint8_t** OutVal, size_t* OutValLen)
{
    if (ListRaw == NULL)
    {
        return false;
    }
    const InkEnvList* List = (const InkEnvList*)ListRaw;
    if (Idx >= List->Count)
    {
        return false;
    }
    if (OutKey != NULL)
    {
        *OutKey = List->Items[Idx].Key;
    }
    if (OutKeyLen != NULL)
    {
        *OutKeyLen = List->Items[Idx].KeyLen;
    }
    if (OutVal != NULL)
    {
        *OutVal = List->Items[Idx].Val;
    }
    if (OutValLen != NULL)
    {
        *OutValLen = List->Items[Idx].ValLen;
    }
    return true;
}

void __ink_env_list_destroy(void* ListRaw)
{
    if (ListRaw == NULL)
    {
        return;
    }
    InkEnvList* List = (InkEnvList*)ListRaw;
    for (size_t I = 0U; I < List->Count; ++I)
    {
        free(List->Items[I].Key);
        free(List->Items[I].Val);
    }
    free(List->Items);
    free(List);
}

typedef struct InkParsedArgs
{
        uint8_t** Items;
        size_t* Lens;
        size_t Count;
} InkParsedArgs;

static InkOsOnce ArgsOnce = INK_OS_ONCE_INIT;
static InkParsedArgs CachedArgs = {NULL, NULL, 0U};

static void appendCachedArg(const uint8_t* Data, size_t Len)
{
    const size_t Next = CachedArgs.Count + 1U;
    if (Next > SIZE_MAX / sizeof(uint8_t*) || Next > SIZE_MAX / sizeof(size_t))
    {
        return;
    }
    uint8_t** NewItems = (uint8_t**)realloc(CachedArgs.Items, Next * sizeof(uint8_t*));
    if (NewItems == NULL)
    {
        return;
    }
    CachedArgs.Items = NewItems;
    size_t* NewLens = (size_t*)realloc(CachedArgs.Lens, Next * sizeof(size_t));
    if (NewLens == NULL)
    {
        return;
    }
    CachedArgs.Lens = NewLens;
    uint8_t* Copy = (uint8_t*)malloc(Len + 1U);
    if (Copy == NULL)
    {
        return;
    }
    if (Len > 0U)
    {
        memcpy(Copy, Data, Len);
    }
    Copy[Len] = 0U;
    CachedArgs.Items[CachedArgs.Count] = Copy;
    CachedArgs.Lens[CachedArgs.Count] = Len;
    ++CachedArgs.Count;
}

#if defined(_WIN32)
// Parse Win32 command line following MSVC CRT rules without requiring shell32.lib.
static void loadWinCommandLineArgs(void)
{
    const wchar_t* P = GetCommandLineW();
    if (P == NULL)
    {
        return;
    }
    bool FirstArg = true;
    while (*P != L'\0')
    {
        while (*P == L' ' || *P == L'\t')
        {
            ++P;
        }
        if (*P == L'\0')
        {
            break;
        }
        PalWideBuf WBuf = {NULL, 0U, 0U};
        bool Ok = true;
        bool InQuotes = false;
        while (*P != L'\0' && Ok)
        {
            if (FirstArg)
            {
                if (*P == L'"')
                {
                    InQuotes = !InQuotes;
                    ++P;
                    continue;
                }
                if (!InQuotes && (*P == L' ' || *P == L'\t'))
                {
                    break;
                }
                Ok = palWideBufPush(&WBuf, *P++);
            }
            else if (*P == L'\\')
            {
                size_t Slashes = 0U;
                while (*P == L'\\')
                {
                    ++Slashes;
                    ++P;
                }
                if (*P == L'"')
                {
                    const size_t Half = Slashes / 2U;
                    for (size_t K = 0U; K < Half && Ok; ++K)
                    {
                        Ok = palWideBufPush(&WBuf, L'\\');
                    }
                    if ((Slashes & 1U) != 0U)
                    {
                        Ok = Ok && palWideBufPush(&WBuf, L'"');
                    }
                    else
                    {
                        InQuotes = !InQuotes;
                    }
                    ++P;
                }
                else
                {
                    for (size_t K = 0U; K < Slashes && Ok; ++K)
                    {
                        Ok = palWideBufPush(&WBuf, L'\\');
                    }
                }
            }
            else if (*P == L'"')
            {
                if (InQuotes && P[1] == L'"')
                {
                    Ok = palWideBufPush(&WBuf, L'"');
                    P += 2;
                }
                else
                {
                    InQuotes = !InQuotes;
                    ++P;
                }
            }
            else if (!InQuotes && (*P == L' ' || *P == L'\t'))
            {
                break;
            }
            else
            {
                Ok = palWideBufPush(&WBuf, *P++);
            }
        }
        FirstArg = false;
        if (Ok)
        {
            size_t Utf8Len = 0U;
            const int32_t Probe = palWideToUtf8Buf(WBuf.Data != NULL ? WBuf.Data : L"", (int)WBuf.Len, NULL, 0U, &Utf8Len);
            if (Probe != INK_PAL_BUF_ERR)
            {
                uint8_t* UBuf = (uint8_t*)malloc(Utf8Len + 1U);
                if (UBuf != NULL)
                {
                    if (palWideToUtf8Buf(WBuf.Data != NULL ? WBuf.Data : L"", (int)WBuf.Len, UBuf, Utf8Len, &Utf8Len) == INK_PAL_BUF_OK)
                    {
                        appendCachedArg(UBuf, Utf8Len);
                    }
                    free(UBuf);
                }
            }
        }
        palWideBufFree(&WBuf);
        if (!Ok)
        {
            return;
        }
    }
}
#endif

static void loadArgsOnce(void)
{
#if defined(_WIN32)
    loadWinCommandLineArgs();
#elif defined(__APPLE__)
    const int Argc = *_NSGetArgc();
    char** Argv = *_NSGetArgv();
    for (int I = 0; I < Argc; ++I)
    {
        if (Argv[I] != NULL)
        {
            appendCachedArg((const uint8_t*)Argv[I], strlen(Argv[I]));
        }
    }
#else
    FILE* F = fopen("/proc/self/cmdline", "rb");
    if (F != NULL)
    {
        size_t Cap = 4096U;
        size_t Len = 0U;
        uint8_t* Raw = (uint8_t*)malloc(Cap);
        if (Raw != NULL)
        {
            for (;;)
            {
                if (Len == Cap)
                {
                    if (Cap > SIZE_MAX / 2U)
                    {
                        break;
                    }
                    Cap *= 2U;
                    uint8_t* Grown = (uint8_t*)realloc(Raw, Cap);
                    if (Grown == NULL)
                    {
                        break;
                    }
                    Raw = Grown;
                }
                const size_t N = fread(Raw + Len, 1U, Cap - Len, F);
                Len += N;
                if (N == 0U)
                {
                    break;
                }
            }
            size_t Start = 0U;
            for (size_t I = 0U; I < Len; ++I)
            {
                if (Raw[I] == 0U)
                {
                    appendCachedArg(Raw + Start, I - Start);
                    Start = I + 1U;
                }
            }
            free(Raw);
        }
        fclose(F);
    }
#endif
}

size_t __ink_env_args_count(void)
{
    osCallOnce(&ArgsOnce, loadArgsOnce);
    return CachedArgs.Count;
}

int32_t __ink_env_args_get(size_t Idx, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    osCallOnce(&ArgsOnce, loadArgsOnce);
    if (Idx >= CachedArgs.Count)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return INK_PAL_BUF_ERR;
    }
    return palCopyBytesToOut(CachedArgs.Items[Idx], CachedArgs.Lens[Idx], OutBuf, OutCap, OutLen);
}

int32_t __ink_env_current_dir(uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
#if defined(_WIN32)
    DWORD Cap = 260U;
    wchar_t* WBuf = NULL;
    DWORD Actual = 0U;
    for (;;)
    {
        WBuf = (wchar_t*)malloc((size_t)Cap * sizeof(wchar_t));
        if (WBuf == NULL)
        {
            palSetErr(OutErr, INK_OS_ENOMEM);
            return INK_PAL_BUF_ERR;
        }
        Actual = GetCurrentDirectoryW(Cap, WBuf);
        if (Actual == 0U)
        {
            const DWORD Err = GetLastError();
            free(WBuf);
            palSetErr(OutErr, (int32_t)Err);
            return INK_PAL_BUF_ERR;
        }
        if (Actual < Cap)
        {
            break;
        }
        free(WBuf);
        Cap = Actual + 1U;
    }
    const int32_t Status = palWideToUtf8Buf(WBuf, (int)Actual, OutBuf, OutCap, OutLen);
    free(WBuf);
    return Status;
#else
    size_t Cap = 512U;
    for (;;)
    {
        char* Buf = (char*)malloc(Cap);
        if (Buf == NULL)
        {
            palSetErr(OutErr, ENOMEM);
            return INK_PAL_BUF_ERR;
        }
        if (getcwd(Buf, Cap) != NULL)
        {
            const int32_t Status = palCopyBytesToOut((const uint8_t*)Buf, strlen(Buf), OutBuf, OutCap, OutLen);
            free(Buf);
            return Status;
        }
        const int SavedErr = errno;
        free(Buf);
        if (SavedErr != ERANGE || Cap >= (size_t)64U * 1024U * 1024U)
        {
            palSetErr(OutErr, SavedErr);
            return INK_PAL_BUF_ERR;
        }
        Cap *= 2U;
    }
#endif
}

int32_t __ink_env_set_current_dir(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (PathPtr == NULL || PathLen == 0U)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    const BOOL Ok = SetCurrentDirectoryW(Wide);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(Wide);
    if (!Ok)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        palSetErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = chdir(Path);
    const int SavedErr = Res != 0 ? errno : 0;
    free(Path);
    if (Res != 0)
    {
        palSetErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_env_current_exe(uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
#if defined(_WIN32)
    DWORD Cap = 512U;
    wchar_t* WBuf = NULL;
    DWORD Written = 0U;
    for (;;)
    {
        WBuf = (wchar_t*)malloc((size_t)Cap * sizeof(wchar_t));
        if (WBuf == NULL)
        {
            palSetErr(OutErr, INK_OS_ENOMEM);
            return INK_PAL_BUF_ERR;
        }
        Written = GetModuleFileNameW(NULL, WBuf, Cap);
        if (Written == 0U)
        {
            palSetErr(OutErr, (int32_t)GetLastError());
            free(WBuf);
            return INK_PAL_BUF_ERR;
        }
        if (Written < Cap)
        {
            break;
        }
        free(WBuf);
        if (Cap >= 0x40000000U)
        {
            palSetErr(OutErr, (int32_t)ERROR_FILENAME_EXCED_RANGE);
            return INK_PAL_BUF_ERR;
        }
        Cap *= 2U;
    }
    const int32_t Status = palWideToUtf8Buf(WBuf, (int)Written, OutBuf, OutCap, OutLen);
    free(WBuf);
    return Status;
#elif defined(__APPLE__)
    uint32_t Size = 0U;
    _NSGetExecutablePath(NULL, &Size);
    char* Buf = (char*)malloc((size_t)Size + 1U);
    if (Buf == NULL)
    {
        palSetErr(OutErr, ENOMEM);
        return INK_PAL_BUF_ERR;
    }
    if (_NSGetExecutablePath(Buf, &Size) != 0)
    {
        free(Buf);
        palSetErr(OutErr, EINVAL);
        return INK_PAL_BUF_ERR;
    }
    const int32_t Status = palCopyBytesToOut((const uint8_t*)Buf, strlen(Buf), OutBuf, OutCap, OutLen);
    free(Buf);
    return Status;
#else
    size_t Cap = 512U;
    for (;;)
    {
        char* Buf = (char*)malloc(Cap);
        if (Buf == NULL)
        {
            palSetErr(OutErr, ENOMEM);
            return INK_PAL_BUF_ERR;
        }
        const ssize_t N = readlink("/proc/self/exe", Buf, Cap);
        if (N < 0)
        {
            const int SavedErr = errno;
            free(Buf);
            palSetErr(OutErr, SavedErr);
            return INK_PAL_BUF_ERR;
        }
        if ((size_t)N < Cap)
        {
            const int32_t Status = palCopyBytesToOut((const uint8_t*)Buf, (size_t)N, OutBuf, OutCap, OutLen);
            free(Buf);
            return Status;
        }
        free(Buf);
        if (Cap >= (size_t)64U * 1024U * 1024U)
        {
            palSetErr(OutErr, ENAMETOOLONG);
            return INK_PAL_BUF_ERR;
        }
        Cap *= 2U;
    }
#endif
}

int32_t __ink_env_temp_dir(uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
#if defined(_WIN32)
    DWORD Cap = MAX_PATH + 2U;
    wchar_t* WBuf = NULL;
    DWORD Written = 0U;
    for (;;)
    {
        WBuf = (wchar_t*)malloc((size_t)Cap * sizeof(wchar_t));
        if (WBuf == NULL)
        {
            palSetErr(OutErr, INK_OS_ENOMEM);
            return INK_PAL_BUF_ERR;
        }
        Written = GetTempPathW(Cap, WBuf);
        if (Written == 0U)
        {
            const DWORD Err = GetLastError();
            free(WBuf);
            palSetErr(OutErr, (int32_t)Err);
            return INK_PAL_BUF_ERR;
        }
        if (Written < Cap)
        {
            break;
        }
        free(WBuf);
        Cap = Written + 1U;
    }
    const int32_t Status = palWideToUtf8Buf(WBuf, (int)Written, OutBuf, OutCap, OutLen);
    free(WBuf);
    return Status;
#else
    palEnvLock();
    const char* Tmp = getenv("TMPDIR");
    if (Tmp == NULL || Tmp[0] == '\0')
    {
        Tmp = "/tmp";
    }
    const int32_t Status = palCopyBytesToOut((const uint8_t*)Tmp, strlen(Tmp), OutBuf, OutCap, OutLen);
    palEnvUnlock();
    return Status;
#endif
}

int32_t __ink_env_home_dir(uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
#if defined(_WIN32)
    const int32_t R = __ink_env_get((const uint8_t*)"USERPROFILE", 11U, OutBuf, OutCap, OutLen);
    if (R != INK_PAL_BUF_ERR)
    {
        return R;
    }
    return __ink_env_get((const uint8_t*)"HOME", 4U, OutBuf, OutCap, OutLen);
#else
    return __ink_env_get((const uint8_t*)"HOME", 4U, OutBuf, OutCap, OutLen);
#endif
}

uint32_t __ink_os_platform_id(void)
{
#if defined(_WIN32)
    return INK_PLATFORM_WINDOWS;
#elif defined(__linux__)
    return INK_PLATFORM_LINUX;
#elif defined(__APPLE__)
    return INK_PLATFORM_MACOS;
#else
    return INK_PLATFORM_UNKNOWN;
#endif
}

uint32_t __ink_os_arch_id(void)
{
#if defined(_M_X64) || defined(__x86_64__)
    return INK_ARCH_X86_64;
#elif defined(_M_ARM64) || defined(__aarch64__)
    return INK_ARCH_AARCH64;
#elif defined(_M_IX86) || defined(__i386__)
    return INK_ARCH_X86;
#elif defined(_M_ARM) || defined(__arm__)
    return INK_ARCH_ARM;
#else
    return INK_ARCH_UNKNOWN;
#endif
}

size_t __ink_os_cpu_count(void)
{
#if defined(_WIN32)
    SYSTEM_INFO Info;
    GetSystemInfo(&Info);
    return Info.dwNumberOfProcessors > 0U ? (size_t)Info.dwNumberOfProcessors : 1U;
#else
    const long N = sysconf(_SC_NPROCESSORS_ONLN);
    return N > 0 ? (size_t)N : 1U;
#endif
}
