#include "paths.h"
#include "ink/toolchain/formats/toml_codec.h"
#include "ink/core/support/macro_utils.h"
#include "ink/toolchain/manager/toolchain_registry.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/target/target_context.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace ink::toolchain::manager
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string normalizeDirKey(const fs::path& P)
        {
            std::error_code Ec;
            const fs::path Canon = fs::weakly_canonical(P, Ec);
            std::string Text = toUtf8Path(Ec ? P.lexically_normal() : Canon);
            while (Text.size() > 1U && Text.back() == '/')
            {
                if (Text.size() == 3U && Text[1] == ':')
                {
                    break;
                }
                Text.pop_back();
            }
#if defined(_WIN32)
            std::transform(Text.begin(), Text.end(), Text.begin(), [](unsigned char C)
                           {
                               return static_cast<char>(std::tolower(C));
                           });
#endif
            return Text;
        }

        std::optional<std::string> readEnvVar(const char* Name)
        {
#if defined(_WIN32)
            auto WideName = core::wideFromUtf8(Name);
            if (!WideName)
            {
                return std::nullopt;
            }
            wchar_t* Val = nullptr;
            std::size_t Len = 0U;
            if (_wdupenv_s(&Val, &Len, WideName->c_str()) != 0 || Val == nullptr)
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

        std::expected<std::string, core::Diagnostic> readFileText(const fs::path& Path, std::string_view Context)
        {
            std::ifstream In(Path, std::ios::binary);
            if (!In.is_open())
            {
                return std::unexpected(makeMgrErr(Context, "unable to open file '" + toUtf8Path(Path) + "'"));
            }
            return std::string((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
        }

        using RegistryEntries = std::map<std::string, std::string>;

        std::expected<RegistryEntries, core::Diagnostic> readEntries(const fs::path& Path, std::string_view Section = {})
        {
            RegistryEntries Entries;
            std::error_code Ec;
            const bool Exists = fs::exists(Path, Ec);
            const auto Context = toUtf8Path(Path);
            INK_RETURN_UNEXPECTED_IF(Ec, makeMgrErr(Context, Ec.message()));
            INK_RETURN_IF(!Exists, Entries);
            INK_TRY_ASSIGN(const auto Text, readFileText(Path, Context));
            auto Document = formats::parseToml(Text);
            INK_RETURN_UNEXPECTED_IF(!Document, makeMgrErr(Context, Document.error().Message));
            const auto* Values = &*Document;
            if (!Section.empty() && !Document->empty())
            {
                const auto It = Document->find(Section);
                INK_RETURN_UNEXPECTED_IF(Document->size() != 1U || It == Document->end() || !It->second.isTable(), makeMgrErr(Context, "invalid registry table"));
                Values = It->second.asTable();
            }
            for (const auto& [Key, Value] : *Values)
            {
                INK_RETURN_UNEXPECTED_IF(!Value.isString(), makeMgrErr(Context, "expected string value for '" + Key + "'"));
                Entries.emplace(Key, *Value.asString());
            }
            return Entries;
        }

        std::expected<void, core::Diagnostic> writeEntries(const fs::path& Path, const RegistryEntries& Entries, std::string_view Section = {})
        {
            std::ostringstream Out;
            if (!Section.empty())
            {
                Out << "[" << Section << "]\n";
            }
            for (const auto& [Key, Value] : Entries)
            {
                Out << formats::formatCanonicalTomlString(Key) << " = " << formats::formatCanonicalTomlString(Value) << "\n";
            }
            return atomicWriteText(Path, Out.str(), toUtf8Path(Path));
        }

        core::Version parseVersionPrefix(std::string_view Name)
        {
            // Extract leading X.Y.Z from e.g. "0.1.0-x86_64-pc-windows-msvc" or "1.2.3".
            std::size_t Dash = Name.find('-');
            std::string_view VerPart = (Dash == std::string_view::npos) ? Name : Name.substr(0U, Dash);
            std::uint32_t Parts[3] = {0U, 1U, 0U};
            std::size_t Start = 0U;
            std::size_t Idx = 0U;
            while (Idx < 3U && Start < VerPart.size())
            {
                std::size_t Dot = VerPart.find('.', Start);
                std::string_view Seg = (Dot == std::string_view::npos) ? VerPart.substr(Start) : VerPart.substr(Start, Dot - Start);
                std::uint32_t Num = 0U;
                bool Valid = !Seg.empty();
                for (const char C : Seg)
                {
                    if (C < '0' || C > '9')
                    {
                        Valid = false;
                        break;
                    }
                    Num = Num * 10U + static_cast<std::uint32_t>(C - '0');
                }
                if (!Valid)
                {
                    return core::Version(0U, 1U, 0U);
                }
                Parts[Idx++] = Num;
                if (Dot == std::string_view::npos)
                {
                    break;
                }
                Start = Dot + 1U;
            }
            return core::Version(Parts[0], Parts[1], Parts[2]);
        }

        std::string executableFileName(std::string_view ToolName)
        {
            std::string Out(ToolName);
#if defined(_WIN32)
            if (!Out.ends_with(".exe"))
            {
                Out.append(".exe");
            }
#endif
            return Out;
        }

        constexpr std::string_view OptionalComponents[] = {
            "ink-doc",
            "ink-ffi",
            "ink-fmt",
            "ink-lint",
            "ink-lsp",
        };

        bool isKnownOptionalComponent(std::string_view Name) noexcept
        {
            return std::ranges::contains(OptionalComponents, Name);
        }
    } // namespace

    std::expected<void, core::Diagnostic> atomicWriteText(const fs::path& Target, std::string_view Content, std::string_view Context)
    {
        std::error_code Ec;
        if (Target.has_parent_path())
        {
            fs::create_directories(Target.parent_path(), Ec);
            if (Ec)
            {
                return std::unexpected(makeMgrErr(Context, "failed to create directory: " + Ec.message()));
            }
        }
        const auto Stage = core::createSiblingStage(Target);
        INK_RETURN_UNEXPECTED_IF(!Stage, makeMgrErr(Context, Stage.error().message()));
        const fs::path Tmp = *Stage / "registry";
        {
            std::ofstream Out(Tmp, std::ios::binary | std::ios::noreplace);
            Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
            Out.close();
            if (!Out)
            {
                fs::remove_all(*Stage, Ec);
                return std::unexpected(makeMgrErr(Context, "unable to write registry entry"));
            }
        }
        fs::rename(Tmp, Target, Ec);
        std::error_code Ignored;
        fs::remove_all(*Stage, Ignored);
        INK_RETURN_UNEXPECTED_IF(Ec, makeMgrErr(Context, Ec.message()));
        return {};
    }

    ToolchainRegistry::ToolchainRegistry(std::string InkHomeDir)
        : InkHomeDir(std::move(InkHomeDir))
    {
    }

    std::string ToolchainRegistry::defaultInkHomeDir()
    {
        if (auto EnvHome = readEnvVar("INK_HOME"); EnvHome.has_value())
        {
            return *EnvHome;
        }
#if defined(_WIN32)
        if (auto Profile = readEnvVar("USERPROFILE"); Profile.has_value())
        {
            if (const auto Dir = managerPath(*Profile))
            {
                return toUtf8Path(*Dir / ".ink");
            }
        }
#else
        if (auto Home = readEnvVar("HOME"); Home.has_value())
        {
            if (const auto Dir = managerPath(*Home))
            {
                return toUtf8Path(*Dir / ".ink");
            }
        }
#endif
        std::error_code Ec;
        const auto Cwd = fs::current_path(Ec);
        return Ec ? std::string{} : toUtf8Path(Cwd / ".ink");
    }

    std::string ToolchainRegistry::hostDefaultTriple()
    {
        const auto Native = target::TargetContext::native();
        std::string ArchStr = "unknown";
        switch (Native.arch())
        {
        case target::TargetArch::X86_64:
            ArchStr = "x86_64";
            break;
        case target::TargetArch::X86:
            ArchStr = "i686";
            break;
        case target::TargetArch::AArch64:
            ArchStr = "aarch64";
            break;
        case target::TargetArch::RiscV64:
            ArchStr = "riscv64";
            break;
        case target::TargetArch::RiscV32:
            ArchStr = "riscv32";
            break;
        default:
            break;
        }
        switch (Native.os())
        {
        case target::TargetOS::Windows:
            return ArchStr + "-pc-windows-" + (Native.abiEnvironment().empty() ? std::string("msvc") : std::string(Native.abiEnvironment()));
        case target::TargetOS::MacOS:
            return ArchStr + "-apple-darwin";
        case target::TargetOS::Linux:
            return ArchStr + "-unknown-linux-" + (Native.abiEnvironment().empty() ? std::string("gnu") : std::string(Native.abiEnvironment()));
        default:
            return ArchStr + "-unknown-none";
        }
    }

    std::string_view ToolchainRegistry::inkHomeDir() const noexcept
    {
        return InkHomeDir;
    }

    std::string ToolchainRegistry::toolchainInstallDir(std::string_view ToolchainName) const
    {
        const auto Dir = installDirectory(*this, ToolchainName);
        return Dir ? toUtf8Path(*Dir) : std::string{};
    }

    std::expected<std::vector<InstalledToolchain>, core::Diagnostic> ToolchainRegistry::listInstalled() const
    {
        std::vector<InstalledToolchain> Out;
        INK_TRY_ASSIGN(const auto Home, managerPath(InkHomeDir));
        const fs::path ToolchainsDir = Home / "toolchains";
        std::error_code Ec;
        if (!fs::exists(ToolchainsDir, Ec))
        {
            return Out;
        }
        for (const auto& Entry : fs::directory_iterator(ToolchainsDir, Ec))
        {
            if (Ec || !Entry.is_directory())
            {
                continue;
            }
            const std::string Name = toUtf8Path(Entry.path().filename());
            if (Name.empty() || Name.front() == '.')
            {
                continue;
            }
            InstalledToolchain Tc;
            Tc.Name = Name;
            Tc.InkVersion = parseVersionPrefix(Name);
            Tc.HostTriple = hostDefaultTriple();
            Tc.InstallDir = toUtf8Path(Entry.path());

            // Collect installed target sysroots (directories with active `current.generation` or direct sysroot files).
            const fs::path SysrootBase = Entry.path() / "lib" / "ink" / "sysroot";
            if (fs::exists(SysrootBase, Ec))
            {
                for (const auto& TEntry : fs::directory_iterator(SysrootBase, Ec))
                {
                    if (!TEntry.is_directory())
                    {
                        continue;
                    }
                    const fs::path GenPtr = TEntry.path() / "current.generation";
                    if (fs::is_regular_file(GenPtr, Ec) || fs::exists(TEntry.path() / "std.builtin.inkmeta", Ec))
                    {
                        Tc.InstalledTargetTriples.push_back(toUtf8Path(TEntry.path().filename()));
                    }
                }
                std::sort(Tc.InstalledTargetTriples.begin(), Tc.InstalledTargetTriples.end());
            }

            const fs::path BinDir = Entry.path() / "bin";
            for (const std::string_view Comp : OptionalComponents)
            {
                if (fs::is_regular_file(BinDir / executableFileName(Comp), Ec))
                {
                    Tc.InstalledComponents.emplace_back(Comp);
                }
            }
            Out.push_back(std::move(Tc));
        }
        std::sort(Out.begin(), Out.end(), [](const InstalledToolchain& A, const InstalledToolchain& B)
                  {
                      return A.Name < B.Name;
                  });
        return Out;
    }

    std::expected<ToolchainSelection, core::Diagnostic> ToolchainRegistry::resolveActiveToolchain(std::string_view WorkingDir, std::optional<std::string_view> EnvInkToolchainOverride) const
    {
        std::string ChosenName;
        std::string Reason;

        // 1. Highest priority: explicit INK_TOOLCHAIN environment variable.
        std::optional<std::string> EnvVal;
        if (EnvInkToolchainOverride.has_value())
        {
            if (!EnvInkToolchainOverride->empty())
            {
                EnvVal = std::string(*EnvInkToolchainOverride);
            }
        }
        else
        {
            EnvVal = readEnvVar("INK_TOOLCHAIN");
        }
        if (EnvVal.has_value() && !EnvVal->empty())
        {
            ChosenName = *EnvVal;
            Reason = "env:INK_TOOLCHAIN";
        }

        // 2. Nearest ancestor directory override in overrides.toml.
        if (ChosenName.empty())
        {
            auto OverridesRes = listDirectoryOverrides();
            if (!OverridesRes)
            {
                return std::unexpected(std::move(OverridesRes.error()));
            }
            std::map<std::string, std::string> OverrideMap;
            for (const auto& [Dir, Tc] : *OverridesRes)
            {
                OverrideMap[Dir] = Tc;
            }
            if (!OverrideMap.empty() && !WorkingDir.empty())
            {
                INK_TRY_ASSIGN(const auto Raw, managerPath(WorkingDir));
                INK_TRY_ASSIGN(auto Cur, managerPath(normalizeDirKey(Raw)));
                while (true)
                {
                    const std::string Key = normalizeDirKey(Cur);
                    if (const auto It = OverrideMap.find(Key); It != OverrideMap.end())
                    {
                        ChosenName = It->second;
                        Reason = "override:" + Key;
                        break;
                    }
                    const fs::path Parent = Cur.parent_path();
                    if (Parent.empty() || Parent == Cur)
                    {
                        break;
                    }
                    Cur = Parent;
                }
            }
        }

        // 3. Global default in settings.toml.
        if (ChosenName.empty())
        {
            auto DefRes = getDefault();
            if (!DefRes)
            {
                return std::unexpected(std::move(DefRes.error()));
            }
            if (DefRes->has_value() && !(*DefRes)->empty())
            {
                ChosenName = **DefRes;
                Reason = "default";
            }
        }

        if (ChosenName.empty())
        {
            return std::unexpected(makeMgrErr("resolveActiveToolchain", "no active Ink toolchain configured (set INK_TOOLCHAIN, directory override, or 'inkup default <VER>')"));
        }

        // Strictly verify ONLY the first hit is installed — NEVER fall back to another installed toolchain!
        INK_TRY_ASSIGN(const auto InstallDir, installDirectory(*this, ChosenName));
        std::error_code Ec;
        if (!fs::is_directory(InstallDir, Ec))
        {
            return std::unexpected(makeMgrErr(Reason, "selected toolchain '" + ChosenName + "' (from " + Reason + ") is not installed in '" + toUtf8Path(InstallDir) + "'"));
        }

        ToolchainSelection Sel;
        Sel.ActiveToolchainName = std::move(ChosenName);
        Sel.Reason = std::move(Reason);
        Sel.BinDir = toUtf8Path(InstallDir / "bin");
        return Sel;
    }

    std::expected<std::string, core::Diagnostic> ToolchainRegistry::resolveToolBinary(std::string_view WorkingDir, std::string_view ToolName, std::optional<std::string_view> EnvInkToolchainOverride) const
    {
        auto SelRes = resolveActiveToolchain(WorkingDir, EnvInkToolchainOverride);
        if (!SelRes)
        {
            return std::unexpected(std::move(SelRes.error()));
        }
        INK_TRY_ASSIGN(const auto Bin, managerPath(SelRes->BinDir));
        INK_TRY_ASSIGN(const auto File, managerPath(executableFileName(ToolName), true));
        const fs::path Candidate = Bin / File;
        std::error_code Ec;
        if (!fs::is_regular_file(Candidate, Ec))
        {
            return std::unexpected(makeMgrErr(ToolName, "tool '" + std::string(ToolName) + "' is not installed in active toolchain '" + SelRes->ActiveToolchainName + "' (" + SelRes->Reason + ")"));
        }
        return toUtf8Path(Candidate);
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::setDefault(std::string_view ToolchainName)
    {
        if (ToolchainName.empty())
        {
            return std::unexpected(makeMgrErr("default", "toolchain name cannot be empty"));
        }
        INK_TRY_ASSIGN(const auto InstallDir, installDirectory(*this, ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(InstallDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "cannot set default: toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        INK_TRY_ASSIGN(const auto Home, managerPath(InkHomeDir));
        const fs::path SettingsPath = Home / "settings.toml";
        INK_TRY_ASSIGN(auto Kvs, readEntries(SettingsPath));
        Kvs["default_toolchain"] = std::string(ToolchainName);
        return writeEntries(SettingsPath, Kvs);
    }

    std::expected<std::optional<std::string>, core::Diagnostic> ToolchainRegistry::getDefault() const
    {
        INK_TRY_ASSIGN(const auto Home, managerPath(InkHomeDir));
        const fs::path SettingsPath = Home / "settings.toml";
        INK_TRY_ASSIGN(const auto Kvs, readEntries(SettingsPath));
        if (const auto It = Kvs.find("default_toolchain"); It != Kvs.end() && !It->second.empty())
        {
            return It->second;
        }
        return std::nullopt;
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::setDirectoryOverride(std::string_view Directory, std::string_view ToolchainName)
    {
        if (Directory.empty() || ToolchainName.empty())
        {
            return std::unexpected(makeMgrErr("override", "directory and toolchain name are required"));
        }
        INK_TRY_ASSIGN(const auto Dir, managerPath(Directory));
        const std::string NormDir = normalizeDirKey(Dir);
        INK_TRY_ASSIGN(const auto Home, managerPath(InkHomeDir));
        const fs::path OverridesPath = Home / "overrides.toml";
        INK_TRY_ASSIGN(auto Kvs, readEntries(OverridesPath, "overrides"));
        Kvs[NormDir] = std::string(ToolchainName);
        return writeEntries(OverridesPath, Kvs, "overrides");
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::removeDirectoryOverride(std::string_view Directory)
    {
        INK_TRY_ASSIGN(const auto Dir, managerPath(Directory));
        const std::string NormDir = normalizeDirKey(Dir);
        INK_TRY_ASSIGN(const auto Home, managerPath(InkHomeDir));
        const fs::path OverridesPath = Home / "overrides.toml";
        INK_TRY_ASSIGN(auto Kvs, readEntries(OverridesPath, "overrides"));
        if (Kvs.erase(NormDir) == 0U)
        {
            return {};
        }
        return writeEntries(OverridesPath, Kvs, "overrides");
    }

    std::expected<std::vector<std::pair<std::string, std::string>>, core::Diagnostic> ToolchainRegistry::listDirectoryOverrides() const
    {
        std::vector<std::pair<std::string, std::string>> Out;
        INK_TRY_ASSIGN(const auto Home, managerPath(InkHomeDir));
        const fs::path OverridesPath = Home / "overrides.toml";
        INK_TRY_ASSIGN(const auto Entries, readEntries(OverridesPath, "overrides"));
        for (const auto& [Dir, Tc] : Entries)
        {
            Out.emplace_back(Dir, Tc);
        }
        return Out;
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::installToolchainFromDir(std::string_view ToolchainName, std::string_view SourceDir, std::optional<std::span<const std::uint8_t, 32>> ExpectedManifestSha256, std::string_view Profile)
    {
        if (ToolchainName.empty() || SourceDir.empty())
        {
            return std::unexpected(makeMgrErr("toolchain install", "toolchain name and source directory are required"));
        }
        if (Profile != "minimal" && Profile != "default" && Profile != "complete")
        {
            return std::unexpected(makeMgrErr("toolchain install", "unknown install profile '" + std::string(Profile) + "'"));
        }
        INK_TRY_ASSIGN(const auto Src, managerPath(SourceDir));
        std::error_code Ec;
        if (!fs::is_directory(Src, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain source directory does not exist: '" + std::string(SourceDir) + "'"));
        }
        if (ExpectedManifestSha256.has_value())
        {
            const fs::path ManifestFile = Src / "toolchain-manifest.toml";
            auto ManText = readFileText(ManifestFile, ToolchainName);
            if (!ManText)
            {
                return std::unexpected(std::move(ManText.error()));
            }
            const auto Actual = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(ManText->data()), ManText->size()));
            if (!std::equal(Actual.begin(), Actual.end(), ExpectedManifestSha256->begin()))
            {
                return std::unexpected(makeMgrErr(ToolchainName, "toolchain manifest SHA-256 verification failed"));
            }
        }

        INK_TRY_ASSIGN(const auto TargetDir, installDirectory(*this, ToolchainName));
        fs::create_directories(TargetDir.parent_path(), Ec);
        INK_RETURN_UNEXPECTED_IF(Ec, makeMgrErr(ToolchainName, Ec.message()));
        const auto CanonicalSource = fs::canonical(Src, Ec);
        INK_RETURN_UNEXPECTED_IF(Ec, makeMgrErr(ToolchainName, Ec.message()));
        const auto Relative = fs::weakly_canonical(TargetDir, Ec).lexically_relative(CanonicalSource);
        INK_RETURN_UNEXPECTED_IF(Ec || (!Relative.empty() && *Relative.begin() != ".."), makeMgrErr(ToolchainName, "install destination overlaps toolchain source"));
        const bool Exists = fs::exists(TargetDir, Ec);
        INK_RETURN_UNEXPECTED_IF(Ec, makeMgrErr(ToolchainName, Ec.message()));
        const auto Stage = core::createSiblingStage(TargetDir);
        INK_RETURN_UNEXPECTED_IF(!Stage, makeMgrErr(ToolchainName, Stage.error().message()));
        const auto StagedDir = *Stage / "next";
        fs::copy(Src, StagedDir, fs::copy_options::recursive | fs::copy_options::copy_symlinks, Ec);
        for (const auto& Directory : {"bin", "lib/ink/sysroot", "share/ink/debug"})
        {
            if (Ec)
            {
                break;
            }
            fs::create_directories(StagedDir / Directory, Ec);
        }
        if (Ec)
        {
            const auto Reason = Ec.message();
            fs::remove_all(*Stage, Ec);
            return std::unexpected(makeMgrErr(ToolchainName, "failed staging toolchain files: " + Reason));
        }
        const auto Published = core::publishStagedDirectory(*Stage, TargetDir, Exists);
        INK_RETURN_UNEXPECTED_IF(!Published, makeMgrErr(ToolchainName, Published.error()));
        return {};
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::uninstallToolchain(std::string_view ToolchainName)
    {
        INK_TRY_ASSIGN(const auto TargetDir, installDirectory(*this, ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TargetDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        fs::remove_all(TargetDir, Ec);
        if (Ec)
        {
            return std::unexpected(makeMgrErr(ToolchainName, "failed removing toolchain directory: " + Ec.message()));
        }
        return {};
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::addComponent(std::string_view ToolchainName, std::string_view ComponentName, std::optional<std::string_view> SourceBinaryPath)
    {
        if (!isKnownOptionalComponent(ComponentName))
        {
            return std::unexpected(makeMgrErr(ComponentName, "unknown optional component '" + std::string(ComponentName) + "'"));
        }
        INK_TRY_ASSIGN(const auto TcDir, installDirectory(*this, ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TcDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        const fs::path BinDest = TcDir / "bin" / executableFileName(ComponentName);
        if (SourceBinaryPath.has_value() && !SourceBinaryPath->empty())
        {
            fs::create_directories(BinDest.parent_path(), Ec);
            INK_TRY_ASSIGN(const auto Source, managerPath(*SourceBinaryPath));
            fs::copy_file(Source, BinDest, fs::copy_options::overwrite_existing, Ec);
            if (Ec)
            {
                return std::unexpected(makeMgrErr(ComponentName, "failed copying component binary: " + Ec.message()));
            }
        }
        INK_RETURN_UNEXPECTED_IF(!fs::is_regular_file(BinDest, Ec), makeMgrErr(ComponentName, "component binary is missing, supply --from <BIN>"));
        return {};
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::removeComponent(std::string_view ToolchainName, std::string_view ComponentName)
    {
        if (!isKnownOptionalComponent(ComponentName))
        {
            return std::unexpected(makeMgrErr(ComponentName, "unknown optional component '" + std::string(ComponentName) + "'"));
        }
        INK_TRY_ASSIGN(const auto TcDir, installDirectory(*this, ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TcDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        fs::remove(TcDir / "components" / std::string(ComponentName), Ec);
        fs::remove(TcDir / "bin" / executableFileName(ComponentName), Ec);
        INK_RETURN_UNEXPECTED_IF(Ec, makeMgrErr(ComponentName, Ec.message()));
        return {};
    }

    std::expected<std::vector<std::string>, core::Diagnostic> ToolchainRegistry::listComponents(std::string_view ToolchainName) const
    {
        INK_TRY_ASSIGN(const auto TcDir, installDirectory(*this, ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TcDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        std::vector<std::string> Out;
        const fs::path BinDir = TcDir / "bin";
        for (const std::string_view Comp : OptionalComponents)
        {
            if (fs::is_regular_file(BinDir / executableFileName(Comp), Ec))
            {
                Out.emplace_back(Comp);
            }
        }
        return Out;
    }
} // namespace ink::toolchain::manager
