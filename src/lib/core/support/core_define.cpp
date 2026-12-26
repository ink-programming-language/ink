#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"

#include <spdlog/details/os.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/base_sink.h>

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>

#if INK_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <io.h>
#elif INK_PLATFORM_MACOS || INK_PLATFORM_IOS
#include <iterator>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>
#endif

namespace ink::core::detail
{
    namespace
    {
        // Resolves stderr dynamically on each write so Windows handle redirection (e.g. test stderr capture
        // or _dup2) never invalidates a cached HANDLE while still serializing all threads on one mutex.
        class DynamicStderrSink final : public spdlog::sinks::base_sink<std::mutex>
        {
            protected:
                void sink_it_(const spdlog::details::log_msg& Message) override
                {
                    spdlog::memory_buf_t Formatted;
                    formatter_->format(Message, Formatted);
#if INK_PLATFORM_WINDOWS
                    const HANDLE Handle = reinterpret_cast<HANDLE>(::_get_osfhandle(::_fileno(stderr)));
                    if (Handle != INVALID_HANDLE_VALUE)
                    {
                        DWORD Written = 0;
                        (void)::WriteFile(Handle, Formatted.data(), static_cast<DWORD>(Formatted.size()), &Written, nullptr);
                    }
#else
                    spdlog::details::os::fwrite_bytes(Formatted.data(), Formatted.size(), stderr);
#endif
                    std::fflush(stderr);
                }

                void flush_() override
                {
                    std::fflush(stderr);
                }
        };

        spdlog::logger& emergencyLogger() noexcept
        {
            // Immortal process-wide sink/logger ensures all emergency paths serialize on one mutex
            // without per-call heap allocations or static-destruction order hazards.
            static spdlog::logger* const Logger = []()
            {
                auto Sink = std::make_shared<DynamicStderrSink>();
                auto* Instance = new spdlog::logger("ink-emergency", std::move(Sink));
                Instance->set_pattern("%v");
                return Instance;
            }();
            return *Logger;
        }
    } // namespace

    bool isDebuggerAttached() noexcept
    {
#if INK_PLATFORM_WINDOWS
        return ::IsDebuggerPresent() != 0;
#elif INK_PLATFORM_LINUX || INK_PLATFORM_ANDROID
        const std::unique_ptr<std::FILE, decltype(&std::fclose)> Status(std::fopen("/proc/self/status", "r"), &std::fclose);
        INK_RETURN_IF(!Status, false);
        constexpr std::string_view TracerPrefix = "TracerPid:";
        char Line[256];
        while (std::fgets(Line, sizeof(Line), Status.get()))
        {
            INK_RETURN_IF(std::string_view(Line).starts_with(TracerPrefix), std::strtol(Line + TracerPrefix.size(), nullptr, 10) > 0);
        }
        return false;
#elif INK_PLATFORM_MACOS || INK_PLATFORM_IOS
        kinfo_proc Info{};
        std::size_t Size = sizeof(Info);
        int Query[] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, ::getpid()};
        return ::sysctl(Query, std::size(Query), &Info, &Size, nullptr, 0) == 0 && (Info.kp_proc.p_flag & P_TRACED) != 0;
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
        spdlog::logger& Logger = emergencyLogger();
        Logger.critical("{}\npanic at {}:{}", Message, File, Line);
        Logger.flush();
    }

    void logCheckFailure(const char* Expression, std::string_view Message, const char* File, int Line) noexcept
    {
        spdlog::logger& Logger = emergencyLogger();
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
        spdlog::logger& Logger = emergencyLogger();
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
