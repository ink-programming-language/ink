#include "sema_test_helpers.h"

#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/sema/reflect/comptime_reflect_builder.h"
#include "ink/sema/reflect/runtime_reflect_planner.h"
#include "ink/sema/types/type_key_encoder.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>

namespace ink::sema::test
{
    namespace
    {
        std::string readRealStdBuiltinForReflect()
        {
            const std::filesystem::path Path = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
            std::ifstream In(Path, std::ios::binary);
            std::ostringstream Buf;
            Buf << In.rdbuf();
            return Buf.str();
        }

        // Verify compile-time typeInfo(T) across structs, classes, unions, enums, interfaces, functions, slices, comptime-only types, interface topological ordering, method ordering, hidden decl identity, and reflection error diagnostics (INK-S0940..S0946).
        TEST(Stage4ReflectSemaTest, ComptimeTypeInfoCompleteMetadataInterfacesMethodsEnumsAndDiagnostics)
        {
            const std::string BuiltinSrc = readRealStdBuiltinForReflect();

            // 1. Complete positive comptime reflection checks using real std.builtin.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std").has_value());
                const auto App = Harness.addSourceModule("m", R"(
                    public interface IA {
                        func ping(&const self) -> i32;
                    }
                    public interface IB : IA {
                        func bMethod(&const self) -> i32 { return 1; }
                    }
                    public interface IC : IA {
                        func cMethod(&const self) -> i32 { return 2; }
                    }
                    #[reflect]
                    public interface ID : IB, IC {}

                    public class Base : IB {
                        public static const k: i32 = 1;
                        public var x: i32 = 0;

                        #[virtual]
                        public func greet(&const self) -> i32 { return 10; }
                        public func ping(&const self) -> i32 { return 1; }
                    }

                    #[reflect]
                    public class Derived : Base, IC {
                        public var y: i32 = 0;

                        #[override]
                        public func greet(&const self) -> i32 { return 20; }
                        #[override]
                        public func cMethod(&const self) -> i32 { return 22; }
                    }

                    #[reflect]
                    public union U {
                        public var b: u8;
                        public var a: i32;
                    }

                    public enum E {
                        case A = 255;
                        case Neg = -1;
                    }

                    public enum EmptyEnum {}

                    using I32Alias = i32;

                    template[T: type]
                    #[reflect]
                    public struct Box {
                        public var v: T;
                        public func ping(&const self) -> void {}
                    }

                    comptime func verifyAll() -> bool {
                        // Canonical type names & aliases unfolded.
                        const tiBox = typeInfo(Box[I32Alias]);
                        if (tiBox.name != "m.Box[i32]") { compileError("unexpected Box name"); }
                        if (tiBox.kind != TypeKind.Struct) { compileError("unexpected Box kind"); }
                        if (tiBox.isComptimeOnly) { compileError("Box[i32] should be runtime"); }
                        if (!tiBox.size.hasValue() || *tiBox.size.asPtr() != 4) { compileError("unexpected Box[i32] size"); }

                        // Box[type] is comptime-only; size/align empty; method.isComptime is explicit-only (false).
                        const tiBoxTy = typeInfo(Box[type]);
                        if (!tiBoxTy.isComptimeOnly) { compileError("Box[type] must be comptime-only"); }
                        if (tiBoxTy.size.hasValue() || tiBoxTy.align.hasValue()) { compileError("comptime-only size/align must be empty"); }
                        if (tiBoxTy.methods.len() != 1 || tiBoxTy.methods[0].isComptime) { compileError("Box[type].ping isComptime must be false"); }

                        // Builtin types: TypeKind, MetaTarget (29 variants, tagType=i64, tagStorageType empty), TypeAugment (3 fields, no offset).
                        const tiTK = typeInfo(TypeKind);
                        if (tiTK.kind != TypeKind.Enum || tiTK.isComptimeOnly || !tiTK.tagStorageType.hasValue() || *tiTK.tagStorageType.asPtr() != u8) {
                            compileError("unexpected TypeKind reflection");
                        }
                        const tiMT = typeInfo(MetaTarget);
                        if (tiMT.kind != TypeKind.Enum || !tiMT.isComptimeOnly || tiMT.variants.len() != 29 || tiMT.tagStorageType.hasValue() || *tiMT.tagType.asPtr() != i64) {
                            compileError("unexpected MetaTarget reflection");
                        }
                        const tiTA = typeInfo(TypeAugment);
                        if (tiTA.kind != TypeKind.Struct || !tiTA.isComptimeOnly || tiTA.fields.len() != 3 || tiTA.fields[0].offset.hasValue()) {
                            compileError("unexpected TypeAugment reflection");
                        }

                        // Slice has empty fields and only primary Ink methods (len, asPtr), not fromRawParts.
                        const tiSlice = typeInfo(slice[i32]);
                        if (tiSlice.kind != TypeKind.Slice || tiSlice.name != "slice[i32]" || tiSlice.fields.len() != 0 || tiSlice.methods.len() != 2) {
                            compileError("unexpected slice[i32] reflection");
                        }

                        // Array & function type names and signature metadata.
                        const tiArr = typeInfo(array[i32, 1 + 2]);
                        if (tiArr.name != "array[i32, 3]" || tiArr.kind != TypeKind.Array || *tiArr.arrayLen.asPtr() != 3 || *tiArr.elemType.asPtr() != i32) {
                            compileError("unexpected array reflection");
                        }
                        const tiFnPtr = typeInfo(func_ptr(i32) -> i32);
                        if (tiFnPtr.name != "func_ptr(i32) -> i32" || !tiFnPtr.isFuncPtr || tiFnPtr.funcAbi.hasValue() || tiFnPtr.funcParams.len() != 1 || *tiFnPtr.funcRet.asPtr() != i32) {
                            compileError("unexpected func_ptr reflection");
                        }
                        const tiCFn = typeInfo(#[abi("C")] func(i32, ...) -> void);
                        if (tiCFn.name != "#[abi(\"C\")] func(i32, ...) -> void" || !tiCFn.isFuncPtr || !tiCFn.isCVariadic || *tiCFn.funcAbi.asPtr() != "C") {
                            compileError("unexpected C variadic func reflection");
                        }

                        // Interfaces topological order: ID -> direct [IB, IC], all [IB, IC, IA]; Derived -> direct [IC], all [IC, IB, IA].
                        const tiID = typeInfo(ID);
                        if (tiID.directInterfaces.len() != 2 || tiID.directInterfaces[0] != IB || tiID.directInterfaces[1] != IC) {
                            compileError("unexpected ID directInterfaces");
                        }
                        if (tiID.allInterfaces.len() != 3 || tiID.allInterfaces[0] != IB || tiID.allInterfaces[1] != IC || tiID.allInterfaces[2] != IA) {
                            compileError("unexpected ID allInterfaces");
                        }
                        const tiDer = typeInfo(Derived);
                        if (tiDer.directInterfaces.len() != 1 || tiDer.directInterfaces[0] != IC) {
                            compileError("unexpected Derived directInterfaces");
                        }
                        if (tiDer.allInterfaces.len() != 3 || tiDer.allInterfaces[0] != IC || tiDer.allInterfaces[1] != IB || tiDer.allInterfaces[2] != IA) {
                            compileError("unexpected Derived allInterfaces");
                        }

                        // Derived fields: root-to-derived (x owned by Base, y owned by Derived); staticFields empty on Derived, 1 on Base.
                        if (tiDer.fields.len() != 2 || tiDer.fields[0].name != "x" || tiDer.fields[0].ownerType != Base || tiDer.fields[1].name != "y" || tiDer.fields[1].ownerType != Derived) {
                            compileError("unexpected Derived fields");
                        }
                        if (tiDer.staticFields.len() != 0 || typeInfo(Base).staticFields.len() != 1 || typeInfo(Base).staticFields[0].name != "k") {
                            compileError("unexpected staticFields");
                        }
                        // Derived methods: greet stays at Base's virtual slot with Derived's override (isVirtual && isOverride).
                        if (tiDer.methods.len() < 3 || tiDer.methods[0].name != "greet" || !tiDer.methods[0].isVirtual || !tiDer.methods[0].isOverride) {
                            compileError("unexpected Derived virtual method ordering");
                        }

                        // Union fields both offset 0 in declaration order b, a.
                        const tiU = typeInfo(U);
                        if (tiU.kind != TypeKind.Union || tiU.fields.len() != 2 || tiU.fields[0].name != "b" || *tiU.fields[0].offset.asPtr() != 0 || tiU.fields[1].name != "a" || *tiU.fields[1].offset.asPtr() != 0) {
                            compileError("unexpected union fields");
                        }

                        // Enum discriminants & EmptyEnum.
                        const tiE = typeInfo(E);
                        if (tiE.variants.len() != 2 || !tiE.variants[0].discriminant.isSigned || tiE.variants[0].discriminant.signedVal != 255 || tiE.variants[1].discriminant.signedVal != -1) {
                            compileError("unexpected enum variants");
                        }
                        const tiEmpty = typeInfo(EmptyEnum);
                        if (tiEmpty.variants.len() != 0 || !tiEmpty.tagType.hasValue() || tiEmpty.tagStorageType.hasValue()) {
                            compileError("unexpected EmptyEnum reflection");
                        }

                        // RuntimeTypeInfo handles can be obtained, passed, and compared in comptime.
                        const h1: RuntimeTypeInfo = runtimeTypeInfo(Derived);
                        const h2: RuntimeTypeInfo = runtimeTypeInfo(Derived);
                        const h3: RuntimeTypeInfo = runtimeTypeInfo(U);
                        if (!(h1 == h2) || !(h1 != h3)) {
                            compileError("comptime RuntimeTypeInfo equality failed");
                        }

                        return true;
                    }

                    public comptime const AllOk: bool = verifyAll();
                    public const GlobalRtti: RuntimeTypeInfo = runtimeTypeInfo(Derived);
                )",
                                                         "m");
                ASSERT_TRUE(App.has_value());
                const auto Output = Harness.compile();
                ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();

                const auto AllOkDef = Harness.findDecl(*App, "AllOk");
                ASSERT_TRUE(AllOkDef.has_value());
                const auto ValId = Harness.Session->findComptimeConstVal(*AllOkDef, nullptr);
                ASSERT_TRUE(ValId.has_value());
                EXPECT_TRUE(Harness.Session->constValPool().get(*ValId).boolValue());

                // Verify RuntimeReflectPlan contains Derived, ID, U, and NOT Base/IA/IB/IC/E.
                ASSERT_NE(Output.ReflectPlan, nullptr);
                const auto DerDef = Harness.findDecl(*App, "Derived");
                const auto BaseDef = Harness.findDecl(*App, "Base");
                ASSERT_TRUE(DerDef.has_value() && BaseDef.has_value());
                const auto DerTy = Harness.Session->typeTable().findNominal(*DerDef);
                const auto BaseTy = Harness.Session->typeTable().findNominal(*BaseDef);
                ASSERT_TRUE(DerTy.has_value() && BaseTy.has_value());
                const auto* DerMeta = Output.ReflectPlan->findTypeMetadata(*DerTy);
                ASSERT_NE(DerMeta, nullptr);
                EXPECT_EQ(DerMeta->CanonicalName, "m.Derived");
                EXPECT_FALSE(DerMeta->DirectBaseReflectType.valid()); // Base is not #[reflect]!
                EXPECT_EQ(Output.ReflectPlan->findTypeMetadata(*BaseTy), nullptr);
                // Base still has a basic TypeDescRecord for polymorphic dispatch!
                EXPECT_NE(Output.ReflectPlan->findTypeDesc(*BaseTy), nullptr);
            }

