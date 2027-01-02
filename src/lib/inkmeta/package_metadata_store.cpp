#include "ink/inkmeta/package_metadata_store.h"

#include "ink/core/config.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/file_lock.h"
#include "ink/core/support/hash.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/frontend/context.h"
#include "ink/inkmeta/inkmeta_module_provider.h"
#include "ink/inkmeta/manifest_lite.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/types/type_key_encoder.h"
#include "wire_codec.h"
#include "package_store_error.h"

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

#if INK_PLATFORM_WINDOWS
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
            return core::toLowerHex(Uuid);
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

        std::expected<std::filesystem::path, MetaError> toFsPath(std::string_view Text, MetaIoStage Stage)
        {
            auto Parsed = core::pathFromUtf8(Text);
            if (!Parsed)
            {
                return std::unexpected(makeIoStoreError(Stage, Text, "invalid UTF-8 file path"));
            }
            return std::move(*Parsed);
        }

        std::string pathToUtf8(const std::filesystem::path& Path)
        {
            return core::pathToUtf8(Path).value_or("<invalid path>");
        }

        enum class ExclusiveCreateResult : std::uint8_t
        {
            Created,
            AlreadyExists,
            Failed,
        };

        ExclusiveCreateResult createExclusiveEmptyFile(const std::filesystem::path& Target, std::error_code& OutEc)
        {
            OutEc.clear();
#if INK_PLATFORM_WINDOWS
            const std::wstring Wide = Target.wstring();
            HANDLE Handle = ::CreateFileW(Wide.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (Handle == INVALID_HANDLE_VALUE)
            {
                const DWORD Err = ::GetLastError();
                if (Err == ERROR_FILE_EXISTS || Err == ERROR_ALREADY_EXISTS)
                {
                    return ExclusiveCreateResult::AlreadyExists;
                }
                OutEc = std::error_code(static_cast<int>(Err), std::system_category());
                return ExclusiveCreateResult::Failed;
            }
            ::CloseHandle(Handle);
            return ExclusiveCreateResult::Created;
#else
            const int Fd = ::open(Target.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
            if (Fd < 0)
            {
                const int SavedErr = errno;
                if (SavedErr == EEXIST)
                {
                    return ExclusiveCreateResult::AlreadyExists;
                }
                OutEc = std::error_code(SavedErr, std::generic_category());
                return ExclusiveCreateResult::Failed;
            }
            ::close(Fd);
            return ExclusiveCreateResult::Created;
#endif
        }

        // Cross-process advisory lock file scoped to a manifest path.
        class PublicationFileLock final
        {
            public:
                PublicationFileLock() = default;
                ~PublicationFileLock() = default;
                PublicationFileLock(const PublicationFileLock&) = delete;
                PublicationFileLock& operator=(const PublicationFileLock&) = delete;
                PublicationFileLock(PublicationFileLock&&) noexcept = default;
                PublicationFileLock& operator=(PublicationFileLock&&) noexcept = default;

                static std::expected<PublicationFileLock, MetaError> acquire(std::string_view ManifestPath)
                {
                    auto PathRes = toFsPath(ManifestPath, MetaIoStage::AcquirePublicationLock);
                    if (!PathRes)
                    {
                        return std::unexpected(std::move(PathRes.error()));
                    }
                    const std::filesystem::path& Path = *PathRes;
                    const std::filesystem::path Parent = Path.has_parent_path() ? Path.parent_path() : std::filesystem::path(".");
                    std::error_code Ec;
                    std::filesystem::create_directories(Parent, Ec);
                    if (Ec)
                    {
                        return std::unexpected(makeIoStoreError(MetaIoStage::AcquirePublicationLock, ManifestPath, "failed to create manifest directory: " + Ec.message(), Ec));
                    }
                    auto LockLeaf = toFsPath(pathToUtf8(Path.filename()) + ".publock", MetaIoStage::AcquirePublicationLock);
                    if (!LockLeaf)
                    {
                        return std::unexpected(std::move(LockLeaf.error()));
                    }
                    const std::filesystem::path LockPath = Parent / *LockLeaf;
                    auto Acquired = core::ScopedFileLock::acquireExclusive(LockPath);
                    if (!Acquired)
                    {
                        return std::unexpected(makeIoStoreError(MetaIoStage::AcquirePublicationLock, pathToUtf8(LockPath), "failed to acquire publication file lock", Acquired.error()));
                    }
                    PublicationFileLock Result;
                    Result.Inner = std::move(*Acquired);
                    return Result;
                }

                void release() noexcept
                {
                    Inner.release();
                }

            private:
                core::ScopedFileLock Inner;
        };

        struct DecodedSourceLineTable
        {
                LocalRef PkgRef;
                LocalRef RelRef;
                std::uint64_t ByteLen = 0ULL;
                core::Sha256Digest ContentSha256{};
                std::vector<std::size_t> LineStarts;
        };

        std::expected<DecodedSourceLineTable, MetaError> readSourceFileLineTableRecord(const InkMetaContainerReader& Reader, LocalRef Ref, std::string_view ArtifactPath, bool CollectLineStarts)
        {
            auto Rec = Reader.readRecord(Ref, MetaRecordKind::SourceFileLineTable);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            DecodedSourceLineTable Out;
            std::uint32_t LineCount = 0U;
            if (!Rec->readLocalRef(Out.PkgRef) || !Rec->readLocalRef(Out.RelRef) || !Rec->readULEB128(Out.ByteLen) || !Rec->readSha256(Out.ContentSha256) || !Rec->readULEB32(LineCount) || LineCount == 0U || LineCount > Rec->remaining())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed SourceFileLineTable header", Ref.SectionKind, Ref.RecordIndex));
            }
            if (CollectLineStarts)
            {
                Out.LineStarts.reserve(LineCount);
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
                if (Offset > Out.ByteLen)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "SourceFileLineTable line offset exceeds ByteLength", Ref.SectionKind, Ref.RecordIndex));
                }
                if (CollectLineStarts)
                {
                    Out.LineStarts.push_back(static_cast<std::size_t>(Offset));
                }
                Prev = Offset;
            }
            if (!Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in SourceFileLineTable", Ref.SectionKind, Ref.RecordIndex));
            }
            return Out;
        }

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
                WireEntityRef Ref;
                Ref.DepPackageOrdinal = Lite.GlobalAllocatorDepOrdinal;
                Ref.LocalDeclRef = Lite.GlobalAllocatorLocalDeclRef;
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
#if INK_PLATFORM_WINDOWS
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
        auto ManifestRes = toFsPath(ManifestPath, MetaIoStage::AcquireReadLease);
        if (!ManifestRes)
        {
            return std::unexpected(std::move(ManifestRes.error()));
        }
        const std::filesystem::path& Manifest = *ManifestRes;
        const std::filesystem::path Parent = Manifest.has_parent_path() ? Manifest.parent_path() : std::filesystem::path(".");
        const std::filesystem::path LeaseDir = Parent / LeaseDirName;
        std::error_code Ec;
        std::filesystem::create_directories(LeaseDir, Ec);
        if (Ec)
        {
            return std::unexpected(makeIoStoreError(MetaIoStage::AcquireReadLease, ManifestPath, "failed to create lease directory: " + Ec.message(), Ec));
        }
        const std::uint64_t Seq = LeaseSeq.fetch_add(1U, std::memory_order_relaxed);
        const std::uint64_t Pid = static_cast<std::uint64_t>(core::currentProcessId());
        const std::filesystem::path LeaseFile = LeaseDir / (uuidToHex(BuildUuid) + "." + std::to_string(Pid) + "." + std::to_string(Seq) + ".lease");
        const std::string LeaseUtf8 = pathToUtf8(LeaseFile);

        auto Lease = std::make_unique<GenerationLease>();
        Lease->Impl = std::make_unique<State>();
        Lease->Impl->Path = LeaseUtf8;
        Lease->Impl->NativePath = LeaseFile;

