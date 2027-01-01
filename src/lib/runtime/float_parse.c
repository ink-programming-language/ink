#include "ink/runtime/runtime.h"
#include "os_sync.h"

#include <ctype.h>
#include <errno.h>
#include <locale.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <xlocale.h>
#endif

// Locale-independent strict decimal float parsing with explicit overflow rejection
// and dynamic heap fallback for tokens >= 512 bytes.

#if defined(_WIN32)
static _locale_t CLocaleHandle = NULL;
static InkOsOnce CLocaleOnce = INK_OS_ONCE_INIT;

static void initCLocale(void)
{
    CLocaleHandle = _create_locale(LC_NUMERIC, "C");
}

static double parseDoubleCLocale(const char* Str, char** End)
{
    osCallOnce(&CLocaleOnce, initCLocale);
    return CLocaleHandle != NULL ? _strtod_l(Str, End, CLocaleHandle) : strtod(Str, End);
}

static float parseFloatCLocale(const char* Str, char** End)
{
    osCallOnce(&CLocaleOnce, initCLocale);
    return CLocaleHandle != NULL ? _strtof_l(Str, End, CLocaleHandle) : strtof(Str, End);
}
#else
static locale_t CLocaleHandle = (locale_t)0;
static InkOsOnce CLocaleOnce = INK_OS_ONCE_INIT;

static void initCLocale(void)
{
    CLocaleHandle = newlocale(LC_NUMERIC_MASK, "C", (locale_t)0);
}

static double parseDoubleCLocale(const char* Str, char** End)
{
    osCallOnce(&CLocaleOnce, initCLocale);
    return CLocaleHandle != (locale_t)0 ? strtod_l(Str, End, CLocaleHandle) : strtod(Str, End);
}

static float parseFloatCLocale(const char* Str, char** End)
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

// Validate strict decimal float grammar: [+-]?(digits[.digits?] | .digits)([eE][+-]?digits)?
// Returns 1 for valid finite-syntax decimal, 2 for explicit inf, 3 for -inf, 4 for NaN, 0 for invalid.
static int classifyFloatToken(const uint8_t* Ptr, size_t Len)
{
    if (Ptr == NULL || Len == 0U)
    {
        return 0;
    }
    size_t Pos = 0U;
    bool Neg = false;
    if (Ptr[Pos] == '+')
    {
        ++Pos;
    }
    else if (Ptr[Pos] == '-')
    {
        Neg = true;
        ++Pos;
    }
    if (Pos >= Len)
    {
        return 0;
    }
    const uint8_t* Rest = Ptr + Pos;
    const size_t RestLen = Len - Pos;
    if (asciiEqCaseInsensitive(Rest, RestLen, "inf") || asciiEqCaseInsensitive(Rest, RestLen, "infinity"))
    {
        return Neg ? 3 : 2;
    }
    if (asciiEqCaseInsensitive(Rest, RestLen, "nan"))
    {
        return 4;
    }

    size_t IntDigits = 0U;
    while (Pos < Len && Ptr[Pos] >= '0' && Ptr[Pos] <= '9')
    {
        ++Pos;
        ++IntDigits;
    }
    size_t FracDigits = 0U;
    if (Pos < Len && Ptr[Pos] == '.')
    {
        ++Pos;
        while (Pos < Len && Ptr[Pos] >= '0' && Ptr[Pos] <= '9')
        {
            ++Pos;
            ++FracDigits;
        }
    }
    if (IntDigits == 0U && FracDigits == 0U)
    {
        return 0;
    }
    if (Pos < Len && (Ptr[Pos] == 'e' || Ptr[Pos] == 'E'))
    {
        ++Pos;
        if (Pos < Len && (Ptr[Pos] == '+' || Ptr[Pos] == '-'))
        {
            ++Pos;
        }
        size_t ExpDigits = 0U;
        while (Pos < Len && Ptr[Pos] >= '0' && Ptr[Pos] <= '9')
        {
            ++Pos;
            ++ExpDigits;
        }
        if (ExpDigits == 0U)
        {
            return 0;
        }
    }
    return Pos == Len ? 1 : 0;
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

bool __ink_parse_f64(const uint8_t* Ptr, size_t Len, double* OutVal)
{
    const int Kind = classifyFloatToken(Ptr, Len);
    if (Kind == 0)
    {
        return false;
    }
    if (Kind == 2 || Kind == 3 || Kind == 4)
    {
        if (OutVal != NULL)
        {
            *OutVal = Kind == 2 ? (double)INFINITY : (Kind == 3 ? -(double)INFINITY : (double)NAN);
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
    errno = 0;
    char* End = NULL;
    const double Val = parseDoubleCLocale(Buf, &End);
    const int SavedErr = errno;
    const bool ConsumedAll = (End == Buf + Len);
    if (HeapUsed)
    {
        free(Buf);
    }
    // Reject finite-syntax decimal overflow to infinity (e.g. "1e500"); allow underflow to 0.0.
    if (!ConsumedAll || (SavedErr == ERANGE && isinf(Val)) || isinf(Val) || isnan(Val))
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
    const int Kind = classifyFloatToken(Ptr, Len);
    if (Kind == 0)
    {
        return false;
    }
    if (Kind == 2 || Kind == 3 || Kind == 4)
    {
        if (OutVal != NULL)
        {
            *OutVal = Kind == 2 ? (float)INFINITY : (Kind == 3 ? -(float)INFINITY : (float)NAN);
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
    errno = 0;
    char* End = NULL;
    const float Val = parseFloatCLocale(Buf, &End);
    const int SavedErr = errno;
    const bool ConsumedAll = (End == Buf + Len);
    if (HeapUsed)
    {
        free(Buf);
    }
    if (!ConsumedAll || (SavedErr == ERANGE && isinf(Val)) || isinf(Val) || isnan(Val))
    {
        return false;
    }
    if (OutVal != NULL)
    {
        *OutVal = Val;
    }
    return true;
}
