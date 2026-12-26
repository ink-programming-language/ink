#include <limits.h>
#include <stdint.h>
#include <string.h>

extern int32_t ink_wrap_add(int32_t A, int32_t B);
extern int32_t ink_div(int32_t A, int32_t B);
extern int32_t ink_mod(int32_t A, int32_t B);
extern uint8_t ink_shift_u8_u64(uint8_t Value, uint64_t Count);
extern int32_t ink_shift_i32_i32(int32_t Value, int32_t Count);
extern int32_t ink_shift_signed_byte(int32_t Value, uint8_t Count);
extern int32_t ink_shift_unsigned_byte(int32_t Value, uint8_t Count);

int main(int Argc, char** Argv)
{
    const char* Mode = (Argc > 1 && Argv[1] != NULL) ? Argv[1] : "normal";
    if (strcmp(Mode, "div0") == 0)
    {
        volatile int32_t A = 10;
        volatile int32_t B = 0;
        return (int)ink_div(A, B);
    }
    if (strcmp(Mode, "negshift") == 0)
    {
        volatile int32_t V = 1;
        volatile int32_t S = -1;
        return (int)ink_shift_i32_i32(V, S);
    }

    volatile int32_t I32Max = INT32_MAX;
    volatile int32_t I32Min = INT32_MIN;
    volatile int32_t One = 1;
    volatile int32_t NegOne = -1;

    if (ink_wrap_add(I32Max, One) != INT32_MIN)
    {
        return 1;
    }
    if (ink_div(I32Min, NegOne) != INT32_MIN)
    {
        return 2;
    }
    if (ink_mod(I32Min, NegOne) != 0)
    {
        return 3;
    }
    if (ink_shift_u8_u64(1U, 7ULL) != 128U)
    {
        return 4;
    }
    if (ink_shift_u8_u64(1U, 8ULL) != 0U)
    {
        return 5;
    }
    if (ink_shift_u8_u64(1U, 256ULL) != 0U)
    {
        return 6;
    }
    if (ink_shift_i32_i32(-8, 31) != -1)
    {
        return 7;
    }
    if (ink_shift_i32_i32(-8, 32) != -1)
    {
        return 8;
    }
    if (ink_shift_i32_i32(8, 32) != 0)
    {
        return 9;
    }
    if (ink_shift_signed_byte(0x1FF, 2U) != -4)
    {
        return 10;
    }
    if (ink_shift_unsigned_byte(0x1FF, 2U) != 1020)
    {
        return 11;
    }
    return 0;
}
