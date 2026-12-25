#ifndef INK_CORE_NUMERIC_INTEGER_BITS_H
#define INK_CORE_NUMERIC_INTEGER_BITS_H

#include "ink/core/numeric/numeric_literal.h"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string>

namespace ink::core
{
    enum class SignedArithmeticError : std::uint8_t
    {
        WidthMismatch,
        Overflow,
        DivisionByZero,
        NegativeShift,
    };

    // A fixed-width bit pattern, independent of target byte order and language signedness.
    // Words are ordered by increasing bit significance; unused high bits are always zero.
    // Widths up to 256 bits (including ComptimeIntBitWidth) are stored inline without heap allocation.
    class IntegerBits final
    {
        public:
            // Bound compiler-side storage while allowing every bit width within the limit.
            static constexpr std::uint32_t MaxBitWidth = 1U << 23;
            // Exact width used for Ink untyped comptime_int intermediate arithmetic.
            static constexpr std::uint32_t ComptimeIntBitWidth = 256U;
            static constexpr std::size_t InlineWordCapacity = 4U;

            // Default-constructs a canonical 64-bit zero value.
            IntegerBits() noexcept;
            IntegerBits(const IntegerBits& Other);
            IntegerBits& operator=(const IntegerBits& Other);
            // Moving inline widths preserves the source value; moving heap widths resets the source to 64-bit zero.
            IntegerBits(IntegerBits&& Other) noexcept;
            IntegerBits& operator=(IntegerBits&& Other) noexcept;
            ~IntegerBits() noexcept;

            static bool isValidWidth(std::uint32_t Width) noexcept;
            // Missing words are zero; additional zero words are accepted. Nonzero excess bits fail.
            [[nodiscard]] static std::optional<IntegerBits> fromWords(std::uint32_t Width, std::span<const std::uint64_t> Words);
            [[nodiscard]] static std::optional<IntegerBits> fromUnsigned(std::uint32_t Width, std::uint64_t Value);
            [[nodiscard]] static std::optional<IntegerBits> fromSigned(std::uint32_t Width, std::int64_t Value);

            std::uint32_t bitWidth() const noexcept;
            std::span<const std::uint64_t> words() const noexcept;
            bool isZero() const noexcept;
            // Interprets the highest effective bit as a two's-complement sign bit.
            bool isNegative() const noexcept;
            // Tests the full unsigned bit pattern or the signed two's-complement value, respectively.
            bool fitsUnsigned(std::uint32_t Width) const noexcept;
            bool fitsSigned(std::uint32_t Width) const noexcept;
            [[nodiscard]] std::optional<std::uint64_t> tryGetUInt64() const noexcept;
            [[nodiscard]] std::optional<std::int64_t> tryGetInt64() const noexcept;

            // Equal widths are allowed; an invalid width or wrong direction returns nullopt.
            [[nodiscard]] std::optional<IntegerBits> zeroExtend(std::uint32_t Width) const;
            [[nodiscard]] std::optional<IntegerBits> signExtend(std::uint32_t Width) const;
            [[nodiscard]] std::optional<IntegerBits> truncate(std::uint32_t Width) const;
            // Computes two's-complement negation modulo 2^bitWidth(), preserving the width.
            IntegerBits negated() const;

            // Bitwise operations preserve bitWidth() and require matching widths for binary forms.
            IntegerBits bitwiseNot() const;
            [[nodiscard]] std::optional<IntegerBits> bitwiseAnd(const IntegerBits& Other) const;
            [[nodiscard]] std::optional<IntegerBits> bitwiseOr(const IntegerBits& Other) const;
            [[nodiscard]] std::optional<IntegerBits> bitwiseXor(const IntegerBits& Other) const;

            // Comparisons require matching widths and return nullopt on width mismatch.
            [[nodiscard]] std::optional<std::strong_ordering> compareUnsigned(const IntegerBits& Other) const noexcept;
            [[nodiscard]] std::optional<std::strong_ordering> compareSigned(const IntegerBits& Other) const noexcept;

