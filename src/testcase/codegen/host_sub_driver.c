#include <stddef.h>
#include <stdint.h>

extern void* __ink_heap_alloc(size_t Size, size_t Align);
extern void __ink_heap_free(void* Ptr, size_t Size, size_t Align);
extern int32_t ink_sub(int32_t A, int32_t B);

int main(void)
{
    if (__ink_heap_alloc(0U, 8U) != NULL || __ink_heap_alloc(1U, 0U) != NULL || __ink_heap_alloc(1U, 3U) != NULL || __ink_heap_alloc(SIZE_MAX, 8U) != NULL)
    {
        return 90;
    }
    void* Allocation = __ink_heap_alloc(3U, 16U);
    if (Allocation == NULL || (uintptr_t)Allocation % 16U != 0U)
    {
        return 91;
    }
    __ink_heap_free(Allocation, 3U, 16U);
    volatile int32_t Left = 9;
    volatile int32_t Right = 4;
    return (int)ink_sub(Left, Right);
}
