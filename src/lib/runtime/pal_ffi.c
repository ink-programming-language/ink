#include "ink/runtime/runtime.h"
#include "pal_utf.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

void* __ink_dylib_open(const uint8_t* PathPtr, size_t PathLen, int32_t* OutErr)
{
    if (OutErr != NULL)
    {
        *OutErr = 0;
    }
    if (PathPtr == NULL || PathLen == 0U)
    {
        if (OutErr != NULL)
        {
#if defined(_WIN32)
            *OutErr = (int32_t)ERROR_INVALID_PARAMETER;
#else
            *OutErr = EINVAL;
#endif
        }
        return NULL;
    }
#if defined(_WIN32)
    wchar_t* Wide = palUtf8ToWideAlloc(PathPtr, PathLen);
    if (Wide == NULL)
    {
        if (OutErr != NULL)
        {
            *OutErr = (int32_t)ERROR_INVALID_PARAMETER;
        }
        return NULL;
    }
    HMODULE Mod = LoadLibraryW(Wide);
    const DWORD Err = Mod == NULL ? GetLastError() : 0U;
    free(Wide);
    if (OutErr != NULL)
    {
        *OutErr = (int32_t)Err;
    }
    return (void*)Mod;
#else
    char* Path = palUtf8ToCStrAlloc(PathPtr, PathLen);
    if (Path == NULL)
    {
        if (OutErr != NULL)
        {
            *OutErr = EINVAL;
        }
        return NULL;
    }
    void* Handle = dlopen(Path, RTLD_NOW | RTLD_LOCAL);
    free(Path);
    if (Handle == NULL && OutErr != NULL)
    {
        *OutErr = ENOENT;
    }
    return Handle;
#endif
}

void* __ink_dylib_symbol(void* Lib, const uint8_t* NamePtr, size_t NameLen)
{
    if (Lib == NULL || NamePtr == NULL || NameLen == 0U)
    {
        return NULL;
    }
    char* Name = (char*)malloc(NameLen + 1U);
    if (Name == NULL)
    {
        return NULL;
    }
    memcpy(Name, NamePtr, NameLen);
    Name[NameLen] = '\0';
#if defined(_WIN32)
    void* Sym = (void*)GetProcAddress((HMODULE)Lib, Name);
#else
    void* Sym = dlsym(Lib, Name);
#endif
    free(Name);
    return Sym;
}

void __ink_dylib_close(void* Lib)
{
    if (Lib == NULL)
    {
        return;
    }
#if defined(_WIN32)
    FreeLibrary((HMODULE)Lib);
#else
    dlclose(Lib);
#endif
}

int32_t __ink_utf8_to_utf16(const uint8_t* SrcPtr, size_t SrcLen, uint16_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
    if (SrcLen == 0U)
    {
        return 1;
    }
    if (SrcPtr == NULL)
    {
        return 0;
    }
    size_t Units = 0U;
    size_t I = 0U;
    while (I < SrcLen)
    {
        const uint8_t B0 = SrcPtr[I];
        uint32_t Cp = 0U;
        size_t Step = 1U;
        if (B0 < 0x80U)
        {
            Cp = B0;
        }
        else if (B0 >= 0xC2U && B0 <= 0xDFU)
        {
            if (I + 2U > SrcLen || (SrcPtr[I + 1U] & 0xC0U) != 0x80U)
            {
                return 0;
            }
            Cp = ((uint32_t)(B0 & 0x1FU) << 6U) | (uint32_t)(SrcPtr[I + 1U] & 0x3FU);
            Step = 2U;
        }
        else if (B0 >= 0xE0U && B0 <= 0xEFU)
        {
            if (I + 3U > SrcLen || (SrcPtr[I + 1U] & 0xC0U) != 0x80U || (SrcPtr[I + 2U] & 0xC0U) != 0x80U)
            {
                return 0;
            }
            if ((B0 == 0xE0U && SrcPtr[I + 1U] < 0xA0U) || (B0 == 0xEDU && SrcPtr[I + 1U] >= 0xA0U))
            {
                return 0;
            }
            Cp = ((uint32_t)(B0 & 0x0FU) << 12U) | ((uint32_t)(SrcPtr[I + 1U] & 0x3FU) << 6U) | (uint32_t)(SrcPtr[I + 2U] & 0x3FU);
            Step = 3U;
        }
        else if (B0 >= 0xF0U && B0 <= 0xF4U)
        {
            if (I + 4U > SrcLen || (SrcPtr[I + 1U] & 0xC0U) != 0x80U || (SrcPtr[I + 2U] & 0xC0U) != 0x80U || (SrcPtr[I + 3U] & 0xC0U) != 0x80U)
            {
                return 0;
            }
            if ((B0 == 0xF0U && SrcPtr[I + 1U] < 0x90U) || (B0 == 0xF4U && SrcPtr[I + 1U] >= 0x90U))
            {
                return 0;
            }
            Cp = ((uint32_t)(B0 & 0x07U) << 18U) | ((uint32_t)(SrcPtr[I + 1U] & 0x3FU) << 12U) | ((uint32_t)(SrcPtr[I + 2U] & 0x3FU) << 6U) | (uint32_t)(SrcPtr[I + 3U] & 0x3FU);
            Step = 4U;
        }
        else
        {
            return 0;
        }
        const size_t Add = Cp > 0xFFFFU ? 2U : 1U;
        if (OutBuf != NULL && Units + Add <= OutCap)
        {
            if (Add == 1U)
            {
                OutBuf[Units] = (uint16_t)Cp;
            }
            else
            {
                const uint32_t Adj = Cp - 0x10000U;
                OutBuf[Units] = (uint16_t)(0xD800U | (Adj >> 10U));
                OutBuf[Units + 1U] = (uint16_t)(0xDC00U | (Adj & 0x3FFU));
            }
        }
        Units += Add;
        I += Step;
    }
    if (OutLen != NULL)
    {
        *OutLen = Units;
    }
    if (OutBuf == NULL || OutCap < Units)
    {
        return -1;
    }
    return 1;
}

