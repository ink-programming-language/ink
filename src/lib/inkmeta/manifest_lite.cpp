#include "ink/inkmeta/manifest_lite.h"

#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <limits>
#include <string>
#include <unordered_set>

namespace ink::inkmeta
{
    namespace
    {
        MetaError makeManifestError(MetaErrorKind Kind, std::string_view ArtifactPath, std::string Message, MetaSectionKind Section = MetaSectionKind::Manifest, std::uint32_t RecordIndex = 0U)
        {
            MetaError Error;
            Error.Kind = Kind;
            Error.ArtifactPath = std::string(ArtifactPath);
            Error.Message = std::move(Message);
            Error.Section = Section;
            Error.RecordIndex = RecordIndex;
            return Error;
        }

        std::optional<target::TargetArch> parseTargetArch(std::string_view Name) noexcept
        {
            for (const target::TargetArch Arch : target::allTargetArches())
            {
                if (target::targetArchName(Arch) == Name)
                {
                    return Arch;
                }
            }
            return std::nullopt;
        }

        std::optional<target::TargetOS> parseTargetOS(std::string_view Name) noexcept
        {
            for (const target::TargetOS OS : target::allTargetOSes())
            {
                if (target::targetOSName(OS) == Name)
                {
                    return OS;
                }
            }
            return std::nullopt;
        }

        std::optional<target::TargetBackend> parseTargetBackend(std::string_view Name) noexcept
        {
            for (const target::TargetBackend Backend : target::allTargetBackends())
            {
                if (target::targetBackendName(Backend) == Name)
                {
                    return Backend;
                }
            }
            return std::nullopt;
        }

        std::optional<target::ByteOrder> parseByteOrder(std::string_view Name) noexcept
        {
            for (const target::ByteOrder Order : target::allByteOrders())
            {
                if (target::byteOrderName(Order) == Name)
                {
                    return Order;
                }
            }
            return std::nullopt;
        }

        std::optional<CompanionArtifactKind> parseArtifactKind(std::string_view Name) noexcept
        {
            if (Name == "ObjectFile")
            {
                return CompanionArtifactKind::ObjectFile;
            }
            if (Name == "StaticArchive" || Name == "StaticLibrary")
            {
                return CompanionArtifactKind::StaticArchive;
            }
            if (Name == "DynamicLibrary")
            {
                return CompanionArtifactKind::DynamicLibrary;
            }
            if (Name == "DebugInfo")
            {
                return CompanionArtifactKind::DebugInfo;
            }
            if (Name == "LlvmIr")
            {
                return CompanionArtifactKind::LlvmIr;
            }
            if (Name == "HirText")
            {
                return CompanionArtifactKind::HirText;
            }
            return std::nullopt;
        }

        std::optional<target::NativeProviderKind> parseNativeProviderKind(std::string_view Name) noexcept
        {
            if (Name == "Static" || Name == "static")
            {
                return target::NativeProviderKind::Static;
            }
            if (Name == "Dylib" || Name == "dylib")
            {
                return target::NativeProviderKind::Dylib;
            }
            return std::nullopt;
        }

        bool isValidCanonicalFeatureName(std::string_view Name) noexcept
        {
            if (Name.empty())
            {
                return false;
            }
            auto isStart = [](unsigned char Ch) noexcept
            {
                return (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || Ch == '_';
            };
            auto isContinue = [](unsigned char Ch) noexcept
            {
                return (Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') || Ch == '_' || Ch == '-';
            };
            if (!isStart(static_cast<unsigned char>(Name.front())))
            {
                return false;
            }
            for (std::size_t I = 1U; I < Name.size(); ++I)
            {
                if (!isContinue(static_cast<unsigned char>(Name[I])))
                {
                    return false;
                }
            }
            return true;
        }

        bool isKnownBootstrapModeName(std::string_view Name) noexcept
        {
            return Name == "Normal" || Name == "NoCore" || Name == "BuildingBuiltin" || Name == "BuildingCore" || Name == "BuildingStdConcurrency";
        }
    } // namespace

    std::expected<std::string, MetaError> readContainerUtf8String(const InkMetaContainerReader& Reader, LocalRef Ref, std::string_view ArtifactPath)
    {
        auto Rec = Reader.readRecord(Ref, MetaRecordKind::Utf8String);
        if (!Rec)
        {
            auto Err = std::move(Rec.error());
            if (Err.ArtifactPath.empty())
            {
                Err.ArtifactPath = std::string(ArtifactPath);
            }
            return std::unexpected(std::move(Err));
        }
        std::string Text;
        if (!Rec->readFramedString(Text) || !Rec->atEnd())
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Utf8String record", Ref.SectionKind, Ref.RecordIndex));
        }
        return Text;
    }

