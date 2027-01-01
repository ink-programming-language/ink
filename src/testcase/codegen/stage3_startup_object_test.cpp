#include "codegen_test_helpers.h"

#include "ink/codegen/aot_program_init_synthesizer.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/emission/init_hook_scheduler.h"

#include <sstream>
#include <string>
#include <vector>

namespace ink::codegen::test
{
    namespace
    {
        std::vector<int> parseEventLog(const std::string& Stdout)
        {
            std::vector<int> Values;
            std::istringstream Stream(Stdout);
            std::string Line;
            while (std::getline(Stream, Line))
            {
                if (!Line.empty() && Line.back() == '\r')
                {
                    Line.pop_back();
                }
                if (Line.empty())
                {
                    continue;
                }
                char* End = nullptr;
                const long Parsed = std::strtol(Line.c_str(), &End, 10);
                if (End != Line.c_str() && *End == '\0')
                {
                    Values.push_back(static_cast<int>(Parsed));
                }
            }
            return Values;
        }
    } // namespace

    // basic-init-order: an existing directory cannot be replaced with a startup object and must produce the init-specific I/O diagnostic.
    TEST(Stage3StartupObjectTest, ReportsInitStubWriteFailure)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const AotProgramInitSynthesizer Synthesizer;
        const auto Result = Synthesizer.emitProgramInitObject({}, {.Target = HostSpec.Target, .NormalizedTriple = HostSpec.NormalizedTriple}, {.ObjectFilePath = Temp.path()});
        ASSERT_FALSE(Result);
        ink::test::expectDiagnostic(Result.error(), core::DiagnosticKind::CodeGenInitStubFailed);
        ink::test::detail::recordLayer("object");
    }

    // basic-init-order / arch-codegen-driver / arch-sema-init-order: verifies roadmap demo/mod.ink + demo/watch.ink with standalone startup object (llvm.global_ctors, llvm.used, InternalLinkage entry) yielding exact isolated process logs [1, 2, 5, 3, 4] with startup object and [3] when only the startup object is removed, at both O0 and O2.
    TEST(Stage3StartupObjectTest, RoadmapDemoStartupObjectAndIsolatedProcessLogsAtO0AndO2)
    {
        const std::vector<std::pair<std::string, std::string>> Modules = {
            {"demo", R"ink(
public func runSub(a: i32, b: i32) -> i32
{
    return a - b;
}
)ink"},
            {"demo.watch", R"ink(
from demo import runSub;

#[abi("C")]
#[linkImport("ink_test_log")]
func logEvent(v: i32) -> void;

struct Watch
{
    public var dummy: i32;
    public func __deinit__(&self) -> void
    {
        logEvent(4);
    }
}

func makeWatch() -> Watch
{
    logEvent(2);
    return Watch(dummy = 0);
}

const GlobalWatch: Watch = makeWatch();

#[init(-10)]
func earlyHook() -> void
{
    logEvent(1);
}

#[init]
func defaultHook() -> void
{
    logEvent(runSub(9, 4));
}
)ink"},
        };

        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Tag = Opt == CodeGenOptLevel::O0 ? "roadmap_startup_o0" : "roadmap_startup_o2";
            SCOPED_TRACE(Tag);

            SourceCodegenFixture Fixture(HostSpec);
            INK_ASSERT_OK_AND_ASSIGN(auto SemaOut, Fixture.checkModules(Modules, "demo"));
            const sema::TypeKeyEncoder TypeKeys(*Fixture.Session);
            const sema::SymbolMangler Mangler(*Fixture.Session, TypeKeys);

            // Independently look up the exact mangled symbols of earlyHook, demo.watch dynamic init, and defaultHook.
            std::string EarlySym;
            std::string DefaultSym;
            std::string WatchDynSym;
            for (const auto& Mod : SemaOut.HirModules)
            {
                const sema::ModuleId ModId{Mod->moduleId()};
                for (const auto& Hook : Mod->initHooks())
                {
                    const auto* Hdr = Fixture.Session->findLoadedDeclHeader(Hook.HookFuncDef);
                    ASSERT_NE(Hdr, nullptr);
                    const auto Name = core::NamePool::instance().text(Hdr->Name);
                    if (Name == "earlyHook")
                    {
                        EarlySym = Mangler.mangleFunction(Hook.HookFuncDef, nullptr);
                    }
                    else if (Name == "defaultHook")
                    {
                        DefaultSym = Mangler.mangleFunction(Hook.HookFuncDef, nullptr);
                    }
                }
                if (!Mod->dynamicInitEntries().empty())
                {
                    WatchDynSym = Mangler.mangleModuleDynamicGlobalInit(ModId);
                }
            }
            ASSERT_FALSE(EarlySym.empty());
            ASSERT_FALSE(DefaultSym.empty());
            ASSERT_FALSE(WatchDynSym.empty());

            // Emit the package object file.
            const auto PkgObjPath = Temp.path() / (Tag + "_pkg" + HostSpec.ObjectFileExtension);
            Fixture.Driver.reset();
            INK_ASSERT_OK_AND_ASSIGN(const auto PkgEmit, emitCheckedPackage("demo", *Fixture.Session, Mangler, SemaOut, Fixture.backendOptions(Opt), {.ObjectFilePath = PkgObjPath}, &Fixture.Diagnostics));
            ASSERT_TRUE(PkgEmit.Succeeded);

            // Build an independently supplied known ProgramStartupPlan (NOT taken from scheduler output).
            sema::ProgramStartupPlan KnownPlan;
            KnownPlan.NegativeInitHooks = {EarlySym};
            KnownPlan.ModuleDynamicGlobalInits = {WatchDynSym};
            KnownPlan.NonNegativeInitHooks = {DefaultSym};

            const auto StartupObjPath = Temp.path() / (Tag + "_startup" + HostSpec.ObjectFileExtension);
            const AotProgramInitSynthesizer Synthesizer(&Fixture.Diagnostics);
            INK_ASSERT_OK_AND_ASSIGN(const auto StartupEmit, Synthesizer.emitProgramInitObject(KnownPlan, Fixture.backendOptions(Opt), {.ObjectFilePath = StartupObjPath, .CaptureLlvmIr = true}));
            ASSERT_TRUE(StartupEmit.Succeeded);

            // Verify startup object LLVM IR: InternalLinkage entry, llvm.global_ctors, llvm.used, and exact call order.
            const std::string& Ir = StartupEmit.EmittedLlvmIr;
            EXPECT_NE(Ir.find("define internal void @__ink_run_all_init_hooks()"), std::string::npos) << Ir;
            EXPECT_NE(Ir.find("@llvm.global_ctors"), std::string::npos) << Ir;
            EXPECT_NE(Ir.find("i32 65535, ptr @__ink_run_all_init_hooks"), std::string::npos) << Ir;
            EXPECT_NE(Ir.find("@llvm.used"), std::string::npos) << Ir;
            const std::size_t Call1 = Ir.find("call void @" + EarlySym);
            const std::size_t Call2 = Ir.find("call void @" + WatchDynSym);
            const std::size_t Call3 = Ir.find("call void @" + DefaultSym);
            ASSERT_NE(Call1, std::string::npos) << Ir;
            ASSERT_NE(Call2, std::string::npos) << Ir;
            ASSERT_NE(Call3, std::string::npos) << Ir;
            EXPECT_LT(Call1, Call2);
            EXPECT_LT(Call2, Call3);

            expectEmittedObject(PkgObjPath);
#if INK_TEST_CAN_RUN_HOST
            const std::filesystem::path HostDriverObj(INK_TEST_HOST_STARTUP_DRIVER_OBJ);
            const std::filesystem::path RuntimeStubObj(INK_TEST_RUNTIME_STUB_OBJ);

            // Link 1: WITH startup object -> isolated child stdout MUST be strictly [1, 2, 5, 3, 4].
            const auto ExeWithStartup = Temp.path() / (Tag + "_with_startup" + HostSpec.ExecutableExtension);
            const std::array<std::filesystem::path, 4> WithObjs = {PkgObjPath, StartupObjPath, HostDriverObj, RuntimeStubObj};
            ASSERT_TRUE(linkHostExecutableObjects(WithObjs, ExeWithStartup));
            const auto RunWith = runProcess(ExeWithStartup, {});
            ASSERT_TRUE(RunWith.Launched);
            ASSERT_FALSE(RunWith.TimedOut);
            ASSERT_TRUE(RunWith.Exited);
            EXPECT_EQ(RunWith.ExitCode, 0);
            EXPECT_EQ(parseEventLog(RunWith.Stdout), (std::vector<int>{1, 2, 5, 3, 4})) << "Raw stdout:\n"
                                                                                        << RunWith.Stdout;

            // Link 2: ONLY remove startup object -> isolated child stdout MUST be strictly [3].
            const auto ExeWithoutStartup = Temp.path() / (Tag + "_without_startup" + HostSpec.ExecutableExtension);
            const std::array<std::filesystem::path, 3> WithoutObjs = {PkgObjPath, HostDriverObj, RuntimeStubObj};
            ASSERT_TRUE(linkHostExecutableObjects(WithoutObjs, ExeWithoutStartup));
            const auto RunWithout = runProcess(ExeWithoutStartup, {});
            ASSERT_TRUE(RunWithout.Launched);
            ASSERT_FALSE(RunWithout.TimedOut);
            ASSERT_TRUE(RunWithout.Exited);
            ASSERT_EQ(RunWithout.ExitCode, 0);
            ink::test::detail::recordLayer("native");
            EXPECT_EQ(parseEventLog(RunWithout.Stdout), (std::vector<int>{3})) << "Raw stdout:\n"
                                                                               << RunWithout.Stdout;
#endif
        }
    }

    // basic-global-init / arch-codegen-driver: verifies static exit registration via ProgramStartupPlan::StaticExits and local startup entry name collision avoidance (.local.1) at O0 and O2.
    TEST(Stage3StartupObjectTest, StaticExitRegistrationAndLocalEntryNameCollisionAvoidanceAtO0AndO2)
    {
        const char* Source = R"ink(
#[abi("C")]
#[linkImport("ink_test_log")]
func logEvent(v: i32) -> void;

struct LogAlloc
{
    #[mutable] public var arena: array[u8, 256];
    #[mutable] public var used: usize;

    public func alloc(&const self, size: usize, align: usize) -> *u8
    {
        const baseAddr = (&self.arena[0]).addr();
        const curAddr = baseAddr + self.used;
        const rem = curAddr % align;
        const pad = if (rem == 0) cast[usize](0) else align - rem;
        const start = self.used + pad;
        if (start + size > 256) { return nullptr; }
        self.used = start + size;
        return &self.arena[start];
    }

    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void
    {
        _ = ptr;
        _ = size;
        _ = align;
        logEvent(44);
    }
}

#[globalAllocator]
const Heap: LogAlloc = LogAlloc(arena = [0; 256], used = 0);

var SharedText: string = "0123456789abcdef";

#[init(-1)]
func preHook() -> void
{
    logEvent(11);
    SharedText = SharedText + "_exit";
}
)ink";

        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        // Check local entry name collision avoidance when a hook symbol collides with __ink_run_all_init_hooks.
        {
            sema::ProgramStartupPlan CollisionPlan;
            CollisionPlan.NegativeInitHooks = {"__ink_run_all_init_hooks"};
            const AotProgramInitSynthesizer Synthesizer;
            const auto OutObj = Temp.path() / ("collision" + HostSpec.ObjectFileExtension);
            INK_ASSERT_OK_AND_ASSIGN(const auto Res, Synthesizer.emitProgramInitObject(CollisionPlan, {.Target = HostSpec.Target, .NormalizedTriple = HostSpec.NormalizedTriple, .OptLevel = CodeGenOptLevel::O0}, {.ObjectFilePath = OutObj, .CaptureLlvmIr = true}));
            ASSERT_TRUE(Res.Succeeded);
            EXPECT_NE(Res.EmittedLlvmIr.find("define internal void @__ink_run_all_init_hooks.local.1()"), std::string::npos) << Res.EmittedLlvmIr;
            EXPECT_NE(Res.EmittedLlvmIr.find("call void @\"\\01__ink_run_all_init_hooks\"()"), std::string::npos) << Res.EmittedLlvmIr;
        }

        // Native end-to-end verification of StaticExits registration at O0 and O2.
        for (const auto Opt : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Tag = Opt == CodeGenOptLevel::O0 ? "static_exit_o0" : "static_exit_o2";
            SCOPED_TRACE(Tag);

            SourceCodegenFixture Fixture(HostSpec);
            INK_ASSERT_OK_AND_ASSIGN(auto SemaOut, Fixture.checkSource(Source));
            const sema::TypeKeyEncoder TypeKeys(*Fixture.Session);
            const sema::SymbolMangler Mangler(*Fixture.Session, TypeKeys);

            std::string PreHookSym;
            std::string StorageSym;
            std::string DropSym;
            for (const auto& Mod : SemaOut.HirModules)
            {
                for (const auto& Hook : Mod->initHooks())
                {
                    PreHookSym = Mangler.mangleFunction(Hook.HookFuncDef, nullptr);
                }
                for (const auto& G : Mod->globals())
                {
                    if (G.InitKind == hir::GlobalInitKind::StaticMaterialized && G.NeedsExitDestructor)
                    {
                        StorageSym = Mangler.mangleGlobalVarSymbol(G.GlobalDef, G.HostInstanceKey, G.DirectFieldOrdinal).Name;
                        DropSym = Mangler.mangleDropInPlace(G.Type);
                    }
                }
            }
            ASSERT_FALSE(PreHookSym.empty());
            ASSERT_FALSE(StorageSym.empty());
            ASSERT_FALSE(DropSym.empty());

            const auto PkgObj = Temp.path() / (Tag + "_pkg" + HostSpec.ObjectFileExtension);
            Fixture.Driver.reset();
            INK_ASSERT_OK_AND_ASSIGN(const auto PkgEmit, emitCheckedPackage("app", *Fixture.Session, Mangler, SemaOut, Fixture.backendOptions(Opt), {.ObjectFilePath = PkgObj}, &Fixture.Diagnostics));
            ASSERT_TRUE(PkgEmit.Succeeded);

            sema::ProgramStartupPlan KnownPlan;
            KnownPlan.StaticExits.push_back(sema::ProgramStaticExitDesc{.StorageKey = {1}, .CanonicalModulePath = "app", .OrderGroup = sema::ProgramStaticExitDesc::Group::Global, .OwnerPath = {1}, .Ordinal = 0, .StorageSymbol = StorageSym, .DropSymbol = DropSym});
            KnownPlan.NegativeInitHooks = {PreHookSym};

            const auto StartupObj = Temp.path() / (Tag + "_startup" + HostSpec.ObjectFileExtension);
            const AotProgramInitSynthesizer Synthesizer(&Fixture.Diagnostics);
            INK_ASSERT_OK_AND_ASSIGN(const auto StartupEmit, Synthesizer.emitProgramInitObject(KnownPlan, Fixture.backendOptions(Opt), {.ObjectFilePath = StartupObj, .CaptureLlvmIr = true}));
            ASSERT_TRUE(StartupEmit.Succeeded);
            EXPECT_NE(StartupEmit.EmittedLlvmIr.find("__ink_register_global_dtor"), std::string::npos) << StartupEmit.EmittedLlvmIr;

            expectEmittedObject(PkgObj);
#if INK_TEST_CAN_RUN_HOST
            const std::filesystem::path HostDriverObj(INK_TEST_HOST_STARTUP_DRIVER_OBJ);
            const std::filesystem::path RuntimeStubObj(INK_TEST_RUNTIME_STUB_OBJ);

            const auto ExeWith = Temp.path() / (Tag + "_with" + HostSpec.ExecutableExtension);
            const std::array<std::filesystem::path, 4> WithObjs = {PkgObj, StartupObj, HostDriverObj, RuntimeStubObj};
            ASSERT_TRUE(linkHostExecutableObjects(WithObjs, ExeWith));
            const auto RunWith = runProcess(ExeWith, {});
            ASSERT_TRUE(RunWith.Launched && !RunWith.TimedOut && RunWith.Exited);
            EXPECT_EQ(RunWith.ExitCode, 0);
            EXPECT_EQ(parseEventLog(RunWith.Stdout), (std::vector<int>{11, 3, 44})) << "Raw stdout:\n"
                                                                                    << RunWith.Stdout;

            const auto ExeWithout = Temp.path() / (Tag + "_without" + HostSpec.ExecutableExtension);
            const std::array<std::filesystem::path, 3> WithoutObjs = {PkgObj, HostDriverObj, RuntimeStubObj};
            ASSERT_TRUE(linkHostExecutableObjects(WithoutObjs, ExeWithout));
            const auto RunWithout = runProcess(ExeWithout, {});
            ASSERT_TRUE(RunWithout.Launched && !RunWithout.TimedOut && RunWithout.Exited);
            ASSERT_EQ(RunWithout.ExitCode, 0);
            ink::test::detail::recordLayer("native");
            EXPECT_EQ(parseEventLog(RunWithout.Stdout), (std::vector<int>{3})) << "Raw stdout:\n"
                                                                               << RunWithout.Stdout;
#endif
        }
    }
} // namespace ink::codegen::test
