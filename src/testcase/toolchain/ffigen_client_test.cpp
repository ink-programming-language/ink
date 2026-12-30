#include "../diagnostic_coverage.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/inkmeta/inkmeta_serializer.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/toolchain/ffigen/c_header_exporter.h"
#include "ink/toolchain/ffigen/clang_header_importer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace ffi = ink::toolchain::ffigen;

    std::atomic<std::uint64_t> TempCounter{0U};

    struct ScopedTempDir
    {
            fs::path Root;

            ScopedTempDir()
            {
                std::error_code Ec;
                const auto Stamp = std::chrono::steady_clock::now().time_since_epoch().count();
                Root = fs::temp_directory_path(Ec) / ("ink_ffigen_client_test_" + std::to_string(Stamp) + "_" + std::to_string(TempCounter.fetch_add(1U)));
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

    std::string emitTestPackageInkMeta(const fs::path& Dir, std::string_view PkgName, std::string_view SourceText, const ink::target::TargetContext& Target)
    {
        ink::core::SourceManager Sources;
        ink::core::CollectingDiagnosticConsumer Collector;
        ink::core::DiagnosticEngine DiagEngine(Sources);
        ink::core::ScopedDiagnosticConsumer Sub(DiagEngine, Collector);
        ink::frontend::FrontendContext Frontend(Sources, DiagEngine);

        ink::frontend::preprocessor::PreprocessorStandardOptions PreOpts;
        PreOpts.Target = Target;
        PreOpts.Mode = ink::frontend::preprocessor::BuildMode::Debug;
        PreOpts.InkVersion = ink::core::DefaultInkVersion;
        auto Env = ink::frontend::preprocessor::PreprocessorEnvironment::createStandard(PreOpts);
        EXPECT_TRUE(Env.has_value());

        // First compile std.builtin into an .inkmeta dependency so #[repr("C")], #[abi("C")], and #[linkExport] are bound.
        const fs::path BuiltinFile = fs::path(INK_REPO_SOURCE_DIR) / "src" / "std" / "builtin.ink";
        std::ifstream BuiltinIn(BuiltinFile, std::ios::binary);
        const std::string BuiltinText((std::istreambuf_iterator<char>(BuiltinIn)), std::istreambuf_iterator<char>());
        const auto BuiltinSrcId = Sources.tryAddSource(utf8Path(BuiltinFile), BuiltinText);
        EXPECT_TRUE(BuiltinSrcId.has_value());
        auto BuiltinTok = ink::frontend::tokenizer::tokenizeSource(Frontend, *BuiltinSrcId);
        auto BuiltinPre = ink::frontend::preprocessor::preprocess(Frontend, BuiltinTok, *Env);
        auto BuiltinParsed = ink::frontend::parser::parse(Frontend, BuiltinPre);
        EXPECT_NE(BuiltinParsed.Root, nullptr);

        ink::sema::SemaContext BuiltinCtx(Frontend, ink::core::SemaConfigLimits{});
        ink::sema::SemaSessionOptions BuiltinOpts;
        BuiltinOpts.CurrentPackageName = "std.builtin";
        BuiltinOpts.PackageSemVer = "0.1.0";
        BuiltinOpts.Mode = ink::sema::BootstrapMode::BuildingBuiltin;
        ink::sema::SemaSession BuiltinSession(BuiltinCtx, Target, std::move(BuiltinOpts));
        auto BuiltinMod = BuiltinSession.registerSourceModule("std.builtin", "std.builtin", utf8Path(BuiltinFile), true, *BuiltinSrcId, BuiltinParsed.Root);
        EXPECT_TRUE(BuiltinMod.has_value());
        const std::vector<ink::sema::ModuleId> BuiltinMods{*BuiltinMod};
        ink::sema::SemaDriver BuiltinDriver(BuiltinSession);
        const auto BuiltinCompileOut = BuiltinDriver.compilePackage(BuiltinMods);
        EXPECT_TRUE(BuiltinCompileOut.Succeeded);

        const fs::path BuiltinMetaPath = Dir / "std.builtin.inkmeta";
        const fs::path BuiltinObjPath = Dir / "std.builtin.o";
        auto BuiltinPub = ink::inkmeta::PackagePublication::begin(utf8Path(BuiltinMetaPath), utf8Path(BuiltinObjPath));
        EXPECT_TRUE(BuiltinPub.has_value());
        writeText(fs::path(std::string((*BuiltinPub)->codeArtifactPath())), "stub-builtin-obj");
        ink::inkmeta::PackageStoreRegistry OutReg;
        ink::sema::TypeKeyEncoder BuiltinKeys(BuiltinSession);
        ink::sema::SymbolMangler BuiltinMangler(BuiltinSession, BuiltinKeys);
        ink::inkmeta::InkMetaSerializer BuiltinSer(BuiltinSession, BuiltinCompileOut, BuiltinMangler);
        ink::inkmeta::BackendBuildKey Key;
        Key.TargetTriple = ink::toolchain::driver::TargetSpecResolver::hostDefaultTriple();
        auto BuiltinStoreRes = BuiltinSer.emitPackageMetadata("std.builtin", BuiltinMods, **BuiltinPub, ink::inkmeta::CompanionArtifactKind::ObjectFile, Key, {}, {}, {}, {}, {}, OutReg);
        EXPECT_TRUE(BuiltinStoreRes.has_value()) << (BuiltinStoreRes ? "" : BuiltinStoreRes.error().Message);
        if (!BuiltinStoreRes)
        {
            return {};
        }

        const auto SrcId = Sources.tryAddSource(utf8Path(Dir / "mod.ink"), std::string(SourceText));
        EXPECT_TRUE(SrcId.has_value());
        auto TokBuf = ink::frontend::tokenizer::tokenizeSource(Frontend, *SrcId);
        auto PreBuf = ink::frontend::preprocessor::preprocess(Frontend, TokBuf, *Env);
        auto Parsed = ink::frontend::parser::parse(Frontend, PreBuf);
        EXPECT_NE(Parsed.Root, nullptr);

        ink::sema::SemaContext SemaCtx(Frontend, ink::core::SemaConfigLimits{});
        ink::sema::SemaSessionOptions SemaOpts;
        SemaOpts.CurrentPackageName = std::string(PkgName);
        SemaOpts.PackageSemVer = "0.1.0";
        SemaOpts.Mode = ink::sema::BootstrapMode::NoCore;
        ink::sema::SemaSession Session(SemaCtx, Target, std::move(SemaOpts));

        ink::inkmeta::PackageStoreRegistry DepReg;
        auto LoadedBuiltin = DepReg.loadAndRegisterPackage("std.builtin", utf8Path(BuiltinMetaPath), true);
        EXPECT_TRUE(LoadedBuiltin.has_value());
        EXPECT_TRUE(DepReg.wireAndVerifyAllDependencies().has_value());
        EXPECT_TRUE((*LoadedBuiltin)->attachModulesToSession(Session).has_value());

        auto ModRes = Session.registerSourceModule(std::string(PkgName), std::string(PkgName), utf8Path(Dir / "mod.ink"), true, *SrcId, Parsed.Root);
        EXPECT_TRUE(ModRes.has_value());
        const std::vector<ink::sema::ModuleId> Mods{*ModRes};
        ink::sema::SemaDriver Driver(Session);
        const auto CompileOut = Driver.compilePackage(Mods);
        if (!CompileOut.Succeeded)
        {
            std::string Dump;
            ink::core::StructuredDiagnosticFormatter Fmt(Sources, ink::core::DiagnosticOutputStyle::Human, false);
            for (const auto& D : Collector.takeDiagnostics())
            {
                Dump += Fmt.formatDiagnostic(D) + "\n";
            }
            ADD_FAILURE() << "Sema compile failed:\n"
                          << Dump;
            return {};
        }

        const fs::path MetaPath = Dir / (std::string(PkgName) + ".inkmeta");
        const fs::path ObjPath = Dir / (std::string(PkgName) + ".o");
        auto PubRes = ink::inkmeta::PackagePublication::begin(utf8Path(MetaPath), utf8Path(ObjPath));
        EXPECT_TRUE(PubRes.has_value());
        writeText(fs::path(std::string((*PubRes)->codeArtifactPath())), "stub-obj");
        ink::sema::TypeKeyEncoder Keys(Session);
        ink::sema::SymbolMangler Mangler(Session, Keys);
        ink::inkmeta::InkMetaSerializer Serializer(Session, CompileOut, Mangler);
        auto StoreRes = Serializer.emitPackageMetadata(PkgName, Mods, **PubRes, ink::inkmeta::CompanionArtifactKind::ObjectFile, Key, {}, {}, {}, {}, {}, DepReg);
        EXPECT_TRUE(StoreRes.has_value()) << (StoreRes ? "" : StoreRes.error().Message);
        return utf8Path(MetaPath);
    }

    // Verifies CHeaderExporter produces valid C11 and C++17 headers from .inkmeta with forward declarations for recursive structs, topological ordering for value dependencies, static layout assertions, DLL import macro, C++ namespace, skips normal Ink functions, and rejects unexportable symbols with INK-L0007.
    TEST(FfiGenClientTest, CHeaderExporterC11AndCpp17WithLayoutsRecursiveStructsAndRejections)
    {
        ScopedTempDir Tmp;
        const ink::target::TargetContext Target = ink::target::TargetContext::native();

        const std::string Source =
            "#[repr(\"C\")]\n"
            "public struct Node\n"
            "{\n"
            "    public var val: i32;\n"
            "    public var next: *Node;\n"
            "}\n"
            "\n"
            "#[repr(\"C\")]\n"
            "public struct Wrapper\n"
            "{\n"
            "    public var inner: Node;\n"
            "    public var tag: u64;\n"
            "}\n"
            "\n"
            "#[repr(\"C\")]\n"
            "public enum Mode\n"
            "{\n"
            "    case Alpha = 1,\n"
            "    Beta = 2;\n"
            "}\n"
            "\n"
            "#[abi(\"C\")]\n"
            "#[linkExport(\"gCounter\")]\n"
            "public var gCounter: i32 = 7;\n"
            "\n"
            "#[abi(\"C\")]\n"
            "#[linkExport(\"compute_mode\")]\n"
            "public func computeMode(w: Wrapper, n: *Node) -> Mode\n"
            "{\n"
            "    return Mode.Alpha;\n"
            "}\n"
            "\n"
            "#[abi(\"C\")]\n"
            "#[linkExport(\"read_ptr_const_ptr\")]\n"
            "public func readPtrConstPtr(pp: *const *i32) -> i32\n"
            "{\n"
            "    return 0;\n"
            "}\n"
            "\n"
            "public func normalInkOnly(x: i32) -> i32\n"
            "{\n"
            "    return x + 1;\n"
            "}\n";

        const std::string MetaPath = emitTestPackageInkMeta(Tmp.Root / "good", "ffilib", Source, Target);

        ink::inkmeta::PackageStoreRegistry Registry;
        ASSERT_TRUE(Registry.loadAndRegisterPackage("std.builtin", utf8Path(Tmp.Root / "good" / "std.builtin.inkmeta"), true).has_value());
        auto StoreRes = Registry.loadInspectionRoot(MetaPath);
        ASSERT_TRUE(StoreRes.has_value());
        ASSERT_TRUE(Registry.wireAndVerifyAllDependencies().has_value());

        // C11 export.
        ffi::HeaderExportOptions C11Opts;
        C11Opts.Language = ffi::ExportLanguage::C11;
        C11Opts.IncludeGuardMacro = "FFILIB_C11_H";
        C11Opts.DllImportMacro = "FFILIB_API";
        C11Opts.EmitStaticLayoutAsserts = true;

        auto C11Res = ffi::CHeaderExporter::exportHeader(Registry, **StoreRes, Target, C11Opts);
        ASSERT_TRUE(C11Res.has_value()) << "C11 export failed";
        const std::string& C11 = *C11Res;
        EXPECT_NE(C11.find("#ifndef FFILIB_C11_H"), std::string::npos);
        EXPECT_NE(C11.find("#include <stdint.h>"), std::string::npos);
        EXPECT_NE(C11.find("struct Node;"), std::string::npos);
        const std::size_t NodeDefPos = C11.find("struct Node\n{");
        const std::size_t WrapperDefPos = C11.find("struct Wrapper\n{");
        ASSERT_NE(NodeDefPos, std::string::npos);
        ASSERT_NE(WrapperDefPos, std::string::npos);
        EXPECT_LT(NodeDefPos, WrapperDefPos);
        EXPECT_NE(C11.find("_Static_assert(sizeof(struct Wrapper) =="), std::string::npos);
        EXPECT_NE(C11.find("_Static_assert(offsetof(struct Wrapper, tag) =="), std::string::npos);
        EXPECT_NE(C11.find("extern FFILIB_API int32_t gCounter;"), std::string::npos);
        EXPECT_NE(C11.find("FFILIB_API Mode compute_mode(struct Wrapper arg0, struct Node *arg1);"), std::string::npos);
        EXPECT_NE(C11.find("FFILIB_API int32_t read_ptr_const_ptr(int32_t *const *arg0);"), std::string::npos) << C11;
        // Normal public Ink function must NOT be exported as a C entry.
        EXPECT_EQ(C11.find("normalInkOnly"), std::string::npos);

        // C++17 export with namespace.
        ffi::HeaderExportOptions CppOpts;
        CppOpts.Language = ffi::ExportLanguage::Cpp17;
        CppOpts.CppNamespace = "api";
        CppOpts.DllImportMacro = "FFILIB_API";
        CppOpts.EmitStaticLayoutAsserts = true;

        auto CppRes = ffi::CHeaderExporter::exportHeader(Registry, **StoreRes, Target, CppOpts);
        ASSERT_TRUE(CppRes.has_value()) << "C++17 export failed";
        const std::string& Cpp = *CppRes;
        EXPECT_NE(Cpp.find("namespace api"), std::string::npos);
        EXPECT_NE(Cpp.find("extern \"C\""), std::string::npos);
        EXPECT_NE(Cpp.find("static_assert(sizeof(Wrapper) =="), std::string::npos);
        EXPECT_NE(Cpp.find("alignof(Wrapper) =="), std::string::npos);
        EXPECT_NE(Cpp.find("FFILIB_API Mode compute_mode(Wrapper arg0, Node *arg1);"), std::string::npos);

        // Negative case: C keyword as explicit #[linkExport("class")] fails C++17 export with INK-L0007!
        const std::string BadSource =
            "#[abi(\"C\")]\n"
            "#[linkExport(\"class\")]\n"
            "public func badExport() -> i32\n"
            "{\n"
            "    return 0;\n"
            "}\n";
        const std::string BadMetaPath = emitTestPackageInkMeta(Tmp.Root / "bad", "badffi", BadSource, Target);
        ink::inkmeta::PackageStoreRegistry BadReg;
        ASSERT_TRUE(BadReg.loadAndRegisterPackage("std.builtin", utf8Path(Tmp.Root / "bad" / "std.builtin.inkmeta"), true).has_value());
        auto BadStore = BadReg.loadInspectionRoot(BadMetaPath);
        ASSERT_TRUE(BadStore.has_value());
        ASSERT_TRUE(BadReg.wireAndVerifyAllDependencies().has_value());
        auto BadRes = ffi::CHeaderExporter::exportHeader(BadReg, **BadStore, Target, CppOpts);
        ASSERT_FALSE(BadRes.has_value());
        ink::test::expectDiagnostic(BadRes.error(), ink::core::DiagnosticKind::ToolFfiExportUnsupported);
    }

    // Verifies ClangHeaderImporter target conflict rejection, missing-file INK-L0008, and disabled-mode diagnostic.
    TEST(FfiGenClientTest, ClangHeaderImporterBehaviorAndTargetConflictDetection)
    {
        ScopedTempDir Tmp;
        const fs::path HeaderPath = Tmp.Root / "sample.h";
        writeText(HeaderPath,
                  "#include <stdint.h>\n"
                  "struct Point { int32_t x; int32_t y; };\n"
                  "int32_t add_points(struct Point a, struct Point b);\n");

        // 1. Conflicting passthrough target flag is always rejected regardless of libclang build toggle.
        {
            ffi::HeaderImportOptions Opts;
            Opts.TargetSpec.Triple = "x86_64-unknown-linux-gnu";
            Opts.ClangArgs.push_back("-m32");
            auto Res = ffi::ClangHeaderImporter::importHeader(utf8Path(HeaderPath), Opts);
            ASSERT_FALSE(Res.has_value());
            ink::test::expectDiagnostic(Res.error(), ink::core::DiagnosticKind::DriverInvalidTargetSpec);
        }

        // 2. Missing header returns INK-L0008.
        {
            ffi::HeaderImportOptions Opts;
            auto Res = ffi::ClangHeaderImporter::importHeader(utf8Path(Tmp.Root / "missing.h"), Opts);
            ASSERT_FALSE(Res.has_value());
            ink::test::expectDiagnostic(Res.error(), ink::core::DiagnosticKind::ToolFfiImportParseFailed);
        }

        if (!ffi::ClangHeaderImporter::isClangImportEnabled())
        {
            ffi::HeaderImportOptions Opts;
            auto Res = ffi::ClangHeaderImporter::importHeader(utf8Path(HeaderPath), Opts);
            ASSERT_FALSE(Res.has_value());
            ink::test::expectDiagnostic(Res.error(), ink::core::DiagnosticKind::ToolFfiImportParseFailed);
        }
    }

#if INK_TEST_CLANG_IMPORT_ENABLED
    // Verifies real libclang import produces Ink declarations with opaque bitfield structs and rejects by-value bitfield parameters with INK-L0011.
    TEST(FfiGenClientTest, ClangHeaderImporterRealHeaderAndUnsupportedBitfield)
    {
        ScopedTempDir Tmp;
        const fs::path HeaderPath = Tmp.Root / "sample.h";
        writeText(HeaderPath,
                  "#include <stdint.h>\n"
                  "struct Point { int32_t x; int32_t y; };\n"
                  "struct Bits { unsigned a : 1; unsigned b : 3; };\n"
                  "enum Color { COLOR_RED = 1, COLOR_GREEN = 2 };\n"
                  "enum UnsignedFlags { FLAG_NONE = 0U, FLAG_HIGH = 0x80000000U };\n"
                  "extern const int32_t g_limit;\n"
                  "int32_t add_points(struct Point a, struct Point b);\n"
                  "void register_cb(int32_t (*cb)(int32_t));\n"
                  "void touch_bits(struct Bits* p);\n"
                  "void bad_bits_by_val(struct Bits b);\n");

        ASSERT_TRUE(ffi::ClangHeaderImporter::isClangImportEnabled());

        // 1. Import safe functions (blocking bad_bits_by_val) -> succeeds with opaque Bits struct and Point struct!
        {
            ffi::HeaderImportOptions Opts;
            Opts.BlocklistItems.push_back("^bad_bits_by_val$");
            auto Res = ffi::ClangHeaderImporter::importHeader(utf8Path(HeaderPath), Opts);
            ASSERT_TRUE(Res.has_value()) << "libclang import failed";
            const std::string& InkOut = *Res;
            EXPECT_NE(InkOut.find("public struct Point"), std::string::npos);
            EXPECT_NE(InkOut.find("public struct Bits;"), std::string::npos);
            EXPECT_NE(InkOut.find("public enum Color"), std::string::npos);
            EXPECT_NE(InkOut.find("public const g_limit: i32;"), std::string::npos);
            EXPECT_NE(InkOut.find("public func add_points("), std::string::npos);
            EXPECT_NE(InkOut.find("public func register_cb(cb: func_ptr(i32) -> i32) -> void;"), std::string::npos) << InkOut;
            EXPECT_NE(InkOut.find("public func touch_bits(p: *Bits) -> void;"), std::string::npos);
        }

        // 1b. Under System V ABI, an enum with 0x80000000U selects unsigned int -> u32 with unsigned constant spelling.
        {
            const fs::path UnsignedHeaderPath = Tmp.Root / "unsigned_enum.h";
            writeText(UnsignedHeaderPath, "enum UnsignedFlags { FLAG_NONE = 0U, FLAG_HIGH = 0x80000000U };\n");
            ffi::HeaderImportOptions Opts;
            Opts.TargetSpec.Triple = "x86_64-unknown-linux-gnu";
            auto Res = ffi::ClangHeaderImporter::importHeader(utf8Path(UnsignedHeaderPath), Opts);
            ASSERT_TRUE(Res.has_value()) << "libclang System V import failed";
            EXPECT_NE(Res->find("public enum UnsignedFlags : u32"), std::string::npos) << *Res;
            EXPECT_NE(Res->find("case FLAG_HIGH = 2147483648;"), std::string::npos) << *Res;
        }

        // 2. Selecting bad_bits_by_val (bitfield struct by value) fails with INK-L0011!
        {
            ffi::HeaderImportOptions Opts;
            Opts.AllowlistFunctions.push_back("^bad_bits_by_val$");
            auto Res = ffi::ClangHeaderImporter::importHeader(utf8Path(HeaderPath), Opts);
            ASSERT_FALSE(Res.has_value());
            ink::test::expectDiagnostic(Res.error(), ink::core::DiagnosticKind::ToolFfiImportUnsupported);
        }

        // 3. Regex-like '.+' allowlist pattern matches one-or-more characters (not empty suffix).
        {
            ffi::HeaderImportOptions Opts;
            Opts.BlocklistItems.push_back("^bad_bits_by_val$");
            Opts.AllowlistFunctions.push_back("^add_.+");
            auto Res = ffi::ClangHeaderImporter::importHeader(utf8Path(HeaderPath), Opts);
            ASSERT_TRUE(Res.has_value());
            EXPECT_NE(Res->find("public func add_points("), std::string::npos);
            EXPECT_EQ(Res->find("public func touch_bits("), std::string::npos);
        }
    }
#endif
} // namespace
