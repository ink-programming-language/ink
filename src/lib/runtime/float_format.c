#include "float_pow5.h"
#include "ink/runtime/runtime.h"

#include <stdlib.h>
#include <string.h>

// Fast exact IEEE-754 binary32/binary64 shortest round-trip formatter (Ryu 128-bit)
// and zero-allocation exact fixed-point formatter matching ink::core::formatFloat bit-for-bit.

static const char DigitPairs[200] = {
    '0',
    '0',
    '0',
    '1',
    '0',
    '2',
    '0',
    '3',
    '0',
    '4',
    '0',
    '5',
    '0',
    '6',
    '0',
    '7',
    '0',
    '8',
    '0',
    '9',
    '1',
    '0',
    '1',
    '1',
    '1',
    '2',
    '1',
    '3',
    '1',
    '4',
    '1',
    '5',
    '1',
    '6',
    '1',
    '7',
    '1',
    '8',
    '1',
    '9',
    '2',
    '0',
    '2',
    '1',
    '2',
    '2',
    '2',
    '3',
    '2',
    '4',
    '2',
    '5',
    '2',
    '6',
    '2',
    '7',
    '2',
    '8',
    '2',
    '9',
    '3',
    '0',
    '3',
    '1',
    '3',
    '2',
    '3',
    '3',
    '3',
    '4',
    '3',
    '5',
    '3',
    '6',
    '3',
    '7',
    '3',
    '8',
    '3',
    '9',
    '4',
    '0',
    '4',
    '1',
    '4',
    '2',
    '4',
    '3',
    '4',
    '4',
    '4',
    '5',
    '4',
    '6',
    '4',
    '7',
    '4',
    '8',
    '4',
    '9',
    '5',
    '0',
    '5',
    '1',
    '5',
    '2',
    '5',
    '3',
    '5',
    '4',
    '5',
    '5',
    '5',
    '6',
    '5',
    '7',
    '5',
    '8',
    '5',
    '9',
    '6',
    '0',
    '6',
    '1',
    '6',
    '2',
    '6',
    '3',
    '6',
    '4',
    '6',
    '5',
    '6',
    '6',
    '6',
    '7',
    '6',
    '8',
    '6',
    '9',
    '7',
    '0',
    '7',
    '1',
    '7',
    '2',
    '7',
    '3',
    '7',
    '4',
    '7',
    '5',
    '7',
    '6',
    '7',
    '7',
    '7',
    '8',
    '7',
    '9',
    '8',
    '0',
    '8',
    '1',
    '8',
    '2',
    '8',
    '3',
    '8',
    '4',
    '8',
    '5',
    '8',
    '6',
    '8',
    '7',
    '8',
    '8',
    '8',
    '9',
    '9',
    '0',
    '9',
    '1',
    '9',
    '2',
    '9',
    '3',
    '9',
    '4',
    '9',
    '5',
    '9',
    '6',
    '9',
    '7',
    '9',
    '8',
    '9',
    '9',
};

static inline uint32_t pow5Bits(uint32_t E)
{
    return ((E * 1217359U) >> 19U) + 1U;
}

static inline uint32_t log10Pow2(uint32_t E)
{
    return (E * 78913U) >> 18U;
}

static inline uint32_t log10Pow5(uint32_t E)
{
    return (E * 732923U) >> 20U;
}

static inline uint64_t mulShift64(uint64_t M, const uint64_t Mul[2], uint32_t Shift)
{
    uint64_t Hi0 = 0ULL;
    uint64_t Hi1 = 0ULL;
    (void)inkMulU64Wide(M, Mul[0], &Hi0);
    const uint64_t Lo1 = inkMulU64Wide(M, Mul[1], &Hi1);
    const uint64_t Sum = Hi0 + Lo1;
    const uint64_t Top = Hi1 + (Sum < Hi0 ? 1ULL : 0ULL);
    const uint32_t S = Shift - 64U;
    if (S >= 64U)
    {
        return Top >> (S - 64U);
    }
    if (S == 0U)
    {
        return Sum;
    }
    return (Sum >> S) | (Top << (64U - S));
}

static inline bool multipleOfPowerOf5(uint64_t Value, uint32_t P)
{
    uint32_t Count = 0U;
    while (Count < P && (Value % 5ULL) == 0ULL)
    {
        Value /= 5ULL;
        ++Count;
    }
    return Count >= P;
}

static inline size_t formatU64Digits(uint64_t Value, char* Out)
{
    char Tmp[24];
    size_t Pos = sizeof(Tmp);
    while (Value >= 100ULL)
    {
        const uint32_t Rem = (uint32_t)(Value % 100ULL);
        Value /= 100ULL;
        Pos -= 2U;
        Tmp[Pos] = DigitPairs[Rem * 2U];
        Tmp[Pos + 1U] = DigitPairs[Rem * 2U + 1U];
    }
    if (Value >= 10ULL)
    {
        const uint32_t Rem = (uint32_t)Value;
        Pos -= 2U;
        Tmp[Pos] = DigitPairs[Rem * 2U];
        Tmp[Pos + 1U] = DigitPairs[Rem * 2U + 1U];
    }
    else
    {
        Tmp[--Pos] = (char)('0' + (uint32_t)Value);
    }
    const size_t Len = sizeof(Tmp) - Pos;
    memcpy(Out, Tmp + Pos, Len);
    return Len;
}

