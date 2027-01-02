#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_internal.h"
#include "pal_utf.h"

#include <errno.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <wchar.h>
#else
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdatomic.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <crt_externs.h>
#else
extern char** environ;
#endif
#endif

uint32_t __ink_proc_pid(void)
{
#if defined(_WIN32)
    return (uint32_t)GetCurrentProcessId();
#else
    return (uint32_t)getpid();
#endif
}

INK_RUNTIME_NORETURN void __ink_proc_exit(int32_t Code)
{
    __ink_exit_service_drain();
    exit(Code);
}

INK_RUNTIME_NORETURN void __ink_proc_abort(void)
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
static bool appendWinProgramArg(PalWideBuf* Buf, const wchar_t* Prog)
{
    const size_t Len = wcslen(Prog);
    if (Len == 0U)
    {
        return false;
    }
    bool NeedQuotes = false;
    for (size_t I = 0U; I < Len; ++I)
    {
        const wchar_t Ch = Prog[I];
        if (Ch == L'"' || Ch == L'\r' || Ch == L'\n')
        {
            return false;
        }
        if (Ch == L' ' || Ch == L'\t' || Ch == L'\v' || Ch == L'\f')
        {
            NeedQuotes = true;
        }
    }
    if (!NeedQuotes)
    {
        return palWideBufAppend(Buf, Prog, Len);
    }
    return palWideBufPush(Buf, L'"') && palWideBufAppend(Buf, Prog, Len) && palWideBufPush(Buf, L'"');
}

static bool winIsBatchScriptPath(const wchar_t* Path)
{
    if (Path == NULL)
    {
        return false;
    }
    const size_t Len = wcslen(Path);
    if (Len < 4U)
    {
        return false;
    }
    const wchar_t* Ext = Path + (Len - 4U);
    return (CompareStringOrdinal(Ext, 4, L".bat", 4, TRUE) == CSTR_EQUAL) || (CompareStringOrdinal(Ext, 4, L".cmd", 4, TRUE) == CSTR_EQUAL);
}

static bool winArgHasBatchInjectionChars(const wchar_t* Arg)
{
    for (size_t I = 0U; Arg[I] != L'\0'; ++I)
    {
        const wchar_t Ch = Arg[I];
        if (Ch == L'\r' || Ch == L'\n' || Ch == L'&' || Ch == L'|' || Ch == L'<' || Ch == L'>' || Ch == L'^' || Ch == L'%' || Ch == L'!')
        {
            return true;
        }
    }
    return false;
}

static const wchar_t* winFindEnvInBlock(const wchar_t* EnvBlock, const wchar_t* KeyName)
{
    if (EnvBlock == NULL)
    {
        return NULL;
    }
    const size_t KeyLen = wcslen(KeyName);
    const wchar_t* P = EnvBlock;
    while (*P != L'\0')
    {
        const size_t EntryLen = wcslen(P);
        if (EntryLen > KeyLen && P[KeyLen] == L'=' && CompareStringOrdinal(P, (int)KeyLen, KeyName, (int)KeyLen, TRUE) == CSTR_EQUAL)
        {
            return P + KeyLen + 1U;
        }
        P += EntryLen + 1U;
    }
    return NULL;
}

static bool winPathIsRegularFile(const wchar_t* Candidate)
{
    const DWORD Attr = GetFileAttributesW(Candidate);
    return Attr != INVALID_FILE_ATTRIBUTES && (Attr & FILE_ATTRIBUTE_DIRECTORY) == 0U;
}

// Resolve bare program name against a custom child environment's PATH (matching POSIX execve semantics)
// without falling back to the parent process's PATH or CWD when custom env is provided.
static wchar_t* winResolveInCustomPath(const wchar_t* ProgW, const wchar_t* EnvBlock)
{
    if (wcschr(ProgW, L'\\') != NULL || wcschr(ProgW, L'/') != NULL || wcschr(ProgW, L':') != NULL)
    {
        return NULL;
    }
    const wchar_t* PathEnv = winFindEnvInBlock(EnvBlock, L"PATH");
    if (PathEnv == NULL || PathEnv[0] == L'\0')
    {
        return NULL;
    }
    const wchar_t* PathExtEnv = winFindEnvInBlock(EnvBlock, L"PATHEXT");
    if (PathExtEnv == NULL || PathExtEnv[0] == L'\0')
    {
        PathExtEnv = L".COM;.EXE;.BAT;.CMD";
    }
    const size_t ProgLen = wcslen(ProgW);
    const bool HasDot = (wcschr(ProgW, L'.') != NULL);
    const wchar_t* Dir = PathEnv;
    while (*Dir != L'\0')
    {
        const wchar_t* Semi = wcschr(Dir, L';');
        size_t DirLen = Semi != NULL ? (size_t)(Semi - Dir) : wcslen(Dir);
        while (DirLen > 0U && (*Dir == L' ' || *Dir == L'"'))
        {
            ++Dir;
            --DirLen;
        }
        while (DirLen > 0U && (Dir[DirLen - 1U] == L' ' || Dir[DirLen - 1U] == L'"'))
        {
            --DirLen;
        }
        if (DirLen > 0U)
        {
            const bool NeedSep = (Dir[DirLen - 1U] != L'\\' && Dir[DirLen - 1U] != L'/');
            if (HasDot)
            {
                const size_t Total = DirLen + (NeedSep ? 1U : 0U) + ProgLen;
                wchar_t* Cand = (wchar_t*)malloc((Total + 1U) * sizeof(wchar_t));
                if (Cand != NULL)
                {
                    memcpy(Cand, Dir, DirLen * sizeof(wchar_t));
                    size_t Pos = DirLen;
                    if (NeedSep)
                    {
                        Cand[Pos++] = L'\\';
                    }
                    memcpy(Cand + Pos, ProgW, (ProgLen + 1U) * sizeof(wchar_t));
                    if (winPathIsRegularFile(Cand))
                    {
                        return Cand;
                    }
                    free(Cand);
                }
            }
            const wchar_t* Ext = PathExtEnv;
            while (*Ext != L'\0')
            {
                const wchar_t* ExtSemi = wcschr(Ext, L';');
                const size_t ExtLen = ExtSemi != NULL ? (size_t)(ExtSemi - Ext) : wcslen(Ext);
                if (ExtLen > 0U)
                {
                    const size_t Total = DirLen + (NeedSep ? 1U : 0U) + ProgLen + ExtLen;
                    wchar_t* Cand = (wchar_t*)malloc((Total + 1U) * sizeof(wchar_t));
                    if (Cand != NULL)
                    {
                        memcpy(Cand, Dir, DirLen * sizeof(wchar_t));
                        size_t Pos = DirLen;
                        if (NeedSep)
                        {
                            Cand[Pos++] = L'\\';
                        }
                        memcpy(Cand + Pos, ProgW, ProgLen * sizeof(wchar_t));
                        Pos += ProgLen;
                        memcpy(Cand + Pos, Ext, ExtLen * sizeof(wchar_t));
                        Cand[Pos + ExtLen] = L'\0';
                        if (winPathIsRegularFile(Cand))
                        {
                            return Cand;
                        }
                        free(Cand);
                    }
                }
                if (ExtSemi == NULL)
                {
                    break;
                }
                Ext = ExtSemi + 1U;
            }
        }
        if (Semi == NULL)
        {
            break;
        }
        Dir = Semi + 1U;
    }
    return NULL;
}

