#include "ink/runtime/runtime.h"

#include <string.h>

void __ink_mem_copy(void* Dst, const void* Src, size_t Len)
{
    if (Len == 0U)
    {
        return;
    }
    if (Dst == NULL || Src == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    memcpy(Dst, Src, Len);
}

void __ink_mem_move(void* Dst, const void* Src, size_t Len)
{
    if (Len == 0U)
    {
        return;
    }
    if (Dst == NULL || Src == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    memmove(Dst, Src, Len);
}

void __ink_mem_set(void* Dst, uint8_t Value, size_t Len)
{
    if (Len == 0U)
    {
        return;
    }
    if (Dst == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    memset(Dst, (int)Value, Len);
}

int32_t __ink_mem_cmp(const void* A, const void* B, size_t Len)
{
    if (Len == 0U)
    {
        return 0;
    }
    if (A == NULL || B == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    const int Res = memcmp(A, B, Len);
    return Res < 0 ? -1 : (Res > 0 ? 1 : 0);
}