static size_t formatSignedI32(char* Out, int32_t Value)
{
    size_t Pos = 0U;
    uint32_t Mag = 0U;
    if (Value < 0)
    {
        Out[Pos++] = '-';
        Mag = (uint32_t)(-(int64_t)Value);
    }
    else
    {
        Mag = (uint32_t)Value;
    }
    Pos += formatU64Digits((uint64_t)Mag, Out + Pos);
    return Pos;
}

static void ryuShortest(uint64_t IeeeMant, uint32_t IeeeExp, uint32_t MantBits, int32_t ExpBias, char* OutDigits, size_t* OutDigitCount, int32_t* OutLeadExp)
{
    int32_t E2 = 0;
    uint64_t M2 = 0ULL;
    if (IeeeExp == 0U)
    {
        E2 = 1 - ExpBias - (int32_t)MantBits - 2;
        M2 = IeeeMant;
    }
    else
    {
        E2 = (int32_t)IeeeExp - ExpBias - (int32_t)MantBits - 2;
        M2 = (1ULL << MantBits) | IeeeMant;
    }

    const bool AcceptBounds = (M2 & 1ULL) == 0ULL;
    const uint64_t Mv = 4ULL * M2;
    const uint32_t MmShift = (IeeeMant != 0ULL || IeeeExp <= 1U) ? 1U : 0U;

    uint64_t Vr = 0ULL;
    uint64_t Vp = 0ULL;
    uint64_t Vm = 0ULL;
    int32_t E10 = 0;
    bool VrIsTrailingZeros = false;
    bool VmIsTrailingZeros = false;

    if (E2 >= 0)
    {
        const uint32_t Q = log10Pow2((uint32_t)E2) - (E2 > 3 ? 1U : 0U);
        E10 = (int32_t)Q;
        if (Q == 0U)
        {
            const uint32_t Sh = (uint32_t)E2;
            Vr = Mv << Sh;
            Vp = (Mv + 2ULL) << Sh;
            Vm = (Mv - 1ULL - (uint64_t)MmShift) << Sh;
            VrIsTrailingZeros = true;
            if (AcceptBounds)
            {
                VmIsTrailingZeros = true;
            }
            else
            {
                --Vp;
            }
        }
        else
        {
            const uint32_t K = 127U + pow5Bits(Q);
            const uint32_t Shift = (uint32_t)(-E2 + (int32_t)Q + (int32_t)K);
            const uint64_t* Mul = InkPow5NormTable[(int32_t)(-INK_POW5_MIN_EXP) - (int32_t)Q];
            Vr = mulShift64(Mv, Mul, Shift);
            Vp = mulShift64(Mv + 2ULL, Mul, Shift);
            Vm = mulShift64(Mv - 1ULL - (uint64_t)MmShift, Mul, Shift);
            if (Q <= 21U)
            {
                if ((Mv % 5ULL) == 0ULL)
                {
                    VrIsTrailingZeros = multipleOfPowerOf5(Mv, Q);
                }
                else if (AcceptBounds)
                {
                    VmIsTrailingZeros = multipleOfPowerOf5(Mv - 1ULL - (uint64_t)MmShift, Q);
                }
                else
                {
                    Vp -= multipleOfPowerOf5(Mv + 2ULL, Q) ? 1ULL : 0ULL;
                }
            }
        }
    }
    else
    {
        const uint32_t NegE2 = (uint32_t)(-E2);
        const uint32_t Q = log10Pow5(NegE2) - (NegE2 > 1U ? 1U : 0U);
        E10 = (int32_t)Q + E2;
        const uint32_t I = NegE2 - Q;
        const int32_t K = (int32_t)pow5Bits(I) - 128;
        const uint32_t Shift = (uint32_t)((int32_t)Q - K);
        const uint64_t* Mul = InkPow5NormTable[(int32_t)(-INK_POW5_MIN_EXP) + (int32_t)I];
        Vr = mulShift64(Mv, Mul, Shift);
        Vp = mulShift64(Mv + 2ULL, Mul, Shift);
        Vm = mulShift64(Mv - 1ULL - (uint64_t)MmShift, Mul, Shift);
        if (Q <= 1U)
        {
            VrIsTrailingZeros = true;
            if (AcceptBounds)
            {
                VmIsTrailingZeros = (MmShift == 1U);
            }
            else
            {
                --Vp;
            }
        }
        else if (Q < 63U)
        {
            VrIsTrailingZeros = (Mv & ((1ULL << (Q - 1U)) - 1ULL)) == 0ULL;
        }
    }

    uint32_t LastRemovedDigit = 0U;
    uint64_t Output = 0ULL;
    if (VmIsTrailingZeros || VrIsTrailingZeros)
    {
        for (;;)
        {
            const uint64_t VpDiv10 = Vp / 10ULL;
            const uint64_t VmDiv10 = Vm / 10ULL;
            if (VpDiv10 <= VmDiv10)
            {
                break;
            }
            const uint32_t VmMod10 = (uint32_t)(Vm - VmDiv10 * 10ULL);
            const uint64_t VrDiv10 = Vr / 10ULL;
            const uint32_t VrMod10 = (uint32_t)(Vr - VrDiv10 * 10ULL);
            VmIsTrailingZeros &= (VmMod10 == 0U);
            VrIsTrailingZeros &= (LastRemovedDigit == 0U);
            LastRemovedDigit = VrMod10;
            Vr = VrDiv10;
            Vp = VpDiv10;
            Vm = VmDiv10;
            ++E10;
        }
        if (VmIsTrailingZeros)
        {
            for (;;)
            {
                const uint64_t VmDiv10 = Vm / 10ULL;
                const uint32_t VmMod10 = (uint32_t)(Vm - VmDiv10 * 10ULL);
                if (VmMod10 != 0U)
                {
                    break;
                }
                const uint64_t VpDiv10 = Vp / 10ULL;
                const uint64_t VrDiv10 = Vr / 10ULL;
                const uint32_t VrMod10 = (uint32_t)(Vr - VrDiv10 * 10ULL);
                VrIsTrailingZeros &= (LastRemovedDigit == 0U);
                LastRemovedDigit = VrMod10;
                Vr = VrDiv10;
                Vp = VpDiv10;
                Vm = VmDiv10;
                ++E10;
            }
        }
        if (VrIsTrailingZeros && LastRemovedDigit == 5U && (Vr & 1ULL) == 0ULL)
        {
            LastRemovedDigit = 4U;
        }
        Output = Vr + (((Vr == Vm && (!AcceptBounds || !VmIsTrailingZeros)) || LastRemovedDigit >= 5U) ? 1ULL : 0ULL);
    }
    else
    {
        while (Vp / 100ULL > Vm / 100ULL)
        {
            const uint64_t VpDiv100 = Vp / 100ULL;
            const uint64_t VmDiv100 = Vm / 100ULL;
            const uint64_t VrDiv100 = Vr / 100ULL;
            LastRemovedDigit = (uint32_t)((Vr - VrDiv100 * 100ULL) / 10ULL);
            Vr = VrDiv100;
            Vp = VpDiv100;
            Vm = VmDiv100;
            E10 += 2;
        }
        for (;;)
        {
            const uint64_t VpDiv10 = Vp / 10ULL;
            const uint64_t VmDiv10 = Vm / 10ULL;
            if (VpDiv10 <= VmDiv10)
            {
                break;
            }
            const uint64_t VrDiv10 = Vr / 10ULL;
            LastRemovedDigit = (uint32_t)(Vr - VrDiv10 * 10ULL);
            Vr = VrDiv10;
            Vp = VpDiv10;
            Vm = VmDiv10;
            ++E10;
        }
        Output = Vr + ((Vr == Vm || LastRemovedDigit >= 5U) ? 1ULL : 0ULL);
    }

    while (Output >= 10ULL && (Output % 10ULL) == 0ULL)
    {
        Output /= 10ULL;
        ++E10;
    }

    const size_t Count = formatU64Digits(Output, OutDigits);
    *OutDigitCount = Count;
    *OutLeadExp = E10 + (int32_t)Count - 1;
}

