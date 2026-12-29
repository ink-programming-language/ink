#include "ink/inkmeta/package_metadata_store.h"

#include "package_store_error.h"
#include "wire_codec.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"

#include <algorithm>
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
} // namespace ink::inkmeta
