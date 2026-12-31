#include "ink/runtime/runtime.h"

#include <string.h>

static const uint8_t EmptySentinel[] = {0U};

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

void __ink_string_from_utf8(InkString* Out, const uint8_t* Ptr, size_t Length)
{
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
    if ((Value->tagged_len & INK_STRING_STATIC_TAG) == 0U && Value->ptr != NULL)
    {
        __ink_heap_free((void*)Value->ptr, Value->tagged_len + 1U, 1U);
    }
}

bool __ink_decode_argv_utf8(const uint8_t* Raw, InkString* Out)
{
    if (Raw == NULL || Out == NULL)
    {
        return false;
    }
    size_t Pos = 0U;
    while (Raw[Pos] != 0U)
    {
        const uint8_t B0 = Raw[Pos];
        if (B0 < 0x80U)
        {
            ++Pos;
            continue;
        }
        if (B0 >= 0xC2U && B0 <= 0xDFU)
        {
            const uint8_t B1 = Raw[Pos + 1U];
            if (B1 < 0x80U || B1 > 0xBFU)
            {
                return false;
            }
            Pos += 2U;
            continue;
        }
        if (B0 >= 0xE0U && B0 <= 0xEFU)
        {
            const uint8_t B1 = Raw[Pos + 1U];
            const uint8_t Lo = B0 == 0xE0U ? 0xA0U : 0x80U;
            const uint8_t Hi = B0 == 0xEDU ? 0x9FU : 0xBFU;
            if (B1 < Lo || B1 > Hi)
            {
                return false;
            }
            const uint8_t B2 = Raw[Pos + 2U];
            if (B2 < 0x80U || B2 > 0xBFU)
            {
                return false;
            }
            Pos += 3U;
            continue;
        }
        if (B0 >= 0xF0U && B0 <= 0xF4U)
        {
            const uint8_t B1 = Raw[Pos + 1U];
            const uint8_t Lo = B0 == 0xF0U ? 0x90U : 0x80U;
            const uint8_t Hi = B0 == 0xF4U ? 0x8FU : 0xBFU;
            if (B1 < Lo || B1 > Hi)
            {
                return false;
            }
            const uint8_t B2 = Raw[Pos + 2U];
            const uint8_t B3 = Raw[Pos + 3U];
            if (B2 < 0x80U || B2 > 0xBFU || B3 < 0x80U || B3 > 0xBFU)
            {
                return false;
            }
            Pos += 4U;
            continue;
        }
        return false;
    }
    if (Pos == 0U)
    {
        Out->ptr = EmptySentinel;
        Out->tagged_len = INK_STRING_STATIC_TAG;
        return true;
    }
    if (Pos > INK_STRING_STATIC_TAG - 1U)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    uint8_t* Buf = allocateHeapStringBuffer(Pos);
    memcpy(Buf, Raw, Pos);
    Out->ptr = Buf;
    Out->tagged_len = Pos;
    return true;
}

bool __ink_decode_argv_utf16(const uint16_t* Raw, InkString* Out)
{
    if (Raw == NULL || Out == NULL)
    {
        return false;
    }
    size_t OutLen = 0U;
    for (size_t I = 0U; Raw[I] != 0U;)
    {
        const uint16_t Unit = Raw[I];
        size_t Add = 0U;
        if (Unit < 0x80U)
        {
            Add = 1U;
            ++I;
        }
        else if (Unit < 0x800U)
        {
            Add = 2U;
            ++I;
        }
        else if (Unit >= 0xD800U && Unit <= 0xDFFFU)
        {
            if (Unit > 0xDBFFU)
            {
                return false;
            }
            const uint16_t Low = Raw[I + 1U];
            if (Low < 0xDC00U || Low > 0xDFFFU)
            {
                return false;
            }
            Add = 4U;
            I += 2U;
        }
        else
        {
            Add = 3U;
            ++I;
        }
        if (Add > (INK_STRING_STATIC_TAG - 1U) - OutLen)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        OutLen += Add;
    }

    if (OutLen == 0U)
    {
        Out->ptr = EmptySentinel;
        Out->tagged_len = INK_STRING_STATIC_TAG;
        return true;
    }
    uint8_t* Buf = allocateHeapStringBuffer(OutLen);
    size_t Pos = 0U;
    for (size_t I = 0U; Raw[I] != 0U;)
    {
        const uint16_t Unit = Raw[I];
        if (Unit < 0x80U)
        {
            Buf[Pos++] = (uint8_t)Unit;
            ++I;
        }
        else if (Unit < 0x800U)
        {
            Buf[Pos++] = (uint8_t)(0xC0U | (Unit >> 6U));
            Buf[Pos++] = (uint8_t)(0x80U | (Unit & 0x3FU));
            ++I;
        }
        else if (Unit >= 0xD800U && Unit <= 0xDBFFU)
        {
            const uint32_t Cp = 0x10000U + (((uint32_t)(Unit - 0xD800U) << 10U) | (uint32_t)(Raw[I + 1U] - 0xDC00U));
            Buf[Pos++] = (uint8_t)(0xF0U | (Cp >> 18U));
            Buf[Pos++] = (uint8_t)(0x80U | ((Cp >> 12U) & 0x3FU));
            Buf[Pos++] = (uint8_t)(0x80U | ((Cp >> 6U) & 0x3FU));
            Buf[Pos++] = (uint8_t)(0x80U | (Cp & 0x3FU));
            I += 2U;
        }
        else
        {
            Buf[Pos++] = (uint8_t)(0xE0U | (Unit >> 12U));
            Buf[Pos++] = (uint8_t)(0x80U | ((Unit >> 6U) & 0x3FU));
            Buf[Pos++] = (uint8_t)(0x80U | (Unit & 0x3FU));
            ++I;
        }
    }
    Out->ptr = Buf;
    Out->tagged_len = OutLen;
    return true;
}
