#include "ink/runtime/runtime.h"
#include "os_sync.h"
#include "pal_internal.h"
#include "pal_utf.h"

#include <limits.h>
#include <stdalign.h>
#include <stdlib.h>
#include <string.h>

enum
{
    INK_BACKTRACE_MAX_FRAMES = 128U,
    INK_MAX_SYMBOL_NAME_CHARS = 512U,
};

#if defined(_WIN32)
enum
{
    INK_SYMOPT_UNDNAME = 0x00000002U,
    INK_SYMOPT_DEFERRED_LOADS = 0x00000004U,
    INK_SYMOPT_LOAD_LINES = 0x00000010U,
};

// Matches Win32 SYMBOL_INFOW and IMAGEHLP_LINEW64 without requiring static dbghelp.lib linkage.
typedef struct InkDbgHelpSymbolInfoW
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
        WCHAR Name[1];
} InkDbgHelpSymbolInfoW;

typedef struct InkDbgHelpLineW64
{
        DWORD SizeOfStruct;
        PVOID Key;
        DWORD LineNumber;
        PWSTR FileName;
        DWORD64 Address;
} InkDbgHelpLineW64;

_Static_assert(sizeof(InkDbgHelpSymbolInfoW) == 88U, "InkDbgHelpSymbolInfoW size mismatch");
_Static_assert(offsetof(InkDbgHelpSymbolInfoW, Name) == 84U, "InkDbgHelpSymbolInfoW.Name offset mismatch");
_Static_assert(sizeof(InkDbgHelpLineW64) == (sizeof(void*) == 8U ? 40U : 24U), "InkDbgHelpLineW64 size mismatch");

typedef BOOL(WINAPI* InkSymInitializeWFn)(HANDLE, PCWSTR, BOOL);
typedef DWORD(WINAPI* InkSymGetOptionsFn)(void);
typedef DWORD(WINAPI* InkSymSetOptionsFn)(DWORD);
typedef BOOL(WINAPI* InkSymFromAddrWFn)(HANDLE, DWORD64, PDWORD64, InkDbgHelpSymbolInfoW*);
typedef BOOL(WINAPI* InkSymGetLineFromAddrW64Fn)(HANDLE, DWORD64, PDWORD, InkDbgHelpLineW64*);

static InkOsLock DbgHelpLock = INK_OS_LOCK_INIT;
static bool DbgHelpInitAttempted = false;
static bool DbgHelpReady = false;
static InkSymFromAddrWFn DbgSymFromAddrW = NULL;
static InkSymGetLineFromAddrW64Fn DbgSymGetLineFromAddrW64 = NULL;

static void ensureDbgHelpLocked(void)
{
    if (DbgHelpInitAttempted)
    {
        return;
    }
    DbgHelpInitAttempted = true;
    HMODULE Mod = palLoadSystemLibrary(L"dbghelp.dll");
    if (Mod == NULL)
    {
        return;
    }
    InkSymInitializeWFn InitFn = (InkSymInitializeWFn)(void*)GetProcAddress(Mod, "SymInitializeW");
    InkSymGetOptionsFn GetOptFn = (InkSymGetOptionsFn)(void*)GetProcAddress(Mod, "SymGetOptions");
    InkSymSetOptionsFn SetOptFn = (InkSymSetOptionsFn)(void*)GetProcAddress(Mod, "SymSetOptions");
    DbgSymFromAddrW = (InkSymFromAddrWFn)(void*)GetProcAddress(Mod, "SymFromAddrW");
    DbgSymGetLineFromAddrW64 = (InkSymGetLineFromAddrW64Fn)(void*)GetProcAddress(Mod, "SymGetLineFromAddrW64");
    if (InitFn == NULL || DbgSymFromAddrW == NULL)
    {
        DbgSymFromAddrW = NULL;
        DbgSymGetLineFromAddrW64 = NULL;
        FreeLibrary(Mod);
        return;
    }
    if (SetOptFn != NULL)
    {
        const DWORD Existing = GetOptFn != NULL ? GetOptFn() : 0U;
        SetOptFn(Existing | INK_SYMOPT_UNDNAME | INK_SYMOPT_DEFERRED_LOADS | INK_SYMOPT_LOAD_LINES);
    }
    if (InitFn(GetCurrentProcess(), NULL, TRUE))
    {
        DbgHelpReady = true;
    }
    else if (GetLastError() == ERROR_INVALID_PARAMETER)
    {
        // SymInitialize returns ERROR_INVALID_PARAMETER if another component (e.g. ASan/host) already initialized it.
        DbgHelpReady = true;
    }
    else
    {
        DbgSymFromAddrW = NULL;
        DbgSymGetLineFromAddrW64 = NULL;
        FreeLibrary(Mod);
    }
}
#else
#if defined(__APPLE__) || defined(__GLIBC__)
#include <execinfo.h>
#define INK_HAS_EXECINFO 1
#else
#define INK_HAS_EXECINFO 0
#if defined(__GNUC__) || defined(__clang__)
#include <unwind.h>
#define INK_HAS_UNWIND_BACKTRACE 1
#else
#define INK_HAS_UNWIND_BACKTRACE 0
#endif
#endif
#include <dlfcn.h>
#endif

