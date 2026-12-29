#include "ink/toolchain/driver/native_toolchain.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"

#include <llvm/Support/Program.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <system_error>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ink::toolchain::driver
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string trimAscii(std::string_view Text)
        {
            while (!Text.empty() && std::isspace(static_cast<unsigned char>(Text.front())) != 0)
            {
                Text.remove_prefix(1U);
            }
            while (!Text.empty() && std::isspace(static_cast<unsigned char>(Text.back())) != 0)
            {
                Text.remove_suffix(1U);
            }
            return std::string(Text);
        }

        std::optional<std::string> readEnvUtf8(const char* Name)
        {
#if defined(_WIN32)
            std::wstring WideName;
            for (const char* P = Name; *P != '\0'; ++P)
            {
                WideName.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*P)));
            }
            wchar_t* Val = nullptr;
            std::size_t Len = 0U;
            if (_wdupenv_s(&Val, &Len, WideName.c_str()) != 0 || Val == nullptr)
            {
                return std::nullopt;
            }
            auto Utf8 = core::wideToUtf8(Val);
            std::free(Val);
            if (!Utf8 || Utf8->empty())
            {
                return std::nullopt;
            }
            return std::move(*Utf8);
#else
            if (const char* Val = std::getenv(Name); Val != nullptr && *Val != '\0')
            {
                return std::string(Val);
            }
            return std::nullopt;
