#include "host_status.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

void __ink_mem_copy(void* Dst, const void* Src, size_t Count)
{
    if (Count > 0U)
    {
        memcpy(Dst, Src, Count);
    }
}

void __ink_mem_move(void* Dst, const void* Src, size_t Count)
{
    if (Count > 0U)
    {
        memmove(Dst, Src, Count);
    }
}

void __ink_mem_set(void* Dst, uint8_t Value, size_t Count)
{
    if (Count > 0U)
    {
        memset(Dst, (int)Value, Count);
    }
}

int32_t __ink_mem_cmp(const void* A, const void* B, size_t Count)
{
    if (Count == 0U)
    {
        return 0;
    }
    const int Diff = memcmp(A, B, Count);
    return Diff < 0 ? -1 : (Diff > 0 ? 1 : 0);
}

extern int32_t ink_sub(int32_t A, int32_t B);

int main(int Argc, char** Argv)
{
    const int ReturnStatus = Argc == 2 && strcmp(Argv[1], "status") == 0;
    const int ExpectTrap = Argc == 2 && strcmp(Argv[1], "trap") == 0;
    int32_t Expected = 0;
    if (!ExpectTrap && !ReturnStatus)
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
    volatile int32_t Left = 9;
    volatile int32_t Right = 4;
    const int32_t Actual = ink_sub(Left, Right);
    if (ReturnStatus)
    {
        return Actual;
    }
    if (ExpectTrap)
    {
        return InkHostMissingTrap;
    }
    return Actual == Expected ? InkHostSuccess : InkHostValueMismatch;
}
