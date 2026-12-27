#include "runtime_values.h"

#include <stdlib.h>
#include <string.h>

extern int ink_join(void);
extern int ink_dispatch(int Mode);

static size_t Allocated;
static size_t Freed;
static unsigned DropOrder;
static unsigned First = 1U;
static unsigned Second = 2U;

int ink_live_bytes(void)
{
    return (int)(Allocated - Freed);
}

// These strong definitions must satisfy the references from the string member
// of the archive without extracting its separate default allocator member.
void* __ink_heap_alloc(size_t Size, size_t Align)
{
    if (Align != 1U || Size != 5U)
    {
        _Exit(1);
    }
    Allocated += Size;
    return malloc(Size);
}

void __ink_heap_free(void* Ptr, size_t Size, size_t Align)
{
    if (Align != 1U || Size != 5U)
    {
        _Exit(2);
    }
    Freed += Size;
    free(Ptr);
}

static void drop(void* Object)
{
    DropOrder = 10U * DropOrder + *(unsigned*)Object;
}

static void verifyExit(void)
{
    if (DropOrder != 21U)
    {
        _Exit(3);
    }
}

int main(int Argc, char** Argv)
{
    (void)Argv;
    const InkString Empty = {(const uint8_t*)"", INK_STATIC_TAG};
    const InkString Left = {(const uint8_t*)"a\0b", INK_STATIC_TAG | 3U};
    const InkString Right = {(const uint8_t*)"c", INK_STATIC_TAG | 1U};
    InkString Value;
    InkString Copy;
    if (Argc > 1)
    {
        const InkString TooLong = {Empty.Ptr, SIZE_MAX};
        __ink_string_concat(&Value, &TooLong, &Right);
        return 4;
    }
    __ink_string_concat(&Value, &Empty, &Empty);
    if (Value.TaggedLen != INK_STATIC_TAG || Value.Ptr[0] != 0U)
    {
        return 5;
    }
    __ink_string_free(&Value);
    __ink_string_copy(&Copy, &Left);
    if (Copy.Ptr != Left.Ptr || Copy.TaggedLen != Left.TaggedLen)
    {
        return 6;
    }
    __ink_string_free(&Copy);
    __ink_string_concat(&Value, &Left, &Right);
    __ink_string_copy(&Copy, &Value);
    if (Value.Ptr == Copy.Ptr || Value.TaggedLen != 4U || Copy.TaggedLen != 4U || memcmp(Copy.Ptr, "a\0bc", 5U) != 0)
    {
        return 7;
    }
    __ink_string_free(&Value);
    __ink_string_free(&Copy);
    // Two direct C allocations, two Ink concatenations, one self-copy and
    // one delayed copy initialization. Copying a literal stays allocation-free.
    if (ink_join() != 42 || Allocated != 30U || Freed != Allocated)
    {
        return 8;
    }
    // Each dynamic switch operand owns its allocation throughout dispatch
    // and releases it exactly once on return, break or ordinary arm exit.
    for (int Mode = 0; Mode < 3; ++Mode)
    {
        const size_t Before = Allocated;
        if (ink_dispatch(Mode) != (Mode == 0 ? 7 : 8) || Allocated != Before + 5U || Freed != Allocated)
        {
            return 10 + Mode;
        }
    }
    if (atexit(verifyExit) != 0)
    {
        return 9;
    }
    __ink_register_global_dtor(&First, drop);
    __ink_register_global_dtor(&Second, drop);
    return 0;
}
