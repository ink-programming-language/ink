#include "ink/toolchain/driver/driver_options.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/env.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/generation_lease.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <cctype>
#include <system_error>

namespace ink::toolchain::driver
{
    namespace
    {
        struct MiniJsonParser
        {
                std::string_view Text;
                std::size_t Pos = 0U;

                void skipWs() noexcept
                {
                    while (Pos < Text.size() && (Text[Pos] == ' ' || Text[Pos] == '\t' || Text[Pos] == '\r' || Text[Pos] == '\n'))
                    {
                        ++Pos;
                    }
                }

                bool consume(char Ch) noexcept
                {
                    skipWs();
                    if (Pos < Text.size() && Text[Pos] == Ch)
                    {
                        ++Pos;
                        return true;
                    }
                    return false;
                }

                std::optional<std::string> parseString()
                {
                    skipWs();
                    if (Pos >= Text.size() || Text[Pos] != '"')
                    {
                        return std::nullopt;
                    }
                    ++Pos;
                    std::string Out;
                    while (Pos < Text.size())
                    {
                        const char Ch = Text[Pos++];
                        if (Ch == '"')
                        {
                            return Out;
                        }
                        if (Ch == '\\')
                        {
                            if (Pos >= Text.size())
                            {
                                return std::nullopt;
                            }
                            const char Esc = Text[Pos++];
                            switch (Esc)
                            {
                            case '"':
                            case '\\':
                            case '/':
                                Out.push_back(Esc);
                                break;
                            case 'b':
                                Out.push_back('\b');
                                break;
                            case 'f':
                                Out.push_back('\f');
                                break;
                            case 'n':
                                Out.push_back('\n');
                                break;
                            case 'r':
                                Out.push_back('\r');
                                break;
                            case 't':
                                Out.push_back('\t');
                                break;
                            default:
                                return std::nullopt;
                            }
                        }
                        else if (static_cast<unsigned char>(Ch) < 0x20U)
                        {
                            return std::nullopt;
                        }
                        else
                        {
                            Out.push_back(Ch);
                        }
                    }
                    return std::nullopt;
                }

                bool skipValue()
                {
                    skipWs();
                    if (Pos >= Text.size())
                    {
                        return false;
                    }
                    const char Ch = Text[Pos];
                    if (Ch == '"')
                    {
                        return parseString().has_value();
                    }
                    if (Ch == '{')
                    {
                        ++Pos;
                        if (consume('}'))
                        {
                            return true;
                        }
                        for (;;)
                        {
                            if (!parseString().has_value() || !consume(':') || !skipValue())
                            {
                                return false;
                            }
                            if (consume('}'))
                            {
                                return true;
                            }
                            if (!consume(','))
                            {
                                return false;
                            }
                        }
                    }
                    if (Ch == '[')
                    {
                        ++Pos;
                        if (consume(']'))
                        {
                            return true;
                        }
                        for (;;)
                        {
                            if (!skipValue())
                            {
                                return false;
                            }
                            if (consume(']'))
                            {
                                return true;
                            }
                            if (!consume(','))
                            {
                                return false;
                            }
                        }
                    }
                    if (Text.substr(Pos).starts_with("true"))
                    {
                        Pos += 4U;
                        return true;
                    }
                    if (Text.substr(Pos).starts_with("false"))
                    {
                        Pos += 5U;
                        return true;
                    }
                    if (Text.substr(Pos).starts_with("null"))
                    {
                        Pos += 4U;
                        return true;
                    }
                    const std::size_t Start = Pos;
                    if (Text[Pos] == '-')
                    {
                        ++Pos;
                    }
                    while (Pos < Text.size() && (std::isdigit(static_cast<unsigned char>(Text[Pos])) || Text[Pos] == '.' || Text[Pos] == 'e' || Text[Pos] == 'E' || Text[Pos] == '+' || Text[Pos] == '-'))
                    {
                        ++Pos;
                    }
                    return Pos > Start;
                }
        };

        std::optional<std::filesystem::path> resolveSafeRelativeSysrootFile(const std::filesystem::path& TargetLibDir, std::string_view RelUtf8)
        {
            const auto Rel = pathFromUtf8(RelUtf8);
            if (!Rel || Rel->empty() || Rel->is_absolute())
            {
                return std::nullopt;
            }
            for (const auto& Part : *Rel)
            {
                if (Part == ".." || Part == ".")
                {
                    return std::nullopt;
                }
            }
            return TargetLibDir / *Rel;
        }

