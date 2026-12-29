#include "ink/runtime/runtime.h"

#include <stdlib.h>

#if defined(_WIN32)
#include <malloc.h>
#endif

// Default heap allocator lives in its own archive member so user #[globalAllocator]
// strong definitions override it cleanly on COFF, ELF, and Mach-O without duplicate symbols.

static bool isPowerOfTwo(size_t Value)
{
    return Value != 0U && (Value & (Value - 1U)) == 0U;
}

void* __ink_heap_alloc(size_t Size, size_t Align)
{
    if (Size == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!isPowerOfTwo(Align))
    {
        __ink_trap(INK_TRAP_ALIGNMENT_VIOLATION);
    }
    const size_t EffectiveAlign = Align < sizeof(void*) ? sizeof(void*) : Align;
#if defined(_WIN32)
    void* Ptr = _aligned_malloc(Size, EffectiveAlign);
    if (Ptr == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return Ptr;
#else
    void* Ptr = NULL;
    if (posix_memalign(&Ptr, EffectiveAlign, Size) != 0 || Ptr == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return Ptr;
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
