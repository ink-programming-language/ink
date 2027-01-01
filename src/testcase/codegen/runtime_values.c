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

static void storeInlineString(InkString* Out, const uint8_t* Bytes, size_t Length)
{
    memset(Out, 0, sizeof(*Out));
    if (Length > 0U)
    {
        memcpy(Out, Bytes, Length);
    }
    Out->TaggedLen |= INK_INLINE_TAG | (Length << INK_INLINE_LEN_SHIFT);
}

void __ink_string_copy(InkString* Out, const InkString* Source)
{
    if ((Source->TaggedLen & INK_TAG_MASK) != 0U)
    {
        *Out = *Source;
        return;
    }
    const size_t Length = Source->TaggedLen & INK_LEN_MASK;
    uint8_t* Bytes = allocateString(Length);
    memcpy(Bytes, Source->Ptr, Length);
    Out->Ptr = Bytes;
    Out->TaggedLen = Length;
}

void __ink_string_concat(InkString* Out, const InkString* Left, const InkString* Right)
{
    const size_t LeftLen = inkTestStringLen(Left);
    const size_t RightLen = inkTestStringLen(Right);
    const uint8_t* LeftPtr = inkTestStringData(Left);
    const uint8_t* RightPtr = inkTestStringData(Right);
    if (RightLen > INK_LEN_MASK - LeftLen)
    {
        __ink_trap(InkTrapOutOfMemory);
    }
    const size_t Length = LeftLen + RightLen;
    if (Length == 0U)
    {
        static const uint8_t Empty[] = {0U};
        Out->Ptr = Empty;
        Out->TaggedLen = INK_STATIC_TAG;
        return;
    }
    if (Length <= INK_INLINE_MAX)
    {
        uint8_t Buf[sizeof(InkString)];
        if (LeftLen > 0U)
        {
            memcpy(Buf, LeftPtr, LeftLen);
        }
        if (RightLen > 0U)
        {
            memcpy(Buf + LeftLen, RightPtr, RightLen);
        }
        storeInlineString(Out, Buf, Length);
        return;
    }
    uint8_t* Bytes = allocateString(Length);
    if (LeftLen > 0U)
    {
        memcpy(Bytes, LeftPtr, LeftLen);
    }
    if (RightLen > 0U)
    {
        memcpy(Bytes + LeftLen, RightPtr, RightLen);
    }
    Out->Ptr = Bytes;
    Out->TaggedLen = Length;
}

void __ink_string_from_utf8(InkString* Out, const uint8_t* Ptr, size_t Length)
{
    if (Length == 0U)
    {
        static const uint8_t Empty[] = {0U};
        Out->Ptr = Empty;
        Out->TaggedLen = INK_STATIC_TAG;
        return;
    }
    if (Ptr == NULL)
    {
        __ink_trap(InkTrapNullDeref);
    }
    if (Length > INK_LEN_MASK)
    {
        __ink_trap(InkTrapOutOfMemory);
    }
    if (Length <= INK_INLINE_MAX)
    {
        storeInlineString(Out, Ptr, Length);
        return;
    }
    uint8_t* Bytes = allocateString(Length);
    memcpy(Bytes, Ptr, Length);
    Out->Ptr = Bytes;
    Out->TaggedLen = Length;
}

void __ink_string_free(const InkString* Value)
{
    if ((Value->TaggedLen & INK_TAG_MASK) == 0U)
    {
        __ink_heap_free((void*)Value->Ptr, (Value->TaggedLen & INK_LEN_MASK) + 1U, 1U);
    }
}
