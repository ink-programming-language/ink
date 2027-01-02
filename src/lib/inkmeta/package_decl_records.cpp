#include "ink/inkmeta/package_metadata_store.h"

#include "package_store_error.h"
#include "wire_codec.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/types/type_key_encoder.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace ink::inkmeta
{
    std::expected<std::vector<sema::AppliedAttribute>, MetaError> PackageMetadataStore::decodeAppliedAttrList(sema::SemaSession& Session, hir::DefId TargetDef, const hir::MonomorphKey* Instance, std::span<const LocalRef> AttrRefs, core::SourceId FallbackSource, core::SourceRange FallbackSpan)
    {
        std::vector<sema::AppliedAttribute> DecodedApplied;
        DecodedApplied.reserve(AttrRefs.size());
        for (std::uint32_t Idx = 0U; Idx < static_cast<std::uint32_t>(AttrRefs.size()); ++Idx)
        {
            const LocalRef AttrRef = AttrRefs[Idx];
            auto ARec = Reader->readRecord(AttrRef, MetaRecordKind::AppliedAttrRecord);
            if (!ARec)
            {
                return std::unexpected(std::move(ARec.error()));
            }
            auto AttrEnt = wire::readWireEntityRef(*ARec, *Reader, ArtifactPath, AttrRef.SectionKind, AttrRef.RecordIndex);
            LocalRef AttrInstRef;
            std::uint32_t MountOrd = Idx;
            std::string BuiltinStr;
            std::string RetStr;
            bool IsEval = false;
            std::uint32_t EvalArgCount = 0U;
            if (!AttrEnt || !ARec->readLocalRef(AttrInstRef) || !AttrInstRef.isWellFormed() || !ARec->readULEB32(MountOrd) || !ARec->readFramedString(BuiltinStr) || !ARec->readFramedString(RetStr) || !ARec->readBool(IsEval) || !ARec->readBoundedCount(EvalArgCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
            }
            auto AttrDefId = resolveWireEntityRef(Session, *AttrEnt);
            if (!AttrDefId)
            {
                return std::unexpected(std::move(AttrDefId.error()));
            }
            const hir::MonomorphKey* AttrInst = nullptr;
            if (!AttrInstRef.isNull())
            {
                auto InstRes = decodeOrGetMonomorphKey(Session, AttrInstRef);
                if (!InstRes)
                {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid EvaluatedArg ref in AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
                }
                auto VId = decodeOrGetConstVal(Session, VRef);
                if (!VId)
                {
                    return std::unexpected(std::move(VId.error()));
                }
                EvalArgs.push_back(*VId);
            }
            bool HasSlot = false;
            std::uint32_t ReadonlySlotId = std::numeric_limits<std::uint32_t>::max();
            if (!ARec->readBool(HasSlot))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HasSlot in AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
            }
            if (HasSlot)
            {
                std::array<std::uint8_t, 16> SlotUuid{};
                LocalRef SlotRef;
                if (!ARec->readUuid(SlotUuid) || !ARec->readLocalRef(SlotRef) || !SlotRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AttrRecordSlotRef in AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
                }
                auto SlotRes = decodeOrGetAttrRecordSlotId(Session, SlotUuid, SlotRef);
                if (!SlotRes)
                {
                    return std::unexpected(std::move(SlotRes.error()));
                }
                ReadonlySlotId = *SlotRes;
            }
            LocalRef MatTagRef;
            LocalRef RawAstItemRef;
            std::uint32_t RawLintCount = 0U;
            if (!ARec->readLocalRef(MatTagRef) || !MatTagRef.isWellFormed() || !ARec->readLocalRef(RawAstItemRef) || !RawAstItemRef.isWellFormed() || !ARec->readBoundedCount(RawLintCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AppliedAttrRecord raw fields", AttrRef.SectionKind, AttrRef.RecordIndex));
            }
            std::vector<sema::LintIdentifier> RawLints;
            RawLints.reserve(RawLintCount);
            for (std::uint32_t LIdx = 0U; LIdx < RawLintCount; ++LIdx)
            {
                LocalRef LNameRef;
                if (!ARec->readLocalRef(LNameRef) || !LNameRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid RawLintNameStr in AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
                }
                auto LNameStr = readUtf8String(LNameRef);
                if (!LNameStr)
                {
                    return std::unexpected(std::move(LNameStr.error()));
                }
                RawLints.push_back({core::NamePool::instance().intern(*LNameStr), FallbackSpan});
            }
            LocalRef AOrigRef;
            if (!ARec->readLocalRef(AOrigRef) || !AOrigRef.isWellFormed() || !ARec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AppliedAttrRecord tail", AttrRef.SectionKind, AttrRef.RecordIndex));
            }
            const auto ParsedBuiltin = wire::parseBuiltinAttrKind(BuiltinStr);
            const auto ParsedRetention = wire::parseAttrRetentionKind(RetStr);
            if (!ParsedBuiltin || !ParsedRetention)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown BuiltinAttrKind or AttrRetentionKind in AppliedAttrRecord", AttrRef.SectionKind, AttrRef.RecordIndex));
            }
            sema::AppliedAttribute App;
            App.Target = sema::MountTarget{sema::InstantiatedDeclKey{TargetDef, Instance}};
            App.MountOrdinal = MountOrd;
            App.AttrDefId = *AttrDefId;
            App.AttrInstanceKey = AttrInst;
            App.BuiltinKind = *ParsedBuiltin;
            App.Retention = *ParsedRetention;
            App.IsEvaluated = IsEval;
            App.EvaluatedArgs = Session.hirArena().copySlice<hir::ConstValId>(EvalArgs);
            if (!RawLints.empty())
            {
                App.RawLintIdentifiers = Session.hirArena().copySlice<sema::LintIdentifier>(RawLints);
            }
            App.ReadonlyRecordSlotId = ReadonlySlotId;
            if (!MatTagRef.isNull())
            {
                auto TagVal = decodeOrGetConstVal(Session, MatTagRef);
                if (!TagVal)
                {
                    return std::unexpected(std::move(TagVal.error()));
                }
                App.MaterializedRuntimeTagVal = *TagVal;
            }
            if (!RawAstItemRef.isNull())
            {
                auto RawItem = decodeOrGetStandaloneAttrItem(Session, RawAstItemRef);
                if (!RawItem)
                {
                    return std::unexpected(std::move(RawItem.error()));
                }
                App.RawAstItem = *RawItem;
            }
            App.Source = FallbackSource;
            App.Span = FallbackSpan;
            if (!AOrigRef.isNull())
            {
                auto AOrig = readTokenOriginRecord(AOrigRef, "AppliedAttrRecord");
                if (!AOrig)
                {
                    return std::unexpected(std::move(AOrig.error()));
                }
                if (!AOrig->SrcFileRef.isNull())
                {
                    auto ASrc = decodeOrGetSourceFile(Session, AOrig->SrcFileRef);
                    if (!ASrc)
                    {
                        return std::unexpected(std::move(ASrc.error()));
                    }
                    App.Source = *ASrc;
                }
                if (AOrig->Span.isValid())
                {
                    App.Span = AOrig->Span;
                }
            }
            DecodedApplied.push_back(App);
        }
        return DecodedApplied;
    }

    std::expected<const sema::SemDeclHeader*, MetaError> PackageMetadataStore::decodeOrGetDeclHeader(sema::SemaSession& Session, LocalRef DeclHeaderRef, hir::DefId Def)
    {
        if (!ActiveDeclResolving.insert(DeclHeaderRef.RecordIndex).second)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "cyclic OwnerDef chain in DeclHeader", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
        }
        const ScopedSetGuard ResolveGuard(ActiveDeclResolving, DeclHeaderRef.RecordIndex);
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
        const std::uint64_t AllowedLintBits = Session.allActiveLintBitsMask();
        if ((LintMask & ~AllowedLintBits) != 0ULL)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unallocated lint mask bits set in DeclHeader", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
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
            auto DecodedOrig = readTokenOriginRecord(OriginRef, "DeclHeader");
            if (!DecodedOrig)
            {
                return std::unexpected(std::move(DecodedOrig.error()));
            }
            if (!DecodedOrig->SrcFileRef.isNull())
            {
                auto SrcId = decodeOrGetSourceFile(Session, DecodedOrig->SrcFileRef);
                if (!SrcId)
                {
                    return std::unexpected(std::move(SrcId.error()));
                }
                Origin.Source = *SrcId;
                Origin.Span = DecodedOrig->Span;
            }
            Origin.KeywordTokenOrdinal = DecodedOrig->PrePruneOrdinal;
            const LocalRef EffKwModRef = !DecodedOrig->KwModStrRef.isNull() ? DecodedOrig->KwModStrRef : DecodedOrig->ModStrRef;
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
            if (HostDef && !(*DeclKind == sema::SemDeclKind::Closure && OwnerDef.valid() && *HostDef == OwnerDef))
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
        if (!Rec->readBoundedCount(AttrCount))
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

        // Extract StableDeclOrdinal from the final ULEB128 of StableDeclKeyBytes.
        std::uint32_t StableOrd = 0U;
        if (!StableKey.empty())
        {
            const auto DecodedOrd = sema::TypeKeyEncoder::decodeStableDeclOrdinal(StableKey);
            if (!DecodedOrd)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StableDeclOrdinal in StableDeclKey", DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
            }
            StableOrd = *DecodedOrd;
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
            if (!StableKey.empty())
            {
                Mutable->ImportedStableDeclKey = Session.hirArena().copySlice<std::uint8_t>(StableKey);
            }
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
            const ScopedSetGuard DetailGuard(ActiveDetailHydration, DeclHeaderRef.RecordIndex);
            if (!AppliedAttrRefList.empty())
            {
                auto DecodedAppliedRes = decodeAppliedAttrList(Session, Def, nullptr, AppliedAttrRefList, Origin.Source, Origin.Span);
                if (!DecodedAppliedRes)
                {
                    return std::unexpected(std::move(DecodedAppliedRes.error()));
                }
                sema::DeclAttrSummary Summary;
                bool HasDecodedSummary = false;
                for (const auto& App : *DecodedAppliedRes)
                {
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
                }
                sema::SemaSession::MetadataHydrationGuard Guard(Session);
                if (auto* MutHdr = Session.getMutableDeclHeader(Def))
                {
                    MutHdr->AppliedAttrs = Session.hirArena().copySlice<sema::AppliedAttribute>(*DecodedAppliedRes);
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
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::VarDetail:
                        {
                            auto Res = decodeOrGetVarDetail(Session, DetailRef, Def, nullptr);
                            if (!Res)
                            {
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::TypeAliasDetail:
                        {
                            auto Res = decodeOrGetTypeAliasDetail(Session, DetailRef, Def, nullptr);
                            if (!Res)
                            {
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::EnumVariantDetail:
                        {
                            auto Res = decodeOrGetEnumVariantDetail(Session, DetailRef, Def, nullptr);
                            if (!Res)
                            {
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::NominalTypeDetail:
                        {
                            const auto StrDef = Session.wellKnownItems().tryGet(sema::WellKnownItemKind::StringType);
                            const hir::TypeFlags InitFlags = *DeclKind == sema::SemDeclKind::Class ? hir::TypeFlags::IsClass : (*DeclKind == sema::SemDeclKind::Interface ? hir::TypeFlags::IsInterface : hir::TypeFlags::None);
                            const hir::TypeId NomType = (StrDef && *StrDef == Def) ? Session.typeTable().builtinString() : Session.typeTable().internNominal(Def, InitFlags);
                            if (InitFlags != hir::TypeFlags::None)
                            {
                                Session.typeTable().updateNominalFlags(NomType, Session.typeTable().get(NomType).Flags | InitFlags);
                            }
                            auto InfoRes = decodeOrGetNominalTypeInfo(Session, NomType, DetailRef);
                            if (!InfoRes)
                            {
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
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::AttributeDefRecord:
                        {
                            auto Res = decodeOrGetAttributeDef(Session, DetailRef);
                            if (!Res)
                            {
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    case MetaRecordKind::DecoratorDefRecord:
                        {
                            auto Res = decodeOrGetDecoratorDef(Session, DetailRef);
                            if (!Res)
                            {
                                return std::unexpected(std::move(Res.error()));
                            }
                            break;
                        }
                    default:
                        break;
                    }
                }
            }
            // Defer TemplateSkeleton (TemplateAstBody) and template container DeclShape decoding until explicitly requested via loadTemplateSkeleton / loadDeclShape.
            const bool IsContainerKind = (*DeclKind == sema::SemDeclKind::Struct || *DeclKind == sema::SemDeclKind::Class || *DeclKind == sema::SemDeclKind::Union || *DeclKind == sema::SemDeclKind::Enum || *DeclKind == sema::SemDeclKind::Interface || *DeclKind == sema::SemDeclKind::Extend);
            if (IsContainerKind && !IsTemplate)
            {
                auto ShapeRes = decodeOrGetDeclShape(Session, Def, nullptr);
                if (!ShapeRes)
                {
                    return std::unexpected(std::move(ShapeRes.error()));
                }
                if (*DeclKind == sema::SemDeclKind::Interface)
                {
                    if (const auto IfaceTy = Session.typeTable().findNominal(Def))
                    {
                        if (const auto* ExistingHier = Session.findNominalHierarchy(*IfaceTy); ExistingHier != nullptr && !ExistingHier->InterfaceBindings.contains(*IfaceTy))
                        {
                            sema::NominalHierarchyInfo Updated = *ExistingHier;
                            std::vector<hir::TypeId> VisitOrder;
                            VisitOrder.push_back(*IfaceTy);
                            VisitOrder.insert(VisitOrder.end(), Updated.AllInterfaces.begin(), Updated.AllInterfaces.end());
                            std::vector<sema::InterfaceSlotBinding> SelfBindings;
                            bool SelfBindingsComplete = true;
                            for (const hir::TypeId CurIface : VisitOrder)
                            {
                                const auto& CurVal = Session.typeTable().get(CurIface);
                                const auto CurContRes = Session.getExpandedContainer(CurVal.NominalDef, CurVal.InstanceKey);
                                if (!CurContRes)
                                {
                                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to load interface container: " + CurContRes.error().Message, DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
                                }
                                const auto* CurCont = *CurContRes;
                                if (CurCont == nullptr)
                                {
                                    SelfBindingsComplete = false;
                                    break;
                                }
                                for (const hir::DefId MDef : CurCont->OrderedDecls)
                                {
                                    const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                                    if (MHdr == nullptr)
                                    {
                                        SelfBindingsComplete = false;
                                        break;
                                    }
                                    if (MHdr->Kind != sema::SemDeclKind::Method)
                                    {
                                        continue;
                                    }
                                    const auto MFnRes = Session.getFunctionDetail(MDef, CurVal.InstanceKey);
                                    if (!MFnRes)
                                    {
                                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "failed to load interface method detail: " + MFnRes.error().Message, DeclHeaderRef.SectionKind, DeclHeaderRef.RecordIndex));
                                    }
                                    const auto* MFn = *MFnRes;
                                    if (MFn == nullptr)
                                    {
                                        SelfBindingsComplete = false;
                                        break;
                                    }
                                    sema::InterfaceSlotBinding Binding;
                                    Binding.Requirement = {CurIface, MDef};
                                    if (MFn->HasBody)
                                    {
                                        Binding.BoundImpl = {MDef, CurVal.InstanceKey};
                                        Binding.IsAdoptedDefault = true;
                                        Binding.DefaultOriginInterface = CurIface;
                                    }
                                    SelfBindings.push_back(Binding);
                                }
                                if (!SelfBindingsComplete)
                                {
                                    break;
                                }
                            }
                            if (SelfBindingsComplete || DrainingDeferredHydrations)
                            {
                                Updated.InterfaceBindings[*IfaceTy] = std::move(SelfBindings);
                                sema::SemaSession::MetadataHydrationGuard Guard(Session);
                                Session.storeNominalHierarchy(*IfaceTy, std::move(Updated));
                            }
                            else
                            {
                                DeferredDeclHydrations.emplace_back(DeclHeaderRef, Def);
                                ActiveDeclResolving.erase(DeclHeaderRef.RecordIndex);
                                return Session.findLoadedDeclHeader(Def);
                            }
                        }
                    }
                }
            }
            HydratedDeclDetails.insert(DeclHeaderRef.RecordIndex);
        }
        ActiveDeclResolving.erase(DeclHeaderRef.RecordIndex);
        if (auto DrainRes = drainDeferredHydrations(Session); !DrainRes)
        {
            return std::unexpected(std::move(DrainRes.error()));
        }
        return Session.findLoadedDeclHeader(Def);
    }

    std::expected<void, MetaError> PackageMetadataStore::decodeSignatureDetail(sema::SemaSession& Session, LocalRef SigRef, hir::DefId OwnerDef, sema::SemSignatureDetail& OutSig)
    {
        auto SigRec = Reader->readRecord(SigRef, MetaRecordKind::SignatureDetail);
        if (!SigRec)
        {
            return std::unexpected(std::move(SigRec.error()));
        }
        std::string RecvModeStr;
        LocalRef SelfParamTypeRef;
        std::uint32_t ParamCount = 0U;
        if (!SigRec->readFramedString(RecvModeStr) || !SigRec->readLocalRef(SelfParamTypeRef) || !SelfParamTypeRef.isWellFormed() || !SigRec->readBoundedCount(ParamCount))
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

        OutSig.HasReceiver = (RecvModeStr != "None");
        OutSig.ReceiverIsByValue = (RecvModeStr == "ByValue");
        OutSig.ReceiverIsMutRef = (RecvModeStr == "MutRef");
        OutSig.ReceiverIsConstRef = (RecvModeStr == "ConstRef");
        OutSig.CanonicalSig.Abi = *Abi;
        OutSig.CanonicalSig.Spelling = *Spell;
        OutSig.CanonicalSig.IsCVariadic = IsCVariadic;
        if (!SelfParamTypeRef.isNull())
        {
            auto ST = decodeOrGetType(Session, SelfParamTypeRef);
            if (!ST)
            {
                return std::unexpected(std::move(ST.error()));
            }
            OutSig.CanonicalSig.ReceiverType = *ST;
        }
        if (!RetTypeRef.isNull())
        {
            auto RT = decodeOrGetType(Session, RetTypeRef);
            if (!RT)
            {
                return std::unexpected(std::move(RT.error()));
            }
            OutSig.CanonicalSig.ReturnType = *RT;
        }

        std::vector<hir::SemFuncParam> CanonParams;
        OutSig.Params.reserve(ParamRefs.size());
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
            if (!PTypeSynRef.isNull())
            {
                auto TNode = decodeOrGetStandaloneTypeNode(Session, PTypeSynRef);
                if (!TNode)
                {
                    return std::unexpected(std::move(TNode.error()));
                }
                PD.TypeSyntax = *TNode;
            }
            if (!PDefExprRef.isNull())
            {
                auto DefExpr = decodeOrGetStandaloneExpr(Session, PDefExprRef);
                if (!DefExpr)
                {
                    return std::unexpected(std::move(DefExpr.error()));
                }
                PD.DefaultAst = *DefExpr;
                PD.DefinitionScope = getOrCreateModuleRootScope(Session, sema::ModuleId{OwnerDef.ModuleIndex});
            }
            OutSig.Params.push_back(std::move(PD));
        }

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
            if (!CRec->readFramedString(CAbiStr) || !CRec->readFramedString(CSpellStr) || !CRec->readBool(CVar) || !CRec->readLocalRef(CRecvRef) || !CRec->readBoundedCount(CPCount))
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
            OutSig.CanonicalSig.ReturnType = *CRet;
            if (!CRecvRef.isNull())
            {
                auto CRecv = decodeOrGetType(Session, CRecvRef);
                if (!CRecv)
                {
                    return std::unexpected(std::move(CRecv.error()));
                }
                OutSig.CanonicalSig.ReceiverType = *CRecv;
            }
        }

        OutSig.CanonicalSig.Params = Session.hirArena().copySlice<hir::SemFuncParam>(CanonParams);
        return {};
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
        if (!Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in FunctionDetail", FuncDetailRef.SectionKind, FuncDetailRef.RecordIndex));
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
        if (auto SigStatus = decodeSignatureDetail(Session, SigRef, FuncDef, Detail.Signature); !SigStatus)
        {
            return std::unexpected(std::move(SigStatus.error()));
        }

        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeFunctionDetail(FuncDef, std::move(Detail), Instance);
        // Lazy-loading contract (schema.md#arch-inkmeta-bodies): do not eagerly decode CheckedHirEvalBody here;
        // InkMetaModuleProvider::loadEvaluatableBody decodes EvalBodyRef strictly on demand.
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
        if (!DiscExprRef.isNull())
        {
            auto DiscExpr = decodeOrGetStandaloneExpr(Session, DiscExprRef);
            if (!DiscExpr)
            {
                return std::unexpected(std::move(DiscExpr.error()));
            }
            Detail.DiscriminantExprAst = *DiscExpr;
        }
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
        if (!ActiveNominalDecoding.insert(NominalDetailRef.RecordIndex).second)
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "cyclic inheritance or nominal definition in NominalTypeDetail", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
        }
        const ScopedSetGuard NomGuard(ActiveNominalDecoding, NominalDetailRef.RecordIndex);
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
        if (NomKindStr == "Class")
        {
            Session.typeTable().updateNominalFlags(Type, Session.typeTable().get(Type).Flags | hir::TypeFlags::IsClass);
        }
        else if (NomKindStr == "Interface")
        {
            Session.typeTable().updateNominalFlags(Type, Session.typeTable().get(Type).Flags | hir::TypeFlags::IsInterface);
        }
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
        if (!Rec->readBoundedCount(AllIfaceCount))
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
        if (!Rec->readLocalRef(EnumTagRef) || !Rec->readULEB32(Info.DirectFieldStartIndex) || !Rec->readBoundedCount(FieldCount))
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
            if (!Rec->readBoundedCount(VariantCount))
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
            if (!Rec->readBoundedCount(HookCount))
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
            if (!Rec->readU8(LifecycleMask) || !Rec->readLocalRef(VTableRef) || !VTableRef.isWellFormed() || !Rec->readBoundedCount(ITableCount))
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
            if (!Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in NominalTypeDetail", NominalDetailRef.SectionKind, NominalDetailRef.RecordIndex));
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
        if (!Rec->readFramedString(StateStr) || !Rec->readULEB128(Layout.ByteSize) || !Rec->readULEB128(Layout.ByteAlign) || !Rec->readULEB128(Layout.RequiredAlign) || !Rec->readBool(Layout.IsPacked) || !Rec->readBool(Layout.IsReprC) || !Rec->readLocalRef(EnumStorageRef) || !EnumStorageRef.isWellFormed() || !Rec->readBoundedCount(FieldCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConcreteTypeLayout", LayoutRef.SectionKind, LayoutRef.RecordIndex));
        }
        if (StateStr == "NoAbiLayout" || StateStr == "DependentPending")
        {
            if (FieldCount != 0U || !Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "non-computed ConcreteTypeLayout must have zero fields and no trailing bytes", LayoutRef.SectionKind, LayoutRef.RecordIndex));
            }
            return nullptr;
        }
        if (StateStr != "Computed")
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown LayoutState '" + StateStr + "' in ConcreteTypeLayout", LayoutRef.SectionKind, LayoutRef.RecordIndex));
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
        const auto& SemEntry = Session.typeTable().get(Type);
        bool IsUnionType = hir::hasTypeFlag(SemEntry.Flags, hir::TypeFlags::IsPlainUnion);
        if (const auto* NomInfo = Session.layoutTable().findNominalInfo(Type))
        {
            IsUnionType = IsUnionType || NomInfo->IsUnion;
        }
        else if (SemEntry.NominalDef.valid())
        {
            if (const auto* NomHdr = Session.findLoadedDeclHeader(SemEntry.NominalDef))
            {
                IsUnionType = IsUnionType || (NomHdr->Kind == sema::SemDeclKind::Union);
            }
        }
        Layout.IsUnion = IsUnionType;
        sema::SemaSession::MetadataHydrationGuard Guard(Session);
        Session.storeComputedLayout(Layout);
        return Session.findComputedLayout(Type);
    }

    std::expected<void, MetaError> PackageMetadataStore::validateTokenOriginChain(LocalRef OriginRef, std::string_view ContextLabel) const
    {
        std::unordered_set<std::uint32_t> Visiting;
        LocalRef Cur = OriginRef;
        while (!Cur.isNull())
        {
            if (!Cur.isValid() || Cur.SectionKind != MetaSectionKind::Origins)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid ParentExpansionOriginRef in " + std::string(ContextLabel), Cur.SectionKind, Cur.RecordIndex));
            }
            if (!Visiting.insert(Cur.RecordIndex).second)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "cyclic ParentExpansionOriginRef chain in " + std::string(ContextLabel), Cur.SectionKind, Cur.RecordIndex));
            }
            auto OrigRec = Reader->readRecord(Cur, MetaRecordKind::TokenOrigin);
            if (!OrigRec)
            {
                return std::unexpected(std::move(OrigRec.error()));
            }
            std::uint16_t PkgOrd = 0U;
            LocalRef ModRef;
            LocalRef KwRef;
            LocalRef SrcRef;
            std::uint64_t StartOff = 0ULL;
            std::uint64_t EndOff = 0ULL;
            bool HasOrd = false;
            std::uint32_t Ord = 0U;
            if (!OrigRec->readU16LE(PkgOrd) || !OrigRec->readLocalRef(ModRef) || !OrigRec->readLocalRef(KwRef) || !OrigRec->readLocalRef(SrcRef) || !OrigRec->readULEB128(StartOff) || !OrigRec->readULEB128(EndOff) || !OrigRec->readBool(HasOrd) || (HasOrd && !OrigRec->readULEB32(Ord)))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TokenOrigin in " + std::string(ContextLabel), Cur.SectionKind, Cur.RecordIndex));
            }
            if (OrigRec->atEnd())
            {
                break;
            }
            bool HasExpKind = false;
            std::string ExpKind;
            std::uint32_t OutOrd = 0U;
            LocalRef HygRef;
            LocalRef ParentRef;
            if (!OrigRec->readBool(HasExpKind) || (HasExpKind && !OrigRec->readFramedString(ExpKind)) || !OrigRec->readULEB32(OutOrd) || !OrigRec->readLocalRef(HygRef) || !HygRef.isWellFormed() || !OrigRec->readLocalRef(ParentRef) || !ParentRef.isWellFormed() || !OrigRec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed extended TokenOrigin in " + std::string(ContextLabel), Cur.SectionKind, Cur.RecordIndex));
            }
            Cur = ParentRef;
        }
        return {};
    }

    std::expected<PackageMetadataStore::DecodedTokenOrigin, MetaError> PackageMetadataStore::readTokenOriginRecord(LocalRef OriginRef, std::string_view ContextLabel) const
    {
        auto OrigRec = Reader->readRecord(OriginRef, MetaRecordKind::TokenOrigin);
        if (!OrigRec)
        {
            return std::unexpected(std::move(OrigRec.error()));
        }
        DecodedTokenOrigin Out;
        std::uint64_t StartOff = 0ULL;
        std::uint64_t EndOff = 0ULL;
        bool HasOrd = false;
        if (!OrigRec->readU16LE(Out.OriginPackageOrdinal) || !OrigRec->readLocalRef(Out.ModStrRef) || !OrigRec->readLocalRef(Out.KwModStrRef) || !OrigRec->readLocalRef(Out.SrcFileRef) || !OrigRec->readULEB128(StartOff) || !OrigRec->readULEB128(EndOff) || !OrigRec->readBool(HasOrd))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TokenOrigin in " + std::string(ContextLabel), OriginRef.SectionKind, OriginRef.RecordIndex));
        }
        if (Out.OriginPackageOrdinal > static_cast<std::uint16_t>(DependentPackages.size()))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "out-of-range OriginPackageOrdinal in TokenOrigin", OriginRef.SectionKind, OriginRef.RecordIndex));
        }
        if (HasOrd && !OrigRec->readULEB32(Out.PrePruneOrdinal))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated PrePruneOrdinal in " + std::string(ContextLabel), OriginRef.SectionKind, OriginRef.RecordIndex));
        }
        if (!OrigRec->atEnd())
        {
            bool HasExpKind = false;
            std::string ExpKind;
            if (!OrigRec->readBool(HasExpKind))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated ExpansionPointKind flag in TokenOrigin", OriginRef.SectionKind, OriginRef.RecordIndex));
            }
            if (HasExpKind)
            {
                if (!OrigRec->readFramedString(ExpKind))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated ExpansionPointKind in TokenOrigin", OriginRef.SectionKind, OriginRef.RecordIndex));
                }
                Out.ExpansionPointKind = std::move(ExpKind);
            }
            if (!OrigRec->readULEB32(Out.OutputOrdinal) || !OrigRec->readLocalRef(Out.HygieneRef) || !Out.HygieneRef.isWellFormed() || !OrigRec->readLocalRef(Out.ParentExpansionOriginRef) || !Out.ParentExpansionOriginRef.isWellFormed() || !OrigRec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed extended TokenOrigin tail in " + std::string(ContextLabel), OriginRef.SectionKind, OriginRef.RecordIndex));
            }
            if (!Out.ParentExpansionOriginRef.isNull())
            {
                if (auto ChainOk = validateTokenOriginChain(OriginRef, ContextLabel); !ChainOk)
                {
                    return std::unexpected(std::move(ChainOk.error()));
                }
            }
        }
        Out.Span = core::SourceRange::fromByteOffsets(static_cast<std::size_t>(StartOff), static_cast<std::size_t>(EndOff));
        return Out;
    }

    std::expected<void, MetaError> PackageMetadataStore::buildNominalTypeRefIndex() const
    {
        if (NominalTypeRefIndexBuilt)
        {
            return {};
        }
        const std::uint32_t TypeCount = Reader->recordCount(MetaSectionKind::Types);
        for (std::uint32_t I = 0U; I < TypeCount; ++I)
        {
            const LocalRef Ref{MetaSectionKind::Types, I};
            auto Kind = Reader->recordKind(Ref);
            if (!Kind)
            {
                return std::unexpected(std::move(Kind.error()));
            }
            if (*Kind != MetaRecordKind::CanonicalType)
            {
                continue;
            }
            auto Rec = Reader->readRecord(Ref, MetaRecordKind::CanonicalType);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            std::string KindStr;
            std::uint32_t FlagCount = 0U;
            if (!Rec->readFramedString(KindStr) || !Rec->readULEB32(FlagCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalType header while indexing nominal types", Ref.SectionKind, Ref.RecordIndex));
            }
            if (!wire::parseSemTypeKind(KindStr))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown SemTypeKind '" + KindStr + "' in CanonicalType", Ref.SectionKind, Ref.RecordIndex));
            }
            for (std::uint32_t F = 0U; F < FlagCount; ++F)
            {
                std::string FStr;
                if (!Rec->readFramedString(FStr) || !wire::parseTypeFlagName(FStr))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed TypeFlag in CanonicalType", Ref.SectionKind, Ref.RecordIndex));
                }
            }
            std::uint32_t BitWidth = 0U;
            bool IsConstQual = false;
            bool IsComptimeLambda = false;
            std::string CodeKindStr;
            LocalRef ElemRef;
            std::uint64_t ArrCount = 0ULL;
            std::uint32_t TupleCount = 0U;
            if (!Rec->readULEB32(BitWidth) || !Rec->readBool(IsConstQual) || !Rec->readBool(IsComptimeLambda) || !Rec->readFramedString(CodeKindStr) || !Rec->readLocalRef(ElemRef) || !ElemRef.isWellFormed() || !Rec->readULEB128(ArrCount) || !Rec->readBoundedCount(TupleCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalType fields while indexing nominal types", Ref.SectionKind, Ref.RecordIndex));
            }
            for (std::uint32_t T = 0U; T < TupleCount; ++T)
            {
                LocalRef Ign;
                if (!Rec->readLocalRef(Ign) || !Ign.isWellFormed())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated CanonicalType tuple elements", Ref.SectionKind, Ref.RecordIndex));
                }
            }
            LocalRef FuncSigRef;
            bool HasNominalEnt = false;
            if (!Rec->readLocalRef(FuncSigRef) || !FuncSigRef.isWellFormed() || !Rec->readBool(HasNominalEnt))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalType nominal marker", Ref.SectionKind, Ref.RecordIndex));
            }
            if (!HasNominalEnt)
            {
                continue;
            }
            auto Ent = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, Ref.SectionKind, Ref.RecordIndex);
            if (!Ent)
            {
                return std::unexpected(std::move(Ent.error()));
            }
            if (Ent->DepPackageOrdinal == 0U && Ent->LocalDeclRef.isValid())
            {
                NominalDeclIndexToTypeRefs[Ent->LocalDeclRef.RecordIndex].push_back(Ref);
            }
        }
        NominalTypeRefIndexBuilt = true;
        return {};
    }

    std::expected<const hir::TypeLayout*, MetaError> PackageMetadataStore::decodeOrGetLayoutForType(sema::SemaSession& Session, hir::TypeId Type)
    {
        if (const auto* Existing = Session.findComputedLayout(Type))
        {
            return Existing;
        }
        if (const auto KnownTypeRef = findLocalTypeRef(Type))
        {
            auto Dec = decodeOrGetType(Session, *KnownTypeRef);
            if (!Dec)
            {
                return std::unexpected(std::move(Dec.error()));
            }
            return Session.findComputedLayout(Type);
        }
        const auto& Entry = Session.typeTable().get(Type);
        const auto LocalDecl = findLocalDeclRef(Entry.NominalDef);
        if (!LocalDecl)
        {
            return nullptr;
        }
        if (auto Built = buildNominalTypeRefIndex(); !Built)
        {
            return std::unexpected(std::move(Built.error()));
        }
        if (const auto It = NominalDeclIndexToTypeRefs.find(LocalDecl->RecordIndex); It != NominalDeclIndexToTypeRefs.end())
        {
            for (const LocalRef Ref : It->second)
            {
                auto Dec = decodeOrGetType(Session, Ref);
                if (Dec && *Dec == Type)
                {
                    return Session.findComputedLayout(Type);
                }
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
        if (!Rec->readLocalRef(CTypeRef) || !Rec->readBoundedCount(IntroCount))
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ClassVTable", VTableRef.SectionKind, VTableRef.RecordIndex));
        }
        auto ReadMethods = [&](std::uint32_t Count) -> std::expected<std::vector<hir::ResolvedMethodRef>, MetaError>
        {
            if (static_cast<std::size_t>(Count) > Rec->remaining())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated ClassVTable method list", VTableRef.SectionKind, VTableRef.RecordIndex));
            }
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
        if (!Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in ClassVTable", VTableRef.SectionKind, VTableRef.RecordIndex));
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
        if (!Rec->atEnd())
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in StaticInterfaceTable", ITableRef.SectionKind, ITableRef.RecordIndex));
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
} // namespace ink::inkmeta
