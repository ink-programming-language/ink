#include "host_status.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

extern float ink_fp32_cancel(float X);
extern double ink_fp64_cancel(double X);
extern double ink_fp64_fma_check(double A, double B, double C);
extern double ink_fp64_divide(double X, double Y);
extern uint32_t ink_fp32_bits(float X);
extern int32_t ink_fp64_to_i32(double X);
extern uint32_t ink_fp64_to_u32(double X);

int main(void)
{
    volatile float X32 = 16777216.0F;
    volatile double X64 = 9007199254740992.0;

    float R32 = ink_fp32_cancel(X32);
    double R64 = ink_fp64_cancel(X64);
    if (R32 != 0.0F)
    {
        return 1;
    }
    if (R64 != 0.0)
    {
        return 2;
    }

    /* A = 1 + 2^-27, B = 1 - 2^-27, C = -1.0:
     * Exact A * B = 1 - 2^-54 rounds to 1.0 under IEEE-754 round-to-nearest-even,
     * so non-contracted (A * B) + C == 0.0 while fused fma(A, B, C) == -2^-54 != 0.0. */
    volatile double A = 1.0 + (1.0 / 134217728.0);
    volatile double B = 1.0 - (1.0 / 134217728.0);
    volatile double C = -1.0;
    double FmaRes = ink_fp64_fma_check(A, B, C);
    if (FmaRes != 0.0)
    {
        return 3;
    }
    if (ink_fp64_divide(1.0, 0.0) != INFINITY || ink_fp64_divide(1.0, -0.0) != -INFINITY)
    {
        return 4;
    }
    const double NotANumber = ink_fp64_divide(0.0, 0.0);
    if (!isnan(NotANumber) || ink_fp64_to_i32(NotANumber) != 0 || ink_fp64_to_u32(NotANumber) != 0U)
    {
        return 5;
    }
    if (ink_fp64_to_i32(INFINITY) != INT32_MAX || ink_fp64_to_i32(-INFINITY) != INT32_MIN)
    {
        return 6;
    }
    if (ink_fp64_to_u32(INFINITY) != UINT32_MAX || ink_fp64_to_u32(-INFINITY) != 0U)
    {
        return 7;
    }
    if (ink_fp64_to_i32(2147483648.0) != INT32_MAX || ink_fp64_to_i32(-2147483649.0) != INT32_MIN || ink_fp64_to_i32(-12.75) != -12)
    {
        return 8;
    }
    if (ink_fp64_to_u32(4294967296.0) != UINT32_MAX || ink_fp64_to_u32(-1.0) != 0U || ink_fp64_to_u32(2147483648.75) != UINT32_C(2147483648))
    {
        return 9;
    }
    const uint32_t Payload = UINT32_C(0x7fc01234);
    float QuietNaN;
    memcpy(&QuietNaN, &Payload, sizeof(QuietNaN));
    if (ink_fp32_bits(QuietNaN) != Payload || ink_fp32_bits(-0.0F) != UINT32_C(0x80000000) || ink_fp32_bits(0.0F) != 0U)
    {
        return 10;
    }
    return InkHostSuccess;
}
