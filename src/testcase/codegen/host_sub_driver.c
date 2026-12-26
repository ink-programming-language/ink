#include "host_status.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

extern void* __ink_heap_alloc(size_t Size, size_t Align);
extern void __ink_heap_free(void* Ptr, size_t Size, size_t Align);
extern int32_t ink_sub(int32_t A, int32_t B);

int main(int Argc, char** Argv)
{
    const int ExpectTrap = Argc == 2 && strcmp(Argv[1], "trap") == 0;
    int32_t Expected = 0;
    if (!ExpectTrap)
    {
        if (Argc != 3 || strcmp(Argv[1], "value") != 0)
        {
            return InkHostBadArguments;
        }
        char* End = NULL;
        errno = 0;
        const long long Parsed = strtoll(Argv[2], &End, 10);
        if (errno != 0 || End == Argv[2] || *End != '\0' || Parsed < INT32_MIN || Parsed > INT32_MAX)
        {
            return InkHostBadArguments;
        }
        Expected = (int32_t)Parsed;
    }
    if (__ink_heap_alloc(0U, 8U) != NULL || __ink_heap_alloc(1U, 0U) != NULL || __ink_heap_alloc(1U, 3U) != NULL || __ink_heap_alloc(SIZE_MAX, 8U) != NULL)
    {
        return InkHostInvalidAllocation;
    }
    void* Allocation = __ink_heap_alloc(3U, 16U);
    if (Allocation == NULL || (uintptr_t)Allocation % 16U != 0U)
    {
        return InkHostMisalignedAllocation;
    }
    __ink_heap_free(Allocation, 3U, 16U);
    volatile int32_t Left = 9;
    volatile int32_t Right = 4;
    const int32_t Actual = ink_sub(Left, Right);
    if (ExpectTrap)
    {
        return InkHostMissingTrap;
    }
    return Actual == Expected ? InkHostSuccess : InkHostValueMismatch;
}