static void storeStaticFormattedString(InkString* Out, const char* StaticLiteral, size_t Length)
{
    Out->ptr = (const uint8_t*)StaticLiteral;
    Out->tagged_len = Length | INK_STRING_STATIC_TAG;
}

static void formatDecimalDigits(InkString* Out, bool Negative, double Magnitude, const char* Digits, size_t DigitCount, int32_t LeadExp)
{
    char Buf[64];
    size_t Pos = 0U;
    if (Negative)
    {
        Buf[Pos++] = '-';
    }

    if (Magnitude < 1e-4 || Magnitude >= 1e16)
    {
        Buf[Pos++] = Digits[0];
        if (DigitCount > 1U)
        {
            Buf[Pos++] = '.';
            memcpy(Buf + Pos, Digits + 1U, DigitCount - 1U);
            Pos += DigitCount - 1U;
        }
        Buf[Pos++] = 'e';
        Pos += formatSignedI32(Buf + Pos, LeadExp);
        __ink_string_from_utf8(Out, (const uint8_t*)Buf, Pos);
        return;
    }

    if (LeadExp < 0)
    {
        Buf[Pos++] = '0';
        Buf[Pos++] = '.';
        for (int32_t Z = 0; Z < (-LeadExp - 1); ++Z)
        {
            Buf[Pos++] = '0';
        }
        memcpy(Buf + Pos, Digits, DigitCount);
        Pos += DigitCount;
    }
    else
    {
        const size_t IntDigits = (size_t)LeadExp + 1U;
        if (IntDigits < DigitCount)
        {
            memcpy(Buf + Pos, Digits, IntDigits);
            Pos += IntDigits;
            Buf[Pos++] = '.';
            memcpy(Buf + Pos, Digits + IntDigits, DigitCount - IntDigits);
            Pos += DigitCount - IntDigits;
        }
        else
        {
            memcpy(Buf + Pos, Digits, DigitCount);
            Pos += DigitCount;
            for (size_t Z = DigitCount; Z < IntDigits; ++Z)
            {
                Buf[Pos++] = '0';
            }
            Buf[Pos++] = '.';
            Buf[Pos++] = '0';
        }
    }
    __ink_string_from_utf8(Out, (const uint8_t*)Buf, Pos);
}

