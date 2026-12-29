#include "wire_codec.h"

#include "ink/hir/target_helpers.h"

namespace ink::inkmeta::wire
{
    namespace
    {
        WireAtom encodeLayoutForContract(const hir::TypeLayout& Layout, const sema::TypeKeyEncoder* KeyEncoder)
        {
            std::vector<WireField> Fields;
            Fields.push_back({"ByteAlign", WireAtom::makeUnsigned(Layout.ByteAlign)});
            Fields.push_back({"ByteSize", WireAtom::makeUnsigned(Layout.ByteSize)});
            std::vector<WireAtom> FieldAtoms;
            FieldAtoms.reserve(Layout.Fields.size());
            for (const hir::FieldLayout& F : Layout.Fields)
            {
                std::vector<WireField> FFields;
                FFields.push_back({"ByteOffset", WireAtom::makeUnsigned(F.ByteOffset)});
                FFields.push_back({"ByteSize", WireAtom::makeUnsigned(F.ByteSize)});
                FFields.push_back({"EffectiveAlign", WireAtom::makeUnsigned(F.EffectiveAlign)});
                if (KeyEncoder != nullptr && F.FieldType.valid())
                {
                    FFields.push_back({"FieldType", WireAtom::makeRawContractBytes(KeyEncoder->encodeType(F.FieldType).Bytes)});
                }
                else
                {
                    FFields.push_back({"FieldType", WireAtom::makeNull()});
                }
                FFields.push_back({"IsConst", WireAtom::makeBool(F.IsConst)});
                FFields.push_back({"IsMutableAttr", WireAtom::makeBool(F.IsMutableAttr)});
                FFields.push_back({"IsRef", WireAtom::makeBool(F.IsRef)});
                FieldAtoms.push_back(WireAtom::makeRecord(std::move(FFields)));
            }
            Fields.push_back({"Fields", WireAtom::makeSequence(std::move(FieldAtoms))});
            Fields.push_back({"IsPacked", WireAtom::makeBool(Layout.IsPacked)});
            Fields.push_back({"IsReprC", WireAtom::makeBool(Layout.IsReprC)});
            Fields.push_back({"IsUnion", WireAtom::makeBool(Layout.IsUnion)});
            Fields.push_back({"RequiredAlign", WireAtom::makeUnsigned(Layout.RequiredAlign)});
            return WireAtom::makeRecord(std::move(Fields));
        }

        WireAtom encodeStorageTypeForContract(hir::TypeId Type, const hir::TypeTable& Types, const hir::LayoutTable& Layouts, const sema::TypeKeyEncoder* KeyEncoder)
        {
            if (!Type.valid())
            {
                return WireAtom::makeNull();
            }
            std::vector<WireField> Fields;
            if (const auto* Layout = Layouts.findLayout(Type))
            {
                Fields.push_back({"Layout", encodeLayoutForContract(*Layout, KeyEncoder)});
            }
            else
            {
                Fields.push_back({"Layout", WireAtom::makeNull()});
            }
            if (KeyEncoder != nullptr)
            {
                Fields.push_back({"TypeKey", WireAtom::makeRawContractBytes(KeyEncoder->encodeType(Type).Bytes)});
            }
            else
            {
                // Fallback deterministic structural tag when no SemaSession/TypeKeyEncoder is available.
                RecordPayloadWriter Fallback;
                const auto& Entry = Types.get(Type);
                Fallback.writeFramedString(semTypeKindName(Entry.Kind));
                Fallback.writeULEB32(Entry.BitWidth);
                Fallback.writeBool(Entry.IsConstQual);
                Fallback.writeULEB128(Entry.ArrayCount);
                Fields.push_back({"TypeKey", WireAtom::makeRawContractBytes(Fallback.takeBytes())});
            }
            return WireAtom::makeRecord(std::move(Fields));
        }

