#include "sema_test_helpers.h"

#include "ink/core/name/name_pool.h"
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
        const hir::TypeId Invalid[] = {
            {},
            Types.builtinError(),
            Types.builtinComptimeInt(),
            Types.builtinComptimeFloat(),
            Types.builtinUntypedNullptr(),
            Types.internPointer({}, true),
            Types.internSlice(Types.builtinUntypedNullptr(), false),
            Types.internTuple(Elements),
            Types.internFunc({}),
            Types.internNominal({}, hir::TypeFlags::None),
            {Types.typeCount()},
        };
        for (const auto Id : Invalid)
        {
            SCOPED_TRACE(Id.Index);
            const auto Key = Encoder.encodeType(Id);
            EXPECT_TRUE(Key.Bytes.empty());
            EXPECT_EQ(Key.Hash64, 0U);
            EXPECT_TRUE(Types.findCachedTypeKey(Id).empty());
            EXPECT_EQ(Types.findCachedTypeKeyHash64(Id), 0U);
        }
        EXPECT_EQ(Encoder.encodeType(Types.builtinVoid()).Bytes, (std::vector<std::uint8_t>{0x03U, 0x0FU}));
    }

    // The signed and unsigned width tags, slice mutability and DAG references retain their exact v3 bytes.
    TEST(TypeKeyTest, ScalarAndSliceTagsRemainStable)
    {
        SemaTestHarness Harness;
        auto& Types = Harness.Session->typeTable();
        TypeKeyEncoder Encoder(*Harness.Session);
        const auto I8 = Types.builtinInt(8U, true);
        const hir::TypeId Elements[] = {
            I8,
            Types.builtinInt(16U, true),
            Types.builtinInt(32U, true),
            Types.builtinInt(64U, true),
            Types.builtinInt(8U, false),
            Types.builtinInt(16U, false),
            Types.builtinInt(32U, false),
            Types.builtinInt(64U, false),
            Types.internSlice(I8, false),
            Types.internSlice(I8, true),
        };
        const auto Tuple = Types.internTuple(Elements);
        const std::vector<std::uint8_t> Expected = {0x03U, 0x28U, 0x0AU, 0x01U, 0x02U, 0x03U, 0x04U, 0x05U, 0x06U, 0x07U, 0x08U, 0x25U, 0x00U, 0x01U, 0x26U, 0x00U, 0x01U};
        EXPECT_EQ(Encoder.encodeType(Tuple).Bytes, Expected);
        EXPECT_EQ(Encoder.encodeType(Tuple).Hash64, TypeKeyEncoder::computeFnv1a64(Expected));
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
        std::array<hir::GenericArg, 1> Args{};
        Instance.CanonicalArgs = Args;
        TypeKeyEncoder Encoder(*Harness.Session);
        EXPECT_TRUE(Encoder.encodeInstanceKey(&Instance).empty());
        EXPECT_TRUE(Encoder.encodeDeclPath(Instance.TemplateDef, &Instance).empty());
        Args.front().TypeArg = Harness.Session->typeTable().builtinBool();
        EXPECT_FALSE(Encoder.encodeInstanceKey(&Instance).empty());
        const std::vector<std::uint8_t> Expected = {0x01U, 'm', 0x01U, 0x01U, 0x03U, 'B', 'o', 'x', 0x00U, 0x01U, 0x00U, 0x0DU, 0x00U};
        EXPECT_EQ(Encoder.encodeDeclPath(Instance.TemplateDef, &Instance), Expected);
    }
} // namespace ink::sema::test
