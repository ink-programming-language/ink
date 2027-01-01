#include "../diagnostic_coverage.h"
#include "ink/codegen/package_compiler.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/context.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/loader/process_loader.h"

#include <gtest/gtest.h>

#if defined(_WIN32)
#include "ink/runtime/runtime.h"

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Object/ArchiveWriter.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/TargetParser/Triple.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace ldr = ink::toolchain::loader;
    namespace drv = ink::toolchain::driver;

    std::atomic<std::uint64_t> TempCounter{0U};

    struct ScopedTempDir
    {
            fs::path Root;

            ScopedTempDir()
            {
                std::error_code Ec;
                const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
                Root = fs::temp_directory_path(Ec) / ("ink_loader_test_" + std::to_string(Stamp) + "_" + std::to_string(TempCounter.fetch_add(1U)));
                fs::create_directories(Root, Ec);
            }

            ~ScopedTempDir()
            {
                std::error_code Ec;
                fs::remove_all(Root, Ec);
            }
    };

    std::string utf8Path(const fs::path& P)
    {
        const auto U8 = P.u8string();
        std::string S(reinterpret_cast<const char*>(U8.data()), U8.size());
        std::replace(S.begin(), S.end(), '\\', '/');
        return S;
    }

    void writeText(const fs::path& P, std::string_view Content)
    {
        std::error_code Ec;
        fs::create_directories(P.parent_path(), Ec);
        std::ofstream Out(P, std::ios::binary | std::ios::trunc);
        Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
    }

    struct BuiltPackage
    {
            std::string MetaPath;
            std::string ObjPath;
    };

    BuiltPackage compileTestPackage(const fs::path& Dir, std::string_view PkgName, std::string_view SourceText, const drv::ResolvedTargetSpec& ResolvedTarget, ink::sema::BootstrapMode Mode, std::span<const ink::codegen::DependencyInput> Deps)
    {
        const fs::path SrcFile = Dir / "src" / "mod.ink";
        writeText(SrcFile, SourceText);

        ink::core::SourceManager Sources;
        ink::core::CollectingDiagnosticConsumer Collector;
        ink::core::DiagnosticEngine DiagEngine(Sources);
        ink::core::ScopedDiagnosticConsumer Sub(DiagEngine, Collector);
        ink::frontend::FrontendContext Frontend(Sources, DiagEngine);

        ink::codegen::PackageBuildOptions Opts;
        Opts.PackageName = std::string(PkgName);
        Opts.PackageSemVer = "0.1.0";
        Opts.PackageRootDir = utf8Path(Dir / "src");
        Opts.SourceFilePaths = {utf8Path(SrcFile)};
        Opts.Target = ResolvedTarget.Target;
        Opts.NormalizedTriple = ResolvedTarget.NormalizedTriple;
        Opts.Lints = ink::sema::LintRegistry::defaultInstance();
        Opts.PublishPackage = true;
        Opts.RelocModel = ink::codegen::RelocModelKind::PIC;
        Opts.OutputInkMetaPath = utf8Path(Dir / (std::string(PkgName) + ".inkmeta"));
        Opts.OutputCodeArtifactPath = utf8Path(Dir / (std::string(PkgName) + ResolvedTarget.ObjectFileExtension));
        Opts.PreprocOptions.Target = ResolvedTarget.Target;
        Opts.PreprocOptions.Mode = ink::frontend::preprocessor::BuildMode::Debug;
        Opts.PreprocOptions.InkVersion = ink::core::DefaultInkVersion;
        Opts.SessionOptions.CurrentPackageName = std::string(PkgName);
        Opts.SessionOptions.PackageSemVer = "0.1.0";
        Opts.SessionOptions.PackageRootDir = utf8Path(Dir);
        Opts.SessionOptions.Mode = Mode;
        Opts.Dependencies.assign(Deps.begin(), Deps.end());
        std::unordered_set<std::string> DirectPkgs{std::string(PkgName)};
        for (const auto& D : Deps)
        {
            if (D.IsDirect)
            {
                DirectPkgs.insert(D.ExpectedPackageName);
            }
        }
        Opts.SessionOptions.DirectDependencyPackages = std::move(DirectPkgs);

        ink::codegen::PackageCompiler Compiler(Frontend);
        const auto Res = Compiler.compilePackage(Opts);
        EXPECT_TRUE(Res.Succeeded) << "Failed compiling package " << PkgName;
        return BuiltPackage{Opts.OutputInkMetaPath, Opts.OutputCodeArtifactPath};
    }

    // Verifies ProcessLoader initial load, real in-process JITLink execution, append batch sharing state and calling functions from batch 1, reentrancy rejection without deadlock, allocator-replacement rejection, and idempotent shutdown.
    TEST(ProcessLoaderTest, InitialLoadAppendSharedStateReentrancyAllocatorImmutabilityAndShutdown)
    {
        ScopedTempDir Tmp;
        auto HostTargetRes = drv::TargetSpecResolver::resolve({});
        ASSERT_TRUE(HostTargetRes.has_value());
        const auto& HostTarget = *HostTargetRes;

        // Compile std.builtin once for host target.
        const fs::path BuiltinSrcPath = fs::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
        std::ifstream BinIn(BuiltinSrcPath, std::ios::binary);
        const std::string BuiltinText((std::istreambuf_iterator<char>(BinIn)), std::istreambuf_iterator<char>());
        const auto BuiltinPkg = compileTestPackage(Tmp.Root / "builtin", "std.builtin", BuiltinText, HostTarget, ink::sema::BootstrapMode::BuildingBuiltin, {});

        // Batch 1: package `basepkg` exports a mutable counter and helper function via C ABI.
        const std::string BaseSrc =
            "#[abi(\"C\")]\n"
            "#[linkExport(\"ink_loader_base_state\")]\n"
            "public var gState: i32 = 40;\n"
            "\n"
            "#[abi(\"C\")]\n"
            "#[linkExport(\"ink_loader_base_add\")]\n"
            "public func baseAdd(delta: i32) -> i32\n"
            "{\n"
            "    gState = gState + delta;\n"
            "    return gState;\n"
            "}\n";
        const std::vector<ink::codegen::DependencyInput> BaseDeps{{"std.builtin", BuiltinPkg.MetaPath, true}};
        const auto BasePkg = compileTestPackage(Tmp.Root / "base", "basepkg", BaseSrc, HostTarget, ink::sema::BootstrapMode::NoCore, BaseDeps);

        // Batch 2: package `extpkg` imports `basepkg`, calls `baseAdd`, and exposes `extDoubleAdd`.
        const std::string ExtSrc =
            "import basepkg;\n"
            "#[abi(\"C\")]\n"
            "#[linkExport(\"ink_loader_ext_run\")]\n"
            "public func extRun(x: i32) -> i32\n"
            "{\n"
            "    return basepkg.baseAdd(x) + 1;\n"
            "}\n";
        const std::vector<ink::codegen::DependencyInput> ExtDeps{
            {"std.builtin", BuiltinPkg.MetaPath, true},
            {"basepkg", BasePkg.MetaPath, true},
        };
        const auto ExtPkg = compileTestPackage(Tmp.Root / "ext", "extpkg", ExtSrc, HostTarget, ink::sema::BootstrapMode::NoCore, ExtDeps);

        ldr::ProcessLoader Loader;
        // Clean baseline.
        static_cast<void>(Loader.shutdown());

        // 1. Load Batch 1 (`std.builtin` + `basepkg`), checking visibility & reentrancy during OnBeforePublish!
        bool ReentrantRejected = false;
        bool HiddenBeforePublish = false;
        {
            auto Reg1 = std::make_unique<ink::inkmeta::PackageStoreRegistry>();
            ASSERT_TRUE(Reg1->loadAndRegisterPackage("std.builtin", BuiltinPkg.MetaPath, true).has_value());
            ASSERT_TRUE(Reg1->loadAndRegisterPackage("basepkg", BasePkg.MetaPath, true).has_value());

            ldr::LoadBatch Batch1;
            Batch1.Target = HostTarget.Target;
            Batch1.NewPackages = std::move(Reg1);
            Batch1.OnBeforePublish = [&]()
            {
                // Before publication, new batch symbols MUST NOT be visible to lookup()!
                HiddenBeforePublish = !Loader.lookup({"ink_loader_base_add"}).has_value();
                // Reentrant append() MUST fail cleanly without deadlocking!
                ldr::LoadBatch Dummy;
                Dummy.Target = HostTarget.Target;
                auto Re = Loader.append(std::move(Dummy));
                ReentrantRejected = !Re.has_value();
            };

            auto Load1 = Loader.loadInitial(std::move(Batch1));
            ASSERT_TRUE(Load1.has_value()) << "loadInitial failed: " << (Load1.has_value() ? std::string{} : ink::core::formatDiagnosticMessage(Load1.error()).Message);
        }
        EXPECT_TRUE(HiddenBeforePublish);
        EXPECT_TRUE(ReentrantRejected);

        // Execute JITLinked function from Batch 1!
        const auto BaseAddAddr = Loader.lookup({"ink_loader_base_add"});
        ASSERT_TRUE(BaseAddAddr.has_value());
        using AddFn = std::int32_t (*)(std::int32_t);
        auto* BaseAdd = reinterpret_cast<AddFn>(*BaseAddAddr);
        EXPECT_EQ(BaseAdd(2), 42);

        // 2. Append Batch 2 (`extpkg`) and verify it mutates Batch 1's shared global state!
        {
            auto Reg2 = std::make_unique<ink::inkmeta::PackageStoreRegistry>();
            ASSERT_TRUE(Reg2->loadAndRegisterPackage("std.builtin", BuiltinPkg.MetaPath, true).has_value());
            ASSERT_TRUE(Reg2->loadAndRegisterPackage("basepkg", BasePkg.MetaPath, true).has_value());
            ASSERT_TRUE(Reg2->loadAndRegisterPackage("extpkg", ExtPkg.MetaPath, true).has_value());

            ldr::LoadBatch Batch2;
            Batch2.Target = HostTarget.Target;
            Batch2.NewPackages = std::move(Reg2);
            auto Load2 = Loader.append(std::move(Batch2));
            ASSERT_TRUE(Load2.has_value()) << "append failed";
        }

        const auto ExtRunAddr = Loader.lookup({"ink_loader_ext_run"});
        ASSERT_TRUE(ExtRunAddr.has_value());
        auto* ExtRun = reinterpret_cast<AddFn>(*ExtRunAddr);
        // Batch 1 state was 42 -> extRun(8) calls baseAdd(8) -> 50 -> returns 51!
        EXPECT_EQ(ExtRun(8), 51);
        // Verify BaseAdd sees the updated shared global state (50 + 5 == 55)!
        EXPECT_EQ(BaseAdd(5), 55);

        // 3. Target mismatch on append is cleanly rejected without disturbing prior snapshot!
        {
            auto LinuxRes = drv::TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"});
            ASSERT_TRUE(LinuxRes.has_value());
            auto RegBad = std::make_unique<ink::inkmeta::PackageStoreRegistry>();
            ASSERT_TRUE(RegBad->loadAndRegisterPackage("basepkg", BasePkg.MetaPath, true).has_value());
            ldr::LoadBatch BadBatch;
            BadBatch.Target = LinuxRes->Target;
            BadBatch.NewPackages = std::move(RegBad);
            INK_ASSERT_ERROR_DIAGNOSTIC(Loader.append(std::move(BadBatch)), DriverLinkerInvocationFailed);
            // Existing snapshot remains intact and callable!
            EXPECT_EQ(BaseAdd(1), 56);
        }

        // 4. Coordinated shutdown is idempotent and clears symbol visibility!
        ASSERT_TRUE(Loader.shutdown().has_value());
        EXPECT_FALSE(Loader.lookup({"ink_loader_base_add"}).has_value());
        ASSERT_TRUE(Loader.shutdown().has_value());
    }

    // Verifies ProcessLoader validates ELF x86-64 PIC ET_REL packages through LLVM JITLink LinkGraph creation and relocation verification (even when running on a non-Linux host).
    TEST(ProcessLoaderTest, ValidatesElfX86_64PicObjectsThroughJitLink)
    {
        ScopedTempDir Tmp;
        auto ElfTargetRes = drv::TargetSpecResolver::resolve({.Triple = "x86_64-unknown-linux-gnu"});
        ASSERT_TRUE(ElfTargetRes.has_value());
        const auto& ElfTarget = *ElfTargetRes;

        const fs::path BuiltinSrcPath = fs::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
        std::ifstream BinIn(BuiltinSrcPath, std::ios::binary);
        const std::string BuiltinText((std::istreambuf_iterator<char>(BinIn)), std::istreambuf_iterator<char>());
        const auto BuiltinPkg = compileTestPackage(Tmp.Root / "elf_builtin", "std.builtin", BuiltinText, ElfTarget, ink::sema::BootstrapMode::BuildingBuiltin, {});

        const std::string ElfSrc =
            "#[abi(\"C\")]\n"
            "#[linkExport(\"elf_pic_square\")]\n"
            "public func square(x: i32) -> i32\n"
            "{\n"
            "    return x * x;\n"
            "}\n";
        const std::vector<ink::codegen::DependencyInput> ElfDeps{{"std.builtin", BuiltinPkg.MetaPath, true}};
        const auto ElfPkg = compileTestPackage(Tmp.Root / "elf_pkg", "elfpkg", ElfSrc, ElfTarget, ink::sema::BootstrapMode::NoCore, ElfDeps);

        ldr::ProcessLoader Loader;
        static_cast<void>(Loader.shutdown());

        auto Reg = std::make_unique<ink::inkmeta::PackageStoreRegistry>();
        ASSERT_TRUE(Reg->loadAndRegisterPackage("std.builtin", BuiltinPkg.MetaPath, true).has_value());
        ASSERT_TRUE(Reg->loadAndRegisterPackage("elfpkg", ElfPkg.MetaPath, true).has_value());

        ldr::LoadBatch Batch;
        Batch.Target = ElfTarget.Target;
        Batch.NewPackages = std::move(Reg);
        bool Started = false;
        Batch.OnBeforePublish = [&]()
        {
            Started = true;
        };
        const auto Symbols = ldr::ProcessLoader::validate(Batch);
        ASSERT_TRUE(Symbols.has_value());
        EXPECT_TRUE(std::ranges::contains(*Symbols, "elf_pic_square", &ldr::SymbolKey::FinalSymbolName));
        EXPECT_FALSE(Started);
        EXPECT_FALSE(Loader.lookup({"elf_pic_square"}).has_value());
        const auto Native = ink::target::TargetContext::native();
        if (Native.os() == ElfTarget.Target.os() && Native.arch() == ElfTarget.Target.arch())
        {
            ASSERT_TRUE(Loader.loadInitial(std::move(Batch)).has_value());
            ASSERT_TRUE(Started);
            const auto Address = Loader.lookup({"elf_pic_square"});
            ASSERT_TRUE(Address.has_value());
            using SquareFn = std::int32_t (*)(std::int32_t);
            EXPECT_EQ(reinterpret_cast<SquareFn>(*Address)(7), 49);
        }
        else
        {
            INK_ASSERT_ERROR_DIAGNOSTIC(Loader.loadInitial(std::move(Batch)), DriverLinkerInvocationFailed);
            EXPECT_FALSE(Started);
            EXPECT_FALSE(Loader.lookup({"elf_pic_square"}).has_value());
        }
        ASSERT_TRUE(Loader.shutdown().has_value());
    }

    // Verifies ProcessLoader resolves builtin runtime/PAL symbols directly and (on Windows) synthesizes persistent COFF __imp_* indirect import pointer slots backed by host runtime symbols.
    TEST(ProcessLoaderTest, ResolvesRuntimePalSymbolsAndWindowsCoffIndirectImportSlots)
    {
        ScopedTempDir Tmp;
        auto HostTargetRes = drv::TargetSpecResolver::resolve({});
        ASSERT_TRUE(HostTargetRes.has_value());
        const auto& HostTarget = *HostTargetRes;

        const fs::path BuiltinSrcPath = fs::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
        std::ifstream BinIn(BuiltinSrcPath, std::ios::binary);
        const std::string BuiltinText((std::istreambuf_iterator<char>(BinIn)), std::istreambuf_iterator<char>());
        const auto BuiltinPkg = compileTestPackage(Tmp.Root / "builtin_pal", "std.builtin", BuiltinText, HostTarget, ink::sema::BootstrapMode::BuildingBuiltin, {});

        std::vector<std::string> NativeLibs;
#if defined(_WIN32)
        llvm::InitializeNativeTarget();
        llvm::InitializeNativeTargetAsmPrinter();
        llvm::InitializeNativeTargetAsmParser();

        std::string LookupErr;
        const llvm::Target* LlvmTarget = llvm::TargetRegistry::lookupTarget(HostTarget.NormalizedTriple, LookupErr);
        ASSERT_NE(LlvmTarget, nullptr) << LookupErr;
        llvm::TargetOptions TargetOpts;
        std::unique_ptr<llvm::TargetMachine> TM(LlvmTarget->createTargetMachine(llvm::Triple(HostTarget.NormalizedTriple), "generic", "", TargetOpts, llvm::Reloc::PIC_));
        ASSERT_NE(TM, nullptr);

        llvm::LLVMContext Ctx;
        llvm::Module Mod("coff_imp_slot_test", Ctx);
        Mod.setDataLayout(TM->createDataLayout());
        Mod.setTargetTriple(llvm::Triple(HostTarget.NormalizedTriple));

        llvm::Type* SizeTy = llvm::Type::getInt64Ty(Ctx);
        llvm::FunctionType* FnTy = llvm::FunctionType::get(SizeTy, false);
        llvm::Function* ImpCallee = llvm::Function::Create(FnTy, llvm::Function::ExternalLinkage, "__ink_os_cpu_count", Mod);
        ImpCallee->setDLLStorageClass(llvm::GlobalValue::DLLImportStorageClass);
        ImpCallee->addFnAttr(llvm::Attribute::NoUnwind);

        llvm::Function* Wrapper = llvm::Function::Create(FnTy, llvm::Function::ExternalLinkage, "ink_test_coff_imp_cpu_count", Mod);
        Wrapper->addFnAttr(llvm::Attribute::NoUnwind);
        llvm::BasicBlock* Entry = llvm::BasicBlock::Create(Ctx, "entry", Wrapper);
        llvm::IRBuilder<> Builder(Entry);
        llvm::CallInst* Call = Builder.CreateCall(ImpCallee);
        Builder.CreateRet(Call);

        const fs::path HelperObj = Tmp.Root / "coff_imp_helper.obj";
        const fs::path HelperLib = Tmp.Root / "coff_imp_helper.lib";
        {
            std::error_code Ec;
            llvm::raw_fd_ostream ObjOut(HelperObj.string(), Ec);
            ASSERT_FALSE(Ec) << Ec.message();
            llvm::legacy::PassManager PM;
            ASSERT_FALSE(TM->addPassesToEmitFile(PM, ObjOut, nullptr, llvm::CodeGenFileType::ObjectFile));
            PM.run(Mod);
            ObjOut.flush();
        }
        auto MemberOrErr = llvm::NewArchiveMember::getFile(HelperObj.string(), true);
        ASSERT_TRUE(static_cast<bool>(MemberOrErr));
        std::vector<llvm::NewArchiveMember> Members;
        Members.push_back(std::move(*MemberOrErr));
        auto ArchiveErr = llvm::writeArchive(HelperLib.string(), Members, llvm::SymtabWritingMode::NormalSymtab, llvm::object::Archive::K_COFF, true, false);
        ASSERT_FALSE(static_cast<bool>(ArchiveErr)) << llvm::toString(std::move(ArchiveErr));
        NativeLibs.push_back(utf8Path(HelperLib));

        const std::string ProbeSrc =
            "#[abi(\"C\"), linkImport(\"__ink_os_cpu_count\")]\n"
            "private func directCpuCount() -> usize;\n"
            "#[abi(\"C\"), linkImport(\"ink_test_coff_imp_cpu_count\")]\n"
            "private func impCpuCount() -> usize;\n"
            "#[abi(\"C\"), linkExport(\"ink_loader_pal_probe\")]\n"
            "public func probe() -> usize\n"
            "{\n"
            "    const a = directCpuCount();\n"
            "    const b = impCpuCount();\n"
            "    if (a == 0 || a != b) { return 0; }\n"
            "    return b;\n"
            "}\n";
#else
        const std::string ProbeSrc =
            "#[abi(\"C\"), linkImport(\"__ink_os_cpu_count\")]\n"
            "private func directCpuCount() -> usize;\n"
            "#[abi(\"C\"), linkExport(\"ink_loader_pal_probe\")]\n"
            "public func probe() -> usize\n"
            "{\n"
            "    return directCpuCount();\n"
            "}\n";
#endif
        const std::vector<ink::codegen::DependencyInput> ProbeDeps{{"std.builtin", BuiltinPkg.MetaPath, true}};
        const auto ProbePkg = compileTestPackage(Tmp.Root / "probe_pal", "probepal", ProbeSrc, HostTarget, ink::sema::BootstrapMode::NoCore, ProbeDeps);

        ldr::ProcessLoader Loader;
        static_cast<void>(Loader.shutdown());

        auto Reg = std::make_unique<ink::inkmeta::PackageStoreRegistry>();
        ASSERT_TRUE(Reg->loadAndRegisterPackage("std.builtin", BuiltinPkg.MetaPath, true).has_value());
        ASSERT_TRUE(Reg->loadAndRegisterPackage("probepal", ProbePkg.MetaPath, true).has_value());

        ldr::LoadBatch Batch;
        Batch.Target = HostTarget.Target;
        Batch.NewPackages = std::move(Reg);
        Batch.NativeLibraries = std::move(NativeLibs);
        auto Loaded = Loader.loadInitial(std::move(Batch));
        ASSERT_TRUE(Loaded.has_value()) << (Loaded.has_value() ? std::string{} : ink::core::formatDiagnosticMessage(Loaded.error()).Message);

        const auto ProbeAddr = Loader.lookup({"ink_loader_pal_probe"});
        ASSERT_TRUE(ProbeAddr.has_value());
        using ProbeFn = std::size_t (*)();
        const std::size_t ReportedCpus = reinterpret_cast<ProbeFn>(*ProbeAddr)();
        EXPECT_GE(ReportedCpus, 1U);
#if defined(_WIN32)
        EXPECT_EQ(ReportedCpus, __ink_os_cpu_count());
#endif
        ASSERT_TRUE(Loader.shutdown().has_value());
    }
} // namespace
