#include "paths.h"
#include "ink/toolchain/manager/sysroot_installer.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/ascii.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/file_lock.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/subprocess.h"
#include "ink/toolchain/formats/json_mini.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::manager
{
    namespace
    {
        namespace fs = std::filesystem;

        std::atomic<std::uint64_t> GenNonce{1U};

        std::expected<std::array<std::uint8_t, 32>, core::Diagnostic> computeSourceDigest(const fs::path& SourcePath, std::string_view Context)
        {
            std::error_code Ec;
            if (fs::is_regular_file(SourcePath, Ec))
            {
                auto Digest = core::sha256File(SourcePath);
                if (!Digest)
                {
                    return std::unexpected(makeMgrErr(Context, "unable to read sysroot archive '" + toUtf8Path(SourcePath) + "': " + Digest.error().message()));
                }
                return *Digest;
            }
            if (!fs::is_directory(SourcePath, Ec))
            {
                return std::unexpected(makeMgrErr(Context, "sysroot source does not exist: '" + toUtf8Path(SourcePath) + "'"));
            }
            // Deterministic directory digest sorted by relative UTF-8 path (matches ink.lock/delivery hashing).
            std::vector<std::string> RelFiles;
            for (const auto& Entry : fs::recursive_directory_iterator(SourcePath, Ec))
            {
                if (Ec || !Entry.is_regular_file())
                {
                    continue;
                }
                const fs::path Rel = fs::relative(Entry.path(), SourcePath, Ec);
                if (!Ec)
                {
                    RelFiles.push_back(toUtf8Path(Rel));
                }
            }
            std::sort(RelFiles.begin(), RelFiles.end());
            core::Sha256Hasher Hasher;
            const std::string_view Sep("\0", 1U);
            for (const std::string& Rel : RelFiles)
            {
                Hasher.update(Rel);
                Hasher.update(Sep);
                INK_TRY_ASSIGN(const auto File, managerPath(Rel));
                auto Bytes = core::readFileBytes(SourcePath / File);
                if (!Bytes)
                {
                    return std::unexpected(makeMgrErr(Context, "unable to read sysroot file '" + Rel + "': " + Bytes.error().message()));
                }
                Hasher.update(*Bytes);
                Hasher.update(Sep);
            }
            return Hasher.finalize();
        }

        bool hasActiveLeaseInDir(const fs::path& GenDir)
        {
            const fs::path LeasesDir = GenDir / ".leases";
            std::error_code Ec;
            if (!fs::is_directory(LeasesDir, Ec))
            {
                return false;
            }
            for (const auto& Entry : fs::directory_iterator(LeasesDir, Ec))
            {
                if (!Entry.is_regular_file())
                {
                    continue;
                }
                auto Probe = core::ScopedFileLock::tryAcquireExclusive(Entry.path(), false);
                if (!Probe)
                {
                    if (Probe.error() == std::errc::no_such_file_or_directory)
                    {
                        continue;
                    }
                    return true;
                }
                if (!Probe->has_value())
                {
                    // Another live process (or active in-process reader handle) still holds the OS lock.
                    return true;
                }
                // Lock acquired: previous lease owner exited or crashed without removing the stale lease file.
                Probe->reset();
                std::error_code RemoveEc;
                fs::remove(Entry.path(), RemoveEc);
            }
            return false;
        }

        std::expected<fs::path, core::Diagnostic> resolveManifestSafeRelPath(const fs::path& GenDir, std::string_view Rel, std::string_view Context)
        {
            if (Rel.empty() || Rel.front() == '/' || Rel.front() == '\\' || Rel.find(':') != std::string_view::npos)
            {
                return std::unexpected(makeMgrErr(Context, "invalid delivery_manifest.json relative path '" + std::string(Rel) + "'"));
            }
            INK_TRY_ASSIGN(const auto ParsedRel, managerPath(Rel));
            if (ParsedRel.is_absolute())
            {
                return std::unexpected(makeMgrErr(Context, "absolute path forbidden in delivery_manifest.json: '" + std::string(Rel) + "'"));
            }
            for (const auto& Part : ParsedRel)
            {
                if (Part == "..")
                {
                    return std::unexpected(makeMgrErr(Context, "path traversal forbidden in delivery_manifest.json: '" + std::string(Rel) + "'"));
                }
            }
            return GenDir / ParsedRel;
        }

        std::expected<void, core::Diagnostic> verifyManifestFileEntry(const fs::path& GenDir, std::string_view RelPath, std::string_view ExpectedShaHex, std::string_view Context)
        {
            INK_TRY_ASSIGN(const auto FullPath, resolveManifestSafeRelPath(GenDir, RelPath, Context));
            std::error_code Ec;
            if (!fs::is_regular_file(FullPath, Ec) || Ec)
            {
                return std::unexpected(makeMgrErr(Context, "delivery_manifest.json entry missing file '" + std::string(RelPath) + "'"));
            }
            if (ExpectedShaHex.size() != 64U)
            {
                return std::unexpected(makeMgrErr(Context, "delivery_manifest.json entry '" + std::string(RelPath) + "' has invalid SHA-256 hex"));
            }
            const auto Actual = core::sha256File(FullPath);
            if (!Actual)
            {
                return std::unexpected(makeMgrErr(Context, "unable to hash sysroot file '" + std::string(RelPath) + "': " + Actual.error().message()));
            }
            const std::string ActualHex = core::toLowerHex(*Actual);
            if (ActualHex != core::asciiToLower(ExpectedShaHex))
            {
                return std::unexpected(makeMgrErr(Context, "delivery_manifest.json SHA-256 mismatch for '" + std::string(RelPath) + "'"));
            }
            return {};
        }

        std::expected<void, core::Diagnostic> verifyUnpackedDeliveryManifest(const fs::path& GenDir, std::string_view TargetTriple)
        {
            const fs::path ManifestPath = GenDir / "delivery_manifest.json";
            std::error_code Ec;
            if (!fs::exists(ManifestPath, Ec))
            {
                return {};
            }
            auto RawText = core::readFileText(ManifestPath);
            if (!RawText)
            {
                return std::unexpected(makeMgrErr(TargetTriple, "unable to read delivery_manifest.json: " + RawText.error().message()));
            }
            auto Parsed = formats::parseJson(*RawText);
            if (!Parsed || !Parsed->isObject())
            {
                return std::unexpected(makeMgrErr(TargetTriple, "invalid JSON in delivery_manifest.json"));
            }
            const auto& Root = *Parsed->asObject();
            const auto* SchemaVerVal = formats::findKey(Root, "schemaVersion");
            const auto* SchemaVer = SchemaVerVal != nullptr ? SchemaVerVal->asInt() : nullptr;
            if (SchemaVer == nullptr || *SchemaVer != 1)
            {
                return std::unexpected(makeMgrErr(TargetTriple, "unsupported schemaVersion in delivery_manifest.json"));
            }
            const std::string ManifestTarget = formats::getStringOr(Root, "target");
            if (!ManifestTarget.empty() && ManifestTarget != TargetTriple)
            {
                return std::unexpected(makeMgrErr(TargetTriple, "delivery_manifest.json target '" + ManifestTarget + "' does not match requested target '" + std::string(TargetTriple) + "'"));
            }
            if (const auto* RtVal = formats::findKey(Root, "runtime"); RtVal != nullptr)
            {
                const auto* RtObj = RtVal->asObject();
                if (RtObj == nullptr)
                {
                    return std::unexpected(makeMgrErr(TargetTriple, "invalid runtime entry in delivery_manifest.json"));
                }
                INK_TRY(verifyManifestFileEntry(GenDir, formats::getStringOr(*RtObj, "path"), formats::getStringOr(*RtObj, "sha256"), TargetTriple));
            }
            if (const auto* SupVal = formats::findKey(Root, "supportLibraries"); SupVal != nullptr)
            {
                const auto* SupArr = SupVal->asArray();
                if (SupArr == nullptr)
                {
                    return std::unexpected(makeMgrErr(TargetTriple, "invalid supportLibraries array in delivery_manifest.json"));
                }
                for (const auto& Elem : *SupArr)
                {
                    const auto* Obj = Elem.asObject();
                    if (Obj == nullptr)
                    {
                        return std::unexpected(makeMgrErr(TargetTriple, "invalid supportLibraries item in delivery_manifest.json"));
                    }
                    INK_TRY(verifyManifestFileEntry(GenDir, formats::getStringOr(*Obj, "path"), formats::getStringOr(*Obj, "sha256"), TargetTriple));
                }
            }
            if (const auto* PkgsVal = formats::findKey(Root, "packages"); PkgsVal != nullptr)
            {
                const auto* PkgsArr = PkgsVal->asArray();
                if (PkgsArr == nullptr)
                {
                    return std::unexpected(makeMgrErr(TargetTriple, "invalid packages array in delivery_manifest.json"));
                }
                for (const auto& Elem : *PkgsArr)
                {
                    const auto* Obj = Elem.asObject();
                    if (Obj == nullptr)
                    {
                        return std::unexpected(makeMgrErr(TargetTriple, "invalid package item in delivery_manifest.json"));
                    }
                    INK_TRY(verifyManifestFileEntry(GenDir, formats::getStringOr(*Obj, "metaPath"), formats::getStringOr(*Obj, "metaSha256"), TargetTriple));
                    if (const auto* CompsVal = formats::findKey(*Obj, "companions"); CompsVal != nullptr)
                    {
                        const auto* CompsArr = CompsVal->asArray();
                        if (CompsArr == nullptr)
                        {
                            return std::unexpected(makeMgrErr(TargetTriple, "invalid companions array in delivery_manifest.json"));
                        }
                        for (const auto& CompElem : *CompsArr)
                        {
                            const auto* CompObj = CompElem.asObject();
                            if (CompObj == nullptr)
                            {
                                return std::unexpected(makeMgrErr(TargetTriple, "invalid companion item in delivery_manifest.json"));
                            }
                            INK_TRY(verifyManifestFileEntry(GenDir, formats::getStringOr(*CompObj, "path"), formats::getStringOr(*CompObj, "sha256"), TargetTriple));
                        }
                    }
                }
            }
            return {};
        }

        std::expected<void, core::Diagnostic> unpackArchiveToDirectory(const fs::path& ArchivePath, const fs::path& DestDir, std::string_view TargetTriple)
        {
            core::SubprocessOptions Opts;
            Opts.Executable = core::validatedPath("tar");
            Opts.Args = {"-xf", toUtf8Path(ArchivePath), "-C", toUtf8Path(DestDir)};
            Opts.ResolveInPath = true;
            Opts.CaptureStdout = true;
            Opts.MergeStderrIntoStdout = true;
            Opts.NoWindow = true;
            const auto Res = core::runSubprocess(Opts);
            if (Res.SpawnFailed || Res.ExitCode != 0)
            {
                std::string Detail = Res.ErrorMessage.empty() ? Res.Stdout : Res.ErrorMessage;
                return std::unexpected(makeMgrErr(TargetTriple, "failed unpacking sysroot archive '" + toUtf8Path(ArchivePath) + "'" + (Detail.empty() ? "" : ": " + Detail)));
            }
            return {};
        }
    } // namespace

    SysrootGenerationLease::SysrootGenerationLease(core::SysrootGenerationLease Inner) noexcept
        : Inner(std::move(Inner))
    {
    }

    SysrootGenerationLease::~SysrootGenerationLease() = default;

    SysrootGenerationLease::SysrootGenerationLease(SysrootGenerationLease&& Other) noexcept = default;
    SysrootGenerationLease& SysrootGenerationLease::operator=(SysrootGenerationLease&& Other) noexcept = default;

    std::expected<SysrootGenerationLease, core::Diagnostic> SysrootGenerationLease::acquire(const ToolchainRegistry& Registry, std::string_view ToolchainName, std::string_view TargetTriple)
    {
        INK_TRY_ASSIGN(const auto TargetDir, sysrootDirectory(Registry, ToolchainName, TargetTriple));
        return acquireForDirectory(TargetDir);
    }

    std::expected<SysrootGenerationLease, core::Diagnostic> SysrootGenerationLease::acquireForDirectory(const fs::path& TargetDir)
    {
        auto Acquired = core::SysrootGenerationLease::acquireForDirectory(TargetDir);
        if (!Acquired)
        {
            return std::unexpected(std::move(Acquired.error()));
        }
        return SysrootGenerationLease(std::move(*Acquired));
    }

    std::string_view SysrootGenerationLease::generationDir() const noexcept
    {
        return Inner.generationDir();
    }

    std::string_view SysrootGenerationLease::generationId() const noexcept
    {
        return Inner.generationId();
    }

    bool SysrootGenerationLease::isActive() const noexcept
    {
        return Inner.isActive();
    }

    void SysrootGenerationLease::release() noexcept
    {
        Inner.release();
    }

    SysrootInstaller::SysrootInstaller(ToolchainRegistry& Registry)
        : Registry(Registry)
    {
    }

    std::expected<void, core::Diagnostic> SysrootInstaller::installTargetSysroot(std::string_view ToolchainName, std::string_view TargetTriple, std::string_view ArchivePathOrDir, std::span<const std::uint8_t, 32> ExpectedSha256)
    {
        if (ToolchainName.empty() || TargetTriple.empty() || ArchivePathOrDir.empty())
        {
            return std::unexpected(makeMgrErr(TargetTriple, "toolchain name, target triple, and source path are required"));
        }
        INK_TRY_ASSIGN(const auto TcDir, installDirectory(Registry, ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TcDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }

        // Verify SHA-256 BEFORE staging or touching the active sysroot generation!
        INK_TRY_ASSIGN(const auto SrcPath, managerPath(ArchivePathOrDir));
        auto ActualDigest = computeSourceDigest(SrcPath, TargetTriple);
        if (!ActualDigest)
        {
            return std::unexpected(std::move(ActualDigest.error()));
        }
        if (!std::equal(ActualDigest->begin(), ActualDigest->end(), ExpectedSha256.begin()))
        {
            return std::unexpected(makeMgrErr(TargetTriple, "sysroot SHA-256 verification failed: expected " + core::toLowerHex(ExpectedSha256) + ", got " + core::toLowerHex(*ActualDigest)));
        }

        INK_TRY_ASSIGN(const auto TargetDir, sysrootDirectory(Registry, ToolchainName, TargetTriple));
        // GC, installation and reader pinning serialize on the same per-target lock.
        auto Lock = core::ScopedFileLock::acquireExclusive(TargetDir / ".sysroot.lock");
        if (!Lock)
        {
            return std::unexpected(makeMgrErr(TargetTriple, "failed acquiring sysroot write lock"));
        }
        const auto Generations = TargetDir / ".generations";
        fs::create_directories(Generations, Ec);
        const std::string Prefix = "gen_" + core::toLowerHex(*ActualDigest).substr(0U, 16U) + "_";
        std::string GenId;
        fs::path GenDir;
        do
        {
            GenId = Prefix + std::to_string(GenNonce.fetch_add(1U));
            GenDir = Generations / core::validatedPath(GenId);
        } while (!fs::create_directory(GenDir, Ec) && !Ec);
        if (Ec)
        {
            return std::unexpected(makeMgrErr(TargetTriple, "failed creating generation staging directory: " + Ec.message()));
        }

        if (fs::is_directory(SrcPath, Ec))
        {
            fs::copy(SrcPath, GenDir, fs::copy_options::recursive | fs::copy_options::overwrite_existing, Ec);
            if (Ec)
            {
                fs::remove_all(GenDir, Ec);
                return std::unexpected(makeMgrErr(TargetTriple, "failed unpacking sysroot files: " + Ec.message()));
            }
        }
        else
        {
            if (auto Unpacked = unpackArchiveToDirectory(SrcPath, GenDir, TargetTriple); !Unpacked)
            {
                fs::remove_all(GenDir, Ec);
                return std::unexpected(std::move(Unpacked.error()));
            }
        }

        if (auto ManifestOk = verifyUnpackedDeliveryManifest(GenDir, TargetTriple); !ManifestOk)
        {
            fs::remove_all(GenDir, Ec);
            return std::unexpected(std::move(ManifestOk.error()));
        }

        if (const auto Published = atomicWriteText(TargetDir / "current.generation", GenId + "\n", TargetTriple); !Published)
        {
            fs::remove_all(GenDir, Ec);
            return std::unexpected(Published.error());
        }

        return {};
    }

    std::expected<void, core::Diagnostic> SysrootInstaller::removeTargetSysroot(std::string_view ToolchainName, std::string_view TargetTriple)
    {
        INK_TRY_ASSIGN(const auto TargetDir, sysrootDirectory(Registry, ToolchainName, TargetTriple));
        std::error_code Ec;
        if (!fs::is_directory(TargetDir, Ec))
        {
            return std::unexpected(makeMgrErr(TargetTriple, "target sysroot '" + std::string(TargetTriple) + "' is not installed"));
        }
        auto Lock = core::ScopedFileLock::acquireExclusive(TargetDir / ".sysroot.lock");
        if (!Lock)
        {
            return std::unexpected(makeMgrErr(TargetTriple, "failed acquiring sysroot write lock"));
        }
        // Revoke active selection first so new readers cannot enter removed target.
        if (!fs::remove(TargetDir / "current.generation", Ec))
        {
            return std::unexpected(makeMgrErr(TargetTriple, "failed revoking active sysroot generation"));
        }

        // Remove unreferenced generations, preserving any generation still pinned by an active reader lease!
        const fs::path GensRoot = TargetDir / ".generations";
        if (fs::is_directory(GensRoot, Ec))
        {
            for (const auto& Entry : fs::directory_iterator(GensRoot, Ec))
            {
                if (!Entry.is_directory())
                {
                    continue;
                }
                if (!hasActiveLeaseInDir(Entry.path()))
                {
                    fs::remove_all(Entry.path(), Ec);
                }
            }
        }
        return {};
    }

    std::expected<std::vector<std::string>, core::Diagnostic> SysrootInstaller::listInstalledTargets(std::string_view ToolchainName) const
    {
        INK_TRY_ASSIGN(const auto TcDir, installDirectory(Registry, ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TcDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }
        return collectInstalledTargetTriples(TcDir, false);
    }

    std::expected<std::size_t, core::Diagnostic> SysrootInstaller::gcUnreferencedGenerations(std::string_view ToolchainName, std::string_view TargetTriple)
    {
        INK_TRY_ASSIGN(const auto TargetDir, sysrootDirectory(Registry, ToolchainName, TargetTriple));
        std::error_code Ec;
        if (!fs::is_directory(TargetDir, Ec))
        {
            return 0U;
        }
        auto Lock = core::ScopedFileLock::acquireExclusive(TargetDir / ".sysroot.lock");
        if (!Lock)
        {
            return std::unexpected(makeMgrErr(TargetTriple, "failed acquiring sysroot write lock"));
        }
        std::string ActiveGen;
        if (std::ifstream In(TargetDir / "current.generation", std::ios::binary); In.is_open())
        {
            std::getline(In, ActiveGen);
            while (!ActiveGen.empty() && (ActiveGen.back() == '\r' || ActiveGen.back() == '\n' || ActiveGen.back() == ' '))
            {
                ActiveGen.pop_back();
            }
        }
        std::size_t Removed = 0U;
        const fs::path GensRoot = TargetDir / ".generations";
        if (fs::is_directory(GensRoot, Ec))
        {
            for (const auto& Entry : fs::directory_iterator(GensRoot, Ec))
            {
                if (!Entry.is_directory())
                {
                    continue;
                }
                const std::string Name = toUtf8Path(Entry.path().filename());
                if (Name == ActiveGen || hasActiveLeaseInDir(Entry.path()))
                {
                    continue;
                }
                fs::remove_all(Entry.path(), Ec);
                if (!Ec)
                {
                    ++Removed;
                }
            }
        }
        return Removed;
    }
} // namespace ink::toolchain::manager
