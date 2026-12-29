#include "ink/toolchain/manager/sysroot_installer.h"
#include "ink/toolchain/driver/driver_options.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/macro_utils.h"

#include <cstdlib>
#include <system_error>

namespace ink::toolchain::driver
{
    std::optional<std::string> readSysrootEnvironment()
    {
#if defined(_WIN32)
        wchar_t* Value = nullptr;
        std::size_t Len = 0U;
        INK_RETURN_IF(_wdupenv_s(&Value, &Len, L"INK_SYSROOT") != 0 || Value == nullptr, std::nullopt);
        auto Out = core::wideToUtf8(Value);
        std::free(Value);
        INK_RETURN_IF(!Out || Out->empty(), std::nullopt);
        return std::move(*Out);
#else
        if (const char* Value = std::getenv("INK_SYSROOT"); Value != nullptr && *Value != '\0')
        {
            return std::string(Value);
        }
        return std::nullopt;
#endif
    }

    std::expected<ResolvedSysroot, core::Diagnostic> SysrootLocator::locate(const SysrootLocateOptions& Options)
    {
        const auto NotFound = [](std::string PathText, std::string Reason)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, std::move(PathText), std::move(Reason)));
        };

        std::filesystem::path Candidate;
        if (Options.ExplicitSysroot.has_value())
        {
            Candidate = *Options.ExplicitSysroot;
        }
        else if (Options.EnvInkSysroot.has_value() && !Options.EnvInkSysroot->empty())
        {
            Candidate = pathFromUtf8(*Options.EnvInkSysroot).value_or(std::filesystem::path{});
        }
        else if (Options.ExecutablePath.has_value() && !Options.ExecutablePath->empty())
        {
            const std::filesystem::path ExeDir = Options.ExecutablePath->parent_path();
            if (ExeDir.filename() == "bin")
            {
                Candidate = ExeDir.parent_path();
            }
            else
            {
                Candidate = ExeDir;
            }
            Candidate /= "lib/ink/sysroot";
        }
        else
        {
            return NotFound("<sysroot>", "neither --sysroot, INK_SYSROOT, nor executable path was provided");
        }

        const auto Triple = pathFromUtf8(Options.NormalizedTriple.empty() ? TargetSpecResolver::hostDefaultTriple() : Options.NormalizedTriple);
        INK_RETURN_IF(Candidate.empty() || !Triple || Triple->empty() || Triple->has_parent_path() || *Triple == "." || *Triple == ".." || Options.NormalizedTriple.find_first_of("/\\:") != std::string::npos, NotFound("<sysroot>", "invalid sysroot path or target triple"));
        std::error_code Ec;
        Candidate = std::filesystem::weakly_canonical(Candidate, Ec);
        INK_RETURN_IF(Ec, NotFound("<sysroot>", "unable to normalize sysroot path"));
        const bool RootExists = std::filesystem::exists(Candidate, Ec) && !Ec && std::filesystem::is_directory(Candidate, Ec) && !Ec;
        if ((Options.ExplicitSysroot.has_value() || (Options.EnvInkSysroot.has_value() && !Options.EnvInkSysroot->empty())) && !RootExists)
        {
            const char* Message = Options.ExplicitSysroot.has_value() ? "explicit --sysroot directory does not exist" : "INK_SYSROOT directory does not exist";
            return NotFound(pathToUtf8(Candidate), Message);
        }

        std::filesystem::path TargetLibDir = Candidate / *Triple;
        Ec.clear();
        const bool TargetLibExists = std::filesystem::exists(TargetLibDir, Ec) && !Ec && std::filesystem::is_directory(TargetLibDir, Ec) && !Ec;
        INK_RETURN_IF(Options.RequireTargetLibDir && !TargetLibExists, NotFound(pathToUtf8(TargetLibDir), "target sysroot library directory not found"));

        ResolvedSysroot Result;
        const bool Managed = TargetLibExists && std::filesystem::exists(TargetLibDir / ".generations", Ec);
        INK_RETURN_IF(Ec, NotFound(pathToUtf8(TargetLibDir), "cannot inspect sysroot generations"));
        if (Managed)
        {
            auto Lease = manager::SysrootGenerationLease::acquireForDirectory(TargetLibDir);
            INK_RETURN_IF(!Lease, NotFound(pathToUtf8(TargetLibDir), "cannot pin active sysroot generation"));
            const auto Directory = pathFromUtf8(Lease->generationDir());
            INK_RETURN_IF(!Directory, NotFound(pathToUtf8(TargetLibDir), "invalid generation directory"));
            TargetLibDir = *Directory;
            Result.Generation = std::make_shared<manager::SysrootGenerationLease>(std::move(*Lease));
        }
        Result.RootDir = Candidate;
        Result.TargetLibDir = TargetLibDir;
        Result.Exists = RootExists;

        // Discover precompiled stdlib .inkmeta files under <TargetDir>/meta/ and target runtime under <TargetDir>/lib/.
        const std::filesystem::path MetaDir = TargetLibDir / "meta";
        Ec.clear();
        if (std::filesystem::exists(MetaDir, Ec) && !Ec && std::filesystem::is_directory(MetaDir, Ec) && !Ec)
        {
            for (const auto& Entry : std::filesystem::directory_iterator(MetaDir, Ec))
            {
                if (Ec)
                {
                    break;
                }
                if (!Entry.is_regular_file(Ec) || Ec)
                {
                    Ec.clear();
                    continue;
                }
                const auto FilePath = Entry.path();
                if (FilePath.extension() != ".inkmeta")
                {
                    continue;
                }
                const std::string Stem = pathToUtf8(FilePath.stem());
                if (Stem == "std.builtin")
                {
                    Result.BuiltinInkMetaPath = FilePath;
                }
                else if (Stem == "std.core")
                {
                    Result.CoreInkMetaPath = FilePath;
                }
                if (Stem.starts_with("std."))
                {
                    Result.StdPackages.emplace_back(Stem, FilePath);
                }
            }
            std::ranges::sort(Result.StdPackages, {}, &std::pair<std::string, std::filesystem::path>::first);
        }

        const std::filesystem::path LibDir = TargetLibDir / "lib";
        for (const char* RuntimeName : {"ink_runtime.lib", "libink_runtime.a"})
        {
            const auto CandidateLib = LibDir / RuntimeName;
            Ec.clear();
            if (std::filesystem::exists(CandidateLib, Ec) && !Ec && std::filesystem::is_regular_file(CandidateLib, Ec) && !Ec)
            {
                Result.RuntimeStaticLibPath = CandidateLib;
                break;
            }
        }

        if (Options.BootstrapMode.has_value())
        {
            const DriverBootstrapMode Mode = *Options.BootstrapMode;
            const bool NeedBuiltin = (Mode == DriverBootstrapMode::NoCore || Mode == DriverBootstrapMode::BuildingCore || Mode == DriverBootstrapMode::Normal || Mode == DriverBootstrapMode::BuildingStdConcurrency);
            const bool NeedCore = (Mode == DriverBootstrapMode::Normal || Mode == DriverBootstrapMode::BuildingStdConcurrency);
            if (NeedBuiltin && !Result.BuiltinInkMetaPath.has_value())
            {
                return NotFound(pathToUtf8(MetaDir / "std.builtin.inkmeta"), "required bootstrap package 'std.builtin.inkmeta' not found in sysroot");
            }
            if (NeedCore && !Result.CoreInkMetaPath.has_value())
            {
                return NotFound(pathToUtf8(MetaDir / "std.core.inkmeta"), "required bootstrap package 'std.core.inkmeta' not found in sysroot");
            }
        }
        if (Options.RequireRuntimeLib && !Result.RuntimeStaticLibPath.has_value())
        {
            return NotFound(pathToUtf8(LibDir), "required target runtime library not found in sysroot");
        }
        return Result;
    }
} // namespace ink::toolchain::driver