            // 2. Reflection error diagnostics: INK-S0940, INK-S0941, INK-S0942, INK-S0943, INK-S0944, INK-S0946.
            const auto CheckDiag = [&](std::string_view Code, core::DiagnosticKind Expected)
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", std::string(Code), "app").has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(Expected)) << "Expected " << static_cast<int>(Expected) << "\n"
                                                             << Harness.dumpDiagnostics();
            };

            // INK-S0940: runtimeTypeInfo on unannotated i32 and comptime-only generic Box[type].
            CheckDiag("public func f() -> RuntimeTypeInfo { return runtimeTypeInfo(i32); }", core::DiagnosticKind::SemaRuntimeTypeInfoMissingReflect);
            CheckDiag("template[T: type] #[reflect] struct Box { var v: T; } comptime const H: RuntimeTypeInfo = runtimeTypeInfo(Box[type]);", core::DiagnosticKind::SemaRuntimeTypeInfoMissingReflect);

            // INK-S0941: calling runtime reflection method or runtimeTypeOf in comptime.
            CheckDiag("#[reflect] struct S { var x: i32; } comptime const N: string = runtimeTypeInfo(S).name();", core::DiagnosticKind::SemaRuntimeReflectInComptime);
            CheckDiag("#[reflect] class C { var x: i32; } comptime func bad(c: &const C) -> usize { return runtimeSizeOf(c); }", core::DiagnosticKind::SemaRuntimeReflectInComptime);

