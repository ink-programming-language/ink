#include "ink/inkmeta/package_metadata_store.h"

#include "package_store_error.h"
#include "wire_codec.h"
#include "ink/core/support/sha256.h"

#include <map>
#include <set>

namespace ink::inkmeta
{
    std::expected<bool, MetaError> PackageMetadataStore::hasProgramEntryAdapter() const
    {
        auto Syms = readAllGeneratedLinkSymbols();
        if (!Syms)
        {
            return std::unexpected(std::move(Syms.error()));
        }
        const target::TargetContext Target = targetFromManifest(Manifest);
        const std::string ExpectedMain = Target.decorateExternalSymbol("main", target::CallingConvention::DefaultC, true);
        const bool AllowsWideMain = (Manifest.OS == target::TargetOS::Windows && Manifest.AbiEnvironment == "msvc");
        const std::string ExpectedWideMain = AllowsWideMain ? Target.decorateExternalSymbol("wmain", target::CallingConvention::DefaultC, true) : std::string{};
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
                const bool NameMatches = (Sym.FinalSymbolName == ExpectedMain) || (AllowsWideMain && Sym.FinalSymbolName == ExpectedWideMain);
                if (!NameMatches)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ProgramEntry adapter has unexpected CRT symbol name '" + Sym.FinalSymbolName + "'", Sym.RecordRef.SectionKind, Sym.RecordRef.RecordIndex));
                }
                if (auto FoundDecl = findLocalDeclByStableKey(Manifest.PackageName, DeclKey); !FoundDecl)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ProgramEntry DefinitionKey declaration not found in package root module '" + Manifest.PackageName + "'", Sym.RecordRef.SectionKind, Sym.RecordRef.RecordIndex));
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
                if (!DynRec->atEnd())
                {
                    std::uint32_t EntryCount = 0U;
                    if (!DynRec->readULEB32(EntryCount))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ModuleDynamicGlobalInit Entries count", DynInitRef.SectionKind, DynInitRef.RecordIndex));
                    }
                    for (std::uint32_t E = 0U; E < EntryCount; ++E)
                    {
                        auto GEnt = wire::readWireEntityRef(*DynRec, *Reader, ArtifactPath, DynInitRef.SectionKind, DynInitRef.RecordIndex);
                        LocalRef InitBodyRef;
                        std::uint32_t InitOrder = 0U;
                        if (!GEnt || !DynRec->readLocalRef(InitBodyRef) || !InitBodyRef.isWellFormed() || !DynRec->readULEB32(InitOrder))
                        {
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DynamicInitEntry in ModuleDynamicGlobalInit", DynInitRef.SectionKind, DynInitRef.RecordIndex));
                        }
                    }
                    if (!DynRec->atEnd())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in ModuleDynamicGlobalInit", DynInitRef.SectionKind, DynInitRef.RecordIndex));
                    }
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
        std::map<std::vector<std::uint8_t>, std::uint32_t> SeenStartupHostCounts;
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
                if (!SeenStartupHostCounts.emplace(Plan.HostPathBytes, ActionCount).second)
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
                    std::vector<std::uint8_t> TargetKeyBytes;
                    if (Ent->isLocal())
                    {
                        auto DeclRec = Reader->readRecord(Ent->LocalDeclRef, MetaRecordKind::DeclHeader);
                        std::span<const std::uint8_t> KeySlice;
                        if (!DeclRec || !DeclRec->readFramedBytes(KeySlice))
                        {
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid local TargetDecl in InstanceStartup", Ref.SectionKind, Ref.RecordIndex));
                        }
                        TargetKeyBytes.assign(KeySlice.begin(), KeySlice.end());
                    }
                    else
                    {
                        TargetKeyBytes = Ent->StableDeclKey;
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
                    Plan.Actions.push_back({Order, std::move(*ActSym), HasPriority ? std::optional<std::int64_t>{Prio} : std::nullopt, std::move(TargetKeyBytes)});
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
                // StorageKey: Field(OwnerPath, Ordinal) for StaticField, Global(StableDeclKeyBytes) otherwise.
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
                    std::vector<std::uint8_t> TargetDeclKeyBytes;
                    if (TargetEnt->isLocal())
                    {
                        auto DeclRec = Reader->readRecord(TargetEnt->LocalDeclRef, MetaRecordKind::DeclHeader);
                        std::span<const std::uint8_t> KeySlice;
                        if (DeclRec && DeclRec->readFramedBytes(KeySlice))
                        {
                            TargetDeclKeyBytes.assign(KeySlice.begin(), KeySlice.end());
                        }
                    }
                    else
                    {
                        TargetDeclKeyBytes = TargetEnt->StableDeclKey;
                    }
                    if (!TargetDeclKeyBytes.empty())
                    {
                        KeyW.writeFramedBytes(TargetDeclKeyBytes);
                    }
                    else
                    {
                        KeyW.writeFramedString(Exit.StorageSymbol);
                    }
                }
                Exit.StorageKey = KeyW.takeBytes();
                Out.StaticExits.push_back(std::move(Exit));
            }
        }

        // Verify DefinitionCoverage.StartupHosts matches InstanceStartup set and action counts 1-to-1.
        std::map<std::vector<std::uint8_t>, std::uint32_t> ExpectedHostCounts;
        for (const auto& [HostBytes, OutputCount] : Manifest.Coverage.StartupHosts)
        {
            if (!ExpectedHostCounts.emplace(HostBytes, OutputCount).second)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "duplicate StartupHosts entry in DefinitionCoverage", MetaSectionKind::Manifest));
            }
        }
        if (ExpectedHostCounts != SeenStartupHostCounts)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "DefinitionCoverage.StartupHosts does not match InstanceStartup records or output counts", MetaSectionKind::Symbols));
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
            std::string SymbolKindStr;
            std::string LinkageStr;
            std::string FfiDirectionStr;
            LocalRef RawNameRef;
            LocalRef MangledNameRef;
            LocalRef ClosureTypeRef;
            bool HasReadonly = false;
            bool ReadonlyVal = false;
            if (!Rec->readLocalRef(InstRef) || !InstRef.isWellFormed() || !Rec->readFramedString(SymbolKindStr) || !Rec->readFramedString(LinkageStr) || !Rec->readFramedString(FfiDirectionStr) || !Rec->readLocalRef(RawNameRef) || !RawNameRef.isWellFormed() || !Rec->readLocalRef(MangledNameRef) || !MangledNameRef.isValid() || !Rec->readLocalRef(Sym.SymbolTypeRef) || !Sym.SymbolTypeRef.isValid() || !Rec->readLocalRef(ClosureTypeRef) || !ClosureTypeRef.isWellFormed() || !Rec->readBool(HasReadonly))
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
            const auto SymbolKind = parseRuntimeSymbolKind(SymbolKindStr);
            const auto Linkage = wire::parseMachineLinkageKind(LinkageStr);
            const auto FfiDirection = parseRuntimeFfiDirection(FfiDirectionStr);
            if (!SymbolKind || !Linkage || !FfiDirection)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid SymbolKind, Linkage, or FfiDirection in RuntimeSymbol", Ref.SectionKind, Ref.RecordIndex));
            }
            Sym.SymbolKind = *SymbolKind;
            Sym.Linkage = *Linkage;
            Sym.FfiDirection = *FfiDirection;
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
            if (Digest.EntityKind != "Type" && Digest.EntityKind != "Function" && Digest.EntityKind != "StaticField" && Digest.EntityKind != "InstanceGlobal" && Digest.EntityKind != "VTable" && Digest.EntityKind != "InterfaceTable")
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown OdrVerificationDigest EntityKind '" + Digest.EntityKind + "'", Ref.SectionKind, Ref.RecordIndex));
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
} // namespace ink::inkmeta
