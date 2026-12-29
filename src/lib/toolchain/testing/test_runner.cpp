#include "ink/toolchain/testing/test_runner.h"

#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/package_compiler.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_module.h"
#include "ink/inkmeta/inkmeta_serializer.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/reflect/runtime_reflect_planner.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/toolchain/docgen/doc_builder.h"
#include "ink/toolchain/driver/compiler_driver.h"
#include "ink/toolchain/driver/program_linker.h"
#include "ink/toolchain/workspace/build_scheduler.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ink::toolchain::testing
{
    namespace
    {
        namespace fs = std::filesystem;

        fs::path toFsPath(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text))
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Text));
        }

        std::string toUtf8Path(const fs::path& Path)
        {
            const auto U8 = Path.u8string();
            return std::string(reinterpret_cast<const char*>(U8.data()), U8.size());
        }

        std::string toLowerHex(std::span<const std::uint8_t> Bytes)
        {
            static constexpr char Hex[] = "0123456789abcdef";
            std::string Out;
            Out.reserve(Bytes.size() * 2U);
            for (const std::uint8_t B : Bytes)
            {
                Out.push_back(Hex[(B >> 4U) & 0xFU]);
                Out.push_back(Hex[B & 0xFU]);
            }
            return Out;
        }

        std::string sanitizePackageSegment(std::string_view Input)
        {
            std::string Out;
            Out.reserve(Input.size());
            for (const unsigned char Ch : Input)
            {
                if ((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') || Ch == '_')
                {
                    Out.push_back(static_cast<char>(Ch));
                }
                else
                {
                    Out.push_back('_');
                }
            }
            if (Out.empty() || (Out[0] >= '0' && Out[0] <= '9'))
            {
                Out.insert(Out.begin(), '_');
            }
            return Out;
        }

        std::string deriveUniquePackageName(std::string_view Base, std::unordered_set<std::string>& Reserved)
        {
            const std::string Clean = sanitizePackageSegment(Base);
            if (Reserved.insert(Clean).second)
            {
                return Clean;
            }
            for (std::uint32_t Suffix = 1U;; ++Suffix)
            {
                const std::string Candidate = Clean + "_" + std::to_string(Suffix);
                if (Reserved.insert(Candidate).second)
                {
                    return Candidate;
                }
            }
        }

        std::string computeCasesDigest(std::span<const TestCaseDescriptor> Cases)
        {
            core::Sha256Hasher Hasher;
            for (const auto& C : Cases)
            {
                Hasher.update(C.CanonicalTestName);
                Hasher.update("\x01");
                Hasher.update(C.UnitDeclKeyBytes);
                Hasher.update("\x01");
                Hasher.update(C.UnitDispatchSymbol);
                Hasher.update("\x01");
                Hasher.update(std::to_string(C.UnitOrdinal));
                Hasher.update("\x01");
                Hasher.update(C.SourcePath);
                Hasher.update("\n");
            }
            return toLowerHex(Hasher.finalize());
        }

        bool matchesFilters(std::string_view Name, std::span<const std::string> Filters, bool Exact)
        {
            if (Filters.empty())
            {
                return true;
            }
            for (const auto& F : Filters)
            {
                if (Exact)
                {
                    if (Name == F)
                    {
                        return true;
                    }
                }
                else
                {
                    if (Name.find(F) != std::string_view::npos)
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        bool suiteEnabledForKind(const TestRunRequest& Req, workspace::TestGraphKind Kind) noexcept
        {
            switch (Kind)
            {
            case workspace::TestGraphKind::Unit:
                return Req.RunUnit;
            case workspace::TestGraphKind::Integration:
                return Req.RunIntegration;
            case workspace::TestGraphKind::DocTest:
                return Req.RunDocTests;
            case workspace::TestGraphKind::CompileFailUi:
                return Req.RunCompileFailUi;
            }
            return false;
        }

        // Split an external runner command prefix (like "qemu-aarch64 -L /sysroot") into argv tokens.
        std::vector<std::string> splitRunnerPrefix(std::string_view Prefix)
        {
            std::vector<std::string> Tokens;
            std::string Current;
            bool InQuotes = false;
            for (std::size_t I = 0U; I < Prefix.size(); ++I)
            {
                const char Ch = Prefix[I];
                if (Ch == '"')
                {
                    InQuotes = !InQuotes;
                    continue;
                }
                if (!InQuotes && (Ch == ' ' || Ch == '\t'))
                {
                    if (!Current.empty())
                    {
                        Tokens.push_back(std::move(Current));
                        Current.clear();
                    }
                    continue;
                }
                Current.push_back(Ch);
            }
            if (!Current.empty())
            {
                Tokens.push_back(std::move(Current));
            }
            return Tokens;
        }

        struct ChildExecOutcome
        {
                bool SpawnFailed = false;
                bool TimedOut = false;
                int ExitCode = -1;
                std::string StdoutText;
                std::string StderrText;
                std::vector<std::uint8_t> EventBytes;
                std::string ErrorMessage;
        };

#if defined(_WIN32)
        std::wstring utf8ToWide(std::string_view Text)
        {
            if (Text.empty())
            {
                return {};
            }
            const int Needed = MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), nullptr, 0);
            if (Needed <= 0)
            {
                return {};
            }
            std::wstring Out(static_cast<std::size_t>(Needed), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, Text.data(), static_cast<int>(Text.size()), Out.data(), Needed);
            return Out;
        }

        std::wstring quoteWinArg(const std::wstring& Arg)
        {
            if (!Arg.empty() && Arg.find_first_of(L" \t\n\v\"") == std::wstring::npos)
            {
                return Arg;
            }
            std::wstring Out;
            Out.push_back(L'"');
            for (std::size_t I = 0U; I < Arg.size(); ++I)
            {
                std::size_t Backslashes = 0U;
                while (I < Arg.size() && Arg[I] == L'\\')
                {
                    ++Backslashes;
                    ++I;
                }
                if (I == Arg.size())
                {
                    Out.append(Backslashes * 2U, L'\\');
                    break;
                }
                if (Arg[I] == L'"')
                {
                    Out.append(Backslashes * 2U + 1U, L'\\');
                    Out.push_back(L'"');
                }
                else
                {
                    Out.append(Backslashes, L'\\');
                    Out.push_back(Arg[I]);
                }
            }
            Out.push_back(L'"');
            return Out;
        }

        void drainWinPipe(HANDLE ReadHandle, std::vector<std::uint8_t>& Out)
        {
            char Buf[4096];
            DWORD ReadBytes = 0U;
            while (ReadFile(ReadHandle, Buf, sizeof(Buf), &ReadBytes, nullptr) && ReadBytes > 0U)
            {
                Out.insert(Out.end(), reinterpret_cast<const std::uint8_t*>(Buf), reinterpret_cast<const std::uint8_t*>(Buf) + ReadBytes);
            }
        }

        std::vector<wchar_t> buildChildEnvironmentBlock(std::uint64_t EventHandleVal)
        {
            std::vector<std::wstring> Entries;
            if (LPWCH RawEnv = GetEnvironmentStringsW(); RawEnv != nullptr)
            {
                const wchar_t* Cursor = RawEnv;
                while (*Cursor != L'\0')
                {
                    std::wstring Entry(Cursor);
                    Cursor += Entry.size() + 1U;
                    // Strip any inherited INK_TEST_EVENT_* variables to avoid stale handle inheritance.
                    std::wstring UpperPrefix = Entry.substr(0U, std::min<std::size_t>(Entry.size(), 24U));
                    for (wchar_t& C : UpperPrefix)
                    {
                        if (C >= L'a' && C <= L'z')
                        {
                            C = static_cast<wchar_t>(C - L'a' + L'A');
                        }
                    }
                    if (UpperPrefix.starts_with(L"INK_TEST_EVENT_HANDLE=") || UpperPrefix.starts_with(L"INK_TEST_EVENT_FD="))
                    {
                        continue;
                    }
                    Entries.push_back(std::move(Entry));
                }
                FreeEnvironmentStringsW(RawEnv);
            }
            Entries.push_back(L"INK_TEST_EVENT_HANDLE=" + std::to_wstring(EventHandleVal));
            std::vector<wchar_t> Block;
            for (const auto& E : Entries)
            {
                Block.insert(Block.end(), E.begin(), E.end());
                Block.push_back(L'\0');
            }
            Block.push_back(L'\0');
            return Block;
        }

        ChildExecOutcome runTestChildProcess(const std::vector<std::string>& Argv, std::uint64_t TimeoutMillis, bool InheritStdout, bool InheritStderr)
        {
            ChildExecOutcome Out;
            if (Argv.empty())
            {
                Out.SpawnFailed = true;
                Out.ErrorMessage = "empty test command";
                return Out;
            }

            SECURITY_ATTRIBUTES Sa{};
            Sa.nLength = sizeof(Sa);
            Sa.bInheritHandle = TRUE;

            HANDLE EventRead = nullptr;
            HANDLE EventWrite = nullptr;
            if (!CreatePipe(&EventRead, &EventWrite, &Sa, 0U))
            {
                Out.SpawnFailed = true;
                Out.ErrorMessage = "CreatePipe failed for test event channel";
                return Out;
            }
            SetHandleInformation(EventRead, HANDLE_FLAG_INHERIT, 0U);

            HANDLE StdoutRead = nullptr;
            HANDLE StdoutWrite = nullptr;
            HANDLE StderrRead = nullptr;
            HANDLE StderrWrite = nullptr;
            if (!InheritStdout)
            {
                if (!CreatePipe(&StdoutRead, &StdoutWrite, &Sa, 0U))
                {
                    CloseHandle(EventRead);
                    CloseHandle(EventWrite);
                    Out.SpawnFailed = true;
                    Out.ErrorMessage = "CreatePipe failed for stdout";
                    return Out;
                }
                SetHandleInformation(StdoutRead, HANDLE_FLAG_INHERIT, 0U);
            }
            if (!InheritStderr)
            {
                if (!CreatePipe(&StderrRead, &StderrWrite, &Sa, 0U))
                {
                    CloseHandle(EventRead);
                    CloseHandle(EventWrite);
                    if (StdoutRead)
                    {
                        CloseHandle(StdoutRead);
                        CloseHandle(StdoutWrite);
                    }
                    Out.SpawnFailed = true;
                    Out.ErrorMessage = "CreatePipe failed for stderr";
                    return Out;
                }
                SetHandleInformation(StderrRead, HANDLE_FLAG_INHERIT, 0U);
            }

            std::wstring CmdLine;
            for (std::size_t I = 0U; I < Argv.size(); ++I)
            {
                if (I > 0U)
                {
                    CmdLine.push_back(L' ');
                }
                CmdLine.append(quoteWinArg(utf8ToWide(Argv[I])));
            }

            // Restrict inherited handles strictly to the child's own event/stdout/stderr handles using STARTUPINFOEXW
            // so parallel tests never inherit another test's write handles!
            std::vector<HANDLE> InheritList;
            InheritList.push_back(EventWrite);
            if (StdoutWrite != nullptr)
            {
                InheritList.push_back(StdoutWrite);
            }
            if (StderrWrite != nullptr)
            {
                InheritList.push_back(StderrWrite);
            }

            SIZE_T AttrListSize = 0U;
            InitializeProcThreadAttributeList(nullptr, 1U, 0U, &AttrListSize);
            std::vector<std::uint8_t> AttrBuf(AttrListSize);
            auto* AttrList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(AttrBuf.data());
            const bool HasAttrList = InitializeProcThreadAttributeList(AttrList, 1U, 0U, &AttrListSize) && UpdateProcThreadAttribute(AttrList, 0U, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, InheritList.data(), InheritList.size() * sizeof(HANDLE), nullptr, nullptr);

            STARTUPINFOEXW SiEx{};
            SiEx.StartupInfo.cb = HasAttrList ? sizeof(STARTUPINFOEXW) : sizeof(STARTUPINFOW);
            SiEx.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
            SiEx.StartupInfo.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
            SiEx.StartupInfo.hStdOutput = InheritStdout ? GetStdHandle(STD_OUTPUT_HANDLE) : StdoutWrite;
            SiEx.StartupInfo.hStdError = InheritStderr ? GetStdHandle(STD_ERROR_HANDLE) : StderrWrite;
            SiEx.lpAttributeList = HasAttrList ? AttrList : nullptr;

            std::vector<wchar_t> EnvBlock = buildChildEnvironmentBlock(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(EventWrite)));
            PROCESS_INFORMATION Pi{};
            const DWORD Flags = CREATE_UNICODE_ENVIRONMENT | (HasAttrList ? EXTENDED_STARTUPINFO_PRESENT : 0U);
            const BOOL Ok = CreateProcessW(nullptr, CmdLine.data(), nullptr, nullptr, TRUE, Flags, EnvBlock.data(), nullptr, &SiEx.StartupInfo, &Pi);

            if (HasAttrList)
            {
                DeleteProcThreadAttributeList(AttrList);
            }
            // Immediately close parent's write ends so EOF is seen as soon as the child exits.
            CloseHandle(EventWrite);
            if (StdoutWrite)
            {
                CloseHandle(StdoutWrite);
            }
            if (StderrWrite)
            {
                CloseHandle(StderrWrite);
            }

            if (!Ok)
            {
                const DWORD Err = GetLastError();
                CloseHandle(EventRead);
                if (StdoutRead)
                {
                    CloseHandle(StdoutRead);
                }
                if (StderrRead)
                {
                    CloseHandle(StderrRead);
                }
                Out.SpawnFailed = true;
                Out.ErrorMessage = "CreateProcessW failed (error=" + std::to_string(Err) + ")";
                return Out;
            }

            // Concurrently drain event pipe, stdout, and stderr so child never blocks on pipe buffers.
            std::vector<std::uint8_t> RawStdout;
            std::vector<std::uint8_t> RawStderr;
            std::thread EventReader([&]()
                                    {
                                        drainWinPipe(EventRead, Out.EventBytes);
                                    });
            std::thread StdoutReader;
            if (StdoutRead)
            {
                StdoutReader = std::thread([&]()
                                           {
                                               drainWinPipe(StdoutRead, RawStdout);
                                           });
            }
            std::thread StderrReader;
            if (StderrRead)
            {
                StderrReader = std::thread([&]()
                                           {
                                               drainWinPipe(StderrRead, RawStderr);
                                           });
            }

            const DWORD WaitMs = TimeoutMillis == 0U ? INFINITE : static_cast<DWORD>(std::min<std::uint64_t>(TimeoutMillis, 0xFFFFFFFEULL));
            const DWORD WaitRes = WaitForSingleObject(Pi.hProcess, WaitMs);
            if (WaitRes == WAIT_TIMEOUT)
            {
                Out.TimedOut = true;
                TerminateProcess(Pi.hProcess, 137U);
                WaitForSingleObject(Pi.hProcess, 5000U);
            }
            DWORD Code = 0U;
            GetExitCodeProcess(Pi.hProcess, &Code);
            Out.ExitCode = static_cast<int>(Code);

            CloseHandle(Pi.hThread);
            CloseHandle(Pi.hProcess);

            if (EventReader.joinable())
            {
                EventReader.join();
            }
            if (StdoutReader.joinable())
            {
                StdoutReader.join();
            }
            if (StderrReader.joinable())
            {
                StderrReader.join();
            }
            CloseHandle(EventRead);
            if (StdoutRead)
            {
                CloseHandle(StdoutRead);
            }
            if (StderrRead)
            {
                CloseHandle(StderrRead);
            }

            Out.StdoutText.assign(reinterpret_cast<const char*>(RawStdout.data()), RawStdout.size());
            Out.StderrText.assign(reinterpret_cast<const char*>(RawStderr.data()), RawStderr.size());
            return Out;
        }
#else
        ChildExecOutcome runTestChildProcess(const std::vector<std::string>& Argv, std::uint64_t TimeoutMillis, bool InheritStdout, bool InheritStderr)
        {
            ChildExecOutcome Out;
            if (Argv.empty())
            {
                Out.SpawnFailed = true;
                Out.ErrorMessage = "empty test command";
                return Out;
            }
            int EventPipe[2] = {-1, -1};
            int StdoutPipe[2] = {-1, -1};
            int StderrPipe[2] = {-1, -1};
            if (pipe(EventPipe) != 0)
            {
                Out.SpawnFailed = true;
                Out.ErrorMessage = "pipe failed for test event channel";
                return Out;
            }
            fcntl(EventPipe[0], F_SETFD, FD_CLOEXEC);
            if (!InheritStdout && pipe(StdoutPipe) != 0)
            {
                close(EventPipe[0]);
                close(EventPipe[1]);
                Out.SpawnFailed = true;
                Out.ErrorMessage = "pipe failed for stdout";
                return Out;
            }
            if (!InheritStderr && pipe(StderrPipe) != 0)
            {
                close(EventPipe[0]);
                close(EventPipe[1]);
                if (!InheritStdout)
                {
                    close(StdoutPipe[0]);
                    close(StdoutPipe[1]);
                }
                Out.SpawnFailed = true;
                Out.ErrorMessage = "pipe failed for stderr";
                return Out;
            }

            const pid_t Pid = fork();
            if (Pid < 0)
            {
                Out.SpawnFailed = true;
                Out.ErrorMessage = "fork failed";
                close(EventPipe[0]);
                close(EventPipe[1]);
                if (!InheritStdout)
                {
                    close(StdoutPipe[0]);
                    close(StdoutPipe[1]);
                }
                if (!InheritStderr)
                {
                    close(StderrPipe[0]);
                    close(StderrPipe[1]);
                }
                return Out;
            }
            if (Pid == 0)
            {
                close(EventPipe[0]);
                if (!InheritStdout)
                {
                    close(StdoutPipe[0]);
                    dup2(StdoutPipe[1], STDOUT_FILENO);
                    close(StdoutPipe[1]);
                }
                if (!InheritStderr)
                {
                    close(StderrPipe[0]);
                    dup2(StderrPipe[1], STDERR_FILENO);
                    close(StderrPipe[1]);
                }
                unsetenv("INK_TEST_EVENT_HANDLE");
                const std::string FdStr = std::to_string(EventPipe[1]);
                setenv("INK_TEST_EVENT_FD", FdStr.c_str(), 1);
                std::vector<char*> ExecArgv;
                ExecArgv.reserve(Argv.size() + 1U);
                for (const auto& A : Argv)
                {
                    ExecArgv.push_back(const_cast<char*>(A.c_str()));
                }
                ExecArgv.push_back(nullptr);
                execvp(ExecArgv[0], ExecArgv.data());
                _exit(127);
            }

            close(EventPipe[1]);
            if (!InheritStdout)
            {
                close(StdoutPipe[1]);
            }
            if (!InheritStderr)
            {
                close(StderrPipe[1]);
            }

            auto DrainFd = [](int Fd, std::vector<std::uint8_t>& Buf)
            {
                char Tmp[4096];
                ssize_t N = 0;
                while ((N = read(Fd, Tmp, sizeof(Tmp))) > 0)
                {
                    Buf.insert(Buf.end(), reinterpret_cast<const std::uint8_t*>(Tmp), reinterpret_cast<const std::uint8_t*>(Tmp) + N);
                }
            };
            std::vector<std::uint8_t> RawStdout;
            std::vector<std::uint8_t> RawStderr;
            std::thread EvT([&]()
                            {
                                DrainFd(EventPipe[0], Out.EventBytes);
                            });
            std::thread OutT;
            if (!InheritStdout)
            {
                OutT = std::thread([&]()
                                   {
                                       DrainFd(StdoutPipe[0], RawStdout);
                                   });
            }
            std::thread ErrT;
            if (!InheritStderr)
            {
                ErrT = std::thread([&]()
                                   {
                                       DrainFd(StderrPipe[0], RawStderr);
                                   });
            }

            const auto Deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(TimeoutMillis == 0U ? 600000ULL : TimeoutMillis);
            int Status = 0;
            while (true)
            {
                const pid_t W = waitpid(Pid, &Status, WNOHANG);
                if (W == Pid)
                {
                    break;
                }
                if (std::chrono::steady_clock::now() >= Deadline)
                {
                    Out.TimedOut = true;
                    kill(Pid, SIGKILL);
                    waitpid(Pid, &Status, 0);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            if (WIFEXITED(Status))
            {
                Out.ExitCode = WEXITSTATUS(Status);
            }
            else if (WIFSIGNALED(Status))
            {
                Out.ExitCode = 128 + WTERMSIG(Status);
            }

            if (EvT.joinable())
            {
                EvT.join();
            }
            if (OutT.joinable())
            {
                OutT.join();
            }
            if (ErrT.joinable())
            {
                ErrT.join();
            }
            close(EventPipe[0]);
            if (!InheritStdout)
            {
                close(StdoutPipe[0]);
            }
            if (!InheritStderr)
            {
                close(StderrPipe[0]);
            }
            Out.StdoutText.assign(reinterpret_cast<const char*>(RawStdout.data()), RawStdout.size());
            Out.StderrText.assign(reinterpret_cast<const char*>(RawStderr.data()), RawStderr.size());
            return Out;
        }
#endif

        // Evaluate child exit status + binary TRAP event channel per testing.md#测试进程事件.
        void evaluateChildOutcome(const ChildExecOutcome& Child, const TestCaseDescriptor& Desc, TestCaseOutcome& Out)
        {
            Out.CapturedStdout = Child.StdoutText;
            Out.CapturedStderr = Child.StderrText;

            if (Child.SpawnFailed)
            {
                Out.Status = TestStatus::Crashed;
                Out.FailureSummary = Child.ErrorMessage;
                return;
            }
            if (Child.TimedOut)
            {
                Out.Status = TestStatus::TimedOut;
                Out.FailureSummary = "test process timed out";
                return;
            }

            // Parse strict 8-byte binary event packet: 'T','R','A','P' + little-endian uint32_t TrapKind.
            const bool HasAnyEventBytes = !Child.EventBytes.empty();
            std::optional<std::uint32_t> ValidTrapCode;
            bool EventMalformed = false;
            if (HasAnyEventBytes)
            {
                if (Child.EventBytes.size() == 8U && Child.EventBytes[0] == 'T' && Child.EventBytes[1] == 'R' && Child.EventBytes[2] == 'A' && Child.EventBytes[3] == 'P')
                {
                    const std::uint32_t Reason = static_cast<std::uint32_t>(Child.EventBytes[4]) | (static_cast<std::uint32_t>(Child.EventBytes[5]) << 8U) | (static_cast<std::uint32_t>(Child.EventBytes[6]) << 16U) | (static_cast<std::uint32_t>(Child.EventBytes[7]) << 24U);
                    if (Reason <= 12U)
                    {
                        ValidTrapCode = Reason;
                    }
                    else
                    {
                        EventMalformed = true;
                    }
                }
                else
                {
                    EventMalformed = true;
                }
            }

            if (EventMalformed)
            {
                Out.Status = TestStatus::Failed;
                Out.FailureSummary = "corrupt or duplicate binary test trap event (" + std::to_string(Child.EventBytes.size()) + " bytes)";
                return;
            }

            if (ValidTrapCode.has_value())
            {
                Out.TrapReason = *ValidTrapCode;
                if (Child.ExitCode == 0)
                {
                    Out.Status = TestStatus::Failed;
                    Out.FailureSummary = "contradictory trap event with zero exit code";
                    return;
                }
                if (Desc.ExpectTrap)
                {
                    Out.Status = TestStatus::Passed;
                }
                else
                {
                    Out.Status = TestStatus::Failed;
                    Out.FailureSummary = "unexpected runtime trap (code=" + std::to_string(*ValidTrapCode) + ")";
                }
                return;
            }

            if (Child.ExitCode == 0)
            {
                if (Desc.ExpectTrap)
                {
                    Out.Status = TestStatus::Failed;
                    Out.FailureSummary = "expected runtime trap, but test exited normally with code 0";
                }
                else
                {
                    Out.Status = TestStatus::Passed;
                }
            }
            else
            {
                Out.Status = TestStatus::Failed;
                if (Desc.ExpectTrap)
                {
                    Out.FailureSummary = "expected runtime trap event, but test exited with code " + std::to_string(Child.ExitCode) + " without valid TRAP event";
                }
                else
                {
                    Out.FailureSummary = "test process exited with non-zero code " + std::to_string(Child.ExitCode);
                }
            }
        }

        core::Diagnostic metaErrToDiag(const inkmeta::MetaError& Err)
        {
            switch (Err.Kind)
            {
            case inkmeta::MetaErrorKind::ContainerCorrupted:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Err.ArtifactPath, Err.Message);
            case inkmeta::MetaErrorKind::InvalidRecordPayload:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>({}, Err.ArtifactPath, Err.Message);
            case inkmeta::MetaErrorKind::IncompatibleDependency:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Err.ArtifactPath, Err.Message);
            case inkmeta::MetaErrorKind::CapacityExceeded:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaCapacityExceeded>({}, Err.ArtifactPath, Err.Message);
            case inkmeta::MetaErrorKind::Io:
                return core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, Err.ArtifactPath, Err.Message);
            }
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Err.ArtifactPath, Err.Message);
        }

        frontend::preprocessor::PreprocessorStandardOptions buildNodePreprocOptions(const workspace::PackageNode& Node, const workspace::WorkspaceGraph& Graph)
        {
            frontend::preprocessor::PreprocessorStandardOptions P;
            P.Target = Graph.EffectiveTarget.Target;
            P.Mode = (Graph.EffectiveProfile.BuildModeValue == driver::DriverBuildMode::Release) ? frontend::preprocessor::BuildMode::Release : frontend::preprocessor::BuildMode::Debug;
            P.InkVersion = core::DefaultInkVersion;
            for (const auto& [K, V] : Node.FeatureInputs)
            {
                P.FeatureEntries.emplace_back(K, V);
            }
            std::sort(P.FeatureEntries.begin(), P.FeatureEntries.end());
            for (const auto& [K, V] : Node.EffectiveConfig)
            {
                if (const auto* B = std::get_if<bool>(&V))
                {
                    P.ConfigEntries.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*B});
                }
                else if (const auto* I = std::get_if<std::int64_t>(&V))
                {
                    P.ConfigEntries.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*I});
                }
                else if (const auto* S = std::get_if<std::string>(&V))
                {
                    P.ConfigEntries.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*S});
                }
            }
            return P;
        }

        std::vector<workspace::PackageSourceFile> buildPackageSourceFiles(const workspace::PackageNode& Node)
        {
            std::vector<workspace::PackageSourceFile> Out;
            const fs::path SrcRoot = toFsPath(Node.Manifest.RootDir) / toFsPath(Node.Manifest.SourceRootRelPath);
            for (const std::string& FileStr : Node.SourceFiles)
            {
                workspace::PackageSourceFile Entry;
                Entry.PhysicalPath = toFsPath(FileStr);
                std::error_code Ec;
                const fs::path Rel = fs::relative(Entry.PhysicalPath, SrcRoot, Ec);
                std::string RelStr = Ec ? toUtf8Path(Entry.PhysicalPath.filename()) : toUtf8Path(Rel);
                std::replace(RelStr.begin(), RelStr.end(), '\\', '/');
                if (RelStr.ends_with(".ink"))
                {
                    RelStr.resize(RelStr.size() - 4U);
                }
                if (RelStr == "mod")
                {
                    Entry.CanonicalModulePath = Node.Manifest.Name;
                    Entry.IsDirectoryMod = true;
                }
                else if (RelStr.ends_with("/mod"))
                {
                    RelStr.resize(RelStr.size() - 4U);
                    std::replace(RelStr.begin(), RelStr.end(), '/', '.');
                    Entry.CanonicalModulePath = Node.Manifest.Name + "." + RelStr;
                    Entry.IsDirectoryMod = true;
                }
                else
                {
                    std::replace(RelStr.begin(), RelStr.end(), '/', '.');
                    Entry.CanonicalModulePath = Node.Manifest.Name + "." + RelStr;
                }
                Out.push_back(std::move(Entry));
            }
            return Out;
        }

        // Synthesize and link an independent executable root harness package for a unit-test package.
        // Verifies every UnitDispatchSymbol against the pinned unit-test .inkmeta RuntimeSymbol table and resolves WireEntityRef directly.
        std::expected<std::string, core::Diagnostic> buildUnitTestHarness(const workspace::WorkspaceGraph& Graph, const workspace::ArtifactCacheStore& Cache, const workspace::BuildPlanOptions& PlanOpts, const std::string& OwnerPackageName, const std::string& UnitMetaPath, const std::vector<std::pair<std::string, std::string>>& TransitiveDepMetas, std::span<const TestCaseDescriptor> AllUnitCases, core::DiagnosticEngine& Diagnostics)
        {
            const fs::path HarnessDir = toFsPath(Cache.cacheRootDir()) / "test-harnesses" / sanitizePackageSegment(OwnerPackageName);
            std::error_code Ec;
            fs::create_directories(HarnessDir, Ec);
            if (Ec)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, toUtf8Path(HarnessDir), "failed to create harness directory: " + Ec.message()));
            }

            // 1. Mount pinned unit-test package and its full dependency closure into a single PackageStoreRegistry.
            auto Registry = std::make_unique<inkmeta::PackageStoreRegistry>();
            std::vector<driver::LinkPackageInput> LinkInputs;
            std::unordered_set<std::string> LoadedNames;

            auto LoadDep = [&](const std::string& PkgName, const std::string& MetaPath) -> std::expected<inkmeta::PackageMetadataStore*, core::Diagnostic>
            {
                if (!LoadedNames.insert(PkgName).second)
                {
                    return Registry->findPackage(PkgName);
                }
                auto Res = Registry->loadAndRegisterPackage(PkgName, MetaPath);
                if (!Res)
                {
                    return std::unexpected(metaErrToDiag(Res.error()));
                }
                LinkInputs.push_back({PkgName, MetaPath});
                return *Res;
            };

            if (Graph.Sysroot.has_value())
            {
                for (const auto& [StdName, StdPath] : Graph.Sysroot->StdPackages)
                {
                    if (auto R = LoadDep(StdName, toUtf8Path(StdPath)); !R)
                    {
                        return std::unexpected(std::move(R.error()));
                    }
                }
            }
            for (const auto& [DepName, DepPath] : TransitiveDepMetas)
            {
                if (auto R = LoadDep(DepName, DepPath); !R)
                {
                    return std::unexpected(std::move(R.error()));
                }
            }
            auto OwnerStoreRes = LoadDep(OwnerPackageName, UnitMetaPath);
            if (!OwnerStoreRes)
            {
                return std::unexpected(std::move(OwnerStoreRes.error()));
            }
            inkmeta::PackageMetadataStore* OwnerStore = *OwnerStoreRes;
            if (auto WireRes = Registry->wireAndVerifyAllDependencies(); !WireRes)
            {
                return std::unexpected(metaErrToDiag(WireRes.error()));
            }

            // 2. Verify every required UnitDispatchSymbol in OwnerStore's RuntimeSymbol table.
            auto SymsRes = OwnerStore->readAllRuntimeSymbols();
            if (!SymsRes)
            {
                return std::unexpected(metaErrToDiag(SymsRes.error()));
            }
            std::unordered_map<std::string, inkmeta::DecodedRuntimeSymbol> RuntimeSymByName;
            for (const auto& Sym : *SymsRes)
            {
                RuntimeSymByName.emplace(Sym.MangledSymbolName, Sym);
            }

            // 3. Create harness SemaSession and resolve each WireEntityRef -> DefId directly.
            core::SourceManager HarnessSources;
            core::CollectingDiagnosticConsumer LocalSink;
            core::DiagnosticEngine HarnessDiag(HarnessSources);
            core::ScopedDiagnosticConsumer SubDiag(HarnessDiag, LocalSink);

            const std::string HarnessPkgName = "__ink_unit_harness_" + sanitizePackageSegment(OwnerPackageName);
            frontend::FrontendContext HarnessFrontend(HarnessSources, HarnessDiag);
            sema::SemaContext SemaCtx(HarnessFrontend, core::SemaConfigLimits{}, sema::LintRegistry::defaultInstance());
            sema::SemaSessionOptions SessOpts;
            SessOpts.CurrentPackageName = HarnessPkgName;
            SessOpts.PackageSemVer = "0.0.0";
            SessOpts.IsExecutableRoot = true;
            SessOpts.Mode = OwnerStore->manifest().Mode;
            sema::SemaSession Session(SemaCtx, Graph.EffectiveTarget.Target, std::move(SessOpts));

            // Attach all loaded dependency modules into harness session so WireEntityRef resolution and well-known items hydrate cleanly.
            for (const auto& Inp : LinkInputs)
            {
                if (inkmeta::PackageMetadataStore* DepStore = Registry->findPackage(Inp.PackageName); DepStore != nullptr)
                {
                    if (auto Att = DepStore->attachModulesToSession(Session); !Att)
                    {
                        return std::unexpected(metaErrToDiag(Att.error()));
                    }
                    if (Inp.PackageName == "std.builtin" || Inp.PackageName == "std.core")
                    {
                        static_cast<void>(DepStore->hydrateWellKnownItems(Session, Session.wellKnownItems()));
                    }
                }
            }

            const hir::TypeId U32Type = hir::TypeTable::builtin(hir::BuiltinType::U32);
            const hir::TypeId I32Type = hir::TypeTable::builtin(hir::BuiltinType::I32);
            const hir::TypeId UsizeType = hir::TypeTable::builtin(hir::BuiltinType::USize);
            const hir::TypeId BoolType = hir::TypeTable::builtin(hir::BuiltinType::Bool);
            const hir::TypeId VoidType = hir::TypeTable::builtin(hir::BuiltinType::Void);
            const hir::TypeId StringType = Session.typeTable().builtinString();
            const hir::TypeId SliceStringType = Session.typeTable().internSlice(StringType, hir::Qualifier::Const);

            std::unordered_map<std::string, hir::DefId> ResolvedDispatchDefs;
            for (const auto& Case : AllUnitCases)
            {
                if (ResolvedDispatchDefs.contains(Case.UnitDispatchSymbol))
                {
                    continue;
                }
                const auto SymIt = RuntimeSymByName.find(Case.UnitDispatchSymbol);
                if (SymIt == RuntimeSymByName.end() || SymIt->second.SymbolKind != "Function")
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, Case.UnitDispatchSymbol, "unit test dispatch symbol missing from pinned package metadata"));
                }
                auto ResolvedDef = OwnerStore->resolveWireEntityRef(Session, SymIt->second.Entity);
                if (!ResolvedDef || !ResolvedDef->valid())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, Case.UnitDispatchSymbol, "failed to resolve unit test dispatch EntityRef"));
                }
                auto FnDetailRes = Session.getFunctionDetail(*ResolvedDef);
                if (!FnDetailRes || *FnDetailRes == nullptr)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, Case.UnitDispatchSymbol, "failed to load unit test dispatch function signature"));
                }
                const auto& Sig = (*FnDetailRes)->Signature.CanonicalSig;
                if (Sig.Abi != hir::AbiKind::Ink || Sig.Params.size() != 1U || Sig.Params[0].Type != U32Type || Sig.ReturnType != VoidType)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, Case.UnitDispatchSymbol, "unit test dispatch signature mismatch; expected func(u32) -> void"));
                }
                ResolvedDispatchDefs.emplace(Case.UnitDispatchSymbol, *ResolvedDef);
            }

            // 4. Register synthetic root module for harness and construct `func main(args: slice[string]) -> i32`.
            auto SynthSrc = HarnessSources.tryAddSource(toUtf8Path(HarnessDir / "harness.ink"), "// synthesized unit test harness\n");
            if (!SynthSrc)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, HarnessPkgName, "failed to register synthetic harness source"));
            }
            auto ModIdRes = Session.registerSourceModule(HarnessPkgName, HarnessPkgName, toUtf8Path(HarnessDir / "harness.ink"), false, *SynthSrc, nullptr);
            if (!ModIdRes)
            {
                return std::unexpected(std::move(ModIdRes.error()));
            }
            const sema::ModuleId HarnessModId = *ModIdRes;
            const auto* SrcMod = Session.getSourceModule(HarnessModId);
            const sema::ScopeId RootScope = Session.nameResolver().createScope({}, HarnessModId, sema::ScopeKind::ModuleRoot, SrcMod->moduleDef());
            const_cast<sema::SourceModuleProvider*>(SrcMod)->setRootScope(RootScope);

            sema::SemDeclHeader MainHdr;
            MainHdr.Kind = sema::SemDeclKind::Function;
            MainHdr.Name = core::NamePool::instance().intern("main");
            MainHdr.Visibility = frontend::ast::VisibilityKind::Public;
            MainHdr.IsSynthesized = true;
            MainHdr.OwnerDef = SrcMod->moduleDef();
            MainHdr.LexicalScope = RootScope;
            MainHdr.Origin.Source = *SynthSrc;
            MainHdr.Origin.KeywordOriginModule = HarnessModId;
            MainHdr.ExpandedOrder = 1U;
            const hir::DefId MainDef = Session.allocateDefId(HarnessModId, MainHdr);
            sema::ScopeBindingEntry MainBind;
            MainBind.Def = MainDef;
            static_cast<void>(Session.nameResolver().declareSymbol(RootScope, MainHdr.Name, MainBind, *SynthSrc, {}));

            const std::array<hir::SemFuncParam, 1U> MainParams{hir::SemFuncParam{SliceStringType}};
            sema::SemFunctionDetail MainDetail;
            MainDetail.Signature.CanonicalSig.Abi = hir::AbiKind::Ink;
            MainDetail.Signature.CanonicalSig.Spelling = frontend::ast::FuncTypeSpelling::Func;
            MainDetail.Signature.CanonicalSig.Params = Session.hirArena().copySlice(std::span<const hir::SemFuncParam>(MainParams));
            MainDetail.Signature.CanonicalSig.ReturnType = I32Type;
            sema::SemParamDetail ArgsParam;
            ArgsParam.Name = core::NamePool::instance().intern("args");
            ArgsParam.Type = SliceStringType;
            MainDetail.Signature.Params.push_back(ArgsParam);
            MainDetail.HasBody = true;
            Session.storeFunctionDetail(MainDef, MainDetail);

            // Build `main(args: slice[string]) -> i32` HIR body:
            //   if (args.len >= 2) {
            //       switch (args[1]) {
            //           case "0": dispatch0(ord0); return 0;
            //           ...
            //       }
            //   }
            //   return 1;
            hir::HirBuilder Builder(Session.hirArena(), Session.typeTable());
            hir::HirFunctionHeader FuncHdr;
            FuncHdr.OwnerDef = MainDef;
            FuncHdr.Signature = MainDetail.Signature.CanonicalSig;
            FuncHdr.Source = *SynthSrc;
            const hir::CleanupScopeId ParamScope = Builder.beginFunction(FuncHdr);
            Builder.setCurrentSource(*SynthSrc, {});

            hir::HirSlotDesc ArgsSlotDesc;
            ArgsSlotDesc.Kind = hir::LocalSlotKind::Param;
            ArgsSlotDesc.Name = ArgsParam.Name;
            ArgsSlotDesc.Type = SliceStringType;
            ArgsSlotDesc.DeclarationScope = ParamScope;
            const hir::LocalSlotId ArgsSlot = Builder.allocateSlot(ArgsSlotDesc);

            const hir::CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope);
            const std::uint32_t PtrBits = static_cast<std::uint32_t>(Graph.EffectiveTarget.Target.pointerByteWidth() * 8U);

            // args.len >= 1
            const std::array<std::uint32_t, 1U> SingleArgMap{0U};
            const hir::HirExpr* ArgsRefForLen = Builder.buildSlotRef(ArgsSlot, SliceStringType, hir::PlaceCategory::ConstPlace, {});
            hir::HirCallDesc LenCallDesc;
            LenCallDesc.Target = hir::HirIntrinsicCallTarget{hir::HirIntrinsicKind::SliceLength, 0U, SliceStringType, nullptr, {}, nullptr};
            const std::array<const hir::HirExpr*, 1U> LenArgs{ArgsRefForLen};
            LenCallDesc.OrderedEvalArgs = LenArgs;
            LenCallDesc.ParamToEvalOrderMap = SingleArgMap;
            LenCallDesc.ResultType = UsizeType;
            const hir::HirExpr* LenExpr = Builder.buildCall(LenCallDesc);
            const hir::ConstValId OneLenConst = Session.constValPool().intern(sema::ComptimeValue::makeUnsignedInt(UsizeType, *core::IntegerBits::fromUnsigned(PtrBits, 1U)));
            const hir::HirExpr* OneLenExpr = Builder.buildConstVal(OneLenConst, UsizeType, hir::PlaceCategory::Rvalue, {});
            const hir::HirExpr* HasArgCond = Builder.buildBinaryArith(hir::HirBinaryOpKind::Ge, LenExpr, OneLenExpr, BoolType, {});

            // Then block: switch (args[0]) { case "<i>": DispatchDef(Ord); return 0; }
            const hir::CleanupScopeId ThenScope = Builder.pushCleanupScope(BodyScope);
            const hir::HirExpr* ArgsRefForIdx = Builder.buildSlotRef(ArgsSlot, SliceStringType, hir::PlaceCategory::ConstPlace, {});
            const hir::ConstValId ZeroIdxConst = Session.constValPool().intern(sema::ComptimeValue::makeUnsignedInt(UsizeType, *core::IntegerBits::fromUnsigned(PtrBits, 0U)));
            const hir::HirExpr* ZeroIdxExpr = Builder.buildConstVal(ZeroIdxConst, UsizeType, hir::PlaceCategory::Rvalue, {});
            const hir::HirExpr* SelectorExpr = Builder.buildArrayOrSliceIndex(ArgsRefForIdx, ZeroIdxExpr, StringType, hir::PlaceCategory::ConstPlace, hir::BoundsCheckMode::Unchecked, hir::PackedAccess::Aligned, {});

            const hir::ConstValId ZeroI32 = Session.constValPool().intern(sema::ComptimeValue::makeSignedInt(I32Type, *core::IntegerBits::fromSigned(32U, 0)));
            const hir::ConstValId OneI32 = Session.constValPool().intern(sema::ComptimeValue::makeSignedInt(I32Type, *core::IntegerBits::fromSigned(32U, 1)));

            std::vector<hir::HirSwitchPattern> AllPatterns(AllUnitCases.size());
            std::vector<hir::HirSwitchArm> SwitchArms;
            SwitchArms.reserve(AllUnitCases.size());

            for (std::size_t Idx = 0U; Idx < AllUnitCases.size(); ++Idx)
            {
                const auto& Case = AllUnitCases[Idx];
                const std::string CaseIdxStr = std::to_string(Idx);
                const hir::ConstValId StrConst = Session.constValPool().intern(sema::ComptimeValue::makeString(StringType, CaseIdxStr));
                AllPatterns[Idx] = hir::HirSwitchPattern{hir::SwitchPatternKind::SingleValue, StrConst, {}};

                const hir::CleanupScopeId ArmScope = Builder.pushCleanupScope(ThenScope);
                const hir::ConstValId OrdConst = Session.constValPool().intern(sema::ComptimeValue::makeUnsignedInt(U32Type, *core::IntegerBits::fromUnsigned(32U, Case.UnitOrdinal)));
                const hir::HirExpr* OrdArg = Builder.buildConstVal(OrdConst, U32Type, hir::PlaceCategory::Rvalue, {});
                const std::array<const hir::HirExpr*, 1U> CallArgs{OrdArg};
                hir::HirCallDesc DispatchCall;
                DispatchCall.Target = hir::HirDirectCallTarget{ResolvedDispatchDefs.at(Case.UnitDispatchSymbol), nullptr, nullptr};
                DispatchCall.OrderedEvalArgs = CallArgs;
                DispatchCall.ParamToEvalOrderMap = SingleArgMap;
                DispatchCall.ResultType = VoidType;
                const hir::HirExpr* CallExpr = Builder.buildCall(DispatchCall);
                const hir::HirStmt* CallStmt = Builder.buildExprStmt(CallExpr, {}, {});
                const hir::HirStmt* RetZero = Builder.buildReturn(ArmScope, Builder.buildConstVal(ZeroI32, I32Type, hir::PlaceCategory::Rvalue, {}), {}, {});
                const std::array<const hir::HirStmt*, 2U> ArmStmts{CallStmt, RetZero};
                const hir::HirBlockStmt* ArmBlock = Builder.buildBlock(ArmScope, ArmStmts, {});
                SwitchArms.push_back(hir::HirSwitchArm{std::span<const hir::HirSwitchPattern>(&AllPatterns[Idx], 1U), ArmBlock});
            }

            const hir::HirStmt* SwitchStmt = Builder.buildSwitch(ThenScope, {}, ThenScope, SelectorExpr, hir::SwitchDomainKind::String, hir::SwitchExhaustiveness::Partial, SwitchArms, nullptr, 1U, {});
            const std::array<const hir::HirStmt*, 1U> ThenStmts{SwitchStmt};
            const hir::HirBlockStmt* ThenBlock = Builder.buildBlock(ThenScope, ThenStmts, {});
            const hir::HirStmt* IfStmt = Builder.buildIf(HasArgCond, {}, ThenBlock, nullptr, {});
            const hir::HirStmt* FallbackRet = Builder.buildReturn(BodyScope, Builder.buildConstVal(OneI32, I32Type, hir::PlaceCategory::Rvalue, {}), {}, {});
            const std::array<const hir::HirStmt*, 2U> RootStmts{IfStmt, FallbackRet};
            const hir::HirBlockStmt* RootBlock = Builder.buildBlock(BodyScope, RootStmts, {});

            hir::MutableHirFuncBody MutableBody = Builder.sealBeforeFlow(RootBlock);
            const hir::HirFuncBody* FinalBody = Builder.finalizeAfterFlow(std::move(MutableBody));
            Session.registerLoweredBody({MainDef}, FinalBody);

            auto HarnessHirMod = std::make_unique<hir::HirModule>(HarnessModId.Index, HarnessPkgName);
            HarnessHirMod->addConcreteFunction(FinalBody);

            const std::array<sema::ModuleId, 1U> HarnessMods{HarnessModId};
            std::vector<std::unique_ptr<hir::HirModule>> HarnessHirList;
            HarnessHirList.push_back(std::move(HarnessHirMod));
            auto CompileOut = sema::SemaDriver::sealSyntheticPackage(Session, HarnessMods, std::move(HarnessHirList));
            if (!CompileOut.Succeeded)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, HarnessPkgName, "reachability failed for synthesized unit-test harness"));
            }

            // 5. Emit object file & .inkmeta for harness, then link executable with ProgramLinker!
            const fs::path HarnessObjPath = HarnessDir / (HarnessPkgName + (Graph.EffectiveTarget.Target.os() == target::TargetOS::Windows ? ".obj" : ".o"));
            const fs::path HarnessMetaPath = HarnessDir / (HarnessPkgName + ".inkmeta");
            const fs::path HarnessExePath = HarnessDir / (HarnessPkgName + (Graph.EffectiveTarget.Target.os() == target::TargetOS::Windows ? ".exe" : ""));

            auto PubRes = inkmeta::PackagePublication::begin(toUtf8Path(HarnessMetaPath), toUtf8Path(HarnessObjPath));
            if (!PubRes)
            {
                return std::unexpected(metaErrToDiag(PubRes.error()));
            }

            codegen::BackendOptions BackOpts;
            BackOpts.Target = Graph.EffectiveTarget.Target;
            BackOpts.NormalizedTriple = Graph.EffectiveTarget.NormalizedTriple;
            BackOpts.OptLevel = PlanOpts.ProfileOptions.OptLevel.value_or(codegen::CodeGenOptLevel::O0);
            BackOpts.DebugInfo = PlanOpts.ProfileOptions.DebugInfo.value_or(codegen::DebugInfoLevel::None);
            BackOpts.RelocModel = PlanOpts.ProfileOptions.RelocModel.value_or(codegen::RelocModelKind::Default);
            BackOpts.CodeModel = PlanOpts.ProfileOptions.CodeModel.value_or(codegen::CodeModelKind::Small);

            codegen::BackendOutputPaths BackPaths;
            BackPaths.ObjectFilePath = toFsPath((*PubRes)->codeArtifactPath());

            sema::TypeKeyEncoder TypeKeys(Session);
            if (!TypeKeys.prepareStableDeclKeys(HarnessMods))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, HarnessPkgName, "failed to prepare stable declaration keys for unit-test harness"));
            }
            sema::SymbolMangler Mangler(Session, TypeKeys);
            auto EmitRes = codegen::emitCheckedPackage(HarnessPkgName, Session, Mangler, CompileOut, BackOpts, BackPaths, &HarnessDiag);
            if (!EmitRes || !EmitRes->Succeeded)
            {
                return std::unexpected(EmitRes ? core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, HarnessPkgName, "failed to emit synthesized unit-test harness object") : std::move(EmitRes.error()));
            }

            inkmeta::InkMetaSerializer Serializer(Session, CompileOut, Mangler);
            auto SerRes = Serializer.emitPackageMetadata(HarnessPkgName, HarnessMods, **PubRes, inkmeta::CompanionArtifactKind::ObjectFile, EmitRes->BuildKey, {}, {}, EmitRes->GeneratedSymbols, EmitRes->RequiredCompilerSupport, {}, *Registry, nullptr);
            if (!SerRes)
            {
                return std::unexpected(metaErrToDiag(SerRes.error()));
            }

            LinkInputs.push_back({HarnessPkgName, toUtf8Path(HarnessMetaPath)});
            driver::ProgramLinkRequest LinkReq;
            LinkReq.Kind = driver::LinkOutputKind::Executable;
            LinkReq.Target = Graph.EffectiveTarget;
            LinkReq.PinnedPackages = Registry.get();
            LinkReq.PreparedSysroot = Graph.Sysroot;
            LinkReq.DebugInfo = BackOpts.DebugInfo;
            LinkReq.OptLevel = BackOpts.OptLevel;
            LinkReq.RelocModel = BackOpts.RelocModel;
            LinkReq.CodeModel = BackOpts.CodeModel;
            LinkReq.ExplicitSysroot = PlanOpts.ExplicitSysroot;
            LinkReq.NativeToolchainPath = PlanOpts.NativeToolchainPath;
            LinkReq.ParticipatingPackages = std::move(LinkInputs);
            LinkReq.LinkerChoice = PlanOpts.LinkerChoice;
            LinkReq.OutputPath = toUtf8Path(HarnessExePath);
            LinkReq.Cancel = PlanOpts.Cancel;

            // Add owner package's native libraries/search dirs if any.
            for (const auto& N : Graph.Nodes)
            {
                for (const auto& Dir : N.Manifest.NativeSearchDirs)
                {
                    LinkReq.NativeSearchDirs.push_back(Dir);
                }
                for (const auto& Lib : N.Manifest.NativeLibraries)
                {
                    LinkReq.NativeLibraries.push_back(Lib);
                }
                for (const auto& Arg : N.Manifest.NativeLinkArgs)
                {
                    LinkReq.ExtraLinkerArgs.push_back(Arg);
                }
            }

            driver::ProgramLinker Linker(Diagnostics);
            auto LinkRes = Linker.linkProgram(LinkReq);
            if (!LinkRes)
            {
                return std::unexpected(std::move(LinkRes.error()));
            }
            if (LinkRes->Status == driver::LinkStatus::Cancelled)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, HarnessPkgName, "unit-test harness link cancelled"));
            }
            return toUtf8Path(HarnessExePath);
        }

        // Compile & link a single standalone executable test file (integration test or doc test) against pinned dependency .inkmetas.
        std::expected<std::string, core::Diagnostic> buildStandaloneTestExecutable(const workspace::WorkspaceGraph& Graph, const workspace::ArtifactCacheStore& Cache, const workspace::BuildPlanOptions& PlanOpts, const std::string& DerivedPkgName, const fs::path& SourceFilePath, const std::vector<std::pair<std::string, std::string>>& DepMetas, const std::vector<std::string>& DirectDepNames, bool NoCore, const frontend::preprocessor::PreprocessorStandardOptions& PreprocOpts, core::DiagnosticEngine& Diagnostics)
        {
            const fs::path OutDir = toFsPath(Cache.cacheRootDir()) / "test-bins" / sanitizePackageSegment(DerivedPkgName);
            std::error_code Ec;
            fs::create_directories(OutDir, Ec);
            if (Ec)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, toUtf8Path(OutDir), "failed to create test output directory: " + Ec.message()));
            }

            const fs::path ExePath = OutDir / (DerivedPkgName + (Graph.EffectiveTarget.Target.os() == target::TargetOS::Windows ? ".exe" : ""));
            const fs::path MetaPath = OutDir / (DerivedPkgName + ".inkmeta");

            driver::DriverCompileRequest Req;
            Req.InputFiles.push_back(SourceFilePath);
            Req.OutputFile = ExePath;
            Req.OutputInkMetaFile = MetaPath;
            Req.PackageName = DerivedPkgName;
            Req.PackageSemVer = "0.0.0";
            Req.BootstrapMode = NoCore ? driver::DriverBootstrapMode::NoCore : driver::DriverBootstrapMode::Normal;
            Req.OutputCrateType = driver::CrateType::Bin;
            Req.HasExplicitCrateType = true;
            Req.EmitKinds.push_back(driver::EmitKind::Link);
            Req.Features = PreprocOpts.FeatureEntries;
            for (const auto& [K, V] : PreprocOpts.ConfigEntries)
            {
                driver::DriverConfigEntry Entry;
                Entry.Key = K;
                if (const auto* B = std::get_if<bool>(&V.Storage))
                {
                    Entry.Value = *B;
                }
                else if (const auto* I = std::get_if<std::int64_t>(&V.Storage))
                {
                    Entry.Value = *I;
                }
                else if (const auto* S = std::get_if<std::string>(&V.Storage))
                {
                    Entry.Value = *S;
                }
                Req.ConfigEntries.push_back(std::move(Entry));
            }
            std::unordered_set<std::string> DirectSet(DirectDepNames.begin(), DirectDepNames.end());
            for (const auto& [PkgName, Path] : DepMetas)
            {
                driver::DriverExternDep Dep;
                Dep.PackageName = PkgName;
                Dep.InkMetaPath = toFsPath(Path);
                Dep.IsDirect = DirectSet.contains(PkgName);
                Req.ExternDeps.push_back(std::move(Dep));
            }
            Req.TargetInput.Triple = Graph.EffectiveTarget.NormalizedTriple;
            Req.OptLevel = PlanOpts.ProfileOptions.OptLevel.value_or(codegen::CodeGenOptLevel::O0);
            Req.DebugInfo = PlanOpts.ProfileOptions.DebugInfo.value_or(codegen::DebugInfoLevel::None);
            Req.RelocModel = PlanOpts.ProfileOptions.RelocModel.value_or(codegen::RelocModelKind::Default);
            Req.CodeModel = PlanOpts.ProfileOptions.CodeModel.value_or(codegen::CodeModelKind::Small);
            if (!PlanOpts.ExplicitSysroot.empty())
            {
                Req.ExplicitSysroot = toFsPath(PlanOpts.ExplicitSysroot);
            }
            else if (Graph.Sysroot.has_value())
            {
                Req.ExplicitSysroot = Graph.Sysroot->RootDir;
            }
            if (PlanOpts.NativeToolchainPath.has_value())
            {
                Req.NativeToolchainPath = toFsPath(*PlanOpts.NativeToolchainPath);
            }
            Req.LinkerChoice = PlanOpts.LinkerChoice;
            Req.Cancel = PlanOpts.Cancel;
            Req.ExecutablePath = PlanOpts.ExecutablePath;
            Req.EnableIncremental = false;

            core::SourceManager LocalSources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine LocalDiag(LocalSources);
            core::ScopedDiagnosticConsumer Sub(LocalDiag, Collector);

            driver::CompilerDriver Driver(LocalSources, LocalDiag);
            auto Exec = Driver.compile(Req);
            if (!Exec.Succeeded)
            {
                for (const auto& D : Collector.takeDiagnostics())
                {
                    Diagnostics.report(D);
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, DerivedPkgName, "failed to compile standalone test executable"));
            }
            return toUtf8Path(ExePath);
        }
    } // namespace

    std::expected<std::vector<UiCaseInput>, core::Diagnostic> buildUiCaseInputsFromGraph(const workspace::WorkspaceGraph& Graph, const workspace::ArtifactCacheStore& Cache, const workspace::BuildPlanOptions& Options)
    {
        std::vector<UiCaseInput> Out;
        for (const auto& Spec : Graph.TestGraphs)
        {
            if (Spec.Kind != workspace::TestGraphKind::CompileFailUi || Spec.Graph == nullptr)
            {
                continue;
            }
            const auto& SubGraph = *Spec.Graph;
            const auto OwnerOpt = SubGraph.findNode(Spec.OwnerPackageName);
            if (!OwnerOpt)
            {
                continue;
            }
            const workspace::PackageNode& Owner = SubGraph.Nodes[*OwnerOpt];
            const auto PreprocOpts = buildNodePreprocOptions(Owner, SubGraph);
            for (const auto& Group : Owner.UiGroups)
            {
                UiCaseInput Case;
                Case.Descriptor.PackageName = Owner.Manifest.Name;
                Case.Descriptor.CanonicalTestName = Owner.Manifest.Name + "::ui::" + Group.PackageName;
                Case.Descriptor.Kind = TestSuiteKind::CompileFailUi;
                if (!Group.SourceFiles.empty())
                {
                    Case.Descriptor.SourcePath = Group.SourceFiles.front();
                }

                Case.Compile.PackageName = Group.PackageName;
                Case.Compile.PackageSemVer = "0.0.0";
                Case.Compile.VerifyDiagnostics = true;
                Case.Compile.EnableIncremental = false;
                Case.Compile.BootstrapMode = Owner.BootstrapMode;
                Case.Compile.TargetInput.Triple = SubGraph.EffectiveTarget.NormalizedTriple;
                if (!Options.ExplicitSysroot.empty())
                {
                    Case.Compile.ExplicitSysroot = toFsPath(Options.ExplicitSysroot);
                }
                else if (SubGraph.Sysroot.has_value())
                {
                    Case.Compile.ExplicitSysroot = SubGraph.Sysroot->RootDir;
                }
                Case.Compile.Features = PreprocOpts.FeatureEntries;
                for (const auto& [K, V] : PreprocOpts.ConfigEntries)
                {
                    driver::DriverConfigEntry Entry;
                    Entry.Key = K;
                    if (const auto* B = std::get_if<bool>(&V.Storage))
                    {
                        Entry.Value = *B;
                    }
                    else if (const auto* I = std::get_if<std::int64_t>(&V.Storage))
                    {
                        Entry.Value = *I;
                    }
                    else if (const auto* S = std::get_if<std::string>(&V.Storage))
                    {
                        Entry.Value = *S;
                    }
                    Case.Compile.ConfigEntries.push_back(std::move(Entry));
                }

                for (const std::string& Src : Group.SourceFiles)
                {
                    Case.Compile.InputFiles.push_back(toFsPath(Src));
                }
                // Directory UI group specifies explicit PackageRoot; single top-level file uses single-file mapping.
                if (Owner.UiRootDir.has_value() && Group.RootDir != *Owner.UiRootDir)
                {
                    Case.Compile.PackageRoot = toFsPath(Group.RootDir);
                }

                // Wire dependency .inkmetas built by the CompileFailUi test graph closure (if present in cache).
                const std::string ProfileDir = SubGraph.EffectiveProfile.Name;
                for (const std::uint32_t DepIdx : SubGraph.TopologicalOrder)
                {
                    const workspace::PackageNode& DepNode = SubGraph.Nodes[DepIdx];
                    const std::string MetaPath = DepNode.PrebuiltInkMetaPath.has_value() ? *DepNode.PrebuiltInkMetaPath : Cache.packageInkMetaPath(DepNode, SubGraph.EffectiveTarget.NormalizedTriple, ProfileDir, false);
                    std::error_code Ec;
                    if (fs::is_regular_file(toFsPath(MetaPath), Ec) && !Ec)
                    {
                        driver::DriverExternDep Ext;
                        Ext.PackageName = DepNode.Manifest.Name;
                        Ext.InkMetaPath = toFsPath(MetaPath);
                        Ext.IsDirect = (DepIdx == *OwnerOpt) || std::ranges::contains(Spec.DirectDepIndices, DepIdx) || std::ranges::contains(Owner.DirectDepIndices, DepIdx);
                        Case.Compile.ExternDeps.push_back(std::move(Ext));
                    }
                }

                Out.push_back(std::move(Case));
            }
        }
        std::sort(Out.begin(), Out.end(), [](const UiCaseInput& A, const UiCaseInput& B)
                  {
                      return A.Descriptor.CanonicalTestName < B.Descriptor.CanonicalTestName;
                  });
        return Out;
    }

    TestRunner::TestRunner(const workspace::WorkspaceGraph& Graph, workspace::ArtifactCacheStore& Cache, core::DiagnosticEngine& Diagnostics, const TestDiscoveryHook& Discovery, const docgen::DocCommentExtractor* Extractor)
        : Graph(Graph),
          Cache(Cache),
          Diagnostics(Diagnostics),
          Discovery(Discovery),
          Extractor(Extractor)
    {
    }

    std::expected<TestRunResult, core::Diagnostic> TestRunner::execute(const TestRunRequest& Request)
    {
        if (auto Ch = precheckTestChannels(Request); !Ch)
        {
            return std::unexpected(std::move(Ch.error()));
        }
        if (Request.RunCompileFailUi && !Request.UiCases.has_value())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, "ink-test --ui", "UI test cases were requested but UI discovery input (UiCases) was not provided"));
        }

        // Track discovered cases, executable launchers, and UI compile requests.
        struct PlannedExecution
        {
                TestCaseDescriptor Descriptor;
                std::string ExecutablePath;
                std::optional<std::string> UnitSelectorArg;
                std::optional<driver::DriverCompileRequest> UiCompileReq;
                bool IsDocTest = false;
                std::optional<DocTestSnippet> DocSnippet;
                std::uint32_t OwnerNodeIndex = 0U;
        };

        std::vector<PlannedExecution> Discovered;
        std::unordered_map<std::string, std::string> BuiltLibMetas;
        std::unordered_map<std::string, std::string> BuiltUnitMetas;

        // Build normal dependency/owner library closure once if Integration, DocTest, or CompileFailUi needs it.
        const bool NeedsNormalLibs = Request.RunIntegration || Request.RunDocTests;
        if (NeedsNormalLibs)
        {
            workspace::BuildPlanOptions LibPlan = Request.BuildOptions;
            LibPlan.CheckOnly = false;
            LibPlan.AllWorkspaceMembers = true;
            core::SourceManager BuildSources;
            core::CollectingDiagnosticConsumer BuildSink;
            core::DiagnosticEngine BuildDiag(BuildSources);
            core::ScopedDiagnosticConsumer SubBuild(BuildDiag, BuildSink);

            workspace::ParallelBuildScheduler Scheduler(Graph, Cache, BuildSources, BuildDiag);
            Scheduler.setSkipFinalLink(true);
            auto LibExec = Scheduler.execute(LibPlan);
            if (!LibExec)
            {
                return std::unexpected(std::move(LibExec.error()));
            }
            for (const auto& Out : LibExec->Outcomes)
            {
                if (!Out.Succeeded)
                {
                    for (const auto& D : BuildSink.takeDiagnostics())
                    {
                        Diagnostics.report(D);
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Out.PackageName, "failed to build library package for testing"));
                }
                if (!Out.IsExecutableRoot && !Out.OutputInkMetaPath.empty())
                {
                    BuiltLibMetas[Out.PackageName] = Out.OutputInkMetaPath;
                }
            }
            // Also include prebuilt-only nodes.
            for (const auto& Node : Graph.Nodes)
            {
                if (Node.PrebuiltInkMetaPath.has_value())
                {
                    BuiltLibMetas.try_emplace(Node.Manifest.Name, *Node.PrebuiltInkMetaPath);
                }
            }
        }

        // 1. UNIT TEST DISCOVERY & BUILD
        struct UnitPkgData
        {
                std::uint32_t OwnerNodeIndex = 0U;
                std::string OwnerPkgName;
                std::string UnitMetaPath;
                std::vector<std::pair<std::string, std::string>> TransitiveMetas;
                std::vector<TestCaseDescriptor> AllCases;
        };
        std::vector<UnitPkgData> UnitPackages;

        if (Request.RunUnit)
        {
            for (const auto& Spec : Graph.TestGraphs)
            {
                if (Spec.Kind != workspace::TestGraphKind::Unit || Spec.Graph == nullptr)
                {
                    continue;
                }
                const auto& UnitSubGraph = *Spec.Graph;
                const auto OwnerSubIdxOpt = UnitSubGraph.findNode(Spec.OwnerPackageName);
                if (!OwnerSubIdxOpt)
                {
                    continue;
                }
                const workspace::PackageNode& Owner = UnitSubGraph.Nodes[*OwnerSubIdxOpt];
                if (Owner.isPrebuilt())
                {
                    continue;
                }
                const std::uint32_t MainOwnerIdx = Graph.findNode(Spec.OwnerPackageName).value_or(0U);

                // Build dependency packages in UnitSubGraph (including dev-deps!) as normal libraries.
                std::vector<std::pair<std::string, std::string>> DepMetas;
                std::unordered_set<std::string> DirectDepNames;
                for (const std::uint32_t DepIdx : Owner.DirectDepIndices)
                {
                    DirectDepNames.insert(UnitSubGraph.Nodes[DepIdx].Manifest.Name);
                }
                for (const std::uint32_t ExtraIdx : Spec.DirectDepIndices)
                {
                    DirectDepNames.insert(UnitSubGraph.Nodes[ExtraIdx].Manifest.Name);
                }

                std::vector<std::uint32_t> NeededDeps;
                for (const std::uint32_t PIdx : UnitSubGraph.TopologicalOrder)
                {
                    if (PIdx == *OwnerSubIdxOpt)
                    {
                        continue;
                    }
                    const auto& DepNode = UnitSubGraph.Nodes[PIdx];
                    if (DepNode.PrebuiltInkMetaPath.has_value())
                    {
                        DepMetas.emplace_back(DepNode.Manifest.Name, *DepNode.PrebuiltInkMetaPath);
                    }
                    else if (const auto It = BuiltLibMetas.find(DepNode.Manifest.Name); It != BuiltLibMetas.end())
                    {
                        DepMetas.emplace_back(DepNode.Manifest.Name, It->second);
                    }
                    else
                    {
                        NeededDeps.push_back(PIdx);
                    }
                }
                if (!NeededDeps.empty())
                {
                    workspace::BuildPlanOptions DepPlan = Request.BuildOptions;
                    DepPlan.CheckOnly = false;
                    DepPlan.AllWorkspaceMembers = false;
                    DepPlan.SelectedPackages.clear();
                    for (const std::uint32_t DIdx : NeededDeps)
                    {
                        DepPlan.SelectedPackages.push_back(UnitSubGraph.Nodes[DIdx].Manifest.Name);
                    }
                    core::SourceManager DepSources;
                    core::CollectingDiagnosticConsumer DepSink;
                    core::DiagnosticEngine DepDiag(DepSources);
                    core::ScopedDiagnosticConsumer SubDep(DepDiag, DepSink);
                    workspace::ParallelBuildScheduler DepSched(UnitSubGraph, Cache, DepSources, DepDiag);
                    DepSched.setSkipFinalLink(true);
                    auto DepExec = DepSched.execute(DepPlan);
                    if (!DepExec)
                    {
                        return std::unexpected(std::move(DepExec.error()));
                    }
                    for (const auto& O : DepExec->Outcomes)
                    {
                        if (!O.Succeeded)
                        {
                            for (const auto& D : DepSink.takeDiagnostics())
                            {
                                Diagnostics.report(D);
                            }
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, O.PackageName, "failed to build unit-test dependency"));
                        }
                        if (!O.IsExecutableRoot && !O.OutputInkMetaPath.empty())
                        {
                            BuiltLibMetas[O.PackageName] = O.OutputInkMetaPath;
                        }
                    }
                    for (const std::uint32_t DIdx : NeededDeps)
                    {
                        const auto& Name = UnitSubGraph.Nodes[DIdx].Manifest.Name;
                        if (const auto It = BuiltLibMetas.find(Name); It != BuiltLibMetas.end())
                        {
                            DepMetas.emplace_back(Name, It->second);
                        }
                    }
                }

                // Now compile the owner package itself with `IsUnitTestBuild = true` (isolated unit-test cache paths!) and capture UnitDiscovery!
                class UnitSink final : public codegen::PackageOutputSink
                {
                    public:
                        explicit UnitSink(const TestDiscoveryHook& Hook)
                            : Hook(Hook)
                        {
                        }

                        bool onTokens(const frontend::tokenizer::TokenizedBuffer&) override
                        {
                            return true;
                        }

                        bool onPreprocessed(const frontend::preprocessor::PreprocessedBuffer&) override
                        {
                            return true;
                        }

                        bool onParsed(const frontend::parser::ParsedUnit&) override
                        {
                            return true;
                        }

                        bool onChecked(sema::SemaSession& Session, const sema::SemaCompileOutput&) override
                        {
                            std::vector<sema::ModuleId> PkgMods;
                            for (std::size_t I = 0U; I < Session.moduleCount(); ++I)
                            {
                                const sema::ModuleId Id{static_cast<std::uint32_t>(I)};
                                if (Session.getSourceModule(Id) != nullptr)
                                {
                                    PkgMods.push_back(Id);
                                }
                            }
                            DiscoveredCases = Hook.discoverUnitTests(Session, PkgMods);
                            return true;
                        }

                        void discardAttempt() noexcept override
                        {
                            DiscoveredCases.clear();
                        }

                        std::vector<TestCaseDescriptor> DiscoveredCases;

                    private:
                        const TestDiscoveryHook& Hook;
                };

                const std::string Triple = UnitSubGraph.EffectiveTarget.NormalizedTriple;
                const std::string ProfileName = UnitSubGraph.EffectiveProfile.Name;
                const fs::path UnitCacheDir = toFsPath(Cache.cacheRootDir()) / "unit-builds" / sanitizePackageSegment(Owner.Manifest.Name);
                std::error_code DirEc;
                fs::create_directories(UnitCacheDir, DirEc);
                const std::string UnitMetaPath = toUtf8Path(UnitCacheDir / (Owner.Manifest.Name + ".unit.inkmeta"));
                const std::string UnitObjPath = toUtf8Path(UnitCacheDir / (Owner.Manifest.Name + (UnitSubGraph.EffectiveTarget.Target.os() == target::TargetOS::Windows ? ".unit.obj" : ".unit.o")));

                core::SourceManager UnitSources;
                core::CollectingDiagnosticConsumer UnitDiagSink;
                core::DiagnosticEngine UnitDiag(UnitSources);
                core::ScopedDiagnosticConsumer SubUnitDiag(UnitDiag, UnitDiagSink);
                frontend::FrontendContext Frontend(UnitSources, UnitDiag);

                UnitSink Sink(Discovery);
                codegen::PackageBuildOptions BuildOpts;
                BuildOpts.PackageName = Owner.Manifest.Name;
                BuildOpts.PackageSemVer = Owner.Manifest.Version.toString();
                BuildOpts.PackageRootDir = Owner.Manifest.RootDir;
                BuildOpts.SourceFilePaths = Owner.SourceFiles;
                for (const auto& SrcFile : buildPackageSourceFiles(Owner))
                {
                    BuildOpts.SourceInputs.push_back({toUtf8Path(SrcFile.PhysicalPath), SrcFile.CanonicalModulePath, SrcFile.IsDirectoryMod});
                }
                BuildOpts.Target = UnitSubGraph.EffectiveTarget.Target;
                BuildOpts.NormalizedTriple = Triple;
                BuildOpts.PreprocOptions = buildNodePreprocOptions(Owner, UnitSubGraph);
                BuildOpts.SessionOptions.CurrentPackageName = Owner.Manifest.Name;
                BuildOpts.SessionOptions.PackageSemVer = Owner.Manifest.Version.toString();
                BuildOpts.SessionOptions.PackageRootDir = Owner.Manifest.RootDir;
                BuildOpts.SessionOptions.IsExecutableRoot = false;
                BuildOpts.SessionOptions.IsUnitTestBuild = true;
                BuildOpts.SessionOptions.Mode = Owner.Manifest.NoCore ? sema::BootstrapMode::NoCore : sema::BootstrapMode::Normal;
                BuildOpts.SessionOptions.ComptimeFileRequest = {Owner.Manifest.ComptimeFileRequest.AllowComptimeAbsIo, Owner.Manifest.ComptimeFileRequest.AllowComptimeOutsideIo};
                for (const auto& [Pkg, Grant] : UnitSubGraph.BuildFileAccess)
                {
                    BuildOpts.SessionOptions.PackageFileAccess.emplace(Pkg, sema::PackageFilePermission{Grant.AllowComptimeAbsIo, Grant.AllowComptimeOutsideIo});
                }
                BuildOpts.SessionOptions.Cancel = Request.BuildOptions.Cancel;
                BuildOpts.Lints = sema::LintRegistry::defaultInstance();
                BuildOpts.EnableIncremental = false;
                BuildOpts.PublishPackage = !Request.ListOnly;
                BuildOpts.IntermediateOutputs = &Sink;
                BuildOpts.DebugInfo = Request.BuildOptions.ProfileOptions.DebugInfo.value_or(codegen::DebugInfoLevel::None);
                BuildOpts.OptLevel = Request.BuildOptions.ProfileOptions.OptLevel.value_or(codegen::CodeGenOptLevel::O0);
                BuildOpts.RelocModel = Request.BuildOptions.ProfileOptions.RelocModel.value_or(codegen::RelocModelKind::Default);
                BuildOpts.CodeModel = Request.BuildOptions.ProfileOptions.CodeModel.value_or(codegen::CodeModelKind::Small);
                BuildOpts.OutputInkMetaPath = UnitMetaPath;
                BuildOpts.OutputCodeArtifactPath = UnitObjPath;
                BuildOpts.BackendOutputs.ObjectFilePath = toFsPath(UnitObjPath);

                if (UnitSubGraph.Sysroot.has_value())
                {
                    for (const auto& [StdName, StdPath] : UnitSubGraph.Sysroot->StdPackages)
                    {
                        BuildOpts.Dependencies.push_back({StdName, toUtf8Path(StdPath), StdName == "std.builtin" || StdName == "std.core"});
                    }
                }
                for (const auto& [DName, DPath] : DepMetas)
                {
                    BuildOpts.Dependencies.push_back({DName, DPath, DirectDepNames.contains(DName)});
                }

                codegen::PackageCompiler Compiler(Frontend);
                auto UnitBuildRes = Compiler.compilePackage(BuildOpts);
                if (!UnitBuildRes.Succeeded)
                {
                    for (const auto& D : UnitDiagSink.takeDiagnostics())
                    {
                        Diagnostics.report(D);
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Owner.Manifest.Name, "failed to compile unit-test package"));
                }

                UnitPkgData PkgData;
                PkgData.OwnerNodeIndex = MainOwnerIdx;
                PkgData.OwnerPkgName = Owner.Manifest.Name;
                PkgData.UnitMetaPath = UnitMetaPath;
                PkgData.TransitiveMetas = std::move(DepMetas);
                PkgData.AllCases = std::move(Sink.DiscoveredCases);

                UnitDiscovery DiscRecord;
                if (UnitBuildRes.PublishedPackage != nullptr)
                {
                    const auto Uuid = UnitBuildRes.PublishedPackage->buildUuid();
                    std::copy(Uuid.begin(), Uuid.end(), DiscRecord.BuildUuid.begin());
                }
                DiscRecord.OrderedCasesDigest = computeCasesDigest(PkgData.AllCases);
                DiscRecord.Cases = PkgData.AllCases;

                for (std::size_t Idx = 0U; Idx < PkgData.AllCases.size(); ++Idx)
                {
                    PlannedExecution Exec;
                    Exec.Descriptor = PkgData.AllCases[Idx];
                    Exec.UnitSelectorArg = std::to_string(Idx);
                    Exec.OwnerNodeIndex = MainOwnerIdx;
                    Discovered.push_back(std::move(Exec));
                }
                UnitPackages.push_back(std::move(PkgData));
            }
        }

        // 2. INTEGRATION TEST DISCOVERY
        if (Request.RunIntegration)
        {
            for (const auto& Spec : Graph.TestGraphs)
            {
                if (Spec.Kind != workspace::TestGraphKind::Integration || Spec.Graph == nullptr)
                {
                    continue;
                }
                const auto MainOwnerIdxOpt = Graph.findNode(Spec.OwnerPackageName);
                if (!MainOwnerIdxOpt)
                {
                    continue;
                }
                const workspace::PackageNode& Owner = Graph.Nodes[*MainOwnerIdxOpt];
                if (!Owner.IntegrationRootDir.has_value())
                {
                    continue;
                }
                const fs::path RootFs = toFsPath(*Owner.IntegrationRootDir);
                for (const std::string& FilePath : Owner.IntegrationSourceFiles)
                {
                    std::error_code Ec;
                    const fs::path Rel = fs::relative(toFsPath(FilePath), RootFs, Ec);
                    std::string RelStr = Ec ? toUtf8Path(toFsPath(FilePath).filename()) : toUtf8Path(Rel);
                    std::replace(RelStr.begin(), RelStr.end(), '\\', '/');

                    PlannedExecution Exec;
                    Exec.Descriptor.PackageName = Owner.Manifest.Name;
                    Exec.Descriptor.CanonicalTestName = Owner.Manifest.Name + "::integration::" + RelStr;
                    Exec.Descriptor.Kind = TestSuiteKind::Integration;
                    Exec.Descriptor.SourcePath = FilePath;
                    Exec.OwnerNodeIndex = *MainOwnerIdxOpt;
                    Discovered.push_back(std::move(Exec));
                }
            }
        }

        // 3. DOC TEST DISCOVERY
        if (Request.RunDocTests)
        {
            for (const auto& Spec : Graph.TestGraphs)
            {
                if (Spec.Kind != workspace::TestGraphKind::DocTest || Spec.Graph == nullptr)
                {
                    continue;
                }
                const auto MainOwnerIdxOpt = Graph.findNode(Spec.OwnerPackageName);
                if (!MainOwnerIdxOpt)
                {
                    continue;
                }
                const workspace::PackageNode& Owner = Graph.Nodes[*MainOwnerIdxOpt];
                if (Owner.isPrebuilt())
                {
                    continue;
                }

                // Check owner package to get SemaSession + SourceManager, then call DocModelBuilder::buildFromSession.
                workspace::PackageCheckRequest CheckReq;
                CheckReq.Node.NodeIndex = *MainOwnerIdxOpt;
                CheckReq.Node.PackageName = Owner.Manifest.Name;
                CheckReq.Node.PackageSemVer = Owner.Manifest.Version.toString();
                CheckReq.Node.PackageRootDir = toFsPath(Owner.Manifest.RootDir);
                CheckReq.Node.SourceFiles = buildPackageSourceFiles(Owner);
                CheckReq.Node.BootstrapMode = Owner.BootstrapMode;
                CheckReq.Node.IsExecutableRoot = false;
                CheckReq.Target = &Graph.EffectiveTarget.Target;
                CheckReq.NormalizedTriple = Graph.EffectiveTarget.NormalizedTriple;
                CheckReq.Preprocessor = buildNodePreprocOptions(Owner, Graph);
                CheckReq.BuildFileAccess = Graph.BuildFileAccess;
                if (Graph.Sysroot.has_value())
                {
                    for (const auto& [StdName, StdPath] : Graph.Sysroot->StdPackages)
                    {
                        CheckReq.ExternalMetadataDeps.push_back({StdName, toUtf8Path(StdPath), StdName == "std.builtin" || StdName == "std.core", std::nullopt});
                    }
                }
                for (const std::uint32_t PIdx : Spec.Graph->TopologicalOrder)
                {
                    const std::string& DName = Spec.Graph->Nodes[PIdx].Manifest.Name;
                    if (DName == Owner.Manifest.Name)
                    {
                        continue;
                    }
                    if (const auto It = BuiltLibMetas.find(DName); It != BuiltLibMetas.end())
                    {
                        CheckReq.ExternalMetadataDeps.push_back({DName, It->second, true, std::nullopt});
                    }
                }

                auto CheckOut = workspace::WorkspaceChecker::checkPackage(CheckReq);
                if (!CheckOut.Succeeded || CheckOut.Snapshot == nullptr)
                {
                    for (const auto& D : CheckOut.Diagnostics)
                    {
                        Diagnostics.report(D);
                    }
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Owner.Manifest.Name, "failed to check package for doc test discovery"));
                }

                const auto& Snap = *CheckOut.Snapshot;
                std::vector<sema::ModuleId> ModIds;
                std::vector<std::vector<core::SourceRange>> PerSrcComments;
                std::vector<docgen::DocSourceInput> DocInputs;

                core::SourceManager TokSources;
                core::CollectingDiagnosticConsumer TokSink;
                core::DiagnosticEngine TokDiag(TokSources);
                core::ScopedDiagnosticConsumer SubTok(TokDiag, TokSink);
                frontend::FrontendContext TokFrontend(TokSources, TokDiag);

                std::unordered_set<std::uint64_t> SeenSrc;
                for (const std::string& MP : Snap.modulePaths())
                {
                    if (auto M = Snap.session().findModuleByPath(MP))
                    {
                        ModIds.push_back(*M);
                        if (const auto* SrcMod = Snap.session().getSourceModule(*M); SrcMod != nullptr && SrcMod->sourceId().valid() && SeenSrc.insert(SrcMod->sourceId().value()).second)
                        {
                            if (const auto Buf = Snap.sourceManager().findSource(SrcMod->sourceId()); Buf != nullptr && Buf->hasSourceText())
                            {
                                if (auto TmpId = TokSources.tryAddSource(std::string(Buf->name()), std::string(Buf->text())))
                                {
                                    frontend::tokenizer::CollectingLineCommentReceiver Rec;
                                    frontend::tokenizer::TokenizeOptions TO;
                                    TO.LineComments = &Rec;
                                    static_cast<void>(frontend::tokenizer::tokenizeSource(TokFrontend, *TmpId, TO));
                                    std::vector<core::SourceRange> Ranges;
                                    for (const auto& C : Rec.comments())
                                    {
                                        Ranges.push_back(C.Span);
                                    }
                                    PerSrcComments.push_back(std::move(Ranges));
                                    DocInputs.push_back(docgen::DocSourceInput{SrcMod->sourceId(), PerSrcComments.back()});
                                }
                            }
                        }
                    }
                }

                std::optional<docgen::DocCommentExtractor> LocalExtractor;
                const docgen::DocCommentExtractor* ActiveExtractor = Extractor;
                if (ActiveExtractor == nullptr)
                {
                    LocalExtractor.emplace(Snap.sourceManager(), DocInputs);
                    ActiveExtractor = &*LocalExtractor;
                }

                docgen::DocModelBuilder DocBuilder(ActiveExtractor);
                docgen::DocBuildOptions DocOpts;
                DocOpts.IncludePrivateItems = true;
                auto DocModelRes = DocBuilder.buildFromSession(const_cast<sema::SemaSession&>(Snap.session()), ModIds, DocOpts);
                if (!DocModelRes)
                {
                    return std::unexpected(std::move(DocModelRes.error()));
                }
                if (!DocModelRes->UnverifiedItems.empty() && Extractor != nullptr)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::ToolDocCheckIncomplete>({}, Owner.Manifest.Name, "doc comment body unavailable during doc test extraction"));
                }

                auto SnippetsRes = extractDocTestSnippets(*DocModelRes, &Snap.sourceManager());
                if (!SnippetsRes)
                {
                    return std::unexpected(std::move(SnippetsRes.error()));
                }
                for (auto& Snip : *SnippetsRes)
                {
                    PlannedExecution Exec;
                    Exec.Descriptor.PackageName = Owner.Manifest.Name;
                    Exec.Descriptor.CanonicalTestName = Snip.CanonicalTestName;
                    Exec.Descriptor.Kind = TestSuiteKind::DocTest;
                    Exec.Descriptor.SourcePath = Snip.SourcePath;
                    Exec.Descriptor.OriginalLines = Snip.OriginalLines;
                    Exec.IsDocTest = true;
                    Exec.DocSnippet = std::move(Snip);
                    Exec.OwnerNodeIndex = *MainOwnerIdxOpt;
                    Discovered.push_back(std::move(Exec));
                }
            }
        }

        // 4. COMPILE-FAIL UI DISCOVERY
        if (Request.RunCompileFailUi && Request.UiCases.has_value())
        {
            for (const auto& Ui : *Request.UiCases)
            {
                PlannedExecution Exec;
                Exec.Descriptor = Ui.Descriptor;
                Exec.Descriptor.Kind = TestSuiteKind::CompileFailUi;
                Exec.UiCompileReq = Ui.Compile;
                Discovered.push_back(std::move(Exec));
            }
        }

        // Sort discovered cases deterministically by CanonicalTestName.
        std::sort(Discovered.begin(), Discovered.end(), [](const PlannedExecution& A, const PlannedExecution& B)
                  {
                      return A.Descriptor.CanonicalTestName < B.Descriptor.CanonicalTestName;
                  });

        // 5. BIND AND VALIDATE `[test.cases.*]` POLICIES BEFORE APPLYING NAME FILTERS!
        std::unordered_map<std::string, std::vector<std::size_t>> IndicesByCanonicalName;
        for (std::size_t I = 0U; I < Discovered.size(); ++I)
        {
            IndicesByCanonicalName[Discovered[I].Descriptor.CanonicalTestName].push_back(I);
        }

        for (const std::uint32_t SelIdx : Graph.SelectedRootIndices)
        {
            const workspace::PackageNode& Node = Graph.Nodes[SelIdx];
            for (const auto& [KeyName, Policy] : Node.Manifest.TestCasePolicies)
            {
                std::optional<workspace::TestGraphKind> PolicyKind;
                if (!workspace::isValidCanonicalTestName(KeyName, &PolicyKind) || !PolicyKind.has_value())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Node.Manifest.ManifestPath, "invalid [test.cases] key '" + KeyName + "'"));
                }
                if (!suiteEnabledForKind(Request, *PolicyKind))
                {
                    continue;
                }
                if (*PolicyKind == workspace::TestGraphKind::CompileFailUi && Policy.ExpectTrap)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Node.Manifest.ManifestPath, "expect-trap = true is invalid on compile-fail UI test '" + KeyName + "'"));
                }
                const auto It = IndicesByCanonicalName.find(KeyName);
                if (It == IndicesByCanonicalName.end() || It->second.empty())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Node.Manifest.ManifestPath, "unknown test case in [test.cases]: '" + KeyName + "'"));
                }
                if (It->second.size() > 1U)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Node.Manifest.ManifestPath, "ambiguous test case in [test.cases]: '" + KeyName + "'"));
                }
                auto& Desc = Discovered[It->second.front()].Descriptor;
                Desc.Ignored = Policy.Ignored;
                Desc.ExpectTrap = Policy.ExpectTrap;
            }
        }

        // 6. FILTER BY NAME AND IGNORED POLICY
        std::vector<PlannedExecution> Selected;
        for (auto& Item : Discovered)
        {
            if (!matchesFilters(Item.Descriptor.CanonicalTestName, Request.Filters, Request.ExactFilter))
            {
                continue;
            }
            if (Request.OnlyIgnored && !Item.Descriptor.Ignored)
            {
                continue;
            }
            if (!Request.OnlyIgnored && !Request.IncludeIgnored && Item.Descriptor.Ignored)
            {
                continue;
            }
            Selected.push_back(std::move(Item));
        }

        TestRunResult Result;
        if (Request.ListOnly)
        {
            Result.Outcomes.reserve(Selected.size());
            for (const auto& Item : Selected)
            {
                TestCaseOutcome O;
                O.Descriptor = Item.Descriptor;
                O.Status = TestStatus::Passed;
                Result.Outcomes.push_back(std::move(O));
            }
            return Result;
        }

        // 7. COMPILE & LINK HARNESSES / STANDALONE TEST EXECUTABLES
        // Build unit-test harness once per unit-test package that has at least 1 selected unit case.
        std::unordered_map<std::string, std::string> HarnessExeByOwnerPkg;
        for (const auto& UPkg : UnitPackages)
        {
            const bool HasSelected = std::ranges::any_of(Selected, [&](const PlannedExecution& E)
                                                         {
                                                             return E.Descriptor.Kind == TestSuiteKind::Unit && E.Descriptor.PackageName == UPkg.OwnerPkgName;
                                                         });
            if (!HasSelected)
            {
                continue;
            }
            auto ExeRes = buildUnitTestHarness(Graph, Cache, Request.BuildOptions, UPkg.OwnerPkgName, UPkg.UnitMetaPath, UPkg.TransitiveMetas, UPkg.AllCases, Diagnostics);
            if (!ExeRes)
            {
                return std::unexpected(std::move(ExeRes.error()));
            }
            HarnessExeByOwnerPkg.emplace(UPkg.OwnerPkgName, std::move(*ExeRes));
        }

        // Reserve all existing package names so derived test package names never collide.
        std::unordered_set<std::string> ReservedPkgNames;
        for (const auto& N : Graph.Nodes)
        {
            ReservedPkgNames.insert(N.Manifest.Name);
        }

        // Prepare executable paths for selected Unit, Integration, and DocTest cases.
        for (auto& Item : Selected)
        {
            if (Item.Descriptor.Kind == TestSuiteKind::Unit)
            {
                Item.ExecutablePath = HarnessExeByOwnerPkg.at(Item.Descriptor.PackageName);
            }
            else if (Item.Descriptor.Kind == TestSuiteKind::Integration || Item.Descriptor.Kind == TestSuiteKind::DocTest)
            {
                const workspace::PackageNode& Owner = Graph.Nodes[Item.OwnerNodeIndex];
                const auto NameHash = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Item.Descriptor.CanonicalTestName.data()), Item.Descriptor.CanonicalTestName.size()));
                const std::string DerivedPkg = deriveUniquePackageName("__ink_t_" + core::toLowerHex(std::span<const std::uint8_t>(NameHash.data(), 8U)), ReservedPkgNames);

                std::vector<std::pair<std::string, std::string>> DepMetas;
                std::vector<std::string> DirectDeps;
                DirectDeps.push_back(Owner.Manifest.Name);
                for (const auto& [Name, Path] : BuiltLibMetas)
                {
                    DepMetas.emplace_back(Name, Path);
                }
                for (const auto& Spec : Graph.TestGraphs)
                {
                    if (Spec.OwnerPackageName == Owner.Manifest.Name && Spec.Graph != nullptr && ((Item.Descriptor.Kind == TestSuiteKind::Integration && Spec.Kind == workspace::TestGraphKind::Integration) || (Item.Descriptor.Kind == TestSuiteKind::DocTest && Spec.Kind == workspace::TestGraphKind::DocTest)))
                    {
                        for (const std::uint32_t ExtraIdx : Spec.DirectDepIndices)
                        {
                            DirectDeps.push_back(Spec.Graph->Nodes[ExtraIdx].Manifest.Name);
                        }
                    }
                }

                fs::path SourcePathFs;
                if (Item.Descriptor.Kind == TestSuiteKind::Integration)
                {
                    SourcePathFs = toFsPath(Item.Descriptor.SourcePath);
                }
                else
                {
                    const fs::path DocSrcDir = toFsPath(Cache.cacheRootDir()) / "test-doctests";
                    std::error_code DirEc;
                    fs::create_directories(DocSrcDir, DirEc);
                    SourcePathFs = DocSrcDir / (DerivedPkg + ".ink");
                    std::ofstream Out(SourcePathFs, std::ios::binary | std::ios::trunc);
                    Out << Item.DocSnippet->SynthesizedSource;
                }

                auto ExeRes = buildStandaloneTestExecutable(Graph, Cache, Request.BuildOptions, DerivedPkg, SourcePathFs, DepMetas, DirectDeps, Owner.Manifest.NoCore, buildNodePreprocOptions(Owner, Graph), Diagnostics);
                if (!ExeRes)
                {
                    return std::unexpected(std::move(ExeRes.error()));
                }
                Item.ExecutablePath = std::move(*ExeRes);
            }
        }

        // 8. EXECUTE SELECTED CASES (CompileFailUi ALWAYS runs even under --no-run; process cases skip execution under --no-run)
        Result.Outcomes.resize(Selected.size());
        std::vector<bool> Committed(Selected.size(), false);
        std::atomic<std::size_t> NextIndex{0U};
        std::atomic<bool> CancelFlag{false};
        const bool InheritStdout = Request.NoCapture && !Request.StdoutCapturePath.has_value();
        const bool InheritStderr = Request.NoCapture && !Request.StderrCapturePath.has_value();

        const std::uint32_t ThreadCount = Request.TestThreads > 0U ? Request.TestThreads : std::max<std::uint32_t>(1U, std::min<std::uint32_t>(4U, std::thread::hardware_concurrency()));
        const std::uint32_t Workers = std::min<std::uint32_t>(ThreadCount, static_cast<std::uint32_t>(std::max<std::size_t>(1U, Selected.size())));

        auto RunOne = [&](std::size_t Idx)
        {
            const auto& Item = Selected[Idx];
            TestCaseOutcome Out;
            Out.Descriptor = Item.Descriptor;
            const auto Start = std::chrono::steady_clock::now();

            if (Item.Descriptor.Kind == TestSuiteKind::CompileFailUi)
            {
                core::SourceManager UiSources;
                core::CollectingDiagnosticConsumer UiSink;
                core::DiagnosticEngine UiDiag(UiSources);
                core::ScopedDiagnosticConsumer SubUi(UiDiag, UiSink);
                driver::CompilerDriver Driver(UiSources, UiDiag);
                auto Res = Driver.compile(*Item.UiCompileReq);
                if (Res.Succeeded)
                {
                    Out.Status = TestStatus::Passed;
                }
                else
                {
                    Out.Status = TestStatus::Failed;
                    std::ostringstream Msg;
                    for (const auto& D : UiSink.takeDiagnostics())
                    {
                        if (!Msg.str().empty())
                        {
                            Msg << "; ";
                        }
                        Msg << core::diagnosticCode(D.Kind) << ": " << core::formatDiagnosticMessage(D).Message;
                    }
                    Out.FailureSummary = Msg.str().empty() ? "UI diagnostic verification failed" : Msg.str();
                }
            }
            else if (Request.CompileOnly)
            {
                Out.Status = TestStatus::Passed;
            }
            else
            {
                std::vector<std::string> Argv;
                if (Request.ExternalRunnerPrefix.has_value() && !Request.ExternalRunnerPrefix->empty())
                {
                    Argv = splitRunnerPrefix(*Request.ExternalRunnerPrefix);
                }
                Argv.push_back(Item.ExecutablePath);
                if (Item.UnitSelectorArg.has_value())
                {
                    Argv.push_back(*Item.UnitSelectorArg);
                }
                for (const auto& HArg : Request.HarnessArgs)
                {
                    Argv.push_back(HArg);
                }

                const auto Child = runTestChildProcess(Argv, Request.TimeoutMillis, InheritStdout, InheritStderr);
                evaluateChildOutcome(Child, Item.Descriptor, Out);
            }

            const auto End = std::chrono::steady_clock::now();
            Out.DurationMicros = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(End - Start).count());

            const bool Failed = (Out.Status != TestStatus::Passed && Out.Status != TestStatus::Skipped);
            Result.Outcomes[Idx] = std::move(Out);
            Committed[Idx] = true;
            if (Failed && Request.FailFast)
            {
                CancelFlag.store(true, std::memory_order_release);
            }
        };

        if (Workers <= 1U)
        {
            for (std::size_t I = 0U; I < Selected.size(); ++I)
            {
                if (CancelFlag.load(std::memory_order_acquire) || Request.BuildOptions.Cancel.isCancelled())
                {
                    Result.Cancelled = true;
                    break;
                }
                RunOne(I);
            }
        }
        else
        {
            std::vector<std::thread> Pool;
            Pool.reserve(Workers);
            for (std::uint32_t W = 0U; W < Workers; ++W)
            {
                Pool.emplace_back([&]()
                                  {
                                      while (true)
                                      {
                                          if (CancelFlag.load(std::memory_order_acquire) || Request.BuildOptions.Cancel.isCancelled())
                                          {
                                              return;
                                          }
                                          const std::size_t Idx = NextIndex.fetch_add(1U, std::memory_order_relaxed);
                                          if (Idx >= Selected.size())
                                          {
                                              return;
                                          }
                                          RunOne(Idx);
                                      }
                                  });
            }
            for (auto& T : Pool)
            {
                if (T.joinable())
                {
                    T.join();
                }
            }
            if (CancelFlag.load(std::memory_order_acquire) || Request.BuildOptions.Cancel.isCancelled())
            {
                Result.Cancelled = true;
            }
        }

        // Compact Result.Outcomes to only committed cases (preserving discovery order; unrun cases under cancel are never marked Passed!).
        std::vector<TestCaseOutcome> FinalOutcomes;
        FinalOutcomes.reserve(Selected.size());
        for (std::size_t I = 0U; I < Selected.size(); ++I)
        {
            if (Committed[I])
            {
                FinalOutcomes.push_back(std::move(Result.Outcomes[I]));
            }
        }
        Result.Outcomes = std::move(FinalOutcomes);

        // Write per-case captured stdout/stderr in discovery order when explicit capture paths were requested.
        if (Request.StdoutCapturePath.has_value() && !Request.StdoutCapturePath->empty())
        {
            const fs::path P = toFsPath(*Request.StdoutCapturePath);
            if (P.has_parent_path())
            {
                std::error_code CapEc;
                fs::create_directories(P.parent_path(), CapEc);
            }
            std::ofstream Out(P, std::ios::binary | std::ios::trunc);
            for (const auto& O : Result.Outcomes)
            {
                if (!O.CapturedStdout.empty())
                {
                    Out.write(O.CapturedStdout.data(), static_cast<std::streamsize>(O.CapturedStdout.size()));
                }
            }
        }
        if (Request.StderrCapturePath.has_value() && !Request.StderrCapturePath->empty())
        {
            const fs::path P = toFsPath(*Request.StderrCapturePath);
            if (P.has_parent_path())
            {
                std::error_code CapEc;
                fs::create_directories(P.parent_path(), CapEc);
            }
            std::ofstream Out(P, std::ios::binary | std::ios::trunc);
            for (const auto& O : Result.Outcomes)
            {
                if (!O.CapturedStderr.empty())
                {
                    Out.write(O.CapturedStderr.data(), static_cast<std::streamsize>(O.CapturedStderr.size()));
                }
            }
        }

        return Result;
    }
} // namespace ink::toolchain::testing
