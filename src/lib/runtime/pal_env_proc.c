#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_utf.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#include <mach-o/dyld.h>
#else
extern char** environ;
#endif
#endif

static void setProcErr(int32_t* OutErr, int32_t Code)
{
    if (OutErr != NULL)
    {
        *OutErr = Code;
    }
}

int32_t __ink_env_get(const uint8_t* NamePtr, size_t NameLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
    if (NamePtr == NULL || NameLen == 0U)
    {
        return 0;
    }
#if defined(_WIN32)
    wchar_t* WideName = palUtf8ToWideAlloc(NamePtr, NameLen);
    if (WideName == NULL)
    {
        return 0;
    }
    const DWORD Needed = GetEnvironmentVariableW(WideName, NULL, 0);
    if (Needed == 0U)
    {
        const DWORD Err = GetLastError();
        free(WideName);
        if (Err == ERROR_ENVVAR_NOT_FOUND)
        {
            return 0;
        }
        return 1; // Present with empty string.
    }
    wchar_t* ValW = (wchar_t*)malloc((size_t)Needed * sizeof(wchar_t));
    if (ValW == NULL)
    {
        free(WideName);
        return 0;
    }
    const DWORD Actual = GetEnvironmentVariableW(WideName, ValW, Needed);
    free(WideName);
    const int32_t Status = palWideToUtf8Buf(ValW, (int)Actual, OutBuf, OutCap, OutLen);
    free(ValW);
    return Status;
#else
    char* Name = palUtf8ToCStrAlloc(NamePtr, NameLen);
    if (Name == NULL)
    {
        return 0;
    }
    const char* Val = getenv(Name);
    free(Name);
    if (Val == NULL)
    {
        return 0;
    }
    return palCopyBytesToOut((const uint8_t*)Val, strlen(Val), OutBuf, OutCap, OutLen);
#endif
}