#if INK_PLATFORM_WINDOWS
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

    std::unordered_set<std::string> GenerationLease::collectActiveLeasedUuids(const std::filesystem::path& ManifestDir)
    {
        std::unordered_set<std::string> Active;
        const std::filesystem::path LeaseDir = ManifestDir / LeaseDirName;
        std::error_code Ec;
        if (!std::filesystem::is_directory(LeaseDir, Ec) || Ec)
        {
            return Active;
        }
        for (const auto& Entry : std::filesystem::directory_iterator(LeaseDir, Ec))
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
            const auto NameRes = core::pathToUtf8(Entry.path().filename());
            if (!NameRes)
            {
                continue;
            }
            const std::string& Name = *NameRes;
            if (Name.size() >= 32U && (Name.ends_with(".lease") || Name.ends_with(".writing")))
            {
                const std::string_view Prefix = std::string_view(Name).substr(0U, 32U);
                if (core::parseFixedHex<16U>(Prefix, false).has_value())
                {
#if INK_PLATFORM_WINDOWS
                    // GenerationLease opens with FILE_FLAG_DELETE_ON_CLOSE without FILE_SHARE_WRITE.
                    // If a stale crash-left file can be opened exclusively for write, it is no longer held.
                    if (Name.ends_with(".lease"))
                    {
                        HANDLE Probe = CreateFileW(Entry.path().c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                        if (Probe != INVALID_HANDLE_VALUE)
                        {
                            CloseHandle(Probe);
                            continue;
                        }
                    }
#endif
                    Active.emplace(Prefix);
                }
            }
        }
        return Active;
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
#if INK_PLATFORM_WINDOWS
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

        auto ManifestFsRes = toFsPath(OutputInkMetaPath, MetaIoStage::ReserveOutput);
        if (!ManifestFsRes)
        {
            return std::unexpected(std::move(ManifestFsRes.error()));
        }
        const std::filesystem::path& ManifestFs = *ManifestFsRes;
        const std::filesystem::path ManifestDir = ManifestFs.has_parent_path() ? ManifestFs.parent_path() : std::filesystem::path(".");
        const std::filesystem::path LeaseDir = ManifestDir / GenerationLease::LeaseDirName;
        std::error_code Ec;
        std::filesystem::create_directories(LeaseDir, Ec);
        if (Ec)
        {
            return std::unexpected(makeIoStoreError(MetaIoStage::ReserveOutput, OutputInkMetaPath, "failed to create publication lease directory: " + Ec.message(), Ec));
        }

        auto CodeBaseRes = toFsPath(OutputCodeArtifactPath, MetaIoStage::ReserveOutput);
        if (!CodeBaseRes)
        {
            return std::unexpected(std::move(CodeBaseRes.error()));
        }
        const std::filesystem::path& CodeBase = *CodeBaseRes;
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
            bool CreatedReservedCode = false;
            if (!OutputCodeArtifactPath.empty())
            {
                const std::string Stem = pathToUtf8(CodeBase.stem());
                const std::string Ext = pathToUtf8(CodeBase.extension());
                auto ReservedLeaf = toFsPath(Stem + "." + UuidHex + Ext, MetaIoStage::ReserveOutput);
                if (!ReservedLeaf)
                {
                    return std::unexpected(std::move(ReservedLeaf.error()));
                }
                ReservedCode = (CodeBase.has_parent_path() ? CodeBase.parent_path() : std::filesystem::path(".")) / *ReservedLeaf;
                std::error_code CreateEc;
                const auto CodeCreate = createExclusiveEmptyFile(ReservedCode, CreateEc);
                if (CodeCreate == ExclusiveCreateResult::AlreadyExists)
                {
                    continue;
                }
                if (CodeCreate == ExclusiveCreateResult::Failed)
                {
                    return std::unexpected(makeIoStoreError(MetaIoStage::ReserveOutput, pathToUtf8(ReservedCode), "failed to reserve unique code artifact path: " + CreateEc.message(), CreateEc));
                }
                CreatedReservedCode = true;
            }
            const std::filesystem::path WriteLease = LeaseDir / (UuidHex + ".writing");
            std::error_code LeaseEc;
            const auto LeaseCreate = createExclusiveEmptyFile(WriteLease, LeaseEc);
            if (LeaseCreate == ExclusiveCreateResult::AlreadyExists)
            {
                if (CreatedReservedCode)
                {
                    std::error_code Ignored;
                    std::filesystem::remove(ReservedCode, Ignored);
                }
                continue;
            }
            if (LeaseCreate == ExclusiveCreateResult::Failed)
            {
                if (CreatedReservedCode)
                {
                    std::error_code Ignored;
                    std::filesystem::remove(ReservedCode, Ignored);
                }
                return std::unexpected(makeIoStoreError(MetaIoStage::ReserveOutput, pathToUtf8(WriteLease), "failed to create write reservation marker: " + LeaseEc.message(), LeaseEc));
            }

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
            if (const auto ReservedPath = core::pathFromUtf8(Data->ReservedCodeArtifactPath))
            {
                std::filesystem::remove(*ReservedPath, Ignored);
            }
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

        if (auto StructStatus = (*Staged)->verifyAllRecordsStructure(); !StructStatus)
        {
            Registry.cancelStagedPackage(**Staged);
            return std::unexpected(std::move(StructStatus.error()));
        }

        if (!(*Staged)->companionArtifacts().empty())
        {
            auto ManifestFsRes = toFsPath(Data->OutputManifestPath, MetaIoStage::Read);
            if (!ManifestFsRes)
            {
                Registry.cancelStagedPackage(**Staged);
                return std::unexpected(std::move(ManifestFsRes.error()));
            }
            const std::filesystem::path BaseDir = ManifestFsRes->has_parent_path() ? ManifestFsRes->parent_path() : std::filesystem::path(".");
            for (const auto& Art : (*Staged)->companionArtifacts())
            {
                auto RelFsRes = toFsPath(Art.RelativePath, MetaIoStage::Read);
                if (!RelFsRes)
                {
                    Registry.cancelStagedPackage(**Staged);
                    return std::unexpected(std::move(RelFsRes.error()));
                }
                const std::string FullArtPath = pathToUtf8(BaseDir / *RelFsRes);
                auto FrozenArt = openFileFrozenBytes(FullArtPath);
                if (!FrozenArt)
                {
                    Registry.cancelStagedPackage(**Staged);
                    return std::unexpected(std::move(FrozenArt.error()));
                }
                auto ActualSha = hashFrozenBytes(**FrozenArt);
                if (!ActualSha)
                {
                    Registry.cancelStagedPackage(**Staged);
                    return std::unexpected(std::move(ActualSha.error()));
                }
                if (*ActualSha != Art.Sha256)
                {
                    Registry.cancelStagedPackage(**Staged);
                    return std::unexpected(makeStoreError(MetaErrorKind::ContainerCorrupted, FullArtPath, "companion artifact SHA-256 changed before manifest publication"));
                }
            }
        }

        if (auto WriteStatus = Writer.writeAtomicallyToFile(Data->OutputManifestPath); !WriteStatus)
        {
            Registry.cancelStagedPackage(**Staged);
            return std::unexpected(std::move(WriteStatus.error()));
        }

        Registry.StagedPriorStores.erase(std::string((*Staged)->packageName()));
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

    std::expected<void, MetaError> PackageMetadataStore::initFromManifestLite(const PackageManifestLite& Lite)
    {
        // Strict snapshot admission checks (schema.md#arch-inkmeta-reuse).
        if (Lite.TableAbiVer != CurrentTableAbiVer)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "incompatible TableAbiVer " + std::to_string(Lite.TableAbiVer) + " (expected " + std::to_string(CurrentTableAbiVer) + ") for package '" + Lite.PackageName + "'"));
        }
        if (Lite.SemanticsVer != CurrentSemanticsVer)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "incompatible SemanticsVer '" + Lite.SemanticsVer + "' (expected '" + std::string(CurrentSemanticsVer) + "') for package '" + Lite.PackageName + "'"));
        }
        if (Lite.InkCallAbiVersion != CurrentInkCallAbiVersion)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "incompatible InkCallAbiVersion " + std::to_string(Lite.InkCallAbiVersion) + " (expected " + std::to_string(CurrentInkCallAbiVersion) + ") for package '" + Lite.PackageName + "'"));
        }
        if (Lite.TypeKeyVer != CurrentTypeKeyVer)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "incompatible TypeKeyVer " + std::to_string(Lite.TypeKeyVer) + " (expected " + std::to_string(CurrentTypeKeyVer) + ") for package '" + Lite.PackageName + "'"));
        }

        Manifest = convertLiteToSummary(Lite);
        DependentPackages.clear();
        DependentPackages.reserve(Lite.Dependencies.size());
        for (const auto& D : Lite.Dependencies)
        {
            DependentPackages.push_back({D.PackageName, D.PackageSemVer, D.BuildUuid, D.IsDirect, D.ResourceRootRelPath});
        }
        Artifacts = Lite.Artifacts;
        EffectiveFeatures.clear();
        for (const auto& [Name, Val] : Manifest.EffectiveFeatures)
        {
            EffectiveFeatures.emplace(Name, Val);
        }
        return {};
    }

    std::expected<void, MetaError> PackageMetadataStore::loadManifestSummary(std::optional<std::string_view> ExpectedPackageName)
    {
        auto Lite = readPackageManifestLite(*Reader, ArtifactPath, ExpectedPackageName);
        if (!Lite)
        {
            return std::unexpected(std::move(Lite.error()));
        }
        return initFromManifestLite(*Lite);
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
        DecodedStandaloneAttrItems.clear();
        DecodedStandaloneTypeNodes.clear();
        DecodedInstanceCaches.clear();
        NominalVTableRefs.clear();
        NominalITableRefs.clear();
        DecodedHirBodies.clear();
        DecodedAttrDefs.clear();
        DecodedDecoratorDefs.clear();
        DecodedSourceFiles.clear();
        VerifiedSourceSignatures.clear();
        DecodedHygieneContexts.clear();
        DecodedStageViews.clear();
        FragmentSubstitutionRefs.clear();
        ActiveTypeDecoding.clear();
        ActiveConstDecoding.clear();
        ActiveDeclResolving.clear();
        ActiveNominalDecoding.clear();
        ActiveInstanceDecoding.clear();
        ActiveDetailHydration.clear();
        ActiveShapeHydration.clear();
        HydratedDeclDetails.clear();
        DeferredDeclHydrations.clear();
        DeferredLayoutHydrations.clear();
        DrainingDeferredHydrations = false;
    }

    std::expected<std::string, MetaError> PackageMetadataStore::readUtf8String(LocalRef Ref) const
    {
        return readContainerUtf8String(*Reader, Ref, ArtifactPath);
    }

    std::expected<std::vector<std::uint8_t>, MetaError> PackageMetadataStore::readBlobBytes(LocalRef Ref) const
    {
        return readContainerBlobBytes(*Reader, Ref, ArtifactPath);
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
                    bool IsInstantiatedChild = false;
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
                    if (Rec->readLocalRef(ScopeRef) && Rec->readFramedString(KindStr) && Rec->readLocalRef(NameRef) && Rec->readFramedString(VisStr) && Rec->readBool(IsStatic) && Rec->readBool(IsComptime) && Rec->readBool(IsAsync) && Rec->readBool(IsGenerator) && Rec->readBool(IsTemplate) && Rec->readBool(IsOpaqueFfi) && Rec->readBool(IsSynthesized) && Rec->readULEB32(ExpandedOrder) && Rec->readU64LE(LintMask) && Rec->readLocalRef(HygieneRef) && Rec->readLocalRef(BodyHygieneRef) && Rec->readLocalRef(OriginRef) && Rec->readBool(HasHostInfo) && HasHostInfo)
                    {
                        LocalRef HostModRef;
                        if (Rec->readLocalRef(HostModRef))
                        {
                            auto HostEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.SectionKind, Ref.RecordIndex);
                            LocalRef HostInstRef;
                            if (HostEnt && Rec->readLocalRef(HostInstRef) && !HostInstRef.isNull())
                            {
                                IsInstantiatedChild = true;
                            }
                        }
                    }
                    if (!IsInstantiatedChild)
                    {
                        DeclChildrenByOwner[OwnerEnt->LocalDeclRef.RecordIndex].push_back(Ref);
                    }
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
                if (auto Table = readSourceFileLineTableRecord(*Reader, Ref, ArtifactPath, false); !Table)
                {
                    return std::unexpected(std::move(Table.error()));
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

        std::unordered_set<std::uint32_t> SeenRootScopeMarks;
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
                if (!SeenRootScopeMarks.insert(RootMark).second)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "duplicate RootScopeMark across concrete modules in package", ModRef.SectionKind, ModRef.RecordIndex));
                }
                const sema::HygieneId RootH = Session.hygieneTable().rootHygieneForModule(*Added);
                const auto RootMarks = Session.hygieneTable().marksOf(RootH);
                if (!RootMarks.empty())
                {
                    // Bind (BuildUuid, false, RootMark) directly to the session module's root hygiene mark.
                    Registry.bindSessionHygieneMark(Manifest.BuildUuid, false, RootMark, RootMarks.front().MarkValue);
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
        auto Table = readSourceFileLineTableRecord(*Reader, SourceLineTableRef, ArtifactPath, true);
        if (!Table)
        {
            return std::unexpected(std::move(Table.error()));
        }
        auto PkgName = readUtf8String(Table->PkgRef);
        auto RelPath = readUtf8String(Table->RelRef);
        if (!PkgName || !RelPath)
        {
            return std::unexpected(!PkgName ? std::move(PkgName.error()) : std::move(RelPath.error()));
        }
        const std::string DisplayPath = PkgName->empty() ? *RelPath : (*PkgName + "/" + *RelPath);
        const std::string SigKey = *PkgName + "\0" + *RelPath;
        if (const auto SigIt = VerifiedSourceSignatures.find(SigKey); SigIt != VerifiedSourceSignatures.end())
        {
            const auto& [PrevLen, PrevSha, PrevLines] = SigIt->second;
            if (PrevLen != Table->ByteLen || PrevSha != Table->ContentSha256 || PrevLines != Table->LineStarts)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "inconsistent SourceFileLineTable for '" + DisplayPath + "'", SourceLineTableRef.SectionKind, SourceLineTableRef.RecordIndex));
            }
        }
        else
        {
            VerifiedSourceSignatures.emplace(SigKey, std::make_tuple(Table->ByteLen, Table->ContentSha256, Table->LineStarts));
        }

        // Prefer an existing live source buffer in SourceManager when path and ContentSha256 match (schema.md#arch-inkmeta-warnings).
        auto& SrcMgr = Session.context().sourceManager();
        for (std::size_t Idx = 0U; Idx < SrcMgr.sourceCount(); ++Idx)
        {
            const core::SourceId ExistingId{static_cast<std::uint32_t>(Idx + 1U)};
            const auto ExistingBuf = SrcMgr.findSource(ExistingId);
            if (!ExistingBuf || !ExistingBuf->hasSourceText() || ExistingBuf->byteLength() != Table->ByteLen)
            {
                continue;
            }
            std::string NormExisting = ExistingBuf->name();
            std::replace(NormExisting.begin(), NormExisting.end(), '\\', '/');
            if (NormExisting != *RelPath && NormExisting != DisplayPath)
            {
                continue;
            }
            const std::string& LiveText = ExistingBuf->text();
            const core::Sha256Digest LiveSha = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(LiveText.data()), LiveText.size()));
            if (LiveSha == Table->ContentSha256)
            {
                if (ExistingBuf->lineStarts() != Table->LineStarts)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "SourceFileLineTable line starts disagree with live source buffer '" + DisplayPath + "'", SourceLineTableRef.SectionKind, SourceLineTableRef.RecordIndex));
                }
                DecodedSourceFiles.emplace(SourceLineTableRef.RecordIndex, ExistingId);
                return ExistingId;
            }
        }

        auto Added = SrcMgr.addSourcelessLineTableBuffer(DisplayPath, static_cast<std::size_t>(Table->ByteLen), std::move(Table->LineStarts));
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
            std::vector<PackageMetadataStore*> Queue;
            std::unordered_set<PackageMetadataStore*> Visited;
            Visited.insert(this);
            for (PackageMetadataStore* Dep : ResolvedDependencies)
            {
                if (Dep != nullptr && Visited.insert(Dep).second)
                {
                    Queue.push_back(Dep);
                }
            }
            for (std::size_t Head = 0U; Head < Queue.size() && !ModOpt; ++Head)
            {
                PackageMetadataStore* Cur = Queue[Head];
                if (auto Attached = Cur->attachModulesToSession(Session); !Attached)
                {
                    return std::unexpected(std::move(Attached.error()));
                }
                ModOpt = Session.findModuleByPath(OwnerModPath);
                if (ModOpt)
                {
                    break;
                }
                for (PackageMetadataStore* Next : Cur->ResolvedDependencies)
                {
                    if (Next != nullptr && Visited.insert(Next).second)
                    {
                        Queue.push_back(Next);
                    }
                }
            }
        }
        if (!ModOpt)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "owner module '" + OwnerModPath + "' of DeclHeader is not attached to session", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
        }

        // Check whether this DeclHeader represents a template-instantiation-expanded declaration carrying InstantiationHostInfo.
        bool HasInstantiationHost = false;
        std::optional<WireEntityRef> HostEnt;
        LocalRef HostInstRef = LocalRef::null();
        bool HasOwner = false;
        if (Rec->readBool(HasOwner))
        {
            bool OwnerOk = true;
            if (HasOwner)
            {
                auto SkippedOwner = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex);
                if (!SkippedOwner)
                {
                    OwnerOk = false;
                }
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
            if (OwnerOk && Rec->readLocalRef(ScopeRef) && Rec->readFramedString(KindStr) && Rec->readLocalRef(NameRef) && Rec->readFramedString(VisStr) && Rec->readBool(IsStatic) && Rec->readBool(IsComptime) && Rec->readBool(IsAsync) && Rec->readBool(IsGenerator) && Rec->readBool(IsTemplate) && Rec->readBool(IsOpaqueFfi) && Rec->readBool(IsSynthesized) && Rec->readULEB32(ExpandedOrder) && Rec->readU64LE(LintMask) && Rec->readLocalRef(HygieneRef) && Rec->readLocalRef(BodyHygieneRef) && Rec->readLocalRef(OriginRef) && Rec->readBool(HasHostInfo) && HasHostInfo)
            {
                LocalRef HostModRef;
                if (!Rec->readLocalRef(HostModRef) || !HostModRef.isWellFormed())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InstantiationHostInfo", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
                }
                auto ReadHostEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex);
                if (!ReadHostEnt || !Rec->readLocalRef(HostInstRef) || !HostInstRef.isWellFormed())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InstantiationHostInfo tail", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
                }
                if (!HostInstRef.isNull())
                {
                    // Validate the remaining DeclHeader fields so malformed records still produce INK-M0002 before rebinding.
                    const auto DeclKind = wire::parseSemDeclKind(KindStr);
                    const auto Vis = wire::parseVisibilityWire(VisStr);
                    if (!ScopeRef.isWellFormed() || !NameRef.isWellFormed() || !HygieneRef.isWellFormed() || !BodyHygieneRef.isWellFormed() || !OriginRef.isWellFormed() || !DeclKind || !Vis)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DeclHeader with InstantiationHostInfo", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
                    }
                    const bool IsCallableDecl = (*DeclKind == sema::SemDeclKind::Function || *DeclKind == sema::SemDeclKind::Method || *DeclKind == sema::SemDeclKind::ExplicitInterfaceImplMethod || *DeclKind == sema::SemDeclKind::Closure);
                    if ((IsAsync || IsGenerator) && !IsCallableDecl)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "IsAsync/IsGenerator flag set on non-function declaration", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
                    }
                    if ((LintMask & ~Session.allActiveLintBitsMask()) != 0ULL)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unallocated lint mask bits set in DeclHeader", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
                    }
                    std::uint32_t AttrCount = 0U;
                    if (!Rec->readBoundedCount(AttrCount))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AppliedAttrRefs count", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
                    }
                    for (std::uint32_t I = 0U; I < AttrCount; ++I)
                    {
                        LocalRef AttrRef;
                        if (!Rec->readLocalRef(AttrRef) || !AttrRef.isValid())
                        {
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid AppliedAttrRef", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
                        }
                    }
                    LocalRef DetailRef;
                    LocalRef TemplateRef;
                    LocalRef SymbolRef;
                    std::uint64_t ContentVersion = 0ULL;
                    if (!Rec->readLocalRef(DetailRef) || !DetailRef.isWellFormed() || !Rec->readLocalRef(TemplateRef) || !TemplateRef.isWellFormed() || !Rec->readLocalRef(SymbolRef) || !SymbolRef.isWellFormed() || !Rec->readU64LE(ContentVersion) || !Rec->atEnd())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DeclHeader tail", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
                    }
                    if (!sema::TypeKeyEncoder::decodeStableDeclOrdinal(StableKey))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StableDeclOrdinal in StableDeclKey", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
                    }
                    HasInstantiationHost = true;
                    HostEnt = std::move(*ReadHostEnt);
                }
            }
        }

        if (HasInstantiationHost)
        {
            if (const auto Existing = Session.findInstantiatedDeclByStableKey(*ModOpt, StableKey))
            {
                LocalDeclToSessionDef.emplace(Ref.LocalDeclRef.RecordIndex, *Existing);
                SessionDefToStableDeclKey.emplace(Existing->packed(), std::vector<std::uint8_t>(StableKey.begin(), StableKey.end()));
                return *Existing;
            }
            if (!ActiveDeclResolving.insert(Ref.LocalDeclRef.RecordIndex).second)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "cyclic InstantiationHostInfo chain in DeclHeader", Ref.LocalDeclRef.SectionKind, Ref.LocalDeclRef.RecordIndex));
            }
            std::optional<hir::DefId> Rebound;
            {
                const ScopedSetGuard ResolveGuard(ActiveDeclResolving, Ref.LocalDeclRef.RecordIndex);
                auto HostDef = resolveWireEntityRef(Session, *HostEnt);
                if (!HostDef)
                {
                    return std::unexpected(std::move(HostDef.error()));
                }
                auto HostInst = decodeOrGetMonomorphKey(Session, HostInstRef);
                if (!HostInst)
                {
                    return std::unexpected(std::move(HostInst.error()));
                }
                Rebound = Session.resolveInstantiatedMemberByStableKey(*HostDef, *HostInst, *ModOpt, StableKey);
            }
            if (Rebound && Rebound->valid())
            {
                LocalDeclToSessionDef.emplace(Ref.LocalDeclRef.RecordIndex, *Rebound);
                SessionDefToStableDeclKey.emplace(Rebound->packed(), std::vector<std::uint8_t>(StableKey.begin(), StableKey.end()));
                return *Rebound;
            }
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
        if (HasInstantiationHost)
        {
            Session.registerInstantiatedDeclStableKey(*ModOpt, StableKey, Def);
        }
        return Def;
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

    PackageMetadataStore* PackageMetadataStore::findInDependencyClosureByBuildUuid(std::span<const std::uint8_t, 16> BuildUuid) const noexcept
    {
        std::vector<const PackageMetadataStore*> Queue;
        std::unordered_set<const PackageMetadataStore*> Visited;
        Queue.push_back(this);
        Visited.insert(this);
        for (std::size_t Head = 0U; Head < Queue.size(); ++Head)
        {
            const PackageMetadataStore* Cur = Queue[Head];
            if (std::memcmp(Cur->buildUuid().data(), BuildUuid.data(), 16U) == 0)
            {
                return const_cast<PackageMetadataStore*>(Cur);
            }
            for (PackageMetadataStore* Dep : Cur->ResolvedDependencies)
            {
                if (Dep != nullptr && Visited.insert(Dep).second)
                {
                    Queue.push_back(Dep);
                }
            }
        }
        return nullptr;
    }

    std::expected<std::optional<std::uint64_t>, MetaError> PackageMetadataStore::findDeclContentVersion(LocalRef DeclHeaderRef) const
    {
        auto Rec = Reader->readRecord(DeclHeaderRef, MetaRecordKind::DeclHeader);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        if (Rec->remaining() < 8U)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated DeclHeader while reading ContentVersion", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
        }
        std::span<const std::uint8_t> AllBytes;
        const std::size_t Total = Rec->remaining();
        if (!Rec->readBytes(Total, AllBytes) || AllBytes.size() < 8U)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed reading DeclHeader ContentVersion", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
        }
        std::uint64_t Ver = 0ULL;
        for (std::size_t I = 0U; I < 8U; ++I)
        {
            Ver |= static_cast<std::uint64_t>(AllBytes[AllBytes.size() - 8U + I]) << (I * 8U);
        }
        return Ver;
    }

    std::expected<std::unordered_map<std::uint32_t, std::uint64_t>, MetaError> PackageMetadataStore::readAllItemContentVersions() const
    {
        std::unordered_map<std::uint32_t, std::uint64_t> Out;
        if (!Reader->hasSection(MetaSectionKind::Dependencies))
        {
            return Out;
        }
        const std::uint32_t Count = Reader->recordCount(MetaSectionKind::Dependencies);
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Dependencies, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind != MetaRecordKind::ItemContentVersion)
            {
                continue;
            }
            auto Rec = Reader->readRecord(Ref, MetaRecordKind::ItemContentVersion);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            auto Ent = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.SectionKind, Ref.RecordIndex);
            std::uint64_t Version = 0ULL;
            if (!Ent || !Rec->readU64LE(Version) || !Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ItemContentVersion record", Ref.SectionKind, Ref.RecordIndex));
            }
            if (Ent->isLocal() && Ent->LocalDeclRef.isValid())
            {
                Out[Ent->LocalDeclRef.RecordIndex] = Version;
            }
        }
        return Out;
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
        auto PathRes = toFsPath(FilePath, MetaIoStage::OpenInput);
        if (!PathRes)
        {
            return std::unexpected(std::move(PathRes.error()));
        }
        std::error_code ExistEc;
        if (!std::filesystem::exists(*PathRes, ExistEc))
        {
            return std::unexpected(makeIoStoreError(MetaIoStage::OpenInput, FilePath, "file does not exist", ExistEc ? ExistEc : std::make_error_code(std::errc::no_such_file_or_directory)));
        }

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
        if (auto Status = Store->initFromManifestLite(*Lite); !Status)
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
        auto PathRes = toFsPath(FilePath, MetaIoStage::OpenInput);
        if (!PathRes)
        {
            return std::unexpected(std::move(PathRes.error()));
        }
        std::error_code ExistEc;
        if (!std::filesystem::exists(*PathRes, ExistEc))
        {
            return std::unexpected(makeIoStoreError(MetaIoStage::OpenInput, FilePath, "file does not exist", ExistEc ? ExistEc : std::make_error_code(std::errc::no_such_file_or_directory)));
        }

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
        if (auto Status = Store->initFromManifestLite(*Lite); !Status)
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

    void PackageStoreRegistry::bindSessionHygieneMark(std::span<const std::uint8_t, 16> OriginBuildUuid, bool IsExpansionMark, std::uint32_t OriginMarkValue, std::uint32_t SessionMarkValue)
    {
        if (OriginMarkValue == 0U || SessionMarkValue == 0U)
        {
            return;
        }
        OriginHygieneMarkKey Key;
        std::memcpy(Key.OriginBuildUuid.data(), OriginBuildUuid.data(), 16U);
        Key.IsExpansionMark = IsExpansionMark;
        Key.OriginMarkValue = OriginMarkValue;
        SessionHygieneMarkMap[Key] = SessionMarkValue;
        if (IsExpansionMark)
        {
            SessionExpansionMarkOrigins[SessionMarkValue] = Key;
        }
        else
        {
            SessionScopeMarkOrigins[SessionMarkValue] = Key;
        }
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

    std::expected<std::uint32_t, MetaError> PackageStoreRegistry::resolveOrDecodeAttrRecordSlot(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef OriginSlotRef, const PackageMetadataStore* ScopeStore)
    {
        AttrRecordSlotOrigin Key;
        std::memcpy(Key.OriginBuildUuid.data(), OriginBuildUuid.data(), 16U);
        Key.OriginLocalRef = OriginSlotRef;
        if (const auto It = SessionAttrRecordSlotMap.find(Key); It != SessionAttrRecordSlotMap.end())
        {
            return It->second;
        }
        PackageMetadataStore* OriginStore = ScopeStore != nullptr ? ScopeStore->findInDependencyClosureByBuildUuid(OriginBuildUuid) : findPackageByBuildUuid(OriginBuildUuid);
        if (OriginStore == nullptr)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, {}, "missing origin package for AttrRecordSlot in verified dependency closure"));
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
        const std::string Key(Raw->packageName());
        if (const auto PrevIt = StoresByPackageName.find(Key); PrevIt != StoresByPackageName.end())
        {
            StagedPriorStores[Key] = PrevIt->second;
        }
        StoresByPackageName[Key] = Raw;
        OwnedStores.push_back(std::move(Store));
        return Raw;
    }

    void PackageStoreRegistry::cancelStagedPackage(PackageMetadataStore& Store) noexcept
    {
        const std::string Name(Store.packageName());
        if (const auto It = StoresByPackageName.find(Name); It != StoresByPackageName.end() && It->second == &Store)
        {
            if (const auto PriorIt = StagedPriorStores.find(Name); PriorIt != StagedPriorStores.end())
            {
                It->second = PriorIt->second;
                StagedPriorStores.erase(PriorIt);
            }
            else
            {
                StoresByPackageName.erase(It);
            }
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

    target::TargetContext targetFromManifest(const PackageManifestSummary& Manifest)
    {
        target::TargetContextMetadata Meta;
        Meta.AbiEnvironment = Manifest.AbiEnvironment;
        Meta.AbiFlags = Manifest.AbiFlags;
        auto Created = target::TargetContext::tryCreate(Manifest.Arch, Manifest.OS, Manifest.Order, Manifest.Backend == target::TargetBackend::AOT, std::move(Meta));
        return Created ? std::move(*Created) : target::TargetContext::native();
    }

    core::Diagnostic moduleLoadErrorToDiagnostic(const sema::ModuleLoadError& Failure)
    {
        switch (Failure.Kind)
        {
        case sema::ModuleLoadErrorKind::Io:
            return core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, Failure.ArtifactPath, Failure.Message);
        case sema::ModuleLoadErrorKind::ContainerCorrupted:
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Failure.ArtifactPath, Failure.Message);
        case sema::ModuleLoadErrorKind::InvalidRecordPayload:
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>({}, Failure.ArtifactPath, Failure.Message);
        case sema::ModuleLoadErrorKind::IncompatibleDependency:
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Failure.ArtifactPath, Failure.Message);
        }
        return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Failure.ArtifactPath, Failure.Message);
    }

    struct MetadataInspectionSession::Impl final
    {
            target::TargetContext Target;
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diags;
            core::ScopedDiagnosticConsumer Sub;
            frontend::FrontendContext Frontend;
            sema::SemaContext SemaCtx;
            sema::SemaSession Session;
            PackageStoreRegistry* Registry = nullptr;
            std::vector<PackageMetadataStore*> ExtraStores;

            Impl(target::TargetContext TargetValue, sema::SemaSessionOptions Opts, PackageStoreRegistry* RegistryPtr)
                : Target(std::move(TargetValue)),
                  Diags(Sources),
                  Sub(Diags, Collector),
                  Frontend(Sources, Diags),
                  SemaCtx(Frontend, core::SemaConfigLimits{}),
                  Session(SemaCtx, Target, std::move(Opts)),
                  Registry(RegistryPtr)
            {
            }

            ~Impl() noexcept
            {
                if (Registry != nullptr)
                {
                    Registry->clearAllSessionBindings();
                }
                for (PackageMetadataStore* Store : ExtraStores)
                {
                    if (Store != nullptr)
                    {
                        Store->clearSessionBindings();
                    }
                }
            }
    };

    MetadataInspectionSession::MetadataInspectionSession(std::unique_ptr<Impl> State) noexcept
        : State(std::move(State))
    {
    }

    MetadataInspectionSession::~MetadataInspectionSession() = default;
    MetadataInspectionSession::MetadataInspectionSession(MetadataInspectionSession&&) noexcept = default;
    MetadataInspectionSession& MetadataInspectionSession::operator=(MetadataInspectionSession&&) noexcept = default;

    std::expected<MetadataInspectionSession, MetaError> MetadataInspectionSession::open(PackageStoreRegistry& Registry, PackageMetadataStore& TargetStore, const target::TargetContext& Target)
    {
        Registry.clearAllSessionBindings();
        sema::SemaSessionOptions Opts;
        Opts.CurrentPackageName = std::string(TargetStore.packageName());
        Opts.PackageSemVer = TargetStore.manifest().PackageSemVer;
        Opts.Mode = TargetStore.manifest().Mode;
        auto State = std::make_unique<Impl>(Target, std::move(Opts), &Registry);

        for (const auto& Store : Registry.stores())
        {
            if (auto Attached = Store->attachModulesToSession(State->Session); !Attached)
            {
                return std::unexpected(std::move(Attached.error()));
            }
        }
        if (Registry.findPackage(TargetStore.packageName()) == nullptr)
        {
            TargetStore.clearSessionBindings();
            State->ExtraStores.push_back(&TargetStore);
            if (auto Attached = TargetStore.attachModulesToSession(State->Session); !Attached)
            {
                return std::unexpected(std::move(Attached.error()));
            }
        }
        return MetadataInspectionSession(std::move(State));
    }

    std::expected<MetadataInspectionSession, MetaError> MetadataInspectionSession::open(PackageStoreRegistry& Registry, PackageMetadataStore& TargetStore)
    {
        return open(Registry, TargetStore, targetFromManifest(TargetStore.manifest()));
    }

    std::expected<MetadataInspectionSession, MetaError> MetadataInspectionSession::openForStore(PackageMetadataStore& Store, std::vector<sema::ModuleId>* OutAttachedModules)
    {
        const auto& Manifest = Store.manifest();
        sema::SemaSessionOptions Opts;
        Opts.CurrentPackageName = Manifest.PackageName;
        Opts.PackageSemVer = Manifest.PackageSemVer;
        Opts.Mode = Manifest.Mode;
        auto State = std::make_unique<Impl>(targetFromManifest(Manifest), std::move(Opts), nullptr);

        Store.clearSessionBindings();
        State->ExtraStores.push_back(&Store);
        for (PackageMetadataStore* Dep : Store.resolvedDependencies())
        {
            if (Dep != nullptr)
            {
                Dep->clearSessionBindings();
                State->ExtraStores.push_back(Dep);
                static_cast<void>(Dep->attachModulesToSession(State->Session));
            }
        }
        auto Attached = Store.attachModulesToSession(State->Session);
        if (!Attached)
        {
            return std::unexpected(std::move(Attached.error()));
        }
        if (OutAttachedModules != nullptr)
        {
            *OutAttachedModules = std::move(*Attached);
        }
        return MetadataInspectionSession(std::move(State));
    }

    sema::SemaSession& MetadataInspectionSession::session() noexcept
    {
        return State->Session;
    }

    const sema::SemaSession& MetadataInspectionSession::session() const noexcept
    {
        return State->Session;
    }

    const target::TargetContext& MetadataInspectionSession::target() const noexcept
    {
        return State->Target;
    }
} // namespace ink::inkmeta
