#include "codegen_test_helpers.h"

#include "ink/core/support/macro_utils.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/Object/ObjectFile.h>

#include <set>
#include <string>

namespace ink::codegen::test
{
    namespace
    {
        std::set<std::string> readObjectSymbolNames(const std::filesystem::path& ObjPath)
        {
            std::set<std::string> Names;
            auto BinaryOrErr = llvm::object::createBinary(pathString(ObjPath));
            if (!BinaryOrErr)
            {
                llvm::consumeError(BinaryOrErr.takeError());
                return Names;
            }
            if (const auto* Obj = llvm::dyn_cast<llvm::object::ObjectFile>(BinaryOrErr->getBinary()))
            {
                for (const auto& Sym : Obj->symbols())
                {
                    if (auto NameOrErr = Sym.getName())
                    {
                        Names.insert(NameOrErr->str());
                    }
                    else
                    {
                        llvm::consumeError(NameOrErr.takeError());
                    }
                }
            }
            return Names;
        }

        const char* CustomAllocatorSource = R"ink(
struct BumpAlloc
{
    #[mutable] public var arena: array[u8, 4096];
    #[mutable] public var offset: usize;
    #[mutable] public var allocCalls: i32;
    #[mutable] public var freeCalls: i32;
    #[mutable] public var lastAllocSize: usize;
    #[mutable] public var lastAllocAlign: usize;
    #[mutable] public var lastFreeSize: usize;
    #[mutable] public var lastFreeAlign: usize;
    #[mutable] public var forceFail: bool;