    std::expected<std::vector<std::uint8_t>, MetaError> readContainerBlobBytes(const InkMetaContainerReader& Reader, LocalRef Ref, std::string_view ArtifactPath)
    {
        auto Kind = Reader.recordKind(Ref);
        if (!Kind)
        {
            auto Err = std::move(Kind.error());
            if (Err.ArtifactPath.empty())
            {
                Err.ArtifactPath = std::string(ArtifactPath);
            }
            return std::unexpected(std::move(Err));
        }
        if (*Kind == MetaRecordKind::RawByteBlob)
        {
            auto Rec = Reader.readRecord(Ref, MetaRecordKind::RawByteBlob);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            std::span<const std::uint8_t> Slice;
            if (!Rec->readFramedBytes(Slice) || !Rec->atEnd())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed RawByteBlob record", Ref.SectionKind, Ref.RecordIndex));
            }
            return std::vector<std::uint8_t>(Slice.begin(), Slice.end());
        }
        if (*Kind == MetaRecordKind::ChunkedByteBlob)
        {
            auto Rec = Reader.readRecord(Ref, MetaRecordKind::ChunkedByteBlob);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            std::uint64_t TotalLength = 0ULL;
            std::uint32_t ChunkCount = 0U;
            if (!Rec->readULEB128(TotalLength) || !Rec->readULEB32(ChunkCount))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ChunkedByteBlob header", Ref.SectionKind, Ref.RecordIndex));
            }
            if (TotalLength <= MaxRawByteBlobSize || ChunkCount < 2U)
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ChunkedByteBlob must represent > MaxRawByteBlobSize across >= 2 chunks", Ref.SectionKind, Ref.RecordIndex));
            }
            if (static_cast<std::uint64_t>(ChunkCount) * LocalRefByteSize > Rec->remaining())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ChunkedByteBlob chunk count exceeds remaining payload bytes", Ref.SectionKind, Ref.RecordIndex));
            }
            std::vector<LocalRef> ChunkRefs;
            ChunkRefs.reserve(ChunkCount);
            for (std::uint32_t I = 0U; I < ChunkCount; ++I)
            {
                LocalRef ChunkRef;
                if (!Rec->readLocalRef(ChunkRef) || !ChunkRef.isValid())
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid chunk reference in ChunkedByteBlob", Ref.SectionKind, Ref.RecordIndex));
                }
                ChunkRefs.push_back(ChunkRef);
            }
            if (!Rec->atEnd())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in ChunkedByteBlob", Ref.SectionKind, Ref.RecordIndex));
            }
            if (TotalLength > 512ULL * 1024ULL * 1024ULL)
            {
                MetaError IoErr;
                IoErr.Kind = MetaErrorKind::Io;
                IoErr.IoStage = MetaIoStage::Read;
                IoErr.ArtifactPath = std::string(ArtifactPath);
                IoErr.Section = Ref.SectionKind;
                IoErr.RecordIndex = Ref.RecordIndex;
                IoErr.Message = "ChunkedByteBlob contiguous read exceeds host memory budget";
                return std::unexpected(std::move(IoErr));
            }
            std::vector<std::uint8_t> Combined;
            Combined.reserve(static_cast<std::size_t>(TotalLength));
            std::uint64_t Sum = 0ULL;
            for (std::size_t I = 0U; I < ChunkRefs.size(); ++I)
            {
                auto ChunkRec = Reader.readRecord(ChunkRefs[I], MetaRecordKind::RawByteBlob);
                if (!ChunkRec)
                {
                    return std::unexpected(std::move(ChunkRec.error()));
                }
                std::span<const std::uint8_t> Slice;
                if (!ChunkRec->readFramedBytes(Slice) || !ChunkRec->atEnd())
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed chunk RawByteBlob", ChunkRefs[I].SectionKind, ChunkRefs[I].RecordIndex));
                }
                const bool IsLast = (I + 1U == ChunkRefs.size());
                if ((!IsLast && Slice.size() != MaxRawByteBlobSize) || (IsLast && (Slice.empty() || Slice.size() > MaxRawByteBlobSize)))
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid chunk length inside ChunkedByteBlob", ChunkRefs[I].SectionKind, ChunkRefs[I].RecordIndex));
                }
                const auto NextSum = checkedAddU64(Sum, Slice.size(), "ChunkedByteBlob total length", ArtifactPath);
                if (!NextSum)
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ChunkedByteBlob length overflow", Ref.SectionKind, Ref.RecordIndex));
                }
                Sum = *NextSum;
                Combined.insert(Combined.end(), Slice.begin(), Slice.end());
            }
            if (Sum != TotalLength)
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ChunkedByteBlob chunk sum does not match declared ByteLength", Ref.SectionKind, Ref.RecordIndex));
            }
            return Combined;
        }
        return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "expected RawByteBlob or ChunkedByteBlob record", Ref.SectionKind, Ref.RecordIndex));
    }

    std::expected<PackageManifestLite, MetaError> readPackageManifestLite(const InkMetaContainerReader& Reader, std::string_view ArtifactPath, std::optional<std::string_view> ExpectedPackageName)
    {
        if (Reader.header().RequiredFeatures != CurrentSemanticFeatures)
        {
            const std::string TargetLabel = ExpectedPackageName ? std::string(*ExpectedPackageName) : std::string(ArtifactPath);
            return std::unexpected(makeManifestError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "required feature mask mismatch for '" + TargetLabel + "': snapshot does not match current semantic feature set"));
        }
        if (!Reader.hasSection(MetaSectionKind::Manifest) || Reader.recordCount(MetaSectionKind::Manifest) == 0U)
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Manifest section does not contain record 0 (PackageManifest)"));
        }

        const LocalRef ManifestRef{MetaSectionKind::Manifest, 0U};
        auto Rec = Reader.readRecord(ManifestRef, MetaRecordKind::PackageManifest);
        if (!Rec)
        {
            auto Err = std::move(Rec.error());
            if (Err.ArtifactPath.empty())
            {
                Err.ArtifactPath = std::string(ArtifactPath);
            }
            return std::unexpected(std::move(Err));
        }

        PackageManifestLite Out;
        LocalRef PkgNameRef;
        if (!Rec->readLocalRef(PkgNameRef) || !PkgNameRef.isValid())
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid PackageNameStr reference in PackageManifest"));
        }
        auto PkgName = readContainerUtf8String(Reader, PkgNameRef, ArtifactPath);
        if (!PkgName)
        {
            return std::unexpected(std::move(PkgName.error()));
        }
        Out.PackageName = std::move(*PkgName);
        if (ExpectedPackageName && Out.PackageName != *ExpectedPackageName)
        {
            return std::unexpected(makeManifestError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "package name mismatch: expected '" + std::string(*ExpectedPackageName) + "', found '" + Out.PackageName + "'"));
        }

        std::string ArchName;
        std::string OSName;
        std::string BackendName;
        std::string OrderName;
        std::uint32_t AbiFlagCount = 0U;
        if (!Rec->readFramedString(Out.PackageSemVer) || !Rec->readUuid(Out.BuildUuid) || !Rec->readFramedString(Out.ToolchainVer) || !Rec->readFramedString(Out.SemanticsVer) || !Rec->readULEB32(Out.TypeKeyVer) || !Rec->readULEB32(Out.TableAbiVer) || !Rec->readULEB32(Out.InkCallAbiVersion) || !Rec->readFramedString(Out.BootstrapModeName) || !Rec->readFramedString(ArchName) || !Rec->readFramedString(OSName) || !Rec->readFramedString(BackendName) || !Rec->readFramedString(Out.AbiEnvironment) || !Rec->readULEB32(AbiFlagCount))
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode PackageManifest header fields"));
        }
        if (!isKnownBootstrapModeName(Out.BootstrapModeName))
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown BootstrapMode '" + Out.BootstrapModeName + "' in PackageManifest"));
        }
        const auto ParsedArch = parseTargetArch(ArchName);
        const auto ParsedOS = parseTargetOS(OSName);
        const auto ParsedBackend = parseTargetBackend(BackendName);
        if (!ParsedArch || !ParsedOS || !ParsedBackend)
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown target enum in PackageManifest"));
        }
        Out.Arch = *ParsedArch;
        Out.OS = *ParsedOS;
        Out.Backend = *ParsedBackend;

        if (AbiFlagCount > Rec->remaining())
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "AbiFlags count exceeds remaining bytes"));
        }
        Out.AbiFlags.reserve(AbiFlagCount);
        for (std::uint32_t I = 0U; I < AbiFlagCount; ++I)
        {
            std::string Flag;
            if (!Rec->readFramedString(Flag))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode AbiFlags entry"));
            }
            if (I > 0U && !(Out.AbiFlags.back() < Flag))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "AbiFlags must be strictly sorted and unique"));
            }
            Out.AbiFlags.push_back(std::move(Flag));
        }

        if (!Rec->readULEB32(Out.PointerBits) || !Rec->readULEB32(Out.CIntBitWidth) || !Rec->readBool(Out.SupportsCVariadic) || !Rec->readULEB128(Out.MaxAlignment) || !Rec->readFramedString(OrderName))
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode target layout parameters in PackageManifest"));
        }
        const auto ParsedOrder = parseByteOrder(OrderName);
        if (!ParsedOrder)
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown ByteOrder '" + OrderName + "'"));
        }
        Out.Order = *ParsedOrder;

        bool HasPreprocDigest = false;
        if (!Rec->readBool(HasPreprocDigest))
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode PreprocEnvDigest presence flag"));
        }
        if (HasPreprocDigest)
        {
            core::Sha256Digest Digest{};
            if (!Rec->readSha256(Digest))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated PreprocEnvDigest"));
            }
            Out.PreprocEnvDigest = Digest;
        }

        std::uint32_t FeatureCount = 0U;
        if (!Rec->readULEB32(FeatureCount) || FeatureCount > Rec->remaining())
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid EffectiveFeatures count"));
        }
        Out.EffectiveFeatures.reserve(FeatureCount);
        for (std::uint32_t I = 0U; I < FeatureCount; ++I)
        {
            std::string Name;
            bool Value = false;
            if (!Rec->readFramedString(Name) || !Rec->readBool(Value))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode EffectiveFeatures entry"));
            }
            if (!isValidCanonicalFeatureName(Name))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid feature name '" + Name + "' in EffectiveFeatures"));
            }
            if (I > 0U && !(Out.EffectiveFeatures.back().first < Name))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "EffectiveFeatures must be strictly sorted by UTF-8 byte order without duplicates"));
            }
            Out.EffectiveFeatures.emplace_back(std::move(Name), Value);
        }

        LocalRef ResourceRootRef;
        if (!Rec->readBool(Out.AllowComptimeAbsIo) || !Rec->readBool(Out.AllowComptimeOutsideIo) || !Rec->readLocalRef(ResourceRootRef) || !ResourceRootRef.isValid())
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode ComptimeFileRequest or ResourceRootBaseStr"));
        }
        auto ResourceRoot = readContainerUtf8String(Reader, ResourceRootRef, ArtifactPath);
        if (!ResourceRoot)
        {
            return std::unexpected(std::move(ResourceRoot.error()));
        }
        Out.ResourceRootBase = std::move(*ResourceRoot);

        const auto ReadLocalRefList = [&](std::vector<LocalRef>& Dest, std::string_view FieldName) -> std::expected<void, MetaError>
        {
            std::uint32_t Count = 0U;
            if (!Rec->readULEB32(Count) || static_cast<std::uint64_t>(Count) * LocalRefByteSize > Rec->remaining())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid count for " + std::string(FieldName)));
            }
            Dest.reserve(Count);
            for (std::uint32_t I = 0U; I < Count; ++I)
            {
                LocalRef Ref;
                if (!Rec->readLocalRef(Ref) || !Ref.isValid())
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid LocalRef in " + std::string(FieldName)));
                }
                Dest.push_back(Ref);
            }
            return {};
        };

        if (auto Status = ReadLocalRefList(Out.ModuleHeaderRefs, "ModuleHeaderRefs"); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        if (auto Status = ReadLocalRefList(Out.DepPackageRefs, "DepPackageRefs"); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        if (auto Status = ReadLocalRefList(Out.ArtifactRefs, "ArtifactRefs"); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }

        if (!Rec->readBool(Out.HasGlobalAllocator))
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode GlobalAllocatorRef presence"));
        }
        if (Out.HasGlobalAllocator)
        {
            LocalRef ModRef;
            if (!Rec->readLocalRef(ModRef) || !ModRef.isValid() || !Rec->readU16LE(Out.GlobalAllocatorDepOrdinal))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode GlobalAllocatorRef header"));
            }
            Out.GlobalAllocatorModuleRef = ModRef;
            if (Out.GlobalAllocatorDepOrdinal == 0U)
            {
                if (!Rec->readLocalRef(Out.GlobalAllocatorLocalDeclRef) || !Out.GlobalAllocatorLocalDeclRef.isValid())
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid local GlobalAllocatorRef decl reference"));
                }
            }
            else
            {
                LocalRef ModStrRef;
                LocalRef KeyBlobRef;
                if (!Rec->readLocalRef(ModStrRef) || !ModStrRef.isValid() || !Rec->readLocalRef(KeyBlobRef) || !KeyBlobRef.isValid())
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid cross-package GlobalAllocatorRef"));
                }
                auto ModStr = readContainerUtf8String(Reader, ModStrRef, ArtifactPath);
                if (!ModStr)
                {
                    return std::unexpected(std::move(ModStr.error()));
                }
                auto KeyBytes = readContainerBlobBytes(Reader, KeyBlobRef, ArtifactPath);
                if (!KeyBytes)
                {
                    return std::unexpected(std::move(KeyBytes.error()));
                }
                Out.GlobalAllocatorModulePath = std::move(*ModStr);
                Out.GlobalAllocatorStableDeclKey = std::move(*KeyBytes);
            }
            LocalRef InstRef;
            if (!Rec->readLocalRef(InstRef) || !InstRef.isWellFormed())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid GlobalAllocatorRef instance reference"));
            }
            if (!InstRef.isNull())
            {
                Out.GlobalAllocatorInstanceRef = InstRef;
            }
        }

        LocalRef WellKnownRef;
        if (!Rec->readLocalRef(WellKnownRef) || !WellKnownRef.isWellFormed())
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid WellKnownItemsRef in PackageManifest"));
        }
        if (!WellKnownRef.isNull())
        {
            Out.WellKnownItemsRef = WellKnownRef;
        }

        // DefinitionCoverage { SharedKeys:[(E,X)] StartupHosts:[(X,N)] }
        std::uint32_t SharedKeyCount = 0U;
        if (!Rec->readULEB32(SharedKeyCount) || SharedKeyCount > Rec->remaining())
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid Coverage.SharedKeys count"));
        }
        Out.CoverageSharedKeys.reserve(SharedKeyCount);
        for (std::uint32_t I = 0U; I < SharedKeyCount; ++I)
        {
            std::string KindTag;
            std::span<const std::uint8_t> KeyBytes;
            if (!Rec->readFramedString(KindTag) || !Rec->readFramedBytes(KeyBytes))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode Coverage.SharedKeys entry"));
            }
            std::vector<std::uint8_t> KeyVec(KeyBytes.begin(), KeyBytes.end());
            if (I > 0U)
            {
                const auto& Prev = Out.CoverageSharedKeys.back();
                if (!(Prev.first < KindTag || (Prev.first == KindTag && Prev.second < KeyVec)))
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Coverage.SharedKeys must be strictly ordered"));
                }
            }
            Out.CoverageSharedKeys.emplace_back(std::move(KindTag), std::move(KeyVec));
        }

        std::uint32_t HostCount = 0U;
        if (!Rec->readULEB32(HostCount) || HostCount > Rec->remaining())
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid Coverage.StartupHosts count"));
        }
        Out.CoverageStartupHosts.reserve(HostCount);
        for (std::uint32_t I = 0U; I < HostCount; ++I)
        {
            std::span<const std::uint8_t> HostBytes;
            std::uint32_t OutputCount = 0U;
            if (!Rec->readFramedBytes(HostBytes) || !Rec->readULEB32(OutputCount))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to decode Coverage.StartupHosts entry"));
            }
            std::vector<std::uint8_t> HostVec(HostBytes.begin(), HostBytes.end());
            if (I > 0U && !(Out.CoverageStartupHosts.back().first < HostVec))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Coverage.StartupHosts must be strictly ordered"));
            }
            Out.CoverageStartupHosts.emplace_back(std::move(HostVec), OutputCount);
        }

        if (!Rec->atEnd())
        {
            return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in PackageManifest record"));
        }

        // Decode DependentPackage records.
        Out.Dependencies.reserve(Out.DepPackageRefs.size());
        std::unordered_set<std::string> SeenDepNames;
        for (const LocalRef DepRef : Out.DepPackageRefs)
        {
            auto DepRec = Reader.readRecord(DepRef, MetaRecordKind::DependentPackage);
            if (!DepRec)
            {
                return std::unexpected(std::move(DepRec.error()));
            }
            DependentPackageLite Dep;
            LocalRef DepNameRef;
            LocalRef RelRootRef;
            if (!DepRec->readLocalRef(DepNameRef) || !DepNameRef.isValid() || !DepRec->readFramedString(Dep.PackageSemVer) || !DepRec->readUuid(Dep.BuildUuid) || !DepRec->readBool(Dep.IsDirect) || !DepRec->readLocalRef(RelRootRef) || !RelRootRef.isWellFormed() || !DepRec->atEnd())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DependentPackage record", DepRef.SectionKind, DepRef.RecordIndex));
            }
            auto DepName = readContainerUtf8String(Reader, DepNameRef, ArtifactPath);
            if (!DepName)
            {
                return std::unexpected(std::move(DepName.error()));
            }
            Dep.PackageName = std::move(*DepName);
            if (!SeenDepNames.insert(Dep.PackageName).second)
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "duplicate DependentPackage entry for '" + Dep.PackageName + "'", DepRef.SectionKind, DepRef.RecordIndex));
            }
            if (!RelRootRef.isNull())
            {
                auto RelRoot = readContainerUtf8String(Reader, RelRootRef, ArtifactPath);
                if (!RelRoot)
                {
                    return std::unexpected(std::move(RelRoot.error()));
                }
                Dep.ResourceRootRelPath = std::move(*RelRoot);
            }
            Out.Dependencies.push_back(std::move(Dep));
        }

        // Decode CompanionArtifact records.
        Out.Artifacts.reserve(Out.ArtifactRefs.size());
        for (const LocalRef ArtRef : Out.ArtifactRefs)
        {
            auto ArtRec = Reader.readRecord(ArtRef, MetaRecordKind::CompanionArtifact);
            if (!ArtRec)
            {
                return std::unexpected(std::move(ArtRec.error()));
            }
            CompanionArtifactDesc Desc;
            LocalRef PathStrRef;
            std::string KindStr;
            std::uint32_t FeatCount = 0U;
            if (!ArtRec->readLocalRef(PathStrRef) || !PathStrRef.isValid() || !ArtRec->readFramedString(KindStr) || !ArtRec->readSha256(Desc.Sha256) || !ArtRec->readULEB32(FeatCount))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CompanionArtifact header", ArtRef.SectionKind, ArtRef.RecordIndex));
            }
            auto PathStr = readContainerUtf8String(Reader, PathStrRef, ArtifactPath);
            if (!PathStr)
            {
                return std::unexpected(std::move(PathStr.error()));
            }
            Desc.RelativePath = std::move(*PathStr);
            const auto ParsedKind = parseArtifactKind(KindStr);
            if (!ParsedKind)
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown CompanionArtifact kind '" + KindStr + "'", ArtRef.SectionKind, ArtRef.RecordIndex));
            }
            Desc.Kind = *ParsedKind;

            if (FeatCount > ArtRec->remaining())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "RequiredMachineFeatures count exceeds remaining bytes", ArtRef.SectionKind, ArtRef.RecordIndex));
            }
            Desc.RequiredMachineFeatures.reserve(FeatCount);
            for (std::uint32_t I = 0U; I < FeatCount; ++I)
            {
                std::string Feat;
                if (!ArtRec->readFramedString(Feat) || Feat.empty())
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid machine feature name in CompanionArtifact", ArtRef.SectionKind, ArtRef.RecordIndex));
                }
                if (I > 0U && !(Desc.RequiredMachineFeatures.back() < Feat))
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "RequiredMachineFeatures must be strictly sorted and unique", ArtRef.SectionKind, ArtRef.RecordIndex));
                }
                Desc.RequiredMachineFeatures.push_back(std::move(Feat));
            }

            std::uint32_t SupportCount = 0U;
            if (!ArtRec->readFramedString(Desc.RelocModel) || !ArtRec->readULEB32(SupportCount))
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed RelocModel or RequiredCompilerSupport count in CompanionArtifact", ArtRef.SectionKind, ArtRef.RecordIndex));
            }
            if (Desc.RelocModel.empty() || Desc.RelocModel == "default")
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "CompanionArtifact.RelocModel must record concrete resolved relocation model, not empty or 'default'", ArtRef.SectionKind, ArtRef.RecordIndex));
            }
            if (static_cast<std::uint64_t>(SupportCount) * LocalRefByteSize > ArtRec->remaining())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "RequiredCompilerSupport count exceeds remaining bytes", ArtRef.SectionKind, ArtRef.RecordIndex));
            }
            Desc.RequiredCompilerSupport.reserve(SupportCount);
            for (std::uint32_t I = 0U; I < SupportCount; ++I)
            {
                LocalRef HelperStrRef;
                std::span<const std::uint8_t> ContractBytes;
                if (!ArtRec->readLocalRef(HelperStrRef) || !HelperStrRef.isValid() || !ArtRec->readFramedBytes(ContractBytes))
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed RequiredCompilerSupport entry", ArtRef.SectionKind, ArtRef.RecordIndex));
                }
                auto HelperName = readContainerUtf8String(Reader, HelperStrRef, ArtifactPath);
                if (!HelperName || HelperName->empty())
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid compiler support helper name", ArtRef.SectionKind, ArtRef.RecordIndex));
                }
                if (I > 0U && !(Desc.RequiredCompilerSupport.back().HelperName < *HelperName))
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "RequiredCompilerSupport must be strictly sorted by helper name", ArtRef.SectionKind, ArtRef.RecordIndex));
                }
                CompilerSupportRef Support;
                Support.HelperName = std::move(*HelperName);
                Support.PhysicalContract.assign(ContractBytes.begin(), ContractBytes.end());
                Desc.RequiredCompilerSupport.push_back(std::move(Support));
            }

            std::uint32_t NativeImportCount = 0U;
            if (!ArtRec->readULEB32(NativeImportCount) || NativeImportCount > ArtRec->remaining())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed NativeImports count", ArtRef.SectionKind, ArtRef.RecordIndex));
            }
            Desc.NativeImports.reserve(NativeImportCount);
            for (std::uint32_t I = 0U; I < NativeImportCount; ++I)
            {
                NativeProviderBinding Binding;
                std::string ProviderKindStr;
                if (!ArtRec->readFramedString(Binding.SymbolName) || !ArtRec->readFramedString(ProviderKindStr) || !ArtRec->readFramedString(Binding.LibraryName))
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed NativeProviderBinding in CompanionArtifact", ArtRef.SectionKind, ArtRef.RecordIndex));
                }
                const auto ParsedProvider = parseNativeProviderKind(ProviderKindStr);
                if (!ParsedProvider || Binding.SymbolName.empty() || (*ParsedProvider == target::NativeProviderKind::Dylib && Binding.LibraryName.empty()))
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid NativeProviderBinding in CompanionArtifact", ArtRef.SectionKind, ArtRef.RecordIndex));
                }
                Binding.ProviderKind = *ParsedProvider;
                if (I > 0U && !(Desc.NativeImports.back().SymbolName < Binding.SymbolName))
                {
                    return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "CompanionArtifact.NativeImports must be strictly sorted and unique", ArtRef.SectionKind, ArtRef.RecordIndex));
                }
                Desc.NativeImports.push_back(std::move(Binding));
            }

            if (!ArtRec->atEnd())
            {
                return std::unexpected(makeManifestError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in CompanionArtifact record", ArtRef.SectionKind, ArtRef.RecordIndex));
            }
            Out.Artifacts.push_back(std::move(Desc));
        }

        return Out;
    }
} // namespace ink::inkmeta