void __ink_f32_to_string(InkString* Out, float Value)
{
    if (Out == NULL)
    {
        return;
    }
    uint32_t Bits = 0U;
    memcpy(&Bits, &Value, sizeof(Bits));
    const bool Negative = (Bits >> 31U) != 0U;
    const uint32_t RawExp = (Bits >> 23U) & 0xFFU;
    const uint32_t RawFrac = Bits & 0x7FFFFFU;
    // Check special values before converting to double so signaling NaNs never raise FE_INVALID.
    if (RawExp == 0xFFU)
    {
        if (RawFrac != 0U)
        {
            storeStaticFormattedString(Out, "NaN", 3U);
        }
        else
        {
            storeStaticFormattedString(Out, Negative ? "-inf" : "inf", Negative ? 4U : 3U);
        }
        return;
    }
    if (RawExp == 0U && RawFrac == 0U)
    {
        storeStaticFormattedString(Out, Negative ? "-0.0" : "0.0", Negative ? 4U : 3U);
        return;
    }
    const uint32_t AbsBits = Bits & 0x7FFFFFFFU;
    float AbsF32 = 0.0F;
    memcpy(&AbsF32, &AbsBits, sizeof(AbsF32));

    char Digits[32];
    size_t DigitCount = 0U;
    int32_t LeadExp = 0;
    ryuShortest((uint64_t)RawFrac, RawExp, 23U, 127, Digits, &DigitCount, &LeadExp);
    formatDecimalDigits(Out, Negative, (double)AbsF32, Digits, DigitCount, LeadExp);
}

void __ink_f64_to_string(InkString* Out, double Value)
{
    if (Out == NULL)
    {
        return;
    }
    uint64_t Bits = 0U;
    memcpy(&Bits, &Value, sizeof(Bits));
    const bool Negative = (Bits >> 63U) != 0U;
    const uint32_t RawExp = (uint32_t)((Bits >> 52U) & 0x7FFU);
    const uint64_t RawFrac = Bits & 0xFFFFFFFFFFFFFULL;
    if (RawExp == 0x7FFU)
    {
        if (RawFrac != 0ULL)
        {
            storeStaticFormattedString(Out, "NaN", 3U);
        }
        else
        {
            storeStaticFormattedString(Out, Negative ? "-inf" : "inf", Negative ? 4U : 3U);
        }
        return;
    }
    if (RawExp == 0U && RawFrac == 0ULL)
    {
        storeStaticFormattedString(Out, Negative ? "-0.0" : "0.0", Negative ? 4U : 3U);
        return;
    }
    const uint64_t AbsBits = Bits & 0x7FFFFFFFFFFFFFFFULL;
    double AbsF64 = 0.0;
    memcpy(&AbsF64, &AbsBits, sizeof(AbsF64));

    char Digits[32];
    size_t DigitCount = 0U;
    int32_t LeadExp = 0;
    ryuShortest(RawFrac, RawExp, 52U, 1023, Digits, &DigitCount, &LeadExp);
    formatDecimalDigits(Out, Negative, AbsF64, Digits, DigitCount, LeadExp);
}

// ============================================================================
// Zero-allocation exact fixed-point f64 formatter (__ink_f64_to_fixed_buf)
// ============================================================================

typedef struct FixedOutWriter
{
        uint8_t* Buf;
        size_t Cap;
        size_t Len;
} FixedOutWriter;

static inline void fixedWriteByte(FixedOutWriter* W, uint8_t Ch)
{
    if (W->Buf != NULL && W->Len < W->Cap)
    {
        W->Buf[W->Len] = Ch;
    }
    ++W->Len;
}

static inline void fixedWriteSlice(FixedOutWriter* W, const char* Src, size_t Count)
{
    if (Count == 0U)
    {
        return;
    }
    if (W->Buf != NULL && W->Len < W->Cap)
    {
        const size_t Avail = W->Cap - W->Len;
        const size_t Copy = Count < Avail ? Count : Avail;
        memcpy(W->Buf + W->Len, Src, Copy);
    }
    W->Len += Count;
}

