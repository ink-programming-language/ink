#include "ink/core/support/core_define.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <cstdlib>
#include <memory>

#if INK_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#elif INK_PLATFORM_LINUX || INK_PLATFORM_ANDROID
#include <cstdio>
#include <cstring>
#elif INK_PLATFORM_MACOS || INK_PLATFORM_IOS
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace ink::core::detail
{
    namespace
    {
        spdlog::logger makeEmergencyLogger(const char* Name)
        {
            const auto Sink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
            spdlog::logger Logger(Name, Sink);
            Logger.set_pattern("%v");
            return Logger;
        }
    } // namespace

    bool isDebuggerAttached() noexcept
    {
#if INK_PLATFORM_WINDOWS
        return ::IsDebuggerPresent() != 0;
#elif INK_PLATFORM_LINUX || INK_PLATFORM_ANDROID
        const std::unique_ptr<std::FILE, decltype(&std::fclose)> Status(std::fopen("/proc/self/status", "r"), &std::fclose);
        if (!Status)
        {
            return false;
        }
        char Line[256];
        while (std::fgets(Line, sizeof(Line), Status.get()))
        {
            if (std::strncmp(Line, "TracerPid:", 10) == 0)
            {
                return std::strtol(Line + 10, nullptr, 10) > 0;
            }
        }
        return false;
#elif INK_PLATFORM_MACOS || INK_PLATFORM_IOS
        kinfo_proc Info{};
        std::size_t Size = sizeof(Info);
        int Query[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, ::getpid()};
        return ::sysctl(Query, 4, &Info, &Size, nullptr, 0) == 0 && (Info.kp_proc.p_flag & P_TRACED) != 0;
#else
        return false;
#endif
    }

    void debugBreak() noexcept
    {
#if INK_PLATFORM_WINDOWS
        ::DebugBreak();
#endif
    }

    void logPanic(std::string_view Message, const char* File, int Line) noexcept
    {
        spdlog::logger Logger = makeEmergencyLogger("ink-panic");
        Logger.critical("{}\npanic at {}:{}", Message, File, Line);
        Logger.flush();
    }

    void logCheckFailure(const char* Expression, std::string_view Message, const char* File, int Line) noexcept
    {
        spdlog::logger Logger = makeEmergencyLogger("ink-panic");
        if (Message.empty())
        {
            Logger.critical("check failed: {}\npanic at {}:{}", Expression, File, Line);
        }
        else
        {
            Logger.critical("check failed: {}\n{}\npanic at {}:{}", Expression, Message, File, Line);
        }
        Logger.flush();
    }

    void logEnsureFailure(const char* Expression, std::string_view Message, const char* File, int Line) noexcept
    {
        spdlog::logger Logger = makeEmergencyLogger("ink-ensure");
        if (Message.empty())
        {
            Logger.error("ensure failed: {}\nensure at {}:{}", Expression, File, Line);
        }
        else
        {
            Logger.error("ensure failed: {}\n{}\nensure at {}:{}", Expression, Message, File, Line);
        }
        Logger.flush();
    }

    [[noreturn]] void abortProcess() noexcept
    {
#if INK_COMPILER_MSVC_ABI
        // The message is already flushed; terminate without CRT dialogs or duplicate output.
        ::_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
        std::abort();
    }
} // namespace ink::core::detail
