#include "ink/core/numeric/integer_bits.h"

#include <gtest/gtest.h>
#include <llvm/ADT/APInt.h>
#include <llvm/ADT/ArrayRef.h>
#include <unordered_set>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <limits>
#include <random>
#include <type_traits>
#include <utility>
#include <vector>

namespace ink::core::test
{
    static_assert(std::is_default_constructible_v<IntegerBits>);
    static_assert(!std::is_convertible_v<IntegerBits, std::uint64_t>);

    namespace
    {
        constexpr auto AllBits = std::numeric_limits<std::uint64_t>::max();
        constexpr auto SignedMinimum = std::numeric_limits<std::int64_t>::min();
        constexpr auto SignedMaximum = std::numeric_limits<std::int64_t>::max();
        constexpr std::uint32_t Widths[] = {
            1,
            7,
            63,
            64,
            65,
            127,
            128,
            129,
            256,
            257,
        };
    } // namespace

    // Word inputs preserve mathematical bit positions and canonicalize omitted or additional zero words.
    TEST(IntegerBitsTest, ConstructsCanonicalWordPatterns)
    {
        const std::uint64_t Input[] = {5, 1, 0};
        const auto Wide = IntegerBits::fromWords(128, Input);
        const auto Trimmed = IntegerBits::fromWords(128, std::span(Input).first(2));
        ASSERT_TRUE(Wide);
        ASSERT_TRUE(Trimmed);
        EXPECT_EQ(*Wide, *Trimmed);
        EXPECT_EQ(Wide->hash(), Trimmed->hash());
        EXPECT_EQ(Wide->bitWidth(), 128U);
        ASSERT_EQ(Wide->words().size(), 2U);
        EXPECT_EQ(Wide->words()[0], 5U);
        EXPECT_EQ(Wide->words()[1], 1U);
        EXPECT_FALSE(Wide->tryGetUInt64());

        const std::uint64_t Low[] = {5};
        const auto Padded = IntegerBits::fromWords(257, Low);
        const auto Numeric = IntegerBits::fromUnsigned(257, 5);
        ASSERT_TRUE(Padded);
        ASSERT_TRUE(Numeric);
        EXPECT_EQ(*Padded, *Numeric);
        EXPECT_EQ(Padded->tryGetUInt64(), 5U);
        const auto Zero = IntegerBits::fromWords(129, {});
        ASSERT_TRUE(Zero);
        EXPECT_TRUE(Zero->isZero());
        EXPECT_FALSE(Zero->isNegative());
    }

    // Raw construction rejects any nonzero bit outside the declared width, including complete extra words.
    TEST(IntegerBitsTest, RejectsNonzeroExcessBitsWithoutTruncation)
    {
        for (const auto Width : Widths)
        {
            SCOPED_TRACE(Width);
            std::vector<std::uint64_t> Words((Width + 63U) / 64U, 0);
            Words.back() = std::uint64_t{1} << ((Width - 1) % 64U);
            const auto HighestBit = IntegerBits::fromWords(Width, Words);
            ASSERT_TRUE(HighestBit);
            EXPECT_TRUE(HighestBit->isNegative());
            if (Width % 64U != 0)
            {
                Words.back() |= std::uint64_t{1} << (Width % 64U);
                EXPECT_FALSE(IntegerBits::fromWords(Width, Words));
            }
            else
            {
                Words.push_back(1);
                EXPECT_FALSE(IntegerBits::fromWords(Width, Words));
            }
        }
    }

    // All factories reject invalid widths before allocation, and the documented upper bound remains accepted.
    TEST(IntegerBitsTest, ValidatesWidthBounds)
    {
        for (const auto Width : {0U, IntegerBits::MaxBitWidth + 1, std::numeric_limits<std::uint32_t>::max()})
        {
            SCOPED_TRACE(Width);
            EXPECT_FALSE(IntegerBits::isValidWidth(Width));
            EXPECT_FALSE(IntegerBits::fromWords(Width, {}));
            EXPECT_FALSE(IntegerBits::fromUnsigned(Width, 0));
            EXPECT_FALSE(IntegerBits::fromSigned(Width, 0));
        }
        const auto MaximumWidth = IntegerBits::fromUnsigned(IntegerBits::MaxBitWidth, 1);
        ASSERT_TRUE(MaximumWidth);
        EXPECT_EQ(MaximumWidth->bitWidth(), IntegerBits::MaxBitWidth);
        EXPECT_EQ(MaximumWidth->tryGetUInt64(), 1U);
        EXPECT_FALSE(MaximumWidth->isNegative());
    }

    // Signed numeric construction accepts exact endpoints without first forcing them through a positive magnitude.
    TEST(IntegerBitsTest, ConstructsSignedNumericBoundaries)
    {
        struct Case
        {
                std::uint32_t Width;
                std::int64_t Minimum;
                std::int64_t Maximum;
        };
        constexpr Case Cases[] = {
            {1, -1, 0},
            {7, -64, 63},
            {63, -(std::int64_t{1} << 62), (std::int64_t{1} << 62) - 1},
            {64, SignedMinimum, SignedMaximum},
        };
        for (const auto& Entry : Cases)
        {
            SCOPED_TRACE(Entry.Width);
            const auto Minimum = IntegerBits::fromSigned(Entry.Width, Entry.Minimum);
            const auto Maximum = IntegerBits::fromSigned(Entry.Width, Entry.Maximum);
            ASSERT_TRUE(Minimum);
            ASSERT_TRUE(Maximum);
            EXPECT_EQ(Minimum->tryGetInt64(), Entry.Minimum);
            EXPECT_EQ(Maximum->tryGetInt64(), Entry.Maximum);
            EXPECT_TRUE(Minimum->isNegative());
            EXPECT_FALSE(Maximum->isNegative());
            if (Entry.Width < 64)
            {
                EXPECT_FALSE(IntegerBits::fromSigned(Entry.Width, Entry.Minimum - 1));
                EXPECT_FALSE(IntegerBits::fromSigned(Entry.Width, Entry.Maximum + 1));
            }
        }
    }

    // Unsigned numeric construction accepts a set sign bit but never discards overflow above the declared width.
    TEST(IntegerBitsTest, ConstructsUnsignedNumericBoundaries)
    {
        for (const auto Width : Widths)
        {
            SCOPED_TRACE(Width);
            const auto Maximum = Width < 64 ? (std::uint64_t{1} << Width) - 1 : AllBits;
            const auto Value = IntegerBits::fromUnsigned(Width, Maximum);
            ASSERT_TRUE(Value);
            EXPECT_EQ(Value->tryGetUInt64(), Maximum);
            EXPECT_EQ(Value->isNegative(), Width <= 64);
            if (Width < 64)
            {
                EXPECT_FALSE(IntegerBits::fromUnsigned(Width, Maximum + 1));
            }
        }
    }

