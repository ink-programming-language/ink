#include "sema_test_helpers.h"
#include "builtin_fixture.h"

#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/sema/types/type_resolver.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

namespace ink::sema::test
{
    // Verify TypeKeyEncoder v3 binary vectors, DAG sharing (T30/T128), instance key empty encoding, and FNV-1a 64-bit hashes match 09-layout-and-ffi.md.
    TEST(SemaManglingTest, TypeKeyEncoderV3ExactTestVectorsAndDagSharing)
    {
        SemaTestHarness Harness;
        hir::TypeTable& Types = Harness.Session->typeTable();
        TypeKeyEncoder Encoder(*Harness.Session);

        auto ExpectBytes = [&](hir::TypeId Ty, std::initializer_list<std::uint8_t> Expected)
        {
            const EncodedTypeKey Enc = Encoder.encodeType(Ty);
            const std::vector<std::uint8_t> ExpVec(Expected);
            EXPECT_EQ(Enc.Bytes, ExpVec);
        };

        const hir::TypeId I32 = Types.builtinInt(32U, hir::Signedness::Signed);
        const hir::TypeId U64 = Types.builtinInt(64U, hir::Signedness::Unsigned);
        const hir::TypeId USize = Types.builtinSizeInt(hir::Signedness::Unsigned);
        const hir::TypeId Bool = Types.builtinBool();

        ExpectBytes(I32, {0x03U, 0x03U});
        EXPECT_EQ(Encoder.encodeType(I32).Hash64, 0x0835ed07b4ee5163ULL);
        ExpectBytes(USize, {0x03U, 0x0AU});
        ExpectBytes(U64, {0x03U, 0x08U});
        ExpectBytes(Types.internArray(I32, 2U), {0x03U, 0x27U, 0x03U, 0x02U});

        const std::array<hir::TypeId, 2> TupElems = {I32, Bool};
        ExpectBytes(Types.internTuple(TupElems), {0x03U, 0x28U, 0x02U, 0x03U, 0x0DU});
        ExpectBytes(Types.internPointer(I32, hir::Qualifier::Const), {0x03U, 0x22U, 0x03U});

        const std::array<hir::SemFuncParam, 1> ParamI32 = {hir::SemFuncParam{I32}};
        hir::SemFuncSig SigF;
        SigF.Abi = hir::AbiKind::Ink;
        SigF.Spelling = frontend::ast::FuncTypeSpelling::FuncPtr;
        SigF.Params = ParamI32;
        SigF.ReturnType = I32;
        const hir::TypeId FuncF = Types.internFunc(SigF);
        ExpectBytes(FuncF, {0x03U, 0x2BU, 0x00U, 0x01U, 0x03U, 0x00U, 0x00U, 0x01U});

        const std::array<hir::SemFuncParam, 1> ParamF = {hir::SemFuncParam{FuncF}};
        hir::SemFuncSig SigFF;
        SigFF.Abi = hir::AbiKind::Ink;
        SigFF.Spelling = frontend::ast::FuncTypeSpelling::FuncPtr;
        SigFF.Params = ParamF;
        SigFF.ReturnType = FuncF;
        const hir::TypeId FuncFF = Types.internFunc(SigFF);
        ExpectBytes(FuncFF, {0x03U, 0x2BU, 0x00U, 0x01U, 0x2BU, 0x00U, 0x01U, 0x03U, 0x00U, 0x00U, 0x02U, 0x00U, 0x00U, 0x01U});

        // Deep DAG sharing test vectors: T0 = i32, T(n+1) = func_ptr(Tn) -> Tn.
        hir::TypeId Cur = I32;
        for (int K = 1; K <= 30; ++K)
        {
            const std::array<hir::SemFuncParam, 1> Param = {hir::SemFuncParam{Cur}};
            hir::SemFuncSig Sig;
            Sig.Abi = hir::AbiKind::Ink;
            Sig.Spelling = frontend::ast::FuncTypeSpelling::FuncPtr;
            Sig.Params = Param;
            Sig.ReturnType = Cur;
            Cur = Types.internFunc(Sig);
        }
        EXPECT_EQ(Encoder.encodeType(Cur).Bytes.size(), 182U);
        const auto Display30 = formatTypeName(*Harness.Session, Cur);
        EXPECT_LT(Display30.size(), 1500U);
        EXPECT_NE(Display30.find("#29={func_ptr(i32) -> i32}"), std::string::npos);

        for (int K = 31; K <= 128; ++K)
        {
            const std::array<hir::SemFuncParam, 1> Param = {hir::SemFuncParam{Cur}};
            hir::SemFuncSig Sig;
            Sig.Abi = hir::AbiKind::Ink;
            Sig.Spelling = frontend::ast::FuncTypeSpelling::FuncPtr;
            Sig.Params = Param;
            Sig.ReturnType = Cur;
            Cur = Types.internFunc(Sig);
        }
        EXPECT_EQ(Encoder.encodeType(Cur).Bytes.size(), 771U);
        const auto Display128 = formatTypeName(*Harness.Session, Cur);
        EXPECT_LT(Display128.size(), 6000U);
        EXPECT_NE(Display128.find("#127={func_ptr(i32) -> i32}"), std::string::npos);

        // Non-generic instance key encodes as [0x03, 0x00].
        const std::vector<std::uint8_t> EmptyInst = Encoder.encodeInstanceKey(nullptr);
        EXPECT_EQ(EmptyInst, (std::vector<std::uint8_t>{0x03U, 0x00U}));
    }

