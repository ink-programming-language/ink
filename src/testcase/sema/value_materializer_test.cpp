#include "sema_test_helpers.h"

#include "ink/sema/comptime/value_materializer.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/type_display.h"

#include <array>
#include <bit>
#include <cstdint>

namespace ink::sema::test
{
    // ct-materialize: a readonly slice changes the target category along an otherwise legal recursive path.
    TEST(ValueMaterializerTest, TypeGraphDistinguishesOwnedSlotsAndViews)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Graph { var edges: slice[Graph]; }
struct Counter { #[mutable] var hits: i32; }
struct Box { var values: slice[Counter]; }
)ink");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        const auto Nominal = [&](std::string_view Name)
        {
            return Types.findNominal(Harness.findDecl(*Mod, Name).value_or(hir::DefId{})).value_or(hir::TypeId{});
        };
        const auto Graph = Nominal("Graph");
        const auto Counter = Nominal("Counter");
        const auto Box = Nominal("Box");
        ASSERT_TRUE(Graph.valid() && Counter.valid() && Box.valid());
        ValueMaterializer Materializer(Session);
        using enum MaterializeTargetKind;
        EXPECT_TRUE(Materializer.isTypeAdmissible(Graph, OwnedTargetSlot));
        EXPECT_TRUE(Materializer.isTypeAdmissible(Graph, ReadonlyShared));
        EXPECT_TRUE(Materializer.isTypeAdmissible(Counter, OwnedTargetSlot));
        EXPECT_FALSE(Materializer.isTypeAdmissible(Counter, ReadonlyShared));
        EXPECT_FALSE(Materializer.isTypeAdmissible(Box, OwnedTargetSlot));
        EXPECT_TRUE(Materializer.isTypeAdmissible(Types.internPointer(Counter, hir::Qualifier::Const), ReadonlyShared));
        EXPECT_TRUE(Materializer.isTypeAdmissible(Types.internSlice(Counter, hir::Qualifier::Mut), ReadonlyShared));
        const auto Key = QueryKey::makeType(QueryKind::MaterializeOwnedType, Box);
        const auto Result = Session.findMaterializeTypeResult(Key);
        ASSERT_TRUE(Result);
        EXPECT_EQ(Result->OffendingType, Counter);
        EXPECT_EQ(Result->Failure, MaterializeFailure::InteriorMutability);
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMaterializeTypeInadmissible));
        Session.queryEngine().invalidateSubgraph(QueryKey::makeType(QueryKind::MaterializeSharedType, Counter));
        EXPECT_FALSE(Session.findMaterializeTypeResult(Key));
        EXPECT_TRUE(Session.findMaterializeTypeResult(QueryKey::makeType(QueryKind::MaterializeOwnedType, Counter)));
        const auto& Origin = Session.findLoadedDeclHeader(Types.get(Box).NominalDef)->Origin;
        EXPECT_FALSE(Materializer.checkTypeAdmissible(Box, OwnedTargetSlot, Origin.Source, Origin.Span));
        INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaMaterializeTypeInadmissible));
        EXPECT_STREQ(Error->code(), "INK-S0925");
        EXPECT_EQ(Error->Span, Origin.Span);
    }

    // ct-materialize. Removing and restoring a nested mutable field must invalidate only the dependent negative and positive results.
    TEST(ValueMaterializerTest, InheritedFlagsInvalidateNegativeResults)
    {
        using enum MaterializeTargetKind;
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", "struct Counter { #[mutable] var hits: i32; }");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        const auto Counter = *Types.findNominal(*Harness.findDecl(*Module, "Counter"));
        const auto I32 = Types.lookupBuiltin("i32");
        const auto Tuple = Types.internTuple(std::array{Counter, I32});
        const auto Array = Types.internArray(Tuple, 2U);
        const auto View = Types.internSlice(Array, hir::Qualifier::Const);
        const auto Pointer = Types.internPointer(Array, hir::Qualifier::Const);
        const auto Key = QueryKey::makeType(QueryKind::MaterializeSharedType, Array);
        ValueMaterializer Materializer(Session);
        ASSERT_TRUE(Materializer.isTypeAdmissible(I32, ReadonlyShared));
        ASSERT_FALSE(Materializer.isTypeAdmissible(View, OwnedTargetSlot));
        ASSERT_TRUE(Materializer.isTypeAdmissible(Pointer, ReadonlyShared));
        EXPECT_FALSE(Session.queryEngine().dependenciesOf(Key).empty());
        const auto InitialFlags = Types.get(Counter).Flags;
        for (bool Mutable : {false, true})
        {
            auto Info = *Session.layoutTable().findNominalInfo(Counter);
            std::array Fields{Info.Fields.front()};
            Fields.front().IsMutableAttr = Mutable;
            Info.Fields = Fields;
            Session.storeNominalInfo(Counter, Info);
            Types.updateNominalFlags(Counter, Mutable ? InitialFlags : hir::TypeFlags::HasTrivialDrop | hir::TypeFlags::IsUnmanaged);
            EXPECT_FALSE(Session.findMaterializeTypeResult(Key));
            EXPECT_TRUE(Session.findMaterializeTypeResult(QueryKey::makeType(QueryKind::MaterializeSharedType, I32)));
            EXPECT_EQ(Materializer.isTypeAdmissible(View, OwnedTargetSlot), !Mutable);
            EXPECT_TRUE(Materializer.isTypeAdmissible(Pointer, ReadonlyShared));
        }
    }

    // arith-float: normalize nested NaN payloads only in the snapshot, preserving the original bits and negative zero.
    TEST(ValueMaterializerTest, CanonicalizesDetachedFloatLeavesAndLargeRepeats)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        const auto Single = Types.lookupBuiltin("f32");
        const auto Double = Types.lookupBuiltin("f64");
        const auto Array = Types.internArray(Single, 1ULL << 35U);
        const std::array Parts{Array, Double, Double};
        const auto Tuple = Types.internTuple(Parts);
        const auto First = ComptimeValue::makeFloat32(Single, std::bit_cast<float>(0xFFC00AAAU));
        const auto Second = ComptimeValue::makeFloat64(Double, std::bit_cast<double>(0xFFF8000000000001ULL));
        const auto Input = ComptimeValue::makeAggregate(Tuple, {ComptimeValue::makeRepeatedArray(Array, First), Second, ComptimeValue::makeFloat64(Double, -0.0)});
        ValueMaterializer Materializer(Session);
        const auto Result = Materializer.materializeToRuntimeConst(Input, Tuple, MaterializeTargetKind::OwnedTargetSlot, {}, {});
        ASSERT_TRUE(Result);
        EXPECT_EQ(std::bit_cast<std::uint32_t>(Input.Elements[0].Elements[0].float32Value()), 0xFFC00AAAU);
        EXPECT_EQ(std::bit_cast<std::uint64_t>(Input.Elements[1].float64Value()), 0xFFF8000000000001ULL);
        const auto& Snapshot = Session.constValPool().get(*Result);
        ASSERT_EQ(Snapshot.Elements.size(), 3U);
        ASSERT_TRUE(Snapshot.Elements.front().IsArrayRepeat);
        ASSERT_EQ(Snapshot.Elements.front().Elements.size(), 1U);
        EXPECT_EQ(std::bit_cast<std::uint32_t>(Snapshot.Elements[0].Elements[0].float32Value()), 0x7FC00000U);
        EXPECT_EQ(std::bit_cast<std::uint64_t>(Snapshot.Elements[1].float64Value()), 0x7FF8000000000000ULL);
        EXPECT_EQ(std::bit_cast<std::uint64_t>(Snapshot.Elements[2].float64Value()), 0x8000000000000000ULL);
        EXPECT_EQ(Materializer.materializeToRuntimeConst(Input, Tuple, MaterializeTargetKind::ReadonlyShared, {}, {}), Result);
    }

    // layout-ffi-validity. A prepared snapshot must match the evaluated
    // logical tag and a declared variant, including when no variant exists.
    TEST(ValueMaterializerTest, PreparedDiscriminantsMatchEvaluatedVariants)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
