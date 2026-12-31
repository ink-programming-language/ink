#include "ink/inkmeta/inkmeta_module_provider.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "wire_codec.h"

#include <algorithm>
#include <utility>

namespace ink::inkmeta
{
    InkMetaModuleProvider::InkMetaModuleProvider(sema::SemaSession& Session, PackageMetadataStore& Store, sema::ModuleId AssignedId, LocalRef ModuleRecordRef, std::string CanonicalPath, bool IsConcreteMod, bool IsDirectoryMod)
        : Session(Session),
          Store(Store),
          AssignedModuleId(AssignedId),
          ModuleHeaderRef(ModuleRecordRef),
          CanonicalModulePath(std::move(CanonicalPath)),
          ConcreteModule(IsConcreteMod),
          DirectoryModule(IsDirectoryMod)
    {
    }

    sema::ModuleId InkMetaModuleProvider::moduleId() const noexcept
    {
        return AssignedModuleId;
    }

    std::string_view InkMetaModuleProvider::packageName() const noexcept
    {
        return Store.packageName();
    }

    std::string_view InkMetaModuleProvider::canonicalPath() const noexcept
    {
        return CanonicalModulePath;
    }

    bool InkMetaModuleProvider::isConcreteModule() const noexcept
    {
        return ConcreteModule;
    }

    bool InkMetaModuleProvider::isDirectoryModule() const noexcept
    {
        return DirectoryModule;
    }

    bool InkMetaModuleProvider::isLoadedFromMetadata() const noexcept
    {
        return true;
    }

    sema::ModuleLoadError InkMetaModuleProvider::toModuleLoadError(const MetaError& Error, std::string_view FallbackArtifactPath)
    {
        sema::ModuleLoadError Out;
        switch (Error.Kind)
        {
        case MetaErrorKind::ContainerCorrupted:
            Out.Kind = sema::ModuleLoadErrorKind::ContainerCorrupted;
            break;
        case MetaErrorKind::InvalidRecordPayload:
        case MetaErrorKind::CapacityExceeded:
            Out.Kind = sema::ModuleLoadErrorKind::InvalidRecordPayload;
            break;
        case MetaErrorKind::IncompatibleDependency:
            Out.Kind = sema::ModuleLoadErrorKind::IncompatibleDependency;
            break;
        case MetaErrorKind::Io:
            Out.Kind = sema::ModuleLoadErrorKind::Io;
            break;
        }
        Out.Message = Error.Message;
        Out.ArtifactPath = Error.ArtifactPath.empty() ? std::string(FallbackArtifactPath) : Error.ArtifactPath;
        Out.SectionKind = static_cast<std::uint16_t>(Error.Section);
        Out.RecordIndex = Error.RecordIndex;
        Out.ByteOffset = Error.ByteOffset;
        Out.NativeError = Error.NativeError;
        return Out;
    }

    std::expected<void, sema::ModuleLoadError> InkMetaModuleProvider::ensureModuleHeaderLoaded()
    {
        if (HeaderDecoded)
        {
            return {};
        }
        auto Rec = Store.container().readRecord(ModuleHeaderRef, MetaRecordKind::ModuleHeader);
        if (!Rec)
        {
            return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
        }
        LocalRef PathStrRef;
        bool IsConcrete = false;
        bool IsDir = false;
        LocalRef RootScope;
        bool HasRootMark = false;
        std::uint32_t RootMark = 0U;
        if (!Rec->readLocalRef(PathStrRef) || !Rec->readBool(IsConcrete) || !Rec->readBool(IsDir) || !Rec->readLocalRef(RootScope) || !Rec->readBool(HasRootMark))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed ModuleHeader", std::string(Store.artifactPath()), std::nullopt, {}, ModuleHeaderRef.SectionKind, ModuleHeaderRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        if (HasRootMark && !Rec->readULEB32(RootMark))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "truncated RootScopeMark", std::string(Store.artifactPath()), std::nullopt, {}, ModuleHeaderRef.SectionKind, ModuleHeaderRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        if (!RootScope.isNull())
        {
            RootScopeRef = RootScope;
        }

        auto ReadRefVec = [&](std::vector<LocalRef>& Dest) -> bool
        {
            std::uint32_t Count = 0U;
            if (!Rec->readBoundedCount(Count))
            {
                return false;
            }
            Dest.reserve(Count);
            for (std::uint32_t I = 0U; I < Count; ++I)
            {
                LocalRef R;
                if (!Rec->readLocalRef(R) || !R.isValid())
                {
                    return false;
                }
                Dest.push_back(R);
            }
            return true;
        };

        LocalRef ExtIdxRef;
        LocalRef DynInitRef;
        std::vector<LocalRef> SrcRefs;
        if (!ReadRefVec(ChildModuleRefs) || !ReadRefVec(ImportEdgeRefs) || !ReadRefVec(ExportBucketRefs) || !Rec->readLocalRef(ExtIdxRef) || !ReadRefVec(StartupHookRefs) || !Rec->readLocalRef(DynInitRef) || !ReadRefVec(SrcRefs) || !Rec->atEnd())
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed ModuleHeader vectors", std::string(Store.artifactPath()), std::nullopt, {}, ModuleHeaderRef.SectionKind, ModuleHeaderRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        if (!ExtIdxRef.isNull())
        {
            ExtensionIndexRef = ExtIdxRef;
        }
        HeaderDecoded = true;
        return {};
    }