typedef void (*InkPanicHookFn)(const uint8_t*, size_t, const uint8_t*, size_t, uint32_t, void*);

static InkOsLock PanicSerializeLock = INK_OS_LOCK_INIT;
static InkOsLock PanicHookLock = INK_OS_LOCK_INIT;
static InkPanicHookFn CurrentPanicHook = NULL;
static void* CurrentPanicHookData = NULL;
static INK_THREAD_LOCAL bool InPanic = false;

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

static void copyTruncatedUtf8(const uint8_t* Src, size_t SrcLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (OutBuf == NULL || OutCap == 0U || SrcLen == 0U)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return;
    }
    size_t CopyLen = SrcLen;
    if (CopyLen > OutCap)
    {
        CopyLen = OutCap;
        while (CopyLen > 0U && (Src[CopyLen] & 0xC0U) == 0x80U)
        {
            --CopyLen;
        }
    }
    if (CopyLen > 0U)
    {
        memcpy(OutBuf, Src, CopyLen);
    }
    if (OutLen != NULL)
    {
        *OutLen = CopyLen;
    }
}

#if defined(_WIN32)
static void copyWideToTruncatedUtf8(const wchar_t* Wide, size_t WideLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (Wide == NULL || WideLen == 0U || OutBuf == NULL || OutCap == 0U)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return;
    }
    if (WideLen > (size_t)INT32_MAX)
    {
        WideLen = (size_t)INT32_MAX;
    }
    const int CapInt = OutCap > (size_t)INT32_MAX ? INT32_MAX : (int)OutCap;
    const int Direct = WideCharToMultiByte(CP_UTF8, 0, Wide, (int)WideLen, (char*)OutBuf, CapInt, NULL, NULL);
    if (Direct > 0)
    {
        if (OutLen != NULL)
        {
            *OutLen = (size_t)Direct;
        }
        return;
    }
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return;
    }
    const int Needed = WideCharToMultiByte(CP_UTF8, 0, Wide, (int)WideLen, NULL, 0, NULL, NULL);
    if (Needed <= 0)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return;
    }
    uint8_t* Tmp = (uint8_t*)malloc((size_t)Needed);
    if (Tmp == NULL)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return;
    }
    const int Written = WideCharToMultiByte(CP_UTF8, 0, Wide, (int)WideLen, (char*)Tmp, Needed, NULL, NULL);
    if (Written > 0)
    {
        copyTruncatedUtf8(Tmp, (size_t)Written, OutBuf, OutCap, OutLen);
    }
    else if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
    free(Tmp);
}
#endif

static bool isBacktraceEnvEnabled(void)
{
    uint8_t Val[16];
    size_t OutLen = 0U;
    const uint8_t Key[] = "INK_BACKTRACE";
    const int32_t Status = __ink_env_get(Key, sizeof(Key) - 1U, Val, sizeof(Val), &OutLen);
    if (Status != 1 || OutLen == 0U)
    {
        return false;
    }
    if (OutLen == 1U && Val[0] == (uint8_t)'0')
    {
        return false;
    }
    return true;
}

