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
    if (Align != 1U || Size != 17U)
    {
        _Exit(1);
    }
    Allocated += Size;
    return malloc(Size);
}

void __ink_heap_free(void* Ptr, size_t Size, size_t Align)
{
    if (Align != 1U || Size != 17U)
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
    const InkString LongLeft = {(const uint8_t*)"0123456789\0abc", INK_STATIC_TAG | 14U};
    const InkString LongRight = {(const uint8_t*)"de", INK_STATIC_TAG | 2U};
    InkString Value;
    InkString Copy;
    if (Argc > 1)
    {
        const InkString TooLong = {Empty.Ptr, INK_STATIC_TAG | INK_LEN_MASK};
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
    // Short concatenation (4 bytes <= 14-byte SSO cap) uses inline storage with zero heap allocations.
    __ink_string_concat(&Value, &Left, &Right);
    __ink_string_copy(&Copy, &Value);
    if (!inkTestStringIsInline(&Value) || !inkTestStringIsInline(&Copy) || inkTestStringLen(&Copy) != 4U || memcmp(inkTestStringData(&Copy), "a\0bc", 5U) != 0 || Allocated != 0U)
    {
        return 7;
    }
    __ink_string_free(&Value);
    __ink_string_free(&Copy);
    // Long concatenation (16 bytes > 14-byte SSO cap) allocates on the heap and deep-copies on copy.
    __ink_string_concat(&Value, &LongLeft, &LongRight);
    __ink_string_copy(&Copy, &Value);
    if (inkTestStringIsInline(&Value) || inkTestStringIsInline(&Copy) || Value.Ptr == Copy.Ptr || Value.TaggedLen != 16U || Copy.TaggedLen != 16U || memcmp(Copy.Ptr, "0123456789\0abcde", 17U) != 0)
    {
        return 7;
    }
    __ink_string_free(&Value);
    __ink_string_free(&Copy);
    // Two direct C heap allocations (16 + NUL = 17 bytes each); short Ink join stays SSO (0 heap bytes).
    if (ink_join() != 42 || Allocated != 34U || Freed != Allocated)
    {
        return 8;
    }
    // Each dynamic 16-byte switch operand owns its allocation throughout dispatch
    // and releases it exactly once on return, break or ordinary arm exit.
    for (int Mode = 0; Mode < 3; ++Mode)
    {
        const size_t Before = Allocated;
        if (ink_dispatch(Mode) != (Mode == 0 ? 7 : 8) || Allocated != Before + 17U || Freed != Allocated)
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