int32_t __ink_env_set(const uint8_t* NamePtr, size_t NameLen, const uint8_t* ValPtr, size_t ValLen, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* NameW = palUtf8ToWideAlloc(NamePtr, NameLen);
    wchar_t* ValW = palUtf8ToWideAlloc(ValPtr, ValLen);
    if (NameW == NULL || ValW == NULL)
    {
        free(NameW);
        free(ValW);
        setProcErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    const BOOL Ok = SetEnvironmentVariableW(NameW, ValW);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(NameW);
    free(ValW);
    if (!Ok)
    {
        setProcErr(OutErr, (int32_t)Err);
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
        setProcErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = setenv(Name, Val, 1);
    const int SavedErr = Res != 0 ? errno : 0;
    free(Name);
    free(Val);
    if (Res != 0)
    {
        setProcErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_env_remove(const uint8_t* NamePtr, size_t NameLen, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* NameW = palUtf8ToWideAlloc(NamePtr, NameLen);
    if (NameW == NULL)
    {
        setProcErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    const BOOL Ok = SetEnvironmentVariableW(NameW, NULL);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(NameW);
    if (!Ok && Err != ERROR_ENVVAR_NOT_FOUND)
    {
        setProcErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* Name = palUtf8ToCStrAlloc(NamePtr, NameLen);
    if (Name == NULL)
    {
        setProcErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = unsetenv(Name);
    const int SavedErr = Res != 0 ? errno : 0;
    free(Name);
    if (Res != 0)
    {
        setProcErr(OutErr, SavedErr);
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
            const wchar_t* Eq = wcschr(Cur + 1U, L'=');
            if (Eq != NULL)
            {
                const int KWideLen = (int)(Eq - Cur);
                const int VWideLen = (int)(EntryLen - (size_t)(Eq - Cur) - 1U);
                size_t KUtf8Len = 0U;
                size_t VUtf8Len = 0U;
                (void)palWideToUtf8Buf(Cur, KWideLen, NULL, 0U, &KUtf8Len);
                (void)palWideToUtf8Buf(Eq + 1, VWideLen, NULL, 0U, &VUtf8Len);
                uint8_t* KBuf = (uint8_t*)malloc(KUtf8Len + 1U);
                uint8_t* VBuf = (uint8_t*)malloc(VUtf8Len + 1U);
                if (KBuf != NULL && VBuf != NULL)
                {
                    if (palWideToUtf8Buf(Cur, KWideLen, KBuf, KUtf8Len, &KUtf8Len) == 1 && palWideToUtf8Buf(Eq + 1, VWideLen, VBuf, VUtf8Len, &VUtf8Len) == 1)
                    {
                        envListPush(List, KBuf, KUtf8Len, VBuf, VUtf8Len);
                    }
                }
                free(KBuf);
                free(VBuf);
            }
            Cur += EntryLen + 1U;
        }
        FreeEnvironmentStringsW(Block);
    }
#else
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
            if (Eq != NULL)
            {
                envListPush(List, (const uint8_t*)Entry, (size_t)(Eq - Entry), (const uint8_t*)(Eq + 1), strlen(Eq + 1));
            }
        }
    }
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

static InkOsLock ArgsLock = INK_OS_LOCK_INIT;
static bool ArgsLoaded = false;
static InkParsedArgs CachedArgs = {NULL, NULL, 0U};

static void appendCachedArg(const uint8_t* Data, size_t Len)
{
    const size_t Next = CachedArgs.Count + 1U;
    uint8_t** NewItems = (uint8_t**)realloc(CachedArgs.Items, Next * sizeof(uint8_t*));
    size_t* NewLens = (size_t*)realloc(CachedArgs.Lens, Next * sizeof(size_t));
    if (NewItems == NULL || NewLens == NULL)
    {
        return;
    }
    CachedArgs.Items = NewItems;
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
        size_t Cap = 64U;
        size_t WLen = 0U;
        wchar_t* WBuf = (wchar_t*)malloc(Cap * sizeof(wchar_t));
        if (WBuf == NULL)
        {
            return;
        }
        bool InQuotes = false;
        while (*P != L'\0')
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
                if (WLen + 1U >= Cap)
                {
                    Cap *= 2U;
                    wchar_t* Grown = (wchar_t*)realloc(WBuf, Cap * sizeof(wchar_t));
                    if (Grown == NULL)
                    {
                        free(WBuf);
                        return;
                    }
                    WBuf = Grown;
                }
                WBuf[WLen++] = *P++;
            }
            else
            {
                if (*P == L'\\')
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
                        for (size_t K = 0U; K < Half; ++K)
                        {
                            if (WLen + 1U >= Cap)
                            {
                                Cap *= 2U;
                                WBuf = (wchar_t*)realloc(WBuf, Cap * sizeof(wchar_t));
                            }
                            WBuf[WLen++] = L'\\';
                        }
                        if ((Slashes & 1U) != 0U)
                        {
                            if (WLen + 1U >= Cap)
                            {
                                Cap *= 2U;
                                WBuf = (wchar_t*)realloc(WBuf, Cap * sizeof(wchar_t));
                            }
                            WBuf[WLen++] = L'"';
                        }
                        else
                        {
                            InQuotes = !InQuotes;
                        }
                        ++P;
                    }
                    else
                    {
                        for (size_t K = 0U; K < Slashes; ++K)
                        {
                            if (WLen + 1U >= Cap)
                            {
                                Cap *= 2U;
                                WBuf = (wchar_t*)realloc(WBuf, Cap * sizeof(wchar_t));
                            }
                            WBuf[WLen++] = L'\\';
                        }
                    }
                }
                else if (*P == L'"')
                {
                    if (InQuotes && P[1] == L'"')
                    {
                        if (WLen + 1U >= Cap)
                        {
                            Cap *= 2U;
                            WBuf = (wchar_t*)realloc(WBuf, Cap * sizeof(wchar_t));
                        }
                        WBuf[WLen++] = L'"';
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
                    if (WLen + 1U >= Cap)
                    {
                        Cap *= 2U;
                        WBuf = (wchar_t*)realloc(WBuf, Cap * sizeof(wchar_t));
                    }
                    WBuf[WLen++] = *P++;
                }
            }
        }
        FirstArg = false;
        size_t Utf8Len = 0U;
        (void)palWideToUtf8Buf(WBuf, (int)WLen, NULL, 0U, &Utf8Len);
        uint8_t* UBuf = (uint8_t*)malloc(Utf8Len + 1U);
        if (UBuf != NULL)
        {
            if (palWideToUtf8Buf(WBuf, (int)WLen, UBuf, Utf8Len, &Utf8Len) == 1)
            {
                appendCachedArg(UBuf, Utf8Len);
            }
            free(UBuf);
        }
        free(WBuf);
    }
}
#endif

static void ensureArgsLoaded(void)
{
    osLockAcquire(&ArgsLock);
    if (!ArgsLoaded)
    {
        ArgsLoaded = true;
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
    osLockRelease(&ArgsLock);
}

size_t __ink_env_args_count(void)
{
    ensureArgsLoaded();
    return CachedArgs.Count;
}

int32_t __ink_env_args_get(size_t Idx, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    ensureArgsLoaded();
    if (Idx >= CachedArgs.Count)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return 0;
    }
    return palCopyBytesToOut(CachedArgs.Items[Idx], CachedArgs.Lens[Idx], OutBuf, OutCap, OutLen);
}

int32_t __ink_env_current_dir(uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
#if defined(_WIN32)
    const DWORD Needed = GetCurrentDirectoryW(0, NULL);
    if (Needed == 0U)
    {
        setProcErr(OutErr, (int32_t)GetLastError());
        return 0;
    }
    wchar_t* WBuf = (wchar_t*)malloc((size_t)Needed * sizeof(wchar_t));
    if (WBuf == NULL)
    {
        setProcErr(OutErr, (int32_t)ERROR_OUTOFMEMORY);
        return 0;
    }
    const DWORD Actual = GetCurrentDirectoryW(Needed, WBuf);
    const DWORD Err = Actual == 0U ? GetLastError() : 0U;
    if (Actual == 0U)
    {
        free(WBuf);
        setProcErr(OutErr, (int32_t)Err);
        return 0;
    }
    const int32_t Status = palWideToUtf8Buf(WBuf, (int)Actual, OutBuf, OutCap, OutLen);
    free(WBuf);
    return Status;
#else
    char Buf[4096];
    if (getcwd(Buf, sizeof(Buf)) == NULL)
    {
        setProcErr(OutErr, errno);
        return 0;
    }
    return palCopyBytesToOut((const uint8_t*)Buf, strlen(Buf), OutBuf, OutCap, OutLen);
#endif
}

int32_t __ink_env_set_current_dir(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        setProcErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return -1;
    }
    const BOOL Ok = SetCurrentDirectoryW(Wide);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(Wide);
    if (!Ok)
    {
        setProcErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        setProcErr(OutErr, EINVAL);
        return -1;
    }
    const int Res = chdir(Path);
    const int SavedErr = Res != 0 ? errno : 0;
    free(Path);
    if (Res != 0)
    {
        setProcErr(OutErr, SavedErr);
        return -1;
    }
    return 0;
#endif
}

