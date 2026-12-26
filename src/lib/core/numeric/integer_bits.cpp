#include "ink/core/support/expected.h"
#include "ink/core/support/hash.h"
#include "ink/core/numeric/integer_bits.h"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <functional>
#include <limits>
#include <memory>
#include <utility>

namespace ink::core
{
    namespace
    {
        constexpr std::uint64_t AllBits = std::numeric_limits<std::uint64_t>::max();

        constexpr std::size_t wordCount(std::uint32_t Width) noexcept
        {
            return (static_cast<std::size_t>(Width) + 63U) / 64U;
        }

        constexpr bool isInlineWidth(std::uint32_t Width) noexcept
        {
            return wordCount(Width) <= IntegerBits::InlineWordCapacity;
        }

        constexpr std::uint64_t lastWordMask(std::uint32_t Width) noexcept
        {
            const auto Remainder = Width % 64U;
            return Remainder == 0 ? AllBits : (std::uint64_t{1} << Remainder) - 1;
        }

        constexpr std::int64_t signExtend64(std::uint64_t Bits, std::uint32_t Width) noexcept
        {
            const std::uint32_t Shift = 64U - Width;
            return static_cast<std::int64_t>(Bits << Shift) >> Shift;
        }

        struct UInt128Product
        {
                std::uint64_t Low = 0;
                std::uint64_t High = 0;
        };

