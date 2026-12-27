#include "sema_test_helpers.h"

#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/well_known_items.h"

#include <string>
#include <vector>

namespace ink::sema::test
{
    namespace
    {
        struct ModuleSpec
        {
                std::string CanonicalPath;
                std::string Source;
                std::string PackageName = "app";
                std::optional<std::string> DirectoryFile;
        };

        void registerModules(SemaTestHarness& Harness, std::span<const ModuleSpec> Specs, bool Reverse)
        {
            if (!Reverse)
            {
                for (const auto& Spec : Specs)
                {
                    ASSERT_TRUE(Harness.addSourceModule(Spec.CanonicalPath, Spec.Source, Spec.PackageName, Spec.DirectoryFile)) << Harness.dumpDiagnostics();
                }
            }
            else
            {
                for (std::size_t I = Specs.size(); I > 0U; --I)
                {
                    const auto& Spec = Specs[I - 1U];
                    ASSERT_TRUE(Harness.addSourceModule(Spec.CanonicalPath, Spec.Source, Spec.PackageName, Spec.DirectoryFile)) << Harness.dumpDiagnostics();
                }
            }
        }
    } // namespace

    // Cross-module qualified member lookup resolves structs, nested types, member aliases, enums, static members, and instance methods identically regardless of registration order.
    TEST(Stage3ModuleVisibilityTest, CrossModuleMemberLookupIsOrderIndependent)
    {
        const std::vector<ModuleSpec> Specs = {
            {
                "app.lib",
                "public enum Color\n"
                "{\n"
                "    case Red = 3;\n"
                "    case Blue = 7;\n"
                "}\n"
                "public struct Box\n"
                "{\n"
                "    public struct Inner\n"
                "    {\n"
                "        public var x: i32;\n"
                "        public static const Bias: i32 = 4;\n"
                "    }\n"
                "    public using Word = i32;\n"
                "    public var value: Word;\n"
                "    public static const Scale: i32 = 2;\n"
                "    public static func make(v: i32) -> Box\n"
                "    {\n"
                "        return Box(value = v);\n"
                "    }\n"
                "    public func scaled(&const self) -> i32\n"
                "    {\n"
                "        return self.value * Box.Scale;\n"
                "    }\n"
                "}\n",
                "app",
                "lib/mod.ink",
            },
            {
                "app.main",
                "import app.lib;\n"
                "import app.lib as m;\n"
                "public func run() -> app.lib.Box.Word\n"
                "{\n"
                "    const b: app.lib.Box = app.lib.Box.make(5);\n"
                "    const inner: m.Box.Inner = m.Box.Inner(x = 1);\n"
                "    const direct: app.lib.Box = m.Box(value = inner.x + app.lib.Box.Inner.Bias);\n"
                "    const c: m.Color = app.lib.Color.Blue;\n"
                "    if (c == m.Color.Blue)\n"
                "    {\n"
                "        return b.scaled() + direct.value + m.Box.Scale;\n"
                "    }\n"
                "    return 0;\n"
                "}\n",
                "app",
                std::nullopt,
            },
        };

        for (const bool Reverse : {false, true})
        {
            SCOPED_TRACE(Reverse ? "reversed" : "forward");
            SemaTestHarness Harness;
            registerModules(Harness, Specs, Reverse);
            const auto Result = Harness.compile();
            EXPECT_TRUE(Result.Succeeded) << Harness.dumpDiagnostics();
            EXPECT_TRUE(Harness.Collector.diagnostics().empty()) << Harness.dumpDiagnostics();
        }
    }

