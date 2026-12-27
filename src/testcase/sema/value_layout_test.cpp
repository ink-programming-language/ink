#include "sema_test_helpers.h"

#include "ink/sema/query/query_engine.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace ink::sema::test
{
    namespace
    {
        hir::TypeId nominalType(const SemaTestHarness& Harness, ModuleId Module, std::string_view Name)
        {
            const auto Def = Harness.findDecl(Module, Name);
            INK_RETURN_IF(!Def, hir::TypeId{});
            return Harness.Session->typeTable().findNominal(*Def).value_or(hir::TypeId{});
        }

        const hir::TypeLayout* nominalLayout(const SemaTestHarness& Harness, ModuleId Module, std::string_view Name)
        {
            return Harness.Session->findComputedLayout(nominalType(Harness, Module, Name));
        }
    } // namespace

    // layout-pointer-abi and layout-struct-default require positive strides even without a single stored element.
    TEST(ValueLayoutTest, EmptyArraysAndTuplesStillHaveAnAddress)
    {
        SemaTestHarness Harness;
        auto& Types = Harness.Session->typeTable();
        LayoutCalculator Layouts(*Harness.Session);
        const auto Empty = Types.internTuple({});
        const auto Word = Types.builtinInt(64U, hir::Signedness::Unsigned);
        const auto Zero = Types.internArray(Word, 0U);
        const std::array Parts = {Empty, Zero, Types.builtinBool()};
        const auto* Tuple = Layouts.computeLayout(Types.internTuple(Parts), {}, {});
        ASSERT_NE(Tuple, nullptr);
        EXPECT_EQ(Tuple->ByteSize, 24U);
        EXPECT_EQ(Tuple->ByteAlign, 8U);
        ASSERT_EQ(Tuple->Fields.size(), 3U);
        EXPECT_EQ(Tuple->Fields[0].ByteSize, 1U);
        EXPECT_EQ(Tuple->Fields[1].ByteOffset, 8U);
        EXPECT_EQ(Tuple->Fields[1].ByteSize, 8U);
        EXPECT_EQ(Tuple->Fields[2].ByteOffset, 16U);
        EXPECT_EQ(Tuple->Fields[2].FieldType, Types.builtinBool());
        EXPECT_EQ(Tuple->RequiredAlign, 1U);
    }

    // layout-struct-default uses the selected target's i64 alignment even when the host has a different pointer width.
    TEST(ValueLayoutTest, FieldOffsetsAndPaddingFollowTheTarget)
    {
        for (const auto OS : {target::TargetOS::Linux, target::TargetOS::Windows})
        {
            const bool Windows = OS == target::TargetOS::Windows;
            SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86, OS, Windows ? "msvc" : "gnu"));
            bindTestBuiltins(*Harness.Session);
            const auto Module = Harness.addSourceModule("app", R"ink(
#[repr("C")] struct Packet { var tag: u8; var bits: u64; var next: *Packet; }
#[packed] struct Packed { var tag: u8; var bits: u64; var next: *Packet; }
#[align(32)] struct Aligned { var tag: u8; #[align(16)] var bits: u64; }
struct ArrayHolder { var first: u8; var items: array[Aligned, 2]; }
#[repr("C")] union Overlay { var tag: u8; var bits: u64; }
)ink");
            ASSERT_TRUE(Module);
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto* Packet = nominalLayout(Harness, *Module, "Packet");
            ASSERT_NE(Packet, nullptr);
            ASSERT_EQ(Packet->Fields.size(), 3U);
            EXPECT_TRUE(Packet->IsReprC);
            EXPECT_FALSE(Packet->IsUnion);
            EXPECT_EQ(Packet->Fields[1].ByteOffset, Windows ? 8U : 4U);
            EXPECT_EQ(Packet->Fields[2].ByteOffset, Windows ? 16U : 12U);
            EXPECT_EQ(Packet->ByteAlign, Windows ? 8U : 4U);
            EXPECT_EQ(Packet->RequiredAlign, 1U);
            EXPECT_EQ(Packet->ByteSize, Windows ? 24U : 16U);
            const auto* Packed = nominalLayout(Harness, *Module, "Packed");
            ASSERT_NE(Packed, nullptr);
            ASSERT_EQ(Packed->Fields.size(), 3U);
            EXPECT_TRUE(Packed->IsPacked);
            EXPECT_EQ(Packed->ByteAlign, 1U);
            EXPECT_EQ(Packed->Fields[1].ByteOffset, 1U);
            EXPECT_EQ(Packed->Fields[1].EffectiveAlign, 1U);
            EXPECT_EQ(Packed->Fields[2].ByteOffset, 9U);
            EXPECT_EQ(Packed->ByteSize, 13U);
            const auto* Aligned = nominalLayout(Harness, *Module, "Aligned");
            ASSERT_NE(Aligned, nullptr);
            ASSERT_EQ(Aligned->Fields.size(), 2U);
            EXPECT_EQ(Aligned->Fields[1].ByteOffset, 16U);
            EXPECT_EQ(Aligned->Fields[1].EffectiveAlign, 16U);
            EXPECT_EQ(Aligned->RequiredAlign, 32U);
            EXPECT_EQ(Aligned->ByteSize, 32U);
            const auto* Holder = nominalLayout(Harness, *Module, "ArrayHolder");
            ASSERT_NE(Holder, nullptr);
            EXPECT_EQ(Holder->RequiredAlign, 32U);
            EXPECT_EQ(Holder->ByteSize, 96U);
            const auto* Overlay = nominalLayout(Harness, *Module, "Overlay");
            ASSERT_NE(Overlay, nullptr);
            ASSERT_EQ(Overlay->Fields.size(), 2U);
            EXPECT_TRUE(Overlay->IsUnion);
            EXPECT_EQ(Overlay->Fields[0].ByteOffset, 0U);
            EXPECT_EQ(Overlay->Fields[1].ByteOffset, 0U);
            EXPECT_EQ(Overlay->ByteSize, 8U);
            EXPECT_EQ(Overlay->ByteAlign, Windows ? 8U : 4U);
        }
    }

    // type-enum-discriminant. Enter a long implicit run through its last
    // variant and preserve predecessor and forward-reference dependencies.
    TEST(ValueLayoutTest, LongImplicitRunResolvesThroughAForwardReference)
    {
        BuiltinSemaTestHarness Harness;
        constexpr std::size_t Count = 2048U;
        std::string Source = "enum Series { case Head = cast[i64](Self.V" + std::to_string(Count - 1U) + ") + 1, V0 = 0";
        for (std::size_t I = 1U; I < Count; ++I)
        {
            Source += ", V" + std::to_string(I);
        }
        const auto Module = Harness.addSourceModule("app", Source + "; }");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        const auto* Info = Session.layoutTable().findNominalInfo(nominalType(Harness, *Module, "Series"));
        ASSERT_TRUE(Info);
        const auto Variants = Info->EnumVariants;
        ASSERT_EQ(Variants.size(), Count + 1U);
        EXPECT_EQ(Variants.front().DiscriminantBits, Count);
        EXPECT_EQ(Variants[1].DiscriminantBits, 0U);
        EXPECT_EQ(Variants.back().DiscriminantBits, Count - 1U);
        auto& Queries = Session.queryEngine();
        const auto Key = [&](std::size_t I)
        {
            return QueryKey::makeDecl(QueryKind::EnumDiscriminant, Variants[I].VariantDef);
        };
        const auto Head = Key(0U);
        const auto Tail = Key(Count);
        EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(Head), Tail, &QueryEdge::Callee));
        EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(Tail), Key(Count - 1U), &QueryEdge::Callee));
        Queries.invalidateSubgraph(Key(Count / 2U));
        EXPECT_EQ(Queries.statusOf(Head), QueryStatus::NotStarted);
        EXPECT_EQ(Queries.statusOf(Tail), QueryStatus::NotStarted);
    }

    // layout-enum-tag narrows only the storage. Empty, signed and explicitly tagged enums keep distinct semantic tag identities.
    TEST(ValueLayoutTest, EnumStorageAndLogicalDiscriminantsAreIndependent)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
