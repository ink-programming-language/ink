#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

typedef struct InkDbgHelpSymbolInfo
{
        ULONG SizeOfStruct;
        ULONG TypeIndex;
        ULONG64 Reserved[2];
        ULONG Index;
        ULONG Size;
        ULONG64 ModBase;
        ULONG Flags;
        ULONG64 Value;
        ULONG64 Address;
        ULONG Register;
        ULONG Scope;
        ULONG Tag;
        ULONG NameLen;
        ULONG MaxNameLen;
        CHAR Name[1];
} InkDbgHelpSymbolInfo;

typedef struct InkDbgHelpLine64
{
        DWORD SizeOfStruct;
        PVOID Key;
        DWORD LineNumber;
        PCHAR FileName;
        DWORD64 Address;
} InkDbgHelpLine64;

typedef BOOL(WINAPI* InkSymInitializeFn)(HANDLE, PCSTR, BOOL);
typedef DWORD(WINAPI* InkSymSetOptionsFn)(DWORD);
typedef BOOL(WINAPI* InkSymFromAddrFn)(HANDLE, DWORD64, PDWORD64, InkDbgHelpSymbolInfo*);
typedef BOOL(WINAPI* InkSymGetLineFromAddr64Fn)(HANDLE, DWORD64, PDWORD, InkDbgHelpLine64*);

static InkOsLock DbgHelpLock = INK_OS_LOCK_INIT;
static bool DbgHelpInitAttempted = false;
static bool DbgHelpReady = false;
static InkSymFromAddrFn DbgSymFromAddr = NULL;
static InkSymGetLineFromAddr64Fn DbgSymGetLineFromAddr64 = NULL;

static void ensureDbgHelpLocked(void)
{
    if (DbgHelpInitAttempted)
    {
        return;
    }
    DbgHelpInitAttempted = true;
    HMODULE Mod = LoadLibraryW(L"dbghelp.dll");
    if (Mod == NULL)
    {
        return;
    }
    InkSymInitializeFn InitFn = (InkSymInitializeFn)(void*)GetProcAddress(Mod, "SymInitialize");
    InkSymSetOptionsFn SetOptFn = (InkSymSetOptionsFn)(void*)GetProcAddress(Mod, "SymSetOptions");
    DbgSymFromAddr = (InkSymFromAddrFn)(void*)GetProcAddress(Mod, "SymFromAddr");
    DbgSymGetLineFromAddr64 = (InkSymGetLineFromAddr64Fn)(void*)GetProcAddress(Mod, "SymGetLineFromAddr64");
    if (InitFn == NULL || DbgSymFromAddr == NULL)
    {
        return;
    }
    if (SetOptFn != NULL)
    {
        // SYMOPT_UNDNAME (0x02) | SYMOPT_DEFERRED_LOADS (0x04) | SYMOPT_LOAD_LINES (0x10)
        SetOptFn(0x16U);
    }
    if (InitFn(GetCurrentProcess(), NULL, TRUE))
    {
        DbgHelpReady = true;
    }
}
#else
#if defined(__APPLE__) || defined(__GLIBC__)
#include <execinfo.h>
#define INK_HAS_EXECINFO 1
#else
#define INK_HAS_EXECINFO 0
#endif
#include <dlfcn.h>
#endif

typedef void (*InkPanicHookFn)(const uint8_t*, size_t, const uint8_t*, size_t, uint32_t, void*);

static InkOsLock PanicHookLock = INK_OS_LOCK_INIT;
static InkPanicHookFn CurrentPanicHook = NULL;
static void* CurrentPanicHookData = NULL;

void __ink_set_panic_hook(void (*Hook)(const uint8_t*, size_t, const uint8_t*, size_t, uint32_t, void*), void* UserData)
{
    osLockAcquire(&PanicHookLock);
    CurrentPanicHook = Hook;
    CurrentPanicHookData = UserData;
    osLockRelease(&PanicHookLock);
}

static void writeStderrBytes(const uint8_t* Data, size_t Len)
{
    size_t Off = 0U;
    while (Off < Len)
    {
        int32_t Err = 0;
        const ptrdiff_t Written = __ink_io_stderr_write(Data + Off, Len - Off, &Err);
        if (Written <= 0)
        {
            break;
        }
        Off += (size_t)Written;
    }
}

static void writeStderrLiteral(const char* Text)
{
    writeStderrBytes((const uint8_t*)Text, strlen(Text));
}

void __ink_panic(const uint8_t* MsgPtr, size_t MsgLen, const uint8_t* FilePtr, size_t FileLen, uint32_t Line)
{
    osLockAcquire(&PanicHookLock);
    InkPanicHookFn Hook = CurrentPanicHook;
    void* UserData = CurrentPanicHookData;
    osLockRelease(&PanicHookLock);

    if (Hook != NULL)
    {
        Hook(MsgPtr, MsgLen, FilePtr, FileLen, Line, UserData);
    }

    writeStderrLiteral("ink panic");
    if (FilePtr != NULL && FileLen > 0U)
    {
        writeStderrLiteral(" at ");
        writeStderrBytes(FilePtr, FileLen);
        writeStderrLiteral(":");
        uint8_t Digits[16];
        size_t Pos = sizeof(Digits);
        uint32_t Cur = Line;
        do
        {
            Digits[--Pos] = (uint8_t)('0' + (Cur % 10U));
            Cur /= 10U;
        } while (Cur > 0U && Pos > 0U);
        writeStderrBytes(Digits + Pos, sizeof(Digits) - Pos);
    }
    if (MsgPtr != NULL && MsgLen > 0U)
    {
        writeStderrLiteral(": ");
        writeStderrBytes(MsgPtr, MsgLen);
    }
    writeStderrLiteral("\n");
    int32_t FlushErr = 0;
    (void)__ink_io_stderr_flush(&FlushErr);
    __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
}