        constexpr UInt128Product multiplyUInt64Full(std::uint64_t Left, std::uint64_t Right) noexcept
        {
            const std::uint64_t LeftLo = Left & 0xFFFF'FFFFU;
            const std::uint64_t LeftHi = Left >> 32U;
            const std::uint64_t RightLo = Right & 0xFFFF'FFFFU;
            const std::uint64_t RightHi = Right >> 32U;

            const std::uint64_t P0 = LeftLo * RightLo;
            const std::uint64_t P1 = LeftLo * RightHi;
            const std::uint64_t P2 = LeftHi * RightLo;
            const std::uint64_t P3 = LeftHi * RightHi;

            const std::uint64_t Middle = (P0 >> 32U) + (P1 & 0xFFFF'FFFFU) + (P2 & 0xFFFF'FFFFU);
            const std::uint64_t Low = (P0 & 0xFFFF'FFFFU) | (Middle << 32U);
            const std::uint64_t High = P3 + (P1 >> 32U) + (P2 >> 32U) + (Middle >> 32U);
            return {Low, High};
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

        void setBit(std::span<std::uint64_t> Words, std::uint32_t BitIndex) noexcept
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

        void unpackWordsToLimbs(std::span<const std::uint64_t> Words, std::span<std::uint32_t> Limbs) noexcept
        {
            for (std::size_t Index = 0; Index < Words.size(); ++Index)
            {
                Limbs[Index * 2U] = static_cast<std::uint32_t>(Words[Index] & 0xFFFF'FFFFU);
                Limbs[Index * 2U + 1U] = static_cast<std::uint32_t>(Words[Index] >> 32U);
            }
        }

        // Arithmetic temporaries for inline IntegerBits must stay on the stack.
        template <typename T, std::size_t InlineCapacity>
        class ScratchBuffer final
        {
            public:
                explicit ScratchBuffer(std::size_t Count)
                    : Count(Count),
                      Heap(Count > InlineCapacity ? std::make_unique<T[]>(Count) : nullptr)
                {
                }

                std::span<T> view() noexcept
                {
                    return {Heap ? Heap.get() : Inline.data(), Count};
                }

            private:
                std::size_t Count;
                std::unique_ptr<T[]> Heap;
                std::array<T, InlineCapacity> Inline{};
        };

        // Product starts at zero. Wrapping multiplication needs only the low half.
        void multiplyInto(std::span<const std::uint64_t> Left, std::span<const std::uint64_t> Right, std::span<std::uint64_t> Product) noexcept
        {
            for (std::size_t I = 0; I < Left.size(); ++I)
            {
                if (Left[I] == 0U)
                {
                    continue;
                }
                const auto Row = Product.subspan(I);
                const auto Count = std::min(Right.size(), Row.size());
                std::uint64_t Carry = 0;
                for (std::size_t J = 0; J < Count; ++J)
                {
                    const auto [Low, High] = multiplyUInt64Full(Left[I], Right[J]);
                    const auto Sum = Low + Row[J];
                    Row[J] = Sum + Carry;
                    // A product plus two words always fits in two words.
                    Carry = High + (Sum < Low) + (Row[J] < Sum);
                }
                if (Count < Row.size())
                {
                    Row[Count] = Carry;
                }
            }
        }

        void divRemUnsignedWords(std::span<const std::uint64_t> Dividend, std::span<const std::uint64_t> Divisor, std::span<std::uint64_t> Quotient, std::span<std::uint64_t> Remainder) noexcept
        {
            const std::size_t Count = Dividend.size();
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
                const auto Partial = Remainder.first(ActiveWords);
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
        }

        bool isAllZero(std::span<const std::uint64_t> Words) noexcept
        {
            return std::ranges::all_of(Words, [](std::uint64_t Word)
                                       {
                                           return Word == 0;
                                       });
        }

        // Borrow non-negative operands. Only a negative value needs temporary storage.
        std::span<const std::uint64_t> magnitudeWords(const IntegerBits& Value, IntegerBits& Storage)
        {
            if (!Value.isNegative())
            {
                return Value.words();
            }
            Storage = Value.negated();
            return Storage.words();
        }

        std::string formatDecimalChunks(bool Negative, std::span<const std::uint32_t> Chunks)
        {
            std::string Result;
            Result.reserve((Negative ? 1U : 0U) + Chunks.size() * 9U);
            if (Negative)
            {
                Result.push_back('-');
            }
            char Buffer[16];
            const auto [HeadEnd, HeadError] = std::to_chars(Buffer, Buffer + sizeof(Buffer), Chunks.back());
            if (HeadError == std::errc{})
            {
                Result.append(Buffer, HeadEnd);
            }
            for (std::size_t Index = Chunks.size() - 1; Index > 0; --Index)
            {
                const auto [End, Error] = std::to_chars(Buffer, Buffer + sizeof(Buffer), Chunks[Index - 1]);
                if (Error == std::errc{})
                {
                    const auto Digits = static_cast<std::size_t>(End - Buffer);
                    Result.append(9U - Digits, '0');
                    Result.append(Buffer, Digits);
                }
            }
            return Result;
        }
    } // namespace

    IntegerBits::IntegerBits() noexcept = default;

    IntegerBits::IntegerBits(std::uint32_t Width, std::uint64_t FillWord)
        : BitWidth(Width)
    {
        const std::size_t Count = wordCount(Width);
        if (Count <= InlineWordCapacity)
        {
            if (FillWord != 0)
            {
                std::fill_n(Storage.Inline.begin(), Count, FillWord);
            }
        }
        else
        {
            Storage.Heap = new std::uint64_t[Count];
            std::fill_n(Storage.Heap, Count, FillWord);
        }
    }

    IntegerBits::IntegerBits(const IntegerBits& Other)
        : BitWidth(Other.BitWidth)
    {
        const std::size_t Count = wordCount(BitWidth);
        if (Count <= InlineWordCapacity)
        {
            Storage.Inline = Other.Storage.Inline;
        }
        else
        {
            Storage.Heap = new std::uint64_t[Count];
            std::copy_n(Other.Storage.Heap, Count, Storage.Heap);
        }
    }

    IntegerBits& IntegerBits::operator=(const IntegerBits& Other)
    {
        if (this == &Other)
        {
            return *this;
        }
        const std::size_t OldCount = wordCount(BitWidth);
        const std::size_t NewCount = wordCount(Other.BitWidth);
        const bool OldHeap = OldCount > InlineWordCapacity;
        const bool NewHeap = NewCount > InlineWordCapacity;
        if (OldHeap && NewHeap && OldCount == NewCount)
        {
            BitWidth = Other.BitWidth;
            std::copy_n(Other.Storage.Heap, NewCount, Storage.Heap);
            return *this;
        }
        if (OldHeap)
        {
            delete[] Storage.Heap;
        }
        BitWidth = Other.BitWidth;
        if (NewHeap)
        {
            Storage.Heap = new std::uint64_t[NewCount];
            std::copy_n(Other.Storage.Heap, NewCount, Storage.Heap);
        }
        else
        {
            Storage.Inline = Other.Storage.Inline;
        }
        return *this;
    }

    IntegerBits::IntegerBits(IntegerBits&& Other) noexcept
        : BitWidth(Other.BitWidth)
    {
        if (isInlineWidth(BitWidth))
        {
            Storage.Inline = Other.Storage.Inline;
        }
        else
        {
            Storage.Heap = Other.Storage.Heap;
            Other.BitWidth = 64U;
            Other.Storage.Inline = {};
        }
    }

    IntegerBits& IntegerBits::operator=(IntegerBits&& Other) noexcept
    {
        if (this == &Other)
        {
            return *this;
        }
        if (!isInlineWidth(BitWidth))
        {
            delete[] Storage.Heap;
        }
        BitWidth = Other.BitWidth;
        if (isInlineWidth(BitWidth))
        {
            Storage.Inline = Other.Storage.Inline;
        }
        else
        {
            Storage.Heap = Other.Storage.Heap;
            Other.BitWidth = 64U;
            Other.Storage.Inline = {};
        }
        return *this;
    }

    IntegerBits::~IntegerBits() noexcept
    {
        if (!isInlineWidth(BitWidth))
        {
            delete[] Storage.Heap;
        }
    }

    std::span<std::uint64_t> IntegerBits::mutableWords() noexcept
    {
        const std::size_t Count = wordCount(BitWidth);
        return Count <= InlineWordCapacity ? std::span<std::uint64_t>(Storage.Inline.data(), Count) : std::span<std::uint64_t>(Storage.Heap, Count);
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
        if (Words.size() > Count && !isAllZero(Words.subspan(Count)))
        {
            return std::nullopt;
        }
        if (Words.size() >= Count && (Words[Count - 1] & ~lastWordMask(Width)) != 0)
        {
            return std::nullopt;
        }
        IntegerBits Result(Width, 0U);
        std::copy_n(Words.begin(), std::min(Count, Words.size()), Result.mutableWords().begin());
        return Result;
    }

    std::optional<IntegerBits> IntegerBits::fromUnsigned(std::uint32_t Width, std::uint64_t Value)
    {
        if (!isValidWidth(Width) || (Width < 64 && (Value >> Width) != 0))
        {
            return std::nullopt;
        }
        IntegerBits Result(Width, 0U);
        Result.mutableWords()[0] = Value;
        return Result;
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
        IntegerBits Result(Width, Value < 0 ? AllBits : 0U);
        const auto Dest = Result.mutableWords();
        Dest[0] = static_cast<std::uint64_t>(Value);
        Dest.back() &= lastWordMask(Width);
        return Result;
    }

    std::uint32_t IntegerBits::bitWidth() const noexcept
    {
        return BitWidth;
    }

    std::span<const std::uint64_t> IntegerBits::words() const noexcept
    {
        const std::size_t Count = wordCount(BitWidth);
        return Count <= InlineWordCapacity ? std::span<const std::uint64_t>(Storage.Inline.data(), Count) : std::span<const std::uint64_t>(Storage.Heap, Count);
    }

    bool IntegerBits::isZero() const noexcept
    {
        return BitWidth <= 64U ? Storage.Inline[0] == 0U : isAllZero(words());
    }

    bool IntegerBits::isNegative() const noexcept
    {
        return (words().back() & (std::uint64_t{1} << ((BitWidth - 1) % 64U))) != 0;
    }

    bool IntegerBits::isSignedMin() const noexcept
    {
        const auto View = words();
        const std::uint64_t SignBit = std::uint64_t{1} << ((BitWidth - 1) % 64U);
        return View.back() == SignBit && isAllZero(View.first(View.size() - 1U));
    }

    bool IntegerBits::highBitsEqual(std::uint32_t FirstBit, bool Set) const noexcept
    {
        if (FirstBit >= BitWidth)
        {
            return true;
        }
        const auto View = words();
        const std::size_t FirstWord = FirstBit / 64U;
        for (std::size_t Index = FirstWord; Index < View.size(); ++Index)
        {
            std::uint64_t Mask = Index == FirstWord ? AllBits << (FirstBit % 64U) : AllBits;
            if (Index + 1 == View.size())
            {
                Mask &= lastWordMask(BitWidth);
            }
            if ((View[Index] & Mask) != (Set ? Mask : 0))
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
        return words()[0];
    }

    std::optional<std::int64_t> IntegerBits::tryGetInt64() const noexcept
    {
        if (!fitsSigned(64))
        {
            return std::nullopt;
        }
        std::uint64_t Bits = words()[0];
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
        IntegerBits Result(Width, 0U);
        const auto Src = words();
        std::ranges::copy(Src, Result.mutableWords().begin());
        return Result;
    }

    std::optional<IntegerBits> IntegerBits::signExtend(std::uint32_t Width) const
    {
        if (!isValidWidth(Width) || Width < BitWidth)
        {
            return std::nullopt;
        }
        const bool Negative = isNegative();
        IntegerBits Result(Width, Negative ? AllBits : 0U);
        const auto Src = words();
        const auto Dest = Result.mutableWords();
        std::ranges::copy(Src, Dest.begin());
        if (Negative)
        {
            Dest[Src.size() - 1] |= ~lastWordMask(BitWidth);
        }
        Dest.back() &= lastWordMask(Width);
        return Result;
    }

    std::optional<IntegerBits> IntegerBits::truncate(std::uint32_t Width) const
    {
        if (!isValidWidth(Width) || Width > BitWidth)
        {
            return std::nullopt;
        }
        IntegerBits Result(Width, 0U);
        const auto Dest = Result.mutableWords();
        std::copy_n(words().begin(), Dest.size(), Dest.begin());
        Dest.back() &= lastWordMask(Width);
        return Result;
    }

    IntegerBits IntegerBits::negated() const
    {
        IntegerBits Result(BitWidth, 0U);
        if (BitWidth <= 64U)
        {
            Result.Storage.Inline[0] = (std::uint64_t{0} - Storage.Inline[0]) & lastWordMask(BitWidth);
            return Result;
        }
        const auto Src = words();
        const auto Dest = Result.mutableWords();
        std::uint64_t Carry = 1;
        for (std::size_t Index = 0; Index < Src.size(); ++Index)
        {
            Dest[Index] = ~Src[Index] + Carry;
            Carry = Carry != 0 && Dest[Index] == 0;
        }
        Dest.back() &= lastWordMask(BitWidth);
        return Result;
    }

    IntegerBits IntegerBits::bitwiseNot() const
    {
        IntegerBits Result(BitWidth, 0U);
        if (BitWidth <= 64U)
        {
            Result.Storage.Inline[0] = (~Storage.Inline[0]) & lastWordMask(BitWidth);
            return Result;
        }
        const auto Src = words();
        const auto Dest = Result.mutableWords();
        for (std::size_t Index = 0; Index < Src.size(); ++Index)
        {
            Dest[Index] = ~Src[Index];
        }
        Dest.back() &= lastWordMask(BitWidth);
        return Result;
    }

    std::optional<IntegerBits> IntegerBits::applyBitwiseBinary(const IntegerBits& Other, BitwiseOp Op) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        const auto Combine = [Op](std::uint64_t Left, std::uint64_t Right) noexcept -> std::uint64_t
        {
            switch (Op)
            {
            case BitwiseOp::And:
                return Left & Right;
            case BitwiseOp::Or:
                return Left | Right;
            case BitwiseOp::Xor:
                return Left ^ Right;
            }
            return 0U;
        };
        IntegerBits Result(BitWidth, 0U);
        if (BitWidth <= 64U)
        {
            Result.Storage.Inline[0] = Combine(Storage.Inline[0], Other.Storage.Inline[0]);
            return Result;
        }
        const auto Left = words();
        const auto Right = Other.words();
        const auto Dest = Result.mutableWords();
        for (std::size_t Index = 0; Index < Left.size(); ++Index)
        {
            Dest[Index] = Combine(Left[Index], Right[Index]);
        }
        return Result;
    }

    std::optional<IntegerBits> IntegerBits::bitwiseAnd(const IntegerBits& Other) const
    {
        return applyBitwiseBinary(Other, BitwiseOp::And);
    }

    std::optional<IntegerBits> IntegerBits::bitwiseOr(const IntegerBits& Other) const
    {
        return applyBitwiseBinary(Other, BitwiseOp::Or);
    }

    std::optional<IntegerBits> IntegerBits::bitwiseXor(const IntegerBits& Other) const
    {
        return applyBitwiseBinary(Other, BitwiseOp::Xor);
    }

    std::optional<std::strong_ordering> IntegerBits::compareUnsigned(const IntegerBits& Other) const noexcept
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        if (BitWidth <= 64U)
        {
            return Storage.Inline[0] <=> Other.Storage.Inline[0];
        }
        return compareUnsignedWords(words(), Other.words());
    }

    std::optional<std::strong_ordering> IntegerBits::compareSigned(const IntegerBits& Other) const noexcept
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        if (BitWidth <= 64U)
        {
            const std::uint64_t SignBit = std::uint64_t{1} << (BitWidth - 1U);
            return (Storage.Inline[0] ^ SignBit) <=> (Other.Storage.Inline[0] ^ SignBit);
        }
        const bool LeftNeg = isNegative();
        const bool RightNeg = Other.isNegative();
        if (LeftNeg != RightNeg)
        {
            return LeftNeg ? std::strong_ordering::less : std::strong_ordering::greater;
        }
        return compareUnsignedWords(words(), Other.words());
    }