    public func alloc(&const self, size: usize, align: usize) -> *u8
    {
        self.allocCalls += 1;
        self.lastAllocSize = size;
        self.lastAllocAlign = align;
        if (self.forceFail)
        {
            return nullptr;
        }
        const rem = self.offset % align;
        const start = if (rem == 0) self.offset else self.offset + (align - rem);
        if (start + size > 4096)
        {
            return nullptr;
        }
        self.offset = start + size;
        return &self.arena[start];
    }

    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void
    {
        self.freeCalls += 1;
        self.lastFreeSize = size;
        self.lastFreeAlign = align;
    }
}

#[globalAllocator]
const CustomHeap: BumpAlloc = BumpAlloc(arena = [0; 4096], offset = 0, allocCalls = 0, freeCalls = 0, lastAllocSize = 0, lastAllocAlign = 0, lastFreeSize = 0, lastFreeAlign = 0, forceFail = false);

#[align(16)]
struct AlignedPayload
{
    public var x: u64;
    public var y: u64;
}

#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    const p = new AlignedPayload(x = cast[u64](a), y = cast[u64](b));
    const sum = cast[i32](p->x + p->y);
    delete p;
    if (CustomHeap.allocCalls != 1 || CustomHeap.freeCalls != 1)
    {
        return -1;
    }
    if (CustomHeap.lastAllocSize != 16 || CustomHeap.lastAllocAlign != 16)
    {
        return -2;
    }
    if (CustomHeap.lastFreeSize != 16 || CustomHeap.lastFreeAlign != 16)
    {
        return -3;
    }
    return sum * 100 + CustomHeap.allocCalls * 10 + CustomHeap.freeCalls;
}
)ink";
    } // namespace

    // mem-new-delete / emitGlobalAllocatorBridge: defining package emits strong __ink_heap_alloc/__ink_heap_free overriding the default archive member, receives exact size/align, and executes at O0 and O2.
    TEST(Stage3AllocatorSymbolTest, CustomGlobalAllocatorBridgeOverridesDefaultAtO0AndO2)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Stem(codeGenOptLevelName(Level));
            SCOPED_TRACE(Stem);
            SourceCodegenFixture Fix(HostSpec);
            const auto Obj = Temp.path() / ("alloc-" + Stem + HostSpec.ObjectFileExtension);
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(CustomAllocatorSource, Level, Obj));
            EXPECT_TRUE(Output.PreOptIr.contains("define ptr @\"\\01__ink_heap_alloc\"") || Output.PreOptIr.contains("define ptr @\"\\01___ink_heap_alloc\"")) << Output.PreOptIr;
            EXPECT_TRUE(Output.PreOptIr.contains("define void @\"\\01__ink_heap_free\"") || Output.PreOptIr.contains("define void @\"\\01___ink_heap_free\"")) << Output.PreOptIr;
            expectEmittedObject(Obj);
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / ("alloc-" + Stem + HostSpec.ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_STAGE3_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {"value", "1311"}, InkHostSuccess);
#endif
        }
    }

    // mem-new-delete / emitGlobalAllocatorBridge: returning nullptr from an instantiated allocator triggers OutOfMemory trap in isolated process at O0 and O2.
    TEST(Stage3AllocatorSymbolTest, CustomGlobalAllocatorNullTrapsOutOfMemoryAtO0AndO2)
    {
        const std::string Source = R"ink(
template[T: type] struct FailingAlloc
{
    public var marker: T;
    public func alloc(&const self, size: usize, align: usize) -> *u8 { return nullptr; }
    public func free(&const self, ptr: *u8, size: usize, align: usize) -> void {}
}
#[globalAllocator]
const FailHeap: FailingAlloc[i32] = FailingAlloc[i32](marker = 0);
#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    const p = new i64(cast[i64](a + b));
    const v = cast[i32](*p);
    delete p;
    return v;
}
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Stem(codeGenOptLevelName(Level));
            SCOPED_TRACE(Stem);
            SourceCodegenFixture Fix(HostSpec);
            const auto Obj = Temp.path() / ("oom-" + Stem + HostSpec.ObjectFileExtension);
            ASSERT_TRUE(Fix.compileSourceAndEmitObj(Source, Level, Obj));
            expectEmittedObject(Obj);
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / ("oom-" + Stem + HostSpec.ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_STAGE3_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {"trap"}, InkHostTrapBase + static_cast<int>(hir::HirTrapKind::OutOfMemory));
#endif
        }
    }

    // mem-new-delete / arch-sema-emission: a package without a local #[globalAllocator] omits __ink_heap_alloc/__ink_heap_free definitions and falls back to the default allocator archive member.
    TEST(Stage3AllocatorSymbolTest, NonDefiningPackageFallsBackToDefaultAllocator)
    {
        const std::string Source = R"ink(
#[abi("C")]
#[linkExport("ink_sub")]
public func entry(a: i32, b: i32) -> i32
{
    const p = new i32(a - b);
    const r = *p;
    delete p;
    return r;
}
)ink";
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            const std::string Stem(codeGenOptLevelName(Level));
            SCOPED_TRACE(Stem);
            SourceCodegenFixture Fix(HostSpec);
            const auto Obj = Temp.path() / ("default-" + Stem + HostSpec.ObjectFileExtension);
            INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(Source, Level, Obj));
            EXPECT_FALSE(Output.PreOptIr.contains("define ptr @\"\\01__ink_heap_alloc\"")) << Output.PreOptIr;
            EXPECT_FALSE(Output.PreOptIr.contains("define void @\"\\01__ink_heap_free\"")) << Output.PreOptIr;
            expectEmittedObject(Obj);
#if INK_TEST_CAN_RUN_HOST
            const auto Exe = Temp.path() / ("default-" + Stem + HostSpec.ExecutableExtension);
            ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
            expectHostStatus(Exe, {"value", "5"}, InkHostSuccess);
