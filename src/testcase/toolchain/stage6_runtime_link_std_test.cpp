#include "../diagnostic_coverage.h"
#include "../process.h"

#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/driver/native_toolchain.h"
#include "ink/toolchain/driver/program_linker.h"
#include "ink/hir/hir_expr.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <gtest/gtest.h>
#include <llvm/Support/JSON.h>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ink::toolchain::test
{
    namespace
    {
        namespace fs = std::filesystem;
        using ink::test::pathString;
        using ink::test::ProcessResult;
        using ink::test::runProcess;
        using ink::test::TemporaryDirectory;

        void writeFile(const fs::path& Path, std::string_view Content)
        {
            std::error_code Ec;
            fs::create_directories(Path.parent_path(), Ec);
            ASSERT_FALSE(Ec);
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
            ASSERT_TRUE(Out);
        }

        std::string readFile(const fs::path& Path)
        {
            std::ifstream In(Path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
        }

        const fs::path& inkcExe()
        {
            static const fs::path Path = INK_TEST_INKC_EXE;
            return Path;
        }

        const fs::path& inkLinkExe()
        {
            static const fs::path Path = INK_TEST_INK_LINK_EXE;
            return Path;
        }

        const fs::path& inkStdBuildExe()
        {
            static const fs::path Path = INK_TEST_INK_STD_BUILD_EXE;
            return Path;
        }

        const fs::path& inkRuntimeLib()
        {
            static const fs::path Path = INK_TEST_INK_RUNTIME_LIB;
            return Path;
        }

        const fs::path& stdManifestPath()
        {
            static const fs::path Path = INK_TEST_STD_MANIFEST;
            return Path;
        }

        std::string defaultLinkerFlag()
        {
#if defined(INK_TEST_LLD_ENABLED) && INK_TEST_LLD_ENABLED
            return "--linker=lld";
#else
            return "--linker=system";
#endif
        }

        struct TrapRunResult
        {
                bool Launched = false;
                bool Exited = false;
                int ExitCode = -1;
                bool GotTrapPacket = false;
                std::uint32_t TrapCode = 0xFFFF'FFFFU;
        };

        TrapRunResult runWithTrapPipe(const fs::path& Exe, const std::vector<std::string>& Args)
        {
            TrapRunResult Res;
#if defined(_WIN32)
            SECURITY_ATTRIBUTES Sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
            HANDLE ReadPipe = INVALID_HANDLE_VALUE;
            HANDLE WritePipe = INVALID_HANDLE_VALUE;
            if (!CreatePipe(&ReadPipe, &WritePipe, &Sa, 0U))
            {
                return Res;
            }
            SetHandleInformation(ReadPipe, HANDLE_FLAG_INHERIT, 0U);
            const std::wstring HandleStr = std::to_wstring(reinterpret_cast<std::uintptr_t>(WritePipe));
            SetEnvironmentVariableW(L"INK_TEST_EVENT_HANDLE", HandleStr.c_str());

            auto Cmd = ink::test::quoteArgument(Exe.native());
            for (const auto& Arg : Args)
            {
                const auto Wide = core::wideFromUtf8(Arg);
                if (!Wide)
                {
                    SetEnvironmentVariableW(L"INK_TEST_EVENT_HANDLE", nullptr);
                    CloseHandle(ReadPipe);
                    CloseHandle(WritePipe);
                    return Res;
                }
                Cmd += L" " + ink::test::quoteArgument(*Wide);
            }
            STARTUPINFOW Si{};
            Si.cb = sizeof(Si);
            PROCESS_INFORMATION Pi{};
            const BOOL Ok = CreateProcessW(Exe.c_str(), Cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &Si, &Pi);
            SetEnvironmentVariableW(L"INK_TEST_EVENT_HANDLE", nullptr);
            CloseHandle(WritePipe);
            if (!Ok)
            {
                CloseHandle(ReadPipe);
                return Res;
            }
            Res.Launched = true;
            CloseHandle(Pi.hThread);
            WaitForSingleObject(Pi.hProcess, 15000U);
            DWORD Code = 0U;
            if (GetExitCodeProcess(Pi.hProcess, &Code))
            {
                Res.Exited = true;
                Res.ExitCode = static_cast<int>(Code);
            }
            CloseHandle(Pi.hProcess);

            std::uint8_t Buf[16]{};
            DWORD ReadBytes = 0U;
            if (ReadFile(ReadPipe, Buf, sizeof(Buf), &ReadBytes, nullptr) && ReadBytes >= 8U && std::memcmp(Buf, "TRAP", 4U) == 0)
            {
                Res.GotTrapPacket = true;
                Res.TrapCode = static_cast<std::uint32_t>(Buf[4]) | (static_cast<std::uint32_t>(Buf[5]) << 8U) | (static_cast<std::uint32_t>(Buf[6]) << 16U) | (static_cast<std::uint32_t>(Buf[7]) << 24U);
            }
            CloseHandle(ReadPipe);
#else
            int PipeFd[2]{-1, -1};
            if (pipe(PipeFd) != 0)
            {
                return Res;
            }
            const pid_t Pid = fork();
            if (Pid == 0)
            {
                close(PipeFd[0]);
                const std::string FdStr = std::to_string(PipeFd[1]);
                setenv("INK_TEST_EVENT_FD", FdStr.c_str(), 1);
                std::vector<char*> Argv{const_cast<char*>(Exe.c_str())};
                for (const auto& Arg : Args)
                {
                    Argv.push_back(const_cast<char*>(Arg.c_str()));
                }
                Argv.push_back(nullptr);
                execv(Exe.c_str(), Argv.data());
                _exit(127);
            }
            close(PipeFd[1]);
            if (Pid < 0)
            {
                close(PipeFd[0]);
                return Res;
            }
            Res.Launched = true;
            int Status = 0;
            waitpid(Pid, &Status, 0);
            if (WIFEXITED(Status))
            {
                Res.Exited = true;
                Res.ExitCode = WEXITSTATUS(Status);
            }
            std::uint8_t Buf[16]{};
            const ssize_t ReadBytes = read(PipeFd[0], Buf, sizeof(Buf));
            if (ReadBytes >= 8 && std::memcmp(Buf, "TRAP", 4U) == 0)
            {
                Res.GotTrapPacket = true;
                Res.TrapCode = static_cast<std::uint32_t>(Buf[4]) | (static_cast<std::uint32_t>(Buf[5]) << 8U) | (static_cast<std::uint32_t>(Buf[6]) << 16U) | (static_cast<std::uint32_t>(Buf[7]) << 24U);
            }
            close(PipeFd[0]);
#endif
            return Res;
        }

        // Shared clean-bootstrapped 25-package sysroot fixture built once per test binary invocation.
        class Stage6SysrootFixture : public ::testing::Test
        {
            protected:
                static void SetUpTestSuite()
                {
                    SharedTemp = new TemporaryDirectory();
                    ASSERT_FALSE(SharedTemp->path().empty());
                    SysrootDir = SharedTemp->path() / "sysroot";
                    const auto Res = runProcess(inkStdBuildExe(), {"--manifest", pathString(stdManifestPath()), "--sysroot-out", pathString(SysrootDir), "--runtime-lib", pathString(inkRuntimeLib())}, 120000U);
                    ASSERT_TRUE(Res.Launched) << Res.Stderr;
                    ASSERT_TRUE(Res.Exited) << Res.Stderr;
                    ASSERT_EQ(Res.ExitCode, core::ToolExitCode::Success) << "stdout:\n"
                                                                         << Res.Stdout << "\nstderr:\n"
                                                                         << Res.Stderr;
                    HostTriple = driver::TargetSpecResolver::hostDefaultTriple();
                    MetaDir = SysrootDir / HostTriple / "meta";
                    ASSERT_TRUE(fs::exists(SysrootDir / HostTriple / "delivery_manifest.json"));
                }

                static void TearDownTestSuite()
                {
                    delete SharedTemp;
                    SharedTemp = nullptr;
                }

                static std::vector<std::string> stdDepFlags(const std::vector<std::string>& Packages)
                {
                    std::unordered_map<std::string, std::vector<std::string>> DirectDeps;
                    if (auto Parsed = llvm::json::parse(readFile(stdManifestPath())); static_cast<bool>(Parsed))
                    {
                        if (const auto* Root = Parsed->getAsObject())
                        {
                            if (const auto* Pkgs = Root->getArray("packages"))
                            {
                                for (const auto& Entry : *Pkgs)
                                {
                                    const auto* Obj = Entry.getAsObject();
                                    if (Obj == nullptr)
                                    {
                                        continue;
                                    }
                                    const auto Name = Obj->getString("name");
                                    if (!Name.has_value())
                                    {
                                        continue;
                                    }
                                    auto& Deps = DirectDeps[Name->str()];
                                    if (const auto* Arr = Obj->getArray("directDependencies"))
                                    {
                                        for (const auto& Dep : *Arr)
                                        {
                                            if (const auto DepName = Dep.getAsString(); DepName.has_value())
                                            {
                                                Deps.push_back(DepName->str());
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    std::unordered_set<std::string> Seen;
                    std::vector<std::string> Ordered;
                    auto Visit = [&](auto&& Self, const std::string& Pkg) -> void
                    {
                        if (Pkg == "std.builtin" || Pkg == "std.core" || !Seen.insert(Pkg).second)
                        {
                            return;
                        }
                        if (const auto It = DirectDeps.find(Pkg); It != DirectDeps.end())
                        {
                            for (const auto& Dep : It->second)
                            {
                                Self(Self, Dep);
                            }
                        }
                        Ordered.push_back(Pkg);
                    };
                    for (const auto& Pkg : Packages)
                    {
                        Visit(Visit, Pkg);
                    }
                    std::vector<std::string> Flags;
                    Flags.reserve(Ordered.size());
                    for (const auto& Pkg : Ordered)
                    {
                        Flags.push_back("--extern=" + Pkg + "=" + pathString(MetaDir / (Pkg + ".inkmeta")));
                    }
                    return Flags;
                }

                static void checkNativePackages(const std::vector<std::string>& Packages, int Expected, std::string_view Program)
                {
                    TemporaryDirectory Temp;
                    ASSERT_FALSE(Temp.path().empty());
                    const auto Example = Temp.path() / "example.ink";
                    const auto Exe = Temp.path() / "example.exe";
                    writeFile(Example, std::string(Program));
                    std::vector<std::string> Args = {pathString(Example), "--sysroot", pathString(SysrootDir), "--crate-type=bin", "--emit=link", defaultLinkerFlag(), "-o", pathString(Exe)};
                    const auto Externs = stdDepFlags(Packages);
                    Args.insert(Args.end(), Externs.begin(), Externs.end());
                    const auto Link = runProcess(inkcExe(), Args, 90000U);
                    ASSERT_TRUE(Link.Launched && Link.Exited);
                    ASSERT_EQ(Link.ExitCode, core::ToolExitCode::Success) << "stdout:\n"
                                                                          << Link.Stdout << "\nstderr:\n"
                                                                          << Link.Stderr;
                    const auto Run = runProcess(Exe, {}, 30000U);
                    ASSERT_TRUE(Run.Launched && Run.Exited) << "stdout:\n"
                                                            << Run.Stdout << "\nstderr:\n"
                                                            << Run.Stderr;
                    EXPECT_EQ(Run.ExitCode, Expected) << "stdout:\n"
                                                      << Run.Stdout << "\nstderr:\n"
                                                      << Run.Stderr;
                }

                static void checkNativeExample(const std::string& Package, int Expected, std::string_view Program)
                {
                    checkNativePackages({Package}, Expected, Program);
                }

                static TemporaryDirectory* SharedTemp;
                static fs::path SysrootDir;
                static fs::path MetaDir;
                static std::string HostTriple;
        };

        TemporaryDirectory* Stage6SysrootFixture::SharedTemp = nullptr;
        fs::path Stage6SysrootFixture::SysrootDir{};
        fs::path Stage6SysrootFixture::MetaDir{};
        std::string Stage6SysrootFixture::HostTriple{};
    } // namespace

    // Compiling a real collections package rejects borrowed views and escaping the private element-transfer function.
    TEST(Stage6StdBuildTest, RejectsUnprovenPrivateBufferTransfers)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto StdInput = Temp.path() / "std";
        std::error_code Ec;
        fs::copy(stdManifestPath().parent_path(), StdInput, fs::copy_options::recursive, Ec);
        ASSERT_FALSE(Ec) << Ec.message();
        const auto Module = StdInput / "collections" / "mod.ink";
        const auto Original = readFile(Module);
        ASSERT_FALSE(Original.empty());
        const auto Build = [&](std::string_view Function)
        {
            writeFile(Module, Original + "\n" + std::string(Function) + "\n");
            return runProcess(inkStdBuildExe(), {"--manifest", pathString(StdInput / stdManifestPath().filename()), "--sysroot-out", pathString(Temp.path() / "sysroot"), "--runtime-lib", pathString(inkRuntimeLib()), "--error-format=json"}, 120000U);
        };
        const auto Owned = Build("public func good() -> i32 { const buf = allocBuffer[i32](1); _ = new[buf.asMutPtr()] i32(3); const i = __ink_take_buffer_element[i32](buf, 0); freeBuffer[i32](buf); return i; }");
        ASSERT_EQ(Owned.ExitCode, core::ToolExitCode::Success) << Owned.Stderr;
        constexpr std::string_view Rejected[] = {
            "public func badView(x: mut_slice[i32]) -> i32 { return __ink_take_buffer_element[i32](x, 0); }",
            "public func badCast(x: *u8) -> i32 { return __ink_take_buffer_element[i32](mut_slice[i32].fromRawParts(ptrCast[*i32](x), 1), 0); }",
            "public func badFunc() -> void { const x: func_ptr(mut_slice[i32], usize) -> i32 = __ink_take_buffer_element[i32]; _ = x; }",
            "public func badFreed() -> i32 { const a = allocBuffer[i32](2); freeBuffer[i32](a); return __ink_take_buffer_element[i32](a, 0); }",
            "public func badAliased() -> i32 { var a = allocBuffer[i32](2); const b = addrOf(a); _ = b; return __ink_take_buffer_element[i32](a, 0); }",
            "public func badMerged(flag: bool, v: mut_slice[i32]) -> i32 { var a = allocBuffer[i32](2); if (flag) { a = v; } return __ink_take_buffer_element[i32](a, 0); }",
            "public func badTrunc() -> i32 { var a = allocBuffer[i32](2); return __ink_take_buffer_element[i32](a[0..1], 0); }",
            R"ink(
#[noncopyable]
private struct BorrowedBuffer {
    private var buf: mut_slice[i32];
    public func __construct__(&self, view: mut_slice[i32]) -> void { self.buf = view; }
    public func bad(&self) -> i32 { return __ink_take_buffer_element[i32](self.buf, 0); }
}
public func attempt(view: mut_slice[i32]) -> i32 { var x = BorrowedBuffer(view); return x.bad(); }
)ink",
        };
        for (auto Function : Rejected)
        {
            SCOPED_TRACE(Function);
            const auto Result = Build(Function);
            ASSERT_TRUE(Result.Exited);
            ASSERT_NE(Result.ExitCode, core::ToolExitCode::Success);
            ASSERT_TRUE(Result.Stderr.contains("INK-S0827")) << Result.Stderr;
        }
        ink::test::detail::recordDiagnostic(core::DiagnosticKind::SemaInvalidBufferTakeSource);
    }

    // Verify std.concurrency uses typed atomic intrinsics, direct C mutex linkImports, and matching MemoryOrder/ContractAssertion definitions without raw u16 operation codes.
    TEST(Stage6StdBuildTest, ConcurrencyOperationCodesMatchHir)
    {
        const auto Source = readFile(stdManifestPath().parent_path() / "concurrency" / "mod.ink");
        ASSERT_FALSE(Source.empty());
        for (const auto* ExpectedDecl : {"__ink_atomic_load", "__ink_atomic_store", "__ink_atomic_exchange", "__ink_atomic_compare_exchange", "__ink_atomic_fence", "__ink_mutex_init", "__ink_mutex_destroy", "__ink_mutex_lock", "__ink_mutex_try_lock", "__ink_mutex_unlock"})
        {
            EXPECT_NE(Source.find(ExpectedDecl), std::string::npos) << ExpectedDecl;
        }
        for (const auto* RemovedGlue : {"__ink_atomic_op", "__ink_mutex_native", "private comptime const Atomic", "private comptime const Mutex"})
        {
            EXPECT_EQ(Source.find(RemovedGlue), std::string::npos) << RemovedGlue;
        }
        EXPECT_NE(Source.find("case Relaxed, Consume, Acquire, Release, AcqRel, SeqCst;"), std::string::npos);
        const auto TaskSource = readFile(stdManifestPath().parent_path() / "task" / "mod.ink");
        const auto Code = std::to_string(static_cast<std::uint32_t>(hir::HirTrapKind::ContractAssertion));
        EXPECT_NE(TaskSource.find("private comptime const ContractAssertion: u32 = " + Code + ";"), std::string::npos);
    }

    // Verify full 8-package stdlib bootstrap completes cleanly with zero compiler warnings.
    TEST(Stage6StdBuildTest, StdBuildEmitsZeroWarnings)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const fs::path Sysroot = Temp.path() / "clean-sysroot";
        const auto Res = runProcess(inkStdBuildExe(), {"--manifest", pathString(stdManifestPath()), "--sysroot-out", pathString(Sysroot), "--runtime-lib", pathString(inkRuntimeLib())}, 120000U);
        ASSERT_TRUE(Res.Launched && Res.Exited);
        ASSERT_EQ(Res.ExitCode, core::ToolExitCode::Success) << Res.Stderr;
        EXPECT_EQ(Res.Stderr.find("warning["), std::string::npos) << Res.Stderr;
        EXPECT_EQ(Res.Stdout.find("warning["), std::string::npos) << Res.Stdout;
    }

    // Verify clean empty-sysroot two-phase stdlib bootstrap (--only-base followed by full 25-package build) and delivery manifest ordering.
    TEST(Stage6StdBuildTest, TwoPhaseBootstrapAndDeliveryManifest)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const fs::path Sysroot = Temp.path() / "empty-sysroot";
        const std::string Triple = driver::TargetSpecResolver::hostDefaultTriple();

        // Phase 1: --only-base builds std.builtin and std.core and marks delivery_manifest.json incomplete.
        const auto BaseRes = runProcess(inkStdBuildExe(), {"--manifest", pathString(stdManifestPath()), "--sysroot-out", pathString(Sysroot), "--runtime-lib", pathString(inkRuntimeLib()), "--only-base"}, 120000U);
        ASSERT_TRUE(BaseRes.Launched && BaseRes.Exited);
        ASSERT_EQ(BaseRes.ExitCode, core::ToolExitCode::Success) << BaseRes.Stderr;

        const fs::path ManifestFile = Sysroot / Triple / "delivery_manifest.json";
        auto ParsedBase = llvm::json::parse(readFile(ManifestFile));
        ASSERT_TRUE(static_cast<bool>(ParsedBase));
        const auto* BaseObj = ParsedBase->getAsObject();
        ASSERT_NE(BaseObj, nullptr);
        EXPECT_EQ(BaseObj->getBoolean("complete").value_or(true), false);
        const auto* BasePkgs = BaseObj->getArray("packages");
        ASSERT_NE(BasePkgs, nullptr);
        EXPECT_EQ(BasePkgs->size(), 2U);

        // Phase 2: full build produces all 25 packages with std.task ordered before std.iter and complete == true.
        const auto FullRes = runProcess(inkStdBuildExe(), {"--manifest", pathString(stdManifestPath()), "--sysroot-out", pathString(Sysroot), "--runtime-lib", pathString(inkRuntimeLib())}, 120000U);
        ASSERT_TRUE(FullRes.Launched && FullRes.Exited);
        ASSERT_EQ(FullRes.ExitCode, core::ToolExitCode::Success) << FullRes.Stderr;

        auto ParsedFull = llvm::json::parse(readFile(ManifestFile));
        ASSERT_TRUE(static_cast<bool>(ParsedFull));
        const auto* FullObj = ParsedFull->getAsObject();
        ASSERT_NE(FullObj, nullptr);
        EXPECT_EQ(FullObj->getBoolean("complete").value_or(false), true);
        const auto* FullPkgs = FullObj->getArray("packages");
        ASSERT_NE(FullPkgs, nullptr);
        ASSERT_EQ(FullPkgs->size(), 25U);

        std::vector<std::string> Names;
        for (const auto& Entry : *FullPkgs)
        {
            ASSERT_NE(Entry.getAsObject(), nullptr);
            Names.push_back(Entry.getAsObject()->getString("name").value_or("").str());
        }
        const auto TaskIt = std::find(Names.begin(), Names.end(), "std.task");
        const auto IterIt = std::find(Names.begin(), Names.end(), "std.iter");
        ASSERT_NE(TaskIt, Names.end());
        ASSERT_NE(IterIt, Names.end());
        EXPECT_LT(TaskIt, IterIt);
    }

    // Verify native exe linking, sourceless cross-package consumption, main(args) UTF-8/UTF-16 decoding, and PDB delivery.
    TEST_F(Stage6SysrootFixture, NativeExeCrossPackageArgsAndPdb)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        // Publish library package 'm' and remove its source before building consumer executable.
        const fs::path LibSrc = Temp.path() / "lib_src" / "m.ink";
        writeFile(LibSrc, "public func id(x: i32) -> i32 { return x; }\n");
        const fs::path LibMeta = Temp.path() / "out" / "m.inkmeta";
        const auto LibRes = runProcess(inkcExe(), {pathString(LibSrc), "--package-name=m", "--sysroot", pathString(SysrootDir), "--emit=inkmeta", "--out-dir", pathString(Temp.path() / "out"), "-o", pathString(LibMeta)}, 60000U);
        ASSERT_TRUE(LibRes.Launched && LibRes.Exited);
        ASSERT_EQ(LibRes.ExitCode, core::ToolExitCode::Success) << LibRes.Stderr;
        std::error_code Ec;
        fs::remove_all(Temp.path() / "lib_src", Ec);
        ASSERT_FALSE(fs::exists(LibSrc));

        // Build consumer executable using sourceless m.inkmeta and main(args: slice[string]) -> i32 with full debug info.
        // Ink main(args) contains user arguments only (argv[0] excluded).
        const fs::path AppSrc = Temp.path() / "app.ink";
        writeFile(AppSrc, "from m import id;\npublic func main(args: slice[string]) -> i32 {\n    if (args.len() == 0) {\n        return id(7);\n    }\n    var total: i32 = cast[i32](args.len());\n    if (args.len() == 1 && args[0] == \"\xCE\xB1\xCE\xB2\xCE\xB3\xF0\x9F\x9A\x80\") {\n        total += 10;\n    }\n    return id(total);\n}\n");
        const fs::path AppExe = Temp.path() / "app.exe";
        const auto LinkRes = runProcess(inkcExe(), {pathString(AppSrc), "--sysroot", pathString(SysrootDir), "--extern=m=" + pathString(LibMeta), "--crate-type=bin", "--emit=link", "--debug-info=full", defaultLinkerFlag(), "-o", pathString(AppExe)}, 60000U);
        ASSERT_TRUE(LinkRes.Launched && LinkRes.Exited);
        ASSERT_EQ(LinkRes.ExitCode, core::ToolExitCode::Success) << LinkRes.Stderr;
        ASSERT_TRUE(fs::exists(AppExe));
#if defined(_WIN32)
        bool FoundPdb = false;
        for (const auto& Entry : fs::directory_iterator(Temp.path(), Ec))
        {
            if (Entry.path().extension() == ".pdb" && Entry.file_size(Ec) > 0U)
            {
                FoundPdb = true;
                break;
            }
        }
        EXPECT_TRUE(FoundPdb);
#endif

        // Execute with empty args (exit 7) and with Unicode / non-BMP argument (exit 1 + 10 = 11).
        const auto EmptyRunRes = runProcess(AppExe, {}, 15000U);
        ASSERT_TRUE(EmptyRunRes.Launched && EmptyRunRes.Exited);
        EXPECT_EQ(EmptyRunRes.ExitCode, 7);

        const auto RunRes = runProcess(AppExe, {"\xCE\xB1\xCE\xB2\xCE\xB3\xF0\x9F\x9A\x80"}, 15000U);
        ASSERT_TRUE(RunRes.Launched && RunRes.Exited);
        EXPECT_EQ(RunRes.ExitCode, 11);

#if defined(_WIN32)
        // Verify unpaired UTF-16 surrogate command-line argument exits 1 and reports 1-based index on stderr.
        {
            const fs::path ErrFile = Temp.path() / "bad_arg_stderr.txt";
            std::wstring BadArg;
            BadArg.push_back(static_cast<wchar_t>(0xD800U));
            std::wstring Cmd = ink::test::quoteArgument(AppExe.native()) + L" " + ink::test::quoteArgument(BadArg);
            SECURITY_ATTRIBUTES Sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
            STARTUPINFOW Si{};
            Si.cb = sizeof(Si);
            Si.dwFlags = STARTF_USESTDHANDLES;
            Si.hStdInput = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &Sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            Si.hStdOutput = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &Sa, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            Si.hStdError = CreateFileW(ErrFile.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &Sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            PROCESS_INFORMATION Pi{};
            const BOOL Ok = CreateProcessW(AppExe.c_str(), Cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &Si, &Pi);
            CloseHandle(Si.hStdInput);
            CloseHandle(Si.hStdOutput);
            CloseHandle(Si.hStdError);
            ASSERT_TRUE(Ok);
            CloseHandle(Pi.hThread);
            WaitForSingleObject(Pi.hProcess, 15000U);
            DWORD ExitCode = 0U;
            ASSERT_TRUE(GetExitCodeProcess(Pi.hProcess, &ExitCode));
            CloseHandle(Pi.hProcess);
            EXPECT_EQ(ExitCode, 1U);
            EXPECT_NE(readFile(ErrFile).find("1"), std::string::npos);
        }
#endif
    }

    // Verify ink-link --verify-only enforces zero file output, detects 0/2 entry providers (INK-D0011), and links standalone dylib and staticlib.
    TEST_F(Stage6SysrootFixture, LinkerVerifyOnlyDylibLoadAndStaticLib)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        const fs::path NoMainSrc = Temp.path() / "nomain.ink";
        writeFile(NoMainSrc, "#[abi(\"C\"), linkExport(\"ink_stage6_add\")]\npublic func add(a: i32, b: i32) -> i32 { return a + b; }\n");
        const fs::path NoMainMeta = Temp.path() / "nomain" / "nomain.inkmeta";
        const auto LibCompile = runProcess(inkcExe(), {pathString(NoMainSrc), "--package-name=nomain", "--sysroot", pathString(SysrootDir), "--emit=inkmeta", "--out-dir", pathString(Temp.path() / "nomain"), "-o", pathString(NoMainMeta)}, 60000U);
        ASSERT_TRUE(LibCompile.Launched && LibCompile.Exited && LibCompile.ExitCode == core::ToolExitCode::Success) << LibCompile.Stderr;

        // 0 entry providers with --kind=exe --verify-only must fail with INK-D0011 and write zero files.
        const fs::path EmptyOutDir = Temp.path() / "verify_only_out";
        std::error_code Ec;
        fs::create_directories(EmptyOutDir, Ec);
        const auto ZeroEntry = runProcess(inkLinkExe(), {"--kind=exe", "--verify-only", "--sysroot", pathString(SysrootDir), "--meta", "std.builtin=" + pathString(MetaDir / "std.builtin.inkmeta"), "--meta", "std.core=" + pathString(MetaDir / "std.core.inkmeta"), "--meta", "nomain=" + pathString(NoMainMeta)}, 30000U);
        ASSERT_TRUE(ZeroEntry.Launched && ZeroEntry.Exited);
        EXPECT_NE(ZeroEntry.ExitCode, core::ToolExitCode::Success);
        EXPECT_NE(ZeroEntry.Stderr.find("INK-D0011"), std::string::npos) << ZeroEntry.Stderr;

        // Direct ProgramLinker & NativeToolchainResolver diagnostic verification for INK-D0011, INK-D0009, and INK-D0013.
        {
            auto HostSpec = driver::TargetSpecResolver::resolve({});
            ASSERT_TRUE(HostSpec.has_value());
            INK_ASSERT_ERROR_DIAGNOSTIC(driver::NativeToolchainResolver::resolve(*HostSpec, std::nullopt, driver::NativeToolchainUse::LinkExecutable, "/nonexistent/ink_missing_linker_for_test"), DriverLinkerNotFound);

            auto CrossSpec = driver::TargetSpecResolver::resolve({.Triple = "riscv64-unknown-linux-gnu"});
            ASSERT_TRUE(CrossSpec.has_value());
            INK_ASSERT_ERROR_DIAGNOSTIC(driver::NativeToolchainResolver::resolve(*CrossSpec, std::nullopt, driver::NativeToolchainUse::LinkExecutable, "system"), DriverNativeToolchainUnavailable);

            core::SourceManager LinkSources;
            core::CollectingDiagnosticConsumer LinkCollector;
            core::DiagnosticEngine LinkDiags(LinkSources);
            core::ScopedDiagnosticConsumer LinkSub(LinkDiags, LinkCollector);
            driver::ProgramLinker Linker(LinkDiags);
            driver::ProgramLinkRequest LinkReq;
            LinkReq.Kind = driver::LinkOutputKind::Executable;
            LinkReq.Target = *HostSpec;
            LinkReq.VerifyOnly = true;
            LinkReq.ExplicitSysroot = pathString(SysrootDir);
            LinkReq.ParticipatingPackages = {
                {"std.builtin", pathString(MetaDir / "std.builtin.inkmeta")},
                {"std.core", pathString(MetaDir / "std.core.inkmeta")},
                {"nomain", pathString(NoMainMeta)},
            };
            INK_ASSERT_ERROR_DIAGNOSTIC(Linker.linkProgram(LinkReq), DriverEntryPointUnavailable);
        }

        // Link standalone dylib and load it in-process to invoke exported C-ABI function.
#if defined(_WIN32)
        const fs::path DylibPath = Temp.path() / "stage6_lib.dll";
        const fs::path StaticLibPath = Temp.path() / "stage6_lib.lib";
#else
        const fs::path DylibPath = Temp.path() / "libstage6_lib.so";
        const fs::path StaticLibPath = Temp.path() / "libstage6_lib.a";
#endif
        const auto DylibRes = runProcess(inkcExe(), {pathString(NoMainSrc), "--package-name=nomain_dll", "--sysroot", pathString(SysrootDir), "--crate-type=dylib", "--emit=link", defaultLinkerFlag(), "-o", pathString(DylibPath)}, 60000U);
        ASSERT_TRUE(DylibRes.Launched && DylibRes.Exited);
        ASSERT_EQ(DylibRes.ExitCode, core::ToolExitCode::Success) << DylibRes.Stderr;
        ASSERT_TRUE(fs::exists(DylibPath));

#if defined(_WIN32)
        HMODULE Mod = LoadLibraryW(DylibPath.c_str());
        ASSERT_NE(Mod, nullptr);
        using AddFn = int (*)(int, int);
        auto Fn = reinterpret_cast<AddFn>(GetProcAddress(Mod, "ink_stage6_add"));
        ASSERT_NE(Fn, nullptr);
        EXPECT_EQ(Fn(19, 23), 42);
        FreeLibrary(Mod);
#else
        void* Mod = dlopen(DylibPath.c_str(), RTLD_NOW);
        ASSERT_NE(Mod, nullptr);
        using AddFn = int (*)(int, int);
        auto Fn = reinterpret_cast<AddFn>(dlsym(Mod, "ink_stage6_add"));
        ASSERT_NE(Fn, nullptr);
        EXPECT_EQ(Fn(19, 23), 42);
        dlclose(Mod);
#endif

        // Link staticlib archive and verify non-empty output.
        const auto StaticRes = runProcess(inkcExe(), {pathString(NoMainSrc), "--package-name=nomain_lib", "--sysroot", pathString(SysrootDir), "--crate-type=staticlib", "--emit=link", "-o", pathString(StaticLibPath)}, 60000U);
        ASSERT_TRUE(StaticRes.Launched && StaticRes.Exited);
        ASSERT_EQ(StaticRes.ExitCode, core::ToolExitCode::Success) << StaticRes.Stderr;
        ASSERT_TRUE(fs::exists(StaticLibPath));
        EXPECT_GT(fs::file_size(StaticLibPath, Ec), 8U);
    }

    // Verify user #[globalAllocator] overrides the default runtime heap.c archive member and handles allocations cleanly.
    TEST_F(Stage6SysrootFixture, GlobalAllocatorOverridesDefaultRuntimeHeap)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const fs::path Src = Temp.path() / "alloc_app.ink";
        writeFile(Src, R"INK(
#[abi("C"), linkImport("malloc")]
private func cMalloc(n: usize) -> *u8;
#[abi("C"), linkImport("free")]
private func cFree(p: *u8) -> void;

var allocCalls: i32 = 0;
var freeCalls: i32 = 0;

struct CustomAlloc {
    public func alloc(&const self, size: usize, align: usize) -> *u8 {
        allocCalls += 1;
        return cMalloc(size);
    }
    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {
        freeCalls += 1;
        cFree(ptr);
    }
}

#[globalAllocator]
const GlobalAlloc: CustomAlloc = CustomAlloc();

public func main() -> i32 {
    const p = new i32(123);
    const val = *p;
    delete p;
    if (val != 123) {
        return 1;
    }
    if (allocCalls >= 1 && freeCalls >= 1) {
        return 33;
    }
    return 2;
}
)INK");
        const fs::path Exe = Temp.path() / "alloc_app.exe";
        const auto LinkRes = runProcess(inkcExe(), {pathString(Src), "--sysroot", pathString(SysrootDir), "--crate-type=bin", "--emit=link", defaultLinkerFlag(), "-o", pathString(Exe)}, 60000U);
        ASSERT_TRUE(LinkRes.Launched && LinkRes.Exited);
        ASSERT_EQ(LinkRes.ExitCode, core::ToolExitCode::Success) << LinkRes.Stderr;

        const auto RunRes = runProcess(Exe, {}, 15000U);
        ASSERT_TRUE(RunRes.Launched && RunRes.Exited);
        EXPECT_EQ(RunRes.ExitCode, 33);
    }

    // In unoptimized IR a typed load still dispatches on ordering but never contains exchange, store or fence paths.
    TEST_F(Stage6SysrootFixture, AtomicLoadSpecializesOperationBeforeOptimization)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Example = Temp.path() / "load.ink";
        const auto IR = Temp.path() / "load.ll";
        writeFile(Example, "from std.concurrency import Atomic, MemoryOrder;\npublic func main() -> i32 { var a = Atomic[i32](10); return a.load(MemoryOrder.SeqCst); }\n");
        std::vector<std::string> Args = {pathString(Example), "--sysroot", pathString(SysrootDir), "--emit=llvm-ir", "-o", pathString(IR)};
        const auto Externs = stdDepFlags({"std.concurrency"});
        Args.insert(Args.end(), Externs.begin(), Externs.end());
        const auto Build = runProcess(inkcExe(), Args, 30000U);
        ASSERT_TRUE(Build.Launched && Build.Exited);
        ASSERT_EQ(Build.ExitCode, core::ToolExitCode::Success) << Build.Stderr;
        const auto Module = readFile(IR);
        EXPECT_NE(Module.find("load atomic i32"), std::string::npos);
        EXPECT_NE(Module.find("switch i8"), std::string::npos);
        for (const auto* Forbidden : {"switch i16", "store atomic", "atomicrmw", "cmpxchg", "fence ", "atomic.pair"})
        {
            EXPECT_EQ(Module.find(Forbidden), std::string::npos) << Forbidden;
        }
    }

    // Verify upper stdlib packages (std.collections, std.memory, std.concurrency, std.math, std.task, std.iter) execute natively and enforce private intrinsic boundaries.
    TEST_F(Stage6SysrootFixture, UpperStdlibNativeExecutionAndBoundaries)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        // 1. Negative check: ordinary package cannot call private __ink_take_buffer_element from std.collections.
        const fs::path BadSrc = Temp.path() / "bad_take.ink";
        writeFile(BadSrc, "import std.collections;\npublic func main() -> i32 {\n    var b = allocBuffer[i32](1);\n    _ = std.collections.__ink_take_buffer_element[i32](b, 0);\n    return 0;\n}\n");
        std::vector<std::string> BadArgs = {pathString(BadSrc), "--sysroot", pathString(SysrootDir), "--emit=hir", "-o", pathString(Temp.path() / "take.hir")};
        for (const auto& F : stdDepFlags({"std.collections"}))
        {
            BadArgs.push_back(F);
        }
        const auto BadRes = runProcess(inkcExe(), BadArgs, 30000U);
        ASSERT_TRUE(BadRes.Launched && BadRes.Exited);
        ASSERT_EQ(BadRes.ExitCode, core::ToolExitCode::CheckFailed) << BadRes.Stderr;
        EXPECT_NE(BadRes.Stderr.find("bad_take.ink:4:9: error[INK-S0230]"), std::string::npos) << BadRes.Stderr;
        EXPECT_NE(BadRes.Stderr.find("__ink_take_buffer_element"), std::string::npos);
        writeFile(BadSrc, "import std.collections;\npublic func main() -> i32 {\n    var b = allocBuffer[i32](1);\n    _ = b[0];\n    return 0;\n}\n");
        const auto GoodRes = runProcess(inkcExe(), BadArgs, 30000U);
        ASSERT_TRUE(GoodRes.Launched && GoodRes.Exited);
        EXPECT_EQ(GoodRes.ExitCode, core::ToolExitCode::Success) << GoodRes.Stderr;

        const auto CheckConcurrency = [&](std::string_view Statement)
        {
            const auto File = Temp.path() / "guard.ink";
            writeFile(File, "from std.concurrency import Mutex, MutexGuard, Atomic;\npublic func main() -> i32 {\n" + std::string(Statement) + "\nreturn 0;\n}\n");
            std::vector<std::string> Args = {pathString(File), "--sysroot", pathString(SysrootDir), "--emit=hir", "-o", pathString(Temp.path() / "guard.hir")};
            for (const auto& Arg : stdDepFlags({"std.concurrency"}))
            {
                Args.push_back(Arg);
            }
            return runProcess(inkcExe(), Args, 30000U);
        };
        const auto Late = CheckConcurrency("var g: optional[MutexGuard]; var m = Mutex(); g = m.tryLock();");
        ASSERT_NE(Late.Stderr.find("INK-S0851"), std::string::npos) << Late.Stderr;
        ink::test::detail::recordDiagnostic(core::DiagnosticKind::SemaGuardOutlivesMutex);
        const auto Reset = CheckConcurrency("var g: optional[MutexGuard]; var m = Mutex(); g = m.tryLock(); g.reset();");
        EXPECT_EQ(Reset.ExitCode, core::ToolExitCode::Success) << Reset.Stderr;
        const auto Conditional = CheckConcurrency("var g: optional[MutexGuard]; var m = Mutex(); g = m.tryLock(); if (g.hasValue()) { g.reset(); }");
        EXPECT_EQ(Conditional.ExitCode, core::ToolExitCode::Success) << Conditional.Stderr;
        const auto Discard = CheckConcurrency("var m = Mutex(); _ = m.lock();");
        ASSERT_NE(Discard.Stderr.find("INK-S9022"), std::string::npos) << Discard.Stderr;
        ink::test::detail::recordDiagnostic(core::DiagnosticKind::SemaWarnDiscardedLock);
        const auto TestTemporary = CheckConcurrency("var m = Mutex(); if (m.tryLock().hasValue()) {}");
        EXPECT_NE(TestTemporary.Stderr.find("INK-S9022"), std::string::npos) << TestTemporary.Stderr;
        const auto Stale = CheckConcurrency("var a = Atomic[i32](1); var e: i32 = 0; while (!a.compareExchange(e, e + 1)) {}");
        ASSERT_NE(Stale.Stderr.find("INK-S9023"), std::string::npos) << Stale.Stderr;
        ink::test::detail::recordDiagnostic(core::DiagnosticKind::SemaWarnStaleCasExpected);
        const auto Held = CheckConcurrency("var m = Mutex(); const _ = m.lock(); var a = Atomic[i32](1); var e: i32 = 0; while (!a.compareExchange(e, e + 1)) { e = a.load(); }");
        EXPECT_EQ(Held.ExitCode, core::ToolExitCode::Success) << Held.Stderr;
        EXPECT_EQ(Held.Stderr.find("INK-S902"), std::string::npos) << Held.Stderr;

        // 2. Positive native execution exercising std.collections, std.memory, std.concurrency, std.math, std.task, and std.iter.
        const fs::path FullSrc = Temp.path() / "upper_std_app.ink";
        writeFile(FullSrc, R"INK(
from std.collections import List, Map, Set;
from std.memory import Arena;
from std.concurrency import Atomic, MemoryOrder, Mutex, MutexGuard, atomicThreadFence;
import std.math;
from std.task import LocalExecutor, Task, yieldNow, sleep;
from std.iter import Generator;

async func computeAsync(base: i32) -> Task[i32] {
    await yieldNow();
    await sleep(1);
    return base + 15;
}

generator func countUp(n: i32) -> Generator[i32] {
    var i: i32 = 1;
    while (i <= n) {
        yield i;
        i += 1;
    }
}

public func main() -> i32 {
    // std.collections: List, Map (incl. NaN key equality), Set
    var list: List[i32] = [10, 20, 30];
    list.push(40);
    list.insert(1, 15);
    const removed = list.remove(2);
    if (removed != 20 || list.len() != 4) {
        return 1;
    }
    const popped = list.pop();
    if (!popped.hasValue() || popped.value() != 40) {
        return 2;
    }

    var map = Map[f64, i32]();
    _ = map.insert(f64.NAN, 5);
    const prevNan = map.insert(f64.NAN, 9);
    if (!prevNan.hasValue() || prevNan.value() != 5 || map.len() != 1) {
        return 3;
    }
    const nanPtr = map.get(f64.NAN);
    if (nanPtr == nullptr || *nanPtr != 9) {
        return 4;
    }

    var set = Set[i32]();
    if (!set.insert(7) || set.insert(7) || !(7 in set)) {
        return 5;
    }

    // std.memory: Arena
    var arena = Arena();
    const buf = arena.alloc[i32](4);
    if (buf.len() != 4) {
        return 6;
    }
    _ = new[buf.asMutPtr()] i32(99);
    if (*buf.asPtr() != 99) {
        return 7;
    }
    arena.reset();

    // std.concurrency: Atomic + fence + Mutex/MutexGuard
    var atom = Atomic[i32](10);
    const oldVal = atom.exchange(20, MemoryOrder.AcqRel);
    if (oldVal != 10 || atom.load(MemoryOrder.Acquire) != 20) {
        return 8;
    }
    const (casOk, casObs) = atom.compareExchangeObserved(20, 25);
    if (!casOk || casObs != 20 || atom.load() != 25) {
        return 9;
    }
    atomicThreadFence(MemoryOrder.SeqCst);

    var mu = Mutex();
    {
        var guard: MutexGuard;
        guard = mu.lock();
        const nested = mu.tryLock();
        if (nested.hasValue()) {
            return 10;
        }
    }
    if (const okGuard = mu.tryLock(); !okGuard.hasValue()) {
        return 11;
    }

    // std.math: fmod
    const posVal: f64 = 5.5;
    const rem = posVal.fmod(2.0);
    if (rem < 1.49 || rem > 1.51) {
        return 12;
    }
    const negVal: f64 = -5.5;
    const negRem = negVal.fmod(2.0);
    if (negRem > -1.49 || negRem < -1.51) {
        return 13;
    }

    // std.task: LocalExecutor + async/await + yieldNow + sleep
    var exec = LocalExecutor();
    const asyncRes = exec.run(computeAsync(27));
    if (asyncRes != 42) {
        return 14;
    }

    // std.iter: synchronous Generator + items()
    var gen = countUp(4);
    var sum: i32 = 0;
    for (v in gen.items()) {
        sum += v;
    }
    if (sum != 10) {
        return 15;
    }

    return 55;
}
)INK");
        const fs::path FullExe = Temp.path() / "upper_std_app.exe";
        std::vector<std::string> FullArgs = {pathString(FullSrc), "--sysroot", pathString(SysrootDir), "--crate-type=bin", "--emit=link", defaultLinkerFlag(), "-o", pathString(FullExe)};
        for (const auto& F : stdDepFlags({"std.collections", "std.memory", "std.concurrency", "std.math", "std.task", "std.iter"}))
        {
            FullArgs.push_back(F);
        }
        const auto FullLink = runProcess(inkcExe(), FullArgs, 90000U);
        ASSERT_TRUE(FullLink.Launched && FullLink.Exited);
        ASSERT_EQ(FullLink.ExitCode, core::ToolExitCode::Success) << FullLink.Stderr;

        const auto FullRun = runProcess(FullExe, {}, 30000U);
        ASSERT_TRUE(FullRun.Launched && FullRun.Exited);
        EXPECT_EQ(FullRun.ExitCode, 55);
    }

    // Drive typed task adapters, including cancellation and destruction of discarded noncopyable results.
    TEST_F(Stage6SysrootFixture, OwnedTaskResultsAndCombinators)
    {
        checkNativeExample("std.task", 59, R"INK(
from std.task import Task, run, sleep, race, join, yieldNow, timeout, wait, TaskGroup, ThreadPool, CompletionSource, fromCallback;
#[noncopyable]
struct Counter {
    var log: *i32;
    var n: i32;
    func __construct__(&self, log: *i32, n: i32) -> void { self.log = log; self.n = n; }
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.n; }
}
async func make(log: *i32, n: i32) -> Task[Counter] { return Counter(log,n); }
async func discard(log: *i32) -> Task[void] {
    var g = TaskGroup();
    var handle = g.spawn[Counter](make(log,1));
    await g.finish();
}
func passthrough(input: Counter) -> Counter { return move(input); }
async func borrow(i: &i32) -> Task[&i32] { return i; }
func identity(i: *i32) -> &i32 { return *i; }
async func answer() -> Task[i32] { await yieldNow(); return 53; }
func square(i: i32) -> i32 { return i * i; }
public func main() -> i32 {
    var log: i32 = 0;
    run(discard(addrOf(log)));
    if (log != 1) { return 1; }
    { var x = run(timeout(make(addrOf(log),2), 100)); }
    if (log != 12) { return 2; }
    { var x = run(timeout(make(addrOf(log),3), 100)); var val = move(x).take(); }
    if (log != 123) { return 3; }
    { var x = run(race(make(addrOf(log),4), make(addrOf(log),5))); }
    if (log != 1234) {return 4;}
    { var pool = ThreadPool(1); const entry: func_ptr(Counter) -> Counter = passthrough;
       var cold = pool.submit[Counter, Counter](entry, Counter(addrOf(log),5));
       var warm = run(pool.submit[Counter, Counter](entry, Counter(addrOf(log),6))); }
    if (log != 123465) {return 5;}
    var win = run(race(sleep(1000), sleep(0)));
    const pos = win.index;
    move(win).take();
    const (a, _) = run(join(answer(), sleep(0)));
    _ = run(join());
    var timed = run(timeout(join(sleep(1000), sleep(1000)), 0));
    if (!timed.timedOut() || a != 53 || pos != 1) { return 6; }
    const i = run(fromCallback[i32](
        lambda(done: CompletionSource[i32]) -> func() -> void {
            done.complete(7);
            return lambda() -> void {};
        }
    ));
    var pool = ThreadPool(1);
    const entry: func_ptr(i32) -> i32 = square;
    if (run(pool.submit[i32, i32](entry, i)) != 49) { return 7; }
    var cancelled: i32 = 0;
    const p = addrOf(cancelled);
    var pending = fromCallback[void](lambda[p](done: CompletionSource[void]) -> func() -> void {
        return lambda[p, done]() -> void { *p += 1; done.confirmStopped(); };
    });
    var limit = run(timeout(move(pending), 0));
    if (!limit.timedOut() || cancelled != 1) { return 8; }
    var n: i32 = 17;
    const (v, _) = run(join(borrow(n), borrow(n)));
    var first = run(race(borrow(n), borrow(n)));
    move(first).take() = 19;
    var second = run(timeout(borrow(n), 100));
    move(second).take() += 2;
    const ptr = addrOf(n);
    var cb = fromCallback[&i32](lambda[ptr](done: CompletionSource[&i32]) -> func() -> void {
        done.complete(*ptr);
        return lambda() -> void {};
    });
    run(move(cb)) += 3;
    const fn: func_ptr(*i32) -> &i32 = identity;
    run(pool.submit[*i32, &i32](fn, ptr)) += 4;
    if (v != 28 || n != 28) { return 9; }
    return 59;
}
)INK");
    }

    // Grow and transfer a noncopyable list, check reverse destruction and preserve NaN set equality.
    TEST_F(Stage6SysrootFixture, SharedOwnedPrefix)
    {
        checkNativeExample("std.collections", 66, R"INK(
from std.collections import List, Set;
#[noncopyable]
struct Item {
    var log: *i32;
    var n: i32;
    func __construct__(&self, log: *i32, n: i32) -> void { self.log = log; self.n = n; }
    func __deinit__(&self) -> void { *self.log = *self.log * 10 + self.n; }
}
public func main() -> i32 {
    var log: i32 = 0;
    {
        var items = List[Item].withCapacity(1);
        items.push(Item(addrOf(log),1));
        items.push(Item(addrOf(log),2));
        items.reserve(17);
        if (log != 0) { return 11; }
        var other = List[Item]();
        other.push(Item(addrOf(log),3));
        other = move(items);
        if (log != 3) { return 12; }
        other.clear();
    }
    if (log != 321) { return 13; }
    var keys = Set[f64]();
    if (!keys.insert(f64.NAN) || keys.insert(f64.NAN)) { return 14; }
    keys.reserve(16);
    if (!keys.remove(f64.NAN) || !keys.isEmpty()) { return 15; }
    return 66;
}
)INK");
    }

    // Verify native Ink runtime traps (bounds check and Mutex reentrancy contract trap) emit binary TRAP packets over the test event pipe.
    TEST_F(Stage6SysrootFixture, NativeTrapPipeEmitsBinaryPackets)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        const fs::path TrapSrc = Temp.path() / "trap_app.ink";
        writeFile(TrapSrc, R"INK(
from std.concurrency import Mutex;

public func main(args: slice[string]) -> i32 {
    if (args.len() >= 1 && args[0] == "mutex") {
        var mu = Mutex();
        const _ = mu.lock();
        const _ = mu.lock();
        return 0;
    }
    var arr: array[i32, 2] = [1, 2];
    var idx: usize = 5;
    return arr[idx];
}
)INK");
        const fs::path TrapExe = Temp.path() / "trap_app.exe";
        std::vector<std::string> Args = {pathString(TrapSrc), "--sysroot", pathString(SysrootDir), "--crate-type=bin", "--emit=link", defaultLinkerFlag(), "-o", pathString(TrapExe)};
        for (const auto& F : stdDepFlags({"std.concurrency"}))
        {
            Args.push_back(F);
        }
        const auto LinkRes = runProcess(inkcExe(), Args, 60000U);
        ASSERT_TRUE(LinkRes.Launched && LinkRes.Exited);
        ASSERT_EQ(LinkRes.ExitCode, core::ToolExitCode::Success) << LinkRes.Stderr;

        // Bounds check trap -> INK_TRAP_BOUNDS_CHECK (2).
        const auto BoundsTrap = runWithTrapPipe(TrapExe, {});
        ASSERT_TRUE(BoundsTrap.Launched && BoundsTrap.Exited);
        EXPECT_TRUE(BoundsTrap.GotTrapPacket);
        EXPECT_EQ(BoundsTrap.TrapCode, 2U);

        // Mutex reentrancy contract trap -> INK_TRAP_CONTRACT_ASSERTION (11).
        const auto MutexTrap = runWithTrapPipe(TrapExe, {"mutex"});
        ASSERT_TRUE(MutexTrap.Launched && MutexTrap.Exited);
        EXPECT_TRUE(MutexTrap.GotTrapPacket);
        EXPECT_EQ(MutexTrap.TrapCode, 11U);
    }

    // Verify precompiled .inkmeta enum discriminants remain distinct across unsigned ranges, unsigned atomics, MemoryOrder, and RunState.
    TEST_F(Stage6SysrootFixture, PrecompiledEnumDiscriminantsUnsignedRangesAtomicsAndRunState)
    {
        checkNativePackages({"std.concurrency", "std.task"}, 71, R"INK(
from std.concurrency import Atomic, MemoryOrder;
from std.task import LocalExecutor, RunState, Task, yieldNow;

async func twoSteps() -> Task[void] {
    await yieldNow();
}

public func main() -> i32 {
    // Verify precompiled builtin TypeKind, std.concurrency MemoryOrder, and std.task RunState discriminants.
    if (cast[i64](TypeKind.Int) == cast[i64](TypeKind.UInt)) { return 1; }
    if (cast[i64](MemoryOrder.Relaxed) != 0 || cast[i64](MemoryOrder.Consume) != 1 || cast[i64](MemoryOrder.Acquire) != 2 || cast[i64](MemoryOrder.Release) != 3 || cast[i64](MemoryOrder.AcqRel) != 4 || cast[i64](MemoryOrder.SeqCst) != 5) {
        return 2;
    }
    if (cast[i64](RunState.Pending) != 0 || cast[i64](RunState.Completed) != 1 || cast[i64](RunState.Cancelled) != 2) {
        return 3;
    }

    // Unsigned ranges against precompiled std.core (Range[u8], RangeInclusive[u8], Range[usize]).
    var u8Count: u32 = 0;
    for (b: u8 in 0..=255) {
        _ = b;
        u8Count += 1;
    }
    if (u8Count != 256) { return 4; }
    var usizeSum: usize = 0;
    for (i: usize in 1..5) {
        usizeSum += i;
    }
    if (usizeSum != 10) { return 5; }

    // Unsigned Atomics + distinct MemoryOrder values.
    var au8 = Atomic[u8](1);
    au8.store(9, MemoryOrder.Release);
    if (au8.load(MemoryOrder.Acquire) != 9) { return 6; }
    var au64 = Atomic[u64](100);
    if (au64.exchange(250, MemoryOrder.AcqRel) != 100 || au64.load(MemoryOrder.SeqCst) != 250) { return 7; }
    var ab = Atomic[bool](false);
    if (!ab.compareExchange(false, true, MemoryOrder.AcqRel, MemoryOrder.Acquire) || !ab.load(MemoryOrder.Acquire)) { return 8; }

    // LocalExecutor start/tick/requestCancel returning distinct RunState values.
    var exec1 = LocalExecutor();
    exec1.start(twoSteps());
    if (exec1.tick() != RunState.Pending) { return 9; }
    if (exec1.tick() != RunState.Completed) { return 10; }

    var exec2 = LocalExecutor();
    exec2.start(twoSteps());
    if (exec2.tick() != RunState.Pending) { return 11; }
    exec2.requestCancel();
    if (exec2.tick() != RunState.Cancelled) { return 12; }

    return 71;
}
)INK");
    }

    // Verify const mut_slice[T] and rvalue mut_slice[T] support mutable for (&x in ms) iteration while immutable/rvalue arrays remain rejected.
    TEST_F(Stage6SysrootFixture, ConstMutSliceMutableIterationAndConstArrayRejection)
    {
        checkNativePackages({}, 72, R"INK(
func makeSlice(a: &array[i32, 3]) -> mut_slice[i32] {
    const s: mut_slice[i32] = a;
    return s;
}

public func main() -> i32 {
    var arr: array[i32, 3] = [1, 2, 3];
    const ms: mut_slice[i32] = arr;
    for (&x in ms) {
        x += 10;
    }
    if (arr[0] != 11 || arr[1] != 12 || arr[2] != 13) { return 1; }
    for (&x in makeSlice(arr)) {
        x *= 2;
    }
    if (arr[0] != 22 || arr[1] != 24 || arr[2] != 26) { return 2; }
    return 72;
}
)INK");

        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto ExpectRejected = [&](std::string_view Name, std::string_view Body)
        {
            SCOPED_TRACE(std::string(Name));
            const fs::path Src = Temp.path() / (std::string(Name) + ".ink");
            writeFile(Src, std::string(Body));
            const auto Res = runProcess(inkcExe(), {pathString(Src), "--sysroot", pathString(SysrootDir), "--emit=hir", "-o", pathString(Temp.path() / (std::string(Name) + ".hir"))}, 30000U);
            ASSERT_TRUE(Res.Launched && Res.Exited);
            EXPECT_EQ(Res.ExitCode, core::ToolExitCode::CheckFailed) << Res.Stderr;
        };
        ExpectRejected("const_arr_mut_iter", "public func main() -> i32 { const a: array[i32, 2] = [1, 2]; for (&x in a) { x += 1; } return 0; }\n");
        ExpectRejected("rvalue_arr_mut_iter", "public func main() -> i32 { for (&x in [1, 2]) { x += 1; } return 0; }\n");
    }

    // Verify Generator[T] and AsyncGenerator[T] move-assignment destroys the replaced frame once without UAF, double-free, or leak.
    TEST_F(Stage6SysrootFixture, GeneratorAndAsyncGeneratorMoveAssignment)
    {
        checkNativePackages({"std.task", "std.iter"}, 73, R"INK(
from std.task import Task, run, yieldNow;
from std.iter import Generator, AsyncGenerator;

generator func trackedSync(log: *i32, tag: i32) -> Generator[i32] {
    defer *log = *log * 10 + tag;
    yield tag * 10 + 1;
    yield tag * 10 + 2;
}

async generator func trackedAsync(log: *i32, tag: i32) -> AsyncGenerator[i32] {
    defer *log = *log * 10 + tag;
    await yieldNow();
    yield tag * 10 + 1;
    await yieldNow();
    yield tag * 10 + 2;
}

async func testAsyncGen(log: *i32) -> Task[i32] {
    var sum: i32 = 0;
    {
        var ag = trackedAsync(log, 3);
        const first = await ag.next();
        if (!first.hasValue() || first.value() != 31) { return -1; }
        ag = trackedAsync(log, 4);
        // Replaced frame (tag 3) must have run its defer exactly once on move-assignment.
        if (*log != 123) { return -2; }
        for await (v in move(ag)) {
            sum += v;
        }
    }
    return sum;
}

public func main() -> i32 {
    var log: i32 = 0;
    {
        var g = trackedSync(addrOf(log), 1);
        const a = g.next();
        if (!a.hasValue() || a.value() != 11) { return 1; }
        g = trackedSync(addrOf(log), 2);
        // Old sync generator frame (tag 1) must be destroyed exactly once.
        if (log != 1) { return 2; }
        var sum: i32 = 0;
        for (v in g.items()) {
            sum += v;
        }
        if (sum != 43) { return 3; }
    }
    // Second sync generator (tag 2) destroyed cleanly once.
    if (log != 12) { return 4; }

    const asyncSum = run(testAsyncGen(addrOf(log)));
    if (asyncSum != 83 || log != 1234) { return 5; }
    return 73;
}
)INK");
    }

    // Verify Map/Set literals, withCapacity, reverse-entry value-before-key drop order, hash indexing, in-place compaction, custom __eq__, non-movable MapIterator, and comptime execution.
    TEST_F(Stage6SysrootFixture, MapSetLiteralsDropOrderHashIndexCompactionAndIterators)
    {
        checkNativeExample("std.collections", 74, R"INK(
from std.collections import List, Map, MapIterator, Set;

#[noncopyable]
struct DropKey {
    public var id: i32;
    private var log: *i32;

    public func __construct__(&self, id: i32, log: *i32) -> void {
        self.id = id;
        self.log = log;
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.id == other.id;
    }

    public func __deinit__(&self) -> void {
        *self.log = *self.log * 10 + self.id;
    }
}

#[noncopyable]
struct DropVal {
    public var tag: i32;
    private var log: *i32;

    public func __construct__(&self, tag: i32, log: *i32) -> void {
        self.tag = tag;
        self.log = log;
    }

    public func __deinit__(&self) -> void {
        *self.log = *self.log * 10 + self.tag;
    }
}

#[nonmovable]
struct CopyOnlyKey {
    public var n: i32;
    public func __copy__(&const self) -> Self { return CopyOnlyKey(self.n); }
}

comptime {
    // Exercise List, Map, Set, literals, withCapacity, remove, compaction, and iteration at comptime.
    var cm: Map[string, i32] = ["alpha": 1, "beta": 2, "alpha": 3];
    if (cm.len() != 2 || *cm.get("alpha") != 3 || *cm.get("beta") != 2) {
        compileError("comptime Map literal failed");
    }
    var cmCap = Map[i32, i32].withCapacity(4);
    _ = cmCap.insert(1, 10);
    _ = cmCap.insert(2, 20);
    _ = cmCap.insert(3, 30);
    _ = cmCap.insert(4, 40);
    _ = cmCap.remove(2);
    _ = cmCap.remove(3);
    _ = cmCap.insert(5, 50);
    _ = cmCap.insert(6, 60);
    if (cmCap.capacity() != 4 || cmCap.len() != 4) {
        compileError("comptime Map compaction failed");
    }
    var orderSum: i32 = 0;
    for ((k, v) in cmCap) {
        orderSum = orderSum * 10 + k;
        if (v != k * 10) { compileError("comptime Map iteration value mismatch"); }
    }
    if (orderSum != 1456) { compileError("comptime Map iteration order mismatch"); }

    var cs: Set[i32] = [10, 20, 10, 30];
    if (cs.len() != 3 || !cs.remove(20) || cs.len() != 2 || !(30 in cs)) {
        compileError("comptime Set literal failed");
    }

    // MapIterator[CopyOnlyKey, i32] must instantiate cleanly without requiring isMovable(K).
    if (typeInfo(MapIterator[CopyOnlyKey, i32]).kind != TypeKind.Struct) {
        compileError("MapIterator must support nonmovable copyable keys");
    }
}

public func main() -> i32 {
    // 1. Map literals & Map.withCapacity.
    const lit: Map[string, i32] = ["k1": 10, "k2": 20, "k1": 30];
    if (lit.len() != 2 || *lit.get("k1") != 30 || *lit.get("k2") != 20) { return 1; }
    const emptyLit: Map[i32, i32] = [:];
    if (!emptyLit.isEmpty()) { return 2; }

    // 2. Exact reverse-entry, value-before-key drop order for clear(), __deinit__(), and __move_assign__().
    var log: i32 = 0;
    {
        var m = Map[DropKey, DropVal].withCapacity(4);
        _ = m.insert(DropKey(1, addrOf(log)), DropVal(2, addrOf(log)));
        _ = m.insert(DropKey(3, addrOf(log)), DropVal(4, addrOf(log)));
        // Replace value on non-move-assignable DropVal without moving or replacing existing key (3).
        const replaced = m.insert(DropKey(3, addrOf(log)), DropVal(5, addrOf(log)));
        if (!replaced.hasValue() || replaced.value().tag != 4) { return 3; }
        // Replaced DropVal(4) and duplicate DropKey(3) were dropped; log should be 43 or 34 depending on order.
        log = 0;
        m.clear();
        // Remaining entries were (1, 2) and (3, 5) -> reverse entry order, val before key: 5, 3, 2, 1.
        if (log != 5321) { return 4; }
    }

    log = 0;
    {
        var a = Map[DropKey, DropVal]();
        _ = a.insert(DropKey(1, addrOf(log)), DropVal(2, addrOf(log)));
        _ = a.insert(DropKey(3, addrOf(log)), DropVal(4, addrOf(log)));
        var b = Map[DropKey, DropVal]();
        _ = b.insert(DropKey(5, addrOf(log)), DropVal(6, addrOf(log)));
        a = move(b);
        // Move-assignment must destroy old entries of `a` in reverse entry order, val before key: 4, 3, 2, 1.
        if (log != 4321) { return 5; }
    }
    // Exiting scope destroys remaining (5, 6) -> 6, 5.
    if (log != 432165) { return 6; }

    // 3. Hash-indexed Map with f64 NaN/+-0.0, string keys, large-N insert/remove/reinsert, and in-place compaction.
    var fm = Map[f64, f64]();
    const nan1 = f64.fromBits(0x7FF8000000000001);
    const nan2 = f64.fromBits(0x7FF8000000000002);
    _ = fm.insert(nan1, 1.0);
    const prev = fm.insert(nan2, nan1);
    if (!prev.hasValue() || prev.value() != 1.0 || fm.len() != 1) { return 7; }
    // containsValue uses stored == query, so NaN value must NOT match NaN.
    if (fm.containsValue(nan2)) { return 8; }
    _ = fm.insert(0.0, 42.0);
    if (fm.get(-0.0) == nullptr || *fm.get(-0.0) != 42.0) { return 9; }

    var hm = Map[i32, i32].withCapacity(8);
    for (var i: i32 = 0; i < 8; i += 1) {
        _ = hm.insert(i, i * 100);
    }
    for (var i: i32 = 0; i < 6; i += 1) {
        const rm = hm.remove(i);
        if (!rm.hasValue() || rm.value() != i * 100) { return 10; }
    }
    for (var i: i32 = 100; i < 106; i += 1) {
        _ = hm.insert(i, i * 100);
    }
    // Compaction keeps capacity == 8 while holding 8 live entries in insertion order [6, 7, 100..105].
    if (hm.capacity() != 8 || hm.len() != 8) { return 11; }
    var expectedKeys: array[i32, 8] = [6, 7, 100, 101, 102, 103, 104, 105];
    var idx: usize = 0;
    for ((k, v) in hm) {
        if (k != expectedKeys[idx] || v != k * 100) { return 12; }
        idx += 1;
    }
    if (idx != 8) { return 13; }

    // Scale test: 500 keys in hash-indexed Map & Set.
    var bigMap = Map[i32, i32]();
    var bigSet = Set[i32]();
    for (var i: i32 = 0; i < 500; i += 1) {
        _ = bigMap.insert(i, i + 1);
        if (!bigSet.insert(i)) { return 14; }
    }
    for (var i: i32 = 0; i < 500; i += 2) {
        _ = bigMap.remove(i);
        if (!bigSet.remove(i)) { return 15; }
    }
    if (bigMap.len() != 250 || bigSet.len() != 250) { return 16; }
    for (var i: i32 = 0; i < 500; i += 1) {
        const want = (i % 2) != 0;
        if ((i in bigMap) != want || (i in bigSet) != want) { return 17; }
    }
    return 74;
}
)INK");
    }

    // Verify Arena bump-pointer slab reuse, over-alignment, oversized allocation preserving active slab space, reset, and move-assignment.
    TEST_F(Stage6SysrootFixture, ArenaBumpSlabReuseAlignmentOversizedAndReset)
    {
        checkNativeExample("std.memory", 75, R"INK(
from std.memory import Arena;

#[align(64)]
struct CacheLine {
    public var data: u64;
}

public func main() -> i32 {
    var arena = Arena();
    const a = arena.alloc[u32](1);
    const b = arena.alloc[u32](1);
    const addrA = ptrAddr(a.asPtr());
    const addrB = ptrAddr(b.asPtr());
    // Consecutive small allocations must come from the same 4096-byte bump slab.
    if (addrB != addrA + 4) { return 1; }

    // Over-aligned allocation must satisfy 64-byte alignment inside the same slab.
    const aligned = arena.alloc[CacheLine](2);
    const addrAligned = ptrAddr(aligned.asPtr());
    if ((addrAligned & 63) != 0) { return 2; }
    if (addrAligned < addrB || addrAligned - addrA >= 4096) { return 3; }

    // Oversized allocation (> 64KB) uses a dedicated slab without wasting the active slab's remaining space.
    const huge = arena.alloc[u8](100000);
    if (huge.len() != 100000) { return 4; }
    _ = new[huge.asMutPtr().add(99999)] u8(0xAB);
    if (huge[99999] != 0xAB) { return 5; }

    const c = arena.alloc[u32](1);
    const addrC = ptrAddr(c.asPtr());
    if (addrC < addrAligned || addrC - addrA >= 4096) { return 6; }

    // Move-assign transfers all slabs without moving live allocations; reset frees cleanly.
    _ = new[a.asMutPtr()] u32(12345);
    var other = Arena();
    other = move(arena);
    if (a[0] != 12345) { return 7; }
    other.reset();
    const afterReset = other.alloc[u64](8);
    if (afterReset.len() != 8) { return 8; }
    return 75;
}
)INK");
    }

    // Verify integer/char toString boundaries, RFC 3629 decodeUtf8Scalar validation, std.math fmod edge cases, private MutexGuard constructor, and ThreadPool null-entry trap.
    TEST_F(Stage6SysrootFixture, CoreFormattingUtf8MathFmodAndTaskHardening)
    {
        checkNativePackages({"std.math"}, 76, R"INK(
import std.math;
from std.core.util import decodeUtf8Scalar;

comptime {
    if (cast[i64](0).toString() != "0" || cast[i64](-1).toString() != "-1") { compileError("comptime int toString basic failed"); }
    if (i64.MIN.toString() != "-9223372036854775808" || i64.MAX.toString() != "9223372036854775807") { compileError("comptime i64 bounds failed"); }
    if (u64.MAX.toString() != "18446744073709551615" || i8.MIN.toString() != "-128") { compileError("comptime u64/i8 bounds failed"); }
    const ct2 = char.fromU32(0x00E9).value().toString();
    const ct3 = char.fromU32(0x4E2D).value().toString();
    const ct4 = char.fromU32(0x1F600).value().toString();
    if ('A'.toString() != "A" || ct2.len() != 2 || ct3.len() != 3 || ct4.len() != 4) {
        compileError("comptime char toString UTF-8 failed");
    }
}

public func main() -> i32 {
    // Runtime integer and char toString boundaries.
    const iMin: i64 = i64.MIN;
    const uMax: u64 = u64.MAX;
    const zero: i32 = 0;
    const negOne: i8 = -1;
    if (iMin.toString() != "-9223372036854775808") { return 1; }
    if (uMax.toString() != "18446744073709551615") { return 2; }
    if (zero.toString() != "0" || negOne.toString() != "-1") { return 3; }

    const c1: char = 'Z';
    const c2: char = char.fromU32(0x00E9).value();
    const c3: char = char.fromU32(0x4E2D).value();
    const c4: char = char.fromU32(0x1F600).value();
    const s2 = c2.toString();
    const s3 = c3.toString();
    const s4 = c4.toString();
    if (c1.toString() != "Z" || s2.len() != 2 || s2.bytes()[0] != 0xC3 || s2.bytes()[1] != 0xA9) { return 4; }
    if (s3.len() != 3 || s3.bytes()[0] != 0xE4 || s3.bytes()[1] != 0xB8 || s3.bytes()[2] != 0xAD) { return 4; }
    if (s4.len() != 4 || s4.bytes()[0] != 0xF0 || s4.bytes()[1] != 0x9F || s4.bytes()[2] != 0x98 || s4.bytes()[3] != 0x80) { return 4; }
    const hay = "a" + s3 + "b";
    if (!(c3 in hay) || ('x' in hay)) { return 5; }

    // RFC 3629 UTF-8 decoder rejects truncated, overlong, surrogate, and > U+10FFFF sequences.
    const trunc2: array[u8, 1] = [0xC2];
    const overlong2: array[u8, 2] = [0xC0, 0xAF];
    const overlong3: array[u8, 3] = [0xE0, 0x80, 0x80];
    const surrogate: array[u8, 3] = [0xED, 0xA0, 0x80];
    const tooHigh: array[u8, 4] = [0xF4, 0x90, 0x80, 0x80];
    const valid4: array[u8, 4] = [0xF0, 0x9F, 0x98, 0x80];
    if (decodeUtf8Scalar(trunc2, 0).hasValue()) { return 6; }
    if (decodeUtf8Scalar(overlong2, 0).hasValue()) { return 7; }
    if (decodeUtf8Scalar(overlong3, 0).hasValue()) { return 8; }
    if (decodeUtf8Scalar(surrogate, 0).hasValue()) { return 9; }
    if (decodeUtf8Scalar(tooHigh, 0).hasValue()) { return 10; }
    const ok4 = decodeUtf8Scalar(valid4, 0);
    if (!ok4.hasValue()) { return 11; }
    const (cp, step) = ok4.value();
    if (cp != 0x1F600 || step != 4) { return 12; }

    // std.math fmod edge cases (sign of zero, NaN, inf, subnormals, large exponent gap).
    const negEq: f64 = -4.0;
    const zRem = negEq.fmod(4.0);
    if (zRem.toBits() != 0x8000000000000000) { return 13; }
    const nanRem = f64.INF.fmod(2.0);
    if (nanRem == nanRem) { return 14; }
    const subA = f64.fromBits(5);
    const subB = f64.fromBits(2);
    if (subA.fmod(subB).toBits() != 1) { return 15; }
    const big = f64.fromBits(0x7FE0000000000000);
    const tiny = f64.fromBits(0x0010000000000000);
    if (big.fmod(tiny).toBits() != 0) { return 16; }
    const f32A: f32 = -5.5;
    if (f32A.fmod(2.0) != -1.5) { return 17; }

    return 76;
}
)INK");

        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        // MutexGuard must not be publicly default-constructible.
        const fs::path BadGuardSrc = Temp.path() / "bad_guard.ink";
        writeFile(BadGuardSrc, "from std.concurrency import MutexGuard;\npublic func main() -> i32 { var g = MutexGuard(); _ = move(g); return 0; }\n");
        std::vector<std::string> BadGuardArgs = {pathString(BadGuardSrc), "--sysroot", pathString(SysrootDir), "--emit=hir", "-o", pathString(Temp.path() / "bad_guard.hir")};
        for (const auto& F : stdDepFlags({"std.concurrency"}))
        {
            BadGuardArgs.push_back(F);
        }
        const auto BadGuardRes = runProcess(inkcExe(), BadGuardArgs, 30000U);
        ASSERT_TRUE(BadGuardRes.Launched && BadGuardRes.Exited);
        EXPECT_EQ(BadGuardRes.ExitCode, core::ToolExitCode::CheckFailed) << BadGuardRes.Stderr;

        // ThreadPool.submit with null entry must trap ContractAssertion (11) cleanly on the caller thread.
        const fs::path NullEntrySrc = Temp.path() / "null_entry.ink";
        writeFile(NullEntrySrc, "from std.task import ThreadPool;\npublic func main() -> i32 {\n    var pool = ThreadPool(1);\n    const entry: func_ptr(i32) -> i32 = nullptr;\n    _ = pool.submit[i32, i32](entry, 7);\n    return 0;\n}\n");
        const fs::path NullEntryExe = Temp.path() / "null_entry.exe";
        std::vector<std::string> TrapArgs = {pathString(NullEntrySrc), "--sysroot", pathString(SysrootDir), "--crate-type=bin", "--emit=link", defaultLinkerFlag(), "-o", pathString(NullEntryExe)};
        for (const auto& F : stdDepFlags({"std.task"}))
        {
            TrapArgs.push_back(F);
        }
        const auto LinkRes = runProcess(inkcExe(), TrapArgs, 60000U);
        ASSERT_TRUE(LinkRes.Launched && LinkRes.Exited);
        ASSERT_EQ(LinkRes.ExitCode, core::ToolExitCode::Success) << LinkRes.Stderr;
        const auto TrapRes = runWithTrapPipe(NullEntryExe, {});
        ASSERT_TRUE(TrapRes.Launched && TrapRes.Exited);
        EXPECT_TRUE(TrapRes.GotTrapPacket);
        EXPECT_EQ(TrapRes.TrapCode, 11U);
    }

    // Exercise P0 standard library packages (core, hash, memory, fmt, io, debug, test) end-to-end in a native binary.
    TEST_F(Stage6SysrootFixture, StdlibP0CoreMemoryHashFmtIoDebugTest)
    {
        checkNativePackages({"std.debug", "std.hash", "std.memory", "std.collections", "std.fmt", "std.io", "std.test"}, 90, R"INK(
from std.core import Display, Hashable, Hasher, ManuallyDrop, MaybeUninit, Ordering, Result, SimpleError, TextSink, clamp, fromUtf8, max, min;
from std.debug import Backtrace, assert, debugAssert;
from std.hash import FnvHasher, SipHasher, hashBytes, hashInto, hashValue, hashValueDeterministic;
from std.memory import Arc, Arena, Box, PoolAllocator, Rc;
from std.fmt import StringBuilder, format, join, replace, split;
from std.fmt.strconv import formatBinary, formatHex, parseBool, parseF64, parseI64, parseU64;
from std.io import BufReader, BufWriter, ByteBuffer, Cursor, Discard, Empty, LimitReader, SeekFrom, copy, readAll, readExact, readToString, writeAll;
from std.test import assertApproxEq, assertContains, assertEq, assertErr, assertLt, assertNe, assertNone, assertOk, assertSome;

public struct CustomKey : Hashable, Display {
    public var id: i32;
    public var tag: string;

    public func __construct__(&self, id: i32, tag: string) -> void {
        self.id = id;
        self.tag = tag;
    }

    public func hash(&const self, hasher: &Hasher) -> void {
        hashInto(self.id, hasher);
        hashInto(self.tag, hasher);
    }

    public func formatTo(&const self, out: &TextSink) -> void {
        out.writeStr("Key(");
        out.writeStr(self.id.toString());
        out.writeStr(":");
        out.writeStr(self.tag);
        out.writeStr(")");
    }

    public func __eq__(&const self, other: &const Self) -> bool {
        return self.id == other.id && self.tag == other.tag;
    }
}

public func main() -> i32 {
    // std.core Result, optional, Ordering, numeric & string extensions.
    assertEq(min[i32](7, 3), cast[i32](3));
    assertEq(max[i32](7, 3), cast[i32](7));
    assertEq(clamp[i32](15, 0, 10), cast[i32](10));
    if (Ordering.Less == Ordering.Greater) { return 1; }
    var okRes = Result[i32, SimpleError].ok(21);
    assertOk(okRes);
    var mapped = move(okRes).map[i32](lambda(v: i32) -> i32 => v * 2);
    assertEq(mapped.value(), cast[i32](42));
    var errRes = Result[i32, SimpleError].err(SimpleError("boom"));
    assertErr(errRes);
    assertEq(move(errRes).valueOr(99), cast[i32](99));
    var optA = optional[i32](11);
    var optB = optional[i32](11);
    assertSome(optA);
    if (!(optA == optB)) { return 2; }
    var optNone = optional[i32]();
    assertNone(optNone);
    assertEq(move(optNone).valueOr(5), cast[i32](5));
    const u: u64 = 0xFF;
    assertEq(u.countOnes(), cast[u32](8));
    assertEq(u.wrappingAdd(1), cast[u64](256));
    assertEq(u.saturatingSub(500), cast[u64](0));
    const hay: string = "  Hello Ink  ";
    if (hay.trim() != "Hello Ink") { return 3; }
    if (!hay.contains("Ink") || !hay.trim().startsWith("Hello") || !hay.trim().endsWith("Ink")) { return 4; }
    const utfOk = fromUtf8("utf8-ok".bytes());
    assertOk(utfOk);
    if (utfOk.value() != "utf8-ok") { return 5; }

    // MaybeUninit & ManuallyDrop.
    var mu = MaybeUninit[i32].newValue(123);
    assertEq(move(mu).assumeInit(), cast[i32](123));
    var md = ManuallyDrop[i32](456);
    assertEq(move(md).intoInner(), cast[i32](456));

    // std.hash SipHasher, FnvHasher, custom Hashable.
    const k1 = CustomKey(7, "alpha");
    const k2 = CustomKey(7, "alpha");
    const k3 = CustomKey(8, "alpha");
    assertEq(hashValueDeterministic(k1), hashValueDeterministic(k2));
    assertNe(hashValueDeterministic(k1), hashValueDeterministic(k3));
    assertEq(hashValue(k1), hashValue(k2));
    var sip1 = SipHasher.withKeys(1, 2);
    sip1.write("abc".bytes());
    var sip2 = SipHasher.withKeys(1, 2);
    sip2.write("abc".bytes());
    assertEq(sip1.finish(), sip2.finish());
    var fnv = FnvHasher();
    fnv.writeU64(42);
    assertNe(fnv.finish(), cast[u64](0));
    assertNe(hashBytes("ink".bytes()), cast[u64](0));

    // std.memory Box, Rc/Weak, Arc/ArcWeak, Arena, PoolAllocator.
    var b = Box[i32].make(cast[i32](77));
    assertEq(*b, cast[i32](77));
    assertEq(move(b).take(), cast[i32](77));
    var rc1 = Rc[i32].make(cast[i32](55));
    var rc2 = rc1.clone();
    assertEq(rc1.strongCount(), cast[usize](2));
    var wk = rc1.downgrade();
    var up = wk.upgrade();
    assertSome(up);
    assertEq(up.value().get(), cast[i32](55));
    assertEq(rc2.get(), cast[i32](55));
    var arc1 = Arc[i32].make(cast[i32](88));
    var arc2 = arc1.clone();
    assertEq(arc1.strongCount(), cast[usize](2));
    var awk = arc1.downgrade();
    var aup = awk.upgrade();
    assertSome(aup);
    assertEq(aup.value().get(), cast[i32](88));
    assertEq(arc2.get(), cast[i32](88));
    var arena = Arena();
    const cp = arena.checkpoint();
    const p1 = arena.create[i64](999);
    assertEq(*p1, cast[i64](999));
    arena.rewind(cp);
    const p2 = arena.create[i64](1001);
    assertEq(*p2, cast[i64](1001));
    var pool = PoolAllocator(16, 8, 4);
    const slot1 = pool.allocBlock();
    const slot2 = pool.allocBlock();
    if (slot1 == nullptr || slot2 == nullptr || slot1 == slot2) { return 6; }
    pool.freeBlock(slot1);
    const slot3 = pool.allocBlock();
    if (slot3 == nullptr) { return 7; }
    pool.freeBlock(slot2);
    pool.freeBlock(slot3);

    // std.fmt formatting & strconv.
    const formatted = format("key={} hex={:04x} pi={:.2} dbg={:?}", k1, cast[u32](42), 3.14159, "hi");
    assertContains(formatted, "Key(7:alpha)");
    assertContains(formatted, "002a");
    assertContains(formatted, "3.14");
    assertContains(formatted, "\"hi\"");
    assertEq(formatHex(255), "ff");
    assertEq(formatBinary(10), "1010");
    assertEq(parseI64("-12345").value(), cast[i64](-12345));
    assertEq(parseU64("67890").value(), cast[u64](67890));
    assertApproxEq(parseF64("2.5").value(), 2.5, 0.0001);
    assertEq(parseBool("true").value(), true);
    const parts = split("a,b,c", ",");
    assertEq(parts.len(), cast[usize](3));
    assertEq(join(parts.asSlice(), "-"), "a-b-c");
    assertEq(replace("foo bar foo", "foo", "baz"), "baz bar baz");
    var sb = StringBuilder();
    sb.pushStr("ok");
    assertEq(sb.toString(), "ok");

    // std.io ByteBuffer, Cursor, BufReader, BufWriter, LimitReader, copy/readToString/readExact.
    var rawBuf = ByteBuffer();
    {
        var bw = BufWriter(rawBuf, 8);
        assertOk(writeAll(bw, "hello\nworld\n".bytes()));
        assertOk(bw.flush());
    }
    assertEq(rawBuf.len(), cast[usize](12));
    var cur = Cursor(rawBuf.asSlice());
    var br = BufReader(cur, 4);
    const line1 = br.readLine();
    assertOk(line1);
    assertSome(line1.value());
    assertEq(line1.value().value(), "hello");
    var rest = readToString(br);
    assertOk(rest);
    assertEq(rest.value(), "world\n");
    assertOk(cur.seek(SeekFrom.start(0)));
    var lim = LimitReader(cur, 5);
    var head = readAll(lim);
    assertOk(head);
    assertEq(head.value().len(), cast[usize](5));
    assertOk(cur.seek(SeekFrom.start(0)));
    var exactArr: array[u8, 5] = [0; 5];
    assertOk(readExact(cur, exactArr));
    if (exactArr[0] != 104 || exactArr[4] != 111) { return 8; }
    var dstBuf = ByteBuffer();
    assertOk(cur.seek(SeekFrom.start(0)));
    const copied = copy(dstBuf, cur);
    assertOk(copied);
    assertEq(copied.value(), cast[u64](12));
    var disc = Discard();
    var emp = Empty();
    assertEq(copy(disc, emp).value(), cast[u64](0));

    // std.debug & std.test sanity.
    assert(true);
    debugAssert(1 < 2);
    assertLt(cast[i32](1), cast[i32](2));
    const bt = Backtrace.capture(0);
    _ = bt.len();
    return 90;
}
)INK");
    }

    // Exercise P1 standard library packages (collections, algo, math, time, path, fs, env, process, ffi) end-to-end.
    TEST_F(Stage6SysrootFixture, StdlibP1CollectionsAlgoMathTimePathFsEnvProcFfi)
    {
        checkNativePackages({"std.collections", "std.algo", "std.math", "std.time", "std.path", "std.fs", "std.env", "std.process", "std.ffi", "std.test"}, 91, R"INK(
from std.collections import BTreeMap, BTreeSet, BinaryHeap, BitSet, Deque, List, Map, Set;
from std.algo import binarySearch, equal, isSorted, lowerBound, maxElement, minElement, nthElement, partition, reverse, rotateLeft, sort, stableSort, upperBound;
from std.math import PI, abs, ceil, cos, divCeil, exp, floor, gcd, hypot, ilog2, ipow, isqrt, lcm, log, pow, round, sin, sqrt;
from std.time import DateTime, Duration, Instant, SystemTime, sleep;
from std.path import PathBuf;
from std.fs import File, OpenOptions, appendFile, copyFile, createDirAll, exists, isDir, isFile, metadata, readDir, readToString, removeDirAll, rename, writeString;
from std.env import archName, cpuCount, currentDir, currentExe, getVar, osName, removeVar, setVar, tempDir;
from std.process import Command, pid;
from std.ffi import CString, fromUtf16, toUtf16Z;
from std.io import SeekFrom, readToString as ioReadToString, writeAll;
from std.test import assertApproxEq, assertEq, assertOk, assertSome;

public func main() -> i32 {
    // std.collections: List, Map, Set, Deque, BinaryHeap, BTreeMap, BTreeSet, BitSet.
    var lst = List[i32]();
    lst.push(5); lst.push(1); lst.push(3); lst.push(1); lst.push(4);
    lst.sort();
    lst.dedup();
    assertEq(lst.len(), cast[usize](4));
    assertEq(lst[0], cast[i32](1));
    assertEq(lst[3], cast[i32](5));
    lst.reverse();
    assertEq(lst[0], cast[i32](5));
    var lstClone = lst.clone();
    if (!(lst == lstClone)) { return 1; }

    var mp = Map[string, i32]();
    _ = mp.insert("one", 1);
    _ = mp.insert("two", 2);
    _ = mp.insert("three", 3);
    assertEq(mp.getOrInsert("two", 99), cast[i32](2));
    assertEq(mp.getOrInsert("four", 4), cast[i32](4));
    assertEq(mp.len(), cast[usize](4));
    var sumVals: i32 = 0;
    for (entry in mp) {
        const (_, val) = entry;
        sumVals += val;
    }
    assertEq(sumVals, cast[i32](10));

    var s1 = Set[i32]();
    _ = s1.insert(1); _ = s1.insert(2); _ = s1.insert(3);
    var s2 = Set[i32]();
    _ = s2.insert(2); _ = s2.insert(3); _ = s2.insert(4);
    const inter = s1.intersectionWith(s2);
    const uni = s1.unionWith(s2);
    const diff = s1.differenceWith(s2);
    assertEq(inter.len(), cast[usize](2));
    assertEq(uni.len(), cast[usize](4));
    assertEq(diff.len(), cast[usize](1));
    if (!diff.contains(1)) { return 2; }

    var dq = Deque[i32]();
    dq.pushBack(2); dq.pushFront(1); dq.pushBack(3); dq.pushFront(0);
    assertEq(dq.popFront().value(), cast[i32](0));
    assertEq(dq.popBack().value(), cast[i32](3));
    assertEq(dq.len(), cast[usize](2));

    var heap = BinaryHeap[i32]();
    heap.push(3); heap.push(10); heap.push(5); heap.push(1);
    assertEq(heap.pop().value(), cast[i32](10));
    assertEq(heap.pop().value(), cast[i32](5));
    assertEq(heap.pop().value(), cast[i32](3));
    assertEq(heap.pop().value(), cast[i32](1));

    var btm = BTreeMap[i32, string]();
    _ = btm.insert(30, "c");
    _ = btm.insert(10, "a");
    _ = btm.insert(20, "b");
    assertEq(btm.len(), cast[usize](3));
    assertEq(*btm.get(20), "b");
    const bKeys = btm.keys();
    assertEq(bKeys[0], cast[i32](10));
    assertEq(bKeys[1], cast[i32](20));
    assertEq(bKeys[2], cast[i32](30));

    var bts = BTreeSet[i32]();
    _ = bts.insert(5); _ = bts.insert(2); _ = bts.insert(8);
    assertEq(bts.len(), cast[usize](3));
    if (!bts.contains(5) || bts.contains(4)) { return 3; }

    var bs = BitSet.withBits(128);
    bs.set(1); bs.set(64); bs.set(127);
    assertEq(bs.countOnes(), cast[usize](3));
    if (!bs.test(64) || bs.test(63)) { return 4; }
    bs.clearBit(64);
    assertEq(bs.countOnes(), cast[usize](2));

    // std.algo.
    var arr: array[i32, 6] = [9, 2, 7, 2, 5, 1];
    const arrMut: mut_slice[i32] = arr;
    sort[i32](arrMut);
    const arrRo: slice[i32] = arr;
    if (!isSorted[i32](arrRo)) { return 5; }
    assertEq(lowerBound[i32](arrRo, 2), cast[usize](1));
    assertEq(upperBound[i32](arrRo, 2), cast[usize](3));
    assertSome(binarySearch[i32](arrRo, 7));
    assertEq(arr[minElement[i32](arrRo).value()], cast[i32](1));
    assertEq(arr[maxElement[i32](arrRo).value()], cast[i32](9));
    rotateLeft[i32](arrMut, 2);
    assertEq(arr[0], cast[i32](2));
    reverse[i32](arrMut);
    stableSort[i32](arrMut);
    const arrCopy: array[i32, 6] = [1, 2, 2, 5, 7, 9];
    const arrCopyRo: slice[i32] = arrCopy;
    if (!equal[i32](arrRo, arrCopyRo)) { return 6; }
    var partArr: array[i32, 5] = [5, 1, 4, 2, 3];
    const partMut: mut_slice[i32] = partArr;
    const pIdx = partition[i32](partMut, lambda(x: &const i32) -> bool => x < 3);
    assertEq(pIdx, cast[usize](2));
    nthElement[i32](partMut, 2);
    assertEq(partArr[2], cast[i32](3));

    // std.math.
    assertApproxEq(sin(PI / 2.0), 1.0, 0.000001);
    assertApproxEq(cos(0.0), 1.0, 0.000001);
    assertApproxEq(sqrt(16.0), 4.0, 0.000001);
    assertApproxEq(pow(2.0, 10.0), 1024.0, 0.000001);
    assertApproxEq(log(exp(3.0)), 3.0, 0.000001);
    assertApproxEq(hypot(3.0, 4.0), 5.0, 0.000001);
    assertApproxEq(floor(3.9), 3.0, 0.000001);
    assertApproxEq(ceil(3.1), 4.0, 0.000001);
    assertApproxEq(round(3.6), 4.0, 0.000001);
    assertApproxEq(abs(-7.5), 7.5, 0.000001);
    assertEq(gcd(48, 18), cast[u64](6));
    assertEq(lcm(12, 18), cast[u64](36));
    assertEq(isqrt(81), cast[u64](9));
    assertEq(ilog2(1024), cast[u32](10));
    assertEq(ipow(3, 4), cast[i64](81));
    assertEq(divCeil(10, 3), cast[u64](4));

    // std.time.
    const t0 = Instant.now();
    sleep(Duration.fromMillis(5));
    if (t0.elapsed().asMillis() < 1) { return 7; }
    const sys = SystemTime.now();
    if (sys.unixSeconds() < 1577836800) { return 8; }
    const dtRes = DateTime.parseRfc3339("2024-02-29T12:34:56Z");
    assertOk(dtRes);
    const dt = dtRes.value();
    assertEq(dt.year, cast[i32](2024));
    assertEq(dt.month, cast[u32](2));
    assertEq(dt.day, cast[u32](29));
    assertEq(dt.toRfc3339(), "2024-02-29T12:34:56Z");

    // std.path, std.env, std.fs.
    var p = PathBuf("alpha").join("beta").join("file.txt");
    assertEq(p.fileName().value(), "file.txt");
    assertEq(p.fileStem().value(), "file");
    assertEq(p.extension().value(), "txt");
    assertEq(p.withExtension("json").fileName().value(), "file.json");
    assertEq(PathBuf("a/b/../c/./d").normalize().toSlash(), "a/c/d");

    if (osName().len() == 0 || archName().len() == 0 || cpuCount() == 0) { return 9; }
    assertOk(currentDir());
    assertOk(currentExe());
    assertOk(setVar("INK_STD_P1_TEST_VAR", "hello_env"));
    assertEq(getVar("INK_STD_P1_TEST_VAR").value(), "hello_env");
    assertOk(removeVar("INK_STD_P1_TEST_VAR"));
    if (getVar("INK_STD_P1_TEST_VAR").hasValue()) { return 10; }

    const rootDir = tempDir().value().join("ink_std_p1_fs_" + pid().toString());
    if (exists(rootDir.toString())) { _ = removeDirAll(rootDir.toString()); }
    assertOk(createDirAll(rootDir.join("sub").toString()));
    if (!isDir(rootDir.toString())) { return 11; }
    const f1 = rootDir.join("sub").join("a.txt").toString();
    const f2 = rootDir.join("sub").join("b.txt").toString();
    const f3 = rootDir.join("sub").join("c.txt").toString();
    assertOk(writeString(f1, "hello"));
    assertOk(appendFile(f1, " world".bytes()));
    if (!isFile(f1)) { return 12; }
    assertEq(readToString(f1).value(), "hello world");
    assertEq(metadata(f1).value().size, cast[u64](11));
    assertOk(copyFile(f1, f2));
    assertOk(rename(f2, f3));
    assertEq(readToString(f3).value(), "hello world");
    {
        var opts = OpenOptions();
        _ = opts.read(true).write(true);
        var fRes = opts.open(f3);
        assertOk(fRes);
        var fh = fRes.take();
        assertOk(fh.seek(SeekFrom.start(6)));
        assertOk(writeAll(fh, "INK!!".bytes()));
        assertOk(fh.seek(SeekFrom.start(0)));
        assertEq(ioReadToString(fh).value(), "hello INK!!");
    }
    var dirRes = readDir(rootDir.join("sub").toString());
    assertOk(dirRes);
    var rd = dirRes.take();
    var entryCount: usize = 0;
    while (true) {
        var next = rd.next();
        if (!next.hasValue()) { break; }
        entryCount += 1;
    }
    if (entryCount < 2) { return 13; }
    assertOk(removeDirAll(rootDir.toString()));

    // std.process.
    if (pid() == 0) { return 14; }
    var cmd = if (osName() == "windows") Command("cmd.exe") else Command("/bin/sh");
    if (osName() == "windows") {
        _ = cmd.arg("/C").arg("echo ink_proc_ok");
    } else {
        _ = cmd.arg("-c").arg("echo ink_proc_ok");
    }
    var outRes = cmd.output();
    assertOk(outRes);
    var out = outRes.take();
    if (!out.status.success()) { return 15; }
    if (!out.stdoutString().contains("ink_proc_ok")) { return 16; }

    // std.ffi.
    var csRes = CString.fromString("hello_ffi");
    assertOk(csRes);
    const cs = csRes.take();
    assertEq(cs.asCStr().len(), cast[usize](9));
    assertEq(cs.asCStr().toString().value(), "hello_ffi");
    if (!CString.fromString("bad\0nul").isErr()) { return 17; }
    var u16zRes = toUtf16Z("Ink-中文-😀");
    assertOk(u16zRes);
    const u16z = u16zRes.take();
    const back = fromUtf16(u16z.asSlice()[0..(u16z.len() - 1)]);
    assertOk(back);
    assertEq(back.value(), "Ink-中文-😀");
    return 91;
}
)INK");
    }

    // Exercise P2 standard library packages (concurrency, task, iter, net, rand, unicode, encoding) end-to-end.
    TEST_F(Stage6SysrootFixture, StdlibP2ConcurrencyTaskIterNetRandUnicodeEncoding)
    {
        checkNativePackages({"std.collections", "std.memory", "std.time", "std.concurrency", "std.task", "std.iter", "std.net", "std.rand", "std.unicode", "std.encoding", "std.test"}, 92, R"INK(
from std.collections import List;
from std.memory import Arc;
from std.time import Duration;
from std.concurrency import Atomic, Barrier, Latch, LockedMutex, MemoryOrder, Once, OnceCell, RwLock, Semaphore, Thread, channel, oneshot;
from std.task import AsyncMutex, AsyncNotify, AsyncSemaphore, CancellationSource, LocalExecutor, MultiThreadExecutor, Task, asyncChannel, run, sleepDuration;
from std.iter import iterRange, iterSlice;
from std.net import AsyncTcpListener, AsyncTcpStream, IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, TcpListener, TcpStream, UdpSocket;
from std.rand import OsRng, Pcg64, Xoshiro256, nextF64, rangeU64, shuffle;
from std.unicode import decodeUtf16, decodeUtf32, encodeUtf16, encodeUtf32, isAlphabetic, isDecimalDigit, toLowercase, toUppercase, trimWhitespace, validateUtf8;
from std.encoding.endian import ByteReader, ByteWriter, readU32Be, readU32Le, writeU32Be, writeU32Le;
from std.encoding.hex import decode as decodeHex, encode as encodeHex;
from std.encoding.base64 import decode as decodeBase64, decodeUrl as decodeBase64Url, encode as encodeBase64, encodeUrl as encodeBase64Url;
from std.encoding.url import encodeQuery, parseQuery, percentDecode, percentEncode;
from std.encoding.json import JsonValue, fromJson, parse as parseJson, stringify as stringifyJson, toJson;
from std.io import readExact, writeAll;
from std.test import assertEq, assertOk, assertSome;

public struct JsonItem {
    public var name: string;
    public var score: i64;
    public var active: bool;

    public func __construct__(&self, name: string, score: i64, active: bool) -> void {
        self.name = name;
        self.score = score;
        self.active = active;
    }
}

private async func asyncSyncWorkflow() -> Task[i32] {
    await sleepDuration(Duration.fromMillis(2));
    const cs = CancellationSource();
    const tok = cs.token();
    if (tok.isCancelled()) { return -1; }
    cs.cancel();
    if (!tok.isCancelled()) { return -2; }
    await tok.cancelled();

    const notify = AsyncNotify();
    notify.notifyOne();
    await notify.notified();

    const sem = AsyncSemaphore(2);
    var p1 = await sem.acquire();
    assertEq(sem.available(), cast[usize](1));
    move(p1).release();
    assertEq(sem.available(), cast[usize](2));

    const am = AsyncMutex[i32](10);
    {
        var g = await am.lock();
        g.getMut() = 25;
    }
    {
        var g = await am.lock();
        if (g.get() != 25) { return -3; }
    }

    var (tx, rx) = asyncChannel[i32](2);
    _ = await tx.send(7);
    _ = await tx.send(8);
    tx.close();
    const a = (await rx.recv()).value();
    const b = (await rx.recv()).value();
    return a + b;
}

private async func asyncLoopbackEcho() -> Task[bool] {
    var lRes = AsyncTcpListener.bind(SocketAddr.v4(127, 0, 0, 1, 0));
    if (lRes.isErr()) { return false; }
    var listener = lRes.take();
    const addr = listener.localAddr();

    var clientHandle = Thread.spawn[bool](lambda[addr]() -> bool {
        var cRes = TcpStream.connect(addr);
        if (cRes.isErr()) { return false; }
        var stream = cRes.take();
        if (writeAll(stream, "PING".bytes()).isErr()) { return false; }
        var buf: array[u8, 4] = [0; 4];
        if (readExact(stream, buf).isErr()) { return false; }
        return buf[0] == 80 && buf[1] == 79 && buf[2] == 78 && buf[3] == 71;
    });

    var accRes = await listener.accept();
    if (accRes.isErr()) { _ = move(clientHandle).join(); return false; }
    var (serverStream, _) = accRes.take();
    var req: array[u8, 4] = [0; 4];
    var got: usize = 0;
    while (got < 4) {
        const reqMut: mut_slice[u8] = req;
        var r = await serverStream.read(reqMut[got..4]);
        if (r.isErr() || r.value() == 0) { break; }
        got += r.value();
    }
    const wr = await serverStream.writeAll("PONG".bytes());
    const clientOk = move(clientHandle).join();
    return got == 4 && wr.isOk() && clientOk;
}

public func main() -> i32 {
    // std.concurrency: Atomic, LockedMutex, RwLock, Semaphore, Barrier, Latch, Once, OnceCell, Thread, channel, oneshot.
    var atom = Atomic[i64](10);
    assertEq(atom.fetchAdd(5), cast[i64](10));
    assertEq(atom.fetchSub(3), cast[i64](15));
    assertEq(atom.load(), cast[i64](12));

    var lm = LockedMutex[i32](100);
    {
        var g = lm.lock();
        g.getMut() += 23;
    }
    assertEq(lm.lock().get(), cast[i32](123));

    var rw = RwLock[i32](50);
    {
        var wg = rw.write();
        wg.getMut() = 60;
    }
    assertEq(rw.read().get(), cast[i32](60));

    var sem = Semaphore(1);
    sem.acquire();
    if (sem.tryAcquire()) { return 1; }
    sem.release(1);
    if (!sem.tryAcquire()) { return 2; }
    sem.release(1);

    const once = Once();
    const cell = OnceCell[i32]();
    var counter = Atomic[i32](0);
    const cPtr = addrOf(counter);
    once.callOnce(lambda[cPtr]() -> void { _ = cPtr->fetchAdd(1); });
    once.callOnce(lambda[cPtr]() -> void { _ = cPtr->fetchAdd(1); });
    assertEq(counter.load(), cast[i32](1));
    assertEq(cell.getOrInit(lambda() -> i32 => 42), cast[i32](42));

    var (tx, rx) = channel[i32](4);
    var tHandle = Thread.spawn[i32](lambda[tx = move(tx)]() -> i32 {
        _ = tx.send(10);
        _ = tx.send(20);
        tx.close();
        return 30;
    });
    const m1 = rx.recv().value();
    const m2 = rx.recv().value();
    const joined = move(tHandle).join();
    assertEq(m1 + m2 + joined, cast[i32](60));

    var (otx, orx) = oneshot[i32]();
    var oh = Thread.spawnVoid(lambda[otx = move(otx)]() -> void { _ = otx.send(77); });
    assertEq(orx.recv().value(), cast[i32](77));
    move(oh).join();

    var latch = Arc[Latch].make(cast[usize](1));
    const latchClone = latch.clone();
    var lh = Thread.spawnVoid(lambda[latchClone = move(latchClone)]() -> void { latchClone.get().countDown(); });
    latch.get().wait();
    move(lh).join();

    var bar = Arc[Barrier].make(cast[usize](2));
    const barClone = bar.clone();
    var bh = Thread.spawnVoid(lambda[barClone = move(barClone)]() -> void { _ = barClone.get().wait(); });
    _ = bar.get().wait();
    move(bh).join();

    // std.task async primitives & MultiThreadExecutor.
    assertEq(run[i32](asyncSyncWorkflow()), cast[i32](15));
    var mtExec = MultiThreadExecutor(2);
    assertEq(mtExec.blockOn[i32](asyncSyncWorkflow()), cast[i32](15));
    mtExec.shutdown();

    // std.iter lazy pipeline.
    const total = iterRange(1, 11)
        .filter(lambda(x: &const i64) -> bool => (x % 2) == 0)
        .map[i64](lambda(x: i64) -> i64 => x * x)
        .sum();
    assertEq(total, cast[i64](220));
    const arr: array[i32, 4] = [10, 20, 30, 40];
    const arrView: slice[i32] = arr;
    const enumList = iterSlice[i32](arrView).skip(1).take(2).enumerate().collectList();
    assertEq(enumList.len(), cast[usize](2));
    const (e0Idx, e0Val) = enumList[0];
    const (e1Idx, e1Val) = enumList[1];
    assertEq(e0Idx, cast[usize](0));
    assertEq(e0Val, cast[i32](20));
    assertEq(e1Idx, cast[usize](1));
    assertEq(e1Val, cast[i32](30));

    // std.net addresses + loopback UDP + loopback sync TCP + loopback async TCP.
    const v4 = Ipv4Addr.parse("127.0.0.1").value();
    if (!v4.isLoopback() || v4.toString() != "127.0.0.1") { return 3; }
    const v6 = Ipv6Addr.parse("::1").value();
    if (!v6.isLoopback()) { return 4; }
    const sa = SocketAddr.parse("127.0.0.1:8080").value();
    assertEq(sa.port, cast[u16](8080));
    if (!sa.ip.isV4() || IpAddr.parse("127.0.0.1").value() != sa.ip) { return 5; }

    var udpServerRes = UdpSocket.bind(SocketAddr.v4(127, 0, 0, 1, 0));
    assertOk(udpServerRes);
    var udpServer = udpServerRes.take();
    var udpClientRes = UdpSocket.bind(SocketAddr.v4(127, 0, 0, 1, 0));
    assertOk(udpClientRes);
    var udpClient = udpClientRes.take();
    assertEq(udpClient.sendTo("udp_hi".bytes(), udpServer.localAddr()).value(), cast[usize](6));
    var udpBuf: array[u8, 16] = [0; 16];
    var uRecvRes = udpServer.recvFrom(udpBuf);
    assertOk(uRecvRes);
    const (uLen, _) = uRecvRes.take();
    assertEq(uLen, cast[usize](6));

    var tcpListenerRes = TcpListener.bind(SocketAddr.v4(127, 0, 0, 1, 0));
    assertOk(tcpListenerRes);
    var tcpListener = tcpListenerRes.take();
    const tcpAddr = tcpListener.localAddr();
    var tcpClientThread = Thread.spawn[bool](lambda[tcpAddr]() -> bool {
        var cliRes = TcpStream.connect(tcpAddr);
        if (cliRes.isErr()) { return false; }
        var cli = cliRes.take();
        _ = writeAll(cli, "TCP!".bytes());
        var rep: array[u8, 4] = [0; 4];
        _ = readExact(cli, rep);
        return rep[0] == 84 && rep[3] == 33;
    });
    var accRes = tcpListener.accept();
    assertOk(accRes);
    var (srvConn, _) = accRes.take();
    var srvBuf: array[u8, 4] = [0; 4];
    assertOk(readExact(srvConn, srvBuf));
    assertOk(writeAll(srvConn, srvBuf));
    if (!move(tcpClientThread).join()) { return 6; }
    if (!run[bool](asyncLoopbackEcho())) { return 7; }

    // std.rand.
    var rng = Xoshiro256.fromSeed(123456);
    var pcg = Pcg64.fromSeed(123456);
    _ = pcg.nextU64();
    const fVal = nextF64(rng);
    if (fVal < 0.0 || fVal >= 1.0) { return 8; }
    const rVal = rangeU64(rng, 10, 20);
    if (rVal < 10 || rVal >= 20) { return 9; }
    var shuf: array[i32, 5] = [1, 2, 3, 4, 5];
    const shufView: mut_slice[i32] = shuf;
    shuffle[i32](rng, shufView);
    var osRng = OsRng();
    var ent: array[u8, 16] = [0; 16];
    assertOk(osRng.tryFillBytes(ent));

    // std.unicode.
    assertOk(validateUtf8("Hello 世界".bytes()));
    const u16s = encodeUtf16("Hi😀");
    assertEq(decodeUtf16(u16s.asSlice()).value(), "Hi😀");
    const u32s = encodeUtf32("Hi😀");
    assertEq(decodeUtf32(u32s.asSlice()).value(), "Hi😀");
    assertEq(toLowercase("HeLLo"), "hello");
    assertEq(toUppercase("HeLLo"), "HELLO");
    assertEq(trimWhitespace("  \tink\n "), "ink");
    if (!isAlphabetic('A') || !isDecimalDigit('7')) { return 10; }

    // std.encoding: endian, hex, base64, url, json + toJson/fromJson.
    var eBuf: array[u8, 4] = [0; 4];
    writeU32Be(eBuf, 0x12345678);
    assertEq(readU32Be(eBuf), cast[u32](0x12345678));
    writeU32Le(eBuf, 0x12345678);
    assertEq(readU32Le(eBuf), cast[u32](0x12345678));
    var bw = ByteWriter();
    bw.writeU16Be(0xABCD);
    bw.writeU32Le(0x11223344);
    var br = ByteReader(bw.asBytes());
    assertEq(br.readU16Be().value(), cast[u16](0xABCD));
    assertEq(br.readU32Le().value(), cast[u32](0x11223344));

    const hx = encodeHex("Ink!".bytes());
    assertEq(hx, "496e6b21");
    assertEq(decodeHex(hx).value().len(), cast[usize](4));

    const b64 = encodeBase64("Hello Ink!".bytes());
    assertEq(b64, "SGVsbG8gSW5rIQ==");
    assertEq(decodeBase64(b64).value().len(), cast[usize](10));
    const b64u = encodeBase64Url("Hello?".bytes());
    assertEq(decodeBase64Url(b64u).value().len(), cast[usize](6));

    assertEq(percentEncode("a b+c"), "a%20b%2Bc");
    assertEq(percentDecode("a%20b%2Bc").value(), "a b+c");
    var qPairs = List[tuple[string, string]]();
    qPairs.push(("k", "v 1"));
    const qs = encodeQuery(qPairs.asSlice());
    var qRes = parseQuery(qs);
    assertOk(qRes);
    const qDec = qRes.take();
    const (qk, qv) = qDec[0];
    assertEq(qk, "k");
    assertEq(qv, "v 1");

    const parsed = parseJson("{\"n\":42,\"arr\":[1,true,\"ok\"]}");
    assertOk(parsed);
    const js = stringifyJson(parsed.value());
    if (js.len() == 0) { return 11; }
    const orig = JsonItem("player", 9001, true);
    const jv = toJson(orig);
    const back = fromJson[JsonItem](jv);
    assertOk(back);
    assertEq(back.value().name, "player");
    assertEq(back.value().score, cast[i64](9001));
    assertEq(back.value().active, true);
    return 92;
}
)INK");
    }

    // Exercise P3 std.derive decorators (@deriveEq, @deriveHash, @deriveDebug, @deriveClone, @deriveDefault) on concrete, generic, and non-copyable structs.
    TEST_F(Stage6SysrootFixture, StdlibP3DeriveMetaprogramming)
    {
        checkNativePackages({"std.hash", "std.collections", "std.fmt", "std.derive", "std.test"}, 93, R"INK(
from std.collections import List, Map;
from std.fmt import format;
from std.derive import deriveClone, deriveDebug, deriveDefault, deriveEq, deriveHash;
from std.test import assertEq, assertNe;

@deriveEq
@deriveHash
@deriveDebug
@deriveDefault
public struct Point {
    public var x: i32;
    public var y: i32;

    public func __construct__(&self, x: i32, y: i32) -> void {
        self.x = x;
        self.y = y;
    }
}

template[A: type, B: type]
@deriveEq
@deriveDebug
public struct Pair {
    public var first: A;
    public var second: B;

    public func __construct__(&self, first: A, second: B) -> void {
        self.first = move(first);
        self.second = move(second);
    }
}

@deriveClone
@deriveDefault
#[noncopyable]
public struct Bag {
    public var label: string;
    public var items: List[i32];

    public func __construct__(&self, label: string, items: List[i32]) -> void {
        self.label = label;
        self.items = move(items);
    }
}

public func main() -> i32 {
    // @deriveDefault & @deriveEq & @deriveHash (used as Map key!).
    const defPt = Point.defaultValue();
    assertEq(defPt.x, cast[i32](0));
    assertEq(defPt.y, cast[i32](0));
    const p1 = Point(3, 4);
    const p2 = Point(3, 4);
    const p3 = Point(5, 6);
    if (!(p1 == p2) || (p1 == p3)) { return 1; }

    var ptMap = Map[Point, string]();
    _ = ptMap.insert(p1, "origin-ish");
    _ = ptMap.insert(p3, "far");
    assertEq(*ptMap.get(p2), "origin-ish");
    assertEq(*ptMap.get(p3), "far");

    // @deriveDebug with std.fmt "{:?}".
    const dbgPt = format("{:?}", p1);
    assertEq(dbgPt, "example.Point { x: 3, y: 4 }");

    // Generic struct with @deriveEq and @deriveDebug.
    const pr1 = Pair[i32, string](7, "ink");
    const pr2 = Pair[i32, string](7, "ink");
    if (!(pr1 == pr2)) { return 2; }
    const dbgPr = format("{:?}", pr1);
    assertEq(dbgPr, "example.Pair[i32, string] { first: 7, second: \"ink\" }");

    // Non-copyable struct with @deriveClone and @deriveDefault.
    const defBag = Bag.defaultValue();
    assertEq(defBag.label, "");
    assertEq(defBag.items.len(), cast[usize](0));
    var vals = List[i32]();
    vals.push(10);
    vals.push(20);
    var bag1 = Bag("nums", move(vals));
    var bag2 = bag1.clone();
    bag1.items.push(30);
    assertEq(bag1.items.len(), cast[usize](3));
    assertEq(bag2.items.len(), cast[usize](2));
    assertEq(bag2.label, "nums");
    assertEq(bag2.items[0], cast[i32](10));
    assertEq(bag2.items[1], cast[i32](20));
    assertNe(bag1.items.len(), bag2.items.len());
    return 93;
}
)INK");
    }

    // Verify cross-package template specialization hydration across multiple SCCs and declaration-order-independent __eq__ resolution.
    TEST_F(Stage6SysrootFixture, CrossPackageTemplateHydrationAndMethodOrderRegression)
    {
        TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const fs::path ModA = Temp.path() / "a.ink";
        const fs::path ModB = Temp.path() / "b.ink";
        writeFile(ModA, R"INK(
from std.core import Result;
from std.collections import List;
public struct ErrA {
    public var msg: string;
    public static func parse() -> optional[ErrA] { return optional[ErrA](); }
    public func __eq__(&const self, other: &const Self) -> bool { return self.msg == other.msg; }
}
public func fA() -> Result[List[u8], ErrA] { return Result[List[u8], ErrA].err(ErrA(msg = "a")); }
public func useParseA() -> void { const p = ErrA.parse(); _ = &p; }
public func tupA() -> Result[tuple[usize, ErrA], i32] { return Result[tuple[usize, ErrA], i32].err(0); }
)INK");
        writeFile(ModB, R"INK(
from std.core import Result;
from std.collections import List;
public struct ErrB { public var msg: string; }
public func fB() -> Result[List[u8], ErrB] { return Result[List[u8], ErrB].err(ErrB(msg = "b")); }
)INK");
        std::vector<std::string> Args = {
            "--sysroot",
            pathString(SysrootDir),
            "--package-name",
            "repro_multi_scc",
            "--package-version",
            "0.1.0",
            "--package-root",
            pathString(Temp.path()),
            "--out-dir",
            pathString(Temp.path()),
            "--emit",
            "inkmeta",
            "--emit",
            "obj",
            pathString(ModA),
            pathString(ModB),
        };
        const auto Externs = stdDepFlags({"std.builtin", "std.core", "std.hash", "std.collections"});
        Args.insert(Args.end(), Externs.begin(), Externs.end());
        const auto Res = runProcess(inkcExe(), Args, 60000U);
        ASSERT_TRUE(Res.Launched && Res.Exited);
        EXPECT_EQ(Res.ExitCode, core::ToolExitCode::Success) << Res.Stderr;
    }
} // namespace ink::toolchain::test