static bool appendQuotedWinArg(PalWideBuf* Buf, const wchar_t* Arg)
{
    const size_t ArgLen = wcslen(Arg);
    bool NeedQuotes = (ArgLen == 0U);
    for (size_t I = 0U; I < ArgLen && !NeedQuotes; ++I)
    {
        const wchar_t Ch = Arg[I];
        if (Ch == L' ' || Ch == L'\t' || Ch == L'"' || Ch == L'\r' || Ch == L'\n' || Ch == L'\v' || Ch == L'\f')
        {
            NeedQuotes = true;
        }
    }
    if (Buf->Len > 0U && !palWideBufPush(Buf, L' '))
    {
        return false;
    }
    if (!NeedQuotes)
    {
        return palWideBufAppend(Buf, Arg, ArgLen);
    }
    if (!palWideBufPush(Buf, L'"'))
    {
        return false;
    }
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
                if (!palWideBufPush(Buf, L'\\'))
                {
                    return false;
                }
            }
            if (!palWideBufPush(Buf, L'"'))
            {
                return false;
            }
            Slashes = 0U;
        }
        else
        {
            for (size_t K = 0U; K < Slashes; ++K)
            {
                if (!palWideBufPush(Buf, L'\\'))
                {
                    return false;
                }
            }
            if (!palWideBufPush(Buf, Arg[I]))
            {
                return false;
            }
            Slashes = 0U;
        }
    }
    for (size_t K = 0U; K < Slashes * 2U; ++K)
    {
        if (!palWideBufPush(Buf, L'\\'))
        {
            return false;
        }
    }
    return palWideBufPush(Buf, L'"');
}

typedef struct WinEnvEntry
{
        wchar_t* Key;
        wchar_t* Val;
} WinEnvEntry;

static int compareWinEnvEntry(const void* A, const void* B)
{
    const WinEnvEntry* Left = (const WinEnvEntry*)A;
    const WinEnvEntry* Right = (const WinEnvEntry*)B;
    return CompareStringOrdinal(Left->Key, -1, Right->Key, -1, TRUE) - 2;
}

static bool winEnvKeyEquals(const wchar_t* A, const wchar_t* B)
{
    return CompareStringOrdinal(A, -1, B, -1, TRUE) == CSTR_EQUAL;
}

static bool winEnvAppendRaw(WinEnvEntry** Entries, size_t* Count, size_t* Cap, wchar_t* Key, wchar_t* Val)
{
    if (*Count == *Cap)
    {
        const size_t Next = *Cap == 0U ? 64U : *Cap * 2U;
        if (Next < *Cap || Next > SIZE_MAX / sizeof(WinEnvEntry))
        {
            free(Key);
            free(Val);
            return false;
        }
        WinEnvEntry* Grown = (WinEnvEntry*)realloc(*Entries, Next * sizeof(WinEnvEntry));
        if (Grown == NULL)
        {
            free(Key);
            free(Val);
            return false;
        }
        *Entries = Grown;
        *Cap = Next;
    }
    (*Entries)[*Count].Key = Key;
    (*Entries)[*Count].Val = Val;
    ++(*Count);
    return true;
}

static bool winEnvSetEntry(WinEnvEntry** Entries, size_t* Count, size_t* Cap, wchar_t* Key, wchar_t* Val)
{
    for (size_t I = 0U; I < *Count; ++I)
    {
        if (winEnvKeyEquals((*Entries)[I].Key, Key))
        {
            free((*Entries)[I].Key);
            free((*Entries)[I].Val);
            (*Entries)[I].Key = Key;
            (*Entries)[I].Val = Val;
            return true;
        }
    }
    return winEnvAppendRaw(Entries, Count, Cap, Key, Val);
}

static wchar_t* buildWinEnvBlock(uint8_t ClearEnv, const uint8_t* const* EnvKeyPtrs, const size_t* EnvKeyLens, const uint8_t* const* EnvValPtrs, const size_t* EnvValLens, size_t EnvCount, int32_t* OutErr)
{
    WinEnvEntry* Entries = NULL;
    size_t Count = 0U;
    size_t Cap = 0U;
    bool Ok = true;

    if (ClearEnv == 0U)
    {
        LPWCH CurBlock = GetEnvironmentStringsW();
        if (CurBlock != NULL)
        {
            const wchar_t* P = CurBlock;
            while (*P != L'\0' && Ok)
            {
                const size_t ELen = wcslen(P);
                // Preserve drive-CWD entries (leading '=') verbatim by searching from P + 1.
                const wchar_t* Eq = wcschr(P + 1, L'=');
                if (Eq != NULL)
                {
                    const size_t KL = (size_t)(Eq - P);
                    const size_t VL = ELen - KL - 1U;
                    wchar_t* K = (wchar_t*)malloc((KL + 1U) * sizeof(wchar_t));
                    wchar_t* V = (wchar_t*)malloc((VL + 1U) * sizeof(wchar_t));
                    if (K == NULL || V == NULL)
                    {
                        free(K);
                        free(V);
                        palSetErr(OutErr, INK_OS_ENOMEM);
                        Ok = false;
                    }
                    else
                    {
                        memcpy(K, P, KL * sizeof(wchar_t));
                        K[KL] = L'\0';
                        memcpy(V, Eq + 1, VL * sizeof(wchar_t));
                        V[VL] = L'\0';
                        // Parent environment block already has unique keys; append in O(1) without quadratic scan.
                        if (!winEnvAppendRaw(&Entries, &Count, &Cap, K, V))
                        {
                            palSetErr(OutErr, INK_OS_ENOMEM);
                            Ok = false;
                        }
                    }
                }
                P += ELen + 1U;
            }
            FreeEnvironmentStringsW(CurBlock);
        }
    }

    for (size_t I = 0U; I < EnvCount && Ok; ++I)
    {
        if (EnvKeyPtrs[I] == NULL || EnvKeyLens[I] == 0U || memchr(EnvKeyPtrs[I], '=', EnvKeyLens[I]) != NULL)
        {
            palSetErr(OutErr, INK_OS_EINVAL);
            Ok = false;
            break;
        }
        int32_t ConvErr = 0;
        wchar_t* KW = palUtf8ToWideAllocErr(EnvKeyPtrs[I], EnvKeyLens[I], &ConvErr);
        if (KW == NULL)
        {
            palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
            Ok = false;
            break;
        }
        if (EnvValPtrs[I] == NULL && EnvValLens[I] == SIZE_MAX)
        {
            for (size_t J = 0U; J < Count; ++J)
            {
                if (winEnvKeyEquals(Entries[J].Key, KW))
                {
                    free(Entries[J].Key);
                    free(Entries[J].Val);
                    Entries[J] = Entries[Count - 1U];
                    --Count;
                    break;
                }
            }
            free(KW);
            continue;
        }
        wchar_t* VW = palUtf8ToWideAllocErr(EnvValPtrs[I], EnvValLens[I], &ConvErr);
        if (VW == NULL)
        {
            free(KW);
            palSetErr(OutErr, ConvErr != 0 ? ConvErr : INK_OS_EINVAL);
            Ok = false;
            break;
        }
        if (!winEnvSetEntry(&Entries, &Count, &Cap, KW, VW))
        {
            palSetErr(OutErr, INK_OS_ENOMEM);
            Ok = false;
            break;
        }
    }

    PalWideBuf Out = {NULL, 0U, 0U};
    if (Ok)
    {
        if (Count > 1U)
        {
            qsort(Entries, Count, sizeof(WinEnvEntry), compareWinEnvEntry);
        }
        for (size_t I = 0U; I < Count && Ok; ++I)
        {
            Ok = palWideBufAppend(&Out, Entries[I].Key, wcslen(Entries[I].Key)) && palWideBufPush(&Out, L'=') && palWideBufAppend(&Out, Entries[I].Val, wcslen(Entries[I].Val)) && palWideBufPush(&Out, L'\0');
        }
        // Windows requires a double-NUL terminated block even when empty.
        if (Ok && Count == 0U)
        {
            Ok = palWideBufPush(&Out, L'\0');
        }
        Ok = Ok && palWideBufPush(&Out, L'\0');
        if (!Ok)
        {
            palSetErr(OutErr, INK_OS_ENOMEM);
            palWideBufFree(&Out);
        }
    }

    for (size_t I = 0U; I < Count; ++I)
    {
        free(Entries[I].Key);
        free(Entries[I].Val);
    }
    free(Entries);
    return Ok ? Out.Data : NULL;
}
#else
static bool posixEnvAppendRaw(char*** Envp, size_t* Count, size_t* Cap, char* Entry)
{
    if (*Count + 2U > *Cap)
    {
        const size_t Next = *Cap == 0U ? 64U : *Cap * 2U;
        if (Next < *Cap || Next > SIZE_MAX / sizeof(char*))
        {
            free(Entry);
            return false;
        }
        char** Grown = (char**)realloc(*Envp, Next * sizeof(char*));
        if (Grown == NULL)
        {
            free(Entry);
            return false;
        }
        *Envp = Grown;
        *Cap = Next;
    }
    (*Envp)[*Count] = Entry;
    ++(*Count);
    (*Envp)[*Count] = NULL;
    return true;
}

