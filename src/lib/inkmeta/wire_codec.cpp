#include "wire_codec.h"

#include "ink/core/support/macro_utils.h"
#include "ink/inkmeta/manifest_lite.h"

#include <algorithm>

namespace ink::inkmeta::wire
{
    MetaError makeWireError(std::string_view ArtifactPath, std::string Message, MetaSectionKind Section, std::uint32_t RecordIndex, std::uint64_t Offset)
    {
        MetaError Error;
        Error.Kind = MetaErrorKind::InvalidRecordPayload;
        Error.ArtifactPath = std::string(ArtifactPath);
        Error.Message = std::move(Message);
        Error.Section = Section;
        Error.RecordIndex = RecordIndex;
        Error.ByteOffset = Offset;
        return Error;
    }

    const WireField* findField(std::span<const WireField> Fields, std::string_view Name) noexcept
    {
        const auto It = std::lower_bound(Fields.begin(), Fields.end(), Name, [](const WireField& Entry, std::string_view Key)
                                         {
                                             return Entry.Name < Key;
                                         });
        if (It != Fields.end() && It->Name == Name)
        {
            return &(*It);
        }
        return nullptr;
    }

    WireAtom WireAtom::makeNull() noexcept
    {
        return WireAtom{};
    }

    WireAtom WireAtom::makeBool(bool Value) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Bool;
        Atom.Payload = Value;
        return Atom;
    }

    WireAtom WireAtom::makeUnsigned(std::uint64_t Value) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Unsigned;
        Atom.Payload = Value;
        return Atom;
    }

    WireAtom WireAtom::makeSigned(std::int64_t Value) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Signed;
        Atom.Payload = Value;
        return Atom;
    }

    WireAtom WireAtom::makeEnum(std::string Name)
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Enum;
        Atom.Payload = std::move(Name);
        return Atom;
    }

    WireAtom WireAtom::makeName(LocalRef StrRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Name;
        Atom.Payload = StrRef;
        return Atom;
    }

    WireAtom WireAtom::makeBlob(LocalRef BlobRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Blob;
        Atom.Payload = BlobRef;
        return Atom;
    }

    WireAtom WireAtom::makeTokenOrigin(LocalRef OriginRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::TokenOrigin;
        Atom.Payload = OriginRef;
        return Atom;
    }

    WireAtom WireAtom::makeNodeOrdinal(std::uint32_t Ordinal) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::NodeOrdinal;
        Atom.Payload = Ordinal;
        return Atom;
    }

    WireAtom WireAtom::makeEntityRef(WireEntityRef Entity)
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::EntityRef;
        Atom.Payload = std::move(Entity);
        return Atom;
    }

    WireAtom WireAtom::makeCanonicalType(LocalRef TypeRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::CanonicalType;
        Atom.Payload = TypeRef;
        return Atom;
    }

    WireAtom WireAtom::makeInstanceTypeRef(LocalRef InstRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::InstanceTypeRef;
        Atom.Payload = InstRef;
        return Atom;
    }

    WireAtom WireAtom::makeValue(LocalRef ValRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Value;
        Atom.Payload = ValRef;
        return Atom;
    }

    WireAtom WireAtom::makeQuoteTemplate(LocalRef QuoteRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::QuoteTemplate;
        Atom.Payload = QuoteRef;
        return Atom;
    }

    WireAtom WireAtom::makeFragmentRef(std::array<std::uint8_t, 16> BuildUuid, LocalRef FragRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::FragmentRef;
        Atom.Payload = WireOriginQualifiedRef{BuildUuid, FragRef};
        return Atom;
    }

    WireAtom WireAtom::makeHygieneContext(LocalRef HygieneRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::HygieneContext;
        Atom.Payload = HygieneRef;
        return Atom;
    }

    WireAtom WireAtom::makeSequence(std::vector<WireAtom> Items)
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Sequence;
        Atom.Payload = std::move(Items);
        return Atom;
    }

    WireAtom WireAtom::makeRecord(std::vector<WireField> Fields)
    {
        std::sort(Fields.begin(), Fields.end(), [](const WireField& A, const WireField& B)
                  {
                      return A.Name < B.Name;
                  });
        WireAtom Atom;
        Atom.Tag = AtomTag::Record;
        Atom.Payload = std::move(Fields);
        return Atom;
    }

    WireAtom WireAtom::makeSubstitution(std::array<std::uint8_t, 16> BuildUuid, LocalRef SubRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Substitution;
        Atom.Payload = WireOriginQualifiedRef{BuildUuid, SubRef};
        return Atom;
    }

    WireAtom WireAtom::makeSourceFile(LocalRef SourceFileRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::SourceFile;
        Atom.Payload = SourceFileRef;
        return Atom;
    }

    WireAtom WireAtom::makeRawContractBytes(std::vector<std::uint8_t> Bytes)
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::RawContractBytes;
        Atom.Payload = std::move(Bytes);
        return Atom;
    }

    void writeWireEntityRef(RecordPayloadWriter& Out, const WireEntityRef& Entity, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob)
    {
        Out.writeU16LE(Entity.DepPackageOrdinal);
        if (Entity.DepPackageOrdinal == 0U)
        {
            Out.writeLocalRef(Entity.LocalDeclRef);
        }
        else
        {
            Out.writeLocalRef(InternStr(Entity.ModulePath));
            Out.writeLocalRef(InternBlob(Entity.StableDeclKey));
        }
    }

    std::expected<WireEntityRef, MetaError> readWireEntityRef(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex)
    {
        WireEntityRef Entity;
        if (!In.readU16LE(Entity.DepPackageOrdinal))
        {
            return std::unexpected(makeWireError(ArtifactPath, "truncated EntityRef DepPackageOrdinal", Section, RecordIndex, In.cursor()));
        }
        if (Entity.DepPackageOrdinal == 0U)
        {
            if (!In.readLocalRef(Entity.LocalDeclRef) || !Entity.LocalDeclRef.isValid())
            {
                return std::unexpected(makeWireError(ArtifactPath, "invalid local EntityRef DeclHeader reference", Section, RecordIndex, In.cursor()));
            }
            return Entity;
        }
        LocalRef ModStrRef;
        LocalRef KeyBlobRef;
        if (!In.readLocalRef(ModStrRef) || !ModStrRef.isValid() || !In.readLocalRef(KeyBlobRef) || !KeyBlobRef.isValid())
        {
            return std::unexpected(makeWireError(ArtifactPath, "invalid cross-package EntityRef references", Section, RecordIndex, In.cursor()));
        }
        auto ModStr = readContainerUtf8String(Container, ModStrRef, ArtifactPath);
        if (!ModStr)
        {
            return std::unexpected(std::move(ModStr.error()));
        }
        auto KeyBytes = readContainerBlobBytes(Container, KeyBlobRef, ArtifactPath);
        if (!KeyBytes)
        {
            return std::unexpected(std::move(KeyBytes.error()));
        }
        Entity.ModulePath = std::move(*ModStr);
        Entity.StableDeclKey = std::move(*KeyBytes);
        return Entity;
    }

    void writeAtom(RecordPayloadWriter& Out, const WireAtom& RootAtom, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob)
    {
        struct WriteFrame
        {
                enum class Kind : std::uint8_t
                {
                    Atom,
                    FieldHeaderAndAtom,
                };

                Kind Mode = Kind::Atom;
                const WireAtom* AtomPtr = nullptr;
                const WireField* FieldPtr = nullptr;
        };

        std::vector<WriteFrame> Stack;
        Stack.push_back({WriteFrame::Kind::Atom, &RootAtom, nullptr});
        while (!Stack.empty())
        {
            const WriteFrame Frame = Stack.back();
            Stack.pop_back();

            const WireAtom* Atom = Frame.AtomPtr;
            if (Frame.Mode == WriteFrame::Kind::FieldHeaderAndAtom)
            {
                Out.writeFramedString(Frame.FieldPtr->Name);
                Atom = &Frame.FieldPtr->Value;
            }
            Out.writeU8(static_cast<std::uint8_t>(Atom->Tag));
            switch (Atom->Tag)
            {
            case AtomTag::Null:
                break;
            case AtomTag::Bool:
                Out.writeBool(Atom->asBool());
                break;
            case AtomTag::Unsigned:
                Out.writeULEB128(Atom->asUnsigned());
                break;
            case AtomTag::Signed:
                Out.writeSLEB128(Atom->asSigned());
                break;
            case AtomTag::Enum:
                Out.writeFramedString(Atom->asEnum());
                break;
            case AtomTag::Name:
            case AtomTag::Blob:
            case AtomTag::TokenOrigin:
            case AtomTag::CanonicalType:
            case AtomTag::InstanceTypeRef:
            case AtomTag::Value:
            case AtomTag::QuoteTemplate:
            case AtomTag::HygieneContext:
            case AtomTag::SourceFile:
                Out.writeLocalRef(Atom->asRef());
                break;
            case AtomTag::NodeOrdinal:
                Out.writeULEB32(Atom->asNodeOrdinal());
                break;
            case AtomTag::EntityRef:
                writeWireEntityRef(Out, Atom->asEntity(), InternStr, InternBlob);
                break;
            case AtomTag::FragmentRef:
            case AtomTag::Substitution:
                Out.writeUuid(Atom->asQualified().OriginBuildUuid);
                Out.writeLocalRef(Atom->asQualified().Ref);
                break;
            case AtomTag::RawContractBytes:
                Out.writeFramedBytes(Atom->asRawBytes());
                break;
            case AtomTag::Sequence:
                {
                    const auto Seq = Atom->asSequence();
                    Out.writeULEB32(static_cast<std::uint32_t>(Seq.size()));
                    for (std::size_t I = Seq.size(); I > 0U; --I)
                    {
                        Stack.push_back({WriteFrame::Kind::Atom, &Seq[I - 1U], nullptr});
                    }
                    break;
                }
            case AtomTag::Record:
                {
                    const auto Rec = Atom->asRecord();
                    Out.writeULEB32(static_cast<std::uint32_t>(Rec.size()));
                    for (std::size_t I = Rec.size(); I > 0U; --I)
                    {
                        Stack.push_back({WriteFrame::Kind::FieldHeaderAndAtom, nullptr, &Rec[I - 1U]});
                    }
                    break;
                }
            }
        }
    }

    std::expected<WireAtom, MetaError> readAtom(RecordPayloadReader& In, const InkMetaContainerReader* Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes)
    {
        struct ReadFrame
        {
                bool IsRecord = false;
                std::uint32_t Remaining = 0U;
                WireAtom Target;
                std::string PendingFieldName;
        };

        std::vector<ReadFrame> Stack;
        std::uint64_t ReservedTailBytes = 0ULL;
        auto CommitAtom = [&](WireAtom Completed) -> std::optional<WireAtom>
        {
            while (!Stack.empty())
            {
                auto& Top = Stack.back();
                if (Top.IsRecord)
                {
                    Top.Target.mutableRecord().push_back({std::move(Top.PendingFieldName), std::move(Completed)});
                }
                else
                {
                    Top.Target.mutableSequence().push_back(std::move(Completed));
                }
                --Top.Remaining;
                if (Top.Remaining > 0U)
                {
                    ReservedTailBytes -= Top.IsRecord ? 2ULL : 1ULL;
                    return std::nullopt;
                }
                Completed = std::move(Top.Target);
                Stack.pop_back();
            }
            return Completed;
        };

        for (;;)
        {
            if (!Stack.empty() && Stack.back().IsRecord)
            {
                auto& Top = Stack.back();
                std::string FieldName;
                if (!In.readFramedString(FieldName))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "truncated record field name in Atom", Section, RecordIndex, In.cursor()));
                }
                const auto& Existing = Top.Target.mutableRecord();
                if (!Existing.empty() && !(Existing.back().Name < FieldName))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "record fields must be strictly sorted by UTF-8 name without duplicates", Section, RecordIndex, In.cursor()));
                }
                Top.PendingFieldName = std::move(FieldName);
            }

            std::uint8_t RawTag = 0U;
            if (!In.readU8(RawTag) || RawTag > static_cast<std::uint8_t>(AtomTag::RawContractBytes))
            {
                return std::unexpected(makeWireError(ArtifactPath, "invalid or truncated Atom tag", Section, RecordIndex, In.cursor()));
            }
            const auto Tag = static_cast<AtomTag>(RawTag);
            if (Tag == AtomTag::RawContractBytes && !AllowRawContractBytes)
            {
                return std::unexpected(makeWireError(ArtifactPath, "AtomTag 0x14 (RawContractBytes) is forbidden in ordinary node payloads", Section, RecordIndex, In.cursor()));
            }

            if (Tag == AtomTag::Sequence || Tag == AtomTag::Record)
            {
                std::uint32_t Count = 0U;
                if (!In.readULEB32(Count))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "truncated sequence/record count in Atom", Section, RecordIndex, In.cursor()));
                }
                const std::uint64_t MinBytesPerElem = (Tag == AtomTag::Record) ? 2ULL : 1ULL;
                const std::uint64_t NeededHere = static_cast<std::uint64_t>(Count) * MinBytesPerElem;
                if (NeededHere > In.remaining() || In.remaining() - NeededHere < ReservedTailBytes)
                {
                    return std::unexpected(makeWireError(ArtifactPath, "Atom sequence/record count exceeds remaining payload bytes", Section, RecordIndex, In.cursor()));
                }
                WireAtom ContainerAtom;
                ContainerAtom.Tag = Tag;
                if (Tag == AtomTag::Record)
                {
                    std::vector<WireField> Rec;
                    Rec.reserve(std::min<std::uint32_t>(Count, 4096U));
                    ContainerAtom.Payload = std::move(Rec);
                }
                else
                {
                    std::vector<WireAtom> Seq;
                    Seq.reserve(std::min<std::uint32_t>(Count, 4096U));
                    ContainerAtom.Payload = std::move(Seq);
                }
                if (Count == 0U)
                {
                    if (auto Done = CommitAtom(std::move(ContainerAtom)))
                    {
                        return std::move(*Done);
                    }
                    continue;
                }
                ReservedTailBytes += static_cast<std::uint64_t>(Count - 1U) * MinBytesPerElem;
                Stack.push_back({Tag == AtomTag::Record, Count, std::move(ContainerAtom), {}});
                continue;
            }

            WireAtom Leaf;
            Leaf.Tag = Tag;
            switch (Tag)
            {
            case AtomTag::Null:
                break;
            case AtomTag::Bool:
                {
                    bool Val = false;
                    if (!In.readBool(Val))
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "invalid Bool Atom", Section, RecordIndex, In.cursor()));
                    }
                    Leaf.Payload = Val;
                    break;
                }
            case AtomTag::Unsigned:
                {
                    std::uint64_t Val = 0ULL;
                    if (!In.readULEB128(Val))
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "invalid Unsigned Atom", Section, RecordIndex, In.cursor()));
                    }
                    Leaf.Payload = Val;
                    break;
                }
            case AtomTag::Signed:
                {
                    std::int64_t Val = 0LL;
                    if (!In.readSLEB128(Val))
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "invalid Signed Atom", Section, RecordIndex, In.cursor()));
                    }
                    Leaf.Payload = Val;
                    break;
                }
            case AtomTag::Enum:
                {
                    std::string Val;
                    if (!In.readFramedString(Val))
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "invalid Enum Atom", Section, RecordIndex, In.cursor()));
                    }
                    Leaf.Payload = std::move(Val);
                    break;
                }
            case AtomTag::Name:
            case AtomTag::Blob:
            case AtomTag::TokenOrigin:
            case AtomTag::CanonicalType:
            case AtomTag::InstanceTypeRef:
            case AtomTag::Value:
            case AtomTag::QuoteTemplate:
            case AtomTag::HygieneContext:
            case AtomTag::SourceFile:
                {
                    LocalRef Ref;
                    if (!In.readLocalRef(Ref) || !Ref.isValid())
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "invalid LocalRef Atom (tag=" + std::to_string(static_cast<unsigned>(Leaf.Tag)) + ", section=" + std::to_string(static_cast<unsigned>(Section)) + ", record=" + std::to_string(RecordIndex) + ")", Section, RecordIndex, In.cursor()));
                    }
                    Leaf.Payload = Ref;
                    break;
                }
            case AtomTag::NodeOrdinal:
                {
                    std::uint32_t Ord = 0U;
                    if (!In.readULEB32(Ord))
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "invalid NodeOrdinal Atom", Section, RecordIndex, In.cursor()));
                    }
                    Leaf.Payload = Ord;
                    break;
                }
            case AtomTag::EntityRef:
                {
                    if (Container == nullptr)
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "EntityRef Atom is not permitted without a container reader", Section, RecordIndex, In.cursor()));
                    }
                    auto Entity = readWireEntityRef(In, *Container, ArtifactPath, Section, RecordIndex);
                    if (!Entity)
                    {
                        return std::unexpected(std::move(Entity.error()));
                    }
                    Leaf.Payload = std::move(*Entity);
                    break;
                }
            case AtomTag::FragmentRef:
            case AtomTag::Substitution:
                {
                    WireOriginQualifiedRef Qual;
                    if (!In.readUuid(Qual.OriginBuildUuid) || !In.readLocalRef(Qual.Ref) || !Qual.Ref.isValid())
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "invalid origin-qualified ref Atom", Section, RecordIndex, In.cursor()));
                    }
                    Leaf.Payload = Qual;
                    break;
                }
            case AtomTag::RawContractBytes:
                {
                    std::span<const std::uint8_t> Slice;
                    if (!In.readFramedBytes(Slice))
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "invalid RawContractBytes Atom", Section, RecordIndex, In.cursor()));
                    }
                    Leaf.Payload = std::vector<std::uint8_t>(Slice.begin(), Slice.end());
                    break;
                }
            case AtomTag::Sequence:
            case AtomTag::Record:
                break;
            }

            if (auto Done = CommitAtom(std::move(Leaf)))
            {
                return std::move(*Done);
            }
        }
    }

    std::expected<WireAtom, MetaError> readAtom(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes)
    {
        return readAtom(In, &Container, ArtifactPath, Section, RecordIndex, AllowRawContractBytes);
    }

    void writeSortedFields(RecordPayloadWriter& Out, std::vector<WireField> Fields, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob)
    {
        std::sort(Fields.begin(), Fields.end(), [](const WireField& A, const WireField& B)
                  {
                      return A.Name < B.Name;
                  });
        Out.writeULEB32(static_cast<std::uint32_t>(Fields.size()));
        for (const auto& Field : Fields)
        {
            Out.writeFramedString(Field.Name);
            writeAtom(Out, Field.Value, InternStr, InternBlob);
        }
    }

    std::expected<std::vector<WireField>, MetaError> readSortedFields(RecordPayloadReader& In, const InkMetaContainerReader* Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes)
    {
        std::uint32_t Count = 0U;
        if (!In.readULEB32(Count) || static_cast<std::uint64_t>(Count) * 2ULL > In.remaining())
        {
            return std::unexpected(makeWireError(ArtifactPath, "invalid field table count", Section, RecordIndex, In.cursor()));
        }
        std::vector<WireField> Fields;
        Fields.reserve(std::min<std::uint32_t>(Count, 4096U));
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            std::string Name;
            if (!In.readFramedString(Name))
            {
                return std::unexpected(makeWireError(ArtifactPath, "failed to read field name", Section, RecordIndex, In.cursor()));
            }
            if (!Fields.empty() && !(Fields.back().Name < Name))
            {
                return std::unexpected(makeWireError(ArtifactPath, "field table names are out of order or duplicated: '" + Name + "'", Section, RecordIndex, In.cursor()));
            }
            auto Atom = readAtom(In, Container, ArtifactPath, Section, RecordIndex, AllowRawContractBytes);
            if (!Atom)
            {
                return std::unexpected(std::move(Atom.error()));
            }
            Fields.push_back({std::move(Name), std::move(*Atom)});
        }
        return Fields;
    }

    std::expected<std::vector<WireField>, MetaError> readSortedFields(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes)
    {
        return readSortedFields(In, &Container, ArtifactPath, Section, RecordIndex, AllowRawContractBytes);
    }

    void writeWireNode(RecordPayloadWriter& Out, const WireNode& Node, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob)
    {
        Out.writeFramedString(Node.KindName);
        Out.writeLocalRef(Node.OriginRef);
        writeSortedFields(Out, Node.Fields, InternStr, InternBlob);
    }

    std::expected<WireNode, MetaError> readWireNode(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex)
    {
        WireNode Node;
        if (!In.readFramedString(Node.KindName) || !In.readLocalRef(Node.OriginRef) || !Node.OriginRef.isValid())
        {
            return std::unexpected(makeWireError(ArtifactPath, "failed to read WireNode header", Section, RecordIndex, In.cursor()));
        }
        auto Fields = readSortedFields(In, Container, ArtifactPath, Section, RecordIndex, false);
        if (!Fields)
        {
            return std::unexpected(std::move(Fields.error()));
        }
        Node.Fields = std::move(*Fields);
        return Node;
    }

    void writeGenericArgRecord(RecordPayloadWriter& Out, const WireGenericArg& Root)
    {
        std::vector<const WireGenericArg*> Stack;
        Stack.push_back(&Root);
        while (!Stack.empty())
        {
            const WireGenericArg* Current = Stack.back();
            Stack.pop_back();
            switch (Current->Tag)
            {
            case WireGenericArg::Kind::SingleType:
                Out.writeFramedString("SingleType");
                Out.writeLocalRef(Current->TypeRef);
                break;
            case WireGenericArg::Kind::SingleValue:
                Out.writeFramedString("SingleValue");
                Out.writeLocalRef(Current->TypeRef);
                Out.writeLocalRef(Current->ValueRef);
                break;
            case WireGenericArg::Kind::ArgPack:
                Out.writeFramedString("ArgPack");
                Out.writeULEB32(static_cast<std::uint32_t>(Current->PackItems.size()));
                for (std::size_t I = Current->PackItems.size(); I > 0U; --I)
                {
                    Stack.push_back(&Current->PackItems[I - 1U]);
                }
                break;
            }
        }
    }

    std::expected<WireGenericArg, MetaError> readGenericArgRecord(RecordPayloadReader& In, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex)
    {
        struct PackFrame
        {
                WireGenericArg Pack;
                std::uint32_t Remaining = 0U;
        };

        std::vector<PackFrame> Stack;
        std::uint64_t ReservedTailBytes = 0ULL;
        constexpr std::uint64_t MinBytesPerArg = 9ULL;
        auto Commit = [&](WireGenericArg Done) -> std::optional<WireGenericArg>
        {
            while (!Stack.empty())
            {
                auto& Top = Stack.back();
                Top.Pack.PackItems.push_back(std::move(Done));
                --Top.Remaining;
                if (Top.Remaining > 0U)
                {
                    ReservedTailBytes -= MinBytesPerArg;
                    return std::nullopt;
                }
                Done = std::move(Top.Pack);
                Stack.pop_back();
            }
            return Done;
        };

        for (;;)
        {
            std::string Variant;
            if (!In.readFramedString(Variant))
            {
                return std::unexpected(makeWireError(ArtifactPath, "truncated GenericArgRecord variant tag", Section, RecordIndex, In.cursor()));
            }
            if (Variant == "SingleType")
            {
                WireGenericArg Arg;
                Arg.Tag = WireGenericArg::Kind::SingleType;
                if (!In.readLocalRef(Arg.TypeRef) || !Arg.TypeRef.isValid())
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid SingleType ref in GenericArgRecord", Section, RecordIndex, In.cursor()));
                }
                if (auto Res = Commit(std::move(Arg)))
                {
                    return std::move(*Res);
                }
            }
            else if (Variant == "SingleValue")
            {
                WireGenericArg Arg;
                Arg.Tag = WireGenericArg::Kind::SingleValue;
                if (!In.readLocalRef(Arg.TypeRef) || !Arg.TypeRef.isValid() || !In.readLocalRef(Arg.ValueRef) || !Arg.ValueRef.isValid())
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid SingleValue refs in GenericArgRecord", Section, RecordIndex, In.cursor()));
                }
                if (auto Res = Commit(std::move(Arg)))
                {
                    return std::move(*Res);
                }
            }
            else if (Variant == "ArgPack")
            {
                std::uint32_t Count = 0U;
                const bool CountOk = In.readULEB32(Count);
                const std::uint64_t NeededHere = static_cast<std::uint64_t>(Count) * MinBytesPerArg;
                if (!CountOk || NeededHere > In.remaining() || In.remaining() - NeededHere < ReservedTailBytes)
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid ArgPack length in GenericArgRecord", Section, RecordIndex, In.cursor()));
                }
                WireGenericArg Pack;
                Pack.Tag = WireGenericArg::Kind::ArgPack;
                if (Count == 0U)
                {
                    if (auto Res = Commit(std::move(Pack)))
                    {
                        return std::move(*Res);
                    }
                    continue;
                }
                Pack.PackItems.reserve(std::min<std::uint32_t>(Count, 4096U));
                ReservedTailBytes += static_cast<std::uint64_t>(Count - 1U) * MinBytesPerArg;
                Stack.push_back({std::move(Pack), Count});
            }
            else
            {
                return std::unexpected(makeWireError(ArtifactPath, "unknown GenericArgRecord variant '" + Variant + "'", Section, RecordIndex, In.cursor()));
            }
        }
    }
} // namespace ink::inkmeta::wire