#endif
        }

        bool fileExists(const fs::path& Path)
        {
            std::error_code Ec;
            return !Path.empty() && fs::exists(Path, Ec) && !Ec && fs::is_regular_file(Path, Ec) && !Ec;
        }

        bool dirExists(const fs::path& Path)
        {
            std::error_code Ec;
            return !Path.empty() && fs::exists(Path, Ec) && !Ec && fs::is_directory(Path, Ec) && !Ec;
        }

        std::string unquoteTomlString(std::string_view Raw)
        {
            std::string S = trimAscii(Raw);
            if (S.size() >= 2U && ((S.front() == '"' && S.back() == '"') || (S.front() == '\'' && S.back() == '\'')))
            {
                std::string Out;
                const bool Double = (S.front() == '"');
                for (std::size_t I = 1U; I + 1U < S.size(); ++I)
                {
                    if (Double && S[I] == '\\' && I + 2U < S.size())
                    {
                        ++I;
                        switch (S[I])
                        {
                        case 'n':
                            Out.push_back('\n');
                            break;
                        case 't':
                            Out.push_back('\t');
                            break;
                        case 'r':
                            Out.push_back('\r');
                            break;
                        case '\\':
                            Out.push_back('\\');
                            break;
                        case '"':
                            Out.push_back('"');
                            break;
                        default:
                            Out.push_back(S[I]);
                            break;
                        }
                    }
                    else
                    {
                        Out.push_back(S[I]);
                    }
                }
                return Out;
            }
            return S;
        }

        std::vector<std::string> parseStringList(std::string_view Raw)
        {
            std::vector<std::string> Out;
            std::string Trimmed = trimAscii(Raw);
            if (Trimmed.size() >= 2U && Trimmed.front() == '[' && Trimmed.back() == ']')
            {
                Trimmed = Trimmed.substr(1U, Trimmed.size() - 2U);
            }
            std::string Current;
            bool InQuotes = false;
            char QuoteChar = 0;
            bool Escaped = false;
            for (const char Ch : Trimmed)
            {
                if (Escaped)
                {
                    Current.push_back(Ch);
                    Escaped = false;
                    continue;
                }
                if (InQuotes)
                {
                    if (QuoteChar == '"' && Ch == '\\')
                    {
                        Current.push_back(Ch);
                        Escaped = true;
                    }
                    else if (Ch == QuoteChar)
                    {
                        Current.push_back(Ch);
                        InQuotes = false;
                    }
                    else
                    {
                        Current.push_back(Ch);
                    }
                }
                else
                {
                    if (Ch == '"' || Ch == '\'')
                    {
                        InQuotes = true;
                        QuoteChar = Ch;
                        Current.push_back(Ch);
                    }
                    else if (Ch == ',')
                    {
                        std::string Item = unquoteTomlString(Current);
                        if (!Item.empty())
                        {
                            Out.push_back(std::move(Item));
                        }
                        Current.clear();
                    }
                    else
                    {
                        Current.push_back(Ch);
                    }
                }
            }
            std::string Tail = unquoteTomlString(Current);
            if (!Tail.empty())
            {
                Out.push_back(std::move(Tail));
            }
            return Out;
        }

        std::string defaultLinkerFlavorForTarget(const target::TargetContext& Target)
        {
            if (Target.os() == target::TargetOS::Windows)
            {
                return "coff";
            }
            if (Target.os() == target::TargetOS::MacOS)
            {
                return "darwin";
            }
            return "elf";
        }

        std::optional<std::string> findProgramOnPath(std::string_view Name, const std::vector<fs::path>& ExtraDirs = {})
        {
            if (Name.find_first_of("/\\") != std::string_view::npos)
            {
                const fs::path Direct = pathFromUtf8(Name).value_or(fs::path(Name));
                if (fileExists(Direct))
                {
                    return pathToUtf8(Direct);
                }
                return std::nullopt;
            }
            for (const fs::path& Dir : ExtraDirs)
            {
                const fs::path Cand = Dir / pathFromUtf8(Name).value_or(fs::path(Name));
                if (fileExists(Cand))
                {
                    return pathToUtf8(Cand);
                }
#if defined(_WIN32)
                if (!Name.ends_with(".exe"))
                {
                    const fs::path CandExe = Dir / pathFromUtf8(std::string(Name) + ".exe").value_or(fs::path(std::string(Name) + ".exe"));
                    if (fileExists(CandExe))
                    {
                        return pathToUtf8(CandExe);
                    }
                }
#endif
            }
            if (auto Found = llvm::sys::findProgramByName(Name); Found)
            {
                return *Found;
            }
            return std::nullopt;
        }

        std::optional<fs::path> currentExecutableDir(const std::optional<fs::path>& ExplicitExe)
        {
            if (ExplicitExe.has_value() && !ExplicitExe->empty())
            {
                return ExplicitExe->parent_path();
            }
#if defined(_WIN32)
            std::wstring Buf(MAX_PATH, L'\0');
            for (;;)
            {
                const DWORD Len = GetModuleFileNameW(nullptr, Buf.data(), static_cast<DWORD>(Buf.size()));
                if (Len == 0U)
                {
                    return std::nullopt;
                }
                if (Len < Buf.size())
                {
                    Buf.resize(Len);
                    return fs::path(Buf).parent_path();
                }
                Buf.resize(Buf.size() * 2U);
            }
#else
            std::error_code Ec;
            auto Self = fs::read_symlink("/proc/self/exe", Ec);
            if (!Ec && !Self.empty())
            {
                return Self.parent_path();
            }
            return std::nullopt;
#endif
        }

        bool targetMatchesHost(const ResolvedTargetSpec& Target)
        {
            const auto Host = target::TargetContext::native();
            if (Target.Target.os() != Host.os() || Target.Target.arch() != Host.arch())
            {
                return false;
            }
            if (!Target.Target.abiEnvironment().empty() && !Host.abiEnvironment().empty() && Target.Target.abiEnvironment() != Host.abiEnvironment())
            {
                return false;
            }
            return true;
        }

        std::expected<ResolvedNativeToolchain, core::Diagnostic> parseToolchainFile(const fs::path& ConfigPath, const ResolvedTargetSpec& Target, NativeToolchainUse Use, std::string_view LinkerChoice, const std::optional<fs::path>& ExecutablePath)
        {
            const auto FailToolchain = [&](std::string Msg)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverNativeToolchainUnavailable>({}, Target.NormalizedTriple, std::move(Msg)));
            };

            if (!fileExists(ConfigPath))
            {
                return FailToolchain("native toolchain config file not found: " + pathToUtf8(ConfigPath));
            }
            std::ifstream In(ConfigPath, std::ios::binary);
            if (!In.good())
            {
                return FailToolchain("unable to open native toolchain config: " + pathToUtf8(ConfigPath));
            }

            ResolvedNativeToolchain Out;
            Out.Target = Target;
            Out.Use = Use;
            Out.Source = "file:" + pathToUtf8(ConfigPath);
            Out.LinkerFlavor = defaultLinkerFlavorForTarget(Target.Target);
            Out.RequiresPic = (Target.Target.os() != target::TargetOS::Windows);

            std::string ConfigTarget;
            std::string ConfigAbiEnv;
            std::string Line;
            while (std::getline(In, Line))
            {
                if (const std::size_t Hash = Line.find('#'); Hash != std::string::npos)
                {
                    Line.resize(Hash);
                }
                Line = trimAscii(Line);
                if (Line.empty() || Line.front() == '[')
                {
                    continue;
                }
                const std::size_t Eq = Line.find('=');
                if (Eq == std::string::npos)
                {
                    continue;
                }
                const std::string Key = trimAscii(std::string_view(Line).substr(0U, Eq));
                const std::string Val = trimAscii(std::string_view(Line).substr(Eq + 1U));
                if (Key == "target")
                {
                    ConfigTarget = llvm::Triple::normalize(unquoteTomlString(Val));
                }
                else if (Key == "abi_env")
                {
                    ConfigAbiEnv = unquoteTomlString(Val);
                }
                else if (Key == "sdk_root")
                {
                    Out.SdkRoot = unquoteTomlString(Val);
                }
                else if (Key == "c_compiler")
                {
                    Out.CCompiler = unquoteTomlString(Val);
                }
                else if (Key == "c_args")
                {
                    Out.CArgs = parseStringList(Val);
                }
                else if (Key == "archiver")
                {
                    Out.Archiver = unquoteTomlString(Val);
                }
                else if (Key == "archive_indexer")
                {
                    const std::string Idx = unquoteTomlString(Val);
                    if (!Idx.empty())
                    {
                        Out.ArchiveIndexer = Idx;
                    }
                }
                else if (Key == "requires_pic")
                {
                    Out.RequiresPic = (Val == "true" || Val == "1");
                }
                else if (Key == "linker")
                {
                    Out.Linker = unquoteTomlString(Val);
                }
                else if (Key == "linker_flavor")
                {
                    Out.LinkerFlavor = unquoteTomlString(Val);
                }
                else if (Key == "link_args")
                {
                    Out.LinkArgs = parseStringList(Val);
                }
                else if (Key == "library_search_dirs")
                {
                    Out.LibrarySearchDirs = parseStringList(Val);
                }
                else if (Key == "crt_before")
                {
                    Out.CrtBefore = parseStringList(Val);
                }
                else if (Key == "crt_after")
                {
                    Out.CrtAfter = parseStringList(Val);
                }
                else if (Key == "dsymutil")
                {
                    const std::string Ds = unquoteTomlString(Val);
                    if (!Ds.empty())
                    {
                        Out.Dsymutil = Ds;
                    }
                }
                else if (Key == "runner")
                {
                    const std::string Rn = unquoteTomlString(Val);
                    if (!Rn.empty())
                    {
                        Out.Runner = Rn;
                    }
                }
            }

            if (!ConfigTarget.empty() && ConfigTarget != Target.NormalizedTriple)
            {
                return FailToolchain("toolchain config target '" + ConfigTarget + "' does not match requested target '" + Target.NormalizedTriple + "'");
            }
            if (!ConfigAbiEnv.empty() && !Target.Target.abiEnvironment().empty() && ConfigAbiEnv != Target.Target.abiEnvironment())
            {
                return FailToolchain("toolchain config abi_env '" + ConfigAbiEnv + "' does not match requested ABI '" + std::string(Target.Target.abiEnvironment()) + "'");
            }

            // Validate required inputs for the requested use.
            if (!Out.SdkRoot.empty() && !dirExists(pathFromUtf8(Out.SdkRoot).value_or(fs::path(Out.SdkRoot))))
            {
                return FailToolchain("configured sdk_root does not exist: " + Out.SdkRoot);
            }
            if (Use == NativeToolchainUse::BuildRuntime)
            {
                if (Out.CCompiler.empty() || !fileExists(pathFromUtf8(Out.CCompiler).value_or(fs::path(Out.CCompiler))))
                {
                    return FailToolchain("missing C compiler for BuildRuntime: " + Out.CCompiler);
                }
            }
            else if (Use == NativeToolchainUse::LinkExecutable || Use == NativeToolchainUse::LinkDynamicLibrary)
            {
                for (const std::string& Crt : Out.CrtBefore)
                {
                    const fs::path P = pathFromUtf8(Crt).value_or(fs::path(Crt));
                    if (P.is_absolute() && !fileExists(P))
                    {
                        return FailToolchain("configured crt_before file not found: " + Crt);
                    }
                }
                for (const std::string& Crt : Out.CrtAfter)
                {
                    const fs::path P = pathFromUtf8(Crt).value_or(fs::path(Crt));
                    if (P.is_absolute() && !fileExists(P))
                    {
                        return FailToolchain("configured crt_after file not found: " + Crt);
                    }
                }
                if (LinkerChoice == "lld")
                {
                    auto Worker = NativeToolchainResolver::locateLldWorker(ExecutablePath);
                    if (!Worker)
                    {
                        return std::unexpected(std::move(Worker.error()));
                    }
                    Out.Linker = pathToUtf8(*Worker);
                }
                else if (LinkerChoice != "system" && !LinkerChoice.empty())
                {
                    const fs::path Custom = pathFromUtf8(LinkerChoice).value_or(fs::path(LinkerChoice));
                    if (fileExists(Custom))
                    {
                        Out.Linker = pathToUtf8(Custom);
                    }
                    else if (auto Found = findProgramOnPath(LinkerChoice); Found)
                    {
                        Out.Linker = *Found;
                    }
                    else
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, std::string(LinkerChoice), "explicit linker executable not found"));
                    }
                }
                if (Out.Linker.empty())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, std::string(LinkerChoice), "no linker configured in native toolchain"));
                }
            }
            else if (Use == NativeToolchainUse::Run)
            {
                if (!targetMatchesHost(Target) && (!Out.Runner.has_value() || Out.Runner->empty()))
                {
                    return FailToolchain("no target runner configured for cross-target execution");
                }
            }
            return Out;
        }
    } // namespace

    std::expected<fs::path, core::Diagnostic> NativeToolchainResolver::locateLldWorker(const std::optional<fs::path>& ExecutablePath)
    {
        const std::string WorkerName =
#if defined(_WIN32)
            "ink-lld-worker.exe";
#else
            "ink-lld-worker";
#endif
        if (const auto ExeDir = currentExecutableDir(ExecutablePath); ExeDir.has_value())
        {
            const fs::path Sibling = *ExeDir / WorkerName;
            if (fileExists(Sibling))
            {
                return Sibling;
            }
            // In build trees, test executables live in src/testcase/ while tools live in src/tools/.
            const fs::path BuildToolsSibling = ExeDir->parent_path() / "tools" / WorkerName;
            if (fileExists(BuildToolsSibling))
            {
                return BuildToolsSibling;
            }
        }
        if (auto OnPath = findProgramOnPath(WorkerName); OnPath)
        {
            return pathFromUtf8(*OnPath).value_or(fs::path(*OnPath));
        }
        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, WorkerName, "bundled ink-lld-worker not installed (build with -DINK_ENABLE_LLD=ON or specify --linker=system)"));
    }

    std::expected<ResolvedNativeToolchain, core::Diagnostic> NativeToolchainResolver::resolve(const ResolvedTargetSpec& Target, const std::optional<std::string>& NativeToolchainPath, NativeToolchainUse Use, std::string_view LinkerChoice, const std::optional<fs::path>& ExecutablePath)
    {
        // 1. Explicit --native-toolchain <PATH>.
        if (NativeToolchainPath.has_value() && !NativeToolchainPath->empty())
        {
            const fs::path P = pathFromUtf8(*NativeToolchainPath).value_or(fs::path(*NativeToolchainPath));
            return parseToolchainFile(P, Target, Use, LinkerChoice, ExecutablePath);
        }

        // 2. Registered config under $INK_HOME/native-toolchains/<triple>.toml.
        if (const auto InkHome = readEnvUtf8("INK_HOME"); InkHome.has_value())
        {
            const fs::path RegFile = pathFromUtf8(*InkHome).value_or(fs::path(*InkHome)) / "native-toolchains" / (Target.NormalizedTriple + ".toml");
            if (fileExists(RegFile))
            {
                return parseToolchainFile(RegFile, Target, Use, LinkerChoice, ExecutablePath);
            }
        }

        // 3. Host auto-detection ONLY when target platform & ABI match the host.
        if (!targetMatchesHost(Target))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverNativeToolchainUnavailable>({}, Target.NormalizedTriple, "cross-compilation requires --native-toolchain or a registered toolchain config (host fallback disabled)"));
        }

        ResolvedNativeToolchain Out;
        Out.Target = Target;
        Out.Use = Use;
        Out.Source = "host-probe";
        Out.LinkerFlavor = defaultLinkerFlavorForTarget(Target.Target);

