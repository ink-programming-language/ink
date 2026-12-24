#ifndef INK_CORE_SUPPORT_CORE_DEFINE_H
#define INK_CORE_SUPPORT_CORE_DEFINE_H

#include "ink/core/config.h"

#include <spdlog/fmt/fmt.h>

#include <atomic>
#include <string_view>

#if INK_PLATFORM_WINDOWS
#if INK_COMPILER_MSVC_ABI
#include <intrin.h>
#define INK_DETAIL_DEBUG_BREAK() __debugbreak()
#elif INK_COMPILER_CLANG
#define INK_DETAIL_DEBUG_BREAK() __builtin_debugtrap()
#else
#define INK_DETAIL_DEBUG_BREAK() ::ink::core::detail::debugBreak()
#endif
#elif INK_PLATFORM_LINUX || INK_PLATFORM_ANDROID || INK_PLATFORM_MACOS || INK_PLATFORM_IOS
#if INK_COMPILER_CLANG
#define INK_DETAIL_DEBUG_BREAK() __builtin_debugtrap()
#else
#include <csignal>
#define INK_DETAIL_DEBUG_BREAK() static_cast<void>(::std::raise(SIGTRAP))
#endif
#else
#define INK_DETAIL_DEBUG_BREAK() static_cast<void>(0)
#endif

namespace ink::core::detail
{
    bool isDebuggerAttached() noexcept;
    void debugBreak() noexcept;
    void logPanic(std::string_view Message, const char* File, int Line) noexcept;
    void logCheckFailure(const char* Expression, std::string_view Message, const char* File, int Line) noexcept;
    void logEnsureFailure(const char* Expression, std::string_view Message, const char* File, int Line) noexcept;
    [[noreturn]] void abortProcess() noexcept;
} // namespace ink::core::detail

// Keep the trap at the macro expansion so the debugger stops at the failing call site.
#define INK_DETAIL_DEBUG_BREAK_IF_ATTACHED() (::ink::core::detail::isDebuggerAttached() ? INK_DETAIL_DEBUG_BREAK() : static_cast<void>(0))

// Writes and flushes a fatal message before aborting, independently of installed loggers.
#define INK_PANIC(Message) (::ink::core::detail::logPanic((Message), __FILE__, __LINE__), INK_DETAIL_DEBUG_BREAK_IF_ATTACHED(), ::ink::core::detail::abortProcess())

// Evaluates the condition once; the engine and diagnostic arguments are evaluated only when true, in every build mode.
#define INK_REPORT_IF(Expression, Engine, Kind, ...)     \
    do                                                   \
    {                                                    \
        if (static_cast<bool>(Expression))               \
        {                                                \
            (Engine).template report<Kind>(__VA_ARGS__); \
        }                                                \
    } while (false)

#define INK_REPORT_ICE_IF(Expression, Engine, Kind, ...)    \
    do                                                      \
    {                                                       \
        if (static_cast<bool>(Expression))                  \
        {                                                   \
            (Engine).template reportICE<Kind>(__VA_ARGS__); \
        }                                                   \
    } while (false)

// One switch controls check and ensure reporting and debugger breaks, independently of NDEBUG.
#define INK_ENABLE_ASSERTIONS (INK_BUILD_DEBUG || INK_BUILD_DEVELOPMENT)

#define INK_DETAIL_CHECK(Expression, ...)                                                       \
    do                                                                                          \
    {                                                                                           \
        if (!static_cast<bool>(Expression))                                                     \
        {                                                                                       \
            ::ink::core::detail::logCheckFailure(#Expression, __VA_ARGS__, __FILE__, __LINE__); \
            INK_DETAIL_DEBUG_BREAK_IF_ATTACHED();                                               \
            ::ink::core::detail::abortProcess();                                                \
        }                                                                                       \
    } while (false)

// Disabled checks discard the condition and message arguments.
// Formatted variants accept a format string followed by optional arguments: INK_CHECK_MSGF(Ready, "id={}", Id).
#if INK_ENABLE_ASSERTIONS
#define INK_CHECK(Expression) INK_DETAIL_CHECK(Expression, ::std::string_view{})
#define INK_CHECK_MSGF(Expression, ...) INK_DETAIL_CHECK(Expression, ::fmt::format(__VA_ARGS__))
#else
#define INK_CHECK(Expression) static_cast<void>(0)
#define INK_CHECK_MSGF(Expression, ...) static_cast<void>(0)
#endif

#if INK_ENABLE_ASSERTIONS
// Each macro expansion owns its flag; concurrent failures at that call site report only once.
#define INK_DETAIL_ENSURE_ONCE()                                     \
    ([]()                                                            \
     {                                                               \
         static ::std::atomic_flag Reported = ATOMIC_FLAG_INIT;      \
         return !Reported.test_and_set(::std::memory_order_relaxed); \
     }())

#define INK_DETAIL_ENSURE(Expression, Always, ...) (static_cast<bool>(Expression) || (((Always) || INK_DETAIL_ENSURE_ONCE()) && (::ink::core::detail::logEnsureFailure(#Expression, __VA_ARGS__, __FILE__, __LINE__), INK_DETAIL_DEBUG_BREAK_IF_ATTACHED(), false)))

// All ensures return bool and evaluate their condition exactly once, including after a prior failure.
// Message arguments are evaluated only when a failure is actually reported. Normal ensures report
// and break once per call site (per template specialization); Always variants report and break every failure.
#define INK_ENSURE(Expression) INK_DETAIL_ENSURE(Expression, false, ::std::string_view{})
#define INK_ENSURE_MSGF(Expression, ...) INK_DETAIL_ENSURE(Expression, false, ::fmt::format(__VA_ARGS__))
#define INK_ENSURE_ALWAYS(Expression) INK_DETAIL_ENSURE(Expression, true, ::std::string_view{})
#define INK_ENSURE_ALWAYS_MSGF(Expression, ...) INK_DETAIL_ENSURE(Expression, true, ::fmt::format(__VA_ARGS__))
#else
#define INK_ENSURE(Expression) static_cast<bool>(Expression)
#define INK_ENSURE_MSGF(Expression, ...) static_cast<bool>(Expression)
#define INK_ENSURE_ALWAYS(Expression) static_cast<bool>(Expression)
#define INK_ENSURE_ALWAYS_MSGF(Expression, ...) static_cast<bool>(Expression)
#endif

// Keep compiler-specific force-inlining behind a shared macro.
#if INK_COMPILER_MSVC_ABI
#define INK_FORCE_INLINE __forceinline
#elif INK_COMPILER_CLANG || INK_COMPILER_GCC
#define INK_FORCE_INLINE inline __attribute__((always_inline))
#else
#define INK_FORCE_INLINE inline
#endif

#endif
