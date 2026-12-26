#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/module_interface.h"

namespace ink::sema::test
{
    namespace
    {
        // A metadata directory that only introduces a namespace. The binder must reject
        // a wildcard before requesting any declarations from it.
        class NamespaceOnlyProvider final : public ModuleInterface
        {
            public:
                ModuleId moduleId() const noexcept override
                {
                    return ModuleId{0U};
                }

                std::string_view packageName() const noexcept override
                {
                    return "dep";
                }

                std::string_view canonicalPath() const noexcept override
                {
                    return "dep";
                }

                bool isConcreteModule() const noexcept override
                {
                    return false;
                }

                bool isDirectoryModule() const noexcept override
                {
                    return true;
                }

                bool isLoadedFromMetadata() const noexcept override
                {
                    return true;
                }

#define INK_NAMESPACE_QUERY(Result, Method, Parameters)                          \
    std::expected<Result, ModuleLoadError> Method Parameters override            \
    {                                                                            \
        ADD_FAILURE() << "unexpected access to a namespace through " << #Method; \
        return std::unexpected(ModuleLoadError{});                               \
    }
                INK_NAMESPACE_QUERY(std::vector<hir::DefId>, lookupExportedDecls, (core::Name))
                INK_NAMESPACE_QUERY(ModuleRootLookupResult, lookupInModuleRootScope, (core::Name))
                INK_NAMESPACE_QUERY(std::vector<hir::DefId>, allExportedDecls, ())
                INK_NAMESPACE_QUERY(HiddenDeclPresence, probeHiddenDeclPresence, (core::Name))
                INK_NAMESPACE_QUERY(std::optional<ModuleId>, probeChildModule, (core::Name))
                INK_NAMESPACE_QUERY(std::vector<hir::DefId>, ownedPublicExtensions, ())
                INK_NAMESPACE_QUERY(std::vector<ModuleImportEdgeSummary>, moduleImportEdges, ())
                INK_NAMESPACE_QUERY(std::optional<GlobalAllocatorRef>, globalAllocator, ())
                INK_NAMESPACE_QUERY(std::vector<hir::HirInitHookEntry>, startupInitHooks, ())
                INK_NAMESPACE_QUERY(const SemDeclHeader*, loadDeclHeader, (hir::DefId))
                INK_NAMESPACE_QUERY(const InstantiatedDeclAttrs*, loadInstantiatedAttrs, (hir::DefId, const hir::MonomorphKey*))
                INK_NAMESPACE_QUERY(const SemFunctionDetail*, loadFunctionDetail, (hir::DefId, const hir::MonomorphKey*))
                INK_NAMESPACE_QUERY(const SemVarDetail*, loadVarDetail, (hir::DefId, const hir::MonomorphKey*))
                INK_NAMESPACE_QUERY(const SemTypeAliasDetail*, loadTypeAliasDetail, (hir::DefId, const hir::MonomorphKey*))
                INK_NAMESPACE_QUERY(const SemEnumVariantDetail*, loadEnumVariantDetail, (hir::DefId, const hir::MonomorphKey*))
                INK_NAMESPACE_QUERY(const hir::NominalTypeInfo*, loadNominalTypeInfo, (hir::TypeId))
                INK_NAMESPACE_QUERY(const hir::TypeLayout*, loadTypeLayout, (hir::TypeId))
                INK_NAMESPACE_QUERY(const hir::VTableLayout*, loadClassVTable, (hir::TypeId))
                INK_NAMESPACE_QUERY(const hir::InterfaceTableLayout*, loadInterfaceTable, (hir::TypeId, hir::TypeId))
                INK_NAMESPACE_QUERY(const ValidatedExtend*, loadExtendDetail, (hir::DefId))
                INK_NAMESPACE_QUERY(const ExpandedContainer*, loadDeclShape, (hir::DefId, const hir::MonomorphKey*))
                INK_NAMESPACE_QUERY(const TemplateSkeleton*, loadTemplateSkeleton, (hir::DefId))
                INK_NAMESPACE_QUERY(const hir::HirFuncBody*, loadEvaluatableBody, (const BodyLookupKey&))
                INK_NAMESPACE_QUERY(std::optional<hir::ConstValId>, loadMaterializedGlobalInit, (hir::DefId, const hir::MonomorphKey*))
                INK_NAMESPACE_QUERY(std::optional<hir::ConstValId>, loadComptimeConstVal, (hir::DefId, const hir::MonomorphKey*))
                INK_NAMESPACE_QUERY(const AttributeDef*, loadAttributeDef, (hir::DefId))
                INK_NAMESPACE_QUERY(const DecoratorDef*, loadDecoratorDef, (hir::DefId))
                INK_NAMESPACE_QUERY(bool, hydrateWellKnownItems, (WellKnownItems&))
#undef INK_NAMESPACE_QUERY
        };
    } // namespace

