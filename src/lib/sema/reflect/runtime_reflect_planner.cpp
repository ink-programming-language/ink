#include "ink/sema/reflect/runtime_reflect_planner.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/layout.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/reflect/comptime_reflect_builder.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/type_key_encoder.h"

#include <algorithm>
#include <unordered_map>

namespace ink::sema
{
    namespace
    {
        std::vector<std::uint8_t> buildFieldIdentityKey(std::span<const std::uint8_t> QueryHostKey, std::span<const std::uint8_t> OwnerKey, std::string_view FieldName)
        {
            std::vector<std::uint8_t> Bytes;
            core::appendFramed(Bytes, QueryHostKey);
            core::appendFramed(Bytes, OwnerKey);
            core::appendFramedString(Bytes, FieldName);
            return Bytes;
        }

        std::vector<std::uint8_t> buildMethodDeclIdentityKey(const SemaSession& Session, const TypeKeyEncoder& Encoder, const ReflectMethodEntry& Entry)
        {
            std::vector<std::uint8_t> Bytes;
            const auto OwnerKey = Encoder.encodeType(Entry.DeclaringOwnerType);
            core::appendFramed(Bytes, OwnerKey.Bytes);
            const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Entry.SelectedMethod.MethodDef);
            const std::string_view MethodName = (Hdr && Hdr->Name != core::NAME_None) ? core::NamePool::instance().text(Hdr->Name) : std::string_view{};
            core::appendFramedString(Bytes, MethodName);
            const SemFunctionDetail* FnDet = Session.findFunctionDetail(Entry.SelectedMethod.MethodDef, Entry.SelectedMethod.InstanceKey);
            if (!FnDet && Entry.SelectedMethod.InstanceKey != nullptr)
            {
                FnDet = Session.findFunctionDetail(Entry.SelectedMethod.MethodDef, nullptr);
            }
            if (FnDet != nullptr)
            {
                const auto& Sig = FnDet->Signature;
                Bytes.push_back(static_cast<std::uint8_t>(Sig.HasReceiver ? 1U : 0U));
                if (Sig.HasReceiver)
                {
                    const auto RecvKey = Encoder.encodeType(Sig.CanonicalSig.ReceiverType);
                    core::appendFramed(Bytes, RecvKey.Bytes);
                }
                core::appendLeb128(Bytes, Sig.Params.size());
                for (const SemParamDetail& P : Sig.Params)
                {
                    const auto PKey = Encoder.encodeType(P.Type);
                    core::appendFramed(Bytes, PKey.Bytes);
                    Bytes.push_back(static_cast<std::uint8_t>(P.IsAnonymous ? 1U : 0U));
                    if (!P.IsAnonymous && P.Name != core::NAME_None)
                    {
                        core::appendFramedString(Bytes, core::NamePool::instance().text(P.Name));
                    }
                    else
                    {
                        core::appendLeb128(Bytes, 0U);
                    }
                }
            }
            if (Entry.SourceInterface.valid())
            {
                Bytes.push_back(1U);
                const auto IfaceKey = Encoder.encodeType(Entry.SourceInterface);
                core::appendFramed(Bytes, IfaceKey.Bytes);
            }
            else
            {
                Bytes.push_back(0U);
            }
            return Bytes;
        }