enum Tone { case Dark = -3, Light = 7; }
#[tag(i8)] enum Empty {}
const Chosen: Tone = Tone.Dark;
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto Chosen = Harness.findDecl(*Module, "Chosen");
        const auto Empty = Harness.findDecl(*Module, "Empty");
        ASSERT_TRUE(Chosen && Empty);
        const auto Evaluated = Session.findMaterializedGlobalInit(*Chosen, nullptr);
        const auto EmptyType = Session.typeTable().findNominal(*Empty);
        ASSERT_TRUE(Evaluated && EmptyType);
        const auto Tone = Session.constValPool().get(*Evaluated).Type;
        const auto& Origin = Session.findLoadedDeclHeader(*Chosen)->Origin;
        ValueMaterializer Materializer(Session);
        const auto Prepare = [&](hir::TypeId Type, std::uint32_t Width, std::int64_t Tag)
        {
            const auto Bits = core::IntegerBits::fromSigned(Width, Tag);
            EXPECT_TRUE(Bits);
            return Materializer.materializeToRuntimeConst(ComptimeValue::makeSignedInt(Type, *Bits), Type, MaterializeTargetKind::OwnedTargetSlot, Origin.Source, Origin.Span);
        };
        EXPECT_EQ(Prepare(Tone, 64U, -3), Evaluated);
        EXPECT_FALSE(Prepare(Tone, 8U, -3));
        EXPECT_FALSE(Prepare(Tone, 64U, 0));
        EXPECT_FALSE(Prepare(*EmptyType, 8U, 0));
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMaterializeTypeInadmissible), 3U);
    }

    // layout-ffi-validity. Disallow surrogate characters, out-of-range
    // scalars and symbol payloads whose ABI or parameter type is inconsistent.
    TEST(ValueMaterializerTest, ValidatesScalarsAndStaticFunctionSignatures)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
