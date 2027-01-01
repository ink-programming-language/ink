#include "ink/runtime/runtime.h"

#include <string.h>

static void writeStderrAll(const uint8_t* Data, size_t Len)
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

void __ink_report_invalid_argv(size_t Index)
{
    static const char Prefix[] = "ink: invalid command-line argument at index ";
    static const char Suffix[] = "\n";
    uint8_t Digits[24];
    size_t Pos = sizeof(Digits);
    size_t Cur = Index;
    do
    {
        Digits[--Pos] = (uint8_t)('0' + (Cur % 10U));
        Cur /= 10U;
    } while (Cur > 0U && Pos > 0U);
    writeStderrAll((const uint8_t*)Prefix, sizeof(Prefix) - 1U);
    writeStderrAll(Digits + Pos, sizeof(Digits) - Pos);
    writeStderrAll((const uint8_t*)Suffix, sizeof(Suffix) - 1U);
    int32_t FlushErr = 0;
    (void)__ink_io_stderr_flush(&FlushErr);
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
            // Validate B2 before reading Raw[Pos + 3U] to prevent reading past a NUL terminator.
            const uint8_t B2 = Raw[Pos + 2U];
            if (B2 < 0x80U || B2 > 0xBFU)
            {
                return false;
            }
            const uint8_t B3 = Raw[Pos + 3U];
            if (B3 < 0x80U || B3 > 0xBFU)
            {
                return false;
            }
            Pos += 4U;
            continue;
        }
        return false;
    }
    __ink_string_from_utf8(Out, Raw, Pos);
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
        if (Add > INK_STRING_LEN_MASK - OutLen)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        OutLen += Add;
    }

    if (OutLen == 0U)
    {
        __ink_string_from_utf8(Out, NULL, 0U);
        return true;
    }
    uint8_t StackBuf[64];
    const bool UseStack = OutLen <= INK_STRING_INLINE_MAX && OutLen < sizeof(StackBuf);
    uint8_t* Buf = UseStack ? StackBuf : (uint8_t*)__ink_heap_alloc(OutLen + 1U, 1U);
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
    if (UseStack)
    {
        __ink_string_from_utf8(Out, StackBuf, OutLen);
        return true;
    }
    Buf[OutLen] = 0U;
    Out->ptr = Buf;
    Out->tagged_len = OutLen;
    return true;
}
