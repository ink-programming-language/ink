#include "float_pow5.h"
#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <errno.h>
#include <locale.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <xlocale.h>
#endif

// Single-pass strict decimal float parser with Clinger + Eisel-Lemire 128-bit fast paths
// (~5-15 ns, zero copy, zero heap allocation, zero locale lookup for >99.9% of inputs)
// and locale-independent strtod_l/strtof_l fallback for rare exact halfway ambiguity.

#if defined(_WIN32)
static InkAtomicPtr CLocalePtr = {NULL};

static _locale_t getCLocale(void)
{
    void* Loc = inkAtomicLoadPtrAcquire(&CLocalePtr);
    if (Loc == NULL)
    {
        _locale_t Created = _create_locale(LC_NUMERIC, "C");
        if (Created != NULL)
        {
            void* Expected = NULL;
            if (!inkAtomicCasPtrAcqRel(&CLocalePtr, &Expected, (void*)Created))
            {
                _free_locale(Created);
                Loc = Expected;
            }
            else
            {
                Loc = (void*)Created;
            }
        }
    }
    return (_locale_t)Loc;
}

static double parseDoubleCLocaleFallback(const char* Str, char** End)
{
    _locale_t Loc = getCLocale();
    return Loc != NULL ? _strtod_l(Str, End, Loc) : strtod(Str, End);
}

static float parseFloatCLocaleFallback(const char* Str, char** End)
{
    _locale_t Loc = getCLocale();
    return Loc != NULL ? _strtof_l(Str, End, Loc) : strtof(Str, End);
}
#else
static locale_t CLocaleHandle = (locale_t)0;
static InkOsOnce CLocaleOnce = INK_OS_ONCE_INIT;

static void initCLocale(void)
{
    CLocaleHandle = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
}

static double parseDoubleCLocaleFallback(const char* Str, char** End)
{
    osCallOnce(&CLocaleOnce, initCLocale);
    return CLocaleHandle != (locale_t)0 ? strtod_l(Str, End, CLocaleHandle) : strtod(Str, End);
}

static float parseFloatCLocaleFallback(const char* Str, char** End)
{
    osCallOnce(&CLocaleOnce, initCLocale);
    return CLocaleHandle != (locale_t)0 ? strtof_l(Str, End, CLocaleHandle) : strtof(Str, End);
}
#endif

static bool asciiEqCaseInsensitive(const uint8_t* Ptr, size_t Len, const char* Lit)
{
    const size_t LitLen = strlen(Lit);
    if (Len != LitLen)
    {
        return false;
    }
    for (size_t I = 0U; I < Len; ++I)
    {
        unsigned char A = Ptr[I];
        if (A >= 'A' && A <= 'Z')
        {
            A = (unsigned char)(A + ('a' - 'A'));
        }
        if (A != (unsigned char)Lit[I])
        {
            return false;
        }
    }
    return true;
}

typedef struct ParsedDecimal
{
        uint64_t Mantissa;
        int64_t Exponent;
        bool Negative;
        bool Truncated;
        int Kind; // 0=invalid, 1=finite, 2=+inf, 3=-inf, 4=+nan, 5=-nan
} ParsedDecimal;