static bool posixEnvPush(char*** Envp, size_t* Count, size_t* Cap, char* Entry)
{
    const char* Eq = strchr(Entry, '=');
    const size_t KeyLen = Eq != NULL ? (size_t)(Eq - Entry) : strlen(Entry);
    for (size_t I = 0U; I < *Count; ++I)
    {
        const char* Existing = (*Envp)[I];
        if (strncmp(Existing, Entry, KeyLen) == 0 && Existing[KeyLen] == '=')
        {
            free((*Envp)[I]);
            (*Envp)[I] = Entry;
            return true;
        }
    }
    return posixEnvAppendRaw(Envp, Count, Cap, Entry);
}

static void posixEnvFree(char** Envp)
{
    if (Envp == NULL)
    {
        return;
    }
    for (size_t I = 0U; Envp[I] != NULL; ++I)
    {
        free(Envp[I]);
    }
    free(Envp);
}

static char** buildPosixEnvp(uint8_t ClearEnv, const uint8_t* const* EnvKeyPtrs, const size_t* EnvKeyLens, const uint8_t* const* EnvValPtrs, const size_t* EnvValLens, size_t EnvCount, int32_t* OutErr)
{
    char** Envp = (char**)calloc(1U, sizeof(char*));
    if (Envp == NULL)
    {
        palSetErr(OutErr, ENOMEM);
        return NULL;
    }
    size_t Count = 0U;
    size_t Cap = 1U;

    if (ClearEnv == 0U)
    {
        palEnvLock();
#if defined(__APPLE__)
        char** Cur = *_NSGetEnviron();
#else
        char** Cur = environ;
#endif
        bool Ok = true;
        if (Cur != NULL)
        {
            for (size_t I = 0U; Cur[I] != NULL; ++I)
            {
                const size_t Len = strlen(Cur[I]);
                char* Copy = (char*)malloc(Len + 1U);
                if (Copy == NULL)
                {
                    palSetErr(OutErr, ENOMEM);
                    Ok = false;
                    break;
                }
                memcpy(Copy, Cur[I], Len + 1U);
                // Inherited environ already has unique keys; append in O(1) without O(N^2) scanning.
                if (!posixEnvAppendRaw(&Envp, &Count, &Cap, Copy))
                {
                    palSetErr(OutErr, ENOMEM);
                    Ok = false;
                    break;
                }
            }
        }
        palEnvUnlock();
        if (!Ok)
        {
            posixEnvFree(Envp);
            return NULL;
        }
    }

    for (size_t I = 0U; I < EnvCount; ++I)
    {
        char* K = palUtf8ToCStrAlloc(EnvKeyPtrs[I], EnvKeyLens[I]);
        if (K == NULL)
        {
            posixEnvFree(Envp);
            palSetErr(OutErr, EINVAL);
            return NULL;
        }
        const size_t KL = strlen(K);
        if (KL == 0U || strchr(K, '=') != NULL)
        {
            free(K);
            posixEnvFree(Envp);
            palSetErr(OutErr, EINVAL);
            return NULL;
        }
        if (EnvValPtrs[I] == NULL && EnvValLens[I] == SIZE_MAX)
        {
            for (size_t J = 0U; J < Count; ++J)
            {
                if (strncmp(Envp[J], K, KL) == 0 && Envp[J][KL] == '=')
                {
                    free(Envp[J]);
                    Envp[J] = Envp[Count - 1U];
                    --Count;
                    Envp[Count] = NULL;
                    break;
                }
            }
            free(K);
            continue;
        }
        char* V = palUtf8ToCStrAlloc(EnvValPtrs[I], EnvValLens[I]);
        if (V == NULL)
        {
            free(K);
            posixEnvFree(Envp);
            palSetErr(OutErr, EINVAL);
            return NULL;
        }
        const size_t VL = strlen(V);
        if (KL > SIZE_MAX - 2U || VL > SIZE_MAX - 2U - KL)
        {
            free(K);
            free(V);
            posixEnvFree(Envp);
            palSetErr(OutErr, ENOMEM);
            return NULL;
        }
        char* Pair = (char*)malloc(KL + VL + 2U);
        if (Pair == NULL)
        {
            free(K);
            free(V);
            posixEnvFree(Envp);
            palSetErr(OutErr, ENOMEM);
            return NULL;
        }
        memcpy(Pair, K, KL);
        Pair[KL] = '=';
        memcpy(Pair + KL + 1U, V, VL + 1U);
        bool Replaced = false;
        for (size_t J = 0U; J < Count; ++J)
        {
            if (strncmp(Envp[J], K, KL) == 0 && Envp[J][KL] == '=')
            {
                free(Envp[J]);
                Envp[J] = Pair;
                Replaced = true;
                break;
            }
        }
        free(K);
        free(V);
        if (!Replaced && !posixEnvPush(&Envp, &Count, &Cap, Pair))
        {
            // posixEnvPush already frees Pair on failure.
            posixEnvFree(Envp);
            palSetErr(OutErr, ENOMEM);
            return NULL;
        }
    }
    return Envp;
}

#if !defined(__linux__)
// Serializes pipe()+FD_CLOEXEC against concurrent fork() on platforms without pipe2(O_CLOEXEC).
static InkOsLock PosixForkPipeLock = INK_OS_LOCK_INIT;
#endif

static int posixCreateCloexecPipe(int PipeFds[2])
{
#if defined(__linux__)
    return pipe2(PipeFds, O_CLOEXEC);
#else
    osLockAcquire(&PosixForkPipeLock);
    const int Res = pipe(PipeFds);
    if (Res == 0)
    {
        palSetCloexec(PipeFds[0]);
        palSetCloexec(PipeFds[1]);
    }
    const int SavedErr = Res != 0 ? errno : 0;
    osLockRelease(&PosixForkPipeLock);
    if (Res != 0)
    {
        errno = SavedErr;
    }
    return Res;
#endif
}

