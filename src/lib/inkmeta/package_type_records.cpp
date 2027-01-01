#include "ink/inkmeta/package_metadata_store.h"

#include "package_store_error.h"
#include "wire_codec.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/sema/comptime/comptime_value.h"

#include <algorithm>
#include <cstring>

namespace ink::inkmeta
{
    std::expected<const hir::MonomorphKey*, MetaError> PackageMetadataStore::decodeOrGetMonomorphKey(sema::SemaSession& Session, LocalRef InstanceRecordRef)
    {
        if (const auto It = LocalInstanceToSessionKey.find(InstanceRecordRef.RecordIndex); It != LocalInstanceToSessionKey.end())
        {
            return It->second;
        }
        // Iterative 3-state pre-walk on EnclosingInstanceRef chain to prevent host call-stack overflow on cycles.
        std::vector<LocalRef> Chain;
        std::unordered_set<std::uint32_t> Visiting;
        LocalRef Cur = InstanceRecordRef;
        while (!Cur.isNull())
        {
            if (LocalInstanceToSessionKey.contains(Cur.RecordIndex))
            {
                break;
            }
            if (!Cur.isValid() || Cur.SectionKind != MetaSectionKind::Types)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid EnclosingInstanceRef", Cur.SectionKind, Cur.RecordIndex));
            }
            if (!Visiting.insert(Cur.RecordIndex).second || ActiveInstanceDecoding.contains(Cur.RecordIndex))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "cyclic EnclosingInstanceRef chain in InstanceTypeRef", Cur.SectionKind, Cur.RecordIndex));
            }
            Chain.push_back(Cur);
            auto PeekRec = Reader->readRecord(Cur, MetaRecordKind::InstanceTypeRef);
            if (!PeekRec)
            {
                return std::unexpected(std::move(PeekRec.error()));
            }
            LocalRef NextEnc;
            if (!PeekRec->readLocalRef(NextEnc) || !NextEnc.isWellFormed())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid EnclosingInstanceRef", Cur.SectionKind, Cur.RecordIndex));
            }
            Cur = NextEnc;
        }

        const hir::MonomorphKey* LastDecoded = nullptr;
        for (auto It = Chain.rbegin(); It != Chain.rend(); ++It)
        {
            const LocalRef CurRef = *It;
            if (const auto Found = LocalInstanceToSessionKey.find(CurRef.RecordIndex); Found != LocalInstanceToSessionKey.end())
            {
                LastDecoded = Found->second;
                continue;
            }
            const ScopedSetGuard InstGuard(ActiveInstanceDecoding, CurRef.RecordIndex);
            auto Rec = Reader->readRecord(CurRef, MetaRecordKind::InstanceTypeRef);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            LocalRef EnclosingRef;
            if (!Rec->readLocalRef(EnclosingRef) || !EnclosingRef.isWellFormed())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid EnclosingInstanceRef", CurRef.SectionKind, CurRef.RecordIndex));
            }
            const hir::MonomorphKey* ParentInst = nullptr;
            if (!EnclosingRef.isNull())
            {
                const auto PIt = LocalInstanceToSessionKey.find(EnclosingRef.RecordIndex);
                if (PIt == LocalInstanceToSessionKey.end())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "missing decoded EnclosingInstanceRef", CurRef.SectionKind, CurRef.RecordIndex));
                }
                ParentInst = PIt->second;
            }
            auto TplEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, CurRef.SectionKind, CurRef.RecordIndex);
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
            if (!Rec->readBoundedCount(ArgCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CanonicalGenericArgs count", CurRef.SectionKind, CurRef.RecordIndex));
            }
            std::vector<wire::WireGenericArg> RawArgs;
            RawArgs.reserve(ArgCount);
            for (std::uint32_t I = 0U; I < ArgCount; ++I)
            {
                auto Arg = wire::readGenericArgRecord(*Rec, ArtifactPath, CurRef.SectionKind, CurRef.RecordIndex);
                if (!Arg)
                {
                    return std::unexpected(std::move(Arg.error()));
                }
                RawArgs.push_back(std::move(*Arg));
            }

            std::uint32_t FwdCount = 0U;
            if (!Rec->readULEB32(FwdCount) || FwdCount > Rec->remaining())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ForwardModes count", CurRef.SectionKind, CurRef.RecordIndex));
            }
            std::vector<hir::ForwardMode> FwdModes;
            FwdModes.reserve(FwdCount);
            for (std::uint32_t I = 0U; I < FwdCount; ++I)
            {
                std::uint8_t RawMode = 0U;
                if (!Rec->readU8(RawMode) || RawMode > static_cast<std::uint8_t>(hir::ForwardMode::OwnedRvalue))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid ForwardMode byte", CurRef.SectionKind, CurRef.RecordIndex));
                }
                FwdModes.push_back(static_cast<hir::ForwardMode>(RawMode));
            }

            CachedInstanceRefs Cached;
            if (!Rec->atEnd())
            {
                bool HasOutputDecls = false;
                if (!Rec->readBool(HasOutputDecls))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedOutputDeclRefs flag in InstanceTypeRef", CurRef.SectionKind, CurRef.RecordIndex));
                }
                if (HasOutputDecls)
                {
                    std::uint32_t OutCount = 0U;
                    if (!Rec->readBoundedCount(OutCount))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedOutputDeclRefs count", CurRef.SectionKind, CurRef.RecordIndex));
                    }
                    std::vector<WireEntityRef> OutEnts;
                    OutEnts.reserve(OutCount);
                    for (std::uint32_t I = 0U; I < OutCount; ++I)
                    {
                        auto E = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, CurRef.SectionKind, CurRef.RecordIndex);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        OutEnts.push_back(std::move(*E));
                    }
                    Cached.OutputDecls = std::move(OutEnts);
                }
                std::uint32_t ITableCount = 0U;
                std::uint32_t SymCount = 0U;
                std::uint32_t EvalCount = 0U;
                std::uint32_t MatCount = 0U;
                std::uint32_t CtCount = 0U;
                std::uint32_t DetCount = 0U;
                std::uint32_t AttrCount = 0U;
                if (!Rec->readLocalRef(Cached.NominalDetailRef) || !Cached.NominalDetailRef.isWellFormed() || !Rec->readLocalRef(Cached.LayoutRef) || !Cached.LayoutRef.isWellFormed() || !Rec->readLocalRef(Cached.VTableRef) || !Cached.VTableRef.isWellFormed() || !Rec->readBoundedCount(ITableCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InstanceTypeRef cached layout refs", CurRef.SectionKind, CurRef.RecordIndex));
                }
                Cached.InterfaceTableRefs.reserve(ITableCount);
                for (std::uint32_t I = 0U; I < ITableCount; ++I)
                {
                    LocalRef R;
                    if (!Rec->readLocalRef(R) || !R.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid CachedInterfaceTableRef", CurRef.SectionKind, CurRef.RecordIndex));
                    }
                    Cached.InterfaceTableRefs.push_back(R);
                }
                if (!Rec->readLocalRef(Cached.InterfaceIndexRef) || !Cached.InterfaceIndexRef.isWellFormed() || !Rec->readBoundedCount(SymCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedInterfaceIndexRef/CachedMemberSymbolRefs", CurRef.SectionKind, CurRef.RecordIndex));
                }
                Cached.MemberSymbolRefs.reserve(SymCount);
                for (std::uint32_t I = 0U; I < SymCount; ++I)
                {
                    LocalRef R;
                    if (!Rec->readLocalRef(R) || !R.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid CachedMemberSymbolRef", CurRef.SectionKind, CurRef.RecordIndex));
                    }
                    Cached.MemberSymbolRefs.push_back(R);
                }
                if (!Rec->readBoundedCount(EvalCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedEvalBodyRefs count", CurRef.SectionKind, CurRef.RecordIndex));
                }
                Cached.EvalBodyRefs.reserve(EvalCount);
                for (std::uint32_t I = 0U; I < EvalCount; ++I)
                {
                    auto E = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, CurRef.SectionKind, CurRef.RecordIndex);
                    LocalRef IRef;
                    std::uint32_t Depth = 0U;
                    std::string SynthStr;
                    LocalRef BodyRef;
                    if (!E || !Rec->readLocalRef(IRef) || !IRef.isWellFormed() || !Rec->readULEB32(Depth) || !Rec->readFramedString(SynthStr) || !Rec->readLocalRef(BodyRef) || !BodyRef.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedEvalBodyRef entry", CurRef.SectionKind, CurRef.RecordIndex));
                    }
                    const auto Synth = wire::parseSynthLifecycleTagWire(SynthStr);
                    if (!Synth)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown SynthLifecycleTag in CachedEvalBodyRefs", CurRef.SectionKind, CurRef.RecordIndex));
                    }
                    Cached.EvalBodyRefs.emplace_back(std::move(*E), IRef, Depth, *Synth, BodyRef);
                }
                if (!Rec->readBoundedCount(MatCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedStaticMaterializedRefs count", CurRef.SectionKind, CurRef.RecordIndex));
                }
                Cached.StaticMaterializedRefs.reserve(MatCount);
                for (std::uint32_t I = 0U; I < MatCount; ++I)
                {
                    auto E = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, CurRef.SectionKind, CurRef.RecordIndex);
                    LocalRef VRef;
                    if (!E || !Rec->readLocalRef(VRef) || !VRef.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedStaticMaterializedRef", CurRef.SectionKind, CurRef.RecordIndex));
                    }
                    Cached.StaticMaterializedRefs.emplace_back(std::move(*E), VRef);
                }
                if (!Rec->readBoundedCount(CtCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedStaticComptimeConstRefs count", CurRef.SectionKind, CurRef.RecordIndex));
                }
                Cached.StaticComptimeConstRefs.reserve(CtCount);
                for (std::uint32_t I = 0U; I < CtCount; ++I)
                {
                    auto E = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, CurRef.SectionKind, CurRef.RecordIndex);
                    LocalRef VRef;
                    if (!E || !Rec->readLocalRef(VRef) || !VRef.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedStaticComptimeConstRef", CurRef.SectionKind, CurRef.RecordIndex));
                    }
                    Cached.StaticComptimeConstRefs.emplace_back(std::move(*E), VRef);
                }
                if (!Rec->readBoundedCount(DetCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedInstantiatedDetailRefs count", CurRef.SectionKind, CurRef.RecordIndex));
                }
                Cached.InstantiatedDetailRefs.reserve(DetCount);
                for (std::uint32_t I = 0U; I < DetCount; ++I)
                {
                    auto E = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, CurRef.SectionKind, CurRef.RecordIndex);
                    LocalRef DRef;
                    if (!E || !Rec->readLocalRef(DRef) || !DRef.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedInstantiatedDetailRef", CurRef.SectionKind, CurRef.RecordIndex));
                    }
                    Cached.InstantiatedDetailRefs.emplace_back(std::move(*E), DRef);
                }
                if (!Rec->readBoundedCount(AttrCount))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedInstantiatedAttrRefs count", CurRef.SectionKind, CurRef.RecordIndex));
                }
                Cached.InstantiatedAttrRefs.reserve(AttrCount);
                for (std::uint32_t I = 0U; I < AttrCount; ++I)
                {
                    auto E = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, CurRef.SectionKind, CurRef.RecordIndex);
                    std::uint32_t PerDeclCount = 0U;
                    if (!E || !Rec->readBoundedCount(PerDeclCount))
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed CachedInstantiatedAttrRef entry", CurRef.SectionKind, CurRef.RecordIndex));
                    }
                    std::vector<LocalRef> AttrList;
                    AttrList.reserve(PerDeclCount);
                    for (std::uint32_t A = 0U; A < PerDeclCount; ++A)
                    {
                        LocalRef ARef;
                        if (!Rec->readLocalRef(ARef) || !ARef.isValid())
                        {
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid attr ref in CachedInstantiatedAttrRefs", CurRef.SectionKind, CurRef.RecordIndex));
                        }
                        AttrList.push_back(ARef);
                    }
                    Cached.InstantiatedAttrRefs.emplace_back(std::move(*E), std::move(AttrList));
                }
                if (!Rec->readLocalRef(Cached.QueryDepRef) || !Cached.QueryDepRef.isWellFormed() || !Rec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InstanceTypeRef QueryDepRef or trailing bytes", CurRef.SectionKind, CurRef.RecordIndex));
                }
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
            LocalInstanceToSessionKey.emplace(CurRef.RecordIndex, Interned);
            SessionKeyToLocalInstance.emplace(Interned, CurRef);
            DecodedInstanceCaches.emplace(CurRef.RecordIndex, std::move(Cached));
            LastDecoded = Interned;
        }
        return LastDecoded;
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
        if (!Rec->readULEB32(BitWidth) || !Rec->readBool(IsConstQual) || !Rec->readBool(IsComptimeLambda) || !Rec->readFramedString(CodeKindStr) || !Rec->readLocalRef(ElemTypeRef) || !ElemTypeRef.isWellFormed() || !Rec->readULEB128(ArrayLen) || !Rec->readBoundedCount(TupleCount))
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
                if (!SigRec->readFramedString(AbiStr) || !SigRec->readFramedString(SpellStr) || !SigRec->readBool(IsVar) || !SigRec->readLocalRef(RecvRef) || !RecvRef.isWellFormed() || !SigRec->readBoundedCount(PCount))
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
                const auto ParsedAbi = wire::parseAbiKindWire(AbiStr);
                const auto ParsedSpell = wire::parseFuncTypeSpelling(SpellStr);
                if (!ParsedAbi || !ParsedSpell)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown AbiKind or FuncTypeSpelling in Closure CanonicalFuncSig", FuncSigRef.SectionKind, FuncSigRef.RecordIndex));
                }
                hir::SemFuncSig CallSig;
                CallSig.Abi = *ParsedAbi;
                CallSig.Spelling = *ParsedSpell;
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
        if (auto DrainRes = drainDeferredHydrations(Session); !DrainRes)
        {
            return std::unexpected(std::move(DrainRes.error()));
        }
        return Result;
    }

    std::expected<void, MetaError> PackageMetadataStore::drainDeferredHydrations(sema::SemaSession& Session)
    {
        if (!ActiveTypeDecoding.empty() || !ActiveShapeHydration.empty() || !ActiveDetailHydration.empty() || !ActiveDeclResolving.empty() || DrainingDeferredHydrations)
        {
            return {};
        }
        DrainingDeferredHydrations = true;
        struct ScopedDrainGuard final
        {
                bool& Flag;

                ~ScopedDrainGuard()
                {
                    Flag = false;
                }
        };
        const ScopedDrainGuard DrainGuard{DrainingDeferredHydrations};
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
        return {};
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
        const ScopedSetGuard ConstGuard(ActiveConstDecoding, ValueRecordRef.RecordIndex);

        auto Kind = Reader->recordKind(ValueRecordRef);
        if (!Kind)
        {
            return std::unexpected(std::move(Kind.error()));
        }

        sema::ComptimeValue Val;
        if (*Kind == MetaRecordKind::ConstScalarOrString)
        {
            auto Rec = Reader->readRecord(ValueRecordRef, MetaRecordKind::ConstScalarOrString);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            LocalRef TypeRef;
            std::string Variant;
            if (!Rec->readLocalRef(TypeRef) || !TypeRef.isValid() || !Rec->readFramedString(Variant))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstScalarOrString header", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            auto Type = decodeOrGetType(Session, TypeRef);
            if (!Type)
            {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Bits scalar payload", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                // Validate bit width against TypeRef and IntegerBits::MaxBitWidth (schema.md#arch-inkmeta-values).
                const std::uint32_t ExpectedBytes = (Bits + 7U) / 8U;
                if (Bits == 0U || Bits > core::IntegerBits::MaxBitWidth || Raw.size() != ExpectedBytes)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid bit width or byte count in ConstScalarOrString.Bits", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                if ((Bits % 8U) != 0U)
                {
                    const std::uint8_t Mask = static_cast<std::uint8_t>((1U << (Bits % 8U)) - 1U);
                    if ((Raw.back() & ~Mask) != 0U)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "non-zero unused top bits in ConstScalarOrString.Bits", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                }
                if (SemT.Kind == hir::SemTypeKind::Bool)
                {
                    if (Bits != 1U && Bits != 8U)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Bool Bits width mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    Val = sema::ComptimeValue::makeBool(*Type, Raw[0] != 0U);
                }
                else if (SemT.Kind == hir::SemTypeKind::Char)
                {
                    if (Bits != 32U)
                    {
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
                                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "enum Bits width mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                            }
                        }
                    }
                    else if (SemT.Kind != hir::SemTypeKind::ComptimeInt)
                    {
                        const std::uint32_t ExpectedBits = hir::integerBitWidth(SemT, Session.target());
                        if (Bits != ExpectedBits)
                        {
                            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "integer Bits width (" + std::to_string(Bits) + ") does not match type width (" + std::to_string(ExpectedBits) + ")", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                        }
                    }
                    std::array<std::uint64_t, 4> Limbs{};
                    std::memcpy(Limbs.data(), Raw.data(), std::min<std::size_t>(Raw.size(), 32U));
                    const auto IntBits = core::IntegerBits::fromWords(Bits, Limbs);
                    if (!IntBits)
                    {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "Bits payload incompatible with type kind", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
            }
            else if (Variant == "String")
            {
                LocalRef StrRef;
                if (!Rec->readLocalRef(StrRef) || !StrRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid String ref in ConstScalarOrString", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto Text = readUtf8String(StrRef);
                if (!Text)
                {
                    return std::unexpected(std::move(Text.error()));
                }
                Val = (SemT.Kind == hir::SemTypeKind::ComptimeFloat) ? sema::ComptimeValue::makeUntypedFloatLiteral(*Type, std::move(*Text)) : sema::ComptimeValue::makeString(*Type, std::move(*Text));
            }
            else if (Variant == "Bytes")
            {
                LocalRef BlobRef;
                if (!Rec->readLocalRef(BlobRef) || !BlobRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid Bytes ref in ConstScalarOrString", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto Bytes = readBlobBytes(BlobRef);
                if (!Bytes)
                {
                    return std::unexpected(std::move(Bytes.error()));
                }
                Val = sema::ComptimeValue::makePackedAggregate(*Type, std::make_shared<const std::vector<std::uint8_t>>(std::move(*Bytes)));
            }
            else
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown ConstScalarOrString variant '" + Variant + "'", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (!Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "trailing bytes in ConstScalarOrString", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
        }
        else if (*Kind == MetaRecordKind::ConstAggregateOrUnion)
        {
            auto Rec = Reader->readRecord(ValueRecordRef, MetaRecordKind::ConstAggregateOrUnion);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            LocalRef TypeRef;
            std::uint32_t ElemCount = 0U;
            if (!Rec->readLocalRef(TypeRef) || !TypeRef.isValid() || !Rec->readBoundedCount(ElemCount))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstAggregateOrUnion header", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            auto Type = decodeOrGetType(Session, TypeRef);
            if (!Type)
            {
                return std::unexpected(std::move(Type.error()));
            }
            std::vector<sema::ComptimeValue> Elems;
            Elems.reserve(ElemCount);
            for (std::uint32_t I = 0U; I < ElemCount; ++I)
            {
                LocalRef ElemRef;
                if (!Rec->readLocalRef(ElemRef) || !ElemRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid element ref in ConstAggregateOrUnion", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto SubId = decodeOrGetConstVal(Session, ElemRef);
                if (!SubId)
                {
                    return std::unexpected(std::move(SubId.error()));
                }
                Elems.push_back(Session.constValPool().get(*SubId));
            }
            std::uint32_t ActiveUnionIdx = sema::ComptimeValue::InvalidIndex;
            LocalRef DynClassRef;
            bool HasBoundMember = false;
            if (!Rec->readULEB32(ActiveUnionIdx) || !Rec->readLocalRef(DynClassRef) || !DynClassRef.isWellFormed() || !Rec->readBool(HasBoundMember))
            {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HiddenBoundMember", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto ResolvedM = resolveWireEntityRef(Session, *MEnt);
                if (!ResolvedM)
                {
                    return std::unexpected(std::move(ResolvedM.error()));
                }
                HiddenMemberDef = *ResolvedM;
                if (!MInstRef.isNull())
                {
                    auto Inst = decodeOrGetMonomorphKey(Session, MInstRef);
                    if (!Inst)
                    {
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
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HiddenBoundOwnerType or AttrSlot", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (HasAttrSlot && (!Rec->readUuid(AttrUuid) || !Rec->readLocalRef(AttrSlotRef) || !AttrSlotRef.isValid()))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed HiddenAttrRecordSlot", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (!Rec->readLocalRef(StageViewRef) || !StageViewRef.isWellFormed() || !Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StageViewRef in ConstAggregateOrUnion", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }

            if (ActiveUnionIdx != sema::ComptimeValue::InvalidIndex)
            {
                if (Elems.size() != 1U)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "union ConstAggregateOrUnion must contain exactly 1 active element", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                if (const auto* NomInfo = Session.layoutTable().findNominalInfo(*Type))
                {
                    if (!NomInfo->IsUnion || ActiveUnionIdx >= NomInfo->Fields.size())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ActiveUnionFieldIndex out of range or target type is not a union in ConstAggregateOrUnion", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                }
                Val = sema::ComptimeValue::makeUnion(*Type, ActiveUnionIdx, std::move(Elems[0]));
            }
            else
            {
                const auto& SemT = Session.typeTable().get(*Type);
                if (SemT.Kind == hir::SemTypeKind::Array && Elems.size() != SemT.ArrayCount)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "array ConstAggregateOrUnion element count mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                if (SemT.Kind == hir::SemTypeKind::Tuple && Elems.size() != SemT.TupleElements.size())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "tuple ConstAggregateOrUnion element count mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                if (const auto* NomInfo = Session.layoutTable().findNominalInfo(*Type); NomInfo != nullptr && !NomInfo->IsUnion && !Elems.empty() && Elems.size() != NomInfo->Fields.size())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "nominal aggregate ConstAggregateOrUnion field count mismatch", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                Val = sema::ComptimeValue::makeAggregate(*Type, std::move(Elems));
            }
            if (!DynClassRef.isNull())
            {
                auto DT = decodeOrGetType(Session, DynClassRef);
                if (!DT)
                {
                    return std::unexpected(std::move(DT.error()));
                }
                Val.DynamicClassType = *DT;
            }
            if (HasBoundMember && HiddenOwnerTypeRef.isNull())
            {
                if (const auto* MemHdr = Session.findLoadedDeclHeader(HiddenMemberDef); MemHdr != nullptr && MemHdr->OwnerDef.valid())
                {
                    // Member binding on nominal owners must preserve HiddenBoundOwnerType when non-module-level.
                }
            }
            Val.HiddenBoundMemberDef = HiddenMemberDef;
            Val.HiddenBoundMemberInstance = HiddenMemberInst;
            if (!HiddenOwnerTypeRef.isNull())
            {
                auto OT = decodeOrGetType(Session, HiddenOwnerTypeRef);
                if (!OT)
                {
                    return std::unexpected(std::move(OT.error()));
                }
                Val.HiddenBoundOwnerType = *OT;
            }
            if (HasAttrSlot)
            {
                auto SlotId = decodeOrGetAttrRecordSlotId(Session, AttrUuid, AttrSlotRef);
                if (!SlotId)
                {
                    return std::unexpected(std::move(SlotId.error()));
                }
                Val.HiddenAttrRecordSlotId = *SlotId;
            }
            if (!StageViewRef.isNull())
            {
                auto SvId = decodeOrGetStageViewId(Session, StageViewRef);
                if (!SvId)
                {
                    return std::unexpected(std::move(SvId.error()));
                }
                Val.HiddenStageViewIndex = SvId->Index;
            }
        }
        else if (*Kind == MetaRecordKind::ConstMetaHandle)
        {
            auto Rec = Reader->readRecord(ValueRecordRef, MetaRecordKind::ConstMetaHandle);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            LocalRef TypeRef;
            std::string Variant;
            if (!Rec->readLocalRef(TypeRef) || !TypeRef.isValid() || !Rec->readFramedString(Variant))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstMetaHandle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            auto Type = decodeOrGetType(Session, TypeRef);
            if (!Type)
            {
                return std::unexpected(std::move(Type.error()));
            }
            if (Variant == "Type" || Variant == "RuntimeTypeInfoVal")
            {
                LocalRef TargetTRef;
                if (!Rec->readLocalRef(TargetTRef) || !TargetTRef.isValid() || !Rec->atEnd())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Type/RuntimeTypeInfoVal handle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto TargetT = decodeOrGetType(Session, TargetTRef);
                if (!TargetT)
                {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Code handle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                PackageMetadataStore* OriginStore = findInDependencyClosureByBuildUuid(FragUuid);
                if (OriginStore == nullptr)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "missing origin package for CodeFragment handle in verified dependency closure"));
                }
                auto FragId = OriginStore->decodeOrGetCodeFragmentId(Session, FragRef);
                if (!FragId)
                {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AttrInfoHandle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto SlotId = decodeOrGetAttrRecordSlotId(Session, AttrUuid, SlotRef);
                if (!SlotId)
                {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed FuncValue handle", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto FuncDef = resolveWireEntityRef(Session, *MEnt);
                if (!FuncDef)
                {
                    return std::unexpected(std::move(FuncDef.error()));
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
                std::vector<sema::ComptimeValue> Caps;
                for (std::uint32_t I = 0U; I < CapCount; ++I)
                {
                    LocalRef CRef;
                    if (!Rec->readLocalRef(CRef) || !CRef.isValid())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "invalid capture ref in FuncValue", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    auto CId = decodeOrGetConstVal(Session, CRef);
                    if (!CId)
                    {
                        return std::unexpected(std::move(CId.error()));
                    }
                    Caps.push_back(Session.constValPool().get(*CId));
                }
                if (!Rec->atEnd())
                {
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
                        return std::unexpected(std::move(CT.error()));
                    }
                    InlineEnv = std::make_shared<sema::ComptimeValue>(sema::ComptimeValue::makeAggregate(*CT, std::move(Caps)));
                }
                Val = sema::ComptimeValue::makeFuncValue(*Type, EntryPtr, {}, std::move(InlineEnv));
            }
            else
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown ConstMetaHandle variant '" + Variant + "'", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
        }
        else if (*Kind == MetaRecordKind::ConstSymbolicPtrOrSlice)
        {
            auto Rec = Reader->readRecord(ValueRecordRef, MetaRecordKind::ConstSymbolicPtrOrSlice);
            if (!Rec)
            {
                return std::unexpected(std::move(Rec.error()));
            }
            LocalRef TypeRef;
            std::string TargetVariant;
            if (!Rec->readLocalRef(TypeRef) || !TypeRef.isValid() || !Rec->readFramedString(TargetVariant))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstSymbolicPtrOrSlice", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            auto Type = decodeOrGetType(Session, TypeRef);
            if (!Type)
            {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StaticGlobal pointer target", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto GDef = resolveWireEntityRef(Session, *GEnt);
                if (!GDef)
                {
                    return std::unexpected(std::move(GDef.error()));
                }
                Ptr.Origin = sema::PtrOriginKind::StaticGlobal;
                Ptr.TargetSymbolDef = *GDef;
                if (!GInstRef.isNull())
                {
                    auto Inst = decodeOrGetMonomorphKey(Session, GInstRef);
                    if (!Inst)
                    {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed FunctionSym entry tag", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                Ptr.Origin = sema::PtrOriginKind::FunctionSym;
                if (EntryKind == "Declared")
                {
                    auto FEnt = wire::readWireEntityRef(*Rec, *Reader, ArtifactPath, ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex);
                    LocalRef FInstRef;
                    if (!FEnt || !Rec->readLocalRef(FInstRef) || !FInstRef.isWellFormed())
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed Declared FunctionSym", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    auto FDef = resolveWireEntityRef(Session, *FEnt);
                    if (!FDef)
                    {
                        return std::unexpected(std::move(FDef.error()));
                    }
                    Ptr.TargetSymbolDef = *FDef;
                    if (!FInstRef.isNull())
                    {
                        auto Inst = decodeOrGetMonomorphKey(Session, FInstRef);
                        if (!Inst)
                        {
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
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ClosureEntry FunctionSym", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    auto ClosT = decodeOrGetType(Session, ClosTRef);
                    auto TargetFT = decodeOrGetType(Session, TargetFuncTRef);
                    if (!ClosT || !TargetFT)
                    {
                        return std::unexpected(!ClosT ? std::move(ClosT.error()) : std::move(TargetFT.error()));
                    }
                    Ptr.ClosureEntry = sema::ComptimeClosureEntry{*ClosT, *TargetFT};
                }
                else
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "unknown FunctionEntry variant", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
            }
            else if (TargetVariant == "ReadonlySequence" || TargetVariant == "ComptimeReadonlyCopy" || TargetVariant == "RetainedStringBytes")
            {
                std::array<std::uint8_t, 16> SlotUuid{};
                LocalRef SlotRef;
                if (!Rec->readUuid(SlotUuid) || !Rec->readLocalRef(SlotRef) || !SlotRef.isValid())
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed readonly slot pointer target", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                PackageMetadataStore* OriginStore = findInDependencyClosureByBuildUuid(SlotUuid);
                if (OriginStore == nullptr)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::IncompatibleDependency, ArtifactPath, "missing origin package for ComptimeReadonlySlot in verified dependency closure"));
                }
                auto SlotId = OriginStore->decodeOrGetComptimeReadonlySlotId(Session, SlotRef);
                if (!SlotId)
                {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed StaticReadonlyBytes target", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto Bytes = readBlobBytes(BlobRef);
                if (!Bytes)
                {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed AttrRecordSlot pointer target", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                auto SlotId = decodeOrGetAttrRecordSlotId(Session, AttrUuid, SlotRef);
                if (!SlotId)
                {
                    return std::unexpected(std::move(SlotId.error()));
                }
                Ptr.Origin = sema::PtrOriginKind::AttrRecordSlot;
                Ptr.AllocOrBlobId = *SlotId;
            }
            else
            {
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
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed ConstSymbolicPtrOrSlice metadata", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (HasSliceLen && !Rec->readULEB128(SliceLen))
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated SliceLength", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            if (!Rec->readBool(UsesLogical) || !Rec->readULEB128(ByteOff) || !Rec->readULEB128(SlotIdx) || !Rec->readULEB32(PathCount) || PathCount > Rec->remaining())
            {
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
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "truncated SubobjectPath entry", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                Ptr.Position.SubobjectPath.push_back(Step);
            }
            if (!Rec->readULEB128(Ptr.Position.InnerByteOffset) || !Rec->atEnd())
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "malformed InnerByteOffset in ConstSymbolicPtrOrSlice", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            // Validate logical slot, slice length, and inner byte offset bounds for readonly slots and static blobs.
            if (Ptr.Origin == sema::PtrOriginKind::StaticReadonlyBytes)
            {
                const std::uint64_t BlobSize = Session.constValPool().getReadonlyBytes(Ptr.AllocOrBlobId).size();
                if (Ptr.Position.ByteOffset > BlobSize || Ptr.Position.InnerByteOffset > BlobSize || Ptr.Position.ByteOffset + Ptr.Position.InnerByteOffset > BlobSize)
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ConstSymbolicPtrOrSlice offset out of StaticReadonlyBytes bounds", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
                if (HasSliceLen && SliceLen > BlobSize - (Ptr.Position.ByteOffset + Ptr.Position.InnerByteOffset))
                {
                    return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ConstSymbolicPtrOrSlice SliceLength exceeds StaticReadonlyBytes bounds", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                }
            }
            else if (Ptr.Origin == sema::PtrOriginKind::ReadonlySequence || Ptr.Origin == sema::PtrOriginKind::ComptimeReadonlyCopy || Ptr.Origin == sema::PtrOriginKind::RetainedStringBytes)
            {
                const auto& Slot = Session.constValPool().getReadonlySlot(Ptr.AllocOrBlobId);
                if (Ptr.Position.UsesLogicalSlot)
                {
                    if (Ptr.Position.SlotIndex > Slot.LogicalLength)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ConstSymbolicPtrOrSlice SlotIndex exceeds ComptimeReadonlySlot length", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                    if (HasSliceLen && SliceLen > Slot.LogicalLength - Ptr.Position.SlotIndex)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ConstSymbolicPtrOrSlice SliceLength exceeds ComptimeReadonlySlot length", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                }
                if (Ptr.Position.InnerByteOffset > 0ULL)
                {
                    if (const auto* ElemLayout = Session.findComputedLayout(Slot.ElementType); ElemLayout != nullptr && Ptr.Position.InnerByteOffset > ElemLayout->ByteSize)
                    {
                        return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "ConstSymbolicPtrOrSlice InnerByteOffset exceeds element layout size", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
                    }
                }
            }
            else if (Ptr.Origin == sema::PtrOriginKind::Null && HasSliceLen && SliceLen > 0ULL)
            {
                return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "null ConstSymbolicPtrOrSlice cannot have non-zero SliceLength", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
            }
            Ptr.IsReadonly = IsReadonly;
            if (!IfaceRef.isNull())
            {
                auto IT = decodeOrGetType(Session, IfaceRef);
                if (!IT)
                {
                    return std::unexpected(std::move(IT.error()));
                }
                Ptr.TargetInterfaceType = *IT;
            }
            if (!ImplRef.isNull())
            {
                auto ST = decodeOrGetType(Session, ImplRef);
                if (!ST)
                {
                    return std::unexpected(std::move(ST.error()));
                }
                Ptr.InterfaceImplType = *ST;
            }
            Val = HasSliceLen ? sema::ComptimeValue::makeSliceView(*Type, std::move(Ptr), SliceLen) : sema::ComptimeValue::makePointer(*Type, std::move(Ptr));
        }
        else
        {
            return std::unexpected(makeStoreError(MetaErrorKind::InvalidRecordPayload, ArtifactPath, "expected ConstVal record kind", ValueRecordRef.SectionKind, ValueRecordRef.RecordIndex));
        }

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
        if (!Rec->readLocalRef(ElemTypeRef) || !ElemTypeRef.isValid() || !Rec->readBoundedCount(Count))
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
        return Registry.resolveOrDecodeAttrRecordSlot(Session, OriginBuildUuid, OriginSlotRef, this);
    }
} // namespace ink::inkmeta
