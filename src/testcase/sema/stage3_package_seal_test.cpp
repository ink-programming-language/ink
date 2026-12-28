#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"

#include <string>
#include <vector>

namespace ink::sema::test
{
    namespace
    {
        const char* ValidAllocatorStructDecl = R"ink(
public struct DummyAlloc
{
    #[mutable] public var count: i32;
    public func alloc(&const self, size: usize, align: usize) -> *u8
    {
        self.count += 1;
        return nullptr;
    }
    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void
    {
        self.count -= 1;
    }
}
)ink";
    } // namespace

    // mem-new-delete / arch-sema-emission: #[globalAllocator] enforces mount target (INK-S0321), const non-import storage (INK-S0961), uniqueness across modules and dependencies (INK-S0960), static init (INK-S0966), and original primary-definition method signatures (INK-S0961).
    TEST(Stage3PackageSealTest, GlobalAllocatorChecksMountUniquenessInitAndMethods)
    {
        // Local variable attributes are rejected before semantic checking.
        {
            BuiltinSemaTestHarness Invalid;
            EXPECT_FALSE(Invalid.addSourceModule("app.mod", "func f() -> void { #[globalAllocator] const x: i32 = 1; }"));
            EXPECT_TRUE(Invalid.hasDiagnostic(core::DiagnosticKind::ParserInvalidModifier)) << Invalid.dumpDiagnostics();
        }
        // Wrong mount targets -> INK-S0321.
        for (const std::string& Source : {
                 std::string("#[globalAllocator]\nfunc f() -> void {}\n"),
                 std::string("struct S { #[globalAllocator] static const x: i32 = 1; }\n"),
             })
        {
            SCOPED_TRACE(Source);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.mod", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaAttributeTargetOrScopeMismatch)) << Harness.dumpDiagnostics();
        }

        // Mutable var, comptime const, and linkImport -> INK-S0961.
        for (const std::string& Decl : {
                 std::string("#[globalAllocator] var A: DummyAlloc = DummyAlloc(count = 0);\n"),
                 std::string("#[globalAllocator] comptime const A: DummyAlloc = DummyAlloc(count = 0);\n"),
                 std::string("#[globalAllocator] #[abi(\"C\")] #[linkImport(\"ext_alloc\")] const A: DummyAlloc;\n"),
             })
        {
            SCOPED_TRACE(Decl);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.mod", std::string(ValidAllocatorStructDecl) + Decl));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidGlobalAllocator)) << Harness.dumpDiagnostics();
        }

        // Dynamic runtime initializer -> INK-S0966.
        {
            const std::string Source = std::string(ValidAllocatorStructDecl) +
                                       "func makeAlloc() -> DummyAlloc { return DummyAlloc(count = 1); }\n"
                                       "#[globalAllocator] const A: DummyAlloc = makeAlloc();\n";
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.mod", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaGlobalAllocatorNotStaticInit)) << Harness.dumpDiagnostics();
        }

        // Multiple #[globalAllocator] across modules (both orders) -> INK-S0960.
        for (const bool Reverse : {false, true})
        {
            SCOPED_TRACE(Reverse ? "reversed" : "forward");
            BuiltinSemaTestHarness Harness;
            const std::string ModA = std::string(ValidAllocatorStructDecl) + "#[globalAllocator] const A1: DummyAlloc = DummyAlloc(count = 0);\n";
            const std::string ModB = "import app.a;\n#[globalAllocator] const A2: app.a.DummyAlloc = app.a.DummyAlloc(count = 0);\n";
            if (!Reverse)
            {
                ASSERT_TRUE(Harness.addSourceModule("app.a", ModA));
                ASSERT_TRUE(Harness.addSourceModule("app.b", ModB));
            }
            else
            {
                ASSERT_TRUE(Harness.addSourceModule("app.b", ModB));
                ASSERT_TRUE(Harness.addSourceModule("app.a", ModA));
            }
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMultipleGlobalAllocators)) << Harness.dumpDiagnostics();
        }

        // Invalid host types and invalid original method signatures -> INK-S0961.
        const std::pair<const char*, const char*> InvalidMethodCases[] = {
            {"primitive host", "#[globalAllocator] const A: i32 = 0;\n"},
            {"missing free", "struct S { public func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; } }\n#[globalAllocator] const A: S = S();\n"},
            {"private alloc", "struct S { func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; } public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {} }\n#[globalAllocator] const A: S = S();\n"},
            {"mutable self receiver", "struct S { public func alloc(&self, size: usize, align: usize) -> *u8 { return nullptr; } public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {} }\n#[globalAllocator] const A: S = S();\n"},
            {"extra defaulted param", "struct S { public func alloc(&const self, size: usize, align: usize, extra: i32 = 0) -> *u8 { return nullptr; } public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {} }\n#[globalAllocator] const A: S = S();\n"},
            {"noreturn free", "struct S { public func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; } #[noreturn] public func free(&const self, ptr: *u8, size: usize, align: usize) -> void { while (true) {} } }\n#[globalAllocator] const A: S = S();\n"},
            {"wrong alloc return", "struct S { public func alloc(&const self, size: usize, align: usize) -> *const u8 { return nullptr; } public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {} }\n#[globalAllocator] const A: S = S();\n"},
        };
        for (const auto& [Label, Source] : InvalidMethodCases)
        {
            SCOPED_TRACE(Label);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.bad", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInvalidGlobalAllocator)) << Harness.dumpDiagnostics();
        }

        // Valid struct, enum, and union allocators succeed and enqueue allocator global + both methods in reachability.
        const std::pair<const char*, const char*> ValidHostCases[] = {
            {"struct host", "struct S { #[mutable] var n: i32; public func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; } public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {} }\n#[globalAllocator] const A: S = S(n = 0);\n"},
            {"enum host", "enum E { case Default; public func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; } public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {} }\n#[globalAllocator] const A: E = E.Default;\n"},
            {"union host", "union U { var raw: i32; public func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; } public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {} }\n#[globalAllocator] const A: U = U(raw = 0);\n"},
        };
        for (const auto& [Label, Source] : ValidHostCases)
        {
            SCOPED_TRACE(Label);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.ok", Source));
            const auto Out = Harness.compile();
            ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
            ASSERT_TRUE(Out.Reachability != nullptr);
            const auto Alloc = Out.Reachability->globalAllocator();
            ASSERT_TRUE(Alloc.has_value());
            EXPECT_TRUE(Alloc->DefinedInCurrentPackage);
            EXPECT_TRUE(Alloc->DeclDef.valid());
            EXPECT_TRUE(Alloc->AllocMethod.valid());
            EXPECT_TRUE(Alloc->FreeMethod.valid());
            bool FoundDecl = false;
            bool FoundAlloc = false;
            bool FoundFree = false;
            for (const auto& Plan : Out.Reachability->symbolPlans())
            {
                FoundDecl |= Plan.Def == Alloc->DeclDef && Plan.EmitRuntimeMachineCode;
                FoundAlloc |= Plan.Def == Alloc->AllocMethod.MethodDef && Plan.EmitRuntimeMachineCode;
                FoundFree |= Plan.Def == Alloc->FreeMethod.MethodDef && Plan.EmitRuntimeMachineCode;
            }
            EXPECT_TRUE(FoundDecl);
            EXPECT_TRUE(FoundAlloc);
            EXPECT_TRUE(FoundFree);
        }

        // Downstream package observing a dependency's #[globalAllocator] gets DefinedInCurrentPackage == false, and defining a second one reports INK-S0960.
        {
            class DependencyAllocatorModule final : public ModuleInterface
            {
                public:
                    explicit DependencyAllocatorModule(ModuleId Id)
                        : Id(Id)
                    {
                    }

                    ModuleId moduleId() const noexcept override
                    {
                        return Id;
                    }

                    std::string_view canonicalPath() const noexcept override
                    {
                        return "dep";
                    }

                    std::string_view packageName() const noexcept override
                    {
                        return "dep";
                    }

                    bool isConcreteModule() const noexcept override
                    {
                        return true;
                    }

                    bool isDirectoryModule() const noexcept override
                    {
                        return false;
                    }

                    bool isLoadedFromMetadata() const noexcept override
                    {
                        return true;
                    }

                    std::expected<std::vector<hir::DefId>, ModuleLoadError> lookupExportedDecls(core::Name) override
                    {
                        return std::vector<hir::DefId>{};
                    }

                    std::expected<std::vector<hir::HirInitHookEntry>, ModuleLoadError> startupInitHooks() override
                    {
                        return std::vector<hir::HirInitHookEntry>{};
                    }

                    std::expected<ModuleRootLookupResult, ModuleLoadError> lookupInModuleRootScope(core::Name, ModuleRootLookupMode) override
                    {
                        return ModuleRootLookupResult{};
                    }

                    std::expected<std::vector<hir::DefId>, ModuleLoadError> allExportedDecls() override
                    {
                        return std::vector<hir::DefId>{};
                    }

                    std::expected<HiddenDeclPresence, ModuleLoadError> probeHiddenDeclPresence(core::Name) override
                    {
                        return HiddenDeclPresence{};
                    }

                    std::expected<std::optional<ModuleId>, ModuleLoadError> probeChildModule(core::Name) override
                    {
                        return std::nullopt;
                    }

                    std::expected<std::vector<ModuleImportEdgeSummary>, ModuleLoadError> moduleImportEdges() override
                    {
                        return std::vector<ModuleImportEdgeSummary>{};
                    }

                    std::expected<const SemDeclHeader*, ModuleLoadError> loadDeclHeader(hir::DefId) override
                    {
                        return nullptr;
                    }

                    std::expected<const SemFunctionDetail*, ModuleLoadError> loadFunctionDetail(hir::DefId, const hir::MonomorphKey*) override
                    {
                        return nullptr;
                    }

                    std::expected<const SemVarDetail*, ModuleLoadError> loadVarDetail(hir::DefId, const hir::MonomorphKey*) override
                    {
                        return nullptr;
                    }

                    std::expected<std::optional<GlobalAllocatorRef>, ModuleLoadError> globalAllocator() override
                    {
                        return std::optional<GlobalAllocatorRef>{GlobalAllocatorRef{hir::DefId{Id.Index, 0U}, nullptr}};
                    }

                private:
                    ModuleId Id;
            };

            // Consumer without local allocator observes DefinedInCurrentPackage == false.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "consumer";
                SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
                bindTestBuiltins(*Harness.Session);
                const auto DepMod = Harness.Session->attachMetadataModule(std::make_unique<DependencyAllocatorModule>(ModuleId{static_cast<std::uint32_t>(Harness.Session->moduleCount())}));
                ASSERT_TRUE(DepMod.has_value());
                const auto AppMod = Harness.addSourceModule("consumer", "public func noop() -> i32 { return 1; }\n", "consumer", "consumer.ink");
                ASSERT_TRUE(AppMod.has_value());
                const auto ConsumerOut = Harness.compile();
                ASSERT_TRUE(ConsumerOut.Succeeded) << Harness.dumpDiagnostics();
                ASSERT_TRUE(ConsumerOut.Reachability != nullptr);
                ASSERT_TRUE(ConsumerOut.Reachability->globalAllocator().has_value());
                EXPECT_FALSE(ConsumerOut.Reachability->globalAllocator()->DefinedInCurrentPackage);
            }

            // Consumer also defining #[globalAllocator] fails with INK-S0960.
            {
                SemaSessionOptions Opts;
                Opts.CurrentPackageName = "consumer";
                SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
                bindTestBuiltins(*Harness.Session);
                const auto DepMod = Harness.Session->attachMetadataModule(std::make_unique<DependencyAllocatorModule>(ModuleId{static_cast<std::uint32_t>(Harness.Session->moduleCount())}));
                ASSERT_TRUE(DepMod.has_value());
                const auto AppMod = Harness.addSourceModule("consumer", std::string(ValidAllocatorStructDecl) + "#[globalAllocator] const LocalAlloc: DummyAlloc = DummyAlloc(count = 0);\n", "consumer", "consumer.ink");
                ASSERT_TRUE(AppMod.has_value());
                EXPECT_FALSE(Harness.compile().Succeeded);
                EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMultipleGlobalAllocators)) << Harness.dumpDiagnostics();
            }
        }
    }

    // ffi-link-symbol / arch-sema-link-symbols: target-decorated Win32 stdcall symbols group by decorated bytes (so @4 and @8 stay distinct while matching decorations collide with INK-S0962/S0963/S0964), and reserved runtime entry violations report INK-S0969 in Sema.
    TEST(Stage3PackageSealTest, FfiDecoratedConflictsAndRuntimeEntryReservation)
    {
        const target::TargetContext Win32Target = makeTestTarget(target::TargetArch::X86, target::TargetOS::Windows);

        // Distinct stdcall parameter byte counts produce distinct decorated symbols (_fn@4 vs _fn@8) -> no conflict.
        {
            SemaTestHarness Harness(Win32Target);
            bindTestBuiltins(*Harness.Session);
            ASSERT_TRUE(Harness.addSourceModule("app.a", "#[abi(\"stdcall\")] #[linkExport(\"fn\")] public func f1(x: i32) -> i32 { return x; }\n"));
            ASSERT_TRUE(Harness.addSourceModule("app.b", "#[abi(\"stdcall\")] #[linkExport(\"fn\")] public func f2(x: i32, y: i32) -> i32 { return x + y; }\n"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }

        // Same stdcall decorated symbol across modules: duplicate export -> INK-S0963; import/export -> INK-S0962; incompatible imports -> INK-S0964 (both registration orders).
        const std::tuple<const char*, const char*, const char*, core::DiagnosticKind> ConflictCases[] = {
            {"duplicate export", "#[abi(\"stdcall\")] #[linkExport(\"fn\")] public func f1(x: i32) -> i32 { return x; }\n", "#[abi(\"stdcall\")] #[linkExport(\"fn\")] public func f2(x: i32) -> i32 { return x; }\n", core::DiagnosticKind::SemaDuplicateLinkExportSymbol},
            {"import export conflict", "#[abi(\"stdcall\")] #[linkExport(\"fn\")] public func f1(x: i32) -> i32 { return x; }\n", "#[abi(\"stdcall\")] #[linkImport(\"fn\")] public func f2(x: i32) -> i32;\n", core::DiagnosticKind::SemaLinkImportExportConflict},
            {"incompatible imports", "#[abi(\"stdcall\")] #[linkImport(\"fn\")] public func f1(x: i32) -> i32;\n", "#[abi(\"stdcall\")] #[linkImport(\"fn\")] public func f2(x: u32) -> i32;\n", core::DiagnosticKind::SemaIncompatibleLinkImportSymbol},
        };
        for (const auto& [Label, SrcA, SrcB, ExpectedDiag] : ConflictCases)
        {
            for (const bool Reverse : {false, true})
            {
                SCOPED_TRACE(Label);
                SCOPED_TRACE(Reverse ? "reversed" : "forward");
                SemaTestHarness Harness(Win32Target);
                bindTestBuiltins(*Harness.Session);
                if (!Reverse)
                {
                    ASSERT_TRUE(Harness.addSourceModule("app.a", SrcA));
                    ASSERT_TRUE(Harness.addSourceModule("app.b", SrcB));
                }
                else
                {
                    ASSERT_TRUE(Harness.addSourceModule("app.b", SrcB));
                    ASSERT_TRUE(Harness.addSourceModule("app.a", SrcA));
                }
                EXPECT_FALSE(Harness.compile().Succeeded);
                const auto Diag = Harness.findUniqueDiagnostic(ExpectedDiag);
                ASSERT_TRUE(Diag.has_value()) << Diag.error();
                EXPECT_EQ((*Diag)->Related.size(), 1U);
            }
        }

        // Reserved runtime entry conflicts -> INK-S0969 in Sema; compatible runtime import passes.
        for (const std::string& BadSrc : {
                 std::string("#[abi(\"C\")] #[linkExport(\"__ink_heap_alloc\")] public func myAlloc(s: usize, a: usize) -> *u8 { return nullptr; }\n"),
                 std::string("#[abi(\"C\")] #[linkImport(\"__ink_heap_alloc\")] public var badData: i32;\n"),
                 std::string("#[abi(\"C\")] #[linkImport(\"__ink_heap_alloc\")] public func badSig(s: usize) -> *u8;\n"),
             })
        {
            SCOPED_TRACE(BadSrc);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.rt", BadSrc));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaRuntimeEntryConflict)) << Harness.dumpDiagnostics();
        }

        {
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app.rtok", "#[abi(\"C\")] #[linkImport(\"__ink_heap_alloc\")] public func rawAlloc(s: usize, a: usize) -> *u8;\npublic func useIt() -> *u8 { return rawAlloc(16, 8); }\n"));
            EXPECT_TRUE(Harness.compile().Succeeded) << Harness.dumpDiagnostics();
        }
    }

    // ffi-abi / arch-sema-target-failure: Win64 vectorcall Phase 5 target precheck catches parameter stack byte overflow on static methods as well as top-level functions before emission.
    TEST(Stage3PackageSealTest, TargetPrecheckCatchesStaticMethodStackByteOverflow)
    {
        const target::TargetContext Win64Target = makeTestTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc");
        const std::string Source = R"ink(
#[repr("C")]
public struct Huge
{
    public var data: array[u8, 4611686018427387904];
}
public struct Host
{
    #[abi("vectorcall")]
    public static func bad(a: Huge, b: Huge, c: Huge, d: Huge, e: Huge) -> void {}
}
)ink";
        SemaTestHarness Harness(Win64Target);
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app.precheck", Source));
        const auto Out = Harness.compile();
        EXPECT_FALSE(Out.Succeeded);
        EXPECT_TRUE(Out.TargetFailure.has_value()) << Harness.dumpDiagnostics();
    }
} // namespace ink::sema::test
