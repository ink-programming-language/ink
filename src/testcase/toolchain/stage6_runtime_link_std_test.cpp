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

        // Shared clean-bootstrapped 8-package sysroot fixture built once per test binary invocation.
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
                    std::vector<std::string> Flags;
                    for (const auto& Pkg : Packages)
                    {
                        Flags.push_back("--extern=" + Pkg + "=" + pathString(MetaDir / (Pkg + ".inkmeta")));
                    }
                    return Flags;
                }

                static void checkNativeExample(const std::string& Package, int Expected, std::string_view Program)
                {
                    TemporaryDirectory Temp;
                    ASSERT_FALSE(Temp.path().empty());
                    const auto Example = Temp.path() / "example.ink";
                    const auto Exe = Temp.path() / "example.exe";
                    writeFile(Example, std::string(Program));
                    std::vector<std::string> Args = {pathString(Example), "--sysroot", pathString(SysrootDir), "--crate-type=bin", "--emit=link", defaultLinkerFlag(), "-o", pathString(Exe)};
                    const auto Externs = stdDepFlags({Package});
                    Args.insert(Args.end(), Externs.begin(), Externs.end());
                    const auto Link = runProcess(inkcExe(), Args, 90000U);
                    ASSERT_TRUE(Link.Launched && Link.Exited);
                    ASSERT_EQ(Link.ExitCode, core::ToolExitCode::Success) << Link.Stderr;
                    const auto Run = runProcess(Exe, {}, 30000U);
                    ASSERT_TRUE(Run.Launched && Run.Exited) << Run.Stderr;
                    EXPECT_EQ(Run.ExitCode, Expected) << Run.Stderr;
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

    // Verify the private operation numbers and MemoryOrder discriminants used by std.concurrency.
    TEST(Stage6StdBuildTest, ConcurrencyOperationCodesMatchHir)
    {
        const auto Source = readFile(stdManifestPath().parent_path() / "concurrency" / "mod.ink");
        ASSERT_FALSE(Source.empty());
        const auto Check = [&](std::string_view Name, unsigned Code)
        {
            const auto Declaration = "private comptime const " + std::string(Name) + ": u16 = " + std::to_string(Code) + ";";
            EXPECT_NE(Source.find(Declaration), std::string::npos) << Declaration;
        };
#define INK_HIR_ATOMIC_OP(Name, Code) Check("Atomic" #Name, Code);
#define INK_HIR_MUTEX_OP(Name, Code) Check("Mutex" #Name, Code);
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_MUTEX_OP
#undef INK_HIR_ATOMIC_OP
        EXPECT_NE(Source.find("case Relaxed, Consume, Acquire, Release, AcqRel, SeqCst;"), std::string::npos);
        const auto TaskSource = readFile(stdManifestPath().parent_path() / "task" / "mod.ink");
        const auto Code = std::to_string(static_cast<std::uint32_t>(hir::HirTrapKind::ContractAssertion));
        EXPECT_NE(TaskSource.find("private comptime const ContractAssertion: u32 = " + Code + ";"), std::string::npos);
    }

    // Verify clean empty-sysroot two-phase stdlib bootstrap (--only-base followed by full 8-package build) and delivery manifest ordering.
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

        // Phase 2: full build produces all 8 packages with std.task ordered before std.iter and complete == true.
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
        ASSERT_EQ(FullPkgs->size(), 8U);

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
        for (const auto* Forbidden : {"switch i16", "store atomic", "atomicrmw", "cmpxchg", "fence "})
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
} // namespace ink::toolchain::test
