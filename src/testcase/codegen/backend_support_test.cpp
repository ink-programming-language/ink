#include "codegen_test_helpers.h"

#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>

#include <array>
#include <set>

namespace ink::codegen::test
{
    // Discarding an expression result cannot hide unsupported callback dispatch or a structural string comparison.
    TEST(CodeGenBackendTest, RejectsUnsupportedDispatchAndStringSwitchBeforeEmission)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto* Source : {"public func f(cb: func() -> void) -> i32 { cb(); return 3; }", R"ink(public func f(s: string) -> i32 { switch (s) { case "a": { return 1; } default: { return 2; } } })ink"})
        {
            SourceCodegenFixture Fix(HostSpec);
            std::string Pre;
            std::string Post;
            std::string Symbol;
            const auto Obj = Temp.path() / "unsupported.obj";
            EXPECT_FALSE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Obj, Pre, Post, Symbol));
            ASSERT_TRUE(Fix.EmitError) << Source;
            ink::test::expectDiagnostic(*Fix.EmitError, core::DiagnosticKind::CodeGenTargetInitFailed);
            EXPECT_TRUE(Fix.EmitError->Source.valid());
            std::error_code Ec;
            EXPECT_FALSE(std::filesystem::exists(Obj, Ec));
        }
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
        std::string Pre;
        std::string Post;
        std::string Symbol;
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        EXPECT_NE(Pre.find("label %do.body, label %do.end"), std::string::npos) << Pre;
        EXPECT_NE(Pre.find("label %for.body, label %for.end"), std::string::npos) << Pre;
        const auto FirstStep = Pre.find("br label %for.step");
        ASSERT_NE(FirstStep, std::string::npos) << Pre;
        EXPECT_NE(Pre.find("br label %for.step", FirstStep + 1U), std::string::npos) << Pre;
    }

    // External linkage propagates through private chains and cycles without duplicating or retaining unrelated definitions.
    TEST(CodeGenBackendTest, PropagatesExternalLinkageThroughPrivateCycle)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Fix(HostSpec);
        std::string Pre;
        std::string Post;
        std::string Symbol;
        const auto* Source = R"ink(
