#include "ink/toolchain/driver/native_toolchain.h"
#include "ink/toolchain/formats/toml_codec.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/ascii.h"
#include "ink/core/support/env.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/subprocess.h"

#include <llvm/Support/Program.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <system_error>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ink::toolchain::driver
{
    namespace
    {
        namespace fs = std::filesystem;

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
            const auto Native = core::pathFromUtf8(Name);
            INK_RETURN_IF(!Native, std::nullopt);
            if (Name.find_first_of("/\\") != std::string_view::npos)
            {
                const fs::path Direct = *Native;
                if (fileExists(Direct))
                {
                    return pathToUtf8(Direct);
                }
                return std::nullopt;
            }
            for (const fs::path& Dir : ExtraDirs)
            {
                const fs::path Cand = Dir / *Native;
                if (fileExists(Cand))
                {
                    return pathToUtf8(Cand);
                }
#if defined(_WIN32)
                if (!Name.ends_with(".exe"))
                {
                    auto CandExe = Cand;
                    CandExe += ".exe";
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
            if (auto Exe = core::resolveExecutablePath(); Exe.has_value() && !Exe->empty())
            {
                return Exe->parent_path();
            }
            return std::nullopt;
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

        std::expected<void, core::Diagnostic> resolveRequestedLinker(ResolvedNativeToolchain& Out, std::string_view LinkerChoice, const std::optional<fs::path>& ExecutablePath, const std::vector<fs::path>& ExtraBins, bool AllowConfigDefault)
        {
            if (LinkerChoice == "lld")
            {
                auto Worker = NativeToolchainResolver::locateLldWorker(ExecutablePath);
                if (!Worker)
                {
                    return std::unexpected(std::move(Worker.error()));
                }
                Out.Linker = pathToUtf8(*Worker);
                return {};
            }
            if (LinkerChoice == "system" || LinkerChoice.empty())
            {
                if (AllowConfigDefault)
                {
                    if (Out.Linker.empty())
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, std::string(LinkerChoice), "no linker configured in native toolchain"));
                    }
                    return {};
                }
#if defined(_WIN32)
                if (auto LinkExe = findProgramOnPath("link.exe", ExtraBins))
                {
                    Out.Linker = *LinkExe;
                    return {};
                }
                if (auto LldLink = findProgramOnPath("lld-link.exe", ExtraBins))
                {
                    Out.Linker = *LldLink;
                    return {};
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, "link.exe", "MSVC link.exe not found on PATH"));
#else
                if (auto Cc = findProgramOnPath("cc", ExtraBins))
                {
                    Out.Linker = *Cc;
                    Out.LinkerFlavor = "cc";
                    return {};
                }
                if (auto Ld = findProgramOnPath("ld", ExtraBins))
                {
                    Out.Linker = *Ld;
                    return {};
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, "cc", "system linker not found on PATH"));
#endif
            }
            const fs::path Custom = core::validatedPath(LinkerChoice);
            if (fileExists(Custom))
            {
                Out.Linker = pathToUtf8(Custom);
                return {};
            }
            if (auto Found = findProgramOnPath(LinkerChoice, ExtraBins))
            {
                Out.Linker = *Found;
                return {};
            }
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, std::string(LinkerChoice), "explicit linker executable not found"));
        }