static inline void fixedWriteZeros(FixedOutWriter* W, size_t Count)
{
    if (Count == 0U)
    {
        return;
    }
    if (W->Buf != NULL && W->Len < W->Cap)
    {
        const size_t Avail = W->Cap - W->Len;
        const size_t Fill = Count < Avail ? Count : Avail;
        memset(W->Buf + W->Len, '0', Fill);
    }
    W->Len += Count;
}

static size_t emitFixedZeroBuf(FixedOutWriter* W, bool Negative, size_t Precision)
{
    if (Negative)
    {
        fixedWriteByte(W, (uint8_t)'-');
    }
    fixedWriteByte(W, (uint8_t)'0');
    if (Precision > 0U)
    {
        fixedWriteByte(W, (uint8_t)'.');
        fixedWriteZeros(W, Precision);
    }
    return W->Len;
}

// Fast exact path for moderate integers and common fixed-point values (0 BigInts, 0 heap allocs).
static bool tryFormatFixedFast(FixedOutWriter* W, bool Negative, uint64_t Mantissa, int32_t BinaryExp, size_t Precision)
{
    // Case 1: Exact integer <= 2^64 - 1 (BinaryExp in [0, 11] since Mantissa < 2^53).
    if (BinaryExp >= 0 && BinaryExp <= 11)
    {
        const uint64_t IntVal = Mantissa << (uint32_t)BinaryExp;
        char IntBuf[24];
        const size_t IntLen = formatU64Digits(IntVal, IntBuf);
        if (Negative)
        {
            fixedWriteByte(W, (uint8_t)'-');
        }
        fixedWriteSlice(W, IntBuf, IntLen);
        if (Precision > 0U)
        {
            fixedWriteByte(W, (uint8_t)'.');
            fixedWriteZeros(W, Precision);
        }
        return true;
    }

    // Case 2: Exact fractional binary64 where Mantissa * 5^Precision fits cleanly in 128 bits.
    // 5^15 = 30517578125 < 2^35, Mantissa < 2^53 => product < 2^88, easily fits in 128 bits!
    if (BinaryExp < 0 && BinaryExp >= -60 && Precision <= 15U)
    {
        static const uint64_t Pow5Small[16] = {
            1ULL,
            5ULL,
            25ULL,
            125ULL,
            625ULL,
            3125ULL,
            15625ULL,
            78125ULL,
            390625ULL,
            1953125ULL,
            9765625ULL,
            48828125ULL,
            244140625ULL,
            1220703125ULL,
            6103515625ULL,
            30517578125ULL,
        };
        const int32_t Shift = -BinaryExp - (int32_t)Precision;
        uint64_t ProdHi = 0ULL;
        const uint64_t ProdLo = inkMulU64Wide(Mantissa, Pow5Small[Precision], &ProdHi);
        uint64_t Scaled = 0ULL;
        if (Shift <= 0)
        {
            const uint32_t Lsh = (uint32_t)(-Shift);
            // Only take fast path when shifted scaled integer fits in uint64_t (< 2^64).
            if (ProdHi != 0ULL || Lsh >= 64U || (Lsh > 0U && (ProdLo >> (64U - Lsh)) != 0ULL))
            {
                return false;
            }
            Scaled = ProdLo << Lsh;
        }
        else if (Shift < 64)
        {
            const uint32_t S = (uint32_t)Shift;
            if ((ProdHi >> S) != 0ULL)
            {
                return false;
            }
            const uint64_t Quot = (ProdLo >> S) | (ProdHi << (64U - S));
            const uint64_t Half = 1ULL << (S - 1U);
            const uint64_t Rem = ProdLo & ((1ULL << S) - 1ULL);
            const bool RoundUp = (Rem > Half) || (Rem == Half && (Quot & 1ULL) != 0ULL);
            if (RoundUp && Quot == UINT64_MAX)
            {
                return false;
            }
            Scaled = Quot + (RoundUp ? 1ULL : 0ULL);
        }
        else if (Shift == 64)
        {
            const uint64_t Quot = ProdHi;
            const uint64_t Half = 1ULL << 63U;
            const bool RoundUp = (ProdLo > Half) || (ProdLo == Half && (Quot & 1ULL) != 0ULL);
            if (RoundUp && Quot == UINT64_MAX)
            {
                return false;
            }
            Scaled = Quot + (RoundUp ? 1ULL : 0ULL);
        }
        else
        {
            // Shift > 64: Quot = ProdHi >> (Shift - 64)
            const uint32_t S = (uint32_t)(Shift - 64);
            if (S >= 64U)
            {
                return emitFixedZeroBuf(W, Negative, Precision), true;
            }
            const uint64_t Quot = ProdHi >> S;
            const uint64_t HalfHi = 1ULL << (S - 1U);
            const uint64_t RemHi = ProdHi & ((1ULL << S) - 1ULL);
            const bool RoundUp = (RemHi > HalfHi) || (RemHi == HalfHi && (ProdLo != 0ULL || (Quot & 1ULL) != 0ULL));
            Scaled = Quot + (RoundUp ? 1ULL : 0ULL);
        }

        char Raw[24];
        const size_t RawLen = formatU64Digits(Scaled, Raw);
        if (Negative)
        {
            fixedWriteByte(W, (uint8_t)'-');
        }
        if (Precision == 0U)
        {
            fixedWriteSlice(W, Raw, RawLen);
            return true;
        }
        if (RawLen <= Precision)
        {
            fixedWriteByte(W, (uint8_t)'0');
            fixedWriteByte(W, (uint8_t)'.');
            fixedWriteZeros(W, Precision - RawLen);
            fixedWriteSlice(W, Raw, RawLen);
        }
        else
        {
            const size_t IntLen = RawLen - Precision;
            fixedWriteSlice(W, Raw, IntLen);
            fixedWriteByte(W, (uint8_t)'.');
            fixedWriteSlice(W, Raw + IntLen, Precision);
        }
        return true;
    }

    return false;
}