    std::optional<IntegerBits> IntegerBits::wrappingAdd(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        IntegerBits Result(BitWidth, 0U);
        if (BitWidth <= 64U)
        {
            Result.Storage.Inline[0] = (Storage.Inline[0] + Other.Storage.Inline[0]) & lastWordMask(BitWidth);
            return Result;
        }
        const auto Left = words();
        const auto Right = Other.words();
        const auto Dest = Result.mutableWords();
        std::uint64_t Carry = 0;
        for (std::size_t Index = 0; Index < Left.size(); ++Index)
        {
            const std::uint64_t First = Left[Index] + Right[Index];
            const std::uint64_t Carry1 = First < Left[Index] ? 1U : 0U;
            const std::uint64_t Total = First + Carry;
            const std::uint64_t Carry2 = Total < First ? 1U : 0U;
            Dest[Index] = Total;
            Carry = Carry1 | Carry2;
        }
        Dest.back() &= lastWordMask(BitWidth);
        return Result;
    }

    std::optional<IntegerBits> IntegerBits::wrappingSub(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        if (BitWidth <= 64U)
        {
            IntegerBits Result(BitWidth, 0U);
            Result.Storage.Inline[0] = (Storage.Inline[0] - Other.Storage.Inline[0]) & lastWordMask(BitWidth);
            return Result;
        }
        IntegerBits Result = *this;
        const auto Dest = Result.mutableWords();
        subtractInPlace(Dest, Other.words());
        Dest.back() &= lastWordMask(BitWidth);
        return Result;
    }

