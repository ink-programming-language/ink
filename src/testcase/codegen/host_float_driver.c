extern float ink_fp32_cancel(float X);
extern double ink_fp64_cancel(double X);
extern double ink_fp64_fma_check(double A, double B, double C);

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
    return 0;
}
