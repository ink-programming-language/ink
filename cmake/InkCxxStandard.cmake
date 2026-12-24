include(CheckCXXSourceCompiles)

function(ink_check_cxx23_support)
    # Keep the probe's language mode local so bundled third-party targets retain their own requirements.
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    check_cxx_source_compiles([=[
#include <expected>
#include <string_view>
#include <type_traits>
#include <utility>

struct Context
{
        int Value = 0;

        auto& value(this auto&& Self) noexcept
        {
            return std::forward_like<decltype(Self)&>(Self.Value);
        }
};

static_assert(std::is_same_v<decltype(std::declval<Context&>().value()), int&>);
static_assert(std::is_same_v<decltype(std::declval<const Context&>().value()), const int&>);
static_assert(std::is_same_v<decltype(std::declval<Context&&>().value()), int&>);
static_assert(std::is_same_v<decltype(std::declval<const Context&&>().value()), const int&>);
static_assert(std::string_view("ink-cxx23").contains("cxx23"));

constexpr std::expected<int, int> probeExpected(bool Ok) noexcept
{
    if (Ok)
    {
        return 1;
    }
    return std::unexpected(0);
}

static_assert(probeExpected(true).value() == 1);
static_assert(!probeExpected(false).has_value());

int main()
{
    return 0;
}
]=] INK_HAS_CXX23_SUPPORT)
    if(NOT INK_HAS_CXX23_SUPPORT)
        message(FATAL_ERROR "Ink requires C++23 explicit object parameters, std::forward_like, std::expected, and std::string_view::contains; select a compiler and standard library that support them.")
    endif()
endfunction()
