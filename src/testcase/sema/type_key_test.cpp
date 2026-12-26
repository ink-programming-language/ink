#include "sema_test_helpers.h"

#include "ink/core/name/name_pool.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/types/type_key_encoder.h"

#include <array>
#include <cstdint>
#include <vector>

namespace ink::sema::test
{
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
        EXPECT_EQ(Encoder.encodeType(Tuple).Hash64, TypeKeyEncoder::computeFnv1a64(Expected));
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

        // Enum without populated NominalTypeInfo must also fail encoding until EnumTagType is populated.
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
        EXPECT_FALSE(Encoder.encodeInstanceKey(&BadKey).empty());

        // Mismatched ComptimeValueKind (bool value for i32 type) must fail encoding.
        const hir::ConstValId BoolVal = Harness.Session->constValPool().intern(ComptimeValue::makeBool(Types.builtinBool(), true));
        BadValueArg[0] = hir::GenericArg::makeValue(Types.builtinInt(32U, hir::Signedness::Signed), BoolVal);
        EXPECT_TRUE(Encoder.encodeInstanceKey(&BadKey).empty());
    }
} // namespace ink::sema::test