// Move a child fd above STDERR_FILENO so dup2 onto 0/1/2 never clobbers it; returns -1 on failure.
static int posixMoveFdAboveStdio(int Fd)
{
    if (Fd < 0 || Fd > STDERR_FILENO)
    {
        return Fd;
    }
    const int Moved = fcntl(Fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    if (Moved < 0)
    {
        return -1;
    }
    close(Fd);
    return Moved;
}

static int posixOpenNoIntr(const char* Path, int Flags)
{
    int Fd = -1;
    do
    {
        Fd = open(Path, Flags);
    } while (Fd < 0 && errno == EINTR);
    return Fd;
}

static int posixDup2NoIntr(int OldFd, int NewFd)
{
    int Res = -1;
    do
    {
        Res = dup2(OldFd, NewFd);
    } while (Res < 0 && errno == EINTR);
    return Res;
}

// Async-signal-safe PATH lookup + execve using a stack buffer (no heap allocation after fork).
static void posixExecWithEnv(const char* Prog, char* const* Argv, char* const* Envp)
{
    if (strchr(Prog, '/') != NULL)
    {
        execve(Prog, Argv, Envp);
        return;
    }
    const char* PathVal = NULL;
    for (size_t I = 0U; Envp != NULL && Envp[I] != NULL; ++I)
    {
        if (strncmp(Envp[I], "PATH=", 5U) == 0)
        {
            PathVal = Envp[I] + 5;
            break;
        }
    }
    if (PathVal == NULL)
    {
        PathVal = "/usr/bin:/bin";
    }
    if (PathVal[0] == '\0')
    {
        // Explicit empty PATH="" must never execute binaries from the current working directory.
        errno = ENOENT;
        return;
    }
    const size_t ProgLen = strlen(Prog);
    int SavedErr = ENOENT;
    const char* P = PathVal;
    char Candidate[4096];
    for (;;)
    {
        const char* Colon = strchr(P, ':');
        const size_t DirLen = Colon != NULL ? (size_t)(Colon - P) : strlen(P);
        if (DirLen == 0U)
        {
            if (ProgLen + 2U < sizeof(Candidate))
            {
                Candidate[0] = '.';
                Candidate[1] = '/';
                memcpy(Candidate + 2U, Prog, ProgLen + 1U);
                execve(Candidate, Argv, Envp);
                if (errno != ENOENT && errno != ENOTDIR)
                {
                    SavedErr = errno;
                }
            }
        }
        else if (DirLen + 1U + ProgLen + 1U <= sizeof(Candidate))
        {
            memcpy(Candidate, P, DirLen);
            size_t Pos = DirLen;
            if (Candidate[Pos - 1U] != '/')
            {
                Candidate[Pos++] = '/';
            }
            memcpy(Candidate + Pos, Prog, ProgLen + 1U);
            execve(Candidate, Argv, Envp);
            if (errno != ENOENT && errno != ENOTDIR)
            {
                SavedErr = errno;
            }
        }
        if (Colon == NULL)
        {
            break;
        }
        P = Colon + 1;
    }
    errno = SavedErr;
}
#endif

void* __ink_proc_spawn(const uint8_t* ProgPtr, size_t ProgLen, const uint8_t* const* ArgPtrs, const size_t* ArgLens, size_t ArgCount, const uint8_t* CwdPtr, size_t CwdLen, const uint8_t* const* EnvKeyPtrs, const size_t* EnvKeyLens, const uint8_t* const* EnvValPtrs, const size_t* EnvValLens, size_t EnvCount, uint8_t ClearEnv, uint32_t StdinMode, uint32_t StdoutMode, uint32_t StderrMode, int64_t* OutStdin, int64_t* OutStdout, int64_t* OutStderr, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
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
    if (ProgPtr == NULL || ProgLen == 0U || (ArgCount > 0U && (ArgPtrs == NULL || ArgLens == NULL)) || (EnvCount > 0U && (EnvKeyPtrs == NULL || EnvKeyLens == NULL || EnvValPtrs == NULL || EnvValLens == NULL)) || (CwdLen > 0U && CwdPtr == NULL) || StdinMode > INK_STDIO_PIPED || StdoutMode > INK_STDIO_PIPED || StderrMode > INK_STDIO_PIPED)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
#if defined(_WIN32)
    wchar_t* ProgW = palUtf8ToWideAlloc(ProgPtr, ProgLen);
    if (ProgW == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }

    wchar_t* EnvBlock = NULL;
    if (ClearEnv != 0U || EnvCount > 0U)
    {
        int32_t EnvErr = 0;
        EnvBlock = buildWinEnvBlock(ClearEnv, EnvKeyPtrs, EnvKeyLens, EnvValPtrs, EnvValLens, EnvCount, &EnvErr);
        if (EnvBlock == NULL)
        {
            free(ProgW);
            palSetErr(OutErr, EnvErr != 0 ? EnvErr : INK_OS_ENOMEM);
            return NULL;
        }
    }

    wchar_t* ResolvedAppW = NULL;
    if (EnvBlock != NULL && wcschr(ProgW, L'\\') == NULL && wcschr(ProgW, L'/') == NULL && wcschr(ProgW, L':') == NULL)
    {
        ResolvedAppW = winResolveInCustomPath(ProgW, EnvBlock);
        if (ResolvedAppW == NULL)
        {
            free(ProgW);
            free(EnvBlock);
            palSetErr(OutErr, (int32_t)ERROR_FILE_NOT_FOUND);
            return NULL;
        }
    }
    const bool IsBatch = winIsBatchScriptPath(ResolvedAppW != NULL ? ResolvedAppW : ProgW);

    PalWideBuf CmdBuf = {NULL, 0U, 0U};
    bool CmdOk = appendWinProgramArg(&CmdBuf, ResolvedAppW != NULL ? ResolvedAppW : ProgW);
    free(ProgW);
    if (!CmdOk)
    {
        palWideBufFree(&CmdBuf);
        free(ResolvedAppW);
        free(EnvBlock);
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    for (size_t I = 0U; I < ArgCount && CmdOk; ++I)
    {
        wchar_t* ArgW = palUtf8ToWideAlloc(ArgPtrs[I], ArgLens[I]);
        if (ArgW == NULL)
        {
            palWideBufFree(&CmdBuf);
            free(ResolvedAppW);
            free(EnvBlock);
            palSetErr(OutErr, INK_OS_EINVAL);
            return NULL;
        }
        if (IsBatch && winArgHasBatchInjectionChars(ArgW))
        {
            free(ArgW);
            palWideBufFree(&CmdBuf);
            free(ResolvedAppW);
            free(EnvBlock);
            palSetErr(OutErr, (int32_t)ERROR_INVALID_PARAMETER);
            return NULL;
        }
        CmdOk = appendQuotedWinArg(&CmdBuf, ArgW);
        free(ArgW);
    }
    CmdOk = CmdOk && palWideBufPush(&CmdBuf, L'\0');
    if (!CmdOk)
    {
        palWideBufFree(&CmdBuf);
        free(ResolvedAppW);
        free(EnvBlock);
        palSetErr(OutErr, INK_OS_ENOMEM);
        return NULL;
    }
    if (CmdBuf.Len > 32767U)
    {
        palWideBufFree(&CmdBuf);
        free(ResolvedAppW);
        free(EnvBlock);
        palSetErr(OutErr, (int32_t)ERROR_FILENAME_EXCED_RANGE);
        return NULL;
    }

    wchar_t* CwdW = NULL;
    if (CwdLen > 0U)
    {
        CwdW = palUtf8ToWideAlloc(CwdPtr, CwdLen);
        if (CwdW == NULL)
        {
            palWideBufFree(&CmdBuf);
            free(ResolvedAppW);
            free(EnvBlock);
            palSetErr(OutErr, INK_OS_EINVAL);
            return NULL;
        }
    }

    SECURITY_ATTRIBUTES SaInherit;
    memset(&SaInherit, 0, sizeof(SaInherit));
    SaInherit.nLength = sizeof(SaInherit);
    SaInherit.bInheritHandle = TRUE;

    SECURITY_ATTRIBUTES SaNoInherit;
    memset(&SaNoInherit, 0, sizeof(SaNoInherit));
    SaNoInherit.nLength = sizeof(SaNoInherit);
    SaNoInherit.bInheritHandle = FALSE;

    HANDLE ChildIn = GetStdHandle(STD_INPUT_HANDLE);
    HANDLE ChildOut = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE ChildErr = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE CloseInParent[8] = {NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL};
    size_t CloseCount = 0U;
    HANDLE ParentInWrite = INVALID_HANDLE_VALUE;
    HANDLE ParentOutRead = INVALID_HANDLE_VALUE;
    HANDLE ParentErrRead = INVALID_HANDLE_VALUE;
    DWORD SetupErr = 0U;

    const bool CustomStdio = (StdinMode != INK_STDIO_INHERIT || StdoutMode != INK_STDIO_INHERIT || StderrMode != INK_STDIO_INHERIT);
    const bool AllRedirected = (StdinMode != INK_STDIO_INHERIT && StdoutMode != INK_STDIO_INHERIT && StderrMode != INK_STDIO_INHERIT);
    if (StdinMode == INK_STDIO_NULL)
    {
        ChildIn = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &SaInherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (ChildIn == INVALID_HANDLE_VALUE)
        {
            SetupErr = GetLastError();
            goto win_cleanup_fail;
        }
        CloseInParent[CloseCount++] = ChildIn;
    }
    else if (StdinMode == INK_STDIO_PIPED)
    {
        HANDLE Rd = NULL;
        HANDLE Wr = NULL;
        if (!CreatePipe(&Rd, &Wr, &SaNoInherit, 0))
        {
            SetupErr = GetLastError();
            goto win_cleanup_fail;
        }
        if (!SetHandleInformation(Rd, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
        {
            SetupErr = GetLastError();
            CloseHandle(Rd);
            CloseHandle(Wr);
            goto win_cleanup_fail;
        }
        ChildIn = Rd;
        ParentInWrite = Wr;
        CloseInParent[CloseCount++] = Rd;
    }

    if (StdoutMode == INK_STDIO_NULL)
    {
        ChildOut = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &SaInherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (ChildOut == INVALID_HANDLE_VALUE)
        {
            SetupErr = GetLastError();
            goto win_cleanup_fail;
        }
        CloseInParent[CloseCount++] = ChildOut;
    }
    else if (StdoutMode == INK_STDIO_PIPED)
    {
        HANDLE Rd = NULL;
        HANDLE Wr = NULL;
        if (!CreatePipe(&Rd, &Wr, &SaNoInherit, 0))
        {
            SetupErr = GetLastError();
            goto win_cleanup_fail;
        }
        if (!SetHandleInformation(Wr, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
        {
            SetupErr = GetLastError();
            CloseHandle(Rd);
            CloseHandle(Wr);
            goto win_cleanup_fail;
        }
        ChildOut = Wr;
        ParentOutRead = Rd;
        CloseInParent[CloseCount++] = Wr;
    }

    if (StderrMode == INK_STDIO_NULL)
    {
        ChildErr = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &SaInherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (ChildErr == INVALID_HANDLE_VALUE)
        {
            SetupErr = GetLastError();
            goto win_cleanup_fail;
        }
        CloseInParent[CloseCount++] = ChildErr;
    }
    else if (StderrMode == INK_STDIO_PIPED)
    {
        HANDLE Rd = NULL;
        HANDLE Wr = NULL;
        if (!CreatePipe(&Rd, &Wr, &SaNoInherit, 0))
        {
            SetupErr = GetLastError();
            goto win_cleanup_fail;
        }
        if (!SetHandleInformation(Wr, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
        {
            SetupErr = GetLastError();
            CloseHandle(Rd);
            CloseHandle(Wr);
            goto win_cleanup_fail;
        }
        ChildErr = Wr;
        ParentErrRead = Rd;
        CloseInParent[CloseCount++] = Wr;
    }

    STARTUPINFOEXW SiEx;
    memset(&SiEx, 0, sizeof(SiEx));
    SiEx.StartupInfo.cb = sizeof(SiEx.StartupInfo);
    LPPROC_THREAD_ATTRIBUTE_LIST AttrList = NULL;
    HANDLE InheritHandles[3];
    size_t InheritCount = 0U;
    DWORD Flags = CREATE_UNICODE_ENVIRONMENT;
    if (CustomStdio)
    {
        // Ensure inherited standard handles are actually marked inheritable before adding to HANDLE_LIST.
        HANDLE* StdSlots[3] = {&ChildIn, &ChildOut, &ChildErr};
        const uint32_t StdModes[3] = {StdinMode, StdoutMode, StderrMode};
        for (size_t I = 0U; I < 3U; ++I)
        {
            HANDLE H = *StdSlots[I];
            if (H == NULL || H == INVALID_HANDLE_VALUE)
            {
                continue;
            }
            DWORD HFlags = 0U;
            if (!GetHandleInformation(H, &HFlags))
            {
                continue;
            }
            if ((HFlags & HANDLE_FLAG_INHERIT) == 0U && StdModes[I] == INK_STDIO_INHERIT)
            {
                HANDLE DupH = NULL;
                if (DuplicateHandle(GetCurrentProcess(), H, GetCurrentProcess(), &DupH, 0U, TRUE, DUPLICATE_SAME_ACCESS))
                {
                    *StdSlots[I] = DupH;
                    CloseInParent[CloseCount++] = DupH;
                    H = DupH;
                    HFlags |= HANDLE_FLAG_INHERIT;
                }
            }
            if ((HFlags & HANDLE_FLAG_INHERIT) == 0U)
            {
                continue;
            }
            bool Dup = false;
            for (size_t J = 0U; J < InheritCount; ++J)
            {
                if (InheritHandles[J] == H)
                {
                    Dup = true;
                    break;
                }
            }
            if (!Dup)
            {
                InheritHandles[InheritCount++] = H;
            }
        }
        SiEx.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        SiEx.StartupInfo.hStdInput = ChildIn;
        SiEx.StartupInfo.hStdOutput = ChildOut;
        SiEx.StartupInfo.hStdError = ChildErr;
        if (AllRedirected)
        {
            Flags |= CREATE_NO_WINDOW;
        }
        if (InheritCount > 0U)
        {
            SIZE_T AttrSize = 0U;
            (void)InitializeProcThreadAttributeList(NULL, 1U, 0U, &AttrSize);
            if (AttrSize == 0U)
            {
                SetupErr = GetLastError();
                goto win_cleanup_fail;
            }
            AttrList = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(AttrSize);
            if (AttrList == NULL)
            {
                SetupErr = ERROR_OUTOFMEMORY;
                goto win_cleanup_fail;
            }
            if (!InitializeProcThreadAttributeList(AttrList, 1U, 0U, &AttrSize))
            {
                SetupErr = GetLastError();
                free(AttrList);
                AttrList = NULL;
                goto win_cleanup_fail;
            }
            if (!UpdateProcThreadAttribute(AttrList, 0U, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, InheritHandles, InheritCount * sizeof(HANDLE), NULL, NULL))
            {
                SetupErr = GetLastError();
                DeleteProcThreadAttributeList(AttrList);
                free(AttrList);
                AttrList = NULL;
                goto win_cleanup_fail;
            }
            SiEx.StartupInfo.cb = sizeof(SiEx);
            SiEx.lpAttributeList = AttrList;
            Flags |= EXTENDED_STARTUPINFO_PRESENT;
        }
    }
    PROCESS_INFORMATION Pi;
    memset(&Pi, 0, sizeof(Pi));
    const BOOL Ok = CreateProcessW(ResolvedAppW, CmdBuf.Data, NULL, NULL, CustomStdio ? TRUE : FALSE, Flags, EnvBlock, CwdW, &SiEx.StartupInfo, &Pi);
    if (AttrList != NULL)
    {
        DeleteProcThreadAttributeList(AttrList);
        free(AttrList);
        AttrList = NULL;
    }
    if (!Ok)
    {
        SetupErr = GetLastError();
        free(ResolvedAppW);
        goto win_cleanup_fail;
    }

    palWideBufFree(&CmdBuf);
    free(ResolvedAppW);
    free(CwdW);
    free(EnvBlock);
    for (size_t I = 0U; I < CloseCount; ++I)
    {
        if (CloseInParent[I] != NULL && CloseInParent[I] != INVALID_HANDLE_VALUE)
        {
            CloseHandle(CloseInParent[I]);
        }
    }
    CloseHandle(Pi.hThread);

    InkChildProcess* Child = (InkChildProcess*)calloc(1U, sizeof(InkChildProcess));
    if (Child == NULL)
    {
        // Terminate and reap the newly spawned child instead of leaking an orphan process on OOM.
        (void)TerminateProcess(Pi.hProcess, 1U);
        (void)WaitForSingleObject(Pi.hProcess, 5000U);
        CloseHandle(Pi.hProcess);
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
        palSetErr(OutErr, INK_OS_ENOMEM);
        return NULL;
    }
    if (OutStdin != NULL && ParentInWrite != INVALID_HANDLE_VALUE)
    {
        *OutStdin = palHandleToI64(ParentInWrite);
    }
    else if (ParentInWrite != INVALID_HANDLE_VALUE)
    {
        CloseHandle(ParentInWrite);
    }
    if (OutStdout != NULL && ParentOutRead != INVALID_HANDLE_VALUE)
    {
        *OutStdout = palHandleToI64(ParentOutRead);
    }
    else if (ParentOutRead != INVALID_HANDLE_VALUE)
    {
        CloseHandle(ParentOutRead);
    }
    if (OutStderr != NULL && ParentErrRead != INVALID_HANDLE_VALUE)
    {
        *OutStderr = palHandleToI64(ParentErrRead);
    }
    else if (ParentErrRead != INVALID_HANDLE_VALUE)
    {
        CloseHandle(ParentErrRead);
    }
    Child->ProcessHandle = Pi.hProcess;
    Child->Pid = Pi.dwProcessId;
    return Child;

win_cleanup_fail:
    palWideBufFree(&CmdBuf);
    free(CwdW);
    free(EnvBlock);
    for (size_t I = 0U; I < CloseCount; ++I)
    {
        if (CloseInParent[I] != NULL && CloseInParent[I] != INVALID_HANDLE_VALUE)
        {
            CloseHandle(CloseInParent[I]);
        }
    }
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
    palSetErr(OutErr, (int32_t)SetupErr);
    return NULL;
#else
    char* Prog = palUtf8ToCStrAlloc(ProgPtr, ProgLen);
    if (Prog == NULL)
    {
        palSetErr(OutErr, EINVAL);
        return NULL;
    }
    if (ArgCount > SIZE_MAX - 2U)
    {
        free(Prog);
        palSetErr(OutErr, ENOMEM);
        return NULL;
    }
    char** Argv = (char**)calloc(ArgCount + 2U, sizeof(char*));
    if (Argv == NULL)
    {
        free(Prog);
        palSetErr(OutErr, ENOMEM);
        return NULL;
    }
    Argv[0] = Prog;
    for (size_t I = 0U; I < ArgCount; ++I)
    {
        Argv[I + 1U] = palUtf8ToCStrAlloc(ArgPtrs[I], ArgLens[I]);
        if (Argv[I + 1U] == NULL)
        {
            for (size_t J = 0U; J <= I; ++J)
            {
                free(Argv[J]);
            }
            free(Argv);
            palSetErr(OutErr, EINVAL);
            return NULL;
        }
    }
    char* Cwd = NULL;
    if (CwdLen > 0U)
    {
        Cwd = palUtf8ToCStrAlloc(CwdPtr, CwdLen);
        if (Cwd == NULL)
        {
            for (size_t I = 0U; I <= ArgCount; ++I)
            {
                free(Argv[I]);
            }
            free(Argv);
            palSetErr(OutErr, EINVAL);
            return NULL;
        }
    }

    char** OwnedEnvp = NULL;
    char** ExecEnvp = NULL;
    const bool InheritParentEnv = (ClearEnv == 0U && EnvCount == 0U);
    if (!InheritParentEnv)
    {
        int32_t EnvErr = 0;
        OwnedEnvp = buildPosixEnvp(ClearEnv, EnvKeyPtrs, EnvKeyLens, EnvValPtrs, EnvValLens, EnvCount, &EnvErr);
        if (OwnedEnvp == NULL)
        {
            for (size_t I = 0U; I <= ArgCount; ++I)
            {
                free(Argv[I]);
            }
            free(Argv);
            free(Cwd);
            palSetErr(OutErr, EnvErr != 0 ? EnvErr : ENOMEM);
            return NULL;
        }
        ExecEnvp = OwnedEnvp;
    }

    int InPipe[2] = {-1, -1};
    int OutPipe[2] = {-1, -1};
    int ErrPipe[2] = {-1, -1};
    int ExecErrPipe[2] = {-1, -1};
    if (posixCreateCloexecPipe(ExecErrPipe) != 0)
    {
        palSetErr(OutErr, errno);
        goto posix_cleanup_fail;
    }
    if (StdinMode == INK_STDIO_PIPED && posixCreateCloexecPipe(InPipe) != 0)
    {
        palSetErr(OutErr, errno);
        goto posix_cleanup_fail;
    }
    if (StdoutMode == INK_STDIO_PIPED && posixCreateCloexecPipe(OutPipe) != 0)
    {
        palSetErr(OutErr, errno);
        goto posix_cleanup_fail;
    }
    if (StderrMode == INK_STDIO_PIPED && posixCreateCloexecPipe(ErrPipe) != 0)
    {
        palSetErr(OutErr, errno);
        goto posix_cleanup_fail;
    }

    if (InheritParentEnv)
    {
        palEnvLock();
#if defined(__APPLE__)
        ExecEnvp = *_NSGetEnviron();
#else
        ExecEnvp = environ;
#endif
    }
#if !defined(__linux__)
    osLockAcquire(&PosixForkPipeLock);
#endif
    const pid_t Pid = fork();
    const int ForkErrno = Pid < 0 ? errno : 0;
#if !defined(__linux__)
    if (Pid != 0)
    {
        osLockRelease(&PosixForkPipeLock);
    }
#endif
    if (Pid != 0 && InheritParentEnv)
    {
        palEnvUnlock();
    }
    if (Pid < 0)
    {
        palSetErr(OutErr, ForkErrno);
        goto posix_cleanup_fail;
    }
    if (Pid == 0)
    {
        (void)signal(SIGPIPE, SIG_DFL);
        close(ExecErrPipe[0]);
        int ChildErrWr = posixMoveFdAboveStdio(ExecErrPipe[1]);
        if (ChildErrWr < 0)
        {
            const int Err = errno;
            const ssize_t Ignored = write(ExecErrPipe[1], &Err, sizeof(Err));
            (void)Ignored;
            _exit(127);
        }
        int ChildInRd = -1;
        if (StdinMode == INK_STDIO_PIPED)
        {
            ChildInRd = posixMoveFdAboveStdio(InPipe[0]);
            if (ChildInRd < 0)
            {
                const int Err = errno;
                const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
                (void)Ignored;
                _exit(127);
            }
        }
        int ChildOutWr = -1;
        if (StdoutMode == INK_STDIO_PIPED)
        {
            ChildOutWr = posixMoveFdAboveStdio(OutPipe[1]);
            if (ChildOutWr < 0)
            {
                const int Err = errno;
                const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
                (void)Ignored;
                _exit(127);
            }
        }
        int ChildErrPipeWr = -1;
        if (StderrMode == INK_STDIO_PIPED)
        {
            ChildErrPipeWr = posixMoveFdAboveStdio(ErrPipe[1]);
            if (ChildErrPipeWr < 0)
            {
                const int Err = errno;
                const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
                (void)Ignored;
                _exit(127);
            }
        }
        if (InPipe[1] >= 0)
        {
            close(InPipe[1]);
        }
        if (OutPipe[0] >= 0)
        {
            close(OutPipe[0]);
        }
        if (ErrPipe[0] >= 0)
        {
            close(ErrPipe[0]);
        }

        if (StdinMode == INK_STDIO_NULL)
        {
            const int NullFd = posixOpenNoIntr("/dev/null", O_RDONLY);
            if (NullFd < 0 || posixDup2NoIntr(NullFd, STDIN_FILENO) < 0)
            {
                const int Err = errno;
                const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
                (void)Ignored;
                _exit(127);
            }
            if (NullFd != STDIN_FILENO)
            {
                close(NullFd);
            }
        }
        else if (StdinMode == INK_STDIO_PIPED)
        {
            if (posixDup2NoIntr(ChildInRd, STDIN_FILENO) < 0)
            {
                const int Err = errno;
                const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
                (void)Ignored;
                _exit(127);
            }
            if (ChildInRd != STDIN_FILENO)
            {
                close(ChildInRd);
            }
        }

        if (StdoutMode == INK_STDIO_NULL)
        {
            const int NullFd = posixOpenNoIntr("/dev/null", O_WRONLY);
            if (NullFd < 0 || posixDup2NoIntr(NullFd, STDOUT_FILENO) < 0)
            {
                const int Err = errno;
                const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
                (void)Ignored;
                _exit(127);
            }
            if (NullFd != STDOUT_FILENO)
            {
                close(NullFd);
            }
        }
        else if (StdoutMode == INK_STDIO_PIPED)
        {
            if (posixDup2NoIntr(ChildOutWr, STDOUT_FILENO) < 0)
            {
                const int Err = errno;
                const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
                (void)Ignored;
                _exit(127);
            }
            if (ChildOutWr != STDOUT_FILENO)
            {
                close(ChildOutWr);
            }
        }

        if (StderrMode == INK_STDIO_NULL)
        {
            const int NullFd = posixOpenNoIntr("/dev/null", O_WRONLY);
            if (NullFd < 0 || posixDup2NoIntr(NullFd, STDERR_FILENO) < 0)
            {
                const int Err = errno;
                const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
                (void)Ignored;
                _exit(127);
            }
            if (NullFd != STDERR_FILENO)
            {
                close(NullFd);
            }
        }
        else if (StderrMode == INK_STDIO_PIPED)
        {
            if (dup2(ChildErrPipeWr, STDERR_FILENO) < 0)
            {
                const int Err = errno;
                const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
                (void)Ignored;
                _exit(127);
            }
            if (ChildErrPipeWr != STDERR_FILENO)
            {
                close(ChildErrPipeWr);
            }
        }

        if (Cwd != NULL && chdir(Cwd) != 0)
        {
            const int Err = errno;
            const ssize_t Ignored = write(ChildErrWr, &Err, sizeof(Err));
            (void)Ignored;
            _exit(127);
        }

        posixExecWithEnv(Prog, Argv, ExecEnvp);
        const int ExecErr = errno;
        const ssize_t Ignored = write(ChildErrWr, &ExecErr, sizeof(ExecErr));
        (void)Ignored;
        _exit(127);
    }

    close(ExecErrPipe[1]);
    ExecErrPipe[1] = -1;
    if (InPipe[0] >= 0)
    {
        close(InPipe[0]);
        InPipe[0] = -1;
    }
    if (OutPipe[1] >= 0)
    {
        close(OutPipe[1]);
        OutPipe[1] = -1;
    }
    if (ErrPipe[1] >= 0)
    {
        close(ErrPipe[1]);
        ErrPipe[1] = -1;
    }

    int ChildErr = 0;
    size_t ErrTotal = 0U;
    while (ErrTotal < sizeof(ChildErr))
    {
        const ssize_t N = read(ExecErrPipe[0], ((uint8_t*)&ChildErr) + ErrTotal, sizeof(ChildErr) - ErrTotal);
        if (N < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            break;
        }
        if (N == 0)
        {
            break;
        }
        ErrTotal += (size_t)N;
    }
    close(ExecErrPipe[0]);
    ExecErrPipe[0] = -1;

    if (ErrTotal == sizeof(ChildErr))
    {
        int Status = 0;
        while (waitpid(Pid, &Status, 0) < 0 && errno == EINTR)
        {
        }
        palSetErr(OutErr, ChildErr != 0 ? ChildErr : ENOENT);
        goto posix_cleanup_fail;
    }

    InkChildProcess* Child = (InkChildProcess*)calloc(1U, sizeof(InkChildProcess));
    if (Child == NULL)
    {
        (void)kill(Pid, SIGKILL);
        int Status = 0;
        while (waitpid(Pid, &Status, 0) < 0 && errno == EINTR)
        {
        }
        palSetErr(OutErr, ENOMEM);
        goto posix_cleanup_fail;
    }
    if (StdinMode == INK_STDIO_PIPED)
    {
        if (OutStdin != NULL)
        {
            *OutStdin = (int64_t)InPipe[1];
        }
        else
        {
            close(InPipe[1]);
        }
    }
    if (StdoutMode == INK_STDIO_PIPED)
    {
        if (OutStdout != NULL)
        {
            *OutStdout = (int64_t)OutPipe[0];
        }
        else
        {
            close(OutPipe[0]);
        }
    }
    if (StderrMode == INK_STDIO_PIPED)
    {
        if (OutStderr != NULL)
        {
            *OutStderr = (int64_t)ErrPipe[0];
        }
        else
        {
            close(ErrPipe[0]);
        }
    }
    for (size_t I = 0U; I <= ArgCount; ++I)
    {
        free(Argv[I]);
    }
    free(Argv);
    free(Cwd);
    posixEnvFree(OwnedEnvp);
    Child->Pid = Pid;
    return Child;

posix_cleanup_fail:
    if (ExecErrPipe[0] >= 0)
    {
        close(ExecErrPipe[0]);
    }
    if (ExecErrPipe[1] >= 0)
    {
        close(ExecErrPipe[1]);
    }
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
    posixEnvFree(OwnedEnvp);
    return NULL;
#endif
}

uint32_t __ink_proc_child_id(void* ChildRaw)
{
    return ChildRaw != NULL ? (uint32_t)((InkChildProcess*)ChildRaw)->Pid : 0U;
}

int32_t __ink_proc_child_wait(void* ChildRaw, int32_t* OutCode, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (ChildRaw == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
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
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    DWORD Code = 0U;
    if (!GetExitCodeProcess(Child->ProcessHandle, &Code))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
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
        palSetErr(OutErr, errno);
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
    palSetErr(OutErr, 0);
    if (OutDone != NULL)
    {
        *OutDone = 0U;
    }
    if (ChildRaw == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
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
        palSetErr(OutErr, (int32_t)GetLastError());
        return -1;
    }
    DWORD Code = 0U;
    if (!GetExitCodeProcess(Child->ProcessHandle, &Code))
    {
        palSetErr(OutErr, (int32_t)GetLastError());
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
    pid_t Res = 0;
    do
    {
        Res = waitpid(Child->Pid, &Status, WNOHANG);
    } while (Res < 0 && errno == EINTR);
    if (Res == 0)
    {
        return 0;
    }
    if (Res < 0)
    {
        palSetErr(OutErr, errno);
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
    palSetErr(OutErr, 0);
    if (ChildRaw == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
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
        const DWORD Err = GetLastError();
        // Match POSIX kill() on an already-exited but unreaped child process.
        if (WaitForSingleObject(Child->ProcessHandle, 0) == WAIT_OBJECT_0)
        {
            return 0;
        }
        palSetErr(OutErr, (int32_t)Err);
        return -1;
    }
    return 0;
#else
    if (kill(Child->Pid, SIGKILL) != 0)
    {
        palSetErr(OutErr, errno);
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

#if defined(_WIN32)
typedef struct WinPipeDrainArgs
{
        HANDLE Handle;
        uint32_t Which;
        void (*OnData)(void*, uint32_t, const uint8_t*, size_t);
        void* Ctx;
        InkOsLock* CallbackLock;
        int32_t Err;
} WinPipeDrainArgs;

static void drainSingleWinPipe(WinPipeDrainArgs* A)
{
    uint8_t Buf[8192];
    for (;;)
    {
        int32_t ReadErr = 0;
        const ptrdiff_t N = palReadWinHandle(A->Handle, Buf, sizeof(Buf), &ReadErr);
        if (N < 0)
        {
            A->Err = ReadErr;
            return;
        }
        if (N == 0)
        {
            return;
        }
        if (A->OnData != NULL)
        {
            if (A->CallbackLock != NULL)
            {
                osLockAcquire(A->CallbackLock);
                A->OnData(A->Ctx, A->Which, Buf, (size_t)N);
                osLockRelease(A->CallbackLock);
            }
            else
            {
                A->OnData(A->Ctx, A->Which, Buf, (size_t)N);
            }
        }
    }
}

static INK_OS_THREAD_RETURN winPipeDrainThread(INK_OS_THREAD_ARG Raw)
{
    drainSingleWinPipe((WinPipeDrainArgs*)Raw);
    return INK_OS_THREAD_RETVAL;
}
#endif

int32_t __ink_proc_drain_pipes(int64_t H1, int64_t H2, void (*OnData)(void* Ctx, uint32_t Which, const uint8_t* Data, size_t Len), void* Ctx, int32_t* OutErr)
{
    palSetErr(OutErr, 0);
    if (H1 < 0 && H2 < 0)
    {
        return 0;
    }
#if defined(_WIN32)
    if (H1 >= 0 && H2 >= 0)
    {
        InkOsLock CbLock;
        osLockInit(&CbLock);
        WinPipeDrainArgs A1 = {palI64ToHandle(H1), 0U, OnData, Ctx, &CbLock, 0};
        WinPipeDrainArgs A2 = {palI64ToHandle(H2), 1U, OnData, Ctx, &CbLock, 0};
        InkOsThread Helper;
        const int32_t SpawnErr = osThreadCreate(&Helper, winPipeDrainThread, &A2);
        if (SpawnErr != 0)
        {
            osLockDestroy(&CbLock);
            palSetErr(OutErr, SpawnErr);
            return -1;
        }
        drainSingleWinPipe(&A1);
        (void)osThreadJoin(Helper);
        osLockDestroy(&CbLock);
        if (A1.Err != 0)
        {
            palSetErr(OutErr, A1.Err);
            return -1;
        }
        if (A2.Err != 0)
        {
            palSetErr(OutErr, A2.Err);
            return -1;
        }
        return 0;
    }
    WinPipeDrainArgs Single = {palI64ToHandle(H1 >= 0 ? H1 : H2), H1 >= 0 ? 0U : 1U, OnData, Ctx, NULL, 0};
    drainSingleWinPipe(&Single);
    if (Single.Err != 0)
    {
        palSetErr(OutErr, Single.Err);
        return -1;
    }
    return 0;
#else
    struct pollfd Pfds[2];
    uint32_t Which[2];
    nfds_t Count = 0U;
    if (H1 >= 0)
    {
        const int Fd1 = palI64ToPosixFd(H1);
        if (Fd1 < 0)
        {
            palSetErr(OutErr, INK_OS_EBADF);
            return -1;
        }
        Pfds[Count].fd = Fd1;
        Pfds[Count].events = POLLIN;
        Pfds[Count].revents = 0;
        Which[Count] = 0U;
        ++Count;
    }
    if (H2 >= 0)
    {
        const int Fd2 = palI64ToPosixFd(H2);
        if (Fd2 < 0)
        {
            palSetErr(OutErr, INK_OS_EBADF);
            return -1;
        }
        Pfds[Count].fd = Fd2;
        Pfds[Count].events = POLLIN;
        Pfds[Count].revents = 0;
        Which[Count] = 1U;
        ++Count;
    }

    uint8_t Buf[8192];
    nfds_t OpenCount = Count;
    while (OpenCount > 0U)
    {
        const int Rc = poll(Pfds, Count, -1);
        if (Rc < 0)
        {
            if (errno == EINTR)
            {
                continue;
            }
            palSetErr(OutErr, errno);
            return -1;
        }
        for (nfds_t I = 0U; I < Count; ++I)
        {
            if (Pfds[I].fd < 0 || Pfds[I].revents == 0)
            {
                continue;
            }
            if ((Pfds[I].revents & (POLLIN | POLLHUP)) != 0)
            {
                int32_t ReadErr = 0;
                const ptrdiff_t N = palReadPosixFd(Pfds[I].fd, Buf, sizeof(Buf), &ReadErr);
                if (N < 0)
                {
                    palSetErr(OutErr, ReadErr);
                    return -1;
                }
                if (N == 0)
                {
                    Pfds[I].fd = -1;
                    --OpenCount;
                }
                else if (OnData != NULL)
                {
                    OnData(Ctx, Which[I], Buf, (size_t)N);
                }
            }
            else if ((Pfds[I].revents & (POLLERR | POLLNVAL)) != 0)
            {
                palSetErr(OutErr, (Pfds[I].revents & POLLNVAL) != 0 ? EBADF : EIO);
                return -1;
            }
        }
    }
    return 0;
#endif
}

static InkOsLock CtrlCLock = INK_OS_LOCK_INIT;
#if defined(_WIN32)
static InkOsLock CtrlCRegLock = INK_OS_LOCK_INIT;
static void (*CtrlCHandlerFn)(void*) = NULL;
static void* CtrlCHandlerData = NULL;
static bool CtrlCRegistered = false;

static BOOL WINAPI winCtrlCHandler(DWORD CtrlType)
{
    if (CtrlType != CTRL_C_EVENT && CtrlType != CTRL_BREAK_EVENT)
    {
        return FALSE;
    }
    osLockAcquire(&CtrlCLock);
    void (*Fn)(void*) = CtrlCHandlerFn;
    void* Data = CtrlCHandlerData;
    osLockRelease(&CtrlCLock);
    if (Fn != NULL)
    {
        Fn(Data);
        return TRUE;
    }
    return FALSE;
}
#else
typedef struct InkPosixCtrlCRecord
{
        void (*Fn)(void*);
        void* Data;
} InkPosixCtrlCRecord;

enum
{
    INK_POSIX_CTRLC_RING_SIZE = 64U,
};

static InkPosixCtrlCRecord CtrlCRecordRing[INK_POSIX_CTRLC_RING_SIZE];
static size_t CtrlCRingNext = 0U;
static _Atomic(uintptr_t) CtrlCRecordAtomic = 0U;

static void posixSigIntHandler(int Sig)
{
    (void)Sig;
    const int SavedErrno = errno;
    const InkPosixCtrlCRecord* Rec = (const InkPosixCtrlCRecord*)atomic_load_explicit(&CtrlCRecordAtomic, memory_order_acquire);
    if (Rec != NULL && Rec->Fn != NULL)
    {
        Rec->Fn(Rec->Data);
    }
    errno = SavedErrno;
}
#endif

bool __ink_proc_set_ctrlc_handler(void (*Handler)(void*), void* UserData)
{
    bool Ok = true;
#if defined(_WIN32)
    // Serialize SetConsoleCtrlHandler registration on CtrlCRegLock (never acquired by winCtrlCHandler)
    // while updating handler pointers under CtrlCLock to prevent both duplicate registration and AB-BA deadlock.
    osLockAcquire(&CtrlCRegLock);
    osLockAcquire(&CtrlCLock);
    if (Handler != NULL && !CtrlCRegistered)
    {
        CtrlCHandlerFn = Handler;
        CtrlCHandlerData = UserData;
        osLockRelease(&CtrlCLock);
        Ok = SetConsoleCtrlHandler(winCtrlCHandler, TRUE) != 0;
        osLockAcquire(&CtrlCLock);
        if (Ok)
        {
            CtrlCRegistered = true;
        }
        else
        {
            CtrlCHandlerFn = NULL;
            CtrlCHandlerData = NULL;
        }
        osLockRelease(&CtrlCLock);
        osLockRelease(&CtrlCRegLock);
        return Ok;
    }
    if (Handler == NULL && CtrlCRegistered)
    {
        CtrlCHandlerFn = NULL;
        CtrlCHandlerData = NULL;
        CtrlCRegistered = false;
        osLockRelease(&CtrlCLock);
        Ok = SetConsoleCtrlHandler(winCtrlCHandler, FALSE) != 0;
        if (!Ok)
        {
            osLockAcquire(&CtrlCLock);
            CtrlCRegistered = true;
            osLockRelease(&CtrlCLock);
        }
        osLockRelease(&CtrlCRegLock);
        return Ok;
    }
    CtrlCHandlerFn = Handler;
    CtrlCHandlerData = UserData;
    osLockRelease(&CtrlCLock);
    osLockRelease(&CtrlCRegLock);
    return Ok;
#else
    osLockAcquire(&CtrlCLock);
    if (Handler == NULL)
    {
        struct sigaction Sa;
        memset(&Sa, 0, sizeof(Sa));
        sigemptyset(&Sa.sa_mask);
        Sa.sa_flags = SA_RESTART;
        Sa.sa_handler = SIG_DFL;
        Ok = sigaction(SIGINT, &Sa, NULL) == 0;
        atomic_store_explicit(&CtrlCRecordAtomic, 0U, memory_order_release);
    }
    else
    {
        InkPosixCtrlCRecord* Rec = &CtrlCRecordRing[CtrlCRingNext++ & (INK_POSIX_CTRLC_RING_SIZE - 1U)];
        Rec->Fn = Handler;
        Rec->Data = UserData;
        // Publish immutable (Fn, Data) pair via a single atomic pointer to prevent torn pairs in SIGINT.
        atomic_store_explicit(&CtrlCRecordAtomic, (uintptr_t)Rec, memory_order_release);
        struct sigaction Sa;
        memset(&Sa, 0, sizeof(Sa));
        sigemptyset(&Sa.sa_mask);
        Sa.sa_flags = SA_RESTART;
        Sa.sa_handler = posixSigIntHandler;
        Ok = sigaction(SIGINT, &Sa, NULL) == 0;
    }
    osLockRelease(&CtrlCLock);
    return Ok;
#endif
}
