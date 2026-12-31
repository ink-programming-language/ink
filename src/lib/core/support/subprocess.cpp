#include "ink/core/support/subprocess.h"

#include "ink/core/support/ascii.h"
#include "ink/core/support/native_path.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <string>
#include <thread>
#include <vector>

#if INK_PLATFORM_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace ink::core
{
    namespace
    {
#if INK_PLATFORM_WINDOWS
        std::wstring quoteWindowsArg(std::wstring_view Arg)
        {
            const bool NeedsQuotes = Arg.empty() || Arg.find_first_of(L" \t\n\v\"") != std::wstring_view::npos;
            if (!NeedsQuotes)
            {
                return std::wstring(Arg);
            }
            std::wstring Out;
            Out.push_back(L'"');
            std::size_t Backslashes = 0U;
            for (const wchar_t Ch : Arg)
            {
                if (Ch == L'\\')
                {
                    ++Backslashes;
                }
                else if (Ch == L'"')
                {
                    Out.append(Backslashes * 2U + 1U, L'\\');
                    Out.push_back(L'"');
                    Backslashes = 0U;
                }
                else
                {
                    Out.append(Backslashes, L'\\');
                    Backslashes = 0U;
                    Out.push_back(Ch);
                }
            }
            Out.append(Backslashes * 2U, L'\\');
            Out.push_back(L'"');
            return Out;
        }

        struct CaseInsensitiveWideLess
        {
                bool operator()(const std::wstring& Left, const std::wstring& Right) const noexcept
                {
                    return CompareStringOrdinal(Left.c_str(), static_cast<int>(Left.size()), Right.c_str(), static_cast<int>(Right.size()), TRUE) == CSTR_LESS_THAN;
                }
        };

        std::optional<std::vector<wchar_t>> buildWindowsEnvironmentBlock(const std::vector<std::pair<std::string, std::optional<std::string>>>& Overrides)
        {
            std::map<std::wstring, std::wstring, CaseInsensitiveWideLess> Env;
            if (LPWCH RawEnv = GetEnvironmentStringsW())
            {
                for (const wchar_t* Cur = RawEnv; *Cur != L'\0'; Cur += std::wcslen(Cur) + 1U)
                {
                    const std::wstring_view Entry(Cur);
                    const std::size_t Eq = Entry.find(L'=', 1U);
                    if (Eq != std::wstring_view::npos)
                    {
                        Env.insert_or_assign(std::wstring(Entry.substr(0U, Eq)), std::wstring(Entry.substr(Eq + 1U)));
                    }
                }
                FreeEnvironmentStringsW(RawEnv);
            }
            for (const auto& [Key, Val] : Overrides)
            {
                const auto WideKey = wideFromUtf8(Key);
                if (!WideKey)
                {
                    return std::nullopt;
                }
                if (!Val.has_value())
                {
                    Env.erase(*WideKey);
                }
                else
                {
                    const auto WideVal = wideFromUtf8(*Val);
                    if (!WideVal)
                    {
                        return std::nullopt;
                    }
                    Env.insert_or_assign(*WideKey, *WideVal);
                }
            }
            std::vector<wchar_t> Block;
            for (const auto& [Key, Val] : Env)
            {
                Block.insert(Block.end(), Key.begin(), Key.end());
                Block.push_back(L'=');
                Block.insert(Block.end(), Val.begin(), Val.end());
                Block.push_back(L'\0');
            }
            Block.push_back(L'\0');
            if (Block.size() == 1U)
            {
                Block.push_back(L'\0');
            }
            return Block;
        }

        template <typename Container>
        void drainWindowsPipe(HANDLE Pipe, Container& Out)
        {
            using ValueType = typename Container::value_type;
            ValueType Buf[4096];
            DWORD ReadBytes = 0U;
            while (ReadFile(Pipe, Buf, sizeof(Buf), &ReadBytes, nullptr) && ReadBytes > 0U)
            {
                Out.insert(Out.end(), Buf, Buf + static_cast<std::size_t>(ReadBytes));
            }
        }

        void appendInheritableHandle(std::vector<HANDLE>& List, HANDLE H)
        {
            if (H == nullptr || H == INVALID_HANDLE_VALUE)
            {
                return;
            }
            DWORD Flags = 0U;
            if (!GetHandleInformation(H, &Flags))
            {
                return;
            }
            if ((Flags & HANDLE_FLAG_INHERIT) == 0U)
            {
                return;
            }
            if (!std::ranges::contains(List, H))
            {
                List.push_back(H);
            }
        }
#else
        bool setCloExec(int Fd) noexcept
        {
            const int Flags = ::fcntl(Fd, F_GETFD);
            return Flags >= 0 && ::fcntl(Fd, F_SETFD, Flags | FD_CLOEXEC) == 0;
        }

        bool createPipeCloExec(int Pair[2]) noexcept
        {
#if defined(__linux__)
            if (::pipe2(Pair, O_CLOEXEC) == 0)
            {
                return true;
            }
#endif
            if (::pipe(Pair) != 0)
            {
                return false;
            }
            if (!setCloExec(Pair[0]) || !setCloExec(Pair[1]))
            {
                ::close(Pair[0]);
                ::close(Pair[1]);
                Pair[0] = -1;
                Pair[1] = -1;
                return false;
            }
            return true;
        }

        template <typename Container>
        void drainPosixFd(int Fd, Container& Out)
        {
            using ValueType = typename Container::value_type;
            ValueType Buf[4096];
            for (;;)
            {
                const ssize_t N = ::read(Fd, Buf, sizeof(Buf));
                if (N > 0)
                {
                    Out.insert(Out.end(), Buf, Buf + static_cast<std::size_t>(N));
                }
                else if (N == 0 || errno != EINTR)
                {
                    break;
                }
            }
        }

        std::vector<std::string> buildPosixEnvironment(const std::vector<std::pair<std::string, std::optional<std::string>>>& Overrides)
        {
            std::map<std::string, std::string> Env;
            if (environ != nullptr)
            {
                for (char** Cur = environ; *Cur != nullptr; ++Cur)
                {
                    const std::string_view Entry(*Cur);
                    const std::size_t Eq = Entry.find('=');
                    if (Eq != std::string_view::npos)
                    {
                        Env.insert_or_assign(std::string(Entry.substr(0U, Eq)), std::string(Entry.substr(Eq + 1U)));
                    }
                }
            }
            for (const auto& [Key, Val] : Overrides)
            {
                if (!Val.has_value())
                {
                    Env.erase(Key);
                }
                else
                {
                    Env.insert_or_assign(Key, *Val);
                }
            }
            std::vector<std::string> Out;
            Out.reserve(Env.size());
            for (const auto& [Key, Val] : Env)
            {
                Out.push_back(Key + "=" + Val);
            }
            return Out;
        }
#endif
#if INK_PLATFORM_WINDOWS
        SubprocessResult runSubprocessWindows(const SubprocessOptions& Options)
        {
            SubprocessResult Result;
            std::wstring CmdLine = quoteWindowsArg(Options.Executable.native());
            for (const std::string& Arg : Options.Args)
            {
                const auto Wide = wideFromUtf8(Arg);
                if (!Wide)
                {
                    Result.SpawnFailed = true;
                    Result.ErrorMessage = "invalid UTF-8 argument";
                    return Result;
                }
                CmdLine.push_back(L' ');
                CmdLine.append(quoteWindowsArg(*Wide));
            }

            SECURITY_ATTRIBUTES PipeSa{};
            PipeSa.nLength = sizeof(PipeSa);
            PipeSa.bInheritHandle = TRUE;

            HANDLE StdoutRead = nullptr;
            HANDLE StdoutWrite = nullptr;
            HANDLE StderrRead = nullptr;
            HANDLE StderrWrite = nullptr;
            HANDLE ExtraRead = nullptr;
            HANDLE ExtraWrite = nullptr;

            auto CloseHandleIfOpen = [](HANDLE& H)
            {
                if (H != nullptr && H != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(H);
                    H = nullptr;
                }
            };
            auto CleanupPipes = [&]()
            {
                CloseHandleIfOpen(StdoutRead);
                CloseHandleIfOpen(StdoutWrite);
                CloseHandleIfOpen(StderrRead);
                CloseHandleIfOpen(StderrWrite);
                CloseHandleIfOpen(ExtraRead);
                CloseHandleIfOpen(ExtraWrite);
            };

            const bool WantStdoutPipe = Options.CaptureStdout || Options.MergeStderrIntoStdout;
            const bool WantStderrPipe = Options.CaptureStderr && !Options.MergeStderrIntoStdout;
            if (WantStdoutPipe)
            {
                if (!CreatePipe(&StdoutRead, &StdoutWrite, &PipeSa, 0U))
                {
                    Result.SpawnFailed = true;
                    Result.ErrorMessage = "CreatePipe failed for stdout";
                    return Result;
                }
                SetHandleInformation(StdoutRead, HANDLE_FLAG_INHERIT, 0U);
            }
            if (WantStderrPipe)
            {
                if (!CreatePipe(&StderrRead, &StderrWrite, &PipeSa, 0U))
                {
                    CleanupPipes();
                    Result.SpawnFailed = true;
                    Result.ErrorMessage = "CreatePipe failed for stderr";
                    return Result;
                }
                SetHandleInformation(StderrRead, HANDLE_FLAG_INHERIT, 0U);
            }
            if (Options.CaptureExtraPipe)
            {
                if (!CreatePipe(&ExtraRead, &ExtraWrite, &PipeSa, 0U))
                {
                    CleanupPipes();
                    Result.SpawnFailed = true;
                    Result.ErrorMessage = "CreatePipe failed for extra channel";
                    return Result;
                }
                SetHandleInformation(ExtraRead, HANDLE_FLAG_INHERIT, 0U);
            }

            std::vector<std::pair<std::string, std::optional<std::string>>> EffectiveEnv = Options.EnvOverrides;
            if (Options.CaptureExtraPipe && !Options.ExtraPipeEnvVar.empty())
            {
                EffectiveEnv.emplace_back(Options.ExtraPipeEnvVar, std::to_string(reinterpret_cast<std::uintptr_t>(ExtraWrite)));
            }
            std::optional<std::vector<wchar_t>> EnvBlock;
            if (!EffectiveEnv.empty())
            {
                EnvBlock = buildWindowsEnvironmentBlock(EffectiveEnv);
                if (!EnvBlock)
                {
                    CleanupPipes();
                    Result.SpawnFailed = true;
                    Result.ErrorMessage = "invalid UTF-8 environment override";
                    return Result;
                }
            }

            const bool NeedPipes = WantStdoutPipe || WantStderrPipe || Options.CaptureExtraPipe;
            STARTUPINFOEXW SiEx{};
            SiEx.StartupInfo.cb = NeedPipes ? sizeof(STARTUPINFOEXW) : sizeof(STARTUPINFOW);
            std::vector<std::uint8_t> AttrBuf;
            std::vector<HANDLE> InheritList;
            bool HasAttrList = false;

            if (NeedPipes)
            {
                const HANDLE InHandle = GetStdHandle(STD_INPUT_HANDLE);
                const HANDLE OutHandle = WantStdoutPipe ? StdoutWrite : GetStdHandle(STD_OUTPUT_HANDLE);
                const HANDLE ErrHandle = Options.MergeStderrIntoStdout ? StdoutWrite : (WantStderrPipe ? StderrWrite : GetStdHandle(STD_ERROR_HANDLE));
                SiEx.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
                SiEx.StartupInfo.hStdInput = InHandle;
                SiEx.StartupInfo.hStdOutput = OutHandle;
                SiEx.StartupInfo.hStdError = ErrHandle;

                appendInheritableHandle(InheritList, InHandle);
                appendInheritableHandle(InheritList, OutHandle);
                appendInheritableHandle(InheritList, ErrHandle);
                appendInheritableHandle(InheritList, ExtraWrite);

                if (!InheritList.empty())
                {
                    SIZE_T AttrSize = 0U;
                    InitializeProcThreadAttributeList(nullptr, 1U, 0U, &AttrSize);
                    AttrBuf.resize(AttrSize);
                    SiEx.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(AttrBuf.data());
                    if (InitializeProcThreadAttributeList(SiEx.lpAttributeList, 1U, 0U, &AttrSize))
                    {
                        HasAttrList = true;
                        UpdateProcThreadAttribute(SiEx.lpAttributeList, 0U, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, InheritList.data(), InheritList.size() * sizeof(HANDLE), nullptr, nullptr);
                    }
                }
            }

            DWORD CreateFlags = 0U;
            if (EnvBlock.has_value())
            {
                CreateFlags |= CREATE_UNICODE_ENVIRONMENT;
            }
            if (Options.NoWindow)
            {
                CreateFlags |= CREATE_NO_WINDOW;
            }
            if (HasAttrList)
            {
                CreateFlags |= EXTENDED_STARTUPINFO_PRESENT;
            }

            const wchar_t* AppName = Options.ResolveInPath ? nullptr : Options.Executable.c_str();
            const wchar_t* WorkDir = Options.WorkingDirectory.has_value() ? Options.WorkingDirectory->c_str() : nullptr;
            PROCESS_INFORMATION Pi{};
            const BOOL Ok = CreateProcessW(AppName, CmdLine.data(), nullptr, nullptr, TRUE, CreateFlags, EnvBlock ? EnvBlock->data() : nullptr, WorkDir, &SiEx.StartupInfo, &Pi);
            const DWORD LastErr = Ok ? ERROR_SUCCESS : GetLastError();
            if (HasAttrList)
            {
                DeleteProcThreadAttributeList(SiEx.lpAttributeList);
            }
            CloseHandleIfOpen(StdoutWrite);
            CloseHandleIfOpen(StderrWrite);
            CloseHandleIfOpen(ExtraWrite);

            if (!Ok)
            {
                CleanupPipes();
                Result.SpawnFailed = true;
                Result.ErrorMessage = "CreateProcessW failed with Win32 error " + std::to_string(LastErr);
                return Result;
            }

            std::thread OutThread;
            std::thread ErrThread;
            std::thread ExtraThread;
            if (StdoutRead != nullptr)
            {
                OutThread = std::thread(drainWindowsPipe<std::string>, StdoutRead, std::ref(Result.Stdout));
            }
            if (StderrRead != nullptr)
            {
                ErrThread = std::thread(drainWindowsPipe<std::string>, StderrRead, std::ref(Result.Stderr));
            }
            if (ExtraRead != nullptr)
            {
                ExtraThread = std::thread(drainWindowsPipe<std::vector<std::uint8_t>>, ExtraRead, std::ref(Result.ExtraPipeBytes));
            }

            const auto Start = std::chrono::steady_clock::now();
            for (;;)
            {
                if (Options.Cancel.isCancelled())
                {
                    Result.Cancelled = true;
                    TerminateProcess(Pi.hProcess, 1U);
                    WaitForSingleObject(Pi.hProcess, INFINITE);
                    break;
                }
                const DWORD WaitRes = WaitForSingleObject(Pi.hProcess, 5U);
                if (WaitRes == WAIT_OBJECT_0)
                {
                    break;
                }
                if (Options.TimeoutMillis > 0U)
                {
                    const auto ElapsedMs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count());
                    if (ElapsedMs >= Options.TimeoutMillis)
                    {
                        Result.TimedOut = true;
                        TerminateProcess(Pi.hProcess, 1U);
                        WaitForSingleObject(Pi.hProcess, INFINITE);
                        break;
                    }
                }
            }

            DWORD Code = 1U;
            GetExitCodeProcess(Pi.hProcess, &Code);
            Result.ExitCode = static_cast<int>(Code);
            if (!Result.Cancelled && !Result.TimedOut && (Code >= 0xC0000000U || Code == 0x80000003U || Code == 0x80000004U))
            {
                Result.TerminatedBySignal = true;
            }
            CloseHandle(Pi.hThread);
            CloseHandle(Pi.hProcess);

            if (OutThread.joinable())
            {
                OutThread.join();
            }
            if (ErrThread.joinable())
            {
                ErrThread.join();
            }
            if (ExtraThread.joinable())
            {
                ExtraThread.join();
            }
            CleanupPipes();
            return Result;
        }
#else
        SubprocessResult runSubprocessPosix(const SubprocessOptions& Options)
        {
            SubprocessResult Result;
            const auto ExeUtf8 = pathToUtf8(Options.Executable);
            if (!ExeUtf8)
            {
                Result.SpawnFailed = true;
                Result.ErrorMessage = "invalid UTF-8 executable path";
                return Result;
            }
            std::vector<std::string> OwnedArgs;
            OwnedArgs.reserve(Options.Args.size() + 1U);
            OwnedArgs.push_back(*ExeUtf8);
            for (const std::string& Arg : Options.Args)
            {
                OwnedArgs.push_back(Arg);
            }
            std::vector<char*> ExecArgv;
            ExecArgv.reserve(OwnedArgs.size() + 1U);
            for (std::string& Arg : OwnedArgs)
            {
                ExecArgv.push_back(Arg.data());
            }
            ExecArgv.push_back(nullptr);

            int StdoutPipe[2] = {-1, -1};
            int StderrPipe[2] = {-1, -1};
            int ExtraPipe[2] = {-1, -1};
            auto ClosePair = [](int Pair[2])
            {
                if (Pair[0] >= 0)
                {
                    ::close(Pair[0]);
                    Pair[0] = -1;
                }
                if (Pair[1] >= 0)
                {
                    ::close(Pair[1]);
                    Pair[1] = -1;
                }
            };

            const bool WantStdoutPipe = Options.CaptureStdout || Options.MergeStderrIntoStdout;
            const bool WantStderrPipe = Options.CaptureStderr && !Options.MergeStderrIntoStdout;
            if (WantStdoutPipe && !createPipeCloExec(StdoutPipe))
            {
                Result.SpawnFailed = true;
                Result.ErrorMessage = "pipe failed for stdout";
                return Result;
            }
            if (WantStderrPipe && !createPipeCloExec(StderrPipe))
            {
                ClosePair(StdoutPipe);
                Result.SpawnFailed = true;
                Result.ErrorMessage = "pipe failed for stderr";
                return Result;
            }
            if (Options.CaptureExtraPipe && !createPipeCloExec(ExtraPipe))
            {
                ClosePair(StdoutPipe);
                ClosePair(StderrPipe);
                Result.SpawnFailed = true;
                Result.ErrorMessage = "pipe failed for extra channel";
                return Result;
            }

            // Pre-build environment and working directory BEFORE fork() so the child calls only async-signal-safe APIs.
            std::vector<std::pair<std::string, std::optional<std::string>>> EffectiveEnv = Options.EnvOverrides;
            if (Options.CaptureExtraPipe && !Options.ExtraPipeEnvVar.empty())
            {
                EffectiveEnv.emplace_back(Options.ExtraPipeEnvVar, std::to_string(ExtraPipe[1]));
            }
            std::vector<std::string> OwnedEnv;
            std::vector<char*> ExecEnvp;
            const bool CustomEnv = !EffectiveEnv.empty();
            if (CustomEnv)
            {
                OwnedEnv = buildPosixEnvironment(EffectiveEnv);
                ExecEnvp.reserve(OwnedEnv.size() + 1U);
                for (std::string& Entry : OwnedEnv)
                {
                    ExecEnvp.push_back(Entry.data());
                }
                ExecEnvp.push_back(nullptr);
            }
            std::optional<std::string> WorkDirStr;
            if (Options.WorkingDirectory.has_value())
            {
                auto DirUtf8 = pathToUtf8(*Options.WorkingDirectory);
                if (!DirUtf8)
                {
                    ClosePair(StdoutPipe);
                    ClosePair(StderrPipe);
                    ClosePair(ExtraPipe);
                    Result.SpawnFailed = true;
                    Result.ErrorMessage = "invalid UTF-8 working directory";
                    return Result;
                }
                WorkDirStr = std::move(*DirUtf8);
            }

            const pid_t Pid = ::fork();
            if (Pid < 0)
            {
                ClosePair(StdoutPipe);
                ClosePair(StderrPipe);
                ClosePair(ExtraPipe);
                Result.SpawnFailed = true;
                Result.ErrorMessage = "fork failed";
                return Result;
            }
            if (Pid == 0)
            {
                if (WorkDirStr.has_value())
                {
                    if (::chdir(WorkDirStr->c_str()) != 0)
                    {
                        ::_exit(127);
                    }
                }
                if (WantStdoutPipe)
                {
                    if (::dup2(StdoutPipe[1], STDOUT_FILENO) < 0)
                    {
                        ::_exit(127);
                    }
                    if (Options.MergeStderrIntoStdout && ::dup2(StdoutPipe[1], STDERR_FILENO) < 0)
                    {
                        ::_exit(127);
                    }
                }
                if (WantStderrPipe)
                {
                    if (::dup2(StderrPipe[1], STDERR_FILENO) < 0)
                    {
                        ::_exit(127);
                    }
                }
                if (Options.CaptureExtraPipe)
                {
                    // Clear FD_CLOEXEC on ExtraPipe[1] so only this child inherits it.
                    const int Flags = ::fcntl(ExtraPipe[1], F_GETFD);
                    if (Flags < 0 || ::fcntl(ExtraPipe[1], F_SETFD, Flags & ~FD_CLOEXEC) != 0)
                    {
                        ::_exit(127);
                    }
                }
                if (CustomEnv)
                {
                    if (Options.ResolveInPath)
                    {
                        environ = ExecEnvp.data();
                        ::execvp(ExecArgv[0], ExecArgv.data());
                    }
                    else
                    {
                        ::execve(ExecArgv[0], ExecArgv.data(), ExecEnvp.data());
                    }
                }
                else if (Options.ResolveInPath)
                {
                    ::execvp(ExecArgv[0], ExecArgv.data());
                }
                else
                {
                    ::execv(ExecArgv[0], ExecArgv.data());
                }
                ::_exit(127);
            }

            if (StdoutPipe[1] >= 0)
            {
                ::close(StdoutPipe[1]);
                StdoutPipe[1] = -1;
            }
            if (StderrPipe[1] >= 0)
            {
                ::close(StderrPipe[1]);
                StderrPipe[1] = -1;
            }
            if (ExtraPipe[1] >= 0)
            {
                ::close(ExtraPipe[1]);
                ExtraPipe[1] = -1;
            }

            std::thread OutThread;
            std::thread ErrThread;
            std::thread ExtraThread;
            if (StdoutPipe[0] >= 0)
            {
                OutThread = std::thread(drainPosixFd<std::string>, StdoutPipe[0], std::ref(Result.Stdout));
            }
            if (StderrPipe[0] >= 0)
            {
                ErrThread = std::thread(drainPosixFd<std::string>, StderrPipe[0], std::ref(Result.Stderr));
            }
            if (ExtraPipe[0] >= 0)
            {
                ExtraThread = std::thread(drainPosixFd<std::vector<std::uint8_t>>, ExtraPipe[0], std::ref(Result.ExtraPipeBytes));
            }

            int Status = 0;
            bool Reaped = false;
            const auto Start = std::chrono::steady_clock::now();
            for (;;)
            {
                const pid_t W = ::waitpid(Pid, &Status, WNOHANG);
                if (W == Pid)
                {
                    Reaped = true;
                    break;
                }
                if (W < 0)
                {
                    if (errno == EINTR)
                    {
                        continue;
                    }
                    break;
                }
                if (Options.Cancel.isCancelled())
                {
                    Result.Cancelled = true;
                    ::kill(Pid, SIGKILL);
                    while (::waitpid(Pid, &Status, 0) < 0 && errno == EINTR)
                    {
                    }
                    Reaped = true;
                    break;
                }
                if (Options.TimeoutMillis > 0U)
                {
                    const auto ElapsedMs = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - Start).count());
                    if (ElapsedMs >= Options.TimeoutMillis)
                    {
                        Result.TimedOut = true;
                        ::kill(Pid, SIGKILL);
                        while (::waitpid(Pid, &Status, 0) < 0 && errno == EINTR)
                        {
                        }
                        Reaped = true;
                        break;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }

            if (OutThread.joinable())
            {
                OutThread.join();
            }
            if (ErrThread.joinable())
            {
                ErrThread.join();
            }
            if (ExtraThread.joinable())
            {
                ExtraThread.join();
            }
            ClosePair(StdoutPipe);
            ClosePair(StderrPipe);
            ClosePair(ExtraPipe);

            if (Reaped)
            {
                if (WIFEXITED(Status))
                {
                    Result.ExitCode = WEXITSTATUS(Status);
                }
                else if (WIFSIGNALED(Status))
                {
                    if (!Result.Cancelled && !Result.TimedOut)
                    {
                        Result.TerminatedBySignal = true;
                        Result.TerminationSignal = WTERMSIG(Status);
                    }
                    Result.ExitCode = 128 + WTERMSIG(Status);
                }
                else
                {
                    Result.ExitCode = 1;
                }
            }
            return Result;
        }
#endif
    } // namespace

    SubprocessResult runSubprocess(const SubprocessOptions& Options)
    {
        if (Options.Cancel.isCancelled())
        {
            SubprocessResult Result;
            Result.Cancelled = true;
            return Result;
        }
        if (Options.Executable.empty())
        {
            SubprocessResult Result;
            Result.SpawnFailed = true;
            Result.ErrorMessage = "empty executable path";
            return Result;
        }
#if INK_PLATFORM_WINDOWS
        return runSubprocessWindows(Options);
#else
        return runSubprocessPosix(Options);
#endif
    }

    std::optional<std::filesystem::path> findDirtyPathInGitWorktrees(std::span<const std::filesystem::path> TargetPaths)
    {
        namespace fs = std::filesystem;
        std::map<fs::path, std::vector<fs::path>> TargetsByRepo;

        for (const fs::path& TargetPath : TargetPaths)
        {
            std::error_code Ec;
            fs::path Cur = fs::is_directory(TargetPath, Ec) && !Ec ? TargetPath : (TargetPath.has_parent_path() ? TargetPath.parent_path() : fs::current_path(Ec));
            Ec.clear();
            bool FoundGit = false;
            while (!Cur.empty())
            {
                if (fs::exists(Cur / ".git", Ec) && !Ec)
                {
                    FoundGit = true;
                    break;
                }
                if (Ec)
                {
                    return TargetPath;
                }
                const fs::path Parent = Cur.parent_path();
                if (Parent == Cur)
                {
                    break;
                }
                Cur = Parent;
            }
            if (FoundGit)
            {
                TargetsByRepo[Cur].push_back(TargetPath);
            }
        }

        for (const auto& [RepoRoot, Paths] : TargetsByRepo)
        {
            const auto RepoUtf8 = pathToUtf8(RepoRoot);
            if (!RepoUtf8)
            {
                return Paths.front();
            }
            SubprocessOptions Opts;
            Opts.Executable = fs::path("git");
            Opts.Args = {"-C", *RepoUtf8, "status", "--porcelain", "--"};
            Opts.Args.reserve(Opts.Args.size() + Paths.size());
            for (const fs::path& TargetPath : Paths)
            {
                const auto TargetUtf8 = pathToUtf8(TargetPath);
                if (!TargetUtf8)
                {
                    return TargetPath;
                }
                Opts.Args.push_back(*TargetUtf8);
            }
            Opts.ResolveInPath = true;
            Opts.CaptureStdout = true;
            Opts.MergeStderrIntoStdout = true;
            Opts.NoWindow = true;
            Opts.TimeoutMillis = 5000U;
            const auto Res = runSubprocess(Opts);
            if (Res.SpawnFailed || Res.TimedOut || Res.ExitCode != 0 || !Res.Stdout.empty())
            {
                return Paths.front();
            }
        }
        return std::nullopt;
    }

    bool isPathInDirtyGitWorktree(const std::filesystem::path& TargetPath)
    {
        const std::array<std::filesystem::path, 1U> Single{TargetPath};
        return findDirtyPathInGitWorktrees(Single).has_value();
    }
} // namespace ink::core
