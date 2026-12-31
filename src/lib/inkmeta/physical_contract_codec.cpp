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
        bool validateLayoutAtom(const WireAtom& Atom)
        {
            if (Atom.Tag != AtomTag::Record)
            {
                return false;
            }
            const auto& Fields = Atom.asRecord();
            if (Fields.size() != 7U)
            {
                return false;
            }
            const WireFieldReader R(Fields);
            const auto Align = R.readUnsigned("ByteAlign");
            const auto Size = R.readUnsigned("ByteSize");
            const auto FieldSeq = R.readSequence("Fields");
            const auto Packed = R.readBool("IsPacked");
            const auto ReprC = R.readBool("IsReprC");
            const auto Union = R.readBool("IsUnion");
            const auto ReqAlign = R.readUnsigned("RequiredAlign");
            if (!Align || !Size || !FieldSeq || !Packed || !ReprC || !Union || !ReqAlign)
            {
                return false;
            }
            for (const WireAtom& FA : *FieldSeq)
            {
                if (FA.Tag != AtomTag::Record || FA.asRecord().size() != 7U)
                {
                    return false;
                }
                const WireFieldReader FR(FA.asRecord());
                const auto* FType = FR.find("FieldType");
                if (!FR.readUnsigned("ByteOffset") || !FR.readUnsigned("ByteSize") || !FR.readUnsigned("EffectiveAlign") || FType == nullptr || (FType->Tag != AtomTag::Null && FType->Tag != AtomTag::RawContractBytes) || !FR.readBool("IsConst") || !FR.readBool("IsMutableAttr") || !FR.readBool("IsRef"))
                {
                    return false;
                }
            }
            return true;
        }

        bool validateStorageTypeAtom(const WireAtom& Atom, bool AllowNull)
        {
            if (Atom.Tag == AtomTag::Null)
            {
                return AllowNull;
            }
            if (Atom.Tag != AtomTag::Record || Atom.asRecord().size() != 2U)
            {
                return false;
            }
            const WireFieldReader R(Atom.asRecord());
            const auto* Layout = R.find("Layout");
            const auto* TypeKey = R.find("TypeKey");
            if (Layout == nullptr || TypeKey == nullptr || TypeKey->Tag != AtomTag::RawContractBytes)
            {
                return false;
            }
            if (Layout->Tag != AtomTag::Null && !validateLayoutAtom(*Layout))
            {
                return false;
            }
            return true;
        }

        bool validatePhysicalTypeAtom(const WireAtom& RootAtom)
        {
            std::vector<const WireAtom*> Stack;
            Stack.push_back(&RootAtom);
            while (!Stack.empty())
            {
                const WireAtom* Cur = Stack.back();
                Stack.pop_back();
                if (Cur->Tag != AtomTag::Record || Cur->asRecord().size() != 7U)
                {
                    return false;
                }
                const WireFieldReader R(Cur->asRecord());
                const auto BitWidth = R.readUnsigned("BitWidth");
                const auto ElemCount = R.readUnsigned("ElementCount");
                const auto Elems = R.readSequence("Elements");
                const auto Form = R.readEnum("Form");
                const auto Packed = R.readBool("IsPacked");
                const auto ObjBytes = R.readSequence("ObjectBytes");
                const auto* Storage = R.find("StorageType");
                if (!BitWidth || !ElemCount || !Elems || !Form || !parsePhysicalTypeKind(*Form) || !Packed || !ObjBytes || Storage == nullptr || !validateStorageTypeAtom(*Storage, true))
                {
                    return false;
                }
                for (const WireAtom& RangeAtom : *ObjBytes)
                {
                    if (RangeAtom.Tag != AtomTag::Record || RangeAtom.asRecord().size() != 3U)
                    {
                        return false;
                    }
                    const WireFieldReader RR(RangeAtom.asRecord());
                    if (!RR.readUnsigned("ByteCount") || !RR.readUnsigned("ComponentOffset") || !RR.readUnsigned("ObjectOffset"))
                    {
                        return false;
                    }
                }
                for (const WireAtom& Child : *Elems)
                {
                    Stack.push_back(&Child);
                }
            }
            return true;
        }

        bool validateArgMappingAtom(const WireAtom& Atom)
        {
            if (Atom.Tag != AtomTag::Record || Atom.asRecord().size() != 2U)
            {
                return false;
            }
            const WireFieldReader R(Atom.asRecord());
            return R.readUnsigned("FirstPhysicalArgIndex").has_value() && R.readUnsigned("PhysicalArgCount").has_value();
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

    std::vector<std::uint8_t> encodeDataPhysicalContractBytes(std::span<const std::uint8_t> TypeKey, const hir::TypeLayout* Layout, bool IsReadonly, const sema::TypeKeyEncoder* KeyEncoder)
    {
        std::vector<WireField> StorageFields;
        if (Layout != nullptr)
        {
            StorageFields.push_back({"Layout", encodeLayoutForContract(*Layout, KeyEncoder)});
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
            if (Fields->size() != 9U)
            {
                return std::unexpected(makeWireError(ArtifactPath, "unexpected field count in function PhysicalContract", MetaSectionKind::Symbols, 0U));
            }
            const WireFieldReader FieldReader(*Fields);
            const auto Conv = FieldReader.readEnum("CallingConv");
            const auto IsVar = FieldReader.readBool("IsCVariadic");
            const auto ParamMappings = FieldReader.readSequence("ParamMappings");
            const auto Params = FieldReader.readSequence("Params");
            const auto* RecvMap = FieldReader.find("ReceiverMapping");
            const auto* RetAttrs = FieldReader.find("ReturnAttrs");
            const auto RetRole = FieldReader.readEnum("ReturnRole");
            const auto* RetType = FieldReader.find("ReturnType");
            const auto StackBytes = FieldReader.readUnsigned("Win32ParamStackBytes");
            if (!Conv || !parseAbiKindWire(*Conv) || !IsVar || !ParamMappings || !Params || RecvMap == nullptr || RetAttrs == nullptr || RetAttrs->Tag != AtomTag::Record || RetAttrs->asRecord().size() != 2U || !RetRole || !parseLoweredReturnRole(*RetRole) || RetType == nullptr || !validatePhysicalTypeAtom(*RetType) || !StackBytes)
            {
                return std::unexpected(makeWireError(ArtifactPath, "malformed function PhysicalContract fields", MetaSectionKind::Symbols, 0U));
            }
            const WireFieldReader RetAttrReader(RetAttrs->asRecord());
            if (!RetAttrReader.readBool("SignExt") || !RetAttrReader.readBool("ZeroExt"))
            {
                return std::unexpected(makeWireError(ArtifactPath, "malformed function PhysicalContract ReturnAttrs", MetaSectionKind::Symbols, 0U));
            }
            if (RecvMap->Tag != AtomTag::Null && !validateArgMappingAtom(*RecvMap))
            {
                return std::unexpected(makeWireError(ArtifactPath, "malformed function PhysicalContract ReceiverMapping", MetaSectionKind::Symbols, 0U));
            }
            for (const WireAtom& MapAtom : *ParamMappings)
            {
                if (!validateArgMappingAtom(MapAtom))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "malformed function PhysicalContract ParamMapping", MetaSectionKind::Symbols, 0U));
                }
            }
            for (const WireAtom& ParamAtom : *Params)
            {
                if (ParamAtom.Tag != AtomTag::Record || ParamAtom.asRecord().size() != 7U)
                {
                    return std::unexpected(makeWireError(ArtifactPath, "malformed function PhysicalContract Param entry", MetaSectionKind::Symbols, 0U));
                }
                const WireFieldReader PR(ParamAtom.asRecord());
                const auto Role = PR.readEnum("Role");
                const auto* Storage = PR.find("StorageType");
                const auto* Type = PR.find("Type");
                if (!PR.readUnsigned("ExplicitAlign") || !PR.readBool("InReg") || !Role || !parseLoweredParamRole(*Role) || !PR.readBool("SignExt") || Storage == nullptr || !validateStorageTypeAtom(*Storage, true) || Type == nullptr || !validatePhysicalTypeAtom(*Type) || !PR.readBool("ZeroExt"))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "malformed function PhysicalContract Param fields", MetaSectionKind::Symbols, 0U));
                }
            }
        }
        else
        {
            if (Fields->size() != 2U)
            {
                return std::unexpected(makeWireError(ArtifactPath, "unexpected field count in data PhysicalContract", MetaSectionKind::Symbols, 0U));
            }
            const WireFieldReader FieldReader(*Fields);
            const auto Readonly = FieldReader.readBool("IsReadonly");
            const auto* Storage = FieldReader.find("StorageType");
            if (!Readonly || Storage == nullptr || !validateStorageTypeAtom(*Storage, false))
            {
                return std::unexpected(makeWireError(ArtifactPath, "malformed data PhysicalContract fields", MetaSectionKind::Symbols, 0U));
            }
        }
        return {};
    }

    bool helperMatchesFunctionPhysicalContract(const target::TargetContext& Target, const hir::TargetHelperEntry& Helper, std::span<const std::uint8_t> FunctionContractBytes)
    {
        if (Helper.Signature.IsData)
        {
            return false;
        }
        if (std::ranges::equal(FunctionContractBytes, hir::TargetHelperTable::encodeHelperPhysicalContract(Target, Helper)))
        {
            return true;
        }
        RecordPayloadReader Reader(FunctionContractBytes);
        auto Fields = readSortedFields(Reader, nullptr, "<helper-contract>", MetaSectionKind::Symbols, 0U, true);
        if (!Fields || !Reader.atEnd() || Fields->size() != 9U)
        {
            return false;
        }
        const WireFieldReader FieldReader(*Fields);
        const auto ConvF = FieldReader.readEnum("CallingConv");
        const auto VarF = FieldReader.readBool("IsCVariadic");
        const auto* RetAttrsF = FieldReader.find("ReturnAttrs");
        const auto RetRoleF = FieldReader.readEnum("ReturnRole");
        const auto* RetTypeF = FieldReader.find("ReturnType");
        const auto ParamsF = FieldReader.readSequence("Params");
        if (!ConvF || !VarF || !RetAttrsF || RetAttrsF->Tag != AtomTag::Record || RetAttrsF->asRecord().size() != 2U || !RetRoleF || !RetTypeF || !ParamsF || RetTypeF->Tag != AtomTag::Record)
        {
            return false;
        }
        if (*VarF)
        {
            return false;
        }
        const auto ParsedConv = parseAbiKindWire(*ConvF);
        const auto ParsedRetRole = parseLoweredReturnRole(*RetRoleF);
        if (!ParsedConv || !ParsedRetRole)
        {
            return false;
        }
        const bool ConvCompatible = (*ParsedConv == Helper.Signature.Abi) || (Helper.Signature.Abi == hir::AbiKind::C && *ParsedConv == hir::AbiKind::CDecl) || (Helper.Signature.Abi == hir::AbiKind::CDecl && *ParsedConv == hir::AbiKind::C);
        if (!ConvCompatible)
        {
            return false;
        }
        const WireFieldReader RetAttrReader(RetAttrsF->asRecord());
        const auto RetSignExt = RetAttrReader.readBool("SignExt");
        const auto RetZeroExt = RetAttrReader.readBool("ZeroExt");
        if (!RetSignExt || !RetZeroExt)
        {
            return false;
        }
        const auto ExpectedRetExt = hir::nativeExtension(Target, Helper.Signature.Abi, Helper.Signature.Result);
        if (*RetSignExt != ExpectedRetExt.SignExt || *RetZeroExt != ExpectedRetExt.ZeroExt)
        {
            return false;
        }

        const auto PtrBits = static_cast<std::uint32_t>(Target.pointerWidth());
        const auto MatchesScalarType = [&](const WireAtom& TypeAtom, hir::NativeScalar Expected) -> bool
        {
            if (TypeAtom.Tag != AtomTag::Record)
            {
                return false;
            }
            const WireFieldReader TypeReader(TypeAtom.asRecord());
            const auto FormF = TypeReader.readEnum("Form");
            const auto WidthF = TypeReader.readUnsigned("BitWidth");
            if (!FormF || !WidthF)
            {
                return false;
            }
            const auto Form = parsePhysicalTypeKind(*FormF);
            if (!Form)
            {
                return false;
            }
            const auto Info = hir::describeNativeScalar(Expected, PtrBits);
            if (*Form != Info.Form)
            {
                return false;
            }
            return Info.Form == hir::PhysicalType::Kind::Void || Info.Form == hir::PhysicalType::Kind::Pointer || *WidthF == Info.BitWidth;
        };

        if (Helper.Signature.Result == hir::NativeScalar::Void)
        {
            if (*ParsedRetRole != hir::LoweredReturnRole::Void)
            {
                return false;
            }
        }
        else if (*ParsedRetRole != hir::LoweredReturnRole::DirectScalarOrPtr || !MatchesScalarType(*RetTypeF, Helper.Signature.Result))
        {
            return false;
        }

        const std::size_t ExpectedParams = Helper.Signature.paramCount();
        if (ParamsF->size() != ExpectedParams)
        {
            return false;
        }
        std::uint32_t RemainingFastCallRegs = (Target.arch() == target::TargetArch::X86 && Helper.Signature.Abi == hir::AbiKind::FastCall) ? 2U : 0U;
        for (std::size_t I = 0U; I < ExpectedParams; ++I)
        {
            const auto& PAtom = (*ParamsF)[I];
            if (PAtom.Tag != AtomTag::Record)
            {
                return false;
            }
            const WireFieldReader ParamReader(PAtom.asRecord());
            const auto RoleF = ParamReader.readEnum("Role");
            const auto* TypeF = ParamReader.find("Type");
            const auto SignExtF = ParamReader.readBool("SignExt");
            const auto ZeroExtF = ParamReader.readBool("ZeroExt");
            const auto InRegF = ParamReader.readBool("InReg");
            if (!RoleF || !TypeF || !SignExtF || !ZeroExtF || !InRegF)
            {
                return false;
            }
            const auto Role = parseLoweredParamRole(*RoleF);
            if (!Role || *Role != hir::LoweredParamRole::DirectScalarOrPtr || !MatchesScalarType(*TypeF, Helper.Signature.Params[I]))
            {
                return false;
            }
            const auto ExpectedExt = hir::nativeExtension(Target, Helper.Signature.Abi, Helper.Signature.Params[I]);
            if (*SignExtF != ExpectedExt.SignExt || *ZeroExtF != ExpectedExt.ZeroExt)
            {
                return false;
            }
            const auto Info = hir::describeNativeScalar(Helper.Signature.Params[I], PtrBits);
            const bool RegEligible = (Info.Form == hir::PhysicalType::Kind::Pointer) || (Info.Form == hir::PhysicalType::Kind::Integer && Info.BitWidth <= PtrBits);
            bool ExpectedInReg = false;
            if (RemainingFastCallRegs > 0U && RegEligible)
            {
                ExpectedInReg = true;
                --RemainingFastCallRegs;
            }
            if (*InRegF != ExpectedInReg)
            {
                return false;
            }
        }
        return true;
    }
} // namespace ink::inkmeta::wire