        WireAtom encodePhysicalTypeAtom(const hir::PhysicalType& RootType, const hir::TypeTable& Types, const hir::LayoutTable& Layouts, const sema::TypeKeyEncoder* KeyEncoder)
        {
            struct Frame
            {
                    const hir::PhysicalType* Type = nullptr;
                    std::size_t NextChild = 0U;
                    std::vector<WireAtom> ElemAtoms;
            };
            std::vector<Frame> Stack;
            Stack.push_back({&RootType, 0U, {}});
            Stack.back().ElemAtoms.reserve(RootType.Elements.size());
            WireAtom Completed;
            while (!Stack.empty())
            {
                auto& Top = Stack.back();
                if (Top.NextChild < Top.Type->Elements.size())
                {
                    const auto& Child = Top.Type->Elements[Top.NextChild++];
                    Frame ChildFrame{&Child, 0U, {}};
                    ChildFrame.ElemAtoms.reserve(Child.Elements.size());
                    Stack.push_back(std::move(ChildFrame));
                    continue;
                }
                const hir::PhysicalType& Type = *Top.Type;
                std::vector<WireField> Fields;
                Fields.push_back({"BitWidth", WireAtom::makeUnsigned(Type.BitWidth)});
                Fields.push_back({"ElementCount", WireAtom::makeUnsigned(Type.ElementCount)});
                Fields.push_back({"Elements", WireAtom::makeSequence(std::move(Top.ElemAtoms))});
                Fields.push_back({"Form", WireAtom::makeEnum(std::string(physicalTypeKindName(Type.Form)))});
                Fields.push_back({"IsPacked", WireAtom::makeBool(Type.IsPacked)});
                std::vector<WireAtom> RangeAtoms;
                RangeAtoms.reserve(Type.ObjectBytes.size());
                for (const auto& R : Type.ObjectBytes)
                {
                    std::vector<WireField> RF;
                    RF.push_back({"ByteCount", WireAtom::makeUnsigned(R.ByteCount)});
                    RF.push_back({"ComponentOffset", WireAtom::makeUnsigned(R.ComponentOffset)});
                    RF.push_back({"ObjectOffset", WireAtom::makeUnsigned(R.ObjectOffset)});
                    RangeAtoms.push_back(WireAtom::makeRecord(std::move(RF)));
                }
                Fields.push_back({"ObjectBytes", WireAtom::makeSequence(std::move(RangeAtoms))});
                Fields.push_back({"StorageType", encodeStorageTypeForContract(Type.StorageType, Types, Layouts, KeyEncoder)});
                Completed = WireAtom::makeRecord(std::move(Fields));
                Stack.pop_back();
                if (!Stack.empty())
                {
                    Stack.back().ElemAtoms.push_back(std::move(Completed));
                }
            }
            return Completed;
        }

        WireAtom encodePhysicalArgMappingAtom(const hir::PhysicalArgMapping& Mapping)
        {
            std::vector<WireField> Fields;
            Fields.push_back({"FirstPhysicalArgIndex", WireAtom::makeUnsigned(Mapping.FirstPhysicalArgIndex)});
            Fields.push_back({"PhysicalArgCount", WireAtom::makeUnsigned(Mapping.PhysicalArgCount)});
            return WireAtom::makeRecord(std::move(Fields));
        }
    } // namespace

    std::vector<std::uint8_t> encodeFunctionPhysicalContractBytes(const hir::PhysicalFuncAbi& Abi, const hir::TypeTable& Types, const hir::LayoutTable& Layouts, const sema::TypeKeyEncoder* KeyEncoder)
    {
        std::vector<WireField> Fields;
        Fields.push_back({"CallingConv", WireAtom::makeEnum(std::string(abiKindWireName(Abi.CallingConv)))});
        Fields.push_back({"IsCVariadic", WireAtom::makeBool(Abi.IsCVariadic)});
        std::vector<WireAtom> ParamMappings;
        ParamMappings.reserve(Abi.ParamMappings.size());
        for (const auto& Map : Abi.ParamMappings)
        {
            ParamMappings.push_back(encodePhysicalArgMappingAtom(Map));
        }
        Fields.push_back({"ParamMappings", WireAtom::makeSequence(std::move(ParamMappings))});

        std::vector<WireAtom> Params;
        Params.reserve(Abi.Params.size());
        for (const auto& P : Abi.Params)
        {
            std::vector<WireField> PF;
            PF.push_back({"ExplicitAlign", WireAtom::makeUnsigned(P.ExplicitAlign)});
            PF.push_back({"InReg", WireAtom::makeBool(P.InReg)});
            PF.push_back({"Role", WireAtom::makeEnum(std::string(loweredParamRoleName(P.Role)))});
            PF.push_back({"SignExt", WireAtom::makeBool(P.SignExt)});
            PF.push_back({"StorageType", encodeStorageTypeForContract(P.StorageType, Types, Layouts, KeyEncoder)});
            PF.push_back({"Type", encodePhysicalTypeAtom(P.Type, Types, Layouts, KeyEncoder)});
            PF.push_back({"ZeroExt", WireAtom::makeBool(P.ZeroExt)});
            Params.push_back(WireAtom::makeRecord(std::move(PF)));
        }
        Fields.push_back({"Params", WireAtom::makeSequence(std::move(Params))});
        if (Abi.ReceiverMapping)
        {
            Fields.push_back({"ReceiverMapping", encodePhysicalArgMappingAtom(*Abi.ReceiverMapping)});
        }
        else
        {
            Fields.push_back({"ReceiverMapping", WireAtom::makeNull()});
        }
        {
            std::vector<WireField> RetAttrs;
            RetAttrs.push_back({"SignExt", WireAtom::makeBool(Abi.ReturnAttrs.SignExt)});
            RetAttrs.push_back({"ZeroExt", WireAtom::makeBool(Abi.ReturnAttrs.ZeroExt)});
            Fields.push_back({"ReturnAttrs", WireAtom::makeRecord(std::move(RetAttrs))});
        }
        Fields.push_back({"ReturnRole", WireAtom::makeEnum(std::string(loweredReturnRoleName(Abi.ReturnRole)))});
        Fields.push_back({"ReturnType", encodePhysicalTypeAtom(Abi.ReturnType, Types, Layouts, KeyEncoder)});
        Fields.push_back({"Win32ParamStackBytes", WireAtom::makeUnsigned(Abi.Win32ParamStackBytes)});

        RecordPayloadWriter Out;
        auto DummyStr = [](std::string_view)
        {
            return LocalRef::null();
        };
        auto DummyBlob = [](std::span<const std::uint8_t>)
        {
            return LocalRef::null();
        };
        writeSortedFields(Out, std::move(Fields), DummyStr, DummyBlob);
        return Out.takeBytes();
    }