        std::vector<std::uint8_t> buildVariantIdentityKey(std::span<const std::uint8_t> EnumTypeKey, bool IsSigned, std::int64_t SignedVal, std::uint64_t UnsignedVal)
        {
            std::vector<std::uint8_t> Bytes;
            core::appendFramed(Bytes, EnumTypeKey);
            Bytes.push_back(IsSigned ? 1U : 0U);
            const std::uint64_t Raw = IsSigned ? static_cast<std::uint64_t>(SignedVal) : UnsignedVal;
            for (std::size_t Shift = 0U; Shift < 64U; Shift += 8U)
            {
                Bytes.push_back(static_cast<std::uint8_t>((Raw >> Shift) & 0xFFU));
            }
            return Bytes;
        }
    } // namespace

    RuntimeReflectPlanner::RuntimeReflectPlanner(SemaSession& Session) noexcept
        : Session(Session)
    {
    }

    bool RuntimeReflectPlanner::typeHasReflectMetadata(const SemaSession& Session, hir::TypeId Type) noexcept
    {
        INK_RETURN_IF(!Type.valid() || !Session.typeTable().contains(Type), false);
        const hir::SemType& T = Session.typeTable().get(Type);
        if (T.Kind != hir::SemTypeKind::Nominal && T.Kind != hir::SemTypeKind::NominalInstance)
        {
            return false;
        }
        if (!T.NominalDef.valid() || hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsComptimeOnly | hir::TypeFlags::IsOpaqueFfi))
        {
            return false;
        }
        const DeclAttrSummary* Attrs = nullptr;
        if (T.InstanceKey != nullptr)
        {
            if (const auto* InstAttrs = Session.findInstantiatedAttrs(T.NominalDef, T.InstanceKey))
            {
                Attrs = InstAttrs->DecodedAttrs;
            }
        }
        if (Attrs == nullptr)
        {
            Attrs = Session.findDecodedHeaderAttrs(T.NominalDef);
        }
        return Attrs != nullptr && Attrs->IsReflect;
    }

    TypeDescRecord RuntimeReflectPlanner::buildTypeDesc(hir::TypeId Type, ReflectMetadataLinkage Linkage, bool HasRttiMetadata) const
    {
        TypeKeyEncoder Encoder(Session);
        const auto Key = Encoder.encodeAndCacheType(Type);
        const auto& T = Session.typeTable().get(Type);
        const auto* Info = Session.layoutTable().findNominalInfo(Type);
        const auto* Layout = Session.findComputedLayout(Type);
        const auto* Hier = Session.findNominalHierarchy(Type);

        TypeDescRecord Rec;
        Rec.TargetType = Type;
        Rec.TypeKindOrdinal = static_cast<std::uint32_t>(classifyReflectTypeKind(Session, Type));
        Rec.DirectBaseType = Info ? Info->DirectBaseType : hir::TypeId{};
        Rec.TypeKeyHash64 = Key.Hash64;
        Rec.TypeKeyBytes = Key.Bytes;
        Rec.Size = Layout ? Layout->ByteSize : 0U;
        Rec.Align = Layout ? Layout->ByteAlign : 1U;
        Rec.HasRttiMetadata = HasRttiMetadata;
        Rec.Linkage = Linkage;

        if (Hier && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface))
        {
            for (const hir::TypeId Iface : Hier->AllInterfaces)
            {
                const auto IKey = Encoder.encodeAndCacheType(Iface);
                Rec.InterfaceIndex.push_back({Iface, IKey.Hash64, IKey.Bytes});
            }
            std::sort(Rec.InterfaceIndex.begin(), Rec.InterfaceIndex.end(), [](const InterfaceIndexEntryRecord& A, const InterfaceIndexEntryRecord& B)
                      {
                          INK_RETURN_IF(A.InterfaceTypeKeyHash64 != B.InterfaceTypeKeyHash64, A.InterfaceTypeKeyHash64 < B.InterfaceTypeKeyHash64);
                          return A.InterfaceTypeKeyBytes < B.InterfaceTypeKeyBytes;
                      });
        }
        return Rec;
    }

    std::vector<RuntimeTagRecord> RuntimeReflectPlanner::collectRuntimeTags(std::span<const AppliedAttribute> Attrs, RuntimeTagTargetKind TargetKind, std::span<const std::uint8_t> TargetIdentityKeyBytes, const std::unordered_set<hir::TypeId>& ReflectTypeSet) const
    {
        std::vector<RuntimeTagRecord> Out;
        TypeKeyEncoder Encoder(Session);
        const std::uint64_t TargetHash = TypeKeyEncoder::computeFnv1a64(TargetIdentityKeyBytes);
        std::unordered_map<hir::TypeId, std::uint32_t> OccurrenceByRecordType;

        for (const AppliedAttribute& Attr : Attrs)
        {
            if (Attr.Retention != AttrRetentionKind::Runtime || !Attr.MaterializedRuntimeTagVal.valid() || !Attr.AttrDefId.valid())
            {
                continue;
            }
            const ComptimeValue& MatVal = Session.constValPool().get(Attr.MaterializedRuntimeTagVal);
            const hir::TypeId RecordType = MatVal.Type;
            if (!RecordType.valid())
            {
                continue;
            }
            const auto RecKey = Encoder.encodeAndCacheType(RecordType);
            RuntimeTagRecord Tag;
            Tag.AttrName = extractAttributeShortName(Session, Attr);
            Tag.TargetKind = TargetKind;
            Tag.TargetIdentityKeyHash64 = TargetHash;
            Tag.TargetIdentityKeyBytes.assign(TargetIdentityKeyBytes.begin(), TargetIdentityKeyBytes.end());
            Tag.RecordType = RecordType;
            Tag.RecordTypeKeyHash64 = RecKey.Hash64;
            Tag.RecordTypeKeyBytes = RecKey.Bytes;
            Tag.TagTypeHasRtti = ReflectTypeSet.contains(RecordType) || typeHasReflectMetadata(Session, RecordType);
            Tag.MaterializedRecordConst = Attr.MaterializedRuntimeTagVal;
            Tag.TypeOccurrence = OccurrenceByRecordType[RecordType]++;
            Out.push_back(std::move(Tag));
        }
        return Out;
    }

    std::expected<RuntimeTypeMetadataRecord, core::Diagnostic> RuntimeReflectPlanner::buildTypeMetadata(hir::TypeId Type, ReflectMetadataLinkage Linkage, const std::unordered_set<hir::TypeId>& ReflectTypeSet, std::optional<std::uint64_t> NameLimitOverride) const
    {
        const auto& T = Session.typeTable().get(Type);
        const SemDeclHeader* NomHdr = T.NominalDef.valid() ? Session.findLoadedDeclHeader(T.NominalDef) : nullptr;
        const core::SourceId DiagSrc = NomHdr ? NomHdr->Origin.Source : core::SourceId{};
        const core::SourceRange DiagSpan = NomHdr ? NomHdr->Origin.Span : core::SourceRange{};

        auto CanonicalName = formatReflectTypeName(Session, Type, DiagSrc, DiagSpan, NameLimitOverride);
        if (!CanonicalName)
        {
            return std::unexpected(std::move(CanonicalName.error()));
        }

        TypeKeyEncoder Encoder(Session);
        const auto HostKey = Encoder.encodeAndCacheType(Type);
        const auto* NomInfo = Session.layoutTable().findNominalInfo(Type);
        const auto* Layout = Session.findComputedLayout(Type);
        const bool IsInterface = hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface);
        const ReflectTypeKind KindOrd = classifyReflectTypeKind(Session, Type);

        RuntimeTypeMetadataRecord Meta;
        Meta.TargetType = Type;
        Meta.Linkage = Linkage;
        Meta.CanonicalName = std::move(*CanonicalName);
        Meta.TypeKindOrdinal = static_cast<std::uint32_t>(KindOrd);
        Meta.Size = IsInterface ? 0U : (Layout ? Layout->ByteSize : 0U);
        Meta.Align = IsInterface ? 0U : (Layout ? Layout->ByteAlign : 0U);
        Meta.TypeKeyHash64 = HostKey.Hash64;
        Meta.TypeKeyBytes = HostKey.Bytes;

        // Direct base reflection handle ONLY if direct base itself has #[reflect] (never skip unannotated intermediate base!).
        if (NomInfo && NomInfo->DirectBaseType.valid() && (ReflectTypeSet.contains(NomInfo->DirectBaseType) || typeHasReflectMetadata(Session, NomInfo->DirectBaseType)))
        {
            Meta.DirectBaseReflectType = NomInfo->DirectBaseType;
        }

        // Interfaces filtered by #[reflect], preserving reflect-interfaces order.
        std::vector<hir::TypeId> DirectIfaces;
        std::vector<hir::TypeId> AllIfaces;
        computeReflectInterfaceLists(Session, Type, DirectIfaces, AllIfaces);
        for (const hir::TypeId I : DirectIfaces)
        {
            if (ReflectTypeSet.contains(I) || typeHasReflectMetadata(Session, I))
            {
                Meta.DirectReflectInterfaces.push_back(I);
            }
        }
        for (const hir::TypeId I : AllIfaces)
        {
            if (ReflectTypeSet.contains(I) || typeHasReflectMetadata(Session, I))
            {
                Meta.AllReflectInterfaces.push_back(I);
            }
        }

        // Fields (all instance fields including those from unannotated base classes).
        if (NomInfo != nullptr && KindOrd != ReflectTypeKind::Enum && !IsInterface)
        {
            const bool HostPacked = Layout != nullptr && Layout->IsPacked;
            for (std::size_t I = 0U; I < NomInfo->Fields.size(); ++I)
            {
                const hir::FieldMeta& F = NomInfo->Fields[I];
                const SemDeclHeader* FHdr = Session.findLoadedDeclHeader(F.FieldDef);
                const auto OwnerKey = Encoder.encodeAndCacheType(F.OwnerType);
                const auto FieldKey = Encoder.encodeAndCacheType(F.FieldType);
                const auto* OwnerLayout = Session.findComputedLayout(F.OwnerType);
                const bool OwnerPacked = (OwnerLayout && OwnerLayout->IsPacked) || HostPacked;

                RuntimeFieldRecord FRec;
                FRec.Name = std::string(core::NamePool::instance().text(F.Name));
                FRec.QueryHostType = Type;
                FRec.QueryHostTypeKeyHash64 = HostKey.Hash64;
                FRec.QueryHostTypeKeyBytes = HostKey.Bytes;
                FRec.FieldType = F.FieldType;
                FRec.OwnerType = F.OwnerType;
                FRec.FieldTypeKeyHash64 = FieldKey.Hash64;
                FRec.FieldTypeKeyBytes = FieldKey.Bytes;
                FRec.OwnerTypeKeyHash64 = OwnerKey.Hash64;
                FRec.OwnerTypeKeyBytes = OwnerKey.Bytes;
                if (Layout != nullptr && I < Layout->Fields.size())
                {
                    FRec.Offset = Layout->Fields[I].ByteOffset;
                    FRec.Size = Layout->Fields[I].ByteSize;
                    FRec.EffectiveAlign = Layout->Fields[I].EffectiveAlign;
                }
                FRec.FieldTypeHasRtti = ReflectTypeSet.contains(F.FieldType) || typeHasReflectMetadata(Session, F.FieldType);
                FRec.IsPublic = FHdr != nullptr && FHdr->Visibility == frontend::ast::VisibilityKind::Public;
                FRec.IsConst = F.IsConst;
                FRec.IsMutable = F.IsMutableAttr;
                FRec.IsPacked = OwnerPacked;
                FRec.IsRef = F.IsRef;
                if (FHdr != nullptr)
                {
                    const auto FIdBytes = buildFieldIdentityKey(HostKey.Bytes, OwnerKey.Bytes, FRec.Name);
                    std::span<const AppliedAttribute> FieldAttrs = FHdr->AppliedAttrs;
                    if (T.InstanceKey != nullptr)
                    {
                        if (const auto* InstA = Session.findInstantiatedAttrs(F.FieldDef, T.InstanceKey); InstA != nullptr && !InstA->AppliedAttrs.empty())
                        {
                            FieldAttrs = InstA->AppliedAttrs;
                        }
                    }
                    FRec.Tags = collectRuntimeTags(FieldAttrs, RuntimeTagTargetKind::Field, FIdBytes, ReflectTypeSet);
                }
                Meta.Fields.push_back(std::move(FRec));
            }
        }

        // Methods (non-generic runtime methods in shared reflect-members order).
        for (const ReflectMethodEntry& Entry : collectOrderedReflectMethods(Session, Type))
        {
            const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(Entry.SelectedMethod.MethodDef);
            if (MHdr == nullptr || MHdr->IsTemplate || MHdr->IsComptime)
            {
                continue;
            }
            const SemFunctionDetail* FnDet = Session.findFunctionDetail(Entry.SelectedMethod.MethodDef, Entry.SelectedMethod.InstanceKey);
            if (!FnDet && Entry.SelectedMethod.InstanceKey != nullptr)
            {
                FnDet = Session.findFunctionDetail(Entry.SelectedMethod.MethodDef, nullptr);
            }
            if (FnDet == nullptr || FnDet->IsComptimeOnly)
            {
                continue;
            }
            RuntimeMethodRecord MRec;
            MRec.Name = MHdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(MHdr->Name)) : std::string{};
            MRec.QueryHostType = Type;
            MRec.QueryHostTypeKeyHash64 = HostKey.Hash64;
            MRec.QueryHostTypeKeyBytes = HostKey.Bytes;
            MRec.SelectedMethod = Entry.SelectedMethod;
            MRec.DeclaringOwnerType = Entry.DeclaringOwnerType;
            MRec.DeclIdentityKey = buildMethodDeclIdentityKey(Session, Encoder, Entry);
            MRec.DeclIdentityKeyHash64 = TypeKeyEncoder::computeFnv1a64(MRec.DeclIdentityKey);
            MRec.SourceInterface = Entry.SourceInterface;
            if (Entry.SourceInterface.valid())
            {
                const auto SKey = Encoder.encodeAndCacheType(Entry.SourceInterface);
                MRec.SourceIfaceKeyHash64 = SKey.Hash64;
                MRec.SourceIfaceKeyBytes = SKey.Bytes;
                MRec.SourceIfaceHasRtti = ReflectTypeSet.contains(Entry.SourceInterface) || typeHasReflectMetadata(Session, Entry.SourceInterface);
            }
            MRec.IsPublic = MHdr->Visibility == frontend::ast::VisibilityKind::Public || Entry.IsAdoptedDefault || hir::hasTypeFlag(Session.typeTable().get(Entry.DeclaringOwnerType).Flags, hir::TypeFlags::IsInterface);
            MRec.IsStatic = MHdr->IsStatic;
            MRec.IsVirtual = Entry.IsEffectiveVirtual;
            MRec.ParamCount = static_cast<std::uint32_t>(FnDet->Signature.Params.size());
            std::vector<std::uint8_t> MethodTagTargetBytes;
            core::appendFramed(MethodTagTargetBytes, HostKey.Bytes);
            core::appendFramed(MethodTagTargetBytes, MRec.DeclIdentityKey);
            std::span<const AppliedAttribute> MethodAttrs = MHdr->AppliedAttrs;
            if (Entry.SelectedMethod.InstanceKey != nullptr)
            {
                if (const auto* InstA = Session.findInstantiatedAttrs(Entry.SelectedMethod.MethodDef, Entry.SelectedMethod.InstanceKey); InstA != nullptr && !InstA->AppliedAttrs.empty())
                {
                    MethodAttrs = InstA->AppliedAttrs;
                }
            }
            MRec.Tags = collectRuntimeTags(MethodAttrs, RuntimeTagTargetKind::Method, MethodTagTargetBytes, ReflectTypeSet);
            Meta.Methods.push_back(std::move(MRec));
        }

        // Enum variants & tagStorageIsSigned.
        if (KindOrd == ReflectTypeKind::Enum && NomInfo != nullptr)
        {
            if (Layout != nullptr && Layout->EnumStorageType.valid())
            {
                Meta.TagStorageIsSigned = hir::isSignedIntegerType(Session.typeTable().get(Layout->EnumStorageType));
            }
            const hir::TypeId TagTy = NomInfo->EnumTagType.valid() ? NomInfo->EnumTagType : Session.typeTable().builtinInt(64U, hir::Signedness::Signed);
            const bool TagIsSigned = hir::isSignedIntegerType(Session.typeTable().get(TagTy));
            if (const ExpandedContainer* Cont = Session.findExpandedContainer(T.NominalDef, T.InstanceKey))
            {
                for (const hir::DefId MDef : Cont->OrderedDecls)
                {
                    const SemDeclHeader* VHdr = Session.findLoadedDeclHeader(MDef);
                    if (!VHdr || VHdr->Kind != SemDeclKind::EnumVariant)
                    {
                        continue;
                    }
                    const SemEnumVariantDetail* VDet = Session.findEnumVariantDetail(MDef);
                    RuntimeVariantRecord VRec;
                    VRec.Name = VHdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(VHdr->Name)) : std::string{};
                    VRec.EnumType = Type;
                    VRec.EnumTypeKeyHash64 = HostKey.Hash64;
                    VRec.EnumTypeKeyBytes = HostKey.Bytes;
                    VRec.IsSigned = TagIsSigned;
                    if (VDet != nullptr)
                    {
                        if (TagIsSigned)
                        {
                            VRec.SignedVal = VDet->Discriminant.tryGetInt64().value_or(0);
                            VRec.UnsignedVal = static_cast<std::uint64_t>(VRec.SignedVal);
                        }
                        else
                        {
                            VRec.UnsignedVal = VDet->Discriminant.tryGetUInt64().value_or(0U);
                            VRec.SignedVal = static_cast<std::int64_t>(VRec.UnsignedVal);
                        }
                    }
                    const auto VIdBytes = buildVariantIdentityKey(HostKey.Bytes, VRec.IsSigned, VRec.SignedVal, VRec.UnsignedVal);
                    std::span<const AppliedAttribute> VarAttrs = VHdr->AppliedAttrs;
                    if (T.InstanceKey != nullptr)
                    {
                        if (const auto* InstA = Session.findInstantiatedAttrs(MDef, T.InstanceKey); InstA != nullptr && !InstA->AppliedAttrs.empty())
                        {
                            VarAttrs = InstA->AppliedAttrs;
                        }
                    }
                    VRec.Tags = collectRuntimeTags(VarAttrs, RuntimeTagTargetKind::Variant, VIdBytes, ReflectTypeSet);
                    Meta.Variants.push_back(std::move(VRec));
                }
            }
        }

        // Type-level runtime tags.
        if (NomHdr != nullptr)
        {
            std::span<const AppliedAttribute> TypeAttrs = NomHdr->AppliedAttrs;
            if (T.InstanceKey != nullptr)
            {
                if (const auto* InstA = Session.findInstantiatedAttrs(T.NominalDef, T.InstanceKey); InstA != nullptr && !InstA->AppliedAttrs.empty())
                {
                    TypeAttrs = InstA->AppliedAttrs;
                }
            }
            Meta.Tags = collectRuntimeTags(TypeAttrs, RuntimeTagTargetKind::Type, HostKey.Bytes, ReflectTypeSet);
        }

        return Meta;
    }

    std::unique_ptr<RuntimeReflectPlan> RuntimeReflectPlanner::buildPlan(std::span<const PlannedTypeEntry> RuntimeTypes, std::span<const PlannedTypeEntry> ReflectTypes, std::optional<std::uint64_t> NameLimitOverride) const
    {
        auto Plan = std::make_unique<RuntimeReflectPlan>();
        std::unordered_set<hir::TypeId> ReflectTypeSet;
        ReflectTypeSet.reserve(ReflectTypes.size());
        for (const auto& Entry : ReflectTypes)
        {
            ReflectTypeSet.insert(Entry.Type);
        }

        // Emit TypeDescRecord for every reachable runtime type (plus any #[reflect] type not already listed).
        std::unordered_set<hir::TypeId> SeenDescs;
        for (const auto& Entry : RuntimeTypes)
        {
            if (SeenDescs.insert(Entry.Type).second)
            {
                Plan->addTypeDesc(buildTypeDesc(Entry.Type, Entry.Linkage, ReflectTypeSet.contains(Entry.Type)));
            }
        }
        for (const auto& Entry : ReflectTypes)
        {
            if (SeenDescs.insert(Entry.Type).second)
            {
                Plan->addTypeDesc(buildTypeDesc(Entry.Type, Entry.Linkage, true));
            }
        }

        // Emit full RuntimeTypeMetadataRecord for every reachable #[reflect] type.
        for (const auto& Entry : ReflectTypes)
        {
            auto Meta = buildTypeMetadata(Entry.Type, Entry.Linkage, ReflectTypeSet, NameLimitOverride);
            if (!Meta)
            {
                Session.diagEmitter().emitErrorDiagnostic(std::move(Meta.error()));
                return nullptr;
            }
            Plan->addTypeMetadata(std::move(*Meta));
        }
        return Plan;
    }
} // namespace ink::sema
