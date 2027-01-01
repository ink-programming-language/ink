#include "ink/runtime/runtime.h"

#include <stdlib.h>
#include <string.h>

// Pure C11 exact shortest round-trip and exact fixed-point IEEE-754 binary32/binary64
// formatter (Dragon4) matching docs/std/formatting.md and ink::core::formatFloat bit-for-bit.

enum
{
    INK_BIGINT_MAX_LIMBS = 64,
};

typedef struct InkBigInt
{
        uint32_t Limbs[INK_BIGINT_MAX_LIMBS];
        size_t Length;
} InkBigInt;

static void bigZero(InkBigInt* Value)
{
    Value->Length = 0U;
}

static void bigSetU64(InkBigInt* Out, uint64_t Value)
{
    if (Value == 0U)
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

static void bigAdd(InkBigInt* Out, const InkBigInt* Left, const InkBigInt* Right)
{
    const size_t MaxLen = Left->Length > Right->Length ? Left->Length : Right->Length;
    uint64_t Carry = 0U;
    for (size_t I = 0U; I < MaxLen; ++I)
    {
        const uint64_t A = I < Left->Length ? (uint64_t)Left->Limbs[I] : 0ULL;
        const uint64_t B = I < Right->Length ? (uint64_t)Right->Limbs[I] : 0ULL;
        const uint64_t Sum = A + B + Carry;
        Out->Limbs[I] = (uint32_t)(Sum & 0xFFFFFFFFULL);
        Carry = Sum >> 32U;
    }
    Out->Length = MaxLen;
    if (Carry != 0U)
    {
        if (Out->Length >= INK_BIGINT_MAX_LIMBS)
        {
            __ink_trap(INK_TRAP_CAPACITY_OVERFLOW);
        }
        Out->Limbs[Out->Length++] = (uint32_t)Carry;
    }
    bigTrim(Out);
}

static void bigSubInPlace(InkBigInt* Left, const InkBigInt* Right)
{
    uint64_t Borrow = 0U;
    for (size_t I = 0U; I < Left->Length; ++I)
    {
        const uint64_t A = (uint64_t)Left->Limbs[I];
        const uint64_t B = (I < Right->Length ? (uint64_t)Right->Limbs[I] : 0ULL) + Borrow;
        if (A >= B)
        {
            Left->Limbs[I] = (uint32_t)(A - B);
            Borrow = 0U;
        }
        else
        {
            Left->Limbs[I] = (uint32_t)((1ULL << 32U) + A - B);
            Borrow = 1U;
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
        bigZero(Value);
        return;
    }
    uint64_t Carry = 0U;
    for (size_t I = 0U; I < Value->Length; ++I)
    {
        const uint64_t Prod = (uint64_t)Value->Limbs[I] * (uint64_t)Factor + Carry;
        Value->Limbs[I] = (uint32_t)(Prod & 0xFFFFFFFFULL);
        Carry = Prod >> 32U;
    }
    if (Carry != 0U)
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
        for (size_t I = 0U; I < WordShift; ++I)
        {
            Value->Limbs[I] = 0U;
        }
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
    for (size_t I = 0U; I < WordShift; ++I)
    {
        Value->Limbs[I] = 0U;
    }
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

static int bitLengthU64(uint64_t Value)
{
    int Bits = 0;
    while (Value != 0U)
    {
        Value >>= 1U;
        ++Bits;
    }
    return Bits;
}

// Integer approximation of floor(HighBit * log10(2)) within [-1, +1], avoiding <math.h>.
static int32_t estimateFloorLog10Pow2(int32_t HighBit)
{
    // log10(2) * 2^20 = 315652.8287... -> use 315653.
    const int64_t Scaled = (int64_t)HighBit * 315653LL;
    return (int32_t)(Scaled >= 0 ? (Scaled >> 20) : -((-Scaled + ((1LL << 20) - 1LL)) >> 20));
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
    char Tmp[16];
    size_t Len = 0U;
    do
    {
        Tmp[Len++] = (char)('0' + (Mag % 10U));
        Mag /= 10U;
    } while (Mag > 0U);
    while (Len > 0U)
    {
        Out[Pos++] = Tmp[--Len];
    }
    return Pos;
}

static void dragon4Shortest(uint64_t Mantissa, int32_t BinaryExp, bool LowerBoundaryCloser, char* OutDigits, size_t OutDigitsCap, size_t* OutDigitCount, int32_t* OutLeadExp)
{
    InkBigInt R;
    InkBigInt S;
    InkBigInt MPlus;
    InkBigInt MMinus;

    if (BinaryExp >= 0)
    {
        if (LowerBoundaryCloser)
        {
            bigSetU64(&R, Mantissa);
            bigShiftLeft(&R, (uint32_t)(BinaryExp + 2));
            bigSetU64(&S, 4U);
            bigSetU64(&MPlus, 1U);
            bigShiftLeft(&MPlus, (uint32_t)(BinaryExp + 1));
            bigSetU64(&MMinus, 1U);
            bigShiftLeft(&MMinus, (uint32_t)BinaryExp);
        }
        else
        {
            bigSetU64(&R, Mantissa);
            bigShiftLeft(&R, (uint32_t)(BinaryExp + 1));
            bigSetU64(&S, 2U);
            bigSetU64(&MPlus, 1U);
            bigShiftLeft(&MPlus, (uint32_t)BinaryExp);
            MMinus = MPlus;
        }
    }
    else
    {
        if (LowerBoundaryCloser)
        {
            bigSetU64(&R, Mantissa);
            bigShiftLeft(&R, 2U);
            bigSetU64(&S, 1U);
            bigShiftLeft(&S, (uint32_t)(2 - BinaryExp));
            bigSetU64(&MPlus, 2U);
            bigSetU64(&MMinus, 1U);
        }
        else
        {
            bigSetU64(&R, Mantissa);
            bigShiftLeft(&R, 1U);
            bigSetU64(&S, 1U);
            bigShiftLeft(&S, (uint32_t)(1 - BinaryExp));
            bigSetU64(&MPlus, 1U);
            bigSetU64(&MMinus, 1U);
        }
    }

    const bool AcceptBounds = ((Mantissa & 1ULL) == 0ULL);
    const int32_t HighBit = BinaryExp + bitLengthU64(Mantissa) - 1;
    int32_t K = estimateFloorLog10Pow2(HighBit) + 1;
    if (K >= 0)
    {
        bigMulPow10(&S, (uint32_t)K);
    }
    else
    {
        const uint32_t NegK = (uint32_t)(-K);
        bigMulPow10(&R, NegK);
        bigMulPow10(&MPlus, NegK);
        bigMulPow10(&MMinus, NegK);
    }

    for (;;)
    {
        InkBigInt RPlusM;
        bigAdd(&RPlusM, &R, &MPlus);
        const int Cmp = bigCmp(&RPlusM, &S);
        const bool Exceeds = AcceptBounds ? (Cmp >= 0) : (Cmp > 0);
        if (Exceeds)
        {
            bigMulU32(&S, 10U);
            ++K;
        }
        else
        {
            InkBigInt Scaled = RPlusM;
            bigMulU32(&Scaled, 10U);
            const int ScaledCmp = bigCmp(&Scaled, &S);
            const bool TooHigh = AcceptBounds ? (ScaledCmp < 0) : (ScaledCmp <= 0);
            if (TooHigh)
            {
                bigMulU32(&R, 10U);
                bigMulU32(&MPlus, 10U);
                bigMulU32(&MMinus, 10U);
                --K;
            }
            else
            {
                break;
            }
        }
    }

    *OutLeadExp = K - 1;
    size_t Count = 0U;
    for (;;)
    {
        if (Count >= OutDigitsCap)
        {
            __ink_trap(INK_TRAP_CAPACITY_OVERFLOW);
        }
        bigMulU32(&R, 10U);
        bigMulU32(&MPlus, 10U);
        bigMulU32(&MMinus, 10U);
        const uint32_t Digit = bigDivDigit(&R, &S);

        const int LowCmp = bigCmp(&R, &MMinus);
        const bool Low = AcceptBounds ? (LowCmp <= 0) : (LowCmp < 0);

        InkBigInt RPlusM;
        bigAdd(&RPlusM, &R, &MPlus);
        const int HighCmp = bigCmp(&RPlusM, &S);
        const bool High = AcceptBounds ? (HighCmp >= 0) : (HighCmp > 0);

        if (Low && !High)
        {
            OutDigits[Count++] = (char)('0' + Digit);
            break;
        }
        if (!Low && High)
        {
            OutDigits[Count++] = (char)('0' + Digit + 1U);
            break;
        }
        if (Low && High)
        {
            InkBigInt TwoR = R;
            bigShiftLeft(&TwoR, 1U);
            const int MidCmp = bigCmp(&TwoR, &S);
            if (MidCmp < 0)
            {
                OutDigits[Count++] = (char)('0' + Digit);
            }
            else if (MidCmp > 0)
            {
                OutDigits[Count++] = (char)('0' + Digit + 1U);
            }
            else
            {
                OutDigits[Count++] = (char)('0' + ((Digit & 1U) == 0U ? Digit : Digit + 1U));
            }
            break;
        }
        OutDigits[Count++] = (char)('0' + Digit);
    }
    *OutDigitCount = Count;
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

static void formatIeeeFloat(InkString* Out, bool Negative, uint32_t RawExp, uint32_t ExpAllOnes, uint64_t RawFrac, int32_t ExpBias, uint32_t FracBits, double AbsValue)
{
    if (RawExp == ExpAllOnes)
    {
        if (RawFrac != 0U)
        {
            storeStaticFormattedString(Out, "NaN", 3U);
        }
        else if (Negative)
        {
            storeStaticFormattedString(Out, "-inf", 4U);
        }
        else
        {
            storeStaticFormattedString(Out, "inf", 3U);
        }
        return;
    }
    if (RawExp == 0U && RawFrac == 0U)
    {
        if (Negative)
        {
            storeStaticFormattedString(Out, "-0.0", 4U);
        }
        else
        {
            storeStaticFormattedString(Out, "0.0", 3U);
        }
        return;
    }

    uint64_t Mantissa = 0U;
    int32_t BinaryExp = 0;
    bool LowerCloser = false;
    if (RawExp == 0U)
    {
        Mantissa = RawFrac;
        BinaryExp = 1 - ExpBias - (int32_t)FracBits;
    }
    else
    {
        Mantissa = ((uint64_t)1U << FracBits) | RawFrac;
        BinaryExp = (int32_t)RawExp - ExpBias - (int32_t)FracBits;
        LowerCloser = (RawFrac == 0U && RawExp > 1U);
    }

    char Digits[32];
    size_t DigitCount = 0U;
    int32_t LeadExp = 0;
    dragon4Shortest(Mantissa, BinaryExp, LowerCloser, Digits, sizeof(Digits), &DigitCount, &LeadExp);
    formatDecimalDigits(Out, Negative, AbsValue, Digits, DigitCount, LeadExp);
}

void __ink_f32_to_string(InkString* Out, float Value)
{
    if (Out == NULL)
    {
        return;
    }
    uint32_t Bits = 0U;
    memcpy(&Bits, &Value, sizeof(Bits));
    const uint32_t AbsBits = Bits & 0x7FFFFFFFU;
    float AbsF32 = 0.0F;
    memcpy(&AbsF32, &AbsBits, sizeof(AbsF32));
    formatIeeeFloat(Out, (Bits >> 31U) != 0U, (Bits >> 23U) & 0xFFU, 0xFFU, (uint64_t)(Bits & 0x7FFFFFU), 127, 23U, (double)AbsF32);
}

void __ink_f64_to_string(InkString* Out, double Value)
{
    if (Out == NULL)
    {
        return;
    }
    uint64_t Bits = 0U;
    memcpy(&Bits, &Value, sizeof(Bits));
    const uint64_t AbsBits = Bits & 0x7FFFFFFFFFFFFFFFULL;
    double AbsF64 = 0.0;
    memcpy(&AbsF64, &AbsBits, sizeof(AbsF64));
    formatIeeeFloat(Out, (Bits >> 63U) != 0U, (uint32_t)((Bits >> 52U) & 0x7FFU), 0x7FFU, Bits & 0xFFFFFFFFFFFFFULL, 1023, 52U, AbsF64);
}

static void emitFixedZero(InkString* Out, bool Negative, size_t Precision)
{
    const size_t SignLen = Negative ? 1U : 0U;
    const size_t DotLen = Precision > 0U ? 1U : 0U;
    if (Precision > (INK_STRING_STATIC_TAG - 1U) - (SignLen + 1U + DotLen))
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    const size_t Total = SignLen + 1U + DotLen + Precision;
    uint8_t* Buf = (uint8_t*)__ink_heap_alloc(Total + 1U, 1U);
    size_t Pos = 0U;
    if (Negative)
    {
        Buf[Pos++] = (uint8_t)'-';
    }
    Buf[Pos++] = (uint8_t)'0';
    if (Precision > 0U)
    {
        Buf[Pos++] = (uint8_t)'.';
        memset(Buf + Pos, '0', Precision);
        Pos += Precision;
    }
    Buf[Pos] = 0U;
    Out->ptr = Buf;
    Out->tagged_len = Total;
}

static void formatF64FixedString(InkString* Out, double Value, size_t Precision)
{
    if (Out == NULL)
    {
        __ink_trap(INK_TRAP_NULL_DEREF);
    }
    uint64_t Bits = 0U;
    memcpy(&Bits, &Value, sizeof(Bits));
    const bool Negative = (Bits >> 63U) != 0U;
    const uint32_t RawExp = (uint32_t)((Bits >> 52U) & 0x7FFU);
    const uint64_t RawFrac = Bits & 0xFFFFFFFFFFFFFULL;

    if (RawExp == 0x7FFU)
    {
        if (RawFrac != 0U)
        {
            storeStaticFormattedString(Out, "NaN", 3U);
        }
        else if (Negative)
        {
            storeStaticFormattedString(Out, "-inf", 4U);
        }
        else
        {
            storeStaticFormattedString(Out, "inf", 3U);
        }
        return;
    }
    if (RawExp == 0U && RawFrac == 0U)
    {
        emitFixedZero(Out, Negative, Precision);
        return;
    }

    uint64_t Mantissa = 0U;
    int32_t BinaryExp = 0;
    if (RawExp == 0U)
    {
        Mantissa = RawFrac;
        BinaryExp = 1 - 1023 - 52;
    }
    else
    {
        Mantissa = ((uint64_t)1U << 52U) | RawFrac;
        BinaryExp = (int32_t)RawExp - 1023 - 52;
    }

    // Represent exact value as R / S.
    InkBigInt R;
    InkBigInt S;
    if (BinaryExp >= 0)
    {
        bigSetU64(&R, Mantissa);
        bigShiftLeft(&R, (uint32_t)BinaryExp);
        bigSetU64(&S, 1U);
    }
    else
    {
        bigSetU64(&R, Mantissa);
        bigSetU64(&S, 1U);
        bigShiftLeft(&S, (uint32_t)(-BinaryExp));
    }

    // Align K so that 1 <= (R / S) * 10^(-LeadExp) < 10, where LeadExp = K - 1.
    const int32_t HighBit = BinaryExp + bitLengthU64(Mantissa) - 1;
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
            InkBigInt Scaled = R;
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
    // If the value is strictly less than 0.5 * 10^(-Precision), it rounds to 0.
    // Note: value >= 10^LeadExp and value < 10^(LeadExp + 1).
    if (LeadExp < 0 && Precision < (size_t)(-LeadExp - 1))
    {
        emitFixedZero(Out, Negative, Precision);
        return;
    }

    // Handle the boundary case LeadExp == -(Precision + 1), where value is in [0.1, 1.0) * 10^(-Precision).
    if (LeadExp < 0 && Precision == (size_t)(-LeadExp - 1))
    {
        // Round up to 1 * 10^(-Precision) iff R/S > 0.5 (since preceding digit is 0, even tie rounds to 0).
        InkBigInt TwoR = R;
        bigShiftLeft(&TwoR, 1U);
        if (bigCmp(&TwoR, &S) <= 0)
        {
            emitFixedZero(Out, Negative, Precision);
            return;
        }
        // Output [-]0.000...1 (or [-]1 if Precision == 0).
        const size_t SignLen = Negative ? 1U : 0U;
        const size_t DotLen = Precision > 0U ? 1U : 0U;
        if (Precision > (INK_STRING_STATIC_TAG - 1U) - (SignLen + 1U + DotLen))
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        const size_t Total = SignLen + 1U + DotLen + Precision;
        uint8_t* Buf = (uint8_t*)__ink_heap_alloc(Total + 1U, 1U);
        size_t Pos = 0U;
        if (Negative)
        {
            Buf[Pos++] = (uint8_t)'-';
        }
        if (Precision == 0U)
        {
            Buf[Pos++] = (uint8_t)'1';
        }
        else
        {
            Buf[Pos++] = (uint8_t)'0';
            Buf[Pos++] = (uint8_t)'.';
            if (Precision > 1U)
            {
                memset(Buf + Pos, '0', Precision - 1U);
                Pos += Precision - 1U;
            }
            Buf[Pos++] = (uint8_t)'1';
        }
        Buf[Pos] = 0U;
        Out->ptr = Buf;
        Out->tagged_len = Total;
        return;
    }

    // Number of significant decimal digits from LeadExp down to -Precision inclusive.
    size_t SigDigits = 0U;
    if (LeadExp >= 0)
    {
        const size_t Prefix = (size_t)LeadExp + 1U;
        if (Prefix > INK_STRING_STATIC_TAG - 16U || Precision > INK_STRING_STATIC_TAG - 16U - Prefix)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        SigDigits = Prefix + Precision;
    }
    else
    {
        const size_t NegLead = (size_t)(-LeadExp - 1);
        if (Precision < NegLead)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
        SigDigits = Precision - NegLead;
        if (SigDigits > INK_STRING_STATIC_TAG - 16U)
        {
            __ink_trap(INK_TRAP_OUT_OF_MEMORY);
        }
    }

    // An exact IEEE-754 f64 never has more than ~1100 non-zero significant decimal digits before remainder becomes 0.
    char* Digits = (char*)malloc(SigDigits + 1U);
    if (Digits == NULL)
    {
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    size_t Generated = 0U;
    while (Generated < SigDigits && R.Length > 0U)
    {
        bigMulU32(&R, 10U);
        const uint32_t D = bigDivDigit(&R, &S);
        Digits[Generated++] = (char)('0' + D);
    }
    if (Generated < SigDigits)
    {
        memset(Digits + Generated, '0', SigDigits - Generated);
    }
    else if (R.Length > 0U)
    {
        // Round half-to-even based on remaining fraction R / S vs 1/2.
        InkBigInt TwoR = R;
        bigShiftLeft(&TwoR, 1U);
        const int Cmp = bigCmp(&TwoR, &S);
        const bool RoundUp = (Cmp > 0) || (Cmp == 0 && ((Digits[SigDigits - 1U] - '0') & 1) != 0);
        if (RoundUp)
        {
            size_t Idx = SigDigits;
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
                // All 9s carried over: prepend '1' and increment LeadExp.
                memmove(Digits + 1U, Digits, SigDigits);
                Digits[0] = '1';
                ++LeadExp;
            }
        }
    }

    // Assemble final fixed-point string: [-]<int>[.<frac>]
    const size_t FinalSigDigits = LeadExp >= 0 ? ((size_t)LeadExp + 1U + Precision) : (Precision - (size_t)(-LeadExp - 1));
    const size_t SignLen = Negative ? 1U : 0U;
    const size_t IntLen = LeadExp >= 0 ? ((size_t)LeadExp + 1U) : 1U;
    const size_t DotLen = Precision > 0U ? 1U : 0U;
    if (Precision > (INK_STRING_STATIC_TAG - 1U) - (SignLen + IntLen + DotLen))
    {
        free(Digits);
        __ink_trap(INK_TRAP_OUT_OF_MEMORY);
    }
    const size_t Total = SignLen + IntLen + DotLen + Precision;
    uint8_t* Buf = (uint8_t*)__ink_heap_alloc(Total + 1U, 1U);
    size_t Pos = 0U;
    if (Negative)
    {
        Buf[Pos++] = (uint8_t)'-';
    }
    if (LeadExp >= 0)
    {
        memcpy(Buf + Pos, Digits, IntLen);
        Pos += IntLen;
        if (Precision > 0U)
        {
            Buf[Pos++] = (uint8_t)'.';
            memcpy(Buf + Pos, Digits + IntLen, Precision);
            Pos += Precision;
        }
    }
    else
    {
        Buf[Pos++] = (uint8_t)'0';
        if (Precision > 0U)
        {
            Buf[Pos++] = (uint8_t)'.';
            const size_t LeadZeros = (size_t)(-LeadExp - 1);
            if (LeadZeros > 0U)
            {
                memset(Buf + Pos, '0', LeadZeros);
                Pos += LeadZeros;
            }
            memcpy(Buf + Pos, Digits, FinalSigDigits);
            Pos += FinalSigDigits;
        }
    }
    Buf[Pos] = 0U;
    free(Digits);
    Out->ptr = Buf;
    Out->tagged_len = Total;
}

size_t __ink_f64_to_fixed_buf(double Value, size_t Precision, uint8_t* OutBuf, size_t OutCap)
{
    InkString Tmp = {NULL, 0U};
    formatF64FixedString(&Tmp, Value, Precision);
    const size_t Len = Tmp.tagged_len & ~INK_STRING_STATIC_TAG;
    if (OutBuf != NULL && OutCap > 0U && Len > 0U && Tmp.ptr != NULL)
    {
        const size_t CopyLen = Len < OutCap ? Len : OutCap;
        memcpy(OutBuf, Tmp.ptr, CopyLen);
    }
    __ink_string_free(&Tmp);
    return Len;
}
