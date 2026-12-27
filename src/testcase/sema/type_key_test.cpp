#include "sema_test_helpers.h"

#include "ink/core/name/name_pool.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"

#include <array>
#include <cstdint>
#include <vector>

namespace ink::sema::test
{
    // ffi-type-key uses logical field order, omits padding and writes the nominal argument once even for nested array and tuple values.
    TEST(TypeKeyTest, NestedAggregatePayloadUsesLogicalFieldTypes)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(Module);
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        auto& Pool = Session.constValPool();
        SemDeclHeader Header;
        Header.Kind = SemDeclKind::Struct;
        Header.Name = core::NamePool::instance().intern("R");
        Header.Origin.KeywordOriginModule = *Module;
        Header.Origin.KeywordTokenOrdinal = 0U;
        const auto RecordDef = Session.allocateDefId(*Module, Header);
        Header.Name = core::NamePool::instance().intern("P");
        Header.Origin.KeywordTokenOrdinal = 4U;
        const auto HostDef = Session.allocateDefId(*Module, Header);
        const auto Record = Types.internNominal(RecordDef, hir::TypeFlags::None);
        const auto I16 = Types.builtinInt(16U, hir::Signedness::Signed);
        const auto Array = Types.internArray(I16, 2U);
        const auto Tuple = Types.internTuple(std::array{Array, Types.builtinBool()});
        const auto Empty = Types.internArray(I16, 0U);
        const hir::FieldMeta Fields[] = {
            {.FieldType = Tuple, .ExplicitAlign = 16U},
            {.FieldType = Empty},
        };
        Session.storeNominalInfo(Record, hir::NominalTypeInfo{.Fields = Fields});
        const auto MinusTwo = ComptimeValue::makeSignedInt(I16, *core::IntegerBits::fromSigned(16U, -2));
        const auto Three = ComptimeValue::makeSignedInt(I16, *core::IntegerBits::fromSigned(16U, 3));
        const auto List = ComptimeValue::makeAggregate(Array, {MinusTwo, Three});
        const auto Pair = ComptimeValue::makeAggregate(Tuple, {List, ComptimeValue::makeBool(Types.builtinBool(), true)});
        auto Value = ComptimeValue::makeAggregate(Record, {Pair, ComptimeValue::makeAggregate(Empty, {})});
        const auto Id = Pool.intern(Value);
        EXPECT_EQ(Pool.intern(Value), Id);
        EXPECT_EQ(formatComptimeValue(Session, Id), "R{([-2, 3], true), []}");

        std::array Args = {hir::GenericArg::makeValue(Record, Id), hir::GenericArg::makeType(Record)};
        const hir::MonomorphKey Instance{.TemplateDef = HostDef, .CanonicalArgs = Args};
        TypeKeyEncoder Encoder(Session);
        ASSERT_TRUE(Encoder.prepareStableDeclKeys(Harness.PackageModules));
        const std::vector<std::uint8_t> Expected = {1, 'm', 1, 1, 1, 'P', 0, 2, 1, 0x30, 1, 'm', 1, 1, 1, 'R', 0, 0, 0, 2, 2, 2, 0xFE, 0xFF, 3, 0, 1, 0, 0, 0, 0, 0};
        EXPECT_EQ(Encoder.encodeDeclPath(HostDef, &Instance), Expected);
        EXPECT_FALSE(Encoder.encodeInstanceKey(&Instance).empty());

        const auto RepeatArg = Pool.internValueArgument(Types, ComptimeValue::makeRepeatedArray(Array, Three));
        ASSERT_TRUE(RepeatArg);
        Args[0] = *RepeatArg;
        const auto Repeated = Encoder.encodeDeclPath(HostDef, &Instance);
        ASSERT_FALSE(Repeated.empty());
        const auto ListedArg = Pool.internValueArgument(Types, ComptimeValue::makeAggregate(Array, {Three, Three}));
        ASSERT_TRUE(ListedArg);
        Args[0] = *ListedArg;
        EXPECT_EQ(Encoder.encodeDeclPath(HostDef, &Instance), Repeated);

