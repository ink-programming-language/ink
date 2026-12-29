#ifndef INK_CORE_SUPPORT_FLOAT_TEXT_H
#define INK_CORE_SUPPORT_FLOAT_TEXT_H

#include <charconv>
#include <cmath>
#include <concepts>
#include <string>

namespace ink::core
{
    // docs/std/formatting.md selects the shortest significand before choosing notation.
    template <typename Float>
    requires(std::same_as<Float, float> || std::same_as<Float, double>)
    std::string formatFloat(Float Value)
    {
        if (std::isnan(Value))
        {
            return "NaN";
        }
        const bool Negative = std::signbit(Value);
        if (std::isinf(Value))
        {
            return Negative ? "-inf" : "inf";
        }
        if (Value == 0)
        {
            return Negative ? "-0.0" : "0.0";
        }

        const Float Magnitude = std::fabs(Value);
        // At most 17 significant digits, a decimal point and a signed three-digit exponent.
        char Buffer[32];
        const auto Result = std::to_chars(Buffer, Buffer + sizeof(Buffer), Magnitude, std::chars_format::scientific);
        const char* Cursor = Buffer;
        std::string Text = Negative ? "-" : "";
        const std::size_t Start = Text.size();
        while (Cursor != Result.ptr && *Cursor != 'e')
        {
            if (*Cursor != '.')
            {
                Text.push_back(*Cursor);
            }
            ++Cursor;
        }
        const bool NegativeExponent = Cursor[1] == '-';
        int Exponent = 0;
        for (Cursor += 2; Cursor != Result.ptr; ++Cursor)
        {
            Exponent = Exponent * 10 + (*Cursor - '0');
        }
        if (NegativeExponent)
        {
            Exponent = -Exponent;
        }
        if (Magnitude < 1e-4 || Magnitude >= 1e16)
        {
            if (Text.size() > Start + 1)
            {
                Text.insert(Start + 1, 1, '.');
            }
            Text.push_back('e');
            return Text + std::to_string(Exponent);
        }
        if (Exponent < 0)
        {
            Text.insert(Start, static_cast<std::size_t>(-Exponent - 1), '0');
            Text.insert(Start, "0.");
        }
        else
        {
            const auto Point = Start + static_cast<std::size_t>(Exponent) + 1;
            if (Point < Text.size())
            {
                Text.insert(Point, 1, '.');
            }
            else
            {
                Text.resize(Point, '0');
                Text.append(".0");
            }
        }
        return Text;
    }
} // namespace ink::core

#endif