    // Display references follow the first textual use and preserve qualifiers independently of interning order.
    TEST(SemaManglingTest, SharedTypeDisplayUsesStableLocalReferences)
    {
        for (bool ExtraFirst : {false, true})
        {
            SemaTestHarness Harness;
            auto& Types = Harness.Session->typeTable();
            const auto I32 = Types.builtinInt(32U, hir::Signedness::Signed);
            if (ExtraFirst)
            {
                (void)Types.internArray(I32, 42U);
            }
            const auto Ptr = Types.internPointer(I32, hir::Qualifier::Const);
            const auto MutPtr = Types.internPointer(I32, hir::Qualifier::Mut);
            const std::array Params = {hir::SemFuncParam{Ptr}};
            hir::SemFuncSig Sig;
            Sig.Spelling = frontend::ast::FuncTypeSpelling::FuncPtr;
            Sig.Params = Params;
            Sig.ReturnType = Ptr;
            const auto Func = Types.internFunc(Sig);
            EXPECT_EQ(formatTypeName(*Harness.Session, Func), "func_ptr(#1={*const i32}) -> #1");
            EXPECT_EQ(formatTypeName(*Harness.Session, Types.internTuple(std::array{Func, Func})), "tuple[#1={func_ptr(#2={*const i32}) -> #2}, #1]");
            Sig.ReturnType = MutPtr;
            EXPECT_EQ(formatTypeName(*Harness.Session, Types.internFunc(Sig)), "func_ptr(*const i32) -> *i32");
        }
    }

