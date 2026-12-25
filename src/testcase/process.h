#ifndef INK_TESTCASE_PROCESS_H
#define INK_TESTCASE_PROCESS_H

#include "ink/core/support/native_path.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <string_view>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace ink::test
{
    inline std::string pathString(const std::filesystem::path& Path)
    {
        return core::pathToUtf8(Path).value_or(std::string{});
    }

    inline unsigned long currentTestProcessId() noexcept
    {
#if defined(_WIN32)
        return static_cast<unsigned long>(GetCurrentProcessId());
#else
        return static_cast<unsigned long>(getpid());
#endif
    }

    class TemporaryDirectory final
    {
        public:
            TemporaryDirectory()
            {
                std::error_code Ec;
                const auto Root = std::filesystem::temp_directory_path(Ec);
                if (Ec)
                {
                    return;
                }
                static std::atomic<unsigned> Next{};
                for (unsigned I = 0; I < 64; ++I)
                {
                    const auto Candidate = Root / ("ink-test-" + std::to_string(currentTestProcessId()) + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(++Next));
                    if (std::filesystem::create_directory(Candidate, Ec))
                    {
                        Directory = Candidate;
                        return;
                    }
                }
            }
            TemporaryDirectory(const TemporaryDirectory&) = delete;
            TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
            ~TemporaryDirectory()
            {
                if (!Directory.empty())
                {
                    std::error_code Ec;
                    std::filesystem::remove_all(Directory, Ec);
                }
            }
            const std::filesystem::path& path() const noexcept
            {
                return Directory;
            }

        private:
            std::filesystem::path Directory;
    };

    struct ProcessResult
    {
            bool Launched = false;
            int ExitCode = -1;
            bool TimedOut = false;
            bool Exited = false;
            std::string Stdout;
            std::string Stderr;
    };

#if defined(_WIN32)
    inline std::wstring quoteArgument(std::wstring_view Arg)
    {
        std::wstring Out(1, L'"');
        std::size_t Slashes = 0;
        for (wchar_t Ch : Arg)
        {
            if (Ch == L'\\')
            {
                ++Slashes;
                continue;
            }
            Out.append(Ch == L'"' ? 2 * Slashes + 1 : Slashes, L'\\');
            Out.push_back(Ch);
            Slashes = 0;
        }
        Out.append(2 * Slashes, L'\\');
        Out.push_back(L'"');
        return Out;
    }
#endif

    inline ProcessResult runRedirectedProcess(const std::filesystem::path& Exe, const std::vector<std::string>& Args, unsigned TimeoutMs, const std::filesystem::path& Stdout, const std::filesystem::path& Stderr)
    {
#if defined(_WIN32)
        auto Cmd = quoteArgument(Exe.native());
        for (const auto& Arg : Args)
        {
            const auto Wide = core::wideFromUtf8(Arg);
            if (!Wide)
            {
                return {};
            }
            Cmd += L" " + quoteArgument(*Wide);
        }
        SECURITY_ATTRIBUTES Security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
        STARTUPINFOW Startup{};
        Startup.cb = sizeof(Startup);
        Startup.dwFlags = STARTF_USESTDHANDLES;
        Startup.hStdInput = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &Security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        Startup.hStdOutput = CreateFileW(Stdout.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &Security, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        Startup.hStdError = CreateFileW(Stderr.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &Security, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        PROCESS_INFORMATION Info{};
        const bool Launched = Startup.hStdInput != INVALID_HANDLE_VALUE && Startup.hStdOutput != INVALID_HANDLE_VALUE && Startup.hStdError != INVALID_HANDLE_VALUE && CreateProcessW(Exe.c_str(), Cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &Startup, &Info);
        for (HANDLE Handle : {Startup.hStdInput, Startup.hStdOutput, Startup.hStdError})
        {
            if (Handle != INVALID_HANDLE_VALUE)
            {
                CloseHandle(Handle);
            }
        }
        if (!Launched)
        {
            return {};
        }
        CloseHandle(Info.hThread);
        const auto Wait = WaitForSingleObject(Info.hProcess, TimeoutMs);
        ProcessResult Result{true, -1, Wait == WAIT_TIMEOUT};
        DWORD Code = 0;
        if (Wait != WAIT_OBJECT_0)
        {
            TerminateProcess(Info.hProcess, 1);
            WaitForSingleObject(Info.hProcess, INFINITE);
        }
        else if (GetExitCodeProcess(Info.hProcess, &Code))
        {
            Result.Exited = true;
            Result.ExitCode = static_cast<int>(Code);
        }
        CloseHandle(Info.hProcess);
        return Result;
#else
        std::vector<char*> Argv{const_cast<char*>(Exe.c_str())};
        for (const auto& Arg : Args)
        {
            Argv.push_back(const_cast<char*>(Arg.c_str()));
        }
        Argv.push_back(nullptr);
        pid_t Child{};
        posix_spawn_file_actions_t Actions;
        if (posix_spawn_file_actions_init(&Actions) != 0)
        {
            return {};
        }
        constexpr auto Flags = O_WRONLY | O_CREAT | O_EXCL;
        const bool Launched = posix_spawn_file_actions_addopen(&Actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0) == 0 && posix_spawn_file_actions_addopen(&Actions, STDOUT_FILENO, Stdout.c_str(), Flags, 0600) == 0 && posix_spawn_file_actions_addopen(&Actions, STDERR_FILENO, Stderr.c_str(), Flags, 0600) == 0 && posix_spawn(&Child, Exe.c_str(), &Actions, nullptr, Argv.data(), environ) == 0;
        posix_spawn_file_actions_destroy(&Actions);
        if (!Launched)
        {
            return {};
        }
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(TimeoutMs);
        int Status = 0;
        for (;;)
        {
            const auto Wait = waitpid(Child, &Status, WNOHANG);
            if (Wait == Child)
            {
                return {true, WIFEXITED(Status) ? WEXITSTATUS(Status) : -1, false, WIFEXITED(Status) != 0};
            }
            if (Wait < 0 && errno != EINTR)
            {
                kill(Child, SIGKILL);
                while (waitpid(Child, &Status, 0) < 0 && errno == EINTR)
                {
                }
                return {true, -1};
            }
            if (std::chrono::steady_clock::now() >= Deadline)
            {
                kill(Child, SIGKILL);
                while (waitpid(Child, &Status, 0) < 0 && errno == EINTR)
                {
                }
                return {true, -1, true};
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
#endif
    }

    inline ProcessResult runProcess(const std::filesystem::path& Exe, const std::vector<std::string>& Args, unsigned TimeoutMs = 30000U)
    {
        // Regular files cannot block a child that writes more than the capacity of a pipe.
        TemporaryDirectory Temp;
        if (Temp.path().empty())
        {
            return {};
        }
        const auto Stdout = Temp.path() / "stdout";
        const auto Stderr = Temp.path() / "stderr";
        auto Result = runRedirectedProcess(Exe, Args, TimeoutMs, Stdout, Stderr);
        if (Result.Launched)
        {
            std::ifstream Out(Stdout, std::ios::binary);
            std::ifstream Err(Stderr, std::ios::binary);
            Result.Stdout.assign(std::istreambuf_iterator<char>(Out), std::istreambuf_iterator<char>());
            Result.Stderr.assign(std::istreambuf_iterator<char>(Err), std::istreambuf_iterator<char>());
        }
        return Result;
    }
} // namespace ink::test
#endif
