#ifndef INK_LIB_RUNTIME_PAL_UTF_H
#define INK_LIB_RUNTIME_PAL_UTF_H

#include "ink/runtime/runtime.h"

#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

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

static inline int32_t palWideToUtf8Buf(const wchar_t* Src, int SrcLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (SrcLen < 0)
    {
        SrcLen = (int)wcslen(Src);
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
    if (Needed < 0)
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
    const int Written = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Src, SrcLen, (char*)OutBuf, (int)OutCap, NULL, NULL);
    if (Written < 0)
    {
        return 0;
    }
    if (OutLen != NULL)
    {
        *OutLen = (size_t)Written;
    }
    return 1;
}
#else
static inline char* palUtf8ToCStrAlloc(const uint8_t* Ptr, size_t Len)
{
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
    if (Len > 0U && Ptr != NULL)
    {
        memcpy(Buf, Ptr, Len);
    }
    Buf[Len] = '\0';
    return Buf;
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
