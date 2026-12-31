#include "ink/inkmeta/package_metadata_store.h"

#include "package_store_error.h"
#include "wire_codec.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <tuple>

namespace ink::inkmeta
{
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
        if (!Rec->readLocalRef(ModStrRef) || !Rec->readU64LE(LintMask) || !Rec->readFramedString(RootKindStr) || !Rec->readULEB32(RootOrd) || !Rec->readBoundedCount(NodeCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StandaloneSyntaxExpr header", ExprRecordRef.SectionKind, ExprRecordRef.RecordIndex));
        }
        if ((LintMask & ~Session.allActiveLintBitsMask()) != 0ULL)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unallocated lint mask bits in StandaloneSyntaxExpr", ExprRecordRef.SectionKind, ExprRecordRef.RecordIndex));
        }
        if (RootKindStr != "Expr")
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "expected RootKind 'Expr' in StandaloneSyntaxExpr", ExprRecordRef.SectionKind, ExprRecordRef.RecordIndex));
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
            auto DecodedOrig = readTokenOriginRecord(R, "StandaloneSyntaxExpr");
            if (!DecodedOrig)
            {
                return std::unexpected(std::move(DecodedOrig.error()));
            }
            frontend::ast::TokenOrigin Orig;
            if (!DecodedOrig->SrcFileRef.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, DecodedOrig->SrcFileRef);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Orig.Source = *SrcId;
            }
            Orig.Span = DecodedOrig->Span;
            Orig.PrePruneOrdinal = DecodedOrig->PrePruneOrdinal;
            return Orig;
        };
        AstCb.DecodeSubstitution = [this, &Session](std::span<const std::uint8_t, 16> OrigUuid, LocalRef SubRef, bool IsDyn)
        {
            return decodeOrGetFragmentSubstitution(Session, OrigUuid, SubRef, IsDyn);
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

    std::expected<const frontend::ast::AttrItem*, MetaError> PackageMetadataStore::decodeOrGetStandaloneAttrItem(sema::SemaSession& Session, LocalRef AttrItemRecordRef)
    {
        if (const auto It = DecodedStandaloneAttrItems.find(AttrItemRecordRef.RecordIndex); It != DecodedStandaloneAttrItems.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(AttrItemRecordRef, MetaRecordKind::StandaloneSyntaxExpr);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef ModStrRef;
        std::uint64_t LintMask = 0ULL;
        std::string RootKindStr;
        std::uint32_t RootOrd = 0U;
        std::uint32_t NodeCount = 0U;
        if (!Rec->readLocalRef(ModStrRef) || !Rec->readU64LE(LintMask) || !Rec->readFramedString(RootKindStr) || !Rec->readULEB32(RootOrd) || !Rec->readBoundedCount(NodeCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StandaloneSyntaxExpr AttrItem header", AttrItemRecordRef.SectionKind, AttrItemRecordRef.RecordIndex));
        }
        if ((LintMask & ~Session.allActiveLintBitsMask()) != 0ULL || RootKindStr != "AttrItem")
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid lint mask or RootKind in StandaloneSyntaxExpr AttrItem", AttrItemRecordRef.SectionKind, AttrItemRecordRef.RecordIndex));
        }
        std::vector<wire::WireNode> Nodes;
        Nodes.reserve(NodeCount);
        for (std::uint32_t I = 0U; I < NodeCount; ++I)
        {
            auto N = wire::readWireNode(*Rec, *Reader, ArtifactPath, AttrItemRecordRef.SectionKind, AttrItemRecordRef.RecordIndex);
            if (!N)
            {
                return std::unexpected(std::move(N.error()));
            }
            Nodes.push_back(std::move(*N));
        }
        LocalRef OrigRef;
        if (!Rec->readLocalRef(OrigRef) || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StandaloneSyntaxExpr AttrItem tail", AttrItemRecordRef.SectionKind, AttrItemRecordRef.RecordIndex));
        }
        wire::AstDecodeCallbacks AstCb;
        AstCb.Container = Reader.get();
        AstCb.ArtifactPath = ArtifactPath;
        AstCb.Section = AttrItemRecordRef.SectionKind;
        AstCb.RecordIndex = AttrItemRecordRef.RecordIndex;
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
            auto DecodedOrig = readTokenOriginRecord(R, "StandaloneAttrItem");
            if (!DecodedOrig)
            {
                return std::unexpected(std::move(DecodedOrig.error()));
            }
            frontend::ast::TokenOrigin Orig;
            if (!DecodedOrig->SrcFileRef.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, DecodedOrig->SrcFileRef);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Orig.Source = *SrcId;
            }
            Orig.Span = DecodedOrig->Span;
            Orig.PrePruneOrdinal = DecodedOrig->PrePruneOrdinal;
            return Orig;
        };
        AstCb.DecodeSubstitution = [this, &Session](std::span<const std::uint8_t, 16> OrigUuid, LocalRef SubRef, bool IsDyn)
        {
            return decodeOrGetFragmentSubstitution(Session, OrigUuid, SubRef, IsDyn);
        };
        auto Decoded = wire::decodeAstNodeTable(Nodes, Session.syntheticAstContext(), AstCb);
        if (!Decoded)
        {
            return std::unexpected(std::move(Decoded.error()));
        }
        if (RootOrd >= Decoded->AttrItems.size() || Decoded->AttrItems[RootOrd] == nullptr)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "StandaloneSyntaxExpr AttrItem root ordinal is invalid", AttrItemRecordRef.SectionKind, AttrItemRecordRef.RecordIndex));
        }
        DecodedStandaloneAttrItems.emplace(AttrItemRecordRef.RecordIndex, Decoded->AttrItems[RootOrd]);
        return Decoded->AttrItems[RootOrd];
    }

    std::expected<const frontend::ast::TypeNode*, MetaError> PackageMetadataStore::decodeOrGetStandaloneTypeNode(sema::SemaSession& Session, LocalRef TypeRecordRef)
    {
        if (const auto It = DecodedStandaloneTypeNodes.find(TypeRecordRef.RecordIndex); It != DecodedStandaloneTypeNodes.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(TypeRecordRef, MetaRecordKind::StandaloneSyntaxExpr);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        LocalRef ModStrRef;
        std::uint64_t LintMask = 0ULL;
        std::string RootKindStr;
        std::uint32_t RootOrd = 0U;
        std::uint32_t NodeCount = 0U;
        if (!Rec->readLocalRef(ModStrRef) || !Rec->readU64LE(LintMask) || !Rec->readFramedString(RootKindStr) || !Rec->readULEB32(RootOrd) || !Rec->readBoundedCount(NodeCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StandaloneSyntaxExpr TypeNode header", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }
        if ((LintMask & ~Session.allActiveLintBitsMask()) != 0ULL || RootKindStr != "TypeNode")
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid lint mask or RootKind in StandaloneSyntaxExpr TypeNode", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }
        std::vector<wire::WireNode> Nodes;
        Nodes.reserve(NodeCount);
        for (std::uint32_t I = 0U; I < NodeCount; ++I)
        {
            auto N = wire::readWireNode(*Rec, *Reader, ArtifactPath, TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex);
            if (!N)
            {
                return std::unexpected(std::move(N.error()));
            }
            Nodes.push_back(std::move(*N));
        }
        LocalRef OrigRef;
        if (!Rec->readLocalRef(OrigRef) || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StandaloneSyntaxExpr TypeNode tail", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }
        wire::AstDecodeCallbacks AstCb;
        AstCb.Container = Reader.get();
        AstCb.ArtifactPath = ArtifactPath;
        AstCb.Section = TypeRecordRef.SectionKind;
        AstCb.RecordIndex = TypeRecordRef.RecordIndex;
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
            auto DecodedOrig = readTokenOriginRecord(R, "StandaloneTypeNode");
            if (!DecodedOrig)
            {
                return std::unexpected(std::move(DecodedOrig.error()));
            }
            frontend::ast::TokenOrigin Orig;
            if (!DecodedOrig->SrcFileRef.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, DecodedOrig->SrcFileRef);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Orig.Source = *SrcId;
            }
            Orig.Span = DecodedOrig->Span;
            Orig.PrePruneOrdinal = DecodedOrig->PrePruneOrdinal;
            return Orig;
        };
        AstCb.DecodeSubstitution = [this, &Session](std::span<const std::uint8_t, 16> OrigUuid, LocalRef SubRef, bool IsDyn)
        {
            return decodeOrGetFragmentSubstitution(Session, OrigUuid, SubRef, IsDyn);
        };
        auto Decoded = wire::decodeAstNodeTable(Nodes, Session.syntheticAstContext(), AstCb);
        if (!Decoded)
        {
            return std::unexpected(std::move(Decoded.error()));
        }
        if (RootOrd >= Decoded->Types.size() || Decoded->Types[RootOrd] == nullptr)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "StandaloneSyntaxExpr TypeNode root ordinal is invalid", TypeRecordRef.SectionKind, TypeRecordRef.RecordIndex));
        }
        DecodedStandaloneTypeNodes.emplace(TypeRecordRef.RecordIndex, Decoded->Types[RootOrd]);
        return Decoded->Types[RootOrd];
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
        for (std::uint32_t I = 0U; I < PatCount; ++I)
        {
            LocalRef IgnoredPatRef;
            if (!Rec->readLocalRef(IgnoredPatRef))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated ExtendDetail pattern ref", ExtendDetailRef.SectionKind, ExtendDetailRef.RecordIndex));
            }
        }
        LocalRef TargetSynRef;
        LocalRef ConcreteTargetRef;
        std::span<const std::uint8_t> StructKey;
        LocalRef TplHeaderRef;
        if (!Rec->readLocalRef(TargetSynRef) || !TargetSynRef.isWellFormed() || !Rec->readLocalRef(ConcreteTargetRef) || !ConcreteTargetRef.isWellFormed() || !Rec->readFramedBytes(StructKey) || !Rec->readLocalRef(TplHeaderRef) || !TplHeaderRef.isWellFormed())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ExtendDetail body", ExtendDetailRef.SectionKind, ExtendDetailRef.RecordIndex));
        }
        if (!Rec->atEnd())
        {
            std::uint32_t MemberCount = 0U;
            if (!Rec->readBoundedCount(MemberCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ExtendDetail MemberDeclRefs", ExtendDetailRef.SectionKind, ExtendDetailRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < MemberCount; ++I)
            {
                auto MEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, ExtendDetailRef.SectionKind, ExtendDetailRef.RecordIndex);
                if (!MEnt)
                {
                    return std::unexpected(std::move(MEnt.error()));
                }
            }
            if (!Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in ExtendDetail", ExtendDetailRef.SectionKind, ExtendDetailRef.RecordIndex));
            }
        }
        sema::ValidatedExtend Ext;
        Ext.ExtendDef = ExtendDef;
        Ext.IsGenericExtend = !TplHeaderRef.isNull();
        Ext.StructuralTargetKey.assign(StructKey.begin(), StructKey.end());
        if (!TargetSynRef.isNull())
        {
            auto TNode = decodeOrGetStandaloneTypeNode(Session, TargetSynRef);
            if (!TNode)
            {
                return std::unexpected(std::move(TNode.error()));
            }
            Ext.TargetPattern = *TNode;
        }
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
            if (Ext.TargetPattern == nullptr && Ext.Template != nullptr && Ext.Template->AstDecl != nullptr && Ext.Template->AstDecl->getKind() == frontend::ast::DeclKind::Extend)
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
            if (const auto LocalInst = findLocalInstanceRef(Instance))
            {
                if (const auto CacheIt = DecodedInstanceCaches.find(LocalInst->RecordIndex); CacheIt != DecodedInstanceCaches.end() && CacheIt->second.OutputDecls.has_value())
                {
                    sema::ExpandedContainer InstCont;
                    InstCont.ContainerDef = TargetDef;
                    InstCont.InstanceKey = Instance;
                    InstCont.ExpansionCompleted = true;
                    const sema::ModuleId OwnerMod{TargetDef.ModuleIndex};
                    InstCont.ContainerScope = Session.nameResolver().createScope(getOrCreateModuleRootScope(Session, OwnerMod), OwnerMod, sema::ScopeKind::NominalBody, TargetDef);
                    for (const auto& OutEnt : *CacheIt->second.OutputDecls)
                    {
                        auto OutDef = resolveWireEntityRef(Session, OutEnt);
                        if (!OutDef)
                        {
                            return std::unexpected(std::move(OutDef.error()));
                        }
                        InstCont.OrderedDecls.push_back(*OutDef);
                    }
                    sema::SemaSession::MetadataHydrationGuard Guard(Session);
                    Session.storeExpandedContainer(TargetDef, Instance, std::move(InstCont));
                    return Session.findExpandedContainer(TargetDef, Instance);
                }
            }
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
        struct ScopedHydrationGuard final
        {
                std::unordered_set<std::uint32_t>& Set;
                std::uint32_t Key;

                ~ScopedHydrationGuard()
                {
                    Set.erase(Key);
                }
        };
        const ScopedHydrationGuard HydrationGuard{ActiveShapeHydration, Local->RecordIndex};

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
            // Declarations synthesized for a specific specialization belong to that
            // instance's expanded container, not to the uninstantiated template shape.
            if (ChildHdr == nullptr || ChildHdr->Origin.HostInstanceKey != nullptr)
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
            if (!ValTypeSynRef.isNull())
            {
                auto TNode = decodeOrGetStandaloneTypeNode(Session, ValTypeSynRef);
                if (!TNode)
                {
                    return std::unexpected(std::move(TNode.error()));
                }
                Desc.ValueParamTypeAst = *TNode;
            }
            Skel.Params.push_back(std::move(Desc));
        }

        std::uint32_t DefArgCount = 0U;
        if (!Rec->readULEB32(DefArgCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DefaultArgBodyRefs", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }
        std::vector<LocalRef> DefaultArgRefs;
        DefaultArgRefs.reserve(DefArgCount);
        for (std::uint32_t I = 0U; I < DefArgCount; ++I)
        {
            LocalRef DRef;
            if (!Rec->readLocalRef(DRef) || !DRef.isWellFormed())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated DefaultArgBodyRef", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
            }
            DefaultArgRefs.push_back(DRef);
            if (!DRef.isNull() && I < Skel.Params.size())
            {
                Skel.Params[I].HasDefault = true;
                auto DKind = Reader->recordKind(DRef);
                if (DKind && *DKind == MetaRecordKind::StandaloneSyntaxExpr)
                {
                    auto DExpr = decodeOrGetStandaloneExpr(Session, DRef);
                    if (!DExpr)
                    {
                        return std::unexpected(std::move(DExpr.error()));
                    }
                    Skel.Params[I].DefaultArgAst = *DExpr;
                }
            }
        }
        std::uint32_t WhereCount = 0U;
        if (!Rec->readULEB32(WhereCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed WhereItems", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
        }
        std::vector<frontend::ast::WhereItem> DecodedWhereItems;
        DecodedWhereItems.reserve(WhereCount);
        for (std::uint32_t I = 0U; I < WhereCount; ++I)
        {
            LocalRef WSynRef;
            bool WPack = false;
            LocalRef WOrigRef;
            if (!Rec->readLocalRef(WSynRef) || !WSynRef.isValid() || !Rec->readBool(WPack) || !Rec->readLocalRef(WOrigRef) || !WOrigRef.isWellFormed())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated WhereItem", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
            }
            if (WPack && WOrigRef.isNull())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "pack WhereItem missing PackExpansionOrigin", TemplateRecordRef.SectionKind, TemplateRecordRef.RecordIndex));
            }
            auto WExpr = decodeOrGetStandaloneExpr(Session, WSynRef);
            if (!WExpr)
            {
                return std::unexpected(std::move(WExpr.error()));
            }
            std::optional<frontend::ast::TokenOrigin> PackOrigOpt;
            if (WPack)
            {
                frontend::ast::TokenOrigin PackOrig;
                if (!WOrigRef.isNull())
                {
                    auto DecOrig = readTokenOriginRecord(WOrigRef, "WhereItem");
                    if (!DecOrig)
                    {
                        return std::unexpected(std::move(DecOrig.error()));
                    }
                    if (!DecOrig->SrcFileRef.isNull())
                    {
                        auto SId = decodeOrGetSourceFile(Session, DecOrig->SrcFileRef);
                        if (!SId)
                        {
                            return std::unexpected(std::move(SId.error()));
                        }
                        PackOrig.Source = *SId;
                    }
                    PackOrig.Span = DecOrig->Span;
                    PackOrig.PrePruneOrdinal = DecOrig->PrePruneOrdinal;
                }
                PackOrigOpt = PackOrig;
            }
            DecodedWhereItems.push_back(frontend::ast::WhereItem{*WExpr, PackOrigOpt, (*WExpr)->getSourceRange()});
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
            if ((LintMask & ~Session.allActiveLintBitsMask()) != 0ULL)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unallocated lint mask bits in TemplateAstBody", AstBodyRef.SectionKind, AstBodyRef.RecordIndex));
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
            if (!BodyRec->readBoundedCount(NodeCount))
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
                auto DecodedOrig = readTokenOriginRecord(R, "AST");
                if (!DecodedOrig)
                {
                    return std::unexpected(std::move(DecodedOrig.error()));
                }
                frontend::ast::TokenOrigin Orig;
                if (!DecodedOrig->SrcFileRef.isNull())
                {
                    auto SrcId = decodeOrGetSourceFile(Session, DecodedOrig->SrcFileRef);
                    if (!SrcId)
                    {
                        return std::unexpected(std::move(SrcId.error()));
                    }
                    Orig.Source = *SrcId;
                }
                Orig.Span = DecodedOrig->Span;
                Orig.PrePruneOrdinal = DecodedOrig->PrePruneOrdinal;
                return Orig;
            };
            AstCb.DecodeSubstitution = [this, &Session](std::span<const std::uint8_t, 16> OrigUuid, LocalRef SubRef, bool IsDyn)
            {
                return decodeOrGetFragmentSubstitution(Session, OrigUuid, SubRef, IsDyn);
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

        // Decode Phase1BindingTable if present (schema.md#arch-inkmeta-template).
        if (!BindTableRef.isNull())
        {
            auto BRec = Reader->readRecord(BindTableRef, MetaRecordKind::Phase1BindingTable);
            if (!BRec)
            {
                return std::unexpected(std::move(BRec.error()));
            }
            auto BOwnerEnt = wire::readWireEntityRef(*BRec, *Reader, ArtifactPath, BindTableRef.SectionKind, BindTableRef.RecordIndex);
            std::uint32_t RootBodyCount = 0U;
            if (!BOwnerEnt || !BRec->readBoundedCount(RootBodyCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Phase1BindingTable header", BindTableRef.SectionKind, BindTableRef.RecordIndex));
            }
            std::unordered_map<LocalRef, sema::SyntaxRootId, LocalRefHash> BodyToRootId;
            for (std::uint32_t I = 0U; I < RootBodyCount; ++I)
            {
                LocalRef BodyRef;
                if (!BRec->readLocalRef(BodyRef) || !BodyRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid SyntaxRootRef in Phase1BindingTable", BindTableRef.SectionKind, BindTableRef.RecordIndex));
                }
                const sema::SyntaxRootId RootId{static_cast<std::uint32_t>(Skel.Phase1Bindings.Roots.size())};
                if (!BodyToRootId.emplace(BodyRef, RootId).second)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "duplicate SyntaxRootRef in Phase1BindingTable", BindTableRef.SectionKind, BindTableRef.RecordIndex));
                }
                sema::SyntaxRootRecord RootRec;
                RootRec.Id = RootId;
                Skel.Phase1Bindings.Roots.push_back(std::move(RootRec));
            }
            std::uint32_t EntryCount = 0U;
            if (!BRec->readULEB32(EntryCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Phase1BindingTable Entries count", BindTableRef.SectionKind, BindTableRef.RecordIndex));
            }
            std::set<std::pair<std::uint32_t, std::uint32_t>> SeenBindingKeys;
            for (std::uint32_t I = 0U; I < EntryCount; ++I)
            {
                LocalRef BodyRef;
                std::uint32_t NodeOrd = 0U;
                std::string BindKindStr;
                if (!BRec->readLocalRef(BodyRef) || !BodyRef.isValid() || !BRec->readULEB32(NodeOrd) || !BRec->readFramedString(BindKindStr))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Phase1BindingEntry", BindTableRef.SectionKind, BindTableRef.RecordIndex));
                }
                const auto RootIt = BodyToRootId.find(BodyRef);
                if (RootIt == BodyToRootId.end())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unregistered SyntaxBodyRef in Phase1BindingEntry", BindTableRef.SectionKind, BindTableRef.RecordIndex));
                }
                if (!SeenBindingKeys.emplace(RootIt->second.Index, NodeOrd).second)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "duplicate (SyntaxRoot, AstNodeOrdinal) in Phase1BindingTable", BindTableRef.SectionKind, BindTableRef.RecordIndex));
                }
                sema::Phase1Binding Entry;
                Entry.SyntaxRoot = RootIt->second;
                Entry.AstNodeOrdinal = NodeOrd;
                if (BindKindStr == "ResolvedEntity")
                {
                    Entry.Kind = sema::Phase1BindingKind::ResolvedEntity;
                    auto Ent = wire::readWireEntityRef(*BRec, *Reader, ArtifactPath, BindTableRef.SectionKind, BindTableRef.RecordIndex);
                    if (!Ent)
                    {
                        return std::unexpected(std::move(Ent.error()));
                    }
                    auto Def = resolveWireEntityRef(Session, *Ent);
                    if (!Def)
                    {
                        return std::unexpected(std::move(Def.error()));
                    }
                    Entry.ResolvedDef = *Def;
                }
                else if (BindKindStr == "CandidateSet")
                {
                    Entry.Kind = sema::Phase1BindingKind::CandidateSet;
                    std::uint32_t CandCount = 0U;
                    if (!BRec->readULEB32(CandCount))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CandidateSet in Phase1BindingEntry", BindTableRef.SectionKind, BindTableRef.RecordIndex));
                    }
                    Entry.Candidates.reserve(CandCount);
                    for (std::uint32_t C = 0U; C < CandCount; ++C)
                    {
                        auto Ent = wire::readWireEntityRef(*BRec, *Reader, ArtifactPath, BindTableRef.SectionKind, BindTableRef.RecordIndex);
                        if (!Ent)
                        {
                            return std::unexpected(std::move(Ent.error()));
                        }
                        auto Def = resolveWireEntityRef(Session, *Ent);
                        if (!Def)
                        {
                            return std::unexpected(std::move(Def.error()));
                        }
                        Entry.Candidates.push_back(*Def);
                    }
                }
                else if (BindKindStr == "DeferredLookup")
                {
                    Entry.Kind = sema::Phase1BindingKind::DeferredLookup;
                    LocalRef NRef;
                    LocalRef HygRef;
                    LocalRef ScopeRef;
                    LocalRef PendingRef;
                    if (!BRec->readLocalRef(NRef) || !NRef.isValid() || !BRec->readLocalRef(HygRef) || !HygRef.isWellFormed() || !BRec->readLocalRef(ScopeRef) || !ScopeRef.isWellFormed() || !BRec->readULEB32(Entry.UseOrder) || !BRec->readLocalRef(PendingRef) || !PendingRef.isWellFormed())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DeferredLookup in Phase1BindingEntry", BindTableRef.SectionKind, BindTableRef.RecordIndex));
                    }
                    auto NStr = readUtf8String(NRef);
                    if (!NStr)
                    {
                        return std::unexpected(std::move(NStr.error()));
                    }
                    Entry.DeferredName = core::NamePool::instance().intern(*NStr);
                    if (!HygRef.isNull())
                    {
                        auto H = decodeOrGetHygieneContext(Session, HygRef);
                        if (!H)
                        {
                            return std::unexpected(std::move(H.error()));
                        }
                        Entry.RefHygiene = *H;
                    }
                    Entry.LexicalScope = Skel.DefinitionScope;
                }
                else
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown Phase1BindingKind '" + BindKindStr + "'", BindTableRef.SectionKind, BindTableRef.RecordIndex));
                }
                Skel.Phase1Bindings.Entries.push_back(std::move(Entry));
            }
            if (!BRec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in Phase1BindingTable", BindTableRef.SectionKind, BindTableRef.RecordIndex));
            }
        }

        // Validate TemplateShape and its PendingExpansion records if present.
        if (!ShapeRef.isNull())
        {
            auto SRec = Reader->readRecord(ShapeRef, MetaRecordKind::TemplateShape);
            if (!SRec)
            {
                return std::unexpected(std::move(SRec.error()));
            }
            std::uint32_t MemberCount = 0U;
            if (!SRec->readULEB32(MemberCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateShape OrderedMemberDeclRefs", ShapeRef.SectionKind, ShapeRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < MemberCount; ++I)
            {
                auto MEnt = wire::readWireEntityRef(*SRec, *Reader, ArtifactPath, ShapeRef.SectionKind, ShapeRef.RecordIndex);
                if (!MEnt)
                {
                    return std::unexpected(std::move(MEnt.error()));
                }
            }
            std::uint32_t BaseCount = 0U;
            if (!SRec->readBoundedCount(BaseCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateShape BaseSyntaxRefs", ShapeRef.SectionKind, ShapeRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < BaseCount; ++I)
            {
                LocalRef BRef;
                if (!SRec->readLocalRef(BRef) || !BRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid BaseSyntaxRef in TemplateShape", ShapeRef.SectionKind, ShapeRef.RecordIndex));
                }
            }
            std::uint32_t CompCount = 0U;
            if (!SRec->readBoundedCount(CompCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateShape CompletedExpansionRefs", ShapeRef.SectionKind, ShapeRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < CompCount; ++I)
            {
                LocalRef CRef;
                if (!SRec->readLocalRef(CRef) || !CRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid CompletedExpansionRef in TemplateShape", ShapeRef.SectionKind, ShapeRef.RecordIndex));
                }
            }
            std::uint32_t PendCount = 0U;
            if (!SRec->readBoundedCount(PendCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TemplateShape PendingExpansionRefs", ShapeRef.SectionKind, ShapeRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < PendCount; ++I)
            {
                LocalRef PRef;
                if (!SRec->readLocalRef(PRef) || !PRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid PendingExpansionRef in TemplateShape", ShapeRef.SectionKind, ShapeRef.RecordIndex));
                }
                auto PRec = Reader->readRecord(PRef, MetaRecordKind::PendingExpansion);
                if (!PRec)
                {
                    return std::unexpected(std::move(PRec.error()));
                }
                LocalRef SynBodyRef;
                std::uint32_t NodeOrd = 0U;
                std::uint32_t VisOrder = 0U;
                LocalRef KnownHygRef;
                if (!PRec->readLocalRef(SynBodyRef) || !SynBodyRef.isValid() || !PRec->readULEB32(NodeOrd) || !PRec->readULEB32(VisOrder) || !PRec->readLocalRef(KnownHygRef) || !KnownHygRef.isWellFormed() || !PRec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed PendingExpansion record", PRef.SectionKind, PRef.RecordIndex));
                }
            }
            if (!SRec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in TemplateShape", ShapeRef.SectionKind, ShapeRef.RecordIndex));
            }
        }
        if (Skel.WhereAst == nullptr && !DecodedWhereItems.empty())
        {
            const core::SourceRange WhereSpan = DecodedWhereItems.front().Span;
            Skel.WhereAst = Session.syntheticAstContext().make<frontend::ast::WhereClause>(Session.syntheticAstContext().copySpan(DecodedWhereItems), WhereSpan);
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
            auto DecodedOrig = readTokenOriginRecord(R, "HIR");
            if (!DecodedOrig)
            {
                return std::unexpected(std::move(DecodedOrig.error()));
            }
            core::SourceId SrcId;
            if (!DecodedOrig->SrcFileRef.isNull())
            {
                auto S = decodeOrGetSourceFile(Session, DecodedOrig->SrcFileRef);
                if (!S)
                {
                    return std::unexpected(std::move(S.error()));
                }
                SrcId = *S;
            }
            sema::HirSourceOrigin HOrig;
            HOrig.Source = SrcId;
            HOrig.Span = DecodedOrig->Span;
            HOrig.PrePruneTokenOrdinal = DecodedOrig->PrePruneOrdinal;
            const hir::HirOriginId HId = Session.registerHirOrigin(HOrig);
            return std::make_tuple(SrcId, DecodedOrig->Span, HId);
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
        if (!Rec->readLocalRef(KindSynRef) || !KindSynRef.isWellFormed() || !Rec->readLocalRef(HygRef) || !HygRef.isWellFormed())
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
            const auto SlotKind = wire::parseCodeSlotKindWire(KindStr);
            if (!SlotKind)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown CodeSlotKind '" + KindStr + "' in QuoteTemplate", QuoteTemplateRef.SectionKind, QuoteTemplateRef.RecordIndex));
            }
            Record.SlotKind = *SlotKind;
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
        std::uint32_t InterpCount = 0U;
        if (!Rec->readBoundedCount(InterpCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InterpolationExprBodyRefs in QuoteTemplate", QuoteTemplateRef.SectionKind, QuoteTemplateRef.RecordIndex));
        }
        std::vector<const frontend::ast::Expr*> InterpExprs;
        InterpExprs.reserve(InterpCount);
        for (std::uint32_t I = 0U; I < InterpCount; ++I)
        {
            LocalRef ERef;
            if (!Rec->readLocalRef(ERef) || !ERef.isValid())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid InterpolationExprBodyRef in QuoteTemplate", QuoteTemplateRef.SectionKind, QuoteTemplateRef.RecordIndex));
            }
            auto DecExpr = decodeOrGetStandaloneExpr(Session, ERef);
            if (!DecExpr)
            {
                return std::unexpected(std::move(DecExpr.error()));
            }
            InterpExprs.push_back(*DecExpr);
        }
        wire::QuoteTokenDecodeCallbacks QCb;
        QCb.Container = Reader.get();
        QCb.ArtifactPath = ArtifactPath;
        QCb.Section = QuoteTemplateRef.SectionKind;
        QCb.RecordIndex = QuoteTemplateRef.RecordIndex;
        QCb.ReadString = [this](LocalRef R)
        {
            return readUtf8String(R);
        };
        QCb.ReadBlob = [this](LocalRef R)
        {
            return readBlobBytes(R);
        };
        QCb.DecodeTokenOrigin = [this, &Session](LocalRef R) -> std::expected<frontend::ast::TokenOrigin, MetaError>
        {
            auto DecOrig = readTokenOriginRecord(R, "QuoteTemplate");
            if (!DecOrig)
            {
                return std::unexpected(std::move(DecOrig.error()));
            }
            frontend::ast::TokenOrigin Orig;
            if (!DecOrig->SrcFileRef.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, DecOrig->SrcFileRef);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Orig.Source = *SrcId;
            }
            Orig.Span = DecOrig->Span;
            Orig.PrePruneOrdinal = DecOrig->PrePruneOrdinal;
            return Orig;
        };
        QCb.DecodeSubstitution = [this, &Session](std::span<const std::uint8_t, 16> OrigUuid, LocalRef SubRef, bool IsDyn)
        {
            return decodeOrGetFragmentSubstitution(Session, OrigUuid, SubRef, IsDyn);
        };
        QCb.ResolveInterpolationExpr = [&InterpExprs](std::uint32_t Idx) -> const frontend::ast::Expr*
        {
            return Idx < InterpExprs.size() ? InterpExprs[Idx] : nullptr;
        };
        auto DecTokens = wire::readQuoteTokenTree(*Rec, Session.syntheticAstContext(), QCb, true);
        if (!DecTokens)
        {
            return std::unexpected(std::move(DecTokens.error()));
        }
        Record.Tokens = std::move(*DecTokens);
        LocalRef OrigRef;
        if (!Rec->readLocalRef(OrigRef) || !OrigRef.isWellFormed() || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed QuoteTemplate OriginRef or trailing bytes", QuoteTemplateRef.SectionKind, QuoteTemplateRef.RecordIndex));
        }
        if (!OrigRef.isNull())
        {
            auto DecOrig = readTokenOriginRecord(OrigRef, "QuoteTemplate");
            if (!DecOrig)
            {
                return std::unexpected(std::move(DecOrig.error()));
            }
            if (!DecOrig->SrcFileRef.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, DecOrig->SrcFileRef);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Record.Source = *SrcId;
            }
            Record.Span = DecOrig->Span;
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
        bool HasWrapTarget = false;
        if (!Rec->readFramedString(SlotStr) || !Rec->readFramedString(SpecStr) || !Rec->readLocalRef(HygRef) || !HygRef.isWellFormed() || !Rec->readBool(IsWherePack) || !Rec->readLocalRef(WhereOrigRef) || !WhereOrigRef.isWellFormed() || !Rec->readBool(HasWrapTarget))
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
        if (!WhereOrigRef.isNull())
        {
            auto WOrig = readTokenOriginRecord(WhereOrigRef, "ConstructedCodeFragment.WherePack");
            if (!WOrig)
            {
                return std::unexpected(std::move(WOrig.error()));
            }
            if (!WOrig->SrcFileRef.isNull())
            {
                auto Src = decodeOrGetSourceFile(Session, WOrig->SrcFileRef);
                if (!Src)
                {
                    return std::unexpected(std::move(Src.error()));
                }
                Frag.WherePackSource = *Src;
            }
            Frag.WherePackSpan = WOrig->Span;
            Frag.WherePackTokenOrdinal = WOrig->PrePruneOrdinal;
        }
        if (HasWrapTarget)
        {
            auto WEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, FragmentRef.SectionKind, FragmentRef.RecordIndex);
            if (!WEnt)
            {
                return std::unexpected(std::move(WEnt.error()));
            }
            auto WDef = resolveWireEntityRef(Session, *WEnt);
            if (!WDef)
            {
                return std::unexpected(std::move(WDef.error()));
            }
            Frag.BoundWrapTargetDef = *WDef;
        }
        bool HasWrapParamIdx = false;
        LocalRef WrapParamNameRef;
        if (!Rec->readBool(HasWrapParamIdx) || (HasWrapParamIdx && !Rec->readULEB32(Frag.WrapParamIndex)) || !Rec->readLocalRef(WrapParamNameRef) || !WrapParamNameRef.isWellFormed() || !Rec->readBool(Frag.WrapParamIsForward))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstructedCodeFragment wrap fields", FragmentRef.SectionKind, FragmentRef.RecordIndex));
        }
        if (!WrapParamNameRef.isNull())
        {
            auto WName = readUtf8String(WrapParamNameRef);
            if (!WName)
            {
                return std::unexpected(std::move(WName.error()));
            }
            Frag.WrapParamName = core::NamePool::instance().intern(*WName);
        }
        std::uint32_t SubCount = 0U;
        if (!Rec->readBoundedCount(SubCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Substitutions count in ConstructedCodeFragment", FragmentRef.SectionKind, FragmentRef.RecordIndex));
        }
        std::vector<LocalRef> SubRefs;
        SubRefs.reserve(SubCount);
        for (std::uint32_t I = 0U; I < SubCount; ++I)
        {
            LocalRef SRef;
            if (!Rec->readLocalRef(SRef) || !SRef.isValid())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid FragmentSubstitution ref in ConstructedCodeFragment", FragmentRef.SectionKind, FragmentRef.RecordIndex));
            }
            SubRefs.push_back(SRef);
        }
        FragmentSubstitutionRefs[FragmentRef.RecordIndex] = SubRefs;

        // Decode FragmentSubstitution records (iterative Capture decoding).
        Frag.Substitutions.reserve(SubCount);
        for (std::uint32_t I = 0U; I < SubCount; ++I)
        {
            const LocalRef SRef = SubRefs[I];
            auto SRec = Reader->readRecord(SRef, MetaRecordKind::FragmentSubstitution);
            if (!SRec)
            {
                return std::unexpected(std::move(SRec.error()));
            }
            LocalRef OwnerFragRef;
            std::uint32_t SlotIdx = 0U;
            bool IsDyn = false;
            bool IsPack = false;
            LocalRef PayloadTypeRef;
            if (!SRec->readLocalRef(OwnerFragRef) || OwnerFragRef != FragmentRef || !SRec->readULEB32(SlotIdx) || SlotIdx != I || !SRec->readBool(IsDyn) || !SRec->readBool(IsPack) || !SRec->readLocalRef(PayloadTypeRef) || !PayloadTypeRef.isWellFormed())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed or mismatched FragmentSubstitution record", SRef.SectionKind, SRef.RecordIndex));
            }
            hir::TypeId PayloadTy;
            if (!PayloadTypeRef.isNull())
            {
                auto PT = decodeOrGetType(Session, PayloadTypeRef);
                if (!PT)
                {
                    return std::unexpected(std::move(PT.error()));
                }
                PayloadTy = *PT;
            }
            // Iterative Capture decode: Value(Val) | Code(Uuid, FragRef) | Sequence([Capture])
            struct CapFrame
            {
                    std::uint32_t Remaining = 0U;
                    std::vector<sema::ComptimeValue> Items;
            };
            std::vector<CapFrame> CapStack;
            hir::ConstValId CapturedValId;
            for (;;)
            {
                std::string CapKind;
                if (!SRec->readFramedString(CapKind))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Capture kind in FragmentSubstitution", SRef.SectionKind, SRef.RecordIndex));
                }
                sema::ComptimeValue LeafVal;
                bool HaveLeaf = false;
                if (CapKind == "Value")
                {
                    LocalRef VRef;
                    if (!SRec->readLocalRef(VRef) || !VRef.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid Value ref in FragmentSubstitution Capture", SRef.SectionKind, SRef.RecordIndex));
                    }
                    auto VId = decodeOrGetConstVal(Session, VRef);
                    if (!VId)
                    {
                        return std::unexpected(std::move(VId.error()));
                    }
                    if (CapStack.empty())
                    {
                        CapturedValId = *VId;
                        break;
                    }
                    LeafVal = Session.constValPool().get(*VId);
                    HaveLeaf = true;
                }
                else if (CapKind == "Code")
                {
                    std::array<std::uint8_t, 16> OrigUuid{};
                    LocalRef TargetFragRef;
                    if (!SRec->readUuid(OrigUuid) || !SRec->readLocalRef(TargetFragRef) || !TargetFragRef.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid Code ref in FragmentSubstitution Capture", SRef.SectionKind, SRef.RecordIndex));
                    }
                    PackageMetadataStore* OrigStore = findInDependencyClosureByBuildUuid(OrigUuid);
                    if (OrigStore == nullptr)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "missing origin package for FragmentSubstitution Code capture"));
                    }
                    auto ChildFragId = OrigStore->decodeOrGetCodeFragmentId(Session, TargetFragRef);
                    if (!ChildFragId)
                    {
                        return std::unexpected(std::move(ChildFragId.error()));
                    }
                    const hir::TypeId CodeTy = PayloadTy.valid() ? PayloadTy : Session.typeTable().builtinCodeFragment(frontend::ast::CodeSlotKind::Expr);
                    LeafVal = sema::ComptimeValue::makeCodeFragment(CodeTy, ChildFragId->Index);
                    HaveLeaf = true;
                }
                else if (CapKind == "Sequence")
                {
                    std::uint32_t ElemCount = 0U;
                    if (!SRec->readULEB32(ElemCount) || static_cast<std::uint64_t>(ElemCount) * 2ULL > SRec->remaining())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid Sequence count in FragmentSubstitution Capture", SRef.SectionKind, SRef.RecordIndex));
                    }
                    if (ElemCount == 0U)
                    {
                        const hir::TypeId SeqTy = PayloadTy.valid() ? PayloadTy : Session.typeTable().builtinVoid();
                        LeafVal = sema::ComptimeValue::makeAggregate(SeqTy, {});
                        HaveLeaf = true;
                    }
                    else
                    {
                        CapFrame F;
                        F.Remaining = ElemCount;
                        F.Items.reserve(std::min<std::uint32_t>(ElemCount, 4096U));
                        CapStack.push_back(std::move(F));
                        continue;
                    }
                }
                else
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown Capture variant '" + CapKind + "' in FragmentSubstitution", SRef.SectionKind, SRef.RecordIndex));
                }

                if (HaveLeaf)
                {
                    while (!CapStack.empty())
                    {
                        auto& Top = CapStack.back();
                        Top.Items.push_back(std::move(LeafVal));
                        --Top.Remaining;
                        if (Top.Remaining > 0U)
                        {
                            HaveLeaf = false;
                            break;
                        }
                        const hir::TypeId SeqTy = PayloadTy.valid() ? PayloadTy : Session.typeTable().builtinVoid();
                        LeafVal = sema::ComptimeValue::makeAggregate(SeqTy, std::move(Top.Items));
                        CapStack.pop_back();
                    }
                    if (HaveLeaf)
                    {
                        CapturedValId = Session.constValPool().intern(std::move(LeafVal));
                        break;
                    }
                }
            }
            if (!SRec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in FragmentSubstitution", SRef.SectionKind, SRef.RecordIndex));
            }
            Frag.Substitutions.push_back({SlotIdx, IsDyn, IsPack, PayloadTy, CapturedValId});
        }

        wire::QuoteTokenDecodeCallbacks QCb;
        QCb.Container = Reader.get();
        QCb.ArtifactPath = ArtifactPath;
        QCb.Section = FragmentRef.SectionKind;
        QCb.RecordIndex = FragmentRef.RecordIndex;
        QCb.ReadString = [this](LocalRef R)
        {
            return readUtf8String(R);
        };
        QCb.ReadBlob = [this](LocalRef R)
        {
            return readBlobBytes(R);
        };
        QCb.DecodeTokenOrigin = [this, &Session](LocalRef R) -> std::expected<frontend::ast::TokenOrigin, MetaError>
        {
            auto DecOrig = readTokenOriginRecord(R, "ConstructedCodeFragment");
            if (!DecOrig)
            {
                return std::unexpected(std::move(DecOrig.error()));
            }
            frontend::ast::TokenOrigin Orig;
            if (!DecOrig->SrcFileRef.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, DecOrig->SrcFileRef);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Orig.Source = *SrcId;
            }
            Orig.Span = DecOrig->Span;
            Orig.PrePruneOrdinal = DecOrig->PrePruneOrdinal;
            return Orig;
        };
        QCb.DecodeSubstitution = [this, &Session](std::span<const std::uint8_t, 16> OrigUuid, LocalRef SubRef, bool IsDyn)
        {
            return decodeOrGetFragmentSubstitution(Session, OrigUuid, SubRef, IsDyn);
        };
        auto DecTokens = wire::readQuoteTokenTree(*Rec, Session.syntheticAstContext(), QCb, false);
        if (!DecTokens)
        {
            return std::unexpected(std::move(DecTokens.error()));
        }
        Frag.Tokens = std::move(*DecTokens);

        LocalRef OrigRef;
        if (!Rec->readLocalRef(OrigRef) || !OrigRef.isWellFormed() || !Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstructedCodeFragment OriginRef or trailing bytes", FragmentRef.SectionKind, FragmentRef.RecordIndex));
        }
        if (!OrigRef.isNull())
        {
            auto DecOrig = readTokenOriginRecord(OrigRef, "ConstructedCodeFragment");
            if (!DecOrig)
            {
                return std::unexpected(std::move(DecOrig.error()));
            }
            if (!DecOrig->SrcFileRef.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, DecOrig->SrcFileRef);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Frag.Source = *SrcId;
            }
            Frag.Span = DecOrig->Span;
        }
        (void)Session.finishCodeFragment(Id, std::move(Frag));
        return Id;
    }

    std::expected<frontend::ast::QuoteSubstitution, MetaError> PackageMetadataStore::decodeOrGetFragmentSubstitution(sema::SemaSession& Session, std::span<const std::uint8_t, 16> OriginBuildUuid, LocalRef SubRef, bool ExpectedIsDynamicIdent)
    {
        PackageMetadataStore* OriginStore = findInDependencyClosureByBuildUuid(OriginBuildUuid);
        if (OriginStore == nullptr)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "missing origin package for FragmentSubstitution in verified dependency closure"));
        }
        auto SRec = OriginStore->container().readRecord(SubRef, MetaRecordKind::FragmentSubstitution);
        if (!SRec)
        {
            return std::unexpected(std::move(SRec.error()));
        }
        LocalRef OwnerFragRef;
        std::uint32_t SlotIdx = 0U;
        bool IsDyn = false;
        if (!SRec->readLocalRef(OwnerFragRef) || !OwnerFragRef.isValid() || !SRec->readULEB32(SlotIdx) || !SRec->readBool(IsDyn))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, OriginStore->artifactPath(), "malformed FragmentSubstitution header", SubRef.SectionKind, SubRef.RecordIndex));
        }
        if (IsDyn != ExpectedIsDynamicIdent)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, OriginStore->artifactPath(), "FragmentSubstitution IsDynamicIdent mismatch", SubRef.SectionKind, SubRef.RecordIndex));
        }
        auto FragId = OriginStore->decodeOrGetCodeFragmentId(Session, OwnerFragRef);
        if (!FragId)
        {
            return std::unexpected(std::move(FragId.error()));
        }
        const auto SubListIt = OriginStore->FragmentSubstitutionRefs.find(OwnerFragRef.RecordIndex);
        if (SubListIt == OriginStore->FragmentSubstitutionRefs.end() || SlotIdx >= SubListIt->second.size() || SubListIt->second[SlotIdx] != SubRef)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, OriginStore->artifactPath(), "FragmentSubstitution back-reference does not match OwnerFragment.Substitutions[SlotIndex]", SubRef.SectionKind, SubRef.RecordIndex));
        }
        return frontend::ast::QuoteSubstitution{Session.substitutionOwner(*FragId), SlotIdx};
    }

    std::expected<sema::StageViewId, MetaError> PackageMetadataStore::decodeOrGetStageViewId(sema::SemaSession& Session, LocalRef StageViewRef)
    {
        if (const auto It = DecodedStageViews.find(StageViewRef.RecordIndex); It != DecodedStageViews.end())
        {
            return It->second;
        }
        auto Rec = Reader->readRecord(StageViewRef, MetaRecordKind::StageViewRecord);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        auto TargetEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, StageViewRef.SectionKind, StageViewRef.RecordIndex);
        LocalRef InstRef;
        bool IsFrozen = false;
        if (!TargetEnt || !Rec->readLocalRef(InstRef) || !InstRef.isWellFormed() || !Rec->readBool(IsFrozen) || !IsFrozen)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed or unfrozen StageViewRecord", StageViewRef.SectionKind, StageViewRef.RecordIndex));
        }
        auto TargetDef = resolveWireEntityRef(Session, *TargetEnt);
        if (!TargetDef)
        {
            return std::unexpected(std::move(TargetDef.error()));
        }
        const hir::MonomorphKey* InstKey = nullptr;
        if (!InstRef.isNull())
        {
            auto IRes = decodeOrGetMonomorphKey(Session, InstRef);
            if (!IRes)
            {
                return std::unexpected(std::move(IRes.error()));
            }
            InstKey = *IRes;
        }
        auto ReadDefList = [&]() -> std::expected<std::vector<hir::DefId>, MetaError>
        {
            std::uint32_t Count = 0U;
            if (!Rec->readULEB32(Count))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed decl list count in StageViewRecord", StageViewRef.SectionKind, StageViewRef.RecordIndex));
            }
            std::vector<hir::DefId> Out;
            Out.reserve(Count);
            for (std::uint32_t I = 0U; I < Count; ++I)
            {
                auto E = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, StageViewRef.SectionKind, StageViewRef.RecordIndex);
                if (!E)
                {
                    return std::unexpected(std::move(E.error()));
                }
                auto D = resolveWireEntityRef(Session, *E);
                if (!D)
                {
                    return std::unexpected(std::move(D.error()));
                }
                Out.push_back(*D);
            }
            return Out;
        };
        auto Fields = ReadDefList();
        if (!Fields)
        {
            return std::unexpected(std::move(Fields.error()));
        }
        auto Methods = ReadDefList();
        if (!Methods)
        {
            return std::unexpected(std::move(Methods.error()));
        }
        auto Variants = ReadDefList();
        if (!Variants)
        {
            return std::unexpected(std::move(Variants.error()));
        }
        std::uint32_t BaseCount = 0U;
        if (!Rec->readBoundedCount(BaseCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed SnapshotBases in StageViewRecord", StageViewRef.SectionKind, StageViewRef.RecordIndex));
        }
        std::vector<sema::ExpandedBaseItem> Bases;
        Bases.reserve(BaseCount);
        for (std::uint32_t I = 0U; I < BaseCount; ++I)
        {
            LocalRef BaseSynRef;
            LocalRef BaseHygRef;
            if (!Rec->readLocalRef(BaseSynRef) || !BaseSynRef.isWellFormed() || !Rec->readLocalRef(BaseHygRef) || !BaseHygRef.isWellFormed())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed SnapshotBase item in StageViewRecord", StageViewRef.SectionKind, StageViewRef.RecordIndex));
            }
            sema::ExpandedBaseItem Item;
            if (!BaseHygRef.isNull())
            {
                auto H = decodeOrGetHygieneContext(Session, BaseHygRef);
                if (!H)
                {
                    return std::unexpected(std::move(H.error()));
                }
                Item.Hygiene = *H;
            }
            Bases.push_back(Item);
        }
        std::uint32_t AttrCount = 0U;
        if (!Rec->readBoundedCount(AttrCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed SnapshotAttrs in StageViewRecord", StageViewRef.SectionKind, StageViewRef.RecordIndex));
        }
        std::vector<LocalRef> AttrRefs;
        AttrRefs.reserve(AttrCount);
        for (std::uint32_t I = 0U; I < AttrCount; ++I)
        {
            LocalRef ARef;
            if (!Rec->readLocalRef(ARef) || !ARef.isValid())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid SnapshotAttr ref in StageViewRecord", StageViewRef.SectionKind, StageViewRef.RecordIndex));
            }
            AttrRefs.push_back(ARef);
        }
        if (!Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in StageViewRecord", StageViewRef.SectionKind, StageViewRef.RecordIndex));
        }
        auto DecAttrs = decodeAppliedAttrList(Session, *TargetDef, InstKey, AttrRefs, {}, {});
        if (!DecAttrs)
        {
            return std::unexpected(std::move(DecAttrs.error()));
        }
        sema::StageViewRecord View;
        View.TargetDecl = *TargetDef;
        View.InstanceKey = InstKey;
        View.IsFrozen = true;
        View.SnapshotFields = std::move(*Fields);
        View.SnapshotMethods = std::move(*Methods);
        View.SnapshotVariants = std::move(*Variants);
        View.SnapshotBases = std::move(Bases);
        View.SnapshotAttrs = std::move(*DecAttrs);
        const sema::StageViewId Id = Session.registerStageView(View);
        DecodedStageViews.emplace(StageViewRef.RecordIndex, Id);
        return Id;
    }

    std::expected<const sema::InstantiatedDeclAttrs*, MetaError> PackageMetadataStore::decodeOrGetInstantiatedAttrs(sema::SemaSession& Session, hir::DefId Def, const hir::MonomorphKey* Instance)
    {
        if (const auto* Existing = Session.findInstantiatedAttrs(Def, Instance))
        {
            return Existing;
        }
        if (Instance == nullptr)
        {
            return nullptr;
        }
        const auto LocalInst = findLocalInstanceRef(Instance);
        if (!LocalInst)
        {
            return nullptr;
        }
        const auto CacheIt = DecodedInstanceCaches.find(LocalInst->RecordIndex);
        if (CacheIt == DecodedInstanceCaches.end())
        {
            return nullptr;
        }
        for (const auto& [TargetEnt, AttrRefs] : CacheIt->second.InstantiatedAttrRefs)
        {
            auto Resolved = resolveWireEntityRef(Session, TargetEnt);
            if (!Resolved)
            {
                return std::unexpected(std::move(Resolved.error()));
            }
            if (*Resolved != Def)
            {
                continue;
            }
            auto Decoded = decodeAppliedAttrList(Session, Def, Instance, AttrRefs, {}, {});
            if (!Decoded)
            {
                return std::unexpected(std::move(Decoded.error()));
            }
            sema::SemaSession::MetadataHydrationGuard Guard(Session);
            Session.storeInstantiatedAttrs(Def, Instance, Session.hirArena().copySlice<sema::AppliedAttribute>(*Decoded), nullptr);
            return Session.findInstantiatedAttrs(Def, Instance);
        }
        return nullptr;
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
        const auto Retention = wire::parseAttrRetentionKind(RetentionStr);
        if (!Retention)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown AttrRetentionKind '" + RetentionStr + "' in AttributeDefRecord", AttrDefRef.SectionKind, AttrDefRef.RecordIndex));
        }
        Def.Retention = *Retention;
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
        if (!Rec->readLocalRef(TplRef) || !TplRef.isWellFormed() || !Rec->readLocalRef(FirstParamRef) || !FirstParamRef.isWellFormed() || !Rec->readLocalRef(RetTypeRef) || !RetTypeRef.isWellFormed() || !Rec->readLocalRef(SigRef) || !SigRef.isWellFormed() || !Rec->readLocalRef(EvalBodyRef) || !EvalBodyRef.isWellFormed())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed DecoratorDefRecord refs", DecoDefRef.SectionKind, DecoDefRef.RecordIndex));
        }
        if (!Rec->atEnd())
        {
            std::uint32_t NestedCount = 0U;
            if (!Rec->readULEB32(NestedCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed NestedLocalEvalBodyRefs in DecoratorDefRecord", DecoDefRef.SectionKind, DecoDefRef.RecordIndex));
            }
            for (std::uint32_t I = 0U; I < NestedCount; ++I)
            {
                auto NEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, DecoDefRef.SectionKind, DecoDefRef.RecordIndex);
                LocalRef NInst;
                std::uint32_t NDepth = 0U;
                std::string NSynth;
                LocalRef NBody;
                if (!NEnt || !Rec->readLocalRef(NInst) || !NInst.isWellFormed() || !Rec->readULEB32(NDepth) || !Rec->readFramedString(NSynth) || !Rec->readLocalRef(NBody) || !NBody.isWellFormed())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed NestedLocalEvalBodyRef in DecoratorDefRecord", DecoDefRef.SectionKind, DecoDefRef.RecordIndex));
                }
            }
            if (!Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in DecoratorDefRecord", DecoDefRef.SectionKind, DecoDefRef.RecordIndex));
            }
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
        if (!SigRef.isNull() && Session.findFunctionDetail(*OwnerDef, nullptr) == nullptr)
        {
            sema::SemFunctionDetail FnDet;
            FnDet.HasBody = !EvalBodyRef.isNull();
            FnDet.IsComptimeOnly = true;
            if (auto SigStatus = decodeSignatureDetail(Session, SigRef, *OwnerDef, FnDet.Signature); !SigStatus)
            {
                return std::unexpected(std::move(SigStatus.error()));
            }
            Session.storeFunctionDetail(*OwnerDef, std::move(FnDet), nullptr);
        }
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
} // namespace ink::inkmeta