size_t __ink_backtrace_capture(uintptr_t* OutFrames, size_t MaxFrames, size_t SkipFrames)
{
    if (OutFrames == NULL || MaxFrames == 0U)
    {
        return 0U;
    }
#if defined(_WIN32)
    const DWORD Skip = (DWORD)(SkipFrames + 1U);
    const DWORD Cap = MaxFrames > 62U ? 62U : (DWORD)MaxFrames;
    void* Raw[64];
    const USHORT Captured = RtlCaptureStackBackTrace(Skip, Cap, Raw, NULL);
    for (USHORT I = 0U; I < Captured; ++I)
    {
        OutFrames[I] = (uintptr_t)Raw[I];
    }
    return (size_t)Captured;
#elif INK_HAS_EXECINFO
    void* Raw[128];
    const size_t TotalSkip = SkipFrames + 1U;
    const size_t Request = MaxFrames + TotalSkip > 128U ? 128U : (MaxFrames + TotalSkip);
    const int Count = backtrace(Raw, (int)Request);
    if (Count <= 0 || (size_t)Count <= TotalSkip)
    {
        return 0U;
    }
    size_t OutCount = (size_t)Count - TotalSkip;
    if (OutCount > MaxFrames)
    {
        OutCount = MaxFrames;
    }
    for (size_t I = 0U; I < OutCount; ++I)
    {
        OutFrames[I] = (uintptr_t)Raw[I + TotalSkip];
    }
    return OutCount;
#else
    (void)SkipFrames;
    return 0U;
#endif
}

bool __ink_backtrace_resolve(uintptr_t Addr, uint8_t* SymBuf, size_t SymCap, size_t* OutSymLen, uint8_t* FileBuf, size_t FileCap, size_t* OutFileLen, uint32_t* OutLine)
{
    if (OutSymLen != NULL)
    {
        *OutSymLen = 0U;
    }
    if (OutFileLen != NULL)
    {
        *OutFileLen = 0U;
    }
    if (OutLine != NULL)
    {
        *OutLine = 0U;
    }
    if (Addr == 0U)
    {
        return false;
    }
#if defined(_WIN32)
    osLockAcquire(&DbgHelpLock);
    ensureDbgHelpLocked();
    if (!DbgHelpReady)
    {
        osLockRelease(&DbgHelpLock);
        return false;
    }
    uint8_t Storage[sizeof(InkDbgHelpSymbolInfo) + 512U];
    memset(Storage, 0, sizeof(Storage));
    InkDbgHelpSymbolInfo* Sym = (InkDbgHelpSymbolInfo*)Storage;
    Sym->SizeOfStruct = (ULONG)sizeof(InkDbgHelpSymbolInfo);
    Sym->MaxNameLen = 511U;
    DWORD64 Disp = 0U;
    bool Resolved = false;
    if (DbgSymFromAddr(GetCurrentProcess(), (DWORD64)Addr, &Disp, Sym))
    {
        Resolved = true;
        const size_t NameLen = strlen(Sym->Name);
        if (OutSymLen != NULL)
        {
            *OutSymLen = NameLen;
        }
        if (SymBuf != NULL && SymCap > 0U)
        {
            const size_t CopyLen = NameLen < SymCap ? NameLen : SymCap;
            memcpy(SymBuf, Sym->Name, CopyLen);
        }
    }
    if (DbgSymGetLineFromAddr64 != NULL)
    {
        InkDbgHelpLine64 LineInfo;
        memset(&LineInfo, 0, sizeof(LineInfo));
        LineInfo.SizeOfStruct = (DWORD)sizeof(InkDbgHelpLine64);
        DWORD LineDisp = 0U;
        if (DbgSymGetLineFromAddr64(GetCurrentProcess(), (DWORD64)Addr, &LineDisp, &LineInfo))
        {
            if (OutLine != NULL)
            {
                *OutLine = (uint32_t)LineInfo.LineNumber;
            }
            if (LineInfo.FileName != NULL)
            {
                const size_t FileLen = strlen(LineInfo.FileName);
                if (OutFileLen != NULL)
                {
                    *OutFileLen = FileLen;
                }
                if (FileBuf != NULL && FileCap > 0U)
                {
                    const size_t CopyLen = FileLen < FileCap ? FileLen : FileCap;
                    memcpy(FileBuf, LineInfo.FileName, CopyLen);
                }
            }
        }
    }
    osLockRelease(&DbgHelpLock);
    return Resolved;
#else
    Dl_info Info;
    if (dladdr((const void*)Addr, &Info) != 0 && Info.dli_sname != NULL)
    {
        const size_t NameLen = strlen(Info.dli_sname);
        if (OutSymLen != NULL)
        {
            *OutSymLen = NameLen;
        }
        if (SymBuf != NULL && SymCap > 0U)
        {
            const size_t CopyLen = NameLen < SymCap ? NameLen : SymCap;
            memcpy(SymBuf, Info.dli_sname, CopyLen);
        }
        if (Info.dli_fname != NULL)
        {
            const size_t FileLen = strlen(Info.dli_fname);
            if (OutFileLen != NULL)
            {
                *OutFileLen = FileLen;
            }
            if (FileBuf != NULL && FileCap > 0U)
            {
                const size_t CopyLen = FileLen < FileCap ? FileLen : FileCap;
                memcpy(FileBuf, Info.dli_fname, CopyLen);
            }
        }
        return true;
    }
    return false;
#endif
}