#endif
        }
    }

    // ffi-link-symbol / arch-codegen-link-symbols (目标文件内的本地名字): colliding local `@example` avoids both explicit `@"\01example"` and occupied `example.local.1`, picking `example.local.2` independently of input order, while preserving distinct addresses at runtime.
    TEST(Stage3AllocatorSymbolTest, LocalNameCollisionAvoidanceIsOrderIndependentAndAddressDistinct)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        for (const auto Level : {CodeGenOptLevel::O0, CodeGenOptLevel::O2})
        {
            for (const bool Reversed : {false, true})
            {
                const std::string Stem = std::string(codeGenOptLevelName(Level)) + (Reversed ? "-rev" : "-fwd");
                SCOPED_TRACE(Stem);
                BackendOptions Opts;
                Opts.Target = HostSpec.Target;
                Opts.NormalizedTriple = HostSpec.NormalizedTriple;
                Opts.OptLevel = Level;
                INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Opts));

                llvm::LLVMContext Ctx;
                llvm::Module Mod("local-names", Ctx);
                Backend->configureModule(Mod);
                auto* I32Ty = llvm::Type::getInt32Ty(Ctx);
                const std::string ExtName = formatAotLlvmGlobalName(HostSpec.Target.decorateExternalSymbol("example", target::CallingConvention::DefaultC, false), true);
                const std::string ExtLocal1Name = formatAotLlvmGlobalName(HostSpec.Target.decorateExternalSymbol("example.local.1", target::CallingConvention::DefaultC, false), true);

                llvm::GlobalVariable* ExtSym = nullptr;
                llvm::GlobalVariable* ExtLocal1 = nullptr;
                llvm::GlobalVariable* LocalSym = nullptr;
                if (!Reversed)
                {
                    ExtSym = new llvm::GlobalVariable(Mod, I32Ty, false, llvm::GlobalValue::ExternalLinkage, llvm::ConstantInt::get(I32Ty, 11), ExtName);
                    ExtLocal1 = new llvm::GlobalVariable(Mod, I32Ty, false, llvm::GlobalValue::ExternalLinkage, llvm::ConstantInt::get(I32Ty, 22), ExtLocal1Name);
                    LocalSym = new llvm::GlobalVariable(Mod, I32Ty, false, llvm::GlobalValue::InternalLinkage, llvm::ConstantInt::get(I32Ty, 33), "example");
                }
                else
                {
                    LocalSym = new llvm::GlobalVariable(Mod, I32Ty, false, llvm::GlobalValue::InternalLinkage, llvm::ConstantInt::get(I32Ty, 33), "example");
                    ExtLocal1 = new llvm::GlobalVariable(Mod, I32Ty, false, llvm::GlobalValue::ExternalLinkage, llvm::ConstantInt::get(I32Ty, 22), ExtLocal1Name);
                    ExtSym = new llvm::GlobalVariable(Mod, I32Ty, false, llvm::GlobalValue::ExternalLinkage, llvm::ConstantInt::get(I32Ty, 11), ExtName);
                }
                static_cast<void>(ExtLocal1);
                // Retain the local symbol in llvm.used so O2 cannot eliminate its storage while keeping it internal.
                auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
                auto* UsedTy = llvm::ArrayType::get(PtrTy, 1U);
                auto* Used = new llvm::GlobalVariable(Mod, UsedTy, false, llvm::GlobalValue::AppendingLinkage, llvm::ConstantArray::get(UsedTy, {LocalSym}), "llvm.used");
                Used->setSection("llvm.metadata");

                // Export ink_sub(a, b) that verifies &ExtSym != &LocalSym and returns *ExtSym * 100 + *LocalSym (1133).
                auto* SubTy = llvm::FunctionType::get(I32Ty, {I32Ty, I32Ty}, false);
                const std::string EntryName = formatAotLlvmGlobalName(HostSpec.Target.decorateExternalSymbol("ink_sub", target::CallingConvention::DefaultC, true), true);
                auto* Entry = llvm::Function::Create(SubTy, llvm::GlobalValue::ExternalLinkage, EntryName, &Mod);
                auto* EntryBB = llvm::BasicBlock::Create(Ctx, "entry", Entry);
                llvm::IRBuilder<> Builder(EntryBB);
                auto* Distinct = Builder.CreateICmpNE(ExtSym, LocalSym, "addr.ne");
                auto* VExt = Builder.CreateLoad(I32Ty, ExtSym, "v.ext");
                auto* VLoc = Builder.CreateLoad(I32Ty, LocalSym, "v.loc");
                auto* Sum = Builder.CreateAdd(Builder.CreateMul(VExt, llvm::ConstantInt::get(I32Ty, 100)), VLoc);
                auto* Result = Builder.CreateSelect(Distinct, Sum, llvm::ConstantInt::get(I32Ty, -1));
                Builder.CreateRet(Result);

                const auto Obj = Temp.path() / ("local-" + Stem + HostSpec.ObjectFileExtension);
                const BackendOutputPaths Paths{.ObjectFilePath = Obj, .CaptureLlvmIr = true};
                INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Backend->emitAotObjectFile(Mod, Paths));
                EXPECT_TRUE(Emitted.EmittedLlvmIr.contains("@example.local.2")) << Emitted.EmittedLlvmIr;

                const auto SymNames = readObjectSymbolNames(Obj);
                const std::string ExpectedLocalMachine = HostSpec.Target.decorateExternalSymbol("example.local.2", target::CallingConvention::DefaultC, false);
                EXPECT_TRUE(SymNames.contains(ExpectedLocalMachine)) << "missing expected local symbol " << ExpectedLocalMachine;

                expectEmittedObject(Obj);
