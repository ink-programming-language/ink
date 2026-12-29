#include "ink/toolchain/manager/sysroot_installer.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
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

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace ink::toolchain::manager
{
    namespace
    {
        namespace fs = std::filesystem;

        std::atomic<std::uint64_t> GenNonce{1U};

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

        core::Diagnostic makeMgrErr(std::string_view Context, std::string_view Desc)
        {
            return core::makeDiagnostic<core::DiagnosticKind::ToolManagerOperationFailed>({}, std::string(Context), std::string(Desc));
        }

        // Cross-process exclusive write lock for target sysroot generation transitions.
        struct ScopedWriteLock
        {
#if defined(_WIN32)
                HANDLE Handle = INVALID_HANDLE_VALUE;
#else
                int Fd = -1;
#endif
                bool acquire(const fs::path& LockPath)
                {
                    std::error_code Ec;
                    fs::create_directories(LockPath.parent_path(), Ec);
#if defined(_WIN32)
                    Handle = CreateFileW(LockPath.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (Handle == INVALID_HANDLE_VALUE)
                    {
                        return false;
                    }
                    OVERLAPPED Ov{};
                    if (!LockFileEx(Handle, LOCKFILE_EXCLUSIVE_LOCK, 0, MAXDWORD, MAXDWORD, &Ov))
                    {
                        CloseHandle(Handle);
                        Handle = INVALID_HANDLE_VALUE;
                        return false;
                    }
                    return true;
#else
                    Fd = ::open(LockPath.c_str(), O_CREAT | O_RDWR, 0644);
                    if (Fd < 0)
                    {
                        return false;
                    }
                    if (::flock(Fd, LOCK_EX) != 0)
                    {
                        ::close(Fd);
                        Fd = -1;
                        return false;
                    }
                    return true;
#endif
                }

                ~ScopedWriteLock()
                {
#if defined(_WIN32)
                    if (Handle != INVALID_HANDLE_VALUE)
                    {
                        OVERLAPPED Ov{};
                        UnlockFileEx(Handle, 0, MAXDWORD, MAXDWORD, &Ov);
                        CloseHandle(Handle);
                    }
#else
                    if (Fd >= 0)
                    {
                        ::flock(Fd, LOCK_UN);
                        ::close(Fd);
                    }
#endif
                }
        };

        std::expected<std::array<std::uint8_t, 32>, core::Diagnostic> computeSourceDigest(const fs::path& SourcePath, std::string_view Context)
        {
            std::error_code Ec;
            if (fs::is_regular_file(SourcePath, Ec))
            {
                std::ifstream In(SourcePath, std::ios::binary);
                if (!In.is_open())
                {
                    return std::unexpected(makeMgrErr(Context, "unable to open sysroot archive '" + toUtf8Path(SourcePath) + "'"));
                }
                const std::string Bytes((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
                return core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Bytes.data()), Bytes.size()));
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
                std::ifstream In(SourcePath / toFsPath(Rel), std::ios::binary);
                const std::string Bytes((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
                Hasher.update(Bytes);
                Hasher.update(Sep);
            }
            return Hasher.finalize();
        }

        bool atomicWriteString(const fs::path& Target, std::string_view Text)
        {
            std::error_code Ec;
            fs::create_directories(Target.parent_path(), Ec);
            const fs::path Tmp = Target.string() + ".tmp";
            {
                std::ofstream Out(Tmp, std::ios::binary | std::ios::trunc);
                if (!Out.is_open())
                {
                    return false;
                }
                Out.write(Text.data(), static_cast<std::streamsize>(Text.size()));
                Out.flush();
                if (!Out.good())
                {
                    return false;
                }
            }
#if defined(_WIN32)
            return MoveFileExW(Tmp.c_str(), Target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
            fs::rename(Tmp, Target, Ec);
            return !Ec;
#endif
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
                if (Entry.is_regular_file())
                {
                    return true;
                }
            }
            return false;
        }
    } // namespace

    struct SysrootGenerationLease::State
    {
            std::string GenDir;
            std::string GenId;
            fs::path LeaseFile;
            bool Active = false;
    };

    SysrootGenerationLease::~SysrootGenerationLease()
    {
        release();
    }

    SysrootGenerationLease::SysrootGenerationLease(SysrootGenerationLease&& Other) noexcept = default;
    SysrootGenerationLease& SysrootGenerationLease::operator=(SysrootGenerationLease&& Other) noexcept = default;

    std::expected<SysrootGenerationLease, core::Diagnostic> SysrootGenerationLease::acquire(const ToolchainRegistry& Registry, std::string_view ToolchainName, std::string_view TargetTriple)
    {
        const fs::path TargetDir = toFsPath(Registry.toolchainInstallDir(ToolchainName)) / "lib" / "ink" / "sysroot" / toFsPath(TargetTriple);
        ScopedWriteLock Lock;
        if (!Lock.acquire(TargetDir / ".sysroot.lock"))
        {
            return std::unexpected(makeMgrErr(TargetTriple, "failed acquiring sysroot lock"));
        }
        const fs::path CurPtr = TargetDir / "current.generation";
        std::ifstream In(CurPtr, std::ios::binary);
        if (!In.is_open())
        {
            return std::unexpected(makeMgrErr(TargetTriple, "target sysroot '" + std::string(TargetTriple) + "' is not installed for toolchain '" + std::string(ToolchainName) + "'"));
        }
        std::string GenId;
        std::getline(In, GenId);
        while (!GenId.empty() && (GenId.back() == '\r' || GenId.back() == '\n' || GenId.back() == ' '))
        {
            GenId.pop_back();
        }
        const fs::path GenDir = TargetDir / ".generations" / toFsPath(GenId);
        std::error_code Ec;
        if (GenId.empty() || !fs::is_directory(GenDir, Ec))
        {
            return std::unexpected(makeMgrErr(TargetTriple, "active sysroot generation directory '" + GenId + "' is missing"));
        }
        const fs::path LeasesDir = GenDir / ".leases";
        fs::create_directories(LeasesDir, Ec);
        const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const fs::path LeaseFile = LeasesDir / ("lease_" + std::to_string(Stamp) + "_" + std::to_string(GenNonce.fetch_add(1U)) + ".lock");
        {
            std::ofstream Out(LeaseFile, std::ios::binary | std::ios::trunc);
            Out << GenId << "\n";
        }
        SysrootGenerationLease Lease;
        Lease.Impl = std::make_unique<State>(State{toUtf8Path(GenDir), std::move(GenId), LeaseFile, true});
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
        const fs::path TcDir = toFsPath(Registry.toolchainInstallDir(ToolchainName));
        std::error_code Ec;
        if (!fs::is_directory(TcDir, Ec))
        {
            return std::unexpected(makeMgrErr(ToolchainName, "toolchain '" + std::string(ToolchainName) + "' is not installed"));
        }

        // Verify SHA-256 BEFORE staging or touching the active sysroot generation!
        const fs::path SrcPath = toFsPath(ArchivePathOrDir);
        auto ActualDigest = computeSourceDigest(SrcPath, TargetTriple);
        if (!ActualDigest)
        {
            return std::unexpected(std::move(ActualDigest.error()));
        }
        if (!std::equal(ActualDigest->begin(), ActualDigest->end(), ExpectedSha256.begin()))
        {
            return std::unexpected(makeMgrErr(TargetTriple, "sysroot SHA-256 verification failed: expected " + core::toLowerHex(ExpectedSha256) + ", got " + core::toLowerHex(*ActualDigest)));
        }

        const fs::path TargetDir = TcDir / "lib" / "ink" / "sysroot" / toFsPath(TargetTriple);
        const std::string GenId = "gen_" + core::toLowerHex(*ActualDigest).substr(0U, 16U) + "_" + std::to_string(GenNonce.fetch_add(1U));
        const fs::path GenDir = TargetDir / ".generations" / toFsPath(GenId);

        fs::create_directories(GenDir, Ec);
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

        // Atomically switch the active generation selection under cross-process write lock.
        ScopedWriteLock Lock;
        if (!Lock.acquire(TargetDir / ".sysroot.lock"))
        {
            fs::remove_all(GenDir, Ec);
            return std::unexpected(makeMgrErr(TargetTriple, "failed acquiring sysroot write lock"));
        }
        if (!atomicWriteString(TargetDir / "current.generation", GenId + "\n"))
        {
            fs::remove_all(GenDir, Ec);
            return std::unexpected(makeMgrErr(TargetTriple, "failed writing active sysroot generation selector"));
        }

        // Mirror top-level relative paths from the newly committed generation for legacy direct SysrootLocator readers.
        for (const auto& Entry : fs::directory_iterator(GenDir, Ec))
        {
            const std::string Name = toUtf8Path(Entry.path().filename());
            if (Name.empty() || Name.front() == '.')
            {
                continue;
            }
            const fs::path Dest = TargetDir / Entry.path().filename();
            if (Entry.is_directory())
            {
                fs::copy(Entry.path(), Dest, fs::copy_options::recursive | fs::copy_options::overwrite_existing, Ec);
            }
            else if (Entry.is_regular_file())
            {
                fs::copy_file(Entry.path(), Dest, fs::copy_options::overwrite_existing, Ec);
            }
        }
        return {};
    }

    std::expected<void, core::Diagnostic> SysrootInstaller::removeTargetSysroot(std::string_view ToolchainName, std::string_view TargetTriple)
    {
        const fs::path TargetDir = toFsPath(Registry.toolchainInstallDir(ToolchainName)) / "lib" / "ink" / "sysroot" / toFsPath(TargetTriple);
        std::error_code Ec;
        if (!fs::is_directory(TargetDir, Ec))
        {
            return std::unexpected(makeMgrErr(TargetTriple, "target sysroot '" + std::string(TargetTriple) + "' is not installed"));
        }
        ScopedWriteLock Lock;
        if (!Lock.acquire(TargetDir / ".sysroot.lock"))
        {
            return std::unexpected(makeMgrErr(TargetTriple, "failed acquiring sysroot write lock"));
        }
        // Revoke active selection first so new readers cannot enter removed target.
        fs::remove(TargetDir / "current.generation", Ec);

        // Remove unreferenced generations, preserving any generation still pinned by an active reader lease!
        const fs::path GensRoot = TargetDir / ".generations";
        bool AnyPinned = false;
        if (fs::is_directory(GensRoot, Ec))
        {
            for (const auto& Entry : fs::directory_iterator(GensRoot, Ec))
            {
                if (!Entry.is_directory())
                {
                    continue;
                }
                if (hasActiveLeaseInDir(Entry.path()))
                {
                    AnyPinned = true;
                }
                else
                {
                    fs::remove_all(Entry.path(), Ec);
                }
            }
        }
        // Clean top-level mirrored files.
        for (const auto& Entry : fs::directory_iterator(TargetDir, Ec))
        {
            const std::string Name = toUtf8Path(Entry.path().filename());
            if (Name == ".generations" || Name == ".sysroot.lock")
            {
                continue;
            }
            fs::remove_all(Entry.path(), Ec);
        }
        static_cast<void>(AnyPinned);
        return {};
    }

    std::expected<std::vector<std::string>, core::Diagnostic> SysrootInstaller::listInstalledTargets(std::string_view ToolchainName) const
    {
        const fs::path TcDir = toFsPath(Registry.toolchainInstallDir(ToolchainName));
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
        const fs::path TargetDir = toFsPath(Registry.toolchainInstallDir(ToolchainName)) / "lib" / "ink" / "sysroot" / toFsPath(TargetTriple);
        std::error_code Ec;
        if (!fs::is_directory(TargetDir, Ec))
        {
            return 0U;
        }
        ScopedWriteLock Lock;
        if (!Lock.acquire(TargetDir / ".sysroot.lock"))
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
