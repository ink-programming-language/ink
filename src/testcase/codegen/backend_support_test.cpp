#include "codegen_test_helpers.h"

#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>

#include <array>
#include <set>

namespace ink::codegen::test
{
    // Two-slot func dispatch and borrowed string switch now emit real LLVM IR; mismatched backend targets are still rejected with INK-G0001 before emitting any object file.
    TEST(CodeGenBackendTest, RejectsUnsupportedDispatchAndStringSwitchBeforeEmission)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        SourceCodegenFixture TwoSlot(HostSpec);
        INK_ASSERT_OK_AND_ASSIGN(const auto Dispatch, TwoSlot.compileSourceAndEmitObj("public func f(cb: &const func() -> void) -> i32 { cb(); return 3; }\n"));
        EXPECT_THAT(Dispatch.PreOptIr, ::testing::HasSubstr("fncall.vtable"));
        EXPECT_THAT(Dispatch.PreOptIr, ::testing::HasSubstr("fncall.invoke"));
        EXPECT_THAT(Dispatch.PreOptIr, ::testing::HasSubstr("ret i32 3"));

        SourceCodegenFixture Strings(HostSpec);
        INK_ASSERT_OK_AND_ASSIGN(const auto Switch, Strings.compileSourceAndEmitObj(R"ink(public func f(s: &const string) -> i32 { switch (s) { case "a": { return 5; } } return 3; })ink"));
        EXPECT_THAT(Switch.PreOptIr, ::testing::HasSubstr("switch.string.next"));
        EXPECT_THAT(Switch.PreOptIr, ::testing::HasSubstr("memcmp"));
        EXPECT_THAT(Switch.PreOptIr, ::testing::HasSubstr("ret i32 5"));
        EXPECT_THAT(Switch.PreOptIr, ::testing::HasSubstr("ret i32 3"));

        // Mismatched backend options reject compilation with INK-G0001 before creating any object file.
        INK_ASSERT_OK_AND_ASSIGN(const auto OtherSpec, toolchain::driver::TargetSpecResolver::resolve({.Triple = HostSpec.Target.arch() == target::TargetArch::X86_64 ? "i686-unknown-linux-gnu" : "x86_64-unknown-linux-gnu"}));
        SourceCodegenFixture MismatchFix(HostSpec);
        INK_ASSERT_OK_AND_ASSIGN(const auto SemaOut, MismatchFix.checkSource("public func f() -> i32 { return 3; }\n"));
        const auto Obj = Temp.path() / "unsupported.obj";
        BackendOptions BadOpts;
        BadOpts.Target = OtherSpec.Target;
        BadOpts.NormalizedTriple = OtherSpec.NormalizedTriple;
        BadOpts.OptLevel = CodeGenOptLevel::O0;
        const auto Result = emitCheckedPackage("mismatch", *MismatchFix.Session, SemaOut, BadOpts, {.ObjectFilePath = Obj});
        INK_ASSERT_ERROR_DIAGNOSTIC(Result, CodeGenTargetInitFailed);
        EXPECT_THAT(core::formatDiagnosticMessage(Result.error()).Message, ::testing::HasSubstr("semantic session disagrees with the backend target"));
        std::error_code Ec;
        EXPECT_FALSE(std::filesystem::exists(Obj, Ec));
        EXPECT_FALSE(Ec);
    }

    // A dynamic do-while test and a classic for loop each preserve the exit edge, including a continue to the step block.
    TEST(CodeGenBackendTest, PreservesConditionalLoopEdgesAndContinueTargets)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        const auto* Source = R"ink(
public func loops(limit: i32) -> i32
{
    var i: i32 = 0;
    do { i += 1; } while (i < 2);
    for (; i < limit; i += 1)
    {
        if (i == 3) { continue; }
        i += 1;
    }
    return i;
}
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source));
        const auto& Pre = Output.PreOptIr;
        EXPECT_TRUE(Pre.contains("label %do.body, label %do.end")) << Pre;
        EXPECT_TRUE(Pre.contains("label %for.body, label %for.end")) << Pre;
        EXPECT_NE(Pre.find("br label %for.step"), Pre.rfind("br label %for.step")) << Pre;
    }

    // Signed integer comparisons use signed ordering. Unsigned values and addresses use unsigned ordering.
    TEST(CodeGenBackendTest, SelectsComparisonPredicatesByOperandType)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        const auto* Source = R"ink(
public func less(a: i32, b: i32) -> bool { return a < b; }
public func above(a: u32, b: u32) -> bool { return a >= b; }
public func before(p: *i32, q: *const i32) -> bool { return p < q; }
public func differs(a: func_ptr() -> void, b: func_ptr() -> void) -> bool { return a != b; }
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source));
        const auto& Pre = Output.PreOptIr;
        EXPECT_TRUE(Pre.contains("icmp slt i32")) << Pre;
        EXPECT_TRUE(Pre.contains("icmp uge i32")) << Pre;
        EXPECT_TRUE(Pre.contains("icmp ult ptr")) << Pre;
        EXPECT_TRUE(Pre.contains("icmp ne ptr")) << Pre;
    }

    // Only the short-circuit edge reaches each logical merge. Two diverging arms need no merge at all.
    TEST(CodeGenBackendTest, OmitsDivergentBranchesFromExpressionMerges)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        const auto* Source = R"ink(
#[noreturn] func stop() -> void { while (true) {} }
public func gateAnd(b: bool) -> bool { return b && stop(); }
public func gateOr(b: bool) -> bool { return b || stop(); }
public func both(b: bool) -> i32 { return if (b) stop() else stop(); }
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source));
        const auto& Pre = Output.PreOptIr;
        EXPECT_TRUE(Pre.contains("phi i1 [ false, %entry ]")) << Pre;
        EXPECT_TRUE(Pre.contains("phi i1 [ true, %entry ]")) << Pre;
        EXPECT_FALSE(Pre.contains("cond.end:")) << Pre;
    }

    // External linkage propagates through private chains and cycles without duplicating or retaining unrelated definitions.
    TEST(CodeGenBackendTest, PropagatesExternalLinkageThroughPrivateCycle)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        const auto* Source = R"ink(
func unused(x: i32) -> i32 { return x; }
func h(x: i32) -> i32 { if (x == 0) { return 0; } return g(x - 1); }
func g(x: i32) -> i32 { return h(x); }
public func f(x: i32) -> i32 { return g(x); }
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source));
        EXPECT_FALSE(Output.PreOptIr.contains("define internal"));
        const auto& Mangler = Fix.Driver->mangler();
        for (const auto& Decl : Fix.Session->declHeadersInModule(Fix.Modules.front()))
        {
            const auto Name = core::NamePool::instance().text(Decl.Name);
            const auto Mangled = Mangler.mangleFunction(Decl.Def, nullptr);
            EXPECT_EQ(Output.PreOptIr.contains(Mangled), Name != "unused") << Name;
        }
    }

    // Forward address initializers must use the same declarations that later receive the data and function definitions.
    TEST(CodeGenBackendTest, ReusesPlannedDeclarationsForForwardInitializers)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Host, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(Host);
        const auto* Source = R"ink(