#if defined(_WIN32)
        Out.RequiresPic = false;
        std::vector<fs::path> ExtraBins;
        ExtraBins.push_back(fs::path(R"(C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin)"));
        ExtraBins.push_back(fs::path(R"(C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Tools\Llvm\x64\bin)"));
        ExtraBins.push_back(fs::path(R"(C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Tools\Llvm\x64\bin)"));
        ExtraBins.push_back(fs::path(R"(C:\Program Files\LLVM\bin)"));

        if (const auto LibEnv = readEnvUtf8("LIB"); LibEnv.has_value())
        {
            std::size_t Start = 0U;
            while (Start <= LibEnv->size())
            {
                const std::size_t Semi = LibEnv->find(';', Start);
                const std::string_view Part = Semi == std::string::npos ? std::string_view(*LibEnv).substr(Start) : std::string_view(*LibEnv).substr(Start, Semi - Start);
                const std::string Clean = trimAscii(Part);
                if (!Clean.empty() && dirExists(pathFromUtf8(Clean).value_or(fs::path(Clean))))
                {
                    Out.LibrarySearchDirs.push_back(Clean);
                }
                if (Semi == std::string::npos)
                {
                    break;
                }
                Start = Semi + 1U;
            }
        }
        // Fallback probe of VS 2022 MSVC + Windows 10 SDK libs when LIB is not set in environment.
        if (Out.LibrarySearchDirs.empty())
        {
            const fs::path MsvcBase(R"(C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\MSVC)");
            std::error_code Ec;
            if (dirExists(MsvcBase))
            {
                std::vector<fs::path> Vers;
                for (const auto& E : fs::directory_iterator(MsvcBase, Ec))
                {
                    if (E.is_directory(Ec))
                    {
                        Vers.push_back(E.path());
                    }
                }
                std::ranges::sort(Vers);
                if (!Vers.empty())
                {
                    const fs::path LibX64 = Vers.back() / "lib" / "x64";
                    if (dirExists(LibX64))
                    {
                        Out.LibrarySearchDirs.push_back(pathToUtf8(LibX64));
                    }
                    const fs::path BinX64 = Vers.back() / "bin" / "Hostx64" / "x64";
                    if (dirExists(BinX64))
                    {
                        ExtraBins.insert(ExtraBins.begin(), BinX64);
                    }
                }
            }
            const fs::path SdkBase(R"(C:\Program Files (x86)\Windows Kits\10\Lib)");
            if (dirExists(SdkBase))
            {
                std::vector<fs::path> Vers;
                for (const auto& E : fs::directory_iterator(SdkBase, Ec))
                {
                    if (E.is_directory(Ec))
                    {
                        Vers.push_back(E.path());
                    }
                }
                std::ranges::sort(Vers);
                if (!Vers.empty())
                {
                    Out.SdkRoot = pathToUtf8(Vers.back());
                    for (const char* Sub : {"ucrt", "um"})
                    {
                        const fs::path Dir = Vers.back() / Sub / "x64";
                        if (dirExists(Dir))
                        {
                            Out.LibrarySearchDirs.push_back(pathToUtf8(Dir));
                        }
                    }
                }
            }
        }

        if (auto Cc = findProgramOnPath("cl.exe", ExtraBins))
        {
            Out.CCompiler = *Cc;
        }
        else if (auto Clang = findProgramOnPath("clang.exe", ExtraBins))
        {
            Out.CCompiler = *Clang;
        }
        if (auto LibTool = findProgramOnPath("lib.exe", ExtraBins))
        {
            Out.Archiver = *LibTool;
        }
        else if (auto LlvmLib = findProgramOnPath("llvm-lib.exe", ExtraBins))
        {
            Out.Archiver = *LlvmLib;
        }

        if (Use == NativeToolchainUse::LinkExecutable || Use == NativeToolchainUse::LinkDynamicLibrary)
        {
            if (Out.LibrarySearchDirs.empty())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverNativeToolchainUnavailable>({}, Target.NormalizedTriple, "Windows SDK / MSVC library directories not found (run inside VS Developer environment or pass --native-toolchain)"));
            }
            if (LinkerChoice == "lld")
            {
                auto Worker = locateLldWorker(ExecutablePath);
                if (!Worker)
                {
                    return std::unexpected(std::move(Worker.error()));
                }
                Out.Linker = pathToUtf8(*Worker);
            }
            else if (LinkerChoice == "system" || LinkerChoice.empty())
            {
                if (auto LinkExe = findProgramOnPath("link.exe", ExtraBins))
                {
                    Out.Linker = *LinkExe;
                }
                else if (auto LldLink = findProgramOnPath("lld-link.exe", ExtraBins))
                {
                    Out.Linker = *LldLink;
                }
                else
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, "link.exe", "MSVC link.exe not found on PATH"));
                }
            }
            else
            {
                const fs::path Custom = pathFromUtf8(LinkerChoice).value_or(fs::path(LinkerChoice));
                if (fileExists(Custom))
                {
                    Out.Linker = pathToUtf8(Custom);
                }
                else if (auto Found = findProgramOnPath(LinkerChoice, ExtraBins))
                {
                    Out.Linker = *Found;
                }
                else
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, std::string(LinkerChoice), "linker executable not found"));
                }
            }
            Out.CrtAfter = {"msvcrt.lib", "vcruntime.lib", "ucrt.lib", "legacy_stdio_definitions.lib", "kernel32.lib"};
        }
