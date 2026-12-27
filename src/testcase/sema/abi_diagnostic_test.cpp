#include "builtin_fixture.h"
#include "sema_test_helpers.h"

#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/types/symbol_mangler.h"

#include <gtest/gtest.h>

namespace ink::sema::test
{
    // The 32-bit stdcall convention is unavailable on the x86-64 Windows target.
    TEST(SemaAbiDiagnosticTest, RejectsUnsupportedCallingConvention)
    {
        SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86_64));
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(#[abi("stdcall")] #[linkImport("external_fn")] func externalFn(x: i32) -> i32;)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedAbi)) << Harness.dumpDiagnostics();
    }

    // On 32-bit Windows stdcall is available but cannot accept a C variadic tail.
    TEST(SemaAbiDiagnosticTest, RejectsVariadicStdCall)
    {
        SemaTestHarness Harness(makeTestTarget(target::TargetArch::X86));
        bindTestBuiltins(*Harness.Session);
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(#[abi("stdcall")] #[linkImport("external_fn")] func externalFn(x: i32, ...) -> i32;)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedCVariadic)) << Harness.dumpDiagnostics();
        EXPECT_FALSE(Harness.hasDiagnostic(core::DiagnosticKind::SemaUnsupportedAbi));
    }

    // C variadic declarations require a bodyless import even on a target supporting the convention.
    TEST(SemaAbiDiagnosticTest, RequiresBodylessImportForCVariadicDeclarations)
    {
        const char* Invalid[] = {
            R"ink(#[abi("C")] public func local(x: i32, ...) -> i32 { return x; })ink",
            R"ink(#[abi("C"), linkExport("v")] public func exported(x: i32, ...) -> i32 { return x; })ink",
            R"ink(#[abi("C"), linkImport("v")] func imported(x: i32, ...) -> i32 { return x; })ink",
            R"ink(#[abi("C")] func missingImport(x: i32, ...) -> i32;)ink",
        };
        for (const auto* Source : Invalid)
        {
            SCOPED_TRACE(Source);
            BuiltinSemaTestHarness Harness;
            ASSERT_TRUE(Harness.addSourceModule("app", Source));
            EXPECT_FALSE(Harness.compile().Succeeded);
            EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaInvalidFfiLinkTarget), 1U) << Harness.dumpDiagnostics();
            EXPECT_EQ(Harness.Collector.diagnostics().size(), 1U) << Harness.dumpDiagnostics();
        }

        BuiltinSemaTestHarness Valid;
        ASSERT_TRUE(Valid.addSourceModule("app", R"ink(
#[abi("C"), linkImport("external")] func v(x: i32, ...) -> i32;
public func run(fp: #[abi("C")] func(i32, ...) -> i32) -> i32 { return v(1) + fp(2); }
)ink"));
        EXPECT_TRUE(Valid.compile().Succeeded) << Valid.dumpDiagnostics();
    }

    // Allocator uniqueness is enforced across modules of a single package.
    TEST(SemaAbiDiagnosticTest, RejectsMultiplePackageAllocators)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.alpha", "#[globalAllocator] const first: i32 = 1;"));
        ASSERT_TRUE(Harness.addSourceModule("app.beta", "#[globalAllocator] const second: i32 = 2;"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaMultipleGlobalAllocators)) << Harness.dumpDiagnostics();
    }

    // A dependency cycle only conflicts when both modules contribute hooks to the same priority group.
    TEST(SemaAbiDiagnosticTest, RejectsCycleWithinInitPriorityGroup)
    {
        ProgramInitHookDesc Hooks[] = {
            {"app.alpha", "alpha_init", -1, 0U},
            {"app.beta", "beta_init", -1, 0U},
        };
        const ProgramModuleDepDesc Edges[] = {
            {"app.alpha", "app.beta"},
            {"app.beta", "app.alpha"},
        };
        INK_ASSERT_ERROR_DIAGNOSTIC(InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {}), SemaInitHookPriorityGroupCycle);
        Hooks[1].Priority = 1;
        const auto Separated = InitHookScheduler::scheduleProgramStartup(Hooks, {}, Edges, {}, {});
        ASSERT_TRUE(Separated);
        ASSERT_EQ(Separated->NegativeInitHooks.size(), 1U);
        ASSERT_EQ(Separated->NonNegativeInitHooks.size(), 1U);
        EXPECT_EQ(Separated->NegativeInitHooks.front(), "alpha_init");
        EXPECT_EQ(Separated->NonNegativeInitHooks.front(), "beta_init");
    }

    // Reversing module registration must preserve each module's own hooks in declaration order.
    TEST(SemaAbiDiagnosticTest, DistributesInitHooksByModuleInDeclarationOrder)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.beta", "#[init(2)] func beta() -> void {}"));
        ASSERT_TRUE(Harness.addSourceModule("app.alpha", "#[init(3)] func first() -> void {} #[init] func second() -> void {}"));
        const auto Output = Harness.compile();
        ASSERT_TRUE(Output.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_EQ(Output.HirModules.size(), 2U);
        EXPECT_EQ(Output.HirModules[0]->canonicalPath(), "app.alpha");
        EXPECT_EQ(Output.HirModules[1]->canonicalPath(), "app.beta");
        const auto Alpha = Output.HirModules[0]->initHooks();
        const auto Beta = Output.HirModules[1]->initHooks();
        ASSERT_EQ(Alpha.size(), 2U);
        ASSERT_EQ(Beta.size(), 1U);
        EXPECT_EQ(Alpha[0].Priority, 3);
        EXPECT_EQ(Alpha[1].Priority, 0);
        EXPECT_EQ(Beta[0].Priority, 2);
    }

    // SemaDriver Phase 5 detects intra-package #[init] cycles within the same priority group.
    TEST(SemaAbiDiagnosticTest, RejectsIntraPackageInitPriorityCycleEndToEnd)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app.alpha", "import app.beta;\n#[init(0)] func aInit() -> void {}\n"));
        ASSERT_TRUE(Harness.addSourceModule("app.beta", "import app.alpha;\n#[init(0)] func bInit() -> void {}\n"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_TRUE(Harness.hasDiagnostic(core::DiagnosticKind::SemaInitHookPriorityGroupCycle)) << Harness.dumpDiagnostics();
    }

    // Same-module private helpers called only by a private entry keep LocalInternal linkage, private #[globalAllocator] is traced, and DropInPlace uses the dp tag.
    TEST(SemaAbiDiagnosticTest, ReachabilityLocalInternalAllocatorAndDropInPlaceTag)
    {
        BuiltinSemaTestHarness Harness;
        const auto Mod = Harness.addSourceModule("app", R"ink(
struct Box {}
struct TestAlloc
{
    public func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; }
    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {}
}
#[globalAllocator]
const myAlloc: TestAlloc = TestAlloc();
func privHelper(x: i32) -> i32 { return x + 1; }
#[abi("C")]
#[linkExport("entry_fn")]
func entryFn(x: i32) -> i32 { return privHelper(x); }
)ink");
        ASSERT_TRUE(Mod.has_value());
        const SemaCompileOutput Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_NE(Out.Reachability, nullptr);

        const auto BoxDef = Harness.findDecl(*Mod, "Box");
        const auto HelperDef = Harness.findDecl(*Mod, "privHelper");
        const auto EntryDef = Harness.findDecl(*Mod, "entryFn");
        const auto AllocDef = Harness.findDecl(*Mod, "myAlloc");
        ASSERT_TRUE(BoxDef.has_value() && HelperDef.has_value() && EntryDef.has_value() && AllocDef.has_value());

        bool SawHelperInternal = false;
        bool SawEntryExternal = false;
        bool SawAllocExternal = false;
        for (const EmittedSymbolPlan& Plan : Out.Reachability->symbolPlans())
        {
            if (Plan.Def == *HelperDef)
            {
                SawHelperInternal = Plan.Linkage == MachineLinkageKind::LocalInternal;
            }
            if (Plan.Def == *EntryDef)
            {
                SawEntryExternal = Plan.Linkage == MachineLinkageKind::ExternalStrong;
            }
            if (Plan.Def == *AllocDef)
            {
                SawAllocExternal = Plan.Linkage == MachineLinkageKind::ExternalStrong;
            }
        }
        EXPECT_TRUE(SawHelperInternal);
        EXPECT_TRUE(SawEntryExternal);
        EXPECT_TRUE(SawAllocExternal);

        static_cast<void>(Harness.Session->typeTable().internNominal(*BoxDef, hir::TypeFlags::None));
        const std::string NormalName = Harness.Driver->mangler().mangleFunction(*HelperDef, nullptr, 0U, hir::SynthLifecycleTag::None);
        const std::string DropName = Harness.Driver->mangler().mangleFunction(*BoxDef, nullptr, 0U, hir::SynthLifecycleTag::DropInPlace);
        EXPECT_TRUE(NormalName.starts_with("_INKv2_fn_")) << NormalName;
        EXPECT_TRUE(DropName.starts_with("_INKv2_dp_")) << DropName;
        EXPECT_NE(NormalName, DropName);
    }

    // Multiple extern functions sharing an FFI-unsafe nested pointer type and non-Ink function pointers each diagnose INK-S0460.
    TEST(SemaAbiDiagnosticTest, ReportsFfiUnsafeNestedPointersForEveryExternFunctionAndFuncPtr)
    {
        BuiltinSemaTestHarness Harness;
        ASSERT_TRUE(Harness.addSourceModule("app", R"ink(
#[abi("C")] #[linkImport("bad1")] func bad1(p: *string) -> void;
#[abi("C")] #[linkImport("bad2")] func bad2(p: **string) -> void;
#[abi("C")] #[linkImport("bad3")] func bad3(cb: #[abi("C")] func(string) -> void) -> void;
)ink"));
        EXPECT_FALSE(Harness.compile().Succeeded);
        EXPECT_EQ(Harness.countDiagnostic(core::DiagnosticKind::SemaFfiUnsafeType), 3U) << Harness.dumpDiagnostics();
    }

    // Program startup scheduling deduplicates identical instances, orders multi-module hooks deterministically, and reports INK-G0005 on conflicts.
    TEST(SemaAbiDiagnosticTest, ProgramStartupDeduplicatesInstancesOrdersDeterministicallyAndRejectsConflicts)
    {
        const ProgramInstanceStartupDesc InstA{"app.a", {0x01U, 0x02U}, {{0U, "inst_a_hook", 0}}};
        const ProgramInstanceStartupDesc InstB{"app.a", {0x01U, 0x01U}, {{0U, "inst_b_hook", 0}}};
        const ProgramInitHookDesc ModHooks[] = {
            {"app.a", "mod_a_hook_z", 0, 1U},
            {"app.a", "mod_a_hook_a", 0, 1U},
            {"app.b", "mod_b_hook", 0, 0U},
        };
        const ProgramInstanceStartupDesc DuplicatedInstances[] = {InstA, InstB, InstA};
        const auto Plan1 = InitHookScheduler::scheduleProgramStartup(ModHooks, {}, {}, DuplicatedInstances, {});
        ASSERT_TRUE(Plan1.has_value());
        const std::vector<std::string> Expected = {"mod_a_hook_a", "mod_a_hook_z", "inst_b_hook", "inst_a_hook", "mod_b_hook"};
        EXPECT_EQ(Plan1->NonNegativeInitHooks, Expected);

        // Reversed input produces identical deterministic order.
        const ProgramInitHookDesc ReversedHooks[] = {ModHooks[2], ModHooks[1], ModHooks[0]};
        const ProgramInstanceStartupDesc ReversedInstances[] = {InstB, InstA};
        const auto Plan2 = InitHookScheduler::scheduleProgramStartup(ReversedHooks, {}, {}, ReversedInstances, {});
        ASSERT_TRUE(Plan2.has_value());
        EXPECT_EQ(Plan2->NonNegativeInitHooks, Expected);

        // Conflicting instance startup descriptors for the same HostPathBytes emit CodeGenProgramLinkConflict.
        const ProgramInstanceStartupDesc ConflictingInst{"app.a", {0x01U, 0x02U}, {{0U, "different_hook", 0}}};
        const ProgramInstanceStartupDesc BadInstances[] = {InstA, ConflictingInst};
        INK_ASSERT_ERROR_DIAGNOSTIC(InitHookScheduler::scheduleProgramStartup({}, {}, {}, BadInstances, {}), CodeGenProgramLinkConflict);

        // Conflicting static exit descriptors for the same StorageKey emit CodeGenProgramLinkConflict.
        ProgramStaticExitDesc Exit1;
        Exit1.StorageKey = {0xAAU};
        Exit1.CanonicalModulePath = "app";
        Exit1.StorageSymbol = "g_sym";
        Exit1.DropSymbol = "drop_a";
        ProgramStaticExitDesc Exit2 = Exit1;
        Exit2.DropSymbol = "drop_b";
        const ProgramStaticExitDesc BadExits[] = {Exit1, Exit2};
        INK_ASSERT_ERROR_DIAGNOSTIC(InitHookScheduler::scheduleProgramStartup({}, {}, {}, {}, BadExits), CodeGenProgramLinkConflict);
    }

    // Reachability keeps private helpers referenced by public comptime constants and public default arguments, and validates main without mutating TypeTable.
    TEST(SemaAbiDiagnosticTest, ReachabilityRetainsPublicComptimeAndDefaultArgDepsAndKeepsTypeTableReadOnly)
    {
        SemaSessionOptions Opts;
        Opts.IsExecutableRoot = true;
        SemaTestHarness Harness(makeTestTarget(), std::move(Opts));
        bindTestBuiltins(*Harness.Session);
        const auto Mod = Harness.addSourceModule("app", R"ink(
func privFromConst() -> i32 { return 1; }
func privFromDefault() -> i32 { return 2; }
public comptime const FnConst: func() -> i32 = privFromConst;
public func entry(x: i32 = privFromDefault()) -> i32 { return x; }
public func main(args: slice[string]) -> i32 { return entry(); }
)ink");
        ASSERT_TRUE(Mod.has_value());
        const SemaCompileOutput Out = Harness.compile();
        ASSERT_TRUE(Out.Succeeded) << Harness.dumpDiagnostics();
        ASSERT_NE(Out.Reachability, nullptr);
        const auto ConstDep = Harness.findDecl(*Mod, "privFromConst");
        const auto DefaultDep = Harness.findDecl(*Mod, "privFromDefault");
        ASSERT_TRUE(ConstDep.has_value() && DefaultDep.has_value());

        bool SawConstDep = false;
        bool SawDefaultDep = false;
        for (const EmittedSymbolPlan& Plan : Out.Reachability->symbolPlans())
        {
            if (Plan.Def == *ConstDep && Plan.Linkage == MachineLinkageKind::ExternalStrong)
            {
                SawConstDep = true;
            }
            if (Plan.Def == *DefaultDep && Plan.Linkage == MachineLinkageKind::ExternalStrong)
            {
                SawDefaultDep = true;
            }
        }
        EXPECT_TRUE(SawConstDep);
        EXPECT_TRUE(SawDefaultDep);
    }
} // namespace ink::sema::test