    std::optional<IntegerBits> IntegerBits::wrappingMul(const IntegerBits& Other) const
    {
        if (BitWidth != Other.BitWidth)
        {
            return std::nullopt;
        }
        IntegerBits Result(BitWidth, 0U);
        if (BitWidth <= 64U)
        {
            Result.Storage.Inline[0] = (Storage.Inline[0] * Other.Storage.Inline[0]) & lastWordMask(BitWidth);
            return Result;
        }
        const auto Dest = Result.mutableWords();
        multiplyInto(words(), Other.words(), Dest);
        Dest.back() &= lastWordMask(BitWidth);
        return Result;
    }

    std::optional<IntegerBits> IntegerBits::unsignedDivision(const IntegerBits& Other, DivisionResult Part) const
    {
        if (BitWidth != Other.BitWidth || Other.isZero())
        {
            return std::nullopt;
        }
        if (BitWidth <= 64U)
        {
            IntegerBits Result(BitWidth, 0U);
            Result.Storage.Inline[0] = Part == DivisionResult::Quotient ? (Storage.Inline[0] / Other.Storage.Inline[0]) : (Storage.Inline[0] % Other.Storage.Inline[0]);
            return Result;
        }
        IntegerBits Quotient(BitWidth, 0U);
        IntegerBits Remainder(BitWidth, 0U);
        divRemUnsignedWords(words(), Other.words(), Quotient.mutableWords(), Remainder.mutableWords());
        IntegerBits& Selected = Part == DivisionResult::Quotient ? Quotient : Remainder;
        Selected.mutableWords().back() &= lastWordMask(BitWidth);
        return std::move(Selected);
    }