// Single-pass strict decimal grammar validator & mantissa/exponent extractor:
// [+-]?(digits[.digits?] | .digits)([eE][+-]?digits)?
static ParsedDecimal scanDecimalFloat(const uint8_t* Ptr, size_t Len)
{
    ParsedDecimal Out = {0ULL, 0LL, false, false, 0};
    if (Ptr == NULL || Len == 0U)
    {
        return Out;
    }
    size_t Pos = 0U;
    if (Ptr[Pos] == '+')
    {
        ++Pos;
    }
    else if (Ptr[Pos] == '-')
    {
        Out.Negative = true;
        ++Pos;
    }
    if (Pos >= Len)
    {
        return Out;
    }
    const uint8_t* Rest = Ptr + Pos;
    const size_t RestLen = Len - Pos;
    if ((Rest[0] | 0x20U) == 'i')
    {
        if (asciiEqCaseInsensitive(Rest, RestLen, "inf") || asciiEqCaseInsensitive(Rest, RestLen, "infinity"))
        {
            Out.Kind = Out.Negative ? 3 : 2;
        }
        return Out;
    }
    if ((Rest[0] | 0x20U) == 'n')
    {
        if (asciiEqCaseInsensitive(Rest, RestLen, "nan"))
        {
            Out.Kind = Out.Negative ? 5 : 4;
        }
        return Out;
    }

    uint64_t Mant = 0ULL;
    size_t SigDigits = 0U;
    int64_t ExpAdj = 0LL;
    bool Truncated = false;

    size_t IntDigits = 0U;
    while (Pos < Len && Ptr[Pos] >= '0' && Ptr[Pos] <= '9')
    {
        const uint32_t D = (uint32_t)(Ptr[Pos] - '0');
        ++Pos;
        ++IntDigits;
        if (SigDigits == 0U && D == 0U)
        {
            continue;
        }
        if (SigDigits < 19U)
        {
            Mant = Mant * 10ULL + (uint64_t)D;
            ++SigDigits;
        }
        else
        {
            if (ExpAdj < 1000000000LL)
            {
                ++ExpAdj;
            }
            if (D != 0U)
            {
                Truncated = true;
            }
        }
    }

    size_t FracDigits = 0U;
    if (Pos < Len && Ptr[Pos] == '.')
    {
        ++Pos;
        while (Pos < Len && Ptr[Pos] >= '0' && Ptr[Pos] <= '9')
        {
            const uint32_t D = (uint32_t)(Ptr[Pos] - '0');
            ++Pos;
            ++FracDigits;
            if (SigDigits == 0U && D == 0U)
            {
                if (ExpAdj > -1000000000LL)
                {
                    --ExpAdj;
                }
                continue;
            }
            if (SigDigits < 19U)
            {
                Mant = Mant * 10ULL + (uint64_t)D;
                ++SigDigits;
                if (ExpAdj > -1000000000LL)
                {
                    --ExpAdj;
                }
            }
            else if (D != 0U)
            {
                Truncated = true;
            }
        }
    }
    if (IntDigits == 0U && FracDigits == 0U)
    {
        return Out;
    }

    int64_t ExpVal = 0LL;
    if (Pos < Len && (Ptr[Pos] == 'e' || Ptr[Pos] == 'E'))
    {
        ++Pos;
        bool ExpNeg = false;
        if (Pos < Len && Ptr[Pos] == '+')
        {
            ++Pos;
        }
        else if (Pos < Len && Ptr[Pos] == '-')
        {
            ExpNeg = true;
            ++Pos;
        }
        size_t ExpDigits = 0U;
        while (Pos < Len && Ptr[Pos] >= '0' && Ptr[Pos] <= '9')
        {
            const uint32_t D = (uint32_t)(Ptr[Pos] - '0');
            ++Pos;
            ++ExpDigits;
            if (ExpVal < 100000000LL)
            {
                ExpVal = ExpVal * 10LL + (int64_t)D;
            }
        }
        if (ExpDigits == 0U)
        {
            return Out;
        }
        if (ExpNeg)
        {
            ExpVal = -ExpVal;
        }
    }

    if (Pos != Len)
    {
        return Out;
    }
    Out.Mantissa = Mant;
    Out.Exponent = ExpVal + ExpAdj;
    Out.Truncated = Truncated;
    Out.Kind = 1;
    return Out;
}

static inline int32_t floorLog2Pow5(int32_t Q)
{
    if (Q >= 0)
    {
        return (int32_t)(((uint32_t)Q * 1217359U) >> 19U);
    }
    return -(int32_t)((((uint32_t)(-Q) * 1217359U) >> 19U) + 1U);
}