enum Empty {}
enum Byte { case Small = 0, Large = 255; }
enum Wide { case Below = -128, Above = 128; }
#[tag(usize)] enum Size { case Zero; }
#[repr("C")] enum Native { case One = 1; }
#[tag(u16)] enum EmptyTagged {}
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Types = Harness.Session->typeTable();
        const auto I64 = Types.lookupBuiltin("i64");
        struct Record
        {
                std::string_view Name;
                hir::TypeId Logical;
                hir::TypeId Storage;
                std::uint64_t Size;
                bool Safe;
        };
        const Record Cases[] = {
            {"Empty", I64, {}, 1U, false},
            {"Byte", I64, Types.lookupBuiltin("u8"), 1U, false},
            {"Wide", I64, Types.lookupBuiltin("i16"), 2U, false},
            {"Size", Types.lookupBuiltin("usize"), Types.lookupBuiltin("usize"), 8U, true},
            {"Native", Types.lookupBuiltin("i32"), Types.lookupBuiltin("i32"), 4U, true},
            {"EmptyTagged", Types.lookupBuiltin("u16"), Types.lookupBuiltin("u16"), 2U, false},
        };
        FfiValidator Validator(*Harness.Session);
        for (const auto& Case : Cases)
        {
            SCOPED_TRACE(Case.Name);
            const auto Type = nominalType(Harness, *Module, Case.Name);
            const auto* Info = Harness.Session->layoutTable().findNominalInfo(Type);
            ASSERT_NE(Info, nullptr);
            EXPECT_EQ(Info->EnumTagType, Case.Logical);
            const auto* Layout = Harness.Session->findComputedLayout(Type);
            ASSERT_NE(Layout, nullptr);
            EXPECT_EQ(Layout->EnumStorageType, Case.Storage);
            EXPECT_EQ(Layout->ByteSize, Case.Size);
            EXPECT_EQ(Validator.isFfiSafe(Type, hir::AbiKind::C, false, {}, {}), Case.Safe);
        }
    }

    // basic-decl-order requires a by-value cycle diagnostic even through a zero-length array or a compile-time-only host.
    TEST(ValueLayoutTest, ByValueCyclesIncludeComptimeAndZeroLengthEdges)
    {
        for (const auto* Source : {"struct Bad { var value: Bad; }", "struct Bad { var t: type; var value: Bad; }", "struct Bad { var values: array[Self, 0]; }", "struct A { var item: B; } struct B { var pair: tuple[A, i32]; }"})
        {
            SCOPED_TRACE(Source);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_FALSE(Harness.compile().Succeeded);
            INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaRecursiveValueLayoutCycle));
            EXPECT_STREQ(Diag->code(), "INK-S0440");
            EXPECT_GE(Diag->Related.size(), 2U);
            EXPECT_EQ(Harness.Session->queryEngine().currentWriteVersion(), 0U);
        }
    }

    // type-builtin-compound. Aliases and indirect uses obey the same target size and trailing padding limits as fields.
    TEST(ValueLayoutTest, IndirectAggregatesRespectObjectLimit)
    {
        for (const auto Arch : {target::TargetArch::X86, target::TargetArch::X86_64})
        {
            const auto Limit = makeTestTarget(Arch).maximumPointerSizeValue() >> 1U;
            const auto TooMany = "array[u8, " + std::to_string(Limit + 1U) + "]";
            const auto Padded = "tuple[u32, array[u8, " + std::to_string(Limit - 4U) + "]]";
            const std::string Cases[] = {
                "using Big = " + TooMany + "; using Again = *Big; using Repeated = " + TooMany + ";",
                "func read(a: *" + TooMany + ") -> u8 { return (*a)[0]; }",
                "func read(a: &const " + Padded + ") -> void {}",
                "using Callback = func(*" + Padded + ") -> void;",
                "struct Node { var data: *" + TooMany + "; }",
                "using Big = array[u64, " + std::to_string(Limit) + "];",
            };
            for (const auto& Text : Cases)
            {
                SCOPED_TRACE(Text);
                SemaTestHarness Harness(makeTestTarget(Arch));
                const auto Module = Harness.addSourceModule("app", Text);
                ASSERT_TRUE(Module && Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Output.HirModules.empty());
                INK_ASSERT_OK_AND_ASSIGN(const auto* Diag, Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaObjectSizeExceedsIsizeMax));
                EXPECT_EQ(Diag->Span.getBegin().getByteOffset(), Text.find(Text.contains("tuple") ? "tuple" : "array"));
                for (const auto Name : {"Big", "Again", "Repeated", "Callback"})
                {
                    if (const auto Alias = Harness.findDecl(*Module, Name))
                    {
                        EXPECT_NE(Harness.Session->queryEngine().statusOf(QueryKey::makeDecl(QueryKind::TypeAliasExpand, *Alias)), QueryStatus::Completed);
                    }
                }
            }
            SemaTestHarness Valid(makeTestTarget(Arch));
            ASSERT_TRUE(Valid.addSourceModule("app", "using Big = array[u8, " + std::to_string(Limit) + "]; struct Node { var data: *Big; var next: *array[Self, 0]; }"));
            EXPECT_TRUE(Valid.compile().Succeeded) << Valid.dumpDiagnostics();
        }
    }

    // layout-packed, mem-union-plain and layout-enum-tag are checked on declarations even if no C entry refers to them.
    TEST(ValueLayoutTest, RepresentationRestrictionsDoNotRequireAnExternalUse)
    {
        expectSourceDiagnostic("#[packed] struct Bad { var t: type; var s: string; }", core::DiagnosticKind::SemaPackedForbiddenField);
        expectSourceDiagnostic("#[packed] struct Bad { var nested: array[tuple[i32, string], 0]; }", core::DiagnosticKind::SemaPackedForbiddenField);
        expectSourceDiagnostic("#[repr(\"C\")] union U { var t: type; }", core::DiagnosticKind::SemaReprCUnionNotPlain);
        expectSourceDiagnostic("#[tag(u8)] enum Empty {} #[repr(\"C\")] struct C { var e: Empty; }", core::DiagnosticKind::SemaFfiUnsafeType);

        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", "struct A { var t: type; var s: string; } union U { var t: type; } #[tag(u8)] enum Empty {} struct C { var e: Empty; }");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        for (const auto Name : {"A", "U"})
        {
            const auto Type = nominalType(Harness, *Module, Name);
            const auto* Info = Harness.Session->layoutTable().findNominalInfo(Type);
            ASSERT_NE(Info, nullptr);
            ASSERT_FALSE(Info->Fields.empty());
            EXPECT_EQ(Info->Fields.front().FieldType, Harness.Session->typeTable().builtinMetaType());
            EXPECT_EQ(Harness.Session->findComputedLayout(Type), nullptr);
        }
        EXPECT_NE(nominalLayout(Harness, *Module, "C"), nullptr);
    }

    // layout-repr-c permits opaque pointees, pointer cycles and nonempty arrays in globals or fields.
    TEST(ValueLayoutTest, RecursiveFfiClosureAndCacheInvalidation)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