    // A directory module exporting the same name as its child makes a selective import ambiguous.
    TEST(SemaImportDiagnosticTest, SubmoduleAndDeclarationConflict)
    {
        SemaTestHarness Harness;
        const auto Source = Harness.Sources.tryAddSource("lib/mod.ink", "public func child() -> i32 { return 1; }");
        ASSERT_TRUE(Source);
        const auto Tokens = frontend::tokenizer::tokenizeSource(Harness.Frontend, *Source);
        frontend::preprocessor::PreprocessorStandardOptions Options;
        Options.Target = Harness.Target;
        const auto Environment = frontend::preprocessor::PreprocessorEnvironment::createStandard(Options);
        ASSERT_TRUE(Environment);
        const auto Preprocessed = frontend::preprocessor::preprocess(Harness.Frontend, Tokens, *Environment);
        auto Unit = frontend::parser::parse(Harness.Frontend, Preprocessed);
        ASSERT_TRUE(Unit.Succeeded);
        const auto Directory = Harness.Session->registerSourceModule("app", "app.lib", "lib/mod.ink", true, *Source, Unit.Root);
        ASSERT_TRUE(Directory);
        Harness.PackageModules.push_back(*Directory);
        Harness.ParsedUnits.push_back(std::move(Unit));
        ASSERT_TRUE(Harness.addSourceModule("app.lib.child", "public func f() -> i32 { return 1; }"));
        ASSERT_TRUE(Harness.addSourceModule("app.main", "from app.lib import child;"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaFromImportSubmoduleDeclConflict)) << Harness.dumpDiagnostics();
    }

    // Selectively importing a hidden initialization hook reports the hook-specific error instead of private access.
    TEST(SemaImportDiagnosticTest, RejectsInitHookImport)
    {
        SemaTestHarness Harness;
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app.lib", "#[init] func boot() -> void {}"));
        ASSERT_TRUE(Harness.addSourceModule("app.main", "from app.lib import boot;"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaImportInitHookForbidden)) << Harness.dumpDiagnostics();
    }