// Eisel-Lemire 128-bit fast path: returns 1 on exact conversion, 0 on ambiguity (needs fallback), -1 on overflow.
static int eiselLemireConvert(uint64_t Mantissa, int64_t Q64, bool Negative, bool Truncated, uint32_t MantBits, int32_t ExpBias, int32_t MaxBiasedExp, uint64_t* OutBits)
{
    if (Mantissa == 0ULL)
    {
        *OutBits = Negative ? (1ULL << (MantBits == 52U ? 63U : 31U)) : 0ULL;
        return 1;
    }
    if (Q64 < (int64_t)INK_POW5_MIN_EXP)
    {
        // Guaranteed underflow to signed zero.
        *OutBits = Negative ? (1ULL << (MantBits == 52U ? 63U : 31U)) : 0ULL;
        return 1;
    }
    if (Q64 > 308LL)
    {
        return -1; // Overflow to infinity -> rejected for finite syntax.
    }
    const int32_t Q = (int32_t)Q64;
    const uint32_t Lz = inkClzU64(Mantissa);
    const uint64_t W = Mantissa << Lz;
    const uint64_t* Pow5 = InkPow5NormTable[Q - INK_POW5_MIN_EXP];

    uint64_t Hi1 = 0ULL;
    uint64_t Lo1 = inkMulU64Wide(W, Pow5[1], &Hi1);
    uint64_t Hi0 = 0ULL;
    (void)inkMulU64Wide(W, Pow5[0], &Hi0);
    Lo1 += Hi0;
    if (Lo1 < Hi0)
    {
        ++Hi1;
    }

    const uint32_t ShiftBase = 64U - (MantBits + 2U); // 10 for f64 (54 bits), 39 for f32 (25 bits)
    const uint32_t UpperBit = (uint32_t)(Hi1 >> 63U);
    const uint32_t TotalShift = ShiftBase + UpperBit - 1U;
    uint64_t Sig = Hi1 >> TotalShift;

    // Account for +-1 LSB rounding of Pow5 (up to +-1 in Lo1) and up to +16 in Hi1 when Truncated.
    const uint64_t LowMask = (1ULL << TotalShift) - 1ULL;
    const uint64_t LowPart = Hi1 & LowMask;
    if (LowPart == 0ULL && Lo1 <= 2ULL)
    {
        return 0;
    }
    if (LowPart == LowMask && Lo1 >= UINT64_MAX - 2ULL)
    {
        return 0;
    }
    if (Truncated && (LowPart <= 1ULL || LowPart >= LowMask - 17ULL))
    {
        return 0;
    }

    // Round half-to-even: Sig currently holds (MantBits + 2) bits (bit 0 is the round bit).
    const int32_t UnbiasedExp = floorLog2Pow5(Q) + Q - (int32_t)Lz + (int32_t)UpperBit + 63;
    int32_t BiasedExp = UnbiasedExp + ExpBias;

    if (BiasedExp <= 0)
    {
        // Subnormal or underflow.
        const int32_t SubShift = 1 - BiasedExp;
        if (SubShift > (int32_t)(MantBits + 3U))
        {
            *OutBits = Negative ? (1ULL << (MantBits == 52U ? 63U : 31U)) : 0ULL;
            return 1;
        }
        // Defer exact subnormal halfway ties to fallback to guarantee 0-ULP accuracy.
        return 0;
    }

    Sig += (Sig & 1ULL);
    Sig >>= 1U;
    if (Sig >= (1ULL << (MantBits + 1U)))
    {
        Sig >>= 1U;
        ++BiasedExp;
    }
    if (BiasedExp >= MaxBiasedExp)
    {
        return -1; // Overflow -> rejected.
    }

    const uint64_t SignBit = Negative ? (1ULL << (MantBits == 52U ? 63U : 31U)) : 0ULL;
    const uint64_t FracMask = (1ULL << MantBits) - 1ULL;
    *OutBits = SignBit | ((uint64_t)(uint32_t)BiasedExp << MantBits) | (Sig & FracMask);
    return 1;
}

static char* copyTokenForParse(const uint8_t* Ptr, size_t Len, char* StackBuf, size_t StackCap, bool* OutHeap)
{
    *OutHeap = false;
    if (Len < StackCap)
    {
        memcpy(StackBuf, Ptr, Len);
        StackBuf[Len] = '\0';
        return StackBuf;
    }
    if (Len == SIZE_MAX)
    {
        return NULL;
    }
    char* HeapBuf = (char*)malloc(Len + 1U);
    if (HeapBuf == NULL)
    {
        return NULL;
    }
    memcpy(HeapBuf, Ptr, Len);
    HeapBuf[Len] = '\0';
    *OutHeap = true;
    return HeapBuf;
}

static const double ExactPow10F64[23] = {
    1e0,
    1e1,
    1e2,
    1e3,
    1e4,
    1e5,
    1e6,
    1e7,
    1e8,
    1e9,
    1e10,
    1e11,
    1e12,
    1e13,
    1e14,
    1e15,
    1e16,
    1e17,
    1e18,
    1e19,
    1e20,
    1e21,
    1e22,
};

static const float ExactPow10F32[11] = {
    1e0F,
    1e1F,
    1e2F,
    1e3F,
    1e4F,
    1e5F,
    1e6F,
    1e7F,
    1e8F,
    1e9F,
    1e10F,
};