            // INK-S0942: declShape on builtin scalar / string / slice.
            CheckDiag("comptime const D: TypeDeclInfo = declShape(i32);", core::DiagnosticKind::SemaDeclShapeInvalidType);
            CheckDiag("comptime const D: TypeDeclInfo = declShape(string);", core::DiagnosticKind::SemaDeclShapeInvalidType);
            CheckDiag("comptime const D: TypeDeclInfo = declShape(slice[u8]);", core::DiagnosticKind::SemaDeclShapeInvalidType);

            // INK-S0943: AttrInfo.asRecord[void]().
            CheckDiag("struct S {} comptime func bad() -> bool { const a = typeInfo(S).attrs[0]; return a.asRecord[void]() == nullptr; }", core::DiagnosticKind::SemaAttrAsRecordInvalidType);

            // INK-S0944: runtimeTypeOf / runtimeSizeOf / runtimeAlignOf on non-polymorphic struct/int.
            CheckDiag("struct Plain { var x: i32; } public func f(p: Plain) -> usize { return runtimeSizeOf(p); }", core::DiagnosticKind::SemaDynamicReflectNonPolymorphic);

            // INK-S0946: RuntimeTypeInfo.findMethod[I](name) where I is not an interface.
            CheckDiag("#[reflect] struct S { var x: i32; } public func f() -> bool { return runtimeTypeInfo(S).findMethod[i32](\"x\").hasValue(); }", core::DiagnosticKind::SemaReflectFindMethodRequiresInterface);
        }

        // Verify DAG UTF-8 length precheck for reflect-type-name on 32-bit T_30 and 64-bit T_128 recursive function types, exact byte boundary, and TypeKeyEncoder independence (INK-S0948).
        TEST(Stage4ReflectSemaTest, CanonicalTypeNameDagLengthPrecheck32Bit64BitAndBoundary)
        {
            const auto BuildRecursiveFuncChain = [](SemaSession& Session, std::size_t Depth) -> hir::TypeId
            {
                hir::TypeId Cur = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
                for (std::size_t I = 0U; I < Depth; ++I)
                {
                    const std::array<hir::SemFuncParam, 2U> Params = {hir::SemFuncParam{Cur}, hir::SemFuncParam{Cur}};
                    hir::SemFuncSig Sig;
                    Sig.Params = Params;
                    Sig.ReturnType = Cur;
                    Cur = Session.typeTable().internFunc(Sig);
                }
                return Cur;
            };

            // 1. 32-bit target: T_30 exceeds 2^31 - 1 -> INK-S0948 immediately without allocating, while TypeKeyEncoder succeeds!
            {
                const auto Target32 = target::TargetContext::tryCreate(target::PointerWidth::Bits32, target::ByteOrder::LittleEndian, target::TargetArch::X86, target::TargetOS::Windows).value();
                SemaTestHarness Harness(Target32);
                const hir::TypeId T30 = BuildRecursiveFuncChain(*Harness.Session, 30U);
                const auto NameRes = formatReflectTypeName(*Harness.Session, T30, {}, {});
                ASSERT_FALSE(NameRes.has_value());
                ink::test::expectDiagnostic(NameRes.error(), core::DiagnosticKind::SemaReflectTypeNameTooLong);
                // TypeKeyEncoder operates directly on structural DAG and does NOT invoke the name formatter.
                const auto Key = TypeKeyEncoder(*Harness.Session).encodeType(T30);
                EXPECT_FALSE(Key.Bytes.empty());
            }

            // 2. 64-bit target: T_128 exceeds 2^63 - 1 -> INK-S0948 immediately without allocating, while TypeKeyEncoder succeeds!
            {
                SemaTestHarness Harness(makeTestTarget());
                const hir::TypeId T128 = BuildRecursiveFuncChain(*Harness.Session, 128U);
                const auto NameRes = formatReflectTypeName(*Harness.Session, T128, {}, {});
                ASSERT_FALSE(NameRes.has_value());
                ink::test::expectDiagnostic(NameRes.error(), core::DiagnosticKind::SemaReflectTypeNameTooLong);
                const auto Key = TypeKeyEncoder(*Harness.Session).encodeType(T128);
                EXPECT_FALSE(Key.Bytes.empty());

                // 3. Exact boundary test on T_3 ("func(func(func(i32, i32) -> i32, ...) -> ...) -> ...").
                hir::SemFuncSig Foreign;
                Foreign.Abi = hir::AbiKind::C;
                Foreign.ReturnType = Harness.Session->typeTable().builtinInt(32U, hir::Signedness::Signed);
                const auto ForeignType = Harness.Session->typeTable().internFunc(Foreign);
                const auto ForeignName = formatReflectTypeName(*Harness.Session, ForeignType, {}, {});
                ASSERT_TRUE(ForeignName.has_value());
                EXPECT_TRUE(formatReflectTypeName(*Harness.Session, ForeignType, {}, {}, ForeignName->size()).has_value());
                EXPECT_FALSE(formatReflectTypeName(*Harness.Session, ForeignType, {}, {}, ForeignName->size() - 1U).has_value());

                const hir::TypeId T3 = BuildRecursiveFuncChain(*Harness.Session, 3U);
                const auto FullT3 = formatReflectTypeName(*Harness.Session, T3, {}, {});
                ASSERT_TRUE(FullT3.has_value());
                const std::uint64_t ExactBytes = FullT3->size();
                ASSERT_GT(ExactBytes, 10U);
                const auto AtLimit = formatReflectTypeName(*Harness.Session, T3, {}, {}, ExactBytes);
                ASSERT_TRUE(AtLimit.has_value());
                EXPECT_EQ(*AtLimit, *FullT3);
                const auto OverLimit = formatReflectTypeName(*Harness.Session, T3, {}, {}, ExactBytes - 1U);
                ASSERT_FALSE(OverLimit.has_value());
                EXPECT_EQ(OverLimit.error().Kind, core::DiagnosticKind::SemaReflectTypeNameTooLong);
            }
        }
    } // namespace
} // namespace ink::sema::test
