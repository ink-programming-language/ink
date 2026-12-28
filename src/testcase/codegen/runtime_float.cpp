#include "runtime_values.h"

#include "ink/core/support/float_text.h"

#include <cstdint>
#include <cstring>

namespace
{
    void storeFormattedFloat(InkString* Out, const std::string& Text)
    {
        auto* Bytes = static_cast<std::uint8_t*>(__ink_heap_alloc(Text.size() + 1U, 1U));
        if (!Bytes)
        {
            __ink_trap(InkTrapOutOfMemory);
        }
        std::memcpy(Bytes, Text.c_str(), Text.size() + 1U);
        Out->Ptr = Bytes;
        Out->TaggedLen = Text.size();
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