    std::vector<std::uint8_t> encodeDataPhysicalContractBytes(std::span<const std::uint8_t> TypeKey, const hir::TypeLayout* Layout, bool IsReadonly)
    {
        std::vector<WireField> StorageFields;
        if (Layout != nullptr)
        {
            StorageFields.push_back({"Layout", encodeLayoutForContract(*Layout, nullptr)});
        }
        else
        {
            StorageFields.push_back({"Layout", WireAtom::makeNull()});
        }
        StorageFields.push_back({"TypeKey", WireAtom::makeRawContractBytes(std::vector<std::uint8_t>(TypeKey.begin(), TypeKey.end()))});

        std::vector<WireField> Fields;
        Fields.push_back({"IsReadonly", WireAtom::makeBool(IsReadonly)});
        Fields.push_back({"StorageType", WireAtom::makeRecord(std::move(StorageFields))});

        RecordPayloadWriter Out;
        auto DummyStr = [](std::string_view)
        {
            return LocalRef::null();
        };
        auto DummyBlob = [](std::span<const std::uint8_t>)
        {
            return LocalRef::null();
        };
        writeSortedFields(Out, std::move(Fields), DummyStr, DummyBlob);
        return Out.takeBytes();
    }

    std::expected<void, MetaError> validatePhysicalContractBytes(std::span<const std::uint8_t> Bytes, bool IsFunction, std::string_view ArtifactPath)
    {
        // Accept canonical TargetHelperTable::encodeHelperPhysicalContract records for compiler-support helpers.
        if (IsFunction && hir::TargetHelperTable::validateHelperPhysicalContract(Bytes))
        {
            return {};
        }
        // Physical contracts never contain section-backed EntityRefs, so no live container reader is needed.
        RecordPayloadReader FullReader(Bytes);
        auto Fields = readSortedFields(FullReader, nullptr, ArtifactPath, MetaSectionKind::Symbols, 0U, true);
        if (!Fields || !FullReader.atEnd())
        {
            return std::unexpected(Fields ? makeWireError(ArtifactPath, "trailing bytes in PhysicalContract", MetaSectionKind::Symbols, 0U, FullReader.cursor()) : std::move(Fields.error()));
        }
        if (IsFunction)
        {
            const auto* Conv = findField(*Fields, "CallingConv");
            const auto* RetRole = findField(*Fields, "ReturnRole");
            const auto* Params = findField(*Fields, "Params");
            if (Conv == nullptr || Conv->Value.Tag != AtomTag::Enum || !parseAbiKindWire(Conv->Value.EnumOrStringVal) || RetRole == nullptr || RetRole->Value.Tag != AtomTag::Enum || !parseLoweredReturnRole(RetRole->Value.EnumOrStringVal) || Params == nullptr || Params->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeWireError(ArtifactPath, "malformed function PhysicalContract fields", MetaSectionKind::Symbols, 0U));
            }
        }
        else
        {
            const auto* Readonly = findField(*Fields, "IsReadonly");
            const auto* Storage = findField(*Fields, "StorageType");
            if (Readonly == nullptr || Readonly->Value.Tag != AtomTag::Bool || Storage == nullptr || (Storage->Value.Tag != AtomTag::Record && Storage->Value.Tag != AtomTag::Null))
            {
                return std::unexpected(makeWireError(ArtifactPath, "malformed data PhysicalContract fields", MetaSectionKind::Symbols, 0U));
            }
        }
        return {};
    }
} // namespace ink::inkmeta::wire