int32_t __ink_env_current_exe(uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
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
            setProcErr(OutErr, (int32_t)ERROR_OUTOFMEMORY);
            return 0;
        }
        Written = GetModuleFileNameW(NULL, WBuf, Cap);
        if (Written == 0U)
        {
            setProcErr(OutErr, (int32_t)GetLastError());
            free(WBuf);
            return 0;
        }
        if (Written < Cap)
        {
            break;
        }
        free(WBuf);
        Cap *= 2U;
    }
    const int32_t Status = palWideToUtf8Buf(WBuf, (int)Written, OutBuf, OutCap, OutLen);
    free(WBuf);
    return Status;
#elif defined(__APPLE__)
    uint32_t Size = 0U;
    _NSGetExecutablePath(NULL, &Size);
    char* Buf = (char*)malloc(Size + 1U);
    if (Buf == NULL)
    {
        setProcErr(OutErr, ENOMEM);
        return 0;
    }
    if (_NSGetExecutablePath(Buf, &Size) != 0)
    {
        free(Buf);
        setProcErr(OutErr, EINVAL);
        return 0;
    }
    const int32_t Status = palCopyBytesToOut((const uint8_t*)Buf, strlen(Buf), OutBuf, OutCap, OutLen);
    free(Buf);
    return Status;
#else
    char Buf[4096];
    const ssize_t N = readlink("/proc/self/exe", Buf, sizeof(Buf));
    if (N < 0)
    {
        setProcErr(OutErr, errno);
        return 0;
    }
    return palCopyBytesToOut((const uint8_t*)Buf, (size_t)N, OutBuf, OutCap, OutLen);
#endif
}

int32_t __ink_env_temp_dir(uint8_t* OutBuf, size_t OutCap, size_t* OutLen, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
#if defined(_WIN32)
    wchar_t WBuf[MAX_PATH + 2];
    const DWORD N = GetTempPathW(MAX_PATH + 1, WBuf);
    if (N == 0U)
    {
        setProcErr(OutErr, (int32_t)GetLastError());
        return 0;
    }
    return palWideToUtf8Buf(WBuf, (int)N, OutBuf, OutCap, OutLen);
#else
    const char* Tmp = getenv("TMPDIR");
    if (Tmp == NULL || Tmp[0] == '\0')
    {
        Tmp = "/tmp";
    }
    return palCopyBytesToOut((const uint8_t*)Tmp, strlen(Tmp), OutBuf, OutCap, OutLen);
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
    if (R != 0)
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
    return 1U;
#elif defined(__linux__)
    return 2U;
#elif defined(__APPLE__)
    return 3U;
#else
    return 0U;
#endif
}