        bool loadFromDeliveryManifest(const std::filesystem::path& TargetLibDir, const std::filesystem::path& ManifestPath, std::string_view ExpectedTriple, ResolvedSysroot& Result, std::string& OutError)
        {
            auto Text = core::readFileText(ManifestPath);
            if (!Text)
            {
                OutError = "unable to read delivery_manifest.json";
                return false;
            }
            MiniJsonParser P{*Text, 0U};
            if (!P.consume('{'))
            {
                OutError = "malformed delivery_manifest.json root object";
                return false;
            }
            if (!P.consume('}'))
            {
                for (;;)
                {
                    auto Key = P.parseString();
                    if (!Key || !P.consume(':'))
                    {
                        OutError = "malformed key in delivery_manifest.json";
                        return false;
                    }
                    if (*Key == "target")
                    {
                        auto Val = P.parseString();
                        if (!Val)
                        {
                            OutError = "malformed target field in delivery_manifest.json";
                            return false;
                        }
                        if (!ExpectedTriple.empty() && *Val != ExpectedTriple)
                        {
                            OutError = "delivery_manifest.json target '" + *Val + "' does not match requested target '" + std::string(ExpectedTriple) + "'";
                            return false;
                        }
                    }
                    else if (*Key == "runtime")
                    {
                        if (!P.consume('{'))
                        {
                            OutError = "malformed runtime object in delivery_manifest.json";
                            return false;
                        }
                        std::string RuntimeRel;
                        if (!P.consume('}'))
                        {
                            for (;;)
                            {
                                auto Rk = P.parseString();
                                if (!Rk || !P.consume(':'))
                                {
                                    OutError = "malformed runtime entry in delivery_manifest.json";
                                    return false;
                                }
                                if (*Rk == "path")
                                {
                                    auto Rv = P.parseString();
                                    if (!Rv)
                                    {
                                        OutError = "malformed runtime path in delivery_manifest.json";
                                        return false;
                                    }
                                    RuntimeRel = std::move(*Rv);
                                }
                                else if (!P.skipValue())
                                {
                                    OutError = "malformed runtime value in delivery_manifest.json";
                                    return false;
                                }
                                if (P.consume('}'))
                                {
                                    break;
                                }
                                if (!P.consume(','))
                                {
                                    OutError = "malformed runtime object separator in delivery_manifest.json";
                                    return false;
                                }
                            }
                        }
                        if (!RuntimeRel.empty())
                        {
                            const auto Full = resolveSafeRelativeSysrootFile(TargetLibDir, RuntimeRel);
                            std::error_code Ec;
                            if (!Full || !std::filesystem::is_regular_file(*Full, Ec) || Ec)
                            {
                                OutError = "delivery_manifest.json runtime library missing or invalid: '" + RuntimeRel + "'";
                                return false;
                            }
                            Result.RuntimeStaticLibPath = *Full;
                        }
                    }
                    else if (*Key == "packages")
                    {
                        if (!P.consume('['))
                        {
                            OutError = "malformed packages array in delivery_manifest.json";
                            return false;
                        }
                        if (!P.consume(']'))
                        {
                            for (;;)
                            {
                                if (!P.consume('{'))
                                {
                                    OutError = "malformed package entry in delivery_manifest.json";
                                    return false;
                                }
                                std::string PkgName;
                                std::string MetaRel;
                                if (!P.consume('}'))
                                {
                                    for (;;)
                                    {
                                        auto Pk = P.parseString();
                                        if (!Pk || !P.consume(':'))
                                        {
                                            OutError = "malformed package key in delivery_manifest.json";
                                            return false;
                                        }
                                        if (*Pk == "name")
                                        {
                                            auto Pv = P.parseString();
                                            if (!Pv)
                                            {
                                                OutError = "malformed package name in delivery_manifest.json";
                                                return false;
                                            }
                                            PkgName = std::move(*Pv);
                                        }
                                        else if (*Pk == "metaPath")
                                        {
                                            auto Pv = P.parseString();
                                            if (!Pv)
                                            {
                                                OutError = "malformed package metaPath in delivery_manifest.json";
                                                return false;
                                            }
                                            MetaRel = std::move(*Pv);
                                        }
                                        else if (!P.skipValue())
                                        {
                                            OutError = "malformed package value in delivery_manifest.json";
                                            return false;
                                        }
                                        if (P.consume('}'))
                                        {
                                            break;
                                        }
                                        if (!P.consume(','))
                                        {
                                            OutError = "malformed package separator in delivery_manifest.json";
                                            return false;
                                        }
                                    }
                                }
                                if (PkgName.empty() || MetaRel.empty())
                                {
                                    OutError = "package entry in delivery_manifest.json missing name or metaPath";
                                    return false;
                                }
                                const auto Full = resolveSafeRelativeSysrootFile(TargetLibDir, MetaRel);
                                std::error_code Ec;
                                if (!Full || !std::filesystem::is_regular_file(*Full, Ec) || Ec)
                                {
                                    OutError = "delivery_manifest.json metadata file missing: '" + MetaRel + "'";
                                    return false;
                                }
                                if (PkgName == core::BuiltinModulePath)
                                {
                                    Result.BuiltinInkMetaPath = *Full;
                                }
                                else if (PkgName == core::CoreModulePath)
                                {
                                    Result.CoreInkMetaPath = *Full;
                                }
                                Result.StdPackages.emplace_back(std::move(PkgName), *Full);
                                if (P.consume(']'))
                                {
                                    break;
                                }
                                if (!P.consume(','))
                                {
                                    OutError = "malformed packages array separator in delivery_manifest.json";
                                    return false;
                                }
                            }
                        }
                    }
                    else if (*Key == "supportLibraries")
                    {
                        if (!P.consume('['))
                        {
                            OutError = "malformed supportLibraries array in delivery_manifest.json";
                            return false;
                        }
                        if (!P.consume(']'))
                        {
                            for (;;)
                            {
                                if (!P.consume('{'))
                                {
                                    OutError = "malformed supportLibrary entry in delivery_manifest.json";
                                    return false;
                                }
                                std::string Kind;
                                std::string PathRel;
                                if (!P.consume('}'))
                                {
                                    for (;;)
                                    {
                                        auto Sk = P.parseString();
                                        if (!Sk || !P.consume(':'))
                                        {
                                            OutError = "malformed supportLibrary key in delivery_manifest.json";
                                            return false;
                                        }
                                        if (*Sk == "kind")
                                        {
                                            auto Sv = P.parseString();
                                            if (!Sv)
                                            {
                                                OutError = "malformed supportLibrary kind in delivery_manifest.json";
                                                return false;
                                            }
                                            Kind = std::move(*Sv);
                                        }
                                        else if (*Sk == "path")
                                        {
                                            auto Sv = P.parseString();
                                            if (!Sv)
                                            {
                                                OutError = "malformed supportLibrary path in delivery_manifest.json";
                                                return false;
                                            }
                                            PathRel = std::move(*Sv);
                                        }
                                        else if (!P.skipValue())
                                        {
                                            OutError = "malformed supportLibrary value in delivery_manifest.json";
                                            return false;
                                        }
                                        if (P.consume('}'))
                                        {
                                            break;
                                        }
                                        if (!P.consume(','))
                                        {
                                            OutError = "malformed supportLibrary separator in delivery_manifest.json";
                                            return false;
                                        }
                                    }
                                }
                                if (Kind.empty() || PathRel.empty())
                                {
                                    OutError = "supportLibrary entry missing kind or path in delivery_manifest.json";
                                    return false;
                                }
                                const auto Full = resolveSafeRelativeSysrootFile(TargetLibDir, PathRel);
                                std::error_code Ec;
                                if (!Full || !std::filesystem::is_regular_file(*Full, Ec) || Ec)
                                {
                                    OutError = "delivery_manifest.json support library missing: '" + PathRel + "'";
                                    return false;
                                }
                                Result.CompilerSupportLibs.emplace_back(std::move(Kind), *Full);
                                if (P.consume(']'))
                                {
                                    break;
                                }
                                if (!P.consume(','))
                                {
                                    OutError = "malformed supportLibraries separator in delivery_manifest.json";
                                    return false;
                                }
                            }
                        }
                    }
                    else if (!P.skipValue())
                    {
                        OutError = "malformed value in delivery_manifest.json";
                        return false;
                    }
                    if (P.consume('}'))
                    {
                        break;
                    }
                    if (!P.consume(','))
                    {
                        OutError = "malformed root object separator in delivery_manifest.json";
                        return false;
                    }
                }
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

        // Prefer authoritative delivery_manifest.json when present (inkc.md#arch-driver-target-sysroot & debug.md#arch-ecosystem-sysroot-delivery).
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
            const bool NeedBuiltin = !Options.HasExplicitBuiltin && (Mode == DriverBootstrapMode::NoCore || Mode == DriverBootstrapMode::BuildingCore || Mode == DriverBootstrapMode::Normal || Mode == DriverBootstrapMode::BuildingStdConcurrency);
            const bool NeedCore = !Options.HasExplicitCore && (Mode == DriverBootstrapMode::Normal || Mode == DriverBootstrapMode::BuildingStdConcurrency);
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
