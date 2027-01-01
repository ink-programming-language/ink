#include "ink/runtime/runtime.h"

#include <string.h>

static const uint8_t EmptySentinel[] = {0U};

static void storeInlineString(InkString* Out, const uint8_t* Ptr, size_t Length)
{
    uint8_t Raw[sizeof(InkString)];
    memset(Raw, 0, sizeof(Raw));
    if (Length > 0U)
    {
        memcpy(Raw, Ptr, Length);
    }
    Raw[sizeof(InkString) - 1U] = (uint8_t)(0x40U | (uint8_t)Length);
    memcpy(Out, Raw, sizeof(InkString));
}

static void storeInlineConcat(InkString* Out, const uint8_t* LeftPtr, size_t LeftLen, const uint8_t* RightPtr, size_t RightLen)
{
    const size_t TotalLen = LeftLen + RightLen;
    uint8_t Raw[sizeof(InkString)];
    memset(Raw, 0, sizeof(Raw));
    if (LeftLen > 0U)
    {
        memcpy(Raw, LeftPtr, LeftLen);
    }
    if (RightLen > 0U)
    {
        memcpy(Raw + LeftLen, RightPtr, RightLen);
    }
    Raw[sizeof(InkString) - 1U] = (uint8_t)(0x40U | (uint8_t)TotalLen);
    memcpy(Out, Raw, sizeof(InkString));
}

static uint8_t* allocateHeapStringBuffer(size_t Length)
{
    uint8_t* Bytes = (uint8_t*)__ink_heap_alloc(Length + 1U, 1U);
    Bytes[Length] = 0U;
    return Bytes;
}

void __ink_string_copy(InkString* Out, const InkString* Source)
{
    if (Out == NULL || Source == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    if ((Source->tagged_len & INK_STRING_TAG_MASK) != 0U)
    {
        *Out = *Source;
        return;
    }
    const size_t Length = Source->tagged_len;
    if (Length == 0U)
    {
        Out->ptr = EmptySentinel;
        Out->tagged_len = INK_STRING_STATIC_TAG;
        return;
    }
    if (Source->ptr == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    if (Length <= INK_STRING_INLINE_MAX)
    {
        storeInlineString(Out, Source->ptr, Length);
        return;
    }
    uint8_t* Bytes = allocateHeapStringBuffer(Length);
    memcpy(Bytes, Source->ptr, Length);
    Out->ptr = Bytes;
    Out->tagged_len = Length;
}

void __ink_string_concat(InkString* Out, const InkString* Left, const InkString* Right)
{
    if (Out == NULL || Left == NULL || Right == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    const size_t LeftLen = inkStringLen(Left);
    const size_t RightLen = inkStringLen(Right);
    if (RightLen > INK_STRING_LEN_MASK - LeftLen)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    const size_t TotalLen = LeftLen + RightLen;
    if (TotalLen == 0U)
    {
        Out->ptr = EmptySentinel;
        Out->tagged_len = INK_STRING_STATIC_TAG;
        return;
    }
    const uint8_t* LeftPtr = inkStringData(Left);
    const uint8_t* RightPtr = inkStringData(Right);
    if ((LeftLen > 0U && LeftPtr == NULL) || (RightLen > 0U && RightPtr == NULL))
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    if (TotalLen <= INK_STRING_INLINE_MAX)
    {
        InkString Result;
        storeInlineConcat(&Result, LeftPtr, LeftLen, RightPtr, RightLen);
        *Out = Result;
        return;
    }
    uint8_t* Bytes = allocateHeapStringBuffer(TotalLen);
    if (LeftLen > 0U)
    {
        memcpy(Bytes, LeftPtr, LeftLen);
    }
    if (RightLen > 0U)
    {
        memcpy(Bytes + LeftLen, RightPtr, RightLen);
    }
    Out->ptr = Bytes;
    Out->tagged_len = TotalLen;
}

void __ink_string_from_utf8(InkString* Out, const uint8_t* Ptr, size_t Length)
{
    if (Out == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    if (Length == 0U)
    {
        Out->ptr = EmptySentinel;
        Out->tagged_len = INK_STRING_STATIC_TAG;
        return;
    }
    if (Ptr == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    if (Length > INK_STRING_LEN_MASK)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    if (Length <= INK_STRING_INLINE_MAX)
    {
        storeInlineString(Out, Ptr, Length);
        return;
    }
    uint8_t* Bytes = allocateHeapStringBuffer(Length);
    memcpy(Bytes, Ptr, Length);
    Out->ptr = Bytes;
    Out->tagged_len = Length;
}

void __ink_string_free(const InkString* Value)
{
    if (Value == NULL)
    {
        return;
    }
    if ((Value->tagged_len & INK_STRING_TAG_MASK) == 0U && Value->ptr != NULL)
    {
        __ink_heap_free((void*)Value->ptr, Value->tagged_len + 1U, 1U);
    }
}
