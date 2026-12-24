#ifndef INK_CORE_SOURCE_ID_H
#define INK_CORE_SOURCE_ID_H

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace ink::core
{
    class SourceId final
    {
        public:
            constexpr SourceId() noexcept = default;

            explicit constexpr SourceId(std::uint64_t Value) noexcept
                : Value(Value)
            {
            }

            constexpr bool valid() const noexcept
            {
                return Value != 0;
            }

            constexpr std::uint64_t value() const noexcept
            {
                return Value;
            }

            constexpr auto operator<=>(const SourceId&) const noexcept = default;

        private:
            std::uint64_t Value = 0;
    };
} // namespace ink::core

namespace std
{
    template <>
    struct hash<ink::core::SourceId>
    {
            std::size_t operator()(ink::core::SourceId Value) const noexcept
            {
                return std::hash<std::uint64_t>{}(Value.value());
            }
    };
} // namespace std

#endif