public var p: *const i32 = &value;
public var callback: func_ptr() -> i32 = read;
var value: i32 = 5;
func read() -> i32 { return *p; }
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.checkSource(Source));
        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Fix.backendOptions(CodeGenOptLevel::O0)));
        llvm::LLVMContext Context;
        llvm::Module Module("app", Context);
        Backend->configureModule(Module);
        const auto& Mangler = Fix.Driver->mangler();
        ASSERT_TRUE(emitCheckedModules(Module, *Fix.Session, Mangler, Output));
        ASSERT_EQ(Module.size(), 1U);
        ASSERT_EQ(Module.global_size(), 3U);
        const auto& Function = *Module.begin();
        EXPECT_FALSE(Function.isDeclaration());
        unsigned FunctionRefs = 0U;
        unsigned DataRefs = 0U;
        for (const auto& Global : Module.globals())
        {
            ASSERT_TRUE(Global.hasInitializer());
            if (Global.getInitializer() == &Function)
            {
                ++FunctionRefs;
            }
            if (const auto* Data = llvm::dyn_cast<llvm::GlobalVariable>(Global.getInitializer()))
            {
                ++DataRefs;
                ASSERT_TRUE(Data->hasInitializer());
                const auto* Value = llvm::dyn_cast<llvm::ConstantInt>(Data->getInitializer());
                ASSERT_NE(Value, nullptr);
                EXPECT_EQ(Value->getSExtValue(), 5);
            }
        }
        EXPECT_EQ(FunctionRefs, 1U);
        EXPECT_EQ(DataRefs, 1U);
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedModules(Module, *Fix.Session, Mangler, Output), CodeGenTargetInitFailed);
        EXPECT_EQ(Module.size(), 1U);
        EXPECT_EQ(Module.global_size(), 3U);
    }

    // Sealed lookup keys retain distinct instances, wrappers and synthesized bodies, and cannot leak into the next package.
    TEST(CodeGenBackendTest, UsesOnlyTheCurrentPackageBodyIndex)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        const auto Id = Fix.Sources.tryAddSource("index.ink", "");
        ASSERT_TRUE(Id);
        const auto Module = Fix.Session->registerSourceModule("app", "app", "index.ink", false, *Id, nullptr);
        ASSERT_TRUE(Module);
        hir::HirModule Unit(Module->Index, "app");
        const hir::DefId Def{Module->Index, 1U};
        hir::MonomorphKey Instance;
        Instance.TemplateDef = Def;
        hir::HirFuncBody Base;
        Base.OwnerDef = Def;
        Base.IsFinalized = true;
        auto Wrapper = Base;
        Wrapper.WrapLayerDepth = 1U;
        auto Synthesized = Base;
        Synthesized.SynthTag = hir::SynthLifecycleTag::DropInPlace;
        auto Specialized = Base;
        Specialized.InstanceKey = &Instance;
        for (const auto* Body : {&Base, &Wrapper, &Synthesized, &Specialized})
        {
            Unit.addConcreteFunction(Body);
        }
        const std::array<sema::ModuleId, 1> Modules = {*Module};
        const std::array<const hir::HirModule*, 1> Units = {&Unit};
        sema::ReachabilityCollector Reachability(*Fix.Session);
        ASSERT_TRUE(Reachability.collectPackageReachability(Modules, Units, {}, {}, std::nullopt));
        EXPECT_EQ(Reachability.findBody({Def}), &Base);
        EXPECT_EQ(Reachability.findBody({Def, nullptr, 1U}), &Wrapper);
        EXPECT_EQ(Reachability.findBody({Def, nullptr, 0U, hir::SynthLifecycleTag::DropInPlace}), &Synthesized);
        EXPECT_EQ(Reachability.findBody({Def, &Instance}), &Specialized);
        ASSERT_TRUE(Reachability.collectPackageReachability(Modules, {}, {}, {}, std::nullopt));
        EXPECT_EQ(Reachability.findBody({Def}), nullptr);
        EXPECT_EQ(Reachability.findBody({Def, &Instance}), nullptr);
    }

    // Validate the complete compact payload before declaring any machine symbol, with both conflicting origins attached.
    TEST(CodeGenBackendTest, RejectsCompactSymbolCollisions)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        Fix.ExtraSymbols.push_back({"_INK_collision", {1U}, {}, {}, {}});
        Fix.ExtraSymbols.push_back({"_INK_collision", {2U}, {}, {}, {}});
        const auto Result = Fix.compileSourceAndEmitObj("public func f() -> i32 { return 3; }");
        INK_ASSERT_ERROR_DIAGNOSTIC(Result, CodeGenProgramLinkConflict);
        EXPECT_EQ(Result.error().Related.size(), 1U);
    }

    // The two source entry points must stop at the same failed phase and preserve the registration diagnostic.
    TEST(CodeGenBackendTest, SourceFixtureStopsAtTheFirstFailedStage)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Host, toolchain::driver::TargetSpecResolver::resolve({}));
        const std::pair<const char*, const char*> Cases[] = {
            {"\xFF", "tokenization"},
            {"public func broken(", "parsing"},
            {"public func f() -> i32 { return missing; }", "semantic analysis"},
        };
        for (const auto& [Source, Stage] : Cases)
        {
            SCOPED_TRACE(Stage);
            SourceCodegenFixture Package(Host);
            const auto Result = Package.compileSourceAndEmitPackage(Source, CodeGenOptLevel::O0, {});
            ASSERT_FALSE(Result);
            EXPECT_THAT(core::formatDiagnosticMessage(Result.error()).Message, ::testing::HasSubstr(Stage));
            EXPECT_TRUE(Package.Driver);
            SourceCodegenFixture Object(Host);
            const auto ObjectResult = Object.compileSourceAndEmitObj(Source);
            ASSERT_FALSE(ObjectResult);
            EXPECT_EQ(ObjectResult.error(), Result.error());
        }

        SourceCodegenFixture Duplicate(Host);
        INK_ASSERT_OK_AND_ASSIGN(const auto Id, Duplicate.Sources.tryAddSource("first.ink", ""));
        ASSERT_TRUE(Duplicate.Session->registerSourceModule("app", "app", "first.ink", false, Id, nullptr));
        INK_ASSERT_ERROR_DIAGNOSTIC(Duplicate.compileSourceAndEmitPackage("public func f() -> void {}", CodeGenOptLevel::O0, {}), SemaModulePhysicalFileAlias);
    }

    // A native export can collide with an ordinary function after literal-prefix processing and target decoration.
    TEST(CodeGenBackendTest, RejectsMachineNameCollisions)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture First(HostSpec);
        const std::string Source = "public func diff(a: i32, b: i32) -> i32 { return a - b; }";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, First.compileSourceAndEmitObj(Source));
        const auto& Symbol = Output.DiffSymbol;
        ASSERT_FALSE(Symbol.empty());
        SourceCodegenFixture Second(HostSpec);
        const std::string Collision = Source + "\n#[abi(\"C\")] #[linkExport(\"" + Symbol + "\")] public func other() -> i32 { return 0; }";
        const auto Rejected = Second.compileSourceAndEmitObj(Collision);
        INK_ASSERT_ERROR_DIAGNOSTIC(Rejected, CodeGenProgramLinkConflict);
        EXPECT_EQ(Rejected.error().Related.size(), 1U);

        const std::string Import = Source + "\n#[abi(\"C\")] #[linkImport(\"" + Symbol + "\")] func other() -> i32;";
        for (const bool Used : {false, true})
        {
            SourceCodegenFixture Fix(HostSpec);
            const auto Result = Fix.compileSourceAndEmitPackage(Import + (Used ? " public func useOther() -> i32 { return other(); }" : ""), CodeGenOptLevel::O2, {});
            INK_ASSERT_ERROR_DIAGNOSTIC(Result, CodeGenProgramLinkConflict);
            ASSERT_EQ(Result.error().Related.size(), 1U);
            EXPECT_TRUE(Result.error().Source.valid());
            EXPECT_TRUE(Result.error().Related.front().Source.valid());
            EXPECT_NE(Result.error().Span, Result.error().Related.front().Span);
        }

        SourceCodegenFixture Shared(HostSpec);
        BackendOutputPaths Paths;
        Paths.CaptureLlvmIr = true;
        const std::string Neighbor = Symbol + "_extra";
        const std::string SharedImport = Source + "\n#[abi(\"C\")] #[linkImport(\"" + Neighbor + "\")] func first() -> i32;\n#[abi(\"C\")] #[linkImport(\"" + Neighbor + "\")] func second() -> i32;";
        INK_ASSERT_OK_AND_ASSIGN(const auto Result, Shared.compileSourceAndEmitPackage(SharedImport, CodeGenOptLevel::O0, Paths));
        EXPECT_TRUE(Result.Succeeded);
        EXPECT_FALSE(Result.EmittedLlvmIr.contains(Neighbor));
        EXPECT_FALSE(Shared.Driver);
    }

    // ffi-link-symbol. C signed and unsigned bytes are compatible only when their actual ABI attributes agree.
    TEST(CodeGenBackendTest, MatchesRuntimeByteExtensionsAtTheImportBoundary)
    {
        for (const auto* Triple : {"x86_64-unknown-linux-gnu", "i686-pc-windows-msvc", "arm64-apple-macosx11.0", "x86_64-pc-windows-msvc", "aarch64-unknown-linux-gnu"})
        {
            SCOPED_TRACE(Triple);
            INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = Triple}));
            const bool Extends = std::string_view(Triple) != "x86_64-pc-windows-msvc" && std::string_view(Triple) != "aarch64-unknown-linux-gnu";
            for (const auto* Type : {"i8", "u8"})
            {
                for (const bool Return : {true, false})
                {
                    SourceCodegenFixture Fix(Spec);
                    const auto Source = Return ? std::string(R"ink(#[abi("C")] #[linkImport("__ink_groups_drained")] func check(p:*i32) -> )ink") + Type + ";" : std::string(R"ink(#[abi("C")] #[linkImport("__ink_task_poll_child")] func check(p:*i32,q:*i32,r:*i32,c:)ink") + Type + ",s:*i32) -> u8;";
                    const auto Checked = Fix.checkSource(Source);
                    const bool Reject = Extends && std::string_view(Type) == "i8";
                    EXPECT_EQ(Checked.has_value(), !Reject);
                    if (Reject)
                    {
                        const auto& Diagnostics = Fix.Collector.diagnostics();
                        ASSERT_FALSE(Diagnostics.empty());
                        ink::test::expectDiagnostic(Diagnostics.back(), core::DiagnosticKind::SemaRuntimeEntryConflict);
                    }
                }
            }
        }
    }

    // Reject incompatible runtime imports in Sema and reuse compatible trap declarations in generated checks.
    TEST(CodeGenBackendTest, ValidatesReservedImportsAgainstRuntimeAbi)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        for (const auto* Declaration : {R"ink(#[abi("C")] #[linkImport("__ink_trap")] func bad() -> i32;)ink", R"ink(#[abi("C")] #[linkImport("__ink_string_copy")] var bad: i32;)ink"})
        {
            SourceCodegenFixture Fix(HostSpec);
            EXPECT_FALSE(Fix.compileSourceAndEmitObj(Declaration));
            const auto& Diagnostics = Fix.Collector.diagnostics();
            ASSERT_FALSE(Diagnostics.empty());
            ink::test::expectDiagnostic(Diagnostics.back(), core::DiagnosticKind::SemaRuntimeEntryConflict);
        }
        SourceCodegenFixture Fix(HostSpec);
        const auto* Valid = R"ink(