#if INK_TEST_CAN_RUN_HOST
                const auto Exe = Temp.path() / ("local-" + Stem + HostSpec.ExecutableExtension);
                ASSERT_TRUE(linkHostExecutable(Obj, INK_TEST_HOST_SUB_DRIVER_OBJ, Exe));
                expectHostStatus(Exe, {"value", "1133"}, InkHostSuccess);
#endif
            }
        }
    }

#if INK_LLVM_HAS_X86
    // ffi-link-symbol / arch-codegen-link-symbols: Mach-O platform '_' prefix collision between explicit `@"\01_example"` and local `@example` renames the local symbol to `example.local.1`.
    TEST(Stage3AllocatorSymbolTest, MachOLocalNameAvoidsUnderscorePrefixedExternalSymbol)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto DarwinSpec, toolchain::driver::TargetSpecResolver::resolve({.Triple = "x86_64-apple-darwin"}));
        BackendOptions Opts;
        Opts.Target = DarwinSpec.Target;
        Opts.NormalizedTriple = DarwinSpec.NormalizedTriple;
        Opts.OptLevel = CodeGenOptLevel::O0;
        INK_ASSERT_OK_AND_ASSIGN(auto Backend, BackendEmitter::create(Opts));
        llvm::LLVMContext Ctx;
        llvm::Module Mod("darwin-local", Ctx);
        Backend->configureModule(Mod);
        auto* I32Ty = llvm::Type::getInt32Ty(Ctx);
        auto* Ext = new llvm::GlobalVariable(Mod, I32Ty, false, llvm::GlobalValue::ExternalLinkage, llvm::ConstantInt::get(I32Ty, 1), "\x01_example");
        auto* Loc = new llvm::GlobalVariable(Mod, I32Ty, false, llvm::GlobalValue::InternalLinkage, llvm::ConstantInt::get(I32Ty, 2), "example");
        // Keep both alive via an exported function.
        auto* FnTy = llvm::FunctionType::get(I32Ty, false);
        auto* Fn = llvm::Function::Create(FnTy, llvm::GlobalValue::ExternalLinkage, "\x01_read_both", &Mod);
        llvm::IRBuilder<> Builder(llvm::BasicBlock::Create(Ctx, "entry", Fn));
        Builder.CreateRet(Builder.CreateAdd(Builder.CreateLoad(I32Ty, Ext), Builder.CreateLoad(I32Ty, Loc)));

        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Obj = Temp.path() / "darwin.o";
        INK_ASSERT_OK_AND_ASSIGN(const auto Emitted, Backend->emitAotObjectFile(Mod, {.ObjectFilePath = Obj, .CaptureLlvmIr = true}));
        EXPECT_TRUE(Emitted.EmittedLlvmIr.contains("@example.local.1")) << Emitted.EmittedLlvmIr;
        const auto SymNames = readObjectSymbolNames(Obj);
        EXPECT_TRUE(SymNames.contains("_example"));
        EXPECT_TRUE(SymNames.contains("_example.local.1"));
        expectEmittedObject(Obj);
    }
