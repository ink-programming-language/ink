#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/sema/expand/attribute_resolver.h"

namespace ink::sema::test
{
    // Missing intermediate components cannot be skipped even if the leaf names a primitive or a registered constructor.
    TEST(SemaBindingRulesTest, ReportsFirstMissingBuiltinPathSegment)
    {
        constexpr const char* Cases[] = {
            "func f(x: std.builtin.Missing.i32) -> void {}",
            "func f(x: std.builtin.Missing.slice[i32]) -> void {}",
            "using T = std.builtin.Missing.Second.i32;",
            "import std.builtin as B; func f(x: B.Missing.i32) -> void {}",
        };
        for (const auto* Source : Cases)
        {
            SCOPED_TRACE(Source);
            SemaTestHarness Harness;
            bindTestBuiltins(*Harness.Session);
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol), 1U) << Harness.dumpDiagnostics();
            for (const auto& Diag : Harness.Collector.diagnostics())
            {
                if (Diag.Kind == core::DiagnosticKind::SemaUndefinedSymbol)
                {
                    EXPECT_EQ(core::sourceTextInRange(Source, Diag.Span), "Missing");
                }
            }
        }
    }

    // Multiple standard modules share the implicit std root and repeated aliases of one entity are harmless.
    TEST(SemaBindingRulesTest, MergesPreludeAndExplicitImports)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("std.lib", "public using Number = i32;", "std"));
        ASSERT_TRUE(Harness.addSourceModule("app", "import std.lib; import std.lib as L; import std.lib as L; func f(x: L.Number, y: std.lib.Number) -> std.builtin.i32 { return x + y; }"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Module paths, module aliases and imported values conflict in either order, even with no referencing expression.
    TEST(SemaBindingRulesTest, RejectsConflictingTopLevelBindings)
    {
        constexpr const char* Cases[] = {
            "import app.lib as m; func m() -> void {}",
            "import app.lib; using app = i32;",
            "import app.lib as app; import app.lib;",
            "import app.lib; import app.lib as app;",
            "import app.lib as m; from app.lib import value as m;",
            "from app.lib import value as m; import app.lib as m;",
        };
        for (const auto* Source : Cases)
        {
            SCOPED_TRACE(Source);
            SemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.lib", "public func value() -> i32 { return 1; }"));
            ASSERT_TRUE(Harness.addSourceModule("app.main", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaDuplicateDeclaration), 1U) << Harness.dumpDiagnostics();
        }
    }

    // An import alias cannot claim a reserved name even when the entity itself is provided by std.builtin.
    TEST(SemaBindingRulesTest, RejectsHardReservedImportAliases)
    {
        constexpr const char* Cases[] = {
            "import std.builtin as i32;",
            "import std.builtin as std;",
            "from std.builtin import test as abi;",
        };
        for (const auto* Source : Cases)
        {
            SCOPED_TRACE(Source);
            SemaTestHarness Harness;
            bindTestBuiltins(*Harness.Session);
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaHardReservedTopLevelName)) << Harness.dumpDiagnostics();
        }
    }

    // Both module and symbol aliases must identify test functions before their names or signatures are registered.
    TEST(SemaBindingRulesTest, ResolvesTestAliasesBeforePreregistration)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        const auto App = Harness.addSourceModule("app", R"ink(
import std.builtin as B;
from std.builtin import test as Case;
#[B.test] func viaModule(x: Missing) -> void {}
#[Case] func viaItem() -> void { missing(); }
func visible() -> void {}
)ink");
        ASSERT_TRUE(App);
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.findDecl(*App, "viaModule"));
        EXPECT_FALSE(Harness.findDecl(*App, "viaItem"));
        EXPECT_TRUE(Harness.findDecl(*App, "visible"));
    }

    // Test selection must retain aliased tests and validate their bodies when compiling the unit-test variant.
    TEST(SemaBindingRulesTest, KeepsAliasedTestsInUnitTestBuild)
    {
        SemaSessionOptions Options;
        Options.IsUnitTestBuild = true;
        SemaTestHarness Harness(makeTestTarget(), Options);
        bindTestBuiltins(*Harness.Session);
        const auto App = Harness.addSourceModule("app", "import std.builtin as B; #[B.test] func run() -> void { missing(); }");
        ASSERT_TRUE(App);
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.findDecl(*App, "run"));
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUndefinedSymbol)) << Harness.dumpDiagnostics();
    }

    // Recognized protocol spellings require methods, including in bodyless declarations and local bindings.
    TEST(SemaBindingRulesTest, RejectsProtocolNamesOnNonMethods)
    {
        constexpr const char* Cases[] = {
            "func __add__() -> void {}",
            "using __iadd__ = i32;",
            "func f(__deref__: i32) -> void {}",
            "#[linkImport] func f(__list_push__: i32) -> void;",
            "func f() -> void { var __map_finish__: i32 = 1; }",
            "import std.builtin as __iter__;",
        };
        for (const auto* Source : Cases)
        {
            SCOPED_TRACE(Source);
            SemaTestHarness Harness;
            bindTestBuiltins(*Harness.Session);
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaProtocolSignatureInvalid), 1U) << Harness.dumpDiagnostics();
            EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnknownReservedDunderName));
        }
    }

    // Four underscores remain ordinary, while five underscores and invented protocols are reserved in local scopes.
    TEST(SemaBindingRulesTest, DistinguishesOrdinaryAndUnknownProtocolNames)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", "func good(____: i32) -> i32 { return ____; } func f() -> void { var _____: i32 = 1; var __unknown__: i32 = 2; }"));
        ASSERT_TRUE(Harness.ParsedUnits.back().Succeeded) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaUnknownReservedDunderName), 2U) << Harness.dumpDiagnostics();
    }

    // The core export table classifies ranges and helpers explicitly and excludes unrelated identities.
    TEST(SemaBindingRulesTest, CoreExportShapesAreExplicit)
    {
        SemaTestHarness Harness;
        const auto Core = Harness.addSourceModule("std.core", "", "std");
        ASSERT_TRUE(Core);
        auto& Items = Harness.Session->wellKnownItems();
        for (const auto& Export : CorePreludeExports)
        {
            SemDeclHeader Header;
            Header.Kind = Export.DeclKind;
            Header.Visibility = frontend::ast::VisibilityKind::Public;
            ASSERT_TRUE(Items.bind(Export.Kind, Harness.Session->allocateDefId(*Core, std::move(Header))));
        }
        const std::array Modules = {*Core};
        EXPECT_TRUE(Items.verifyCoreModuleBindings(*Harness.Session, Modules));
        EXPECT_FALSE(WellKnownItems::isCorePreludeExport(WellKnownItemKind::ReadFileFunc));
        auto* Range = Harness.Session->getMutableDeclHeader(Items.require(WellKnownItemKind::RangeFullType));
        ASSERT_NE(Range, nullptr);
        EXPECT_EQ(Range->Kind, SemDeclKind::Struct);
        Range->Kind = SemDeclKind::Function;
        EXPECT_FALSE(Items.verifyCoreModuleBindings(*Harness.Session, Modules));
    }

    // Special forms resolve by semantic identity through qualified paths and import aliases while respecting local shadowing, and reject pack expansions.
    TEST(SemaBindingRulesTest, RecognizesQualifiedAndAliasedSpecialFormsAndRejectsPackExpansion)
    {
        SemaTestHarness Valid;
        bindTestBuiltins(*Valid.Session);
        ASSERT_TRUE(Valid.addSourceModule("app", R"ink(
import std.builtin as B;
from std.builtin import move as mv;
public func run(x: i32) -> i32
{
    var a: i32 = std.builtin.cast[i32](x);
    var b: i32 = B.move(a);
    return mv(b);
}
)ink"));
        EXPECT_TRUE(Valid.compile().Succeeded) << Valid.dumpDiagnostics();

        SemaTestHarness Shadowed;
        bindTestBuiltins(*Shadowed.Session);
        ASSERT_TRUE(Shadowed.addSourceModule("app", R"ink(
from std.builtin import move as mv;
public func run(x: i32) -> i32
{
    const mv: i32 = 1;
    return mv(x);
}
)ink"));
        EXPECT_FALSE(Shadowed.compile().Succeeded);
        EXPECT_TRUE(Shadowed.hasDiagnostic(core::DiagnosticKind::SemaExprNotCallableIndexableOrDeref)) << Shadowed.dumpDiagnostics();

        SemaTestHarness PackBad;
        bindTestBuiltins(*PackBad.Session);
        ASSERT_TRUE(PackBad.addSourceModule("app", "func take(x: i32) -> void {}\nfunc run(x: i32) -> void { take(x...); }\n"));
        EXPECT_FALSE(PackBad.compile().Succeeded);
        EXPECT_TRUE(PackBad.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedSyntax)) << PackBad.dumpDiagnostics();
    }

    // The #[tag(...)] attribute accepts only a single positional integer type argument and rejects named arguments.
    TEST(SemaBindingRulesTest, RejectsNamedArgumentOnTagAttribute)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app", "#[tag(type = i32)] enum Color { case Red; }\n"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaBuiltinAttrInvalidArgOrConflict)) << Harness.dumpDiagnostics();
    }
} // namespace ink::sema::test