#[abi("C")] #[linkImport("__ink_trap")] func trap(code: u32) -> void;
public func callTrap(code: u32) -> void { trap(code); }
public func divide(x: i32, y: i32) -> i32 { return x / y; }
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Valid));
        EXPECT_TRUE(Output.PreOptIr.contains("__ink_trap"));
        EXPECT_FALSE(Output.PreOptIr.contains("__ink_trap.1"));
        EXPECT_TRUE(Output.PreOptIr.contains("noreturn"));
    }

#if INK_LLVM_HAS_X86
    // Unused explicit imports are checked against actual MSVC floating-point helpers, without reserving every candidate.
    TEST(CodeGenBackendTest, ChecksUnusedImportsAgainstActualHelpers)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Spec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-pc-windows-msvc"}));
        const std::string Wrong = R"ink(#[abi("C")] #[linkImport("_fltused")] func marker() -> i32;)ink";
        const std::string Valid = R"ink(#[abi("C")] #[linkImport("_fltused")] var marker: i32;)ink";
        const std::string Float = " public func add(a: f64, b: f64) -> f64 { return a + b; }";
        const std::string Integer = " public func add(a: i32, b: i32) -> i32 { return a + b; }";
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            BackendOutputPaths Paths;
            Paths.ObjectFilePath = Temp.path() / "helper.obj";
            Paths.CaptureLlvmIr = true;
            SourceCodegenFixture Conflict(Spec);
            const auto Rejected = Conflict.compileSourceAndEmitPackage(Wrong + Float, Level, Paths);
            INK_ASSERT_ERROR_DIAGNOSTIC(Rejected, CodeGenProgramLinkConflict);
            EXPECT_TRUE(Rejected.error().Source.valid());
            std::error_code Ec;
            EXPECT_FALSE(std::filesystem::exists(Paths.ObjectFilePath, Ec));
            EXPECT_FALSE(Ec);

            SourceCodegenFixture Unused(Spec);
            INK_ASSERT_OK_AND_ASSIGN(const auto Plain, Unused.compileSourceAndEmitPackage(Wrong + Integer, Level, Paths));
            EXPECT_TRUE(Plain.RequiredCompilerSupport.empty());
            EXPECT_FALSE(Plain.EmittedLlvmIr.contains("_fltused"));

            SourceCodegenFixture Compatible(Spec);
            INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Compatible.compileSourceAndEmitPackage(Valid + Float, Level, Paths));
            ASSERT_EQ(Emitted.RequiredCompilerSupport.size(), 1U);
            EXPECT_EQ(Emitted.RequiredCompilerSupport.front().HelperName, "_fltused");
        }
    }

    // The same declaration order and target cannot make constant IDs or manglers interchangeable between sessions.
    TEST(CodeGenBackendTest, RejectsForeignSessionOutputAndManglerBeforeEmission)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Host, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture A(Host);
        SourceCodegenFixture B(Host);
        INK_ASSERT_OK_AND_ASSIGN(auto First, A.checkSource("public func f() -> i32 { return 5; }"));
        INK_ASSERT_OK_AND_ASSIGN(auto Second, B.checkSource("public func f() -> i32 { return 13; }"));
        const auto Options = A.backendOptions(CodeGenOptLevel::O0);
        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Options));
        llvm::LLVMContext Context;
        llvm::Module Module("app", Context);
        Backend->configureModule(Module);
        sema::TypeKeyEncoder ForeignKeys(*B.Session);
        sema::SymbolMangler Mixed(*A.Session, ForeignKeys);
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedModules(Module, *A.Session, B.Driver->mangler(), First), CodeGenTargetInitFailed);
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedModules(Module, *A.Session, Mixed, First), CodeGenTargetInitFailed);
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedModules(Module, *A.Session, A.Driver->mangler(), Second), CodeGenTargetInitFailed);
        EXPECT_TRUE(Module.empty());
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        BackendOutputPaths Paths;
        Paths.ObjectFilePath = Temp.path() / "foreign.obj";
        const PackageSymbols Mismatched{*B.Session, First};
        INK_ASSERT_ERROR_DIAGNOSTIC(Backend->emitAotObjectFile(Module, Paths, nullptr, &Mismatched), CodeGenTargetInitFailed);
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedPackage("app", *A.Session, B.Driver->mangler(), First, Options, Paths), CodeGenTargetInitFailed);
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedPackage("app", *B.Session, First, Options, Paths), CodeGenTargetInitFailed);
        // Neither the original session nor the owner of the substituted index may emit a mixed package.
        First.Reachability.swap(Second.Reachability);
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedModules(Module, *A.Session, A.Driver->mangler(), First), CodeGenTargetInitFailed);
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedModules(Module, *B.Session, B.Driver->mangler(), First), CodeGenTargetInitFailed);
        EXPECT_TRUE(Module.empty());
        INK_ASSERT_ERROR_DIAGNOSTIC(Backend->emitAotObjectFile(Module, Paths, nullptr, &Mismatched), CodeGenTargetInitFailed);
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedPackage("app", *B.Session, First, Options, Paths), CodeGenTargetInitFailed);
        First.Reachability.swap(Second.Reachability);
        std::error_code Ec;
        EXPECT_FALSE(std::filesystem::exists(Paths.ObjectFilePath, Ec));
        EXPECT_FALSE(Ec);
        A.Driver.reset();
        Paths.CaptureLlvmIr = true;
        INK_ASSERT_OK_AND_ASSIGN(const auto Own, emitCheckedPackage("app", *A.Session, First, Options, Paths));
        ASSERT_TRUE(Own.Succeeded);
        EXPECT_TRUE(Own.EmittedLlvmIr.contains("ret i32 5"));
    }

    // A damaged body in a sealed plan is rejected before even its function declaration is installed.
    TEST(CodeGenBackendTest, RejectsInvalidPlannedBodyBeforeDeclaration)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto Host, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(Host);
        INK_ASSERT_OK_AND_ASSIGN(auto Output, Fix.checkSource("public func f() -> i32 { return 5; }"));
        ASSERT_EQ(Output.HirModules.size(), 1U);
        ASSERT_EQ(Output.HirModules.front()->functions().size(), 1U);
        auto Copy = *Output.HirModules.front()->functions().front();
        hir::HirModule Unit(Fix.Modules.front().Index, "app");
        Unit.addConcreteFunction(&Copy);
        const std::array<const hir::HirModule*, 1> Units = {&Unit};
        ASSERT_TRUE(Output.Reachability->collectPackageReachability(Fix.Modules, Units, {}, {}, std::nullopt));
        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Fix.backendOptions(CodeGenOptLevel::O0)));
        llvm::LLVMContext Context;
        llvm::Module Module("app", Context);
        Backend->configureModule(Module);
        Copy.IsFinalized = false;
        INK_ASSERT_ERROR_DIAGNOSTIC(emitCheckedModules(Module, *Fix.Session, Fix.Driver->mangler(), Output), CodeGenTargetInitFailed);
        EXPECT_TRUE(Module.empty());
        Copy.IsFinalized = true;
        Copy.RootBlock = nullptr;
        const auto Result = emitCheckedModules(Module, *Fix.Session, Fix.Driver->mangler(), Output);
        INK_ASSERT_ERROR_DIAGNOSTIC(Result, CodeGenTargetInitFailed);
        EXPECT_EQ(Result.error().Source, Copy.Source);
        EXPECT_EQ(Result.error().Span, Copy.Span);
        EXPECT_TRUE(Module.empty());
    }

    // Independent target specs cannot silently reinterpret a sealed usize signature or override an existing module layout.
    TEST(CodeGenBackendTest, RequiresCompatiblePackageAndModuleTargets)
    {
        using toolchain::driver::TargetSpecResolver;
        INK_ASSERT_OK_AND_ASSIGN(const auto Win32, TargetSpecResolver::resolve({.Triple = "i686-pc-windows-msvc"}));
        INK_ASSERT_OK_AND_ASSIGN(const auto Win64, TargetSpecResolver::resolve({.Triple = "x86_64-pc-windows-msvc"}));
        INK_ASSERT_OK_AND_ASSIGN(const auto Linux, TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"}));
        INK_ASSERT_OK_AND_ASSIGN(const auto Fma, TargetSpecResolver::resolve({.Triple = "x86_64-pc-windows-msvc", .MachineFeatures = {"+fma"}}));
        auto OtherAbi = Win64;
        target::TargetContextMetadata Metadata;
        Metadata.AbiEnvironment = Win64.Target.abiEnvironment();
        Metadata.AbiFlags = {"mismatch"};
        Metadata.Cpu = Win64.Target.cpu();
        const auto Changed = target::TargetContext::tryCreate(Win64.Target.arch(), Win64.Target.os(), Win64.Target.byteOrder(), true, std::move(Metadata));
        ASSERT_TRUE(Changed);
        OtherAbi.Target = *Changed;
        const auto* Source = R"ink(#[abi("C")] #[linkExport("identity")] public func f(x: usize) -> usize { return x; })ink";
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        BackendOutputPaths Paths;
        Paths.ObjectFilePath = Temp.path() / "mixed.obj";
        BackendOptions Options;
        Options.Target = Win64.Target;
        Options.NormalizedTriple = Win64.NormalizedTriple;
        ASSERT_EQ(Options.Target.pointerByteWidth(), 8U);
        ASSERT_EQ(Win32.Target.pointerByteWidth(), 4U);
        for (const auto* Spec : {&Win32, &Linux, &Fma, &std::as_const(OtherAbi)})
        {
            SourceCodegenFixture Fix(*Spec);
            ASSERT_NE(Fix.Session->target(), Options.Target);
            INK_ASSERT_ERROR_DIAGNOSTIC(Fix.compileSourceAndEmitPackage(Source, Options, Paths), CodeGenTargetInitFailed);
            EXPECT_FALSE(Fix.Driver);
        }

        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Options));
        llvm::LLVMContext Context;
        llvm::Module Module("mismatched", Context);
        Backend->configureModule(Module);
        auto WrongFormat = Options;
        WrongFormat.NormalizedTriple = "x86_64-pc-windows-msvc-macho";
        INK_ASSERT_ERROR_DIAGNOSTIC(BackendEmitter::create(WrongFormat), CodeGenTargetInitFailed);
        Module.setTargetTriple(llvm::Triple(WrongFormat.NormalizedTriple));
        INK_ASSERT_ERROR_DIAGNOSTIC(Backend->emitAotObjectFile(Module, Paths), CodeGenTargetInitFailed);
        EXPECT_EQ(Module.getTargetTriple().str(), WrongFormat.NormalizedTriple);
        Module.setTargetTriple(llvm::Triple(Linux.NormalizedTriple));
        INK_ASSERT_ERROR_DIAGNOSTIC(Backend->emitAotObjectFile(Module, Paths), CodeGenTargetInitFailed);
        EXPECT_EQ(Module.getTargetTriple().str(), Linux.NormalizedTriple);
        Backend->configureModule(Module);
        Module.setDataLayout("e-p:32:32");
        INK_ASSERT_ERROR_DIAGNOSTIC(Backend->emitAotObjectFile(Module, Paths), CodeGenTargetInitFailed);
        EXPECT_EQ(Module.getDataLayout().getPointerSizeInBits(), 32U);
        std::error_code Ec;
        EXPECT_FALSE(std::filesystem::exists(Paths.ObjectFilePath, Ec));
        EXPECT_FALSE(Ec);

        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            SourceCodegenFixture Compatible(Win64);
            Options.OptLevel = Level;
            Options.NormalizedTriple = "x86_64-windows-msvc";
            INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Compatible.compileSourceAndEmitPackage(Source, Options, Paths));
            EXPECT_TRUE(Emitted.Succeeded);
        }
    }

    // The i686 backend must report the exact COFF names of compiler-generated 64-bit division, remainder, and shift calls.
    TEST(CodeGenBackendTest, Win32DivisionContractsMatchCoffReferences)
    {
        toolchain::driver::TargetSpecInput Input;
        Input.Triple = "i686-pc-windows-msvc";
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve(Input);
        ASSERT_TRUE(Spec);
        BackendOptions Options;
        Options.Target = Spec->Target;
        Options.NormalizedTriple = Spec->NormalizedTriple;
        const auto Backend = BackendEmitter::create(Options);
        ASSERT_TRUE(Backend);
        llvm::LLVMContext Context;
        llvm::Module Module("win32", Context);
        (*Backend)->configureModule(Module);
        llvm::IRBuilder<> Builder(Context);
        auto* I64 = Builder.getInt64Ty();
        auto* Signature = llvm::FunctionType::get(I64, {I64, I64}, false);
        for (const auto Op : {llvm::Instruction::SDiv, llvm::Instruction::UDiv, llvm::Instruction::SRem, llvm::Instruction::URem, llvm::Instruction::Shl, llvm::Instruction::AShr, llvm::Instruction::LShr})
        {
            auto* Function = llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage, llvm::Instruction::getOpcodeName(Op), &Module);
            Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Function));
            Builder.CreateRet(Builder.CreateBinOp(Op, Function->getArg(0), Function->getArg(1)));
        }

        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        BackendOutputPaths Paths;
        Paths.ObjectFilePath = Temp.path() / "win32.obj";
        Paths.AsmPath = Temp.path() / "win32.s";
        const auto Emitted = (*Backend)->emitAotObjectFile(Module, Paths);
        ASSERT_TRUE(Emitted);
        EXPECT_EQ(Emitted->RequiredCompilerSupport, Emitted->AssemblyCompilerSupport);
        auto Object = llvm::object::ObjectFile::createObjectFile(pathString(Paths.ObjectFilePath));
        if (!Object)
        {
            FAIL() << llvm::toString(Object.takeError());
        }
        std::set<std::string> Undefined;
        for (const auto& Symbol : Object->getBinary()->symbols())
        {
            auto Flags = Symbol.getFlags();
            if (!Flags)
            {
                FAIL() << llvm::toString(Flags.takeError());
            }
            if ((*Flags & llvm::object::SymbolRef::SF_Undefined) != 0U)
            {
                auto Name = Symbol.getName();
                if (!Name)
                {
                    FAIL() << llvm::toString(Name.takeError());
                }
                Undefined.insert(Name->str());
            }
        }
        const std::set<std::string> Expected = {"__alldiv", "__aulldiv", "__allrem", "__aullrem"};
        EXPECT_EQ(Undefined, Expected);
        ASSERT_EQ(Emitted->RequiredCompilerSupport.size(), Expected.size());
        for (const auto& Ref : Emitted->RequiredCompilerSupport)
        {
            EXPECT_EQ(Undefined.erase(Ref.HelperName), 1U);
            EXPECT_EQ(Ref.LibraryName, "crt");
            EXPECT_FALSE(Ref.PhysicalContract.empty());
        }
        EXPECT_TRUE(Undefined.empty());

        // Verify Win32 64-bit shift helpers, FastCall security cookie, and cross-arch MSVC _fltused entries in TargetHelperTable.
        for (const std::string_view ShiftHelper : {"__allshl", "__allshr", "__aullshr"})
        {
            const auto Entry = hir::TargetHelperTable::findHelper(Spec->Target, ShiftHelper);
            ASSERT_TRUE(Entry.has_value()) << ShiftHelper;
            EXPECT_EQ(Entry->ProviderLibrary, hir::CompilerSupportLibraryKind::CrtRuntime);
            EXPECT_EQ(hir::compilerSupportLibraryName(Entry->ProviderLibrary), "crt");
            EXPECT_FALSE(hir::TargetHelperTable::encodeHelperPhysicalContract(Spec->Target, *Entry).empty());
        }
        const auto Win32Cookie = hir::TargetHelperTable::findHelper(Spec->Target, "@__security_check_cookie@4");
        ASSERT_TRUE(Win32Cookie.has_value());
        EXPECT_EQ(Win32Cookie->Signature.Abi, hir::AbiKind::FastCall);
        EXPECT_FALSE(hir::TargetHelperTable::findHelper(Spec->Target, "___security_check_cookie").has_value());

        toolchain::driver::TargetSpecInput Arm64MsvcInput;
        Arm64MsvcInput.Triple = "aarch64-pc-windows-msvc";
        const auto Arm64MsvcSpec = toolchain::driver::TargetSpecResolver::resolve(Arm64MsvcInput);
        ASSERT_TRUE(Arm64MsvcSpec);
        const auto Arm64Fltused = hir::TargetHelperTable::findHelper(Arm64MsvcSpec->Target, "_fltused");
        ASSERT_TRUE(Arm64Fltused.has_value());
        const auto Arm64Cookie = hir::TargetHelperTable::findHelper(Arm64MsvcSpec->Target, "__security_check_cookie");
        ASSERT_TRUE(Arm64Cookie.has_value());
        EXPECT_EQ(Arm64Cookie->Signature.Abi, hir::AbiKind::C);
    }
