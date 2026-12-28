#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"

#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>
#include <vector>

namespace ink::codegen::test
{
    namespace
    {
        std::string readRealStdBuiltinSourceForCodegen()
        {
            const std::filesystem::path Path = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
            std::ifstream In(Path, std::ios::binary);
            std::ostringstream Buf;
            Buf << In.rdbuf();
            return Buf.str();
        }

        // An independently requested scalar descriptor keeps its semantic kind even without a planned RTTI entry.
        TEST(Stage4ReflectCodegenTest, LazyTypeDescriptorUsesSemanticClassification)
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({}));
            SourceCodegenFixture Fix(Spec);
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.checkSource("public var targetValue: i32 = 7;"));
            INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Fix.backendOptions(CodeGenOptLevel::O0)));
            llvm::LLVMContext Context;
            llvm::Module Module("app", Context);
            Backend->configureModule(Module);
            auto& Session = *Fix.Session;
            const auto I32 = Session.typeTable().builtinInt(32U, hir::Signedness::Signed);
            AbiLowering Abi(Context, Session.typeTable(), Session.layoutTable());
            const sema::RuntimeReflectPlan Empty;
            GlobalDataEmitter Globals(Module, Session, Fix.Driver->mangler(), Abi, Empty);
            auto* Descriptor = Globals.getOrEmitTypeDescriptor(I32);
            ASSERT_NE(Descriptor, nullptr);
            ASSERT_TRUE(Descriptor->hasInitializer());
            const auto* Kind = llvm::dyn_cast<llvm::ConstantInt>(Descriptor->getInitializer()->getAggregateElement(0U));
            ASSERT_NE(Kind, nullptr);
            EXPECT_EQ(Kind->getZExtValue(), static_cast<unsigned>(sema::ReflectTypeKind::Int));
            EXPECT_EQ(Globals.getOrEmitTypeDescriptor(I32), Descriptor);
            ink::test::detail::recordLayer("ir");
        }

        // Verify Stage 4.6 runtime reflection LLVM IR emission (TypeDesc vs #[reflect] RTTI, vtable rtti_ptr, canonical null fat ptr) and native host execution at O0 and O2.
        TEST(Stage4ReflectCodegenTest, RuntimeReflectMetadataDynamicQueriesFieldAccessAndIdentityAtO0AndO2)
        {
            const std::string BuiltinSrc = readRealStdBuiltinSourceForCodegen();
            ASSERT_FALSE(BuiltinSrc.empty());
            const std::string AppSrc = R"ink(
                public interface IA {
                    func f(&const self) -> i32;
                }
                #[reflect]
                public interface IB : IA {
                    func g(&const self) -> i32;
                }

                #[reflect]
                public class Base : IA {
                    public var x: i32 = 10;
                    public const c: i32 = 77;

                    #[virtual]
                    public func f(&const self) -> i32 { return 1; }
                }

                // Unannotated intermediate class: Derived.baseType() must be empty (never skip Mid!).
                public class Mid : Base {
                    public var midVal: i32 = 20;
                }

                #[reflect]
                public class Derived : Mid, IB {
                    public var y: i32 = 30;

                    #[override]
                    public func f(&const self) -> i32 { return 2; }
                    public func g(&const self) -> i32 { return 3; }
                }

                #[reflect]
                #[packed]
                public struct PackedRec {
                    public var tag: u8;
                    public var num: i32;
                }

                #[reflect]
                public enum Color {
                    case Red = 255;
                    case Neg = -1;
                }

                #[linkExport("__ink_rtti_handle_eq")]
                #[abi("C")]
                public func userEquality() -> i32 { return 81; }

                public var SideEffectCount: i32 = 0;

                func bumpAndGetPtr(p: *const u8) -> *const u8 {
                    SideEffectCount += 1;
                    return p;
                }

                public const GlobalDerivedRtti: RuntimeTypeInfo = runtimeTypeInfo(Derived);

                #[linkExport("ink_sub")]
                #[abi("C")]
                public func inkTestReflect(a: i32, b: i32) -> i32 {
                    _ = a;
                    _ = b;
                    if (userEquality() != 81) { return 101; }
                    const rtDer = runtimeTypeInfo(Derived);
                    const rtBase = runtimeTypeInfo(Base);
                    const rtIB = runtimeTypeInfo(IB);
                    const rtPacked = runtimeTypeInfo(PackedRec);
                    const rtColor = runtimeTypeInfo(Color);

                    // 1. Handle equality & comptime-materialized global RTTI handle equality.
                    if (!(rtDer == GlobalDerivedRtti)) { return 1; }
                    if (!(rtDer != rtBase)) { return 2; }

                    // 2. Kind, size, align, baseType (empty because Mid is not #[reflect]!).
                    if (rtDer.kind() != TypeKind.Class) { return 3; }
                    if (rtDer.baseType().hasValue()) { return 4; }
                    if (rtIB.size() != 0 || rtIB.align() != 0) { return 5; }
                    if (rtDer.directInterfaces().len() != 1 || !(rtDer.directInterfaces()[0] == rtIB)) { return 6; }
                    // IA is not #[reflect], so allInterfaces filters to [IB].
                    if (rtDer.allInterfaces().len() != 1 || !(rtDer.allInterfaces()[0] == rtIB)) { return 7; }

                    // 3. Inherited fields (x, c from Base, midVal from unannotated Mid, y from Derived) and query-host identity.
                    if (rtDer.fields().len() != 4) { return 8; }
                    const fxDerOpt = rtDer.findField("x");
                    const fxBaseOpt = rtBase.findField("x");
                    if (!fxDerOpt.hasValue() || !fxBaseOpt.hasValue()) { return 9; }
                    const fxDer = fxDerOpt.value();
                    const fxBase = fxBaseOpt.value();
                    if (fxDer == fxBase) { return 10; }
                    if (!(fxDer == rtDer.fields()[0])) { return 11; }

                    // 4. Typed & raw field access on Derived, const field, packed u8 vs unaligned i32, and non-value target IB with side effects.
                    var d = Derived();
                    const rawD = ptrData(addrOf(d));
                    const pX = fxDer.getMutPtr[i32](rawD);
                    if (pX == nullptr || *pX != 10) { return 12; }
                    *pX = 42;
                    if (d.x != 42) { return 13; }

                    const fcOpt = rtDer.findField("c");
                    if (!fcOpt.hasValue() || !fcOpt.value().isConst()) { return 14; }
                    if (fcOpt.value().getMutPtr[i32](rawD) != nullptr) { return 15; }
                    if (fcOpt.value().rawPtrMut(rawD) != nullptr) { return 16; }
                    const pc = fcOpt.value().getPtr[i32](rawD);
                    if (pc == nullptr || *pc != 77) { return 17; }

                    // Non-by-value target (interface IB) must evaluate obj side effects and return canonical null!
                    SideEffectCount = 0;
                    const pIface = fxDer.getPtr[IB](bumpAndGetPtr(rawD));
                    if (pIface != nullptr || SideEffectCount != 1) { return 18; }

                    // PackedRec: tag (u8, effectiveAlign=1) succeeds getPtr[u8], num (i32, effectiveAlign=1 < 4) returns nullptr for getPtr[i32].
                    var pr = PackedRec(9, 1234);
                    const rawP = ptrData(addrOf(pr));
                    const fTag = rtPacked.findField("tag").value();
                    const fNum = rtPacked.findField("num").value();
                    if (!fTag.isPacked() || fTag.align() != 1 || fNum.align() != 1) { return 19; }
                    const pTag = fTag.getPtr[u8](rawP);
                    if (pTag == nullptr || *pTag != 9) { return 20; }
                    if (fNum.getPtr[i32](rawP) != nullptr) { return 21; }

                    // 5. Methods & interface-qualified findMethod[IA] (even though IA is not #[reflect]!).
                    const mfOpt = rtDer.findMethod("f");
                    if (!mfOpt.hasValue() || !mfOpt.value().isVirtual() || mfOpt.value().paramCount() != 0) { return 22; }
                    const mgOpt = rtIB.findMethod[IB]("g");
                    if (!mgOpt.hasValue() || !mgOpt.value().sourceInterface().hasValue()) { return 23; }
                    const mfIA = rtIB.findMethod[IA]("f");
                    if (!mfIA.hasValue() || mfIA.value().sourceInterface().hasValue()) { return 24; }

                    // 6. Enum reflection: variants, signedVal, unsignedVal, tagStorageIsSigned.
                    if (rtColor.variants().len() != 2) { return 25; }
                    if (!rtColor.tagStorageIsSigned().hasValue() || !rtColor.tagStorageIsSigned().value()) { return 26; }
                    if (rtColor.variants()[0].signedVal() != 255 || rtColor.variants()[1].signedVal() != -1) { return 27; }

                    // 7. Dynamic queries: runtimeTypeOf, runtimeSizeOf, runtimeAlignOf on polymorphic class & unannotated Mid & interface view!
                    const baseRef: &const Base = d;
                    const dynDer = runtimeTypeOf(baseRef);
                    if (!dynDer.hasValue() || !(dynDer.value() == rtDer)) { return 28; }
                    if (runtimeSizeOf(baseRef) != rtDer.size() || runtimeAlignOf(baseRef) != rtDer.align()) { return 29; }

                    var mObj = Mid();
                    const midAsBase: &const Base = mObj;
                    if (runtimeTypeOf(midAsBase).hasValue()) { return 30; }
                    if (runtimeSizeOf(midAsBase) == 0 || runtimeAlignOf(midAsBase) == 0) { return 31; }

                    const ibRef: &const IB = d;
                    const dynFromIface = runtimeTypeOf(ibRef);
                    if (!dynFromIface.hasValue() || !(dynFromIface.value() == rtDer)) { return 32; }
                    if (runtimeSizeOf(ibRef) != rtDer.size()) { return 33; }

                    return 100;
                }
            )ink";

            INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            const std::vector<std::pair<std::string, std::string>> Modules = {
                {"std.builtin", BuiltinSrc},
                {"app", AppSrc},
            };

            for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
            {
                const std::string Suffix = Opt == CodeGenOptLevel::O0 ? "reflect_o0" : "reflect_o2";
                SCOPED_TRACE(Suffix);
                sema::SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = sema::BootstrapMode::BuildingBuiltin;
                SourceCodegenFixture Fix(HostSpec, Opts, false);
                const auto ObjPath = Temp.path() / (Suffix + HostSpec.ObjectFileExtension);
                const auto ExePath = Temp.path() / (Suffix + HostSpec.ExecutableExtension);
                INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Fix.compileModulesAndEmitObj(Modules, Opt, ObjPath, "std"));

                // Verify RTTI metadata tables and runtime helper emission in pre-opt IR.
                EXPECT_TRUE(Emitted.PreOptIr.contains("__ink_rtti_handle_eq.local.")) << Emitted.PreOptIr;
                EXPECT_TRUE(Emitted.PreOptIr.contains("__ink_rtti_find_field")) << Emitted.PreOptIr;
                EXPECT_TRUE(Emitted.PreOptIr.contains("__ink_rtti_find_method")) << Emitted.PreOptIr;
                expectEmittedObject(ObjPath);
#if INK_TEST_CAN_RUN_HOST
                ASSERT_TRUE(linkHostExecutable(ObjPath, INK_TEST_HOST_STAGE3_DRIVER_OBJ, ExePath));
                expectHostStatus(ExePath, {"value", "100"}, InkHostSuccess);
#endif
            }
        }
    } // namespace
} // namespace ink::codegen::test
