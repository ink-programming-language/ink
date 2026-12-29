#include "sema_test_helpers.h"

#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/well_known_items.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

namespace ink::sema::test
{
    namespace
    {
        std::string readRealStdBuiltinSource()
        {
            const std::filesystem::path BuiltinPath = std::filesystem::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
            std::ifstream In(BuiltinPath, std::ios::binary);
            INK_PANIC_IF(!In.is_open(), "failed to open real src/std/builtin.ink");
            std::ostringstream Buffer;
            Buffer << In.rdbuf();
            return Buffer.str();
        }

        // Verify the real src/std/builtin.ink compiles cleanly under BuildingBuiltin, binds all language items, validates shapes/methods, and establishes single-slot Runtime*Info layouts.
        TEST(Stage4QuoteBuiltinTest, RealStdBuiltinSourceCompilesAndBindsUnderBuildingBuiltin)
        {
            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "std";
            Opts.Mode = BootstrapMode::BuildingBuiltin;
            SemaTestHarness Harness(makeTestTarget(), Opts);

            const auto BuiltinMod = Harness.addSourceModule("std.builtin", readRealStdBuiltinSource(), "std");
            ASSERT_TRUE(BuiltinMod.has_value());

            const auto Output = Harness.compile();
            ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.Session->wellKnownItems().verifyBuiltinModuleBindings(*Harness.Session, *BuiltinMod));

