#include "host_status.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <malloc.h>
#endif

void* __ink_heap_alloc(size_t Size, size_t Align)
{
    if (Size == 0U || Align == 0U || (Align & (Align - 1U)) != 0U)
    {
        return NULL;
    }
    if (Align < sizeof(void*))
    {
        Align = sizeof(void*);
    }
    if (Size > SIZE_MAX - (Align - 1U))
    {
        return NULL;
    }
#if defined(_WIN32)
    return _aligned_malloc(Size, Align);
#else
    size_t Padded = (Size + (Align - 1U)) / Align * Align;
    return aligned_alloc(Align, Padded);
#endif
}

void __ink_heap_free(void* Ptr, size_t Size, size_t Align)
{
    (void)Size;
    (void)Align;
    if (Ptr == NULL)
    {
        return;
    }
#if defined(_WIN32)
    _aligned_free(Ptr);
#else
    free(Ptr);
#endif
}

#if defined(_MSC_VER)
__declspec(noreturn)
#else
_Noreturn
#endif
void
__ink_trap(uint32_t KindCode)
{
    _Exit(KindCode < InkHostInvalidTrap - InkHostTrapBase ? InkHostTrapBase + (int)KindCode : InkHostInvalidTrap);
}