#[linkImport] struct Opaque;
#[repr("C")] struct A { var next: *B; var handle: *Opaque; }
#[repr("C")] struct B { var prior: *A; var words: array[i32, 4]; }
#[abi("C")] #[linkImport] func visit(item: *A) -> void;
#[abi("C")] #[linkImport] var data: array[i32, 4];
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        auto& Queries = Session.queryEngine();
        const auto A = nominalType(Harness, *Module, "A");
        const auto B = nominalType(Harness, *Module, "B");
        const auto PtrA = Types.internPointer(A, hir::Qualifier::Mut);
        const auto PtrB = Types.internPointer(B, hir::Qualifier::Mut);
        const auto Words = Types.internArray(Types.lookupBuiltin("i32"), 4U);
        const std::array Cycle = {A, B, PtrA, PtrB};
        for (const auto Type : Cycle)
        {
            EXPECT_EQ(Session.findFfiSafety(Type), true);
            EXPECT_TRUE(hir::hasTypeFlag(Types.get(Type).Flags, hir::TypeFlags::IsFfiSafe));
        }
        Queries.invalidateSubgraph(QueryKey::makeType(QueryKind::FfiSafetyCheck, B));
        for (const auto Type : Cycle)
        {
            EXPECT_FALSE(Session.findFfiSafety(Type));
            EXPECT_FALSE(hir::hasTypeFlag(Types.get(Type).Flags, hir::TypeFlags::IsFfiSafe));
        }
        FfiValidator Validator(Session);
        EXPECT_TRUE(Validator.isFfiSafe(PtrA, hir::AbiKind::C, false, {}, {}));
        EXPECT_FALSE(Validator.isFfiSafe(Words, hir::AbiKind::C, false, {}, {}));
        EXPECT_TRUE(Validator.checkExternalGlobalType(Words, hir::AbiKind::C, {}, {}));
        EXPECT_TRUE(Validator.isFfiSafe(Types.internPointer(Words, hir::Qualifier::Const), hir::AbiKind::C, false, {}, {}));
        EXPECT_FALSE(Validator.isFfiSafe(Types.internPointer(Types.internArray(A, 0U), hir::Qualifier::Const), hir::AbiKind::C, false, {}, {}));
        Queries.invalidateSubgraph(QueryKey::makeType(QueryKind::TypeLayoutCompute, A));
        EXPECT_FALSE(Session.findFfiSafety(B));
        EXPECT_EQ(Session.findFfiSafety(Words), true);
    }

    // layout-ffi-validity. Removing and restoring a compile-time-only field must invalidate indirect layouts and both safety answers.
    TEST(ValueLayoutTest, IndirectEligibilityFollowsNominalFlags)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(#[repr("C")] struct Data { const value: type; })ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        auto& Queries = Session.queryEngine();
        LayoutCalculator Layouts(Session);
        FfiValidator Validator(Session);
        const auto Data = nominalType(Harness, *Module, "Data");
        const auto Input = QueryKey::makeType(QueryKind::NominalInfoBuild, Data);
        const auto InitialFlags = Types.get(Data).Flags;
        const auto Ptr = Types.internPointer(Data, hir::Qualifier::Const);
        const auto Array = Types.internArray(Ptr, 2U);
        const std::array Params = {hir::SemFuncParam{Ptr}};
        hir::SemFuncSig Sig;
        Sig.Abi = hir::AbiKind::C;
        Sig.Params = Params;
        Sig.ReturnType = Types.builtinVoid();
        const auto Callback = Types.internFunc(Sig);
        const auto Other = Types.lookupBuiltin("i32");
        ASSERT_TRUE(Layouts.computeLayout(Other, {}, {}));
        ASSERT_TRUE(Validator.isFfiSafe(Other, hir::AbiKind::C, false, {}, {}));
        const std::array Checked = {Array, Callback, Ptr};
        for (const bool Runtime : {false, true, false})
        {
            if (Types.requiresTargetLayout(Data) != Runtime)
            {
                auto Info = *Session.layoutTable().findNominalInfo(Data);
                std::array Fields = {Info.Fields.front()};
                Fields.front().FieldType = Runtime ? Other : Types.builtinMetaType();
                Info.Fields = Fields;
                Session.storeNominalInfo(Data, Info);
                Types.updateNominalFlags(Data, Runtime ? hir::TypeFlags::HasTrivialDrop | hir::TypeFlags::IsUnmanaged : InitialFlags);
                ASSERT_TRUE(Layouts.validateLayout(Data, {}, {}));
            }
            for (const auto Type : Checked)
            {
                EXPECT_EQ(Queries.statusOf(QueryKey::makeType(QueryKind::TypeLayoutCompute, Type)), QueryStatus::NotStarted);
                EXPECT_EQ(Queries.statusOf(QueryKey::makeType(QueryKind::FfiSafetyCheck, Type)), QueryStatus::NotStarted);
                EXPECT_FALSE(Session.findFfiSafetyResult(Type));
                EXPECT_FALSE(hir::hasTypeFlag(Types.get(Type).Flags, hir::TypeFlags::IsFfiSafe));
            }
            CandidateDiagnostics Trial;
            {
                CandidateEffectScope Scope(Session.diagEmitter(), Trial);
                ASSERT_TRUE(Layouts.validateLayout(Callback, {}, {}));
                EXPECT_EQ(Validator.isFfiSafe(Callback, hir::AbiKind::C, false, {}, {}), Runtime);
            }
            Queries.finishCandidateEffects(Trial, false);
            EXPECT_FALSE(Session.findFfiSafetyResult(Callback));
            EXPECT_EQ(Session.findComputedLayout(Callback), nullptr);
            for (const auto Type : Checked)
            {
                ASSERT_TRUE(Layouts.validateLayout(Type, {}, {}));
                EXPECT_EQ(Session.findComputedLayout(Type) != nullptr, Runtime);
                const auto Answer = Validator.queryFfiSafety(Type, {}, {});
                ASSERT_TRUE(Answer);
                EXPECT_EQ(Answer->Safe, Runtime);
                EXPECT_EQ(hir::hasTypeFlag(Types.get(Type).Flags, hir::TypeFlags::IsFfiSafe), Runtime);
                if (Type != Array)
                {
                    EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(QueryKey::makeType(QueryKind::TypeLayoutCompute, Type)), Input, &QueryEdge::Callee));
                }
                if (!Runtime)
                {
                    EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(QueryKey::makeType(QueryKind::FfiSafetyCheck, Type)), Input, &QueryEdge::Callee));
                }
            }
            EXPECT_TRUE(Session.findComputedLayout(Other));
            EXPECT_EQ(Session.findFfiSafety(Other), true);
        }
    }

    // One non-FFI field after the back edge invalidates every member, even when the whole graph was probed speculatively.
    TEST(ValueLayoutTest, UnsafeRecursiveGraphRejectsSpeculativeAndCommittedRoots)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("app", R"ink(
#[repr("C")] struct A { var next: *B; var bad: string; }
#[repr("C")] struct B { var prior: *A; }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        const auto A = nominalType(Harness, *Module, "A");
        const auto B = nominalType(Harness, *Module, "B");
        FfiValidator Validator(Session);
        CandidateDiagnostics Candidate;
        {
            CandidateEffectScope Scope(Session.diagEmitter(), Candidate);
            const auto Answer = Validator.queryFfiSafety(A, {}, {});
            ASSERT_TRUE(Answer);
            EXPECT_FALSE(Answer->Safe);
            EXPECT_EQ(Answer->OffendingType, Types.builtinString());
            EXPECT_EQ(Session.findFfiSafety(B), false);
        }
        Session.queryEngine().finishCandidateEffects(Candidate, false);
        EXPECT_FALSE(Session.findFfiSafety(A).has_value());
        EXPECT_FALSE(Session.findFfiSafety(B).has_value());
        for (const auto Type : {A, B, Types.internPointer(A, hir::Qualifier::Mut), Types.internPointer(B, hir::Qualifier::Mut)})
        {
            const auto Answer = Validator.queryFfiSafety(Type, {}, {});
            ASSERT_TRUE(Answer);
            EXPECT_FALSE(Answer->Safe);
            EXPECT_EQ(Answer->OffendingType, Types.builtinString());
        }
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaDependencyCycle));
    }

    // layout-ffi-validity. Aliases, fields and recursive callbacks use the same completed SCC layouts as free functions.
    TEST(ValueLayoutTest, CallbacksWaitForNominalLayouts)
    {
        for (const auto* Input : {
                 R"ink(#[repr("C")] struct Node { var next: *Node; var cb: #[abi("C")] func(*Node) -> void; })ink",
                 R"ink(#[repr("C")] struct Parcel { var v: i32; } struct Runner { var cb: #[abi("C")] func(Parcel) -> i32; })ink",
                 R"ink(struct Runner { var cb: #[abi("C")] func(Parcel) -> i32; } #[repr("C")] struct Parcel { var v: i32; })ink",
                 R"ink(#[repr("C")] struct Parcel { var v: i32; } using CB = #[abi("C")] func(*Parcel) -> void;)ink",
                 R"ink(#[repr("C")] struct Parcel { var v: i32; } func run(cb: #[abi("C")] func(Parcel) -> i32) -> void {})ink",
             })
        {
            SCOPED_TRACE(Input);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Input));
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }
        BuiltinSemaTestHarness Invalid;
        const auto Module = Invalid.addSourceModule("app", R"ink(struct Bad { var name: string; } using CB = #[abi("C")] func(*Bad) -> void;)ink");
        ASSERT_TRUE(Module);
        EXPECT_FALSE(Invalid.compile().Succeeded);
        EXPECT_TRUE(Invalid.hasDiagnostic(core::DiagnosticKind::SemaFfiUnsafeType));
        const auto Alias = Invalid.findDecl(*Module, "CB");
        ASSERT_TRUE(Alias);
        EXPECT_NE(Invalid.Session->queryEngine().statusOf(QueryKey::makeDecl(QueryKind::TypeAliasExpand, *Alias)), QueryStatus::Completed);
    }

    // A callback's void return does not confer FFI safety on its array argument or contaminate the type-only array answer.
    TEST(ValueLayoutTest, CallbackBoundariesAndOpaquePointees)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        const auto Opaque = Types.internNominal({1U, 2U}, hir::TypeFlags::IsOpaqueFfi);
        const auto Pointer = Types.internPointer(Opaque, hir::Qualifier::Const);
        const auto Array = Types.internArray(Pointer, 2U);
        FfiValidator Validator(Session);
        for (const auto Param : {Pointer, Array})
        {
            const std::array Params = {hir::SemFuncParam{Param}};
            hir::SemFuncSig Signature;
            Signature.Abi = hir::AbiKind::C;
            Signature.Params = Params;
            Signature.ReturnType = Types.builtinVoid();
            const auto Callback = Types.internFunc(Signature);
            EXPECT_EQ(Validator.isFfiSafe(Callback, hir::AbiKind::C, false, {}, {}), Param == Pointer);
        }
        EXPECT_FALSE(Session.findFfiSafety(Types.builtinVoid()).has_value());
        EXPECT_FALSE(Session.findFfiSafety(Opaque).has_value());
        EXPECT_EQ(Session.findFfiSafety(Array), true);
        const auto OpaqueKey = QueryKey::makeType(QueryKind::NominalInfoBuild, Opaque);
        auto& Queries = Session.queryEngine();
        EXPECT_TRUE(std::ranges::contains(Queries.dependenciesOf(QueryKey::makeType(QueryKind::FfiSafetyCheck, Pointer)), OpaqueKey, &QueryEdge::Callee));
        Queries.invalidateSubgraph(OpaqueKey);
        EXPECT_FALSE(Session.findFfiSafety(Pointer).has_value());
        EXPECT_FALSE(Session.findFfiSafety(Array).has_value());
    }

    // mem-unmanaged-def excludes references, slices, void and compile-time data even when they have trivial destruction.
    TEST(ValueLayoutTest, UnmanagedFlagsDoNotFollowBorrowedStorage)
    {
        SemaTestHarness Harness;
        auto& Types = Harness.Session->typeTable();
        const auto Word = Types.lookupBuiltin("u32");
        const auto Ref = Types.internReference(Word, hir::Qualifier::Const);
        const auto Slice = Types.internSlice(Word, hir::Qualifier::Const);
        const auto MetaPtr = Types.internPointer(Types.builtinMetaType(), hir::Qualifier::Mut);
        const std::array Parts = {Word, Ref};
        for (const auto Type : {Types.builtinVoid(), Ref, Slice, MetaPtr, Types.builtinMetaType(), Types.internArray(Ref, 0U), Types.internTuple(Parts)})
        {
            EXPECT_FALSE(hir::hasTypeFlag(Types.get(Type).Flags, hir::TypeFlags::IsUnmanaged));
        }
        EXPECT_TRUE(hir::hasTypeFlag(Types.get(Types.internPointer(Word, hir::Qualifier::Mut)).Flags, hir::TypeFlags::IsUnmanaged));
    }

    // The layout work stack and qualification graph must both tolerate deep, nonrecursive chains without consuming the native stack.
    TEST(ValueLayoutTest, DeepArraysKeepOneByteStrideAndOneCachedResultPerNode)
    {
        SemaTestHarness Harness;
        auto& Session = *Harness.Session;
        auto& Types = Session.typeTable();
        auto Type = Types.lookupBuiltin("u8");
        for (std::size_t I = 0U; I < 4096U; ++I)
        {
            Type = Types.internArray(Type, 1U);
        }
        LayoutCalculator Layouts(Session);
        const auto* Result = Layouts.computeLayout(Type, {}, {});
        ASSERT_NE(Result, nullptr);
        EXPECT_EQ(Result->ByteSize, 1U);
        FfiValidator Validator(Session);
        const auto Answer = Validator.queryFfiSafety(Type, {}, {});
        ASSERT_TRUE(Answer);
        EXPECT_TRUE(Answer->Safe);
        EXPECT_EQ(Session.findFfiSafety(Types.lookupBuiltin("u8")), true);
        EXPECT_EQ(Session.queryEngine().currentWriteVersion(), 0U);
    }
} // namespace ink::sema::test