            // Verify key language items and flags.
            const auto& Items = Harness.Session->wellKnownItems();
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::StringType));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::SliceType));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::MutSliceType));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::OptionalType));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::CodeKindEnum));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::TypeInfoStruct));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::TypeAugmentStruct));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::InterfaceAugmentStruct));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::FuncWrapStruct));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::RuntimeTypeInfoStruct));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::SliceFromRawParts));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::MutSliceFromRawParts));
            EXPECT_TRUE(Items.isBound(WellKnownItemKind::AttrInfoAsRecordIntrinsic));

            // RuntimeTypeInfo must have single-slot pointer layout (8 bytes on x86_64) and be Unmanaged + HasTrivialDrop.
            const auto RTypeDef = Items.require(WellKnownItemKind::RuntimeTypeInfoStruct);
            const auto RTypeId = Harness.Session->typeTable().findNominal(RTypeDef);
            ASSERT_TRUE(RTypeId.has_value());
            const auto& RTypeInfo = Harness.Session->typeTable().get(*RTypeId);
            EXPECT_TRUE(hir::hasTypeFlag(RTypeInfo.Flags, hir::TypeFlags::IsUnmanaged));
            EXPECT_TRUE(hir::hasTypeFlag(RTypeInfo.Flags, hir::TypeFlags::HasTrivialDrop));
            EXPECT_FALSE(hir::hasTypeFlag(RTypeInfo.Flags, hir::TypeFlags::IsComptimeOnly));
            const auto* RLayout = Harness.Session->findComputedLayout(*RTypeId);
            ASSERT_NE(RLayout, nullptr);
            EXPECT_EQ(RLayout->ByteSize, 8U);
            EXPECT_EQ(RLayout->ByteAlign, 8U);

            // TypeAugment and CodeKind must be IsComptimeOnly.
            const auto AugId = Harness.Session->typeTable().findNominal(Items.require(WellKnownItemKind::TypeAugmentStruct));
            ASSERT_TRUE(AugId.has_value());
            EXPECT_TRUE(hir::hasTypeFlag(Harness.Session->typeTable().get(*AugId).Flags, hir::TypeFlags::IsComptimeOnly));
            const auto CodeKindId = Harness.Session->typeTable().findNominal(Items.require(WellKnownItemKind::CodeKindEnum));
            ASSERT_TRUE(CodeKindId.has_value());
            EXPECT_TRUE(hir::hasTypeFlag(Harness.Session->typeTable().get(*CodeKindId).Flags, hir::TypeFlags::IsComptimeOnly));
        }

        // Verify empty quote construction, CodeKind deduction (INK-S0350), invalid empty single-item slots (INK-S0352), and decorator output struct defaults vs missing required fields using real std.builtin.
        TEST(Stage4QuoteBuiltinTest, EmptyQuoteConstructionKindDeductionDecoratorDefaultsAndInvalidEmptySlots)
        {
            const std::string BuiltinSrc = readRealStdBuiltinSource();

            // 1. Valid TypeAugment(), InterfaceAugment(), FuncWrap(body = quote[CodeKind.Stmt] {}), and deduced empty quote {}.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std").has_value());
                const auto Consumer = Harness.addSourceModule("app", R"(
                    comptime func checkDecoratorOutputs() -> bool {
                        const ta = TypeAugment();
                        const ia = InterfaceAugment();
                        const fw = FuncWrap(body = quote[CodeKind.Stmt] {});
                        const deduced: Code[CodeKind.Stmt] = quote {};
                        const deducedBase: Code[CodeKind.Base] = quote {};
                        const deducedDecl: Code[CodeKind.Decl] = quote {};
                        const deducedParam: Code[CodeKind.Param] = quote {};
                        const deducedTParam: Code[CodeKind.TemplateParam] = quote {};
                        const deducedTM: Code[CodeKind.TypeMember] = quote {};
                        const deducedIM: Code[CodeKind.InterfaceMember] = quote {};
                        _ = ta;
                        _ = ia;
                        _ = fw;
                        _ = deduced;
                        _ = deducedBase;
                        _ = deducedDecl;
                        _ = deducedParam;
                        _ = deducedTParam;
                        _ = deducedTM;
                        _ = deducedIM;
                        return true;
                    }

                    public comptime const Ok: bool = checkDecoratorOutputs();
                )",
                                                              "app");
                ASSERT_TRUE(Consumer.has_value());
                const auto Output = Harness.compile();
                ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();
            }

            // 2. Missing required field `body` on FuncWrap() -> SemaNoMatchingOverload (INK-S0730).
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", R"(
                    comptime func badWrap() -> FuncWrap {
                        return FuncWrap();
                    }
                )",
                                                    "app")
                                .has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaNoMatchingOverload)) << Harness.dumpDiagnostics();
            }

            // 3. Undeduced `quote {}` without explicit CodeKind or expected Code[...] type -> INK-S0350.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", R"(
                    comptime func bad() -> void {
                        const q = quote {};
                        _ = q;
                    }
                )",
                                                    "app")
                                .has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaQuoteMissingKind)) << Harness.dumpDiagnostics();
            }

            // 4. Empty `quote[CodeKind.Expr] {}` and `quote[CodeKind.Type] {}` fail syntax validation -> INK-S0352.
            for (const std::string_view KindName : {"Expr", "Type"})
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", "comptime const Bad: Code[CodeKind." + std::string(KindName) + "] = quote[CodeKind." + std::string(KindName) + "] {};", "app").has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaSpliceInvalidFragment)) << Harness.dumpDiagnostics();
            }
        }

        // Verify std.builtin bootstrap verification rejects altered method return types (INK-S0004), missing items (INK-S0001), layout mismatches (INK-S0003), direct handle/decl-identity construction (INK-S0945/S0947), and still enforces INK-S0872 on ordinary user empty-body methods.
        TEST(Stage4QuoteBuiltinTest, BuiltinBindingFailureModesAndUserEmptyBodyMethodRule)
        {
            const std::string BuiltinSrc = readRealStdBuiltinSource();

            for (const std::string_view Replacement : {"public var data: *const T;", "private var data: *T;"})
            {
                std::string Changed = BuiltinSrc;
                constexpr std::string_view Original = "private var data: *const T;";
                const auto Pos = Changed.find(Original);
                ASSERT_NE(Pos, std::string::npos);
                Changed.replace(Pos, Original.size(), Replacement);
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", std::move(Changed), "std").has_value());
                EXPECT_FALSE(Harness.compile().Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaBootstrapLayoutMismatch)) << Harness.dumpDiagnostics();
            }

            {
                auto WithOverload = BuiltinSrc;
                const auto Pos = WithOverload.find("public struct string {");
                ASSERT_NE(Pos, std::string::npos);
                WithOverload.insert(WithOverload.find('{', Pos) + 1U, "\n    public func len(&const self, extra: usize) -> usize { return self.len() + extra; }\n");
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", std::move(WithOverload), "std"));
                ASSERT_TRUE(Harness.addSourceModule("app", R"(public comptime const Confirm: usize = 2 / ("abc".len(2) - 3);)", "app"));
                EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
            }

            // 1. Altered RuntimeTypeInfo.size return type (usize -> i32) fails Phase 2 verification with INK-S0004.
            {
                std::string BadSize = BuiltinSrc;
                const auto Pos = BadSize.find("public func size(&const self) -> usize {}");
                ASSERT_NE(Pos, std::string::npos);
                BadSize.replace(Pos, std::string_view("public func size(&const self) -> usize {}").size(), "public func size(&const self) -> i32 {}");

                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", std::move(BadSize), "std").has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaBootstrapMethodSignatureMismatch)) << Harness.dumpDiagnostics();
            }

            // 2. Missing FuncWrap declaration fails bootstrap binding with INK-S0001.
            {
                std::string MissingWrap = BuiltinSrc;
                const auto Pos = MissingWrap.find("public struct FuncWrap {");
                ASSERT_NE(Pos, std::string::npos);
                const auto End = MissingWrap.find("\n}", Pos);
                ASSERT_NE(End, std::string::npos);
                MissingWrap.erase(Pos, End - Pos + 2U);

                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", std::move(MissingWrap), "std").has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaBootstrapItemMissing)) << Harness.dumpDiagnostics();
            }

            // 3. Altered FuncWrap field layout fails Phase 2 verification with INK-S0003.
            {
                std::string BadLayout = BuiltinSrc;
                const auto Pos = BadLayout.find("public var body: Code[CodeKind.Stmt];");
                ASSERT_NE(Pos, std::string::npos);
                BadLayout.replace(Pos, std::string_view("public var body: Code[CodeKind.Stmt];").size(), "public var wrongField: Code[CodeKind.Stmt];");

                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", std::move(BadLayout), "std").has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaBootstrapLayoutMismatch)) << Harness.dumpDiagnostics();
            }

            // 4. Duplicate bootstrap item in std.core triggers INK-S0002.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std.core";
                Opts.Mode = BootstrapMode::BuildingCore;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.core",
                                                    "public func swap(a: &i32, b: &i32) -> void {}\n"
                                                    "public func swap(a: &i64, b: &i64) -> void {}\n",
                                                    "std.core")
                                .has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaBootstrapItemDuplicate)) << Harness.dumpDiagnostics();
            }

            // 5. Ordinary user struct with identical empty-body non-void method reports INK-S0872.
            expectSourceDiagnostic(R"(
                public struct UserRuntimeTypeInfo {
                    public func size(&const self) -> usize {}
                }
            )",
                                   core::DiagnosticKind::SemaNonVoidFunctionMissingReturn);

            // 5. Direct construction of RuntimeTypeInfo reports INK-S0945 and FieldInfo reports INK-S0947.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", R"(
                    func badHandle() -> RuntimeTypeInfo {
                        return RuntimeTypeInfo();
                    }
                )",
                                                    "app")
                                .has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaRuntimeReflectHandleDirectConstruct)) << Harness.dumpDiagnostics();
            }
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "std";
                Opts.Mode = BootstrapMode::BuildingBuiltin;
                SemaTestHarness Harness(makeTestTarget(), Opts);
                ASSERT_TRUE(Harness.addSourceModule("std.builtin", BuiltinSrc, "std").has_value());
                ASSERT_TRUE(Harness.addSourceModule("app", R"(
                    comptime func badFieldInfo() -> FieldInfo {
                        return FieldInfo("x", i32, i32, optional[usize](), true, false, false, false, false, false, slice[AttrInfo].fromRawParts(nullptr, 0));
                    }
                )",
                                                    "app")
                                .has_value());
                const auto Output = Harness.compile();
                EXPECT_FALSE(Output.Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaReflectDeclarationDirectConstruct)) << Harness.dumpDiagnostics();
            }
        }
    } // namespace
} // namespace ink::sema::test
