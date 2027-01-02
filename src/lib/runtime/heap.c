#include "ink/runtime/runtime.h"

#include <stdlib.h>

#if defined(_WIN32)
#include <malloc.h>
#endif

// Default heap allocator lives in its own archive member so user #[globalAllocator]
// strong definitions override it cleanly on COFF, ELF, and Mach-O without duplicate symbols.
// Standard malloc guarantees 16-byte alignment on 64-bit platforms and 8-byte alignment on 32-bit.
#define INK_MALLOC_GUARANTEED_ALIGN (sizeof(void*) >= 8U ? 16U : 8U)

static bool isPowerOfTwo(size_t Value)
{
    return Value != 0U && (Value & (Value - 1U)) == 0U;
}

void* __ink_heap_alloc(size_t Size, size_t Align)
{
    // Fast path: standard power-of-two alignments guaranteed by malloc with Size >= Align (which also implies Size != 0 and Align != 0).
    if ((Align - 1U) < INK_MALLOC_GUARANTEED_ALIGN && (Align & (Align - 1U)) == 0U && Size >= Align)
    {
        void* Ptr = malloc(Size);
        if (Ptr != NULL)
        {
            return Ptr;
        }
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    if (Size == 0U)
    {
        __ink_trap(INK_TRAP_CONTRACT_ASSERTION);
    }
    if (!isPowerOfTwo(Align))
    {
        __ink_trap(INK_TRAP_ALIGNMENT_VIOLATION);
    }
#if defined(_WIN32)
    void* Ptr = _aligned_malloc(Size, Align);
    if (Ptr == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    return Ptr;
#else
    const size_t EffectiveAlign = Align < sizeof(void*) ? sizeof(void*) : Align;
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
    if (Ptr == NULL)
    {
        return;
    }
    if ((Align - 1U) < INK_MALLOC_GUARANTEED_ALIGN && (Align & (Align - 1U)) == 0U && Size >= Align)
    {
        free(Ptr);
        return;
    }
    if (!isPowerOfTwo(Align))
    {
        __ink_trap(INK_TRAP_ALIGNMENT_VIOLATION);
    }
#if defined(_WIN32)
    _aligned_free(Ptr);
#else
    (void)Size;
    free(Ptr);
#endif
}