    std::optional<IntegerBits> IntegerBits::wrappingDivUnsigned(const IntegerBits& Other) const
    {
        return unsignedDivision(Other, DivisionResult::Quotient);
    }

    std::optional<IntegerBits> IntegerBits::wrappingRemUnsigned(const IntegerBits& Other) const
    {
        return unsignedDivision(Other, DivisionResult::Remainder);
    }

    std::optional<IntegerBits> IntegerBits::wrappingDivSigned(const IntegerBits& Other) const
    {
        auto Result = checkedDivSigned(Other);
        if (!Result && Result.error() == SignedArithmeticError::Overflow)
        {
            return *this;
        }
        return Result ? std::optional(std::move(*Result)) : std::nullopt;
    }

    std::optional<IntegerBits> IntegerBits::wrappingRemSigned(const IntegerBits& Other) const
    {
        auto Result = checkedRemSigned(Other);
        return Result ? std::optional(std::move(*Result)) : std::nullopt;
    }

    IntegerBits IntegerBits::shiftLeftWrapping(std::uint64_t Amount) const
    {
        if (Amount == 0)
        {
            return *this;
        }
        if (Amount >= BitWidth)
        {
            return IntegerBits(BitWidth, 0U);
        }
        IntegerBits Result(BitWidth, 0U);
        if (BitWidth <= 64U)
        {
            Result.Storage.Inline[0] = (Storage.Inline[0] << Amount) & lastWordMask(BitWidth);
            return Result;
        }
        const auto Src = words();
        const auto Dest = Result.mutableWords();
        const std::size_t WordShift = static_cast<std::size_t>(Amount / 64U);
        const std::uint32_t BitShift = static_cast<std::uint32_t>(Amount % 64U);
        for (std::size_t Index = Src.size(); Index > WordShift; --Index)
        {
            const std::size_t DestIdx = Index - 1;
            const std::size_t SrcIdx = DestIdx - WordShift;
            std::uint64_t Value = Src[SrcIdx] << BitShift;
            if (BitShift != 0 && SrcIdx > 0)
            {
                Value |= Src[SrcIdx - 1] >> (64U - BitShift);
            }
            Dest[DestIdx] = Value;
        }
        Dest.back() &= lastWordMask(BitWidth);
        return Result;
    }