    // Wide numeric values retain sign extension and reject host extraction whenever significant high bits would be lost.
    TEST(IntegerBitsTest, ExtractsHostIntegersOnlyWhenRepresentable)
    {
        for (const auto Width : {65U, 127U, 128U, 129U, 256U, 257U})
        {
            SCOPED_TRACE(Width);
            const auto Negative = IntegerBits::fromSigned(Width, -1);
            const auto Minimum = IntegerBits::fromSigned(Width, SignedMinimum);
            const auto Maximum = IntegerBits::fromUnsigned(Width, AllBits);
            ASSERT_TRUE(Negative);
            ASSERT_TRUE(Minimum);
            ASSERT_TRUE(Maximum);
            EXPECT_EQ(Negative->tryGetInt64(), -1);
            EXPECT_EQ(Minimum->tryGetInt64(), SignedMinimum);
            EXPECT_FALSE(Negative->tryGetUInt64());
            EXPECT_FALSE(Minimum->tryGetUInt64());
            EXPECT_FALSE(Maximum->tryGetInt64());
            EXPECT_EQ(Maximum->tryGetUInt64(), AllBits);
            EXPECT_TRUE(Negative->isNegative());
            EXPECT_FALSE(Maximum->isNegative());
        }
        const std::uint64_t TooNegativeWords[] = {0, 1};
        const auto TooNegative = IntegerBits::fromWords(65, TooNegativeWords);
        ASSERT_TRUE(TooNegative);
        EXPECT_FALSE(TooNegative->tryGetInt64());
        EXPECT_FALSE(TooNegative->tryGetUInt64());
    }

    // Signed and unsigned fit checks use their respective interpretations and include the prospective sign bit.
    TEST(IntegerBitsTest, ChecksSignedAndUnsignedTargetRanges)
    {
        const auto Negative = IntegerBits::fromSigned(129, -1);
        const auto Positive = IntegerBits::fromUnsigned(129, 255);
        const auto Minimum = IntegerBits::fromSigned(129, -128);
        ASSERT_TRUE(Negative);
        ASSERT_TRUE(Positive);
        ASSERT_TRUE(Minimum);
        EXPECT_TRUE(Negative->fitsSigned(1));
        EXPECT_FALSE(Negative->fitsUnsigned(128));
        EXPECT_TRUE(Negative->fitsUnsigned(129));
        EXPECT_TRUE(Positive->fitsUnsigned(8));
        EXPECT_FALSE(Positive->fitsSigned(8));
        EXPECT_TRUE(Positive->fitsSigned(9));
        EXPECT_TRUE(Minimum->fitsSigned(8));
        EXPECT_FALSE(Minimum->fitsSigned(7));
        EXPECT_FALSE(Positive->fitsSigned(0));
        EXPECT_FALSE(Positive->fitsUnsigned(0));
        EXPECT_FALSE(Positive->fitsSigned(IntegerBits::MaxBitWidth + 1));
        EXPECT_FALSE(Positive->fitsUnsigned(IntegerBits::MaxBitWidth + 1));
    }

    // Zero and sign extension differ for negative values and remain correct across partial and complete word boundaries.
    TEST(IntegerBitsTest, ExtendsAcrossWordBoundaries)
    {
        for (const auto Width : Widths)
        {
            SCOPED_TRACE(Width);
            const auto Negative = IntegerBits::fromSigned(Width, -1);
            ASSERT_TRUE(Negative);
            for (const auto DestinationWidth : Widths)
            {
                if (DestinationWidth < Width)
                {
                    continue;
                }
                SCOPED_TRACE(DestinationWidth);
                const auto Signed = Negative->signExtend(DestinationWidth);
                const auto Unsigned = Negative->zeroExtend(DestinationWidth);
                const auto ExpectedSigned = IntegerBits::fromSigned(DestinationWidth, -1);
                ASSERT_TRUE(Signed);
                ASSERT_TRUE(Unsigned);
                ASSERT_TRUE(ExpectedSigned);
                EXPECT_EQ(*Signed, *ExpectedSigned);
                EXPECT_EQ(Signed->tryGetInt64(), -1);
                EXPECT_EQ(Unsigned->isNegative(), Width == DestinationWidth);
                const auto Restored = Unsigned->truncate(Width);
                ASSERT_TRUE(Restored);
                EXPECT_EQ(*Restored, *Negative);
            }
        }
    }

    // Truncation explicitly drops high bits and masks the new last word rather than changing the low-bit pattern.
    TEST(IntegerBitsTest, TruncatesToExactBitWidths)
    {
        const auto Wide = IntegerBits::fromSigned(257, -1);
        ASSERT_TRUE(Wide);
        for (const auto Width : Widths)
        {
            SCOPED_TRACE(Width);
            const auto Narrow = Wide->truncate(Width);
            const auto Expected = IntegerBits::fromSigned(Width, -1);
            ASSERT_TRUE(Narrow);
            ASSERT_TRUE(Expected);
            EXPECT_EQ(*Narrow, *Expected);
        }
        const auto Value = IntegerBits::fromUnsigned(128, 300);
        ASSERT_TRUE(Value);
        const auto Byte = Value->truncate(8);
        ASSERT_TRUE(Byte);
        EXPECT_EQ(Byte->tryGetUInt64(), 44U);
    }

    // Width-changing operations reject invalid destinations and direction mismatches while preserving their source.
    TEST(IntegerBitsTest, RejectsInvalidWidthChanges)
    {
        const auto Value = IntegerBits::fromUnsigned(65, 13);
        ASSERT_TRUE(Value);
        EXPECT_FALSE(Value->zeroExtend(64));
        EXPECT_FALSE(Value->signExtend(64));
        EXPECT_FALSE(Value->truncate(66));
        for (const auto Width : {0U, IntegerBits::MaxBitWidth + 1})
        {
            EXPECT_FALSE(Value->zeroExtend(Width));
            EXPECT_FALSE(Value->signExtend(Width));
            EXPECT_FALSE(Value->truncate(Width));
        }
        EXPECT_EQ(Value->tryGetUInt64(), 13U);
        EXPECT_EQ(Value->bitWidth(), 65U);
    }