// Stack-only exact BigInt fallback for extreme exponents or Precision > 15 (0 heap allocations).
enum
{
    INK_BIGINT_MAX_LIMBS = 64,
    INK_MAX_EXACT_F64_SIG_DIGITS = 1152,
};

typedef struct InkBigInt
{
        uint32_t Limbs[INK_BIGINT_MAX_LIMBS];
        size_t Length;
} InkBigInt;

static void bigSetU64(InkBigInt* Out, uint64_t Value)
{
    if (Value == 0ULL)
    {
        Out->Length = 0U;
        return;
    }
    Out->Limbs[0] = (uint32_t)(Value & 0xFFFFFFFFULL);
    if (Value > 0xFFFFFFFFULL)
    {
        Out->Limbs[1] = (uint32_t)(Value >> 32U);
        Out->Length = 2U;
    }
    else
    {
        Out->Length = 1U;
    }
}

static void bigTrim(InkBigInt* Value)
{
    while (Value->Length > 0U && Value->Limbs[Value->Length - 1U] == 0U)
    {
        --Value->Length;
    }
}

static void bigCopy(InkBigInt* Dst, const InkBigInt* Src)
{
    Dst->Length = Src->Length;
    if (Src->Length > 0U)
    {
        memcpy(Dst->Limbs, Src->Limbs, Src->Length * sizeof(uint32_t));
    }
}

static int bigCmp(const InkBigInt* Left, const InkBigInt* Right)
{
    if (Left->Length != Right->Length)
    {
        return Left->Length < Right->Length ? -1 : 1;
    }
    for (size_t I = Left->Length; I > 0U; --I)
    {
        const uint32_t A = Left->Limbs[I - 1U];
        const uint32_t B = Right->Limbs[I - 1U];
        if (A != B)
        {
            return A < B ? -1 : 1;
        }
    }
    return 0;
}

static void bigSubInPlace(InkBigInt* Left, const InkBigInt* Right)
{
    uint64_t Borrow = 0ULL;
    for (size_t I = 0U; I < Left->Length; ++I)
    {
        const uint64_t A = (uint64_t)Left->Limbs[I];
        const uint64_t B = (I < Right->Length ? (uint64_t)Right->Limbs[I] : 0ULL) + Borrow;
        if (A >= B)
        {
            Left->Limbs[I] = (uint32_t)(A - B);
            Borrow = 0ULL;
        }
        else
        {
            Left->Limbs[I] = (uint32_t)((1ULL << 32U) + A - B);
            Borrow = 1ULL;
        }
    }
    bigTrim(Left);
}

static void bigMulU32(InkBigInt* Value, uint32_t Factor)
{
    if (Value->Length == 0U || Factor == 1U)
    {
        return;
    }
    if (Factor == 0U)
    {
        Value->Length = 0U;
        return;
    }
    uint64_t Carry = 0ULL;
    for (size_t I = 0U; I < Value->Length; ++I)
    {
        const uint64_t Prod = (uint64_t)Value->Limbs[I] * (uint64_t)Factor + Carry;
        Value->Limbs[I] = (uint32_t)(Prod & 0xFFFFFFFFULL);
        Carry = Prod >> 32U;
    }
    if (Carry != 0ULL)
    {
        if (Value->Length >= INK_BIGINT_MAX_LIMBS)
        {
            __ink_trap(INK_TRAP_CAPACITY_OVERFLOW);
        }
        Value->Limbs[Value->Length++] = (uint32_t)Carry;
    }
}

