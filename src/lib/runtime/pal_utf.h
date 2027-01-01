#ifndef INK_LIB_RUNTIME_PAL_UTF_H
#define INK_LIB_RUNTIME_PAL_UTF_H

#include "ink/runtime/runtime.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

// Portable NUL-terminated UTF-8 C string allocation rejecting embedded NULs.
static inline char* palUtf8ToCStrAlloc(const uint8_t* Ptr, size_t Len)
{
    if (Len > 0U && Ptr == NULL)
    {
        return NULL;
    }
    if (Len == SIZE_MAX)
    {
        return NULL;
    }
    for (size_t I = 0U; I < Len; ++I)
    {
        if (Ptr[I] == 0U)
        {
            return NULL;
        }
    }
    char* Buf = (char*)malloc(Len + 1U);
    if (Buf == NULL)
    {
        return NULL;
    }
    if (Len > 0U)
    {
        memcpy(Buf, Ptr, Len);
    }
    Buf[Len] = '\0';
    return Buf;
}

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// Allocates a NUL-terminated UTF-16 wide string from UTF-8 bytes, rejecting embedded NULs and invalid UTF-8.
static inline wchar_t* palUtf8ToWideAlloc(const uint8_t* Ptr, size_t Len)
{
    if (Len == 0U)
    {
        wchar_t* Empty = (wchar_t*)malloc(sizeof(wchar_t));
        if (Empty != NULL)
        {
            Empty[0] = L'\0';
        }
        return Empty;
    }
    if (Ptr == NULL || Len > (size_t)INT32_MAX)
    {
        return NULL;
    }
    for (size_t I = 0U; I < Len; ++I)
    {
        if (Ptr[I] == 0U)
        {
            return NULL;
        }
    }
    const int Needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)Ptr, (int)Len, NULL, 0);
    if (Needed <= 0)
    {
        return NULL;
    }
    wchar_t* Buf = (wchar_t*)malloc(((size_t)Needed + 1U) * sizeof(wchar_t));
    if (Buf == NULL)
    {
        return NULL;
    }
    const int Written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)Ptr, (int)Len, Buf, Needed);
    if (Written <= 0)
    {
        free(Buf);
        return NULL;
    }
    Buf[Written] = L'\0';
    return Buf;
}

// Converts UTF-16 to UTF-8 into OutBuf. Returns 1 on success, -1 if OutCap < Needed, 0 on invalid input/error.
static inline int32_t palWideToUtf8Buf(const wchar_t* Src, int SrcLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (Src == NULL)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return 0;
    }
    if (SrcLen < 0)
    {
        const size_t WLen = wcslen(Src);
        if (WLen > (size_t)INT32_MAX)
        {
            if (OutLen != NULL)
            {
                *OutLen = 0U;
            }
            return 0;
        }
        SrcLen = (int)WLen;
    }
    if (SrcLen == 0)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return 1;
    }
    const int Needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Src, SrcLen, NULL, 0, NULL, NULL);
    if (Needed <= 0)
    {
        if (OutLen != NULL)
        {
            *OutLen = 0U;
        }
        return 0;
    }
    if (OutLen != NULL)
    {
        *OutLen = (size_t)Needed;
    }
    if (OutBuf == NULL || OutCap < (size_t)Needed)
    {
        return -1;
    }
    const int Written = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Src, SrcLen, (char*)OutBuf, Needed, NULL, NULL);
    if (Written <= 0)
    {
        return 0;
    }
    if (OutLen != NULL)
    {
        *OutLen = (size_t)Written;
    }
    return 1;
}
#endif

static inline int32_t palCopyBytesToOut(const uint8_t* Src, size_t SrcLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (OutLen != NULL)
    {
        *OutLen = SrcLen;
    }
    if (SrcLen == 0U)
    {
        return 1;
    }
    if (OutBuf == NULL || OutCap < SrcLen)
    {
        return -1;
    }
    memcpy(OutBuf, Src, SrcLen);
    return 1;
}

#endif
