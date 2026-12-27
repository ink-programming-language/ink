#include "runtime_values.h"

#include <stdbool.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static SRWLOCK ExitLock = SRWLOCK_INIT;

static void lockExit(void)
{
    AcquireSRWLockExclusive(&ExitLock);
}

static void unlockExit(void)
{
    ReleaseSRWLockExclusive(&ExitLock);
}
#else
#include <stdatomic.h>
static atomic_flag ExitLock = ATOMIC_FLAG_INIT;

static void lockExit(void)
{
    while (atomic_flag_test_and_set_explicit(&ExitLock, memory_order_acquire))
    {
    }
}

static void unlockExit(void)
{
    atomic_flag_clear_explicit(&ExitLock, memory_order_release);
}
#endif

typedef struct ExitEntry
{
        struct ExitEntry* Previous;
        void* Object;
        void (*Drop)(void*);
} ExitEntry;

static ExitEntry* ExitHead;
static bool ExitStarted;

static void runGlobalDestructors(void)
{
    lockExit();
    ExitStarted = true;
    while (ExitHead)
    {
        ExitEntry* Entry = ExitHead;
        ExitHead = Entry->Previous;
        unlockExit();
        Entry->Drop(Entry->Object);
        free(Entry);
        lockExit();
    }
    unlockExit();
}

void __ink_register_global_dtor(void* Object, void (*Drop)(void*))
{
    ExitEntry* Entry = malloc(sizeof(*Entry));
    if (Entry == NULL)
    {
        __ink_trap(InkTrapOutOfMemory);
    }
    lockExit();
    if (ExitStarted || Drop == NULL)
    {
        unlockExit();
        free(Entry);
        __ink_trap(InkTrapContractAssertion);
    }
    if (ExitHead == NULL && atexit(runGlobalDestructors) != 0)
    {
        unlockExit();
        free(Entry);
        __ink_trap(InkTrapOutOfMemory);
    }
    Entry->Previous = ExitHead;
    Entry->Object = Object;
    Entry->Drop = Drop;
    ExitHead = Entry;
    unlockExit();
}

static uint8_t* allocateString(size_t Length)
{
    uint8_t* Bytes = __ink_heap_alloc(Length + 1U, 1U);
    if (Bytes == NULL)
    {
        __ink_trap(InkTrapOutOfMemory);
    }
    Bytes[Length] = 0;
    return Bytes;
}

void __ink_string_copy(InkString* Out, const InkString* Source)
{
    if ((Source->TaggedLen & INK_STATIC_TAG) != 0)
    {
        *Out = *Source;
        return;
    }
    uint8_t* Bytes = allocateString(Source->TaggedLen);
    memcpy(Bytes, Source->Ptr, Source->TaggedLen);
    Out->Ptr = Bytes;
    Out->TaggedLen = Source->TaggedLen;
}

void __ink_string_concat(InkString* Out, const InkString* Left, const InkString* Right)
{
    const size_t LeftLen = Left->TaggedLen & ~INK_STATIC_TAG;
    const size_t RightLen = Right->TaggedLen & ~INK_STATIC_TAG;
    if (RightLen > (INK_STATIC_TAG - 1U) - LeftLen)
    {
        __ink_trap(InkTrapOutOfMemory);
    }
    const size_t Length = LeftLen + RightLen;
    if (Length == 0)
    {
        static const uint8_t Empty[] = {0U};
        Out->Ptr = Empty;
        Out->TaggedLen = INK_STATIC_TAG;
        return;
    }
    uint8_t* Bytes = allocateString(Length);
    memcpy(Bytes, Left->Ptr, LeftLen);
    memcpy(Bytes + LeftLen, Right->Ptr, RightLen);
    Out->Ptr = Bytes;
    Out->TaggedLen = Length;
}

void __ink_string_free(const InkString* Value)
{
    if ((Value->TaggedLen & INK_STATIC_TAG) == 0U)
    {
        __ink_heap_free((void*)Value->Ptr, Value->TaggedLen + 1U, 1U);
    }
}

static void storeStaticOrHeapString(InkString* Out, const char* Text)
{
    const size_t Length = strlen(Text);
    uint8_t* Bytes = allocateString(Length);
    memcpy(Bytes, Text, Length);
    Out->Ptr = Bytes;
    Out->TaggedLen = Length;
}

static void formatDoubleToString(InkString* Out, double Value)
{
    if (isnan(Value))
    {
        storeStaticOrHeapString(Out, "NaN");
        return;
    }
    if (isinf(Value))
    {
        storeStaticOrHeapString(Out, signbit(Value) ? "-inf" : "inf");
        return;
    }
    if (Value == 0.0)
    {
        storeStaticOrHeapString(Out, signbit(Value) ? "-0.0" : "0.0");
        return;
    }
    char Buf[64];
    const int Written = snprintf(Buf, sizeof(Buf), "%.17g", Value);
    if (Written <= 0 || (size_t)Written >= sizeof(Buf))
    {
        storeStaticOrHeapString(Out, "0.0");
        return;
    }
    if (strchr(Buf, '.') == NULL && strchr(Buf, 'e') == NULL && strchr(Buf, 'E') == NULL)
    {
        if ((size_t)Written + 2U < sizeof(Buf))
        {
            Buf[Written] = '.';
            Buf[Written + 1] = '0';
            Buf[Written + 2] = '\0';
        }
    }
    storeStaticOrHeapString(Out, Buf);
}

void __ink_f32_to_string(InkString* Out, float Value)
{
    formatDoubleToString(Out, (double)Value);
}

void __ink_f64_to_string(InkString* Out, double Value)
{
    formatDoubleToString(Out, Value);
}