#endif

    // Each public optimization spelling round-trips. Invalid values and unsupported target modes fail before LLVM initialization.
    TEST(CodeGenBackendTest, RejectsUnsupportedOptionsWithoutTerminating)
    {
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        BackendOptions Options;
        Options.Target = Spec->Target;
        Options.NormalizedTriple = Spec->NormalizedTriple;
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O1, CodeGenOptLevel::O2, CodeGenOptLevel::O3, CodeGenOptLevel::Os, CodeGenOptLevel::Oz})
        {
            EXPECT_EQ(parseCodeGenOptLevel(codeGenOptLevelName(Level)), Level);
            Options.OptLevel = Level;
            const auto Backend = BackendEmitter::create(Options);
            ASSERT_TRUE(Backend);
            EXPECT_EQ((*Backend)->buildKey().OptLevel, Level);
        }
        EXPECT_FALSE(parseCodeGenOptLevel("O4"));
        EXPECT_FALSE(parseCodeGenOptLevel("-O2"));
        for (const auto Debug : {DebugInfoLevel::None, DebugInfoLevel::LineTablesOnly, DebugInfoLevel::Full})
        {
            Options.DebugInfo = Debug;
            const auto Backend = BackendEmitter::create(Options);
            ASSERT_TRUE(Backend);
            EXPECT_EQ((*Backend)->buildKey().DebugInfo, Debug);
        }
        Options.DebugInfo = DebugInfoLevel::None;
        Options.RelocModel = RelocModelKind::ROPI;
        EXPECT_FALSE(BackendEmitter::create(Options));
        Options.RelocModel = RelocModelKind::Default;
        Options.CodeModel = Spec->Target.arch() == target::TargetArch::AArch64 ? CodeModelKind::Medium : CodeModelKind::Tiny;
        INK_ASSERT_ERROR_DIAGNOSTIC(BackendEmitter::create(Options), CodeGenTargetInitFailed);
    }

    // A module without a reachable body never initializes a MachineFunction or its analysis state.
    TEST(CodeGenBackendTest, EmptyUnitHasNoMachineReferences)
    {
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        BackendOptions Options;
        Options.Target = Spec->Target;
        Options.NormalizedTriple = Spec->NormalizedTriple;
        const auto Backend = BackendEmitter::create(Options);
        ASSERT_TRUE(Backend);
        const auto Key = (*Backend)->buildKey();
        EXPECT_NE(Key.RelocModel, RelocModelKind::Default);
        EXPECT_NE(Key.CodeModel, CodeModelKind::Default);
        EXPECT_FALSE(Key.Cpu.empty());
        EXPECT_EQ(Key.Cpu, Spec->Target.cpu());

        llvm::LLVMContext Context;
        llvm::Module Module("empty", Context);
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        BackendOutputPaths Paths;
        Paths.ObjectFilePath = Temp.path() / "empty.obj";
        Paths.AsmPath = Temp.path() / "empty.s";
        const auto Emitted = (*Backend)->emitAotObjectFile(Module, Paths);
        ASSERT_TRUE(Emitted);
        EXPECT_TRUE(Emitted->RequiredCompilerSupport.empty());
        EXPECT_TRUE(Emitted->AssemblyCompilerSupport.empty());
        EXPECT_TRUE(Emitted->EmittedLlvmIr.empty());
        BackendOutputPaths Capture;
        Capture.CaptureLlvmIr = true;
        const auto Captured = (*Backend)->emitAotObjectFile(Module, Capture);
        ASSERT_TRUE(Captured);
        EXPECT_TRUE(Captured->EmittedLlvmIr.contains("ModuleID = 'empty'"));
        EXPECT_EQ(Captured->EmittedLlvmIr, BackendEmitter::printModuleIr(Module));
    }

    // Preserve only surviving compiler helpers, distinguish literal FFI imports and reject conflicting contracts before writing.
    TEST(CodeGenBackendTest, MachineHelperProvenanceAndCollision)
    {
        const auto Spec = toolchain::driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Spec);
        BackendOptions Options;
        Options.Target = Spec->Target;
        Options.NormalizedTriple = Spec->NormalizedTriple;
        Options.OptLevel = CodeGenOptLevel::O2;
        const auto Backend = BackendEmitter::create(Options);
        ASSERT_TRUE(Backend);
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const bool LeadingUnderscore = Options.Target.os() == target::TargetOS::MacOS || (Options.Target.os() == target::TargetOS::Windows && Options.Target.arch() == target::TargetArch::X86);
        const std::string Symbol = LeadingUnderscore ? "_memcpy" : "memcpy";
        for (const bool Retain : {false, true})
        {
            for (const bool Conflict : {false, true})
            {
                llvm::LLVMContext Context;
                llvm::Module Module("helper-intrinsic", Context);
                (*Backend)->configureModule(Module);
                llvm::IRBuilder<> Builder(Context);
                auto* Ptr = Builder.getPtrTy();
                auto* Size = Module.getDataLayout().getIntPtrType(Context);
                auto* Signature = llvm::FunctionType::get(Ptr, {Ptr, Ptr, Size}, false);
                auto* ImportType = Conflict ? llvm::FunctionType::get(Builder.getVoidTy(), false) : Signature;
                auto* Explicit = llvm::Function::Create(ImportType, llvm::GlobalValue::ExternalLinkage, "\x01" + Symbol, &Module);
                auto* Caller = llvm::Function::Create(Signature, llvm::GlobalValue::ExternalLinkage, "test_copy", &Module);
                Builder.SetInsertPoint(llvm::BasicBlock::Create(Context, "entry", Caller));
                if (Conflict)
                {
                    Builder.CreateCall(Explicit);
                }
                else
                {
                    Builder.CreateCall(Explicit, {Caller->getArg(0), Caller->getArg(1), Caller->getArg(2)});
                }
                llvm::Value* Length = Caller->getArg(2);
                if (!Retain)
                {
                    Length = llvm::ConstantInt::get(Size, 0);
                }
                Builder.CreateMemCpy(Caller->getArg(0), llvm::Align(1), Caller->getArg(1), llvm::Align(1), Length);
                Builder.CreateRet(Caller->getArg(0));
                BackendOutputPaths Paths;
                Paths.ObjectFilePath = Temp.path() / (std::to_string(Retain) + std::to_string(Conflict) + ".obj");
                const auto Emitted = (*Backend)->emitAotObjectFile(Module, Paths);
                if (Retain && Conflict)
                {
                    INK_ASSERT_ERROR_DIAGNOSTIC(Emitted, CodeGenProgramLinkConflict);
                    std::error_code Ec;
                    EXPECT_FALSE(std::filesystem::exists(Paths.ObjectFilePath, Ec));
                }
                else
                {
                    ASSERT_TRUE(Emitted);
                    EXPECT_EQ(Emitted->RequiredCompilerSupport.size(), Retain ? 1U : 0U);
                }
            }
        }
    }

    // Verify SSE requirements, triple agreement and retained IR declarations with concrete target helper contracts.
    TEST(CodeGenBackendTest, UnsupportedFloatPrecisionCpuDiagnosticAndCompilerSupportRefs)
    {
        // i686 with -sse,-sse2 cannot satisfy strict IEEE-754 single-rounding without soft-float -> INK-G0001.
        {
            toolchain::driver::TargetSpecInput SpecIn;
            SpecIn.Triple = "i686-pc-windows-msvc";
            SpecIn.MachineFeatures = {"-sse", "-sse2"};
            const auto Resolved = toolchain::driver::TargetSpecResolver::resolve(SpecIn);
            ASSERT_TRUE(Resolved.has_value());

            BackendOptions Opts;
            Opts.Target = Resolved->Target;
            Opts.NormalizedTriple = Resolved->NormalizedTriple;

            INK_ASSERT_ERROR_DIAGNOSTIC(BackendEmitter::create(Opts), CodeGenTargetInitFailed);
        }

        // A semantic target cannot be paired with an incompatible machine triple.
        {
            const auto HostSpec = toolchain::driver::TargetSpecResolver::resolve(toolchain::driver::TargetSpecInput{});
            ASSERT_TRUE(HostSpec.has_value());
            BackendOptions Opts;
            Opts.Target = HostSpec->Target;
            Opts.NormalizedTriple = HostSpec->Target.arch() == target::TargetArch::X86 ? "x86_64-pc-windows-msvc" : "i686-pc-windows-msvc";

            INK_ASSERT_ERROR_DIAGNOSTIC(BackendEmitter::create(Opts), CodeGenTargetInitFailed);
        }

        // Real retained helper call ("memcpy") is collected in RequiredCompilerSupport while unused or explicit FFI ('\01') declarations are ignored.
        {
            const auto HostSpec = toolchain::driver::TargetSpecResolver::resolve(toolchain::driver::TargetSpecInput{});
            ASSERT_TRUE(HostSpec.has_value());
            BackendOptions Opts;
            Opts.Target = HostSpec->Target;
            Opts.NormalizedTriple = HostSpec->NormalizedTriple;

            const auto Backend = BackendEmitter::create(Opts);
            ASSERT_TRUE(Backend.has_value());

            llvm::LLVMContext Ctx;
            llvm::Module Mod("helper_test", Ctx);
            (*Backend)->configureModule(Mod);

            llvm::Type* PtrTy = llvm::PointerType::getUnqual(Ctx);
            llvm::Type* I64Ty = Mod.getDataLayout().getIntPtrType(Ctx);
            llvm::FunctionType* MemcpyTy = llvm::FunctionType::get(PtrTy, {PtrTy, PtrTy, I64Ty}, false);
            llvm::Function* UsedMemcpy = llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "memcpy", &Mod);
            static_cast<void>(llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "memmove", &Mod)); // Unused!
            llvm::Function* ExplicitFfi = llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "\x01memset", &Mod);

            llvm::Function* Caller = llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "caller", &Mod);
            llvm::BasicBlock* BB = llvm::BasicBlock::Create(Ctx, "entry", Caller);
            // The incomplete function has no terminator. The library must reject it before code generation.
            INK_ASSERT_ICE((*Backend)->runMiddleEndOptimizations(Mod), CodeGenMiddleEndOptFailed, ::testing::HasSubstr("does not have terminator"));
            core::DiagnosticEngine Diagnostics;
            INK_ASSERT_ICE(static_cast<void>((*Backend)->emitAotObjectFile(Mod, {}, &Diagnostics)), CodeGenMiddleEndOptFailed, ::testing::HasSubstr("does not have terminator"));
            INK_ASSERT_ICE((*Backend)->runMiddleEndOptimizations(Mod, &Diagnostics), CodeGenMiddleEndOptFailed, ::testing::HasSubstr("does not have terminator"));
            llvm::IRBuilder<> Builder(BB);
            Builder.CreateCall(ExplicitFfi, {Caller->getArg(0), Caller->getArg(1), Caller->getArg(2)});
            llvm::Value* Res = Builder.CreateCall(UsedMemcpy, {Caller->getArg(0), Caller->getArg(1), Caller->getArg(2)});
            Builder.CreateRet(Res);

            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            BackendOutputPaths Paths;
            Paths.ObjectFilePath = Temp.path() / "helpers.obj";
            Paths.AsmPath = Temp.path() / "helpers.s";
            const auto Emitted = (*Backend)->emitAotObjectFile(Mod, Paths);
            ASSERT_TRUE(Emitted);
            EXPECT_TRUE(ExplicitFfi->hasFnAttribute(llvm::Attribute::NoBuiltin));
            const auto& Refs = Emitted->RequiredCompilerSupport;
            ASSERT_EQ(Refs.size(), 1U);
            const bool LeadingUnderscore = Opts.Target.os() == target::TargetOS::MacOS || (Opts.Target.os() == target::TargetOS::Windows && Opts.Target.arch() == target::TargetArch::X86);
            EXPECT_EQ(Refs[0].HelperName, LeadingUnderscore ? "_memcpy" : "memcpy");
            EXPECT_FALSE(Refs[0].PhysicalContract.empty());
            EXPECT_EQ(Refs, Emitted->AssemblyCompilerSupport);

            BackendOutputPaths Invalid;
            Invalid.LlvmIrPath = Temp.path();
            INK_ASSERT_ERROR_DIAGNOSTIC((*Backend)->emitAotObjectFile(Mod, Invalid), CodeGenArtifactWriteFailed);

            Opts.NativeProviders.push_back({"memcpy", target::NativeProviderKind::Static, "crt"});
            INK_ASSERT_ERROR_DIAGNOSTIC(BackendEmitter::create(Opts), CodeGenTargetInitFailed);
        }
    }

    // Exported FFI definitions must not be penalized with nobuiltin, while FFI import declarations retain nobuiltin, and integer switches emit LLVM SwitchInst.
    TEST(CodeGenBackendTest, ExportedFfiDefinitionOmitsNoBuiltinAndSwitchUsesSwitchInst)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        const std::string Source = R"ink(
