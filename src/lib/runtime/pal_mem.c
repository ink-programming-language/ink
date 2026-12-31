#include "ink/runtime/runtime.h"

#include <string.h>

void __ink_mem_copy(void* Dst, const void* Src, size_t Len)
{
    if (Len > 0U)
    {
        memcpy(Dst, Src, Len);
    }
}

void __ink_mem_move(void* Dst, const void* Src, size_t Len)
{
    if (Len > 0U)
    {
        memmove(Dst, Src, Len);
    }
}

void __ink_mem_set(void* Dst, uint8_t Value, size_t Len)
{
    if (Len > 0U)
    {
        memset(Dst, (int)Value, Len);
    }
}

int32_t __ink_mem_cmp(const void* A, const void* B, size_t Len)
{
    if (Len == 0U)
    {
        return 0;
    }
    const int Res = memcmp(A, B, Len);
    return Res < 0 ? -1 : (Res > 0 ? 1 : 0);
}

size_t __ink_cstr_len(const uint8_t* Ptr)
{
    if (Ptr == NULL)
    {
        return 0U;
    }
    return strlen((const char*)Ptr);
}