        for (auto Malformed : {Value, Pair, ComptimeValue::makeAggregate(Empty, {})})
        {
            Malformed.IsArrayRepeat = true;
            Args[0] = hir::GenericArg::makeValue(Malformed.Type, Pool.intern(Malformed));
            EXPECT_TRUE(Encoder.encodeInstanceKey(&Instance).empty());
        }

        Value.Elements[0].Elements[0].Elements[0].Type = Types.builtinInt(16U, hir::Signedness::Unsigned);
        Args[0] = hir::GenericArg::makeValue(Record, Pool.intern(Value));
        EXPECT_TRUE(Encoder.encodeInstanceKey(&Instance).empty());
        Value.Elements[0] = Pair;
        Value.Elements[1].Elements.push_back(Three);
        Args[0] = hir::GenericArg::makeValue(Record, Pool.intern(Value));
        EXPECT_TRUE(Encoder.encodeDeclPath(HostDef, &Instance).empty());
        Value.Elements.pop_back();
        Args[0] = hir::GenericArg::makeValue(Record, Pool.intern(Value));
        EXPECT_TRUE(Encoder.encodeInstanceKey(&Instance).empty());
    }

    // ffi-type-key. Listed and repeated arrays must share a nominal node before back-reference numbering starts.
    TEST(TypeKeyTest, CanonicalValueArgumentsReuseNominalNodes)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(Module);
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        auto& Pool = Session.constValPool();
        SemDeclHeader Header;
        Header.Kind = SemDeclKind::Struct;
        Header.IsTemplate = true;
        Header.Name = core::NamePool::instance().intern("Box");
        Header.Origin.KeywordOriginModule = *Module;
        Header.Origin.KeywordTokenOrdinal = 0U;
        const auto Def = Session.allocateDefId(*Module, Header);
        const auto I16 = Types.builtinInt(16U, hir::Signedness::Signed);
        const auto Array = Types.internArray(I16, 2U);
        const auto Three = ComptimeValue::makeSignedInt(I16, *core::IntegerBits::fromSigned(16U, 3));
        const auto Row = ComptimeValue::makeRepeatedArray(Array, Three);
        const auto List = ComptimeValue::makeAggregate(Array, {Three, Three});
        const auto Repeated = Pool.internValueArgument(Types, Row);
        const auto Listed = Pool.internValueArgument(Types, List);
        ASSERT_TRUE(Repeated && Listed);
        EXPECT_EQ(Repeated->valueArg(), Listed->valueArg());
        EXPECT_FALSE(Pool.internValueArgument(Types, ComptimeValue::makeAggregate(Array, {Three})));
        const auto Matrix = Types.internArray(Array, 2U);
        const auto Nested = Pool.internValueArgument(Types, ComptimeValue::makeAggregate(Matrix, {List, Row}));
        ASSERT_TRUE(Nested);
        EXPECT_TRUE(Pool.get(Nested->valueArg()).IsArrayRepeat);
        const auto MakeBox = [&](hir::GenericArg Arg)
        {
            const std::array Args{Arg};
            const hir::MonomorphKey Instance{.TemplateDef = Def, .CanonicalArgs = Args};
            return Types.internNominalInstance(Def, Instance, hir::TypeFlags::None);
        };
        const auto A = MakeBox(*Repeated);
        const auto B = MakeBox(*Listed);
        TypeKeyEncoder Encoder(Session);
        ASSERT_TRUE(Encoder.prepareStableDeclKeys(Harness.PackageModules));
        EXPECT_EQ(A, B);
        const auto Same = Encoder.encodeType(Types.internTuple(std::array{A, A})).Bytes;
        const auto Mixed = Encoder.encodeType(Types.internTuple(std::array{A, B})).Bytes;
        ASSERT_FALSE(Same.empty());
        EXPECT_EQ(Same, Mixed);
        const auto Noncanonical = hir::GenericArg::makeValue(Array, Pool.intern(List));
        EXPECT_TRUE(Encoder.encodeType(MakeBox(Noncanonical)).Bytes.empty());
    }

    // ffi-type-key writes the enum discriminant using its logical tag and back-references earlier tag types, regardless of ABI width.
    TEST(TypeKeyTest, EnumTagIsIndependentOfPhysicalStorage)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(Module);
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        const auto Tag = Types.builtinInt(64U, hir::Signedness::Signed);
        const auto Storage = Types.builtinInt(8U, hir::Signedness::Unsigned);
        SemDeclHeader Header;
        Header.Kind = SemDeclKind::Enum;
        Header.Name = core::NamePool::instance().intern("E");
        const auto EnumDef = Session.allocateDefId(*Module, Header);
        const auto Enum = Types.internNominal(EnumDef, hir::TypeFlags::None);
        const hir::EnumVariantMeta Variants[] = {{.IsSigned = true, .DiscriminantBits = 127U}};
        Session.storeNominalInfo(Enum, hir::NominalTypeInfo{.EnumTagType = Tag, .EnumVariants = Variants});
        Session.storeComputedLayout(hir::TypeLayout{.Type = Enum, .ByteSize = 1U, .EnumStorageType = Storage});
        Header.Kind = SemDeclKind::Struct;
        Header.Name = core::NamePool::instance().intern("A");
        const auto HostDef = Session.allocateDefId(*Module, Header);
        const auto Value = Session.constValPool().intern(ComptimeValue::makeSignedInt(Enum, *core::IntegerBits::fromSigned(64U, 127)));
        std::array Args = {hir::GenericArg::makeType(Tag), hir::GenericArg::makeValue(Enum, Value)};
        const hir::MonomorphKey Instance{.TemplateDef = HostDef, .CanonicalArgs = Args};
        TypeKeyEncoder Encoder(Session);
        const std::vector<std::uint8_t> Expected = {1, 'm', 1, 1, 1, 'A', 0, 2, 0, 4, 1, 0x30, 1, 'm', 1, 4, 1, 'E', 0, 0, 0, 0, 0, 127, 0, 0, 0, 0, 0, 0, 0, 0};
        EXPECT_EQ(Encoder.encodeDeclPath(HostDef, &Instance), Expected);
        Args[1] = hir::GenericArg::makeValue(Enum, Session.constValPool().intern(ComptimeValue::makeSignedInt(Enum, *core::IntegerBits::fromSigned(64U, 126))));
        EXPECT_TRUE(Encoder.encodeDeclPath(HostDef, &Instance).empty());
    }

    // ffi-type-key excludes field layers and rejects missing owners and cyclic lexical instance chains before a partial key can escape.
    TEST(TypeKeyTest, DeclPathsOmitBindingsAndRejectBrokenProvenance)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(Module);
        auto& Session = *Harness.Session;
        SemDeclHeader Header;
        Header.Kind = SemDeclKind::Struct;
        Header.Name = core::NamePool::instance().intern("S");
        Header.Origin.KeywordOriginModule = *Module;
        Header.Origin.KeywordTokenOrdinal = 0U;
        const auto HostDef = Session.allocateDefId(*Module, Header);
        Header.Kind = SemDeclKind::StaticField;
        Header.Name = core::NamePool::instance().intern("x");
        Header.OwnerDef = HostDef;
        Header.Origin.KeywordTokenOrdinal = 3U;
        const auto FieldDef = Session.allocateDefId(*Module, Header);
        Header.Kind = SemDeclKind::Closure;
        Header.Name = core::NAME_None;
        Header.OwnerDef = FieldDef;
        Header.Origin.KeywordTokenOrdinal = 6U;
        const auto ClosureDef = Session.allocateDefId(*Module, Header);
        TypeKeyEncoder Encoder(Session);
        ASSERT_TRUE(Encoder.prepareStableDeclKeys(Harness.PackageModules));
        const std::vector<std::uint8_t> Path = {1, 'm', 2, 1, 1, 'S', 0, 0, 0, 9, 0, 1, 1, 'm', 6, 0, 0, 0};
        EXPECT_EQ(Encoder.encodeDeclPath(ClosureDef, nullptr), Path);
        const auto Host = Session.typeTable().internNominal(HostDef, hir::TypeFlags::None);
        const SymbolMangler Mangler(Session, Encoder);
        EXPECT_EQ(Mangler.mangleFunction(HostDef, nullptr, 0U, hir::SynthLifecycleTag::DropInPlace), Mangler.mangleDropInPlace(Host));
        const auto Payload = Mangler.buildGlobalVarPayload(FieldDef, nullptr, 128U);
        ASSERT_GE(Payload.size(), 3U);
        EXPECT_EQ((std::vector<std::uint8_t>(Payload.end() - 3, Payload.end())), (std::vector<std::uint8_t>{1U, 0x80U, 1U}));
        hir::MonomorphKey Cycle{.TemplateDef = HostDef};
        Cycle.ParentInstance = &Cycle;
        EXPECT_TRUE(Encoder.encodeDeclPath(HostDef, &Cycle).empty());
        EXPECT_TRUE(Encoder.encodeInstanceKey(&Cycle).empty());
        Session.getMutableDeclHeader(FieldDef)->OwnerDef = {Module->Index, 999U};
        EXPECT_TRUE(Encoder.encodeDeclPath(ClosureDef, nullptr).empty());
        EXPECT_TRUE(Mangler.mangleGlobalVar(FieldDef, nullptr, 0U).empty());
    }

    // ct-materialize snapshots preserve the active union member and trace symbol references through nested aggregate constants.
    TEST(TypeKeyTest, UnionSnapshotsPreserveMemberAndReachableRelocation)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(Module);
        auto& Session = *Harness.Session;
        auto& Pool = Session.constValPool();
        auto& Types = Session.typeTable();
        SemDeclHeader Header;
        Header.Kind = SemDeclKind::Union;
        Header.Name = core::NamePool::instance().intern("U");
        const auto Union = Types.internNominal(Session.allocateDefId(*Module, Header), hir::TypeFlags::IsPlainUnion);
        Header.Kind = SemDeclKind::GlobalVar;
        Header.Name = core::NamePool::instance().intern("data");
        const auto DataDef = Session.allocateDefId(*Module, Header);
        Header.Name = core::NamePool::instance().intern("table");
        Header.Visibility = frontend::ast::VisibilityKind::Public;
        const auto TableDef = Session.allocateDefId(*Module, Header);
        const auto Ptr = Types.internPointer(Types.builtinBool(), hir::Qualifier::Const);
        const auto Addr = ComptimeValue::makeGlobalAddr(Ptr, DataDef);
        const auto Array = Types.internArray(Union, 1U);
        const auto Snapshot = [&](std::uint32_t Member)
        {
            return Pool.intern(ComptimeValue::makeAggregate(Array, {ComptimeValue::makeUnion(Union, Member, Addr)}));
        };
        const auto Id = Snapshot(1U);
        EXPECT_EQ(Id, Snapshot(1U));
        EXPECT_NE(Id, Snapshot(0U));
        EXPECT_EQ(formatComptimeValue(Session, Id), "[U{#1 = &@data}]");
        EXPECT_NE(Pool.intern(ComptimeValue::makeUninitialized(Union)), Pool.intern(ComptimeValue::makeAggregate(Union, {})));
        hir::HirModule Hir(Module->Index, "m");
        Hir.addGlobalVar({.GlobalDef = TableDef, .Type = Array, .MaterializedInit = Id});
        Hir.addGlobalVar({.GlobalDef = DataDef, .Type = Types.builtinBool(), .MaterializedInit = Pool.intern(ComptimeValue::makeBool(Types.builtinBool(), false))});
        ReachabilityCollector Collector(Session);
        const std::array<const hir::HirModule*, 1> Modules = {&Hir};
        ASSERT_TRUE(Collector.collectPackageReachability(Harness.PackageModules, Modules, {}, {}, std::nullopt));
        const auto Plans = Collector.symbolPlans();
        ASSERT_EQ(Plans.size(), 2U);
        EXPECT_EQ(Plans[0].Def, TableDef);
        EXPECT_EQ(Plans[1].Def, DataDef);
        EXPECT_EQ(Plans[1].Linkage, MachineLinkageKind::ExternalStrong);
    }

    // Invalid and unresolved nodes must fail the whole key, including nested nodes, without poisoning the cache.
    TEST(TypeKeyTest, InvalidNodesNeverEncodeAsVoid)
    {
        SemaTestHarness Harness;
        auto& Types = Harness.Session->typeTable();
        TypeKeyEncoder Encoder(*Harness.Session);
        const std::array Elements = {Types.builtinBool(), Types.builtinError()};
        hir::SemFuncSig ReceiverSig;
        ReceiverSig.ReceiverType = Types.builtinBool();
        ReceiverSig.ReturnType = Types.builtinVoid();
        const hir::TypeId Invalid[] = {
            {},
            Types.builtinError(),
            Types.builtinComptimeInt(),
            Types.builtinComptimeFloat(),
            Types.builtinUntypedNullptr(),
            Types.internPointer({}, hir::Qualifier::Const),
            Types.internSlice(Types.builtinUntypedNullptr(), hir::Qualifier::Const),
            Types.internTuple(Elements),
            Types.internFunc({}),
            Types.internFunc(ReceiverSig),
            Types.internNominal({}, hir::TypeFlags::None),
            {Types.typeCount()},
        };
        for (const auto Id : Invalid)
        {
            SCOPED_TRACE(Id.Index);
            const auto Key = Encoder.encodeType(Id);
            EXPECT_TRUE(Key.Bytes.empty());
            EXPECT_EQ(Key.Hash64, 0U);
            EXPECT_EQ(Harness.Session->findCachedTypeKey(Id), nullptr);
        }
        EXPECT_EQ(Encoder.encodeType(Types.builtinVoid()).Bytes, (std::vector<std::uint8_t>{0x03U, 0x0FU}));
        EXPECT_EQ(Harness.Session->findCachedTypeKey(Types.builtinVoid()), nullptr);
        EXPECT_EQ(Encoder.encodeAndCacheType(Types.builtinVoid()).Bytes, (std::vector<std::uint8_t>{0x03U, 0x0FU}));
        EXPECT_NE(Harness.Session->findCachedTypeKey(Types.builtinVoid()), nullptr);
    }

    // A method host contributes a function tag and forces keyword positions on its generated struct.
    TEST(TypeKeyTest, HostedDeclarationPathsKeepLayerOrderAndStableSpelling)
    {
        SemaTestHarness Harness;
        const auto HostModule = Harness.addSourceModule("h", "");
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(HostModule);
        ASSERT_TRUE(Module);

        SemDeclHeader Host;
        Host.Kind = SemDeclKind::Method;
        Host.Name = core::NamePool::instance().intern("f");
        Host.Origin.KeywordOriginModule = *HostModule;
        Host.Origin.KeywordTokenOrdinal = 1U;
        const auto HostId = Harness.Session->allocateDefId(*HostModule, Host);

        SemDeclHeader Leaf;
        Leaf.Kind = SemDeclKind::Struct;
        Leaf.Name = core::NamePool::instance().intern("S");
        Leaf.Origin.HostDefModule = *HostModule;
        Leaf.Origin.HostDeclDef = HostId;
        Leaf.Origin.KeywordOriginModule = *Module;
        Leaf.Origin.KeywordTokenOrdinal = 2U;
        const auto LeafId = Harness.Session->allocateDefId(*Module, Leaf);
        TypeKeyEncoder Encoder(*Harness.Session);
        const std::vector<std::uint8_t> Path = {1, 'h', 3, 0x0C, 1, 'h', 0, 0, 0, 0x07, 1, 'f', 1, 1, 'h', 1, 0, 0, 0, 0x01, 1, 'S', 1, 1, 'm', 2, 0, 0, 0};
        EXPECT_EQ(Encoder.encodeDeclPath(LeafId, nullptr), Path);
        ASSERT_TRUE(Encoder.prepareStableDeclKeys(Harness.PackageModules));
        const std::vector<std::uint8_t> Stable = {3, 1, 'h', 2, 0x0C, 1, 'h', 0, 0, 0, 0x07, 1, 'f', 1, 1, 'h', 1, 0, 0, 0, 6, 'S', 't', 'r', 'u', 'c', 't', 1, 'S', 1, 1, 'm', 2, 0, 0};
        EXPECT_EQ(Encoder.encodeStableDeclKey(LeafId), Stable);

        Harness.Session->getMutableDeclHeader(HostId)->OwnerDef = HostId;
        EXPECT_TRUE(Encoder.encodeDeclPath(LeafId, nullptr).empty());
        EXPECT_TRUE(Encoder.encodeDeclPath(HostId, nullptr).empty());
    }

    // The signed and unsigned width tags, slice mutability and DAG references retain their exact v3 bytes.
    TEST(TypeKeyTest, ScalarAndSliceTagsRemainStable)
    {
        SemaTestHarness Harness;
        auto& Types = Harness.Session->typeTable();
        TypeKeyEncoder Encoder(*Harness.Session);
        const auto I8 = Types.builtinInt(8U, hir::Signedness::Signed);
        const hir::TypeId Elements[] = {
            I8,
            Types.builtinInt(16U, hir::Signedness::Signed),
            Types.builtinInt(32U, hir::Signedness::Signed),
            Types.builtinInt(64U, hir::Signedness::Signed),
            Types.builtinInt(8U, hir::Signedness::Unsigned),
            Types.builtinInt(16U, hir::Signedness::Unsigned),
            Types.builtinInt(32U, hir::Signedness::Unsigned),
            Types.builtinInt(64U, hir::Signedness::Unsigned),
            Types.internSlice(I8, hir::Qualifier::Const),
            Types.internSlice(I8, hir::Qualifier::Mut),
        };
        const auto Tuple = Types.internTuple(Elements);
        const std::vector<std::uint8_t> Expected = {0x03U, 0x28U, 0x0AU, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x25U, 0x00U, 0x01U, 0x26U, 0x00U, 0x01U};
        EXPECT_EQ(Encoder.encodeType(Tuple).Bytes, Expected);
        EXPECT_EQ(Encoder.encodeType(Tuple).Hash64, 0xd6f0a48a0edab86dULL);
    }

    // A 32-bit target encodes isize in four bytes alongside a two-byte u16 and rejects an unsigned tag for a signed value.
    TEST(TypeKeyTest, IntegerArgumentsRespectTargetWidthAndSignedness)
    {
        SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86));
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(Module);
        auto& Types = Harness.Session->typeTable();
        auto& Pool = Harness.Session->constValPool();
        const auto ISize = Types.builtinSizeInt(hir::Signedness::Signed);
        const auto U16 = Types.builtinInt(16U, hir::Signedness::Unsigned);
        const auto SignedBits = core::IntegerBits::fromSigned(32U, -2);
        const auto UnsignedBits = core::IntegerBits::fromUnsigned(16U, 0x1234U);
        ASSERT_TRUE(SignedBits);
        ASSERT_TRUE(UnsignedBits);
        const auto SignedValue = Pool.intern(ComptimeValue::makeSignedInt(ISize, *SignedBits));
        const auto UnsignedValue = Pool.intern(ComptimeValue::makeUnsignedInt(U16, *UnsignedBits));
        std::array Args = {hir::GenericArg::makeValue(ISize, SignedValue), hir::GenericArg::makeValue(U16, UnsignedValue)};

        SemDeclHeader Header;
        Header.Kind = SemDeclKind::Struct;
        Header.Name = core::NamePool::instance().intern("S");
        hir::MonomorphKey Instance;
        Instance.TemplateDef = Harness.Session->allocateDefId(*Module, Header);
        Instance.CanonicalArgs = Args;
        TypeKeyEncoder Encoder(*Harness.Session);
        const std::vector<std::uint8_t> Expected = {0x01U, 'm', 0x01U, 0x01U, 0x01U, 'S', 0x00U, 0x02U, 0x01U, 0x09U, 0xFEU, 0xFFU, 0xFFU, 0xFFU, 0x01U, 0x06U, 0x34U, 0x12U, 0x00U};
        EXPECT_EQ(Encoder.encodeDeclPath(Instance.TemplateDef, &Instance), Expected);
        Args.front() = hir::GenericArg::makeValue(Types.builtinSizeInt(hir::Signedness::Unsigned), SignedValue);
        EXPECT_TRUE(Encoder.encodeDeclPath(Instance.TemplateDef, &Instance).empty());
    }

    // Both declaration paths and instance keys reject an unresolved generic argument instead of emitting a partial frame.
    TEST(TypeKeyTest, InvalidGenericArgumentsRejectEnclosingKeys)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(Module);
        SemDeclHeader Header;
        Header.Name = core::NamePool::instance().intern("Box");
        Header.Kind = SemDeclKind::Struct;
        Header.Origin.KeywordOriginModule = *Module;
        Header.Origin.KeywordTokenOrdinal = 0U;
        hir::MonomorphKey Instance;
        Instance.TemplateDef = Harness.Session->allocateDefId(*Module, Header);
        std::array<hir::GenericArg, 1> Args{hir::GenericArg::makeType({})};
        Instance.CanonicalArgs = Args;
        TypeKeyEncoder Encoder(*Harness.Session);
        ASSERT_TRUE(Encoder.prepareStableDeclKeys(Harness.PackageModules));
        EXPECT_TRUE(Encoder.encodeInstanceKey(&Instance).empty());
        EXPECT_TRUE(Encoder.encodeDeclPath(Instance.TemplateDef, &Instance).empty());
        Args.front() = hir::GenericArg::makeType(Harness.Session->typeTable().builtinBool());
        EXPECT_FALSE(Encoder.encodeInstanceKey(&Instance).empty());
        const std::vector<std::uint8_t> Expected = {0x01U, 'm', 0x01U, 0x01U, 0x03U, 'B', 'o', 'x', 0x00U, 0x01U, 0x00U, 0x0DU, 0x00U};
        EXPECT_EQ(Encoder.encodeDeclPath(Instance.TemplateDef, &Instance), Expected);
    }

    // Non-enum nominal constant arguments and unpopulated enum tag metadata must fail encoding, and hierarchy invalidation must purge cached dependent keys and layouts.
    TEST(TypeKeyTest, RejectsInvalidConstValuesAndInvalidatesDependentCaches)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(Module);
        auto& Types = Harness.Session->typeTable();
        TypeKeyEncoder Encoder(*Harness.Session);

        SemDeclHeader StructHdr;
        StructHdr.Name = core::NamePool::instance().intern("Box");
        StructHdr.Kind = SemDeclKind::Struct;
        StructHdr.Origin.KeywordOriginModule = *Module;
        StructHdr.Origin.KeywordTokenOrdinal = 1U;
        const hir::DefId StructDef = Harness.Session->allocateDefId(*Module, StructHdr);
        const hir::TypeId StructTy = Types.internNominal(StructDef, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
        const hir::TypeId StructPtrTy = Types.internPointer(StructTy, hir::Qualifier::Const);

        hir::TypeLayout Layout;
        Layout.ByteSize = 4U;
        Layout.ByteAlign = 4U;
        Layout.Type = StructTy;
        Harness.Session->storeComputedLayout(Layout);
        ASSERT_FALSE(Encoder.encodeAndCacheType(StructPtrTy).Bytes.empty());
        ASSERT_NE(Harness.Session->findCachedTypeKey(StructPtrTy), nullptr);

        Harness.Session->queryEngine().invalidateSubgraph(QueryKey::makeType(QueryKind::ClassOrInterfaceHierarchy, StructTy));
        EXPECT_EQ(Harness.Session->layoutTable().findLayout(StructTy), nullptr);
        EXPECT_EQ(Harness.Session->findCachedTypeKey(StructTy), nullptr);
        EXPECT_EQ(Harness.Session->findCachedTypeKey(StructPtrTy), nullptr);

        // encodeStableDeclKey must reject declarations whose StableDeclOrdinal has not been prepared.
        EXPECT_TRUE(Encoder.encodeStableDeclKey(StructDef).empty());
        ASSERT_TRUE(Encoder.prepareStableDeclKeys(Harness.PackageModules));
        EXPECT_FALSE(Encoder.encodeStableDeclKey(StructDef).empty());

        // Non-enum nominal type used as a generic value arg must fail encoding rather than defaulting to i32.
        const auto Bits7 = core::IntegerBits::fromSigned(32U, 7);
        ASSERT_TRUE(Bits7.has_value());
        const hir::ConstValId IntVal = Harness.Session->constValPool().intern(ComptimeValue::makeSignedInt(Types.builtinInt(32U, hir::Signedness::Signed), *Bits7));
        std::array<hir::GenericArg, 1> BadValueArg{hir::GenericArg::makeValue(StructTy, IntVal)};
        hir::MonomorphKey BadKey;
        BadKey.TemplateDef = StructDef;
        BadKey.CanonicalArgs = BadValueArg;
        EXPECT_TRUE(Encoder.encodeInstanceKey(&BadKey).empty());

        // A raw discriminant requires complete metadata and a declared variant.
        SemDeclHeader EnumHdr;
        EnumHdr.Name = core::NamePool::instance().intern("Color");
        EnumHdr.Kind = SemDeclKind::Enum;
        EnumHdr.Origin.KeywordOriginModule = *Module;
        EnumHdr.Origin.KeywordTokenOrdinal = 2U;
        const hir::DefId EnumDef = Harness.Session->allocateDefId(*Module, EnumHdr);
        const hir::TypeId EnumTy = Types.internNominal(EnumDef, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
        BadValueArg[0] = hir::GenericArg::makeValue(EnumTy, IntVal);
        EXPECT_TRUE(Encoder.encodeInstanceKey(&BadKey).empty());

        hir::NominalTypeInfo EnumInfo;
        EnumInfo.EnumTagType = Types.builtinInt(32U, hir::Signedness::Signed);
        Harness.Session->storeNominalInfo(EnumTy, EnumInfo);
        EXPECT_TRUE(Encoder.encodeInstanceKey(&BadKey).empty());
        const hir::EnumVariantMeta Variants[] = {{.IsSigned = true, .DiscriminantBits = 7U}};
        EnumInfo.EnumVariants = Variants;
        Harness.Session->storeNominalInfo(EnumTy, EnumInfo);
        EXPECT_FALSE(Encoder.encodeInstanceKey(&BadKey).empty());

        // Mismatched ComptimeValueKind (bool value for i32 type) must fail encoding.
        const hir::ConstValId BoolVal = Harness.Session->constValPool().intern(ComptimeValue::makeBool(Types.builtinBool(), true));
        BadValueArg[0] = hir::GenericArg::makeValue(Types.builtinInt(32U, hir::Signedness::Signed), BoolVal);
        EXPECT_TRUE(Encoder.encodeInstanceKey(&BadKey).empty());
    }
} // namespace ink::sema::test