    // Type mismatches retain the shared function definition and refer to it locally in the return position.
    TEST(SemaManglingTest, TypeMismatchPrintsOneSharedFunctionDefinition)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("m", "using A = func_ptr(i32) -> i32; using B = func_ptr(A) -> A; func f(x: B) -> bool { return x; }"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        ASSERT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaTypeMismatch)) << Harness.dumpDiagnostics();
        EXPECT_NE(Harness.dumpDiagnostics().find("func_ptr(#1={func_ptr(i32) -> i32}) -> #1"), std::string::npos) << Harness.dumpDiagnostics();
    }

    // A deep unshared pointer chain keeps its ordinary spelling without recursing on the native stack.
    TEST(SemaManglingTest, DeepLinearDisplayPreservesTypeSpelling)
    {
        SemaTestHarness Harness;
        auto& Types = Harness.Session->typeTable();
        auto Type = Types.builtinInt(32U, hir::Signedness::Signed);
        for (unsigned I = 0U; I < 8192U; ++I)
        {
            Type = Types.internPointer(Type, hir::Qualifier::Mut);
        }
        EXPECT_EQ(formatTypeName(*Harness.Session, Type), std::string(8192U, '*') + "i32");
    }

    // Every function lifecycle tag has a fixed wire byte and display name. Drop has its own payload family.
    TEST(SemaManglingTest, LifecycleTagNamesAndWireBytesAgree)
    {
        SemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("m", "func f() -> i32 { return 1; }");
        ASSERT_TRUE(Mod);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Def = Harness.findDecl(*Mod, "f");
        ASSERT_TRUE(Def);
        const auto& Mangler = Harness.Driver->mangler();
        using Tag = hir::SynthLifecycleTag;
        const auto Check = [&](Tag Value, std::string_view Name, std::uint8_t Byte)
        {
            EXPECT_EQ(hir::synthLifecycleTagName(Value), Name);
            const auto Payload = Mangler.buildFunctionPayload(*Def, nullptr, 0U, Value);
            ASSERT_FALSE(Payload.empty());
            EXPECT_EQ(Payload.back(), Byte);
        };
        Check(Tag::None, "", 0x00U);
        Check(Tag::DefaultCtor, "default_ctor", 0x01U);
        Check(Tag::MemberwiseCopyCtor, "memberwise_copy_ctor", 0x02U);
        Check(Tag::MemberwiseCopyAssign, "memberwise_copy_assign", 0x03U);
        Check(Tag::DynamicGlobalInit, "dynamic_global_init", 0x04U);
        Check(Tag::MemberwiseMoveAssign, "memberwise_move_assign", 0x05U);
        EXPECT_EQ(hir::synthLifecycleTagName(Tag::DropInPlace), "drop_in_place");
        EXPECT_TRUE(Mangler.buildFunctionPayload(*Def, nullptr, 0U, Tag::DropInPlace).empty());
        EXPECT_TRUE(hir::synthLifecycleTagName(static_cast<Tag>(0xFFU)).empty());
        EXPECT_TRUE(Mangler.buildFunctionPayload(*Def, nullptr, 0U, static_cast<Tag>(0xFFU)).empty());
    }

    // The declaration index excludes the leaf from its host path and never encodes temporary module numbers.
    TEST(SemaManglingTest, StableFunctionIdentityAcrossModuleRegistrationOrders)
    {
        const std::vector<std::uint8_t> Expected = {0x03U, 0x01U, 'm', 0x00U, 0x08U, 'F', 'u', 'n', 'c', 't', 'i', 'o', 'n', 0x01U, 'f', 0x01U, 0x01U, 'm', 0x00U, 0x00U, 0x00U};
        for (bool ExtraFirst : {false, true})
        {
            SemaTestHarness Harness;
            if (ExtraFirst)
            {
                ASSERT_TRUE(Harness.addSourceModule("n", ""));
            }
            const auto Mod = Harness.addSourceModule("m", "func f() -> i32 { return 1; }");
            ASSERT_TRUE(Mod);
            EXPECT_EQ(Mod->Index, ExtraFirst ? 1U : 0U);
            if (!ExtraFirst)
            {
                ASSERT_TRUE(Harness.addSourceModule("n", ""));
            }
            ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            const auto Def = Harness.findDecl(*Mod, "f");
            ASSERT_TRUE(Def);
            TypeKeyEncoder Encoder(*Harness.Session);
            EXPECT_EQ(Encoder.encodeStableDeclKey(*Def), Expected);
            EXPECT_EQ(Harness.Driver->mangler().mangleFunction(*Def, nullptr), "_INKv2_fn_27_1503016d000846756e6374696f6e016601016d0000000203000000");

            auto* Header = Harness.Session->getMutableDeclHeader(*Def);
            ASSERT_NE(Header, nullptr);
            Header->Origin.KeywordTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            EXPECT_TRUE(Encoder.encodeStableDeclKey(*Def).empty());
            EXPECT_TRUE(Harness.Driver->mangler().mangleFunction(*Def, nullptr).empty());
            EXPECT_FALSE(Encoder.prepareStableDeclKeys(Harness.PackageModules));
        }
    }

    // Identical prefixes take ordinals in expanded definition order even when the later output is allocated first.
    TEST(SemaManglingTest, ExpandedOrderDisambiguatesIdenticalPrefixes)
    {
        SemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("m", "");
        ASSERT_TRUE(Module);
        SemDeclHeader Header;
        Header.Name = core::NamePool::instance().intern("f");
        Header.Kind = SemDeclKind::Function;
        Header.Origin.KeywordOriginModule = *Module;
        Header.Origin.KeywordTokenOrdinal = 127U;
        Header.ExpandedOrder = 4U;
        const auto Second = Harness.Session->allocateDefId(*Module, Header);
        Header.ExpandedOrder = 1U;
        const auto First = Harness.Session->allocateDefId(*Module, Header);
        TypeKeyEncoder Encoder(*Harness.Session);
        ASSERT_TRUE(Encoder.prepareStableDeclKeys(Harness.PackageModules));
        auto Prefix = Encoder.encodeStableDeclKey(First);
        ASSERT_EQ(Prefix.size(), 21U);
        EXPECT_EQ(Prefix[18], 127U);
        EXPECT_EQ(Prefix.back(), 0U);
        Prefix.back() = 1U;
        EXPECT_EQ(Encoder.encodeStableDeclKey(Second), Prefix);
        Harness.Session->getMutableDeclHeader(Second)->Origin.KeywordTokenOrdinal = 128U;
        ASSERT_TRUE(Encoder.prepareStableDeclKeys(Harness.PackageModules));
        const auto Different = Encoder.encodeStableDeclKey(Second);
        ASSERT_EQ(Different.size(), 22U);
        EXPECT_EQ(Different[18], 0x80U);
        EXPECT_EQ(Different[19], 1U);
        EXPECT_EQ(Different.back(), 0U);
    }

    // The C-compatible char scalar works as a parameter, return type and pointed-to type.
    TEST(SemaManglingTest, CharIsSafeForExternalSignatures)
    {
        BuiltinSemaTestHarness Harness;
        const auto Module = Harness.addSourceModule("m", R"ink(
#[abi("C")] #[linkImport("read_char")] func readChar(c: *const char) -> char;
#[abi("C")] #[linkExport("char_id")] public func identity(c: char) -> char { return c; }
)ink");
        ASSERT_TRUE(Module);
        ASSERT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        const auto Char = Harness.Session->typeTable().builtinChar();
        EXPECT_EQ(Harness.Session->findFfiSafety(Char), true);
        EXPECT_EQ(Harness.Session->findFfiSafety(Harness.Session->typeTable().internPointer(Char, hir::Qualifier::Const)), true);
        const auto Def = Harness.findDecl(*Module, "identity");
        ASSERT_TRUE(Def);
        EXPECT_EQ(Harness.Driver->mangler().mangleFunction(*Def, nullptr), "char_id");
    }

    // Ink ABI and void return exemptions must not affect C parameter probes or suppress later diagnostics.
    TEST(SemaManglingTest, FfiProbesPreservePositionRulesAndDiagnostics)
    {
        BuiltinSemaTestHarness Harness;
        auto& Session = *Harness.Session;
        FfiValidator Validator(Session);
        const auto Void = Session.typeTable().builtinVoid();
        const auto String = Session.typeTable().builtinString();

        EXPECT_TRUE(Validator.isFfiSafe(Void, hir::AbiKind::C, true, {}, {}));
        EXPECT_TRUE(Validator.checkFfiSafety(String, hir::AbiKind::Ink, false, {}, {}));
        EXPECT_FALSE(Session.findFfiSafety(Void).has_value());
        EXPECT_FALSE(Session.findFfiSafety(String).has_value());

        EXPECT_FALSE(Validator.isFfiSafe(Void, hir::AbiKind::C, false, {}, {}));
        EXPECT_FALSE(Validator.isFfiSafe(String, hir::AbiKind::C, false, {}, {}));
        EXPECT_TRUE(Validator.checkFfiSafety(Void, hir::AbiKind::C, true, {}, {}));
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaFfiUnsafeType));
        EXPECT_FALSE(Validator.checkFfiSafety(String, hir::AbiKind::C, false, {}, {}));
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaFfiUnsafeType), 1U);
    }

    // A discarded FFI probe must not leave a cached pointer without its element dependency.
    TEST(SemaManglingTest, PublishesFfiResultsAndDependenciesTogether)
    {
        for (const auto Win : {std::optional<bool>{}, std::optional{false}, std::optional{true}})
        {
            SemaTestHarness Harness;
            auto& Session = *Harness.Session;
            auto& Queries = Session.queryEngine();
            FfiValidator Validator(Session);
            const auto Base = Session.typeTable().builtinChar();
            const auto Ptr = Session.typeTable().internPointer(Base, hir::Qualifier::Mut);
            const auto PtrKey = QueryKey::makeType(QueryKind::FfiSafetyCheck, Ptr);
            const auto BaseKey = QueryKey::makeType(QueryKind::FfiSafetyCheck, Base);
            const auto Published = [&]()
            {
                return hir::hasTypeFlag(Session.typeTable().get(Ptr).Flags, hir::TypeFlags::IsFfiSafe);
            };
            if (Win)
            {
                CandidateDiagnostics Candidate;
                {
                    CandidateEffectScope Scope(Session.diagEmitter(), Candidate);
                    ASSERT_TRUE(Validator.isFfiSafe(Ptr, hir::AbiKind::C, false, {}, {}));
                    EXPECT_FALSE(Published());
                }
                Queries.finishCandidateEffects(Candidate, *Win);
                EXPECT_EQ(Session.findFfiSafety(Ptr).has_value(), *Win);
                EXPECT_EQ(Published(), *Win);
            }
            ASSERT_TRUE(Validator.isFfiSafe(Ptr, hir::AbiKind::C, false, {}, {}));
            ASSERT_EQ(Queries.dependenciesOf(PtrKey).size(), 1U);
            EXPECT_TRUE(Published());
            Queries.invalidateSubgraph(BaseKey);
            EXPECT_EQ(Queries.statusOf(PtrKey), QueryStatus::NotStarted);
            EXPECT_FALSE(Session.findFfiSafety(Ptr).has_value());
            EXPECT_FALSE(Published());
        }
    }

    // Only a winning candidate may publish an array layout and its dependency on the element layout.
    TEST(SemaManglingTest, KeepsSpeculativeArrayLayoutsPrivate)
    {
        for (const bool Win : {false, true})
        {
            SemaTestHarness Harness;
            auto& Session = *Harness.Session;
            auto& Queries = Session.queryEngine();
            LayoutCalculator Layouts(Session);
            const auto Base = Session.typeTable().builtinChar();
            const auto Array = Session.typeTable().internArray(Base, 3U);
            const auto BaseKey = QueryKey::makeType(QueryKind::TypeLayoutCompute, Base);
            const auto ArrayKey = QueryKey::makeType(QueryKind::TypeLayoutCompute, Array);
            CandidateDiagnostics Candidate;
            {
                CandidateEffectScope Scope(Session.diagEmitter(), Candidate);
                const auto* Tentative = Layouts.computeLayout(Array, {}, {});
                ASSERT_NE(Tentative, nullptr);
                EXPECT_EQ(Layouts.computeLayout(Array, {}, {}), Tentative);
                EXPECT_EQ(Session.layoutTable().findLayout(Array), nullptr);
            }
            Queries.finishCandidateEffects(Candidate, Win);
            EXPECT_EQ(Session.layoutTable().findLayout(Array) != nullptr, Win);
            ASSERT_NE(Layouts.computeLayout(Array, {}, {}), nullptr);
            ASSERT_EQ(Queries.dependenciesOf(ArrayKey).size(), 1U);
            EXPECT_EQ(Queries.dependenciesOf(ArrayKey).front().Callee, BaseKey);
            Queries.invalidateSubgraph(BaseKey);
            EXPECT_EQ(Queries.statusOf(ArrayKey), QueryStatus::NotStarted);
            EXPECT_EQ(Session.layoutTable().findLayout(Array), nullptr);
        }
    }

    // Both readers of a cached layout must depend on it. Clearing FFI safety must not clear layout and vice versa.
    TEST(SemaManglingTest, CachedLayoutReadersAndFfiInvalidation)
    {
        SemaTestHarness Harness;
        auto& Queries = Harness.Session->queryEngine();
        LayoutCalculator Layouts(*Harness.Session);
        FfiValidator Validator(*Harness.Session);
        const auto Type = Harness.Session->typeTable().builtinChar();
        const QueryKey LayoutKey = QueryKey::makeType(QueryKind::TypeLayoutCompute, Type);
        const QueryKey SafetyKey = QueryKey::makeType(QueryKind::FfiSafetyCheck, Type);
        const std::array<QueryKey, 2> Readers = {QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 4U}), QueryKey::makeDecl(QueryKind::DeclSignature, hir::DefId{0U, 5U})};
        for (const auto& Reader : Readers)
        {
            QueryGuard Guard(Queries, Reader, {}, {});
            ASSERT_EQ(Guard.enterResult(), QueryEnterResult::Entered);
            ASSERT_NE(Layouts.computeLayout(Type, {}, {}), nullptr);
            ASSERT_EQ(Guard.finish(QueryOutcome::Success), QueryStatus::Completed);
            ASSERT_EQ(Queries.dependenciesOf(Reader).size(), 1U);
            EXPECT_EQ(Queries.dependenciesOf(Reader).front().Callee, LayoutKey);
        }
        ASSERT_TRUE(Validator.checkFfiSafety(Type, hir::AbiKind::C, false, {}, {}));
        Queries.invalidateSubgraph(SafetyKey);
        EXPECT_FALSE(Harness.Session->findFfiSafety(Type).has_value());
        EXPECT_EQ(Queries.statusOf(LayoutKey), QueryStatus::Completed);
        EXPECT_NE(Layouts.computeLayout(Type, {}, {}), nullptr);
        ASSERT_TRUE(Validator.checkFfiSafety(Type, hir::AbiKind::C, false, {}, {}));
        Queries.invalidateSubgraph(LayoutKey);
        EXPECT_EQ(Queries.statusOf(SafetyKey), QueryStatus::Completed);
        EXPECT_EQ(Harness.Session->findFfiSafety(Type), true);
        EXPECT_EQ(Harness.Session->layoutTable().findLayout(Type), nullptr);
        for (const auto& Reader : Readers)
        {
            EXPECT_EQ(Queries.statusOf(Reader), QueryStatus::NotStarted);
        }
        ASSERT_NE(Layouts.computeLayout(Type, {}, {}), nullptr);
        EXPECT_EQ(Queries.statusOf(LayoutKey), QueryStatus::Completed);
    }

    // Verify SymbolMangler 32-byte vs 33-byte SHA-256 truncation boundary matches exact specification vectors.
    TEST(SemaManglingTest, SymbolManglerExact32And33ByteBoundaryVectors)
    {
        // 31-byte module path -> payload is [0x1F, 'a'..'4'] = 32 bytes (inline hex).
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("abcdefghijklmnopqrstuvwxyz01234", "");
            ASSERT_TRUE(Mod.has_value());
            TypeKeyEncoder Encoder(*Harness.Session);
            SymbolMangler Mangler(*Harness.Session, Encoder);
            EXPECT_EQ(Mangler.mangleModuleDynamicGlobalInit(*Mod), "_INKv2_mi_32_1f6162636465666768696a6b6c6d6e6f707172737475767778797a3031323334");
        }

        // 32-byte module path -> payload is [0x20, 'a'..'5'] = 33 bytes (SHA-256 hash).
        {
            SemaTestHarness Harness;
            const auto Mod = Harness.addSourceModule("abcdefghijklmnopqrstuvwxyz012345", "");
            ASSERT_TRUE(Mod.has_value());
            TypeKeyEncoder Encoder(*Harness.Session);
            SymbolMangler Mangler(*Harness.Session, Encoder);
            EXPECT_EQ(Mangler.mangleModuleDynamicGlobalInit(*Mod), "_INKv2_mi_h_148e0d3b594d19a6a481ef5cef3c8fb86e0e30ec38456087d44fb8e7851e7a8c");
        }
    }

    // Verify exported runSub calling internal diff produces the exact C export symbol and mangled Ink internal symbol across targets.
    TEST(SemaManglingTest, ExportedRunSubCallingInternalDiffManglingAndReachability)
    {
        const std::string Source = R"ink(func diff(a: i32, b: i32) -> i32
{
    return a - b;
}
#[abi("C")]
#[linkExport("ink_sub")]
public func runSub(a: i32, b: i32) -> i32
{
    return diff(a, b);
}
)ink";

        // Win64 x86_64: C export is "ink_sub", internal diff is "_INKv2_fn_...".
        {
            SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
            bindTestBuiltins(*Harness.Session);
            const auto Mod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Mod.has_value());
            const SemaCompileOutput Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            ASSERT_NE(Out.Reachability, nullptr);

            const auto RunSubDef = Harness.findDecl(*Mod, "runSub");
            const auto DiffDef = Harness.findDecl(*Mod, "diff");
            ASSERT_TRUE(RunSubDef.has_value());
            ASSERT_TRUE(DiffDef.has_value());

            const SymbolMangler& Mangler = Harness.Driver->mangler();
            EXPECT_EQ(Mangler.mangleFunction(*RunSubDef, nullptr), "ink_sub");
            const std::string DiffMangled = Mangler.mangleFunction(*DiffDef, nullptr);
            EXPECT_EQ(DiffMangled, "_INKv2_fn_h_ab8eee1bdfd1652b2a8cd5bbe954d49c8f8c6b7717f897f32b67f3e94f147bb5");
            EXPECT_EQ(Out.Reachability->symbolPlans().size(), 2U);
            ASSERT_EQ(Out.CompactSymbols.size(), 1U);
            EXPECT_EQ(Out.CompactSymbols[0].CanonicalPayload.size(), 34U);
        }

        // Long module path pushes internal diff past 32-byte payload threshold so it uses _h_<sha256> and appears in CompactSymbols.
        {
            SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
            bindTestBuiltins(*Harness.Session);
            const auto Mod = Harness.addSourceModule("app.very_long_submodule_path_exceeding_inline_threshold", Source);
            ASSERT_TRUE(Mod.has_value());
            const SemaCompileOutput Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            const auto DiffDef = Harness.findDecl(*Mod, "diff");
            ASSERT_TRUE(DiffDef.has_value());
            const std::string DiffMangled = Harness.Driver->mangler().mangleFunction(*DiffDef, nullptr);
            EXPECT_TRUE(DiffMangled.starts_with("_INKv2_fn_h_"));
            ASSERT_EQ(Out.CompactSymbols.size(), 1U);
            EXPECT_EQ(Out.CompactSymbols[0].MangledName, DiffMangled);
        }

        // Win32 x86: C export decorates to "_ink_sub".
        {
            SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86, target::TargetOS::Windows, "msvc"));
            bindTestBuiltins(*Harness.Session);
            const auto Mod = Harness.addSourceModule("app", Source);
            ASSERT_TRUE(Mod.has_value());
            const SemaCompileOutput Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            const auto RunSubDef = Harness.findDecl(*Mod, "runSub");
            ASSERT_TRUE(RunSubDef.has_value());
            EXPECT_EQ(Harness.Driver->mangler().mangleFunction(*RunSubDef, nullptr), "_ink_sub");
        }
    }

    // Verify Win32 vectorcall parameter stack byte overflow populates SemaCompileOutput::TargetFailure cleanly during Phase 5 sealing.
    TEST(SemaManglingTest, Win32ParamStackBytesOverflowProducesTargetFailure)
    {
        SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        bindTestBuiltins(*Harness.Session);
        const std::string Src = R"ink(#[abi("vectorcall")]
#[linkExport("vc_fn")]
public func vcFn(a: i32, b: i32) -> i32
{
    return a + b;
}
)ink";
        const auto Mod = Harness.addSourceModule("app", Src);
        ASSERT_TRUE(Mod.has_value());

        // First verify normal compilation succeeds and decorates vc_fn@@16.
        const SemaCompileOutput NormalOut = Harness.compile();
        ASSERT_TRUE(NormalOut.Succeeded);
        EXPECT_FALSE(NormalOut.TargetFailure.has_value());
        const auto FnDef = Harness.findDecl(*Mod, "vcFn");
        ASSERT_TRUE(FnDef.has_value());
        const auto Checked = Harness.Driver->mangler().checkFfiFunctionDecoration(*FnDef, nullptr);
        ASSERT_TRUE(Checked);
        EXPECT_EQ(Checked->StackBytes, 16U);
        EXPECT_EQ(Harness.Driver->mangler().mangleFfiFunction(*Checked).Name, "vc_fn@@16");
        EXPECT_EQ(Harness.Driver->mangler().mangleFunction(*FnDef, nullptr), "vc_fn@@16");

        // Now inject an oversized synthetic FFI-safe parameter type layout near UINT64_MAX into the signature and re-seal to verify TargetFailure!
        const hir::TypeId HugeTy = Harness.Session->typeTable().internNominal(hir::DefId{Mod->Index, 999U}, hir::TypeFlags::IsUnmanaged | hir::TypeFlags::HasTrivialDrop);
        Harness.Session->storeFfiSafety(HugeTy, true);
        hir::TypeLayout HugeLayout;
        HugeLayout.Type = HugeTy;
        HugeLayout.ByteSize = std::numeric_limits<std::uint64_t>::max() - 2ULL;
        HugeLayout.ByteAlign = 1U;
        Harness.Session->storeComputedLayout(HugeLayout);

        const SemFunctionDetail* OrigFn = Harness.Session->findFunctionDetail(*FnDef);
        ASSERT_NE(OrigFn, nullptr);
        SemFunctionDetail MutFn = *OrigFn;
        const std::array<hir::SemFuncParam, 1> HugeParam = {hir::SemFuncParam{HugeTy}};
        MutFn.Signature.CanonicalSig.Params = Harness.Session->hirArena().copySlice<hir::SemFuncParam>(HugeParam);
        Harness.Session->storeFunctionDetail(*FnDef, std::move(MutFn));

        const auto Overflow = Harness.Driver->mangler().checkFfiFunctionDecoration(*FnDef, nullptr);
        ASSERT_FALSE(Overflow);
        EXPECT_EQ(Overflow.error(), hir::ParamStackBytesError::Overflow);
        EXPECT_TRUE(Harness.Driver->mangler().mangleFunction(*FnDef, nullptr).empty());
        TypeKeyEncoder Encoder(*Harness.Session);
        const FfiSymbolConflictChecker Checker(*Harness.Session);
        EXPECT_FALSE(Checker.validatePackageFfiSymbols(Harness.PackageModules, Encoder));
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidExternalSymbolName));
        const SemaCompileOutput FailOut = Harness.compile();
        EXPECT_FALSE(FailOut.Succeeded);
        ASSERT_TRUE(FailOut.TargetFailure.has_value()) << Harness.dumpDiagnostics();
        EXPECT_NE(FailOut.TargetFailure->Description.find("exceeds representable limit"), std::string::npos);
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidExternalSymbolName));
    }
} // namespace ink::sema::test