    // Accessing private top-level declarations, fields, methods, constructors, static members, nested types, or member aliases across modules emits INK-S0230.
    TEST(Stage3ModuleVisibilityTest, CrossModulePrivateAccessViolationsEmitS0230)
    {
        const std::string LibSrc = "public struct Box\n"
                                   "{\n"
                                   "    struct HiddenInner\n"
                                   "    {\n"
                                   "        public var v: i32;\n"
                                   "    }\n"
                                   "    using HiddenAlias = i32;\n"
                                   "    public var pubVal: i32 = 1;\n"
                                   "    var privVal: i32 = 2;\n"
                                   "    static const PrivTag: i32 = 9;\n"
                                   "    static func privMake() -> i32 { return 3; }\n"
                                   "    func privRead(&const self) -> i32 { return self.privVal; }\n"
                                   "    public static func create() -> Box { return Box(pubVal = 1, privVal = 2); }\n"
                                   "}\n"
                                   "public struct LockedCtor\n"
                                   "{\n"
                                   "    public var x: i32;\n"
                                   "    func __construct__(&self, v: i32) -> void { self.x = v; }\n"
                                   "}\n"
                                   "func secretFunc() -> i32 { return 7; }\n";

        const std::pair<std::string, std::string> Cases[] = {
            {"private top-level qualified call", "import app.lib;\nfunc f() -> i32 { return app.lib.secretFunc(); }\n"},
            {"private top-level from-import", "from app.lib import secretFunc;\nfunc f() -> i32 { return secretFunc(); }\n"},
            {"private instance field read", "import app.lib;\nfunc f() -> i32 { const b = app.lib.Box.create(); return b.privVal; }\n"},
            {"private instance method call", "import app.lib;\nfunc f() -> i32 { const b = app.lib.Box.create(); return b.privRead(); }\n"},
            {"private static field read", "import app.lib;\nfunc f() -> i32 { return app.lib.Box.PrivTag; }\n"},
            {"private static method call", "import app.lib;\nfunc f() -> i32 { return app.lib.Box.privMake(); }\n"},
            {"private constructor call", "import app.lib;\nfunc f() -> app.lib.LockedCtor { return app.lib.LockedCtor(1); }\n"},
            {"private nested type annotation", "import app.lib;\nfunc f(x: app.lib.Box.HiddenInner) -> i32 { return x.v; }\n"},
            {"private member alias annotation", "import app.lib;\nfunc f(x: app.lib.Box.HiddenAlias) -> i32 { return x; }\n"},
            {"private field in aggregate literal", "import app.lib;\nfunc f() -> app.lib.Box { return app.lib.Box(pubVal = 1, privVal = 2); }\n"},
        };

        for (const auto& [Label, MainSrc] : Cases)
        {
            for (const bool Reverse : {false, true})
            {
                SCOPED_TRACE(Label);
                SCOPED_TRACE(Reverse ? "reversed" : "forward");
                SemaTestHarness Harness;
                const std::vector<ModuleSpec> Specs = {
                    {"app.lib", LibSrc, "app", std::nullopt},
                    {"app.main", MainSrc, "app", std::nullopt},
                };
                registerModules(Harness, Specs, Reverse);
                EXPECT_FALSE(Harness.compile().Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaPrivateAccessViolation)) << Harness.dumpDiagnostics();
            }
        }
    }

    // Public signatures exposing private types or public nested types of private owners emit INK-S0231, while non-externally-accessible members and transparent public aliases succeed.
    TEST(Stage3ModuleVisibilityTest, PublicSignatureLeakageChecksOwnerChainsAndAliases)
    {
        const std::pair<std::string, std::string> FailingCases[] = {
            {"public return exposes private struct", "struct Secret { var x: i32; }\npublic func leak() -> Secret { return Secret(x = 1); }\n"},
            {"public field exposes private struct", "struct Secret { var x: i32; }\npublic struct Exposed { public var s: Secret; }\n"},
            {"public alias exposes private struct", "struct Secret { var x: i32; }\npublic using Exposed = Secret;\n"},
            {"public func exposes public nested type inside private outer", "struct PrivOuter { public struct Inner { public var x: i32; } }\npublic func leak() -> PrivOuter.Inner { return PrivOuter.Inner(x = 1); }\n"},
            {"public func exposes private type through private transparent alias", "struct Secret { var x: i32; }\nusing HiddenAlias = Secret;\npublic func leak(p: *HiddenAlias) -> void {}\n"},
        };

        for (const auto& [Label, Source] : FailingCases)
        {
            SCOPED_TRACE(Label);
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.mod", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            const auto Diag = Harness.findUniqueDiagnostic(core::DiagnosticKind::SemaPrivateTypeInPublicSignature);
            ASSERT_TRUE(Diag.has_value()) << Diag.error();
            ASSERT_EQ((*Diag)->Related.size(), 1U);
            EXPECT_EQ((*Diag)->Related.front().Kind, core::DiagnosticRelatedKind::PreviousDeclaration);
        }

        // Public-marked members inside a private struct, private fields of a public struct, and private aliases to public types do not leak.
        const std::string ValidSrc = "struct Secret { var x: i32; }\n"
                                     "using PrivI32 = i32;\n"
                                     "struct PrivHost\n"
                                     "{\n"
                                     "    public var hiddenField: Secret;\n"
                                     "    public func helper(&const self) -> Secret { return self.hiddenField; }\n"
                                     "}\n"
                                     "public struct PubHost\n"
                                     "{\n"
                                     "    var internal: Secret;\n"
                                     "    public var value: PrivI32;\n"
                                     "}\n"
                                     "public func ok(v: PrivI32) -> PrivI32 { return v; }\n";
        SemaTestHarness ValidHarness;
        ASSERT_TRUE(ValidHarness.addSourceModule("app.ok", ValidSrc));
        EXPECT_TRUE(ValidHarness.compile().Succeeded) << ValidHarness.dumpDiagnostics();
    }

    // Module path resolution diagnoses unknown package roots (INK-S0102), case mismatches (INK-S0103), leaf penetration (INK-S0106), and unimported intermediate modules (INK-S0109).
    TEST(Stage3ModuleVisibilityTest, ModulePathAndUnimportedIntermediateDiagnostics)
    {
        // Unknown package root -> INK-S0102.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.main", "import foreign.util;\n"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnknownPackageRoot)) << Harness.dumpDiagnostics();
        }

        // Case mismatch against registered module -> INK-S0103.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.helper", "public func f() -> i32 { return 1; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.main", "import app.Helper;\n"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch)) << Harness.dumpDiagnostics();
        }

        // Penetrating beneath a leaf file module -> INK-S0106.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.leaf", "public func f() -> i32 { return 1; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.main", "import app.leaf.sub;\n"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaSubmoduleUnderLeafModule)) << Harness.dumpDiagnostics();
        }

        // Accessing an unimported intermediate module -> INK-S0109.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.a", "public func mid() -> i32 { return 1; }\n", "app", "a/mod.ink"));
            ASSERT_TRUE(Harness.addSourceModule("app.a.b", "public func deep() -> i32 { return 2; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.main", "import app.a.b;\nfunc f() -> i32 { return app.a.mid(); }\n"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnimportedSubmoduleAccess)) << Harness.dumpDiagnostics();
        }

        // Empty intermediate directory allows `from app.ns import child;` while rejecting `import app.ns;` (INK-S0111) and `from app.ns import *;` (INK-S0115).
        {
            SemaTestHarness OkHarness;
            ASSERT_TRUE(OkHarness.addSourceModule("app.ns.child", "public func answer() -> i32 { return 42; }\n"));
            ASSERT_TRUE(OkHarness.addSourceModule("app.main", "from app.ns import child;\npublic func run() -> i32 { return child.answer(); }\n"));
            EXPECT_TRUE(OkHarness.compile().Succeeded) << OkHarness.dumpDiagnostics();

            SemaTestHarness DirectFail;
            ASSERT_TRUE(DirectFail.addSourceModule("app.ns.child", "public func answer() -> i32 { return 42; }\n"));
            ASSERT_TRUE(DirectFail.addSourceModule("app.main", "import app.ns;\n"));
            EXPECT_FALSE(DirectFail.compile().Succeeded);
            EXPECT_TRUE(DirectFail.hasDiagnostic(core::DiagnosticKind::SemaModuleNotFound)) << DirectFail.dumpDiagnostics();

            SemaTestHarness WildcardFail;
            ASSERT_TRUE(WildcardFail.addSourceModule("app.ns.child", "public func answer() -> i32 { return 42; }\n"));
            ASSERT_TRUE(WildcardFail.addSourceModule("app.main", "from app.ns import *;\n"));
            EXPECT_FALSE(WildcardFail.compile().Succeeded);
            EXPECT_TRUE(WildcardFail.hasDiagnostic(core::DiagnosticKind::SemaWildcardImportNonModule)) << WildcardFail.dumpDiagnostics();
        }
    }

    // Disambiguation between a submodule and a private/public declaration in the parent follows basic-module-path, and leaf-module named imports ignore non-submodule paths.
    TEST(Stage3ModuleVisibilityTest, SubmoduleVsPrivateAndLeafDisambiguation)
    {
        // Private declaration named `item` in parent does not conflict with submodule `app.pkg.item`.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.pkg", "func item() -> i32 { return 1; }\n", "app", "pkg/mod.ink"));
            ASSERT_TRUE(Harness.addSourceModule("app.pkg.item", "public func ping() -> i32 { return 9; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.main", "from app.pkg import item;\npublic func run() -> i32 { return item.ping(); }\n"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }

        // Leaf module exporting `c` imports `c` cleanly via `from app.leaf import c;`.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.leaf", "public func c() -> i32 { return 5; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.main", "from app.leaf import c;\npublic func run() -> i32 { return c(); }\n"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }

        // Relative import in multi-segment std.core package cannot escape above std.core root (INK-S0107).
        {
            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "std.core";
            Opts.Mode = BootstrapMode::BuildingCore;
            SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
            ASSERT_TRUE(Harness.addSourceModule("std.core", "public func base() -> i32 { return 1; }\n", "std.core", "core/mod.ink"));
            ASSERT_TRUE(Harness.addSourceModule("std.core.util", "from . import base;\npublic func ok() -> i32 { return base(); }\n", "std.core"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();

            SemaSessionOptions BadOpts;
            BadOpts.CurrentPackageName = "std.core";
            BadOpts.Mode = BootstrapMode::BuildingCore;
            SemaTestHarness BadHarness(makeTestTarget(), std::move(BadOpts));
            ASSERT_TRUE(BadHarness.addSourceModule("std.core", "public func base() -> i32 { return 1; }\n", "std.core", "core/mod.ink"));
            ASSERT_TRUE(BadHarness.addSourceModule("std.core.util", "from .. import base;\n", "std.core"));
            EXPECT_FALSE(BadHarness.compile().Succeeded);
            EXPECT_TRUE(BadHarness.hasDiagnostic(core::DiagnosticKind::SemaRelativeImportEscapesPackage)) << BadHarness.dumpDiagnostics();
        }
    }

    // Core Prelude whitelist exposes only the 10 std.core Prelude items in Normal mode, maps Range and std.core.Range to the same declaration, and omits std.core in NoCore mode.
    TEST(Stage3ModuleVisibilityTest, CorePreludeWhitelistAndNoCoreBoundary)
    {
        auto RunWithMode = [](BootstrapMode Mode, std::string ConsumerSrc)
        {
            SemaSessionOptions Opts;
            Opts.CurrentPackageName = "app";
            Opts.Mode = Mode;
            SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
            bindTestBuiltins(*Harness.Session);
            const auto CoreMod = Harness.addSourceModule("std.core",
                                                         "public struct Range { public var start: i32; public var end: i32; }\n"
                                                         "public struct CharIterator { public var pos: i32; }\n"
                                                         "public func swap(a: &i32, b: &i32) -> void { const t = a; a = b; b = t; }\n",
                                                         "std.core", "core/mod.ink");
            const auto CoreUtil = Harness.addSourceModule("std.core.util", "public func helper() -> i32 { return 11; }\n", "std.core");
            EXPECT_TRUE(CoreMod.has_value() && CoreUtil.has_value());
            // Compile std.core modules as pre-registered dependencies, then bind WellKnownItems.
            const auto AppMod = Harness.addSourceModule("app", std::move(ConsumerSrc), "app", "app.ink");
            EXPECT_TRUE(AppMod.has_value());
            Harness.Session->setCoreModules({*CoreMod, *CoreUtil});
            // Preregister Range & swap into WellKnownItems after setting up root scopes? No: bind via pre-compiled core or direct lookup.
            // Compile core first in the same session, bind WellKnownItems, then compile app!
            SemaDriver CoreDriver(*Harness.Session);
            const std::vector<ModuleId> CoreIds = {*CoreMod, *CoreUtil};
            const auto CoreOut = CoreDriver.compilePackage(CoreIds);
            EXPECT_TRUE(CoreOut.Succeeded) << Harness.dumpDiagnostics();
            const auto RangeDef = Harness.findDecl(*CoreMod, "Range");
            const auto SwapDef = Harness.findDecl(*CoreMod, "swap");
            EXPECT_TRUE(RangeDef.has_value() && SwapDef.has_value());
            if (RangeDef)
            {
                EXPECT_TRUE(Harness.Session->wellKnownItems().bind(WellKnownItemKind::RangeType, *RangeDef));
            }
            if (SwapDef)
            {
                EXPECT_TRUE(Harness.Session->wellKnownItems().bind(WellKnownItemKind::SwapFunc, *SwapDef));
            }
            SemaDriver AppDriver(*Harness.Session);
            const std::vector<ModuleId> AppIds = {*AppMod};
            const auto AppOut = AppDriver.compilePackage(AppIds);
            return std::pair{AppOut.Succeeded, Harness.Collector.diagnostics()};
        };

        // Normal mode: Range and std.core.Range refer to the exact same type, swap is in Prelude, std.core.CharIterator works explicitly.
        {
            const auto [Ok, Diags] = RunWithMode(BootstrapMode::Normal,
                                                 "public func useCore() -> i32\n"
                                                 "{\n"
                                                 "    const r1: Range = Range(start = 1, end = 5);\n"
                                                 "    const r2: std.core.Range = r1;\n"
                                                 "    var a: i32 = r2.start;\n"
                                                 "    var b: i32 = r2.end;\n"
                                                 "    swap(a, b);\n"
                                                 "    const it: std.core.CharIterator = std.core.CharIterator(pos = 0);\n"
                                                 "    return a - b + it.pos + std.core.util.helper();\n"
                                                 "}\n");
            EXPECT_TRUE(Ok);
            EXPECT_TRUE(Diags.empty());
        }

        // Normal mode: non-Prelude CharIterator is NOT exposed unqualified.
        {
            const auto [Ok, Diags] = RunWithMode(BootstrapMode::Normal, "func bad() -> CharIterator { return CharIterator(pos = 0); }\n");
            EXPECT_FALSE(Ok);
            ASSERT_FALSE(Diags.empty());
            ink::test::expectDiagnostic(Diags.front(), core::DiagnosticKind::SemaUndefinedSymbol);
        }

        // NoCore mode: Range is NOT exposed unqualified in Prelude.
        {
            const auto [Ok, Diags] = RunWithMode(BootstrapMode::NoCore, "func bad() -> Range { return Range(start = 0, end = 1); }\n");
            EXPECT_FALSE(Ok);
            ASSERT_FALSE(Diags.empty());
            ink::test::expectDiagnostic(Diags.front(), core::DiagnosticKind::SemaUndefinedSymbol);
        }

        // Hard-reserved top-level name conflict (std as alias or declaration) -> INK-S0212.
        {
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.lib", "public func f() -> i32 { return 1; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.main", "import app.lib as std;\n"));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaHardReservedTopLevelName)) << Harness.dumpDiagnostics();
        }
    }
} // namespace ink::sema::test
