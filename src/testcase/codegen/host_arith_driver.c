#include "host_status.h"

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

extern int32_t ink_wrap_add(int32_t A, int32_t B);
extern int32_t ink_div(int32_t A, int32_t B);
extern int32_t ink_mod(int32_t A, int32_t B);
extern uint8_t ink_shift_u8_u64(uint8_t Value, uint64_t Count);
extern int32_t ink_shift_i32_i32(int32_t Value, int32_t Count);
extern int32_t ink_shift_signed_byte(int32_t Value, uint8_t Count);
extern int32_t ink_shift_unsigned_byte(int32_t Value, uint8_t Count);
extern bool ink_bool_direct(bool Value);
extern bool ink_bool_indirect(bool Value, bool (*Callback)(bool));

static unsigned DirectCalls;
static unsigned IndirectCalls;

bool host_bool_echo(bool Value)
{
    ++DirectCalls;
    return Value;
}

static bool hostBoolNot(bool Value)
{
    ++IndirectCalls;
    return !Value;
}

static int checkBoolCalls(void)
{
    bool (*volatile CallInk)(bool, bool (*)(bool)) = ink_bool_indirect;
    for (unsigned I = 0; I < 3; ++I)
    {
        const bool Value = (I & 1U) != 0U;
        if (ink_bool_direct(Value) != Value || DirectCalls != I + 1U)
        {
            return 1;
        }
        if (CallInk(Value, hostBoolNot) != Value || IndirectCalls != I + 1U)
        {
            return 2;
        }
    }
    return InkHostSuccess;
}

int main(int Argc, char** Argv)
{
    const char* Mode = (Argc > 1 && Argv[1] != NULL) ? Argv[1] : "normal";
    if (strcmp(Mode, "bool") == 0)
    {
        return checkBoolCalls();
    }
    if (strcmp(Mode, "div0") == 0)
    {
        volatile int32_t A = 10;
        volatile int32_t B = 0;
        (void)ink_div(A, B);
        return InkHostMissingTrap;
    }
    if (strcmp(Mode, "negshift") == 0)
    {
        volatile int32_t V = 1;
        volatile int32_t S = -1;
        (void)ink_shift_i32_i32(V, S);
        return InkHostMissingTrap;
    }
    if (strcmp(Mode, "normal") != 0)
    {
        return InkHostBadArguments;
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
