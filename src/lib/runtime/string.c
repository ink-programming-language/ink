#include "ink/runtime/runtime.h"

#include <string.h>

static const uint8_t EmptySentinel[] = {0U};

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
    if ((Source->tagged_len & INK_STRING_STATIC_TAG) != 0U)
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
    const size_t LeftLen = Left->tagged_len & ~INK_STRING_STATIC_TAG;
    const size_t RightLen = Right->tagged_len & ~INK_STRING_STATIC_TAG;
    if (RightLen > (INK_STRING_STATIC_TAG - 1U) - LeftLen)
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
    if ((LeftLen > 0U && Left->ptr == NULL) || (RightLen > 0U && Right->ptr == NULL))
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    uint8_t* Bytes = allocateHeapStringBuffer(TotalLen);
    if (LeftLen > 0U)
    {
        memcpy(Bytes, Left->ptr, LeftLen);
    }
    if (RightLen > 0U)
    {
        memcpy(Bytes + LeftLen, Right->ptr, RightLen);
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
    if (Length > INK_STRING_STATIC_TAG - 1U)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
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
    if ((Value->tagged_len & INK_STRING_STATIC_TAG) == 0U && Value->ptr != NULL)
    {
        __ink_heap_free((void*)Value->ptr, Value->tagged_len + 1U, 1U);
    }
}
