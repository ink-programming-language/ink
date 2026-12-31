#include "paths.h"
#include "ink/toolchain/formats/toml_codec.h"
#include "ink/core/support/macro_utils.h"
#include "ink/toolchain/manager/toolchain_registry.h"

#include "ink/core/config.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/ascii.h"
#include "ink/core/support/env.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/file_lock.h"
#include "ink/core/support/file_update.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/target/target_context.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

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
#if INK_PLATFORM_WINDOWS
            Text = core::asciiToLower(Text);
#endif
            return Text;
        }

        std::expected<std::string, core::Diagnostic> readFileText(const fs::path& Path, std::string_view Context)
        {
            auto Text = core::readFileText(Path);
            if (!Text)
            {
                return std::unexpected(makeMgrErr(Context, "unable to read file '" + toUtf8Path(Path) + "': " + Text.error().message()));
            }
            return std::move(*Text);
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
            const std::size_t Dash = Name.find('-');
            const std::string_view VerPart = (Dash == std::string_view::npos) ? Name : Name.substr(0U, Dash);
            return core::Version::parse(VerPart).value_or(core::Version(0U, 1U, 0U));
        }

        std::string executableFileName(std::string_view ToolName)
        {
            std::string Out(ToolName);
#if INK_PLATFORM_WINDOWS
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
        if (auto Written = core::writeFileAtomic(Target, Content); !Written)
        {
            return std::unexpected(makeMgrErr(Context, "unable to write registry entry: " + Written.error().message()));
        }
        return {};
    }

    ToolchainRegistry::ToolchainRegistry(std::string InkHomeDir)
        : InkHomeDir(std::move(InkHomeDir))
    {
    }

    std::string ToolchainRegistry::defaultInkHomeDir()
    {
        if (const auto Resolved = core::resolveDefaultInkHomeDir(); Resolved.has_value() && Resolved->has_value())
        {
            return toUtf8Path(**Resolved);
        }
        std::error_code Ec;
        const auto Cwd = fs::current_path(Ec);
        return Ec ? std::string{} : toUtf8Path(Cwd / ".ink");
    }

    std::string ToolchainRegistry::hostDefaultTriple()
    {
        return target::TargetContext::native().formatTriple();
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

            Tc.InstalledTargetTriples = collectInstalledTargetTriples(Entry.path(), true);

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
            EnvVal = core::readEnvUtf8("INK_TOOLCHAIN");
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
        fs::create_directories(Home, Ec);
        INK_RETURN_UNEXPECTED_IF(Ec, makeMgrErr(ToolchainName, "failed creating ink home directory: " + Ec.message()));
        auto Lock = core::ScopedFileLock::acquireExclusive(Home / ".registry.lock");
        INK_RETURN_UNEXPECTED_IF(!Lock, makeMgrErr(ToolchainName, "failed acquiring registry lock"));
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
        std::error_code Ec;
        fs::create_directories(Home, Ec);
        INK_RETURN_UNEXPECTED_IF(Ec, makeMgrErr("override", "failed creating ink home directory: " + Ec.message()));
        auto Lock = core::ScopedFileLock::acquireExclusive(Home / ".registry.lock");
        INK_RETURN_UNEXPECTED_IF(!Lock, makeMgrErr("override", "failed acquiring registry lock"));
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
        std::error_code Ec;
        fs::create_directories(Home, Ec);
        INK_RETURN_UNEXPECTED_IF(Ec, makeMgrErr("override", "failed creating ink home directory: " + Ec.message()));
        auto Lock = core::ScopedFileLock::acquireExclusive(Home / ".registry.lock");
        INK_RETURN_UNEXPECTED_IF(!Lock, makeMgrErr("override", "failed acquiring registry lock"));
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

        INK_TRY_ASSIGN(const auto TargetDir, canonicalInstallDirectory(*this, ToolchainName));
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
        if (!Ec)
        {
            const fs::path StagedBin = StagedDir / "bin";
            if (Profile == "minimal")
            {
                for (const std::string_view Comp : OptionalComponents)
                {
                    std::error_code RmEc;
                    fs::remove(StagedBin / executableFileName(Comp), RmEc);
                }
            }
            else if (Profile == "default")
            {
                std::error_code RmEc;
                fs::remove(StagedBin / executableFileName("ink-ffi"), RmEc);
            }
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
