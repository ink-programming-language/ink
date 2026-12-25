extern float ink_fp32_cancel(float X);
extern double ink_fp64_cancel(double X);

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
    return 0;
}