            // Fixed-width wrapping arithmetic and shifts (shifts >= bitWidth() clear/sign-fill all bits).
            [[nodiscard]] std::optional<IntegerBits> wrappingAdd(const IntegerBits& Other) const;
            [[nodiscard]] std::optional<IntegerBits> wrappingSub(const IntegerBits& Other) const;
            [[nodiscard]] std::optional<IntegerBits> wrappingMul(const IntegerBits& Other) const;
            [[nodiscard]] std::optional<IntegerBits> wrappingDivUnsigned(const IntegerBits& Other) const;
            [[nodiscard]] std::optional<IntegerBits> wrappingRemUnsigned(const IntegerBits& Other) const;
            [[nodiscard]] std::optional<IntegerBits> wrappingDivSigned(const IntegerBits& Other) const;
            [[nodiscard]] std::optional<IntegerBits> wrappingRemSigned(const IntegerBits& Other) const;
            IntegerBits shiftLeftWrapping(std::uint64_t Amount) const;
            IntegerBits shiftRightLogical(std::uint64_t Amount) const;
            IntegerBits shiftRightArithmetic(std::uint64_t Amount) const;

            // Exact two's-complement signed arithmetic for comptime_int and checked folding.
            // Binary arithmetic methods require matching bit widths. Shift methods accept any valid
            // ShiftAmount width and interpret ShiftAmount as a signed integer (rejecting negative shifts).
            [[nodiscard]] std::expected<IntegerBits, SignedArithmeticError> checkedNegateSigned() const;
            [[nodiscard]] std::expected<IntegerBits, SignedArithmeticError> checkedAddSigned(const IntegerBits& Other) const;
            [[nodiscard]] std::expected<IntegerBits, SignedArithmeticError> checkedSubSigned(const IntegerBits& Other) const;
            [[nodiscard]] std::expected<IntegerBits, SignedArithmeticError> checkedMulSigned(const IntegerBits& Other) const;
            [[nodiscard]] std::expected<IntegerBits, SignedArithmeticError> checkedDivSigned(const IntegerBits& Other) const;
            [[nodiscard]] std::expected<IntegerBits, SignedArithmeticError> checkedRemSigned(const IntegerBits& Other) const;
            [[nodiscard]] std::expected<IntegerBits, SignedArithmeticError> checkedShiftLeftSigned(const IntegerBits& ShiftAmount) const;
            [[nodiscard]] std::expected<IntegerBits, SignedArithmeticError> checkedShiftRightSigned(const IntegerBits& ShiftAmount) const;

            std::string toDecimalString(bool Signed) const;

            bool operator==(const IntegerBits& Other) const noexcept;
            std::size_t hash() const noexcept;

        private:
            enum class DivisionResult : std::uint8_t
            {
                Quotient,
                Remainder,
            };

            enum class BitwiseOp : std::uint8_t
            {
                And,
                Or,
                Xor,
            };

            union StorageUnion
            {
                    std::array<std::uint64_t, InlineWordCapacity> Inline{};
                    std::uint64_t* Heap;
            };

            explicit IntegerBits(std::uint32_t Width, std::uint64_t FillWord);
            std::span<std::uint64_t> mutableWords() noexcept;
            bool highBitsEqual(std::uint32_t FirstBit, bool Set) const noexcept;
            bool isSignedMin() const noexcept;
            std::optional<IntegerBits> applyBitwiseBinary(const IntegerBits& Other, BitwiseOp Op) const;
            std::optional<IntegerBits> unsignedDivision(const IntegerBits& Other, DivisionResult Part) const;
            std::expected<IntegerBits, SignedArithmeticError> signedDivision(const IntegerBits& Other, DivisionResult Part) const;

            std::uint32_t BitWidth = 64U;
            StorageUnion Storage{};
    };

    static_assert(sizeof(IntegerBits) <= 48U);
    // Parse a non-negative literal in the signed compile-time integer domain.
    [[nodiscard]] std::expected<IntegerBits, std::errc> parseComptimeInteger(std::string_view Text, NumericBase Base);
} // namespace ink::core

template <>
struct std::hash<ink::core::IntegerBits>
{
        std::size_t operator()(const ink::core::IntegerBits& Value) const noexcept
        {
            return Value.hash();
        }
};

#endif
