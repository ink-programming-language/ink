#include "paths.h"
#include "ink/toolchain/manager/sysroot_installer.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/file_lock.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"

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
    } // namespace

    struct SysrootGenerationLease::State
    {
            std::string GenDir;
            std::string GenId;
            fs::path LeaseFile;
            core::ScopedFileLock LeaseLock;
            bool Active = false;
    };

    SysrootGenerationLease::~SysrootGenerationLease()
    {
        release();
    }

    SysrootGenerationLease::SysrootGenerationLease(SysrootGenerationLease&& Other) noexcept = default;
    SysrootGenerationLease& SysrootGenerationLease::operator=(SysrootGenerationLease&& Other) noexcept
    {
        if (this != &Other)
        {
            release();
            Impl = std::move(Other.Impl);
        }
        return *this;
    }

    std::expected<SysrootGenerationLease, core::Diagnostic> SysrootGenerationLease::acquire(const ToolchainRegistry& Registry, std::string_view ToolchainName, std::string_view TargetTriple)
    {
        INK_TRY_ASSIGN(const auto TargetDir, sysrootDirectory(Registry, ToolchainName, TargetTriple));
        return acquireForDirectory(TargetDir);
    }

    std::expected<SysrootGenerationLease, core::Diagnostic> SysrootGenerationLease::acquireForDirectory(const fs::path& TargetDir)
    {
        const std::string TargetTriple = toUtf8Path(TargetDir.filename());
        auto Lock = core::ScopedFileLock::acquireExclusive(TargetDir / ".sysroot.lock");
        if (!Lock)
        {
            return std::unexpected(makeMgrErr(TargetTriple, "failed acquiring sysroot lock"));
        }
        const fs::path CurPtr = TargetDir / "current.generation";
        auto CurText = core::readFileText(CurPtr);
        if (!CurText)
        {
            return std::unexpected(makeMgrErr(TargetTriple, "no active target sysroot generation"));
        }
        std::string GenId = *CurText;
        if (const auto Nl = GenId.find('\n'); Nl != std::string::npos)
        {
            GenId.resize(Nl);
        }
        while (!GenId.empty() && (GenId.back() == '\r' || GenId.back() == '\n' || GenId.back() == ' '))
        {
            GenId.pop_back();
        }
        if (!GenId.starts_with("gen_") || GenId.find_first_not_of("0123456789abcdefgn_") != std::string::npos)
        {
            return std::unexpected(makeMgrErr(TargetTriple, "invalid active sysroot generation selector"));
        }
        const fs::path GenDir = TargetDir / ".generations" / core::validatedPath(GenId);
        std::error_code Ec;
        if (GenId.empty() || !fs::is_directory(GenDir, Ec))
        {
            return std::unexpected(makeMgrErr(TargetTriple, "active sysroot generation directory '" + GenId + "' is missing"));
        }
        const fs::path LeasesDir = GenDir / ".leases";
        fs::create_directories(LeasesDir, Ec);
        const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path LeaseFile = LeasesDir / ("lease_" + std::to_string(core::currentProcessId()) + "_" + std::to_string(Stamp) + "_" + std::to_string(GenNonce.fetch_add(1U)) + ".lock");
        auto LeaseLock = core::ScopedFileLock::acquireExclusive(LeaseFile);
        if (!LeaseLock)
        {
            return std::unexpected(makeMgrErr(TargetTriple, "cannot acquire sysroot lease lock"));
        }
        SysrootGenerationLease Lease;
        Lease.Impl = std::make_unique<State>(State{toUtf8Path(GenDir), std::move(GenId), LeaseFile, std::move(*LeaseLock), true});
        return Lease;
    }

    std::string_view SysrootGenerationLease::generationDir() const noexcept
    {
        return Impl != nullptr ? std::string_view(Impl->GenDir) : std::string_view{};
    }

    std::string_view SysrootGenerationLease::generationId() const noexcept
    {
        return Impl != nullptr ? std::string_view(Impl->GenId) : std::string_view{};
    }

    bool SysrootGenerationLease::isActive() const noexcept
    {
        return Impl != nullptr && Impl->Active;
    }

    void SysrootGenerationLease::release() noexcept
    {
        if (Impl != nullptr && Impl->Active)
        {
            Impl->LeaseLock.release();
            std::error_code Ec;
            fs::remove(Impl->LeaseFile, Ec);
            Impl->Active = false;
        }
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
            fs::copy_file(SrcPath, GenDir / SrcPath.filename(), fs::copy_options::overwrite_existing, Ec);
            if (Ec)
            {
                fs::remove_all(GenDir, Ec);
                return std::unexpected(makeMgrErr(TargetTriple, "failed copying sysroot archive: " + Ec.message()));
            }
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
        std::vector<std::string> Out;
        const fs::path SysrootRoot = TcDir / "lib" / "ink" / "sysroot";
        if (fs::is_directory(SysrootRoot, Ec))
        {
            for (const auto& Entry : fs::directory_iterator(SysrootRoot, Ec))
            {
                if (Entry.is_directory() && fs::is_regular_file(Entry.path() / "current.generation", Ec))
                {
                    Out.push_back(toUtf8Path(Entry.path().filename()));
                }
            }
        }
        std::sort(Out.begin(), Out.end());
        return Out;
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