#if defined(_WIN32)
        std::vector<std::uint64_t> parseDottedVersionComponents(std::string_view Name)
        {
            std::vector<std::uint64_t> Parts;
            std::size_t Pos = 0U;
            while (Pos < Name.size())
            {
                const std::size_t Dot = Name.find('.', Pos);
                const std::string_view Seg = Dot == std::string_view::npos ? Name.substr(Pos) : Name.substr(Pos, Dot - Pos);
                std::uint64_t Val = 0U;
                const auto [Ptr, Ec] = std::from_chars(Seg.data(), Seg.data() + Seg.size(), Val);
                if (Ec != std::errc{} || Ptr != Seg.data() + Seg.size())
                {
                    Parts.clear();
                    return Parts;
                }
                Parts.push_back(Val);
                if (Dot == std::string_view::npos)
                {
                    break;
                }
                Pos = Dot + 1U;
            }
            return Parts;
        }

        bool dottedVersionPathLess(const fs::path& Left, const fs::path& Right)
        {
            const std::string LName = pathToUtf8(Left.filename());
            const std::string RName = pathToUtf8(Right.filename());
            const auto LParts = parseDottedVersionComponents(LName);
            const auto RParts = parseDottedVersionComponents(RName);
            if (!LParts.empty() && !RParts.empty())
            {
                const std::size_t N = std::max(LParts.size(), RParts.size());
                for (std::size_t I = 0U; I < N; ++I)
                {
                    const std::uint64_t A = I < LParts.size() ? LParts[I] : 0U;
                    const std::uint64_t B = I < RParts.size() ? RParts[I] : 0U;
                    if (A != B)
                    {
                        return A < B;
                    }
                }
            }
            return LName < RName;
        }

        std::string_view windowsArchDirName(target::TargetArch Arch) noexcept
        {
            switch (Arch)
            {
            case target::TargetArch::X86:
                return "x86";
            case target::TargetArch::AArch64:
                return "arm64";
            default:
                return "x64";
            }
        }

        std::vector<fs::path> probeVisualStudioInstallRoots()
        {
            std::vector<fs::path> Roots;
            const auto AddUnique = [&](fs::path Root)
            {
                if (dirExists(Root) && !std::ranges::contains(Roots, Root))
                {
                    Roots.push_back(std::move(Root));
                }
            };
            const std::string Pf86 = core::readEnvUtf8("ProgramFiles(x86)").value_or(R"(C:\Program Files (x86))");
            if (const auto Pf86Path = core::pathFromUtf8(Pf86))
            {
                const fs::path VsWhere = *Pf86Path / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
                if (fileExists(VsWhere))
                {
                    core::SubprocessOptions Opts;
                    Opts.Executable = VsWhere;
                    Opts.Args = {"-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64", "-property", "installationPath"};
                    Opts.CaptureStdout = true;
                    Opts.NoWindow = true;
                    Opts.TimeoutMillis = 3000U;
                    const auto Res = core::runSubprocess(Opts);
                    if (!Res.SpawnFailed && !Res.TimedOut && Res.ExitCode == 0)
                    {
                        const std::string Trimmed(core::trimAscii(Res.Stdout));
                        if (const auto FoundRoot = core::pathFromUtf8(Trimmed); FoundRoot && !FoundRoot->empty())
                        {
                            AddUnique(*FoundRoot);
                        }
                    }
                }
            }
            const std::string Pf = core::readEnvUtf8("ProgramFiles").value_or(R"(C:\Program Files)");
            if (const auto PfPath = core::pathFromUtf8(Pf))
            {
                const fs::path VsBase = *PfPath / "Microsoft Visual Studio";
                std::error_code VsEc;
                if (dirExists(VsBase))
                {
                    std::vector<fs::path> YearDirs;
                    for (const auto& YearEntry : fs::directory_iterator(VsBase, VsEc))
                    {
                        if (!VsEc && YearEntry.is_directory(VsEc))
                        {
                            YearDirs.push_back(YearEntry.path());
                        }
                    }
                    std::ranges::sort(YearDirs, std::greater<>{});
                    for (const fs::path& YearDir : YearDirs)
                    {
                        for (const char* Edition : {"Community", "Professional", "Enterprise", "BuildTools"})
                        {
                            AddUnique(YearDir / Edition);
                        }
                    }
                }
            }
            return Roots;
        }

        constexpr std::string_view windowsHostBinDirName() noexcept
        {
#if defined(_M_ARM64) || defined(__aarch64__)
            return "Hostarm64";
#elif defined(_M_IX86) || defined(__i386__)
            return "Hostx86";
#else
            return "Hostx64";
#endif
        }