static void writeHexU64(uint64_t Value)
{
    static const char Hex[] = "0123456789abcdef";
    uint8_t Buf[18];
    Buf[0] = (uint8_t)'0';
    Buf[1] = (uint8_t)'x';
    for (size_t I = 0U; I < 16U; ++I)
    {
        Buf[17U - I] = (uint8_t)Hex[Value & 0xFULL];
        Value >>= 4U;
    }
    writeStderrBytes(Buf, sizeof(Buf));
}

static void printPanicBacktraceIfEnabled(void)
{
    if (!isBacktraceEnvEnabled())
    {
        return;
    }
    uintptr_t Frames[64];
    const size_t Count = __ink_backtrace_capture(Frames, 64U, 2U);
    if (Count == 0U)
    {
        return;
    }
    writeStderrLiteral("stack backtrace:\n");
    uint8_t Sym[256];
    uint8_t File[256];
    for (size_t I = 0U; I < Count; ++I)
    {
        size_t SymLen = 0U;
        size_t FileLen = 0U;
        uint32_t LineNo = 0U;
        (void)__ink_backtrace_resolve(Frames[I], Sym, sizeof(Sym), &SymLen, File, sizeof(File), &FileLen, &LineNo);
        writeStderrLiteral("  ");
        writeHexU64((uint64_t)Frames[I]);
        writeStderrLiteral(" ");
        if (SymLen > 0U)
        {
            writeStderrBytes(Sym, SymLen);
        }
        else
        {
            writeStderrLiteral("<unknown>");
        }
        if (FileLen > 0U)
        {
            writeStderrLiteral(" (");
            writeStderrBytes(File, FileLen);
            if (LineNo > 0U)
            {
                uint8_t Digits[16];
                size_t DPos = sizeof(Digits);
                uint32_t L = LineNo;
                do
                {
                    Digits[--DPos] = (uint8_t)('0' + (L % 10U));
                    L /= 10U;
                } while (L > 0U && DPos > 0U);
                writeStderrLiteral(":");
                writeStderrBytes(Digits + DPos, sizeof(Digits) - DPos);
            }
            writeStderrLiteral(")");
        }
        writeStderrLiteral("\n");
    }
}

INK_RUNTIME_NORETURN void __ink_panic(const uint8_t* MsgPtr, size_t MsgLen, const uint8_t* FilePtr, size_t FileLen, uint32_t Line)
{
    // Guard against recursive panics inside a custom panic hook on the same thread.
    if (InPanic)
    {
        writeStderrLiteral("ink panic: recursive panic while processing panic hook\n");
        int32_t FlushErr = 0;
        (void)__ink_io_stdout_flush(&FlushErr);
        (void)__ink_io_stderr_flush(&FlushErr);
        __ink_trap(INK_TRAP_PANIC);
    }
    InPanic = true;

    // Serialize concurrent multi-thread panics so hook execution and diagnostic output complete cleanly before termination.
    osLockAcquire(&PanicSerializeLock);
    int32_t PreFlushErr = 0;
    (void)__ink_io_stdout_flush(&PreFlushErr);

    osLockAcquire(&PanicHookLock);
    InkPanicHookFn Hook = CurrentPanicHook;
    void* UserData = CurrentPanicHookData;
    osLockRelease(&PanicHookLock);

    if (Hook != NULL)
    {
        Hook(MsgPtr, MsgLen, FilePtr, FileLen, Line, UserData);
    }

    // Assemble the panic line in a single stack buffer when it fits to emit atomically in one syscall.
    uint8_t PanicBuf[1024];
    size_t Pos = 0U;
    const char Prefix[] = "ink panic";
    memcpy(PanicBuf + Pos, Prefix, sizeof(Prefix) - 1U);
    Pos += sizeof(Prefix) - 1U;

    uint8_t LineDigits[16];
    size_t LinePos = sizeof(LineDigits);
    uint32_t Cur = Line;
    do
    {
        LineDigits[--LinePos] = (uint8_t)('0' + (Cur % 10U));
        Cur /= 10U;
    } while (Cur > 0U && LinePos > 0U);
    const size_t LineLen = sizeof(LineDigits) - LinePos;

    const bool HasFile = (FilePtr != NULL && FileLen > 0U);
    const bool HasMsg = (MsgPtr != NULL && MsgLen > 0U);
    const size_t NeededExtra = (HasFile ? (4U + FileLen + 1U + LineLen) : 0U) + (HasMsg ? (2U + MsgLen) : 0U) + 1U;
    if (NeededExtra <= sizeof(PanicBuf) - Pos)
    {
        if (HasFile)
        {
            memcpy(PanicBuf + Pos, " at ", 4U);
            Pos += 4U;
            memcpy(PanicBuf + Pos, FilePtr, FileLen);
            Pos += FileLen;
            PanicBuf[Pos++] = (uint8_t)':';
            memcpy(PanicBuf + Pos, LineDigits + LinePos, LineLen);
            Pos += LineLen;
        }
        if (HasMsg)
        {
            PanicBuf[Pos++] = (uint8_t)':';
            PanicBuf[Pos++] = (uint8_t)' ';
            memcpy(PanicBuf + Pos, MsgPtr, MsgLen);
            Pos += MsgLen;
        }
        PanicBuf[Pos++] = (uint8_t)'\n';
        writeStderrBytes(PanicBuf, Pos);
    }
    else
    {
        writeStderrBytes(PanicBuf, Pos);
        if (HasFile)
        {
            writeStderrLiteral(" at ");
            writeStderrBytes(FilePtr, FileLen);
            writeStderrLiteral(":");
            writeStderrBytes(LineDigits + LinePos, LineLen);
        }
        if (HasMsg)
        {
            writeStderrLiteral(": ");
            writeStderrBytes(MsgPtr, MsgLen);
        }
        writeStderrLiteral("\n");
    }
    printPanicBacktraceIfEnabled();
    int32_t FlushErr = 0;
    (void)__ink_io_stdout_flush(&FlushErr);
    (void)__ink_io_stderr_flush(&FlushErr);
    __ink_trap(INK_TRAP_PANIC);
}

