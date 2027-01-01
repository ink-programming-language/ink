#include "runtime_values.h"

#include "ink/core/support/float_text.h"

#include <cstdint>
#include <cstring>

namespace
{
    void storeFormattedFloat(InkString* Out, const std::string& Text)
    {
        __ink_string_from_utf8(Out, reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size());
    }
} // namespace

void __ink_f32_to_string(InkString* Out, float Value)
{
    storeFormattedFloat(Out, ink::core::formatFloat(Value));
}

void __ink_f64_to_string(InkString* Out, double Value)
{
    storeFormattedFloat(Out, ink::core::formatFloat(Value));
}