    std::expected<void, sema::ModuleLoadError> InkMetaModuleProvider::ensureNameDirectoryLoaded()
    {
        if (NameDirectoryDecoded)
        {
            return {};
        }
        if (auto Status = ensureModuleHeaderLoaded(); !Status)
        {
            return Status;
        }
        NameDirectoryDecoded = true;
        auto Rollback = [&]()
        {
            NameDirectoryDecoded = false;
            ExportBucketRefsByName.clear();
            OrderedExportBucketNames.clear();
            HiddenDeclFlags.clear();
            ChildModulesBySegment.clear();
        };
        for (const LocalRef BucketRef : ExportBucketRefs)
        {
            auto Rec = Store.container().readRecord(BucketRef, MetaRecordKind::NameBucket);
            if (!Rec)
            {
                Rollback();
                return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
            }
            LocalRef ScopeRef;
            LocalRef NameStrRef;
            std::uint32_t CandCount = 0U;
            if (!Rec->readLocalRef(ScopeRef) || !Rec->readLocalRef(NameStrRef) || !Rec->readULEB32(CandCount))
            {
                Rollback();
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed NameBucket", std::string(Store.artifactPath()), std::nullopt, {}, BucketRef.SectionKind, BucketRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            auto NameStr = Store.readUtf8String(NameStrRef);
            if (!NameStr)
            {
                Rollback();
                return std::unexpected(toModuleLoadError(NameStr.error(), Store.artifactPath()));
            }
            const core::Name SymName = core::NamePool::instance().intern(*NameStr);
            for (std::uint32_t I = 0U; I < CandCount; ++I)
            {
                auto Ent = wire::readWireEntityRef(*Rec, Store.container(), Store.artifactPath(), BucketRef.SectionKind, BucketRef.RecordIndex);
                if (!Ent)
                {
                    Rollback();
                    return std::unexpected(toModuleLoadError(Ent.error(), Store.artifactPath()));
                }
            }
            std::uint8_t HiddenFlags = 0U;
            if (!Rec->readU8(HiddenFlags) || (HiddenFlags & ~0x03U) != 0U || !Rec->atEnd())
            {
                Rollback();
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed HiddenDeclPresenceFlags in NameBucket", std::string(Store.artifactPath()), std::nullopt, {}, BucketRef.SectionKind, BucketRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            ExportBucketRefsByName[SymName] = BucketRef;
            OrderedExportBucketNames.push_back(SymName);
            HiddenDeclFlags[SymName] = static_cast<sema::HiddenDeclPresence>(HiddenFlags);
        }

        // Index child modules by their trailing path segment.
        for (const LocalRef ChildRef : ChildModuleRefs)
        {
            auto CRec = Store.container().readRecord(ChildRef, MetaRecordKind::ModuleHeader);
            if (!CRec)
            {
                Rollback();
                return std::unexpected(toModuleLoadError(CRec.error(), Store.artifactPath()));
            }
            LocalRef CPathRef;
            if (!CRec->readLocalRef(CPathRef))
            {
                Rollback();
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed child ModuleHeader", std::string(Store.artifactPath()), std::nullopt, {}, ChildRef.SectionKind, ChildRef.RecordIndex, 0ULL}, Store.artifactPath()));
            }
            auto CPath = Store.readUtf8String(CPathRef);
            if (!CPath)
            {
                Rollback();
                return std::unexpected(toModuleLoadError(CPath.error(), Store.artifactPath()));
            }
            const std::size_t DotPos = CPath->rfind('.');
            const std::string_view Segment = (DotPos == std::string::npos) ? std::string_view(*CPath) : std::string_view(*CPath).substr(DotPos + 1U);
            if (const auto FoundMod = Session.findModuleByPath(*CPath))
            {
                ChildModulesBySegment[core::NamePool::instance().intern(Segment)] = *FoundMod;
            }
        }
        return {};
    }

    std::expected<void, sema::ModuleLoadError> InkMetaModuleProvider::ensureBucketResolved(core::Name SymbolName)
    {
        if (auto Status = ensureNameDirectoryLoaded(); !Status)
        {
            return Status;
        }
        if (ExportBuckets.contains(SymbolName))
        {
            return {};
        }
        const auto RefIt = ExportBucketRefsByName.find(SymbolName);
        if (RefIt == ExportBucketRefsByName.end())
        {
            return {};
        }
        const LocalRef BucketRef = RefIt->second;
        auto Rec = Store.container().readRecord(BucketRef, MetaRecordKind::NameBucket);
        if (!Rec)
        {
            return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
        }
        LocalRef ScopeRef;
        LocalRef NameStrRef;
        std::uint32_t CandCount = 0U;
        if (!Rec->readLocalRef(ScopeRef) || !Rec->readLocalRef(NameStrRef) || !Rec->readULEB32(CandCount))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed NameBucket", std::string(Store.artifactPath()), std::nullopt, {}, BucketRef.SectionKind, BucketRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        std::vector<hir::DefId> Resolved;
        Resolved.reserve(CandCount);
        for (std::uint32_t I = 0U; I < CandCount; ++I)
        {
            auto Ent = wire::readWireEntityRef(*Rec, Store.container(), Store.artifactPath(), BucketRef.SectionKind, BucketRef.RecordIndex);
            if (!Ent)
            {
                return std::unexpected(toModuleLoadError(Ent.error(), Store.artifactPath()));
            }
            auto Def = Store.resolveWireEntityRef(Session, *Ent);
            if (!Def)
            {
                return std::unexpected(toModuleLoadError(Def.error(), Store.artifactPath()));
            }
            Resolved.push_back(*Def);
        }
        std::uint8_t HiddenFlags = 0U;
        if (!Rec->readU8(HiddenFlags) || (HiddenFlags & ~0x03U) != 0U || !Rec->atEnd())
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed NameBucket tail", std::string(Store.artifactPath()), std::nullopt, {}, BucketRef.SectionKind, BucketRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        ExportBuckets.emplace(SymbolName, std::move(Resolved));
        return {};
    }

    std::expected<void, sema::ModuleLoadError> InkMetaModuleProvider::ensureAllExportBucketsLoaded()
    {
        if (AllExportsDecoded)
        {
            return {};
        }
        if (auto Status = ensureNameDirectoryLoaded(); !Status)
        {
            return Status;
        }
        std::vector<hir::DefId> Combined;
        for (const core::Name SymName : OrderedExportBucketNames)
        {
            if (auto Status = ensureBucketResolved(SymName); !Status)
            {
                return Status;
            }
            if (const auto It = ExportBuckets.find(SymName); It != ExportBuckets.end())
            {
                Combined.insert(Combined.end(), It->second.begin(), It->second.end());
            }
        }
        AllExportedList = std::move(Combined);
        AllExportsDecoded = true;
        return {};
    }

    std::expected<void, sema::ModuleLoadError> InkMetaModuleProvider::ensureRootScopeNamespaceLoaded()
    {
        if (RootNamespaceDecoded)
        {
            return {};
        }
        if (auto Status = ensureNameDirectoryLoaded(); !Status)
        {
            return Status;
        }
        if (!RootScopeRef)
        {
            RootNamespaceDecoded = true;
            return {};
        }
        auto Rec = Store.container().readRecord(*RootScopeRef, MetaRecordKind::LexicalScope);
        if (!Rec)
        {
            return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
        }
        LocalRef ParentRef;
        LocalRef OwnerModRef;
        std::string ScopeKindStr;
        bool HasOwnerDecl = false;
        if (!Rec->readLocalRef(ParentRef) || !Rec->readLocalRef(OwnerModRef) || !Rec->readFramedString(ScopeKindStr) || !Rec->readBool(HasOwnerDecl))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed LexicalScope", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        if (HasOwnerDecl)
        {
            auto Ignored = wire::readWireEntityRef(*Rec, Store.container(), Store.artifactPath(), RootScopeRef->SectionKind, RootScopeRef->RecordIndex);
            if (!Ignored)
            {
                return std::unexpected(toModuleLoadError(Ignored.error(), Store.artifactPath()));
            }
        }
        bool B1 = false;
        bool B2 = false;
        bool B3 = false;
        bool B4 = false;
        bool B5 = false;
        bool B6 = false;
        LocalRef SelfTypeRef;
        std::uint32_t CurOrder = 0U;
        bool HasSegMark = false;
        if (!Rec->readBool(B1) || !Rec->readBool(B2) || !Rec->readBool(B3) || !Rec->readBool(B4) || !Rec->readBool(B5) || !Rec->readBool(B6) || !Rec->readLocalRef(SelfTypeRef) || !Rec->readULEB32(CurOrder) || !Rec->readBool(HasSegMark))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed LexicalScope flags", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        if (HasSegMark)
        {
            std::array<std::uint8_t, 16> IgnUuid{};
            std::uint32_t IgnMark = 0U;
            if (!Rec->readUuid(IgnUuid) || !Rec->readULEB32(IgnMark))
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "truncated CurrentSegmentScopeMark", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
        }
        std::uint32_t AliasCount = 0U;
        if (!Rec->readULEB32(AliasCount))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed ImportedAliases", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        for (std::uint32_t I = 0U; I < AliasCount; ++I)
        {
            LocalRef AliasStrRef;
            LocalRef TargetModRef;
            LocalRef OrigRef;
            if (!Rec->readLocalRef(AliasStrRef) || !Rec->readLocalRef(TargetModRef) || !Rec->readLocalRef(OrigRef))
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed ImportedAlias entry", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            auto AliasStr = Store.readUtf8String(AliasStrRef);
            auto TargetModStr = Store.readUtf8String(TargetModRef);
            if (AliasStr && TargetModStr)
            {
                if (const auto Found = Session.findModuleByPath(*TargetModStr))
                {
                    const core::Name AliasName = core::NamePool::instance().intern(*AliasStr);
                    ImportedModuleAliasesCache[AliasName] = *Found;
                    (void)Session.nameResolver().bindModuleAlias(AssignedModuleId, AliasName, *Found, {}, {});
                }
            }
        }
        std::uint32_t NsCount = 0U;
        if (!Rec->readBoundedCount(NsCount))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed NamespaceTreeNodes", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        struct DecodedNsNode
        {
                core::Name Segment = core::NAME_None;
                std::optional<std::uint32_t> ParentIdx;
                std::optional<sema::ModuleId> TargetMod;
                bool IsAlias = false;
        };
        std::vector<DecodedNsNode> NsNodes;
        NsNodes.reserve(NsCount);
        for (std::uint32_t I = 0U; I < NsCount; ++I)
        {
            LocalRef SegRef;
            bool HasParent = false;
            std::uint32_t ParIdx = 0U;
            LocalRef TargetModRef;
            bool IsAlias = false;
            LocalRef OrigRef;
            if (!Rec->readLocalRef(SegRef) || !Rec->readBool(HasParent) || (HasParent && !Rec->readULEB32(ParIdx)) || !Rec->readLocalRef(TargetModRef) || !Rec->readBool(IsAlias) || !Rec->readLocalRef(OrigRef))
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed NamespaceTreeNode entry", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            DecodedNsNode Node;
            if (!SegRef.isNull())
            {
                if (auto SegStr = Store.readUtf8String(SegRef))
                {
                    Node.Segment = core::NamePool::instance().intern(*SegStr);
                }
            }
            if (HasParent)
            {
                Node.ParentIdx = ParIdx;
            }
            if (!TargetModRef.isNull())
            {
                if (auto TPath = Store.readUtf8String(TargetModRef))
                {
                    Node.TargetMod = Session.findModuleByPath(*TPath);
                }
            }
            Node.IsAlias = IsAlias;
            NsNodes.push_back(Node);
        }
        // Explicit 3-state cycle and bounds verification on NamespaceTreeNodes parent edges.
        std::vector<std::uint8_t> NsVisitState(NsNodes.size(), 0U);
        for (std::size_t I = 0U; I < NsNodes.size(); ++I)
        {
            if (NsVisitState[I] == 2U)
            {
                continue;
            }
            std::vector<std::size_t> Chain;
            std::optional<std::uint32_t> Cur = static_cast<std::uint32_t>(I);
            while (Cur.has_value())
            {
                if (*Cur >= NsNodes.size())
                {
                    return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "NamespaceTreeNode parent index out of range", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
                }
                if (NsVisitState[*Cur] == 1U)
                {
                    return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "cyclic NamespaceTreeNode parent chain in LexicalScope", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
                }
                if (NsVisitState[*Cur] == 2U)
                {
                    break;
                }
                NsVisitState[*Cur] = 1U;
                Chain.push_back(*Cur);
                Cur = NsNodes[*Cur].ParentIdx;
            }
            for (const std::size_t NodeIdx : Chain)
            {
                NsVisitState[NodeIdx] = 2U;
            }
        }
        for (std::size_t I = 0U; I < NsNodes.size(); ++I)
        {
            if (!NsNodes[I].TargetMod || NsNodes[I].Segment == core::NAME_None)
            {
                continue;
            }
            if (NsNodes[I].IsAlias && !NsNodes[I].ParentIdx)
            {
                (void)Session.nameResolver().bindModuleAlias(AssignedModuleId, NsNodes[I].Segment, *NsNodes[I].TargetMod, {}, {});
                continue;
            }
            std::vector<core::Name> PathSegs;
            std::optional<std::uint32_t> Cur = static_cast<std::uint32_t>(I);
            while (Cur)
            {
                PathSegs.push_back(NsNodes[*Cur].Segment);
                Cur = NsNodes[*Cur].ParentIdx;
            }
            std::reverse(PathSegs.begin(), PathSegs.end());
            if (!PathSegs.empty())
            {
                (void)Session.nameResolver().bindNamespacePath(AssignedModuleId, PathSegs, *NsNodes[I].TargetMod, {}, {});
            }
        }
        std::uint32_t SymCount = 0U;
        if (!Rec->readULEB32(SymCount))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed SymbolEntries", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        for (std::uint32_t I = 0U; I < SymCount; ++I)
        {
            LocalRef NRef;
            if (!Rec->readLocalRef(NRef))
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed SymbolEntry name", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            auto Ent = wire::readWireEntityRef(*Rec, Store.container(), Store.artifactPath(), RootScopeRef->SectionKind, RootScopeRef->RecordIndex);
            std::uint32_t VisOrder = 0U;
            LocalRef HygRef;
            std::uint8_t BindFlags = 0U;
            if (!Ent || !Rec->readULEB32(VisOrder) || !Rec->readLocalRef(HygRef) || !Rec->readU8(BindFlags))
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed SymbolEntry body", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            if ((BindFlags & ~0x1FU) != 0U)
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "invalid reserved bits in LexicalScope SymbolEntry flags", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            auto NStr = Store.readUtf8String(NRef);
            auto Def = Store.resolveWireEntityRef(Session, *Ent);
            if (!NStr || !Def)
            {
                return std::unexpected(toModuleLoadError(!NStr ? NStr.error() : Def.error(), Store.artifactPath()));
            }
            RootScopeSymbols[core::NamePool::instance().intern(*NStr)].push_back(*Def);
        }
        if (!Rec->atEnd())
        {
            std::uint32_t PendingCount = 0U;
            if (!Rec->readULEB32(PendingCount))
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed PendingExpansionRefs in LexicalScope", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            for (std::uint32_t I = 0U; I < PendingCount; ++I)
            {
                LocalRef PendingRef;
                if (!Rec->readLocalRef(PendingRef) || !PendingRef.isValid())
                {
                    return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "invalid PendingExpansionRef in LexicalScope", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
                }
            }
            if (!Rec->atEnd())
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "trailing bytes in LexicalScope", std::string(Store.artifactPath()), std::nullopt, {}, RootScopeRef->SectionKind, RootScopeRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
        }

        RootNamespaceDecoded = true;
        return {};
    }

    std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> InkMetaModuleProvider::lookupExportedDecls(core::Name SymbolName)
    {
        if (auto Status = ensureBucketResolved(SymbolName); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        const auto It = ExportBuckets.find(SymbolName);
        return It != ExportBuckets.end() ? It->second : std::vector<hir::DefId>{};
    }

    std::expected<sema::ModuleRootLookupResult, sema::ModuleLoadError> InkMetaModuleProvider::lookupInModuleRootScope(core::Name SymbolName, sema::ModuleRootLookupMode Mode)
    {
        if (auto Status = ensureRootScopeNamespaceLoaded(); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        sema::ModuleRootLookupResult Result;
        if (const auto It = RootScopeSymbols.find(SymbolName); It != RootScopeSymbols.end())
        {
            Result.Decls = It->second;
        }
        else
        {
            if (auto BStatus = ensureBucketResolved(SymbolName); !BStatus)
            {
                return std::unexpected(std::move(BStatus.error()));
            }
            if (const auto ExpIt = ExportBuckets.find(SymbolName); ExpIt != ExportBuckets.end())
            {
                Result.Decls = ExpIt->second;
            }
        }
        if (Mode == sema::ModuleRootLookupMode::Lexical)
        {
            if (const auto AliasIt = ImportedModuleAliasesCache.find(SymbolName); AliasIt != ImportedModuleAliasesCache.end())
            {
                Result.AliasTargetModule = AliasIt->second;
            }
        }
        return Result;
    }

    std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> InkMetaModuleProvider::allExportedDecls()
    {
        if (auto Status = ensureAllExportBucketsLoaded(); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        return AllExportedList;
    }

    std::expected<sema::HiddenDeclPresence, sema::ModuleLoadError> InkMetaModuleProvider::probeHiddenDeclPresence(core::Name SymbolName)
    {
        if (auto Status = ensureNameDirectoryLoaded(); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        const auto It = HiddenDeclFlags.find(SymbolName);
        return It != HiddenDeclFlags.end() ? It->second : sema::HiddenDeclPresence::None;
    }

    std::expected<std::optional<sema::ModuleId>, sema::ModuleLoadError> InkMetaModuleProvider::probeChildModule(core::Name Segment)
    {
        if (auto Status = ensureNameDirectoryLoaded(); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        const auto It = ChildModulesBySegment.find(Segment);
        return It != ChildModulesBySegment.end() ? std::optional<sema::ModuleId>{It->second} : std::nullopt;
    }

    std::expected<std::vector<hir::DefId>, sema::ModuleLoadError> InkMetaModuleProvider::ownedPublicExtensions()
    {
        if (auto Status = ensureModuleHeaderLoaded(); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        if (!ExtensionIndexRef)
        {
            return std::vector<hir::DefId>{};
        }
        auto Rec = Store.container().readRecord(*ExtensionIndexRef, MetaRecordKind::ModuleExtensionIndex);
        if (!Rec)
        {
            return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
        }
        LocalRef ModRef;
        std::uint32_t Count = 0U;
        if (!Rec->readLocalRef(ModRef) || !Rec->readBoundedCount(Count))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed ModuleExtensionIndex", std::string(Store.artifactPath()), std::nullopt, {}, ExtensionIndexRef->SectionKind, ExtensionIndexRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        std::vector<hir::DefId> Out;
        Out.reserve(Count);
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            auto Ent = wire::readWireEntityRef(*Rec, Store.container(), Store.artifactPath(), ExtensionIndexRef->SectionKind, ExtensionIndexRef->RecordIndex);
            if (!Ent)
            {
                return std::unexpected(toModuleLoadError(Ent.error(), Store.artifactPath()));
            }
            auto Def = Store.resolveWireEntityRef(Session, *Ent);
            if (!Def)
            {
                return std::unexpected(toModuleLoadError(Def.error(), Store.artifactPath()));
            }
            Out.push_back(*Def);
        }
        if (!Rec->atEnd())
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "trailing bytes in ModuleExtensionIndex", std::string(Store.artifactPath()), std::nullopt, {}, ExtensionIndexRef->SectionKind, ExtensionIndexRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        return Out;
    }

    std::expected<std::vector<sema::ModuleImportEdgeSummary>, sema::ModuleLoadError> InkMetaModuleProvider::moduleImportEdges()
    {
        if (auto Status = ensureModuleHeaderLoaded(); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        std::vector<sema::ModuleImportEdgeSummary> Out;
        for (const LocalRef EdgeRef : ImportEdgeRefs)
        {
            auto Rec = Store.container().readRecord(EdgeRef, MetaRecordKind::ModuleImportEdge);
            if (!Rec)
            {
                return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
            }
            LocalRef TargetStrRef;
            std::string KindStr;
            LocalRef OrigRef;
            if (!Rec->readLocalRef(TargetStrRef) || !Rec->readFramedString(KindStr) || !Rec->readLocalRef(OrigRef) || !Rec->atEnd())
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed ModuleImportEdge", std::string(Store.artifactPath()), std::nullopt, {}, EdgeRef.SectionKind, EdgeRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            auto TargetPath = Store.readUtf8String(TargetStrRef);
            if (!TargetPath)
            {
                return std::unexpected(toModuleLoadError(TargetPath.error(), Store.artifactPath()));
            }
            const auto Kind = wire::parseModuleDepKind(KindStr);
            if (!Kind)
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "unknown ModuleDepKind '" + KindStr + "' in ModuleImportEdge", std::string(Store.artifactPath()), std::nullopt, {}, EdgeRef.SectionKind, EdgeRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            if (const auto TargetMod = Session.findModuleByPath(*TargetPath))
            {
                Out.push_back({*TargetMod, *Kind == sema::ModuleDepKind::DisambiguationProbe});
            }
        }
        return Out;
    }

    std::expected<std::optional<sema::GlobalAllocatorRef>, sema::ModuleLoadError> InkMetaModuleProvider::globalAllocator()
    {
        const auto& Manifest = Store.manifest();
        if (!Manifest.GlobalAllocatorModuleRef || *Manifest.GlobalAllocatorModuleRef != ModuleHeaderRef || !Manifest.GlobalAllocatorDecl)
        {
            return std::nullopt;
        }
        auto Def = Store.resolveWireEntityRef(Session, *Manifest.GlobalAllocatorDecl);
        if (!Def)
        {
            return std::unexpected(toModuleLoadError(Def.error(), Store.artifactPath()));
        }
        const hir::MonomorphKey* Inst = nullptr;
        if (Manifest.GlobalAllocatorInstanceRef)
        {
            auto IRes = Store.decodeOrGetMonomorphKey(Session, *Manifest.GlobalAllocatorInstanceRef);
            if (!IRes)
            {
                return std::unexpected(toModuleLoadError(IRes.error(), Store.artifactPath()));
            }
            Inst = *IRes;
        }
        return sema::GlobalAllocatorRef{*Def, Inst};
    }

    std::expected<std::vector<hir::HirInitHookEntry>, sema::ModuleLoadError> InkMetaModuleProvider::startupInitHooks()
    {
        if (auto Status = ensureModuleHeaderLoaded(); !Status)
        {
            return std::unexpected(std::move(Status.error()));
        }
        std::vector<hir::HirInitHookEntry> Out;
        for (const LocalRef HookRef : StartupHookRefs)
        {
            auto Rec = Store.container().readRecord(HookRef, MetaRecordKind::StartupInitHook);
            if (!Rec)
            {
                return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
            }
            LocalRef ModStrRef;
            if (!Rec->readLocalRef(ModStrRef))
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed StartupInitHook", std::string(Store.artifactPath()), std::nullopt, {}, HookRef.SectionKind, HookRef.RecordIndex, 0ULL}, Store.artifactPath()));
            }
            auto HookEnt = wire::readWireEntityRef(*Rec, Store.container(), Store.artifactPath(), HookRef.SectionKind, HookRef.RecordIndex);
            LocalRef SymStrRef;
            std::int64_t Prio = 0;
            std::uint32_t Order = 0U;
            if (!HookEnt || !Rec->readLocalRef(SymStrRef) || !Rec->readSLEB128(Prio) || !Rec->readULEB32(Order) || !Rec->atEnd())
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed StartupInitHook fields", std::string(Store.artifactPath()), std::nullopt, {}, HookRef.SectionKind, HookRef.RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            auto HookDef = Store.resolveWireEntityRef(Session, *HookEnt);
            if (!HookDef)
            {
                return std::unexpected(toModuleLoadError(HookDef.error(), Store.artifactPath()));
            }
            Out.push_back({*HookDef, AssignedModuleId.Index, Prio, Order});
        }
        return Out;
    }

    std::expected<const sema::SemDeclHeader*, sema::ModuleLoadError> InkMetaModuleProvider::loadDeclHeader(hir::DefId Def)
    {
        if (const auto* Loaded = Session.findLoadedDeclHeader(Def))
        {
            return Loaded;
        }
        const auto Local = Store.findLocalDeclRef(Def);
        if (!Local)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetDeclHeader(Session, *Local, Def);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const sema::InstantiatedDeclAttrs*, sema::ModuleLoadError> InkMetaModuleProvider::loadInstantiatedAttrs(hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        auto Res = Store.decodeOrGetInstantiatedAttrs(Session, Def, Instance);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const sema::SemFunctionDetail*, sema::ModuleLoadError> InkMetaModuleProvider::loadFunctionDetail(hir::DefId FuncDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Cached = Session.findFunctionDetail(FuncDef, Instance))
        {
            return Cached;
        }
        const auto Local = Store.findLocalDeclRef(FuncDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto DetailRef = Store.findDeclDetailRef(*Local);
        if (!DetailRef)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetFunctionDetail(Session, *DetailRef, FuncDef, Instance);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const sema::SemVarDetail*, sema::ModuleLoadError> InkMetaModuleProvider::loadVarDetail(hir::DefId VarDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Cached = Session.findVarDetail(VarDef, Instance))
        {
            return Cached;
        }
        const auto Local = Store.findLocalDeclRef(VarDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto DetailRef = Store.findDeclDetailRef(*Local);
        if (!DetailRef)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetVarDetail(Session, *DetailRef, VarDef, Instance);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const sema::SemTypeAliasDetail*, sema::ModuleLoadError> InkMetaModuleProvider::loadTypeAliasDetail(hir::DefId AliasDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Cached = Session.findTypeAliasDetail(AliasDef, Instance))
        {
            return Cached;
        }
        const auto Local = Store.findLocalDeclRef(AliasDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto DetailRef = Store.findDeclDetailRef(*Local);
        if (!DetailRef)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetTypeAliasDetail(Session, *DetailRef, AliasDef, Instance);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const sema::SemEnumVariantDetail*, sema::ModuleLoadError> InkMetaModuleProvider::loadEnumVariantDetail(hir::DefId VariantDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Cached = Session.findEnumVariantDetail(VariantDef, Instance))
        {
            return Cached;
        }
        const auto Local = Store.findLocalDeclRef(VariantDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto DetailRef = Store.findDeclDetailRef(*Local);
        if (!DetailRef)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetEnumVariantDetail(Session, *DetailRef, VariantDef, Instance);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const hir::NominalTypeInfo*, sema::ModuleLoadError> InkMetaModuleProvider::loadNominalTypeInfo(hir::TypeId Type)
    {
        if (const auto* Cached = Session.layoutTable().findNominalInfo(Type))
        {
            return Cached;
        }
        const auto& Entry = Session.typeTable().get(Type);
        const auto Local = Store.findLocalDeclRef(Entry.NominalDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto DetailRef = Store.findDeclDetailRef(*Local);
        if (!DetailRef)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetNominalTypeInfo(Session, Type, *DetailRef);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const hir::TypeLayout*, sema::ModuleLoadError> InkMetaModuleProvider::loadTypeLayout(hir::TypeId Type)
    {
        if (const auto* Cached = Session.findComputedLayout(Type))
        {
            return Cached;
        }
        auto Res = Store.decodeOrGetLayoutForType(Session, Type);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const hir::VTableLayout*, sema::ModuleLoadError> InkMetaModuleProvider::loadClassVTable(hir::TypeId ClassType)
    {
        if (const auto* Cached = Session.layoutTable().findClassVTable(ClassType))
        {
            return Cached;
        }
        auto Res = Store.decodeOrGetClassVTableForType(Session, ClassType);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const hir::InterfaceTableLayout*, sema::ModuleLoadError> InkMetaModuleProvider::loadInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType)
    {
        if (const auto* Cached = Session.layoutTable().findInterfaceTable(ImplType, InterfaceType))
        {
            return Cached;
        }
        auto Res = Store.decodeOrGetInterfaceTableForType(Session, ImplType, InterfaceType);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const sema::ValidatedExtend*, sema::ModuleLoadError> InkMetaModuleProvider::loadExtendDetail(hir::DefId ExtendDef)
    {
        if (const auto* Cached = Session.findValidatedExtend(ExtendDef))
        {
            return Cached;
        }
        const auto Local = Store.findLocalDeclRef(ExtendDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto DetailRef = Store.findDeclDetailRef(*Local);
        if (!DetailRef)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetExtendDetail(Session, *DetailRef, ExtendDef);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const sema::ExpandedContainer*, sema::ModuleLoadError> InkMetaModuleProvider::loadDeclShape(hir::DefId TargetDef, const hir::MonomorphKey* Instance)
    {
        if (const auto* Cached = Session.findExpandedContainer(TargetDef, Instance))
        {
            return Cached;
        }
        auto Res = Store.decodeOrGetDeclShape(Session, TargetDef, Instance);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const sema::TemplateSkeleton*, sema::ModuleLoadError> InkMetaModuleProvider::loadTemplateSkeleton(hir::DefId TemplateDef)
    {
        if (const auto* Cached = Session.findTemplateSkeleton(TemplateDef))
        {
            return Cached;
        }
        const auto Local = Store.findLocalDeclRef(TemplateDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto TplRef = Store.findDeclTemplateRef(*Local);
        if (!TplRef)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetTemplateSkeleton(Session, *TplRef, TemplateDef);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const hir::HirFuncBody*, sema::ModuleLoadError> InkMetaModuleProvider::loadEvaluatableBody(const sema::BodyLookupKey& Key)
    {
        if (const auto* Cached = Session.findLoweredBody(Key))
        {
            return Cached;
        }
        const auto Local = Store.findLocalDeclRef(Key.OwnerDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto DetailRef = Store.findDeclDetailRef(*Local);
        if (!DetailRef)
        {
            return nullptr;
        }
        auto Kind = Store.container().recordKind(*DetailRef);
        if (!Kind)
        {
            return std::unexpected(toModuleLoadError(Kind.error(), Store.artifactPath()));
        }
        if (*Kind == MetaRecordKind::DecoratorDefRecord)
        {
            auto Rec = Store.container().readRecord(*DetailRef, MetaRecordKind::DecoratorDefRecord);
            if (!Rec)
            {
                return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
            }
            auto OwnerEnt = wire::readWireEntityRef(*Rec, Store.container(), Store.artifactPath(), DetailRef->SectionKind, DetailRef->RecordIndex);
            std::string RoleStr;
            bool IsTpl = false;
            std::uint64_t M0 = 0ULL;
            std::uint64_t M1 = 0ULL;
            std::uint64_t M2 = 0ULL;
            LocalRef TplRef;
            LocalRef FirstRef;
            LocalRef RetRef;
            LocalRef SigRef;
            LocalRef EvalBodyRef;
            if (!OwnerEnt || !Rec->readFramedString(RoleStr) || !Rec->readBool(IsTpl) || !Rec->readU64LE(M0) || !Rec->readU64LE(M1) || !Rec->readU64LE(M2) || !Rec->readLocalRef(TplRef) || !Rec->readLocalRef(FirstRef) || !Rec->readLocalRef(RetRef) || !Rec->readLocalRef(SigRef) || !Rec->readLocalRef(EvalBodyRef))
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed DecoratorDefRecord while locating EvalBodyRef", std::string(Store.artifactPath()), std::nullopt, {}, DetailRef->SectionKind, DetailRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            if (EvalBodyRef.isNull())
            {
                return nullptr;
            }
            auto Body = Store.decodeOrGetHirEvalBody(Session, EvalBodyRef, Key);
            if (!Body)
            {
                return std::unexpected(toModuleLoadError(Body.error(), Store.artifactPath()));
            }
            return *Body;
        }
        if (*Kind == MetaRecordKind::VarDetail && Key.SynthTag == hir::SynthLifecycleTag::DynamicGlobalInit)
        {
            auto Rec = Store.container().readRecord(*DetailRef, MetaRecordKind::VarDetail);
            if (!Rec)
            {
                return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
            }
            LocalRef TypeRef;
            LocalRef TypeSynRef;
            bool HasFieldOrd = false;
            std::uint32_t FieldOrd = 0U;
            std::uint64_t ExplicitAlign = 0ULL;
            bool B1 = false;
            bool B2 = false;
            bool B3 = false;
            bool B4 = false;
            bool B5 = false;
            bool B6 = false;
            bool HasInitKind = false;
            std::string InitKindStr;
            bool HasExitDtor = false;
            bool NeedsExitDtor = false;
            LocalRef R1;
            LocalRef R2;
            LocalRef R3;
            LocalRef R4;
            LocalRef R5;
            LocalRef DynBodyRef;
            if (!Rec->readLocalRef(TypeRef) || !Rec->readLocalRef(TypeSynRef) || !Rec->readBool(HasFieldOrd) || (HasFieldOrd && !Rec->readULEB32(FieldOrd)) || !Rec->readULEB128(ExplicitAlign) || !Rec->readBool(B1) || !Rec->readBool(B2) || !Rec->readBool(B3) || !Rec->readBool(B4) || !Rec->readBool(B5) || !Rec->readBool(B6) || !Rec->readBool(HasInitKind) || (HasInitKind && !Rec->readFramedString(InitKindStr)) || !Rec->readBool(HasExitDtor) || (HasExitDtor && !Rec->readBool(NeedsExitDtor)) || !Rec->readLocalRef(R1) || !Rec->readLocalRef(R2) || !Rec->readLocalRef(R3) || !Rec->readLocalRef(R4) || !Rec->readLocalRef(R5) || !Rec->readLocalRef(DynBodyRef) || !Rec->atEnd())
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed VarDetail while locating DynamicInitBodyRef", std::string(Store.artifactPath()), std::nullopt, {}, DetailRef->SectionKind, DetailRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            if (DynBodyRef.isNull())
            {
                return nullptr;
            }
            auto Body = Store.decodeOrGetHirEvalBody(Session, DynBodyRef, Key);
            if (!Body)
            {
                return std::unexpected(toModuleLoadError(Body.error(), Store.artifactPath()));
            }
            return *Body;
        }
        if (*Kind != MetaRecordKind::FunctionDetail)
        {
            return nullptr;
        }
        auto Rec = Store.container().readRecord(*DetailRef, MetaRecordKind::FunctionDetail);
        if (!Rec)
        {
            return std::unexpected(toModuleLoadError(Rec.error(), Store.artifactPath()));
        }
        LocalRef SigRef;
        LocalRef Ign1;
        LocalRef Ign2;
        bool B1 = false;
        bool B2 = false;
        bool B3 = false;
        bool B4 = false;
        bool B5 = false;
        bool B6 = false;
        bool B7 = false;
        bool B8 = false;
        std::uint32_t Depth = 0U;
        std::string SynthStr;
        LocalRef EvalBodyRef;
        bool HasWrapOrig = false;
        if (!Rec->readLocalRef(SigRef) || !Rec->readLocalRef(Ign1) || !Rec->readLocalRef(Ign2) || !Rec->readBool(B1) || !Rec->readBool(B2) || !Rec->readBool(B3) || !Rec->readBool(B4) || !Rec->readBool(B5) || !Rec->readBool(B6) || !Rec->readBool(B7) || !Rec->readBool(B8) || !Rec->readULEB32(Depth) || !Rec->readFramedString(SynthStr) || !Rec->readLocalRef(EvalBodyRef) || !Rec->readBool(HasWrapOrig))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed FunctionDetail while locating EvalBodyRef", std::string(Store.artifactPath()), std::nullopt, {}, DetailRef->SectionKind, DetailRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        const auto RecSynth = wire::parseSynthLifecycleTagWire(SynthStr);
        if (!RecSynth)
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "unknown SynthLifecycleTag in FunctionDetail", std::string(Store.artifactPath()), std::nullopt, {}, DetailRef->SectionKind, DetailRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        if (HasWrapOrig)
        {
            auto WEnt = wire::readWireEntityRef(*Rec, Store.container(), Store.artifactPath(), DetailRef->SectionKind, DetailRef->RecordIndex);
            if (!WEnt)
            {
                return std::unexpected(toModuleLoadError(WEnt.error(), Store.artifactPath()));
            }
        }
        std::uint32_t NestedCount = 0U;
        if (!Rec->readULEB32(NestedCount))
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed NestedLocalEvalBodyRefs count", std::string(Store.artifactPath()), std::nullopt, {}, DetailRef->SectionKind, DetailRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        LocalRef MatchedBodyRef = LocalRef::null();
        if (Key.InstanceKey == nullptr && Key.WrapLayerDepth == Depth && Key.SynthTag == *RecSynth && !EvalBodyRef.isNull())
        {
            MatchedBodyRef = EvalBodyRef;
        }
        for (std::uint32_t I = 0U; I < NestedCount; ++I)
        {
            auto NEnt = wire::readWireEntityRef(*Rec, Store.container(), Store.artifactPath(), DetailRef->SectionKind, DetailRef->RecordIndex);
            LocalRef NInst;
            std::uint32_t NDepth = 0U;
            std::string NSynthStr;
            LocalRef NBody;
            if (!NEnt || !Rec->readLocalRef(NInst) || !NInst.isWellFormed() || !Rec->readULEB32(NDepth) || !Rec->readFramedString(NSynthStr) || !Rec->readLocalRef(NBody) || !NBody.isWellFormed())
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "malformed NestedLocalEvalBodyRef", std::string(Store.artifactPath()), std::nullopt, {}, DetailRef->SectionKind, DetailRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            const auto NSynth = wire::parseSynthLifecycleTagWire(NSynthStr);
            if (!NSynth)
            {
                return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "unknown NestedLocalEvalBodyRef SynthLifecycleTag", std::string(Store.artifactPath()), std::nullopt, {}, DetailRef->SectionKind, DetailRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
            }
            if (MatchedBodyRef.isNull() && NDepth == Key.WrapLayerDepth && *NSynth == Key.SynthTag && !NBody.isNull())
            {
                auto NDef = Store.resolveWireEntityRef(Session, *NEnt);
                if (!NDef)
                {
                    return std::unexpected(toModuleLoadError(NDef.error(), Store.artifactPath()));
                }
                const hir::MonomorphKey* NInstPtr = nullptr;
                if (!NInst.isNull())
                {
                    auto IRes = Store.decodeOrGetMonomorphKey(Session, NInst);
                    if (!IRes)
                    {
                        return std::unexpected(toModuleLoadError(IRes.error(), Store.artifactPath()));
                    }
                    NInstPtr = *IRes;
                }
                if (*NDef == Key.OwnerDef && NInstPtr == Key.InstanceKey)
                {
                    MatchedBodyRef = NBody;
                }
            }
        }
        if (!Rec->atEnd())
        {
            return std::unexpected(toModuleLoadError({MetaErrorKind::InvalidRecordPayload, "trailing bytes in FunctionDetail", std::string(Store.artifactPath()), std::nullopt, {}, DetailRef->SectionKind, DetailRef->RecordIndex, Rec->cursor()}, Store.artifactPath()));
        }
        if (MatchedBodyRef.isNull())
        {
            return nullptr;
        }
        auto Body = Store.decodeOrGetHirEvalBody(Session, MatchedBodyRef, Key);
        if (!Body)
        {
            return std::unexpected(toModuleLoadError(Body.error(), Store.artifactPath()));
        }
        return *Body;
    }

    std::expected<std::optional<hir::ConstValId>, sema::ModuleLoadError> InkMetaModuleProvider::loadMaterializedGlobalInit(hir::DefId GlobalDef, const hir::MonomorphKey* HostInstance)
    {
        if (const auto Cached = Session.findMaterializedGlobalInit(GlobalDef, HostInstance))
        {
            return Cached;
        }
        if (auto Var = loadVarDetail(GlobalDef, HostInstance); !Var)
        {
            return std::unexpected(std::move(Var.error()));
        }
        return Session.findMaterializedGlobalInit(GlobalDef, HostInstance);
    }

    std::expected<std::optional<hir::ConstValId>, sema::ModuleLoadError> InkMetaModuleProvider::loadComptimeConstVal(hir::DefId ConstDef, const hir::MonomorphKey* HostInstance)
    {
        if (const auto Cached = Session.findComptimeConstVal(ConstDef, HostInstance))
        {
            return Cached;
        }
        if (auto Var = loadVarDetail(ConstDef, HostInstance); !Var)
        {
            return std::unexpected(std::move(Var.error()));
        }
        return Session.findComptimeConstVal(ConstDef, HostInstance);
    }

    std::expected<const sema::AttributeDef*, sema::ModuleLoadError> InkMetaModuleProvider::loadAttributeDef(hir::DefId AttrDef)
    {
        if (const auto* Cached = Session.findAttributeDef(AttrDef))
        {
            return Cached;
        }
        const auto Local = Store.findLocalDeclRef(AttrDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto DetailRef = Store.findDeclDetailRef(*Local);
        if (!DetailRef)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetAttributeDef(Session, *DetailRef);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<const sema::DecoratorDef*, sema::ModuleLoadError> InkMetaModuleProvider::loadDecoratorDef(hir::DefId DecDef)
    {
        if (const auto* Cached = Session.findDecoratorDef(DecDef))
        {
            return Cached;
        }
        const auto Local = Store.findLocalDeclRef(DecDef);
        if (!Local)
        {
            return nullptr;
        }
        const auto DetailRef = Store.findDeclDetailRef(*Local);
        if (!DetailRef)
        {
            return nullptr;
        }
        auto Res = Store.decodeOrGetDecoratorDef(Session, *DetailRef);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }

    std::expected<bool, sema::ModuleLoadError> InkMetaModuleProvider::hydrateWellKnownItems(sema::WellKnownItems& OutItems)
    {
        auto Res = Store.hydrateWellKnownItems(Session, OutItems);
        if (!Res)
        {
            return std::unexpected(toModuleLoadError(Res.error(), Store.artifactPath()));
        }
        return *Res;
    }
} // namespace ink::inkmeta