    // Negation carries across words, preserves width, and wraps signed minimum and zero according to the bit-pattern contract.
    TEST(IntegerBitsTest, NegatesModuloDeclaredWidth)
    {
        for (const auto Width : Widths)
        {
            SCOPED_TRACE(Width);
            const auto Zero = IntegerBits::fromUnsigned(Width, 0);
            const auto One = IntegerBits::fromUnsigned(Width, 1);
            const auto NegativeOne = IntegerBits::fromSigned(Width, -1);
            ASSERT_TRUE(Zero);
            ASSERT_TRUE(One);
            ASSERT_TRUE(NegativeOne);
            EXPECT_EQ(Zero->negated(), *Zero);
            EXPECT_EQ(One->negated(), *NegativeOne);
            EXPECT_EQ(NegativeOne->negated(), *One);
            std::vector<std::uint64_t> Words((Width + 63U) / 64U, 0);
            Words.back() = std::uint64_t{1} << ((Width - 1) % 64U);
            const auto Minimum = IntegerBits::fromWords(Width, Words);
            ASSERT_TRUE(Minimum);
            EXPECT_EQ(Minimum->negated(), *Minimum);
        }
        const std::uint64_t HighWord[] = {0, 1};
        const auto Value = IntegerBits::fromWords(129, HighWord);
        ASSERT_TRUE(Value);
        const auto Negative = Value->negated();
        ASSERT_EQ(Negative.words().size(), 3U);
        EXPECT_EQ(Negative.words()[0], 0U);
        EXPECT_EQ(Negative.words()[1], AllBits);
        EXPECT_EQ(Negative.words()[2], 1U);
        EXPECT_EQ(Negative.negated(), *Value);
    }

    // Equality includes the width and every significant word, and copying rvalues leaves the original value usable.
    TEST(IntegerBitsTest, PreservesValueIdentityAndCopyValidity)
    {
        const std::uint64_t FirstWords[] = {3, 7};
        const std::uint64_t SecondWords[] = {3, 8};
        auto First = IntegerBits::fromWords(128, FirstWords);
        const auto DifferentHighWord = IntegerBits::fromWords(128, SecondWords);
        const auto DifferentWidth = IntegerBits::fromWords(129, FirstWords);
        ASSERT_TRUE(First);
        ASSERT_TRUE(DifferentHighWord);
        ASSERT_TRUE(DifferentWidth);
        EXPECT_NE(*First, *DifferentHighWord);
        EXPECT_NE(*First, *DifferentWidth);
        IntegerBits Copy(std::move(*First));
        EXPECT_EQ(Copy, *First);
        EXPECT_EQ(Copy.hash(), First->hash());
        EXPECT_EQ(First->bitWidth(), 128U);
        EXPECT_FALSE(First->isNegative());
        Copy = std::move(*First);
        EXPECT_EQ(Copy, *First);
    }

    // Default construction produces a canonical 64-bit zero value usable with all queries.
    TEST(IntegerBitsTest, DefaultConstructsCanonicalZero)
    {
        const IntegerBits DefaultValue;
        EXPECT_EQ(DefaultValue.bitWidth(), 64U);
        EXPECT_TRUE(DefaultValue.isZero());
        EXPECT_FALSE(DefaultValue.isNegative());
        EXPECT_EQ(DefaultValue.tryGetUInt64(), 0U);
        EXPECT_EQ(DefaultValue.tryGetInt64(), 0);
        EXPECT_EQ(DefaultValue, IntegerBits::fromUnsigned(64, 0).value());
        EXPECT_EQ(DefaultValue.toDecimalString(true), "0");
        EXPECT_EQ(DefaultValue.toDecimalString(false), "0");
    }

    // Bitwise and comparison operations support 256-bit and 257-bit values and reject mismatched widths.
    TEST(IntegerBitsTest, PerformsBitwiseAndComparisonAcrossWideWidths)
    {
        for (const std::uint32_t Width : {8U, 64U, 256U, 257U})
        {
            SCOPED_TRACE(Width);
            const auto Zero = IntegerBits::fromSigned(Width, 0).value();
            const auto One = IntegerBits::fromSigned(Width, 1).value();
            const auto NegOne = IntegerBits::fromSigned(Width, -1).value();
            const auto Five = IntegerBits::fromSigned(Width, 5).value();
            const auto Three = IntegerBits::fromSigned(Width, 3).value();

            EXPECT_EQ(Zero.bitwiseNot(), NegOne);
            EXPECT_EQ(NegOne.bitwiseNot(), Zero);
            EXPECT_EQ(Five.bitwiseAnd(Three), One);
            EXPECT_EQ(Five.bitwiseOr(Three), IntegerBits::fromSigned(Width, 7).value());
            EXPECT_EQ(Five.bitwiseXor(Three), IntegerBits::fromSigned(Width, 6).value());

            EXPECT_EQ(NegOne.compareSigned(Zero), std::strong_ordering::less);
            EXPECT_EQ(Zero.compareSigned(One), std::strong_ordering::less);
            EXPECT_EQ(One.compareSigned(NegOne), std::strong_ordering::greater);
            EXPECT_EQ(One.compareSigned(One), std::strong_ordering::equal);

            EXPECT_EQ(NegOne.compareUnsigned(Zero), std::strong_ordering::greater);
            EXPECT_EQ(Zero.compareUnsigned(One), std::strong_ordering::less);
            EXPECT_EQ(NegOne.compareUnsigned(One), std::strong_ordering::greater);
        }

        const auto Narrow = IntegerBits::fromSigned(64, 1).value();
        const auto Wide = IntegerBits::fromSigned(256, 1).value();
        EXPECT_FALSE(Narrow.bitwiseAnd(Wide));
        EXPECT_FALSE(Narrow.bitwiseOr(Wide));
        EXPECT_FALSE(Narrow.bitwiseXor(Wide));
        EXPECT_FALSE(Narrow.compareSigned(Wide));
        EXPECT_FALSE(Narrow.compareUnsigned(Wide));
    }

