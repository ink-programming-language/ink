#include "ink/runtime/runtime.h"

#include <math.h>

// Libm floating-point PAL wrappers driven from math_ops.def.
#define INK_MATH_UNARY(Name, F32Fn, F64Fn) \
    float __ink_f32_##Name(float X)        \
    {                                      \
        return F32Fn(X);                   \
    }                                      \
    double __ink_f64_##Name(double X)      \
    {                                      \
        return F64Fn(X);                   \
    }

#define INK_MATH_BINARY(Name, F32Fn, F64Fn)     \
    float __ink_f32_##Name(float A, float B)    \
    {                                           \
        return F32Fn(A, B);                     \
    }                                           \
    double __ink_f64_##Name(double A, double B) \
    {                                           \
        return F64Fn(A, B);                     \
    }

#define INK_MATH_TERNARY(Name, F32Fn, F64Fn)              \
    float __ink_f32_##Name(float A, float B, float C)     \
    {                                                     \
        return F32Fn(A, B, C);                            \
    }                                                     \
    double __ink_f64_##Name(double A, double B, double C) \
    {                                                     \
        return F64Fn(A, B, C);                            \
    }

#include "ink/runtime/math_ops.def"

#undef INK_MATH_UNARY
#undef INK_MATH_BINARY
#undef INK_MATH_TERNARY
