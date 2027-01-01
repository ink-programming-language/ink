#include "ink/toolchain/driver/driver_options.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/env.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/generation_lease.h"
#include "ink/core/support/macro_utils.h"
#include "ink/toolchain/formats/delivery_manifest.h"

#include <algorithm>
#include <system_error>

namespace ink::toolchain::driver
{
    namespace
    {
        bool loadFromDeliveryManifest(const std::filesystem::path& TargetLibDir, const std::filesystem::path& ManifestPath, std::string_view ExpectedTriple, ResolvedSysroot& Result, std::string& OutError)
        {
            auto Text = core::readFileText(ManifestPath);
            if (!Text)
            {
                OutError = "unable to read delivery_manifest.json";
                return false;
            }
            auto Parsed = formats::parseDeliveryManifest(*Text, ExpectedTriple);
            if (!Parsed)
            {
                OutError = std::move(Parsed.error());
                return false;
            }
            if (Parsed->Runtime.has_value())
            {
                const auto Full = formats::resolveSafeRelativeManifestPath(TargetLibDir, Parsed->Runtime->Path);
                std::error_code Ec;
                if (!Full || !std::filesystem::is_regular_file(*Full, Ec) || Ec)
                {
                    OutError = "delivery_manifest.json runtime library missing or invalid: '" + Parsed->Runtime->Path + "'";
                    return false;
                }
                Result.RuntimeStaticLibPath = *Full;
            }
            for (const auto& Pkg : Parsed->Packages)
            {
                const auto Full = formats::resolveSafeRelativeManifestPath(TargetLibDir, Pkg.MetaPath);
                std::error_code Ec;
                if (!Full || !std::filesystem::is_regular_file(*Full, Ec) || Ec)
                {
                    OutError = "delivery_manifest.json metadata file missing: '" + Pkg.MetaPath + "'";
                    return false;
                }
                if (Pkg.Name == core::BuiltinModulePath)
                {
                    Result.BuiltinInkMetaPath = *Full;
                }
                else if (Pkg.Name == core::CoreModulePath)
                {
                    Result.CoreInkMetaPath = *Full;
                }
                Result.StdPackages.emplace_back(Pkg.Name, *Full);
            }
            for (const auto& Sup : Parsed->SupportLibraries)
            {
                const auto Full = formats::resolveSafeRelativeManifestPath(TargetLibDir, Sup.Path);
                std::error_code Ec;
                if (!Full || !std::filesystem::is_regular_file(*Full, Ec) || Ec)
                {
                    OutError = "delivery_manifest.json support library missing: '" + Sup.Path + "'";
                    return false;
                }
                Result.CompilerSupportLibs.emplace_back(Sup.Kind, *Full);
            }
            std::ranges::sort(Result.StdPackages, {}, &std::pair<std::string, std::filesystem::path>::first);
            std::ranges::sort(Result.CompilerSupportLibs, {}, &std::pair<std::string, std::filesystem::path>::first);
            return true;
        }
    } // namespace

    std::optional<std::string> readSysrootEnvironment()
    {
        return core::readEnvUtf8("INK_SYSROOT");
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

        const std::string EffectiveTriple = Options.NormalizedTriple.empty() ? TargetSpecResolver::hostDefaultTriple() : Options.NormalizedTriple;
        const auto Triple = pathFromUtf8(EffectiveTriple);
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
            auto Lease = core::SysrootGenerationLease::acquireForDirectory(TargetLibDir);
            INK_RETURN_IF(!Lease, NotFound(pathToUtf8(TargetLibDir), "cannot pin active sysroot generation"));
            const auto Directory = pathFromUtf8(Lease->generationDir());
            INK_RETURN_IF(!Directory, NotFound(pathToUtf8(TargetLibDir), "invalid generation directory"));
            TargetLibDir = *Directory;
            Result.Generation = std::make_shared<core::SysrootGenerationLease>(std::move(*Lease));
        }
        Result.RootDir = Candidate;
        Result.TargetLibDir = TargetLibDir;
        Result.Exists = RootExists;

        // Prefer authoritative delivery_manifest.json when present.
        const std::filesystem::path DeliveryManifest = TargetLibDir / "delivery_manifest.json";
        const std::filesystem::path MetaDir = TargetLibDir / "meta";
        const std::filesystem::path LibDir = TargetLibDir / "lib";
        Ec.clear();
        if (std::filesystem::exists(DeliveryManifest, Ec) && !Ec && std::filesystem::is_regular_file(DeliveryManifest, Ec) && !Ec)
        {
            std::string ManifestErr;
            if (!loadFromDeliveryManifest(TargetLibDir, DeliveryManifest, EffectiveTriple, Result, ManifestErr))
            {
                return NotFound(pathToUtf8(DeliveryManifest), ManifestErr);
            }
        }
        else
        {
            // Unmanaged bootstrap staging fallback: scan <TargetDir>/meta/ and <TargetDir>/lib/.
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
                    if (Stem == core::BuiltinModulePath)
                    {
                        Result.BuiltinInkMetaPath = FilePath;
                    }
                    else if (Stem == core::CoreModulePath)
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
        }

        if (Options.BootstrapMode.has_value() && (TargetLibExists || *Options.BootstrapMode != DriverBootstrapMode::Normal))
        {
            const DriverBootstrapMode Mode = *Options.BootstrapMode;
            const bool NeedBuiltin = !Options.HasExplicitBuiltin && (Mode == DriverBootstrapMode::NoCore || Mode == DriverBootstrapMode::BuildingCore || Mode == DriverBootstrapMode::Normal);
            const bool NeedCore = !Options.HasExplicitCore && (Mode == DriverBootstrapMode::Normal);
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