#[abi("C")] #[linkImport("ext_hook")]
func extHook(x: i32) -> i32;
#[abi("C")] #[linkExport("ink_switch_entry")]
public func dispatch(x: i32) -> i32
{
    switch (x)
    {
        case 1: { return extHook(10); }
        case 2: { return 20; }
        case 3: { return 30; }
        default: { return 40; }
    }
}
)ink";
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Temp.path() / "sw.obj"));
        EXPECT_TRUE(Output.PreOptIr.contains("switch i32 ")) << Output.PreOptIr;

        // Parse back or inspect function attributes in PostOptIr: ext_hook declaration gets nobuiltin, ink_switch_entry definition does not.
        BackendOptions Opts;
        Opts.Target = HostSpec.Target;
        Opts.NormalizedTriple = HostSpec.NormalizedTriple;
        const auto Backend = BackendEmitter::create(Opts);
        ASSERT_TRUE(Backend);
        llvm::LLVMContext Ctx;
        llvm::Module Mod("nobuiltin_check", Ctx);
        (*Backend)->configureModule(Mod);
        auto* VoidFnTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), false);
        auto* ImportDecl = llvm::Function::Create(VoidFnTy, llvm::GlobalValue::ExternalLinkage, "\x01imp_fn", &Mod);
        auto* ExportDef = llvm::Function::Create(VoidFnTy, llvm::GlobalValue::ExternalLinkage, "\x01exp_fn", &Mod);
        llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Ctx, "entry", ExportDef));
        Builder.CreateCall(ImportDecl);
        Builder.CreateRetVoid();
        (*Backend)->runMiddleEndOptimizations(Mod);
        EXPECT_TRUE(ImportDecl->hasFnAttribute(llvm::Attribute::NoBuiltin));
        EXPECT_FALSE(ExportDef->hasFnAttribute(llvm::Attribute::NoBuiltin));
    }