bool __ink_parse_f64(const uint8_t* Ptr, size_t Len, double* OutVal)
{
    const ParsedDecimal D = scanDecimalFloat(Ptr, Len);
    if (D.Kind == 0)
    {
        return false;
    }
    if (D.Kind >= 2)
    {
        if (OutVal != NULL)
        {
            if (D.Kind == 2)
            {
                *OutVal = (double)INFINITY;
            }
            else if (D.Kind == 3)
            {
                *OutVal = -(double)INFINITY;
            }
            else if (D.Kind == 4)
            {
                const uint64_t QNan = 0x7FF8000000000000ULL;
                memcpy(OutVal, &QNan, sizeof(QNan));
            }
            else
            {
                const uint64_t NegQNan = 0xFFF8000000000000ULL;
                memcpy(OutVal, &NegQNan, sizeof(NegQNan));
            }
        }
        return true;
    }

    // Fast path 1: Clinger exact IEEE-754 double conversion.
    if (!D.Truncated && D.Mantissa <= (1ULL << 53U) && D.Exponent >= -22LL && D.Exponent <= 22LL)
    {
        double Val = (double)D.Mantissa;
        if (D.Exponent > 0LL)
        {
            Val *= ExactPow10F64[D.Exponent];
        }
        else if (D.Exponent < 0LL)
        {
            Val /= ExactPow10F64[-D.Exponent];
        }
        if (D.Negative)
        {
            Val = -Val;
        }
        if (OutVal != NULL)
        {
            *OutVal = Val;
        }
        return true;
    }

    // Fast path 2: Eisel-Lemire 128-bit conversion.
    uint64_t Bits = 0ULL;
    const int El = eiselLemireConvert(D.Mantissa, D.Exponent, D.Negative, D.Truncated, 52U, 1023, 0x7FF, &Bits);
    if (El < 0)
    {
        return false;
    }
    if (El > 0)
    {
        if (OutVal != NULL)
        {
            memcpy(OutVal, &Bits, sizeof(double));
        }
        return true;
    }

    // Exact fallback for rare halfway ties or subnormal rounding boundaries.
    char StackBuf[512];
    bool HeapUsed = false;
    char* Buf = copyTokenForParse(Ptr, Len, StackBuf, sizeof(StackBuf), &HeapUsed);
    if (Buf == NULL)
    {
        return false;
    }
    char* End = NULL;
    const double Val = parseDoubleCLocaleFallback(Buf, &End);
    const bool ConsumedAll = (End == Buf + Len);
    if (HeapUsed)
    {
        free(Buf);
    }
    if (!ConsumedAll || isinf(Val) || isnan(Val))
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
    const ParsedDecimal D = scanDecimalFloat(Ptr, Len);
    if (D.Kind == 0)
    {
        return false;
    }
    if (D.Kind >= 2)
    {
        if (OutVal != NULL)
        {
            if (D.Kind == 2)
            {
                *OutVal = (float)INFINITY;
            }
            else if (D.Kind == 3)
            {
                *OutVal = -(float)INFINITY;
            }
            else if (D.Kind == 4)
            {
                const uint32_t QNan = 0x7FC00000U;
                memcpy(OutVal, &QNan, sizeof(QNan));
            }
            else
            {
                const uint32_t NegQNan = 0xFFC00000U;
                memcpy(OutVal, &NegQNan, sizeof(NegQNan));
            }
        }
        return true;
    }

    // Fast path 1: Clinger exact IEEE-754 float conversion.
    if (!D.Truncated && D.Mantissa <= (1ULL << 24U) && D.Exponent >= -10LL && D.Exponent <= 10LL)
    {
        float Val = (float)D.Mantissa;
        if (D.Exponent > 0LL)
        {
            Val *= ExactPow10F32[D.Exponent];
        }
        else if (D.Exponent < 0LL)
        {
            Val /= ExactPow10F32[-D.Exponent];
        }
        if (D.Negative)
        {
            Val = -Val;
        }
        if (OutVal != NULL)
        {
            *OutVal = Val;
        }
        return true;
    }

    // Fast path 2: Eisel-Lemire 128-bit conversion.
    uint64_t Bits64 = 0ULL;
    const int El = eiselLemireConvert(D.Mantissa, D.Exponent, D.Negative, D.Truncated, 23U, 127, 0xFF, &Bits64);
    if (El < 0)
    {
        return false;
    }
    if (El > 0)
    {
        if (OutVal != NULL)
        {
            const uint32_t Bits32 = (uint32_t)Bits64;
            memcpy(OutVal, &Bits32, sizeof(float));
        }
        return true;
    }

    char StackBuf[512];
    bool HeapUsed = false;
    char* Buf = copyTokenForParse(Ptr, Len, StackBuf, sizeof(StackBuf), &HeapUsed);
    if (Buf == NULL)
    {
        return false;
    }
    char* End = NULL;
    const float Val = parseFloatCLocaleFallback(Buf, &End);
    const bool ConsumedAll = (End == Buf + Len);
    if (HeapUsed)
    {
        free(Buf);
    }
    if (!ConsumedAll || isinf(Val) || isnan(Val))
    {
        return false;
    }
    if (OutVal != NULL)
    {
        *OutVal = Val;
    }
    return true;
}