func unused(x: i32) -> i32 { return x; }
func h(x: i32) -> i32 { if (x == 0) { return 0; } return g(x - 1); }
func g(x: i32) -> i32 { return h(x); }
public func f(x: i32) -> i32 { return g(x); }
)ink";
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        EXPECT_EQ(Pre.find("define internal"), std::string::npos);
        const auto& Mangler = Fix.Driver->mangler();
        for (const auto& Decl : Fix.Session->declHeadersInModule(Fix.Modules.front()))
        {
            const auto Name = core::NamePool::instance().text(Decl.Name);
            const auto Mangled = Mangler.mangleFunction(Decl.Def, nullptr);
            EXPECT_EQ(Pre.find(Mangled) == std::string::npos, Name == "unused") << Name;
        }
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
        std::string Pre;
        std::string Post;
        std::string Symbol;
        EXPECT_FALSE(Fix.compileSourceAndEmitObj("public func f() -> i32 { return 3; }", CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        ASSERT_TRUE(Fix.EmitError);
        ink::test::expectDiagnostic(*Fix.EmitError, core::DiagnosticKind::CodeGenProgramLinkConflict);
        EXPECT_EQ(Fix.EmitError->Related.size(), 1U);
    }

    // A native export can collide with an ordinary function after literal-prefix processing and target decoration.
    TEST(CodeGenBackendTest, RejectsMachineNameCollisions)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture First(HostSpec);
        std::string Pre;
        std::string Post;
        std::string Symbol;
        const std::string Source = "public func diff(a: i32, b: i32) -> i32 { return a - b; }";
        ASSERT_TRUE(First.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        ASSERT_FALSE(Symbol.empty());
        SourceCodegenFixture Second(HostSpec);
        const std::string Collision = Source + "\n#[abi(\"C\")] #[linkExport(\"" + Symbol + "\")] public func other() -> i32 { return 0; }";
        EXPECT_FALSE(Second.compileSourceAndEmitObj(Collision, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        ASSERT_TRUE(Second.EmitError);
        ink::test::expectDiagnostic(*Second.EmitError, core::DiagnosticKind::CodeGenProgramLinkConflict);
        EXPECT_EQ(Second.EmitError->Related.size(), 1U);
    }

    // Reject incompatible runtime imports in Sema and reuse compatible trap declarations in generated checks.
    TEST(CodeGenBackendTest, ValidatesReservedImportsAgainstRuntimeAbi)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        std::string Pre;
        std::string Post;
        std::string Symbol;
        for (const auto* Declaration : {R"ink(#[abi("C")] #[linkImport("__ink_trap")] func bad() -> i32;)ink", R"ink(#[abi("C")] #[linkImport("__ink_string_copy")] var bad: i32;)ink"})
        {
            SourceCodegenFixture Fix(HostSpec);
            EXPECT_FALSE(Fix.compileSourceAndEmitObj(Declaration, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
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
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Valid, CodeGenOptLevel::O0, {}, Pre, Post, Symbol));
        EXPECT_NE(Pre.find("__ink_trap"), std::string::npos);
        EXPECT_EQ(Pre.find("__ink_trap.1"), std::string::npos);
        EXPECT_NE(Pre.find("noreturn"), std::string::npos);
    }

#if INK_LLVM_HAS_X86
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
        for (const auto Debug : {DebugInfoLevel::LineTablesOnly, DebugInfoLevel::Full})
        {
            Options.DebugInfo = Debug;
            INK_ASSERT_ERROR_DIAGNOSTIC(BackendEmitter::create(Options), CodeGenTargetInitFailed);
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
        std::string Pre;
        std::string Post;
        std::string DiffSym;
        ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, Temp.path() / "sw.obj", Pre, Post, DiffSym));
        EXPECT_NE(Pre.find("switch i32 "), std::string::npos) << Pre;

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

    // Stage 1 CodeGen explicitly rejects non-trivial runtime local slots and assignments (e.g. string) with INK-G0001 instead of silently miscompiling drops, and emits unreachable for exhaustive boolean switches.
    TEST(CodeGenBackendTest, RejectsNonTrivialStringSlotAndEmitsUnreachableForExhaustiveSwitch)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        {
            SourceCodegenFixture Fix(HostSpec);
            std::string Pre;
            std::string Post;
            std::string DiffSym;
            const std::string Source = R"ink(
public func f() -> i32
{
    var s: string = "a";
    s = "b";
    return 1;
}
)ink";
            EXPECT_FALSE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, {}, Pre, Post, DiffSym));
            ASSERT_TRUE(Fix.EmitError);
            ink::test::expectDiagnostic(*Fix.EmitError, core::DiagnosticKind::CodeGenTargetInitFailed);
        }

        {
            SourceCodegenFixture Fix(HostSpec);
            std::string Pre;
            std::string Post;
            std::string DiffSym;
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
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, {}, Pre, Post, DiffSym));
            EXPECT_NE(Pre.find("switch.unreachable:"), std::string::npos) << Pre;
            EXPECT_NE(Pre.find("unreachable"), std::string::npos) << Pre;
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
            const auto Res = (*Backend)->emitAotObjectFile(Mod, Paths, nullptr, false);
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
            INK_ASSERT_ERROR_DIAGNOSTIC((*Backend)->emitAotObjectFile(Mod, Paths, nullptr, false), CodeGenProgramLinkConflict);
        }
#endif

        // 3) Diverging loops omit dead exit/cond blocks, exhaustive switch with default emits unreachable, and aligned conditional places preserve natural alignment.
        {
            SourceCodegenFixture Fix(HostSpec);
            std::string Pre;
            std::string Post;
            std::string DiffSym;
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
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, {}, Pre, Post, DiffSym));
            EXPECT_EQ(Pre.find("for.end:"), std::string::npos) << Pre;
            EXPECT_EQ(Pre.find("do.cond:"), std::string::npos) << Pre;
            EXPECT_EQ(Pre.find("do.end:"), std::string::npos) << Pre;
            EXPECT_EQ(Pre.find("switch.default:"), std::string::npos) << Pre;
            EXPECT_NE(Pre.find("switch.unreachable:"), std::string::npos) << Pre;
            EXPECT_NE(Pre.find("store i32 7, ptr "), std::string::npos) << Pre;
            EXPECT_NE(Pre.find(", align 4"), std::string::npos) << Pre;
        }

        // 4) Promoted private ExternalStrong helpers emit hidden visibility on ELF/Mach-O, LinkOnceOdr attaches COMDAT on ELF/COFF but not Mach-O, and lowerConstantValue rejects signed/unsigned mismatches.
        {
            SourceCodegenFixture Fix(HostSpec);
            std::string Pre;
            std::string Post;
            std::string DiffSym;
            const std::string Source = R"ink(
func helper(a: i32) -> i32 { return a + 1; }
public func entry(a: i32) -> i32 { return helper(a); }
)ink";
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, CodeGenOptLevel::O0, {}, Pre, Post, DiffSym));
            EXPECT_NE(Pre.find("define hidden "), std::string::npos) << Pre;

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
