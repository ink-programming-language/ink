#include "ink/runtime/runtime.h"

#include <string.h>

#define INK_STRING_STATIC_TAG ((size_t)1U << (sizeof(size_t) * 8U - 1U))

static uint8_t* allocateHeapStringBuffer(size_t Length)
{
    uint8_t* Bytes = (uint8_t*)__ink_heap_alloc(Length + 1U, 1U);
    if (Bytes == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    Bytes[Length] = 0U;
    return Bytes;
}

void __ink_string_copy(InkString* Out, const InkString* Source)
{
    if ((Source->tagged_len & INK_STRING_STATIC_TAG) != 0U)
    {
        *Out = *Source;
        return;
    }
    const size_t Length = Source->tagged_len;
    if (Length == 0U)
    {
        static const uint8_t EmptySentinel[] = {0U};
        Out->ptr = EmptySentinel;
        Out->tagged_len = INK_STRING_STATIC_TAG;
        return;
    }
    uint8_t* Bytes = allocateHeapStringBuffer(Length);
    memcpy(Bytes, Source->ptr, Length);
    Out->ptr = Bytes;
    Out->tagged_len = Length;
}

void __ink_string_concat(InkString* Out, const InkString* Left, const InkString* Right)
{
    const size_t LeftLen = Left->tagged_len & ~INK_STRING_STATIC_TAG;
    const size_t RightLen = Right->tagged_len & ~INK_STRING_STATIC_TAG;
    if (RightLen > (INK_STRING_STATIC_TAG - 1U) - LeftLen)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    const size_t TotalLen = LeftLen + RightLen;
    if (TotalLen == 0U)
    {
        static const uint8_t EmptySentinel[] = {0U};
        Out->ptr = EmptySentinel;
        Out->tagged_len = INK_STRING_STATIC_TAG;
        return;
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

void __ink_string_free(const InkString* Value)
{
    if ((Value->tagged_len & INK_STRING_STATIC_TAG) == 0U && Value->ptr != NULL)
    {
        __ink_heap_free((void*)Value->ptr, Value->tagged_len + 1U, 1U);
    }
}