#endif

    // ffi-link-symbol / arch-codegen-link-symbols: explicit #[linkExport] colliding with a compiler-generated module dynamic init or mangled external symbol passes Sema and is rejected at backend emission with INK-G0005.
    TEST(Stage3AllocatorSymbolTest, BackendRejectsExplicitVsGeneratedSymbolCollisionWithG0005)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        // First obtain the exact mangled symbol of `public func targetFn() -> i32` in module `app`.
        std::string TargetMangled;
        {
            SourceCodegenFixture Probe(HostSpec);
            INK_ASSERT_OK_AND_ASSIGN(const auto SemaOut, Probe.checkSource("public func targetFn() -> i32 { return 1; }\n"));
            static_cast<void>(SemaOut);
            for (const auto& Decl : Probe.Session->declHeadersInModule(Probe.Modules.front()))
            {
                if (core::NamePool::instance().text(Decl.Name) == "targetFn")
                {
                    TargetMangled = Probe.Driver->mangler().mangleFunction(Decl.Def, nullptr);
                }
            }
            ASSERT_FALSE(TargetMangled.empty());
        }

        // Now declare an explicit #[linkExport("<mangled>")] alongside `public func targetFn()`.
        // Sema accepts it (no duplicate explicit symbol), and backend emission rejects it with INK-G0005.
        const std::string CollisionSrc = "public func targetFn() -> i32 { return 1; }\n"
                                         "#[linkExport(\"" +
                                         TargetMangled + "\")] public func collider() -> i32 { return 2; }\n";
        SourceCodegenFixture Fix(HostSpec);
        const auto Result = Fix.compileSourceAndEmitObj(CollisionSrc, CodeGenOptLevel::O0);
        INK_ASSERT_ERROR_DIAGNOSTIC(Result, CodeGenProgramLinkConflict);
        EXPECT_FALSE(Fix.Collector.hasErrors());
        EXPECT_EQ(Result.error().Related.size(), 1U);
    }

    // A class descriptor, vtable or lifetime thunk cannot share an external name with an explicit import or export.
    TEST(Stage3AllocatorSymbolTest, GeneratedClassNamesReservedBeforeEmission)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        SourceCodegenFixture Probe(HostSpec);
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Probe.checkSource("public class C{}"));
        const auto& Mangler = Probe.Driver->mangler();
        bool Checked = false;
        for (const auto& Record : Output.ReflectPlan->typeDescs())
        {
            const auto Type = Record.TargetType;
            const auto& Info = Probe.Session->typeTable().get(Type);
            if (!hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsClass) || sema::ModuleId{Info.NominalDef.ModuleIndex} != Probe.Modules.front())
            {
                continue;
            }
            Checked = true;
            for (const auto& Name : {Mangler.mangleTypeDesc(Type), Mangler.mangleClassVTable(Type), Mangler.mangleDropInPlace(Type), Mangler.mangleDeleteThunk(Type), Mangler.mangleInterfaceIndex(Type)})
            {
                SCOPED_TRACE(Name);
                for (const auto& Decl : {"#[linkImport(\"" + Name + "\")] func imported()->i32;", "#[linkExport(\"" + Name + "\")] public func exported()->i32{return 2;}"})
                {
                    SourceCodegenFixture Fix(HostSpec);
                    const auto Result = Fix.compileSourceAndEmitObj("public class C{} #[abi(\"C\")] " + Decl, CodeGenOptLevel::O0);
                    INK_ASSERT_ERROR_DIAGNOSTIC(Result, CodeGenProgramLinkConflict);
                    EXPECT_FALSE(Fix.Collector.hasErrors());
                    EXPECT_EQ(Result.error().Related.size(), 1U);
                }
            }
        }
        ASSERT_TRUE(Checked);
    }

    // Compatible imports of the two heap hooks and new/delete share this package's allocator bridge.
    TEST(Stage3AllocatorSymbolTest, AllocatorImportsShareGeneratedBridge)
    {
        INK_ASSERT_OK_AND_ASSIGN(const auto HostSpec, toolchain::driver::TargetSpecResolver::resolve({}));
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Obj = Temp.path() / ("bridge" + HostSpec.ObjectFileExtension);
        SourceCodegenFixture Fix(HostSpec);
        INK_ASSERT_OK_AND_ASSIGN(const auto Output, Fix.compileSourceAndEmitObj(std::string(CustomAllocatorSource) + R"ink(
#[abi("C")] #[linkImport("__ink_heap_alloc")] func importedAlloc(size:usize,align:usize)->*u8;
#[abi("C")] #[linkImport("__ink_heap_free")] func importedFree(p:*u8,size:usize,align:usize)->void;
public func direct()->void{
    const p=importedAlloc(cast[usize](8),cast[usize](8));
    importedFree(p,cast[usize](8),cast[usize](8));
}
)ink",
                                                                                CodeGenOptLevel::O0, Obj));
        expectEmittedObject(Obj);
        EXPECT_NE(Output.PreOptIr.find("__ink_heap_alloc"), std::string::npos);
        EXPECT_NE(Output.PreOptIr.find("__ink_heap_free"), std::string::npos);
    }
} // namespace ink::codegen::test