    // Checked 256-bit signed arithmetic and shifts enforce exact [-2^255, 2^255 - 1] semantics.
    TEST(IntegerBitsTest, EvaluatesChecked256BitSignedArithmeticAndShifts)
    {
        constexpr std::uint32_t W = 256U;
        const auto Zero = IntegerBits::fromSigned(W, 0).value();
        const auto One = IntegerBits::fromSigned(W, 1).value();
        const auto Two = IntegerBits::fromSigned(W, 2).value();
        const auto NegOne = IntegerBits::fromSigned(W, -1).value();
        const auto NegSeven = IntegerBits::fromSigned(W, -7).value();
        const auto Seven = IntegerBits::fromSigned(W, 7).value();
        const auto NegTwo = IntegerBits::fromSigned(W, -2).value();

        const auto Shift254 = IntegerBits::fromSigned(W, 254).value();
        const auto Shift255 = IntegerBits::fromSigned(W, 255).value();
        const auto Shift256 = IntegerBits::fromSigned(W, 256).value();
        const auto Shift128 = IntegerBits::fromSigned(W, 128).value();
        const auto Shift127 = IntegerBits::fromSigned(W, 127).value();

        // Exact shift boundaries: (1 << 254) > 0 is valid, (1 << 255) overflows signed 256-bit.
        const auto Pow254 = One.checkedShiftLeftSigned(Shift254);
        ASSERT_TRUE(Pow254.has_value());
        EXPECT_EQ(Pow254->compareSigned(Zero), std::strong_ordering::greater);
        EXPECT_EQ(One.checkedShiftLeftSigned(Shift255).error(), SignedArithmeticError::Overflow);

        // -1 << 255 == -2^255 (signed minimum), while -1 << 256 overflows.
        const auto Min256 = NegOne.checkedShiftLeftSigned(Shift255);
        ASSERT_TRUE(Min256.has_value());
        EXPECT_TRUE(Min256->isNegative());
        EXPECT_EQ(NegOne.checkedShiftLeftSigned(Shift256).error(), SignedArithmeticError::Overflow);

        // 0 << k == 0 for arbitrary non-negative k, and negative shift always fails.
        EXPECT_EQ(Zero.checkedShiftLeftSigned(*Pow254).value(), Zero);
        EXPECT_EQ(Zero.checkedShiftLeftSigned(NegOne).error(), SignedArithmeticError::NegativeShift);
        EXPECT_EQ(One.checkedShiftRightSigned(NegOne).error(), SignedArithmeticError::NegativeShift);

        // Arithmetic right shift >= 256 yields 0 for non-negative and -1 for negative.
        EXPECT_EQ(Pow254->checkedShiftRightSigned(Shift256).value(), Zero);
        EXPECT_EQ(Min256->checkedShiftRightSigned(Shift256).value(), NegOne);
        EXPECT_EQ(Pow254->checkedShiftRightSigned(Shift254).value(), One);

        // Signed maximum = (2^254 - 1) + 2^254 = 2^255 - 1.
        const auto Max256 = Pow254->checkedSubSigned(One).value().checkedAddSigned(*Pow254).value();
        EXPECT_FALSE(Max256.isNegative());
        EXPECT_EQ(Max256.checkedAddSigned(One).error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(Min256->checkedSubSigned(One).error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(Min256->checkedNegateSigned().error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(Max256.checkedNegateSigned().value().checkedSubSigned(One).value(), *Min256);

        // Multiplication boundary: (-2^128) * (2^127) == -2^255 succeeds, (+2^128) * (2^127) overflows.
        const auto Pow128 = One.checkedShiftLeftSigned(Shift128).value();
        const auto Pow127 = One.checkedShiftLeftSigned(Shift127).value();
        const auto NegPow128 = Pow128.checkedNegateSigned().value();
        EXPECT_EQ(NegPow128.checkedMulSigned(Pow127).value(), *Min256);
        EXPECT_EQ(Pow128.checkedMulSigned(Pow127).error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(Min256->checkedMulSigned(One).value(), *Min256);
        EXPECT_EQ(Min256->checkedMulSigned(NegOne).error(), SignedArithmeticError::Overflow);

        // Truncation-toward-zero division and dividend-sign remainder.
        EXPECT_EQ(NegSeven.checkedDivSigned(Two).value(), IntegerBits::fromSigned(W, -3).value());
        EXPECT_EQ(NegSeven.checkedRemSigned(Two).value(), NegOne);
        EXPECT_EQ(Seven.checkedDivSigned(NegTwo).value(), IntegerBits::fromSigned(W, -3).value());
        EXPECT_EQ(Seven.checkedRemSigned(NegTwo).value(), One);
        EXPECT_EQ(NegSeven.checkedDivSigned(NegTwo).value(), IntegerBits::fromSigned(W, 3).value());
        EXPECT_EQ(NegSeven.checkedRemSigned(NegTwo).value(), NegOne);
        EXPECT_EQ(Seven.checkedDivSigned(Zero).error(), SignedArithmeticError::DivisionByZero);
        EXPECT_EQ(Seven.checkedRemSigned(Zero).error(), SignedArithmeticError::DivisionByZero);
        EXPECT_EQ(Min256->checkedDivSigned(NegOne).error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(Min256->checkedRemSigned(NegOne).value(), Zero);

        // Decimal formatting matches exact 2^255 - 1 and -2^255 strings.
        EXPECT_EQ(Max256.toDecimalString(true), "57896044618658097711785492504343953926634992332820282019728792003956564819967");
        EXPECT_EQ(Min256->toDecimalString(true), "-57896044618658097711785492504343953926634992332820282019728792003956564819968");
    }

    // A mismatched width takes precedence over shortcuts for zero factors and zero divisors, including at the heap boundary.
    TEST(IntegerBitsTest, RejectsMismatchedWidthsBeforeArithmetic)
    {
        constexpr std::pair<unsigned, unsigned> WidthPairs[] = {
            {32U, 64U},
            {64U, 32U},
            {256U, 257U},
            {257U, 256U},
        };
        for (const auto& [Width, OtherWidth] : WidthPairs)
        {
            SCOPED_TRACE(Width);
            const auto Left = IntegerBits::fromSigned(Width, 100);
            const auto Zero = IntegerBits::fromSigned(Width, 0);
            ASSERT_TRUE(Left && Zero);
            for (const auto Value : {0, -1, 37})
            {
                SCOPED_TRACE(Value);
                const auto Other = IntegerBits::fromSigned(OtherWidth, Value);
                ASSERT_TRUE(Other);
                EXPECT_EQ(Left->checkedAddSigned(*Other), std::unexpected(SignedArithmeticError::WidthMismatch));
                EXPECT_EQ(Left->checkedSubSigned(*Other), std::unexpected(SignedArithmeticError::WidthMismatch));
                EXPECT_EQ(Left->checkedMulSigned(*Other), std::unexpected(SignedArithmeticError::WidthMismatch));
                EXPECT_EQ(Left->checkedDivSigned(*Other), std::unexpected(SignedArithmeticError::WidthMismatch));
                EXPECT_EQ(Left->checkedRemSigned(*Other), std::unexpected(SignedArithmeticError::WidthMismatch));
                EXPECT_FALSE(Left->wrappingDivSigned(*Other));
                EXPECT_FALSE(Left->wrappingRemSigned(*Other));
            }
            EXPECT_EQ(Left->checkedDivSigned(*Zero), std::unexpected(SignedArithmeticError::DivisionByZero));
            EXPECT_EQ(Left->checkedRemSigned(*Zero), std::unexpected(SignedArithmeticError::DivisionByZero));
            EXPECT_FALSE(Left->wrappingDivSigned(*Zero));
            EXPECT_FALSE(Left->wrappingRemSigned(*Zero));
            EXPECT_FALSE(Left->wrappingDivUnsigned(*Zero));
            EXPECT_FALSE(Left->wrappingRemUnsigned(*Zero));
        }
    }

    // Shift counts use their own signed width, even when their magnitude exceeds uint64_t or their low word is zero.
    TEST(IntegerBitsTest, ChecksMixedWidthAndUnrepresentableShiftAmounts)
    {
        const auto Positive = IntegerBits::fromSigned(8, 1).value();
        const auto Negative = IntegerBits::fromSigned(8, -2).value();
        const auto Zero = IntegerBits::fromSigned(8, 0).value();
        const auto MinusOne = IntegerBits::fromSigned(8, -1).value();
        const auto One = IntegerBits::fromSigned(3, 1).value();
        EXPECT_EQ(Positive.checkedShiftLeftSigned(One), IntegerBits::fromSigned(8, 2).value());
        EXPECT_EQ(Negative.checkedShiftRightSigned(One), MinusOne);
        const auto Huge = IntegerBits::fromUnsigned(256, 1).value().shiftLeftWrapping(100);
        ASSERT_FALSE(Huge.tryGetUInt64());
        EXPECT_EQ(Positive.checkedShiftLeftSigned(Huge), std::unexpected(SignedArithmeticError::Overflow));
        EXPECT_EQ(Negative.checkedShiftLeftSigned(Huge), std::unexpected(SignedArithmeticError::Overflow));
        EXPECT_EQ(Zero.checkedShiftLeftSigned(Huge), Zero);
        EXPECT_EQ(Positive.checkedShiftRightSigned(Huge), Zero);
        EXPECT_EQ(Negative.checkedShiftRightSigned(Huge), MinusOne);
        EXPECT_EQ(Zero.checkedShiftLeftSigned(Huge.negated()), std::unexpected(SignedArithmeticError::NegativeShift));
        EXPECT_EQ(Negative.checkedShiftRightSigned(Huge.negated()), std::unexpected(SignedArithmeticError::NegativeShift));
        EXPECT_EQ(Negative.shiftLeftWrapping(AllBits), Zero);
        EXPECT_EQ(Negative.shiftRightLogical(AllBits), Zero);
        EXPECT_EQ(Negative.shiftRightArithmetic(AllBits), MinusOne);
    }

    // A nonzero high product word and a negative product just below the signed minimum must both report overflow.
    TEST(IntegerBitsTest, DetectsHighWordAndNearMinimumProductOverflow)
    {
        const auto Factor = IntegerBits::fromSigned(64, std::int64_t{1} << 32).value();
        EXPECT_EQ(Factor.checkedMulSigned(Factor), std::unexpected(SignedArithmeticError::Overflow));
        for (const auto Width : {65U, 128U, 256U, 257U})
        {
            SCOPED_TRACE(Width);
            const auto One = IntegerBits::fromSigned(Width, 1).value();
            const auto Two = IntegerBits::fromSigned(Width, 2).value();
            const auto Min = One.shiftLeftWrapping(Width - 1U);
            const auto Half = Min.shiftRightArithmetic(1);
            EXPECT_EQ(Half.checkedMulSigned(Two), Min);
            const auto BelowHalf = Half.checkedSubSigned(One);
            ASSERT_TRUE(BelowHalf);
            EXPECT_EQ(BelowHalf->checkedMulSigned(Two), std::unexpected(SignedArithmeticError::Overflow));
            const auto Zero = IntegerBits::fromSigned(Width, 0).value();
            EXPECT_EQ(Min.checkedMulSigned(Zero), Zero);
        }
    }

    // Wrapping arithmetic and shifts support fixed-width concrete integer semantics including 257-bit storage.
    TEST(IntegerBitsTest, EvaluatesWrappingArithmeticAndShifts)
    {
        const auto MaxI8 = IntegerBits::fromSigned(8, 127).value();
        const auto MinI8 = IntegerBits::fromSigned(8, -128).value();
        const auto One8 = IntegerBits::fromSigned(8, 1).value();
        const auto NegOne8 = IntegerBits::fromSigned(8, -1).value();
        const auto Zero8 = IntegerBits::fromSigned(8, 0).value();

        EXPECT_EQ(MaxI8.wrappingAdd(One8), MinI8);
        EXPECT_EQ(MinI8.wrappingSub(One8), MaxI8);
        EXPECT_EQ(MinI8.wrappingDivSigned(NegOne8), MinI8);
        EXPECT_EQ(MinI8.wrappingRemSigned(NegOne8), Zero8);
        EXPECT_FALSE(MaxI8.wrappingDivSigned(Zero8));
        EXPECT_FALSE(MaxI8.wrappingDivUnsigned(Zero8));
        EXPECT_EQ(One8.shiftLeftWrapping(8), Zero8);
        EXPECT_EQ(IntegerBits::fromSigned(8, -2).value().shiftRightArithmetic(8), NegOne8);
        EXPECT_EQ(IntegerBits::fromSigned(8, -2).value().shiftRightLogical(8), Zero8);

        const auto Big257 = IntegerBits::fromUnsigned(257, 1).value().shiftLeftWrapping(256);
        EXPECT_TRUE(Big257.isNegative());
        EXPECT_EQ(Big257.toDecimalString(false), "115792089237316195423570985008687907853269984665640564039457584007913129639936");
        const auto Divided = Big257.wrappingDivUnsigned(IntegerBits::fromUnsigned(257, 2).value());
        ASSERT_TRUE(Divided);
        EXPECT_EQ(*Divided, IntegerBits::fromUnsigned(257, 1).value().shiftLeftWrapping(255));
    }

    // Compare wrapping sums, differences, products and their signed overflow decisions with APInt.
    TEST(IntegerBitsTest, MatchesReferenceAdditionAndSubtractionAcrossWidths)
    {
        std::mt19937_64 Random(43);
        for (const auto Width : Widths)
        {
            SCOPED_TRACE(Width);
            const auto Generate = [&]()
            {
                std::vector<std::uint64_t> Words((Width + 63U) / 64U);
                std::ranges::generate(Words, std::ref(Random));
                Words.back() &= AllBits >> ((64U - Width % 64U) % 64U);
                return Words;
            };
            for (unsigned Trial = 0; Trial < 32U; ++Trial)
            {
                SCOPED_TRACE(Trial);
                const auto Left = Generate();
                const auto Right = Generate();
                const auto A = IntegerBits::fromWords(Width, Left);
                const auto B = IntegerBits::fromWords(Width, Right);
                ASSERT_TRUE(A && B);
                const llvm::APInt X(Width, Left);
                const llvm::APInt Y(Width, Right);
                const auto Check = [](const auto& Wrapped, const auto& Checked, const llvm::APInt& Reference, bool Overflow)
                {
                    ASSERT_TRUE(Wrapped);
                    EXPECT_EQ(Wrapped->bitWidth(), Reference.getBitWidth());
                    EXPECT_TRUE(std::ranges::equal(Wrapped->words(), std::span(Reference.getRawData(), Reference.getNumWords())));
                    if (Overflow)
                    {
                        EXPECT_EQ(Checked, std::unexpected(SignedArithmeticError::Overflow));
                    }
                    else
                    {
                        EXPECT_EQ(Checked, *Wrapped);
                    }
                };
                bool Overflow = false;
                const auto Sum = X.sadd_ov(Y, Overflow);
                Check(A->wrappingAdd(*B), A->checkedAddSigned(*B), Sum, Overflow);
                const auto Difference = X.ssub_ov(Y, Overflow);
                Check(A->wrappingSub(*B), A->checkedSubSigned(*B), Difference, Overflow);
                const auto Product = X.smul_ov(Y, Overflow);
                Check(A->wrappingMul(*B), A->checkedMulSigned(*B), Product, Overflow);
            }
        }
    }

    // Squaring an all-ones value stresses consecutive carries and decimal chunk padding across the inline boundary.
    TEST(IntegerBitsTest, PreservesFullProductsAndDecimalChunksAcrossStorageWidths)
    {
        for (const auto Width : {65U, 127U, 128U, 129U, 256U, 257U, 512U})
        {
            SCOPED_TRACE(Width);
            const auto Ones = IntegerBits::fromSigned(Width, -1);
            ASSERT_TRUE(Ones);
            const auto Wide = Ones->zeroExtend(2U * Width + 1U);
            ASSERT_TRUE(Wide);
            const auto Product = Wide->checkedMulSigned(*Wide);
            ASSERT_TRUE(Product);
            const auto Reference = llvm::APInt::getAllOnes(Width).zext(Wide->bitWidth());
            llvm::SmallVector<char, 256> Decimal;
            (Reference * Reference).toString(Decimal, 10, false);
            const std::string_view Expected(Decimal.data(), Decimal.size());
            EXPECT_EQ(Product->toDecimalString(false), Expected);
            EXPECT_EQ(IntegerBits::parseUnsigned(Product->bitWidth(), Expected, NumericBase::Decimal), *Product);
            EXPECT_EQ(Ones->wrappingMul(*Ones), IntegerBits::fromUnsigned(Width, 1));
        }
    }

    // Compare signed and unsigned division across word boundaries, including the carry from a full 64-bit divisor.
    TEST(IntegerBitsTest, MatchesReferenceDivisionAcrossEffectiveWidths)
    {
        std::mt19937_64 Random(42);
        for (const std::uint32_t Width : {1U, 8U, 63U, 64U, 65U, 127U, 128U, 129U, 256U, 257U})
        {
            SCOPED_TRACE(Width);
            std::vector<std::uint64_t> Left((Width + 63U) / 64U);
            std::vector<std::uint64_t> Right(Left.size());
            for (unsigned Trial = 0; Trial < 64; ++Trial)
            {
                SCOPED_TRACE(Trial);
                std::ranges::generate(Left, std::ref(Random));
                std::ranges::generate(Right, std::ref(Random));
                if (Trial % 2 == 0)
                {
                    std::fill(Right.begin() + 1, Right.end(), 0);
                }
                const auto Mask = ~std::uint64_t{0} >> ((64U - Width % 64U) % 64U);
                Left.back() &= Mask;
                Right.back() &= Mask;
                if (std::ranges::all_of(Right, [](auto Word)
                                        {
                                            return Word == 0;
                                        }))
                {
                    Right.front() = 1;
                }
                const auto A = IntegerBits::fromWords(Width, Left);
                const auto B = IntegerBits::fromWords(Width, Right);
                ASSERT_TRUE(A && B);
                const llvm::APInt X(Width, Left);
                const llvm::APInt Y(Width, Right);
                const auto Check = [](const std::optional<IntegerBits>& Actual, const llvm::APInt& Expected)
                {
                    ASSERT_TRUE(Actual);
                    EXPECT_EQ(Actual->bitWidth(), Expected.getBitWidth());
                    EXPECT_TRUE(std::ranges::equal(Actual->words(), std::span(Expected.getRawData(), Expected.getNumWords())));
                };
                Check(A->wrappingDivUnsigned(*B), X.udiv(Y));
                Check(A->wrappingRemUnsigned(*B), X.urem(Y));
                Check(A->wrappingDivSigned(*B), X.sdiv(Y));
                Check(A->wrappingRemSigned(*B), X.srem(Y));
            }
        }
    }

    // The initial partial remainder starts on either side of exact 64- and 128-bit shift boundaries.
    TEST(IntegerBitsTest, DividesAcrossWholeWordAndPartialWordShifts)
    {
        constexpr std::uint64_t Words[] = {0xFEBA'7654'3210'1234ULL, 0xA135'79BD'0246'8ACEULL};
        const auto Divisor = IntegerBits::fromWords(257, Words);
        const auto One = IntegerBits::fromUnsigned(257, 1);
        const auto Five = IntegerBits::fromUnsigned(257, 5);
        ASSERT_TRUE(Divisor && One && Five);
        for (const auto Shift : {0U, 62U, 63U, 64U, 126U, 127U, 128U, 129U})
        {
            SCOPED_TRACE(Shift);
            const auto Dividend = Divisor->shiftLeftWrapping(Shift).wrappingAdd(*Five);
            ASSERT_TRUE(Dividend);
            EXPECT_EQ(Dividend->wrappingDivUnsigned(*Divisor), One->shiftLeftWrapping(Shift));
            EXPECT_EQ(Dividend->wrappingRemUnsigned(*Divisor), Five);
        }
    }

    // Near-equal maximum-width operands have at most two quotient bits to compute, even for a nonzero remainder.
    TEST(IntegerBitsTest, DividesNearlyEqualMaximumWidthOperands)
    {
        const auto One = IntegerBits::fromUnsigned(IntegerBits::MaxBitWidth, 1);
        ASSERT_TRUE(One);
        const auto Top = One->shiftLeftWrapping(IntegerBits::MaxBitWidth - 1U);
        const auto Next = Top.wrappingAdd(*One);
        ASSERT_TRUE(Next);
        EXPECT_EQ(Top.wrappingDivUnsigned(Top), One);
        EXPECT_EQ(Top.wrappingRemUnsigned(*Next), Top);
        const auto Half = Top.shiftRightLogical(1);
        EXPECT_EQ(Next->wrappingDivUnsigned(Half), One->shiftLeftWrapping(1));
        EXPECT_EQ(Next->wrappingRemUnsigned(Half), One);
    }

    // A maximum-width high bit divided by one must not scan the full storage once per bit.
    TEST(IntegerBitsTest, DividesMaximumWidthByOne)
    {
        const auto One = IntegerBits::fromUnsigned(IntegerBits::MaxBitWidth, 1);
        ASSERT_TRUE(One);
        const auto Top = One->shiftLeftWrapping(IntegerBits::MaxBitWidth - 1U);
        EXPECT_EQ(Top.wrappingDivUnsigned(*One), Top);
        const auto Remainder = Top.wrappingRemUnsigned(*One);
        ASSERT_TRUE(Remainder);
        EXPECT_TRUE(Remainder->isZero());
    }

    // Inline 256-bit moves preserve source values, heap moves reset the source to canonical 64-bit zero, and std::hash supports unordered containers.
    TEST(IntegerBitsTest, HandlesInlineAndHeapMovesAndStdHash)
    {
        const std::uint64_t InlineWords[] = {1U, 2U, 3U, 4U};
        auto InlineVal = IntegerBits::fromWords(256U, InlineWords).value();
        const IntegerBits InlineMoved(std::move(InlineVal));
        EXPECT_EQ(InlineMoved, InlineVal);
        EXPECT_EQ(InlineMoved.bitWidth(), 256U);

        const std::uint64_t HeapWords[] = {10U, 20U, 30U, 40U, 50U, 60U};
        auto HeapVal = IntegerBits::fromWords(384U, HeapWords).value();
        const IntegerBits ExpectedHeap = HeapVal;
        const IntegerBits HeapMoved(std::move(HeapVal));
        EXPECT_EQ(HeapMoved, ExpectedHeap);
        EXPECT_EQ(HeapVal.bitWidth(), 64U);
        EXPECT_TRUE(HeapVal.isZero());

        std::unordered_set<IntegerBits> Set;
        Set.insert(InlineMoved);
        Set.insert(HeapMoved);
        Set.insert(IntegerBits::fromUnsigned(64U, 99U).value());
        EXPECT_EQ(Set.size(), 3U);
        EXPECT_TRUE(Set.contains(ExpectedHeap));

        // Verify 64-bit single-word fast paths and mismatched-width rejection.
        const auto A = IntegerBits::fromUnsigned(64U, 100U).value();
        const auto B = IntegerBits::fromUnsigned(64U, 37U).value();
        const auto Narrow = IntegerBits::fromUnsigned(32U, 37U).value();
        EXPECT_EQ(A.wrappingAdd(B).value().tryGetUInt64(), 137U);
        EXPECT_EQ(A.wrappingSub(B).value().tryGetUInt64(), 63U);
        EXPECT_EQ(A.wrappingMul(B).value().tryGetUInt64(), 3700U);
        EXPECT_EQ(A.wrappingDivUnsigned(B).value().tryGetUInt64(), 2U);
        EXPECT_EQ(A.wrappingRemUnsigned(B).value().tryGetUInt64(), 26U);
        EXPECT_FALSE(A.wrappingAdd(Narrow).has_value());
        EXPECT_FALSE(A.wrappingSub(Narrow).has_value());
        EXPECT_FALSE(A.wrappingMul(Narrow).has_value());
        EXPECT_FALSE(A.wrappingDivUnsigned(Narrow).has_value());
        EXPECT_FALSE(A.wrappingRemUnsigned(Narrow).has_value());
        EXPECT_FALSE(A.bitwiseAnd(Narrow).has_value());
        EXPECT_FALSE(A.bitwiseOr(Narrow).has_value());
        EXPECT_FALSE(A.bitwiseXor(Narrow).has_value());
        EXPECT_FALSE(A.compareUnsigned(Narrow).has_value());
        EXPECT_FALSE(A.compareSigned(Narrow).has_value());
        EXPECT_EQ(A.checkedAddSigned(Narrow).error(), SignedArithmeticError::WidthMismatch);
    }

    // Heap-backed (>256-bit) multiplication, signed arithmetic, negative decimal formatting, copy/move/self assignments, and 1-bit signed corners match llvm::APInt.
    TEST(IntegerBitsTest, EvaluatesHeapMultiplicationSignedArithmeticAssignmentsAndOneBitBoundaries)
    {
        static_assert(sizeof(IntegerBits) <= 48U);

        // 1-bit signed arithmetic boundaries (-1 and 0 only).
        const auto OneBitZero = IntegerBits::fromSigned(1U, 0).value();
        const auto OneBitNegOne = IntegerBits::fromSigned(1U, -1).value();
        EXPECT_EQ(OneBitZero.checkedNegateSigned().value(), OneBitZero);
        EXPECT_EQ(OneBitNegOne.checkedNegateSigned().error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(OneBitZero.checkedMulSigned(OneBitZero).value(), OneBitZero);
        EXPECT_EQ(OneBitNegOne.checkedMulSigned(OneBitZero).value(), OneBitZero);
        EXPECT_EQ(OneBitNegOne.checkedMulSigned(OneBitNegOne).error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(OneBitZero.checkedDivSigned(OneBitNegOne).value(), OneBitZero);
        EXPECT_EQ(OneBitNegOne.checkedDivSigned(OneBitNegOne).error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(OneBitNegOne.checkedRemSigned(OneBitNegOne).value(), OneBitZero);

        // 64-bit signed checkedMulSigned and signedDivision fast paths vs llvm::APInt.
        const auto Min64 = IntegerBits::fromSigned(64U, SignedMinimum).value();
        const auto Max64 = IntegerBits::fromSigned(64U, SignedMaximum).value();
        const auto NegOne64 = IntegerBits::fromSigned(64U, -1).value();
        const auto Two64 = IntegerBits::fromSigned(64U, 2).value();
        const auto HalfMin64 = IntegerBits::fromSigned(64U, SignedMinimum / 2).value();
        EXPECT_EQ(HalfMin64.checkedMulSigned(Two64).value(), Min64);
        EXPECT_EQ(HalfMin64.checkedMulSigned(IntegerBits::fromSigned(64U, -2).value()).error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(Max64.checkedMulSigned(Two64).error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(Min64.checkedDivSigned(NegOne64).error(), SignedArithmeticError::Overflow);
        EXPECT_EQ(Min64.checkedRemSigned(NegOne64).value(), IntegerBits::fromSigned(64U, 0).value());

        // >256-bit heap multiplication, signed arithmetic, and negative decimal string cross-checked against llvm::APInt.
        std::mt19937_64 Random(20261224ULL);
        for (const std::uint32_t Width : {257U, 384U, 512U})
        {
            SCOPED_TRACE(Width);
            const std::size_t Words = (Width + 63U) / 64U;
            const std::uint64_t LastMask = Width % 64U == 0U ? AllBits : ((std::uint64_t{1} << (Width % 64U)) - 1U);
            std::vector<std::uint64_t> Left(Words);
            std::vector<std::uint64_t> Right(Words);
            for (unsigned Trial = 0; Trial < 16U; ++Trial)
            {
                std::ranges::generate(Left, std::ref(Random));
                std::ranges::generate(Right, std::ref(Random));
                Left.back() &= LastMask;
                Right.back() &= LastMask;
                const auto A = IntegerBits::fromWords(Width, Left).value();
                const auto B = IntegerBits::fromWords(Width, Right).value();
                const llvm::APInt ApA(Width, Left);
                const llvm::APInt ApB(Width, Right);

                const auto Prod = A.wrappingMul(B).value();
                const llvm::APInt ApProd = ApA * ApB;
                EXPECT_TRUE(std::ranges::equal(Prod.words(), std::span(ApProd.getRawData(), ApProd.getNumWords())));

                bool SignedMulOverflow = false;
                const llvm::APInt ApCheckedMul = ApA.smul_ov(ApB, SignedMulOverflow);
                const auto CheckedMul = A.checkedMulSigned(B);
                EXPECT_EQ(!CheckedMul.has_value(), SignedMulOverflow);
                if (CheckedMul.has_value())
                {
                    EXPECT_TRUE(std::ranges::equal(CheckedMul->words(), std::span(ApCheckedMul.getRawData(), ApCheckedMul.getNumWords())));
                }
            }

            // Exact -2^(Width - 1) boundary in heap checkedMulSigned and negative toDecimalString.
            const auto One = IntegerBits::fromSigned(Width, 1).value();
            const auto NegOne = IntegerBits::fromSigned(Width, -1).value();
            const auto ShiftHalf = IntegerBits::fromSigned(Width, static_cast<std::int64_t>(Width / 2U)).value();
            const auto ShiftOther = IntegerBits::fromSigned(Width, static_cast<std::int64_t>(Width - 1U - Width / 2U)).value();
            const auto HalfPow = One.checkedShiftLeftSigned(ShiftHalf).value();
            const auto OtherPow = One.checkedShiftLeftSigned(ShiftOther).value();
            const auto MinVal = NegOne.checkedShiftLeftSigned(IntegerBits::fromSigned(Width, static_cast<std::int64_t>(Width - 1U)).value()).value();
            EXPECT_EQ(HalfPow.checkedNegateSigned().value().checkedMulSigned(OtherPow).value(), MinVal);
            EXPECT_EQ(HalfPow.checkedMulSigned(OtherPow).error(), SignedArithmeticError::Overflow);
            EXPECT_EQ(MinVal.checkedMulSigned(One).value(), MinVal);
            EXPECT_EQ(MinVal.checkedMulSigned(NegOne).error(), SignedArithmeticError::Overflow);

            const llvm::APInt ApMin = llvm::APInt::getSignedMinValue(Width);
            llvm::SmallVector<char, 256> ApMinStr;
            ApMin.toString(ApMinStr, 10, true);
            EXPECT_EQ(MinVal.toDecimalString(true), std::string_view(ApMinStr.data(), ApMinStr.size()));
        }

        // Heap copy-assign (same-width reuse, different-width resize, inline<->heap), move-assign, and self-assignments.
        const std::uint64_t HeapAWords[] = {1U, 2U, 3U, 4U, 5U, 6U};
        const std::uint64_t HeapBWords[] = {9U, 8U, 7U, 6U, 5U, 4U};
        const std::uint64_t HeapCWords[] = {11U, 22U, 33U, 44U, 55U, 66U, 77U, 88U};
        auto A = IntegerBits::fromWords(384U, HeapAWords).value();
        const auto B = IntegerBits::fromWords(384U, HeapBWords).value();
        const auto C = IntegerBits::fromWords(512U, HeapCWords).value();
        const auto Inline = IntegerBits::fromUnsigned(128U, 12345U).value();

        // Same-width heap copy assignment.
        A = B;
        EXPECT_EQ(A, B);
        // Self copy-assignment on heap.
        const auto* AliasA = &A;
        A = *AliasA;
        EXPECT_EQ(A, B);
        // Cross-width heap copy assignment.
        A = C;
        EXPECT_EQ(A, C);
        // Heap -> inline copy assignment and inline -> heap copy assignment.
        A = Inline;
        EXPECT_EQ(A, Inline);
        A = C;
        EXPECT_EQ(A, C);
        // Self move-assignment on heap.
        auto* MutableAliasA = &A;
        A = std::move(*MutableAliasA);
        EXPECT_EQ(A, C);
        // Heap move-assignment into another heap value resets source to 64-bit zero.
        auto Target = B;
        Target = std::move(A);
        EXPECT_EQ(Target, C);
        EXPECT_EQ(A.bitWidth(), 64U);
        EXPECT_TRUE(A.isZero());
    }
} // namespace ink::core::test
