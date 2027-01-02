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
#if defined(__linux__)
#include <sched.h>
#endif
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
    if (NamePtr == NULL || NameLen == 0U || memchr(NamePtr, '=', NameLen) != NULL)
    {
        return INK_PAL_BUF_ERR;
    }
#if defined(_WIN32)
    wchar_t StackName[128];
    wchar_t* WideName = palUtf8ToWideBuf(NamePtr, NameLen, StackName, sizeof(StackName) / sizeof(StackName[0]), NULL);
    if (WideName == NULL)
    {
        return INK_PAL_BUF_ERR;
    }
    wchar_t StackVal[512];
    wchar_t* ValW = StackVal;
    DWORD Cap = (DWORD)(sizeof(StackVal) / sizeof(StackVal[0]));
    SetLastError(0U);
    DWORD Actual = GetEnvironmentVariableW(WideName, ValW, Cap);
    if (Actual == 0U)
    {
        const DWORD Err = GetLastError();
        palFreeWideBuf(WideName, StackName);
        return Err != 0U ? INK_PAL_BUF_ERR : INK_PAL_BUF_OK;
    }
    if (Actual >= Cap)
    {
        Cap = Actual + 1U;
        for (;;)
        {
            ValW = (wchar_t*)malloc((size_t)Cap * sizeof(wchar_t));
            if (ValW == NULL)
            {
                palFreeWideBuf(WideName, StackName);
                return INK_PAL_BUF_ERR;
            }
            SetLastError(0U);
            Actual = GetEnvironmentVariableW(WideName, ValW, Cap);
            if (Actual == 0U)
            {
                const DWORD Err = GetLastError();
                free(ValW);
                palFreeWideBuf(WideName, StackName);
                return Err != 0U ? INK_PAL_BUF_ERR : INK_PAL_BUF_OK;
            }
            if (Actual < Cap)
            {
                break;
            }
            free(ValW);
            Cap = Actual + 1U;
        }
    }
    palFreeWideBuf(WideName, StackName);
    const int32_t Status = palWideToUtf8Buf(ValW, (int)Actual, OutBuf, OutCap, OutLen);
    palFreeWideBuf(ValW, StackVal);
    return Status;