static void bigShiftLeft(InkBigInt* Value, uint32_t Shift)
{
    if (Value->Length == 0U || Shift == 0U)
    {
        return;
    }
    const size_t WordShift = (size_t)(Shift / 32U);
    const uint32_t BitShift = Shift % 32U;
    const size_t OldLen = Value->Length;
    const size_t MaxRequired = OldLen + WordShift + (BitShift != 0U ? 1U : 0U);
    if (WordShift >= INK_BIGINT_MAX_LIMBS || MaxRequired > INK_BIGINT_MAX_LIMBS)
    {
        __ink_trap(INK_TRAP_CAPACITY_OVERFLOW);
    }
    if (BitShift == 0U)
    {
        for (size_t I = OldLen; I > 0U; --I)
        {
            Value->Limbs[I - 1U + WordShift] = Value->Limbs[I - 1U];
        }
        memset(Value->Limbs, 0, WordShift * sizeof(uint32_t));
        Value->Length = OldLen + WordShift;
        return;
    }
    bool HasExtra = false;
    for (size_t I = OldLen; I > 0U; --I)
    {
        const uint32_t Cur = Value->Limbs[I - 1U];
        const uint32_t High = Cur >> (32U - BitShift);
        if (I == OldLen && High != 0U)
        {
            Value->Limbs[OldLen + WordShift] = High;
            HasExtra = true;
        }
        else if (I < OldLen)
        {
            Value->Limbs[I + WordShift] |= High;
        }
        Value->Limbs[I - 1U + WordShift] = Cur << BitShift;
    }
    memset(Value->Limbs, 0, WordShift * sizeof(uint32_t));
    Value->Length = OldLen + WordShift + (HasExtra ? 1U : 0U);
    bigTrim(Value);
}

static void bigMulPow10(InkBigInt* Value, uint32_t Exp10)
{
    while (Exp10 >= 9U)
    {
        bigMulU32(Value, 1000000000U);
        Exp10 -= 9U;
    }
    static const uint32_t Pow10Table[9] = {
        1U,
        10U,
        100U,
        1000U,
        10000U,
        100000U,
        1000000U,
        10000000U,
        100000000U,
    };
    if (Exp10 > 0U)
    {
        bigMulU32(Value, Pow10Table[Exp10]);
    }
}

static uint32_t bigDivDigit(InkBigInt* Numerator, const InkBigInt* Denominator)
{
    uint32_t Digit = 0U;
    while (bigCmp(Numerator, Denominator) >= 0)
    {
        bigSubInPlace(Numerator, Denominator);
        ++Digit;
    }
    return Digit;
}

static int32_t estimateFloorLog10Pow2(int32_t HighBit)
{
    const int64_t Scaled = (int64_t)HighBit * 315653LL;
    return (int32_t)(Scaled >= 0 ? (Scaled >> 20) : -((-Scaled + ((1LL << 20) - 1LL)) >> 20));
}

