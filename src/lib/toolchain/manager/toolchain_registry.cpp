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

        fs::path toFsPath(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text))
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Text));
        }

        std::string toUtf8Path(const fs::path& Path)
        {
            const auto U8 = Path.u8string();
            std::string S(reinterpret_cast<const char*>(U8.data()), U8.size());
            std::replace(S.begin(), S.end(), '\\', '/');
            return S;
        }

        std::string normalizeDirKey(std::string_view RawDir)
        {
            std::error_code Ec;
            const fs::path P = toFsPath(RawDir);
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

        core::Diagnostic makeMgrErr(std::string_view Context, std::string_view Desc)
        {
            return core::makeDiagnostic<core::DiagnosticKind::ToolManagerOperationFailed>({}, std::string(Context), std::string(Desc));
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
            const fs::path Tmp = Target.string() + ".tmp";
            {
                std::ofstream Out(Tmp, std::ios::binary | std::ios::trunc);
                if (!Out.is_open())
                {
                    return std::unexpected(makeMgrErr(Context, "unable to open temporary file '" + toUtf8Path(Tmp) + "'"));
                }
                if (!Content.empty())
                {
                    Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
                }
                Out.flush();
                if (!Out.good())
                {
                    return std::unexpected(makeMgrErr(Context, "failed writing temporary file '" + toUtf8Path(Tmp) + "'"));
                }
            }
#if defined(_WIN32)
            if (MoveFileExW(Tmp.c_str(), Target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0)
            {
                fs::remove(Tmp, Ec);
                return std::unexpected(makeMgrErr(Context, "atomic replace failed for '" + toUtf8Path(Target) + "'"));
            }
#else
            fs::rename(Tmp, Target, Ec);
            if (Ec)
            {
                fs::remove(Tmp, Ec);
                return std::unexpected(makeMgrErr(Context, "atomic replace failed for '" + toUtf8Path(Target) + "': " + Ec.message()));
            }
#endif
            return {};
        }

        std::string escapeTomlString(std::string_view Text)
        {
            std::string Out;
            Out.reserve(Text.size() + 4U);
            Out.push_back('"');
            for (const char Ch : Text)
            {
                if (Ch == '"' || Ch == '\\')
                {
                    Out.push_back('\\');
                }
                Out.push_back(Ch);
            }
            Out.push_back('"');
            return Out;
        }

        std::optional<std::string> unquoteTomlString(std::string_view Raw)
        {
            while (!Raw.empty() && (Raw.front() == ' ' || Raw.front() == '\t'))
            {
                Raw.remove_prefix(1U);
            }
            while (!Raw.empty() && (Raw.back() == ' ' || Raw.back() == '\t' || Raw.back() == '\r'))
            {
                Raw.remove_suffix(1U);
            }
            if (Raw.size() < 2U || Raw.front() != '"' || Raw.back() != '"')
            {
                return std::nullopt;
            }
            std::string Out;
            for (std::size_t I = 1U; I + 1U < Raw.size(); ++I)
            {
                if (Raw[I] == '\\' && I + 2U < Raw.size())
                {
                    ++I;
                }
                Out.push_back(Raw[I]);
            }
            return Out;
        }

        std::map<std::string, std::string> parseSimpleKeyValueToml(std::string_view Text)
        {
            std::map<std::string, std::string> Map;
            std::size_t Pos = 0U;
            while (Pos < Text.size())
            {
                const std::size_t End = Text.find('\n', Pos);
                std::string_view Line = (End == std::string_view::npos) ? Text.substr(Pos) : Text.substr(Pos, End - Pos);
                Pos = (End == std::string_view::npos) ? Text.size() : (End + 1U);
                while (!Line.empty() && (Line.front() == ' ' || Line.front() == '\t'))
                {
                    Line.remove_prefix(1U);
                }
                if (Line.empty() || Line.front() == '#' || Line.front() == '[')
                {
                    continue;
                }
                const std::size_t Eq = Line.find('=');
                if (Eq == std::string_view::npos)
                {
                    continue;
                }
                std::string_view RawKey = Line.substr(0U, Eq);
                while (!RawKey.empty() && (RawKey.back() == ' ' || RawKey.back() == '\t'))
                {
                    RawKey.remove_suffix(1U);
                }
                std::string Key;
                if (auto UnqKey = unquoteTomlString(RawKey))
                {
                    Key = std::move(*UnqKey);
                }
                else
                {
                    Key = std::string(RawKey);
                }
                if (auto UnqVal = unquoteTomlString(Line.substr(Eq + 1U)))
                {
                    Map[std::move(Key)] = std::move(*UnqVal);
                }
            }
            return Map;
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

        bool isKnownOptionalComponent(std::string_view Name) noexcept
        {
            return Name == "ink-lsp" || Name == "ink-fmt" || Name == "ink-lint" || Name == "ink-doc" || Name == "ink-ffi";
        }
    } // namespace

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
            return toUtf8Path(toFsPath(*Profile) / ".ink");
        }
#else
        if (auto Home = readEnvVar("HOME"); Home.has_value())
        {
            return toUtf8Path(toFsPath(*Home) / ".ink");
        }
#endif
        std::error_code Ec;
        return toUtf8Path(fs::current_path(Ec) / ".ink");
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
        return toUtf8Path(toFsPath(InkHomeDir) / "toolchains" / toFsPath(ToolchainName));
    }

    std::expected<std::vector<InstalledToolchain>, core::Diagnostic> ToolchainRegistry::listInstalled() const
    {
        std::vector<InstalledToolchain> Out;
        const fs::path ToolchainsDir = toFsPath(InkHomeDir) / "toolchains";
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

            // Collect installed optional components from bin/ or components.toml.
            const fs::path BinDir = Entry.path() / "bin";
            for (const std::string_view Comp : {"ink-doc", "ink-ffi", "ink-fmt", "ink-lint", "ink-lsp"})
            {
                if (fs::is_regular_file(BinDir / executableFileName(Comp), Ec) || fs::is_regular_file(Entry.path() / "components" / Comp, Ec))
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
                fs::path Cur = toFsPath(normalizeDirKey(WorkingDir));
                while (true)
                {
                    const std::string Key = normalizeDirKey(toUtf8Path(Cur));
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
        const fs::path InstallDir = toFsPath(toolchainInstallDir(ChosenName));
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
        const fs::path Candidate = toFsPath(SelRes->BinDir) / executableFileName(ToolName);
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
        const fs::path InstallDir = toFsPath(toolchainInstallDir(ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(InstallDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "cannot set default: toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        const fs::path SettingsPath = toFsPath(InkHomeDir) / "settings.toml";
        std::map<std::string, std::string> Kvs;
        if (fs::is_regular_file(SettingsPath, Ec))
        {
            if (auto Text = readFileText(SettingsPath, "settings.toml"); Text.has_value())
            {
                Kvs = parseSimpleKeyValueToml(*Text);
            }
        }
        Kvs["default_toolchain"] = std::string(ToolchainName);
        std::ostringstream Out;
        for (const auto& [K, V] : Kvs)
        {
            Out << K << " = " << escapeTomlString(V) << "\n";
        }
        return atomicWriteText(SettingsPath, Out.str(), "settings.toml");
    }

    std::expected<std::optional<std::string>, core::Diagnostic> ToolchainRegistry::getDefault() const
    {
        const fs::path SettingsPath = toFsPath(InkHomeDir) / "settings.toml";
        std::error_code Ec;
        if (!fs::is_regular_file(SettingsPath, Ec))
        {
            return std::nullopt;
        }
        auto TextRes = readFileText(SettingsPath, "settings.toml");
        if (!TextRes)
        {
            return std::unexpected(std::move(TextRes.error()));
        }
        const auto Kvs = parseSimpleKeyValueToml(*TextRes);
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
        const std::string NormDir = normalizeDirKey(Directory);
        const fs::path OverridesPath = toFsPath(InkHomeDir) / "overrides.toml";
        std::map<std::string, std::string> Kvs;
        std::error_code Ec;
        if (fs::is_regular_file(OverridesPath, Ec))
        {
            auto TextRes = readFileText(OverridesPath, "overrides.toml");
            if (!TextRes)
            {
                return std::unexpected(std::move(TextRes.error()));
            }
            Kvs = parseSimpleKeyValueToml(*TextRes);
        }
        Kvs[NormDir] = std::string(ToolchainName);
        std::ostringstream Out;
        Out << "[overrides]\n";
        for (const auto& [Dir, Tc] : Kvs)
        {
            Out << escapeTomlString(Dir) << " = " << escapeTomlString(Tc) << "\n";
        }
        return atomicWriteText(OverridesPath, Out.str(), "overrides.toml");
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::removeDirectoryOverride(std::string_view Directory)
    {
        const std::string NormDir = normalizeDirKey(Directory);
        const fs::path OverridesPath = toFsPath(InkHomeDir) / "overrides.toml";
        std::error_code Ec;
        if (!fs::is_regular_file(OverridesPath, Ec))
        {
            return {};
        }
        auto TextRes = readFileText(OverridesPath, "overrides.toml");
        if (!TextRes)
        {
            return std::unexpected(std::move(TextRes.error()));
        }
        auto Kvs = parseSimpleKeyValueToml(*TextRes);
        Kvs.erase(NormDir);
        std::ostringstream Out;
        Out << "[overrides]\n";
        for (const auto& [Dir, Tc] : Kvs)
        {
            Out << escapeTomlString(Dir) << " = " << escapeTomlString(Tc) << "\n";
        }
        return atomicWriteText(OverridesPath, Out.str(), "overrides.toml");
    }

    std::expected<std::vector<std::pair<std::string, std::string>>, core::Diagnostic> ToolchainRegistry::listDirectoryOverrides() const
    {
        std::vector<std::pair<std::string, std::string>> Out;
        const fs::path OverridesPath = toFsPath(InkHomeDir) / "overrides.toml";
        std::error_code Ec;
        if (!fs::is_regular_file(OverridesPath, Ec))
        {
            return Out;
        }
        auto TextRes = readFileText(OverridesPath, "overrides.toml");
        if (!TextRes)
        {
            return std::unexpected(std::move(TextRes.error()));
        }
        for (const auto& [Dir, Tc] : parseSimpleKeyValueToml(*TextRes))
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
        const fs::path Src = toFsPath(SourceDir);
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

        const fs::path TargetDir = toFsPath(toolchainInstallDir(ToolchainName));
        const fs::path StagedDir = TargetDir.parent_path() / (".staging-" + std::string(ToolchainName));
        fs::remove_all(StagedDir, Ec);
        fs::create_directories(StagedDir / "bin", Ec);
        fs::create_directories(StagedDir / "lib" / "ink" / "sysroot", Ec);
        fs::create_directories(StagedDir / "share" / "ink" / "debug", Ec);

        fs::copy(Src, StagedDir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, Ec);
        if (Ec)
        {
            fs::remove_all(StagedDir, Ec);
            return std::unexpected(makeMgrErr(ToolchainName, "failed staging toolchain files: " + Ec.message()));
        }

        if (fs::exists(TargetDir, Ec))
        {
            fs::remove_all(TargetDir, Ec);
        }
        fs::rename(StagedDir, TargetDir, Ec);
        if (Ec)
        {
            fs::remove_all(StagedDir, Ec);
            return std::unexpected(makeMgrErr(ToolchainName, "failed committing installed toolchain: " + Ec.message()));
        }
        return {};
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::uninstallToolchain(std::string_view ToolchainName)
    {
        const fs::path TargetDir = toFsPath(toolchainInstallDir(ToolchainName));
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
            return std::unexpected(makeMgrErr(ComponentName, "unknown optional component '" + std::string(ComponentName) + "' (expected ink-lsp, ink-fmt, ink-lint, ink-doc, or ink-ffi)"));
        }
        const fs::path TcDir = toFsPath(toolchainInstallDir(ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TcDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        const fs::path CompDir = TcDir / "components";
        fs::create_directories(CompDir, Ec);
        if (SourceBinaryPath.has_value() && !SourceBinaryPath->empty())
        {
            const fs::path BinDest = TcDir / "bin" / executableFileName(ComponentName);
            fs::create_directories(BinDest.parent_path(), Ec);
            fs::copy_file(toFsPath(*SourceBinaryPath), BinDest, fs::copy_options::overwrite_existing, Ec);
            if (Ec)
            {
                return std::unexpected(makeMgrErr(ComponentName, "failed copying component binary: " + Ec.message()));
            }
        }
        return atomicWriteText(CompDir / std::string(ComponentName), "installed = true\n", ComponentName);
    }

    std::expected<void, core::Diagnostic> ToolchainRegistry::removeComponent(std::string_view ToolchainName, std::string_view ComponentName)
    {
        if (!isKnownOptionalComponent(ComponentName))
        {
            return std::unexpected(makeMgrErr(ComponentName, "unknown optional component '" + std::string(ComponentName) + "'"));
        }
        const fs::path TcDir = toFsPath(toolchainInstallDir(ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TcDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        fs::remove(TcDir / "components" / std::string(ComponentName), Ec);
        fs::remove(TcDir / "bin" / executableFileName(ComponentName), Ec);
        return {};
    }

    std::expected<std::vector<std::string>, core::Diagnostic> ToolchainRegistry::listComponents(std::string_view ToolchainName) const
    {
        const fs::path TcDir = toFsPath(toolchainInstallDir(ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TcDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        std::vector<std::string> Out;
        const fs::path BinDir = TcDir / "bin";
        for (const std::string_view Comp : {"ink-doc", "ink-ffi", "ink-fmt", "ink-lint", "ink-lsp"})
        {
            if (fs::is_regular_file(BinDir / executableFileName(Comp), Ec) || fs::is_regular_file(TcDir / "components" / std::string(Comp), Ec))
            {
                Out.emplace_back(Comp);
            }
        }
        return Out;
    }
} // namespace ink::toolchain::manager
