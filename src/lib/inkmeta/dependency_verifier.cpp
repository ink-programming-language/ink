#include "ink/inkmeta/dependency_verifier.h"

#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/version.h"
#include "wire_codec.h"
#include "ink/core/support/expected.h"
#include "ink/sema/comptime/sandbox_file_reader.h"

#include <algorithm>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

namespace ink::inkmeta
{
    namespace
    {
        MetaError makeDepError(MetaErrorKind Kind, std::string_view ArtifactPath, std::string Message, MetaSectionKind Section = MetaSectionKind::Dependencies, std::uint32_t RecordIndex = 0U)
        {
            MetaError Err;
            Err.Kind = Kind;
            Err.ArtifactPath = std::string(ArtifactPath);
            Err.Message = std::move(Message);
            Err.Section = Section;
            Err.RecordIndex = RecordIndex;
            return Err;
        }

        std::filesystem::path toFsPath(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text))
            {
                return std::move(*Parsed);
            }
            return std::filesystem::path(std::string(Text));
        }

        std::optional<core::DiagnosticKind> findDiagnosticKindByName(std::string_view Name) noexcept
        {
#define INK_DIAGNOSTIC(DiagName, Number, Domain, Code, Class, DefaultSeverity, DefaultMessage, FormatPattern, ArgumentSchema) \
    if (Name == #DiagName)                                                                                                    \
    {                                                                                                                         \
        return core::DiagnosticKind::DiagName;                                                                                \
    }
#include "ink/core/diagnostic/diagnostic.def"
#undef INK_DIAGNOSTIC
            return std::nullopt;
        }

        bool readDiagnosticArg(RecordPayloadReader& In, core::DiagnosticArgument& Out)
        {
            std::string NameStr;
            std::uint8_t Tag = 0U;
            if (!In.readFramedString(NameStr) || !In.readU8(Tag))
            {
                return false;
            }
            const auto ParsedName = wire::parseDiagnosticArgumentName(NameStr);
            if (!ParsedName)
            {
                return false;
            }
            Out.Name = *ParsedName;
            switch (Tag)
            {
            case 0U:
                {
                    bool B = false;
                    if (!In.readBool(B))
                    {
                        return false;
                    }
                    Out.Value = B;
                    return true;
                }
            case 1U:
                {
                    std::int64_t I = 0;
                    if (!In.readSLEB128(I))
                    {
                        return false;
                    }
                    Out.Value = I;
                    return true;
                }
            case 2U:
                {
                    std::uint64_t U = 0ULL;
                    if (!In.readULEB128(U))
                    {
                        return false;
                    }
                    Out.Value = U;
                    return true;
                }
            case 3U:
                {
                    std::uint32_t C = 0U;
                    if (!In.readULEB32(C))
                    {
                        return false;
                    }
                    Out.Value = static_cast<char32_t>(C);
                    return true;
                }
            case 4U:
                {
                    std::string S;
                    if (!In.readFramedString(S))
                    {
                        return false;
                    }
                    Out.Value = std::move(S);
                    return true;
                }
            default:
                return false;
            }
        }

    } // namespace

    struct DecodedBuildInputs : BuildInputSummary
    {
            const PackageMetadataStore* Store = nullptr;
            std::array<std::uint8_t, 16> BuildUuid{};
            std::string OptLevel;
            std::string DebugInfo;
            std::string CodeModel;
            std::string RelocModel;
            bool DisableFmaContraction = true;
            std::string Cpu;
            std::vector<std::string> MachineFeatures;
            core::Sha256Digest BackendDigest{};
            struct SavedWarning
            {
                    std::string KindName;
                    LocalRef SourceRef = LocalRef::null();
                    std::uint64_t Start = 0ULL;
                    std::uint64_t End = 0ULL;
                    std::vector<core::DiagnosticArgument> Arguments;
                    struct SavedRelated
                    {
                            std::string KindName;
                            LocalRef SourceRef = LocalRef::null();
                            std::uint64_t Start = 0ULL;
                            std::uint64_t End = 0ULL;
                            std::vector<core::DiagnosticArgument> Arguments;
                    };
                    std::vector<SavedRelated> Related;
            };
            std::vector<SavedWarning> Warnings;
    };

    namespace
    {
        std::expected<std::optional<DecodedBuildInputs>, MetaError> decodeBuildInputs(const PackageMetadataStore& Store)
        {
            const auto& Reader = Store.container();
            if (!Reader.hasSection(MetaSectionKind::Dependencies) || Reader.recordCount(MetaSectionKind::Dependencies) == 0U)
            {
                return std::nullopt;
            }
            const LocalRef Ref{MetaSectionKind::Dependencies, 0U};
            auto Rec = Reader.readRecord(Ref, MetaRecordKind::BuildInputs);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            DecodedBuildInputs Out;

            std::uint32_t SrcCount = 0U;
            if (!Rec->readULEB32(SrcCount) || static_cast<std::uint64_t>(SrcCount) * (LocalRefByteSize + 32ULL) > Rec->remaining())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs SourceFiles count"));
            }
            Out.SourceFiles.reserve(SrcCount);
            for (std::uint32_t I = 0U; I < SrcCount; ++I)
            {
                LocalRef PathRef;
                core::Sha256Digest Sha{};
                if (!Rec->readLocalRef(PathRef) || !Rec->readSha256(Sha))
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs SourceFile entry"));
                }
                auto Path = Store.readUtf8String(PathRef);
                if (!Path)
                {
                    return std::unexpected(std::move(Path.error()));
                }
                Out.SourceFiles.emplace_back(std::move(*Path), Sha);
            }

            std::uint32_t RootCount = 0U;
            if (!Rec->readULEB32(RootCount) || static_cast<std::uint64_t>(RootCount) * (LocalRefByteSize * 2ULL) > Rec->remaining())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs PackageRoots count"));
            }
            Out.PackageRoots.reserve(RootCount);
            for (std::uint32_t I = 0U; I < RootCount; ++I)
            {
                LocalRef PkgRef;
                LocalRef DirRef;
                if (!Rec->readLocalRef(PkgRef) || !Rec->readLocalRef(DirRef))
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs PackageRoot entry"));
                }
                auto Pkg = Store.readUtf8String(PkgRef);
                auto Dir = Store.readUtf8String(DirRef);
                if (!Pkg || !Dir)
                {
                    return std::unexpected(!Pkg ? std::move(Pkg.error()) : std::move(Dir.error()));
                }
                Out.PackageRoots.emplace_back(std::move(*Pkg), std::move(*Dir));
            }

            std::uint32_t OptCount = 0U;
            if (!Rec->readULEB32(OptCount) || static_cast<std::uint64_t>(OptCount) * 2ULL > Rec->remaining())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs SessionOptions count"));
            }
            Out.SessionOptions.reserve(OptCount);
            for (std::uint32_t I = 0U; I < OptCount; ++I)
            {
                std::string K;
                std::string V;
                if (!Rec->readFramedString(K) || !Rec->readFramedString(V))
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs SessionOption"));
                }
                Out.SessionOptions.emplace_back(std::move(K), std::move(V));
            }

            std::uint32_t AccCount = 0U;
            if (!Rec->readULEB32(AccCount) || static_cast<std::uint64_t>(AccCount) * 3ULL > Rec->remaining())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs PackageFileAccess count"));
            }
            Out.PackageFileAccess.reserve(AccCount);
            for (std::uint32_t I = 0U; I < AccCount; ++I)
            {
                std::string Pkg;
                bool Abs = false;
                bool OutIo = false;
                if (!Rec->readFramedString(Pkg) || !Rec->readBool(Abs) || !Rec->readBool(OutIo))
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs PackageFileAccess"));
                }
                Out.PackageFileAccess.emplace_back(std::move(Pkg), sema::PackageFilePermission{Abs, OutIo});
            }

            std::uint32_t LintCount = 0U;
            if (!Rec->readULEB32(LintCount) || static_cast<std::uint64_t>(LintCount) * 2ULL > Rec->remaining())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs LintOverrides count"));
            }
            Out.LintOverrides.reserve(LintCount);
            for (std::uint32_t I = 0U; I < LintCount; ++I)
            {
                std::string Name;
                std::string LvlStr;
                if (!Rec->readFramedString(Name) || !Rec->readFramedString(LvlStr))
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs LintOverride"));
                }
                const auto Lvl = wire::parseLintOverrideLevel(LvlStr);
                if (!Lvl)
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "unknown LintOverrideLevel"));
                }
                Out.LintOverrides.push_back({std::move(Name), *Lvl});
            }

            std::uint32_t LimitCount = 0U;
            if (!Rec->readULEB32(LimitCount) || static_cast<std::uint64_t>(LimitCount) * 2ULL > Rec->remaining())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs Limits count"));
            }
            Out.Limits.reserve(LimitCount);
            for (std::uint32_t I = 0U; I < LimitCount; ++I)
            {
                std::string K;
                std::uint64_t V = 0ULL;
                if (!Rec->readFramedString(K) || !Rec->readULEB128(V))
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs Limit"));
                }
                Out.Limits.emplace_back(std::move(K), V);
            }

            std::uint32_t FeatCount = 0U;
            if (!Rec->readFramedString(Out.OptLevel) || !Rec->readFramedString(Out.DebugInfo) || !Rec->readFramedString(Out.CodeModel) || !Rec->readFramedString(Out.RelocModel) || !Rec->readBool(Out.DisableFmaContraction) || !Rec->readFramedString(Out.Cpu) || !Rec->readULEB32(FeatCount) || static_cast<std::uint64_t>(FeatCount) > Rec->remaining())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs BackendBuildKey"));
            }
            Out.MachineFeatures.reserve(FeatCount);
            for (std::uint32_t I = 0U; I < FeatCount; ++I)
            {
                std::string Feat;
                if (!Rec->readFramedString(Feat))
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BackendBuildKey feature"));
                }
                Out.MachineFeatures.push_back(std::move(Feat));
            }
            if (!Rec->readSha256(Out.BackendDigest))
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "truncated BackendBuildKey digest"));
            }

            std::uint32_t WarnCount = 0U;
            if (!Rec->readULEB32(WarnCount) || static_cast<std::uint64_t>(WarnCount) * (LocalRefByteSize + 5ULL) > Rec->remaining())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs Warnings count"));
            }
            Out.Warnings.reserve(WarnCount);
            for (std::uint32_t I = 0U; I < WarnCount; ++I)
            {
                DecodedBuildInputs::SavedWarning W;
                std::uint32_t ArgCount = 0U;
                if (!Rec->readFramedString(W.KindName) || !Rec->readLocalRef(W.SourceRef) || !Rec->readULEB128(W.Start) || !Rec->readULEB128(W.End) || !Rec->readULEB32(ArgCount) || static_cast<std::uint64_t>(ArgCount) * 2ULL > Rec->remaining())
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed BuildInputs Warning entry"));
                }
                W.Arguments.reserve(ArgCount);
                for (std::uint32_t A = 0U; A < ArgCount; ++A)
                {
                    core::DiagnosticArgument Arg;
                    if (!readDiagnosticArg(*Rec, Arg))
                    {
                        return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed Warning argument"));
                    }
                    W.Arguments.push_back(std::move(Arg));
                }
                std::uint32_t RelCount = 0U;
                if (!Rec->readULEB32(RelCount) || static_cast<std::uint64_t>(RelCount) * (LocalRefByteSize + 4ULL) > Rec->remaining())
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed Warning related count"));
                }
                W.Related.reserve(RelCount);
                for (std::uint32_t R = 0U; R < RelCount; ++R)
                {
                    DecodedBuildInputs::SavedWarning::SavedRelated Rel;
                    std::uint32_t RArgCount = 0U;
                    if (!Rec->readFramedString(Rel.KindName) || !Rec->readLocalRef(Rel.SourceRef) || !Rec->readULEB128(Rel.Start) || !Rec->readULEB128(Rel.End) || !Rec->readULEB32(RArgCount) || static_cast<std::uint64_t>(RArgCount) * 2ULL > Rec->remaining())
                    {
                        return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed Warning related location"));
                    }
                    Rel.Arguments.reserve(RArgCount);
                    for (std::uint32_t RA = 0U; RA < RArgCount; ++RA)
                    {
                        core::DiagnosticArgument RArg;
                        if (!readDiagnosticArg(*Rec, RArg))
                        {
                            return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed Warning related argument"));
                        }
                        Rel.Arguments.push_back(std::move(RArg));
                    }
                    W.Related.push_back(std::move(Rel));
                }
                Out.Warnings.push_back(std::move(W));
            }
            if (!Rec->atEnd())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "trailing bytes in BuildInputs record"));
            }
            return Out;
        }
    } // namespace

    InkMetaDependencyVerifier::InkMetaDependencyVerifier(sema::SemaSession& Session, const PackageResourceRootMap& ResourceRoots, const PackageStoreRegistry& CurrentDependencies)
        : Session(Session),
          ResourceRoots(ResourceRoots),
          CurrentDependencies(CurrentDependencies)
    {
    }

    std::expected<const DecodedBuildInputs*, MetaError> InkMetaDependencyVerifier::inputsFor(const PackageMetadataStore& Store) const
    {
        if (CachedInputs && CachedInputs->Store == &Store && std::ranges::equal(CachedInputs->BuildUuid, Store.buildUuid()))
        {
            return CachedInputs.get();
        }
        INK_TRY_ASSIGN(auto Decoded, decodeBuildInputs(Store));
        INK_RETURN_IF(!Decoded, nullptr);
        Decoded->Store = &Store;
        std::ranges::copy(Store.buildUuid(), Decoded->BuildUuid.begin());
        CachedInputs = std::make_shared<const DecodedBuildInputs>(std::move(*Decoded));
        return CachedInputs.get();
    }

    std::expected<bool, MetaError> InkMetaDependencyVerifier::verifyTargetAndPreprocCompatibility(const PackageMetadataStore& Store, bool IsSamePackageIncrementalReuse) const
    {
        const auto& M = Store.manifest();
        const auto& Target = Session.target();

        auto HandleMismatch = [&](std::string Reason) -> std::expected<bool, MetaError>
        {
            if (IsSamePackageIncrementalReuse)
            {
                return false;
            }
            return std::unexpected(makeDepError(MetaErrorKind::IncompatibleDependency, Store.artifactPath(), std::move(Reason), MetaSectionKind::Manifest, 0U));
        };

        if (M.TableAbiVer != CurrentTableAbiVer || M.SemanticsVer != CurrentSemanticsVer || M.InkCallAbiVersion != CurrentInkCallAbiVersion || M.TypeKeyVer != CurrentTypeKeyVer)
        {
            return HandleMismatch("ABI/semantics version mismatch for package '" + M.PackageName + "'");
        }
        if (IsSamePackageIncrementalReuse && M.ToolchainVer != core::DefaultInkVersion.toString())
        {
            return false;
        }
        if (M.Arch != Target.arch() || M.OS != Target.os() || M.Backend != Target.backend() || M.AbiEnvironment != Target.abiEnvironment() || M.PointerBits != static_cast<std::uint32_t>(Target.pointerWidth()) || M.CIntBitWidth != Target.cIntBitWidth() || M.SupportsCVariadic != Target.supportsCVariadic() || M.MaxAlignment != Target.maxAlignment() || M.Order != Target.byteOrder())
        {
            return HandleMismatch("target configuration mismatch for package '" + M.PackageName + "'");
        }
        std::vector<std::string> CurAbiFlags(Target.abiFlags().begin(), Target.abiFlags().end());
        std::sort(CurAbiFlags.begin(), CurAbiFlags.end());
        CurAbiFlags.erase(std::unique(CurAbiFlags.begin(), CurAbiFlags.end()), CurAbiFlags.end());
        if (M.AbiFlags != CurAbiFlags)
        {
            return HandleMismatch("target AbiFlags mismatch for package '" + M.PackageName + "'");
        }
        if (IsSamePackageIncrementalReuse)
        {
            if (M.Mode != Session.options().Mode)
            {
                return false;
            }
            const auto& CurPreproc = Session.preprocEnvDigest();
            if (CurPreproc.has_value() != M.PreprocEnvDigest.has_value())
            {
                return false;
            }
            if (CurPreproc.has_value() && CurPreproc->Sha256 != *M.PreprocEnvDigest)
            {
                return false;
            }
        }
        return true;
    }

    std::expected<bool, MetaError> InkMetaDependencyVerifier::verifyBuildInputs(const PackageMetadataStore& Store, const BuildInputSummary& CurrentInputs, const std::unordered_map<std::string, bool>& CurrentEffectiveFeatures) const
    {
        auto TargetCompat = verifyTargetAndPreprocCompatibility(Store, true);
        if (!TargetCompat || !*TargetCompat)
        {
            return TargetCompat;
        }
        if (Store.effectiveFeatures() != CurrentEffectiveFeatures)
        {
            return false;
        }
        // Adding a package or changing an edge from direct to transitive can change name lookup even if every old UUID is present.
        const auto Mounted = CurrentDependencies.stores().size() - (CurrentDependencies.findPackage(Store.packageName()) ? 1U : 0U);
        INK_RETURN_IF(Mounted != Store.dependentPackages().size(), false);
        for (const auto& Dep : Store.dependentPackages())
        {
            const PackageMetadataStore* Cur = CurrentDependencies.findPackage(Dep.PackageName);
            if (Cur == nullptr || !std::ranges::equal(Cur->buildUuid(), Dep.BuildUuid) || CurrentDependencies.isDirectDependency(Dep.PackageName) != Dep.IsDirect)
            {
                return false;
            }
        }

        auto InputsOpt = inputsFor(Store);
        if (!InputsOpt)
        {
            return std::unexpected(std::move(InputsOpt.error()));
        }
        if (*InputsOpt == nullptr)
        {
            return false;
        }
        const auto& Saved = **InputsOpt;

        auto SortedSources = CurrentInputs.SourceFiles;
        std::sort(SortedSources.begin(), SortedSources.end(), [](const auto& A, const auto& B)
                  {
                      return A.first < B.first;
                  });
        if (Saved.SourceFiles != SortedSources)
        {
            return false;
        }
        auto SortedRoots = CurrentInputs.PackageRoots;
        std::sort(SortedRoots.begin(), SortedRoots.end());
        if (Saved.PackageRoots != SortedRoots)
        {
            return false;
        }
        auto SortedOpts = CurrentInputs.SessionOptions;
        std::sort(SortedOpts.begin(), SortedOpts.end());
        if (Saved.SessionOptions != SortedOpts)
        {
            return false;
        }
        auto SortedAccess = CurrentInputs.PackageFileAccess;
        std::sort(SortedAccess.begin(), SortedAccess.end(), [](const auto& A, const auto& B)
                  {
                      return A.first < B.first;
                  });
        if (Saved.PackageFileAccess.size() != SortedAccess.size())
        {
            return false;
        }
        for (std::size_t I = 0U; I < SortedAccess.size(); ++I)
        {
            if (Saved.PackageFileAccess[I].first != SortedAccess[I].first || Saved.PackageFileAccess[I].second.AllowComptimeAbsIo != SortedAccess[I].second.AllowComptimeAbsIo || Saved.PackageFileAccess[I].second.AllowComptimeOutsideIo != SortedAccess[I].second.AllowComptimeOutsideIo)
            {
                return false;
            }
        }
        if (Saved.LintOverrides.size() != CurrentInputs.LintOverrides.size())
        {
            return false;
        }
        for (std::size_t I = 0U; I < CurrentInputs.LintOverrides.size(); ++I)
        {
            if (Saved.LintOverrides[I].LintName != CurrentInputs.LintOverrides[I].LintName || Saved.LintOverrides[I].Level != CurrentInputs.LintOverrides[I].Level)
            {
                return false;
            }
        }
        auto SortedLimits = CurrentInputs.Limits;
        std::sort(SortedLimits.begin(), SortedLimits.end());
        if (Saved.Limits != SortedLimits)
        {
            return false;
        }

        std::vector<LocalRef> FileDepRefs;
        const std::uint32_t DepCount = Store.container().recordCount(MetaSectionKind::Dependencies);
        for (std::uint32_t I = 1U; I < DepCount; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Dependencies, I};
            auto Kind = Store.container().recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind == MetaRecordKind::ExternalFileDepRecord)
            {
                FileDepRefs.push_back(Ref);
            }
        }
        if (!FileDepRefs.empty())
        {
            return verifyExternalFileDependencies(Store, FileDepRefs);
        }
        return true;
    }

    std::expected<bool, MetaError> InkMetaDependencyVerifier::verifyCachedQueryDependencies(const PackageMetadataStore& Store, LocalRef QueryDepRecordRef) const
    {
        auto Rec = Store.container().readRecord(QueryDepRecordRef, MetaRecordKind::QueryResultDepRecord);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        // A readable payload does not prove the query dependencies and probes are complete.
        return false;
    }

    std::expected<bool, MetaError> InkMetaDependencyVerifier::verifyExternalFileDependencies(const PackageMetadataStore& Store, std::span<const LocalRef> FileDepRefs) const
    {
        std::unordered_map<const PackageMetadataStore*, std::unordered_set<std::string>> Modules;
        const auto HasModule = [&](const PackageMetadataStore& Owner, const std::string& ModulePath) -> std::expected<bool, MetaError>
        {
            auto [It, Inserted] = Modules.try_emplace(&Owner);
            if (Inserted)
            {
                for (const auto HeaderRef : Owner.manifest().ModuleHeaderRefs)
                {
                    INK_TRY_ASSIGN(auto Header, Owner.container().readRecord(HeaderRef, MetaRecordKind::ModuleHeader));
                    LocalRef Name;
                    INK_RETURN_UNEXPECTED_IF(!Header.readLocalRef(Name), makeDepError(MetaErrorKind::InvalidRecordPayload, Owner.artifactPath(), "missing module name", HeaderRef.SectionKind, HeaderRef.RecordIndex));
                    INK_TRY_ASSIGN(auto Path, Owner.readUtf8String(Name));
                    It->second.insert(std::move(Path));
                }
            }
            return !ModulePath.empty() && It->second.contains(ModulePath);
        };
        for (const LocalRef Ref : FileDepRefs)
        {
            INK_TRY_ASSIGN(auto Rec, Store.container().readRecord(Ref, MetaRecordKind::ExternalFileDepRecord));
            LocalRef BaseModuleRef;
            LocalRef ConsumerRef;
            LocalRef SrcPkgRef;
            LocalRef ExecPkgRef;
            LocalRef RawPathRef;
            LocalRef BaseDirRef;
            LocalRef ResolvedPathRef;
            std::string ReadKindStr;
            bool HasDigest = false;
            sema::ExternalFileDepEntry Old;
            if (!Rec.readLocalRef(BaseModuleRef) || !Rec.readLocalRef(ConsumerRef) || !Rec.readLocalRef(SrcPkgRef) || !Rec.readLocalRef(ExecPkgRef) || !Rec.readLocalRef(RawPathRef) || !Rec.readFramedString(ReadKindStr) || !Rec.readLocalRef(BaseDirRef) || !Rec.readLocalRef(ResolvedPathRef) || !Rec.readBool(Old.ReadSucceeded) || !Rec.readULEB128(Old.ContentSize) || !Rec.readBool(HasDigest) || (HasDigest && !Rec.readSha256(Old.ContentSha256)) || !Rec.atEnd())
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "malformed ExternalFileDepRecord", Ref.SectionKind, Ref.RecordIndex));
            }
            const auto Kind = wire::parseFileReadKind(ReadKindStr);
            INK_RETURN_IF(!Kind || Old.ReadSucceeded != HasDigest || (!Old.ReadSucceeded && Old.ContentSize != 0U) || !ResolvedPathRef.isValid(), false);
            Old.ReadKind = *Kind;
            INK_TRY_ASSIGN(const auto BaseModule, Store.readUtf8String(BaseModuleRef));
            INK_TRY_ASSIGN(const auto Consumer, Store.readUtf8String(ConsumerRef));
            INK_TRY_ASSIGN(Old.SourcePackage, Store.readUtf8String(SrcPkgRef));
            INK_TRY_ASSIGN(Old.ExecutingPackage, Store.readUtf8String(ExecPkgRef));
            INK_TRY_ASSIGN(Old.RawPath, Store.readUtf8String(RawPathRef));
            INK_TRY_ASSIGN(Old.BaseDirectory, Store.readUtf8String(BaseDirRef));
            INK_TRY_ASSIGN(Old.ResolvedCanonicalPath, Store.readUtf8String(ResolvedPathRef));
            const auto* BaseOwner = Old.SourcePackage == Store.packageName() ? &Store : CurrentDependencies.findPackage(Old.SourcePackage);
            INK_RETURN_IF(!BaseOwner || Store.packageName() != Old.ExecutingPackage, false);
            INK_TRY_ASSIGN(const bool KnownSource, HasModule(*BaseOwner, BaseModule));
            INK_TRY_ASSIGN(const bool KnownConsumer, HasModule(Store, Consumer));
            INK_RETURN_IF(!KnownSource || !KnownConsumer || !Session.sandboxFileReader().replayDependency(Old), false);
        }
        return true;
    }

    std::expected<bool, MetaError> InkMetaDependencyVerifier::canReuseCodeArtifact(const PackageMetadataStore& Store, const BackendBuildKey& Backend, CompanionArtifactKind ArtifactKind) const
    {
        auto InputsOpt = inputsFor(Store);
        if (!InputsOpt)
        {
            return std::unexpected(std::move(InputsOpt.error()));
        }
        if (*InputsOpt == nullptr)
        {
            return false;
        }
        const auto& Saved = **InputsOpt;
        if (Saved.BackendDigest != Backend.canonicalDigest() || Saved.OptLevel != wire::optLevelName(Backend.OptLevel) || Saved.DebugInfo != wire::debugInfoLevelName(Backend.DebugInfo) || Saved.CodeModel != wire::codeModelName(Backend.CodeModel) || Saved.RelocModel != wire::relocModelName(Backend.RelocModel, Session.target()) || Saved.DisableFmaContraction != Backend.DisableFmaContraction || Saved.Cpu != Backend.Cpu || Saved.MachineFeatures != Backend.MachineFeatures)
        {
            return false;
        }

        const std::filesystem::path ManifestFs = toFsPath(Store.artifactPath());
        const std::filesystem::path BaseDir = ManifestFs.has_parent_path() ? ManifestFs.parent_path() : std::filesystem::path(".");
        const auto& TargetFeatures = Session.target().enabledFeatures();
        std::unordered_set<std::string_view> TargetFeatSet(TargetFeatures.begin(), TargetFeatures.end());

        for (const auto& Art : Store.companionArtifacts())
        {
            if (Art.Kind != ArtifactKind)
            {
                continue;
            }
            for (const auto& ReqFeat : Art.RequiredMachineFeatures)
            {
                if (!TargetFeatSet.contains(ReqFeat))
                {
                    return false;
                }
            }
            const std::filesystem::path CodeFs = BaseDir / toFsPath(Art.RelativePath);
            const auto U8 = CodeFs.u8string();
            const std::string CodeUtf8(reinterpret_cast<const char*>(U8.data()), U8.size());
            auto Frozen = openFileFrozenBytes(CodeUtf8);
            if (!Frozen)
            {
                return false;
            }
            auto ActualSha = hashFrozenBytes(**Frozen);
            if (!ActualSha || *ActualSha != Art.Sha256)
            {
                return false;
            }
            return true;
        }
        return false;
    }

    std::expected<std::optional<std::vector<core::Diagnostic>>, MetaError> InkMetaDependencyVerifier::restoreSemanticWarnings(const PackageMetadataStore& Store) const
    {
        auto InputsOpt = inputsFor(Store);
        if (!InputsOpt)
        {
            return std::unexpected(std::move(InputsOpt.error()));
        }
        if (*InputsOpt == nullptr)
        {
            return std::nullopt;
        }

        auto& MutableStore = const_cast<PackageMetadataStore&>(Store);
        std::vector<core::Diagnostic> Result;
        Result.reserve((*InputsOpt)->Warnings.size());
        for (const auto& W : (*InputsOpt)->Warnings)
        {
            const auto Kind = findDiagnosticKindByName(W.KindName);
            if (!Kind)
            {
                return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "unknown DiagnosticKind '" + W.KindName + "' in saved warnings"));
            }
            core::SourceId SrcId;
            if (!W.SourceRef.isNull())
            {
                auto S = MutableStore.decodeOrGetSourceFile(Session, W.SourceRef);
                if (!S)
                {
                    return std::unexpected(std::move(S.error()));
                }
                SrcId = *S;
            }
            core::Diagnostic Diag;
            Diag.Kind = *Kind;
            Diag.Source = SrcId;
            Diag.Span = core::SourceRange::fromByteOffsets(static_cast<std::size_t>(W.Start), static_cast<std::size_t>(W.End));
            Diag.Arguments = W.Arguments;
            Diag.Related.reserve(W.Related.size());
            for (const auto& Rel : W.Related)
            {
                const auto ParsedRel = wire::parseDiagnosticRelatedKind(Rel.KindName);
                if (!ParsedRel)
                {
                    return std::unexpected(makeDepError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "unknown DiagnosticRelatedKind '" + Rel.KindName + "'"));
                }
                core::SourceId RelSrc;
                if (!Rel.SourceRef.isNull())
                {
                    auto RS = MutableStore.decodeOrGetSourceFile(Session, Rel.SourceRef);
                    if (!RS)
                    {
                        return std::unexpected(std::move(RS.error()));
                    }
                    RelSrc = *RS;
                }
                core::DiagnosticRelatedInformation Info;
                Info.Kind = *ParsedRel;
                Info.Source = RelSrc;
                Info.Span = core::SourceRange::fromByteOffsets(static_cast<std::size_t>(Rel.Start), static_cast<std::size_t>(Rel.End));
                Info.Arguments = Rel.Arguments;
                Diag.Related.push_back(std::move(Info));
            }
            Result.push_back(std::move(Diag));
        }
        return Result;
    }
} // namespace ink::inkmeta