#if INK_LLVM_HAS_X86
    // Linux Default relocation model resolves to PIC before supportsModels, so Kernel code model with Default relocation is rejected.
    TEST(CodeGenBackendTest, DefaultRelocModelResolvesBeforeSupportCheck)
    {
        toolchain::driver::TargetSpecInput SpecIn;
        SpecIn.Triple = "x86_64-unknown-linux-gnu";
        const auto LinuxSpec = toolchain::driver::TargetSpecResolver::resolve(SpecIn);
        ASSERT_TRUE(LinuxSpec);
        BackendOptions Opts;
        Opts.Target = LinuxSpec->Target;
        Opts.NormalizedTriple = LinuxSpec->NormalizedTriple;
        Opts.CodeModel = CodeModelKind::Kernel;
        Opts.RelocModel = RelocModelKind::Default;
        // Kernel code model requires Static relocation; resolving Default -> PIC first must reject it cleanly.
        INK_ASSERT_ERROR_DIAGNOSTIC(BackendEmitter::create(Opts), CodeGenTargetInitFailed);
    }
#endif

    // Drop the old and final string values and preserve the unreachable default of an exhaustive boolean switch.
    TEST(CodeGenBackendTest, DropsUpdatedStringSlotAndEmitsUnreachableForExhaustiveSwitch)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        {
            SourceCodegenFixture Fix(HostSpec);
            const std::string Source = R"ink(
public func f() -> i32
{
    var s: string = "a";
    s = "b";
    return 1;
}
)ink";
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source));
            EXPECT_FALSE(Fix.Collector.hasErrors());
            std::size_t Releases = 0U;
            std::string_view Ir(Output.PreOptIr);
            while (!Ir.empty())
            {
                const auto Line = Ir.substr(0U, Ir.find('\n'));
                Releases += Line.contains("call void @") && Line.contains("__ink_string_free") && Line.contains("(ptr %s)");
                Ir.remove_prefix(Line.size() + static_cast<std::size_t>(Line.size() < Ir.size()));
            }
            EXPECT_EQ(Releases, 2U) << Output.PreOptIr;
        }

        {
            SourceCodegenFixture Fix(HostSpec);
            const std::string Source = R"ink(
public func boolCode(flag: bool) -> i32
{
    switch (flag)
    {
        case true: { return 1; }
        case false: { return 2; }
    }
}
)ink";
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source));
            EXPECT_TRUE(Output.PreOptIr.contains("switch.unreachable:")) << Output.PreOptIr;
            EXPECT_TRUE(Output.PreOptIr.contains("unreachable")) << Output.PreOptIr;
        }
    }

    // Verify TargetHelperTable/SupportTracker platform boundaries (CompilerSupportAbi::C, MingwX86 ___chkstk_ms, Unknown OS freestanding, custom-register ABI rejection) and FunctionEmitter loop/switch/conditional IR quality.
    TEST(CodeGenBackendTest, SupportTrackerPlatformBoundariesAndCleanControlFlowIr)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        // 1) TargetHelperTable platform boundaries.
        {
            const auto MingwX86 = toolchain::driver::TargetSpecResolver::resolve({.Triple = "i686-pc-windows-gnu"});
            ASSERT_TRUE(MingwX86);
            EXPECT_TRUE(hir::TargetHelperTable::findHelper(MingwX86->Target, "____chkstk_ms").has_value());
            EXPECT_TRUE(hir::TargetHelperTable::findHelper(MingwX86->Target, "__alloca").has_value());

            const auto UnknownOs = target::TargetContext::tryCreate(target::TargetArch::X86_64, target::TargetOS::Unknown, target::ByteOrder::LittleEndian, true, {});
            ASSERT_TRUE(UnknownOs);
            EXPECT_FALSE(hir::TargetHelperTable::findHelper(*UnknownOs, "bcmp").has_value());
            EXPECT_TRUE(hir::TargetHelperTable::findHelper(*UnknownOs, "memcpy").has_value());
        }