#endif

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
            const auto ConfigText = core::readFileText(ConfigPath);
            if (!ConfigText)
            {
                return FailToolchain("unable to read native toolchain config: " + pathToUtf8(ConfigPath));
            }

            ResolvedNativeToolchain Out;
            Out.Target = Target;
            Out.Use = Use;
            Out.Source = "file:" + pathToUtf8(ConfigPath);
            Out.LinkerFlavor = defaultLinkerFlavorForTarget(Target.Target);
            Out.RequiresPic = (Target.Target.os() != target::TargetOS::Windows);

            std::string ConfigTarget;
            std::string ConfigAbiEnv;
            const auto Parsed = formats::parseToml(*ConfigText);
            if (!Parsed)
            {
                return FailToolchain("invalid toolchain TOML at line " + std::to_string(Parsed.error().Line) + ": " + Parsed.error().Message);
            }
            const auto& Fields = Parsed->size() == 1U && Parsed->begin()->second.isTable() ? *Parsed->begin()->second.asTable() : *Parsed;
            for (const auto& [Key, Value] : Fields)
            {
                if (Key == "requires_pic")
                {
                    if (!Value.isBool())
                    {
                        return FailToolchain(Key + " must be a boolean");
                    }
                    Out.RequiresPic = *Value.asBool();
                    continue;
                }
                std::vector<std::string>* List = nullptr;
                if (Key == "c_args")
                {
                    List = &Out.CArgs;
                }
                else if (Key == "link_args")
                {
                    List = &Out.LinkArgs;
                }
                else if (Key == "library_search_dirs")
                {
                    List = &Out.LibrarySearchDirs;
                }
                else if (Key == "crt_before")
                {
                    List = &Out.CrtBefore;
                }
                else if (Key == "crt_after")
                {
                    List = &Out.CrtAfter;
                }
                if (List)
                {
                    if (!Value.isArray())
                    {
                        return FailToolchain(Key + " must be an array of strings");
                    }
                    for (const auto& Item : *Value.asArray())
                    {
                        if (!Item.isString() || !core::pathFromUtf8(*Item.asString()))
                        {
                            return FailToolchain("invalid string in " + Key);
                        }
                        List->push_back(*Item.asString());
                    }
                    continue;
                }
                if (!Value.isString() || !core::pathFromUtf8(*Value.asString()))
                {
                    return FailToolchain("invalid string in " + Key);
                }
                const auto& Text = *Value.asString();
                if (Key == "target")
                {
                    ConfigTarget = llvm::Triple::normalize(Text);
                }
                else if (Key == "abi_env")
                {
                    ConfigAbiEnv = Text;
                }
                else if (Key == "sdk_root")
                {
                    Out.SdkRoot = Text;
                }
                else if (Key == "c_compiler")
                {
                    Out.CCompiler = Text;
                }
                else if (Key == "archiver")
                {
                    Out.Archiver = Text;
                }
                else if (Key == "archive_indexer")
                {
                    if (!Text.empty())
                    {
                        Out.ArchiveIndexer = Text;
                    }
                }
                else if (Key == "linker")
                {
                    Out.Linker = Text;
                }
                else if (Key == "linker_flavor")
                {
                    Out.LinkerFlavor = Text;
                }
                else if (Key == "dsymutil")
                {
                    if (!Text.empty())
                    {
                        Out.Dsymutil = Text;
                    }
                }
                else if (Key == "runner")
                {
                    if (!Text.empty())
                    {
                        Out.Runner = Text;
                    }
                }
                else
                {
                    return FailToolchain("unknown native toolchain config key '" + Key + "'");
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
            if (!Out.SdkRoot.empty() && !dirExists(core::validatedPath(Out.SdkRoot)))
            {
                return FailToolchain("configured sdk_root does not exist: " + Out.SdkRoot);
            }
            if (Use == NativeToolchainUse::BuildRuntime)
            {
                if (Out.CCompiler.empty() || !fileExists(core::validatedPath(Out.CCompiler)))
                {
                    return FailToolchain("missing C compiler for BuildRuntime: " + Out.CCompiler);
                }
            }
            else if (Use == NativeToolchainUse::LinkExecutable || Use == NativeToolchainUse::LinkDynamicLibrary)
            {
                for (const std::string& Crt : Out.CrtBefore)
                {
                    const fs::path P = core::validatedPath(Crt);
                    if (P.is_absolute() && !fileExists(P))
                    {
                        return FailToolchain("configured crt_before file not found: " + Crt);
                    }
                }
                for (const std::string& Crt : Out.CrtAfter)
                {
                    const fs::path P = core::validatedPath(Crt);
                    if (P.is_absolute() && !fileExists(P))
                    {
                        return FailToolchain("configured crt_after file not found: " + Crt);
                    }
                }
                INK_TRY(resolveRequestedLinker(Out, LinkerChoice, ExecutablePath, {}, true));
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
            if (const auto Path = core::pathFromUtf8(*OnPath))
            {
                return *Path;
            }
        }
        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, WorkerName, "bundled ink-lld-worker not installed (build with -DINK_ENABLE_LLD=ON or specify --linker=system)"));
    }

    std::expected<ResolvedNativeToolchain, core::Diagnostic> NativeToolchainResolver::resolve(const ResolvedTargetSpec& Target, const std::optional<std::string>& NativeToolchainPath, NativeToolchainUse Use, std::string_view LinkerChoice, const std::optional<fs::path>& ExecutablePath)
    {
        INK_RETURN_UNEXPECTED_IF(!core::pathFromUtf8(LinkerChoice) || (NativeToolchainPath && !core::pathFromUtf8(*NativeToolchainPath)), core::makeDiagnostic<core::DiagnosticKind::DriverNativeToolchainUnavailable>({}, Target.NormalizedTriple, "invalid native toolchain path"));
        // 1. Explicit --native-toolchain <PATH>.
        if (NativeToolchainPath.has_value() && !NativeToolchainPath->empty())
        {
            const fs::path P = core::validatedPath(*NativeToolchainPath);
            return parseToolchainFile(P, Target, Use, LinkerChoice, ExecutablePath);
        }

        // 2. Registered config under $INK_HOME/native-toolchains/<triple>.toml (falling back to $USERPROFILE/.ink or $HOME/.ink).
        auto InkHomeRes = core::resolveDefaultInkHomeDir();
        INK_RETURN_UNEXPECTED_IF(!InkHomeRes, core::makeDiagnostic<core::DiagnosticKind::DriverNativeToolchainUnavailable>({}, Target.NormalizedTriple, InkHomeRes.error()));
        if (InkHomeRes->has_value())
        {
            const fs::path RegFile = **InkHomeRes / "native-toolchains" / (Target.NormalizedTriple + ".toml");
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
        const std::string_view ArchDir = windowsArchDirName(Target.Target.arch());
        std::vector<fs::path> VsRoots;
        bool ProbedVsRoots = false;
        std::vector<fs::path> ExtraBins;
        bool PopulatedExtraBins = false;
        const auto EnsureVsRoots = [&]() -> const std::vector<fs::path>&
        {
            if (!ProbedVsRoots)
            {
                VsRoots = probeVisualStudioInstallRoots();
                ProbedVsRoots = true;
            }
            return VsRoots;
        };
        const auto EnsureExtraBins = [&]() -> const std::vector<fs::path>&
        {
            if (!PopulatedExtraBins)
            {
                for (const fs::path& VsRoot : EnsureVsRoots())
                {
                    const fs::path LlvmBin = VsRoot / "VC" / "Tools" / "Llvm" / ArchDir / "bin";
                    if (dirExists(LlvmBin) && !std::ranges::contains(ExtraBins, LlvmBin))
                    {
                        ExtraBins.push_back(LlvmBin);
                    }
                }
                const fs::path DefaultLlvmBin(R"(C:\Program Files\LLVM\bin)");
                if (!std::ranges::contains(ExtraBins, DefaultLlvmBin))
                {
                    ExtraBins.push_back(DefaultLlvmBin);
                }
                PopulatedExtraBins = true;
            }
            return ExtraBins;
        };

        if (const auto LibEnv = core::readEnvUtf8("LIB"); LibEnv.has_value())
        {
            std::size_t Start = 0U;
            while (Start <= LibEnv->size())
            {
                const std::size_t Semi = LibEnv->find(';', Start);
                const std::string_view Part = Semi == std::string::npos ? std::string_view(*LibEnv).substr(Start) : std::string_view(*LibEnv).substr(Start, Semi - Start);
                const std::string Clean(core::trimAscii(Part));
                if (const auto Path = core::pathFromUtf8(Clean); Path && !Path->empty() && dirExists(*Path))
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
        // LIB can contain only part of a developer environment. Probe the toolset and SDK independently.
        const auto HasLibrary = [&](std::string_view Name)
        {
            return std::ranges::any_of(Out.LibrarySearchDirs, [&](const std::string& Dir)
                                       {
                                           return fileExists(core::validatedPath(Dir) / Name);
                                       });
        };
        if (!HasLibrary("msvcrt.lib"))
        {
            std::error_code Ec;
            for (const fs::path& VsRoot : EnsureVsRoots())
            {
                const fs::path MsvcBase = VsRoot / "VC" / "Tools" / "MSVC";
                if (!dirExists(MsvcBase))
                {
                    continue;
                }
                std::vector<fs::path> Vers;
                for (const auto& E : fs::directory_iterator(MsvcBase, Ec))
                {
                    if (E.is_directory(Ec) && fileExists(E.path() / "lib" / ArchDir / "msvcrt.lib"))
                    {
                        Vers.push_back(E.path());
                    }
                }
                std::ranges::sort(Vers, dottedVersionPathLess);
                if (!Vers.empty())
                {
                    const fs::path LibArch = Vers.back() / "lib" / ArchDir;
                    Out.LibrarySearchDirs.push_back(pathToUtf8(LibArch));
                    const fs::path BinArch = Vers.back() / "bin" / windowsHostBinDirName() / ArchDir;
                    if (dirExists(BinArch))
                    {
                        ExtraBins.insert(ExtraBins.begin(), BinArch);
                    }
                    break;
                }
            }
        }
        if (!HasLibrary("ucrt.lib") || !HasLibrary("kernel32.lib"))
        {
            std::error_code Ec;
            const std::string Pf86 = core::readEnvUtf8("ProgramFiles(x86)").value_or(R"(C:\Program Files (x86))");
            const fs::path SdkBase = core::pathFromUtf8(Pf86).value_or(fs::path(R"(C:\Program Files (x86))")) / "Windows Kits" / "10" / "Lib";
            if (dirExists(SdkBase))
            {
                std::vector<fs::path> Vers;
                for (const auto& E : fs::directory_iterator(SdkBase, Ec))
                {
                    if (E.is_directory(Ec) && fileExists(E.path() / "ucrt" / ArchDir / "ucrt.lib") && fileExists(E.path() / "um" / ArchDir / "kernel32.lib"))
                    {
                        Vers.push_back(E.path());
                    }
                }
                std::ranges::sort(Vers, dottedVersionPathLess);
                if (!Vers.empty())
                {
                    Out.SdkRoot = pathToUtf8(Vers.back());
                    Out.LibrarySearchDirs.push_back(pathToUtf8(Vers.back() / "ucrt" / ArchDir));
                    Out.LibrarySearchDirs.push_back(pathToUtf8(Vers.back() / "um" / ArchDir));
                }
            }
        }

        const auto FindToolLazily = [&](std::string_view Primary, std::string_view Fallback) -> std::optional<std::string>
        {
            if (auto Direct = findProgramOnPath(Primary, ExtraBins))
            {
                return Direct;
            }
            if (auto DirectFallback = findProgramOnPath(Fallback, ExtraBins))
            {
                return DirectFallback;
            }
            const auto& Probed = EnsureExtraBins();
            if (auto ProbedPrimary = findProgramOnPath(Primary, Probed))
            {
                return ProbedPrimary;
            }
            return findProgramOnPath(Fallback, Probed);
        };
        if (auto Cc = FindToolLazily("cl.exe", "clang.exe"))
        {
            Out.CCompiler = *Cc;
        }
        if (auto LibTool = FindToolLazily("lib.exe", "llvm-lib.exe"))
        {
            Out.Archiver = *LibTool;
        }

        if (Use == NativeToolchainUse::LinkExecutable || Use == NativeToolchainUse::LinkDynamicLibrary)
        {
            if (Out.LibrarySearchDirs.empty())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverNativeToolchainUnavailable>({}, Target.NormalizedTriple, "Windows SDK / MSVC library directories not found (run inside VS Developer environment or pass --native-toolchain)"));
            }
            if (auto FirstTry = resolveRequestedLinker(Out, LinkerChoice, ExecutablePath, ExtraBins, false); !FirstTry)
            {
                INK_TRY(resolveRequestedLinker(Out, LinkerChoice, ExecutablePath, EnsureExtraBins(), false));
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
            INK_TRY(resolveRequestedLinker(Out, LinkerChoice, ExecutablePath, {}, false));
            if (Target.Target.os() == target::TargetOS::Linux)
            {
                Out.CrtAfter = {"-lpthread", "-lm", "-ldl"};
            }
        }
#endif
        return Out;
    }
} // namespace ink::toolchain::driver
