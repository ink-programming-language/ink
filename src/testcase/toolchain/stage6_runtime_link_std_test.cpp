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

    // Verify std.atomic defines typed atomic intrinsics and MemoryOrder, std.concurrency defines direct C mutex linkImports, and std.core defines ContractAssertion matching HIR.
    TEST(Stage6StdBuildTest, ConcurrencyOperationCodesMatchHir)
    {
        const auto AtomicSource = readFile(stdManifestPath().parent_path() / "atomic" / "mod.ink");
        ASSERT_FALSE(AtomicSource.empty());
        for (const auto* ExpectedDecl : {"__ink_atomic_load", "__ink_atomic_store", "__ink_atomic_exchange", "__ink_atomic_compare_exchange", "__ink_atomic_fetch_add", "__ink_atomic_fetch_sub", "__ink_atomic_fetch_and", "__ink_atomic_fetch_or", "__ink_atomic_fetch_xor", "__ink_atomic_fence"})
        {
            EXPECT_NE(AtomicSource.find(ExpectedDecl), std::string::npos) << ExpectedDecl;
        }
        EXPECT_NE(AtomicSource.find("case Relaxed, Consume, Acquire, Release, AcqRel, SeqCst;"), std::string::npos);

        const auto ConcurrencySource = readFile(stdManifestPath().parent_path() / "concurrency" / "mod.ink");
        ASSERT_FALSE(ConcurrencySource.empty());
        for (const auto* ExpectedDecl : {"__ink_mutex_init", "__ink_mutex_destroy", "__ink_mutex_lock", "__ink_mutex_try_lock", "__ink_mutex_unlock"})
        {
            EXPECT_NE(ConcurrencySource.find(ExpectedDecl), std::string::npos) << ExpectedDecl;
        }
        for (const auto* RemovedGlue : {"__ink_atomic_op", "__ink_mutex_native", "private comptime const Atomic", "private comptime const Mutex"})
        {
            EXPECT_EQ(ConcurrencySource.find(RemovedGlue), std::string::npos) << RemovedGlue;
        }

        const auto CoreSource = readFile(stdManifestPath().parent_path() / "core" / "mod.ink");
        const auto Code = std::to_string(static_cast<std::uint32_t>(hir::HirTrapKind::ContractAssertion));
        EXPECT_NE(CoreSource.find("TrapContractAssertion: u32 = " + Code + ";"), std::string::npos);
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

        // Phase 2: full build produces all 27 packages with std.atomic < std.memory, std.algo < std.collections, std.task < std.iter, and complete == true.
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
        ASSERT_EQ(FullPkgs->size(), 27U);

        std::vector<std::string> Names;
        for (const auto& Entry : *FullPkgs)
        {
            ASSERT_NE(Entry.getAsObject(), nullptr);
            Names.push_back(Entry.getAsObject()->getString("name").value_or("").str());
        }
        const auto AtomicIt = std::find(Names.begin(), Names.end(), "std.atomic");
        const auto MemoryIt = std::find(Names.begin(), Names.end(), "std.memory");
        const auto AlgoIt = std::find(Names.begin(), Names.end(), "std.algo");
        const auto CollectionsIt = std::find(Names.begin(), Names.end(), "std.collections");
        const auto TaskIt = std::find(Names.begin(), Names.end(), "std.task");
        const auto IterIt = std::find(Names.begin(), Names.end(), "std.iter");
        ASSERT_NE(AtomicIt, Names.end());
        ASSERT_NE(MemoryIt, Names.end());
        ASSERT_NE(AlgoIt, Names.end());
        ASSERT_NE(CollectionsIt, Names.end());
        ASSERT_NE(TaskIt, Names.end());
        ASSERT_NE(IterIt, Names.end());
        EXPECT_LT(AtomicIt, MemoryIt);
        EXPECT_LT(AlgoIt, CollectionsIt);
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
            writeFile(File, "from std.concurrency import RawMutex, RawMutexGuard, Mutex, MutexGuard, Atomic;\npublic func main() -> i32 {\n" + std::string(Statement) + "\nreturn 0;\n}\n");
            std::vector<std::string> Args = {pathString(File), "--sysroot", pathString(SysrootDir), "--emit=hir", "-o", pathString(Temp.path() / "guard.hir")};
            for (const auto& Arg : stdDepFlags({"std.concurrency"}))
            {
                Args.push_back(Arg);
            }
            return runProcess(inkcExe(), Args, 30000U);
        };
        const auto Late = CheckConcurrency("var g: optional[RawMutexGuard]; var m = RawMutex(); g = m.tryLock();");
        ASSERT_NE(Late.Stderr.find("INK-S0851"), std::string::npos) << Late.Stderr;
        ink::test::detail::recordDiagnostic(core::DiagnosticKind::SemaGuardOutlivesMutex);
        const auto LateTyped = CheckConcurrency("var g: optional[MutexGuard[i32]]; var m = Mutex[i32](1); g = m.tryLock();");
        ASSERT_NE(LateTyped.Stderr.find("INK-S0851"), std::string::npos) << LateTyped.Stderr;
        const auto Reset = CheckConcurrency("var g: optional[RawMutexGuard]; var m = RawMutex(); g = m.tryLock(); g.reset();");
        EXPECT_EQ(Reset.ExitCode, core::ToolExitCode::Success) << Reset.Stderr;
        const auto Conditional = CheckConcurrency("var g: optional[RawMutexGuard]; var m = RawMutex(); g = m.tryLock(); if (g.hasValue()) { g.reset(); }");
        EXPECT_EQ(Conditional.ExitCode, core::ToolExitCode::Success) << Conditional.Stderr;
        const auto Discard = CheckConcurrency("var m = RawMutex(); _ = m.lock();");
        ASSERT_NE(Discard.Stderr.find("INK-S9022"), std::string::npos) << Discard.Stderr;
        ink::test::detail::recordDiagnostic(core::DiagnosticKind::SemaWarnDiscardedLock);
        const auto DiscardTyped = CheckConcurrency("var m = Mutex[i32](1); _ = m.lock();");
        EXPECT_NE(DiscardTyped.Stderr.find("INK-S9022"), std::string::npos) << DiscardTyped.Stderr;
        const auto TestTemporary = CheckConcurrency("var m = RawMutex(); if (m.tryLock().hasValue()) {}");
        EXPECT_NE(TestTemporary.Stderr.find("INK-S9022"), std::string::npos) << TestTemporary.Stderr;
        const auto Stale = CheckConcurrency("var a = Atomic[i32](1); var e: i32 = 0; while (!a.compareExchange(e, e + 1)) {}");
        ASSERT_NE(Stale.Stderr.find("INK-S9023"), std::string::npos) << Stale.Stderr;
        ink::test::detail::recordDiagnostic(core::DiagnosticKind::SemaWarnStaleCasExpected);
        const auto Held = CheckConcurrency("var m = RawMutex(); const _ = m.lock(); var a = Atomic[i32](1); var e: i32 = 0; while (!a.compareExchange(e, e + 1)) { e = a.load(); }");
        EXPECT_EQ(Held.ExitCode, core::ToolExitCode::Success) << Held.Stderr;
        EXPECT_EQ(Held.Stderr.find("INK-S902"), std::string::npos) << Held.Stderr;

        // 2. Positive native execution exercising std.collections, std.memory, std.concurrency, std.math, std.task, and std.iter.
        const fs::path FullSrc = Temp.path() / "upper_std_app.ink";
        writeFile(FullSrc, R"INK(
from std.collections import List, Map, Set;
from std.memory import Arena;
from std.concurrency import Atomic, MemoryOrder, RawMutex, RawMutexGuard, atomicThreadFence;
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

    var mu = RawMutex();
    {
        var guard: RawMutexGuard;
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
from std.concurrency import RawMutex;

public func main(args: slice[string]) -> i32 {
    if (args.len() >= 1 && args[0] == "mutex") {
        var mu = RawMutex();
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

        // RawMutexGuard and MutexGuard must not be publicly default-constructible.
        const fs::path BadGuardSrc = Temp.path() / "bad_guard.ink";
        writeFile(BadGuardSrc, "from std.concurrency import RawMutexGuard;\npublic func main() -> i32 { var g = RawMutexGuard(); _ = move(g); return 0; }\n");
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
from std.io import BufReader, BufWriter, ByteBuffer, Cursor, Discard, Empty, LimitReader, SeekFrom, bufReaderRef, bufWriterRef, copy, limitReaderRef, readAll, readExact, readToString, writeAll;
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

    // std.io ByteBuffer, Cursor, BufReader, BufWriter, LimitReader (owning + borrowed), copy/readToString/readExact.
    var rawBuf = ByteBuffer();
    {
        var bw = bufWriterRef(rawBuf, 8);
        assertOk(writeAll(bw, "hello\nworld\n".bytes()));
        assertOk(bw.flush());
    }
    assertEq(rawBuf.len(), cast[usize](12));
    var cur = Cursor(rawBuf.asSlice());
    var br = bufReaderRef(cur, 4);
    const line1 = br.readLine();
    assertOk(line1);
    assertSome(line1.value());
    assertEq(line1.value().value(), "hello");
    var rest = readToString(br);
    assertOk(rest);
    assertEq(rest.value(), "world\n");
    assertOk(cur.seek(SeekFrom.start(0)));
    var lim = limitReaderRef(cur, 5);
    var head = readAll(lim);
    assertOk(head);
    assertEq(head.value().len(), cast[usize](5));
    // Also verify owning BufWriter[ByteBuffer] and BufReader[Cursor].
    var ownedBw = BufWriter[ByteBuffer](ByteBuffer(), 8);
    assertOk(writeAll(ownedBw, "owned".bytes()));
    var innerBufRes = move(ownedBw).intoInner();
    assertOk(innerBufRes);
    const innerBuf = innerBufRes.take();
    assertEq(innerBuf.len(), cast[usize](5));
    var ownedBr = BufReader[Cursor](Cursor(innerBuf.asSlice()), 4);
    assertEq(readToString(ownedBr).value(), "owned");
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
        checkNativePackages({"std.collections", "std.algo", "std.math", "std.time", "std.concurrency", "std.path", "std.fs", "std.env", "std.process", "std.ffi", "std.test"}, 91, R"INK(
from std.collections import BTreeMap, BTreeSet, BinaryHeap, BitSet, Deque, List, Map, Set;
from std.algo import binarySearch, equal, isSorted, lowerBound, maxElement, minElement, nthElement, partition, reverse, rotateLeft, sort, stableSort, upperBound;
from std.math import PI, abs, ceil, cos, divCeil, exp, floor, gcd, hypot, ilog2, ipow, isqrt, lcm, ln, log, pow, round, sin, sqrt;
from std.time import DateTime, Duration, Instant, SystemTime;
from std.concurrency import Thread;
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
    assertOk(binarySearch[i32](arrRo, 7));
    assertEq(binarySearch[i32](arrRo, 6).error(), cast[usize](4));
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
    assertApproxEq(ln(exp(3.0)), 3.0, 0.000001);
    assertApproxEq(log(8.0, 2.0), 3.0, 0.000001);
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

    // std.time + std.concurrency.Thread.sleep.
    const t0 = Instant.now();
    Thread.sleep(Duration.fromMillis(5));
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
from std.core import Cell;
from std.collections import List;
from std.memory import Arc;
from std.time import Duration;
from std.concurrency import Atomic, Barrier, Latch, MemoryOrder, Mutex, Once, OnceCell, OneshotSender, RwLock, Semaphore, Thread, channel, oneshot;
from std.task import LocalExecutor, MultiThreadExecutor, Task, run, sleep;
from std.task.sync import AsyncMutex, AsyncNotify, AsyncSemaphore, CancellationSource;
from std.task.channel import asyncChannel, asyncOneshot;
from std.iter import iterRange, iterSlice;
import std.iter;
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
    await sleep(Duration.fromMillis(2));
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
    // std.concurrency: Atomic, Mutex[T], RwLock, Semaphore, Barrier, Latch, Once, OnceCell, Thread, channel, oneshot.
    var atom = Atomic[i64](10);
    assertEq(atom.fetchAdd(5), cast[i64](10));
    assertEq(atom.fetchSub(3), cast[i64](15));
    assertEq(atom.load(), cast[i64](12));

    var lm = Mutex[i32](100);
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
    var otxCell = Cell[optional[OneshotSender[i32]]](optional[OneshotSender[i32]](move(otx)));
    var oh = Thread.spawnVoid(lambda[otxCell = move(otxCell)]() -> void {
        var slot = otxCell.replace(optional[OneshotSender[i32]]());
        _ = slot.take().send(77);
    });
    assertEq(move(orx).recv().value(), cast[i32](77));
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

    // End-to-end native regression coverage for P0-P3 core, collections, memory, fmt, io, process, rand, encoding, iter, math, unicode, and path hardening fixes.
    TEST_F(Stage6SysrootFixture, ProductionStdCoreCollectionsIoProcessRegressions)
    {
        checkNativePackages({"std.platform", "std.collections", "std.algo", "std.memory", "std.fmt", "std.io", "std.math", "std.time", "std.path", "std.env", "std.process", "std.iter", "std.rand", "std.unicode", "std.encoding", "std.test"}, 95, R"INK(
from std.core import Cell, Result;
from std.platform import isWindowsHost;
from std.collections import BTreeMap, BitSet, List;
from std.memory import Arc, Arena;
from std.fmt import format;
from std.io import BufWriter, ByteBuffer, IoError, IoErrorKind, SeekFrom, Stderr, Stdout, Writer, writeAll;
from std.math import approxEq, gcdI64, log;
from std.path import PathBuf;
from std.env import currentExe, getVar, removeVar, setVar;
from std.process import Command, Stdio;
from std.iter import Generator, iterGenerator, iterRangeStep;
import std.iter;
from std.rand import Pcg64, rangeF64;
from std.unicode import toLowercase;
from std.encoding.endian import ByteReader, ByteWriter;
from std.encoding.base64 import decode as decodeBase64;
from std.encoding.json import JsonValue, fromJson, parse as parseJson, toJson;
from std.test import assertApproxEq, assertEq, assertErr, assertOk;

public struct ConstBox {
    public const val: i32;

    public func __construct__(&self, val: i32) -> void {
        self.val = val;
    }
}

public enum SampleEnum {
    case Alpha = 1, Beta = 2;
}

public struct RichPayload {
    public var maybe: optional[i32];
    public var items: List[i32];
    public var fixed: array[i32, 3];
    public var kind: SampleEnum;

    public func __construct__(&self, maybe: optional[i32], items: List[i32], fixed: array[i32, 3], kind: SampleEnum) -> void {
        self.maybe = maybe;
        self.items = move(items);
        self.fixed = fixed;
        self.kind = kind;
    }
}

#[noncopyable]
public struct FlakyWriter : Writer {
    public var sink: ByteBuffer;
    private var step: usize;

    public func __construct__(&self) -> void {
        self.sink = ByteBuffer();
        self.step = 0;
    }

    public func write(&self, buf: slice[u8]) -> Result[usize, IoError] {
        self.step += 1;
        if (self.step == 1) {
            const n: usize = if (buf.len() > 3) cast[usize](3) else buf.len();
            return self.sink.write(buf[0..n]);
        }
        if (self.step == 2) {
            return Result[usize, IoError].err(IoError(IoErrorKind.WouldBlock, "simulated partial failure"));
        }
        return self.sink.write(buf);
    }

    public func flush(&self) -> Result[tuple[], IoError] {
        return Result[tuple[], IoError].ok(());
    }
}

generator func genThree() -> Generator[i32] {
    yield 10;
    yield 20;
    yield 30;
}

public func main(args: slice[string]) -> i32 {
    // Child-process self-reexec branch for large concurrent stdout+stderr drain and envRemove verification.
    if (args.len() >= 1 && args[0] == "--child-flood") {
        if (getVar("INK_REMOVED_ENV_TEST").hasValue()) {
            return 99;
        }
        var chunkOut: array[u8, 4096] = [65; 4096];
        var chunkErr: array[u8, 4096] = [66; 4096];
        const outView: slice[u8] = chunkOut;
        const errView: slice[u8] = chunkErr;
        var outStream = Stdout();
        var errStream = Stderr();
        for (var i: usize = 0; i < 24; i += 1) {
            if (writeAll(outStream, outView).isErr()) { return 97; }
            if (writeAll(errStream, errView).isErr()) { return 98; }
        }
        return 0;
    }

    // 1. optional emplace for const-field struct & self-move-assignment preservation.
    var optBox = optional[ConstBox](ConstBox(11));
    _ = optBox.emplace(cast[i32](22));
    if (!optBox.hasValue() || optBox.value().val != 22) { return 1; }
    var optSelf = optional[string]("keep");
    optSelf = move(optSelf);
    if (!optSelf.hasValue() || optSelf.value() != "keep") { return 1; }

    // 2. List.sort 10,000 all-equal elements (3-way partition) & reserve(additional) semantics.
    var big = List[i32]();
    big.reserve(10000);
    if (big.capacity() < 10000) { return 2; }
    for (var i: usize = 0; i < 10000; i += 1) {
        big.push(42);
    }
    big.sort();
    assertEq(big.len(), cast[usize](10000));
    assertEq(big[0], cast[i32](42));
    assertEq(big[9999], cast[i32](42));
    big.reserve(500);
    if (big.capacity() < 10500) { return 3; }

    // 3. BTreeMap remove missing key & full drain root collapse, plus BitSet.clear().
    var btm = BTreeMap[i32, i32]();
    for (var i: i32 = 0; i < 40; i += 1) {
        _ = btm.insert(i, i * 10);
    }
    if (btm.remove(999).hasValue()) { return 4; }
    for (var i: i32 = 0; i < 40; i += 1) {
        const rem = btm.remove(i);
        if (!rem.hasValue() || rem.value() != i * 10) { return 5; }
    }
    if (!btm.isEmpty()) { return 6; }
    _ = btm.insert(7, 70);
    assertEq(*btm.get(7), cast[i32](70));

    var bs = BitSet.withBits(96);
    bs.set(5); bs.set(95);
    bs.clear();
    assertEq(bs.len(), cast[usize](96));
    assertEq(bs.countOnes(), cast[usize](0));

    // 4. Arena.rewind oversized slab reclamation + Arc.getMut + Cell[T].
    var arena = Arena();
    const cp = arena.checkpoint();
    const huge = arena.alloc[u8](80000);
    if (huge.len() != 80000) { return 7; }
    arena.rewind(cp);
    var soloArc = Arc[i32].make(cast[i32](5));
    const mutPtr = soloArc.getMut();
    if (mutPtr == nullptr) { return 8; }
    *mutPtr = 19;
    assertEq(soloArc.get(), cast[i32](19));
    var cell = Cell[i32](1);
    cell.set(9);
    assertEq(move(cell).intoInner(), cast[i32](9));

    // 5. std.fmt Dragon4 fixed-point, narrow signed hex, sign-aware zero-pad, {:f}, literal pass-through, optional debug.
    assertEq(format("{:.2}", 1e20), "100000000000000000000.00");
    assertEq(format("{:x}", cast[i8](-1)), "ff");
    assertEq(format("{:06.2}", -1.5), "-01.50");
    assertEq(format("{:f}", 1.5), "1.500000");
    assertEq(format("{abc}"), "{abc}");
    assertEq(format("{:?}", optional[i32](7)), "Some(7)");

    // 6. std.io BufWriter partial-write retention & ByteBuffer seek-past-EOF zero-fill.
    var bw = BufWriter[FlakyWriter](FlakyWriter(), 32);
    assertOk(writeAll(bw, "0123456789".bytes()));
    assertErr(bw.flush()); // Writes 3 bytes, then hits WouldBlock; remaining 7 bytes must stay buffered!
    assertOk(bw.flush());  // Retries and flushes remaining 7 bytes!
    var flakyRes = move(bw).intoInner();
    assertOk(flakyRes);
    var flaky = flakyRes.take();
    const gotBytes = flaky.sink.asBytes();
    if (gotBytes.len() != 10 || gotBytes[0] != 48 || gotBytes[9] != 57) { return 9; }

    var holeBuf = ByteBuffer();
    assertOk(holeBuf.seek(SeekFrom.start(4)));
    assertOk(writeAll(holeBuf, "AB".bytes()));
    const hb = holeBuf.asBytes();
    if (hb.len() != 6 || hb[0] != 0 || hb[3] != 0 || hb[4] != 65 || hb[5] != 66) { return 10; }

    // 7. std.process deadlock-free >192 KiB concurrent stdout+stderr drain + envRemove.
    assertOk(setVar("INK_REMOVED_ENV_TEST", "present"));
    var childCmd = Command(currentExe().value().toString());
    _ = childCmd.arg("--child-flood").envRemove("INK_REMOVED_ENV_TEST").stdout(Stdio.Piped).stderr(Stdio.Piped);
    var childRes = childCmd.spawn();
    assertOk(childRes);
    var outRes = childRes.take().waitWithOutput();
    assertOk(outRes);
    const out = outRes.take();
    _ = removeVar("INK_REMOVED_ENV_TEST");
    if (!out.status.success()) { return 11; }
    assertEq(out.stdout.len(), cast[usize](98304));
    assertEq(out.stderr.len(), cast[usize](98304));

    // 8. Pcg64 128-bit fromEntropy distinctness & wide rangeF64.
    var p1 = Pcg64.fromEntropy();
    var p2 = Pcg64.fromEntropy();
    if (p1.nextU64() == p2.nextU64() && p1.nextU64() == p2.nextU64()) { return 19; }
    const wideF = rangeF64(p1, -1e308, 1e308);
    if (!wideF.isFinite() || wideF < -1e308 || wideF >= 1e308) { return 20; }

    // 9. JSON strict overflow, u64 fidelity, range/fraction checks, rich types; Base64 strict padding bits; symmetric ByteWriter/ByteReader.
    assertErr(parseJson("1e500"));
    const uMaxJson = toJson(u64.MAX);
    assertEq(fromJson[u64](uMaxJson).value(), u64.MAX);
    assertErr(fromJson[u8](parseJson("256").value()));
    assertErr(fromJson[i32](parseJson("3.9").value()));
    var richList = List[i32]();
    richList.push(4); richList.push(5);
    const rich = RichPayload(optional[i32](88), move(richList), [1, 2, 3], SampleEnum.Beta);
    var richBackRes = fromJson[RichPayload](toJson(rich));
    assertOk(richBackRes);
    const richBack = richBackRes.take();
    assertEq(richBack.maybe.value(), cast[i32](88));
    assertEq(richBack.items.len(), cast[usize](2));
    assertEq(richBack.fixed[2], cast[i32](3));
    if (richBack.kind != SampleEnum.Beta) { return 21; }

    assertErr(decodeBase64("AB=="));

    var eWriter = ByteWriter();
    eWriter.writeI16Le(-1234);
    eWriter.writeF32Be(2.5);
    eWriter.writeBytes("XY".bytes());
    const eBytes = move(eWriter).intoBytes();
    var eReader = ByteReader(eBytes.asSlice());
    assertEq(eReader.readI16Le().value(), cast[i16](-1234));
    assertApproxEq(cast[f64](eReader.readF32Be().value()), 2.5, 0.0001);
    const tail = eReader.readBytes(2).value();
    if (tail.len() != 2 || tail[0] != 88 || tail[1] != 89) { return 22; }

    // 10. std.iter by-value iterGenerator & overflow-safe iterRangeStep.
    const genSum = iterGenerator[i32](genThree()).sum();
    assertEq(genSum, cast[i32](60));
    const stepList = iterRangeStep(i64.MAX - 2, i64.MAX, 10).collectList();
    assertEq(stepList.len(), cast[usize](1));
    assertEq(stepList[0], i64.MAX - 2);

    // 11. std.math, std.unicode, std.path edge cases.
    if (!approxEq(f64.INF, f64.INF, 0.01) || approxEq(f64.INF, f64.NEG_INF, 0.01) || approxEq(1.0, 1.0, f64.NAN)) { return 23; }
    assertApproxEq(log(8.0, 2.0), 3.0, 0.000001);
    assertEq(gcdI64(i64.MIN, 0), cast[u64](9223372036854775808));
    assertEq(toLowercase("ΟΔΥΣΣΕΥΣ"), "οδυσσευς");
    assertEq(toLowercase("Ё"), "ё");
    if (isWindowsHost()) {
        if (PathBuf("C:foo").isAbsolute()) { return 24; }
    }
    return 95;
}
)INK");
    }

    // End-to-end native regression coverage for concurrency, cancel-safe async sync/channel, cooperative M:N MultiThreadExecutor, and OS I/O Reactor async net.
    TEST_F(Stage6SysrootFixture, ProductionConcurrencyReactorAndMtExecutorRegressions)
    {
        checkNativePackages({"std.atomic", "std.time", "std.concurrency", "std.task", "std.net", "std.test"}, 96, R"INK(
from std.time import Duration;
from std.concurrency import LazyLock, RwLock, Thread, ThreadLocalPtr, channel;
from std.task import MtJoinHandle, MultiThreadExecutor, Task, join, run, timeout;
from std.task.sync import AsyncNotify, AsyncSemaphore;
from std.task.channel import AsyncReceiver, AsyncSender, asyncChannel, asyncOneshot;
from std.net import AsyncTcpListener, AsyncTcpStream, AsyncUdpSocket, Ipv6Addr, SocketAddr;
from std.test import assertEq;

private async func stageTask(rx: AsyncReceiver[i32], tx: AsyncSender[i32], delta: i32) -> Task[i32] {
    const vOpt = await rx.recv();
    const v = if (vOpt.hasValue()) vOpt.value() else -1000;
    const out = v + delta;
    _ = await tx.send(out);
    return out;
}

private async func asyncCancelSafetyCheck() -> Task[bool] {
    // AsyncSemaphore cancel safety: timed-out waiter must never leak a permit.
    const sem = AsyncSemaphore(1);
    var held = await sem.acquire();
    var timed = await timeout(sem.acquire(), Duration.fromMillis(5));
    if (!timed.timedOut()) {
        move(held).release();
        return false;
    }
    move(held).release();
    if (sem.available() != 1) {
        return false;
    }
    var p2 = sem.tryAcquire();
    if (!p2.hasValue()) {
        return false;
    }
    p2.take().release();

    // AsyncNotify cancel safety: cancelling first waiter must not swallow notifyOne for second waiter.
    const n = AsyncNotify();
    var nt = await timeout(n.notified(), Duration.fromMillis(5));
    if (!nt.timedOut()) {
        return false;
    }
    n.notifyOne();
    await n.notified();

    // True single-use asyncOneshot.
    var (otx, orx) = asyncOneshot[i32]();
    if (!move(otx).send(321)) {
        return false;
    }
    const oval = await move(orx).recv();
    return oval.hasValue() && oval.value() == 321;
}

private async func reactorServerTask(l: AsyncTcpListener) -> Task[bool] {
    var acc = await l.accept();
    if (acc.isErr()) { return false; }
    var (stream, _) = acc.take();
    var buf: array[u8, 5] = [0; 5];
    var got: usize = 0;
    while (got < 5) {
        const bm: mut_slice[u8] = buf;
        var r = await stream.read(bm[got..5]);
        if (r.isErr() || r.value() == 0) { break; }
        got += r.value();
    }
    if (got != 5) { return false; }
    return (await stream.writeAll("WORLD".bytes())).isOk();
}

private async func reactorClientTask(addr: SocketAddr) -> Task[bool] {
    var cRes = await AsyncTcpStream.connectTimeout(addr, Duration.fromSecs(5));
    if (cRes.isErr()) { return false; }
    var stream = cRes.take();
    if ((await stream.writeAll("HELLO".bytes())).isErr()) { return false; }
    var rep: array[u8, 5] = [0; 5];
    var got: usize = 0;
    while (got < 5) {
        const rm: mut_slice[u8] = rep;
        var r = await stream.read(rm[got..5]);
        if (r.isErr() || r.value() == 0) { break; }
        got += r.value();
    }
    return got == 5 && rep[0] == 87 && rep[4] == 68;
}

private async func mtPipelineDriver(tx: AsyncSender[i32], rx: AsyncReceiver[i32], lastH: MtJoinHandle[i32]) -> Task[i32] {
    _ = await tx.send(10);
    const fromChan = (await rx.recv()).value();
    const fromWait = await move(lastH).wait();
    return fromChan + fromWait;
}

private async func reactorTcpAndUdpCheck() -> Task[bool] {
    // Non-blocking reactor TCP connect + accept + read + write inside a single LocalExecutor!
    var lRes = AsyncTcpListener.bind(SocketAddr.v4(127, 0, 0, 1, 0));
    if (lRes.isErr()) { return false; }
    var listener = lRes.take();
    const tcpAddr = listener.localAddr();

    const (srvOk, cliOk) = await join(reactorServerTask(move(listener)), reactorClientTask(tcpAddr));
    if (!srvOk || !cliOk) { return false; }

    // Reactor-backed AsyncUdpSocket roundtrip.
    var u1Res = AsyncUdpSocket.bind(SocketAddr.v4(127, 0, 0, 1, 0));
    var u2Res = AsyncUdpSocket.bind(SocketAddr.v4(127, 0, 0, 1, 0));
    if (u1Res.isErr() || u2Res.isErr()) { return false; }
    var u1 = u1Res.take();
    var u2 = u2Res.take();
    const sRes = await u1.sendTo("async_udp".bytes(), u2.localAddr());
    if (sRes.isErr() || sRes.value() != 9) { return false; }
    var ubuf: array[u8, 16] = [0; 16];
    const rRes = await u2.recvFrom(ubuf);
    if (rRes.isErr()) { return false; }
    const (uLen, _) = rRes.value();
    return uLen == 9;
}

public func main() -> i32 {
    // 1. std.concurrency: ThreadLocalPtr move-assign, RwLock.getMut, LazyLock closure drop, Receiver drop waking bounded Sender.
    var tlsA = ThreadLocalPtr();
    var tlsVal: i32 = 77;
    tlsA.set(ptrCast[*u8](addrOf(tlsVal)));
    var tlsB = ThreadLocalPtr();
    tlsB = move(tlsA);
    if (*ptrCast[*i32](tlsB.get()) != 77) { return 12; }

    var rw = RwLock[i32](10);
    rw.getMut() = 33;
    assertEq(rw.read().get(), cast[i32](33));

    var lazy = LazyLock[i32](lambda() -> i32 => 123);
    assertEq(lazy.get(), cast[i32](123));

    var (btx, brx) = channel[i32](1);
    if (!btx.send(1)) { return 13; }
    var senderThread = Thread.spawn[bool](lambda[btx = move(btx)]() -> bool {
        return !btx.send(2); // Must unblock and return false when brx drops!
    });
    Thread.sleep(Duration.fromMillis(10));
    {
        var dropRx = move(brx);
        _ = &dropRx;
    }
    if (!move(senderThread).join()) { return 14; }

    // 2. Cooperative M:N MultiThreadExecutor multiplexing 6 dependent tasks on 2 workers + MtJoinHandle.wait/join + cancel safety.
    if (!run[bool](asyncCancelSafetyCheck())) { return 15; }
    {
        var mt = MultiThreadExecutor(2);
        var (tx0, rx0) = asyncChannel[i32](1);
        var (tx1, rx1) = asyncChannel[i32](1);
        var (tx2, rx2) = asyncChannel[i32](1);
        var (tx3, rx3) = asyncChannel[i32](1);
        var (tx4, rx4) = asyncChannel[i32](1);
        var (tx5, rx5) = asyncChannel[i32](1);
        var (tx6, rx6) = asyncChannel[i32](1);

        var h1 = mt.spawn[i32](stageTask(move(rx0), move(tx1), 1));
        var h2 = mt.spawn[i32](stageTask(move(rx1), move(tx2), 2));
        var h3 = mt.spawn[i32](stageTask(move(rx2), move(tx3), 3));
        var h4 = mt.spawn[i32](stageTask(move(rx3), move(tx4), 4));
        var h5 = mt.spawn[i32](stageTask(move(rx4), move(tx5), 5));
        var h6 = mt.spawn[i32](stageTask(move(rx5), move(tx6), 6));

        const finalVal = mt.blockOn[i32](mtPipelineDriver(move(tx0), move(rx6), move(h6)));
        // 10 + 1 + 2 + 3 + 4 + 5 + 6 = 31; 31 + 31 = 62.
        assertEq(finalVal, cast[i32](62));
        assertEq(move(h1).join().value(), cast[i32](11));
        assertEq(move(h2).join().value(), cast[i32](13));
        assertEq(move(h3).join().value(), cast[i32](16));
        assertEq(move(h4).join().value(), cast[i32](20));
        assertEq(move(h5).join().value(), cast[i32](25));
        mt.shutdown();
    }

    // 3. OS I/O Reactor AsyncTcpStream.connect + AsyncUdpSocket + RFC 5952 IPv6 + IPv4-mapped + strict port parsing.
    if (!run[bool](reactorTcpAndUdpCheck())) { return 16; }
    assertEq(Ipv6Addr.LOCALHOST.toString(), "::1");
    assertEq(Ipv6Addr.UNSPECIFIED.toString(), "::");
    const v6Mapped = Ipv6Addr.parse("::ffff:127.0.0.1");
    if (!v6Mapped.hasValue() || v6Mapped.value().octets[12] != 127 || v6Mapped.value().octets[15] != 1) { return 17; }
    if (SocketAddr.parse("127.0.0.1:+80").hasValue()) { return 18; }
    return 96;
}
)INK");
    }

    // Verify end-to-end native execution of all std/runtime audit fixes and new P2 features (collection iterators, AsyncTcpStream.intoSplit, Iter.flatMap, AsyncChannel close wakeup, MutexGuard move-assign, NaN/overflow/formatting/JSON/path/time/unicode fixes).
    TEST_F(Stage6SysrootFixture, StdAuditP0P1P2RegressionSuite)
    {
        checkNativePackages({"std.platform", "std.collections", "std.algo", "std.hash", "std.math", "std.rand", "std.unicode", "std.fmt", "std.io", "std.time", "std.path", "std.env", "std.ffi", "std.concurrency", "std.task", "std.iter", "std.net", "std.encoding", "std.test"}, 97, R"INK(
from std.platform import Arch, Platform, arch, isWindowsHost, osPlatform;
from std.collections import BTreeMap, BTreeSet, BinaryHeap, BitSet, Deque, List, Map;
from std.algo import binarySearch as algoBinarySearch;
from std.hash import hashValueKeyed;
from std.math import ipow, lerp, log;
from std.rand import Pcg64, rangeF64;
from std.unicode import isAlphabetic, toLowercaseChar, toUppercase, toUppercaseChar;
from std.fmt import format;
from std.io import IoErrorKind;
from std.time import DateTime, Duration;
from std.path import Path, PathBuf;
from std.env import homeDir;
from std.ffi import CString;
from std.concurrency import Mutex;
from std.task import PollEventRead, PollEventWrite, Task, join, run;
from std.task.channel import asyncChannel, asyncOneshot;
from std.iter import Iter, iterRange;
import std.iter;
from std.net import AsyncTcpListener, AsyncTcpStream, Shutdown, SocketAddr, TcpStream;
from std.encoding.json import fromJsonString, parse as parseJson;
from std.test import assertEq;

private struct OptConfig {
    public var name: string;
    public var port: optional[i32];
}

private async func testAsyncChannelCloseNoDeadlock() -> Task[bool] {
    var (tx, rx) = asyncChannel[i32](1);
    _ = &rx;
    if (!tx.trySend(1)) { return false; }
    var sendTask = tx.send(2);
    // Drop the last sender while sendTask is waiting on a full channel; it must wake up and return false instead of deadlocking.
    tx.close();
    const ok = await move(sendTask);
    if (ok) { return false; }

    var (otx, orx) = asyncOneshot[i32]();
    {
        var coldRecv = move(orx).recv();
        _ = &coldRecv;
    }
    // Cold-dropping the recv task must have closed the oneshot so send returns false.
    if (move(otx).send(42)) { return false; }
    return true;
}

private async func testFullDuplexSplitTcp() -> Task[bool] {
    var lRes = AsyncTcpListener.bind(SocketAddr.v4(127, 0, 0, 1, 0));
    if (lRes.isErr()) { return false; }
    var listener = lRes.take();
    const addr = listener.localAddr();

    var (accRes, cliRes) = await join(listener.accept(), AsyncTcpStream.connect(addr));
    if (accRes.isErr() || cliRes.isErr()) { return false; }
    var (srv, _) = accRes.take();
    var cli = cliRes.take();

    var (srvRd, srvWr) = move(srv).intoSplit();
    var (cliRd, cliWr) = move(cli).intoSplit();

    const msgA: string = "from-client";
    const msgB: string = "from-server";
    var bufA: array[u8, 32] = [0; 32];
    var bufB: array[u8, 32] = [0; 32];
    const sliceA: mut_slice[u8] = bufA;
    const sliceB: mut_slice[u8] = bufB;

    var (w1, w2, r1, r2) = await join(cliWr.writeAll(msgA.bytes()), srvWr.writeAll(msgB.bytes()), srvRd.read(sliceA), cliRd.read(sliceB));
    if (w1.isErr() || w2.isErr() || r1.isErr() || r2.isErr()) { return false; }
    if (r1.value() != msgA.len() || r2.value() != msgB.len()) { return false; }
    _ = cliWr.shutdown(Shutdown.Write);
    _ = srvWr.shutdown(Shutdown.Write);
    return true;
}

public func main() -> i32 {
    // 1. List.extendFromSlice self-aliasing safety.
    var nums = List[i32]();
    nums.push(1);
    nums.push(2);
    nums.push(3);
    nums.extendFromSlice(nums.asSlice());
    assertEq(nums.len(), cast[usize](6));
    assertEq(nums[3], cast[i32](1));
    assertEq(nums[5], cast[i32](3));

    // 2. BTreeMap / binarySearch NaN safety.
    var ftree = BTreeMap[f64, i32]();
    _ = ftree.insert(1.0, 10);
    _ = ftree.insert(2.0, 20);
    if (ftree.get(f64.NAN) != nullptr) { return 1; }
    if (ftree.remove(f64.NAN).hasValue()) { return 2; }
    assertEq(ftree.len(), cast[usize](2));
    var fsliceData: array[f64, 3] = [1.0, 2.0, 3.0];
    const fslice: slice[f64] = fsliceData;
    if (fslice.binarySearch(f64.NAN).isOk()) { return 3; }
    if (algoBinarySearch[f64](fslice, f64.NAN).isOk()) { return 4; }

    // 3. Collection iterators on Deque, BinaryHeap, BTreeMap, BTreeSet, BitSet.
    var dq = Deque[i32]();
    dq.pushBack(10);
    dq.pushBack(20);
    dq.pushFront(5);
    var dqSum: i32 = 0;
    for (x in dq) { dqSum += x; }
    assertEq(dqSum, cast[i32](35));

    var heap = BinaryHeap[i32]();
    heap.push(3);
    heap.push(7);
    heap.push(5);
    var heapSum: i32 = 0;
    for (x in heap) { heapSum += x; }
    assertEq(heapSum, cast[i32](15));

    var btm = BTreeMap[i32, i32]();
    _ = btm.insert(3, 30);
    _ = btm.insert(1, 10);
    _ = btm.insert(2, 20);
    var prevKey: i32 = 0;
    var btmValSum: i32 = 0;
    for (entry in btm) {
        const (k, v) = entry;
        if (k <= prevKey) { return 5; }
        prevKey = k;
        btmValSum += v;
    }
    assertEq(btmValSum, cast[i32](60));

    var bts = BTreeSet[i32]();
    _ = bts.insert(9);
    _ = bts.insert(4);
    _ = bts.insert(7);
    var btsSum: i32 = 0;
    for (x in bts) { btsSum += x; }
    assertEq(btsSum, cast[i32](20));

    var bs = BitSet.withBits(128);
    bs.set(3);
    bs.set(65);
    var bsSum: usize = 0;
    for (bit in bs) { bsSum += bit; }
    assertEq(bsSum, cast[usize](68));

    // 4. hashValueKeyed process stability + rand infinite bounds termination.
    const hKey: string = "stable";
    assertEq(hashValueKeyed(hKey), hashValueKeyed(hKey));
    var rng = Pcg64.fromSeed(7);
    const infLow = rangeF64(rng, -f64.INF, 1.0);
    const infHigh = rangeF64(rng, 0.0, f64.INF);
    assertEq(infLow == -f64.INF, true);
    assertEq(infHigh == 0.0, true);

    // 5. Unicode, math, fmt, time, path, json, iter.flatMap, platform, ffi, env.
    assertEq(toLowercaseChar(char.fromU32(0x0130).value()), 'i');
    assertEq(toUppercaseChar(char.fromU32(0x0131).value()), 'I');
    assertEq(toUppercase("ß"), "SS");
    assertEq(isAlphabetic(char.fromU32(0xD7A4).value()), false);

    assertEq(ipow(i64.MAX, 1), i64.MAX);
    assertEq(lerp(-1e308, 1e308, 0.0) == -1e308, true);
    assertEq(log(10.0, 0.0).isNan(), true);

    assertEq(format("{:06}", -f64.INF), "  -inf");
    assertEq(format("{:06}", f64.NAN), "   NaN");
    assertEq(format("{:06}", "hi"), "hi    ");

    assertEq(Duration.MAX.mul(2) == Duration.MAX, true);
    assertEq(DateTime.parseRfc3339("2026-01-01T12:00:60Z").isErr(), true);

    if (isWindowsHost()) {
        assertEq(Path("C:/a/b").normalize().toString(), "C:\\a\\b");
    }
    assertEq(PathBuf("/").withFileName("foo").toString(), "/foo");

    var bigNegRes = parseJson("-9223372036854775809");
    if (bigNegRes.isErr() || bigNegRes.value().asI64().hasValue()) { return 6; }
    var cfgRes = fromJsonString[OptConfig]("{\"name\":\"ink\"}");
    if (cfgRes.isErr() || cfgRes.value().name != "ink" || cfgRes.value().port.hasValue()) { return 7; }

    const flatList = iterRange(1, 4).flatMap[i64](lambda(x: i64) -> Iter[i64] {
        return iterRange(0, x);
    }).collectList();
    // [0, 0, 1, 0, 1, 2] -> len 6, sum 4
    assertEq(flatList.len(), cast[usize](6));

    assertEq(osPlatform() != Platform.Unknown, true);
    assertEq(arch() != Arch.Unknown, true);
    _ = homeDir();
    var cstrRes = CString.fromString("hello");
    if (cstrRes.isErr()) { return 8; }
    var backStr = cstrRes.take().toString();
    if (backStr.isErr() || backStr.value() != "hello") { return 9; }

    // 6. MutexGuard immediate unlock on move-assignment.
    var m1 = Mutex[i32](1);
    var m2 = Mutex[i32](2);
    {
        var g1 = m1.lock();
        var g2 = m2.lock();
        g1 = move(g2);
        // m1 must already be unlocked right now (no re-entrancy trap).
        var g1Again = m1.tryLock();
        assertEq(g1Again.hasValue(), true);
    }

    // 7. Net zero-timeout rejection, leading-zero port rejection, PollEvent exports, and full-duplex AsyncTcpStream.intoSplit.
    assertEq(PollEventRead, cast[u32](1));
    assertEq(PollEventWrite, cast[u32](2));
    if (SocketAddr.parse("127.0.0.1:0080").hasValue()) { return 10; }
    var zeroConn = TcpStream.connectTimeout(SocketAddr.v4(127, 0, 0, 1, 1), Duration.ZERO);
    if (!zeroConn.isErr() || zeroConn.error().kind != IoErrorKind.InvalidInput) { return 11; }

    if (!run[bool](testAsyncChannelCloseNoDeadlock())) { return 12; }
    if (!run[bool](testFullDuplexSplitTcp())) { return 13; }
    return 97;
}
)INK");
    }

    // Verify all P0 audit fixes and core ABI upgrades across SSO strings, bit/overflow intrinsics, deriveClone, self-contained Rc/Result assign, ManuallyDrop[u8], ByteBuffer self-alias, BufReader WouldBlock recovery, BTreeMap NaN, rangeF64 span, JSON f32/i64.MIN, Thread const return, fmt, path, math, time, unicode, and AsyncTcpStream zero timeout.
    TEST_F(Stage6SysrootFixture, StdAndRuntimeAuditRegressionSuite)
    {
        checkNativePackages({"std.core", "std.collections", "std.memory", "std.hash", "std.algo", "std.derive", "std.fmt", "std.io", "std.path", "std.math", "std.rand", "std.time", "std.unicode", "std.encoding", "std.concurrency", "std.net", "std.task", "std.test"}, 88, R"INK(
from std.core import ManuallyDrop, Result, forget;
from std.collections import BTreeMap, BinaryHeap, Deque, List, Map, Set;
from std.memory import Arc, Rc;
from std.hash import defaultSeed, hashValue, hashValueFastWithKeys;
from std.algo import binarySearch, nthElement, sort;
from std.derive import deriveClone;
from std.fmt import format;
from std.io import BufReader, ByteBuffer, IoError, IoErrorKind, Reader;
from std.path import PathBuf;
from std.math import ilog10, lerp;
from std.rand import Xoshiro256, rangeF64;
from std.time import DateTime, Duration;
from std.unicode import toLowercase, toUppercase;
from std.encoding.json import JsonValue, fromJsonString, parse as parseJson;
from std.concurrency import Thread;
from std.net import AsyncTcpStream, SocketAddr;
from std.task import Task, run;
from std.test import assertEq;

// C3 & H18: @deriveClone with reference field + nested optional/array/tuple/Result containers.
@deriveClone
struct ComplexClone {
    public const refVal: &const i32;
    public var optList: optional[List[i32]];
    public var arrLists: array[List[i32], 2];
    public var pair: tuple[string, List[i32]];
    public var res: Result[List[i32], string];
}

// C4: self-contained Rc node assignment must retain before releasing.
#[noncopyable]
struct RcNode {
    public var id: i32;
    #[mutable]
    private var nextBox: *u8;

    public func __construct__(&self, id: i32) -> void {
        self.id = id;
        self.nextBox = nullptr;
    }

    public func attachNext(&const self, next: Rc[RcNode]) -> void {
        self.nextBox = ptrCast[*u8](new Rc[RcNode](move(next)));
    }

    public func nextRef(&const self) -> &const Rc[RcNode] {
        return *ptrCast[*const Rc[RcNode]](self.nextBox);
    }

    public func __deinit__(&self) -> void {
        if (self.nextBox != nullptr) {
            delete ptrCast[*Rc[RcNode]](self.nextBox);
            self.nextBox = nullptr;
        }
    }
}

// H10: self-contained Result assignment where `other` resides inside `self`.
#[noncopyable]
struct SelfResBox {
    public var tag: i32;
    #[mutable]
    private var innerBox: *u8;

    public func __construct__(&self, tag: i32) -> void {
        self.tag = tag;
        self.innerBox = nullptr;
    }

    public func attachInner(&const self, inner: Result[Rc[SelfResBox], string]) -> void {
        self.innerBox = ptrCast[*u8](new Result[Rc[SelfResBox], string](move(inner)));
    }

    public func innerRef(&const self) -> &const Result[Rc[SelfResBox], string] {
        return *ptrCast[*const Result[Rc[SelfResBox], string]](self.innerBox);
    }

    public func __deinit__(&self) -> void {
        if (self.innerBox != nullptr) {
            delete ptrCast[*Result[Rc[SelfResBox], string]](self.innerBox);
            self.innerBox = nullptr;
        }
    }
}

// H20: Thread returning a struct with const fields.
struct ConstThreadResult {
    public const code: i32;
    public const label: string;

    public func __construct__(&self, code: i32, label: string) -> void {
        self.code = code;
        self.label = move(label);
    }
}

// Custom Reader that yields partial bytes, then WouldBlock, then the rest of the line.
struct WouldBlockLineReader : Reader {
    private var stage: i32;

    public func __construct__(&self) -> void {
        self.stage = 0;
    }

    public func read(&self, buf: mut_slice[u8]) -> Result[usize, IoError] {
        if (self.stage == 0) {
            self.stage = 1;
            const part = "hel".bytes();
            for (var i: usize = 0; i < part.len(); i += 1) { buf[i] = part[i]; }
            return Result[usize, IoError].ok(part.len());
        }
        if (self.stage == 1) {
            self.stage = 2;
            return Result[usize, IoError].err(IoError(IoErrorKind.WouldBlock, "try again"));
        }
        if (self.stage == 2) {
            self.stage = 3;
            const part = "lo\r\n".bytes();
            for (var i: usize = 0; i < part.len(); i += 1) { buf[i] = part[i]; }
            return Result[usize, IoError].ok(part.len());
        }
        if (self.stage == 3) {
            self.stage = 4;
            const part = "world\n".bytes();
            for (var i: usize = 0; i < part.len(); i += 1) { buf[i] = part[i]; }
            return Result[usize, IoError].ok(part.len());
        }
        return Result[usize, IoError].ok(0);
    }
}

async func testAsyncZeroConnectTimeout() -> Task[bool] {
    var r = await AsyncTcpStream.connectTimeout(SocketAddr.v4(127, 0, 0, 1, 1), Duration.ZERO);
    return r.isErr() && r.error().kind == IoErrorKind.InvalidInput;
}

comptime {
    // Verify bit/overflow intrinsics at comptime.
    if (cast[u32](0xF0F0).countOnes() != 8) { compileError("comptime countOnes failed"); }
    if (cast[u32](1).leadingZeros() != 31) { compileError("comptime leadingZeros failed"); }
    if (cast[u32](8).trailingZeros() != 3) { compileError("comptime trailingZeros failed"); }
    if (cast[u32](0x12345678).swapBytes() != 0x78563412) { compileError("comptime swapBytes failed"); }
    if (cast[u32](0x80000001).rotateLeft(1) != 0x00000003) { compileError("comptime rotateLeft failed"); }
    if (cast[u32](0x80000001).rotateRight(1) != 0xC0000000) { compileError("comptime rotateRight failed"); }
    if (i32.MAX.checkedAdd(1).hasValue()) { compileError("comptime checkedAdd overflow failed"); }
    if (u32.MIN.checkedSub(1).hasValue()) { compileError("comptime checkedSub underflow failed"); }
    if (i32.MAX.checkedMul(2).hasValue()) { compileError("comptime checkedMul overflow failed"); }
}

public func main() -> i32 {
    // 1. SSO string boundaries (0, 14, 15, 32 bytes) and bit/overflow intrinsics at runtime.
    const s14 = "1234567" + "8901234";
    const s15 = s14 + "5";
    assertEq(s14.len(), cast[usize](14));
    assertEq(s15.len(), cast[usize](15));
    assertEq(s14, "12345678901234");
    assertEq(s15, "123456789012345");
    assertEq(cast[u64](0xFF00FF00FF00FF00).countOnes(), cast[u32](32));
    assertEq(cast[u64](16).trailingZeros(), cast[u32](4));
    assertEq(cast[u32](0x12345678).swapBytes(), cast[u32](0x78563412));
    assertEq(i64.MIN.checkedAbs().hasValue(), false);
    assertEq(i64.MIN.saturatingAbs(), i64.MAX);

    // 2. C3 + H18: @deriveClone with ref slot and nested containers.
    const targetNum: i32 = 77;
    var l1 = List[i32]();
    l1.push(1);
    l1.push(2);
    var l2 = List[i32]();
    l2.push(3);
    var l3 = List[i32]();
    l3.push(4);
    var l4 = List[i32]();
    l4.push(5);
    var l5 = List[i32]();
    l5.push(6);
    const orig = ComplexClone(
        refVal = targetNum,
        optList = optional[List[i32]](move(l1)),
        arrLists = [move(l2), move(l3)],
        pair = ("ok", move(l4)),
        res = Result[List[i32], string].ok(move(l5)),
    );
    var cloned = orig.clone();
    assertEq(cloned.refVal, cast[i32](77));
    cloned.optList.valueMut().push(99);
    assertEq(orig.optList.value().len(), cast[usize](2));
    assertEq(cloned.optList.value().len(), cast[usize](3));
    assertEq(cloned.arrLists[0][0], cast[i32](3));
    assertEq(cloned.arrLists[1][0], cast[i32](4));
    assertEq(cloned.pair[0], "ok");
    assertEq(cloned.pair[1][0], cast[i32](5));
    assertEq(cloned.res.value()[0], cast[i32](6));

    // 3. C4 + H10: self-contained Rc/Result copy-assignment where rhs lives inside lhs.
    var child = Rc[RcNode].make(cast[i32](20));
    var parent = Rc[RcNode].make(cast[i32](10));
    parent.get().attachNext(move(child));
    parent = parent.get().nextRef();
    assertEq(parent.get().id, cast[i32](20));
    assertEq(parent.strongCount(), cast[usize](1));

    var rbInner = Result[Rc[SelfResBox], string].ok(Rc[SelfResBox].make(cast[i32](202)));
    var rbOuter = Result[Rc[SelfResBox], string].ok(Rc[SelfResBox].make(cast[i32](101)));
    rbOuter.value().get().attachInner(move(rbInner));
    rbOuter = rbOuter.value().get().innerRef();
    assertEq(rbOuter.value().get().tag, cast[i32](202));
    assertEq(rbOuter.value().strongCount(), cast[usize](1));

    // 4. C5 + H12: defaultSeed stability and u8 slice length-prefixed hashing.
    const seed1 = defaultSeed();
    const seed2 = defaultSeed();
    assertEq(seed1 != 0, true);
    assertEq(seed1, seed2);
    const aBytes: array[u8, 2] = [1, 2];
    const bBytes: array[u8, 3] = [1, 2, 0];
    const aSlice: slice[u8] = aBytes;
    const bSlice: slice[u8] = bBytes;
    assertEq(hashValue(aSlice) != hashValue(bSlice), true);
    assertEq(hashValueFastWithKeys(aSlice, 11, 22) != hashValueFastWithKeys(bSlice, 11, 22), true);

    // 5. H11: ManuallyDrop[u8] and forget[u8].
    var md1 = ManuallyDrop[u8](cast[u8](42));
    assertEq(*md1.asPtr(), cast[u8](42));
    var md2 = ManuallyDrop[u8].emplace(cast[u8](99));
    assertEq(move(md2).intoInner(), cast[u8](99));
    forget[u8](cast[u8](7));

    // 6. H13: ByteBuffer.write self-aliasing.
    var bb = ByteBuffer();
    _ = bb.write("hello".bytes());
    _ = bb.write(bb.asSlice());
    assertEq(bb.len(), cast[usize](10));
    assertEq(bb.asSlice()[5], cast[u8](104));
    assertEq(bb.asSlice()[9], cast[u8](111));

    // 7. BufReader.readLine preserves partial line bytes across WouldBlock.
    var br = BufReader[WouldBlockLineReader](WouldBlockLineReader(), 8);
    var lRes1 = br.readLine();
    assertEq(lRes1.isErr() && lRes1.error().kind == IoErrorKind.WouldBlock, true);
    var lRes2 = br.readLine();
    assertEq(lRes2.isOk() && lRes2.value().hasValue() && lRes2.value().value() == "hello", true);
    var lRes3 = br.readLine();
    assertEq(lRes3.isOk() && lRes3.value().hasValue() && lRes3.value().value() == "world", true);

    // 8. H16: BTreeMap with NaN keys across node splits, lookups, and removals.
    var bt = BTreeMap[f64, i32]();
    for (var i: i32 = 0; i < 20; i += 1) {
        _ = bt.insert(cast[f64](i), i * 10);
    }
    _ = bt.insert(f64.NAN, 999);
    assertEq(bt.get(f64.NAN) != nullptr && *bt.get(f64.NAN) == 999, true);
    assertEq(bt.remove(f64.NAN).value(), cast[i32](999));
    assertEq(bt.get(f64.NAN) == nullptr, true);

    // 9. H17: rangeF64(-f64.MAX, f64.MAX) spans both negative and positive finite values.
    var rng = Xoshiro256.fromSeed(12345);
    var sawNeg = false;
    var sawPos = false;
    for (var i: i32 = 0; i < 64; i += 1) {
        const v = rangeF64(rng, -f64.MAX, f64.MAX);
        assertEq(v.isFinite(), true);
        if (v < 0.0) { sawNeg = true; }
        if (v > 0.0) { sawPos = true; }
    }
    assertEq(sawNeg && sawPos, true);

    // 10. H19: JSON f32 overflow rejection and i64.MIN consistency.
    var f32Ovf = fromJsonString[f32]("1e40");
    assertEq(f32Ovf.isErr(), true);
    const minF = JsonValue.fromFloat(-9223372036854775808.0);
    const minI = JsonValue.fromInt(i64.MIN);
    assertEq(minF.asI64().hasValue() && minF.asI64().value() == i64.MIN, true);
    assertEq(minF == minI, true);
    var bigNeg = parseJson("-9223372036854775809");
    assertEq(bigNeg.isOk() && !bigNeg.value().asI64().hasValue() && !(bigNeg.value() == minI), true);

    // 11. H20: Thread returning const-field struct.
    var jh = Thread.spawn[ConstThreadResult](lambda() -> ConstThreadResult {
        return ConstThreadResult(42, "const-ok");
    });
    const tr = move(jh).join();
    assertEq(tr.code, cast[i32](42));
    assertEq(tr.label, "const-ok");

    // 12. fmt, path, math, time, unicode, algo, and collections regressions.
    assertEq(format("{:+}", cast[u32](7)), "+7");
    assertEq(format("{:+#06x}", cast[u32](5)), "+0x005");
    assertEq(format("{unclosed {}", 42), "{unclosed 42");
    assertEq(format("{:}<4}", "x"), "x}}}");

    assertEq(PathBuf("/etc/passwd").startsWith(PathBuf(".")), false);
    assertEq(PathBuf(".").startsWith(PathBuf(".")), true);
    assertEq(PathBuf("a/b/.").fileName().value(), "b");
    assertEq(PathBuf("a/b/.").parent().value().toString(), "a");
    assertEq(PathBuf("a/b/..").withFileName("c").toSlash(), "a/b/../c");

    assertEq(lerp(f64.NAN, 2.0, 1.0).isNan(), true);
    assertEq(ilog10(1), cast[u32](0));
    assertEq(ilog10(9), cast[u32](0));
    assertEq(ilog10(10), cast[u32](1));
    assertEq(ilog10(999), cast[u32](2));
    assertEq(ilog10(1000), cast[u32](3));
    assertEq(ilog10(9999999999999999999), cast[u32](18));
    assertEq(ilog10(10000000000000000000), cast[u32](19));
    assertEq(ilog10(u64.MAX), cast[u32](19));

    assertEq(DateTime.parseRfc3339("1990-12-31T15:59:60-08:00").isOk(), true);
    assertEq(DateTime.parseRfc3339("1990-12-31T23:59:60-08:00").isErr(), true);
    assertEq(Duration(u64.MAX, 2000000000) == Duration.MAX, true);
    assertEq(format("{}", Duration.fromMicros(1500)), "1.5ms");

    assertEq(toLowercase("\u0391\u03A3\u0388"), "\u03B1\u03C3\u03AD");
    assertEq(toLowercase("\u0386\u03A3"), "\u03AC\u03C2");
    assertEq(toLowercase("\u0130"), "i\u0307");
    assertEq(toUppercase("hello_ascii_123"), "HELLO_ASCII_123");

    var nums: array[i32, 8] = [5, 2, 7, 2, 9, 1, 2, 4];
    const numsMut: mut_slice[i32] = nums;
    nthElement[i32](numsMut, 3);
    assertEq(nums[3], cast[i32](2));
    sort[i32](numsMut);
    const numsView: slice[i32] = nums;
    assertEq(binarySearch[i32](numsView, 2).isOk(), true);

    // 13. H2 Map/Set + Deque + BinaryHeap + AsyncTcpStream zero timeout.
    var hMap = Map[string, i32]();
    for (var i: i32 = 0; i < 64; i += 1) {
        _ = hMap.insert("k" + i.toString(), i);
    }
    assertEq(hMap.len(), cast[usize](64));
    for (var i: i32 = 0; i < 32; i += 1) {
        assertEq(hMap.remove("k" + i.toString()).value(), i);
    }
    assertEq(hMap.len(), cast[usize](32));
    var hMapCopy = hMap.clone();
    assertEq(hMapCopy.len(), cast[usize](32));
    assertEq(*hMapCopy.get("k63"), cast[i32](63));

    var dq = Deque[i32]();
    for (var i: i32 = 0; i < 20; i += 1) { dq.pushBack(i); }
    for (var i: i32 = 0; i < 10; i += 1) { assertEq(dq.popFront().value(), i); }
    var dqSum: i32 = 0;
    for (v in dq) { dqSum += v; }
    assertEq(dqSum, cast[i32](145));

    var bh = BinaryHeap[i32]();
    bh.push(30); bh.push(10); bh.push(50); bh.push(20); bh.push(40);
    const sorted = move(bh).intoSortedList();
    assertEq(sorted.len(), cast[usize](5));
    assertEq(sorted[0], cast[i32](10));
    assertEq(sorted[4], cast[i32](50));

    assertEq(run[bool](testAsyncZeroConnectTimeout()), true);
    return 88;
}
)INK");
    }

    // Verify std.core.Iter[T] zero-import built-in/range/string pipelines, std.collections native .iter/.iterRef/.iterMut/.intoIter and protocol-driven .collect[C]() without importing std.iter, noncopyable early-drop safety, and std.iter LINQ extensions.
    TEST_F(Stage6SysrootFixture, CoreIterNativeContainersCollectAndLinqExtensions)
    {
        // 1. Zero imports: std.core prelude extensions on ranges, arrays, slices, mut_slices, and strings.
        checkNativePackages({}, 98, R"INK(
#[noncopyable]
private struct BoxedVal {
    public var v: i32;

    public func __construct__(&self, v: i32) -> void {
        self.v = v;
    }
}

public func main() -> i32 {
    const rSum = (1..11).iter()
        .filter(lambda(&const x) => (x % 2) == 0)
        .map(lambda(x) => x * x)
        .sum();
    if (rSum != 220) { return 1; }
    if ((1..=5).iter().product() != 120) { return 2; }
    if ((10..).iter().take(4).sum() != 46) { return 3; }

    var loopSum: i64 = 0;
    for (x in (1..6).iter().filter(lambda(&const v) => v > 2)) {
        loopSum += x;
    }
    if (loopSum != 12) { return 4; }

    var arr: array[i32, 4] = [1, 2, 3, 4];
    arr.iterMut().forEach(lambda(p: *i32) -> void { *p = *p * 10; });
    if (arr.iterRef().map(lambda(p) => *p).sum() != 100) { return 5; }

    const mView: mut_slice[i32] = arr;
    mView.iterMut().forEach(lambda(p: *i32) -> void { *p = *p + 1; });
    const sView: slice[i32] = arr;
    if (sView.iter().sum() != 104) { return 6; }

    var nc: array[BoxedVal, 2] = [BoxedVal(7), BoxedVal(8)];
    nc.iterMut().forEach(lambda(p: *BoxedVal) -> void { p->v += 10; });
    if (nc.iterRef().map(lambda(p) => p->v).sum() != 35) { return 7; }

    const s: string = "a中b";
    if (s.charsIter().count() != 3) { return 8; }
    if (s.bytesIter().count() != 5) { return 9; }
    const bIdx = s.charIndicesIter().filter(lambda(&const p) => p[1] == 'b').first();
    if (!bIdx.hasValue() || bIdx.value()[0] != 4) { return 10; }

    const only = (7..8).iter().single();
    if (!only.hasValue() || only.value() != 7) { return 11; }
    if ((7..9).iter().single().hasValue() || (7..7).iter().single().hasValue()) { return 12; }

    const fm = (1..6).iter().findMap(lambda(x) => if (x == 4) optional[i64](x * 100) else optional[i64]());
    if (!fm.hasValue() || fm.value() != 400) { return 13; }

    return 98;
}
)INK");

        // 2. Only std.collections (no std.iter): native container iterators, noncopyable intoIter early-drop cleanup, and protocol collect[C]().
        checkNativePackages({"std.collections"}, 99, R"INK(
from std.collections import BTreeMap, BTreeSet, BinaryHeap, BitSet, Deque, List, Map, Set;

private var DropCount: i32 = 0;

#[noncopyable]
private struct Tracked {
    public var id: i32;

    public func __construct__(&self, id: i32) -> void {
        self.id = id;
    }

    public func __deinit__(&self) -> void {
        DropCount += 1;
    }
}

public func main() -> i32 {
    var nums: List[i32] = [3, 1, 4, 1, 5];
    nums.iterMut().forEach(lambda(p: *i32) -> void { *p += 10; });
    const doubled = nums.iter()
        .filter(lambda(&const x) => x >= 13)
        .map(lambda(x) => x * 2)
        .collect[List[i32]]();
    if (doubled.len() != 3 || doubled[0] != 26 || doubled[1] != 28 || doubled[2] != 30) { return 1; }

    const uniq = nums.iter().collect[Set[i32]]();
    if (uniq.len() != 4) { return 2; }
    if (uniq.iterRef().map(lambda(p) => *p).sum() != 53) { return 3; }

    var dq = nums.iter().collect[Deque[i32]]();
    for (&x in dq) { x += 1; }
    dq.iterMut().forEach(lambda(p: *i32) -> void { *p += 1; });
    if (dq.iterRef().map(lambda(p) => *p).sum() != 74) { return 4; }
    if (move(dq).intoIter().take(2).sum() != 28) { return 5; }

    const heap = nums.iter().collect[BinaryHeap[i32]]();
    if (heap.iter().sum() != 64 || move(heap).intoIter().sum() != 64) { return 6; }

    const bts = nums.iter().collect[BTreeSet[i32]]();
    const btsList = bts.iter().collect[List[i32]]();
    if (btsList.len() != 4 || btsList[0] != 11 || btsList[3] != 15) { return 7; }

    DropCount = 0;
    {
        var tracked = List[Tracked]();
        tracked.push(Tracked(1));
        tracked.push(Tracked(2));
        tracked.push(Tracked(3));
        tracked.push(Tracked(4));
        if (tracked.iterRef().map(lambda(p) => p->id).sum() != 10) { return 8; }
        if (move(tracked).intoIter().take(2).map(lambda(t) => t.id).sum() != 3) { return 9; }
    }
    if (DropCount != 4) { return 10; }

    var scores: Map[string, i32] = ["a": 80, "b": 95, "c": 90];
    scores.iterMut().forEach(lambda(e) { *(&e->valueMut()) += 5; });
    if (scores.valuesIter().sum() != 280 || scores.keysIter().count() != 3) { return 11; }
    if (scores.valuesIterRef().map(lambda(p) => *p).sum() != 280) { return 12; }

    const top = scores.iter()
        .filter(lambda(&const kv) => kv[1] >= 95)
        .collect[Map[string, i32]]();
    if (top.len() != 2 || *top.get("b") != 100 || *top.get("c") != 95) { return 13; }

    DropCount = 0;
    {
        var tmap = Map[i32, Tracked]();
        _ = tmap.insert(1, Tracked(10));
        _ = tmap.insert(2, Tracked(20));
        _ = tmap.insert(3, Tracked(30));
        const oneSum = move(tmap).intoIter().take(1).map(lambda(kv) {
            var (k, v) = move(kv);
            return k + v.id;
        }).sum();
        if (oneSum != 11) { return 14; }
    }
    if (DropCount != 3) { return 15; }

    const btm = top.iter().collect[BTreeMap[string, i32]]();
    if (btm.len() != 2 || btm.valuesIter().sum() != 195 || btm.iterRef().map(lambda(e) => e->value()).sum() != 195) { return 16; }

    var bs = BitSet.withBits(128);
    bs.set(2);
    bs.set(70);
    if (bs.iter().sum() != 72) { return 17; }

    return 99;
}
)INK");

        // 3. std.iter LINQ extensions (distinct, orderBy, orderByDesc, groupBy, collectList, collectSet, Generator.intoIter).
        checkNativePackages({"std.collections", "std.iter"}, 100, R"INK(
from std.collections import List;
import std.iter;

private struct Person {
    public var name: string;
    public var dept: string;
    public var age: i32;
    public var seq: i32;

    public func __construct__(&self, name: string, dept: string, age: i32, seq: i32) -> void {
        self.name = move(name);
        self.dept = move(dept);
        self.age = age;
        self.seq = seq;
    }
}

private generator func genNums() -> std.iter.Generator[i32] {
    yield 10;
    yield 20;
    yield 30;
}

public func main() -> i32 {
    const arr: array[i32, 6] = [3, 1, 2, 1, 3, 4];
    const d = arr.iter().distinct().collectList();
    if (d.len() != 4 || d[0] != 3 || d[1] != 1 || d[2] != 2 || d[3] != 4) { return 1; }
    if (arr.iter().collectSet().len() != 4) { return 2; }

    var people = List[Person]();
    people.push(Person("Alice", "eng", 30, 1));
    people.push(Person("Bob", "ops", 25, 2));
    people.push(Person("Cara", "eng", 25, 3));
    people.push(Person("Dan", "ops", 30, 4));

    const ordered = move(people).intoIter()
        .orderBy(lambda(&const p) => p.age)
        .collectList();
    if (ordered.len() != 4 || ordered[0].seq != 2 || ordered[1].seq != 3 || ordered[2].seq != 1 || ordered[3].seq != 4) { return 3; }

    const desc = ordered.iterRef()
        .orderByDesc(lambda(&const p) => p->age)
        .map(lambda(p) => p->seq)
        .collectList();
    if (desc.len() != 4 || desc[0] != 1 || desc[1] != 4 || desc[2] != 2 || desc[3] != 3) { return 4; }

    const grouped = move(ordered).intoIter()
        .groupBy(lambda(&const p) => p.dept);
    if (grouped.len() != 2 || grouped.get("eng")->len() != 2 || grouped.get("ops")->len() != 2) { return 5; }

    if (genNums().intoIter().map(lambda(x) => x + 1).sum() != 63) { return 6; }

    return 100;
}
)INK");
    }

    // Verify industrial stdlib review fixes across all packages: BTreeEntry mut/ref iteration, Map SipHash/Entry, Sha256, Unicode 15.1 utf8proc, Url/Json private-field guard/ParseOptions, DateTime safety, fmt scientific/truncation/strconv re-exports, AsyncNotify cold-drop/notifyAll, Latch/Semaphore/Barrier handoff, Condvar(&MutexGuard), select2/AsyncRwLock/AsyncBarrier/AsyncOnceCell/withTaskGroup, and caller-side debugAssert folding.
    TEST_F(Stage6SysrootFixture, StdIndustrialReviewRegressionSuite)
    {
        // 1. Core, derive, algo, hash, collections, and iter upgrades.
        checkNativePackages({"std.core", "std.algo", "std.derive", "std.hash", "std.collections", "std.iter", "std.fmt", "std.task", "std.test"}, 71, R"INK(
from std.core import Cell, Ordering, Result;
from std.algo import equalRange, partitionPoint, sortByKey, unique;
from std.derive import deriveClone, deriveDefault, deriveDisplay, deriveEq, deriveOrd;
from std.hash import RandomState, Sha256, SipHasher24;
from std.collections import BTreeMap, BTreeSet, BitSet, Deque, List, Map, MinHeap;
from std.fmt import format;
from std.iter import AsyncGenerator, AsyncIter;
from std.task import Task, run;
from std.test import assertApproxEqF32, assertEndsWith, assertEq, assertFalse, assertSliceEq, assertStartsWith, assertTrue, blackBox;
import std.iter;

public interface Greeter {
    func tag(&const self) -> i32;
}

public struct LoudGreeter : Greeter {
    public var code: i32;

    public func __construct__(&self, code: i32) -> void {
        self.code = code;
    }

    public func tag(&const self) -> i32 {
        return self.code;
    }
}

@deriveClone
public struct GreeterHolder {
    public const ref: &const Greeter;

    public func __construct__(&self, ref: &const Greeter) -> void {
        self.ref = ref;
    }
}

@deriveEq
@deriveOrd
@deriveDisplay
public struct Score {
    public var level: i32;
    public var points: i32;

    public func __construct__(&self, level: i32, points: i32) -> void {
        self.level = level;
        self.points = points;
    }
}

@deriveDisplay
@deriveDefault
public struct DefaultScore {
    public var level: i32 = 7;
    public var points: i32 = 42;
}

private async generator func asyncNums() -> AsyncGenerator[i32] {
    yield 10;
    yield 20;
    yield 30;
}

private async func testAsyncIter() -> Task[i32] {
    const total = await asyncNums().intoAsyncIter().fold[i32](0, lambda(acc: i32, x: i32) => acc + x);
    return total;
}

public func main() -> i32 {
    // optional, Result, Cell, Ordering, slice helpers
    const optA = optional[i32](10);
    assertTrue(optA.isSome());
    assertFalse(optA.isNone());
    assertEq(optA.map[i32](lambda(x: &const i32) => x * 2).valueOr(0), cast[i32](20));
    assertTrue(optA.filter(lambda(x: &const i32) => x > 5).isSome());
    assertTrue(Ordering.Less.reverse().isGt());

    const c1 = Cell[i32](3);
    const c2 = Cell[i32](9);
    c1.swap(c2);
    c1.update(lambda(v: i32) => v + 1);
    assertEq(c1.get(), cast[i32](10));
    assertEq(c2.get(), cast[i32](3));

    const rOk = Result[i32, string].ok(5).andThen[i32](lambda(x: i32) => Result[i32, string].ok(x + 7));
    assertEq(rOk.value(), cast[i32](12));

    // @deriveClone on interface ref, @deriveDefault with field defaults, @deriveOrd, @deriveDisplay
    const g = LoudGreeter(99);
    const h1 = GreeterHolder(g);
    const h2 = h1.clone();
    assertEq(h2.ref.tag(), cast[i32](99));

    const defScore = DefaultScore.defaultValue();
    assertEq(defScore.level, cast[i32](7));
    assertEq(defScore.points, cast[i32](42));
    assertTrue(Score(1, 50) < Score(2, 10));
    assertStartsWith(format("{}", defScore), "example.DefaultScore(");
    assertEndsWith(format("{}", defScore), "42)");

    // std.algo: sortByKey, partitionPoint, equalRange, unique
    var arr: array[i32, 6] = [4, 2, 2, 5, 1, 2];
    const msl: mut_slice[i32] = arr;
    sortByKey[i32, i32](msl, lambda(x: &const i32) => x);
    const sl: slice[i32] = arr;
    const (lo, hi) = equalRange[i32](sl, 2);
    assertEq(lo, cast[usize](1));
    assertEq(hi, cast[usize](4));
    assertEq(partitionPoint[i32](sl, lambda(x: &const i32) => x < 4), cast[usize](4));
    const ulen = unique[i32](msl);
    assertEq(ulen, cast[usize](4));
    const expectedUniq: array[i32, 4] = [1, 2, 4, 5];
    const euSlice: slice[i32] = expectedUniq;
    assertSliceEq[i32](sl[0..ulen], euSlice);

    // std.hash: FIPS 180-4 SHA-256("abc"), SipHasher24, RandomState
    assertEq(Sha256.digestHex("abc".bytes()), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    const rs = RandomState();
    var sh24 = SipHasher24.withKeys(1, 2);
    sh24.write("ink".bytes());
    assertTrue(sh24.finish() != 0 || rs.keys()[0] != 0 || rs.keys()[1] != 0);

    // std.collections: Map.withRandomState + Entry + MinHeap + BTreeMap ref/mut/range/pop + BTreeSet algebra + BitSet Display
    var rmap = Map[string, i32].withRandomState();
    rmap.entry("hits").orInsert(10) += 5;
    rmap.entry("hits").orInsert(99) += 1;
    assertEq(*rmap.get("hits"), cast[i32](16));

    var mh = MinHeap[i32]();
    mh.push(30);
    mh.push(10);
    mh.push(20);
    assertEq(mh.pop().value(), cast[i32](10));

    var btm = BTreeMap[i32, i32]();
    _ = btm.insert(10, 100);
    _ = btm.insert(20, 200);
    _ = btm.insert(30, 300);
    _ = btm.insert(40, 400);
    for (&e in btm) {
        e.valueMut() += 1;
    }
    var refSum: i32 = 0;
    for (&const e in btm) {
        refSum += e.value();
    }
    assertEq(refSum, cast[i32](1004));
    const rangeVals = btm.range(15, 35);
    assertEq(rangeVals.len(), cast[usize](2));
    var pf = btm.popFirst();
    var pl = btm.popLast();
    assertEq(pf.take()[0], cast[i32](10));
    assertEq(pl.take()[0], cast[i32](40));

    var s1 = BTreeSet[i32]();
    _ = s1.insert(1); _ = s1.insert(2); _ = s1.insert(3);
    var s2 = BTreeSet[i32]();
    _ = s2.insert(2); _ = s2.insert(3); _ = s2.insert(4);
    const inter = s1.intersectionWith(s2);
    assertEq(inter.len(), cast[usize](2));
    assertEq(s1.popFirst().value(), cast[i32](1));

    var bs = BitSet.withBits(16);
    assertTrue(bs.none());
    bs.set(3);
    assertTrue(bs.any());
    assertStartsWith(format("{}", bs), "BitSet{3}");

    // std.iter: sorted, chunked, partitionList, AsyncIter
    const rawArr: array[i32, 5] = [5, 1, 4, 2, 3];
    const sortedList = rawArr.iter().sorted().collectList();
    assertEq(sortedList[0], cast[i32](1));
    assertEq(sortedList[4], cast[i32](5));
    const chunks = rawArr.iter().chunked(2).collectList();
    assertEq(chunks.len(), cast[usize](3));
    const (evens, odds) = rawArr.iter().partitionList(lambda(x: &const i32) => (x % 2) == 0);
    assertEq(evens.len(), cast[usize](2));
    assertEq(odds.len(), cast[usize](3));
    assertEq(run[i32](testAsyncIter()), cast[i32](60));

    // std.test helpers
    assertApproxEqF32(cast[f32](1.0), cast[f32](1.000001));
    assertEq(blackBox[i32](71), cast[i32](71));
    return 71;
}
)INK");

        // 2. fmt, io, path, fs, env, platform, ffi, time, math, rand, unicode, net, and encoding upgrades.
        checkNativePackages({"std.fmt", "std.io", "std.path", "std.fs", "std.env", "std.platform", "std.ffi", "std.time", "std.math", "std.rand", "std.unicode", "std.net", "std.encoding", "std.task", "std.test", "std.collections"}, 72, R"INK(
from std.collections import List, Map, Set;
from std.core import Result, fromUtf8;
from std.fmt import StringBuilder, format, parseF64, parseI32;
from std.io import BufReader, ByteBuffer, IoError, IoErrorKind, LineWriter, SeekFrom;
from std.path import Path, PathBuf;
from std.fs import File, OpenOptions, createDirAll, removeDirAll, tryExists;
from std.env import joinPaths, splitPaths, tempDir;
from std.platform import LINE_ENDING, POINTER_BITS;
from std.ffi import CStr, OsString;
from std.time import DateTime, Duration, Weekday;
from std.math import FpCategory, checkedLcm, checkedPow, divEuclid, remEuclid;
import std.math;
from std.rand import OsRng, Xoshiro256, rangeU64Inclusive;
from std.unicode import UNICODE_VERSION, caseFold, decodeUtf16Le, decodeUtf16Lossy, encodeUtf16Le, eqIgnoreCase, graphemes, isNfc, normalizeNfc, normalizeNfd, strWidth;
from std.net import Ipv6Addr, SocketAddr, asyncLookupHost;
from std.encoding import JsonValue, ParseOptions, Url;
from std.encoding.base64 import decodeNoPad, decodeStrict, encode, encodeNoPad;
from std.encoding.hex import decodeBytes as hexDecodeBytes;
from std.encoding.json import fromJson, parseWithOptions, toJson;
from std.task import ThreadPool, run;
from std.test import assertEq, assertFalse, assertTrue;

public enum Color {
    case Red = 0, Green = 1, Blue = 2;
}

public struct Payload {
    public var color: Color;
    public var ch: char;
    public var pair: tuple[i32, string];
    public var tags: Set[i32];
    public var counts: Map[string, i32];

    public func __construct__(&self, color: Color, ch: char, pair: tuple[i32, string], tags: Set[i32], counts: Map[string, i32]) -> void {
        self.color = color;
        self.ch = ch;
        self.pair = move(pair);
        self.tags = move(tags);
        self.counts = move(counts);
    }
}

public func main() -> i32 {
    // std.fmt: strconv re-exports, scientific, string precision, negative +x fix, IoError formatting, StringBuilder pop/truncate
    assertEq(parseI32("42").value(), cast[i32](42));
    assertTrue(parseF64("3.5").isOk());
    assertEq(format("{:.3}", "abcdef"), "abc");
    assertEq(format("{:e}", 1234.5), "1.234500e3");
    assertEq(format("{:+x}", cast[i8](-1)), "ff");
    assertEq(format("{:+}", cast[i8](15)), "+15");
    assertTrue("disk full" in format("{}", IoError(IoErrorKind.StorageFull, "disk full")));
    var sb = StringBuilder();
    sb.pushStr("abcd");
    const poppedChar = sb.pop();
    assertEq(poppedChar.value(), 'd');
    sb.truncate(2);
    assertEq(move(sb).intoString(), "ab");

    // std.io: BufReader fillBuf/consume/readUntil/lines & LineWriter
    var mem = ByteBuffer();
    _ = mem.write("alpha\nbeta\n".bytes());
    _ = mem.seek(SeekFrom.start(0));
    var br = BufReader[ByteBuffer](move(mem));
    var untilRes = br.readUntil(cast[u8](10));
    assertEq(untilRes.value().len(), cast[usize](6));
    assertEq(br.readLine().value().value(), "beta");

    var sink = ByteBuffer();
    var lw = LineWriter[ByteBuffer](move(sink));
    _ = lw.write("hi\nthere".bytes());
    var innerRes = move(lw).intoInner();
    const inner = innerRes.take();
    assertEq(inner.asBytes().len(), cast[usize](8));

    // std.path, std.env, std.platform, std.ffi
    assertTrue(POINTER_BITS >= 32 && !LINE_ENDING.isEmpty());
    const p = Path("/a/b/c.txt");
    assertEq(p.relativeTo(Path("/a/d")).value().toSlash(), "../b/c.txt");
    assertTrue(p.typedComponents().len() >= 4);
    var pList = List[PathBuf]();
    pList.push(PathBuf("/tmp/one"));
    pList.push(PathBuf("/tmp/two"));
    const joined = joinPaths(pList.asSlice());
    assertEq(splitPaths(joined).len(), cast[usize](2));
    assertTrue(CStr.fromPtrChecked(nullptr).isNone());
    const osStr = OsString.fromString("native");
    assertEq(osStr.toString().value(), "native");

    // std.fs: readAt, writeAt, tryClone, tryExists, removeDirAll
    var tmpRes = tempDir();
    const baseDir = tmpRes.take().join("ink_std_review_fs_72");
    _ = removeDirAll(baseDir);
    assertTrue(createDirAll(baseDir.join("sub")).isOk());
    const fPath = baseDir.join("sub").join("data.txt");
    {
        var opts = OpenOptions();
        _ = opts.read(true).write(true).create(true).truncate(true);
        var fRes = opts.open(fPath);
        var f = fRes.take();
        assertEq(f.writeAt(0, "hello world".bytes()).value(), cast[usize](11));
        assertEq(f.writeAt(6, "INK".bytes()).value(), cast[usize](3));
        var f2Res = f.tryClone();
        var f2 = f2Res.take();
        var rb: array[u8, 11] = [0; 11];
        const rslice: mut_slice[u8] = rb;
        assertEq(f2.readAt(0, rslice).value(), cast[usize](11));
        var utf8Res = fromUtf8(rb);
        assertEq(utf8Res.take(), "hello INKld");
    }
    assertTrue(tryExists(fPath).value());
    assertTrue(removeDirAll(baseDir).isOk());
    assertFalse(tryExists(baseDir).value());

    // std.time: DateTime validation, weekday/dayOfYear, mutated-field formatting safety, leap second
    const leap = DateTime.tryNew(2024, 2, 29, 12, 0, 0, 0);
    assertTrue(leap.isOk());
    assertTrue(leap.value().weekday() == Weekday.Thursday);
    assertEq(leap.value().dayOfYear(), cast[u32](60));
    assertTrue(DateTime.tryNew(2023, 2, 29, 0, 0, 0, 0).isErr());
    var badDt = leap.value();
    badDt.year = -999999;
    badDt.month = 999;
    badDt.nanosecond = 2000000000;
    assertTrue(!badDt.toRfc3339().isEmpty());
    const ls = DateTime.parseRfc3339("1990-12-31T23:59:60Z").value();
    assertEq(ls.second, cast[u32](59));
    assertEq(ls.nanosecond, cast[u32](999999999));
    assertEq(Duration.fromMins(2).asSecs(), cast[u64](120));
    assertTrue(Duration.tryFromSecsF64(-1.0).isNone());
    assertEq(Duration.fromSecs(3).checkedMul(4).value().asSecs(), cast[u64](12));

    // std.math & std.rand
    assertTrue((cast[f64](1.5)).classify() == FpCategory.Normal);
    assertEq((cast[f64](2.5)).roundEven(), 2.0);
    assertEq((cast[f64](3.5)).roundEven(), 4.0);
    assertEq(checkedLcm(12, 18).value(), cast[u64](36));
    assertEq(checkedPow(2, 10).value(), cast[i64](1024));
    assertEq(divEuclid(-7, 3), cast[i64](-3));
    assertEq(remEuclid(-7, 3), cast[i64](2));

    var rngRes = Xoshiro256.tryFromEntropy();
    var rng = rngRes.take();
    rng.jump();
    const rv = rangeU64Inclusive[Xoshiro256](rng, 5, 5);
    assertEq(rv, cast[u64](5));
    var osRng = OsRng();
    var randBuf: array[u8, 8] = [0; 8];
    const randMut: mut_slice[u8] = randBuf;
    assertTrue(osRng.tryFillBytes(randMut).isOk());

    // std.unicode (utf8proc 2.9.0 / Unicode 15.1)
    assertEq(UNICODE_VERSION, "15.1.0");
    const decomp = "e\u0301";
    const comp = normalizeNfc(decomp);
    assertEq(comp, "\u00E9");
    assertTrue(isNfc(comp));
    assertEq(normalizeNfd(comp), decomp);
    assertEq(caseFold("Stra\u00DFe"), "strasse");
    assertTrue(eqIgnoreCase("STRASSE", "Stra\u00DFe"));
    assertEq(strWidth("A\u4E2D"), cast[usize](3));
    assertEq(graphemes("a" + decomp + "b").len(), cast[usize](3));
    const u16le = encodeUtf16Le("hi\u4E2D");
    assertEq(decodeUtf16Le(u16le.asSlice()).value(), "hi\u4E2D");
    const badSurr: array[u16, 2] = [0xD800, 0x0041];
    const badSurrSlice: slice[u16] = badSurr;
    assertEq(decodeUtf16Lossy(badSurrSlice), "\uFFFDA");

    // std.net: RFC 5952 IPv4-mapped + scopeId + asyncLookupHost
    assertEq(Ipv6Addr.parse("::ffff:192.0.2.1").value().toString(), "::ffff:192.0.2.1");
    const scoped = SocketAddr.parse("[fe80::1%7]:8080").value();
    assertEq(scoped.scopeId, cast[u32](7));
    assertEq(scoped.toString(), "[fe80::1%7]:8080");
    const pool = ThreadPool(1);
    const resolved = run[Result[List[SocketAddr], IoError]](asyncLookupHost("localhost", 8080, pool));
    assertTrue(resolved.isOk() && resolved.value().len() >= 1);

    // std.encoding: Url, base64 strict/noPad, hex bytes, JSON ParseOptions/line/col/types/deep-drop
    const url = Url.parse("https://user@example.com:8443/a/b?k=1#frag").value();
    assertEq(url.scheme, "https");
    assertEq(url.host, "example.com");
    assertEq(url.port.value(), cast[u16](8443));
    assertEq(url.path, "/a/b");
    assertEq(url.query.value(), "k=1");
    assertEq(url.fragment.value(), "frag");

    const b64Pad = encode("ink!".bytes());
    assertTrue(decodeStrict(b64Pad).isOk());
    assertTrue(decodeNoPad(b64Pad).isErr());
    const b64No = encodeNoPad("ink!".bytes());
    assertTrue(decodeNoPad(b64No).isOk());
    assertTrue(decodeStrict(b64No).isErr());
    assertEq(hexDecodeBytes("696e6b".bytes()).value().len(), cast[usize](3));

    var dupOpts = ParseOptions();
    dupOpts.rejectDuplicateKeys = true;
    const dupRes = parseWithOptions("{\"a\":1,\"a\":2}", dupOpts);
    assertTrue(dupRes.isErr());
    const errRes = parseWithOptions("{\n  \"a\": @\n}", dupOpts);
    assertTrue(errRes.isErr() && errRes.error().line == 2);

    var tags = Set[i32]();
    _ = tags.insert(3);
    _ = tags.insert(9);
    var counts = Map[string, i32]();
    _ = counts.insert("x", 11);
    const pObj = Payload(Color.Green, 'Z', (7, "ok"), move(tags), move(counts));
    const jv = toJson[Payload](pObj);
    assertEq(*jv.get("color")->asString(), "Green");
    var backRes = fromJson[Payload](jv);
    const back = backRes.take();
    assertTrue(back.color == Color.Green);
    assertEq(back.ch, 'Z');
    assertEq(back.pair[0], cast[i32](7));
    assertTrue(9 in back.tags);
    assertEq(*back.counts.get("x"), cast[i32](11));

    // Deep nested JSON iterative drop check (no stack overflow)
    var deep = JsonValue.fromInt(1);
    for (var i: i32 = 0; i < 64; i += 1) {
        var wrap = JsonValue.array();
        wrap.push(move(deep));
        deep = move(wrap);
    }
    return 72;
}
)INK");

        // 3. atomic, concurrency, task, debug, and test upgrades.
        checkNativePackages({"std.atomic", "std.concurrency", "std.task", "std.memory", "std.time", "std.debug", "std.test"}, 73, R"INK(
from std.atomic import Atomic, AtomicPtr, MemoryOrder, spinLoopHint;
from std.concurrency import AtomicBool, AtomicUsize, Barrier, Condvar, Latch, Mutex, OnceCell, Semaphore, Thread, boundedChannel, unboundedChannel;
from std.core import Result;
from std.debug import Backtrace, debugAssert, debugAssertLazy, isDebugBuild;
from std.memory import Arc;
from std.task import Either, Interval, MissedTickBehavior, Task, TaskGroup, ThreadPool, run, select2, sleep, withTaskGroup, yieldNow;
from std.task.sync import AsyncBarrier, AsyncNotify, AsyncOnceCell, AsyncRwLock;
from std.task.channel import boundedAsyncChannel;
from std.time import Duration;
from std.test import assertEq, assertFalse, assertTrue;

private async func fastInt() -> Task[i32] {
    await yieldNow();
    return 55;
}

private async func slowStr() -> Task[string] {
    await sleep(Duration.fromMillis(200));
    return "slow";
}

private async func runGroupBody(g: &TaskGroup, ab: AsyncBarrier, cell: AsyncOnceCell[i32]) -> Task[i32] {
    var h1 = g.spawn[bool](ab.wait());
    var h2 = g.spawn[bool](ab.wait());
    const b1 = await move(h1).wait();
    const b2 = await move(h2).wait();
    assertTrue((b1 && !b2) || (!b1 && b2), "async-barrier");
    const p = await cell.getOrInit(lambda() -> Task[i32] { return fastInt(); });
    return *p;
}

private async func asyncSuite() -> Task[i32] {
    // 1. AsyncNotify cold-drop must NOT lose stored permit!
    const n = AsyncNotify();
    n.notifyOne();
    {
        var unused = n.notified();
        _ = &unused;
    }
    // Stored permit must still be available when awaited!
    await n.notified();

    // 2. Heterogeneous select2
    var pick = await select2[i32, string](fastInt(), slowStr());
    assertTrue(pick.isFirst(), "select2");
    assertEq(move(pick).takeFirst(), cast[i32](55));

    // 3. Interval cold-drop & MissedTickBehavior
    var iv = Interval.every(Duration.fromMillis(5));
    iv.setMissedTickBehavior(MissedTickBehavior.Skip);
    {
        var coldTick = iv.tick();
        _ = &coldTick;
    }
    await iv.tick();

    // 4. AsyncRwLock, AsyncBarrier, AsyncOnceCell, withTaskGroup
    const rw = AsyncRwLock[i32](10);
    {
        const r1 = await rw.read();
        const r2 = await rw.read();
        assertEq(*r1 + *r2, cast[i32](20));
    }
    {
        var w = await rw.write();
        w.getMut() = 35;
    }
    assertEq(*(await rw.read()), cast[i32](35));

    const ab = AsyncBarrier(2);
    const cell = AsyncOnceCell[i32]();
    const grpSum = await withTaskGroup[i32](lambda[ab = ab.clone(), cell = cell.clone()](g: &TaskGroup) -> Task[i32] {
        return runGroupBody(g, ab.clone(), cell.clone());
    });
    assertEq(grpSum, cast[i32](55));

    // 5. Arc[ThreadPool] (&const self submitClosure) & boundedAsyncChannel
    const pool = Arc[ThreadPool].make(cast[usize](1));
    const squared = await pool.get().submitClosure[i32](lambda() -> i32 { return 6 * 6; });
    assertEq(squared, cast[i32](36));

    const (atx, arx) = boundedAsyncChannel[i32](2);
    assertTrue(atx.trySend(1), "async-chan-1");
    assertTrue(atx.trySend(2), "async-chan-2");
    assertFalse(atx.trySend(3), "async-chan-3");
    assertEq((await arx.recv()).value(), cast[i32](1));
    return 73;
}

public func main() -> i32 {
    // std.atomic upgrades
    spinLoopHint();
    const ab: AtomicBool = Atomic[bool](false);
    assertFalse(ab.fetchOr(true), "ab-or");
    assertTrue(ab.fetchXor(true), "ab-xor");
    assertFalse(ab.fetchAnd(true), "ab-and");
    const au: AtomicUsize = Atomic[usize](4);
    assertEq(au.load(), cast[usize](4));

    var x1: i32 = 1;
    var x2: i32 = 2;
    const ap = AtomicPtr[i32](addrOf(x1));
    const prevPtr = ap.fetchUpdate(MemoryOrder.AcqRel, MemoryOrder.Acquire, lambda[p2 = addrOf(x2)](cur: *i32) -> optional[*i32] {
        _ = cur;
        return optional[*i32](p2);
    });
    assertTrue(prevPtr.hasValue() && prevPtr.value() == addrOf(x1), "ap-prev");
    assertTrue(ap.load() == addrOf(x2), "ap-new");

    // Condvar paired directly with MutexGuard[T] + waitWhile
    const m = Arc[Mutex[i32]].make(cast[i32](0));
    const cv = Arc[Condvar].make();
    const m2 = m.clone();
    const cv2 = cv.clone();
    var th = Thread.spawnVoid(lambda[m2 = move(m2), cv2 = move(cv2)]() -> void {
        var g = m2.get().lock();
        g.getMut() = 9;
        cv2.get().notifyOne();
    });
    {
        var g = m.get().lock();
        cv.get().waitWhile[i32](g, lambda(v: &const i32) => v < 9);
        assertEq(*g, cast[i32](9));
    }
    move(th).join();

    // Latch & Semaphore handoff-destruction stress
    for (var iter: i32 = 0; iter < 16; iter += 1) {
        const lptr = new Latch(1);
        var lt = Thread.spawnVoid(lambda[lptr]() -> void { lptr->countDown(); });
        lptr->wait();
        delete lptr;
        move(lt).join();

        const sptr = new Semaphore(0);
        var st = Thread.spawnVoid(lambda[sptr]() -> void { sptr->release(1); });
        sptr->acquire(1);
        delete sptr;
        move(st).join();
    }

    // OnceCell getOrTryInit, getMut, take
    var oc = OnceCell[i32]();
    const errTry = oc.getOrTryInit[string](lambda() -> Result[i32, string] { return Result[i32, string].err("fail"); });
    assertTrue(errTry.isErr(), "oc-err");
    const okTry = oc.getOrTryInit[string](lambda() -> Result[i32, string] { return Result[i32, string].ok(12); });
    assertTrue(okTry.isOk() && *okTry.value() == 12, "oc-ok");
    *oc.getMut() = 19;
    assertEq(oc.take().value(), cast[i32](19));
    assertFalse(oc.isInitialized(), "oc-empty");

    // Sync boundedChannel / unboundedChannel / Result APIs / Receiver.__iter__
    const (btx, brx) = boundedChannel[i32](1);
    assertTrue(btx.trySendResult(10).isOk(), "btx-1");
    const fullErr = btx.trySendResult(20);
    assertTrue(fullErr.isErr() && fullErr.error().isFull() && fullErr.error().value == 20, "btx-full");
    assertEq(brx.tryRecvResult().value(), cast[i32](10));
    btx.close();
    const (utx, urx) = unboundedChannel[i32]();
    assertTrue(utx.send(4), "utx-4");
    assertTrue(utx.send(5), "utx-5");
    utx.close();
    var sum: i32 = 0;
    for (v in urx) { sum += v; }
    assertEq(sum, cast[i32](9));

    // std.debug Backtrace non-zero capture + debugAssert + debugAssertLazy
    const bt = Backtrace.capture(8);
    assertTrue(bt.len() > 0, "bt-len");
    debugAssert(isDebugBuild() || !isDebugBuild());
    debugAssertLazy(lambda() -> bool { return true; }, lambda() -> string { return "never"; });

    return run[i32](asyncSuite());
}
)INK");

        // 4. Verify fromJson rejects structs with non-public fields at compile time (encapsulation safety).
        {
            TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            const fs::path Src = Temp.path() / "private_json.ink";
            writeFile(Src, R"INK(
from std.encoding.json import JsonValue, fromJson;

private struct SecretBox {
    private var secret: i32;
    public var label: string;

    public func __construct__(&self, secret: i32, label: string) -> void {
        self.secret = secret;
        self.label = move(label);
    }
}

public func main() -> i32 {
    const j = JsonValue.object();
    _ = fromJson[SecretBox](j);
    return 0;
}
)INK");
            const fs::path Exe = Temp.path() / "private_json.exe";
            std::vector<std::string> Args = {pathString(Src), "--sysroot", pathString(SysrootDir), "--crate-type=bin", "--emit=link", defaultLinkerFlag(), "-o", pathString(Exe)};
            const auto Externs = stdDepFlags({"std.encoding"});
            Args.insert(Args.end(), Externs.begin(), Externs.end());
            const auto Res = runProcess(inkcExe(), Args, 60000U);
            ASSERT_TRUE(Res.Launched && Res.Exited);
            EXPECT_NE(Res.ExitCode, core::ToolExitCode::Success) << "fromJson unexpectedly accepted a struct with private fields";
            EXPECT_NE(Res.Stderr.find("private/internal"), std::string::npos) << Res.Stderr;
        }

        // 5. Verify caller-side std.debug.isDebugBuild() and debugAssert/debugAssertLazy fold to false in Release mode even against a Debug-built sysroot.
        {
            TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            const fs::path Src = Temp.path() / "release_debug_assert.ink";
            writeFile(Src, R"INK(
from std.debug import debugAssert, debugAssertLazy, isDebugBuild, panic;

public func main() -> i32 {
    if (isDebugBuild()) {
        return 1;
    }
    debugAssert(false, "must be stripped in caller Release mode");
    debugAssertLazy(lambda() -> bool { panic("predicate must not run in Release mode"); }, lambda() -> string { return "nope"; });
    return 0;
}
)INK");
            const fs::path Exe = Temp.path() / "release_debug_assert.exe";
            std::vector<std::string> Args = {pathString(Src), "--sysroot", pathString(SysrootDir), "--build-mode=release", "--crate-type=bin", "--emit=link", defaultLinkerFlag(), "-o", pathString(Exe)};
            const auto Externs = stdDepFlags({"std.debug"});
            Args.insert(Args.end(), Externs.begin(), Externs.end());
            const auto BuildRes = runProcess(inkcExe(), Args, 60000U);
            ASSERT_TRUE(BuildRes.Launched && BuildRes.Exited);
            ASSERT_EQ(BuildRes.ExitCode, core::ToolExitCode::Success) << BuildRes.Stderr;
            const auto RunRes = runProcess(Exe, {}, 15000U);
            ASSERT_TRUE(RunRes.Launched && RunRes.Exited);
            EXPECT_EQ(RunRes.ExitCode, 0) << RunRes.Stderr;
        }
    }
} // namespace ink::toolchain::test