#if INK_LLVM_HAS_X86
        // 2) memcpy reports CompilerSupportAbi::C, while explicit C-ABI _allshl import on Win32 x86 conflicts with custom register ABI.
        {
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            const auto LinuxSpec = toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"});
            ASSERT_TRUE(LinuxSpec);
            BackendOptions Opts;
            Opts.Target = LinuxSpec->Target;
            Opts.NormalizedTriple = LinuxSpec->NormalizedTriple;
            const auto Backend = BackendEmitter::create(Opts);
            ASSERT_TRUE(Backend);

            llvm::LLVMContext Ctx;
            llvm::Module Mod("memcpy_abi", Ctx);
            (*Backend)->configureModule(Mod);
            auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
            auto* I64Ty = llvm::Type::getInt64Ty(Ctx);
            auto* MemcpyTy = llvm::FunctionType::get(PtrTy, {PtrTy, PtrTy, I64Ty}, false);
            auto* MemcpyFn = llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "memcpy", &Mod);
            auto* Wrapper = llvm::Function::Create(MemcpyTy, llvm::GlobalValue::ExternalLinkage, "wrap_copy", &Mod);
            llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Ctx, "entry", Wrapper));
            Builder.CreateRet(Builder.CreateCall(MemcpyFn, {Wrapper->getArg(0), Wrapper->getArg(1), Wrapper->getArg(2)}));

            BackendOutputPaths Paths;
            Paths.ObjectFilePath = Temp.path() / "memcpy_abi.obj";
            const auto Res = (*Backend)->emitAotObjectFile(Mod, Paths);
            ASSERT_TRUE(Res.has_value());
            ASSERT_EQ(Res->RequiredCompilerSupport.size(), 1U);
            EXPECT_EQ(Res->RequiredCompilerSupport.front().HelperName, "memcpy");
            EXPECT_EQ(Res->RequiredCompilerSupport.front().RequiredAbi, inkmeta::CompilerSupportAbi::C);
        }
        {
            ink::test::TemporaryDirectory Temp;
            ASSERT_FALSE(Temp.path().empty());
            const auto Win64Spec = toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-pc-windows-msvc"});
            ASSERT_TRUE(Win64Spec);
            BackendOptions Opts;
            Opts.Target = Win64Spec->Target;
            Opts.NormalizedTriple = Win64Spec->NormalizedTriple;
            const auto Backend = BackendEmitter::create(Opts);
            ASSERT_TRUE(Backend);

            llvm::LLVMContext Ctx;
            llvm::Module Mod("chkstk_conflict", Ctx);
            (*Backend)->configureModule(Mod);
            auto* VoidTy = llvm::Type::getVoidTy(Ctx);
            auto* ChkstkTy = llvm::FunctionType::get(VoidTy, false);
            // Explicit C import colliding with MSVC custom-register helper __chkstk must be rejected with INK-G0005.
            static_cast<void>(llvm::Function::Create(ChkstkTy, llvm::GlobalValue::ExternalLinkage, "\x01__chkstk", &Mod));
            auto* BigFrameFn = llvm::Function::Create(ChkstkTy, llvm::GlobalValue::ExternalLinkage, "big_frame", &Mod);
            llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Ctx, "entry", BigFrameFn));
            auto* ArrTy = llvm::ArrayType::get(llvm::Type::getInt8Ty(Ctx), 8192U);
            auto* Slot = Builder.CreateAlloca(ArrTy);
            Builder.CreateStore(llvm::ConstantInt::get(llvm::Type::getInt8Ty(Ctx), 1U), Slot, true);
            Builder.CreateRetVoid();

            BackendOutputPaths Paths;
            Paths.ObjectFilePath = Temp.path() / "chkstk_conflict.obj";
            INK_ASSERT_ERROR_DIAGNOSTIC((*Backend)->emitAotObjectFile(Mod, Paths), CodeGenProgramLinkConflict);
        }