size_t __ink_f64_to_fixed_buf(double Value, size_t Precision, uint8_t* OutBuf, size_t OutCap)
{
    FixedOutWriter W = {OutBuf, OutCap, 0U};
    uint64_t Bits = 0ULL;
    memcpy(&Bits, &Value, sizeof(Bits));
    const bool Negative = (Bits >> 63U) != 0U;
    const uint32_t RawExp = (uint32_t)((Bits >> 52U) & 0x7FFU);
    const uint64_t RawFrac = Bits & 0xFFFFFFFFFFFFFULL;

    if (RawExp == 0x7FFU)
    {
        if (RawFrac != 0ULL)
        {
            fixedWriteSlice(&W, "NaN", 3U);
        }
        else if (Negative)
        {
            fixedWriteSlice(&W, "-inf", 4U);
        }
        else
        {
            fixedWriteSlice(&W, "inf", 3U);
        }
        return W.Len;
    }
    if (Precision > INK_STRING_LEN_MASK - 64U)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    if (RawExp == 0U && RawFrac == 0ULL)
    {
        return emitFixedZeroBuf(&W, Negative, Precision);
    }

    uint64_t Mantissa = 0ULL;
    int32_t BinaryExp = 0;
    if (RawExp == 0U)
    {
        Mantissa = RawFrac;
        BinaryExp = 1 - 1023 - 52;
    }
    else
    {
        Mantissa = (1ULL << 52U) | RawFrac;
        BinaryExp = (int32_t)RawExp - 1023 - 52;
    }

    if (tryFormatFixedFast(&W, Negative, Mantissa, BinaryExp, Precision))
    {
        return W.Len;
    }

    InkBigInt R;
    InkBigInt S;
    if (BinaryExp >= 0)
    {
        bigSetU64(&R, Mantissa);
        bigShiftLeft(&R, (uint32_t)BinaryExp);
        bigSetU64(&S, 1ULL);
    }
    else
    {
        bigSetU64(&R, Mantissa);
        bigSetU64(&S, 1ULL);
        bigShiftLeft(&S, (uint32_t)(-BinaryExp));
    }

    const int32_t HighBit = BinaryExp + (int32_t)(64U - inkClzU64(Mantissa)) - 1;
    int32_t K = estimateFloorLog10Pow2(HighBit) + 1;
    if (K >= 0)
    {
        bigMulPow10(&S, (uint32_t)K);
    }
    else
    {
        bigMulPow10(&R, (uint32_t)(-K));
    }
    for (;;)
    {
        if (bigCmp(&R, &S) >= 0)
        {
            bigMulU32(&S, 10U);
            ++K;
        }
        else
        {
            InkBigInt Scaled;
            bigCopy(&Scaled, &R);
            bigMulU32(&Scaled, 10U);
            if (bigCmp(&Scaled, &S) < 0)
            {
                bigMulU32(&R, 10U);
                --K;
            }
            else
            {
                break;
            }
        }
    }

    int32_t LeadExp = K - 1;
    if (LeadExp < 0 && Precision < (size_t)(-LeadExp - 1))
    {
        return emitFixedZeroBuf(&W, Negative, Precision);
    }

    if (LeadExp < 0 && Precision == (size_t)(-LeadExp - 1))
    {
        InkBigInt TwoR;
        bigCopy(&TwoR, &R);
        bigShiftLeft(&TwoR, 1U);
        if (bigCmp(&TwoR, &S) <= 0)
        {
            return emitFixedZeroBuf(&W, Negative, Precision);
        }
        if (Negative)
        {
            fixedWriteByte(&W, (uint8_t)'-');
        }
        if (Precision == 0U)
        {
            fixedWriteByte(&W, (uint8_t)'1');
        }
        else
        {
            fixedWriteByte(&W, (uint8_t)'0');
            fixedWriteByte(&W, (uint8_t)'.');
            if (Precision > 1U)
            {
                fixedWriteZeros(&W, Precision - 1U);
            }
            fixedWriteByte(&W, (uint8_t)'1');
        }
        return W.Len;
    }

    size_t SigDigits = 0U;
    if (LeadExp >= 0)
    {
        const size_t Prefix = (size_t)LeadExp + 1U;
        if (Prefix > INK_STRING_LEN_MASK - 16U || Precision > INK_STRING_LEN_MASK - 16U - Prefix)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        SigDigits = Prefix + Precision;
    }
    else
    {
        const size_t NegLead = (size_t)(-LeadExp - 1);
        SigDigits = Precision - NegLead;
        if (SigDigits > INK_STRING_LEN_MASK - 16U)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
    }

    // Exact IEEE-754 f64 never generates > 1077 non-zero digits before R == 0; stack buffer never overflows.
    char Digits[INK_MAX_EXACT_F64_SIG_DIGITS + 2U];
    const size_t MaxGen = SigDigits < INK_MAX_EXACT_F64_SIG_DIGITS ? SigDigits : INK_MAX_EXACT_F64_SIG_DIGITS;
    size_t Generated = 0U;
    while (Generated < MaxGen && R.Length > 0U)
    {
        bigMulU32(&R, 10U);
        const uint32_t D = bigDivDigit(&R, &S);
        Digits[Generated++] = (char)('0' + D);
    }

    if (Generated == SigDigits && R.Length > 0U)
    {
        InkBigInt TwoR;
        bigCopy(&TwoR, &R);
        bigShiftLeft(&TwoR, 1U);
        const int Cmp = bigCmp(&TwoR, &S);
        const bool RoundUp = (Cmp > 0) || (Cmp == 0 && ((Digits[Generated - 1U] - '0') & 1) != 0);
        if (RoundUp)
        {
            size_t Idx = Generated;
            bool Carry = true;
            while (Idx > 0U && Carry)
            {
                --Idx;
                if (Digits[Idx] < '9')
                {
                    Digits[Idx] = (char)(Digits[Idx] + 1);
                    Carry = false;
                }
                else
                {
                    Digits[Idx] = '0';
                }
            }
            if (Carry)
            {
                memmove(Digits + 1U, Digits, Generated);
                Digits[0] = '1';
                ++Generated;
                ++LeadExp;
            }
        }
    }

    if (Negative)
    {
        fixedWriteByte(&W, (uint8_t)'-');
    }
    if (LeadExp >= 0)
    {
        const size_t IntLen = (size_t)LeadExp + 1U;
        if (Generated >= IntLen)
        {
            fixedWriteSlice(&W, Digits, IntLen);
            if (Precision > 0U)
            {
                fixedWriteByte(&W, (uint8_t)'.');
                const size_t FracGen = Generated - IntLen;
                const size_t FracTake = FracGen < Precision ? FracGen : Precision;
                fixedWriteSlice(&W, Digits + IntLen, FracTake);
                if (Precision > FracTake)
                {
                    fixedWriteZeros(&W, Precision - FracTake);
                }
            }
        }
        else
        {
            fixedWriteSlice(&W, Digits, Generated);
            fixedWriteZeros(&W, IntLen - Generated);
            if (Precision > 0U)
            {
                fixedWriteByte(&W, (uint8_t)'.');
                fixedWriteZeros(&W, Precision);
            }
        }
    }
    else
    {
        fixedWriteByte(&W, (uint8_t)'0');
        if (Precision > 0U)
        {
            fixedWriteByte(&W, (uint8_t)'.');
            const size_t LeadZeros = (size_t)(-LeadExp - 1);
            fixedWriteZeros(&W, LeadZeros);
            const size_t RemFrac = Precision - LeadZeros;
            const size_t Take = Generated < RemFrac ? Generated : RemFrac;
            fixedWriteSlice(&W, Digits, Take);
            if (RemFrac > Take)
            {
                fixedWriteZeros(&W, RemFrac - Take);
            }
        }
    }
    return W.Len;
}
