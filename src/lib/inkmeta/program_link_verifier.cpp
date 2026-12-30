#include "ink/inkmeta/program_link_verifier.h"

#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/frontend/context.h"
#include "ink/hir/target_abi.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/type_key_encoder.h"
#include "wire_codec.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace ink::inkmeta
{
    namespace
    {
        MetaError makeLinkMetaError(MetaErrorKind Kind, std::string_view ArtifactPath, std::string Message)
        {
            MetaError Err;
            Err.Kind = Kind;
            Err.ArtifactPath = std::string(ArtifactPath);
            Err.Message = std::move(Message);
            return Err;
        }

        std::optional<std::filesystem::path> toFsPath(std::string_view Text)
        {
            auto Parsed = core::pathFromUtf8(Text);
            return Parsed ? std::optional<std::filesystem::path>(std::move(*Parsed)) : std::nullopt;
        }

        std::optional<std::string> resolveCompanionPath(std::string_view ManifestPath, std::string_view RelativePath)
        {
            const auto ManifestFs = toFsPath(ManifestPath);
            const auto RelFs = toFsPath(RelativePath);
            if (!ManifestFs || !RelFs)
            {
                return std::nullopt;
            }
            const std::filesystem::path BaseDir = ManifestFs->has_parent_path() ? ManifestFs->parent_path() : std::filesystem::path(".");
            const std::filesystem::path Full = BaseDir / *RelFs;
            auto Utf8 = core::pathToUtf8(Full);
            return Utf8 ? std::optional<std::string>(std::move(*Utf8)) : std::nullopt;
        }

        bool isPicCompatibleRelocModel(std::string_view RelocModel, const target::TargetContext& Target) noexcept
        {
            if (RelocModel == "pic")
            {
                return true;
            }
            if (Target.os() == target::TargetOS::MacOS && RelocModel == "dynamic-no-pic")
            {
                return true;
            }
            return false;
        }

        struct LinkSymbolClaim
        {
                enum class Origin : std::uint8_t
                {
                    Export,
                    Import,
                    Generated,
                    AllocatorBridge,
                    CompilerSupport,
                };

                std::string PackageName;
                Origin OriginKind = Origin::Export;
                bool IsFunction = true;
                std::vector<std::uint8_t> DefinitionKey;
                std::vector<std::uint8_t> PhysicalContract;
        };

        std::expected<std::vector<std::uint8_t>, MetaError> recoverPhysicalContractInSession(sema::SemaSession& Session, PackageMetadataStore& Store, const DecodedRuntimeSymbol& TargetSym)
        {
            auto SymType = Store.decodeOrGetType(Session, TargetSym.SymbolTypeRef);
            if (!SymType)
            {
                return std::unexpected(std::move(SymType.error()));
            }
            sema::TypeKeyEncoder KeyEncoder(Session);
            const auto& Entry = Session.typeTable().get(*SymType);
            if (Entry.Kind == hir::SemTypeKind::Function && Entry.FuncSig != nullptr)
            {
                hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
                const bool HasClosureEnv = TargetSym.ClosureTypeRef.has_value();
                auto Classified = Classifier.classifyFunctionSignature(*Entry.FuncSig, HasClosureEnv);
                if (!Classified)
                {
                    return std::unexpected(makeLinkMetaError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "failed to classify physical ABI for RuntimeSymbol '" + TargetSym.MangledSymbolName + "'"));
                }
                return ProgramLinkVerifier::encodeFunctionPhysicalContract(*Classified, Session.typeTable(), Session.layoutTable(), &KeyEncoder);
            }
            const auto EncKey = KeyEncoder.encodeType(*SymType);
            const auto* Layout = Session.findComputedLayout(*SymType);
            return ProgramLinkVerifier::encodeDataPhysicalContract(EncKey.Bytes, Layout, TargetSym.IsReadonly.value_or(TargetSym.IsReadonlySection), &KeyEncoder);
        }
    } // namespace

    std::vector<std::uint8_t> ProgramLinkVerifier::encodeFunctionPhysicalContract(const hir::PhysicalFuncAbi& Abi, const hir::TypeTable& Types, const hir::LayoutTable& Layouts, const sema::TypeKeyEncoder* KeyEncoder)
    {
        return wire::encodeFunctionPhysicalContractBytes(Abi, Types, Layouts, KeyEncoder);
    }

    std::vector<std::uint8_t> ProgramLinkVerifier::encodeDataPhysicalContract(std::span<const std::uint8_t> TypeKey, const hir::TypeLayout* Layout, bool IsReadonly, const sema::TypeKeyEncoder* KeyEncoder)
    {
        return wire::encodeDataPhysicalContractBytes(TypeKey, Layout, IsReadonly, KeyEncoder);
    }

    std::expected<std::vector<std::uint8_t>, MetaError> ProgramLinkVerifier::recoverPhysicalContract(PackageMetadataStore& Store, LocalRef RuntimeSymbolRef, const target::TargetContext& Target)
    {
        auto Syms = Store.readAllRuntimeSymbols();
        if (!Syms)
        {
            return std::unexpected(std::move(Syms.error()));
        }
        const DecodedRuntimeSymbol* TargetSym = nullptr;
        for (const auto& S : *Syms)
        {
            if (S.RecordRef == RuntimeSymbolRef)
            {
                TargetSym = &S;
                break;
            }
        }
        if (TargetSym == nullptr)
        {
            return std::unexpected(makeLinkMetaError(MetaErrorKind::InvalidRecordPayload, Store.artifactPath(), "RuntimeSymbolRef not found in Symbols section"));
        }

        auto ContractSession = MetadataInspectionSession::open(Store.registry(), Store, Target);
        if (!ContractSession)
        {
            return std::unexpected(std::move(ContractSession.error()));
        }
        return recoverPhysicalContractInSession(ContractSession->session(), Store, *TargetSym);
    }

    std::expected<void, std::variant<MetaError, ProgramLinkConflict>> ProgramLinkVerifier::verify(PackageStoreRegistry& ParticipatingPackages, const target::TargetContext& Target, std::span<const CompilerSupportRef> AdditionalSupport, bool RequirePic)
    {
        if (auto WireStatus = ParticipatingPackages.wireAndVerifyAllDependencies(); !WireStatus)
        {
            return std::unexpected(std::move(WireStatus.error()));
        }

        std::vector<std::string> CurAbiFlags(Target.abiFlags().begin(), Target.abiFlags().end());
        std::sort(CurAbiFlags.begin(), CurAbiFlags.end());
        CurAbiFlags.erase(std::unique(CurAbiFlags.begin(), CurAbiFlags.end()), CurAbiFlags.end());

        std::unordered_set<std::string_view> TargetFeats(Target.enabledFeatures().begin(), Target.enabledFeatures().end());

        std::map<std::pair<std::string, std::vector<std::uint8_t>>, std::pair<std::string, DecodedOdrDigest>> OdrByKey;
        std::unordered_map<std::string, std::pair<std::string, std::vector<std::uint8_t>>> CompactByMangled;
        std::unordered_map<std::string, std::pair<std::string, NativeProviderBinding>> NativeImportBySymbol;
        std::unordered_map<std::string, std::vector<LinkSymbolClaim>> LinkClaimsByName;
        std::map<std::vector<std::uint8_t>, std::pair<std::string, core::ProgramInstanceStartupDesc>> StartupByHost;
        std::optional<std::string> GlobalAllocatorOwner;
        std::optional<MetadataInspectionSession> ContractSession;

        for (const auto& Support : AdditionalSupport)
        {
            if (auto Valid = wire::validatePhysicalContractBytes(Support.PhysicalContract, true, "<compiler-support>"); !Valid)
            {
                return std::unexpected(std::move(Valid.error()));
            }
            LinkClaimsByName[Support.HelperName].push_back({"<compiler-support>", LinkSymbolClaim::Origin::CompilerSupport, true, {}, Support.PhysicalContract});
        }

        for (const auto& StorePtr : ParticipatingPackages.stores())
        {
            PackageMetadataStore& Store = *StorePtr;
            const auto& M = Store.manifest();

            // 1. Structural & manifest integrity check.
            if (auto StructStatus = Store.verifyAllRecordsStructure(); !StructStatus)
            {
                return std::unexpected(std::move(StructStatus.error()));
            }

            // 2. Target admission check.
            if (M.Arch != Target.arch() || M.OS != Target.os() || M.Backend != Target.backend() || M.AbiEnvironment != Target.abiEnvironment() || M.AbiFlags != CurAbiFlags || M.PointerBits != static_cast<std::uint32_t>(Target.pointerWidth()) || M.CIntBitWidth != Target.cIntBitWidth() || M.SupportsCVariadic != Target.supportsCVariadic() || M.MaxAlignment != Target.maxAlignment() || M.Order != Target.byteOrder())
            {
                return std::unexpected(makeLinkMetaError(MetaErrorKind::IncompatibleDependency, Store.artifactPath(), "package '" + M.PackageName + "' target metadata does not match link target"));
            }

            // 3. Global allocator uniqueness check.
            if (M.GlobalAllocatorDecl.has_value())
            {
                if (GlobalAllocatorOwner.has_value() && *GlobalAllocatorOwner != M.PackageName)
                {
                    return std::unexpected(ProgramLinkConflict{"globalAllocator", "multiple packages define @globalAllocator: '" + *GlobalAllocatorOwner + "' and '" + M.PackageName + "'"});
                }
                GlobalAllocatorOwner = M.PackageName;
            }

            // 4. Companion artifact SHA-256, machine feature subset, PIC check, native imports, and compiler support.
            for (const auto& Art : Store.companionArtifacts())
            {
                for (const auto& ReqFeat : Art.RequiredMachineFeatures)
                {
                    if (!TargetFeats.contains(ReqFeat))
                    {
                        return std::unexpected(ProgramLinkConflict{M.PackageName, "companion artifact '" + Art.RelativePath + "' requires machine feature '" + ReqFeat + "' not enabled on target"});
                    }
                }
                if (RequirePic && (Art.Kind == CompanionArtifactKind::ObjectFile || Art.Kind == CompanionArtifactKind::StaticArchive))
                {
                    if (!isPicCompatibleRelocModel(Art.RelocModel, Target))
                    {
                        return std::unexpected(ProgramLinkConflict{M.PackageName, "companion artifact '" + Art.RelativePath + "' has non-PIC relocation model '" + Art.RelocModel + "' but PIC is required"});
                    }
                }
                if (!Store.artifactPath().empty() && Store.artifactPath() != "<memory>")
                {
                    const auto FullPath = resolveCompanionPath(Store.artifactPath(), Art.RelativePath);
                    if (!FullPath)
                    {
                        return std::unexpected(makeLinkMetaError(MetaErrorKind::Io, Art.RelativePath, "invalid UTF-8 companion artifact path in package '" + M.PackageName + "'"));
                    }
                    auto Frozen = openFileFrozenBytes(*FullPath);
                    if (!Frozen)
                    {
                        return std::unexpected(std::move(Frozen.error()));
                    }
                    auto ActualSha = hashFrozenBytes(**Frozen);
                    if (!ActualSha)
                    {
                        return std::unexpected(std::move(ActualSha.error()));
                    }
                    if (*ActualSha != Art.Sha256)
                    {
                        return std::unexpected(makeLinkMetaError(MetaErrorKind::ContainerCorrupted, *FullPath, "companion artifact SHA-256 mismatch for '" + Art.RelativePath + "' in package '" + M.PackageName + "'"));
                    }
                }

                for (const auto& Support : Art.RequiredCompilerSupport)
                {
                    if (auto Valid = wire::validatePhysicalContractBytes(Support.PhysicalContract, true, Store.artifactPath()); !Valid)
                    {
                        return std::unexpected(std::move(Valid.error()));
                    }
                    LinkClaimsByName[Support.HelperName].push_back({M.PackageName, LinkSymbolClaim::Origin::CompilerSupport, true, {}, Support.PhysicalContract});
                }

                for (const auto& Native : Art.NativeImports)
                {
                    if (const auto It = NativeImportBySymbol.find(Native.SymbolName); It != NativeImportBySymbol.end())
                    {
                        const auto& Prev = It->second.second;
                        if (Prev.ProviderKind != Native.ProviderKind || Prev.LibraryName != Native.LibraryName)
                        {
                            return std::unexpected(ProgramLinkConflict{Native.SymbolName, "conflicting native provider binding for '" + Native.SymbolName + "' between packages '" + It->second.first + "' and '" + M.PackageName + "'"});
                        }
                    }
                    else
                    {
                        NativeImportBySymbol.emplace(Native.SymbolName, std::make_pair(M.PackageName, Native));
                    }
                }
            }

            // 5. Cross-package ODR digest verification.
            auto Odrs = Store.readAllOdrDigests();
            if (!Odrs)
            {
                return std::unexpected(std::move(Odrs.error()));
            }
            for (auto& D : *Odrs)
            {
                const auto Key = std::make_pair(D.EntityKind, D.CanonicalTargetKeyBytes);
                if (const auto It = OdrByKey.find(Key); It != OdrByKey.end())
                {
                    if (It->second.second.ContentDigest != D.ContentDigest || It->second.second.StructuralSummaryBytes != D.StructuralSummaryBytes)
                    {
                        return std::unexpected(ProgramLinkConflict{D.EntityKind, "ODR mismatch between packages '" + It->second.first + "' and '" + M.PackageName + "'"});
                    }
                }
                else
                {
                    OdrByKey.emplace(Key, std::make_pair(M.PackageName, std::move(D)));
                }
            }

            // 6. Cross-package CompactSymbol collision check.
            auto Compacts = Store.readAllCompactSymbols();
            if (!Compacts)
            {
                return std::unexpected(std::move(Compacts.error()));
            }
            for (const auto& C : *Compacts)
            {
                if (const auto It = CompactByMangled.find(C.MangledSymbolName); It != CompactByMangled.end())
                {
                    if (It->second.second != C.CanonicalPayload)
                    {
                        return std::unexpected(ProgramLinkConflict{C.MangledSymbolName, "CompactSymbol hash collision between packages '" + It->second.first + "' and '" + M.PackageName + "' for symbol '" + C.MangledSymbolName + "'"});
                    }
                }
                else
                {
                    CompactByMangled.emplace(C.MangledSymbolName, std::make_pair(M.PackageName, C.CanonicalPayload));
                }
            }

            // 7. InstanceStartup consistency across packages.
            auto Startup = Store.readStartupManifest();
            if (!Startup)
            {
                return std::unexpected(std::move(Startup.error()));
            }
            for (const auto& Plan : Startup->InstanceStartups)
            {
                if (const auto It = StartupByHost.find(Plan.HostPathBytes); It != StartupByHost.end())
                {
                    const auto& Prev = It->second.second;
                    bool Equal = (Prev.CanonicalModulePath == Plan.CanonicalModulePath && Prev.Actions.size() == Plan.Actions.size());
                    for (std::size_t I = 0U; Equal && I < Plan.Actions.size(); ++I)
                    {
                        Equal = (Prev.Actions[I].ExpandedOrder == Plan.Actions[I].ExpandedOrder && Prev.Actions[I].MangledActionSymbol == Plan.Actions[I].MangledActionSymbol && Prev.Actions[I].Priority == Plan.Actions[I].Priority);
                    }
                    if (!Equal)
                    {
                        return std::unexpected(ProgramLinkConflict{Plan.CanonicalModulePath, "inconsistent InstanceStartup plan between packages '" + It->second.first + "' and '" + M.PackageName + "'"});
                    }
                }
                else
                {
                    StartupByHost.emplace(Plan.HostPathBytes, std::make_pair(M.PackageName, Plan));
                }
            }

            // 8. Collect explicit FFI RuntimeSymbols and GeneratedLinkSymbols for unified conflict checking.
            auto RuntimeSyms = Store.readAllRuntimeSymbols();
            if (!RuntimeSyms)
            {
                return std::unexpected(std::move(RuntimeSyms.error()));
            }
            for (const auto& Sym : *RuntimeSyms)
            {
                if (Sym.FfiDirection == RuntimeFfiDirection::None)
                {
                    continue;
                }
                if (!ContractSession.has_value())
                {
                    auto Opened = MetadataInspectionSession::open(ParticipatingPackages, Store, Target);
                    if (!Opened)
                    {
                        return std::unexpected(std::move(Opened.error()));
                    }
                    ContractSession.emplace(std::move(*Opened));
                }
                auto Contract = recoverPhysicalContractInSession(ContractSession->session(), Store, Sym);
                if (!Contract)
                {
                    return std::unexpected(std::move(Contract.error()));
                }
                const bool IsFunc = (Sym.SymbolKind == RuntimeSymbolKind::Function);
                const auto Origin = Sym.FfiDirection == RuntimeFfiDirection::Export ? LinkSymbolClaim::Origin::Export : LinkSymbolClaim::Origin::Import;
                LinkClaimsByName[Sym.MangledSymbolName].push_back({M.PackageName, Origin, IsFunc, {}, std::move(*Contract)});
            }

            auto GenSyms = Store.readAllGeneratedLinkSymbols();
            if (!GenSyms)
            {
                return std::unexpected(std::move(GenSyms.error()));
            }
            for (const auto& Gen : *GenSyms)
            {
                const bool IsFunc = (Gen.SymbolKind == GeneratedLinkSymbol::Kind::Function);
                if (auto Valid = wire::validatePhysicalContractBytes(Gen.PhysicalContract, IsFunc, Store.artifactPath()); !Valid)
                {
                    return std::unexpected(std::move(Valid.error()));
                }
                LinkClaimsByName[Gen.FinalSymbolName].push_back({M.PackageName, Gen.ProviderRole == GeneratedLinkSymbol::Role::AllocatorBridge ? LinkSymbolClaim::Origin::AllocatorBridge : LinkSymbolClaim::Origin::Generated, IsFunc, Gen.DefinitionKey, Gen.PhysicalContract});
            }
        }

        // 9. Validate every link-name group across all participating packages.
        for (const auto& [SymName, Claims] : LinkClaimsByName)
        {
            if (Claims.size() <= 1U)
            {
                continue;
            }
            const auto& First = Claims[0];
            const LinkSymbolClaim* FirstHelper = nullptr;
            const LinkSymbolClaim* FirstRegular = nullptr;
            std::optional<std::size_t> ExportIndex;
            std::optional<std::size_t> GeneratedIndex;
            std::optional<std::size_t> AllocBridgeIndex;
            for (std::size_t I = 0U; I < Claims.size(); ++I)
            {
                const auto& C = Claims[I];
                if (C.IsFunction != First.IsFunction)
                {
                    return std::unexpected(ProgramLinkConflict{SymName, "incompatible physical ABI contract for link symbol '" + SymName + "' between packages '" + First.PackageName + "' and '" + C.PackageName + "'"});
                }
                if (C.OriginKind == LinkSymbolClaim::Origin::CompilerSupport)
                {
                    if (FirstHelper == nullptr)
                    {
                        FirstHelper = &C;
                    }
                    else if (C.PhysicalContract != FirstHelper->PhysicalContract)
                    {
                        return std::unexpected(ProgramLinkConflict{SymName, "incompatible physical ABI contract for link symbol '" + SymName + "' between packages '" + FirstHelper->PackageName + "' and '" + C.PackageName + "'"});
                    }
                }
                else
                {
                    if (FirstRegular == nullptr)
                    {
                        FirstRegular = &C;
                    }
                    else if (C.PhysicalContract != FirstRegular->PhysicalContract)
                    {
                        return std::unexpected(ProgramLinkConflict{SymName, "incompatible physical ABI contract for link symbol '" + SymName + "' between packages '" + FirstRegular->PackageName + "' and '" + C.PackageName + "'"});
                    }
                }
                if (C.OriginKind == LinkSymbolClaim::Origin::Export)
                {
                    if (ExportIndex.has_value())
                    {
                        return std::unexpected(ProgramLinkConflict{SymName, "duplicate exported link symbol '" + SymName + "' defined by packages '" + Claims[*ExportIndex].PackageName + "' and '" + C.PackageName + "'"});
                    }
                    ExportIndex = I;
                }
                else if (C.OriginKind == LinkSymbolClaim::Origin::Generated)
                {
                    if (GeneratedIndex.has_value() && Claims[*GeneratedIndex].DefinitionKey != C.DefinitionKey)
                    {
                        return std::unexpected(ProgramLinkConflict{SymName, "conflicting generated link symbol '" + SymName + "' with different DefinitionKey between '" + Claims[*GeneratedIndex].PackageName + "' and '" + C.PackageName + "'"});
                    }
                    GeneratedIndex = I;
                }
                else if (C.OriginKind == LinkSymbolClaim::Origin::AllocatorBridge)
                {
                    if (AllocBridgeIndex.has_value())
                    {
                        return std::unexpected(ProgramLinkConflict{SymName, "duplicate allocator bridge symbol '" + SymName + "' between '" + Claims[*AllocBridgeIndex].PackageName + "' and '" + C.PackageName + "'"});
                    }
                    AllocBridgeIndex = I;
                }
            }
            if (FirstHelper != nullptr && FirstRegular != nullptr)
            {
                const auto Helper = hir::TargetHelperTable::findHelper(Target, SymName);
                if (!Helper || !wire::helperMatchesFunctionPhysicalContract(Target, *Helper, FirstRegular->PhysicalContract))
                {
                    return std::unexpected(ProgramLinkConflict{SymName, "incompatible physical ABI contract between compiler support helper and link symbol '" + SymName + "' in package '" + FirstRegular->PackageName + "'"});
                }
            }
            if (ExportIndex.has_value() && (GeneratedIndex.has_value() || AllocBridgeIndex.has_value()))
            {
                return std::unexpected(ProgramLinkConflict{SymName, "explicitly exported symbol '" + SymName + "' collides with compiler-generated link symbol"});
            }
            if (GeneratedIndex.has_value() && AllocBridgeIndex.has_value())
            {
                return std::unexpected(ProgramLinkConflict{SymName, "generated symbol '" + SymName + "' collides with allocator bridge symbol"});
            }
        }

        return {};
    }

    std::expected<sema::ProgramStartupPlan, std::variant<MetaError, core::Diagnostic>> ProgramLinkVerifier::scheduleProgramStartup(std::span<PackageMetadataStore* const> Stores)
    {
        std::vector<core::ProgramInitHookDesc> AllHooks;
        std::vector<core::ProgramModuleDynamicInitDesc> AllDynInits;
        std::vector<core::ProgramModuleDepDesc> AllEdges;
        std::vector<core::ProgramInstanceStartupDesc> AllInstances;
        std::vector<core::ProgramStaticExitDesc> AllStaticExits;
        for (PackageMetadataStore* Store : Stores)
        {
            if (Store == nullptr)
            {
                continue;
            }
            auto Manifest = Store->readStartupManifest();
            if (!Manifest)
            {
                return std::unexpected(std::variant<MetaError, core::Diagnostic>(std::move(Manifest.error())));
            }
            AllHooks.insert(AllHooks.end(), Manifest->InitHooks.begin(), Manifest->InitHooks.end());
            AllDynInits.insert(AllDynInits.end(), Manifest->ModuleDynamicInits.begin(), Manifest->ModuleDynamicInits.end());
            AllEdges.insert(AllEdges.end(), Manifest->ModuleDependencies.begin(), Manifest->ModuleDependencies.end());
            AllInstances.insert(AllInstances.end(), Manifest->InstanceStartups.begin(), Manifest->InstanceStartups.end());
            AllStaticExits.insert(AllStaticExits.end(), Manifest->StaticExits.begin(), Manifest->StaticExits.end());
        }
        auto Scheduled = sema::InitHookScheduler::scheduleProgramStartup(AllHooks, AllDynInits, AllEdges, AllInstances, AllStaticExits);
        if (!Scheduled)
        {
            return std::unexpected(std::variant<MetaError, core::Diagnostic>(std::move(Scheduled.error())));
        }
        return std::move(*Scheduled);
    }
} // namespace ink::inkmeta