#endif

        // 3) Diverging loops omit dead exit/cond blocks, exhaustive switch with default emits unreachable, and aligned conditional places preserve natural alignment.
        {
            SourceCodegenFixture Fix(HostSpec);
            const std::string Source = R"ink(
public func infLoop() -> void
{
    for (;;) {}
}
public func doRet(c: bool) -> i32
{
    do { return 1; } while (c);
}
public func exhaustiveWithDefault(flag: bool) -> i32
{
    switch (flag)
    {
        case true: { return 1; }
        case false: { return 2; }
        default: { return 3; }
    }
}
public func condPlace(flag: bool, a: *i32, b: *i32) -> i32
{
    (if (flag) *a else *b) = 7;
    return if (flag) *a else *b;
}
)ink";
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source));
            const auto& Pre = Output.PreOptIr;
            EXPECT_FALSE(Pre.contains("for.end:")) << Pre;
            EXPECT_FALSE(Pre.contains("do.cond:")) << Pre;
            EXPECT_FALSE(Pre.contains("do.end:")) << Pre;
            EXPECT_FALSE(Pre.contains("switch.default:")) << Pre;
            EXPECT_TRUE(Pre.contains("switch.unreachable:")) << Pre;
            EXPECT_TRUE(Pre.contains("store i32 7, ptr ")) << Pre;
            EXPECT_TRUE(Pre.contains(", align 4")) << Pre;
        }

        // 4) Promoted private ExternalStrong helpers emit hidden visibility on ELF/Mach-O, LinkOnceOdr attaches COMDAT on ELF/COFF but not Mach-O, and lowerConstantValue rejects signed/unsigned mismatches.
        {
            SourceCodegenFixture Fix(HostSpec);
            const std::string Source = R"ink(
func helper(a: i32) -> i32 { return a + 1; }
public func entry(a: i32) -> i32 { return helper(a); }
)ink";
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source));
            EXPECT_TRUE(Output.PreOptIr.contains("define hidden ")) << Output.PreOptIr;

            llvm::LLVMContext Ctx;
            auto* VoidFnTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), false);
            llvm::Module ElfMod("elf_comdat", Ctx);
            ElfMod.setTargetTriple(llvm::Triple("x86_64-unknown-linux-gnu"));
            auto* ElfFn = llvm::Function::Create(VoidFnTy, llvm::GlobalValue::LinkOnceODRLinkage, "odr_fn", &ElfMod);
            GlobalDataEmitter::applyVisibilityAndComdat(ElfMod, *ElfFn, sema::MachineLinkageKind::LinkOnceOdr, false, frontend::ast::VisibilityKind::Public);
            EXPECT_NE(ElfFn->getComdat(), nullptr);

            llvm::Module MachMod("macho_comdat", Ctx);
            MachMod.setTargetTriple(llvm::Triple("aarch64-apple-macosx"));
            auto* MachFn = llvm::Function::Create(VoidFnTy, llvm::GlobalValue::LinkOnceODRLinkage, "odr_fn", &MachMod);
            GlobalDataEmitter::applyVisibilityAndComdat(MachMod, *MachFn, sema::MachineLinkageKind::LinkOnceOdr, false, frontend::ast::VisibilityKind::Public);
            EXPECT_EQ(MachFn->getComdat(), nullptr);

            // lowerConstantValue rejects signed ComptimeValue lowered as unsigned type and vice versa.
            auto& Types = Fix.Session->typeTable();
            auto& Layouts = Fix.Session->layoutTable();
            AbiLowering Abi(Ctx, Types, Layouts);
            sema::TypeKeyEncoder Keys(*Fix.Session);
            sema::SymbolMangler Mangler(*Fix.Session, Keys);
            sema::RuntimeReflectPlan Reflect;
            GlobalDataEmitter Globals(ElfMod, *Fix.Session, Mangler, Abi, Reflect);
            const hir::TypeId I32 = Types.builtinInt(32U, hir::Signedness::Signed);
            const hir::TypeId U32 = Types.builtinInt(32U, hir::Signedness::Unsigned);
            const auto SignedFive = Fix.Session->constValPool().intern(sema::ComptimeValue::makeSignedInt(I32, *core::IntegerBits::fromSigned(32U, 5)));
            const auto UnsignedFive = Fix.Session->constValPool().intern(sema::ComptimeValue::makeUnsignedInt(U32, *core::IntegerBits::fromUnsigned(32U, 5U)));
            EXPECT_NE(Globals.lowerConstantValue(SignedFive, I32), nullptr);
            EXPECT_EQ(Globals.lowerConstantValue(SignedFive, U32), nullptr);
            EXPECT_NE(Globals.lowerConstantValue(UnsignedFive, U32), nullptr);
            EXPECT_EQ(Globals.lowerConstantValue(UnsignedFive, I32), nullptr);
        }
    }
} // namespace ink::codegen::test
