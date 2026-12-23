#include "ink/core/numeric/integer_bits.h"

#include <algorithm>
#include <bit>
#include <functional>
#include <limits>
#include <utility>

namespace ink::core
{
    namespace
    {
        constexpr std::uint64_t AllBits = std::numeric_limits<std::uint64_t>::max();

        std::size_t wordCount(std::uint32_t Width) noexcept
        {
            return (static_cast<std::size_t>(Width) + 63U) / 64U;
        }

        std::uint64_t lastWordMask(std::uint32_t Width) noexcept
        {
            const auto Remainder = Width % 64U;
            return Remainder == 0 ? AllBits : (std::uint64_t{1} << Remainder) - 1;
        }

        bool getBit(std::span<const std::uint64_t> Words, std::uint32_t BitIndex) noexcept
        {
            const std::size_t WordIndex = BitIndex / 64U;
            if (WordIndex >= Words.size())
            {
                return false;
            }
            return (Words[WordIndex] & (std::uint64_t{1} << (BitIndex % 64U))) != 0;
        }

        void setBit(std::vector<std::uint64_t>& Words, std::uint32_t BitIndex) noexcept
        {
            Words[BitIndex / 64U] |= std::uint64_t{1} << (BitIndex % 64U);
        }

        std::uint32_t highestSetBitPlusOne(std::span<const std::uint64_t> Words) noexcept
        {
            for (std::size_t Index = Words.size(); Index > 0; --Index)
            {
                const std::uint64_t Word = Words[Index - 1];
                if (Word != 0)
                {
                    return static_cast<std::uint32_t>((Index - 1) * 64U + (64U - static_cast<std::size_t>(std::countl_zero(Word))));
                }
            }
            return 0;
        }

        std::strong_ordering compareUnsignedWords(std::span<const std::uint64_t> Left, std::span<const std::uint64_t> Right) noexcept
        {
            for (std::size_t Index = Left.size(); Index > 0; --Index)
            {
                if (Left[Index - 1] < Right[Index - 1])
                {
                    return std::strong_ordering::less;
                }
                if (Left[Index - 1] > Right[Index - 1])
                {
                    return std::strong_ordering::greater;
                }
            }
            return std::strong_ordering::equal;
        }

        void subtractInPlace(std::span<std::uint64_t> Left, std::span<const std::uint64_t> Right) noexcept
        {
            std::uint64_t Borrow = 0;
            for (std::size_t Index = 0; Index < Left.size(); ++Index)
            {
                const std::uint64_t Minuend = Left[Index];
                const std::uint64_t Subtrahend = Right[Index];
                const std::uint64_t FirstDiff = Minuend - Subtrahend;
                const std::uint64_t Borrow1 = Minuend < Subtrahend ? 1U : 0U;
                const std::uint64_t FinalDiff = FirstDiff - Borrow;
                const std::uint64_t Borrow2 = FirstDiff < Borrow ? 1U : 0U;
                Left[Index] = FinalDiff;
                Borrow = Borrow1 | Borrow2;
            }
        }

        void shiftLeftByOneInPlace(std::span<std::uint64_t> Words) noexcept
        {
            std::uint64_t Carry = 0;
            for (std::uint64_t& Word : Words)
            {
                const std::uint64_t NextCarry = Word >> 63U;
                Word = (Word << 1U) | Carry;
                Carry = NextCarry;
            }
        }

        // The destination is zero-initialized and may hold only the low words of the shifted value.
        void shiftRightInto(std::span<const std::uint64_t> Words, std::uint64_t Amount, std::span<std::uint64_t> Destination) noexcept
        {
            const auto WordShift = static_cast<std::size_t>(Amount / 64U);
            const auto BitShift = static_cast<std::uint32_t>(Amount % 64U);
            for (std::size_t Dest = 0; Dest < Destination.size() && Dest + WordShift < Words.size(); ++Dest)
            {
                const std::size_t Src = Dest + WordShift;
                std::uint64_t Value = Words[Src] >> BitShift;
                if (BitShift != 0 && Src + 1 < Words.size())
                {
                    Value |= Words[Src + 1] << (64U - BitShift);
                }
                Destination[Dest] = Value;
            }
        }