func inc(n: i32) -> i32 { return n + 1; }
func wide(n: i64) -> i32 { return 0; }
#[abi("C")] #[linkImport("foreign")] func external(n: i32) -> i32;
const Call: func_ptr(i32) -> i32 = inc;
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        ValueMaterializer Materializer(Session);
        const auto Call = Harness.findDecl(*Module, "Call");
        const auto Inc = Harness.findDecl(*Module, "inc");
        const auto Wide = Harness.findDecl(*Module, "wide");
        const auto External = Harness.findDecl(*Module, "external");
        ASSERT_TRUE(Call && Inc && Wide && External);
        const auto& Origin = Session.findLoadedDeclHeader(*Call)->Origin;
        const auto Prepare = [&](const ComptimeValue& Value)
        {
            return Materializer.materializeToRuntimeConst(Value, Value.Type, MaterializeTargetKind::ReadonlyShared, Origin.Source, Origin.Span);
        };
        const auto Evaluated = Session.findMaterializedGlobalInit(*Call, nullptr);
        ASSERT_TRUE(Evaluated);
        const auto Type = Session.constValPool().get(*Evaluated).Type;
        EXPECT_EQ(Prepare(ComptimeValue::makeFuncSym(Type, *Inc)), Evaluated);
        EXPECT_FALSE(Prepare(ComptimeValue::makeFuncSym(Type, *Wide)));
        EXPECT_FALSE(Prepare(ComptimeValue::makeFuncSym(Type, *External)));
        const auto Char = Session.typeTable().builtinChar();
        EXPECT_TRUE(Prepare(ComptimeValue::makeChar(Char, 0x10FFFFU)));
        EXPECT_FALSE(Prepare(ComptimeValue::makeChar(Char, 0xD800U)));
        EXPECT_FALSE(Prepare(ComptimeValue::makeChar(Char, 0x110000U)));
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMaterializeTypeInadmissible), 4U);
    }

    // ct-materialize: an inactive union fails distinctly, while an active snapshot carries its original field number.
    TEST(ValueMaterializerTest, ActiveUnionUsesOnlyTheChosenField)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "union Number { var bits: u64; var n: i32; }");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto Def = Harness.findDecl(*Mod, "Number");
        ASSERT_TRUE(Def);
        const auto Type = Session.typeTable().findNominal(*Def);
        ASSERT_TRUE(Type);
        const auto& Origin = Session.findLoadedDeclHeader(*Def)->Origin;
        const auto Bits = core::IntegerBits::fromSigned(32U, -19);
        ASSERT_TRUE(Bits);
        const auto N = ComptimeValue::makeSignedInt(Session.typeTable().lookupBuiltin("i32"), *Bits);
        const auto Value = ComptimeValue::makeUnion(*Type, 1U, N);
        ValueMaterializer Materializer(Session);
        const auto Result = Materializer.materializeToRuntimeConst(Value, *Type, MaterializeTargetKind::OwnedTargetSlot, Origin.Source, Origin.Span);
        ASSERT_TRUE(Result) << Harness.dumpDiagnostics();
        const auto& Active = Session.constValPool().get(*Result);
        EXPECT_EQ(Active.ActiveUnionFieldIndex, 1U);
        ASSERT_EQ(Active.Elements.size(), 1U);
        EXPECT_EQ(Active.Elements.front().intValue(), N.intValue());
        EXPECT_FALSE(Materializer.materializeToRuntimeConst(ComptimeValue::makeUninitialized(*Type), *Type, MaterializeTargetKind::OwnedTargetSlot, Origin.Source, Origin.Span));
        INK_ASSERT_OK_AND_ASSIGN(const auto* Error, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaMaterializeInactiveUnion));
        EXPECT_STREQ(Error->code(), "INK-S0934");
        EXPECT_EQ(Error->Span, Origin.Span);
        const auto Uninitialized = ComptimeValue::makeUnion(*Type, 1U, ComptimeValue::makeUninitialized(N.Type));
        EXPECT_FALSE(Materializer.materializeToRuntimeConst(Uninitialized, *Type, MaterializeTargetKind::ReadonlyShared, Origin.Source, Origin.Span));
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaComptimeReadUninitializedSlot));
    }

    // ct-materialize. Cross-check prepared pointers against typed array/field offsets, including padding, packed paths and empty arrays.
    TEST(ValueMaterializerTest, StaticAddressesRequireARealAlignedSubobject)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