    IntegerBits IntegerBits::shiftRightLogical(std::uint64_t Amount) const
    {
        if (Amount == 0)
        {
            return *this;
        }
        if (Amount >= BitWidth)
        {
            return IntegerBits(BitWidth, 0U);
        }
        IntegerBits Result(BitWidth, 0U);
        if (BitWidth <= 64U)
        {
            Result.Storage.Inline[0] = Storage.Inline[0] >> Amount;
            return Result;
        }
        shiftRightInto(words(), Amount, Result.mutableWords());
        return Result;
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
            IntegerBits AllOnes(BitWidth, AllBits);
            AllOnes.mutableWords().back() &= lastWordMask(BitWidth);
            return AllOnes;
        }
        IntegerBits Result = shiftRightLogical(Amount);
        const auto Dest = Result.mutableWords();
        const std::uint32_t FirstFillBit = BitWidth - static_cast<std::uint32_t>(Amount);
        const std::size_t FirstFillWord = FirstFillBit / 64U;
        const std::uint32_t FirstFillOffset = FirstFillBit % 64U;
        Dest[FirstFillWord] |= AllBits << FirstFillOffset;
        for (std::size_t Index = FirstFillWord + 1; Index < Dest.size(); ++Index)
        {
            Dest[Index] = AllBits;
        }
        Dest.back() &= lastWordMask(BitWidth);
        return Result;
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedNegateSigned() const
    {
        INK_RETURN_UNEXPECTED_IF(isSignedMin(), SignedArithmeticError::Overflow);
        return negated();
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedAddSigned(const IntegerBits& Other) const
    {
        auto Sum = wrappingAdd(Other);
        INK_RETURN_UNEXPECTED_IF(!Sum, SignedArithmeticError::WidthMismatch);
        INK_RETURN_UNEXPECTED_IF(isNegative() == Other.isNegative() && Sum->isNegative() != isNegative(), SignedArithmeticError::Overflow);
        return std::move(*Sum);
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedSubSigned(const IntegerBits& Other) const
    {
        auto Diff = wrappingSub(Other);
        INK_RETURN_UNEXPECTED_IF(!Diff, SignedArithmeticError::WidthMismatch);
        INK_RETURN_UNEXPECTED_IF(isNegative() != Other.isNegative() && Diff->isNegative() != isNegative(), SignedArithmeticError::Overflow);
        return std::move(*Diff);
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedMulSigned(const IntegerBits& Other) const
    {
        INK_RETURN_UNEXPECTED_IF(BitWidth != Other.BitWidth, SignedArithmeticError::WidthMismatch);
        if (isZero() || Other.isZero())
        {
            return IntegerBits(BitWidth, 0U);
        }
        const bool LeftNeg = isNegative();
        const bool RightNeg = Other.isNegative();
        const bool NegResult = LeftNeg != RightNeg;
        if (BitWidth <= 64U)
        {
            const std::uint64_t Mask = lastWordMask(BitWidth);
            const std::uint64_t MagLeft = LeftNeg ? ((std::uint64_t{0} - Storage.Inline[0]) & Mask) : Storage.Inline[0];
            const std::uint64_t MagRight = RightNeg ? ((std::uint64_t{0} - Other.Storage.Inline[0]) & Mask) : Other.Storage.Inline[0];
            const UInt128Product Full = multiplyUInt64Full(MagLeft, MagRight);
            const std::uint64_t MaxMagnitude = NegResult ? (std::uint64_t{1} << (BitWidth - 1U)) : ((std::uint64_t{1} << (BitWidth - 1U)) - 1U);
            INK_RETURN_UNEXPECTED_IF(Full.High != 0U || Full.Low > MaxMagnitude, SignedArithmeticError::Overflow);
            IntegerBits Result(BitWidth, 0U);
            Result.Storage.Inline[0] = (NegResult ? (std::uint64_t{0} - Full.Low) : Full.Low) & Mask;
            return Result;
        }
        IntegerBits LeftStorage;
        IntegerBits RightStorage;
        ScratchBuffer<std::uint64_t, InlineWordCapacity * 2U> Product(words().size() * 2U);
        const auto FullWords = Product.view();
        multiplyInto(magnitudeWords(*this, LeftStorage), magnitudeWords(Other, RightStorage), FullWords);
        const std::uint32_t TopBitPlusOne = highestSetBitPlusOne(FullWords);
        const auto MaxMagnitudeBits = NegResult ? BitWidth : BitWidth - 1U;
        INK_RETURN_UNEXPECTED_IF(TopBitPlusOne > MaxMagnitudeBits, SignedArithmeticError::Overflow);
        IntegerBits Magnitude(BitWidth, 0U);
        const auto Dest = Magnitude.mutableWords();
        std::copy_n(FullWords.begin(), Dest.size(), Dest.begin());
        Dest.back() &= lastWordMask(BitWidth);
        // Only exact -2^(BitWidth - 1) is representable with magnitude bit (BitWidth - 1) set.
        INK_RETURN_UNEXPECTED_IF(NegResult && TopBitPlusOne == BitWidth && !Magnitude.isSignedMin(), SignedArithmeticError::Overflow);
        return NegResult ? Magnitude.negated() : std::move(Magnitude);
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::signedDivision(const IntegerBits& Other, DivisionResult Part) const
    {
        INK_RETURN_UNEXPECTED_IF(BitWidth != Other.BitWidth, SignedArithmeticError::WidthMismatch);
        INK_RETURN_UNEXPECTED_IF(Other.isZero(), SignedArithmeticError::DivisionByZero);
        if (BitWidth <= 64U)
        {
            const std::int64_t LeftValue = signExtend64(Storage.Inline[0], BitWidth);
            const std::int64_t RightValue = signExtend64(Other.Storage.Inline[0], BitWidth);
            const std::int64_t SignedMin = BitWidth == 64U ? std::numeric_limits<std::int64_t>::min() : -(std::int64_t{1} << (BitWidth - 1U));
            if (LeftValue == SignedMin && RightValue == -1)
            {
                INK_RETURN_UNEXPECTED_IF(Part == DivisionResult::Quotient, SignedArithmeticError::Overflow);
                return IntegerBits(BitWidth, 0U);
            }
            const std::int64_t Computed = Part == DivisionResult::Quotient ? (LeftValue / RightValue) : (LeftValue % RightValue);
            IntegerBits Result(BitWidth, 0U);
            Result.Storage.Inline[0] = static_cast<std::uint64_t>(Computed) & lastWordMask(BitWidth);
            return Result;
        }
        INK_RETURN_UNEXPECTED_IF(Part == DivisionResult::Quotient && isSignedMin() && Other.highBitsEqual(0, true), SignedArithmeticError::Overflow);
        const bool Negative = isNegative();
        const bool OtherNegative = Other.isNegative();
        IntegerBits LeftStorage;
        IntegerBits RightStorage;
        IntegerBits Quotient(BitWidth, 0U);
        IntegerBits Remainder(BitWidth, 0U);
        divRemUnsignedWords(magnitudeWords(*this, LeftStorage), magnitudeWords(Other, RightStorage), Quotient.mutableWords(), Remainder.mutableWords());
        const bool IsQuotient = Part == DivisionResult::Quotient;
        IntegerBits& Result = IsQuotient ? Quotient : Remainder;
        const bool Negate = IsQuotient ? Negative != OtherNegative : Negative;
        return Negate ? Result.negated() : std::move(Result);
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
        INK_RETURN_UNEXPECTED_IF(ShiftAmount.isNegative(), SignedArithmeticError::NegativeShift);
        if (isZero())
        {
            return *this;
        }
        const auto AmountOpt = ShiftAmount.tryGetUInt64();
        INK_RETURN_UNEXPECTED_IF(!AmountOpt || *AmountOpt >= BitWidth, SignedArithmeticError::Overflow);
        IntegerBits Shifted = shiftLeftWrapping(*AmountOpt);
        INK_RETURN_UNEXPECTED_IF(Shifted.shiftRightArithmetic(*AmountOpt) != *this, SignedArithmeticError::Overflow);
        return Shifted;
    }

    std::expected<IntegerBits, SignedArithmeticError> IntegerBits::checkedShiftRightSigned(const IntegerBits& ShiftAmount) const
    {
        INK_RETURN_UNEXPECTED_IF(ShiftAmount.isNegative(), SignedArithmeticError::NegativeShift);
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
        IntegerBits MagnitudeStorage;
        const auto MagWords = Negative ? magnitudeWords(*this, MagnitudeStorage) : words();
        if (MagWords.size() == 1U)
        {
            return Negative ? ("-" + std::to_string(MagWords[0])) : std::to_string(MagWords[0]);
        }
        // Each base-10^9 chunk holds at least 29 bits. Drop high zero words before allocating.
        constexpr std::uint64_t Base = 1'000'000'000U;
        constexpr auto ChunkCapacity = [](std::size_t Bits)
        {
            return (Bits + 28U) / 29U;
        };
        const auto SignificantBits = highestSetBitPlusOne(MagWords);
        const auto SignificantWords = MagWords.first(wordCount(SignificantBits));
        ScratchBuffer<std::uint32_t, InlineWordCapacity * 2U> LimbBuffer(SignificantWords.size() * 2U);
        ScratchBuffer<std::uint32_t, ChunkCapacity(InlineWordCapacity * 64U)> ChunkBuffer(ChunkCapacity(SignificantBits));
        auto Limbs = LimbBuffer.view();
        unpackWordsToLimbs(SignificantWords, Limbs);
        const auto Chunks = ChunkBuffer.view();
        std::size_t ChunkCount = 0;
        while (!Limbs.empty())
        {
            std::uint64_t Remainder = 0;
            for (std::size_t Index = Limbs.size(); Index > 0; --Index)
            {
                const std::uint64_t Value = (Remainder << 32U) | Limbs[Index - 1U];
                Limbs[Index - 1U] = static_cast<std::uint32_t>(Value / Base);
                Remainder = Value % Base;
            }
            Chunks[ChunkCount++] = static_cast<std::uint32_t>(Remainder);
            while (!Limbs.empty() && Limbs.back() == 0U)
            {
                Limbs = Limbs.first(Limbs.size() - 1U);
            }
        }
        return formatDecimalChunks(Negative, Chunks.first(ChunkCount));
    }

    bool IntegerBits::operator==(const IntegerBits& Other) const noexcept
    {
        return BitWidth == Other.BitWidth && std::ranges::equal(words(), Other.words());
    }

    std::size_t IntegerBits::hash() const noexcept
    {
        std::size_t Hash = std::hash<std::uint32_t>{}(BitWidth);
        for (const auto Word : words())
        {
            Hash = core::hashCombine(Hash, std::hash<std::uint64_t>{}(Word));
        }
        return Hash;
    }

    std::expected<IntegerBits, std::errc> IntegerBits::parseUnsigned(std::uint32_t Width, std::string_view Text, NumericBase Base)
    {
        INK_RETURN_UNEXPECTED_IF(!isValidWidth(Width), std::errc::invalid_argument);
        const auto Digits = numericDigits(Text, Base);
        INK_RETURN_UNEXPECTED_IF(Digits.empty(), std::errc::invalid_argument);

        IntegerBits Acc(Width, 0U);
        const std::uint64_t Radix = static_cast<std::uint64_t>(Base);
        const auto TopWordMask = lastWordMask(Width);
        const auto Words = Acc.mutableWords();

        for (const char Ch : Digits)
        {
            const int Digit = digitValue(Ch);
            INK_RETURN_UNEXPECTED_IF(Digit < 0 || static_cast<unsigned>(Digit) >= static_cast<unsigned>(Base), std::errc::invalid_argument);
            std::uint64_t Carry = static_cast<std::uint64_t>(Digit);
            for (auto& Word : Words)
            {
                // Multiply 64-bit word by Radix (<= 16) + Carry without 128-bit compiler intrinsics.
                const std::uint64_t Lo = (Word & 0xFFFF'FFFFULL) * Radix + Carry;
                const std::uint64_t Hi = (Word >> 32U) * Radix + (Lo >> 32U);
                Word = (Lo & 0xFFFF'FFFFULL) | (Hi << 32U);
                Carry = Hi >> 32U;
            }
            INK_RETURN_UNEXPECTED_IF(Carry != 0U || (Words.back() & ~TopWordMask) != 0U, std::errc::result_out_of_range);
        }
        return Acc;
    }
} // namespace ink::core