        std::vector<std::uint64_t> multiplyUnsignedFull(std::span<const std::uint64_t> Left, std::span<const std::uint64_t> Right)
        {
            const std::size_t LimbCount = Left.size() * 2U;
            std::vector<std::uint32_t> LeftLimbs(LimbCount, 0);
            std::vector<std::uint32_t> RightLimbs(LimbCount, 0);
            for (std::size_t Index = 0; Index < Left.size(); ++Index)
            {
                LeftLimbs[Index * 2U] = static_cast<std::uint32_t>(Left[Index] & 0xFFFF'FFFFU);
                LeftLimbs[Index * 2U + 1U] = static_cast<std::uint32_t>(Left[Index] >> 32U);
                RightLimbs[Index * 2U] = static_cast<std::uint32_t>(Right[Index] & 0xFFFF'FFFFU);
                RightLimbs[Index * 2U + 1U] = static_cast<std::uint32_t>(Right[Index] >> 32U);
            }
            std::vector<std::uint32_t> ProductLimbs(LimbCount * 2U, 0);
            for (std::size_t LeftIndex = 0; LeftIndex < LimbCount; ++LeftIndex)
            {
                const std::uint64_t LeftValue = LeftLimbs[LeftIndex];
                if (LeftValue == 0)
                {
                    continue;
                }
                std::uint64_t Carry = 0;
                for (std::size_t RightIndex = 0; RightIndex < LimbCount; ++RightIndex)
                {
                    const std::size_t DestIndex = LeftIndex + RightIndex;
                    const std::uint64_t Product = LeftValue * static_cast<std::uint64_t>(RightLimbs[RightIndex]) + static_cast<std::uint64_t>(ProductLimbs[DestIndex]) + Carry;
                    ProductLimbs[DestIndex] = static_cast<std::uint32_t>(Product & 0xFFFF'FFFFU);
                    Carry = Product >> 32U;
                }
                std::size_t CarryIndex = LeftIndex + LimbCount;
                while (Carry != 0 && CarryIndex < ProductLimbs.size())
                {
                    const std::uint64_t Sum = static_cast<std::uint64_t>(ProductLimbs[CarryIndex]) + Carry;
                    ProductLimbs[CarryIndex] = static_cast<std::uint32_t>(Sum & 0xFFFF'FFFFU);
                    Carry = Sum >> 32U;
                    ++CarryIndex;
                }
            }
            std::vector<std::uint64_t> ProductWords(Left.size() * 2U, 0);
            for (std::size_t Index = 0; Index < ProductWords.size(); ++Index)
            {
                ProductWords[Index] = static_cast<std::uint64_t>(ProductLimbs[Index * 2U]) | (static_cast<std::uint64_t>(ProductLimbs[Index * 2U + 1U]) << 32U);
            }
            return ProductWords;
        }

        std::pair<std::vector<std::uint64_t>, std::vector<std::uint64_t>> divRemUnsignedWords(std::span<const std::uint64_t> Dividend, std::span<const std::uint64_t> Divisor)
        {
            const std::size_t Count = Dividend.size();
            std::vector<std::uint64_t> Quotient(Count, 0);
            std::vector<std::uint64_t> Remainder(Count, 0);
            const std::uint32_t TopBits = highestSetBitPlusOne(Dividend);
            const std::uint32_t DivisorBits = highestSetBitPlusOne(Divisor);
            if (TopBits < DivisorBits)
            {
                std::ranges::copy(Dividend, Remainder.begin());
            }
            else if (DivisorBits == 1U)
            {
                std::ranges::copy(Dividend, Quotient.begin());
            }
            else if (TopBits <= 64U)
            {
                Quotient.front() = Dividend.front() / Divisor.front();
                Remainder.front() = Dividend.front() % Divisor.front();
            }
            else if (DivisorBits <= 64U)
            {
                // The carry is the 65th bit of the shifted remainder when the divisor spans a full word.
                std::uint64_t Current = 0;
                for (std::uint32_t Step = TopBits; Step > 0; --Step)
                {
                    const bool Carry = (Current >> 63U) != 0;
                    Current = (Current << 1U) | static_cast<std::uint64_t>(getBit(Dividend, Step - 1));
                    if (Carry || Current >= Divisor.front())
                    {
                        Current -= Divisor.front();
                        setBit(Quotient, Step - 1);
                    }
                }
                Remainder.front() = Current;
            }
            else
            {
                // The partial remainder before shifting is always smaller than the divisor.
                const std::size_t ActiveWords = std::min(Count, wordCount(DivisorBits + 1U));
                const auto Partial = std::span(Remainder).first(ActiveWords);
                const auto Denominator = Divisor.first(ActiveWords);
                // The leading DivisorBits - 1 bits already form a remainder smaller than the divisor.
                // Only the remaining bits can contribute to the quotient.
                const auto QuotientBits = TopBits - DivisorBits + 1U;
                shiftRightInto(Dividend, QuotientBits, Partial);
                for (std::uint32_t Step = QuotientBits; Step > 0; --Step)
                {
                    shiftLeftByOneInPlace(Partial);
                    Partial.front() |= static_cast<std::uint64_t>(getBit(Dividend, Step - 1));
                    if (compareUnsignedWords(Partial, Denominator) != std::strong_ordering::less)
                    {
                        subtractInPlace(Partial, Denominator);
                        setBit(Quotient, Step - 1);
                    }
                }
            }
            return {std::move(Quotient), std::move(Remainder)};
        }

        bool isAllZero(std::span<const std::uint64_t> Words) noexcept
        {
            return std::all_of(Words.begin(), Words.end(), [](std::uint64_t Word)
                               {
                                   return Word == 0;
                               });
        }
    } // namespace

    IntegerBits::IntegerBits()
        : BitWidth(64U),
          Words(1U, 0U)
    {
    }

    IntegerBits::IntegerBits(std::uint32_t Width, std::vector<std::uint64_t> Words)
        : BitWidth(Width),
          Words(std::move(Words))
    {
    }

    bool IntegerBits::isValidWidth(std::uint32_t Width) noexcept
    {
        return Width != 0 && Width <= MaxBitWidth;
    }

    std::optional<IntegerBits> IntegerBits::fromWords(std::uint32_t Width, std::span<const std::uint64_t> Words)
    {
        if (!isValidWidth(Width))
        {
            return std::nullopt;
        }
        const auto Count = wordCount(Width);
        for (std::size_t Index = Count; Index < Words.size(); ++Index)
        {
            if (Words[Index] != 0)
            {
                return std::nullopt;
            }
        }
        if (Words.size() >= Count && (Words[Count - 1] & ~lastWordMask(Width)) != 0)
        {
            return std::nullopt;
        }
        std::vector<std::uint64_t> Storage(Count, 0);
        std::copy_n(Words.begin(), std::min(Count, Words.size()), Storage.begin());
        return IntegerBits(Width, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::fromUnsigned(std::uint32_t Width, std::uint64_t Value)
    {
        if (!isValidWidth(Width) || (Width < 64 && (Value >> Width) != 0))
        {
            return std::nullopt;
        }
        std::vector<std::uint64_t> Storage(wordCount(Width), 0);
        Storage[0] = Value;
        return IntegerBits(Width, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::fromSigned(std::uint32_t Width, std::int64_t Value)
    {
        if (!isValidWidth(Width))
        {
            return std::nullopt;
        }
        if (Width < 64)
        {
            const auto Minimum = -(std::int64_t{1} << (Width - 1));
            const auto Maximum = (std::int64_t{1} << (Width - 1)) - 1;
            if (Value < Minimum || Value > Maximum)
            {
                return std::nullopt;
            }
        }
        std::vector<std::uint64_t> Storage(wordCount(Width), Value < 0 ? AllBits : 0);
        Storage[0] = static_cast<std::uint64_t>(Value);
        Storage.back() &= lastWordMask(Width);
        return IntegerBits(Width, std::move(Storage));
    }

    std::uint32_t IntegerBits::bitWidth() const noexcept
    {
        return BitWidth;
    }

    std::span<const std::uint64_t> IntegerBits::words() const noexcept
    {
        return Words;
    }

    bool IntegerBits::isZero() const noexcept
    {
        return isAllZero(Words);
    }

    bool IntegerBits::isNegative() const noexcept
    {
        return (Words.back() & (std::uint64_t{1} << ((BitWidth - 1) % 64U))) != 0;
    }

    bool IntegerBits::isSignedMin() const noexcept
    {
        if (!isNegative())
        {
            return false;
        }
        for (std::size_t Index = 0; Index + 1 < Words.size(); ++Index)
        {
            if (Words[Index] != 0)
            {
                return false;
            }
        }
        const std::uint64_t SignBit = std::uint64_t{1} << ((BitWidth - 1) % 64U);
        return Words.back() == SignBit;
    }

    bool IntegerBits::highBitsEqual(std::uint32_t FirstBit, bool Set) const noexcept
    {
        if (FirstBit >= BitWidth)
        {
            return true;
        }
        const std::size_t FirstWord = FirstBit / 64U;
        for (std::size_t Index = FirstWord; Index < Words.size(); ++Index)
        {
            std::uint64_t Mask = Index == FirstWord ? AllBits << (FirstBit % 64U) : AllBits;
            if (Index + 1 == Words.size())
            {
                Mask &= lastWordMask(BitWidth);
            }
            if ((Words[Index] & Mask) != (Set ? Mask : 0))
            {
                return false;
            }
        }
        return true;
    }

    bool IntegerBits::fitsUnsigned(std::uint32_t Width) const noexcept
    {
        return isValidWidth(Width) && highBitsEqual(Width, false);
    }

    bool IntegerBits::fitsSigned(std::uint32_t Width) const noexcept
    {
        return isValidWidth(Width) && (Width >= BitWidth || highBitsEqual(Width - 1, isNegative()));
    }

    std::optional<std::uint64_t> IntegerBits::tryGetUInt64() const noexcept
    {
        if (!fitsUnsigned(64))
        {
            return std::nullopt;
        }
        return Words[0];
    }

    std::optional<std::int64_t> IntegerBits::tryGetInt64() const noexcept
    {
        if (!fitsSigned(64))
        {
            return std::nullopt;
        }
        std::uint64_t Bits = Words[0];
        if (BitWidth < 64 && isNegative())
        {
            Bits |= AllBits << BitWidth;
        }
        if (Bits <= static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
        {
            return static_cast<std::int64_t>(Bits);
        }
        return -1 - static_cast<std::int64_t>(~Bits);
    }

    std::optional<IntegerBits> IntegerBits::zeroExtend(std::uint32_t Width) const
    {
        if (!isValidWidth(Width) || Width < BitWidth)
        {
            return std::nullopt;
        }
        std::vector<std::uint64_t> Storage(wordCount(Width), 0);
        std::copy(Words.begin(), Words.end(), Storage.begin());
        return IntegerBits(Width, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::signExtend(std::uint32_t Width) const
    {
        if (!isValidWidth(Width) || Width < BitWidth)
        {
            return std::nullopt;
        }
        const bool Negative = isNegative();
        std::vector<std::uint64_t> Storage(wordCount(Width), Negative ? AllBits : 0);
        std::copy(Words.begin(), Words.end(), Storage.begin());
        if (Negative)
        {
            Storage[Words.size() - 1] |= ~lastWordMask(BitWidth);
        }
        Storage.back() &= lastWordMask(Width);
        return IntegerBits(Width, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::truncate(std::uint32_t Width) const
    {
        if (!isValidWidth(Width) || Width > BitWidth)
        {
            return std::nullopt;
        }
        std::vector<std::uint64_t> Storage(Words.begin(), Words.begin() + wordCount(Width));
        Storage.back() &= lastWordMask(Width);
        return IntegerBits(Width, std::move(Storage));
    }

    IntegerBits IntegerBits::negated() const
    {
        std::vector<std::uint64_t> Storage(Words.size());
        std::uint64_t Carry = 1;
        for (std::size_t Index = 0; Index < Words.size(); ++Index)
        {
            Storage[Index] = ~Words[Index] + Carry;
            Carry = Carry != 0 && Storage[Index] == 0;
        }
        Storage.back() &= lastWordMask(BitWidth);
        return IntegerBits(BitWidth, std::move(Storage));
    }

    IntegerBits IntegerBits::bitwiseNot() const
    {
        std::vector<std::uint64_t> Storage(Words.size());
        for (std::size_t Index = 0; Index < Words.size(); ++Index)
        {
            Storage[Index] = ~Words[Index];
        }
        Storage.back() &= lastWordMask(BitWidth);
        return IntegerBits(BitWidth, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::bitwiseAnd(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        std::vector<std::uint64_t> Storage(Words.size());
        for (std::size_t Index = 0; Index < Words.size(); ++Index)
        {
            Storage[Index] = Words[Index] & Other.Words[Index];
        }
        return IntegerBits(BitWidth, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::bitwiseOr(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        std::vector<std::uint64_t> Storage(Words.size());
        for (std::size_t Index = 0; Index < Words.size(); ++Index)
        {
            Storage[Index] = Words[Index] | Other.Words[Index];
        }
        return IntegerBits(BitWidth, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::bitwiseXor(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        std::vector<std::uint64_t> Storage(Words.size());
        for (std::size_t Index = 0; Index < Words.size(); ++Index)
        {
            Storage[Index] = Words[Index] ^ Other.Words[Index];
        }
        return IntegerBits(BitWidth, std::move(Storage));
    }

    std::optional<std::strong_ordering> IntegerBits::compareUnsigned(const IntegerBits& Other) const noexcept
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        return compareUnsignedWords(Words, Other.Words);
    }

    std::optional<std::strong_ordering> IntegerBits::compareSigned(const IntegerBits& Other) const noexcept
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        const bool LeftNeg = isNegative();
        const bool RightNeg = Other.isNegative();
        if (LeftNeg != RightNeg)
        {
            return LeftNeg ? std::strong_ordering::less : std::strong_ordering::greater;
        }
        return compareUnsignedWords(Words, Other.Words);
    }

    std::optional<IntegerBits> IntegerBits::wrappingAdd(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        std::vector<std::uint64_t> Storage(Words.size(), 0);
        std::uint64_t Carry = 0;
        for (std::size_t Index = 0; Index < Words.size(); ++Index)
        {
            const std::uint64_t First = Words[Index] + Other.Words[Index];
            const std::uint64_t Carry1 = First < Words[Index] ? 1U : 0U;
            const std::uint64_t Total = First + Carry;
            const std::uint64_t Carry2 = Total < First ? 1U : 0U;
            Storage[Index] = Total;
            Carry = Carry1 | Carry2;
        }
        Storage.back() &= lastWordMask(BitWidth);
        return IntegerBits(BitWidth, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::wrappingSub(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        std::vector<std::uint64_t> Storage = Words;
        subtractInPlace(Storage, Other.Words);
        Storage.back() &= lastWordMask(BitWidth);
        return IntegerBits(BitWidth, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::wrappingMul(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        const std::vector<std::uint64_t> Full = multiplyUnsignedFull(Words, Other.Words);
        std::vector<std::uint64_t> Storage(Full.begin(), Full.begin() + static_cast<std::ptrdiff_t>(Words.size()));
        Storage.back() &= lastWordMask(BitWidth);
        return IntegerBits(BitWidth, std::move(Storage));
    }

    std::optional<IntegerBits> IntegerBits::wrappingDivUnsigned(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth || Other.isZero())
        {
            return std::nullopt;
        }
        auto [Quotient, Remainder] = divRemUnsignedWords(Words, Other.Words);
        Quotient.back() &= lastWordMask(BitWidth);
        return IntegerBits(BitWidth, std::move(Quotient));
    }

    std::optional<IntegerBits> IntegerBits::wrappingRemUnsigned(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth || Other.isZero())
        {
            return std::nullopt;
        }
        auto [Quotient, Remainder] = divRemUnsignedWords(Words, Other.Words);
        Remainder.back() &= lastWordMask(BitWidth);
        return IntegerBits(BitWidth, std::move(Remainder));
    }

    std::optional<IntegerBits> IntegerBits::wrappingDivSigned(const IntegerBits& Other) const
    {
        const auto Result = checkedDivSigned(Other);
        if (!Result && Result.error() == SignedArithmeticError::Overflow)
        {
            return *this;
        }
        return Result ? std::optional(*Result) : std::nullopt;
    }

    std::optional<IntegerBits> IntegerBits::wrappingRemSigned(const IntegerBits& Other) const
    {
        const auto Result = checkedRemSigned(Other);
        return Result ? std::optional(*Result) : std::nullopt;
    }

    IntegerBits IntegerBits::shiftLeftWrapping(std::uint64_t Amount) const
    {
        if (Amount == 0)
        {
            return *this;
        }
        if (Amount >= BitWidth)
        {
            return IntegerBits(BitWidth, std::vector<std::uint64_t>(Words.size(), 0));
        }
        const std::size_t WordShift = static_cast<std::size_t>(Amount / 64U);
        const std::uint32_t BitShift = static_cast<std::uint32_t>(Amount % 64U);
        std::vector<std::uint64_t> Storage(Words.size(), 0);
        for (std::size_t Index = Words.size(); Index > WordShift; --Index)
        {
            const std::size_t Dest = Index - 1;
            const std::size_t Src = Dest - WordShift;
            std::uint64_t Value = Words[Src] << BitShift;
            if (BitShift != 0 && Src > 0)
            {
                Value |= Words[Src - 1] >> (64U - BitShift);
            }
            Storage[Dest] = Value;
        }
        Storage.back() &= lastWordMask(BitWidth);
        return IntegerBits(BitWidth, std::move(Storage));
    }

    IntegerBits IntegerBits::shiftRightLogical(std::uint64_t Amount) const
    {
        if (Amount == 0)
        {
            return *this;
        }
        if (Amount >= BitWidth)
        {
            return IntegerBits(BitWidth, std::vector<std::uint64_t>(Words.size(), 0));
        }
        std::vector<std::uint64_t> Storage(Words.size(), 0);
        shiftRightInto(Words, Amount, Storage);
        return IntegerBits(BitWidth, std::move(Storage));
    }

    IntegerBits IntegerBits::shiftRightArithmetic(std::uint64_t Amount) const
    {
        if (!isNegative())
        {
            return shiftRightLogical(Amount);
        }
        if (Amount == 0)
        {
            return *this;
        }
        if (Amount >= BitWidth)
        {
            std::vector<std::uint64_t> AllOnes(Words.size(), AllBits);
            AllOnes.back() &= lastWordMask(BitWidth);
            return IntegerBits(BitWidth, std::move(AllOnes));
        }
        IntegerBits Result = shiftRightLogical(Amount);
        const std::uint32_t FirstFillBit = BitWidth - static_cast<std::uint32_t>(Amount);
        const std::size_t FirstFillWord = FirstFillBit / 64U;
        const std::uint32_t FirstFillOffset = FirstFillBit % 64U;
        Result.Words[FirstFillWord] |= AllBits << FirstFillOffset;
        for (std::size_t Index = FirstFillWord + 1; Index < Result.Words.size(); ++Index)
        {
            Result.Words[Index] = AllBits;
        }
        Result.Words.back() &= lastWordMask(BitWidth);
        return Result;
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedNegateSigned() const
    {
        if (isSignedMin())
        {
            return std::unexpected(SignedArithmeticError::Overflow);
        }
        return negated();
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedAddSigned(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::unexpected(SignedArithmeticError::WidthMismatch);
        }
        const IntegerBits Sum = wrappingAdd(Other).value();
        if (isNegative() == Other.isNegative() && Sum.isNegative() != isNegative())
        {
            return std::unexpected(SignedArithmeticError::Overflow);
        }
        return Sum;
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedSubSigned(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::unexpected(SignedArithmeticError::WidthMismatch);
        }
        const IntegerBits Diff = wrappingSub(Other).value();
        if (isNegative() != Other.isNegative() && Diff.isNegative() != isNegative())
        {
            return std::unexpected(SignedArithmeticError::Overflow);
        }
        return Diff;
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedMulSigned(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::unexpected(SignedArithmeticError::WidthMismatch);
        }
        const bool NegResult = isNegative() != Other.isNegative();
        const IntegerBits MagLeft = isNegative() ? negated() : *this;
        const IntegerBits MagRight = Other.isNegative() ? Other.negated() : Other;
        const std::vector<std::uint64_t> Full = multiplyUnsignedFull(MagLeft.Words, MagRight.Words);
        if (isAllZero(Full))
        {
            return IntegerBits(BitWidth, std::vector<std::uint64_t>(Words.size(), 0));
        }
        const std::uint32_t TopBitPlusOne = highestSetBitPlusOne(Full);
        if (!NegResult)
        {
            if (TopBitPlusOne > BitWidth - 1)
            {
                return std::unexpected(SignedArithmeticError::Overflow);
            }
        }
        else
        {
            if (TopBitPlusOne > BitWidth)
            {
                return std::unexpected(SignedArithmeticError::Overflow);
            }
            if (TopBitPlusOne == BitWidth)
            {
                // Only exact -2^(BitWidth - 1) is representable with magnitude bit (BitWidth - 1) set.
                for (std::uint32_t Bit = 0; Bit < BitWidth - 1; ++Bit)
                {
                    if (getBit(Full, Bit))
                    {
                        return std::unexpected(SignedArithmeticError::Overflow);
                    }
                }
            }
        }
        std::vector<std::uint64_t> LowWords(Full.begin(), Full.begin() + static_cast<std::ptrdiff_t>(Words.size()));
        LowWords.back() &= lastWordMask(BitWidth);
        IntegerBits Magnitude(BitWidth, std::move(LowWords));
        return NegResult ? Magnitude.negated() : Magnitude;
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::signedDivision(const IntegerBits& Other, DivisionResult Part) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::unexpected(SignedArithmeticError::WidthMismatch);
        }
        if (Other.isZero())
        {
            return std::unexpected(SignedArithmeticError::DivisionByZero);
        }
        if (Part == DivisionResult::Quotient && isSignedMin() && Other.highBitsEqual(0, true))
        {
            return std::unexpected(SignedArithmeticError::Overflow);
        }
        const bool Negative = isNegative();
        const bool OtherNegative = Other.isNegative();
        const IntegerBits Left = Negative ? negated() : *this;
        const IntegerBits Right = OtherNegative ? Other.negated() : Other;
        auto [Quotient, Remainder] = divRemUnsignedWords(Left.Words, Right.Words);
        const bool IsQuotient = Part == DivisionResult::Quotient;
        const IntegerBits Result(BitWidth, std::move(IsQuotient ? Quotient : Remainder));
        return (IsQuotient ? Negative != OtherNegative : Negative) ? Result.negated() : Result;
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedDivSigned(const IntegerBits& Other) const
    {
        return signedDivision(Other, DivisionResult::Quotient);
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedRemSigned(const IntegerBits& Other) const
    {
        return signedDivision(Other, DivisionResult::Remainder);
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedShiftLeftSigned(const IntegerBits& ShiftAmount) const
    {
        if (ShiftAmount.isNegative())
        {
            return std::unexpected(SignedArithmeticError::NegativeShift);
        }
        if (isZero())
        {
            return *this;
        }
        const auto AmountOpt = ShiftAmount.tryGetUInt64();
        if (!AmountOpt || *AmountOpt >= BitWidth)
        {
            return std::unexpected(SignedArithmeticError::Overflow);
        }
        const IntegerBits Shifted = shiftLeftWrapping(*AmountOpt);
        if (Shifted.shiftRightArithmetic(*AmountOpt) != *this)
        {
            return std::unexpected(SignedArithmeticError::Overflow);
        }
        return Shifted;
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedShiftRightSigned(const IntegerBits& ShiftAmount) const
    {
        if (ShiftAmount.isNegative())
        {
            return std::unexpected(SignedArithmeticError::NegativeShift);
        }
        const auto AmountOpt = ShiftAmount.tryGetUInt64();
        if (!AmountOpt || *AmountOpt >= BitWidth)
        {
            return shiftRightArithmetic(BitWidth);
        }
        return shiftRightArithmetic(*AmountOpt);
    }

    std::string IntegerBits::toDecimalString(bool Signed) const
    {
        if (isZero())
        {
            return "0";
        }
        const bool Negative = Signed && isNegative();
        const IntegerBits Magnitude = Negative ? negated() : *this;
        std::vector<std::uint32_t> Limbs(Magnitude.Words.size() * 2U, 0);
        for (std::size_t Index = 0; Index < Magnitude.Words.size(); ++Index)
        {
            Limbs[Index * 2U] = static_cast<std::uint32_t>(Magnitude.Words[Index] & 0xFFFF'FFFFU);
            Limbs[Index * 2U + 1U] = static_cast<std::uint32_t>(Magnitude.Words[Index] >> 32U);
        }
        while (!Limbs.empty() && Limbs.back() == 0)
        {
            Limbs.pop_back();
        }
        std::vector<std::uint32_t> Chunks;
        constexpr std::uint64_t Base = 1'000'000'000U;
        while (!Limbs.empty())
        {
            std::uint64_t Remainder = 0;
            for (std::size_t Index = Limbs.size(); Index > 0; --Index)
            {
                const std::uint64_t Value = (Remainder << 32U) | Limbs[Index - 1];
                Limbs[Index - 1] = static_cast<std::uint32_t>(Value / Base);
                Remainder = Value % Base;
            }
            Chunks.push_back(static_cast<std::uint32_t>(Remainder));
            while (!Limbs.empty() && Limbs.back() == 0)
            {
                Limbs.pop_back();
            }
        }
        std::string Result;
        if (Negative)
        {
            Result.push_back('-');
        }
        Result += std::to_string(Chunks.back());
        for (std::size_t Index = Chunks.size() - 1; Index > 0; --Index)
        {
            std::string Chunk = std::to_string(Chunks[Index - 1]);
            Result.append(9U - Chunk.size(), '0');
            Result += Chunk;
        }
        return Result;
    }

    bool IntegerBits::operator==(const IntegerBits& Other) const noexcept
    {
        return BitWidth == Other.BitWidth && Words == Other.Words;
    }

    std::size_t IntegerBits::hash() const noexcept
    {
        std::size_t Hash = std::hash<std::uint32_t>{}(BitWidth);
        for (const auto Word : Words)
        {
            Hash ^= std::hash<std::uint64_t>{}(Word) + 0x9e3779b9U + (Hash << 6U) + (Hash >> 2U);
        }
        return Hash;
    }
} // namespace ink::core