uint32_t __ink_os_arch_id(void)
{
#if defined(_M_X64) || defined(__x86_64__)
    return 1U;
#elif defined(_M_ARM64) || defined(__aarch64__)
    return 2U;
#elif defined(_M_IX86) || defined(__i386__)
    return 3U;
#elif defined(_M_ARM) || defined(__arm__)
    return 4U;
#else
    return 0U;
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

uint32_t __ink_proc_pid(void)
{
#if defined(_WIN32)
    return (uint32_t)GetCurrentProcessId();
#else
    return (uint32_t)getpid();
#endif
}

void __ink_proc_exit(int32_t Code)
{
    __ink_exit_service_drain();
    exit(Code);
}

void __ink_proc_abort(void)
{
    abort();
}

typedef struct InkChildProcess
{
#if defined(_WIN32)
        HANDLE ProcessHandle;
        DWORD Pid;
#else
        pid_t Pid;
#endif
        bool Exited;
        int32_t ExitCode;
} InkChildProcess;

#if defined(_WIN32)
static void appendQuotedWinArg(wchar_t** Buf, size_t* Len, size_t* Cap, const wchar_t* Arg)
{
    const size_t ArgLen = wcslen(Arg);
    bool NeedQuotes = (ArgLen == 0U);
    for (size_t I = 0U; I < ArgLen && !NeedQuotes; ++I)
    {
        if (Arg[I] == L' ' || Arg[I] == L'\t' || Arg[I] == L'"')
        {
            NeedQuotes = true;
        }
    }
    const size_t Worst = *Len + ArgLen * 2U + 6U;
    if (Worst > *Cap)
    {
        size_t NewCap = *Cap == 0U ? 128U : *Cap;
        while (NewCap < Worst)
        {
            NewCap *= 2U;
        }
        *Buf = (wchar_t*)realloc(*Buf, NewCap * sizeof(wchar_t));
        *Cap = NewCap;
    }
    if (*Len > 0U)
    {
        (*Buf)[(*Len)++] = L' ';
    }
    if (!NeedQuotes)
    {
        memcpy(*Buf + *Len, Arg, ArgLen * sizeof(wchar_t));
        *Len += ArgLen;
        (*Buf)[*Len] = L'\0';
        return;
    }
    (*Buf)[(*Len)++] = L'"';
    size_t Slashes = 0U;
    for (size_t I = 0U; I < ArgLen; ++I)
    {
        if (Arg[I] == L'\\')
        {
            ++Slashes;
        }
        else if (Arg[I] == L'"')
        {
            for (size_t K = 0U; K < Slashes * 2U + 1U; ++K)
            {
                (*Buf)[(*Len)++] = L'\\';
            }
            (*Buf)[(*Len)++] = L'"';
            Slashes = 0U;
        }
        else
        {
            for (size_t K = 0U; K < Slashes; ++K)
            {
                (*Buf)[(*Len)++] = L'\\';
            }
            (*Buf)[(*Len)++] = Arg[I];
            Slashes = 0U;
        }
    }
    for (size_t K = 0U; K < Slashes * 2U; ++K)
    {
        (*Buf)[(*Len)++] = L'\\';
    }
    (*Buf)[(*Len)++] = L'"';
    (*Buf)[*Len] = L'\0';
}
#endif

void* __ink_proc_spawn(const uint8_t* ProgPtr, size_t ProgLen, const uint8_t* const* ArgPtrs, const size_t* ArgLens, size_t ArgCount, const uint8_t* CwdPtr, size_t CwdLen, const uint8_t* const* EnvKeyPtrs, const size_t* EnvKeyLens, const uint8_t* const* EnvValPtrs, const size_t* EnvValLens, size_t EnvCount, uint8_t ClearEnv, uint32_t StdinMode, uint32_t StdoutMode, uint32_t StderrMode, int64_t* OutStdin, int64_t* OutStdout, int64_t* OutStderr, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
    if (OutStdin != NULL)
    {
        *OutStdin = -1;
    }
    if (OutStdout != NULL)
    {
        *OutStdout = -1;
    }
    if (OutStderr != NULL)
    {
        *OutStderr = -1;
    }
    if (ProgPtr == NULL || ProgLen == 0U)
    {
#if defined(_WIN32)
        setProcErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
#else
        setProcErr(OutErr, EINVAL);
#endif
        return NULL;
    }
#if defined(_WIN32)
    wchar_t* ProgW = palUtf8ToWideAlloc(ProgPtr, ProgLen);
    if (ProgW == NULL)
    {
        setProcErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
        return NULL;
    }
    wchar_t* CmdLine = NULL;
    size_t CmdLen = 0U;
    size_t CmdCap = 0U;
    appendQuotedWinArg(&CmdLine, &CmdLen, &CmdCap, ProgW);
    for (size_t I = 0U; I < ArgCount; ++I)
    {
        wchar_t* ArgW = palUtf8ToWideAlloc(ArgPtrs[I], ArgLens[I]);
        if (ArgW == NULL)
        {
            free(ProgW);
            free(CmdLine);
            setProcErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
            return NULL;
        }
        appendQuotedWinArg(&CmdLine, &CmdLen, &CmdCap, ArgW);
        free(ArgW);
    }
    free(ProgW);

    wchar_t* CwdW = NULL;
    if (CwdPtr != NULL && CwdLen > 0U)
    {
        CwdW = palUtf8ToWideAlloc(CwdPtr, CwdLen);
    }

    // Build optional Unicode environment block.
    wchar_t* EnvBlock = NULL;
    if (ClearEnv != 0U || EnvCount > 0U)
    {
        size_t Cap = 1024U;
        size_t Len = 0U;
        EnvBlock = (wchar_t*)malloc(Cap * sizeof(wchar_t));
        if (EnvBlock != NULL)
        {
            if (ClearEnv == 0U)
            {
                LPWCH CurBlock = GetEnvironmentStringsW();
                if (CurBlock != NULL)
                {
                    const wchar_t* P = CurBlock;
                    while (*P != L'\0')
                    {
                        const size_t ELen = wcslen(P);
                        if (Len + ELen + 2U >= Cap)
                        {
                            while (Len + ELen + 2U >= Cap)
                            {
                                Cap *= 2U;
                            }
                            EnvBlock = (wchar_t*)realloc(EnvBlock, Cap * sizeof(wchar_t));
                        }
                        memcpy(EnvBlock + Len, P, (ELen + 1U) * sizeof(wchar_t));
                        Len += ELen + 1U;
                        P += ELen + 1U;
                    }
                    FreeEnvironmentStringsW(CurBlock);
                }
            }
            for (size_t I = 0U; I < EnvCount; ++I)
            {
                wchar_t* KW = palUtf8ToWideAlloc(EnvKeyPtrs[I], EnvKeyLens[I]);
                wchar_t* VW = palUtf8ToWideAlloc(EnvValPtrs[I], EnvValLens[I]);
                if (KW != NULL && VW != NULL)
                {
                    const size_t KL = wcslen(KW);
                    const size_t VL = wcslen(VW);
                    if (Len + KL + VL + 3U >= Cap)
                    {
                        while (Len + KL + VL + 3U >= Cap)
                        {
                            Cap *= 2U;
                        }
                        EnvBlock = (wchar_t*)realloc(EnvBlock, Cap * sizeof(wchar_t));
                    }
                    memcpy(EnvBlock + Len, KW, KL * sizeof(wchar_t));
                    Len += KL;
                    EnvBlock[Len++] = L'=';
                    memcpy(EnvBlock + Len, VW, VL * sizeof(wchar_t));
                    Len += VL;
                    EnvBlock[Len++] = L'\0';
                }
                free(KW);
                free(VW);
            }
            EnvBlock[Len] = L'\0';
        }
    }

    SECURITY_ATTRIBUTES Sa;
    memset(&Sa, 0, sizeof(Sa));
    Sa.nLength = sizeof(Sa);
    Sa.bInheritHandle = TRUE;

    HANDLE ChildIn = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE ChildOut = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE ChildErr = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE CloseInParent[6] = {NULL, NULL, NULL, NULL, NULL, NULL};
    size_t CloseCount = 0U;
    HANDLE ParentInWrite = INVALID_HANDLE_VALUE;
    HANDLE ParentOutRead = INVALID_HANDLE_VALUE;
    HANDLE ParentErrRead = INVALID_HANDLE_VALUE;

    const bool CustomStdio = (StdinMode != 0U || StdoutMode != 0U || StderrMode != 0U);
    if (StdinMode == 1U)
    {
        ChildIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &Sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        CloseInParent[CloseCount++] = ChildIn;
    }
    else if (StdinMode == 2U)
    {
        HANDLE Rd = NULL;
        HANDLE Wr = NULL;
        if (CreatePipe(&Rd, &Wr, &Sa, 0))
        {
            SetHandleInformation(Wr, HANDLE_FLAG_INHERIT, 0);
            ChildIn = Rd;
            ParentInWrite = Wr;
            CloseInParent[CloseCount++] = Rd;
        }
    }
    if (StdoutMode == 1U)
    {
        ChildOut = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &Sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        CloseInParent[CloseCount++] = ChildOut;
    }
    else if (StdoutMode == 2U)
    {
        HANDLE Rd = NULL;
        HANDLE Wr = NULL;
        if (CreatePipe(&Rd, &Wr, &Sa, 0))
        {
            SetHandleInformation(Rd, HANDLE_FLAG_INHERIT, 0);
            ChildOut = Wr;
            ParentOutRead = Rd;
            CloseInParent[CloseCount++] = Wr;
        }
    }
    if (StderrMode == 1U)
    {
        ChildErr = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &Sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        CloseInParent[CloseCount++] = ChildErr;
    }
    else if (StderrMode == 2U)
    {
        HANDLE Rd = NULL;
        HANDLE Wr = NULL;
        if (CreatePipe(&Rd, &Wr, &Sa, 0))
        {
            SetHandleInformation(Rd, HANDLE_FLAG_INHERIT, 0);
            ChildErr = Wr;
            ParentErrRead = Rd;
            CloseInParent[CloseCount++] = Wr;
        }
    }

    STARTUPINFOW Si;
    memset(&Si, 0, sizeof(Si));
    Si.cb = sizeof(Si);
    if (CustomStdio)
    {
        Si.dwFlags = STARTF_USESTDHANDLES;
        Si.hStdInput = ChildIn;
        Si.hStdOutput = ChildOut;
        Si.hStdError = ChildErr;
    }
    PROCESS_INFORMATION Pi;
    memset(&Pi, 0, sizeof(Pi));
    DWORD Flags = CREATE_UNICODE_ENVIRONMENT;
    if (CustomStdio)
    {
        Flags |= CREATE_NO_WINDOW;
    }
    const BOOL Ok = CreateProcessW(NULL, CmdLine, NULL, NULL, CustomStdio ? TRUE : FALSE, Flags, EnvBlock, CwdW, &Si, &Pi);
    const DWORD Err = Ok ? 0U : GetLastError();
    free(CmdLine);
    free(CwdW);
    free(EnvBlock);
    for (size_t I = 0U; I < CloseCount; ++I)
    {
        if (CloseInParent[I] != NULL && CloseInParent[I] != INVALID_HANDLE_VALUE)
        {
            CloseHandle(CloseInParent[I]);
        }
    }
    if (!Ok)
    {
        if (ParentInWrite != INVALID_HANDLE_VALUE)
        {
            CloseHandle(ParentInWrite);
        }
        if (ParentOutRead != INVALID_HANDLE_VALUE)
        {
            CloseHandle(ParentOutRead);
        }
        if (ParentErrRead != INVALID_HANDLE_VALUE)
        {
            CloseHandle(ParentErrRead);
        }
        setProcErr(OutErr, (int32_t)Err);
        return NULL;
    }
    CloseHandle(Pi.hThread);
    if (OutStdin != NULL && ParentInWrite != INVALID_HANDLE_VALUE)
    {
        *OutStdin = (int64_t)(intptr_t)ParentInWrite;
    }
    if (OutStdout != NULL && ParentOutRead != INVALID_HANDLE_VALUE)
    {
        *OutStdout = (int64_t)(intptr_t)ParentOutRead;
    }
    if (OutStderr != NULL && ParentErrRead != INVALID_HANDLE_VALUE)
    {
        *OutStderr = (int64_t)(intptr_t)ParentErrRead;
    }
    InkChildProcess* Child = (InkChildProcess*)calloc(1U, sizeof(InkChildProcess));
    if (Child == NULL)
    {
        CloseHandle(Pi.hProcess);
        setProcErr(OutErr, (int32_t)ERROR_OUTOFMEMORY);
        return NULL;
    }
    Child->ProcessHandle = Pi.hProcess;
    Child->Pid = Pi.dwProcessId;
    return Child;
#else
    char* Prog = palUtf8ToCStrAlloc(ProgPtr, ProgLen);
    if (Prog == NULL)
    {
        setProcErr(OutErr, EINVAL);
        return NULL;
    }
    char** Argv = (char**)calloc(ArgCount + 2U, sizeof(char*));
    Argv[0] = Prog;
    for (size_t I = 0U; I < ArgCount; ++I)
    {
        Argv[I + 1U] = palUtf8ToCStrAlloc(ArgPtrs[I], ArgLens[I]);
    }
    char* Cwd = (CwdPtr != NULL && CwdLen > 0U) ? palUtf8ToCStrAlloc(CwdPtr, CwdLen) : NULL;

    int InPipe[2] = {-1, -1};
    int OutPipe[2] = {-1, -1};
    int ErrPipe[2] = {-1, -1};
    if (StdinMode == 2U && pipe(InPipe) != 0)
    {
        setProcErr(OutErr, errno);
        goto posix_cleanup_fail;
    }
    if (StdoutMode == 2U && pipe(OutPipe) != 0)
    {
        setProcErr(OutErr, errno);
        goto posix_cleanup_fail;
    }
    if (StderrMode == 2U && pipe(ErrPipe) != 0)
    {
        setProcErr(OutErr, errno);
        goto posix_cleanup_fail;
    }

    const pid_t Pid = fork();
    if (Pid < 0)
    {
        setProcErr(OutErr, errno);
        goto posix_cleanup_fail;
    }
    if (Pid == 0)
    {
        if (StdinMode == 1U)
        {
            const int NullFd = open("/dev/null", O_RDONLY);
            if (NullFd >= 0)
            {
                dup2(NullFd, STDIN_FILENO);
                close(NullFd);
            }
        }
        else if (StdinMode == 2U)
        {
            close(InPipe[1]);
            dup2(InPipe[0], STDIN_FILENO);
            close(InPipe[0]);
        }
        if (StdoutMode == 1U)
        {
            const int NullFd = open("/dev/null", O_WRONLY);
            if (NullFd >= 0)
            {
                dup2(NullFd, STDOUT_FILENO);
                close(NullFd);
            }
        }
        else if (StdoutMode == 2U)
        {
            close(OutPipe[0]);
            dup2(OutPipe[1], STDOUT_FILENO);
            close(OutPipe[1]);
        }
        if (StderrMode == 1U)
        {
            const int NullFd = open("/dev/null", O_WRONLY);
            if (NullFd >= 0)
            {
                dup2(NullFd, STDERR_FILENO);
                close(NullFd);
            }
        }
        else if (StderrMode == 2U)
        {
            close(ErrPipe[0]);
            dup2(ErrPipe[1], STDERR_FILENO);
            close(ErrPipe[1]);
        }
        if (Cwd != NULL)
        {
            if (chdir(Cwd) != 0)
            {
                _exit(127);
            }
        }
        if (ClearEnv != 0U)
        {
#if defined(__APPLE__)
            *_NSGetEnviron() = NULL;
#else
            environ = NULL;
#endif
        }
        for (size_t I = 0U; I < EnvCount; ++I)
        {
            char* K = palUtf8ToCStrAlloc(EnvKeyPtrs[I], EnvKeyLens[I]);
            char* V = palUtf8ToCStrAlloc(EnvValPtrs[I], EnvValLens[I]);
            if (K != NULL && V != NULL)
            {
                setenv(K, V, 1);
            }
            free(K);
            free(V);
        }
        execvp(Prog, Argv);
        _exit(127);
    }

    if (StdinMode == 2U)
    {
        close(InPipe[0]);
        if (OutStdin != NULL)
        {
            *OutStdin = (int64_t)InPipe[1];
        }
    }
    if (StdoutMode == 2U)
    {
        close(OutPipe[1]);
        if (OutStdout != NULL)
        {
            *OutStdout = (int64_t)OutPipe[0];
        }
    }
    if (StderrMode == 2U)
    {
        close(ErrPipe[1]);
        if (OutStderr != NULL)
        {
            *OutStderr = (int64_t)ErrPipe[0];
        }
    }
    for (size_t I = 0U; I <= ArgCount; ++I)
    {
        free(Argv[I]);
    }
    free(Argv);
    free(Cwd);
    InkChildProcess* Child = (InkChildProcess*)calloc(1U, sizeof(InkChildProcess));
    if (Child == NULL)
    {
        setProcErr(OutErr, ENOMEM);
        return NULL;
    }
    Child->Pid = Pid;
    return Child;

posix_cleanup_fail:
    if (InPipe[0] >= 0)
    {
        close(InPipe[0]);
    }
    if (InPipe[1] >= 0)
    {
        close(InPipe[1]);
    }
    if (OutPipe[0] >= 0)
    {
        close(OutPipe[0]);
    }
    if (OutPipe[1] >= 0)
    {
        close(OutPipe[1]);
    }
    if (ErrPipe[0] >= 0)
    {
        close(ErrPipe[0]);
    }
    if (ErrPipe[1] >= 0)
    {
        close(ErrPipe[1]);
    }
    for (size_t I = 0U; I <= ArgCount; ++I)
    {
        free(Argv[I]);
    }
    free(Argv);
    free(Cwd);
    return NULL;
#endif
}

uint32_t __ink_proc_child_id(void* ChildRaw)
{
    return ChildRaw != NULL ? (uint32_t)((InkChildProcess*)ChildRaw)->Pid : 0U;
}

int32_t __ink_proc_child_wait(void* ChildRaw, int32_t* OutCode, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
    if (ChildRaw == NULL)
    {
        return -1;
    }
    InkChildProcess* Child = (InkChildProcess*)ChildRaw;
    if (Child->Exited)
    {
        if (OutCode != NULL)
        {
            *OutCode = Child->ExitCode;
        }
        return 0;
    }
#if defined(_WIN32)
    if (WaitForSingleObject(Child->ProcessHandle, INFINITE) == WAIT_FAILED)
    {
        setProcErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    DWORD Code = 0U;
    if (!GetExitCodeProcess(Child->ProcessHandle, &Code))
    {
        setProcErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    Child->Exited = true;
    Child->ExitCode = (int32_t)Code;
    if (OutCode != NULL)
    {
        *OutCode = Child->ExitCode;
    }
    return 0;
#else
    int Status = 0;
    pid_t Res = 0;
    do
    {
        Res = waitpid(Child->Pid, &Status, 0);
    } while (Res < 0 && errno == EINTR);
    if (Res < 0)
    {
        setProcErr(OutErr, errno);
        return -1;
    }
    Child->Exited = true;
    Child->ExitCode = WIFEXITED(Status) ? WEXITSTATUS(Status) : (WIFSIGNALED(Status) ? (128 + WTERMSIG(Status)) : -1);
    if (OutCode != NULL)
    {
        *OutCode = Child->ExitCode;
    }
    return 0;
#endif
}

int32_t __ink_proc_child_try_wait(void* ChildRaw, uint8_t* OutDone, int32_t* OutCode, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
    if (OutDone != NULL)
    {
        *OutDone = 0U;
    }
    if (ChildRaw == NULL)
    {
        return -1;
    }
    InkChildProcess* Child = (InkChildProcess*)ChildRaw;
    if (Child->Exited)
    {
        if (OutDone != NULL)
        {
            *OutDone = 1U;
        }
        if (OutCode != NULL)
        {
            *OutCode = Child->ExitCode;
        }
        return 0;
    }
#if defined(_WIN32)
    const DWORD Res = WaitForSingleObject(Child->ProcessHandle, 0);
    if (Res == WAIT_TIMEOUT)
    {
        return 0;
    }
    if (Res != WAIT_OBJECT_0)
    {
        setProcErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    DWORD Code = 0U;
    if (!GetExitCodeProcess(Child->ProcessHandle, &Code))
    {
        setProcErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    Child->Exited = true;
    Child->ExitCode = (int32_t)Code;
    if (OutDone != NULL)
    {
        *OutDone = 1U;
    }
    if (OutCode != NULL)
    {
        *OutCode = Child->ExitCode;
    }
    return 0;
#else
    int Status = 0;
    const pid_t Res = waitpid(Child->Pid, &Status, WNOHANG);
    if (Res == 0)
    {
        return 0;
    }
    if (Res < 0)
    {
        setProcErr(OutErr, errno);
        return -1;
    }
    Child->Exited = true;
    Child->ExitCode = WIFEXITED(Status) ? WEXITSTATUS(Status) : (WIFSIGNALED(Status) ? (128 + WTERMSIG(Status)) : -1);
    if (OutDone != NULL)
    {
        *OutDone = 1U;
    }
    if (OutCode != NULL)
    {
        *OutCode = Child->ExitCode;
    }
    return 0;
#endif
}

int32_t __ink_proc_child_kill(void* ChildRaw, int32_t* OutErr)
{
    setProcErr(OutErr, 0);
    if (ChildRaw == NULL)
    {
        return -1;
    }
    InkChildProcess* Child = (InkChildProcess*)ChildRaw;
    if (Child->Exited)
    {
        return 0;
    }
#if defined(_WIN32)
    if (!TerminateProcess(Child->ProcessHandle, 1))
    {
        setProcErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    return 0;
#else
    if (kill(Child->Pid, SIGKILL) != 0)
    {
        setProcErr(OutErr, errno);
        return -1;
    }
    return 0;
#endif
}

void __ink_proc_child_destroy(void* ChildRaw)
{
    if (ChildRaw == NULL)
    {
        return;
    }
    InkChildProcess* Child = (InkChildProcess*)ChildRaw;
#if defined(_WIN32)
    if (Child->ProcessHandle != NULL)
    {
        CloseHandle(Child->ProcessHandle);
    }
#endif
    free(Child);
}

static void (*CtrlCHandlerFn)(void*) = NULL;
static void* CtrlCHandlerData = NULL;

#if defined(_WIN32)
static BOOL WINAPI winCtrlCHandler(DWORD CtrlType)
{
    if ((CtrlType == CTRL_C_EVENT || CtrlType == CTRL_BREAK_EVENT) && CtrlCHandlerFn != NULL)
    {
        CtrlCHandlerFn(CtrlCHandlerData);
        return TRUE;
    }
    return FALSE;
}
#else
static void posixSigIntHandler(int Sig)
{
    (void)Sig;
    if (CtrlCHandlerFn != NULL)
    {
        CtrlCHandlerFn(CtrlCHandlerData);
    }
}
#endif

bool __ink_proc_set_ctrlc_handler(void (*Handler)(void*), void* UserData)
{
    CtrlCHandlerFn = Handler;
    CtrlCHandlerData = UserData;
#if defined(_WIN32)
    return SetConsoleCtrlHandler(winCtrlCHandler, Handler != NULL ? TRUE : FALSE) != 0;
#else
    return signal(SIGINT, Handler != NULL ? posixSigIntHandler : SIG_DFL) != SIG_ERR;
#endif
}