struct Data { const tag: u8; const items: array[i32, 2]; }
#[packed] struct Packed { const value: i32; }
const values: Data = Data(1, [5, 7]);
const packedValue: Packed = Packed(6);
const empty: array[i32, 0] = [];
const last: *const i32 = &values.items[1];
)ink");
        ASSERT_TRUE(Module && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto Values = Harness.findDecl(*Module, "values");
        const auto Packed = Harness.findDecl(*Module, "packedValue");
        const auto Empty = Harness.findDecl(*Module, "empty");
        const auto Last = Harness.findDecl(*Module, "last");
        ASSERT_TRUE(Values && Packed && Empty && Last);
        const auto Id = Session.findMaterializedGlobalInit(*Last, nullptr);
        ASSERT_TRUE(Id);
        const auto Type = Session.constValPool().get(*Id).Type;
        const auto& Origin = Session.findLoadedDeclHeader(*Values)->Origin;
        ValueMaterializer Materializer(Session);
        const auto Check = [&](hir::DefId Def, std::uint64_t Offset)
        {
            return Materializer.materializeToRuntimeConst(ComptimeValue::makeGlobalAddr(Type, Def, nullptr, Offset), Type, MaterializeTargetKind::OwnedTargetSlot, Origin.Source, Origin.Span);
        };
        EXPECT_EQ(Check(*Values, 8U), Id);
        EXPECT_TRUE(Check(*Values, 4U));
        EXPECT_FALSE(Check(*Values, 0U));
        EXPECT_FALSE(Check(*Values, 1U));
        EXPECT_FALSE(Check(*Values, 5U));
        EXPECT_FALSE(Check(*Values, UINT64_MAX));
        EXPECT_FALSE(Check(*Packed, 0U));
        EXPECT_FALSE(Check(*Empty, 0U));
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMaterializeNonStaticBorrow), 6U);
    }

    // ct-materialize: preserve a nonempty view's proven base and offset, rejecting wrapped ranges and mutable storage.
    TEST(ValueMaterializerTest, StaticSlicesPreserveProvenanceAndCheckExtent)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", "const values: array[i32, 3] = [1, 2, 3]; var writable: array[i32, 3] = [4, 5, 6];");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        const auto Const = Harness.findDecl(*Mod, "values");
        const auto Var = Harness.findDecl(*Mod, "writable");
        ASSERT_TRUE(Const && Var);
        const auto& Origin = Session.findLoadedDeclHeader(*Const)->Origin;
        const auto Element = Types.lookupBuiltin("i32");
        const auto View = Types.internSlice(Element, hir::Qualifier::Const);
        const auto Mutable = Types.internSlice(Element, hir::Qualifier::Mut);
        ValueMaterializer Materializer(Session);
        const auto Extract = [&](hir::TypeId Type, hir::DefId Base, std::uint64_t Count, std::uint64_t Offset)
        {
            return Materializer.materializeToRuntimeConst(ComptimeValue::makeGlobalSlice(Type, Base, nullptr, Count, Offset), Type, MaterializeTargetKind::OwnedTargetSlot, Origin.Source, Origin.Span);
        };
        const auto ViewId = Extract(View, *Const, 2U, 1U);
        ASSERT_TRUE(ViewId) << Harness.dumpDiagnostics();
        const auto Slice = Session.constValPool().get(*ViewId).globalSliceValue();
        EXPECT_EQ(Slice.GlobalDef, *Const);
        EXPECT_EQ(Slice.Offset, 1U);
        EXPECT_EQ(Slice.Length, 2U);
        EXPECT_NE(ViewId, Extract(View, *Const, 2U, 0U));
        const auto Empty = Extract(Mutable, *Var, 0U, 2U);
        ASSERT_TRUE(Empty);
        EXPECT_EQ(Empty, Extract(Mutable, {}, 0U, 0U));
        EXPECT_FALSE(Session.constValPool().get(*Empty).globalSliceValue().GlobalDef.valid());
        EXPECT_FALSE(Extract(View, *Const, UINT64_MAX, 2U));
        EXPECT_FALSE(Extract(View, *Const, 1U, UINT64_MAX));
        EXPECT_FALSE(Extract(View, *Var, 1U, 0U));
        EXPECT_FALSE(Extract(Mutable, *Var, 1U, 0U));
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMaterializeNonStaticBorrow), 3U);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaMaterializeMutablePtrForbidden), 1U);
    }
} // namespace ink::sema::test
