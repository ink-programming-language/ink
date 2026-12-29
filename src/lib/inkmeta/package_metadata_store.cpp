#include "ink/inkmeta/package_metadata_store.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/hash.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/inkmeta/inkmeta_module_provider.h"
#include "ink/inkmeta/manifest_lite.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "wire_codec.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <set>
#include <unordered_set>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace ink::inkmeta
{
    namespace
    {
        std::atomic<std::uint64_t> LeaseSeq{1U};
        std::atomic<std::uint64_t> PubSeq{1U};

        std::string uuidToHex(std::span<const std::uint8_t, 16> Uuid)
        {
            static constexpr char Hex[] = "0123456789abcdef";
            std::string Out;
            Out.reserve(32U);
            for (const std::uint8_t B : Uuid)
            {
                Out.push_back(Hex[(B >> 4U) & 0x0FU]);
                Out.push_back(Hex[B & 0x0FU]);
            }
            return Out;
        }

        std::array<std::uint8_t, 16> generateRandomUuid()
        {
            std::array<std::uint8_t, 16> Uuid{};
            std::random_device Rd;
            const std::uint64_t Now = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
            const std::uint64_t Seq = PubSeq.fetch_add(1U, std::memory_order_relaxed);
            std::mt19937_64 Gen((static_cast<std::uint64_t>(Rd()) << 32U) ^ static_cast<std::uint64_t>(Rd()) ^ Now ^ (Seq * 0x9E3779B97F4A7C15ULL));
            const std::uint64_t Hi = Gen();
            const std::uint64_t Lo = Gen();
            std::memcpy(Uuid.data(), &Hi, 8U);
            std::memcpy(Uuid.data() + 8U, &Lo, 8U);
            // Set RFC 4122 version 4 and variant bits.
            Uuid[6] = static_cast<std::uint8_t>((Uuid[6] & 0x0FU) | 0x40U);
            Uuid[8] = static_cast<std::uint8_t>((Uuid[8] & 0x3FU) | 0x80U);
            return Uuid;
        }

        std::filesystem::path toFsPath(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text))
            {
                return std::move(*Parsed);
            }
            return std::filesystem::path(std::string(Text));
        }

        std::string pathToUtf8(const std::filesystem::path& Path)
        {
            const auto U8 = Path.u8string();
            return std::string(reinterpret_cast<const char*>(U8.data()), U8.size());
        }

        MetaError makeStoreError(MetaErrorKind Kind, std::string_view ArtifactPath, std::string Message, MetaSectionKind Section = MetaSectionKind::None, std::uint32_t RecordIndex = 0xFFFF'FFFFU, std::uint64_t ByteOffset = 0ULL)
        {
            MetaError Err;
            Err.Kind = Kind;
            Err.ArtifactPath = std::string(ArtifactPath);
            Err.Message = std::move(Message);
            Err.Section = Section;
            Err.RecordIndex = RecordIndex;
            Err.ByteOffset = ByteOffset;
            return Err;
        }

        MetaError makeIoStoreError(MetaIoStage Stage, std::string_view ArtifactPath, std::string Message, std::error_code NativeError = {})
        {
            MetaError Err;
            Err.Kind = MetaErrorKind::Io;
            Err.IoStage = Stage;
            Err.ArtifactPath = std::string(ArtifactPath);
            Err.Message = std::move(Message);
            Err.NativeError = NativeError;
            return Err;
        }

        // Cross-process advisory lock file scoped to a manifest path.
        class PublicationFileLock final
        {
            public:
                PublicationFileLock() = default;
                ~PublicationFileLock()
                {
                    release();
                }

                PublicationFileLock(const PublicationFileLock&) = delete;
                PublicationFileLock& operator=(const PublicationFileLock&) = delete;

                static std::expected<PublicationFileLock, MetaError> acquire(std::string_view ManifestPath)
                {
                    const std::filesystem::path Path = toFsPath(ManifestPath);
                    const std::filesystem::path Parent = Path.has_parent_path() ? Path.parent_path() : std::filesystem::path(".");
                    std::error_code Ec;
                    std::filesystem::create_directories(Parent, Ec);
                    if (Ec)
                    {
                        return std::unexpected(makeIoStoreError(MetaIoStage::AcquirePublicationLock, ManifestPath, "failed to create manifest directory: " + Ec.message(), Ec));
                    }
                    const std::filesystem::path LockPath = Parent / (Path.filename().string() + ".publock");
                    PublicationFileLock Lock;
#if defined(_WIN32)
                    HANDLE Handle = CreateFileW(LockPath.native().c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (Handle == INVALID_HANDLE_VALUE)
                    {
                        const DWORD Err = GetLastError();
                        return std::unexpected(makeIoStoreError(MetaIoStage::AcquirePublicationLock, pathToUtf8(LockPath), "failed to open publication lock file", std::error_code(static_cast<int>(Err), std::system_category())));
                    }
                    OVERLAPPED Ov{};
                    if (!LockFileEx(Handle, LOCKFILE_EXCLUSIVE_LOCK, 0U, MAXDWORD, MAXDWORD, &Ov))
                    {
                        const DWORD Err = GetLastError();
                        CloseHandle(Handle);
                        return std::unexpected(makeIoStoreError(MetaIoStage::AcquirePublicationLock, pathToUtf8(LockPath), "failed to acquire publication file lock", std::error_code(static_cast<int>(Err), std::system_category())));
                    }
                    Lock.Handle = Handle;
#else
                    const int Fd = ::open(LockPath.c_str(), O_RDWR | O_CREAT, 0644);
                    if (Fd < 0)
                    {
                        return std::unexpected(makeIoStoreError(MetaIoStage::AcquirePublicationLock, pathToUtf8(LockPath), "failed to open publication lock file", std::error_code(errno, std::generic_category())));
                    }
                    while (::flock(Fd, LOCK_EX) != 0)
                    {
                        if (errno != EINTR)
                        {
                            const int Saved = errno;
                            ::close(Fd);
                            return std::unexpected(makeIoStoreError(MetaIoStage::AcquirePublicationLock, pathToUtf8(LockPath), "failed to acquire publication file lock", std::error_code(Saved, std::generic_category())));
                        }
                    }
                    Lock.Fd = Fd;
#endif
                    return Lock;
                }

                void release() noexcept
                {
#if defined(_WIN32)
                    if (Handle != INVALID_HANDLE_VALUE)
                    {
                        OVERLAPPED Ov{};
                        UnlockFileEx(Handle, 0U, MAXDWORD, MAXDWORD, &Ov);
                        CloseHandle(Handle);
                        Handle = INVALID_HANDLE_VALUE;
                    }
#else
                    if (Fd >= 0)
                    {
                        ::flock(Fd, LOCK_UN);
                        ::close(Fd);
                        Fd = -1;
                    }
#endif
                }

                PublicationFileLock(PublicationFileLock&& Other) noexcept
                {
#if defined(_WIN32)
                    Handle = Other.Handle;
                    Other.Handle = INVALID_HANDLE_VALUE;
#else
                    Fd = Other.Fd;
                    Other.Fd = -1;
#endif
                }

            private:
#if defined(_WIN32)
                HANDLE Handle = INVALID_HANDLE_VALUE;
#else
                int Fd = -1;
#endif
        };

        PackageManifestSummary convertLiteToSummary(const PackageManifestLite& Lite)
        {
            PackageManifestSummary Out;
            Out.PackageName = Lite.PackageName;
            Out.PackageSemVer = Lite.PackageSemVer;
            Out.BuildUuid = Lite.BuildUuid;
            Out.ToolchainVer = Lite.ToolchainVer;
            Out.SemanticsVer = Lite.SemanticsVer;
            Out.TypeKeyVer = Lite.TypeKeyVer;
            Out.TableAbiVer = Lite.TableAbiVer;
            Out.InkCallAbiVersion = Lite.InkCallAbiVersion;
            Out.Mode = wire::parseBootstrapMode(Lite.BootstrapModeName).value_or(sema::BootstrapMode::Normal);
            Out.Arch = Lite.Arch;
            Out.OS = Lite.OS;
            Out.Backend = Lite.Backend;
            Out.AbiEnvironment = Lite.AbiEnvironment;
            Out.AbiFlags = Lite.AbiFlags;
            Out.PointerBits = Lite.PointerBits;
            Out.CIntBitWidth = Lite.CIntBitWidth;
            Out.SupportsCVariadic = Lite.SupportsCVariadic;
            Out.MaxAlignment = Lite.MaxAlignment;
            Out.Order = Lite.Order;
            Out.PreprocEnvDigest = Lite.PreprocEnvDigest;
            Out.EffectiveFeatures = Lite.EffectiveFeatures;
            Out.ComptimeFileRequest = {Lite.AllowComptimeAbsIo, Lite.AllowComptimeOutsideIo};
            Out.ResourceRootBase = Lite.ResourceRootBase;
            Out.ModuleHeaderRefs = Lite.ModuleHeaderRefs;
            Out.DepPackageRefs = Lite.DepPackageRefs;
            Out.ArtifactRefs = Lite.ArtifactRefs;
            Out.GlobalAllocatorModuleRef = Lite.GlobalAllocatorModuleRef;
            if (Lite.HasGlobalAllocator)
            {
                EntityRef Ref;
                Ref.ModulePath = Lite.GlobalAllocatorModulePath;
                Ref.StableDeclKey = Lite.GlobalAllocatorStableDeclKey;
                Out.GlobalAllocatorDecl = std::move(Ref);
            }
            Out.GlobalAllocatorInstanceRef = Lite.GlobalAllocatorInstanceRef;
            Out.WellKnownItemsRef = Lite.WellKnownItemsRef;
            Out.Coverage.SharedKeys = Lite.CoverageSharedKeys;
            Out.Coverage.StartupHosts = Lite.CoverageStartupHosts;
            return Out;
        }
    } // namespace

    // ---- GenerationLease ----

    struct GenerationLease::State
    {
            std::string Path;
            std::filesystem::path NativePath;
#if defined(_WIN32)
            HANDLE Handle = INVALID_HANDLE_VALUE;
#else
            int Fd = -1;
#endif
            bool Active = false;
    };

    GenerationLease::~GenerationLease()
    {
        release();
    }

    GenerationLease::GenerationLease(GenerationLease&& Other) noexcept = default;
    GenerationLease& GenerationLease::operator=(GenerationLease&& Other) noexcept = default;

    std::expected<std::unique_ptr<GenerationLease>, MetaError> GenerationLease::acquireReadLease(std::string_view ManifestPath, std::span<const std::uint8_t, 16> BuildUuid)
    {
        if (ManifestPath.empty() || ManifestPath == "<memory>")
        {
            auto Lease = std::make_unique<GenerationLease>();
            Lease->Impl = std::make_unique<State>();
            Lease->Impl->Active = true;
            return Lease;
        }
        const std::filesystem::path Manifest = toFsPath(ManifestPath);
        const std::filesystem::path Parent = Manifest.has_parent_path() ? Manifest.parent_path() : std::filesystem::path(".");
        const std::filesystem::path LeaseDir = Parent / ".inkmeta.leases";
        std::error_code Ec;
        std::filesystem::create_directories(LeaseDir, Ec);
        if (Ec)
        {
            return std::unexpected(makeIoStoreError(MetaIoStage::AcquireReadLease, ManifestPath, "failed to create lease directory: " + Ec.message(), Ec));
        }
        const std::uint64_t Seq = LeaseSeq.fetch_add(1U, std::memory_order_relaxed);
#if defined(_WIN32)
        const std::uint64_t Pid = static_cast<std::uint64_t>(GetCurrentProcessId());
#else
        const std::uint64_t Pid = static_cast<std::uint64_t>(::getpid());
#endif
        const std::filesystem::path LeaseFile = LeaseDir / (uuidToHex(BuildUuid) + "." + std::to_string(Pid) + "." + std::to_string(Seq) + ".lease");
        const std::string LeaseUtf8 = pathToUtf8(LeaseFile);

        auto Lease = std::make_unique<GenerationLease>();
        Lease->Impl = std::make_unique<State>();
        Lease->Impl->Path = LeaseUtf8;
        Lease->Impl->NativePath = LeaseFile;

#if defined(_WIN32)
        HANDLE Handle = CreateFileW(LeaseFile.native().c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (Handle == INVALID_HANDLE_VALUE)
        {
            const DWORD Err = GetLastError();
            return std::unexpected(makeIoStoreError(MetaIoStage::AcquireReadLease, LeaseUtf8, "failed to create generation read lease", std::error_code(static_cast<int>(Err), std::system_category())));
        }
        Lease->Impl->Handle = Handle;
#else
        const int Fd = ::open(LeaseFile.c_str(), O_RDWR | O_CREAT | O_EXCL, 0644);
        if (Fd < 0)
        {
            return std::unexpected(makeIoStoreError(MetaIoStage::AcquireReadLease, LeaseUtf8, "failed to create generation read lease", std::error_code(errno, std::generic_category())));
        }
        Lease->Impl->Fd = Fd;
#endif
        Lease->Impl->Active = true;
        return Lease;
    }

    std::string_view GenerationLease::leasePath() const noexcept
    {
        return Impl ? std::string_view(Impl->Path) : std::string_view{};
    }

    bool GenerationLease::isActive() const noexcept
    {
        return Impl != nullptr && Impl->Active;
    }

    void GenerationLease::release() noexcept
    {
        if (!Impl || !Impl->Active)
        {
            return;
        }
#if defined(_WIN32)
        if (Impl->Handle != INVALID_HANDLE_VALUE)
        {
            CloseHandle(Impl->Handle);
            Impl->Handle = INVALID_HANDLE_VALUE;
        }
#else
        if (Impl->Fd >= 0)
        {
            ::close(Impl->Fd);
            Impl->Fd = -1;
        }
        if (!Impl->NativePath.empty())
        {
            std::error_code Ignored;
            std::filesystem::remove(Impl->NativePath, Ignored);
        }
#endif
        Impl->Active = false;
    }

    // ---- PackagePublication ----

    struct PackagePublication::State
    {
            std::string OutputManifestPath;
            std::string CodeArtifactBasePath;
            std::string ReservedCodeArtifactPath;
            std::filesystem::path WriteLeasePath;
            std::array<std::uint8_t, 16> BuildUuid{};
            bool Committed = false;
    };

    std::expected<std::unique_ptr<PackagePublication>, MetaError> PackagePublication::begin(std::string_view OutputInkMetaPath, std::string_view OutputCodeArtifactPath)
    {
        auto Lock = PublicationFileLock::acquire(OutputInkMetaPath);
        if (!Lock)
        {
            return std::unexpected(std::move(Lock.error()));
        }

        const std::filesystem::path ManifestFs = toFsPath(OutputInkMetaPath);
        const std::filesystem::path ManifestDir = ManifestFs.has_parent_path() ? ManifestFs.parent_path() : std::filesystem::path(".");
        const std::filesystem::path LeaseDir = ManifestDir / ".inkmeta.leases";
        std::error_code Ec;
        std::filesystem::create_directories(LeaseDir, Ec);
        if (Ec)
        {
            return std::unexpected(makeIoStoreError(MetaIoStage::ReserveOutput, OutputInkMetaPath, "failed to create publication lease directory: " + Ec.message(), Ec));
        }

        const std::filesystem::path CodeBase = toFsPath(OutputCodeArtifactPath);
        if (!OutputCodeArtifactPath.empty() && CodeBase.has_parent_path())
        {
            std::filesystem::create_directories(CodeBase.parent_path(), Ec);
            if (Ec)
            {
                return std::unexpected(makeIoStoreError(MetaIoStage::ReserveOutput, OutputCodeArtifactPath, "failed to create code artifact directory: " + Ec.message(), Ec));
            }
        }

        for (int Attempt = 0; Attempt < 16; ++Attempt)
        {
            const auto Uuid = generateRandomUuid();
            const std::string UuidHex = uuidToHex(Uuid);
            std::filesystem::path ReservedCode;
            if (!OutputCodeArtifactPath.empty())
            {
                const std::string Stem = CodeBase.stem().string();
                const std::string Ext = CodeBase.extension().string();
                ReservedCode = (CodeBase.has_parent_path() ? CodeBase.parent_path() : std::filesystem::path(".")) / (Stem + "." + UuidHex + Ext);
                if (std::filesystem::exists(ReservedCode, Ec))
                {
                    continue;
                }
            }
            const std::filesystem::path WriteLease = LeaseDir / (UuidHex + ".writing");
            std::ofstream LeaseOut(WriteLease, std::ios::binary | std::ios::trunc);
            if (!LeaseOut.is_open())
            {
                return std::unexpected(makeIoStoreError(MetaIoStage::ReserveOutput, pathToUtf8(WriteLease), "failed to create write reservation marker"));
            }
            LeaseOut.close();

            std::unique_ptr<PackagePublication> Pub(new PackagePublication());
            Pub->Data = std::make_unique<State>();
            Pub->Data->OutputManifestPath = std::string(OutputInkMetaPath);
            Pub->Data->CodeArtifactBasePath = std::string(OutputCodeArtifactPath);
            Pub->Data->ReservedCodeArtifactPath = OutputCodeArtifactPath.empty() ? std::string{} : pathToUtf8(ReservedCode);
            Pub->Data->WriteLeasePath = WriteLease;
            Pub->Data->BuildUuid = Uuid;
            return Pub;
        }
        return std::unexpected(makeIoStoreError(MetaIoStage::ReserveOutput, OutputCodeArtifactPath, "failed to reserve unique generational code artifact path after retries"));
    }

    std::string_view PackagePublication::manifestPath() const noexcept
    {
        return Data ? std::string_view(Data->OutputManifestPath) : std::string_view{};
    }

    std::string_view PackagePublication::codeArtifactPath() const noexcept
    {
        return Data ? std::string_view(Data->ReservedCodeArtifactPath) : std::string_view{};
    }

    std::span<const std::uint8_t, 16> PackagePublication::buildUuid() const noexcept
    {
        static constexpr std::array<std::uint8_t, 16> Empty{};
        return Data ? std::span<const std::uint8_t, 16>(Data->BuildUuid) : std::span<const std::uint8_t, 16>(Empty);
    }

    PackagePublication::~PackagePublication()
    {
        if (!Data)
        {
            return;
        }
        std::error_code Ignored;
        if (!Data->WriteLeasePath.empty())
        {
            std::filesystem::remove(Data->WriteLeasePath, Ignored);
        }
        if (!Data->Committed && !Data->ReservedCodeArtifactPath.empty())
        {
            std::filesystem::remove(toFsPath(Data->ReservedCodeArtifactPath), Ignored);
        }
    }

    std::expected<PackageMetadataStore*, MetaError> PackagePublication::commit(InkMetaContainerWriter& Writer, std::string_view PackageName, PackageStoreRegistry& Registry)
    {
        if (!Data || Data->Committed)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, manifestPath(), "invalid or already committed PackagePublication"));
        }

        auto Sealed = Writer.seal(CurrentSemanticFeatures, 0ULL);
        if (!Sealed)
        {
            return std::unexpected(std::move(Sealed.error()));
        }
        auto MemReader = InkMetaContainerReader::openMemory(*Sealed);
        if (!MemReader)
        {
            auto Err = std::move(MemReader.error());
            Err.ArtifactPath = Data->OutputManifestPath;
            return std::unexpected(std::move(Err));
        }

        auto Lock = PublicationFileLock::acquire(Data->OutputManifestPath);
        if (!Lock)
        {
            return std::unexpected(std::move(Lock.error()));
        }

        auto Lease = GenerationLease::acquireReadLease(Data->OutputManifestPath, Data->BuildUuid);
        if (!Lease)
        {
            return std::unexpected(std::move(Lease.error()));
        }

        std::shared_ptr<InkMetaContainerReader> SharedReader(std::move(*MemReader));
        auto Staged = Registry.stagePublishedPackage(PackageName, Data->OutputManifestPath, std::move(*Lease), SharedReader);
        if (!Staged)
        {
            return std::unexpected(std::move(Staged.error()));
        }

        if (auto WireStatus = Registry.wireAndVerifyAllDependencies(); !WireStatus)
        {
            Registry.cancelStagedPackage(**Staged);
            return std::unexpected(std::move(WireStatus.error()));
        }

        if (auto WriteStatus = Writer.writeAtomicallyToFile(Data->OutputManifestPath); !WriteStatus)
        {
            Registry.cancelStagedPackage(**Staged);
            return std::unexpected(std::move(WriteStatus.error()));
        }

        Data->Committed = true;
        std::error_code Ignored;
        if (!Data->WriteLeasePath.empty())
        {
            std::filesystem::remove(Data->WriteLeasePath, Ignored);
        }
        return *Staged;
    }

    // ---- PackageMetadataStore ----

    PackageMetadataStore::PackageMetadataStore(PackageStoreRegistry& Owner, std::string Path, std::unique_ptr<GenerationLease> Lease, std::shared_ptr<InkMetaContainerReader> Container)
        : Registry(Owner),
          ReadLease(std::move(Lease)),
          Reader(std::move(Container)),
          ArtifactPath(std::move(Path))
    {
    }

    PackageMetadataStore::PackageMetadataStore(PackageStoreRegistry& Owner, const PackageMetadataStore& Fixed)
        : Registry(Owner),
          ReadLease(Fixed.ReadLease),
          Reader(Fixed.Reader),
          ArtifactPath(Fixed.ArtifactPath),
          Manifest(Fixed.Manifest),
          DependentPackages(Fixed.DependentPackages),
          Artifacts(Fixed.Artifacts),
          EffectiveFeatures(Fixed.EffectiveFeatures)
    {
    }

    PackageMetadataStore::~PackageMetadataStore() = default;

    std::expected<void, MetaError> PackageMetadataStore::loadManifestSummary(std::optional<std::string_view> ExpectedPackageName)
    {
        auto Lite = readPackageManifestLite(*Reader, ArtifactPath, ExpectedPackageName);
        if (!Lite)
        {
            return std::unexpected(std::move(Lite.error()));
        }

        // Strict snapshot admission checks (schema.md#arch-inkmeta-reuse).
        if (Lite->TableAbiVer != CurrentTableAbiVer)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "incompatible TableAbiVer " + std::to_string(Lite->TableAbiVer) + " (expected " + std::to_string(CurrentTableAbiVer) + ") for package '" + Lite->PackageName + "'"));
        }
        if (Lite->SemanticsVer != CurrentSemanticsVer)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "incompatible SemanticsVer '" + Lite->SemanticsVer + "' (expected '" + std::string(CurrentSemanticsVer) + "') for package '" + Lite->PackageName + "'"));
        }
        if (Lite->InkCallAbiVersion != CurrentInkCallAbiVersion)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "incompatible InkCallAbiVersion " + std::to_string(Lite->InkCallAbiVersion) + " (expected " + std::to_string(CurrentInkCallAbiVersion) + ") for package '" + Lite->PackageName + "'"));
        }
        if (Lite->TypeKeyVer != CurrentTypeKeyVer)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "incompatible TypeKeyVer " + std::to_string(Lite->TypeKeyVer) + " (expected " + std::to_string(CurrentTypeKeyVer) + ") for package '" + Lite->PackageName + "'"));
        }

        Manifest = convertLiteToSummary(*Lite);
        DependentPackages.clear();
        DependentPackages.reserve(Lite->Dependencies.size());
        for (const auto& D : Lite->Dependencies)
        {
            DependentPackages.push_back({D.PackageName, D.PackageSemVer, D.BuildUuid, D.IsDirect, D.ResourceRootRelPath});
        }
        Artifacts = Lite->Artifacts;
        EffectiveFeatures.clear();
        for (const auto& [Name, Val] : Manifest.EffectiveFeatures)
        {
            EffectiveFeatures.emplace(Name, Val);
        }
        return {};
    }

    void PackageMetadataStore::bindResolvedDependencies(std::vector<PackageMetadataStore*> Dependencies) noexcept
    {
        ResolvedDependencies = std::move(Dependencies);
    }

    std::string_view PackageMetadataStore::packageName() const noexcept
    {
        return Manifest.PackageName;
    }

    std::string_view PackageMetadataStore::artifactPath() const noexcept
    {
        return ArtifactPath;
    }

    std::span<const std::uint8_t, 16> PackageMetadataStore::buildUuid() const noexcept
    {
        return Manifest.BuildUuid;
    }

    InkMetaContainerReader& PackageMetadataStore::container() noexcept
    {
        return *Reader;
    }

    const InkMetaContainerReader& PackageMetadataStore::container() const noexcept
    {
        return *Reader;
    }

    const PackageManifestSummary& PackageMetadataStore::manifest() const noexcept
    {
        return Manifest;
    }

    std::span<const DependentPackageSummary> PackageMetadataStore::dependentPackages() const noexcept
    {
        return DependentPackages;
    }

    std::span<const CompanionArtifactDesc> PackageMetadataStore::companionArtifacts() const noexcept
    {
        return Artifacts;
    }

    const std::unordered_map<std::string, bool>& PackageMetadataStore::effectiveFeatures() const noexcept
    {
        return EffectiveFeatures;
    }

    sema::PackageFilePermission PackageMetadataStore::comptimeFileRequest() const noexcept
    {
        return Manifest.ComptimeFileRequest;
    }

    void PackageMetadataStore::clearSessionBindings() noexcept
    {
        LocalModuleToSessionModule.clear();
        ModuleRootScopes.clear();
        LocalDeclToSessionDef.clear();
        LocalTypeToSessionType.clear();
        LocalInstanceToSessionKey.clear();
        SessionDefToLocalDecl.clear();
        SessionDefToStableDeclKey.clear();
        SessionTypeToLocalType.clear();
        SessionKeyToLocalInstance.clear();
        LocalValToSessionVal.clear();
        DecodedQuoteTemplateIds.clear();
        DecodedCodeFragmentIds.clear();
        DecodedReadonlySlotIds.clear();
        DecodedTemplates.clear();
        DecodedStandaloneExprs.clear();
        NominalVTableRefs.clear();
        NominalITableRefs.clear();
        DecodedHirBodies.clear();
        DecodedAttrDefs.clear();
        DecodedDecoratorDefs.clear();
        DecodedSourceFiles.clear();
        DecodedHygieneContexts.clear();
        DecodedStageViews.clear();
        ActiveTypeDecoding.clear();
        ActiveConstDecoding.clear();
        ActiveDetailHydration.clear();
        ActiveShapeHydration.clear();
        HydratedDeclDetails.clear();
        DeferredDeclHydrations.clear();
        DeferredLayoutHydrations.clear();
    }

    std::expected<std::string, MetaError> PackageMetadataStore::readUtf8String(LocalRef Ref) const
    {
        return readContainerUtf8String(*Reader, Ref, ArtifactPath);
    }

    std::expected<std::vector<std::uint8_t>, MetaError> PackageMetadataStore::readBlobBytes(LocalRef Ref) const
    {
        return readContainerBlobBytes(*Reader, Ref, ArtifactPath);
    }

    std::expected<bool, MetaError> PackageMetadataStore::hasProgramEntryAdapter() const
    {
        auto Syms = readAllGeneratedLinkSymbols();
        if (!Syms)
        {
            return std::unexpected(std::move(Syms.error()));
        }
        std::size_t EntryCount = 0U;
        for (const auto& Sym : *Syms)
        {
            RecordPayloadReader KeyReader(Sym.DefinitionKey);
            std::string Tag;
            std::span<const std::uint8_t> DeclKey;
            if (KeyReader.readFramedString(Tag) && Tag == "ProgramEntry")
            {
                if (!KeyReader.readFramedBytes(DeclKey) || !KeyReader.atEnd() || DeclKey.empty() || Sym.ProviderRole != GeneratedLinkSymbol::Role::Generated || Sym.SymbolKind != GeneratedLinkSymbol::Kind::Function)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ProgramEntry GeneratedLinkSymbol", Sym.RecordRef.SectionKind, Sym.RecordRef.RecordIndex));
                }
                if (auto Valid = wire::validatePhysicalContractBytes(Sym.PhysicalContract, true, ArtifactPath); !Valid)
                {
                    return std::unexpected(std::move(Valid.error()));
                }
                ++EntryCount;
            }
        }
        if (EntryCount > 1U)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "multiple ProgramEntry adapters found in single package", MetaSectionKind::Symbols));
        }
        return EntryCount == 1U;
    }

    std::expected<PackageStartupManifest, MetaError> PackageMetadataStore::readStartupManifest() const
    {
        PackageStartupManifest Out;
        Out.PackageName = Manifest.PackageName;
        Out.TargetTriple = std::string(target::targetArchName(Manifest.Arch)) + "-" + std::string(target::targetOSName(Manifest.OS));
        if (!Manifest.AbiEnvironment.empty())
        {
            Out.TargetTriple += "-" + Manifest.AbiEnvironment;
        }

        // Collect module import edges and module dynamic global inits from ModuleHeader records.
        for (const LocalRef ModRef : Manifest.ModuleHeaderRefs)
        {
            auto ModRec = Reader->readRecord(ModRef, MetaRecordKind::ModuleHeader);
            if (!ModRec)
            {
                return std::unexpected(std::move(ModRec.error()));
            }
            LocalRef PathStrRef;
            bool IsConcrete = false;
            bool IsDir = false;
            LocalRef RootScopeRef;
            bool HasRootMark = false;
            std::uint32_t RootMark = 0U;
            if (!ModRec->readLocalRef(PathStrRef) || !ModRec->readBool(IsConcrete) || !ModRec->readBool(IsDir) || !ModRec->readLocalRef(RootScopeRef) || !ModRec->readBool(HasRootMark))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ModuleHeader in readStartupManifest", ModRef.SectionKind, ModRef.RecordIndex));
            }
            if (HasRootMark && !ModRec->readULEB32(RootMark))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed RootScopeMark", ModRef.SectionKind, ModRef.RecordIndex));
            }
            auto ModPath = readUtf8String(PathStrRef);
            if (!ModPath)
            {
                return std::unexpected(std::move(ModPath.error()));
            }
            std::uint32_t ChildCount = 0U;
            if (!ModRec->readULEB32(ChildCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ChildModuleRefs count", ModRef.SectionKind, ModRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < ChildCount; ++I)
            {
                LocalRef Ignored;
                if (!ModRec->readLocalRef(Ignored))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated ChildModuleRefs", ModRef.SectionKind, ModRef.RecordIndex));
                }
            }
            std::uint32_t EdgeCount = 0U;
            if (!ModRec->readULEB32(EdgeCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ImportEdgeRefs count", ModRef.SectionKind, ModRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < EdgeCount; ++I)
            {
                LocalRef EdgeRef;
                if (!ModRec->readLocalRef(EdgeRef) || !EdgeRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid ImportEdgeRef", ModRef.SectionKind, ModRef.RecordIndex));
                }
                auto EdgeRec = Reader->readRecord(EdgeRef, MetaRecordKind::ModuleImportEdge);
                if (!EdgeRec)
                {
                    return std::unexpected(std::move(EdgeRec.error()));
                }
                LocalRef TargetStrRef;
                std::string DepKindStr;
                LocalRef OrigRef;
                if (!EdgeRec->readLocalRef(TargetStrRef) || !EdgeRec->readFramedString(DepKindStr) || !EdgeRec->readLocalRef(OrigRef) || !EdgeRec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ModuleImportEdge", EdgeRef.SectionKind, EdgeRef.RecordIndex));
                }
                auto DepKind = wire::parseModuleDepKind(DepKindStr);
                if (!DepKind)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown ModuleDepKind", EdgeRef.SectionKind, EdgeRef.RecordIndex));
                }
                if (*DepKind != sema::ModuleDepKind::DisambiguationProbe)
                {
                    auto TargetPath = readUtf8String(TargetStrRef);
                    if (!TargetPath)
                    {
                        return std::unexpected(std::move(TargetPath.error()));
                    }
                    Out.ModuleDependencies.push_back({*ModPath, std::move(*TargetPath)});
                }
            }
            std::uint32_t BucketCount = 0U;
            if (!ModRec->readULEB32(BucketCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ExportNameBuckets count", ModRef.SectionKind, ModRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < BucketCount; ++I)
            {
                LocalRef Ignored;
                if (!ModRec->readLocalRef(Ignored))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated ExportNameBuckets", ModRef.SectionKind, ModRef.RecordIndex));
                }
            }
            LocalRef ExtIdxRef;
            std::uint32_t HookCount = 0U;
            if (!ModRec->readLocalRef(ExtIdxRef) || !ModRec->readULEB32(HookCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ExtensionIndexRef or StartupHookRefs", ModRef.SectionKind, ModRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < HookCount; ++I)
            {
                LocalRef HookRef;
                if (!ModRec->readLocalRef(HookRef))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated StartupHookRefs", ModRef.SectionKind, ModRef.RecordIndex));
                }
            }
            LocalRef DynInitRef;
            if (!ModRec->readLocalRef(DynInitRef) || !DynInitRef.isWellFormed())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DynamicGlobalInitRef", ModRef.SectionKind, ModRef.RecordIndex));
            }
            if (!DynInitRef.isNull())
            {
                auto DynRec = Reader->readRecord(DynInitRef, MetaRecordKind::ModuleDynamicGlobalInit);
                if (!DynRec)
                {
                    return std::unexpected(std::move(DynRec.error()));
                }
                LocalRef DynModStrRef;
                LocalRef DynSymStrRef;
                if (!DynRec->readLocalRef(DynModStrRef) || !DynRec->readLocalRef(DynSymStrRef))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ModuleDynamicGlobalInit", DynInitRef.SectionKind, DynInitRef.RecordIndex));
                }
                auto DynMod = readUtf8String(DynModStrRef);
                auto DynSym = readUtf8String(DynSymStrRef);
                if (!DynMod || !DynSym)
                {
                    return std::unexpected(!DynMod ? std::move(DynMod.error()) : std::move(DynSym.error()));
                }
                Out.ModuleDynamicInits.push_back({std::move(*DynMod), std::move(*DynSym)});
            }
        }

        // Scan Symbols section for StartupInitHook, InstanceStartup, StaticExitRegistration.
        const std::uint32_t SymCount = Reader->recordCount(MetaSectionKind::Symbols);
        std::set<std::vector<std::uint8_t>> SeenStartupHosts;
        for (std::uint32_t I = 0U; I < SymCount; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Symbols, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind == MetaRecordKind::StartupInitHook)
            {
                auto Rec = Reader->readRecord(Ref, MetaRecordKind::StartupInitHook);
                if (!Rec)
                {
                    return std::unexpected(std::move(Rec.error()));
                }
                LocalRef ModStrRef;
                if (!Rec->readLocalRef(ModStrRef))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StartupInitHook", Ref.SectionKind, Ref.RecordIndex));
                }
                auto HookEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.SectionKind, Ref.RecordIndex);
                if (!HookEnt)
                {
                    return std::unexpected(std::move(HookEnt.error()));
                }
                LocalRef SymStrRef;
                std::int64_t Priority = 0;
                std::uint32_t Order = 0U;
                if (!Rec->readLocalRef(SymStrRef) || !Rec->readSLEB128(Priority) || !Rec->readULEB32(Order) || !Rec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StartupInitHook tail", Ref.SectionKind, Ref.RecordIndex));
                }
                auto ModStr = readUtf8String(ModStrRef);
                auto SymStr = readUtf8String(SymStrRef);
                if (!ModStr || !SymStr)
                {
                    return std::unexpected(!ModStr ? std::move(ModStr.error()) : std::move(SymStr.error()));
                }
                Out.InitHooks.push_back({std::move(*ModStr), std::move(*SymStr), Priority, Order});
            }
            else if (*Kind == MetaRecordKind::InstanceStartup)
            {
                auto Rec = Reader->readRecord(Ref, MetaRecordKind::InstanceStartup);
                if (!Rec)
                {
                    return std::unexpected(std::move(Rec.error()));
                }
                LocalRef ModStrRef;
                std::span<const std::uint8_t> HostPath;
                std::uint32_t ActionCount = 0U;
                if (!Rec->readLocalRef(ModStrRef) || !Rec->readFramedBytes(HostPath) || !Rec->readULEB32(ActionCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InstanceStartup header", Ref.SectionKind, Ref.RecordIndex));
                }
                auto ModStr = readUtf8String(ModStrRef);
                if (!ModStr)
                {
                    return std::unexpected(std::move(ModStr.error()));
                }
                core::ProgramInstanceStartupDesc Plan;
                Plan.CanonicalModulePath = std::move(*ModStr);
                Plan.HostPathBytes.assign(HostPath.begin(), HostPath.end());
                if (!SeenStartupHosts.insert(Plan.HostPathBytes).second)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "duplicate InstanceStartup host in single package", Ref.SectionKind, Ref.RecordIndex));
                }
                for (std::uint32_t A = 0U; A < ActionCount; ++A)
                {
                    auto Ent = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.SectionKind, Ref.RecordIndex);
                    if (!Ent)
                    {
                        return std::unexpected(std::move(Ent.error()));
                    }
                    std::uint32_t Order = 0U;
                    LocalRef ActSymRef;
                    bool HasPriority = false;
                    std::int64_t Prio = 0;
                    if (!Rec->readULEB32(Order) || !Rec->readLocalRef(ActSymRef) || !Rec->readBool(HasPriority))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InstanceAction", Ref.SectionKind, Ref.RecordIndex));
                    }
                    if (HasPriority && !Rec->readSLEB128(Prio))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InstanceAction Priority", Ref.SectionKind, Ref.RecordIndex));
                    }
                    auto ActSym = readUtf8String(ActSymRef);
                    if (!ActSym)
                    {
                        return std::unexpected(std::move(ActSym.error()));
                    }
                    Plan.Actions.push_back({Order, std::move(*ActSym), HasPriority ? std::optional<std::int64_t>{Prio} : std::nullopt});
                }
                if (!Rec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in InstanceStartup", Ref.SectionKind, Ref.RecordIndex));
                }
                Out.InstanceStartups.push_back(std::move(Plan));
            }
            else if (*Kind == MetaRecordKind::StaticExitRegistration)
            {
                auto Rec = Reader->readRecord(Ref, MetaRecordKind::StaticExitRegistration);
                if (!Rec)
                {
                    return std::unexpected(std::move(Rec.error()));
                }
                auto TargetEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.SectionKind, Ref.RecordIndex);
                if (!TargetEnt)
                {
                    return std::unexpected(std::move(TargetEnt.error()));
                }
                LocalRef InstRef;
                LocalRef ModStrRef;
                std::string GroupStr;
                std::span<const std::uint8_t> OwnerPath;
                std::uint32_t Ordinal = 0U;
                LocalRef StorageSymRef;
                LocalRef DropSymRef;
                if (!Rec->readLocalRef(InstRef) || !InstRef.isWellFormed() || !Rec->readLocalRef(ModStrRef) || !Rec->readFramedString(GroupStr) || !Rec->readFramedBytes(OwnerPath) || !Rec->readULEB32(Ordinal) || !Rec->readLocalRef(StorageSymRef) || !Rec->readLocalRef(DropSymRef) || !Rec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StaticExitRegistration", Ref.SectionKind, Ref.RecordIndex));
                }
                const auto Group = wire::parseStaticExitGroup(GroupStr);
                auto ModStr = readUtf8String(ModStrRef);
                auto StorageSym = readUtf8String(StorageSymRef);
                auto DropSym = readUtf8String(DropSymRef);
                if (!Group || !ModStr || !StorageSym || !DropSym)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid StaticExitRegistration fields", Ref.SectionKind, Ref.RecordIndex));
                }
                core::ProgramStaticExitDesc Exit;
                Exit.CanonicalModulePath = std::move(*ModStr);
                Exit.OrderGroup = *Group;
                Exit.OwnerPath.assign(OwnerPath.begin(), OwnerPath.end());
                Exit.Ordinal = Ordinal;
                Exit.StorageSymbol = std::move(*StorageSym);
                Exit.DropSymbol = std::move(*DropSym);
                // StorageKey: Field(OwnerPath, Ordinal) for StaticField, Global(TargetKey) otherwise.
                RecordPayloadWriter KeyW;
                if (Exit.OrderGroup == core::ProgramStaticExitDesc::Group::StaticField)
                {
                    KeyW.writeFramedString("Field");
                    KeyW.writeFramedBytes(Exit.OwnerPath);
                    KeyW.writeULEB32(Exit.Ordinal);
                }
                else
                {
                    KeyW.writeFramedString("Global");
                    KeyW.writeFramedString(Exit.StorageSymbol);
                }
                Exit.StorageKey = KeyW.takeBytes();
                Out.StaticExits.push_back(std::move(Exit));
            }
        }

        // Verify DefinitionCoverage.StartupHosts matches InstanceStartup set 1-to-1.
        std::set<std::vector<std::uint8_t>> ExpectedHosts;
        for (const auto& [HostBytes, OutputCount] : Manifest.Coverage.StartupHosts)
        {
            (void)OutputCount;
            ExpectedHosts.insert(HostBytes);
        }
        if (ExpectedHosts != SeenStartupHosts)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "DefinitionCoverage.StartupHosts does not match InstanceStartup records", MetaSectionKind::Symbols));
        }
        return Out;
    }

    std::expected<std::vector<std::uint8_t>, MetaError> PackageMetadataStore::readOdrVerificationSectionBytes() const
    {
        auto Digests = readAllOdrDigests();
        if (!Digests)
        {
            return std::unexpected(std::move(Digests.error()));
        }
        RecordPayloadWriter Out;
        Out.writeULEB32(static_cast<std::uint32_t>(Digests->size()));
        for (const auto& D : *Digests)
        {
            Out.writeFramedString(D.EntityKind);
            Out.writeFramedBytes(D.CanonicalTargetKeyBytes);
            Out.writeSha256(D.ContentDigest);
            Out.writeFramedBytes(D.StructuralSummaryBytes);
        }
        return Out.takeBytes();
    }

    std::expected<std::vector<DecodedRuntimeSymbol>, MetaError> PackageMetadataStore::readAllRuntimeSymbols() const
    {
        std::vector<DecodedRuntimeSymbol> Out;
        const std::uint32_t Count = Reader->recordCount(MetaSectionKind::Symbols);
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Symbols, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind != MetaRecordKind::RuntimeSymbol)
            {
                continue;
            }
            auto Rec = Reader->readRecord(Ref, MetaRecordKind::RuntimeSymbol);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            DecodedRuntimeSymbol Sym;
            Sym.RecordRef = Ref;
            auto Ent = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.SectionKind, Ref.RecordIndex);
            if (!Ent)
            {
                return std::unexpected(std::move(Ent.error()));
            }
            Sym.Entity = std::move(*Ent);
            LocalRef InstRef;
            std::string LinkageStr;
            LocalRef RawNameRef;
            LocalRef MangledNameRef;
            LocalRef ClosureTypeRef;
            bool HasReadonly = false;
            bool ReadonlyVal = false;
            if (!Rec->readLocalRef(InstRef) || !InstRef.isWellFormed() || !Rec->readFramedString(Sym.SymbolKind) || !Rec->readFramedString(LinkageStr) || !Rec->readFramedString(Sym.FfiDirection) || !Rec->readLocalRef(RawNameRef) || !RawNameRef.isWellFormed() || !Rec->readLocalRef(MangledNameRef) || !MangledNameRef.isValid() || !Rec->readLocalRef(Sym.SymbolTypeRef) || !Sym.SymbolTypeRef.isValid() || !Rec->readLocalRef(ClosureTypeRef) || !ClosureTypeRef.isWellFormed() || !Rec->readBool(HasReadonly))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed RuntimeSymbol record", Ref.SectionKind, Ref.RecordIndex));
            }
            if (HasReadonly && !Rec->readBool(ReadonlyVal))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated IsReadonly in RuntimeSymbol", Ref.SectionKind, Ref.RecordIndex));
            }
            if (!Rec->readBool(Sym.IsReadonlySection) || !Rec->readBool(Sym.IsGlobalAllocator) || !Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed RuntimeSymbol tail", Ref.SectionKind, Ref.RecordIndex));
            }
            const auto Linkage = wire::parseMachineLinkageKind(LinkageStr);
            if (!Linkage || (Sym.FfiDirection != "None" && Sym.FfiDirection != "Import" && Sym.FfiDirection != "Export"))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid Linkage or FfiDirection in RuntimeSymbol", Ref.SectionKind, Ref.RecordIndex));
            }
            Sym.Linkage = *Linkage;
            if (!InstRef.isNull())
            {
                Sym.InstanceRef = InstRef;
            }
            if (!RawNameRef.isNull())
            {
                auto Raw = readUtf8String(RawNameRef);
                if (!Raw)
                {
                    return std::unexpected(std::move(Raw.error()));
                }
                Sym.RawSymbolName = std::move(*Raw);
            }
            auto Mangled = readUtf8String(MangledNameRef);
            if (!Mangled)
            {
                return std::unexpected(std::move(Mangled.error()));
            }
            Sym.MangledSymbolName = std::move(*Mangled);
            if (!ClosureTypeRef.isNull())
            {
                Sym.ClosureTypeRef = ClosureTypeRef;
            }
            if (HasReadonly)
            {
                Sym.IsReadonly = ReadonlyVal;
            }
            Out.push_back(std::move(Sym));
        }
        return Out;
    }

    std::expected<std::vector<DecodedOdrDigest>, MetaError> PackageMetadataStore::readAllOdrDigests() const
    {
        std::vector<DecodedOdrDigest> Out;
        const std::uint32_t Count = Reader->recordCount(MetaSectionKind::Symbols);
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Symbols, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind != MetaRecordKind::OdrVerificationDigest)
            {
                continue;
            }
            auto Rec = Reader->readRecord(Ref, MetaRecordKind::OdrVerificationDigest);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            DecodedOdrDigest Digest;
            Digest.RecordRef = Ref;
            std::span<const std::uint8_t> KeySlice;
            std::span<const std::uint8_t> SummarySlice;
            if (!Rec->readFramedString(Digest.EntityKind) || !Rec->readFramedBytes(KeySlice) || !Rec->readSha256(Digest.ContentDigest) || !Rec->readFramedBytes(SummarySlice) || !Rec->readLocalRef(Digest.OriginRef) || !Digest.OriginRef.isWellFormed() || !Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed OdrVerificationDigest record", Ref.SectionKind, Ref.RecordIndex));
            }
            Digest.CanonicalTargetKeyBytes.assign(KeySlice.begin(), KeySlice.end());
            Digest.StructuralSummaryBytes.assign(SummarySlice.begin(), SummarySlice.end());
            // Recompute SHA-256 of StructuralSummaryBytes to reject corrupted or tampered digests immediately.
            const core::Sha256Digest Recomputed = core::sha256(Digest.StructuralSummaryBytes);
            if (Recomputed != Digest.ContentDigest)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "OdrVerificationDigest ContentDigest does not match SHA-256 of StructuralSummaryBytes", Ref.SectionKind, Ref.RecordIndex));
            }
            Out.push_back(std::move(Digest));
        }
        return Out;
    }

    std::expected<std::vector<DecodedCompactSymbol>, MetaError> PackageMetadataStore::readAllCompactSymbols() const
    {
        std::vector<DecodedCompactSymbol> Out;
        const std::uint32_t Count = Reader->recordCount(MetaSectionKind::Symbols);
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Symbols, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind != MetaRecordKind::CompactSymbol)
            {
                continue;
            }
            auto Rec = Reader->readRecord(Ref, MetaRecordKind::CompactSymbol);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            DecodedCompactSymbol Sym;
            Sym.RecordRef = Ref;
            LocalRef NameStrRef;
            LocalRef PayloadBlobRef;
            if (!Rec->readLocalRef(NameStrRef) || !NameStrRef.isValid() || !Rec->readLocalRef(PayloadBlobRef) || !PayloadBlobRef.isValid() || !Rec->readLocalRef(Sym.OriginRef) || !Sym.OriginRef.isWellFormed() || !Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CompactSymbol record", Ref.SectionKind, Ref.RecordIndex));
            }
            auto Name = readUtf8String(NameStrRef);
            auto Payload = readBlobBytes(PayloadBlobRef);
            if (!Name || !Payload)
            {
                return std::unexpected(!Name ? std::move(Name.error()) : std::move(Payload.error()));
            }
            Sym.MangledSymbolName = std::move(*Name);
            Sym.CanonicalPayload = std::move(*Payload);
            Out.push_back(std::move(Sym));
        }
        return Out;
    }

    std::expected<std::vector<DecodedGeneratedLinkSymbol>, MetaError> PackageMetadataStore::readAllGeneratedLinkSymbols() const
    {
        std::vector<DecodedGeneratedLinkSymbol> Out;
        const std::uint32_t Count = Reader->recordCount(MetaSectionKind::Symbols);
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Symbols, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind != MetaRecordKind::GeneratedLinkSymbol)
            {
                continue;
            }
            auto Rec = Reader->readRecord(Ref, MetaRecordKind::GeneratedLinkSymbol);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            DecodedGeneratedLinkSymbol Sym;
            Sym.RecordRef = Ref;
            LocalRef NameStrRef;
            std::span<const std::uint8_t> DefKeySlice;
            std::string RoleStr;
            std::string KindStr;
            std::span<const std::uint8_t> ContractSlice;
            if (!Rec->readLocalRef(NameStrRef) || !NameStrRef.isValid() || !Rec->readFramedBytes(DefKeySlice) || !Rec->readFramedString(RoleStr) || !Rec->readFramedString(KindStr) || !Rec->readFramedBytes(ContractSlice) || !Rec->readLocalRef(Sym.OriginRef) || !Sym.OriginRef.isWellFormed() || !Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed GeneratedLinkSymbol record", Ref.SectionKind, Ref.RecordIndex));
            }
            auto Name = readUtf8String(NameStrRef);
            if (!Name)
            {
                return std::unexpected(std::move(Name.error()));
            }
            Sym.FinalSymbolName = std::move(*Name);
            Sym.DefinitionKey.assign(DefKeySlice.begin(), DefKeySlice.end());
            if (RoleStr == "Generated")
            {
                Sym.ProviderRole = GeneratedLinkSymbol::Role::Generated;
            }
            else if (RoleStr == "AllocatorBridge")
            {
                Sym.ProviderRole = GeneratedLinkSymbol::Role::AllocatorBridge;
            }
            else
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown GeneratedLinkSymbol ProviderRole", Ref.SectionKind, Ref.RecordIndex));
            }
            if (KindStr == "Function")
            {
                Sym.SymbolKind = GeneratedLinkSymbol::Kind::Function;
            }
            else if (KindStr == "Data")
            {
                Sym.SymbolKind = GeneratedLinkSymbol::Kind::Data;
            }
            else
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown GeneratedLinkSymbol SymbolKind", Ref.SectionKind, Ref.RecordIndex));
            }
            Sym.PhysicalContract.assign(ContractSlice.begin(), ContractSlice.end());
            Out.push_back(std::move(Sym));
        }
        return Out;
    }

    std::expected<void, MetaError> PackageMetadataStore::buildDeclKeyIndex() const
    {
        if (DeclKeyIndexBuilt)
        {
            return {};
        }
        const std::uint32_t DeclCount = Reader->recordCount(MetaSectionKind::Decls);
        for (std::uint32_t I = 0U; I < DeclCount; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Decls, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind != MetaRecordKind::DeclHeader)
            {
                continue;
            }
            auto Rec = Reader->readRecord(Ref, MetaRecordKind::DeclHeader);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            std::span<const std::uint8_t> StableKey;
            if (!Rec->readFramedBytes(StableKey) || StableKey.empty())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "empty or malformed StableDeclKeyBytes in DeclHeader", Ref.SectionKind, Ref.RecordIndex));
            }
            // Validate StableDeclKeyBytes version prefix matches Manifest.TypeKeyVer.
            if (StableKey[0] != static_cast<std::uint8_t>(Manifest.TypeKeyVer))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "StableDeclKeyBytes version byte does not match PackageManifest.TypeKeyVer", Ref.SectionKind, Ref.RecordIndex));
            }
            // Extract canonical module path encoded right after the version byte (S = ULEB32 len + UTF-8).
            RecordPayloadReader KeyReader(StableKey.subspan(1U));
            std::string ModPath;
            if (!KeyReader.readFramedString(ModPath))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed module path inside StableDeclKeyBytes", Ref.SectionKind, Ref.RecordIndex));
            }
            std::string KeyStr(reinterpret_cast<const char*>(StableKey.data()), StableKey.size());
            auto& Bucket = DeclKeyIndex[ModPath];
            if (!Bucket.emplace(std::move(KeyStr), Ref).second)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "duplicate StableDeclKeyBytes in module '" + ModPath + "'", Ref.SectionKind, Ref.RecordIndex));
            }
            bool HasOwner = false;
            if (Rec->readBool(HasOwner) && HasOwner)
            {
                auto OwnerEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.SectionKind, Ref.RecordIndex);
                if (!OwnerEnt)
                {
                    return std::unexpected(std::move(OwnerEnt.error()));
                }
                if (OwnerEnt->isLocal() && OwnerEnt->LocalDeclRef.SectionKind == MetaSectionKind::Decls)
                {
                    DeclChildrenByOwner[OwnerEnt->LocalDeclRef.RecordIndex].push_back(Ref);
                }
            }
        }
        DeclKeyIndexBuilt = true;
        return {};
    }

    std::expected<LocalRef, MetaError> PackageMetadataStore::findLocalDeclByStableKey(std::string_view ModulePath, std::span<const std::uint8_t> StableDeclKey) const
    {
        if (auto Status = buildDeclKeyIndex(); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        const auto ModIt = DeclKeyIndex.find(std::string(ModulePath));
        if (ModIt == DeclKeyIndex.end())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "module '" + std::string(ModulePath) + "' not found in package '" + Manifest.PackageName + "'"));
        }
        const std::string KeyStr(reinterpret_cast<const char*>(StableDeclKey.data()), StableDeclKey.size());
        const auto It = ModIt->second.find(KeyStr);
        if (It == ModIt->second.end())
        {
            std::string Readable;
            for (const std::uint8_t B : StableDeclKey)
            {
                if (B >= 32U && B < 127U)
                {
                    Readable.push_back(static_cast<char>(B));
                }
                else
                {
                    Readable.push_back('.');
                }
            }
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "StableDeclKey (len=" + std::to_string(StableDeclKey.size()) + ", '" + Readable + "') not found in module '" + std::string(ModulePath) + "' of package '" + Manifest.PackageName + "'"));
        }
        return It->second;
    }

    std::expected<void, MetaError> PackageMetadataStore::verifyAllRecordsStructure() const
    {
        if (auto Idx = Reader->validateAllSectionIndices(); !Idx)
        {
            return std::unexpected(std::move(Idx.error()));
        }
        if (auto Keys = buildDeclKeyIndex(); !Keys)
        {
            return std::unexpected(std::move(Keys.error()));
        }
        if (auto Startup = readStartupManifest(); !Startup)
        {
            return std::unexpected(std::move(Startup.error()));
        }
        if (auto Syms = readAllRuntimeSymbols(); !Syms)
        {
            return std::unexpected(std::move(Syms.error()));
        }
        auto Odrs = readAllOdrDigests();
        if (!Odrs)
        {
            return std::unexpected(std::move(Odrs.error()));
        }
        // Verify DefinitionCoverage.SharedKeys matches OdrVerificationDigest set 1-to-1.
        std::set<std::pair<std::string, std::vector<std::uint8_t>>> ExpectedShared;
        for (const auto& Entry : Manifest.Coverage.SharedKeys)
        {
            ExpectedShared.insert(Entry);
        }
        std::set<std::pair<std::string, std::vector<std::uint8_t>>> ActualShared;
        for (const auto& D : *Odrs)
        {
            if (!ActualShared.emplace(D.EntityKind, D.CanonicalTargetKeyBytes).second)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "duplicate OdrVerificationDigest key in single package", D.RecordRef.SectionKind, D.RecordRef.RecordIndex));
            }
        }
        if (ExpectedShared != ActualShared)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "DefinitionCoverage.SharedKeys does not match OdrVerificationDigest records", MetaSectionKind::Symbols));
        }
        if (auto Compacts = readAllCompactSymbols(); !Compacts)
        {
            return std::unexpected(std::move(Compacts.error()));
        }
        if (auto GenSyms = readAllGeneratedLinkSymbols(); !GenSyms)
        {
            return std::unexpected(std::move(GenSyms.error()));
        }
        // Validate every SourceFileLineTable monotonicity and invariants.
        const std::uint32_t OrigCount = Reader->recordCount(MetaSectionKind::Origins);
        for (std::uint32_t I = 0U; I < OrigCount; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Origins, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind == MetaRecordKind::SourceFileLineTable)
            {
                auto Rec = Reader->readRecord(Ref, MetaRecordKind::SourceFileLineTable);
                if (!Rec)
                {
                    return std::unexpected(std::move(Rec.error()));
                }
                LocalRef PkgRef;
                LocalRef RelRef;
                std::uint64_t ByteLen = 0ULL;
                core::Sha256Digest Sha{};
                std::uint32_t LineCount = 0U;
                if (!Rec->readLocalRef(PkgRef) || !Rec->readLocalRef(RelRef) || !Rec->readULEB128(ByteLen) || !Rec->readSha256(Sha) || !Rec->readULEB32(LineCount) || LineCount == 0U || LineCount > Rec->remaining())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed SourceFileLineTable header", Ref.SectionKind, Ref.RecordIndex));
                }
                std::uint64_t Prev = 0ULL;
                for (std::uint32_t L = 0U; L < LineCount; ++L)
                {
                    std::uint64_t Offset = 0ULL;
                    if (!Rec->readULEB128(Offset))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated SourceFileLineTable line offset", Ref.SectionKind, Ref.RecordIndex));
                    }
                    if (L == 0U && Offset != 0ULL)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "SourceFileLineTable first line offset must be 0", Ref.SectionKind, Ref.RecordIndex));
                    }
                    if (L > 0U && Offset <= Prev)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "SourceFileLineTable line offsets must be strictly increasing", Ref.SectionKind, Ref.RecordIndex));
                    }
                    if (Offset > ByteLen)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "SourceFileLineTable line offset exceeds ByteLength", Ref.SectionKind, Ref.RecordIndex));
                    }
                    Prev = Offset;
                }
                if (!Rec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in SourceFileLineTable", Ref.SectionKind, Ref.RecordIndex));
                }
            }
        }
        return {};
    }

    // ---- Session Hydration ----

    std::expected<std::vector<sema::ModuleId>, MetaError> PackageMetadataStore::attachModulesToSession(sema::SemaSession& Session)
    {
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        std::vector<sema::ModuleId> Attached;
        Attached.reserve(Manifest.ModuleHeaderRefs.size());

        for (const LocalRef ModRef : Manifest.ModuleHeaderRefs)
        {
            if (const auto It = LocalModuleToSessionModule.find(ModRef.RecordIndex); It != LocalModuleToSessionModule.end())
            {
                Attached.push_back(It->second);
                continue;
            }
            auto ModRec = Reader->readRecord(ModRef, MetaRecordKind::ModuleHeader);
            if (!ModRec)
            {
                return std::unexpected(std::move(ModRec.error()));
            }
            LocalRef PathStrRef;
            bool IsConcrete = false;
            bool IsDir = false;
            LocalRef RootScopeRef;
            bool HasRootMark = false;
            std::uint32_t RootMark = 0U;
            if (!ModRec->readLocalRef(PathStrRef) || !ModRec->readBool(IsConcrete) || !ModRec->readBool(IsDir) || !ModRec->readLocalRef(RootScopeRef) || !ModRec->readBool(HasRootMark))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ModuleHeader", ModRef.SectionKind, ModRef.RecordIndex));
            }
            if (HasRootMark && !ModRec->readULEB32(RootMark))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed RootScopeMark", ModRef.SectionKind, ModRef.RecordIndex));
            }
            auto CanonicalPath = readUtf8String(PathStrRef);
            if (!CanonicalPath)
            {
                return std::unexpected(std::move(CanonicalPath.error()));
            }
            if (const auto Existing = Session.findModuleByPath(*CanonicalPath))
            {
                LocalModuleToSessionModule.emplace(ModRef.RecordIndex, *Existing);
                Attached.push_back(*Existing);
                continue;
            }

            const sema::ModuleId NextId{static_cast<std::uint32_t>(Session.moduleCount())};
            auto Provider = std::make_unique<InkMetaModuleProvider>(Session, *this, NextId, ModRef, *CanonicalPath, IsConcrete, IsDir);
            auto Added = Session.attachMetadataModule(std::move(Provider));
            if (!Added)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "failed to attach metadata module '" + *CanonicalPath + "' to session"));
            }
            LocalModuleToSessionModule.emplace(ModRef.RecordIndex, *Added);

            // Bind root hygiene mark mapping for concrete modules (extension bit 18 BindingOrigins).
            if (IsConcrete && HasRootMark)
            {
                if (RootMark == 0U)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "zero RootScopeMark on concrete module", ModRef.SectionKind, ModRef.RecordIndex));
                }
                const sema::HygieneId RootH = Session.hygieneTable().rootHygieneForModule(*Added);
                const auto RootMarks = Session.hygieneTable().marksOf(RootH);
                if (!RootMarks.empty())
                {
                    // Ensure registry maps (BuildUuid, false, RootMark) -> session module's root mark.
                    (void)Registry.mapOrAllocateSessionHygieneMark(Session, Manifest.BuildUuid, false, RootMark);
                }
            }
            Attached.push_back(*Added);
        }

        // Hydrate well-known items if this package carries a WellKnownItemsRecord.
        if (Manifest.WellKnownItemsRef)
        {
            auto Hydrated = hydrateWellKnownItems(Session, Session.wellKnownItems());
            if (!Hydrated)
            {
                return std::unexpected(std::move(Hydrated.error()));
            }
        }
        return Attached;
    }

    std::expected<core::SourceId, MetaError> PackageMetadataStore::decodeOrGetSourceFile(sema::SemaSession& Session, LocalRef SourceLineTableRef)
    {
        if (const auto It = DecodedSourceFiles.find(SourceLineTableRef.RecordIndex); It != DecodedSourceFiles.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(SourceLineTableRef, MetaRecordKind::SourceFileLineTable);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef PkgRef;
        LocalRef RelRef;
        std::uint64_t ByteLen = 0ULL;
        core::Sha256Digest Sha{};
        std::uint32_t LineCount = 0U;
        if (!Rec->readLocalRef(PkgRef) || !Rec->readLocalRef(RelRef) || !Rec->readULEB128(ByteLen) || !Rec->readSha256(Sha) || !Rec->readULEB32(LineCount) || LineCount == 0U)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed SourceFileLineTable", SourceLineTableRef.SectionKind, SourceLineTableRef.RecordIndex));
        }
        auto PkgName = readUtf8String(PkgRef);
        auto RelPath = readUtf8String(RelRef);
        if (!PkgName || !RelPath)
        {
            return std::unexpected(!PkgName ? std::move(PkgName.error()) : std::move(RelPath.error()));
        }
        std::vector<std::size_t> LineStarts;
        LineStarts.reserve(LineCount);
        std::uint64_t Prev = 0ULL;
        for (std::uint32_t I = 0U; I < LineCount; ++I)
        {
            std::uint64_t Offset = 0ULL;
            if (!Rec->readULEB128(Offset) || (I == 0U && Offset != 0ULL) || (I > 0U && Offset <= Prev) || Offset > ByteLen)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid line offsets in SourceFileLineTable", SourceLineTableRef.SectionKind, SourceLineTableRef.RecordIndex));
            }
            LineStarts.push_back(static_cast<std::size_t>(Offset));
            Prev = Offset;
        }
        if (!Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in SourceFileLineTable", SourceLineTableRef.SectionKind, SourceLineTableRef.RecordIndex));
        }
        const std::string DisplayPath = PkgName->empty() ? *RelPath : (*PkgName + "/" + *RelPath);
        auto Added = Session.context().sourceManager().addSourcelessLineTableBuffer(DisplayPath, static_cast<std::size_t>(ByteLen), std::move(LineStarts));
        if (!Added)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "SourceManager rejected SourceFileLineTable: " + Added.error().Message, SourceLineTableRef.SectionKind, SourceLineTableRef.RecordIndex));
        }
        DecodedSourceFiles.emplace(SourceLineTableRef.RecordIndex, *Added);
        return *Added;
    }

    std::expected<sema::HygieneId, MetaError> PackageMetadataStore::decodeOrGetHygieneContext(sema::SemaSession& Session, LocalRef HygieneRef)
    {
        if (const auto It = DecodedHygieneContexts.find(HygieneRef.RecordIndex); It != DecodedHygieneContexts.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(HygieneRef, MetaRecordKind::HygieneContext);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef ModPathRef;
        bool IsCallSite = false;
        bool HasLastExp = false;
        std::array<std::uint8_t, 16> LastExpUuid{};
        std::uint32_t LastExpMark = 0U;
        if (!Rec->readLocalRef(ModPathRef) || !Rec->readBool(IsCallSite) || !Rec->readBool(HasLastExp))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HygieneContext", HygieneRef.SectionKind, HygieneRef.RecordIndex));
        }
        if (HasLastExp && (!Rec->readUuid(LastExpUuid) || !Rec->readULEB32(LastExpMark)))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed LastExpansionMark in HygieneContext", HygieneRef.SectionKind, HygieneRef.RecordIndex));
        }
        std::uint32_t MarkCount = 0U;
        if (!Rec->readULEB32(MarkCount) || static_cast<std::uint64_t>(MarkCount) * 18ULL > Rec->remaining())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid mark count in HygieneContext", HygieneRef.SectionKind, HygieneRef.RecordIndex));
        }
        auto ModPath = readUtf8String(ModPathRef);
        if (!ModPath)
        {
            return std::unexpected(std::move(ModPath.error()));
        }
        sema::ModuleId OriginMod;
        if (const auto Found = Session.findModuleByPath(*ModPath))
        {
            OriginMod = *Found;
        }

        std::uint32_t MappedLastExp = 0U;
        if (HasLastExp)
        {
            auto M = Registry.mapOrAllocateSessionHygieneMark(Session, LastExpUuid, true, LastExpMark);
            if (!M)
            {
                return std::unexpected(std::move(M.error()));
            }
            MappedLastExp = *M;
        }
        std::vector<sema::HygieneMark> Marks;
        Marks.reserve(MarkCount);
        for (std::uint32_t I = 0U; I < MarkCount; ++I)
        {
            std::array<std::uint8_t, 16> OrigUuid{};
            bool IsExp = false;
            std::uint32_t OrigVal = 0U;
            if (!Rec->readUuid(OrigUuid) || !Rec->readBool(IsExp) || !Rec->readULEB32(OrigVal))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HygieneMark entry", HygieneRef.SectionKind, HygieneRef.RecordIndex));
            }
            auto Mapped = Registry.mapOrAllocateSessionHygieneMark(Session, OrigUuid, IsExp, OrigVal);
            if (!Mapped)
            {
                return std::unexpected(std::move(Mapped.error()));
            }
            Marks.push_back({IsExp, *Mapped});
        }
        if (!Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in HygieneContext", HygieneRef.SectionKind, HygieneRef.RecordIndex));
        }
        const sema::HygieneId Id = Session.hygieneTable().intern(OriginMod, Marks, IsCallSite, MappedLastExp);
        DecodedHygieneContexts.emplace(HygieneRef.RecordIndex, Id);
        return Id;
    }

    std::expected<hir::DefId, MetaError> PackageMetadataStore::resolveEntityRef(sema::SemaSession& Session, const EntityRef& Ref)
    {
        auto LocalDecl = findLocalDeclByStableKey(Ref.ModulePath, Ref.StableDeclKey);
        if (!LocalDecl)
        {
            return std::unexpected(std::move(LocalDecl.error()));
        }
        WireEntityRef Wire;
        Wire.DepPackageOrdinal = 0U;
        Wire.LocalDeclRef = *LocalDecl;
        return resolveWireEntityRef(Session, Wire);
    }

    std::expected<hir::DefId, MetaError> PackageMetadataStore::resolveWireEntityRef(sema::SemaSession& Session, const WireEntityRef& Ref)
    {
        if (!Ref.isLocal())
        {
            const std::size_t DepIdx = static_cast<std::size_t>(Ref.DepPackageOrdinal - 1U);
            if (DepIdx >= ResolvedDependencies.size() || ResolvedDependencies[DepIdx] == nullptr)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "EntityRef DepPackageOrdinal " + std::to_string(Ref.DepPackageOrdinal) + " has no wired dependency store"));
            }
            PackageMetadataStore* TargetStore = ResolvedDependencies[DepIdx];
            auto TargetLocal = TargetStore->findLocalDeclByStableKey(Ref.ModulePath, Ref.StableDeclKey);
            if (!TargetLocal)
            {
                return std::unexpected(std::move(TargetLocal.error()));
            }
            WireEntityRef TargetWire;
            TargetWire.DepPackageOrdinal = 0U;
            TargetWire.LocalDeclRef = *TargetLocal;
            return TargetStore->resolveWireEntityRef(Session, TargetWire);
        }

        if (const auto It = LocalDeclToSessionDef.find(Ref.LocalDeclRef.RecordIndex); It != LocalDeclToSessionDef.end())
        {
            return It->second;
        }

        // Decode DeclHeader minimal identity to allocate a session DefId in its owning module.
        auto Rec = Reader->readRecord(Ref.LocalDeclRef, MetaRecordKind::DeclHeader);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        std::span<const std::uint8_t> StableKey;
        if (!Rec->readFramedBytes(StableKey) || StableKey.size() < 2U || StableKey[0] != static_cast<std::uint8_t>(Manifest.TypeKeyVer))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid StableDeclKeyBytes in DeclHeader", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
        }
        RecordPayloadReader KeyReader(StableKey.subspan(1U));
        std::string OwnerModPath;
        if (!KeyReader.readFramedString(OwnerModPath))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed module path in StableDeclKeyBytes", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
        }
        auto ModOpt = Session.findModuleByPath(OwnerModPath);
        if (!ModOpt)
        {
            if (auto Attached = attachModulesToSession(Session); !Attached)
            {
                return std::unexpected(std::move(Attached.error()));
            }
            ModOpt = Session.findModuleByPath(OwnerModPath);
        }
        if (!ModOpt)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "owner module '" + OwnerModPath + "' of DeclHeader is not attached to session", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
        }

        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        sema::SemDeclHeader Stub;
        const hir::DefId Def = Session.allocateDefId(*ModOpt, Stub);
        LocalDeclToSessionDef.emplace(Ref.LocalDeclRef.RecordIndex, Def);
        SessionDefToLocalDecl.emplace(Def.packed(), Ref.LocalDeclRef);

        auto FullHeader = decodeOrGetDeclHeader(Session, Ref.LocalDeclRef, Def);
        if (!FullHeader)
        {
            LocalDeclToSessionDef.erase(Ref.LocalDeclRef.RecordIndex);
            SessionDefToLocalDecl.erase(Def.packed());
            return std::unexpected(std::move(FullHeader.error()));
        }
        return Def;
    }

    std::expected<const sema::SemDeclHeader*, MetaError> PackageMetadataStore::decodeOrGetDeclHeader(sema::SemaSession& Session, LocalRef DeclHeaderRef, hir::DefId Def)
    {
        auto Rec = Reader->readRecord(DeclHeaderRef, MetaRecordKind::DeclHeader);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        std::span<const std::uint8_t> StableKey;
        bool HasOwner = false;
        if (!Rec->readFramedBytes(StableKey) || !Rec->readBool(HasOwner))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DeclHeader prefix", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
        }
        SessionDefToStableDeclKey.emplace(Def.packed(), std::vector<std::uint8_t>(StableKey.begin(), StableKey.end()));
        hir::DefId OwnerDef;
        if (HasOwner)
        {
            auto OwnerEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex);
            if (!OwnerEnt)
            {
                return std::unexpected(std::move(OwnerEnt.error()));
            }
            auto ResolvedOwner = resolveWireEntityRef(Session, *OwnerEnt);
            if (!ResolvedOwner)
            {
                return std::unexpected(std::move(ResolvedOwner.error()));
            }
            OwnerDef = *ResolvedOwner;
        }
        LocalRef ScopeRef;
        std::string KindStr;
        LocalRef NameRef;
        std::string VisStr;
        bool IsStatic = false;
        bool IsComptime = false;
        bool IsAsync = false;
        bool IsGenerator = false;
        bool IsTemplate = false;
        bool IsOpaqueFfi = false;
        bool IsSynthesized = false;
        std::uint32_t ExpandedOrder = 0U;
        std::uint64_t LintMask = 0ULL;
        LocalRef HygieneRef;
        LocalRef BodyHygieneRef;
        LocalRef OriginRef;
        bool HasHostInfo = false;
        if (!Rec->readLocalRef(ScopeRef) || !ScopeRef.isWellFormed() || !Rec->readFramedString(KindStr) || !Rec->readLocalRef(NameRef) || !NameRef.isWellFormed() || !Rec->readFramedString(VisStr) || !Rec->readBool(IsStatic) || !Rec->readBool(IsComptime) || !Rec->readBool(IsAsync) || !Rec->readBool(IsGenerator) || !Rec->readBool(IsTemplate) || !Rec->readBool(IsOpaqueFfi) || !Rec->readBool(IsSynthesized) || !Rec->readULEB32(ExpandedOrder) || !Rec->readU64LE(LintMask) || !Rec->readLocalRef(HygieneRef) || !Rec->readLocalRef(BodyHygieneRef) || !Rec->readLocalRef(OriginRef) || !Rec->readBool(HasHostInfo))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DeclHeader body", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
        }
        const auto DeclKind = wire::parseSemDeclKind(KindStr);
        const auto Vis = wire::parseVisibilityWire(VisStr);
        if (!DeclKind || !Vis)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown DeclKind or Visibility in DeclHeader", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
        }

        // Coroutine flag consistency check (schema.md#arch-inkmeta-async).
        const bool IsCallableDecl = (*DeclKind == sema::SemDeclKind::Function || *DeclKind == sema::SemDeclKind::Method || *DeclKind == sema::SemDeclKind::ExplicitInterfaceImplMethod || *DeclKind == sema::SemDeclKind::Closure);
        if ((IsAsync || IsGenerator) && !IsCallableDecl)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "IsAsync/IsGenerator flag set on non-function declaration", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
        }

        core::Name DeclName = core::NAME_None;
        if (!NameRef.isNull())
        {
            auto NameStr = readUtf8String(NameRef);
            if (!NameStr)
            {
                return std::unexpected(std::move(NameStr.error()));
            }
            DeclName = core::NamePool::instance().intern(*NameStr);
        }

        sema::HygieneId HygId;
        if (!HygieneRef.isNull())
        {
            auto H = decodeOrGetHygieneContext(Session, HygieneRef);
            if (!H)
            {
                return std::unexpected(std::move(H.error()));
            }
            HygId = *H;
        }
        sema::HygieneId BodyHygId = HygId;
        if (!BodyHygieneRef.isNull())
        {
            auto H = decodeOrGetHygieneContext(Session, BodyHygieneRef);
            if (!H)
            {
                return std::unexpected(std::move(H.error()));
            }
            BodyHygId = *H;
        }

        sema::DeclOrigin Origin;
        if (!OriginRef.isNull())
        {
            auto OrigRec = Reader->readRecord(OriginRef, MetaRecordKind::TokenOrigin);
            if (!OrigRec)
            {
                return std::unexpected(std::move(OrigRec.error()));
            }
            std::uint16_t OrigPkgOrd = 0U;
            LocalRef ModStrRef;
            LocalRef KwModStrRef;
            LocalRef SrcFileRef;
            std::uint64_t StartOff = 0ULL;
            std::uint64_t EndOff = 0ULL;
            bool HasOrd = false;
            std::uint32_t PrePrune = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            if (!OrigRec->readU16LE(OrigPkgOrd) || !OrigRec->readLocalRef(ModStrRef) || !OrigRec->readLocalRef(KwModStrRef) || !OrigRec->readLocalRef(SrcFileRef) || !OrigRec->readULEB128(StartOff) || !OrigRec->readULEB128(EndOff) || !OrigRec->readBool(HasOrd))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TokenOrigin", OriginRef.SectionKind, OriginRef.RecordIndex));
            }
            if (HasOrd && !OrigRec->readULEB32(PrePrune))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated PrePruneTokenOrdinal", OriginRef.SectionKind, OriginRef.RecordIndex));
            }
            if (!SrcFileRef.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, SrcFileRef);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Origin.Source = *SrcId;
                Origin.Span = core::SourceRange::fromByteOffsets(static_cast<std::size_t>(StartOff), static_cast<std::size_t>(EndOff));
            }
            Origin.KeywordTokenOrdinal = PrePrune;
            const LocalRef EffKwModRef = !KwModStrRef.isNull() ? KwModStrRef : ModStrRef;
            if (!EffKwModRef.isNull())
            {
                if (auto KwModName = readUtf8String(EffKwModRef); KwModName.has_value())
                {
                    if (const auto FoundMod = Session.findModuleByPath(*KwModName))
                    {
                        Origin.KeywordOriginModule = *FoundMod;
                    }
                }
            }
        }

        if (HasHostInfo)
        {
            LocalRef HostModRef;
            if (!Rec->readLocalRef(HostModRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InstantiationHostInfo", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
            }
            if (!HostModRef.isNull())
            {
                if (auto HostModName = readUtf8String(HostModRef); HostModName.has_value())
                {
                    if (const auto FoundMod = Session.findModuleByPath(*HostModName))
                    {
                        Origin.HostDefModule = *FoundMod;
                    }
                }
            }
            auto HostEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex);
            LocalRef HostInstRef;
            if (!HostEnt || !Rec->readLocalRef(HostInstRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InstantiationHostInfo tail", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
            }
            auto HostDef = resolveWireEntityRef(Session, *HostEnt);
            if (HostDef)
            {
                Origin.HostDeclDef = *HostDef;
            }
            if (!HostInstRef.isNull())
            {
                auto HostInst = decodeOrGetMonomorphKey(Session, HostInstRef);
                if (HostInst)
                {
                    Origin.HostInstanceKey = *HostInst;
                }
            }
        }

        std::uint32_t AttrCount = 0U;
        if (!Rec->readULEB32(AttrCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AppliedAttrRefs count", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
        }
        std::vector<LocalRef> AppliedAttrRefList;
        AppliedAttrRefList.reserve(AttrCount);
        for (std::uint32_t I = 0U; I < AttrCount; ++I)
        {
            LocalRef AttrRef;
            if (!Rec->readLocalRef(AttrRef) || !AttrRef.isValid())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid AppliedAttrRef", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
            }
            AppliedAttrRefList.push_back(AttrRef);
        }

        LocalRef DetailRef;
        LocalRef TemplateRef;
        LocalRef SymbolRef;
        std::uint64_t ContentVersion = 0ULL;
        if (!Rec->readLocalRef(DetailRef) || !DetailRef.isWellFormed() || !Rec->readLocalRef(TemplateRef) || !TemplateRef.isWellFormed() || !Rec->readLocalRef(SymbolRef) || !SymbolRef.isWellFormed() || !Rec->readU64LE(ContentVersion) || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DeclHeader tail", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
        }

        if (!DetailRef.isNull())
        {
            DeclDetailRefs[DeclHeaderRef.RecordIndex] = DetailRef;
        }
        if (!TemplateRef.isNull())
        {
            DeclTemplateRefs[DeclHeaderRef.RecordIndex] = TemplateRef;
        }

        // Extract StableDeclOrdinal from the final ULEB32 of StableDeclKeyBytes.
        std::uint32_t StableOrd = 0U;
        if (!StableKey.empty())
        {
            StableOrd = StableKey.back();
        }

        sema::SemDeclHeader* Mutable = Session.getMutableDeclHeader(Def);
        if (Mutable != nullptr)
        {
            Mutable->Def = Def;
            Mutable->OwnerDef = OwnerDef;
            Mutable->InheritedAllowLintMask = LintMask;
            Mutable->Kind = *DeclKind;
            Mutable->Name = DeclName;
            Mutable->Visibility = *Vis;
            Mutable->IsStatic = IsStatic;
            Mutable->IsComptime = IsComptime;
            Mutable->IsAsync = IsAsync;
            Mutable->IsGenerator = IsGenerator;
            Mutable->IsTemplate = IsTemplate;
            Mutable->IsOpaqueFfi = IsOpaqueFfi;
            Mutable->IsSynthesized = IsSynthesized;
            Mutable->ExpandedOrder = ExpandedOrder;
            Mutable->StableDeclOrdinal = StableOrd;
            Mutable->Hygiene = HygId;
            Mutable->BodyHygiene = BodyHygId;
            Mutable->Origin = Origin;
        }

        // Lazily hydrate this declaration's applied attributes and detail record (guarded against cycles).
        // Defer detail hydration while a compound type (e.g. *Self) is actively decoding to avoid false recursion cycles.
        if (!ActiveTypeDecoding.empty())
        {
            if (!HydratedDeclDetails.contains(DeclHeaderRef.RecordIndex))
            {
                DeferredDeclHydrations.emplace_back(DeclHeaderRef, Def);
            }
        }
        else if (!HydratedDeclDetails.contains(DeclHeaderRef.RecordIndex) && ActiveDetailHydration.insert(DeclHeaderRef.RecordIndex).second)
        {
            if (!AppliedAttrRefList.empty())
            {
                std::vector<sema::AppliedAttribute> DecodedApplied;
                DecodedApplied.reserve(AppliedAttrRefList.size());
                sema::DeclAttrSummary Summary;
                bool HasDecodedSummary = false;
                for (std::uint32_t MountOrd = 0U; MountOrd < static_cast<std::uint32_t>(AppliedAttrRefList.size()); ++MountOrd)
                {
                    const LocalRef AttrRef = AppliedAttrRefList[MountOrd];
                    auto ARec = Reader->readRecord(AttrRef, MetaRecordKind::AppliedAttrRecord);
                    if (!ARec)
                    {
                        ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                        return std::unexpected(std::move(ARec.error()));
                    }
                    auto AttrEnt = wire::readWireEntityRef(*ARec, *Reader, ArtifactPath, AttrRef.SectionKind, AttrRef.RecordIndex);
                    LocalRef AttrInstRef;
                    std::string BuiltinStr;
                    std::string RetStr;
                    bool IsEval = false;
                    std::uint32_t EvalArgCount = 0U;
                    if (!AttrEnt || !ARec->readLocalRef(AttrInstRef) || !AttrInstRef.isWellFormed() || !ARec->readFramedString(BuiltinStr) || !ARec->readFramedString(RetStr) || !ARec->readBool(IsEval) || !ARec->readULEB32(EvalArgCount))
                    {
                        ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
                    }
                    auto AttrDefId = resolveWireEntityRef(Session, *AttrEnt);
                    if (!AttrDefId)
                    {
                        ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                        return std::unexpected(std::move(AttrDefId.error()));
                    }
                    const hir::MonomorphKey* AttrInst = nullptr;
                    if (!AttrInstRef.isNull())
                    {
                        auto InstRes = decodeOrGetMonomorphKey(Session, AttrInstRef);
                        if (!InstRes)
                        {
                            ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                            return std::unexpected(std::move(InstRes.error()));
                        }
                        AttrInst = *InstRes;
                    }
                    std::vector<hir::ConstValId> EvalArgs;
                    EvalArgs.reserve(EvalArgCount);
                    for (std::uint32_t AIdx = 0U; AIdx < EvalArgCount; ++AIdx)
                    {
                        LocalRef VRef;
                        if (!ARec->readLocalRef(VRef) || !VRef.isValid())
                        {
                            ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid EvaluatedArg ref in AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
                        }
                        auto VId = decodeOrGetConstVal(Session, VRef);
                        if (!VId)
                        {
                            ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                            return std::unexpected(std::move(VId.error()));
                        }
                        EvalArgs.push_back(*VId);
                    }
                    bool HasSlot = false;
                    std::uint32_t ReadonlySlotId = std::numeric_limits<std::uint32_t>::max();
                    if (!ARec->readBool(HasSlot))
                    {
                        ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HasSlot in AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
                    }
                    if (HasSlot)
                    {
                        std::array<std::uint8_t, 16> SlotUuid{};
                        LocalRef SlotRef;
                        if (!ARec->readUuid(SlotUuid) || !ARec->readLocalRef(SlotRef) || !SlotRef.isValid())
                        {
                            ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AttrRecordSlotRef in AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
                        }
                        auto SlotRes = decodeOrGetAttrRecordSlotId(Session, SlotUuid, SlotRef);
                        if (!SlotRes)
                        {
                            ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                            return std::unexpected(std::move(SlotRes.error()));
                        }
                        ReadonlySlotId = *SlotRes;
                    }
                    LocalRef MatTagRef;
                    LocalRef AOrigRef;
                    if (!ARec->readLocalRef(MatTagRef) || !MatTagRef.isWellFormed() || !ARec->readLocalRef(AOrigRef) || !AOrigRef.isWellFormed() || !ARec->atEnd())
                    {
                        ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AppliedAttrRecord tail", AttrRef.SectionKind, AttrRef.RecordIndex));
                    }
                    sema::AppliedAttribute App;
                    App.Target = sema::MountTarget{sema::InstantiatedDeclKey{Def, nullptr}};
                    App.MountOrdinal = MountOrd;
                    App.AttrDefId = *AttrDefId;
                    App.AttrInstanceKey = AttrInst;
                    App.BuiltinKind = wire::parseBuiltinAttrKind(BuiltinStr).value_or(sema::BuiltinAttrKind::None);
                    App.Retention = wire::parseAttrRetentionKind(RetStr).value_or(sema::AttrRetentionKind::Comptime);
                    App.IsEvaluated = IsEval;
                    App.EvaluatedArgs = Session.hirArena().copySlice<hir::ConstValId>(EvalArgs);
                    App.ReadonlyRecordSlotId = ReadonlySlotId;
                    if (!MatTagRef.isNull())
                    {
                        auto TagVal = decodeOrGetConstVal(Session, MatTagRef);
                        if (!TagVal)
                        {
                            ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                            return std::unexpected(std::move(TagVal.error()));
                        }
                        App.MaterializedRuntimeTagVal = *TagVal;
                    }
                    App.Source = Origin.Source;
                    App.Span = Origin.Span;
                    if (App.BuiltinKind != sema::BuiltinAttrKind::None && App.IsEvaluated)
                    {
                        HasDecodedSummary = true;
                        switch (App.BuiltinKind)
                        {
                        case sema::BuiltinAttrKind::Abi:
                            if (!App.EvaluatedArgs.empty())
                            {
                                if (const auto ParsedAbi = hir::parseAbi(Session.constValPool().get(App.EvaluatedArgs[0]).stringValue()))
                                {
                                    Summary.ExplicitAbi = *ParsedAbi;
                                    Summary.HasExplicitAbi = true;
                                }
                            }
                            break;
                        case sema::BuiltinAttrKind::Repr:
                            if (!App.EvaluatedArgs.empty() && Session.constValPool().get(App.EvaluatedArgs[0]).stringValue() == "C")
                            {
                                Summary.IsReprC = true;
                            }
                            break;
                        case sema::BuiltinAttrKind::Align:
                            if (!App.EvaluatedArgs.empty())
                            {
                                if (const auto Val = Session.constValPool().get(App.EvaluatedArgs[0]).intValue().tryGetUInt64())
                                {
                                    Summary.ExplicitAlign = *Val;
                                }
                            }
                            break;
                        case sema::BuiltinAttrKind::LinkImport:
                            Summary.IsLinkImport = true;
                            if (!App.EvaluatedArgs.empty())
                            {
                                Summary.ExplicitLinkSymbol = Session.constValPool().get(App.EvaluatedArgs[0]).stringValue();
                            }
                            break;
                        case sema::BuiltinAttrKind::LinkExport:
                            Summary.IsLinkExport = true;
                            if (!App.EvaluatedArgs.empty())
                            {
                                Summary.ExplicitLinkSymbol = Session.constValPool().get(App.EvaluatedArgs[0]).stringValue();
                            }
                            break;
                        case sema::BuiltinAttrKind::Inline:
                            if (App.EvaluatedArgs.empty())
                            {
                                Summary.InlineHint = hir::InlineHintKind::Hint;
                            }
                            else
                            {
                                const std::string& Mode = Session.constValPool().get(App.EvaluatedArgs[0]).stringValue();
                                if (Mode == "always")
                                {
                                    Summary.InlineHint = hir::InlineHintKind::Always;
                                }
                                else if (Mode == "never")
                                {
                                    Summary.InlineHint = hir::InlineHintKind::Never;
                                }
                                else
                                {
                                    Summary.InlineHint = hir::InlineHintKind::Hint;
                                }
                            }
                            break;
                        case sema::BuiltinAttrKind::Deprecated:
                            Summary.IsDeprecated = true;
                            if (!App.EvaluatedArgs.empty())
                            {
                                Summary.DeprecatedMessage = Session.constValPool().get(App.EvaluatedArgs[0]).stringValue();
                            }
                            break;
                        case sema::BuiltinAttrKind::Init:
                            Summary.IsInitHook = true;
                            if (!App.EvaluatedArgs.empty())
                            {
                                if (const auto Prio = Session.constValPool().get(App.EvaluatedArgs[0]).intValue().tryGetInt64())
                                {
                                    Summary.InitPriority = *Prio;
                                }
                            }
                            break;
                        case sema::BuiltinAttrKind::Tag:
                            if (!App.EvaluatedArgs.empty())
                            {
                                Summary.ExplicitEnumTagType = Session.constValPool().get(App.EvaluatedArgs[0]).metaTypeValue();
                            }
                            break;
                        default:
                            if (const auto* Desc = sema::builtinAttribute(App.BuiltinKind); Desc != nullptr && Desc->SummaryFlag != nullptr)
                            {
                                Summary.*Desc->SummaryFlag = true;
                            }
                            break;
                        }
                    }
                    DecodedApplied.push_back(App);
                }
                sema::SemaSession::MetadataHydrationGuard Guard(Session);
                if (auto* MutHdr = Session.getMutableDeclHeader(Def))
                {
                    MutHdr->AppliedAttrs = Session.hirArena().copySlice<sema::AppliedAttribute>(DecodedApplied);
                }
                if (HasDecodedSummary)
                {
                    const sema::DeclAttrSummary* StoredSummary = Session.storeDeclAttrSummary(std::move(Summary));
                    Session.storeDecodedHeaderAttrs(Def, StoredSummary);
                }
            }
            if (!DetailRef.isNull())
            {
                auto DetailKind = Reader->recordKind(DetailRef);
                if (DetailKind)
                {
                    switch (*DetailKind)
                    {
                    case MetaRecordKind::FunctionDetail:
                        {
                            auto Res = decodeOrGetFunctionDetail(Session, DetailRef, Def, nullptr);
                            if (!Res)
                            {
                                ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::VarDetail:
                        {
                            auto Res = decodeOrGetVarDetail(Session, DetailRef, Def, nullptr);
                            if (!Res)
                            {
                                ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::TypeAliasDetail:
                        {
                            auto Res = decodeOrGetTypeAliasDetail(Session, DetailRef, Def, nullptr);
                            if (!Res)
                            {
                                ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::EnumVariantDetail:
                        {
                            auto Res = decodeOrGetEnumVariantDetail(Session, DetailRef, Def, nullptr);
                            if (!Res)
                            {
                                ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::NominalTypeDetail:
                        {
                            const auto StrDef = Session.wellKnownItems().tryGet(sema::WellKnownItemKind::StringType);
                            const hir::TypeId NomType = (StrDef && *StrDef == Def) ? Session.typeTable().builtinString() : Session.typeTable().internNominal(Def, hir::TypeFlags::None);
                            auto InfoRes = decodeOrGetNominalTypeInfo(Session, NomType, DetailRef);
                            if (!InfoRes)
                            {
                                ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                                return std::unexpected(std::move(InfoRes.error()));
                            }
                            (void)decodeOrGetLayoutForType(Session, NomType);
                            break;
                        }
                    case MetaRecordKind::ExtendDetail:
                        {
                            auto Res = decodeOrGetExtendDetail(Session, DetailRef, Def);
                            if (!Res)
                            {
                                ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::AttributeDefRecord:
                        {
                            auto Res = decodeOrGetAttributeDef(Session, DetailRef);
                            if (!Res)
                            {
                                ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::DecoratorDefRecord:
                        {
                            auto Res = decodeOrGetDecoratorDef(Session, DetailRef);
                            if (!Res)
                            {
                                ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    default:
                        break;
                    }
                }
            }
            if (!TemplateRef.isNull())
            {
                auto TRes = decodeOrGetTemplateSkeleton(Session, TemplateRef, Def);
                if (!TRes)
                {
                    ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                    return std::unexpected(std::move(TRes.error()));
                }
            }
            const bool IsContainerKind = (*DeclKind == sema::SemDeclKind::Struct || *DeclKind == sema::SemDeclKind::Class || *DeclKind == sema::SemDeclKind::Union || *DeclKind == sema::SemDeclKind::Enum || *DeclKind == sema::SemDeclKind::Interface || *DeclKind == sema::SemDeclKind::Extend);
            if (IsContainerKind)
            {
                auto ShapeRes = decodeOrGetDeclShape(Session, Def, nullptr);
                if (!ShapeRes)
                {
                    ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
                    return std::unexpected(std::move(ShapeRes.error()));
                }
            }
            HydratedDeclDetails.insert(DeclHeaderRef.RecordIndex);
            ActiveDetailHydration.erase(DeclHeaderRef.RecordIndex);
        }
        return Session.findLoadedDeclHeader(Def);
    }

    std::expected<const hir::MonomorphKey*, MetaError> PackageMetadataStore::decodeOrGetMonomorphKey(sema::SemaSession& Session, LocalRef InstanceRecordRef)
    {
        if (const auto It = LocalInstanceToSessionKey.find(InstanceRecordRef.RecordIndex); It != LocalInstanceToSessionKey.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(InstanceRecordRef, MetaRecordKind::InstanceTypeRef);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef EnclosingRef;
        if (!Rec->readLocalRef(EnclosingRef) || !EnclosingRef.isWellFormed())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid EnclosingInstanceRef", InstanceRecordRef.SectionKind, InstanceRecordRef.RecordIndex));
        }
        const hir::MonomorphKey* ParentInst = nullptr;
        if (!EnclosingRef.isNull())
        {
            auto P = decodeOrGetMonomorphKey(Session, EnclosingRef);
            if (!P)
            {
                return std::unexpected(std::move(P.error()));
            }
            ParentInst = *P;
        }
        auto TplEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, InstanceRecordRef.SectionKind, InstanceRecordRef.RecordIndex);
        if (!TplEnt)
        {
            return std::unexpected(std::move(TplEnt.error()));
        }
        auto TplDef = resolveWireEntityRef(Session, *TplEnt);
        if (!TplDef)
        {
            return std::unexpected(std::move(TplDef.error()));
        }

        std::uint32_t ArgCount = 0U;
        if (!Rec->readULEB32(ArgCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalGenericArgs count", InstanceRecordRef.SectionKind, InstanceRecordRef.RecordIndex));
        }
        std::vector<wire::WireGenericArg> RawArgs;
        RawArgs.reserve(ArgCount);
        for (std::uint32_t I = 0U; I < ArgCount; ++I)
        {
            auto Arg = wire::readGenericArgRecord(*Rec, ArtifactPath, InstanceRecordRef.SectionKind, InstanceRecordRef.RecordIndex);
            if (!Arg)
            {
                return std::unexpected(std::move(Arg.error()));
            }
            RawArgs.push_back(std::move(*Arg));
        }

        std::uint32_t FwdCount = 0U;
        if (!Rec->readULEB32(FwdCount) || FwdCount > Rec->remaining())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ForwardModes count", InstanceRecordRef.SectionKind, InstanceRecordRef.RecordIndex));
        }
        std::vector<hir::ForwardMode> FwdModes;
        FwdModes.reserve(FwdCount);
        for (std::uint32_t I = 0U; I < FwdCount; ++I)
        {
            std::uint8_t RawMode = 0U;
            if (!Rec->readU8(RawMode) || RawMode > static_cast<std::uint8_t>(hir::ForwardMode::OwnedRvalue))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid ForwardMode byte", InstanceRecordRef.SectionKind, InstanceRecordRef.RecordIndex));
            }
            FwdModes.push_back(static_cast<hir::ForwardMode>(RawMode));
        }

        std::function<std::expected<hir::GenericArg, MetaError>(const wire::WireGenericArg&)> ConvertArg = [&](const wire::WireGenericArg& W) -> std::expected<hir::GenericArg, MetaError>
        {
            switch (W.Tag)
            {
            case wire::WireGenericArg::Kind::SingleType:
                {
                    auto T = decodeOrGetType(Session, W.TypeRef);
                    if (!T)
                    {
                        return std::unexpected(std::move(T.error()));
                    }
                    return hir::GenericArg::makeType(*T);
                }
            case wire::WireGenericArg::Kind::SingleValue:
                {
                    auto T = decodeOrGetType(Session, W.TypeRef);
                    auto V = decodeOrGetConstVal(Session, W.ValueRef);
                    if (!T || !V)
                    {
                        return std::unexpected(!T ? std::move(T.error()) : std::move(V.error()));
                    }
                    return hir::GenericArg::makeValue(*T, *V);
                }
            case wire::WireGenericArg::Kind::ArgPack:
                {
                    std::vector<hir::GenericArg> Elems;
                    Elems.reserve(W.PackItems.size());
                    for (const auto& Sub : W.PackItems)
                    {
                        auto E = ConvertArg(Sub);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        Elems.push_back(*E);
                    }
                    return hir::GenericArg::makePack(Session.hirArena().copySlice<hir::GenericArg>(Elems));
                }
            }
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid GenericArg kind"));
        };

        std::vector<hir::GenericArg> CanonArgs;
        CanonArgs.reserve(RawArgs.size());
        for (const auto& W : RawArgs)
        {
            auto A = ConvertArg(W);
            if (!A)
            {
                return std::unexpected(std::move(A.error()));
            }
            CanonArgs.push_back(*A);
        }

        hir::MonomorphKey RawKey;
        RawKey.ParentInstance = ParentInst;
        RawKey.TemplateDef = *TplDef;
        RawKey.CanonicalArgs = CanonArgs;
        RawKey.ForwardModes = FwdModes;
        const hir::MonomorphKey* Interned = Session.internMonomorphKey(RawKey);
        LocalInstanceToSessionKey.emplace(InstanceRecordRef.RecordIndex, Interned);
        SessionKeyToLocalInstance.emplace(Interned, InstanceRecordRef);
        return Interned;
    }

    std::expected<hir::TypeId, MetaError> PackageMetadataStore::decodeOrGetType(sema::SemaSession& Session, LocalRef TypeRecordRef)
    {
        if (const auto It = LocalTypeToSessionType.find(TypeRecordRef.RecordIndex); It != LocalTypeToSessionType.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(TypeRecordRef, MetaRecordKind::CanonicalType);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }

        std::string KindStr;
        std::uint32_t FlagCount = 0U;
        if (!Rec->readFramedString(KindStr) || !Rec->readULEB32(FlagCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalType header", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }
        const auto Kind = wire::parseSemTypeKind(KindStr);
        if (!Kind)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown SemTypeKind '" + KindStr + "'", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }
        hir::TypeFlags Flags = hir::TypeFlags::None;
        for (std::uint32_t I = 0U; I < FlagCount; ++I)
        {
            std::string FStr;
            if (!Rec->readFramedString(FStr))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated CanonicalType flag", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
            }
            const auto F = wire::parseTypeFlagName(FStr);
            if (!F)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown TypeFlag '" + FStr + "'", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
            }
            Flags = Flags | *F;
        }

        std::uint32_t BitWidth = 0U;
        bool IsConstQual = false;
        bool IsComptimeLambda = false;
        std::string CodeKindStr;
        LocalRef ElemTypeRef;
        std::uint64_t ArrayLen = 0ULL;
        std::uint32_t TupleCount = 0U;
        if (!Rec->readULEB32(BitWidth) || !Rec->readBool(IsConstQual) || !Rec->readBool(IsComptimeLambda) || !Rec->readFramedString(CodeKindStr) || !Rec->readLocalRef(ElemTypeRef) || !ElemTypeRef.isWellFormed() || !Rec->readULEB128(ArrayLen) || !Rec->readULEB32(TupleCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalType fields", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }
        const auto CodeKind = wire::parseCodeSlotKindWire(CodeKindStr);
        if (!CodeKind)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown CodeSlotKind '" + CodeKindStr + "'", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }
        std::vector<LocalRef> TupleRefs;
        TupleRefs.reserve(TupleCount);
        for (std::uint32_t I = 0U; I < TupleCount; ++I)
        {
            LocalRef TRef;
            if (!Rec->readLocalRef(TRef) || !TRef.isValid())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid TupleElemRef", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
            }
            TupleRefs.push_back(TRef);
        }
        LocalRef FuncSigRef;
        bool HasNominalEnt = false;
        if (!Rec->readLocalRef(FuncSigRef) || !FuncSigRef.isWellFormed() || !Rec->readBool(HasNominalEnt))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalType FuncSig/Nominal flag", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }
        std::optional<WireEntityRef> NominalEnt;
        if (HasNominalEnt)
        {
            auto Ent = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex);
            if (!Ent)
            {
                return std::unexpected(std::move(Ent.error()));
            }
            NominalEnt = std::move(*Ent);
        }
        LocalRef InstRef;
        LocalRef ClosureCapRef;
        LocalRef LayoutRef;
        if (!Rec->readLocalRef(InstRef) || !InstRef.isWellFormed() || !Rec->readLocalRef(ClosureCapRef) || !ClosureCapRef.isWellFormed() || !Rec->readLocalRef(LayoutRef) || !LayoutRef.isWellFormed() || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalType tail", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }

        auto& Types = Session.typeTable();
        hir::TypeId Result;
        switch (*Kind)
        {
        case hir::SemTypeKind::Void:
            Result = Types.builtinVoid();
            break;
        case hir::SemTypeKind::Bool:
            Result = Types.builtinBool();
            break;
        case hir::SemTypeKind::Char:
            Result = Types.builtinChar();
            break;
        case hir::SemTypeKind::Int:
            Result = Types.builtinInt(static_cast<std::uint16_t>(BitWidth), hir::Signedness::Signed);
            break;
        case hir::SemTypeKind::UInt:
            Result = Types.builtinInt(static_cast<std::uint16_t>(BitWidth), hir::Signedness::Unsigned);
            break;
        case hir::SemTypeKind::ISize:
            Result = Types.builtinSizeInt(hir::Signedness::Signed);
            break;
        case hir::SemTypeKind::USize:
            Result = Types.builtinSizeInt(hir::Signedness::Unsigned);
            break;
        case hir::SemTypeKind::Float32:
            Result = Types.builtinFloat(32U);
            break;
        case hir::SemTypeKind::Float64:
            Result = Types.builtinFloat(64U);
            break;
        case hir::SemTypeKind::ComptimeInt:
            Result = Types.builtinComptimeInt();
            break;
        case hir::SemTypeKind::ComptimeFloat:
            Result = Types.builtinComptimeFloat();
            break;
        case hir::SemTypeKind::UntypedNullptr:
            Result = Types.builtinUntypedNullptr();
            break;
        case hir::SemTypeKind::String:
            Result = Types.builtinString();
            break;
        case hir::SemTypeKind::MetaType:
            Result = Types.builtinMetaType();
            break;
        case hir::SemTypeKind::CodeFragment:
            Result = Types.builtinCodeFragment(*CodeKind);
            break;
        case hir::SemTypeKind::Error:
            Result = Types.builtinError();
            break;
        case hir::SemTypeKind::Pointer:
        case hir::SemTypeKind::Reference:
        case hir::SemTypeKind::Slice:
        case hir::SemTypeKind::Array:
            {
                if (ElemTypeRef.isNull())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "missing ElemTypeRef on compound CanonicalType", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
                }
                if (!ActiveTypeDecoding.insert(TypeRecordRef.RecordIndex).second)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "by-value cyclic type definition detected", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
                }
                auto Elem = decodeOrGetType(Session, ElemTypeRef);
                ActiveTypeDecoding.erase(TypeRecordRef.RecordIndex);
                if (!Elem)
                {
                    return std::unexpected(std::move(Elem.error()));
                }
                const hir::Qualifier Qual = IsConstQual ? hir::Qualifier::Const : hir::Qualifier::Mut;
                if (*Kind == hir::SemTypeKind::Pointer)
                {
                    Result = Types.internPointer(*Elem, Qual);
                }
                else if (*Kind == hir::SemTypeKind::Reference)
                {
                    Result = Types.internReference(*Elem, Qual);
                }
                else if (*Kind == hir::SemTypeKind::Slice)
                {
                    Result = Types.internSlice(*Elem, Qual);
                }
                else
                {
                    Result = Types.internArray(*Elem, ArrayLen);
                }
                break;
            }
        case hir::SemTypeKind::Tuple:
            {
                if (!ActiveTypeDecoding.insert(TypeRecordRef.RecordIndex).second)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "cyclic tuple type detected", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
                }
                std::vector<hir::TypeId> Elems;
                Elems.reserve(TupleRefs.size());
                for (const LocalRef TRef : TupleRefs)
                {
                    auto E = decodeOrGetType(Session, TRef);
                    if (!E)
                    {
                        ActiveTypeDecoding.erase(TypeRecordRef.RecordIndex);
                        return std::unexpected(std::move(E.error()));
                    }
                    Elems.push_back(*E);
                }
                ActiveTypeDecoding.erase(TypeRecordRef.RecordIndex);
                Result = Types.internTuple(Elems);
                break;
            }
        case hir::SemTypeKind::Function:
            {
                if (FuncSigRef.isNull())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "missing CanonicalFuncSigRef on Function CanonicalType", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
                }
                auto SigRec = Reader->readRecord(FuncSigRef, MetaRecordKind::CanonicalFuncSig);
                if (!SigRec)
                {
                    return std::unexpected(std::move(SigRec.error()));
                }
                std::string AbiStr;
                std::string SpellStr;
                bool IsVar = false;
                LocalRef RecvRef;
                std::uint32_t PCount = 0U;
                if (!SigRec->readFramedString(AbiStr) || !SigRec->readFramedString(SpellStr) || !SigRec->readBool(IsVar) || !SigRec->readLocalRef(RecvRef) || !RecvRef.isWellFormed() || !SigRec->readULEB32(PCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalFuncSig", FuncSigRef.SectionKind, FuncSigRef.RecordIndex));
                }
                const auto Abi = wire::parseAbiKindWire(AbiStr);
                const auto Spell = wire::parseFuncTypeSpelling(SpellStr);
                if (!Abi || !Spell)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown Abi or Spelling in CanonicalFuncSig", FuncSigRef.SectionKind, FuncSigRef.RecordIndex));
                }
                hir::SemFuncSig Sig;
                Sig.Abi = *Abi;
                Sig.Spelling = *Spell;
                Sig.IsCVariadic = IsVar;
                if (!RecvRef.isNull())
                {
                    auto RT = decodeOrGetType(Session, RecvRef);
                    if (!RT)
                    {
                        return std::unexpected(std::move(RT.error()));
                    }
                    Sig.ReceiverType = *RT;
                }
                std::vector<hir::SemFuncParam> Params;
                Params.reserve(PCount);
                for (std::uint32_t I = 0U; I < PCount; ++I)
                {
                    LocalRef PRef;
                    if (!SigRec->readLocalRef(PRef) || !PRef.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid ParamTypeRef in CanonicalFuncSig", FuncSigRef.SectionKind, FuncSigRef.RecordIndex));
                    }
                    auto PT = decodeOrGetType(Session, PRef);
                    if (!PT)
                    {
                        return std::unexpected(std::move(PT.error()));
                    }
                    Params.push_back({*PT});
                }
                LocalRef RetRef;
                if (!SigRec->readLocalRef(RetRef) || !RetRef.isValid() || !SigRec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid ReturnTypeRef in CanonicalFuncSig", FuncSigRef.SectionKind, FuncSigRef.RecordIndex));
                }
                auto RetT = decodeOrGetType(Session, RetRef);
                if (!RetT)
                {
                    return std::unexpected(std::move(RetT.error()));
                }
                Sig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(Params);
                Sig.ReturnType = *RetT;
                Result = Types.internFunc(Sig);
                break;
            }
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
            {
                if (!NominalEnt)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "missing NominalDeclEntity", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
                }
                auto Def = resolveWireEntityRef(Session, *NominalEnt);
                if (!Def)
                {
                    return std::unexpected(std::move(Def.error()));
                }
                if (*Kind == hir::SemTypeKind::Nominal)
                {
                    Result = Types.internNominal(*Def, Flags);
                }
                else
                {
                    if (InstRef.isNull())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "missing InstanceRef on NominalInstance", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
                    }
                    auto Inst = decodeOrGetMonomorphKey(Session, InstRef);
                    if (!Inst)
                    {
                        return std::unexpected(std::move(Inst.error()));
                    }
                    Result = Types.internNominalInstance(*Def, **Inst, Flags);
                }
                Types.updateNominalFlags(Result, Flags);
                break;
            }
        case hir::SemTypeKind::Closure:
            {
                if (!NominalEnt || FuncSigRef.isNull())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "missing fields on Closure CanonicalType", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
                }
                auto Def = resolveWireEntityRef(Session, *NominalEnt);
                if (!Def)
                {
                    return std::unexpected(std::move(Def.error()));
                }
                const hir::MonomorphKey* EnclosingInst = nullptr;
                if (!InstRef.isNull())
                {
                    auto Inst = decodeOrGetMonomorphKey(Session, InstRef);
                    if (!Inst)
                    {
                        return std::unexpected(std::move(Inst.error()));
                    }
                    EnclosingInst = *Inst;
                }
                // Decode call signature & capture fields.
                auto SigRec = Reader->readRecord(FuncSigRef, MetaRecordKind::CanonicalFuncSig);
                if (!SigRec)
                {
                    return std::unexpected(std::move(SigRec.error()));
                }
                std::string AbiStr;
                std::string SpellStr;
                bool IsVar = false;
                LocalRef RecvRef;
                std::uint32_t PCount = 0U;
                if (!SigRec->readFramedString(AbiStr) || !SigRec->readFramedString(SpellStr) || !SigRec->readBool(IsVar) || !SigRec->readLocalRef(RecvRef) || !SigRec->readULEB32(PCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Closure CanonicalFuncSig", FuncSigRef.SectionKind, FuncSigRef.RecordIndex));
                }
                hir::SemFuncSig CallSig;
                CallSig.Abi = wire::parseAbiKindWire(AbiStr).value_or(hir::AbiKind::Ink);
                CallSig.Spelling = wire::parseFuncTypeSpelling(SpellStr).value_or(frontend::ast::FuncTypeSpelling::Func);
                CallSig.IsCVariadic = IsVar;
                std::vector<hir::SemFuncParam> Params;
                for (std::uint32_t I = 0U; I < PCount; ++I)
                {
                    LocalRef PRef;
                    if (!SigRec->readLocalRef(PRef))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated Closure param type", FuncSigRef.SectionKind, FuncSigRef.RecordIndex));
                    }
                    auto PT = decodeOrGetType(Session, PRef);
                    if (!PT)
                    {
                        return std::unexpected(std::move(PT.error()));
                    }
                    Params.push_back({*PT});
                }
                LocalRef RetRef;
                if (!SigRec->readLocalRef(RetRef) || !SigRec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated Closure return type", FuncSigRef.SectionKind, FuncSigRef.RecordIndex));
                }
                auto RetT = decodeOrGetType(Session, RetRef);
                if (!RetT)
                {
                    return std::unexpected(std::move(RetT.error()));
                }
                CallSig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(Params);
                CallSig.ReturnType = *RetT;

                std::vector<hir::FieldMeta> Captures;
                if (!ClosureCapRef.isNull())
                {
                    auto CapRec = Reader->readRecord(ClosureCapRef, MetaRecordKind::ClosureCaptureDetail);
                    if (!CapRec)
                    {
                        return std::unexpected(std::move(CapRec.error()));
                    }
                    std::uint32_t CapCount = 0U;
                    if (!CapRec->readULEB32(CapCount))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ClosureCaptureDetail", ClosureCapRef.SectionKind, ClosureCapRef.RecordIndex));
                    }
                    for (std::uint32_t I = 0U; I < CapCount; ++I)
                    {
                        LocalRef NRef;
                        LocalRef TRef;
                        bool IsC = false;
                        bool IsR = false;
                        bool IsM = false;
                        if (!CapRec->readLocalRef(NRef) || !CapRec->readLocalRef(TRef) || !CapRec->readBool(IsC) || !CapRec->readBool(IsR) || !CapRec->readBool(IsM))
                        {
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed capture field", ClosureCapRef.SectionKind, ClosureCapRef.RecordIndex));
                        }
                        auto NStr = readUtf8String(NRef);
                        auto FT = decodeOrGetType(Session, TRef);
                        if (!NStr || !FT)
                        {
                            return std::unexpected(!NStr ? std::move(NStr.error()) : std::move(FT.error()));
                        }
                        hir::FieldMeta FM;
                        FM.Name = core::NamePool::instance().intern(*NStr);
                        FM.FieldType = *FT;
                        FM.IsConst = IsC;
                        FM.IsRef = IsR;
                        FM.IsMutableAttr = IsM;
                        Captures.push_back(FM);
                    }
                }
                Result = Types.internClosure(*Def, EnclosingInst, Captures, CallSig, IsComptimeLambda);
                break;
            }
        }

        LocalTypeToSessionType.emplace(TypeRecordRef.RecordIndex, Result);
        SessionTypeToLocalType.emplace(Result.Index, TypeRecordRef);
        if (!LayoutRef.isNull() && *Kind != hir::SemTypeKind::Slice)
        {
            if (!ActiveTypeDecoding.empty())
            {
                DeferredLayoutHydrations.emplace_back(Result, LayoutRef);
            }
            else
            {
                if (auto LRes = decodeOrGetTypeLayout(Session, Result, LayoutRef); !LRes)
                {
                    return std::unexpected(std::move(LRes.error()));
                }
            }
        }
        if (ActiveTypeDecoding.empty() && (!DeferredDeclHydrations.empty() || !DeferredLayoutHydrations.empty()))
        {
            while (!DeferredDeclHydrations.empty() || !DeferredLayoutHydrations.empty())
            {
                while (!DeferredDeclHydrations.empty())
                {
                    const auto [PendingRef, PendingDef] = DeferredDeclHydrations.back();
                    DeferredDeclHydrations.pop_back();
                    if (!HydratedDeclDetails.contains(PendingRef.RecordIndex))
                    {
                        if (auto Res = decodeOrGetDeclHeader(Session, PendingRef, PendingDef); !Res)
                        {
                            return std::unexpected(std::move(Res.error()));
                        }
                    }
                }
                while (!DeferredLayoutHydrations.empty())
                {
                    const auto [PendingType, PendingLayoutRef] = DeferredLayoutHydrations.back();
                    DeferredLayoutHydrations.pop_back();
                    if (Session.findComputedLayout(PendingType) == nullptr)
                    {
                        if (auto LRes = decodeOrGetTypeLayout(Session, PendingType, PendingLayoutRef); !LRes)
                        {
                            return std::unexpected(std::move(LRes.error()));
                        }
                    }
                }
            }
        }
        return Result;
    }

    std::expected<hir::ConstValId, MetaError> PackageMetadataStore::decodeOrGetConstVal(sema::SemaSession& Session, LocalRef ValueRecordRef)
    {
        if (const auto It = LocalValToSessionVal.find(ValueRecordRef.RecordIndex); It != LocalValToSessionVal.end())
        {
            return It->second;
        }
        if (!ActiveConstDecoding.insert(ValueRecordRef.RecordIndex).second)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "cyclic by-value ConstVal reference detected", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
        }

        auto Kind = Reader->recordKind(ValueRecordRef);
        if (!Kind)
        {
            ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
            return std::unexpected(std::move(Kind.error()));
        }

        sema::ComptimeValue Val;
        if (*Kind == MetaRecordKind::ConstScalarOrString)
        {
            auto Rec = Reader->readRecord(ValueRecordRef, MetaRecordKind::ConstScalarOrString);
            if (!Rec)
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(std::move(Rec.error()));
            }
            LocalRef TypeRef;
            std::string Variant;
            if (!Rec->readLocalRef(TypeRef) || !TypeRef.isValid() || !Rec->readFramedString(Variant))
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstScalarOrString header", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            auto Type = decodeOrGetType(Session, TypeRef);
            if (!Type)
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(std::move(Type.error()));
            }
            const auto& SemT = Session.typeTable().get(*Type);
            if (Variant == "Uninitialized")
            {
                Val = sema::ComptimeValue::makeUninitialized(*Type);
            }
            else if (Variant == "Bits")
            {
                std::uint32_t Bits = 0U;
                std::span<const std::uint8_t> Raw;
                if (!Rec->readULEB32(Bits) || !Rec->readFramedBytes(Raw))
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Bits scalar payload", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                // Validate bit width against TypeRef and IntegerBits::MaxBitWidth (schema.md#arch-inkmeta-values).
                const std::uint32_t ExpectedBytes = (Bits + 7U) / 8U;
                if (Bits == 0U || Bits > core::IntegerBits::MaxBitWidth || Raw.size() != ExpectedBytes)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid bit width or byte count in ConstScalarOrString.Bits", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                if ((Bits % 8U) != 0U)
                {
                    const std::uint8_t Mask = static_cast<std::uint8_t>((1U << (Bits % 8U)) - 1U);
                    if ((Raw.back() & ~Mask) != 0U)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "non-zero unused top bits in ConstScalarOrString.Bits", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                }
                if (SemT.Kind == hir::SemTypeKind::Bool)
                {
                    if (Bits != 1U && Bits != 8U)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Bool Bits width mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    Val = sema::ComptimeValue::makeBool(*Type, Raw[0] != 0U);
                }
                else if (SemT.Kind == hir::SemTypeKind::Char)
                {
                    if (Bits != 32U)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Char Bits width mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    std::uint32_t Cp = 0U;
                    std::memcpy(&Cp, Raw.data(), 4U);
                    Val = sema::ComptimeValue::makeChar(*Type, static_cast<char32_t>(Cp));
                }
                else if (SemT.Kind == hir::SemTypeKind::Float32)
                {
                    if (Bits != 32U)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Float32 Bits width mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    std::uint32_t FBits = 0U;
                    std::memcpy(&FBits, Raw.data(), 4U);
                    Val = sema::ComptimeValue::makeFloat32Bits(*Type, FBits);
                }
                else if (SemT.Kind == hir::SemTypeKind::Float64)
                {
                    if (Bits != 64U)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Float64 Bits width mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    std::uint64_t DBits = 0ULL;
                    std::memcpy(&DBits, Raw.data(), 8U);
                    Val = sema::ComptimeValue::makeFloat64Bits(*Type, DBits);
                }
                else if (SemT.Kind == hir::SemTypeKind::Int || SemT.Kind == hir::SemTypeKind::UInt || SemT.Kind == hir::SemTypeKind::ISize || SemT.Kind == hir::SemTypeKind::USize || SemT.Kind == hir::SemTypeKind::ComptimeInt || SemT.Kind == hir::SemTypeKind::Nominal || SemT.Kind == hir::SemTypeKind::NominalInstance)
                {
                    bool Signed = (SemT.Kind == hir::SemTypeKind::Int || SemT.Kind == hir::SemTypeKind::ISize || SemT.Kind == hir::SemTypeKind::ComptimeInt);
                    if (SemT.Kind == hir::SemTypeKind::Nominal || SemT.Kind == hir::SemTypeKind::NominalInstance)
                    {
                        const auto* NomHdr = Session.findLoadedDeclHeader(SemT.NominalDef);
                        if (NomHdr == nullptr || NomHdr->Kind != sema::SemDeclKind::Enum)
                        {
                            ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Bits payload incompatible with non-enum nominal type", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                        }
                        Signed = true;
                        if (const auto* NomInfo = Session.layoutTable().findNominalInfo(*Type); NomInfo != nullptr && NomInfo->EnumTagType.valid())
                        {
                            const auto& TagT = Session.typeTable().get(NomInfo->EnumTagType);
                            Signed = (TagT.Kind == hir::SemTypeKind::Int || TagT.Kind == hir::SemTypeKind::ISize);
                            const std::uint32_t ExpectedBits = hir::integerBitWidth(TagT, Session.target());
                            if (ExpectedBits != 0U && Bits != ExpectedBits)
                            {
                                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "enum Bits width mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                            }
                        }
                    }
                    else if (SemT.Kind != hir::SemTypeKind::ComptimeInt)
                    {
                        const std::uint32_t ExpectedBits = hir::integerBitWidth(SemT, Session.target());
                        if (Bits != ExpectedBits)
                        {
                            ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "integer Bits width (" + std::to_string(Bits) + ") does not match type width (" + std::to_string(ExpectedBits) + ")", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                        }
                    }
                    std::array<std::uint64_t, 4> Limbs{};
                    std::memcpy(Limbs.data(), Raw.data(), std::min<std::size_t>(Raw.size(), 32U));
                    const auto IntBits = core::IntegerBits::fromWords(Bits, Limbs);
                    if (!IntBits)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid IntegerBits width in ConstScalarOrString.Bits", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    Val = Signed ? sema::ComptimeValue::makeSignedInt(*Type, *IntBits) : sema::ComptimeValue::makeUnsignedInt(*Type, *IntBits);
                }
                else if (SemT.Kind == hir::SemTypeKind::Void)
                {
                    Val = sema::ComptimeValue::makeVoid(*Type);
                }
                else
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Bits payload incompatible with type kind", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
            }
            else if (Variant == "String")
            {
                LocalRef StrRef;
                if (!Rec->readLocalRef(StrRef) || !StrRef.isValid())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid String ref in ConstScalarOrString", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto Text = readUtf8String(StrRef);
                if (!Text)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(Text.error()));
                }
                Val = (SemT.Kind == hir::SemTypeKind::ComptimeFloat) ? sema::ComptimeValue::makeUntypedFloatLiteral(*Type, std::move(*Text)) : sema::ComptimeValue::makeString(*Type, std::move(*Text));
            }
            else if (Variant == "Bytes")
            {
                LocalRef BlobRef;
                if (!Rec->readLocalRef(BlobRef) || !BlobRef.isValid())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid Bytes ref in ConstScalarOrString", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto Bytes = readBlobBytes(BlobRef);
                if (!Bytes)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(Bytes.error()));
                }
                Val = sema::ComptimeValue::makePackedAggregate(*Type, std::make_shared<const std::vector<std::uint8_t>>(std::move(*Bytes)));
            }
            else
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown ConstScalarOrString variant '" + Variant + "'", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (!Rec->atEnd())
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in ConstScalarOrString", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
        }
        else if (*Kind == MetaRecordKind::ConstAggregateOrUnion)
        {
            auto Rec = Reader->readRecord(ValueRecordRef, MetaRecordKind::ConstAggregateOrUnion);
            if (!Rec)
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(std::move(Rec.error()));
            }
            LocalRef TypeRef;
            std::uint32_t ElemCount = 0U;
            if (!Rec->readLocalRef(TypeRef) || !TypeRef.isValid() || !Rec->readULEB32(ElemCount))
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstAggregateOrUnion header", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            auto Type = decodeOrGetType(Session, TypeRef);
            if (!Type)
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(std::move(Type.error()));
            }
            std::vector<sema::ComptimeValue> Elems;
            Elems.reserve(ElemCount);
            for (std::uint32_t I = 0U; I < ElemCount; ++I)
            {
                LocalRef ElemRef;
                if (!Rec->readLocalRef(ElemRef) || !ElemRef.isValid())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid element ref in ConstAggregateOrUnion", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto SubId = decodeOrGetConstVal(Session, ElemRef);
                if (!SubId)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(SubId.error()));
                }
                Elems.push_back(Session.constValPool().get(*SubId));
            }
            std::uint32_t ActiveUnionIdx = sema::ComptimeValue::InvalidIndex;
            LocalRef DynClassRef;
            bool HasBoundMember = false;
            if (!Rec->readULEB32(ActiveUnionIdx) || !Rec->readLocalRef(DynClassRef) || !DynClassRef.isWellFormed() || !Rec->readBool(HasBoundMember))
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstAggregateOrUnion tail", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            hir::DefId HiddenMemberDef;
            const hir::MonomorphKey* HiddenMemberInst = nullptr;
            if (HasBoundMember)
            {
                auto MEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex);
                LocalRef MInstRef;
                if (!MEnt || !Rec->readLocalRef(MInstRef) || !MInstRef.isWellFormed())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HiddenBoundMember", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto ResolvedM = resolveWireEntityRef(Session, *MEnt);
                if (!ResolvedM)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(ResolvedM.error()));
                }
                HiddenMemberDef = *ResolvedM;
                if (!MInstRef.isNull())
                {
                    auto Inst = decodeOrGetMonomorphKey(Session, MInstRef);
                    if (!Inst)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(std::move(Inst.error()));
                    }
                    HiddenMemberInst = *Inst;
                }
            }
            LocalRef HiddenOwnerTypeRef;
            bool HasAttrSlot = false;
            std::array<std::uint8_t, 16> AttrUuid{};
            LocalRef AttrSlotRef;
            LocalRef StageViewRef;
            if (!Rec->readLocalRef(HiddenOwnerTypeRef) || !HiddenOwnerTypeRef.isWellFormed() || !Rec->readBool(HasAttrSlot))
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HiddenBoundOwnerType or AttrSlot", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (HasAttrSlot && (!Rec->readUuid(AttrUuid) || !Rec->readLocalRef(AttrSlotRef) || !AttrSlotRef.isValid()))
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HiddenAttrRecordSlot", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (!Rec->readLocalRef(StageViewRef) || !StageViewRef.isWellFormed() || !Rec->atEnd())
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StageViewRef in ConstAggregateOrUnion", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }

            if (ActiveUnionIdx != sema::ComptimeValue::InvalidIndex)
            {
                if (Elems.size() != 1U)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "union ConstAggregateOrUnion must contain exactly 1 active element", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                Val = sema::ComptimeValue::makeUnion(*Type, ActiveUnionIdx, std::move(Elems[0]));
            }
            else
            {
                Val = sema::ComptimeValue::makeAggregate(*Type, std::move(Elems));
            }
            if (!DynClassRef.isNull())
            {
                auto DT = decodeOrGetType(Session, DynClassRef);
                if (!DT)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(DT.error()));
                }
                Val.DynamicClassType = *DT;
            }
            Val.HiddenBoundMemberDef = HiddenMemberDef;
            Val.HiddenBoundMemberInstance = HiddenMemberInst;
            if (!HiddenOwnerTypeRef.isNull())
            {
                auto OT = decodeOrGetType(Session, HiddenOwnerTypeRef);
                if (!OT)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(OT.error()));
                }
                Val.HiddenBoundOwnerType = *OT;
            }
            if (HasAttrSlot)
            {
                auto SlotId = decodeOrGetAttrRecordSlotId(Session, AttrUuid, AttrSlotRef);
                if (!SlotId)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(SlotId.error()));
                }
                Val.HiddenAttrRecordSlotId = *SlotId;
            }
        }
        else if (*Kind == MetaRecordKind::ConstMetaHandle)
        {
            auto Rec = Reader->readRecord(ValueRecordRef, MetaRecordKind::ConstMetaHandle);
            if (!Rec)
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(std::move(Rec.error()));
            }
            LocalRef TypeRef;
            std::string Variant;
            if (!Rec->readLocalRef(TypeRef) || !TypeRef.isValid() || !Rec->readFramedString(Variant))
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstMetaHandle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            auto Type = decodeOrGetType(Session, TypeRef);
            if (!Type)
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(std::move(Type.error()));
            }
            if (Variant == "Type" || Variant == "RuntimeTypeInfoVal")
            {
                LocalRef TargetTRef;
                if (!Rec->readLocalRef(TargetTRef) || !TargetTRef.isValid() || !Rec->atEnd())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Type/RuntimeTypeInfoVal handle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto TargetT = decodeOrGetType(Session, TargetTRef);
                if (!TargetT)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(TargetT.error()));
                }
                Val = (Variant == "Type") ? sema::ComptimeValue::makeMetaType(*Type, *TargetT) : sema::ComptimeValue::makeRuntimeTypeInfo(*Type, *TargetT);
            }
            else if (Variant == "Code")
            {
                std::array<std::uint8_t, 16> FragUuid{};
                LocalRef FragRef;
                if (!Rec->readUuid(FragUuid) || !Rec->readLocalRef(FragRef) || !FragRef.isValid() || !Rec->atEnd())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Code handle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                PackageMetadataStore* OriginStore = Registry.findPackageByBuildUuid(FragUuid);
                if (OriginStore == nullptr)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "missing origin package for CodeFragment handle"));
                }
                auto FragId = OriginStore->decodeOrGetCodeFragmentId(Session, FragRef);
                if (!FragId)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(FragId.error()));
                }
                Val = sema::ComptimeValue::makeCodeFragment(*Type, FragId->Index);
            }
            else if (Variant == "AttrInfoHandle")
            {
                std::array<std::uint8_t, 16> AttrUuid{};
                LocalRef SlotRef;
                if (!Rec->readUuid(AttrUuid) || !Rec->readLocalRef(SlotRef) || !SlotRef.isValid() || !Rec->atEnd())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AttrInfoHandle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto SlotId = decodeOrGetAttrRecordSlotId(Session, AttrUuid, SlotRef);
                if (!SlotId)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(SlotId.error()));
                }
                Val = sema::ComptimeValue::makeAttrInfoHandle(*Type, *SlotId);
            }
            else if (Variant == "FuncValue")
            {
                auto MEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex);
                LocalRef MInstRef;
                LocalRef ClosTypeRef;
                std::uint32_t CapCount = 0U;
                if (!MEnt || !Rec->readLocalRef(MInstRef) || !MInstRef.isWellFormed() || !Rec->readLocalRef(ClosTypeRef) || !ClosTypeRef.isWellFormed() || !Rec->readULEB32(CapCount))
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed FuncValue handle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto FuncDef = resolveWireEntityRef(Session, *MEnt);
                if (!FuncDef)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(FuncDef.error()));
                }
                const hir::MonomorphKey* Inst = nullptr;
                if (!MInstRef.isNull())
                {
                    auto IRes = decodeOrGetMonomorphKey(Session, MInstRef);
                    if (!IRes)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(std::move(IRes.error()));
                    }
                    Inst = *IRes;
                }
                std::vector<sema::ComptimeValue> Caps;
                for (std::uint32_t I = 0U; I < CapCount; ++I)
                {
                    LocalRef CRef;
                    if (!Rec->readLocalRef(CRef) || !CRef.isValid())
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid capture ref in FuncValue", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    auto CId = decodeOrGetConstVal(Session, CRef);
                    if (!CId)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(std::move(CId.error()));
                    }
                    Caps.push_back(Session.constValPool().get(*CId));
                }
                if (!Rec->atEnd())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in FuncValue handle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                sema::ConstPtrVal EntryPtr;
                EntryPtr.Origin = sema::PtrOriginKind::FunctionSym;
                EntryPtr.TargetSymbolDef = *FuncDef;
                EntryPtr.TargetInstance = Inst;
                std::shared_ptr<sema::ComptimeValue> InlineEnv;
                if (!ClosTypeRef.isNull())
                {
                    auto CT = decodeOrGetType(Session, ClosTypeRef);
                    if (!CT)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(std::move(CT.error()));
                    }
                    InlineEnv = std::make_shared<sema::ComptimeValue>(sema::ComptimeValue::makeAggregate(*CT, std::move(Caps)));
                }
                Val = sema::ComptimeValue::makeFuncValue(*Type, EntryPtr, {}, std::move(InlineEnv));
            }
            else
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown ConstMetaHandle variant '" + Variant + "'", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
        }
        else if (*Kind == MetaRecordKind::ConstSymbolicPtrOrSlice)
        {
            auto Rec = Reader->readRecord(ValueRecordRef, MetaRecordKind::ConstSymbolicPtrOrSlice);
            if (!Rec)
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(std::move(Rec.error()));
            }
            LocalRef TypeRef;
            std::string TargetVariant;
            if (!Rec->readLocalRef(TypeRef) || !TypeRef.isValid() || !Rec->readFramedString(TargetVariant))
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstSymbolicPtrOrSlice", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            auto Type = decodeOrGetType(Session, TypeRef);
            if (!Type)
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(std::move(Type.error()));
            }
            sema::ConstPtrVal Ptr;
            if (TargetVariant == "Null")
            {
                Ptr = sema::ConstPtrVal::makeNull();
            }
            else if (TargetVariant == "StaticGlobal")
            {
                auto GEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex);
                LocalRef GInstRef;
                if (!GEnt || !Rec->readLocalRef(GInstRef) || !GInstRef.isWellFormed())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StaticGlobal pointer target", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto GDef = resolveWireEntityRef(Session, *GEnt);
                if (!GDef)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(GDef.error()));
                }
                Ptr.Origin = sema::PtrOriginKind::StaticGlobal;
                Ptr.TargetSymbolDef = *GDef;
                if (!GInstRef.isNull())
                {
                    auto Inst = decodeOrGetMonomorphKey(Session, GInstRef);
                    if (!Inst)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(std::move(Inst.error()));
                    }
                    Ptr.TargetInstance = *Inst;
                }
            }
            else if (TargetVariant == "FunctionSym")
            {
                std::string EntryKind;
                if (!Rec->readFramedString(EntryKind))
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed FunctionSym entry tag", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                Ptr.Origin = sema::PtrOriginKind::FunctionSym;
                if (EntryKind == "Declared")
                {
                    auto FEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex);
                    LocalRef FInstRef;
                    if (!FEnt || !Rec->readLocalRef(FInstRef) || !FInstRef.isWellFormed())
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Declared FunctionSym", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    auto FDef = resolveWireEntityRef(Session, *FEnt);
                    if (!FDef)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(std::move(FDef.error()));
                    }
                    Ptr.TargetSymbolDef = *FDef;
                    if (!FInstRef.isNull())
                    {
                        auto Inst = decodeOrGetMonomorphKey(Session, FInstRef);
                        if (!Inst)
                        {
                            ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                            return std::unexpected(std::move(Inst.error()));
                        }
                        Ptr.TargetInstance = *Inst;
                    }
                }
                else if (EntryKind == "ClosureEntry")
                {
                    LocalRef ClosTRef;
                    LocalRef TargetFuncTRef;
                    if (!Rec->readLocalRef(ClosTRef) || !ClosTRef.isValid() || !Rec->readLocalRef(TargetFuncTRef) || !TargetFuncTRef.isValid())
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ClosureEntry FunctionSym", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    auto ClosT = decodeOrGetType(Session, ClosTRef);
                    auto TargetFT = decodeOrGetType(Session, TargetFuncTRef);
                    if (!ClosT || !TargetFT)
                    {
                        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                        return std::unexpected(!ClosT ? std::move(ClosT.error()) : std::move(TargetFT.error()));
                    }
                    Ptr.ClosureEntry = sema::ComptimeClosureEntry{*ClosT, *TargetFT};
                }
                else
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown FunctionEntry variant", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
            }
            else if (TargetVariant == "ReadonlySequence" || TargetVariant == "ComptimeReadonlyCopy" || TargetVariant == "RetainedStringBytes")
            {
                std::array<std::uint8_t, 16> SlotUuid{};
                LocalRef SlotRef;
                if (!Rec->readUuid(SlotUuid) || !Rec->readLocalRef(SlotRef) || !SlotRef.isValid())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed readonly slot pointer target", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                PackageMetadataStore* OriginStore = Registry.findPackageByBuildUuid(SlotUuid);
                if (OriginStore == nullptr)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "missing origin package for ComptimeReadonlySlot"));
                }
                auto SlotId = OriginStore->decodeOrGetComptimeReadonlySlotId(Session, SlotRef);
                if (!SlotId)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(SlotId.error()));
                }
                Ptr.Origin = (TargetVariant == "ReadonlySequence") ? sema::PtrOriginKind::ReadonlySequence : (TargetVariant == "RetainedStringBytes" ? sema::PtrOriginKind::RetainedStringBytes : sema::PtrOriginKind::ComptimeReadonlyCopy);
                Ptr.AllocOrBlobId = *SlotId;
            }
            else if (TargetVariant == "StaticReadonlyBytes")
            {
                LocalRef BlobRef;
                if (!Rec->readLocalRef(BlobRef) || !BlobRef.isValid())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StaticReadonlyBytes target", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto Bytes = readBlobBytes(BlobRef);
                if (!Bytes)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(Bytes.error()));
                }
                Ptr.Origin = sema::PtrOriginKind::StaticReadonlyBytes;
                Ptr.AllocOrBlobId = Session.constValPool().internReadonlyBytes(std::move(*Bytes));
            }
            else if (TargetVariant == "AttrRecordSlot")
            {
                std::array<std::uint8_t, 16> AttrUuid{};
                LocalRef SlotRef;
                if (!Rec->readUuid(AttrUuid) || !Rec->readLocalRef(SlotRef) || !SlotRef.isValid())
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AttrRecordSlot pointer target", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto SlotId = decodeOrGetAttrRecordSlotId(Session, AttrUuid, SlotRef);
                if (!SlotId)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(SlotId.error()));
                }
                Ptr.Origin = sema::PtrOriginKind::AttrRecordSlot;
                Ptr.AllocOrBlobId = *SlotId;
            }
            else
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown PtrOrigin variant '" + TargetVariant + "'", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }

            LocalRef IfaceRef;
            LocalRef ImplRef;
            bool IsReadonly = true;
            bool HasSliceLen = false;
            std::uint64_t SliceLen = 0ULL;
            bool UsesLogical = false;
            std::uint64_t ByteOff = 0ULL;
            std::uint64_t SlotIdx = 0ULL;
            std::uint32_t PathCount = 0U;
            if (!Rec->readLocalRef(IfaceRef) || !IfaceRef.isWellFormed() || !Rec->readLocalRef(ImplRef) || !ImplRef.isWellFormed() || !Rec->readBool(IsReadonly) || !Rec->readBool(HasSliceLen))
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstSymbolicPtrOrSlice metadata", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (HasSliceLen && !Rec->readULEB128(SliceLen))
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated SliceLength", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (!Rec->readBool(UsesLogical) || !Rec->readULEB128(ByteOff) || !Rec->readULEB128(SlotIdx) || !Rec->readULEB32(PathCount) || PathCount > Rec->remaining())
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstSymbolicPtrOrSlice position", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            Ptr.Position.UsesLogicalSlot = UsesLogical;
            Ptr.Position.ByteOffset = ByteOff;
            Ptr.Position.SlotIndex = SlotIdx;
            Ptr.Position.SubobjectPath.reserve(PathCount);
            for (std::uint32_t I = 0U; I < PathCount; ++I)
            {
                std::uint64_t Step = 0ULL;
                if (!Rec->readULEB128(Step))
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated SubobjectPath entry", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                Ptr.Position.SubobjectPath.push_back(Step);
            }
            if (!Rec->readULEB128(Ptr.Position.InnerByteOffset) || !Rec->atEnd())
            {
                ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InnerByteOffset in ConstSymbolicPtrOrSlice", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            Ptr.IsReadonly = IsReadonly;
            if (!IfaceRef.isNull())
            {
                auto IT = decodeOrGetType(Session, IfaceRef);
                if (!IT)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(IT.error()));
                }
                Ptr.TargetInterfaceType = *IT;
            }
            if (!ImplRef.isNull())
            {
                auto ST = decodeOrGetType(Session, ImplRef);
                if (!ST)
                {
                    ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
                    return std::unexpected(std::move(ST.error()));
                }
                Ptr.InterfaceImplType = *ST;
            }
            Val = HasSliceLen ? sema::ComptimeValue::makeSliceView(*Type, std::move(Ptr), SliceLen) : sema::ComptimeValue::makePointer(*Type, std::move(Ptr));
        }
        else
        {
            ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "expected ConstVal record kind", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
        }

        ActiveConstDecoding.erase(ValueRecordRef.RecordIndex);
        const hir::ConstValId Id = Session.constValPool().intern(std::move(Val));
        LocalValToSessionVal.emplace(ValueRecordRef.RecordIndex, Id);
        return Id;
    }

    std::expected<std::uint32_t, MetaError> PackageMetadataStore::decodeOrGetComptimeReadonlySlotId(sema::SemaSession& Session, LocalRef SlotRef)
    {
        if (const auto It = DecodedReadonlySlotIds.find(SlotRef.RecordIndex); It != DecodedReadonlySlotIds.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(SlotRef, MetaRecordKind::ComptimeReadonlySlot);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef ElemTypeRef;
        std::uint32_t Count = 0U;
        if (!Rec->readLocalRef(ElemTypeRef) || !ElemTypeRef.isValid() || !Rec->readULEB32(Count))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ComptimeReadonlySlot", SlotRef.SectionKind, SlotRef.RecordIndex));
        }
        auto ElemType = decodeOrGetType(Session, ElemTypeRef);
        if (!ElemType)
        {
            return std::unexpected(std::move(ElemType.error()));
        }
        sema::ComptimeReadonlySlot Slot;
        Slot.ElementType = *ElemType;
        Slot.LogicalLength = Count;
        Slot.Elements.reserve(Count);
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            LocalRef VRef;
            if (!Rec->readLocalRef(VRef) || !VRef.isValid())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid value ref in ComptimeReadonlySlot", SlotRef.SectionKind, SlotRef.RecordIndex));
            }
            auto VId = decodeOrGetConstVal(Session, VRef);
            if (!VId)
            {
                return std::unexpected(std::move(VId.error()));
            }
            Slot.Elements.push_back(Session.constValPool().get(*VId));
        }
        if (!Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in ComptimeReadonlySlot", SlotRef.SectionKind, SlotRef.RecordIndex));
        }
        const std::uint32_t Id = Session.constValPool().internReadonlySlot(std::move(Slot));
        DecodedReadonlySlotIds.emplace(SlotRef.RecordIndex, Id);
        return Id;
    }

    std::expected<std::uint32_t, MetaError> PackageMetadataStore::decodeOrGetAttrRecordSlotId(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef OriginSlotRef)
    {
        return Registry.resolveOrDecodeAttrRecordSlot(Session, OriginBuildUuid, OriginSlotRef);
    }

    std::expected<const sema::SemFunctionDetail*, MetaError> PackageMetadataStore::decodeOrGetFunctionDetail(sema::SemaSession& Session, LocalRef FuncDetailRef, hir::DefId FuncDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Existing = Session.findFunctionDetail(FuncDef, Instance))
        {
            return Existing;
        }
        auto Rec = Reader->readRecord(FuncDetailRef, MetaRecordKind::FunctionDetail);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef SigRef;
        LocalRef ExplicitIfaceTypeRef;
        LocalRef ExplicitIfaceSynRef;
        bool HasBody = false;
        bool IsVirtual = false;
        bool IsOverride = false;
        bool IsFinal = false;
        bool IsAbstract = false;
        bool IsComptimeOnly = false;
        bool IsNoReturn = false;
        bool IsExternAbi = false;
        std::uint32_t WrapDepth = 0U;
        std::string SynthStr;
        LocalRef EvalBodyRef;
        bool HasWrapOrig = false;
        if (!Rec->readLocalRef(SigRef) || !SigRef.isValid() || !Rec->readLocalRef(ExplicitIfaceTypeRef) || !ExplicitIfaceTypeRef.isWellFormed() || !Rec->readLocalRef(ExplicitIfaceSynRef) || !ExplicitIfaceSynRef.isWellFormed() || !Rec->readBool(HasBody) || !Rec->readBool(IsVirtual) || !Rec->readBool(IsOverride) || !Rec->readBool(IsFinal) || !Rec->readBool(IsAbstract) || !Rec->readBool(IsComptimeOnly) || !Rec->readBool(IsNoReturn) || !Rec->readBool(IsExternAbi) || !Rec->readULEB32(WrapDepth) || !Rec->readFramedString(SynthStr) || !Rec->readLocalRef(EvalBodyRef) || !EvalBodyRef.isWellFormed() || !Rec->readBool(HasWrapOrig))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed FunctionDetail record", FuncDetailRef.SectionKind, FuncDetailRef.RecordIndex));
        }
        const auto SynthTag = wire::parseSynthLifecycleTagWire(SynthStr);
        if (!SynthTag)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown SynthLifecycleTag in FunctionDetail", FuncDetailRef.SectionKind, FuncDetailRef.RecordIndex));
        }
        hir::DefId WrapOrigDef;
        if (HasWrapOrig)
        {
            auto WEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, FuncDetailRef.SectionKind, FuncDetailRef.RecordIndex);
            if (!WEnt)
            {
                return std::unexpected(std::move(WEnt.error()));
            }
            auto Res = resolveWireEntityRef(Session, *WEnt);
            if (!Res)
            {
                return std::unexpected(std::move(Res.error()));
            }
            WrapOrigDef = *Res;
        }
        std::uint32_t NestedCount = 0U;
        if (!Rec->readULEB32(NestedCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed NestedLocalEvalBodyRefs count", FuncDetailRef.SectionKind, FuncDetailRef.RecordIndex));
        }
        for (std::uint32_t I = 0U; I < NestedCount; ++I)
        {
            auto NEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, FuncDetailRef.SectionKind, FuncDetailRef.RecordIndex);
            LocalRef NInst;
            std::uint32_t NDepth = 0U;
            std::string NSynth;
            LocalRef NBody;
            if (!NEnt || !Rec->readLocalRef(NInst) || !Rec->readULEB32(NDepth) || !Rec->readFramedString(NSynth) || !Rec->readLocalRef(NBody))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed NestedLocalEvalBodyRef", FuncDetailRef.SectionKind, FuncDetailRef.RecordIndex));
            }
        }

        // Decode SignatureDetail.
        auto SigRec = Reader->readRecord(SigRef, MetaRecordKind::SignatureDetail);
        if (!SigRec)
        {
            return std::unexpected(std::move(SigRec.error()));
        }
        std::string RecvModeStr;
        LocalRef SelfParamTypeRef;
        std::uint32_t ParamCount = 0U;
        if (!SigRec->readFramedString(RecvModeStr) || !SigRec->readLocalRef(SelfParamTypeRef) || !SelfParamTypeRef.isWellFormed() || !SigRec->readULEB32(ParamCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed SignatureDetail", SigRef.SectionKind, SigRef.RecordIndex));
        }
        std::vector<LocalRef> ParamRefs;
        ParamRefs.reserve(ParamCount);
        for (std::uint32_t I = 0U; I < ParamCount; ++I)
        {
            LocalRef PRef;
            if (!SigRec->readLocalRef(PRef) || !PRef.isValid())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid ParamDetail ref", SigRef.SectionKind, SigRef.RecordIndex));
            }
            ParamRefs.push_back(PRef);
        }
        bool HasParamsFrag = false;
        if (!SigRec->readBool(HasParamsFrag))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ParamsCodeFragmentRef", SigRef.SectionKind, SigRef.RecordIndex));
        }
        if (HasParamsFrag)
        {
            std::array<std::uint8_t, 16> IgnoredUuid{};
            LocalRef IgnoredRef;
            if (!SigRec->readUuid(IgnoredUuid) || !SigRec->readLocalRef(IgnoredRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated ParamsCodeFragmentRef", SigRef.SectionKind, SigRef.RecordIndex));
            }
        }
        LocalRef RetTypeRef;
        LocalRef RetSynRef;
        std::string AbiStr;
        std::string SpellStr;
        bool IsCVariadic = false;
        LocalRef CanonSigRef;
        if (!SigRec->readLocalRef(RetTypeRef) || !RetTypeRef.isWellFormed() || !SigRec->readLocalRef(RetSynRef) || !RetSynRef.isWellFormed() || !SigRec->readFramedString(AbiStr) || !SigRec->readFramedString(SpellStr) || !SigRec->readBool(IsCVariadic) || !SigRec->readLocalRef(CanonSigRef) || !CanonSigRef.isWellFormed() || !SigRec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed SignatureDetail tail", SigRef.SectionKind, SigRef.RecordIndex));
        }
        const auto Abi = wire::parseAbiKindWire(AbiStr);
        const auto Spell = wire::parseFuncTypeSpelling(SpellStr);
        if (!Abi || !Spell)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown Abi/Spelling in SignatureDetail", SigRef.SectionKind, SigRef.RecordIndex));
        }

        sema::SemFunctionDetail Detail;
        Detail.HasBody = HasBody;
        Detail.IsVirtual = IsVirtual;
        Detail.IsOverride = IsOverride;
        Detail.IsFinal = IsFinal;
        Detail.IsAbstract = IsAbstract;
        Detail.IsComptimeOnly = IsComptimeOnly;
        Detail.IsNoReturn = IsNoReturn;
        Detail.WrapLayerDepth = WrapDepth;
        Detail.SynthTag = *SynthTag;
        Detail.WrapOriginalImplDef = WrapOrigDef;
        if (!ExplicitIfaceTypeRef.isNull())
        {
            auto T = decodeOrGetType(Session, ExplicitIfaceTypeRef);
            if (!T)
            {
                return std::unexpected(std::move(T.error()));
            }
            Detail.ExplicitInterfaceType = *T;
        }

        Detail.Signature.HasReceiver = (RecvModeStr != "None");
        Detail.Signature.ReceiverIsByValue = (RecvModeStr == "ByValue");
        Detail.Signature.ReceiverIsMutRef = (RecvModeStr == "MutRef");
        Detail.Signature.ReceiverIsConstRef = (RecvModeStr == "ConstRef");
        Detail.Signature.CanonicalSig.Abi = *Abi;
        Detail.Signature.CanonicalSig.Spelling = *Spell;
        Detail.Signature.CanonicalSig.IsCVariadic = IsCVariadic;
        if (!SelfParamTypeRef.isNull())
        {
            auto ST = decodeOrGetType(Session, SelfParamTypeRef);
            if (!ST)
            {
                return std::unexpected(std::move(ST.error()));
            }
            Detail.Signature.CanonicalSig.ReceiverType = *ST;
        }
        if (!RetTypeRef.isNull())
        {
            auto RT = decodeOrGetType(Session, RetTypeRef);
            if (!RT)
            {
                return std::unexpected(std::move(RT.error()));
            }
            Detail.Signature.CanonicalSig.ReturnType = *RT;
        }

        std::vector<hir::SemFuncParam> CanonParams;
        Detail.Signature.Params.reserve(ParamRefs.size());
        CanonParams.reserve(ParamRefs.size());
        for (const LocalRef PRef : ParamRefs)
        {
            auto PRec = Reader->readRecord(PRef, MetaRecordKind::ParamDetail);
            if (!PRec)
            {
                return std::unexpected(std::move(PRec.error()));
            }
            LocalRef PNameRef;
            bool IsAnon = false;
            bool IsFwd = false;
            bool IsPack = false;
            LocalRef PTypeRef;
            LocalRef PTypeSynRef;
            LocalRef PDefExprRef;
            LocalRef PScopeRef;
            LocalRef PBindRef;
            LocalRef POrigRef;
            if (!PRec->readLocalRef(PNameRef) || !PRec->readBool(IsAnon) || !PRec->readBool(IsFwd) || !PRec->readBool(IsPack) || !PRec->readLocalRef(PTypeRef) || !PRec->readLocalRef(PTypeSynRef) || !PRec->readLocalRef(PDefExprRef) || !PRec->readLocalRef(PScopeRef) || !PRec->readLocalRef(PBindRef) || !PRec->readLocalRef(POrigRef) || !PRec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ParamDetail", PRef.SectionKind, PRef.RecordIndex));
            }
            sema::SemParamDetail PD;
            if (!PNameRef.isNull())
            {
                auto N = readUtf8String(PNameRef);
                if (!N)
                {
                    return std::unexpected(std::move(N.error()));
                }
                PD.Name = core::NamePool::instance().intern(*N);
            }
            PD.IsAnonymous = IsAnon;
            PD.IsForward = IsFwd;
            PD.IsPack = IsPack;
            if (!PTypeRef.isNull())
            {
                auto PT = decodeOrGetType(Session, PTypeRef);
                if (!PT)
                {
                    return std::unexpected(std::move(PT.error()));
                }
                PD.Type = *PT;
                CanonParams.push_back({*PT});
            }
            if (!PDefExprRef.isNull())
            {
                auto DefExpr = decodeOrGetStandaloneExpr(Session, PDefExprRef);
                if (!DefExpr)
                {
                    return std::unexpected(std::move(DefExpr.error()));
                }
                PD.DefaultAst = *DefExpr;
                PD.DefinitionScope = getOrCreateModuleRootScope(Session, sema::ModuleId{FuncDef.ModuleIndex});
            }
            Detail.Signature.Params.push_back(std::move(PD));
        }

        // If CanonicalFuncSigRef is provided, load exact physical parameter types from it.
        if (!CanonSigRef.isNull())
        {
            auto CRec = Reader->readRecord(CanonSigRef, MetaRecordKind::CanonicalFuncSig);
            if (!CRec)
            {
                return std::unexpected(std::move(CRec.error()));
            }
            std::string CAbiStr;
            std::string CSpellStr;
            bool CVar = false;
            LocalRef CRecvRef;
            std::uint32_t CPCount = 0U;
            if (!CRec->readFramedString(CAbiStr) || !CRec->readFramedString(CSpellStr) || !CRec->readBool(CVar) || !CRec->readLocalRef(CRecvRef) || !CRec->readULEB32(CPCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalFuncSig", CanonSigRef.SectionKind, CanonSigRef.RecordIndex));
            }
            CanonParams.clear();
            CanonParams.reserve(CPCount);
            for (std::uint32_t I = 0U; I < CPCount; ++I)
            {
                LocalRef CPRef;
                if (!CRec->readLocalRef(CPRef))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated CanonicalFuncSig param", CanonSigRef.SectionKind, CanonSigRef.RecordIndex));
                }
                auto CPT = decodeOrGetType(Session, CPRef);
                if (!CPT)
                {
                    return std::unexpected(std::move(CPT.error()));
                }
                CanonParams.push_back({*CPT});
            }
            LocalRef CRetRef;
            if (!CRec->readLocalRef(CRetRef) || !CRec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated CanonicalFuncSig return", CanonSigRef.SectionKind, CanonSigRef.RecordIndex));
            }
            auto CRet = decodeOrGetType(Session, CRetRef);
            if (!CRet)
            {
                return std::unexpected(std::move(CRet.error()));
            }
            Detail.Signature.CanonicalSig.ReturnType = *CRet;
            if (!CRecvRef.isNull())
            {
                auto CRecv = decodeOrGetType(Session, CRecvRef);
                if (!CRecv)
                {
                    return std::unexpected(std::move(CRecv.error()));
                }
                Detail.Signature.CanonicalSig.ReceiverType = *CRecv;
            }
        }

        Detail.Signature.CanonicalSig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(CanonParams);
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeFunctionDetail(FuncDef, std::move(Detail), Instance);
        if (!EvalBodyRef.isNull())
        {
            const sema::BodyLookupKey Key{FuncDef, Instance, WrapDepth, *SynthTag};
            auto BodyRes = decodeOrGetHirEvalBody(Session, EvalBodyRef, Key);
            if (!BodyRes)
            {
                return std::unexpected(std::move(BodyRes.error()));
            }
        }
        return Session.findFunctionDetail(FuncDef, Instance);
    }

    std::expected<const sema::SemVarDetail*, MetaError> PackageMetadataStore::decodeOrGetVarDetail(sema::SemaSession& Session, LocalRef VarDetailRef, hir::DefId VarDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Existing = Session.findVarDetail(VarDef, Instance))
        {
            return Existing;
        }
        auto Rec = Reader->readRecord(VarDetailRef, MetaRecordKind::VarDetail);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef TypeRef;
        LocalRef TypeSynRef;
        bool HasFieldOrd = false;
        std::uint32_t FieldOrd = hir::HirGlobalVar::InvalidFieldOrdinal;
        std::uint64_t ExplicitAlign = 0ULL;
        bool IsConst = false;
        bool IsMut = false;
        bool IsMutAttr = false;
        bool IsStatic = false;
        bool IsComptime = false;
        bool HasIntMut = false;
        bool HasInitKind = false;
        std::string InitKindStr;
        bool HasExitDtor = false;
        bool NeedsExitDtor = false;
        LocalRef DefExprRef;
        LocalRef DefScopeRef;
        LocalRef BindRef;
        LocalRef MatValRef;
        LocalRef CtValRef;
        LocalRef DynBodyRef;
        if (!Rec->readLocalRef(TypeRef) || !Rec->readLocalRef(TypeSynRef) || !Rec->readBool(HasFieldOrd))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed VarDetail prefix", VarDetailRef.SectionKind, VarDetailRef.RecordIndex));
        }
        if (HasFieldOrd && !Rec->readULEB32(FieldOrd))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated DirectFieldOrdinal", VarDetailRef.SectionKind, VarDetailRef.RecordIndex));
        }
        if (!Rec->readULEB128(ExplicitAlign) || !Rec->readBool(IsConst) || !Rec->readBool(IsMut) || !Rec->readBool(IsMutAttr) || !Rec->readBool(IsStatic) || !Rec->readBool(IsComptime) || !Rec->readBool(HasIntMut) || !Rec->readBool(HasInitKind))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed VarDetail flags", VarDetailRef.SectionKind, VarDetailRef.RecordIndex));
        }
        if (HasInitKind && !Rec->readFramedString(InitKindStr))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated InitKind in VarDetail", VarDetailRef.SectionKind, VarDetailRef.RecordIndex));
        }
        if (!Rec->readBool(HasExitDtor))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated HasExitDtor in VarDetail", VarDetailRef.SectionKind, VarDetailRef.RecordIndex));
        }
        if (HasExitDtor && !Rec->readBool(NeedsExitDtor))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated NeedsExitDestructor in VarDetail", VarDetailRef.SectionKind, VarDetailRef.RecordIndex));
        }
        if (!Rec->readLocalRef(DefExprRef) || !Rec->readLocalRef(DefScopeRef) || !Rec->readLocalRef(BindRef) || !Rec->readLocalRef(MatValRef) || !Rec->readLocalRef(CtValRef) || !Rec->readLocalRef(DynBodyRef) || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed VarDetail tail", VarDetailRef.SectionKind, VarDetailRef.RecordIndex));
        }

        // Validate VarDetail structural invariants (schema.md#arch-inkmeta-var-init).
        if (HasInitKind != HasExitDtor)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "VarDetail InitKind and NeedsExitDestructor must be present or absent together", VarDetailRef.SectionKind, VarDetailRef.RecordIndex));
        }
        if (const auto* Header = Session.findLoadedDeclHeader(VarDef); Header != nullptr && Header->Kind == sema::SemDeclKind::Field && HasInitKind)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "instance Field VarDetail must not carry InitKind", VarDetailRef.SectionKind, VarDetailRef.RecordIndex));
        }

        sema::SemVarDetail Detail;
        if (!TypeRef.isNull())
        {
            auto T = decodeOrGetType(Session, TypeRef);
            if (!T)
            {
                return std::unexpected(std::move(T.error()));
            }
            Detail.Type = *T;
        }
        Detail.Mutability = IsConst ? frontend::ast::MutabilityKind::Const : frontend::ast::MutabilityKind::Var;
        Detail.IsMutableAttr = IsMutAttr;
        Detail.ExplicitAlign = ExplicitAlign;
        Detail.DirectFieldOrdinal = FieldOrd;
        Detail.HasInitializer = (!DefExprRef.isNull() || !MatValRef.isNull() || !CtValRef.isNull() || !DynBodyRef.isNull());
        if (!DefExprRef.isNull())
        {
            auto DefExpr = decodeOrGetStandaloneExpr(Session, DefExprRef);
            if (!DefExpr)
            {
                return std::unexpected(std::move(DefExpr.error()));
            }
            Detail.DefaultExprAst = *DefExpr;
            Detail.DefinitionScope = getOrCreateModuleRootScope(Session, sema::ModuleId{VarDef.ModuleIndex});
        }

        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeVarDetail(VarDef, Detail, Instance);
        if (!MatValRef.isNull())
        {
            auto V = decodeOrGetConstVal(Session, MatValRef);
            if (!V)
            {
                return std::unexpected(std::move(V.error()));
            }
            Session.registerMaterializedGlobalInit(VarDef, Instance, *V);
        }
        if (!CtValRef.isNull())
        {
            auto V = decodeOrGetConstVal(Session, CtValRef);
            if (!V)
            {
                return std::unexpected(std::move(V.error()));
            }
            Session.registerComptimeConstVal(VarDef, Instance, *V);
        }
        return Session.findVarDetail(VarDef, Instance);
    }

    std::expected<const sema::SemTypeAliasDetail*, MetaError> PackageMetadataStore::decodeOrGetTypeAliasDetail(sema::SemaSession& Session, LocalRef AliasDetailRef, hir::DefId AliasDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Existing = Session.findTypeAliasDetail(AliasDef, Instance))
        {
            return Existing;
        }
        auto Rec = Reader->readRecord(AliasDetailRef, MetaRecordKind::TypeAliasDetail);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef ExprRef;
        LocalRef ScopeRef;
        LocalRef BindRef;
        LocalRef TargetTypeRef;
        if (!Rec->readLocalRef(ExprRef) || !Rec->readLocalRef(ScopeRef) || !Rec->readLocalRef(BindRef) || !Rec->readLocalRef(TargetTypeRef) || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TypeAliasDetail", AliasDetailRef.SectionKind, AliasDetailRef.RecordIndex));
        }
        sema::SemTypeAliasDetail Detail;
        if (!TargetTypeRef.isNull())
        {
            auto T = decodeOrGetType(Session, TargetTypeRef);
            if (!T)
            {
                return std::unexpected(std::move(T.error()));
            }
            Detail.ResolvedTargetType = *T;
        }
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeTypeAliasDetail(AliasDef, Detail, Instance);
        return Session.findTypeAliasDetail(AliasDef, Instance);
    }

    std::expected<const sema::SemEnumVariantDetail*, MetaError> PackageMetadataStore::decodeOrGetEnumVariantDetail(sema::SemaSession& Session, LocalRef VariantDetailRef, hir::DefId VariantDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Existing = Session.findEnumVariantDetail(VariantDef, Instance))
        {
            return Existing;
        }
        auto Rec = Reader->readRecord(VariantDetailRef, MetaRecordKind::EnumVariantDetail);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef EnumTypeRef;
        bool HasExplicit = false;
        LocalRef DiscExprRef;
        bool IsSigned = false;
        std::span<const std::uint8_t> BitsSlice;
        if (!Rec->readLocalRef(EnumTypeRef) || !Rec->readBool(HasExplicit) || !Rec->readLocalRef(DiscExprRef) || !Rec->readBool(IsSigned) || !Rec->readFramedBytes(BitsSlice) || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed EnumVariantDetail", VariantDetailRef.SectionKind, VariantDetailRef.RecordIndex));
        }
        sema::SemEnumVariantDetail Detail;
        Detail.HasExplicitValue = HasExplicit;
        std::array<std::uint64_t, 4> Limbs{};
        std::memcpy(Limbs.data(), BitsSlice.data(), std::min<std::size_t>(BitsSlice.size(), 32U));
        const std::uint32_t BitWidth = std::max<std::uint32_t>(8U, static_cast<std::uint32_t>(BitsSlice.size()) * 8U);
        const auto DiscBits = core::IntegerBits::fromWords(BitWidth, Limbs);
        if (!DiscBits)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid discriminant bit width in EnumVariantDetail", VariantDetailRef.SectionKind, VariantDetailRef.RecordIndex));
        }
        Detail.Discriminant = *DiscBits;
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeEnumVariantDetail(VariantDef, Detail, Instance);
        return Session.findEnumVariantDetail(VariantDef, Instance);
    }

    std::expected<const hir::NominalTypeInfo*, MetaError> PackageMetadataStore::decodeOrGetNominalTypeInfo(sema::SemaSession& Session, hir::TypeId Type, LocalRef NominalDetailRef)
    {
        if (const auto* Existing = Session.layoutTable().findNominalInfo(Type))
        {
            return Existing;
        }
        auto Rec = Reader->readRecord(NominalDetailRef, MetaRecordKind::NominalTypeDetail);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        std::string NomKindStr;
        LocalRef MemberScopeRef;
        LocalRef DirectBaseRef;
        std::uint32_t DirectIfaceCount = 0U;
        if (!Rec->readFramedString(NomKindStr) || !Rec->readLocalRef(MemberScopeRef) || !Rec->readLocalRef(DirectBaseRef) || !Rec->readULEB32(DirectIfaceCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed NominalTypeDetail header", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
        }
        hir::NominalTypeInfo Info;
        Info.Type = Type;
        Info.IsUnion = (NomKindStr == "Union");
        if (!DirectBaseRef.isNull())
        {
            auto BT = decodeOrGetType(Session, DirectBaseRef);
            if (!BT)
            {
                return std::unexpected(std::move(BT.error()));
            }
            Info.DirectBaseType = *BT;
        }
        std::vector<hir::TypeId> DirectIfaces;
        for (std::uint32_t I = 0U; I < DirectIfaceCount; ++I)
        {
            LocalRef IRef;
            if (!Rec->readLocalRef(IRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated DirectParentInterfaceRefs", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
            }
            auto IT = decodeOrGetType(Session, IRef);
            if (!IT)
            {
                return std::unexpected(std::move(IT.error()));
            }
            DirectIfaces.push_back(*IT);
        }
        Info.DirectParentInterfaces = Session.hirArena().copySlice<hir::TypeId>(DirectIfaces);

        std::uint32_t AllIfaceCount = 0U;
        if (!Rec->readULEB32(AllIfaceCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated AllInterfaceRefs count", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
        }
        std::vector<hir::TypeId> AllIfaces;
        AllIfaces.reserve(AllIfaceCount);
        for (std::uint32_t I = 0U; I < AllIfaceCount; ++I)
        {
            LocalRef IRef;
            if (!Rec->readLocalRef(IRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated AllInterfaceRefs", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
            }
            auto IT = decodeOrGetType(Session, IRef);
            if (!IT)
            {
                return std::unexpected(std::move(IT.error()));
            }
            AllIfaces.push_back(*IT);
        }
        LocalRef EnumTagRef;
        std::uint32_t FieldCount = 0U;
        if (!Rec->readLocalRef(EnumTagRef) || !Rec->readULEB32(Info.DirectFieldStartIndex) || !Rec->readULEB32(FieldCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed NominalTypeDetail fields header", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
        }
        if (!EnumTagRef.isNull())
        {
            auto ET = decodeOrGetType(Session, EnumTagRef);
            if (!ET)
            {
                return std::unexpected(std::move(ET.error()));
            }
            Info.EnumTagType = *ET;
        }
        std::vector<hir::FieldMeta> Fields;
        Fields.reserve(FieldCount);
        for (std::uint32_t I = 0U; I < FieldCount; ++I)
        {
            auto FEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex);
            LocalRef OwnerTRef;
            LocalRef NameRef;
            LocalRef FTypeRef;
            std::uint64_t Align = 0ULL;
            bool IsC = false;
            bool IsR = false;
            bool IsM = false;
            if (!FEnt || !Rec->readLocalRef(OwnerTRef) || !Rec->readLocalRef(NameRef) || !Rec->readLocalRef(FTypeRef) || !Rec->readULEB128(Align) || !Rec->readBool(IsC) || !Rec->readBool(IsR) || !Rec->readBool(IsM))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed FieldMeta in NominalTypeDetail", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
            }
            auto FDef = resolveWireEntityRef(Session, *FEnt);
            auto OT = decodeOrGetType(Session, OwnerTRef);
            auto NStr = readUtf8String(NameRef);
            auto FT = decodeOrGetType(Session, FTypeRef);
            if (!FDef || !OT || !NStr || !FT)
            {
                const std::string Detail = !FDef ? FDef.error().Message : (!OT ? OT.error().Message : (!NStr ? NStr.error().Message : FT.error().Message));
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to hydrate FieldMeta: " + Detail, NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
            }
            Fields.push_back({*FDef, *OT, core::NamePool::instance().intern(*NStr), *FT, Align, IsC, IsR, IsM});
        }
        Info.Fields = Session.hirArena().copySlice<hir::FieldMeta>(Fields);

        std::vector<hir::EnumVariantMeta> Variants;
        std::vector<hir::ResolvedMethodRef> InitHooks;
        LocalRef VTableRef = LocalRef::null();
        std::vector<LocalRef> ITableRefs;
        if (!Rec->atEnd())
        {
            std::uint32_t VariantCount = 0U;
            if (!Rec->readULEB32(VariantCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed EnumVariants count in NominalTypeDetail", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
            }
            Variants.reserve(VariantCount);
            for (std::uint32_t I = 0U; I < VariantCount; ++I)
            {
                auto VEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex);
                LocalRef VNameRef;
                bool VIsSigned = false;
                std::uint64_t VBits = 0ULL;
                if (!VEnt || !Rec->readLocalRef(VNameRef) || !Rec->readBool(VIsSigned) || !Rec->readULEB128(VBits))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed EnumVariantMeta in NominalTypeDetail", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
                }
                auto VDef = resolveWireEntityRef(Session, *VEnt);
                if (!VDef)
                {
                    return std::unexpected(std::move(VDef.error()));
                }
                core::Name VName = core::NAME_None;
                if (!VNameRef.isNull())
                {
                    auto VStr = readUtf8String(VNameRef);
                    if (!VStr)
                    {
                        return std::unexpected(std::move(VStr.error()));
                    }
                    VName = core::NamePool::instance().intern(*VStr);
                }
                Variants.push_back({*VDef, VName, VIsSigned, VBits});
            }
            auto ReadMethodRef = [&]() -> std::expected<hir::ResolvedMethodRef, MetaError>
            {
                auto MEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex);
                LocalRef MInstRef;
                if (!MEnt || !Rec->readLocalRef(MInstRef) || !MInstRef.isWellFormed())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ResolvedMethodRef in NominalTypeDetail", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
                }
                auto MDef = resolveWireEntityRef(Session, *MEnt);
                if (!MDef)
                {
                    return std::unexpected(std::move(MDef.error()));
                }
                const hir::MonomorphKey* Inst = nullptr;
                if (!MInstRef.isNull())
                {
                    auto IRes = decodeOrGetMonomorphKey(Session, MInstRef);
                    if (!IRes)
                    {
                        return std::unexpected(std::move(IRes.error()));
                    }
                    Inst = *IRes;
                }
                return hir::ResolvedMethodRef{*MDef, Inst};
            };
            auto ReadOptMethod = [&](hir::ResolvedMethodRef& Out) -> std::expected<void, MetaError>
            {
                bool Present = false;
                if (!Rec->readBool(Present))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed optional lifecycle method flag", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
                }
                if (Present)
                {
                    auto M = ReadMethodRef();
                    if (!M)
                    {
                        return std::unexpected(std::move(M.error()));
                    }
                    Out = *M;
                }
                return {};
            };
            std::uint32_t HookCount = 0U;
            if (!Rec->readULEB32(HookCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CompleteInitHookChain count", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
            }
            InitHooks.reserve(HookCount);
            for (std::uint32_t I = 0U; I < HookCount; ++I)
            {
                auto M = ReadMethodRef();
                if (!M)
                {
                    return std::unexpected(std::move(M.error()));
                }
                InitHooks.push_back(*M);
            }
            if (auto S = ReadOptMethod(Info.CopyCtor); !S)
            {
                return std::unexpected(std::move(S.error()));
            }
            if (auto S = ReadOptMethod(Info.CopyAssign); !S)
            {
                return std::unexpected(std::move(S.error()));
            }
            if (auto S = ReadOptMethod(Info.MoveAssign); !S)
            {
                return std::unexpected(std::move(S.error()));
            }
            if (auto S = ReadOptMethod(Info.LayerDeinit); !S)
            {
                return std::unexpected(std::move(S.error()));
            }
            if (auto S = ReadOptMethod(Info.DropInPlace); !S)
            {
                return std::unexpected(std::move(S.error()));
            }
            std::uint8_t LifecycleMask = 0U;
            std::uint32_t ITableCount = 0U;
            if (!Rec->readU8(LifecycleMask) || !Rec->readLocalRef(VTableRef) || !VTableRef.isWellFormed() || !Rec->readULEB32(ITableCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed NominalTypeDetail lifecycle tail", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
            }
            Info.HasUserConstructor = (LifecycleMask & (1U << 0U)) != 0U;
            Info.HasUserCopyCtor = (LifecycleMask & (1U << 1U)) != 0U;
            Info.HasUserCopyAssign = (LifecycleMask & (1U << 2U)) != 0U;
            Info.HasUserMoveAssign = (LifecycleMask & (1U << 3U)) != 0U;
            Info.HasUserDeinit = (LifecycleMask & (1U << 4U)) != 0U;
            Info.HasSynthesizedCopyCtor = (LifecycleMask & (1U << 5U)) != 0U;
            Info.HasSynthesizedCopyAssign = (LifecycleMask & (1U << 6U)) != 0U;
            Info.HasSynthesizedMoveAssign = (LifecycleMask & (1U << 7U)) != 0U;
            ITableRefs.reserve(ITableCount);
            for (std::uint32_t I = 0U; I < ITableCount; ++I)
            {
                LocalRef IRef;
                if (!Rec->readLocalRef(IRef) || !IRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid InterfaceTableRef in NominalTypeDetail", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
                }
                ITableRefs.push_back(IRef);
            }
        }
        Info.EnumVariants = Session.hirArena().copySlice<hir::EnumVariantMeta>(Variants);
        Info.CompleteInitHookChain = Session.hirArena().copySlice<hir::ResolvedMethodRef>(InitHooks);
        {
            sema::SemaSession::MetadataHydrationGuard Guard(Session);
            Session.storeNominalInfo(Type, Info);
        }

        // Hydrate VTable, StaticInterfaceTables, and NominalHierarchyInfo.
        sema::NominalHierarchyInfo Hier;
        Hier.OwnerType = Type;
        Hier.DirectBaseClass = Info.DirectBaseType;
        Hier.DirectInterfaces = DirectIfaces;
        Hier.AllInterfaces = !AllIfaces.empty() ? AllIfaces : DirectIfaces;
        if (!VTableRef.isNull())
        {
            NominalVTableRefs[Type.Index] = VTableRef;
            auto VTRes = decodeOrGetClassVTable(Session, Type, VTableRef);
            if (!VTRes)
            {
                return std::unexpected(std::move(VTRes.error()));
            }
            if (*VTRes != nullptr)
            {
                Hier.VirtualIntroDecls.assign((*VTRes)->VirtualIntroDecls.begin(), (*VTRes)->VirtualIntroDecls.end());
                Hier.MethodSlots.assign((*VTRes)->MethodSlots.begin(), (*VTRes)->MethodSlots.end());
            }
        }
        for (const LocalRef IRef : ITableRefs)
        {
            auto IRec = Reader->readRecord(IRef, MetaRecordKind::StaticInterfaceTable);
            if (!IRec)
            {
                return std::unexpected(std::move(IRec.error()));
            }
            LocalRef ImplTRef;
            LocalRef IfaceTRef;
            if (!IRec->readLocalRef(ImplTRef) || !IRec->readLocalRef(IfaceTRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StaticInterfaceTable header", IRef.SectionKind, IRef.RecordIndex));
            }
            auto IfaceT = decodeOrGetType(Session, IfaceTRef);
            if (!IfaceT)
            {
                return std::unexpected(std::move(IfaceT.error()));
            }
            const std::uint64_t PairKey = (static_cast<std::uint64_t>(Type.Index) << 32U) | static_cast<std::uint64_t>(IfaceT->Index);
            NominalITableRefs[PairKey] = IRef;
            auto ITRes = decodeOrGetInterfaceTable(Session, Type, *IfaceT, IRef);
            if (!ITRes)
            {
                return std::unexpected(std::move(ITRes.error()));
            }
            if (*ITRes != nullptr)
            {
                std::vector<sema::InterfaceSlotBinding> Bindings;
                Bindings.reserve((*ITRes)->MethodImplSlots.size());
                for (const auto& Entry : (*ITRes)->MethodImplSlots)
                {
                    sema::InterfaceSlotBinding B;
                    B.Requirement = {*IfaceT, Entry.ImplMethod.MethodDef};
                    B.BoundImpl = Entry.ImplMethod;
                    B.IsAdoptedDefault = Entry.IsAdoptedDefault;
                    B.DefaultOriginInterface = Entry.DefaultOriginInterface;
                    Bindings.push_back(B);
                }
                Hier.InterfaceBindings[*IfaceT] = std::move(Bindings);
            }
        }
        if (Info.DirectBaseType.valid() || !Hier.AllInterfaces.empty() || !Hier.MethodSlots.empty() || NomKindStr == "Class" || NomKindStr == "Interface")
        {
            sema::SemaSession::MetadataHydrationGuard Guard(Session);
            Session.storeNominalHierarchy(Type, std::move(Hier));
        }
        return Session.layoutTable().findNominalInfo(Type);
    }

    std::expected<const hir::TypeLayout*, MetaError> PackageMetadataStore::decodeOrGetTypeLayout(sema::SemaSession& Session, hir::TypeId Type, LocalRef LayoutRef)
    {
        if (const auto* Existing = Session.findComputedLayout(Type))
        {
            return Existing;
        }
        auto Rec = Reader->readRecord(LayoutRef, MetaRecordKind::ConcreteTypeLayout);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        std::string StateStr;
        hir::TypeLayout Layout;
        Layout.Type = Type;
        LocalRef EnumStorageRef;
        std::uint32_t FieldCount = 0U;
        if (!Rec->readFramedString(StateStr) || !Rec->readULEB128(Layout.ByteSize) || !Rec->readULEB128(Layout.ByteAlign) || !Rec->readULEB128(Layout.RequiredAlign) || !Rec->readBool(Layout.IsPacked) || !Rec->readBool(Layout.IsReprC) || !Rec->readLocalRef(EnumStorageRef) || !EnumStorageRef.isWellFormed() || !Rec->readULEB32(FieldCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConcreteTypeLayout", LayoutRef.SectionKind, LayoutRef.RecordIndex));
        }
        if (StateStr != "Computed")
        {
            return nullptr;
        }
        if (!EnumStorageRef.isNull())
        {
            auto ET = decodeOrGetType(Session, EnumStorageRef);
            if (!ET)
            {
                return std::unexpected(std::move(ET.error()));
            }
            Layout.EnumStorageType = *ET;
        }
        std::vector<hir::FieldLayout> Fields;
        Fields.reserve(FieldCount);
        for (std::uint32_t I = 0U; I < FieldCount; ++I)
        {
            bool HasFDef = false;
            if (!Rec->readBool(HasFDef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed FieldLayoutEntry", LayoutRef.SectionKind, LayoutRef.RecordIndex));
            }
            hir::FieldLayout FL;
            if (HasFDef)
            {
                auto FEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, LayoutRef.SectionKind, LayoutRef.RecordIndex);
                if (!FEnt)
                {
                    return std::unexpected(std::move(FEnt.error()));
                }
                auto FDef = resolveWireEntityRef(Session, *FEnt);
                if (!FDef)
                {
                    return std::unexpected(std::move(FDef.error()));
                }
                FL.FieldDef = *FDef;
            }
            LocalRef OwnerTRef;
            LocalRef NameRef;
            std::uint32_t DirectOrd = 0U;
            LocalRef FTypeRef;
            if (!Rec->readLocalRef(OwnerTRef) || !OwnerTRef.isWellFormed() || !Rec->readLocalRef(NameRef) || !Rec->readULEB32(DirectOrd) || !Rec->readLocalRef(FTypeRef) || !FTypeRef.isValid() || !Rec->readULEB128(FL.ByteOffset) || !Rec->readULEB128(FL.ByteSize) || !Rec->readULEB128(FL.EffectiveAlign) || !Rec->readBool(FL.IsConst) || !Rec->readBool(FL.IsRef) || !Rec->readBool(FL.IsMutableAttr))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed FieldLayoutEntry fields", LayoutRef.SectionKind, LayoutRef.RecordIndex));
            }
            if (!OwnerTRef.isNull())
            {
                auto OT = decodeOrGetType(Session, OwnerTRef);
                if (!OT)
                {
                    return std::unexpected(std::move(OT.error()));
                }
                FL.OwnerType = *OT;
            }
            if (!NameRef.isNull())
            {
                auto N = readUtf8String(NameRef);
                if (!N)
                {
                    return std::unexpected(std::move(N.error()));
                }
                FL.Name = core::NamePool::instance().intern(*N);
            }
            auto FT = decodeOrGetType(Session, FTypeRef);
            if (!FT)
            {
                return std::unexpected(std::move(FT.error()));
            }
            FL.FieldType = *FT;
            Fields.push_back(FL);
        }
        if (!Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in ConcreteTypeLayout", LayoutRef.SectionKind, LayoutRef.RecordIndex));
        }
        Layout.Fields = Session.hirArena().copySlice<hir::FieldLayout>(Fields);
        if (Session.typeTable().get(Type).Kind == hir::SemTypeKind::Slice && Layout.Fields.size() != 2U)
        {
            return nullptr;
        }
        Layout.IsUnion = hir::hasTypeFlag(Session.typeTable().get(Type).Flags, hir::TypeFlags::IsPlainUnion);
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeComputedLayout(Layout);
        return Session.findComputedLayout(Type);
    }

    std::expected<const hir::TypeLayout*, MetaError> PackageMetadataStore::decodeOrGetLayoutForType(sema::SemaSession& Session, hir::TypeId Type)
    {
        if (const auto* Existing = Session.findComputedLayout(Type))
        {
            return Existing;
        }
        const auto& Entry = Session.typeTable().get(Type);
        const auto LocalDecl = findLocalDeclRef(Entry.NominalDef);
        if (!LocalDecl)
        {
            return nullptr;
        }
        const std::uint32_t TypeCount = Reader->recordCount(MetaSectionKind::Types);
        for (std::uint32_t I = 0U; I < TypeCount; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Types, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind || *Kind != MetaRecordKind::CanonicalType)
            {
                continue;
            }
            auto Dec = decodeOrGetType(Session, Ref);
            if (Dec && *Dec == Type)
            {
                return Session.findComputedLayout(Type);
            }
        }
        return Session.findComputedLayout(Type);
    }

    std::expected<const hir::VTableLayout*, MetaError> PackageMetadataStore::decodeOrGetClassVTable(sema::SemaSession& Session, hir::TypeId ClassType, LocalRef VTableRef)
    {
        if (const auto* Existing = Session.layoutTable().findClassVTable(ClassType))
        {
            return Existing;
        }
        auto Rec = Reader->readRecord(VTableRef, MetaRecordKind::ClassVTable);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef CTypeRef;
        std::uint32_t IntroCount = 0U;
        if (!Rec->readLocalRef(CTypeRef) || !Rec->readULEB32(IntroCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ClassVTable", VTableRef.SectionKind, VTableRef.RecordIndex));
        }
        auto ReadMethods = [&](std::uint32_t Count) -> std::expected<std::vector<hir::ResolvedMethodRef>, MetaError>
        {
            std::vector<hir::ResolvedMethodRef> Vec;
            Vec.reserve(Count);
            for (std::uint32_t I = 0U; I < Count; ++I)
            {
                auto MEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, VTableRef.SectionKind, VTableRef.RecordIndex);
                LocalRef MInstRef;
                if (!MEnt || !Rec->readLocalRef(MInstRef) || !MInstRef.isWellFormed())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ClassVTable method", VTableRef.SectionKind, VTableRef.RecordIndex));
                }
                auto MDef = resolveWireEntityRef(Session, *MEnt);
                if (!MDef)
                {
                    return std::unexpected(std::move(MDef.error()));
                }
                const hir::MonomorphKey* Inst = nullptr;
                if (!MInstRef.isNull())
                {
                    auto IRes = decodeOrGetMonomorphKey(Session, MInstRef);
                    if (!IRes)
                    {
                        return std::unexpected(std::move(IRes.error()));
                    }
                    Inst = *IRes;
                }
                Vec.push_back({*MDef, Inst});
            }
            return Vec;
        };
        auto Intros = ReadMethods(IntroCount);
        std::uint32_t SlotCount = 0U;
        if (!Intros || !Rec->readULEB32(SlotCount))
        {
            return std::unexpected(!Intros ? std::move(Intros.error()) : makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ClassVTable slots", VTableRef.SectionKind, VTableRef.RecordIndex));
        }
        auto Slots = ReadMethods(SlotCount);
        std::uint32_t IfaceCount = 0U;
        if (!Slots || !Rec->readULEB32(IfaceCount))
        {
            return std::unexpected(!Slots ? std::move(Slots.error()) : makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ClassVTable interfaces", VTableRef.SectionKind, VTableRef.RecordIndex));
        }
        std::vector<hir::TypeId> Ifaces;
        for (std::uint32_t I = 0U; I < IfaceCount; ++I)
        {
            LocalRef IRef;
            if (!Rec->readLocalRef(IRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated ClassVTable interface", VTableRef.SectionKind, VTableRef.RecordIndex));
            }
            auto IT = decodeOrGetType(Session, IRef);
            if (!IT)
            {
                return std::unexpected(std::move(IT.error()));
            }
            Ifaces.push_back(*IT);
        }
        hir::VTableLayout VT;
        VT.ClassType = ClassType;
        VT.VirtualIntroDecls = Session.hirArena().copySlice<hir::ResolvedMethodRef>(*Intros);
        VT.MethodSlots = Session.hirArena().copySlice<hir::ResolvedMethodRef>(*Slots);
        VT.ImplementedInterfaces = Session.hirArena().copySlice<hir::TypeId>(Ifaces);
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeClassVTable(ClassType, VT);
        return Session.layoutTable().findClassVTable(ClassType);
    }

    std::expected<const hir::InterfaceTableLayout*, MetaError> PackageMetadataStore::decodeOrGetInterfaceTable(sema::SemaSession& Session, hir::TypeId ImplType, hir::TypeId InterfaceType, LocalRef ITableRef)
    {
        if (const auto* Existing = Session.layoutTable().findInterfaceTable(ImplType, InterfaceType))
        {
            return Existing;
        }
        auto Rec = Reader->readRecord(ITableRef, MetaRecordKind::StaticInterfaceTable);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef ImplRef;
        LocalRef IfaceRef;
        std::uint32_t ParentCount = 0U;
        if (!Rec->readLocalRef(ImplRef) || !Rec->readLocalRef(IfaceRef) || !Rec->readULEB32(ParentCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StaticInterfaceTable", ITableRef.SectionKind, ITableRef.RecordIndex));
        }
        std::vector<hir::TypeId> Parents;
        for (std::uint32_t I = 0U; I < ParentCount; ++I)
        {
            LocalRef PRef;
            if (!Rec->readLocalRef(PRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated parent interface", ITableRef.SectionKind, ITableRef.RecordIndex));
            }
            auto PT = decodeOrGetType(Session, PRef);
            if (!PT)
            {
                return std::unexpected(std::move(PT.error()));
            }
            Parents.push_back(*PT);
        }
        std::uint32_t SlotCount = 0U;
        if (!Rec->readULEB32(SlotCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StaticInterfaceTable slot count", ITableRef.SectionKind, ITableRef.RecordIndex));
        }
        std::vector<hir::InterfaceMethodSlotEntry> Slots;
        for (std::uint32_t I = 0U; I < SlotCount; ++I)
        {
            auto MEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, ITableRef.SectionKind, ITableRef.RecordIndex);
            LocalRef MInstRef;
            bool IsDefault = false;
            LocalRef OriginIfaceRef;
            if (!MEnt || !Rec->readLocalRef(MInstRef) || !Rec->readBool(IsDefault) || !Rec->readLocalRef(OriginIfaceRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InterfaceMethodSlotEntry", ITableRef.SectionKind, ITableRef.RecordIndex));
            }
            auto MDef = resolveWireEntityRef(Session, *MEnt);
            if (!MDef)
            {
                return std::unexpected(std::move(MDef.error()));
            }
            const hir::MonomorphKey* Inst = nullptr;
            if (!MInstRef.isNull())
            {
                auto IRes = decodeOrGetMonomorphKey(Session, MInstRef);
                if (!IRes)
                {
                    return std::unexpected(std::move(IRes.error()));
                }
                Inst = *IRes;
            }
            hir::TypeId OrigIface;
            if (!OriginIfaceRef.isNull())
            {
                auto OT = decodeOrGetType(Session, OriginIfaceRef);
                if (!OT)
                {
                    return std::unexpected(std::move(OT.error()));
                }
                OrigIface = *OT;
            }
            Slots.push_back({{*MDef, Inst}, IsDefault, OrigIface});
        }
        hir::InterfaceTableLayout Table;
        Table.ImplType = ImplType;
        Table.InterfaceType = InterfaceType;
        Table.DirectParentInterfaces = Session.hirArena().copySlice<hir::TypeId>(Parents);
        Table.MethodImplSlots = Session.hirArena().copySlice<hir::InterfaceMethodSlotEntry>(Slots);
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeInterfaceTable(ImplType, InterfaceType, Table);
        return Session.layoutTable().findInterfaceTable(ImplType, InterfaceType);
    }

    std::expected<const hir::VTableLayout*, MetaError> PackageMetadataStore::decodeOrGetClassVTableForType(sema::SemaSession& Session, hir::TypeId ClassType)
    {
        if (const auto* Existing = Session.layoutTable().findClassVTable(ClassType))
        {
            return Existing;
        }
        if (const auto It = NominalVTableRefs.find(ClassType.Index); It != NominalVTableRefs.end())
        {
            return decodeOrGetClassVTable(Session, ClassType, It->second);
        }
        const auto& Entry = Session.typeTable().get(ClassType);
        if (const auto Local = findLocalDeclRef(Entry.NominalDef))
        {
            if (const auto DetailRef = findDeclDetailRef(*Local))
            {
                auto InfoRes = decodeOrGetNominalTypeInfo(Session, ClassType, *DetailRef);
                if (!InfoRes)
                {
                    return std::unexpected(std::move(InfoRes.error()));
                }
            }
        }
        return Session.layoutTable().findClassVTable(ClassType);
    }

    std::expected<const hir::InterfaceTableLayout*, MetaError> PackageMetadataStore::decodeOrGetInterfaceTableForType(sema::SemaSession& Session, hir::TypeId ImplType, hir::TypeId InterfaceType)
    {
        if (const auto* Existing = Session.layoutTable().findInterfaceTable(ImplType, InterfaceType))
        {
            return Existing;
        }
        const std::uint64_t PairKey = (static_cast<std::uint64_t>(ImplType.Index) << 32U) | static_cast<std::uint64_t>(InterfaceType.Index);
        if (const auto It = NominalITableRefs.find(PairKey); It != NominalITableRefs.end())
        {
            return decodeOrGetInterfaceTable(Session, ImplType, InterfaceType, It->second);
        }
        const auto& Entry = Session.typeTable().get(ImplType);
        if (const auto Local = findLocalDeclRef(Entry.NominalDef))
        {
            if (const auto DetailRef = findDeclDetailRef(*Local))
            {
                auto InfoRes = decodeOrGetNominalTypeInfo(Session, ImplType, *DetailRef);
                if (!InfoRes)
                {
                    return std::unexpected(std::move(InfoRes.error()));
                }
            }
        }
        return Session.layoutTable().findInterfaceTable(ImplType, InterfaceType);
    }

    sema::ScopeId PackageMetadataStore::getOrCreateModuleRootScope(sema::SemaSession& Session, sema::ModuleId ModId)
    {
        if (const auto It = ModuleRootScopes.find(ModId.Index); It != ModuleRootScopes.end())
        {
            return It->second;
        }
        const sema::ScopeId Prelude = Session.nameResolver().createScope({}, ModId, sema::ScopeKind::Prelude);
        const sema::ScopeId Root = Session.nameResolver().createScope(Prelude, ModId, sema::ScopeKind::ModuleRoot);
        ModuleRootScopes.emplace(ModId.Index, Root);
        // Trigger lazy loading of imported module aliases and namespace paths for this metadata module.
        if (auto* Mod = Session.getModule(ModId))
        {
            (void)Mod->lookupInModuleRootScope(core::NAME_None, sema::ModuleRootLookupMode::Lexical);
        }
        return Root;
    }

    std::expected<const frontend::ast::Expr*, MetaError> PackageMetadataStore::decodeOrGetStandaloneExpr(sema::SemaSession& Session, LocalRef ExprRecordRef)
    {
        if (const auto It = DecodedStandaloneExprs.find(ExprRecordRef.RecordIndex); It != DecodedStandaloneExprs.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(ExprRecordRef, MetaRecordKind::StandaloneSyntaxExpr);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef ModStrRef;
        std::uint64_t LintMask = 0ULL;
        std::string RootKindStr;
        std::uint32_t RootOrd = 0U;
        std::uint32_t NodeCount = 0U;
        if (!Rec->readLocalRef(ModStrRef) || !Rec->readU64LE(LintMask) || !Rec->readFramedString(RootKindStr) || !Rec->readULEB32(RootOrd) || !Rec->readULEB32(NodeCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StandaloneSyntaxExpr header", ExprRecordRef.SectionKind, ExprRecordRef.RecordIndex));
        }
        std::vector<wire::WireNode> Nodes;
        Nodes.reserve(NodeCount);
        for (std::uint32_t I = 0U; I < NodeCount; ++I)
        {
            auto N = wire::readWireNode(*Rec, *Reader, ArtifactPath, ExprRecordRef.SectionKind, ExprRecordRef.RecordIndex);
            if (!N)
            {
                return std::unexpected(std::move(N.error()));
            }
            Nodes.push_back(std::move(*N));
        }
        LocalRef OrigRef;
        if (!Rec->readLocalRef(OrigRef) || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StandaloneSyntaxExpr tail", ExprRecordRef.SectionKind, ExprRecordRef.RecordIndex));
        }
        wire::AstDecodeCallbacks AstCb;
        AstCb.Container = Reader.get();
        AstCb.ArtifactPath = ArtifactPath;
        AstCb.Section = ExprRecordRef.SectionKind;
        AstCb.RecordIndex = ExprRecordRef.RecordIndex;
        AstCb.ReadString = [this](LocalRef R)
        {
            return readUtf8String(R);
        };
        AstCb.ReadBlob = [this](LocalRef R)
        {
            return readBlobBytes(R);
        };
        AstCb.DecodeTokenOrigin = [this, &Session](LocalRef R) -> std::expected<frontend::ast::TokenOrigin, MetaError>
        {
            auto ORec = Reader->readRecord(R, MetaRecordKind::TokenOrigin);
            if (!ORec)
            {
                return std::unexpected(std::move(ORec.error()));
            }
            std::uint16_t PkgOrd = 0U;
            LocalRef ModStrR;
            LocalRef KwModStrR;
            LocalRef SrcFileR;
            std::uint64_t StartOff = 0ULL;
            std::uint64_t EndOff = 0ULL;
            bool HasOrd = false;
            std::uint32_t PrePrune = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            if (!ORec->readU16LE(PkgOrd) || !ORec->readLocalRef(ModStrR) || !ORec->readLocalRef(KwModStrR) || !ORec->readLocalRef(SrcFileR) || !ORec->readULEB128(StartOff) || !ORec->readULEB128(EndOff) || !ORec->readBool(HasOrd))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TokenOrigin in StandaloneSyntaxExpr", R.SectionKind, R.RecordIndex));
            }
            if (HasOrd && !ORec->readULEB32(PrePrune))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated PrePruneOrdinal in StandaloneSyntaxExpr", R.SectionKind, R.RecordIndex));
            }
            frontend::ast::TokenOrigin Orig;
            if (!SrcFileR.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, SrcFileR);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Orig.Source = *SrcId;
            }
            Orig.Span = core::SourceRange::fromByteOffsets(static_cast<std::size_t>(StartOff), static_cast<std::size_t>(EndOff));
            Orig.PrePruneOrdinal = PrePrune;
            return Orig;
        };
        auto Decoded = wire::decodeAstNodeTable(Nodes, Session.syntheticAstContext(), AstCb);
        if (!Decoded)
        {
            return std::unexpected(std::move(Decoded.error()));
        }
        const frontend::ast::Expr* Result = (RootOrd < Decoded->Exprs.size()) ? Decoded->Exprs[RootOrd] : nullptr;
        DecodedStandaloneExprs.emplace(ExprRecordRef.RecordIndex, Result);
        return Result;
    }

    std::expected<const sema::ValidatedExtend*, MetaError> PackageMetadataStore::decodeOrGetExtendDetail(sema::SemaSession& Session, LocalRef ExtendDetailRef, hir::DefId ExtendDef)
    {
        if (const auto* Existing = Session.findValidatedExtend(ExtendDef))
        {
            return Existing;
        }
        auto Rec = Reader->readRecord(ExtendDetailRef, MetaRecordKind::ExtendDetail);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef OwnerModRef;
        std::uint32_t PatCount = 0U;
        if (!Rec->readLocalRef(OwnerModRef) || !Rec->readULEB32(PatCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ExtendDetail", ExtendDetailRef.SectionKind, ExtendDetailRef.RecordIndex));
        }
        // Skip pattern nodes cleanly if present; read ConcreteTargetTypeRef & StructuralTargetKeyBytes.
        LocalRef TargetSynRef;
        LocalRef ConcreteTargetRef;
        std::span<const std::uint8_t> StructKey;
        LocalRef TplHeaderRef;
        if (!Rec->readLocalRef(TargetSynRef) || !Rec->readLocalRef(ConcreteTargetRef) || !Rec->readFramedBytes(StructKey) || !Rec->readLocalRef(TplHeaderRef))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ExtendDetail body", ExtendDetailRef.SectionKind, ExtendDetailRef.RecordIndex));
        }
        sema::ValidatedExtend Ext;
        Ext.ExtendDef = ExtendDef;
        Ext.IsGenericExtend = !TplHeaderRef.isNull();
        Ext.StructuralTargetKey.assign(StructKey.begin(), StructKey.end());
        if (!ConcreteTargetRef.isNull())
        {
            auto T = decodeOrGetType(Session, ConcreteTargetRef);
            if (!T)
            {
                return std::unexpected(std::move(T.error()));
            }
            Ext.ConcreteTargetType = *T;
        }
        if (!TplHeaderRef.isNull())
        {
            auto Skel = decodeOrGetTemplateSkeleton(Session, TplHeaderRef, ExtendDef);
            if (!Skel)
            {
                return std::unexpected(std::move(Skel.error()));
            }
            Ext.Template = *Skel;
            if (Ext.Template != nullptr && Ext.Template->AstDecl != nullptr && Ext.Template->AstDecl->getKind() == frontend::ast::DeclKind::Extend)
            {
                Ext.TargetPattern = frontend::ast::cast<frontend::ast::ExtendDecl>(Ext.Template->AstDecl)->TargetType;
            }
        }
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeValidatedExtend(ExtendDef, std::move(Ext));
        return Session.findValidatedExtend(ExtendDef);
    }

    std::expected<const sema::ExpandedContainer*, MetaError> PackageMetadataStore::decodeOrGetDeclShape(sema::SemaSession& Session, hir::DefId TargetDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Existing = Session.findExpandedContainer(TargetDef, Instance))
        {
            return Existing;
        }
        if (Instance != nullptr)
        {
            return nullptr;
        }
        const auto Local = findLocalDeclRef(TargetDef);
        if (!Local)
        {
            return nullptr;
        }
        if (auto IdxStatus = buildDeclKeyIndex(); !IdxStatus)
        {
            return std::unexpected(std::move(IdxStatus.error()));
        }
        const auto* TargetHdr = Session.findLoadedDeclHeader(TargetDef);
        if (TargetHdr == nullptr)
        {
            auto HdrRes = decodeOrGetDeclHeader(Session, *Local, TargetDef);
            if (!HdrRes)
            {
                return std::unexpected(std::move(HdrRes.error()));
            }
            TargetHdr = *HdrRes;
        }
        if (TargetHdr == nullptr)
        {
            return nullptr;
        }

        sema::DeclContainerKind ContKind = sema::DeclContainerKind::StructBody;
        sema::ScopeKind ScopeK = sema::ScopeKind::NominalBody;
        switch (TargetHdr->Kind)
        {
        case sema::SemDeclKind::Struct:
            ContKind = sema::DeclContainerKind::StructBody;
            ScopeK = sema::ScopeKind::NominalBody;
            break;
        case sema::SemDeclKind::Class:
            ContKind = sema::DeclContainerKind::ClassBody;
            ScopeK = sema::ScopeKind::NominalBody;
            break;
        case sema::SemDeclKind::Union:
            ContKind = sema::DeclContainerKind::UnionBody;
            ScopeK = sema::ScopeKind::NominalBody;
            break;
        case sema::SemDeclKind::Enum:
            ContKind = sema::DeclContainerKind::EnumBody;
            ScopeK = sema::ScopeKind::NominalBody;
            break;
        case sema::SemDeclKind::Interface:
            ContKind = sema::DeclContainerKind::InterfaceBody;
            ScopeK = sema::ScopeKind::InterfaceBody;
            break;
        case sema::SemDeclKind::Extend:
            ContKind = sema::DeclContainerKind::ExtendBody;
            ScopeK = sema::ScopeKind::ExtendBody;
            break;
        default:
            return nullptr;
        }

        if (!ActiveShapeHydration.insert(Local->RecordIndex).second)
        {
            return Session.findExpandedContainer(TargetDef, nullptr);
        }

        const sema::ModuleId OwnerMod{TargetDef.ModuleIndex};
        sema::ScopeId ParentScope = getOrCreateModuleRootScope(Session, OwnerMod);
        if (TargetHdr->OwnerDef.valid())
        {
            if (const auto* OwnerCont = Session.findExpandedContainer(TargetHdr->OwnerDef, nullptr))
            {
                ParentScope = OwnerCont->ContainerScope;
            }
        }
        const sema::TemplateSkeleton* Skel = Session.findTemplateSkeleton(TargetDef);
        if (Skel == nullptr)
        {
            if (const auto TplRef = findDeclTemplateRef(*Local))
            {
                auto SkelRes = decodeOrGetTemplateSkeleton(Session, *TplRef, TargetDef);
                if (!SkelRes)
                {
                    ActiveShapeHydration.erase(Local->RecordIndex);
                    return std::unexpected(std::move(SkelRes.error()));
                }
                Skel = *SkelRes;
            }
        }
        if (Skel != nullptr && Skel->TemplateParamScope.valid())
        {
            ParentScope = Skel->TemplateParamScope;
        }

        const sema::ScopeId ContScope = Session.nameResolver().createScope(ParentScope, OwnerMod, ScopeK, TargetDef);
        if (TargetHdr->Kind == sema::SemDeclKind::Extend)
        {
            if (const auto* Ext = Session.findValidatedExtend(TargetDef); Ext != nullptr && !Ext->IsGenericExtend && Ext->ConcreteTargetType.valid())
            {
                Session.nameResolver().scope(ContScope).BoundSelfType = Ext->ConcreteTargetType;
            }
        }
        else if (TargetHdr->Kind != sema::SemDeclKind::Interface && !TargetHdr->IsTemplate)
        {
            if (const auto NomTy = Session.typeTable().findNominal(TargetDef))
            {
                Session.nameResolver().scope(ContScope).BoundSelfType = *NomTy;
            }
        }

        // Resolve all child declarations belonging to this container.
        std::vector<hir::DefId> Children;
        if (const auto It = DeclChildrenByOwner.find(Local->RecordIndex); It != DeclChildrenByOwner.end())
        {
            Children.reserve(It->second.size());
            for (const LocalRef ChildRef : It->second)
            {
                WireEntityRef W;
                W.DepPackageOrdinal = 0U;
                W.LocalDeclRef = ChildRef;
                auto ChildDef = resolveWireEntityRef(Session, W);
                if (!ChildDef)
                {
                    ActiveShapeHydration.erase(Local->RecordIndex);
                    return std::unexpected(std::move(ChildDef.error()));
                }
                Children.push_back(*ChildDef);
            }
        }
        std::sort(Children.begin(), Children.end(), [&](hir::DefId A, hir::DefId B)
                  {
                      const auto* HA = Session.findLoadedDeclHeader(A);
                      const auto* HB = Session.findLoadedDeclHeader(B);
                      const std::uint32_t OA = HA ? HA->ExpandedOrder : 0U;
                      const std::uint32_t OB = HB ? HB->ExpandedOrder : 0U;
                      if (OA != OB)
                      {
                          return OA < OB;
                      }
                      return A.LocalDefIndex < B.LocalDefIndex;
                  });

        sema::ExpandedContainer Cont;
        Cont.ContainerDef = TargetDef;
        Cont.InstanceKey = nullptr;
        Cont.Kind = ContKind;
        Cont.ContainerScope = ContScope;

        for (const hir::DefId ChildDef : Children)
        {
            const auto* ChildHdr = Session.findLoadedDeclHeader(ChildDef);
            if (ChildHdr == nullptr)
            {
                continue;
            }
            Cont.OrderedDecls.push_back(ChildDef);
            Cont.DeclarationPositions.push_back(sema::ExpandedDeclPosition{&TargetHdr->Position, ChildHdr->ExpandedOrder});
            if (auto* MutChild = Session.getMutableDeclHeader(ChildDef))
            {
                MutChild->LexicalScope = ContScope;
                MutChild->Position = Cont.DeclarationPositions.back();
            }
            if (ChildHdr->Name != core::NAME_None)
            {
                sema::ScopeBindingEntry Entry;
                Entry.Def = ChildDef;
                Entry.VisibleFromOrder = ChildHdr->ExpandedOrder;
                Entry.Hygiene = ChildHdr->Hygiene;
                Session.nameResolver().scope(ContScope).Symbols[ChildHdr->Name].push_back(Entry);
            }
        }

        // For template containers, bind member AST nodes from TemplateSkeleton::AstDecl and collect deferred comptime/splice declarations.
        if (TargetHdr->IsTemplate && Skel != nullptr && Skel->AstDecl != nullptr)
        {
            std::span<const frontend::ast::Decl* const> RawMembers;
            if (Skel->AstDecl->getKind() == frontend::ast::DeclKind::CompositeType)
            {
                const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(Skel->AstDecl);
                if (Comp->Members)
                {
                    RawMembers = *Comp->Members;
                }
            }
            else if (Skel->AstDecl->getKind() == frontend::ast::DeclKind::Interface)
            {
                RawMembers = frontend::ast::cast<frontend::ast::InterfaceDecl>(Skel->AstDecl)->Members;
            }
            else if (Skel->AstDecl->getKind() == frontend::ast::DeclKind::Extend)
            {
                RawMembers = frontend::ast::cast<frontend::ast::ExtendDecl>(Skel->AstDecl)->Members;
            }

            std::vector<const frontend::ast::Decl*> StaticMemberAsts;
            for (const frontend::ast::Decl* MemberAst : RawMembers)
            {
                if (MemberAst == nullptr)
                {
                    continue;
                }
                const auto MK = MemberAst->getKind();
                if (MK == frontend::ast::DeclKind::ComptimeIf || MK == frontend::ast::DeclKind::ComptimeFor || MK == frontend::ast::DeclKind::ComptimeBlock || MK == frontend::ast::DeclKind::Splice)
                {
                    Cont.DeferredPendingDecls.push_back({MemberAst, 0U});
                }
                else
                {
                    StaticMemberAsts.push_back(MemberAst);
                }
            }

            auto AstDeclMatchesHeader = [](const frontend::ast::Decl* AstNode, const sema::SemDeclHeader& Hdr) -> bool
            {
                if (AstNode == nullptr)
                {
                    return false;
                }
                switch (AstNode->getKind())
                {
                case frontend::ast::DeclKind::Func:
                    {
                        if (Hdr.Kind != sema::SemDeclKind::Function && Hdr.Kind != sema::SemDeclKind::Method && Hdr.Kind != sema::SemDeclKind::ExplicitInterfaceImplMethod && Hdr.Kind != sema::SemDeclKind::Constructor && Hdr.Kind != sema::SemDeclKind::InitHookMethod && Hdr.Kind != sema::SemDeclKind::DeinitMethod)
                        {
                            return false;
                        }
                        const auto* Fn = frontend::ast::cast<frontend::ast::FuncDecl>(AstNode);
                        return !Fn->Name.isIdentifier() || Fn->Name.identifier() == Hdr.Name;
                    }
                case frontend::ast::DeclKind::Var:
                    {
                        if (Hdr.Kind != sema::SemDeclKind::Field && Hdr.Kind != sema::SemDeclKind::StaticField)
                        {
                            return false;
                        }
                        const auto* Var = frontend::ast::cast<frontend::ast::VarDecl>(AstNode);
                        for (const auto& B : Var->Bindings)
                        {
                            if (B.Target != nullptr)
                            {
                                if (const auto* BN = B.Target->name(); BN != nullptr && BN->isIdentifier() && BN->identifier() == Hdr.Name)
                                {
                                    return true;
                                }
                            }
                        }
                        return false;
                    }
                case frontend::ast::DeclKind::CompositeType:
                    {
                        if (Hdr.Kind != sema::SemDeclKind::Struct && Hdr.Kind != sema::SemDeclKind::Class && Hdr.Kind != sema::SemDeclKind::Union && Hdr.Kind != sema::SemDeclKind::Enum)
                        {
                            return false;
                        }
                        const auto* Comp = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(AstNode);
                        return !Comp->Name.isIdentifier() || Comp->Name.identifier() == Hdr.Name;
                    }
                case frontend::ast::DeclKind::Interface:
                    {
                        if (Hdr.Kind != sema::SemDeclKind::Interface)
                        {
                            return false;
                        }
                        const auto* Iface = frontend::ast::cast<frontend::ast::InterfaceDecl>(AstNode);
                        return !Iface->Name.isIdentifier() || Iface->Name.identifier() == Hdr.Name;
                    }
                case frontend::ast::DeclKind::TypeAlias:
                    {
                        if (Hdr.Kind != sema::SemDeclKind::TypeAlias)
                        {
                            return false;
                        }
                        const auto* Alias = frontend::ast::cast<frontend::ast::TypeAliasDecl>(AstNode);
                        return !Alias->Name.isIdentifier() || Alias->Name.identifier() == Hdr.Name;
                    }
                case frontend::ast::DeclKind::EnumCase:
                    return Hdr.Kind == sema::SemDeclKind::EnumVariant;
                default:
                    return false;
                }
            };

            std::vector<bool> UsedAst(StaticMemberAsts.size(), false);
            for (const hir::DefId ChildDef : Cont.OrderedDecls)
            {
                auto* MutChild = Session.getMutableDeclHeader(ChildDef);
                if (MutChild == nullptr || MutChild->AstDecl != nullptr || MutChild->IsSynthesized || MutChild->Kind == sema::SemDeclKind::BuiltinIntrinsic)
                {
                    continue;
                }
                for (std::size_t Idx = 0U; Idx < StaticMemberAsts.size(); ++Idx)
                {
                    const auto* AstNode = StaticMemberAsts[Idx];
                    const bool MultiBinding = AstNode->getKind() == frontend::ast::DeclKind::Var || AstNode->getKind() == frontend::ast::DeclKind::EnumCase;
                    if (!MultiBinding && UsedAst[Idx])
                    {
                        continue;
                    }
                    if (AstDeclMatchesHeader(AstNode, *MutChild))
                    {
                        MutChild->AstDecl = AstNode;
                        sema::SemaSession::MetadataHydrationGuard Guard(Session);
                        if (AstNode->getKind() == frontend::ast::DeclKind::Var)
                        {
                            const auto* VarAst = frontend::ast::cast<frontend::ast::VarDecl>(AstNode);
                            for (const auto& B : VarAst->Bindings)
                            {
                                if (B.Target != nullptr)
                                {
                                    if (const auto* BN = B.Target->name(); BN != nullptr && BN->isIdentifier() && BN->identifier() == MutChild->Name)
                                    {
                                        sema::SemVarDetail Detail;
                                        if (const auto* Existing = Session.findVarDetail(ChildDef, nullptr))
                                        {
                                            Detail = *Existing;
                                        }
                                        Detail.Mutability = VarAst->Mutability;
                                        Detail.TypeSyntax = B.Type;
                                        Detail.DefaultExprAst = B.Init;
                                        Detail.HasInitializer = Detail.HasInitializer || (B.Init != nullptr);
                                        Detail.DefinitionScope = ContScope;
                                        Session.storeVarDetail(ChildDef, std::move(Detail), nullptr);
                                        break;
                                    }
                                }
                            }
                        }
                        else if (AstNode->getKind() == frontend::ast::DeclKind::TypeAlias)
                        {
                            const auto* AliasAst = frontend::ast::cast<frontend::ast::TypeAliasDecl>(AstNode);
                            sema::SemTypeAliasDetail Detail;
                            if (const auto* Existing = Session.findTypeAliasDetail(ChildDef, nullptr))
                            {
                                Detail = *Existing;
                            }
                            Detail.TargetExprSyntax = AliasAst->AliasedExpr;
                            Detail.DefinitionScope = ContScope;
                            Session.storeTypeAliasDetail(ChildDef, std::move(Detail), nullptr);
                        }
                        else if (AstNode->getKind() == frontend::ast::DeclKind::EnumCase)
                        {
                            const auto* CaseAst = frontend::ast::cast<frontend::ast::EnumCaseDecl>(AstNode);
                            for (const auto& V : CaseAst->Variants)
                            {
                                if (V.Name.isIdentifier() && V.Name.identifier() == MutChild->Name)
                                {
                                    sema::SemEnumVariantDetail Detail;
                                    if (const auto* Existing = Session.findEnumVariantDetail(ChildDef, nullptr))
                                    {
                                        Detail = *Existing;
                                    }
                                    Detail.DiscriminantExprAst = V.Discriminant;
                                    Detail.HasExplicitValue = Detail.HasExplicitValue || (V.Discriminant != nullptr);
                                    Session.storeEnumVariantDetail(ChildDef, std::move(Detail), nullptr);
                                    break;
                                }
                            }
                        }
                        if (!MultiBinding)
                        {
                            UsedAst[Idx] = true;
                        }
                        break;
                    }
                }
            }
            Cont.ExpansionCompleted = false;
        }
        else
        {
            Cont.ExpansionCompleted = true;
        }

        {
            sema::SemaSession::MetadataHydrationGuard Guard(Session);
            Session.storeExpandedContainer(TargetDef, nullptr, std::move(Cont));
        }
        ActiveShapeHydration.erase(Local->RecordIndex);
        return Session.findExpandedContainer(TargetDef, nullptr);
    }

    std::expected<const sema::TemplateSkeleton*, MetaError> PackageMetadataStore::decodeOrGetTemplateSkeleton(sema::SemaSession& Session, LocalRef TemplateRecordRef, hir::DefId TemplateDef)
    {
        if (const auto It = DecodedTemplates.find(TemplateRecordRef.RecordIndex); It != DecodedTemplates.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(TemplateRecordRef, MetaRecordKind::TemplateHeaderRecord);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        auto OwnerEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex);
        LocalRef ParamScopeRef;
        std::uint32_t ParamCount = 0U;
        if (!OwnerEnt || !Rec->readLocalRef(ParamScopeRef) || !Rec->readULEB32(ParamCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateHeaderRecord", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }

        sema::TemplateSkeleton Skel;
        Skel.TemplateDef = TemplateDef;
        Skel.OriginModule = sema::ModuleId{TemplateDef.ModuleIndex};
        Skel.DefinitionScope = getOrCreateModuleRootScope(Session, Skel.OriginModule);
        if (const auto* DeclHdr = Session.findLoadedDeclHeader(TemplateDef); DeclHdr != nullptr && DeclHdr->OwnerDef.valid())
        {
            if (const auto* OwnerCont = Session.findExpandedContainer(DeclHdr->OwnerDef, nullptr))
            {
                Skel.DefinitionScope = OwnerCont->ContainerScope;
            }
        }
        Skel.TemplateParamScope = Session.nameResolver().createScope(Skel.DefinitionScope, Skel.OriginModule, sema::ScopeKind::TemplateParams, TemplateDef);

        for (std::uint32_t I = 0U; I < ParamCount; ++I)
        {
            LocalRef NRef;
            bool IsType = true;
            bool IsPack = false;
            LocalRef ValTypeRef;
            LocalRef ValTypeSynRef;
            LocalRef OrigRef;
            if (!Rec->readLocalRef(NRef) || !Rec->readBool(IsType) || !Rec->readBool(IsPack) || !Rec->readLocalRef(ValTypeRef) || !Rec->readLocalRef(ValTypeSynRef) || !Rec->readLocalRef(OrigRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateParam", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
            }
            auto NStr = readUtf8String(NRef);
            if (!NStr)
            {
                return std::unexpected(std::move(NStr.error()));
            }
            sema::TemplateParamDesc Desc;
            Desc.Name = core::NamePool::instance().intern(*NStr);
            Desc.IsTypeParam = IsType;
            Desc.IsPack = IsPack;
            if (!ValTypeRef.isNull())
            {
                auto VT = decodeOrGetType(Session, ValTypeRef);
                if (!VT)
                {
                    return std::unexpected(std::move(VT.error()));
                }
                Desc.ResolvedValueParamType = *VT;
            }
            Skel.Params.push_back(std::move(Desc));
        }

        std::uint32_t DefArgCount = 0U;
        if (!Rec->readULEB32(DefArgCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DefaultArgBodyRefs", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }
        for (std::uint32_t I = 0U; I < DefArgCount; ++I)
        {
            LocalRef DRef;
            if (!Rec->readLocalRef(DRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated DefaultArgBodyRef", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
            }
            if (!DRef.isNull() && I < Skel.Params.size())
            {
                Skel.Params[I].HasDefault = true;
            }
        }
        std::uint32_t WhereCount = 0U;
        if (!Rec->readULEB32(WhereCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed WhereItems", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }
        for (std::uint32_t I = 0U; I < WhereCount; ++I)
        {
            LocalRef WSynRef;
            bool WPack = false;
            LocalRef WOrigRef;
            if (!Rec->readLocalRef(WSynRef) || !Rec->readBool(WPack) || !Rec->readLocalRef(WOrigRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated WhereItem", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
            }
        }

        LocalRef DefScopeRef;
        LocalRef BindTableRef;
        std::uint32_t ExtCount = 0U;
        if (!Rec->readLocalRef(DefScopeRef) || !Rec->readLocalRef(BindTableRef) || !Rec->readULEB32(ExtCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateHeaderRecord bindings", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }
        for (std::uint32_t I = 0U; I < ExtCount; ++I)
        {
            auto EEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex);
            if (!EEnt)
            {
                return std::unexpected(std::move(EEnt.error()));
            }
            auto EDef = resolveWireEntityRef(Session, *EEnt);
            if (EDef)
            {
                Skel.VisibleExtensionsAtDef.push_back(*EDef);
            }
        }
        std::uint32_t DeductCount = 0U;
        if (!Rec->readULEB32(DeductCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed KnownDeductibleMemberRefs", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }
        for (std::uint32_t I = 0U; I < DeductCount; ++I)
        {
            auto MEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex);
            if (!MEnt)
            {
                return std::unexpected(std::move(MEnt.error()));
            }
            auto MDef = resolveWireEntityRef(Session, *MEnt);
            if (MDef)
            {
                Skel.KnownDeductibleMembers.push_back(*MDef);
            }
        }
        std::uint32_t AddedMemCount = 0U;
        std::uint32_t AddedBaseCount = 0U;
        if (!Rec->readULEB32(AddedMemCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DefSiteAddedMemberRefs", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }
        for (std::uint32_t I = 0U; I < AddedMemCount; ++I)
        {
            LocalRef Ignored;
            (void)Rec->readLocalRef(Ignored);
        }
        if (!Rec->readULEB32(AddedBaseCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DefSiteAddedBaseRefs", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }
        for (std::uint32_t I = 0U; I < AddedBaseCount; ++I)
        {
            LocalRef Ignored;
            (void)Rec->readLocalRef(Ignored);
        }
        LocalRef ShapeRef;
        LocalRef AstBodyRef;
        if (!Rec->readLocalRef(ShapeRef) || !Rec->readLocalRef(AstBodyRef) || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateHeaderRecord tail", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }

        // Decode TemplateAstBody if present.
        if (!AstBodyRef.isNull())
        {
            auto BodyRec = Reader->readRecord(AstBodyRef, MetaRecordKind::TemplateAstBody);
            if (!BodyRec)
            {
                return std::unexpected(std::move(BodyRec.error()));
            }
            LocalRef ModStrRef;
            std::uint64_t LintMask = 0ULL;
            std::uint32_t RootCount = 0U;
            if (!BodyRec->readLocalRef(ModStrRef) || !BodyRec->readU64LE(LintMask) || !BodyRec->readULEB32(RootCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateAstBody header", AstBodyRef.SectionKind, AstBodyRef.RecordIndex));
            }
            std::vector<std::uint32_t> Roots(RootCount);
            for (std::uint32_t I = 0U; I < RootCount; ++I)
            {
                if (!BodyRec->readULEB32(Roots[I]))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated TemplateAstBody Roots", AstBodyRef.SectionKind, AstBodyRef.RecordIndex));
                }
            }
            std::uint32_t NodeCount = 0U;
            if (!BodyRec->readULEB32(NodeCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateAstBody Nodes count", AstBodyRef.SectionKind, AstBodyRef.RecordIndex));
            }
            std::vector<wire::WireNode> Nodes;
            Nodes.reserve(NodeCount);
            for (std::uint32_t I = 0U; I < NodeCount; ++I)
            {
                auto N = wire::readWireNode(*BodyRec, *Reader, ArtifactPath, AstBodyRef.SectionKind, AstBodyRef.RecordIndex);
                if (!N)
                {
                    return std::unexpected(std::move(N.error()));
                }
                Nodes.push_back(std::move(*N));
            }
            LocalRef OrigRef;
            if (!BodyRec->readLocalRef(OrigRef) || !BodyRec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateAstBody tail", AstBodyRef.SectionKind, AstBodyRef.RecordIndex));
            }

            wire::AstDecodeCallbacks AstCb;
            AstCb.Container = Reader.get();
            AstCb.ArtifactPath = ArtifactPath;
            AstCb.Section = AstBodyRef.SectionKind;
            AstCb.RecordIndex = AstBodyRef.RecordIndex;
            AstCb.ReadString = [this](LocalRef R)
            {
                return readUtf8String(R);
            };
            AstCb.ReadBlob = [this](LocalRef R)
            {
                return readBlobBytes(R);
            };
            AstCb.DecodeTokenOrigin = [this, &Session](LocalRef R) -> std::expected<frontend::ast::TokenOrigin, MetaError>
            {
                auto ORec = Reader->readRecord(R, MetaRecordKind::TokenOrigin);
                if (!ORec)
                {
                    return std::unexpected(std::move(ORec.error()));
                }
                std::uint16_t PkgOrd = 0U;
                LocalRef ModStrRef;
                LocalRef KwModStrRef;
                LocalRef SrcFileRef;
                std::uint64_t StartOff = 0ULL;
                std::uint64_t EndOff = 0ULL;
                bool HasOrd = false;
                std::uint32_t PrePrune = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
                if (!ORec->readU16LE(PkgOrd) || !ORec->readLocalRef(ModStrRef) || !ORec->readLocalRef(KwModStrRef) || !ORec->readLocalRef(SrcFileRef) || !ORec->readULEB128(StartOff) || !ORec->readULEB128(EndOff) || !ORec->readBool(HasOrd))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TokenOrigin in AST", R.SectionKind, R.RecordIndex));
                }
                if (HasOrd && !ORec->readULEB32(PrePrune))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated PrePruneOrdinal in AST", R.SectionKind, R.RecordIndex));
                }
                frontend::ast::TokenOrigin Orig;
                if (!SrcFileRef.isNull())
                {
                    auto SrcId = decodeOrGetSourceFile(Session, SrcFileRef);
                    if (!SrcId)
                    {
                        return std::unexpected(std::move(SrcId.error()));
                    }
                    Orig.Source = *SrcId;
                }
                Orig.Span = core::SourceRange::fromByteOffsets(static_cast<std::size_t>(StartOff), static_cast<std::size_t>(EndOff));
                Orig.PrePruneOrdinal = PrePrune;
                return Orig;
            };
            auto Decoded = wire::decodeAstNodeTable(Nodes, Session.syntheticAstContext(), AstCb);
            if (!Decoded)
            {
                return std::unexpected(std::move(Decoded.error()));
            }
            if (!Roots.empty() && Roots[0] < Decoded->Decls.size())
            {
                Skel.AstDecl = Decoded->Decls[Roots[0]];
            }
        }

        // Bind WhereClause, template parameter syntax nodes, and AstDecl back onto the skeleton and declaration header.
        if (Skel.AstDecl != nullptr)
        {
            const frontend::ast::TemplateHeader* TplHdr = nullptr;
            switch (Skel.AstDecl->getKind())
            {
            case frontend::ast::DeclKind::CompositeType:
                TplHdr = frontend::ast::cast<frontend::ast::CompositeTypeDecl>(Skel.AstDecl)->modifiers().Template;
                break;
            case frontend::ast::DeclKind::Func:
                TplHdr = frontend::ast::cast<frontend::ast::FuncDecl>(Skel.AstDecl)->modifiers().Template;
                break;
            case frontend::ast::DeclKind::Interface:
                TplHdr = frontend::ast::cast<frontend::ast::InterfaceDecl>(Skel.AstDecl)->modifiers().Template;
                break;
            case frontend::ast::DeclKind::Extend:
                TplHdr = frontend::ast::cast<frontend::ast::ExtendDecl>(Skel.AstDecl)->modifiers().Template;
                break;
            case frontend::ast::DeclKind::TypeAlias:
                TplHdr = frontend::ast::cast<frontend::ast::TypeAliasDecl>(Skel.AstDecl)->modifiers().Template;
                break;
            case frontend::ast::DeclKind::Attribute:
                TplHdr = frontend::ast::cast<frontend::ast::AttributeDecl>(Skel.AstDecl)->modifiers().Template;
                break;
            case frontend::ast::DeclKind::Decorator:
                TplHdr = frontend::ast::cast<frontend::ast::DecoratorDecl>(Skel.AstDecl)->modifiers().Template;
                break;
            default:
                break;
            }
            if (TplHdr != nullptr)
            {
                Skel.WhereAst = TplHdr->Where;
                std::size_t ParamIdx = 0U;
                for (const auto& AstParam : TplHdr->Params)
                {
                    if (const auto* Norm = AstParam.normal(); Norm != nullptr && ParamIdx < Skel.Params.size())
                    {
                        Skel.Params[ParamIdx].ValueParamTypeAst = Norm->Type;
                        Skel.Params[ParamIdx].DefaultArgAst = Norm->DefaultValue;
                        Skel.Params[ParamIdx].HasDefault = Norm->DefaultValue != nullptr;
                        Skel.Params[ParamIdx].Span = AstParam.Span;
                        ++ParamIdx;
                    }
                }
            }
            if (auto* MutHdr = Session.getMutableDeclHeader(TemplateDef))
            {
                MutHdr->AstDecl = Skel.AstDecl;
                if (!MutHdr->LexicalScope.valid())
                {
                    MutHdr->LexicalScope = Skel.DefinitionScope;
                }
            }
        }

        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeTemplateSkeleton(TemplateDef, std::move(Skel));
        const auto* Stored = Session.findTemplateSkeleton(TemplateDef);
        DecodedTemplates.emplace(TemplateRecordRef.RecordIndex, Stored);
        return Stored;
    }

    std::expected<const hir::HirFuncBody*, MetaError> PackageMetadataStore::decodeOrGetHirEvalBody(sema::SemaSession& Session, LocalRef BodyRecordRef, const sema::BodyLookupKey& Key)
    {
        if (const auto It = DecodedHirBodies.find(BodyRecordRef.RecordIndex); It != DecodedHirBodies.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(BodyRecordRef, MetaRecordKind::CheckedHirEvalBody);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }

        wire::HirDecodeCallbacks Cb;
        Cb.Session = &Session;
        Cb.Container = Reader.get();
        Cb.ArtifactPath = ArtifactPath;
        Cb.Section = BodyRecordRef.SectionKind;
        Cb.RecordIndex = BodyRecordRef.RecordIndex;
        Cb.ReadString = [this](LocalRef R)
        {
            return readUtf8String(R);
        };
        Cb.DecodeHirOrigin = [this, &Session](LocalRef R) -> std::expected<std::tuple<core::SourceId, core::SourceRange, hir::HirOriginId>, MetaError>
        {
            auto ORec = Reader->readRecord(R, MetaRecordKind::TokenOrigin);
            if (!ORec)
            {
                return std::unexpected(std::move(ORec.error()));
            }
            std::uint16_t PkgOrd = 0U;
            LocalRef ModStrRef;
            LocalRef KwModStrRef;
            LocalRef SrcFileRef;
            std::uint64_t StartOff = 0ULL;
            std::uint64_t EndOff = 0ULL;
            bool HasOrd = false;
            std::uint32_t PrePrune = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            if (!ORec->readU16LE(PkgOrd) || !ORec->readLocalRef(ModStrRef) || !ORec->readLocalRef(KwModStrRef) || !ORec->readLocalRef(SrcFileRef) || !ORec->readULEB128(StartOff) || !ORec->readULEB128(EndOff) || !ORec->readBool(HasOrd))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TokenOrigin in HIR", R.SectionKind, R.RecordIndex));
            }
            if (HasOrd && !ORec->readULEB32(PrePrune))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated PrePruneOrdinal in HIR", R.SectionKind, R.RecordIndex));
            }
            core::SourceId SrcId;
            if (!SrcFileRef.isNull())
            {
                auto S = decodeOrGetSourceFile(Session, SrcFileRef);
                if (!S)
                {
                    return std::unexpected(std::move(S.error()));
                }
                SrcId = *S;
            }
            const core::SourceRange Span = core::SourceRange::fromByteOffsets(static_cast<std::size_t>(StartOff), static_cast<std::size_t>(EndOff));
            sema::HirSourceOrigin HOrig;
            HOrig.Source = SrcId;
            HOrig.Span = Span;
            HOrig.PrePruneTokenOrdinal = PrePrune;
            const hir::HirOriginId HId = Session.registerHirOrigin(HOrig);
            return std::make_tuple(SrcId, Span, HId);
        };
        Cb.DecodeEntity = [this, &Session](const WireEntityRef& E)
        {
            return resolveWireEntityRef(Session, E);
        };
        Cb.DecodeType = [this, &Session](LocalRef R)
        {
            return decodeOrGetType(Session, R);
        };
        Cb.DecodeInstance = [this, &Session](LocalRef R)
        {
            return decodeOrGetMonomorphKey(Session, R);
        };
        Cb.DecodeConstVal = [this, &Session](LocalRef R)
        {
            return decodeOrGetConstVal(Session, R);
        };
        Cb.DecodeQuoteTemplate = [this, &Session](LocalRef R)
        {
            return decodeOrGetQuoteTemplateId(Session, R);
        };
        Cb.ResolveModuleIndex = [&Session, this](std::string_view ModPath) -> std::expected<std::uint32_t, MetaError>
        {
            if (const auto Found = Session.findModuleByPath(ModPath))
            {
                return Found->Index;
            }
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "module '" + std::string(ModPath) + "' referenced by HirComptimeTypeQueryExpr not found in session"));
        };

        auto Decoded = wire::decodeHirEvalBody(*Rec, Key, Cb);
        if (!Decoded)
        {
            return std::unexpected(std::move(Decoded.error()));
        }
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.registerLoweredBody(Key, *Decoded);
        DecodedHirBodies.emplace(BodyRecordRef.RecordIndex, *Decoded);
        return *Decoded;
    }

    std::expected<std::uint32_t, MetaError> PackageMetadataStore::decodeOrGetQuoteTemplateId(sema::SemaSession& Session, LocalRef QuoteTemplateRef)
    {
        if (const auto It = DecodedQuoteTemplateIds.find(QuoteTemplateRef.RecordIndex); It != DecodedQuoteTemplateIds.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(QuoteTemplateRef, MetaRecordKind::QuoteTemplate);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef ModStrRef;
        bool HasKind = false;
        std::string KindStr;
        LocalRef KindSynRef;
        LocalRef HygRef;
        if (!Rec->readLocalRef(ModStrRef) || !Rec->readBool(HasKind))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed QuoteTemplate", QuoteTemplateRef.SectionKind, QuoteTemplateRef.RecordIndex));
        }
        if (HasKind && !Rec->readFramedString(KindStr))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated CodeSlotKind in QuoteTemplate", QuoteTemplateRef.SectionKind, QuoteTemplateRef.RecordIndex));
        }
        if (!Rec->readLocalRef(KindSynRef) || !Rec->readLocalRef(HygRef))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed QuoteTemplate refs", QuoteTemplateRef.SectionKind, QuoteTemplateRef.RecordIndex));
        }
        auto ModStr = readUtf8String(ModStrRef);
        if (!ModStr)
        {
            return std::unexpected(std::move(ModStr.error()));
        }
        sema::QuoteTemplateRecord Record;
        if (const auto M = Session.findModuleByPath(*ModStr))
        {
            Record.OriginModule = *M;
        }
        if (HasKind)
        {
            Record.SlotKind = wire::parseCodeSlotKindWire(KindStr).value_or(frontend::ast::CodeSlotKind::Expr);
        }
        if (!HygRef.isNull())
        {
            auto H = decodeOrGetHygieneContext(Session, HygRef);
            if (!H)
            {
                return std::unexpected(std::move(H.error()));
            }
            Record.DefinitionHygiene = *H;
        }
        const std::uint32_t Id = Session.registerQuoteTemplate(std::move(Record));
        DecodedQuoteTemplateIds.emplace(QuoteTemplateRef.RecordIndex, Id);
        return Id;
    }

    std::expected<sema::CodeFragmentId, MetaError> PackageMetadataStore::decodeOrGetCodeFragmentId(sema::SemaSession& Session, LocalRef FragmentRef)
    {
        if (const auto It = DecodedCodeFragmentIds.find(FragmentRef.RecordIndex); It != DecodedCodeFragmentIds.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(FragmentRef, MetaRecordKind::ConstructedCodeFragment);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        std::string SlotStr;
        std::string SpecStr;
        LocalRef HygRef;
        bool IsWherePack = false;
        LocalRef WhereOrigRef;
        if (!Rec->readFramedString(SlotStr) || !Rec->readFramedString(SpecStr) || !Rec->readLocalRef(HygRef) || !Rec->readBool(IsWherePack) || !Rec->readLocalRef(WhereOrigRef))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstructedCodeFragment", FragmentRef.SectionKind, FragmentRef.RecordIndex));
        }
        const auto SlotKind = wire::parseCodeSlotKindWire(SlotStr);
        const auto SpecKind = wire::parseSpecialFragmentKind(SpecStr);
        if (!SlotKind || !SpecKind)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown CodeSlotKind or SpecialFragmentKind", FragmentRef.SectionKind, FragmentRef.RecordIndex));
        }

        const sema::CodeFragmentId Id = Session.reserveCodeFragment(sema::ImportedCodeFragmentOrigin{Manifest.BuildUuid, FragmentRef.RecordIndex});
        DecodedCodeFragmentIds.emplace(FragmentRef.RecordIndex, Id);

        sema::CodeFragmentRecord Frag;
        Frag.Id = Id;
        Frag.SlotKind = *SlotKind;
        Frag.SpecialKind = *SpecKind;
        Frag.IsWherePackExpansion = IsWherePack;
        Frag.PrimarySubstitutionOwner = Session.substitutionOwner(Id);
        if (!HygRef.isNull())
        {
            auto H = decodeOrGetHygieneContext(Session, HygRef);
            if (!H)
            {
                return std::unexpected(std::move(H.error()));
            }
            Frag.DefinitionHygiene = *H;
        }
        (void)Session.finishCodeFragment(Id, std::move(Frag));
        return Id;
    }

    std::expected<const sema::InstantiatedDeclAttrs*, MetaError> PackageMetadataStore::decodeOrGetInstantiatedAttrs(sema::SemaSession& Session, hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        return Session.findInstantiatedAttrs(Def, Instance);
    }

    std::expected<const sema::AttributeDef*, MetaError> PackageMetadataStore::decodeOrGetAttributeDef(sema::SemaSession& Session, LocalRef AttrDefRef)
    {
        if (const auto It = DecodedAttrDefs.find(AttrDefRef.RecordIndex); It != DecodedAttrDefs.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(AttrDefRef, MetaRecordKind::AttributeDefRecord);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        auto OwnerEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, AttrDefRef.SectionKind, AttrDefRef.RecordIndex);
        if (!OwnerEnt)
        {
            return std::unexpected(std::move(OwnerEnt.error()));
        }
        auto OwnerDef = resolveWireEntityRef(Session, *OwnerEnt);
        if (!OwnerDef)
        {
            return std::unexpected(std::move(OwnerDef.error()));
        }
        std::string BuiltinStr;
        if (!Rec->readFramedString(BuiltinStr))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AttributeDefRecord", AttrDefRef.SectionKind, AttrDefRef.RecordIndex));
        }
        const auto BuiltinKind = wire::parseBuiltinAttrKind(BuiltinStr);
        if (!BuiltinKind)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown BuiltinAttrKind", AttrDefRef.SectionKind, AttrDefRef.RecordIndex));
        }
        sema::AttributeDef Def;
        Def.AttrDefId = *OwnerDef;
        Def.BuiltinKind = *BuiltinKind;
        for (std::size_t ScopeIdx = 0U; ScopeIdx < 3U; ++ScopeIdx)
        {
            std::uint64_t Mask = 0ULL;
            if (!Rec->readU64LE(Mask))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated TargetMaskByScope", AttrDefRef.SectionKind, AttrDefRef.RecordIndex));
            }
            Def.TargetMaskByScope[ScopeIdx] = Mask;
        }
        std::string RetentionStr;
        LocalRef TplRef;
        bool HasCompanion = false;
        if (!Rec->readBool(Def.IsRepeatable) || !Rec->readBool(Def.RawIdentifierArgs) || !Rec->readFramedString(RetentionStr) || !Rec->readLocalRef(TplRef) || !Rec->readBool(HasCompanion))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AttributeDefRecord body", AttrDefRef.SectionKind, AttrDefRef.RecordIndex));
        }
        Def.Retention = wire::parseAttrRetentionKind(RetentionStr).value_or(sema::AttrRetentionKind::Comptime);
        if (HasCompanion)
        {
            auto CompEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, AttrDefRef.SectionKind, AttrDefRef.RecordIndex);
            if (!CompEnt)
            {
                return std::unexpected(std::move(CompEnt.error()));
            }
            auto CompDef = resolveWireEntityRef(Session, *CompEnt);
            if (!CompDef)
            {
                return std::unexpected(std::move(CompDef.error()));
            }
            Def.CompanionRecordStructDef = *CompDef;
        }
        LocalRef MetaRecTypeRef;
        if (!Rec->readLocalRef(MetaRecTypeRef) || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AttributeDefRecord tail", AttrDefRef.SectionKind, AttrDefRef.RecordIndex));
        }
        if (!MetaRecTypeRef.isNull())
        {
            auto T = decodeOrGetType(Session, MetaRecTypeRef);
            if (!T)
            {
                return std::unexpected(std::move(T.error()));
            }
            Def.MetaRecordType = *T;
        }
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        (void)Session.registerCustomAttribute(Def);
        const auto* Stored = Session.findAttributeDef(*OwnerDef);
        DecodedAttrDefs.emplace(AttrDefRef.RecordIndex, Stored);
        return Stored;
    }

    std::expected<const sema::DecoratorDef*, MetaError> PackageMetadataStore::decodeOrGetDecoratorDef(sema::SemaSession& Session, LocalRef DecoDefRef)
    {
        if (const auto It = DecodedDecoratorDefs.find(DecoDefRef.RecordIndex); It != DecodedDecoratorDefs.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(DecoDefRef, MetaRecordKind::DecoratorDefRecord);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        auto OwnerEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, DecoDefRef.SectionKind, DecoDefRef.RecordIndex);
        if (!OwnerEnt)
        {
            return std::unexpected(std::move(OwnerEnt.error()));
        }
        auto OwnerDef = resolveWireEntityRef(Session, *OwnerEnt);
        if (!OwnerDef)
        {
            return std::unexpected(std::move(OwnerDef.error()));
        }
        std::string RoleStr;
        bool IsTpl = false;
        if (!Rec->readFramedString(RoleStr) || !Rec->readBool(IsTpl))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DecoratorDefRecord", DecoDefRef.SectionKind, DecoDefRef.RecordIndex));
        }
        const auto Role = wire::parseDecoratorRoleKind(RoleStr);
        if (!Role)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown DecoratorRoleKind", DecoDefRef.SectionKind, DecoDefRef.RecordIndex));
        }
        sema::DecoratorDef Def;
        Def.DecoratorDefId = *OwnerDef;
        Def.Role = *Role;
        Def.IsTemplate = IsTpl;
        for (std::size_t ScopeIdx = 0U; ScopeIdx < 3U; ++ScopeIdx)
        {
            if (!Rec->readU64LE(Def.TargetMaskByScope[ScopeIdx]))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated TargetMaskByScope in DecoratorDefRecord", DecoDefRef.SectionKind, DecoDefRef.RecordIndex));
            }
        }
        LocalRef TplRef;
        LocalRef FirstParamRef;
        LocalRef RetTypeRef;
        LocalRef SigRef;
        LocalRef EvalBodyRef;
        if (!Rec->readLocalRef(TplRef) || !Rec->readLocalRef(FirstParamRef) || !Rec->readLocalRef(RetTypeRef) || !Rec->readLocalRef(SigRef) || !Rec->readLocalRef(EvalBodyRef))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DecoratorDefRecord refs", DecoDefRef.SectionKind, DecoDefRef.RecordIndex));
        }
        if (!FirstParamRef.isNull())
        {
            auto FT = decodeOrGetType(Session, FirstParamRef);
            if (!FT)
            {
                return std::unexpected(std::move(FT.error()));
            }
            Def.FirstParamType = *FT;
        }
        if (!RetTypeRef.isNull())
        {
            auto RT = decodeOrGetType(Session, RetTypeRef);
            if (!RT)
            {
                return std::unexpected(std::move(RT.error()));
            }
            Def.ReturnType = *RT;
        }
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.registerDecoratorDef(*OwnerDef, std::move(Def));
        const auto* Stored = Session.findDecoratorDef(*OwnerDef);
        DecodedDecoratorDefs.emplace(DecoDefRef.RecordIndex, Stored);
        return Stored;
    }

    std::expected<bool, MetaError> PackageMetadataStore::hydrateWellKnownItems(sema::SemaSession& Session, sema::WellKnownItems& OutItems)
    {
        if (!Manifest.WellKnownItemsRef)
        {
            return true;
        }
        auto Rec = Reader->readRecord(*Manifest.WellKnownItemsRef, MetaRecordKind::WellKnownItemsRecord);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        std::uint32_t Count = 0U;
        if (!Rec->readULEB32(Count))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed WellKnownItemsRecord", Manifest.WellKnownItemsRef->SectionKind, Manifest.WellKnownItemsRef->RecordIndex));
        }
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            std::string KindName;
            if (!Rec->readFramedString(KindName))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated WellKnownItemKind", Manifest.WellKnownItemsRef->SectionKind, Manifest.WellKnownItemsRef->RecordIndex));
            }
            const auto ItemKind = wire::parseWellKnownItemKind(KindName);
            if (!ItemKind)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown WellKnownItemKind '" + KindName + "'", Manifest.WellKnownItemsRef->SectionKind, Manifest.WellKnownItemsRef->RecordIndex));
            }
            auto Ent = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Manifest.WellKnownItemsRef->SectionKind, Manifest.WellKnownItemsRef->RecordIndex);
            if (!Ent)
            {
                return std::unexpected(std::move(Ent.error()));
            }
            auto Def = resolveWireEntityRef(Session, *Ent);
            if (!Def)
            {
                return std::unexpected(std::move(Def.error()));
            }
            OutItems.bind(*ItemKind, *Def);
            // Wire language item bindings directly into TypeTable as well.
            if (*ItemKind == sema::WellKnownItemKind::StringType)
            {
                Session.typeTable().bindBuiltinStringDef(*Def);
                const hir::TypeId StrType = Session.typeTable().builtinString();
                if (const auto Local = findLocalDeclRef(*Def))
                {
                    if (const auto DetailRef = findDeclDetailRef(*Local))
                    {
                        auto InfoRes = decodeOrGetNominalTypeInfo(Session, StrType, *DetailRef);
                        if (!InfoRes)
                        {
                            return std::unexpected(std::move(InfoRes.error()));
                        }
                        (void)decodeOrGetLayoutForType(Session, StrType);
                    }
                }
                if (const auto* StrCont = Session.findExpandedContainer(*Def, nullptr))
                {
                    Session.nameResolver().scope(StrCont->ContainerScope).BoundSelfType = StrType;
                }
            }
            else if (*ItemKind == sema::WellKnownItemKind::TaskType)
            {
                Session.typeTable().bindTaskTemplate(*Def);
            }
            else if (*ItemKind == sema::WellKnownItemKind::GeneratorType)
            {
                Session.typeTable().bindGeneratorTemplate(*Def, hir::GeneratorKind::Sync);
            }
            else if (*ItemKind == sema::WellKnownItemKind::AsyncGeneratorType)
            {
                Session.typeTable().bindGeneratorTemplate(*Def, hir::GeneratorKind::Async);
            }
            else if (sema::WellKnownItems::isRuntimeReflectHandleKind(*ItemKind))
            {
                Session.typeTable().bindRuntimeReflectHandle(*Def);
            }
        }
        if (!Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in WellKnownItemsRecord", Manifest.WellKnownItemsRef->SectionKind, Manifest.WellKnownItemsRef->RecordIndex));
        }
        const auto SliceDef = OutItems.tryGet(sema::WellKnownItemKind::SliceType);
        const auto MutSliceDef = OutItems.tryGet(sema::WellKnownItemKind::MutSliceType);
        if (SliceDef && MutSliceDef)
        {
            Session.typeTable().bindBuiltinSliceDefs(*SliceDef, *MutSliceDef);
        }
        return true;
    }

    std::optional<LocalRef> PackageMetadataStore::findLocalDeclRef(hir::DefId Def) const noexcept
    {
        const auto It = SessionDefToLocalDecl.find(Def.packed());
        return It != SessionDefToLocalDecl.end() ? std::optional<LocalRef>{It->second} : std::nullopt;
    }

    std::optional<std::span<const std::uint8_t>> PackageMetadataStore::findStableDeclKey(hir::DefId Def) const noexcept
    {
        const auto It = SessionDefToStableDeclKey.find(Def.packed());
        if (It == SessionDefToStableDeclKey.end())
        {
            return std::nullopt;
        }
        return std::span<const std::uint8_t>(It->second);
    }

    std::optional<LocalRef> PackageMetadataStore::findLocalTypeRef(hir::TypeId Type) const noexcept
    {
        const auto It = SessionTypeToLocalType.find(Type.Index);
        return It != SessionTypeToLocalType.end() ? std::optional<LocalRef>{It->second} : std::nullopt;
    }

    std::optional<LocalRef> PackageMetadataStore::findLocalInstanceRef(const hir::MonomorphKey* Instance) const noexcept
    {
        const auto It = SessionKeyToLocalInstance.find(Instance);
        return It != SessionKeyToLocalInstance.end() ? std::optional<LocalRef>{It->second} : std::nullopt;
    }

    std::optional<LocalRef> PackageMetadataStore::findDeclDetailRef(LocalRef DeclHeaderRef) const noexcept
    {
        const auto It = DeclDetailRefs.find(DeclHeaderRef.RecordIndex);
        return It != DeclDetailRefs.end() ? std::optional<LocalRef>{It->second} : std::nullopt;
    }

    std::optional<LocalRef> PackageMetadataStore::findDeclTemplateRef(LocalRef DeclHeaderRef) const noexcept
    {
        const auto It = DeclTemplateRefs.find(DeclHeaderRef.RecordIndex);
        return It != DeclTemplateRefs.end() ? std::optional<LocalRef>{It->second} : std::nullopt;
    }

    // ---- PackageStoreRegistry ----

    std::size_t PackageStoreRegistry::OriginKeyHash::operator()(const OriginHygieneMarkKey& Key) const noexcept
    {
        std::size_t H = std::hash<bool>{}(Key.IsExpansionMark);
        H = core::hashCombine(H, std::hash<std::uint32_t>{}(Key.OriginMarkValue));
        for (const std::uint8_t B : Key.OriginBuildUuid)
        {
            H = core::hashCombine(H, B);
        }
        return H;
    }

    std::size_t PackageStoreRegistry::OriginKeyHash::operator()(const AttrRecordSlotOrigin& Key) const noexcept
    {
        std::size_t H = LocalRefHash{}(Key.OriginLocalRef);
        for (const std::uint8_t B : Key.OriginBuildUuid)
        {
            H = core::hashCombine(H, B);
        }
        return H;
    }

    PackageStoreRegistry::PackageStoreRegistry(const PackageResourceRootMap& ResourceRoots)
        : ResourceRoots(ResourceRoots)
    {
    }

    std::expected<PackageMetadataStore*, MetaError> PackageStoreRegistry::loadAndRegisterPackage(std::string_view ExpectedPackageName, std::string_view FilePath, bool IsDirect)
    {
        auto Lock = PublicationFileLock::acquire(FilePath);
        if (!Lock)
        {
            return std::unexpected(std::move(Lock.error()));
        }

        auto ReaderRes = InkMetaContainerReader::openFile(FilePath);
        if (!ReaderRes)
        {
            return std::unexpected(std::move(ReaderRes.error()));
        }
        std::shared_ptr<InkMetaContainerReader> SharedReader(std::move(*ReaderRes));
        auto Lite = readPackageManifestLite(*SharedReader, FilePath, ExpectedPackageName);
        if (!Lite)
        {
            return std::unexpected(std::move(Lite.error()));
        }
        auto Lease = GenerationLease::acquireReadLease(FilePath, Lite->BuildUuid);
        if (!Lease)
        {
            return std::unexpected(std::move(Lease.error()));
        }
        Lock->release();

        if (auto* Existing = findPackage(Lite->PackageName))
        {
            if (std::memcmp(Existing->buildUuid().data(), Lite->BuildUuid.data(), 16U) != 0)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, FilePath, "conflicting BuildUuid for package '" + Lite->PackageName + "': already loaded generation " + uuidToHex(Existing->buildUuid()) + ", attempted " + uuidToHex(Lite->BuildUuid)));
            }
            if (IsDirect)
            {
                DirectDependencyNames.insert(Lite->PackageName);
            }
            return Existing;
        }

        std::unique_ptr<PackageMetadataStore> Store(new PackageMetadataStore(*this, std::string(FilePath), std::move(*Lease), std::move(SharedReader)));
        if (auto Status = Store->loadManifestSummary(ExpectedPackageName); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        PackageMetadataStore* Raw = Store.get();
        StoresByPackageName.emplace(std::string(Raw->packageName()), Raw);
        if (IsDirect)
        {
            DirectDependencyNames.insert(std::string(Raw->packageName()));
        }
        OwnedStores.push_back(std::move(Store));
        return Raw;
    }

    std::expected<PackageMetadataStore*, MetaError> PackageStoreRegistry::loadInspectionRoot(std::string_view FilePath)
    {
        auto Lock = PublicationFileLock::acquire(FilePath);
        if (!Lock)
        {
            return std::unexpected(std::move(Lock.error()));
        }
        auto ReaderRes = InkMetaContainerReader::openFile(FilePath);
        if (!ReaderRes)
        {
            return std::unexpected(std::move(ReaderRes.error()));
        }
        std::shared_ptr<InkMetaContainerReader> SharedReader(std::move(*ReaderRes));
        auto Lite = readPackageManifestLite(*SharedReader, FilePath, std::nullopt);
        if (!Lite)
        {
            return std::unexpected(std::move(Lite.error()));
        }
        auto Lease = GenerationLease::acquireReadLease(FilePath, Lite->BuildUuid);
        if (!Lease)
        {
            return std::unexpected(std::move(Lease.error()));
        }
        Lock->release();

        if (auto* Existing = findPackage(Lite->PackageName))
        {
            if (std::memcmp(Existing->buildUuid().data(), Lite->BuildUuid.data(), 16U) != 0)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, FilePath, "conflicting BuildUuid for inspection root '" + Lite->PackageName + "'"));
            }
            return Existing;
        }
        std::unique_ptr<PackageMetadataStore> Store(new PackageMetadataStore(*this, std::string(FilePath), std::move(*Lease), std::move(SharedReader)));
        if (auto Status = Store->loadManifestSummary(std::nullopt); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        PackageMetadataStore* Raw = Store.get();
        StoresByPackageName.emplace(std::string(Raw->packageName()), Raw);
        OwnedStores.push_back(std::move(Store));
        return Raw;
    }

    std::expected<void, MetaError> PackageStoreRegistry::inheritPinnedPackages(const PackageStoreRegistry& Loaded)
    {
        for (const auto& Store : Loaded.OwnedStores)
        {
            if (auto* Existing = findPackage(Store->packageName()))
            {
                if (std::memcmp(Existing->buildUuid().data(), Store->buildUuid().data(), 16U) != 0)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, Store->artifactPath(), "conflicting BuildUuid when inheriting pinned package '" + std::string(Store->packageName()) + "'"));
                }
                continue;
            }
            std::unique_ptr<PackageMetadataStore> Clone(new PackageMetadataStore(*this, *Store));
            PackageMetadataStore* Raw = Clone.get();
            StoresByPackageName.emplace(std::string(Raw->packageName()), Raw);
            if (Loaded.isDirectDependency(Raw->packageName()))
            {
                DirectDependencyNames.insert(std::string(Raw->packageName()));
            }
            OwnedStores.push_back(std::move(Clone));
        }
        return {};
    }

    bool PackageStoreRegistry::isDirectDependency(std::string_view PackageName) const noexcept
    {
        return DirectDependencyNames.contains(std::string(PackageName));
    }

    std::expected<void, MetaError> PackageStoreRegistry::wireAndVerifyAllDependencies()
    {
        // Verify unique BuildUuid across distinct package names and wire every DependentPackage.
        std::unordered_map<std::string, std::string> UuidToPkg;
        for (const auto& Store : OwnedStores)
        {
            const std::string Hex = uuidToHex(Store->buildUuid());
            if (const auto [It, Inserted] = UuidToPkg.emplace(Hex, std::string(Store->packageName())); !Inserted && It->second != Store->packageName())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, Store->artifactPath(), "duplicate BuildUuid " + Hex + " shared by packages '" + It->second + "' and '" + std::string(Store->packageName()) + "'"));
            }
        }

        for (const auto& Store : OwnedStores)
        {
            std::vector<PackageMetadataStore*> Wired;
            Wired.reserve(Store->dependentPackages().size());
            for (const auto& Dep : Store->dependentPackages())
            {
                PackageMetadataStore* Found = findPackage(Dep.PackageName);
                if (Found == nullptr)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, Store->artifactPath(), "missing required dependency package '" + Dep.PackageName + "' needed by '" + std::string(Store->packageName()) + "'"));
                }
                if (std::memcmp(Found->buildUuid().data(), Dep.BuildUuid.data(), 16U) != 0)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, Store->artifactPath(), "dependency generation conflict for '" + Dep.PackageName + "': '" + std::string(Store->packageName()) + "' requires " + uuidToHex(Dep.BuildUuid) + ", but loaded snapshot is " + uuidToHex(Found->buildUuid())));
                }
                Wired.push_back(Found);
            }
            Store->bindResolvedDependencies(std::move(Wired));
        }
        return {};
    }

    PackageMetadataStore* PackageStoreRegistry::findPackage(std::string_view PackageName) const noexcept
    {
        const auto It = StoresByPackageName.find(std::string(PackageName));
        return It != StoresByPackageName.end() ? It->second : nullptr;
    }

    PackageMetadataStore* PackageStoreRegistry::findPackageByBuildUuid(std::span<const std::uint8_t, 16> BuildUuid) const noexcept
    {
        for (const auto& Store : OwnedStores)
        {
            if (std::memcmp(Store->buildUuid().data(), BuildUuid.data(), 16U) == 0)
            {
                return Store.get();
            }
        }
        return nullptr;
    }

    std::span<const std::unique_ptr<PackageMetadataStore>> PackageStoreRegistry::stores() const noexcept
    {
        return OwnedStores;
    }

    std::expected<std::uint32_t, MetaError> PackageStoreRegistry::mapOrAllocateSessionHygieneMark(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, bool IsExpansionMark, std::uint32_t OriginMarkValue)
    {
        if (OriginMarkValue == 0U)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, {}, "zero hygiene mark is forbidden in .inkmeta"));
        }
        OriginHygieneMarkKey Key;
        std::memcpy(Key.OriginBuildUuid.data(), OriginBuildUuid.data(), 16U);
        Key.IsExpansionMark = IsExpansionMark;
        Key.OriginMarkValue = OriginMarkValue;
        if (const auto It = SessionHygieneMarkMap.find(Key); It != SessionHygieneMarkMap.end())
        {
            return It->second;
        }
        const std::uint32_t Allocated = IsExpansionMark ? Session.hygieneTable().allocateExpansionMark() : Session.hygieneTable().allocateScopeMark();
        SessionHygieneMarkMap.emplace(Key, Allocated);
        if (IsExpansionMark)
        {
            SessionExpansionMarkOrigins.emplace(Allocated, Key);
        }
        else
        {
            SessionScopeMarkOrigins.emplace(Allocated, Key);
        }
        return Allocated;
    }

    std::expected<std::uint32_t, MetaError> PackageStoreRegistry::resolveOrDecodeAttrRecordSlot(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef OriginSlotRef)
    {
        AttrRecordSlotOrigin Key;
        std::memcpy(Key.OriginBuildUuid.data(), OriginBuildUuid.data(), 16U);
        Key.OriginLocalRef = OriginSlotRef;
        if (const auto It = SessionAttrRecordSlotMap.find(Key); It != SessionAttrRecordSlotMap.end())
        {
            return It->second;
        }
        PackageMetadataStore* OriginStore = findPackageByBuildUuid(OriginBuildUuid);
        if (OriginStore == nullptr)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, {}, "missing origin package for AttrRecordSlot"));
        }
        auto Rec = OriginStore->container().readRecord(OriginSlotRef, MetaRecordKind::AttrRecordSlot);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef RecordValRef;
        if (!Rec->readLocalRef(RecordValRef) || !RecordValRef.isValid() || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, OriginStore->artifactPath(), "malformed AttrRecordSlot", OriginSlotRef.SectionKind, OriginSlotRef.RecordIndex));
        }
        auto ValId = OriginStore->decodeOrGetConstVal(Session, RecordValRef);
        if (!ValId)
        {
            return std::unexpected(std::move(ValId.error()));
        }
        const std::uint32_t SlotId = Session.constValPool().allocateAttrRecordSlot(Session.constValPool().get(*ValId));
        SessionAttrRecordSlotMap.emplace(Key, SlotId);
        AttrRecordSlotOrigins.emplace(SlotId, Key);
        return SlotId;
    }

    std::optional<AttrRecordSlotOrigin> PackageStoreRegistry::findAttrRecordSlotOrigin(std::uint32_t ReadonlyRecordSlotId) const noexcept
    {
        const auto It = AttrRecordSlotOrigins.find(ReadonlyRecordSlotId);
        return It != AttrRecordSlotOrigins.end() ? std::optional<AttrRecordSlotOrigin>{It->second} : std::nullopt;
    }

    void PackageStoreRegistry::visitSessionOrigins(const std::function<void(std::span<const std::uint8_t, 16>, MetaRecordKind, LocalRef, std::uint32_t)>& VisitRecord, const std::function<void(std::span<const std::uint8_t, 16>, bool, std::uint32_t, std::uint32_t)>& VisitMark) const
    {
        if (VisitRecord)
        {
            for (const auto& Store : OwnedStores)
            {
                const auto Uuid = Store->buildUuid();
                for (const auto& [LocalIdx, SessionId] : Store->DecodedQuoteTemplateIds)
                {
                    VisitRecord(Uuid, MetaRecordKind::QuoteTemplate, LocalRef{MetaSectionKind::Fragments, LocalIdx}, SessionId);
                }
                for (const auto& [LocalIdx, FragId] : Store->DecodedCodeFragmentIds)
                {
                    VisitRecord(Uuid, MetaRecordKind::ConstructedCodeFragment, LocalRef{MetaSectionKind::Fragments, LocalIdx}, FragId.Index);
                }
                for (const auto& [LocalIdx, SlotId] : Store->DecodedReadonlySlotIds)
                {
                    VisitRecord(Uuid, MetaRecordKind::ComptimeReadonlySlot, LocalRef{MetaSectionKind::Values, LocalIdx}, SlotId);
                }
            }
            for (const auto& [Origin, SessionSlot] : SessionAttrRecordSlotMap)
            {
                VisitRecord(Origin.OriginBuildUuid, MetaRecordKind::AttrRecordSlot, Origin.OriginLocalRef, SessionSlot);
            }
        }
        if (VisitMark)
        {
            for (const auto& [Key, SessionMark] : SessionHygieneMarkMap)
            {
                VisitMark(Key.OriginBuildUuid, Key.IsExpansionMark, Key.OriginMarkValue, SessionMark);
            }
        }
    }

    void PackageStoreRegistry::clearAllSessionBindings() noexcept
    {
        SessionHygieneMarkMap.clear();
        SessionScopeMarkOrigins.clear();
        SessionExpansionMarkOrigins.clear();
        SessionAttrRecordSlotMap.clear();
        AttrRecordSlotOrigins.clear();
        for (const auto& Store : OwnedStores)
        {
            Store->clearSessionBindings();
        }
    }

    std::expected<PackageMetadataStore*, MetaError> PackageStoreRegistry::stagePublishedPackage(std::string_view PackageName, std::string_view FinalPath, std::unique_ptr<GenerationLease> Lease, std::shared_ptr<InkMetaContainerReader> Reader)
    {
        std::unique_ptr<PackageMetadataStore> Store(new PackageMetadataStore(*this, std::string(FinalPath), std::move(Lease), std::move(Reader)));
        if (auto Status = Store->loadManifestSummary(PackageName); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        PackageMetadataStore* Raw = Store.get();
        StoresByPackageName[std::string(Raw->packageName())] = Raw;
        OwnedStores.push_back(std::move(Store));
        return Raw;
    }

    void PackageStoreRegistry::cancelStagedPackage(PackageMetadataStore& Store) noexcept
    {
        const std::string Name(Store.packageName());
        if (const auto It = StoresByPackageName.find(Name); It != StoresByPackageName.end() && It->second == &Store)
        {
            StoresByPackageName.erase(It);
        }
        OwnedStores.erase(std::remove_if(OwnedStores.begin(), OwnedStores.end(), [&](const std::unique_ptr<PackageMetadataStore>& Item)
                                         {
                                             return Item.get() == &Store;
                                         }),
                          OwnedStores.end());
    }

    std::expected<PackageManifestSummary, MetaError> inspectPackageManifestOnly(const InkMetaContainerReader& Reader, std::vector<DependentPackageSummary>* OutDeps, std::vector<CompanionArtifactDesc>* OutArtifacts)
    {
        auto Lite = readPackageManifestLite(Reader);
        if (!Lite)
        {
            return std::unexpected(std::move(Lite.error()));
        }
        if (OutDeps != nullptr)
        {
            OutDeps->clear();
            OutDeps->reserve(Lite->Dependencies.size());
            for (const auto& D : Lite->Dependencies)
            {
                OutDeps->push_back({D.PackageName, D.PackageSemVer, D.BuildUuid, D.IsDirect, D.ResourceRootRelPath});
            }
        }
        if (OutArtifacts != nullptr)
        {
            *OutArtifacts = Lite->Artifacts;
        }
        return convertLiteToSummary(*Lite);
    }
} // namespace ink::inkmeta