#else
    char StackName[256];
    char* Name = palUtf8ToCStrBuf(NamePtr, NameLen, StackName, sizeof(StackName), NULL);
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
    palFreeCStrBuf(Name, StackName);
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
    if (memchr(NamePtr, '=', NameLen) != NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    wchar_t StackName[128];
    wchar_t StackVal[512];
    int32_t ConvErr = 0;
    wchar_t* NameW = palUtf8ToWideBuf(NamePtr, NameLen, StackName, sizeof(StackName) / sizeof(StackName[0]), &ConvErr);
    if (NameW == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    wchar_t* ValW = palUtf8ToWideBuf(ValPtr, ValLen, StackVal, sizeof(StackVal) / sizeof(StackVal[0]), &ConvErr);
    if (ValW == NULL)
    {
        palFreeWideBuf(NameW, StackName);
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const BOOL Ok = SetEnvironmentVariableW(NameW, ValW);
    const DWORD Err = Ok ? 0U : GetLastError();
    palFreeWideBuf(NameW, StackName);
    palFreeWideBuf(ValW, StackVal);
    if (!Ok)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char StackName[256];
    char StackVal[512];
    int32_t ConvErr = 0;
    char* Name = palUtf8ToCStrBuf(NamePtr, NameLen, StackName, sizeof(StackName), &ConvErr);
    if (Name == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : EINVAL);
        return -1;
    }
    char* Val = palUtf8ToCStrBuf(ValPtr, ValLen, StackVal, sizeof(StackVal), &ConvErr);
    if (Val == NULL)
    {
        palFreeCStrBuf(Name, StackName);
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : EINVAL);
        return -1;
    }
    palEnvLock();
    const int Res = setenv(Name, Val, 1);
    const int SavedErr = Res != 0 ? errno : 0;
    palEnvUnlock();
    palFreeCStrBuf(Name, StackName);
    palFreeCStrBuf(Val, StackVal);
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
    if (memchr(NamePtr, '=', NameLen) != NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return -1;
    }
    wchar_t StackName[128];
    int32_t ConvErr = 0;
    wchar_t* NameW = palUtf8ToWideBuf(NamePtr, NameLen, StackName, sizeof(StackName) / sizeof(StackName[0]), &ConvErr);
    if (NameW == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const BOOL Ok = SetEnvironmentVariableW(NameW, NULL);
    const DWORD Err = Ok ? 0U : GetLastError();
    palFreeWideBuf(NameW, StackName);
    if (!Ok && Err != ERROR_ENVVAR_NOT_FOUND)
    {
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    char StackName[256];
    int32_t ConvErr = 0;
    char* Name = palUtf8ToCStrBuf(NamePtr, NameLen, StackName, sizeof(StackName), &ConvErr);
    if (Name == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : EINVAL);
        return -1;
    }
    palEnvLock();
    const int Res = unsetenv(Name);
    const int SavedErr = Res != 0 ? errno : 0;
    palEnvUnlock();
    palFreeCStrBuf(Name, StackName);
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
    if (KLen > SIZE_MAX - 2U || VLen > SIZE_MAX - 2U - KLen)
    {
        return;
    }
    // Single combined allocation for Key + NUL + Val + NUL.
    uint8_t* Block = (uint8_t*)malloc(KLen + VLen + 2U);
    if (Block == NULL)
    {
        return;
    }
    uint8_t* KCopy = Block;
    uint8_t* VCopy = Block + KLen + 1U;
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
        uint8_t KStack[256];
        uint8_t VStack[1024];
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
                    uint8_t* KBuf = KStack;
                    int32_t KStatus = palWideToUtf8Buf(Cur, KWideLen, KStack, sizeof(KStack), &KUtf8Len);
                    if (KStatus == INK_PAL_BUF_TOO_SMALL)
                    {
                        KBuf = (uint8_t*)malloc(KUtf8Len + 1U);
                        KStatus = KBuf != NULL ? palWideToUtf8Buf(Cur, KWideLen, KBuf, KUtf8Len, &KUtf8Len) : INK_PAL_BUF_ERR;
                    }
                    if (KStatus == INK_PAL_BUF_OK)
                    {
                        size_t VUtf8Len = 0U;
                        uint8_t* VBuf = VStack;
                        int32_t VStatus = palWideToUtf8Buf(Eq + 1, VWideLen, VStack, sizeof(VStack), &VUtf8Len);
                        if (VStatus == INK_PAL_BUF_TOO_SMALL)
                        {
                            VBuf = (uint8_t*)malloc(VUtf8Len + 1U);
                            VStatus = VBuf != NULL ? palWideToUtf8Buf(Eq + 1, VWideLen, VBuf, VUtf8Len, &VUtf8Len) : INK_PAL_BUF_ERR;
                        }
                        if (VStatus == INK_PAL_BUF_OK)
                        {
                            envListPush(List, KBuf, KUtf8Len, VBuf, VUtf8Len);
                        }
                        if (VBuf != VStack)
                        {
                            free(VBuf);
                        }
                    }
                    if (KBuf != KStack)
                    {
                        free(KBuf);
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
        // Key and Val share a single allocation starting at Key.
        free(List->Items[I].Key);
    }
    free(List->Items);
    free(List);
}

typedef struct InkParsedArgs
{
        uint8_t** Items;
        size_t* Lens;
        size_t Count;
        size_t Cap;
} InkParsedArgs;

static InkOsOnce ArgsOnce = INK_OS_ONCE_INIT;
static InkParsedArgs CachedArgs = {NULL, NULL, 0U, 0U};

static void appendCachedArg(const uint8_t* Data, size_t Len)
{
    if (CachedArgs.Count == CachedArgs.Cap)
    {
        const size_t NextCap = CachedArgs.Cap == 0U ? 16U : CachedArgs.Cap * 2U;
        if (NextCap < CachedArgs.Cap || NextCap > SIZE_MAX / sizeof(uint8_t*) || NextCap > SIZE_MAX / sizeof(size_t))
        {
            return;
        }
        uint8_t** NewItems = (uint8_t**)realloc(CachedArgs.Items, NextCap * sizeof(uint8_t*));
        if (NewItems == NULL)
        {
            return;
        }
        CachedArgs.Items = NewItems;
        size_t* NewLens = (size_t*)realloc(CachedArgs.Lens, NextCap * sizeof(size_t));
        if (NewLens == NULL)
        {
            return;
        }
        CachedArgs.Lens = NewLens;
        CachedArgs.Cap = NextCap;
    }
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
                        ++P;
                    }
                    // For even backslashes, leave *P == L'"' to be handled by the quote branch (supports \\"" inside quotes).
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
            const wchar_t* SrcW = WBuf.Data != NULL ? WBuf.Data : L"";
            if (WBuf.Len == 0U)
            {
                appendCachedArg((const uint8_t*)"", 0U);
            }
            else
            {
                size_t Utf8Len = 0U;
                uint8_t StackU[512];
                uint8_t* UBuf = StackU;
                int32_t Status = palWideToUtf8Buf(SrcW, (int)WBuf.Len, StackU, sizeof(StackU), &Utf8Len);
                if (Status == INK_PAL_BUF_TOO_SMALL)
                {
                    UBuf = (uint8_t*)malloc(Utf8Len + 1U);
                    Status = UBuf != NULL ? palWideToUtf8Buf(SrcW, (int)WBuf.Len, UBuf, Utf8Len, &Utf8Len) : INK_PAL_BUF_ERR;
                }
                if (Status == INK_PAL_BUF_OK)
                {
                    appendCachedArg(UBuf, Utf8Len);
                }
                else
                {
                    // Lossy UTF-8 conversion for unpaired surrogates so argv indices never shift.
                    const int Needed = WideCharToMultiByte(CP_UTF8, 0, SrcW, (int)WBuf.Len, NULL, 0, NULL, NULL);
                    if (Needed > 0)
                    {
                        uint8_t* LossyBuf = (uint8_t*)malloc((size_t)Needed);
                        if (LossyBuf != NULL)
                        {
                            const int Written = WideCharToMultiByte(CP_UTF8, 0, SrcW, (int)WBuf.Len, (char*)LossyBuf, Needed, NULL, NULL);
                            if (Written > 0)
                            {
                                appendCachedArg(LossyBuf, (size_t)Written);
                            }
                            free(LossyBuf);
                        }
                    }
                }
                if (UBuf != StackU)
                {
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
    wchar_t StackW[320];
    wchar_t* WBuf = StackW;
    DWORD Cap = (DWORD)(sizeof(StackW) / sizeof(StackW[0]));
    DWORD Actual = GetCurrentDirectoryW(Cap, WBuf);
    if (Actual == 0U)
    {
        palSetErr(OutErr, (int32_t)GetLastError());
        return INK_PAL_BUF_ERR;
    }
    if (Actual >= Cap)
    {
        Cap = Actual + 1U;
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
    }
    const int32_t Status = palWideToUtf8Buf(WBuf, (int)Actual, OutBuf, OutCap, OutLen);
    if (Status == INK_PAL_BUF_ERR && OutErr != NULL && *OutErr == 0)
    {
        *OutErr = INK_OS_EINVAL;
    }
    palFreeWideBuf(WBuf, StackW);
    return Status;
#else
    char StackBuf[512];
    if (getcwd(StackBuf, sizeof(StackBuf)) != NULL)
    {
        return palCopyBytesToOut((const uint8_t*)StackBuf, strlen(StackBuf), OutBuf, OutCap, OutLen);
    }
    if (errno != ERANGE)
    {
        palSetErr(OutErr, errno);
        return INK_PAL_BUF_ERR;
    }
    size_t Cap = 1024U;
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
    wchar_t StackWide[320];
    int32_t ConvErr = 0;
    wchar_t* Wide = palUtf8ToWideBuf(PathPtr, PathLen, StackWide, sizeof(StackWide) / sizeof(StackWide[0]), &ConvErr);
    if (Wide == NULL)
    {
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
        return -1;
    }
    const BOOL Ok = SetCurrentDirectoryW(Wide);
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
        palSetErr(OutErr, ConvErr != 0 ? ConvErr : EINVAL);
        return -1;
    }
    const int Res = chdir(Path);
    const int SavedErr = Res != 0 ? errno : 0;
    palFreeCStrBuf(Path, StackPath);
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
    if (Status == INK_PAL_BUF_ERR && OutErr != NULL && *OutErr == 0)
    {
        *OutErr = INK_OS_EINVAL;
    }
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
    if (Status == INK_PAL_BUF_ERR && OutErr != NULL && *OutErr == 0)
    {
        *OutErr = INK_OS_EINVAL;
    }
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

static InkAtomicSize CachedCpuCount = {0U};

size_t __ink_os_cpu_count(void)
{
    const size_t Cached = inkAtomicLoadSizeRelaxed(&CachedCpuCount);
    if (Cached != 0U)
    {
        return Cached;
    }
    size_t Count = 1U;
#if defined(_WIN32)
    typedef DWORD(WINAPI * FnGetActiveProcessorCount)(WORD);
    HMODULE Kernel32 = GetModuleHandleW(L"kernel32.dll");
    if (Kernel32 != NULL)
    {
        FnGetActiveProcessorCount Fn = (FnGetActiveProcessorCount)(void*)GetProcAddress(Kernel32, "GetActiveProcessorCount");
        if (Fn != NULL)
        {
            const DWORD Active = Fn(ALL_PROCESSOR_GROUPS);
            if (Active > 0U)
            {
                Count = (size_t)Active;
            }
        }
    }
    if (Count == 1U)
    {
        SYSTEM_INFO Info;
        GetSystemInfo(&Info);
        Count = Info.dwNumberOfProcessors > 0U ? (size_t)Info.dwNumberOfProcessors : 1U;
    }
#else
    const long N = sysconf(_SC_NPROCESSORS_ONLN);
    Count = N > 0 ? (size_t)N : 1U;
#if defined(__linux__)
    // Respect CPU affinity mask and cgroup v2/v1 CPU quotas in containers.
    cpu_set_t Mask;
    CPU_ZERO(&Mask);
    if (sched_getaffinity(0, sizeof(Mask), &Mask) == 0)
    {
        const int Aff = CPU_COUNT(&Mask);
        if (Aff > 0 && (size_t)Aff < Count)
        {
            Count = (size_t)Aff;
        }
    }
    FILE* F = fopen("/sys/fs/cgroup/cpu.max", "r");
    if (F != NULL)
    {
        char QuotaStr[64];
        unsigned long long Period = 0ULL;
        if (fscanf(F, "%63s %llu", QuotaStr, &Period) == 2 && strcmp(QuotaStr, "max") != 0 && Period > 0ULL)
        {
            char* EndPtr = NULL;
            const unsigned long long Quota = strtoull(QuotaStr, &EndPtr, 10);
            if (EndPtr != QuotaStr && Quota > 0ULL)
            {
                const size_t Limit = (size_t)((Quota + Period - 1ULL) / Period);
                if (Limit > 0U && Limit < Count)
                {
                    Count = Limit;
                }
            }
        }
        fclose(F);
    }
    else
    {
        FILE* Fq = fopen("/sys/fs/cgroup/cpu/cpu.cfs_quota_us", "r");
        FILE* Fp = fopen("/sys/fs/cgroup/cpu/cpu.cfs_period_us", "r");
        if (Fq != NULL && Fp != NULL)
        {
            long long Quota = -1LL;
            long long Period = 0LL;
            if (fscanf(Fq, "%lld", &Quota) == 1 && fscanf(Fp, "%lld", &Period) == 1 && Quota > 0LL && Period > 0LL)
            {
                const size_t Limit = (size_t)(((unsigned long long)Quota + (unsigned long long)Period - 1ULL) / (unsigned long long)Period);
                if (Limit > 0U && Limit < Count)
                {
                    Count = Limit;
                }
            }
        }
        if (Fq != NULL)
        {
            fclose(Fq);
        }
        if (Fp != NULL)
        {
            fclose(Fp);
        }
    }
#endif
#endif
    inkAtomicStoreSizeRelease(&CachedCpuCount, Count);
    return Count;
}
