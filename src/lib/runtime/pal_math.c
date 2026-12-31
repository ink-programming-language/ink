#include "ink/runtime/runtime.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

float __ink_f32_sqrt(float X)
{
    return sqrtf(X);
}

float __ink_f32_cbrt(float X)
{
    return cbrtf(X);
}

float __ink_f32_hypot(float X, float Y)
{
    return hypotf(X, Y);
}

float __ink_f32_pow(float X, float Y)
{
    return powf(X, Y);
}

float __ink_f32_exp(float X)
{
    return expf(X);
}

float __ink_f32_exp2(float X)
{
    return exp2f(X);
}

float __ink_f32_expm1(float X)
{
    return expm1f(X);
}

float __ink_f32_ln(float X)
{
    return logf(X);
}

float __ink_f32_log2(float X)
{
    return log2f(X);
}

float __ink_f32_log10(float X)
{
    return log10f(X);
}

float __ink_f32_log1p(float X)
{
    return log1pf(X);
}

float __ink_f32_sin(float X)
{
    return sinf(X);
}

float __ink_f32_cos(float X)
{
    return cosf(X);
}

float __ink_f32_tan(float X)
{
    return tanf(X);
}

float __ink_f32_asin(float X)
{
    return asinf(X);
}

float __ink_f32_acos(float X)
{
    return acosf(X);
}

float __ink_f32_atan(float X)
{
    return atanf(X);
}

float __ink_f32_atan2(float Y, float X)
{
    return atan2f(Y, X);
}

float __ink_f32_sinh(float X)
{
    return sinhf(X);
}

float __ink_f32_cosh(float X)
{
    return coshf(X);
}

float __ink_f32_tanh(float X)
{
    return tanhf(X);
}

float __ink_f32_asinh(float X)
{
    return asinhf(X);
}

float __ink_f32_acosh(float X)
{
    return acoshf(X);
}

float __ink_f32_atanh(float X)
{
    return atanhf(X);
}

float __ink_f32_floor(float X)
{
    return floorf(X);
}

float __ink_f32_ceil(float X)
{
    return ceilf(X);
}

float __ink_f32_round(float X)
{
    return roundf(X);
}

float __ink_f32_trunc(float X)
{
    return truncf(X);
}

float __ink_f32_fma(float A, float B, float C)
{
    return fmaf(A, B, C);
}

float __ink_f32_copysign(float Mag, float Sgn)
{
    return copysignf(Mag, Sgn);
}

double __ink_f64_sqrt(double X)
{
    return sqrt(X);
}

double __ink_f64_cbrt(double X)
{
    return cbrt(X);
}

double __ink_f64_hypot(double X, double Y)
{
    return hypot(X, Y);
}

double __ink_f64_pow(double X, double Y)
{
    return pow(X, Y);
}

double __ink_f64_exp(double X)
{
    return exp(X);
}

double __ink_f64_exp2(double X)
{
    return exp2(X);
}

double __ink_f64_expm1(double X)
{
    return expm1(X);
}

double __ink_f64_ln(double X)
{
    return log(X);
}

double __ink_f64_log2(double X)
{
    return log2(X);
}

double __ink_f64_log10(double X)
{
    return log10(X);
}

double __ink_f64_log1p(double X)
{
    return log1p(X);
}

double __ink_f64_sin(double X)
{
    return sin(X);
}

double __ink_f64_cos(double X)
{
    return cos(X);
}

double __ink_f64_tan(double X)
{
    return tan(X);
}

double __ink_f64_asin(double X)
{
    return asin(X);
}

double __ink_f64_acos(double X)
{
    return acos(X);
}

double __ink_f64_atan(double X)
{
    return atan(X);
}

double __ink_f64_atan2(double Y, double X)
{
    return atan2(Y, X);
}

double __ink_f64_sinh(double X)
{
    return sinh(X);
}

double __ink_f64_cosh(double X)
{
    return cosh(X);
}

double __ink_f64_tanh(double X)
{
    return tanh(X);
}

double __ink_f64_asinh(double X)
{
    return asinh(X);
}

double __ink_f64_acosh(double X)
{
    return acosh(X);
}

double __ink_f64_atanh(double X)
{
    return atanh(X);
}

double __ink_f64_floor(double X)
{
    return floor(X);
}

double __ink_f64_ceil(double X)
{
    return ceil(X);
}

double __ink_f64_round(double X)
{
    return round(X);
}

double __ink_f64_trunc(double X)
{
    return trunc(X);
}

double __ink_f64_fma(double A, double B, double C)
{
    return fma(A, B, C);
}

double __ink_f64_copysign(double Mag, double Sgn)
{
    return copysign(Mag, Sgn);
}

static bool isAsciiSpace(uint8_t Ch)
{
    return Ch == ' ' || Ch == '\t' || Ch == '\n' || Ch == '\r' || Ch == '\f' || Ch == '\v';
}

static bool copyStrictFloatToken(const uint8_t* Ptr, size_t Len, char* Buf, size_t Cap)
{
    if (Ptr == NULL || Len == 0U || Len >= Cap)
    {
        return false;
    }
    if (isAsciiSpace(Ptr[0]) || isAsciiSpace(Ptr[Len - 1U]))
    {
        return false;
    }
    for (size_t I = 0U; I < Len; ++I)
    {
        if (Ptr[I] == 0U)
        {
            return false;
        }
        Buf[I] = (char)Ptr[I];
    }
    Buf[Len] = '\0';
    return true;
}

bool __ink_parse_f64(const uint8_t* Ptr, size_t Len, double* OutVal)
{
    char Buf[512];
    if (!copyStrictFloatToken(Ptr, Len, Buf, sizeof(Buf)))
    {
        return false;
    }
    // Reject hexadecimal float literals to stay strictly decimal.
    if (Len >= 2U && (Buf[0] == '0' && (Buf[1] == 'x' || Buf[1] == 'X')))
    {
        return false;
    }
    if (Len >= 3U && (Buf[0] == '+' || Buf[0] == '-') && Buf[1] == '0' && (Buf[2] == 'x' || Buf[2] == 'X'))
    {
        return false;
    }
    errno = 0;
    char* End = NULL;
    const double Val = strtod(Buf, &End);
    if (End != Buf + Len)
    {
        return false;
    }
    if (OutVal != NULL)
    {
        *OutVal = Val;
    }
    return true;
}

bool __ink_parse_f32(const uint8_t* Ptr, size_t Len, float* OutVal)
{
    char Buf[512];
    if (!copyStrictFloatToken(Ptr, Len, Buf, sizeof(Buf)))
    {
        return false;
    }
    if (Len >= 2U && (Buf[0] == '0' && (Buf[1] == 'x' || Buf[1] == 'X')))
    {
        return false;
    }
    if (Len >= 3U && (Buf[0] == '+' || Buf[0] == '-') && Buf[1] == '0' && (Buf[2] == 'x' || Buf[2] == 'X'))
    {
        return false;
    }
    errno = 0;
    char* End = NULL;
    const float Val = strtof(Buf, &End);
    if (End != Buf + Len)
    {
        return false;
    }
    if (OutVal != NULL)
    {
        *OutVal = Val;
    }
    return true;
}