#if !defined(_WIN32) && !INK_HAS_EXECINFO && INK_HAS_UNWIND_BACKTRACE
typedef struct InkUnwindCaptureState
{
        uintptr_t* OutFrames;
        size_t MaxFrames;
        size_t SkipRemaining;
        size_t Count;
} InkUnwindCaptureState;

static _Unwind_Reason_Code inkUnwindTraceCallback(struct _Unwind_Context* Ctx, void* Arg)
{
    InkUnwindCaptureState* St = (InkUnwindCaptureState*)Arg;
    const uintptr_t Ip = (uintptr_t)_Unwind_GetIP(Ctx);
    if (Ip == 0U)
    {
        return _URC_END_OF_STACK;
    }
    if (St->SkipRemaining > 0U)
    {
        --St->SkipRemaining;
        return _URC_NO_REASON;
    }
    if (St->Count < St->MaxFrames)
    {
        St->OutFrames[St->Count++] = Ip;
    }
    return St->Count >= St->MaxFrames ? _URC_END_OF_STACK : _URC_NO_REASON;
}
#endif

size_t __ink_backtrace_capture(uintptr_t* OutFrames, size_t MaxFrames, size_t SkipFrames)
{
    if (OutFrames == NULL || MaxFrames == 0U)
    {
        return 0U;
    }
#if defined(_WIN32)
    if (SkipFrames >= (size_t)UINT32_MAX)
    {
        return 0U;
    }
    const DWORD Skip = (DWORD)(SkipFrames + 1U);
    const DWORD Cap = MaxFrames > (size_t)INK_BACKTRACE_MAX_FRAMES ? (DWORD)INK_BACKTRACE_MAX_FRAMES : (DWORD)MaxFrames;
    void* Raw[INK_BACKTRACE_MAX_FRAMES];
    const USHORT Captured = RtlCaptureStackBackTrace(Skip, Cap, Raw, NULL);
    for (USHORT I = 0U; I < Captured; ++I)
    {
        OutFrames[I] = (uintptr_t)Raw[I];
    }
    return (size_t)Captured;
#elif INK_HAS_EXECINFO
    if (SkipFrames >= (size_t)INK_BACKTRACE_MAX_FRAMES - 1U)
    {
        return 0U;
    }
    void* Raw[INK_BACKTRACE_MAX_FRAMES];
    const size_t TotalSkip = SkipFrames + 1U;
    const size_t Available = (size_t)INK_BACKTRACE_MAX_FRAMES - TotalSkip;
    const size_t Request = (MaxFrames > Available ? Available : MaxFrames) + TotalSkip;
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
#elif INK_HAS_UNWIND_BACKTRACE
    InkUnwindCaptureState St;
    St.OutFrames = OutFrames;
    St.MaxFrames = MaxFrames > (size_t)INK_BACKTRACE_MAX_FRAMES ? (size_t)INK_BACKTRACE_MAX_FRAMES : MaxFrames;
    St.SkipRemaining = SkipFrames + 1U;
    St.Count = 0U;
    (void)_Unwind_Backtrace(inkUnwindTraceCallback, &St);
    return St.Count;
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
    // Captured stack frames hold return addresses (instruction after call); subtract 1 so
    // symbol and line lookups target the call site (critical for noreturn calls like __ink_panic).
    const uintptr_t QueryAddr = Addr > 1U ? (Addr - 1U) : Addr;
#if defined(_WIN32)
    osLockAcquire(&DbgHelpLock);
    ensureDbgHelpLocked();
    if (!DbgHelpReady)
    {
        osLockRelease(&DbgHelpLock);
        return false;
    }
    union
    {
            InkDbgHelpSymbolInfoW Sym;
            uint8_t Raw[sizeof(InkDbgHelpSymbolInfoW) + INK_MAX_SYMBOL_NAME_CHARS * sizeof(WCHAR)];
    } SymStorage;
    memset(&SymStorage, 0, sizeof(SymStorage));
    SymStorage.Sym.SizeOfStruct = (ULONG)sizeof(InkDbgHelpSymbolInfoW);
    SymStorage.Sym.MaxNameLen = INK_MAX_SYMBOL_NAME_CHARS;
    DWORD64 Disp = 0U;
    bool Resolved = false;
    if (DbgSymFromAddrW(GetCurrentProcess(), (DWORD64)QueryAddr, &Disp, &SymStorage.Sym))
    {
        Resolved = true;
        // SymFromAddrW reports full untruncated NameLen even when truncated to MaxNameLen - 1.
        const size_t MaxStored = (size_t)INK_MAX_SYMBOL_NAME_CHARS - 1U;
        size_t NameLen = SymStorage.Sym.NameLen > 0U ? (size_t)SymStorage.Sym.NameLen : MaxStored;
        if (NameLen > MaxStored)
        {
            NameLen = MaxStored;
        }
        NameLen = wcsnlen(SymStorage.Sym.Name, NameLen);
        copyWideToTruncatedUtf8(SymStorage.Sym.Name, NameLen, SymBuf, SymCap, OutSymLen);
    }
    if (DbgSymGetLineFromAddrW64 != NULL)
    {
        InkDbgHelpLineW64 LineInfo;
        memset(&LineInfo, 0, sizeof(LineInfo));
        LineInfo.SizeOfStruct = (DWORD)sizeof(InkDbgHelpLineW64);
        DWORD LineDisp = 0U;
        if (DbgSymGetLineFromAddrW64(GetCurrentProcess(), (DWORD64)QueryAddr, &LineDisp, &LineInfo))
        {
            Resolved = true;
            if (OutLine != NULL)
            {
                *OutLine = (uint32_t)LineInfo.LineNumber;
            }
            if (LineInfo.FileName != NULL)
            {
                copyWideToTruncatedUtf8(LineInfo.FileName, wcslen(LineInfo.FileName), FileBuf, FileCap, OutFileLen);
            }
        }
    }
    osLockRelease(&DbgHelpLock);
    return Resolved;
#else
    Dl_info Info;
    if (dladdr((const void*)QueryAddr, &Info) != 0 && (Info.dli_sname != NULL || Info.dli_fname != NULL))
    {
        if (Info.dli_sname != NULL)
        {
            copyTruncatedUtf8((const uint8_t*)Info.dli_sname, strlen(Info.dli_sname), SymBuf, SymCap, OutSymLen);
        }
        else if (Info.dli_fname != NULL)
        {
            // dladdr only provides the binary/shared-object path (not source file/line);
            // expose it as the symbol fallback instead of fabricating a misleading (binary:0) source location.
            copyTruncatedUtf8((const uint8_t*)Info.dli_fname, strlen(Info.dli_fname), SymBuf, SymCap, OutSymLen);
        }
        return true;
    }
    return false;
#endif
}
