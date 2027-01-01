#ifndef INK_LIB_RUNTIME_PAL_UTF_H
#define INK_LIB_RUNTIME_PAL_UTF_H

#include "ink/runtime/runtime.h"
#include "pal_internal.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

// Portable NUL-terminated UTF-8 C string conversion rejecting embedded NULs.
// Uses StackBuf when Len < StackCap (zero heap allocation on common short strings).
static inline char* palUtf8ToCStrBuf(const uint8_t* Ptr, size_t Len, char* StackBuf, size_t StackCap, int32_t* OutErr)
{
    if (Len > 0U && Ptr == NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    if (Len == SIZE_MAX)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    if (Len > 0U && memchr(Ptr, 0, Len) != NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    char* Buf = NULL;
    if (StackBuf != NULL && Len < StackCap)
    {
        Buf = StackBuf;
    }
    else
    {
        Buf = (char*)malloc(Len + 1U);
        if (Buf == NULL)
        {
            palSetErr(OutErr, INK_OS_ENOMEM);
            return NULL;
        }
    }
    if (Len > 0U)
    {
        memcpy(Buf, Ptr, Len);
    }
    Buf[Len] = '\0';
    return Buf;
}

static inline char* palUtf8ToCStrAllocErr(const uint8_t* Ptr, size_t Len, int32_t* OutErr)
{
    return palUtf8ToCStrBuf(Ptr, Len, NULL, 0U, OutErr);
}

static inline char* palUtf8ToCStrAlloc(const uint8_t* Ptr, size_t Len)
{
    return palUtf8ToCStrBuf(Ptr, Len, NULL, 0U, NULL);
}

static inline void palFreeCStrBuf(char* Ptr, const char* StackBuf)
{
    if (Ptr != NULL && Ptr != StackBuf)
    {
        free(Ptr);
    }
}

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

// Converts UTF-8 bytes to a NUL-terminated UTF-16 wide string, rejecting embedded NULs and invalid UTF-8.
// Uses StackBuf in a single pass with zero heap allocations whenever Len < StackCap (UTF-16 units <= UTF-8 bytes).
static inline wchar_t* palUtf8ToWideBuf(const uint8_t* Ptr, size_t Len, wchar_t* StackBuf, size_t StackCap, int32_t* OutErr)
{
    if (Len == 0U)
    {
        if (StackBuf != NULL && StackCap > 0U)
        {
            StackBuf[0] = L'\0';
            return StackBuf;
        }
        wchar_t* Empty = (wchar_t*)malloc(sizeof(wchar_t));
        if (Empty == NULL)
        {
            palSetErr(OutErr, INK_OS_ENOMEM);
            return NULL;
        }
        Empty[0] = L'\0';
        return Empty;
    }
    if (Ptr == NULL || Len > (size_t)INT32_MAX)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    if (memchr(Ptr, 0, Len) != NULL)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    if (StackBuf != NULL && StackCap > 1U && Len < StackCap && StackCap - 1U <= (size_t)INT32_MAX)
    {
        const int Written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)Ptr, (int)Len, StackBuf, (int)(StackCap - 1U));
        if (Written > 0)
        {
            StackBuf[Written] = L'\0';
            return StackBuf;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        {
            palSetErr(OutErr, INK_OS_EINVAL);
            return NULL;
        }
    }
    const int Needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)Ptr, (int)Len, NULL, 0);
    if (Needed <= 0)
    {
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    if ((size_t)Needed >= (SIZE_MAX / sizeof(wchar_t)))
    {
        palSetErr(OutErr, INK_OS_ENOMEM);
        return NULL;
    }
    wchar_t* Buf = (wchar_t*)malloc(((size_t)Needed + 1U) * sizeof(wchar_t));
    if (Buf == NULL)
    {
        palSetErr(OutErr, INK_OS_ENOMEM);
        return NULL;
    }
    const int Written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (const char*)Ptr, (int)Len, Buf, Needed);
    if (Written <= 0)
    {
        free(Buf);
        palSetErr(OutErr, INK_OS_EINVAL);
        return NULL;
    }
    Buf[Written] = L'\0';
    return Buf;
}

static inline wchar_t* palUtf8ToWideAllocErr(const uint8_t* Ptr, size_t Len, int32_t* OutErr)
{
    return palUtf8ToWideBuf(Ptr, Len, NULL, 0U, OutErr);
}

static inline wchar_t* palUtf8ToWideAlloc(const uint8_t* Ptr, size_t Len)
{
    return palUtf8ToWideBuf(Ptr, Len, NULL, 0U, NULL);
}

static inline void palFreeWideBuf(wchar_t* Ptr, const wchar_t* StackBuf)
{
    if (Ptr != NULL && Ptr != StackBuf)
    {
        free(Ptr);
    }
}

// Converts UTF-16 to UTF-8 into OutBuf in a single optimistic pass.
// Returns 1 on success, -1 if OutCap < Needed (with *OutLen = Needed), 0 on invalid input/error.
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
    if (OutBuf != NULL && OutCap > 0U)
    {
        const int CapInt = OutCap > (size_t)INT32_MAX ? INT32_MAX : (int)OutCap;
        const int Written = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, Src, SrcLen, (char*)OutBuf, CapInt, NULL, NULL);
        if (Written > 0)
        {
            if (OutLen != NULL)
            {
                *OutLen = (size_t)Written;
            }
            return 1;
        }
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        {
            if (OutLen != NULL)
            {
                *OutLen = 0U;
            }
            return 0;
        }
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