    // A wildcard requires a concrete module even if the imported namespace resolves to metadata.
    TEST(SemaImportDiagnosticTest, WildcardRequiresConcreteModule)
    {
        SemaTestHarness Harness;
        const auto Namespace = Harness.Session->attachMetadataModule(std::make_unique<NamespaceOnlyProvider>());
        ASSERT_TRUE(Namespace);
        ASSERT_EQ(Namespace->Index, 0U);
        const auto Importer = Harness.addSourceModule("app.main", "from dep import *;");
        ASSERT_TRUE(Importer);
        const auto& Unit = Harness.ParsedUnits.back();
        ASSERT_TRUE(Unit.Succeeded);
        ModulePathResolver Resolver(*Harness.Session);
        ImportBinder Binder(*Harness.Session, Resolver);
        ASSERT_TRUE(Binder.collectModuleImports(*Importer, Unit.Root->Items));
        EXPECT_FALSE(Binder.bindModuleImports(*Importer, Unit.Root->Items));
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaWildcardImportNonModule)) << Harness.dumpDiagnostics();
    }

    // Wildcard import from a concrete source module exposes its public top-level declarations.
    TEST(SemaImportDiagnosticTest, WildcardImportBindsConcreteSourceModuleExports)
    {
        SemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.lib", "public func answer() -> i32 { return 42; }\nfunc hidden() -> i32 { return 0; }\n"));
        ASSERT_TRUE(Harness.addSourceModule("app.main", "from app.lib import *;\npublic func run() -> i32 { return answer(); }\n"));
        EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
    }

    // Cross-package dependency cycles are rejected during Phase 0 driver initialization.
    TEST(SemaImportDiagnosticTest, RejectsCrossPackageDependencyCycle)
    {
        SemaTestHarness Harness;
        const auto ModA = Harness.addSourceModule("pkg_a.entry", "import pkg_b.entry;\npublic func a() -> i32 { return 1; }\n", "pkg_a");
        const auto ModB = Harness.addSourceModule("pkg_b.entry", "import pkg_a.entry;\npublic func b() -> i32 { return 2; }\n", "pkg_b");
        ASSERT_TRUE(ModA.has_value() && ModB.has_value());
        Harness.Session->moduleGraph().addDependency(*ModA, ModuleDepEdge{*ModB, ModuleDepKind::ExplicitImport, {}, {}});
        Harness.Session->moduleGraph().addDependency(*ModB, ModuleDepEdge{*ModA, ModuleDepKind::ExplicitImport, {}, {}});
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaCrossPackageCycle)) << Harness.dumpDiagnostics();
    }

    // Importing an #[init] hook across a same-SCC module cycle must still be rejected with INK-S0114 regardless of registration order or visibility.
    TEST(SemaImportDiagnosticTest, RejectsSameSccInitHookImportRegardlessOfOrder)
    {
        for (const bool Reverse : {false, true})
        {
            for (const bool IsPublic : {false, true})
            {
                SemaTestHarness Harness;
                bindTestBuiltins(*Harness.Session);
                const std::string ModASrc = "import app.b;\nfrom app.b import boot;\n";
                const std::string ModBSrc = std::string("import app.a;\n#[init] ") + (IsPublic ? "public " : "") + "func boot() -> void {}\n";
                ASSERT_TRUE(Harness.addSourceModule(Reverse ? "app.b" : "app.a", Reverse ? ModBSrc : ModASrc));
                ASSERT_TRUE(Harness.addSourceModule(Reverse ? "app.a" : "app.b", Reverse ? ModASrc : ModBSrc));
                EXPECT_FALSE(Harness.compile().Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaImportInitHookForbidden)) << Harness.dumpDiagnostics();
            }
        }
    }

    // Qualified path ambiguity between a submodule and an exported declaration emits INK-S0112, and a recorded module load failure suppresses spurious INK-S0230.
    TEST(SemaImportDiagnosticTest, QualifiedPathAmbiguityAndLoadFailureVisibility)
    {
        SemaTestHarness Harness;
        const auto Source = Harness.Sources.tryAddSource("lib/mod.ink", "public func child() -> i32 { return 1; }");
        ASSERT_TRUE(Source);
        const auto Tokens = frontend::tokenizer::tokenizeSource(Harness.Frontend, *Source);
        frontend::preprocessor::PreprocessorStandardOptions Options;
        Options.Target = Harness.Target;
        const auto Environment = frontend::preprocessor::PreprocessorEnvironment::createStandard(Options);
        ASSERT_TRUE(Environment);
        const auto Preprocessed = frontend::preprocessor::preprocess(Harness.Frontend, Tokens, *Environment);
        auto Unit = frontend::parser::parse(Harness.Frontend, Preprocessed);
        ASSERT_TRUE(Unit.Succeeded);
        const auto Directory = Harness.Session->registerSourceModule("app", "app.lib", "lib/mod.ink", true, *Source, Unit.Root);
        ASSERT_TRUE(Directory);
        Harness.PackageModules.push_back(*Directory);
        Harness.ParsedUnits.push_back(std::move(Unit));
        ASSERT_TRUE(Harness.addSourceModule("app.lib.child", "public func f() -> i32 { return 1; }"));
        ASSERT_TRUE(Harness.addSourceModule("app.main", "import app.lib;\nimport app.lib.child;\nfunc run() -> i32 { return app.lib.child(); }\n"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaImportAmbiguousModuleOrSymbol)) << Harness.dumpDiagnostics();

        // Recording a module load failure prevents VisibilityChecker from emitting a spurious private-access diagnostic.
        SemaTestHarness LoadErrHarness;
        const auto ModA = LoadErrHarness.addSourceModule("app.a", "func hidden() -> void {}\n");
        const auto ModB = LoadErrHarness.addSourceModule("app.b", "func caller() -> void {}\n");
        ASSERT_TRUE(ModA && ModB);
        ASSERT_TRUE(LoadErrHarness.compile().Succeeded) << LoadErrHarness.dumpDiagnostics();
        const auto HiddenDef = LoadErrHarness.findDecl(*ModA, "hidden");
        ASSERT_TRUE(HiddenDef.has_value());
        LoadErrHarness.Session->recordModuleLoadFailure(ModuleLoadError{ModuleLoadErrorKind::ContainerCorrupted, "simulated metadata failure", {}, {}});
        VisibilityChecker Vis(*LoadErrHarness.Session);
        VisibilityAccessContext Access;
        Access.FromModule = *ModB;
        EXPECT_FALSE(Vis.checkAccessOrDiagnose(*HiddenDef, Access, {}, {}));
        EXPECT_FALSE(LoadErrHarness.hasDiagnostic(core::DiagnosticKind::SemaPrivateAccessViolation));
    }

    // Verify SemaSession::unwrapModuleLoad preserves the first recorded ModuleLoadError and SemaDiagEmitter unwraps or emits expected diagnostics.
    TEST(SemaImportDiagnosticTest, SessionUnwrapHelpersRecordFirstLoadFailureAndEmitDiagnostics)
    {
        SemaTestHarness Harness;
        const auto OkVal = Harness.Session->unwrapModuleLoad(std::expected<int, ModuleLoadError>(17));
        ASSERT_TRUE(OkVal.has_value());
        EXPECT_EQ(*OkVal, 17);
        const auto NoAllocator = Harness.Session->unwrapModuleLoad(std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError>(std::nullopt));
        ASSERT_TRUE(NoAllocator.has_value());
        EXPECT_FALSE(NoAllocator->has_value());
        EXPECT_EQ(Harness.Session->firstModuleLoadFailure(), nullptr);

        const auto FirstFail = Harness.Session->unwrapModuleLoad(std::expected<int, ModuleLoadError>(std::unexpected(ModuleLoadError{ModuleLoadErrorKind::Io, "first read failure", "a.inkmeta", {}})));
        EXPECT_FALSE(FirstFail.has_value());
        const auto SecondFail = Harness.Session->unwrapModuleLoad(std::expected<int, ModuleLoadError>(std::unexpected(ModuleLoadError{ModuleLoadErrorKind::ContainerCorrupted, "second failure", "b.inkmeta", {}})));
        EXPECT_FALSE(SecondFail.has_value());
        ASSERT_NE(Harness.Session->firstModuleLoadFailure(), nullptr);
        EXPECT_EQ(Harness.Session->firstModuleLoadFailure()->Kind, ModuleLoadErrorKind::Io);
        EXPECT_EQ(Harness.Session->firstModuleLoadFailure()->Message, "first read failure");
        EXPECT_EQ(Harness.Session->firstModuleLoadFailure()->ArtifactPath, "a.inkmeta");

        const auto DiagOk = Harness.Session->diagEmitter().unwrapOrEmitError(std::expected<int, core::Diagnostic>(23));
        ASSERT_TRUE(DiagOk.has_value());
        EXPECT_EQ(*DiagOk, 23);
        EXPECT_TRUE(Harness.Session->diagEmitter().checkOrEmitError(std::expected<void, core::Diagnostic>{}));

        const auto DiagFail = Harness.Session->diagEmitter().unwrapOrEmitError(std::expected<int, core::Diagnostic>(std::unexpected(core::makeDiagnostic<core::DiagnosticKind::SemaModuleNotFound>({}, "missing.mod"))));
        EXPECT_FALSE(DiagFail.has_value());
        EXPECT_FALSE(Harness.Session->diagEmitter().checkOrEmitError(std::expected<void, core::Diagnostic>(std::unexpected(core::makeDiagnostic<core::DiagnosticKind::SemaSelfModuleImport>({}, "self.mod")))));
        Harness.Session->diagEmitter().finishRequest(false);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaModuleNotFound));
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaSelfModuleImport));
    }
} // namespace ink::sema::test