int32_t __ink_utf16_to_utf8(const uint16_t* SrcPtr, size_t SrcLen, uint8_t* OutBuf, size_t OutCap, size_t* OutLen)
{
    if (OutLen != NULL)
    {
        *OutLen = 0U;
    }
    if (SrcLen == 0U)
    {
        return 1;
    }
    if (SrcPtr == NULL)
    {
        return 0;
    }
    size_t Bytes = 0U;
    size_t I = 0U;
    while (I < SrcLen)
    {
        const uint16_t U = SrcPtr[I];
        uint32_t Cp = 0U;
        size_t Step = 1U;
        if (U >= 0xD800U && U <= 0xDBFFU)
        {
            if (I + 1U >= SrcLen || SrcPtr[I + 1U] < 0xDC00U || SrcPtr[I + 1U] > 0xDFFFU)
            {
                return 0;
            }
            Cp = 0x10000U + (((uint32_t)(U - 0xD800U) << 10U) | (uint32_t)(SrcPtr[I + 1U] - 0xDC00U));
            Step = 2U;
        }
        else if (U >= 0xDC00U && U <= 0xDFFFU)
        {
            return 0;
        }
        else
        {
            Cp = U;
        }
        size_t Add = 1U;
        if (Cp > 0xFFFFU)
        {
            Add = 4U;
        }
        else if (Cp > 0x7FFU)
        {
            Add = 3U;
        }
        else if (Cp > 0x7FU)
        {
            Add = 2U;
        }
        if (OutBuf != NULL && Bytes + Add <= OutCap)
        {
            if (Add == 1U)
            {
                OutBuf[Bytes] = (uint8_t)Cp;
            }
            else if (Add == 2U)
            {
                OutBuf[Bytes] = (uint8_t)(0xC0U | (Cp >> 6U));
                OutBuf[Bytes + 1U] = (uint8_t)(0x80U | (Cp & 0x3FU));
            }
            else if (Add == 3U)
            {
                OutBuf[Bytes] = (uint8_t)(0xE0U | (Cp >> 12U));
                OutBuf[Bytes + 1U] = (uint8_t)(0x80U | ((Cp >> 6U) & 0x3FU));
                OutBuf[Bytes + 2U] = (uint8_t)(0x80U | (Cp & 0x3FU));
            }
            else
            {
                OutBuf[Bytes] = (uint8_t)(0xF0U | (Cp >> 18U));
                OutBuf[Bytes + 1U] = (uint8_t)(0x80U | ((Cp >> 12U) & 0x3FU));
                OutBuf[Bytes + 2U] = (uint8_t)(0x80U | ((Cp >> 6U) & 0x3FU));
                OutBuf[Bytes + 3U] = (uint8_t)(0x80U | (Cp & 0x3FU));
            }
        }
        Bytes += Add;
        I += Step;
    }
    if (OutLen != NULL)
    {
        *OutLen = Bytes;
    }
    if (OutBuf == NULL || OutCap < Bytes)
    {
        return -1;
    }
    return 1;
}