#else
        Out.RequiresPic = true;
        if (auto Cc = findProgramOnPath("cc"))
        {
            Out.CCompiler = *Cc;
        }
        else if (auto Clang = findProgramOnPath("clang"))
        {
            Out.CCompiler = *Clang;
        }
        if (auto Ar = findProgramOnPath("ar"))
        {
            Out.Archiver = *Ar;
        }
        if (auto Ds = findProgramOnPath("dsymutil"))
        {
            Out.Dsymutil = *Ds;
        }
        if (Use == NativeToolchainUse::LinkExecutable || Use == NativeToolchainUse::LinkDynamicLibrary)
        {
            if (LinkerChoice == "lld")
            {
                auto Worker = locateLldWorker(ExecutablePath);
                if (!Worker)
                {
                    return std::unexpected(std::move(Worker.error()));
                }
                Out.Linker = pathToUtf8(*Worker);
            }
            else if (LinkerChoice == "system" || LinkerChoice.empty())
            {
                if (auto Cc = findProgramOnPath("cc"))
                {
                    Out.Linker = *Cc;
                    Out.LinkerFlavor = "cc";
                }
                else if (auto Ld = findProgramOnPath("ld"))
                {
                    Out.Linker = *Ld;
                }
                else
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, "cc", "system linker not found on PATH"));
                }
            }
            else
            {
                const fs::path Custom = pathFromUtf8(LinkerChoice).value_or(fs::path(LinkerChoice));
                if (fileExists(Custom))
                {
                    Out.Linker = pathToUtf8(Custom);
                }
                else if (auto Found = findProgramOnPath(LinkerChoice))
                {
                    Out.Linker = *Found;
                }
                else
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, std::string(LinkerChoice), "linker executable not found"));
                }
            }
            if (Target.Target.os() == target::TargetOS::Linux)
            {
                Out.CrtAfter = {"-lpthread", "-lm"};
            }
        }
#endif
        return Out;
    }
} // namespace ink::toolchain::driver
