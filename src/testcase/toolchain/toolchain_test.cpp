#include "../process.h"
#include "../../lib/toolchain/driver/artifact_writer.h"
#include "../../lib/toolchain/driver/source_reader.h"
#include "../../lib/toolchain/driver/sema_failure.h"
#include <sstream>
#include "../diagnostic_coverage.h"
#include "../expected_assertions.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/symbol_format.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/toolchain/demangle/symbol_demangler.h"
#include "ink/toolchain/driver/arguments.h"
#include "ink/toolchain/driver/compiler_driver.h"
#include "ink/toolchain/driver/ui_verifier.h"
#include "ink/toolchain/inspect/hir_printer.h"
#include "ink/toolchain/workspace/artifact_cache.h"
#include "ink/toolchain/workspace/lockfile.h"
#include "ink/toolchain/workspace/manifest.h"
#include "ink/toolchain/workspace/source_discovery.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>
#include <llvm/Support/JSON.h>

namespace ink::toolchain::test
{
    namespace
    {
        using ink::test::ProcessResult;
        using ink::test::runProcess;

        void writeFileText(const std::filesystem::path& Path, std::string_view Content)
        {
            std::error_code Ec;
            std::filesystem::create_directories(Path.parent_path(), Ec);
            ASSERT_FALSE(Ec);
            std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
            Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
            ASSERT_TRUE(Out);
        }

        std::string readFileText(const std::filesystem::path& Path)
        {
            std::ifstream In(Path, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
        }

        class MapSymbolLookup final : public demangle::SymbolLookup
        {
            public:
                void add(std::string Key, demangle::SymbolMetadata Meta)
                {
                    Entries.emplace(std::move(Key), std::move(Meta));
                }

                std::optional<demangle::SymbolMetadata> lookupByHash(std::string_view KindTag, std::string_view Sha256LowerHex) const override
                {
                    const std::string Key = std::string(KindTag) + ":" + std::string(Sha256LowerHex);
                    const auto It = Entries.find(Key);
                    INK_RETURN_IF(It == Entries.end(), std::nullopt);
                    return It->second;
                }

            private:
                std::unordered_map<std::string, demangle::SymbolMetadata> Entries;
        };
    } // namespace

    // Every public workspace entry must reject malformed UTF-8 and embedded NUL before opening any file.
    TEST(ToolchainDriverTest, RejectsMalformedWorkspacePaths)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Entry = Temp.path() / "ink.toml";
        writeFileText(Entry, "");
        for (const auto& Invalid : {std::string("bad\xFF"), driver::pathToUtf8(Entry) + std::string("\0tail", 5U)})
        {
            const auto Root = workspace::ManifestLoader::discoverWorkspaceRoot(Invalid);
            ASSERT_FALSE(Root);
            ink::test::expectDiagnostic(Root.error(), core::DiagnosticKind::WorkspaceManifestParseFailed);
            const auto Manifest = workspace::ManifestLoader::loadWorkspaceManifest(Invalid);
            ASSERT_FALSE(Manifest);
            ink::test::expectDiagnostic(Manifest.error(), core::DiagnosticKind::WorkspaceManifestParseFailed);
            const auto Lock = workspace::LockfileManager::readFile(Invalid);
            ASSERT_FALSE(Lock);
            ink::test::expectDiagnostic(Lock.error(), core::DiagnosticKind::WorkspaceLockfileMismatch);
            const auto Groups = workspace::PackageSourceDiscovery::groupUiSources("app", Invalid, {});
            ASSERT_FALSE(Groups);
            ink::test::expectDiagnostic(Groups.error(), core::DiagnosticKind::WorkspaceSourceDiscoveryFailed);
            workspace::ArtifactCacheStore Cache(Invalid);
            const auto Clean = Cache.clean();
            ASSERT_FALSE(Clean);
            ink::test::expectDiagnostic(Clean.error(), core::DiagnosticKind::WorkspaceCacheIoFailed);
            EXPECT_FALSE(Cache.gcUnreferencedGenerations());
        }
    }

    // The temporary and lock paths for a lockfile preserve its non-ASCII filename during atomic replacement.
    TEST(ToolchainDriverTest, CommitsAndReadsUnicodeLockfile)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto LockPath = driver::pathToUtf8(Temp.path() / u8"子目录" / u8"工程🔒.lock");
        const workspace::LockfileDocument Document;
        const auto Commit = workspace::LockfileManager::commit(LockPath, {}, Document, {});
        ASSERT_TRUE(Commit);
        ASSERT_EQ(*Commit, workspace::LockfileCommit::Committed);
        const auto Read = workspace::LockfileManager::readFile(LockPath);
        ASSERT_TRUE(Read);
        EXPECT_EQ(*Read, Document);
    }

    // Verify SymbolDemangler decodes inline hex symbols, leading underscore prefixes, hashed symbols with and without SymbolLookup, and rejects non-Ink names.
    TEST(ToolchainDemangleTest, InlineHashedLookupAndLineDemangling)
    {
        // Encode the module name as a length-prefixed string in both payloads.
        std::vector<std::uint8_t> ShortModPayload;
        const std::string ShortName = "app.sub";
        core::appendFramedString(ShortModPayload, ShortName);
        const std::string InlineMangled = sema::SymbolMangler::formatInkInternalSymbol("mi", ShortModPayload);

        const auto ParsedInline = demangle::SymbolDemangler::parse(InlineMangled);
        ASSERT_TRUE(ParsedInline.has_value());
        EXPECT_EQ(ParsedInline->Kind, demangle::DemangledEntityKind::ModuleInit);
        EXPECT_FALSE(ParsedInline->IsHashed);
        EXPECT_EQ(ParsedInline->CanonicalModulePath, "app.sub");
        EXPECT_EQ(ParsedInline->Formatted, "module_init app.sub");

        // Leading Mach-O / Win32 underscore prefix is transparently accepted.
        const auto WithLeadingUnderscore = demangle::SymbolDemangler::parse("_" + InlineMangled);
        ASSERT_TRUE(WithLeadingUnderscore.has_value());
        EXPECT_EQ(WithLeadingUnderscore->QualifiedName, "app.sub");

        // The length prefix takes this payload past the inline limit.
        const std::string LongModName(core::symbol::InlineLimit, 'm');
        std::vector<std::uint8_t> LongModPayload;
        core::appendFramedString(LongModPayload, LongModName);
        const std::string HashedMangled = sema::SymbolMangler::formatInkInternalSymbol("mi", LongModPayload);

        const auto FallbackParsed = demangle::SymbolDemangler::parse(HashedMangled);
        ASSERT_TRUE(FallbackParsed.has_value());
        EXPECT_TRUE(FallbackParsed->IsHashed);
        EXPECT_FALSE(FallbackParsed->ResolvedFromMetadata);
        EXPECT_TRUE(FallbackParsed->HashHex.has_value());
        EXPECT_NE(FallbackParsed->Formatted.find("<hashed mi:"), std::string::npos);

        MapSymbolLookup Lookup;
        demangle::SymbolMetadata Meta;
        Meta.CanonicalPayload = LongModPayload;
        Meta.ModulePath = LongModName;
        Lookup.add("mi:" + *FallbackParsed->HashHex, std::move(Meta));

        const auto ResolvedParsed = demangle::SymbolDemangler::parse(HashedMangled, &Lookup);
        ASSERT_TRUE(ResolvedParsed.has_value());
        EXPECT_TRUE(ResolvedParsed->IsHashed);
        EXPECT_TRUE(ResolvedParsed->ResolvedFromMetadata);
        EXPECT_EQ(ResolvedParsed->CanonicalModulePath, LongModName);
        EXPECT_EQ(ResolvedParsed->Formatted, "module_init " + LongModName);

        // demangleLine replaces embedded Ink symbols while preserving surrounding text.
        const std::string Line = "at " + InlineMangled + " (+0x10)";
        EXPECT_EQ(demangle::SymbolDemangler::demangleLine(Line), "at module_init app.sub (+0x10)");

        // Unknown / non-Ink symbols return std::nullopt.
        EXPECT_FALSE(demangle::SymbolDemangler::parse("printf").has_value());
        EXPECT_FALSE(demangle::SymbolDemangler::parse("_INKv2_zz_1_00").has_value());
        EXPECT_FALSE(demangle::SymbolDemangler::parse("_INKv2_mi_33_00").has_value());
    }

    // All supported severity markers consume their full spelling and preserve the diagnostic code and message filter.
    TEST(ToolchainUiVerifierTest, ParsesSeverityMarkers)
    {
        using core::DiagnosticSeverity;
        for (const auto Severity : {DiagnosticSeverity::Error, DiagnosticSeverity::Warning, DiagnosticSeverity::Note})
        {
            core::SourceManager Sources;
            const std::string Marker = std::string("// expected-") + core::diagnosticSeverityName(Severity) + "\tINK-T0005 @2:1..2:3 digits";
            const auto Id = Sources.tryAddSource("marker.ink", Marker + "\n0b\n");
            ASSERT_TRUE(Id);
            const frontend::tokenizer::LineCommentRecord Record{*Id, core::SourceRange::fromByteOffsets(0U, Marker.size())};
            std::vector<core::Diagnostic> Errors;
            const auto Specs = driver::UiDiagnosticVerifier::parseExpectations(*Id, std::span(&Record, 1U), Sources, Errors);
            ASSERT_TRUE(Errors.empty());
            ASSERT_EQ(Specs.size(), 1U);
            EXPECT_EQ(Specs.front().Severity, Severity);
            EXPECT_EQ(Specs.front().ExpectedCode, "INK-T0005");
            EXPECT_EQ(Specs.front().MessageSubstring, "digits");
        }
    }

    // Verify UiDiagnosticVerifier matches real line comments before lex errors, rejects markers after a lex error, and ignores identical markers inside strings and block comments.
    TEST(ToolchainUiVerifierTest, CommentExtractionOrderStringsAndBlockComments)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto& TempDir = Temp.path();
        std::error_code Ec;
        std::filesystem::create_directories(TempDir, Ec);
        ASSERT_FALSE(Ec);

        // 1) Real comment BEFORE `0b` passes `--verify-diagnostics` with exit code 0.
        {
            const std::filesystem::path PassFile = TempDir / "before_lex_err.ink";
            writeFileText(PassFile, "// expected-error INK-T0005 @2:1..2:3\n0b\n");

            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            Diagnostics.addConsumer(Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);

            driver::DriverCompileRequest Req;
            Req.InputFiles = {PassFile};
            Req.VerifyDiagnostics = true;
            const driver::DriverExecutionResult Res = Driver.compile(Req);
            Diagnostics.removeConsumer(Collector);
            EXPECT_EQ(Res.ExitCode, 0);
            EXPECT_TRUE(Res.Succeeded);
            EXPECT_TRUE(Collector.diagnostics().empty());
        }

        // 2) Moving the exact same marker AFTER `0b` fails verification because tokenizer halts on the first lex error.
        {
            const std::filesystem::path FailFile = TempDir / "after_lex_err.ink";
            writeFileText(FailFile, "0b\n// expected-error INK-T0005 @1:1..1:3\n");

            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            Diagnostics.addConsumer(Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);

            driver::DriverCompileRequest Req;
            Req.InputFiles = {FailFile};
            Req.VerifyDiagnostics = true;
            const driver::DriverExecutionResult Res = Driver.compile(Req);
            Diagnostics.removeConsumer(Collector);
            EXPECT_EQ(Res.ExitCode, 1);
            EXPECT_FALSE(Res.Succeeded);
            ASSERT_FALSE(Collector.diagnostics().empty());
            ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::DriverVerifyDiagnosticsMismatch);
        }

        // 3) Identical marker text inside string literals and block comments must extract ZERO expectations.
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            Diagnostics.addConsumer(Collector);
            frontend::FrontendContext Frontend(Sources, Diagnostics);

            const std::string FakeMarkers = "func f() -> void\n"
                                            "{\n"
                                            "    const s = \"// expected-error INK-T0005 @1:1..1:3\";\n"
                                            "    /* // expected-error INK-T0005 @1:1..1:3 */\n"
                                            "}\n";
            const auto SrcId = Sources.tryAddSource("fake.ink", FakeMarkers);
            ASSERT_TRUE(SrcId.has_value());
            frontend::tokenizer::CollectingLineCommentReceiver CommentSink;
            frontend::tokenizer::TokenizeOptions Opts;
            Opts.LineComments = &CommentSink;
            const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, *SrcId, Opts);
            ASSERT_TRUE(Tokens.succeeded());

            std::vector<core::Diagnostic> ParseErrors;
            const auto Specs = driver::UiDiagnosticVerifier::parseExpectations(*SrcId, CommentSink.comments(), Sources, ParseErrors);
            Diagnostics.removeConsumer(Collector);
            EXPECT_TRUE(Specs.empty());
            EXPECT_TRUE(ParseErrors.empty());
        }
    }

    // Token output and verifier mismatches use the same byte columns across UTF-8, CRLF and an empty EOF range.
    TEST(ToolchainUiVerifierTest, TokenAndVerificationRangesUseByteColumns)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Path = Temp.path() / "columns.ink";
        const std::string Text = "\u957F\u5EA6\r\n";
        writeFileText(Path, Text);
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        driver::CompilerDriver Driver(Sources, Diagnostics);
        driver::DriverCompileRequest Request;
        Request.EmitKinds = {driver::EmitKind::Tokens};
        Request.InputFiles = {Path};
        Request.OutDir = Temp.path() / "out";
        const auto Result = Driver.compile(Request);
        ASSERT_TRUE(Result.Succeeded);
        ASSERT_EQ(Result.EmittedFiles.size(), 1U);
        const auto Tokens = readFileText(Result.EmittedFiles.front());
        EXPECT_TRUE(Tokens.contains(" @1:1..1:7 [\u957F\u5EA6]")) << Tokens;
        EXPECT_TRUE(Tokens.contains("END_OF_FILE @2:1..2:1")) << Tokens;

        const auto File = Sources.tryAddSource("other.ink", Text);
        ASSERT_TRUE(File);
        const auto Check = [&](core::SourceId Source, core::SourceRange Span, std::string_view Location)
        {
            const driver::ExpectedDiagnosticSpec Spec{Source, Span, core::DiagnosticSeverity::Error, "INK-T0005", std::nullopt, Span};
            const auto Verified = driver::UiDiagnosticVerifier::verify(std::span(&Spec, 1U), {}, Sources);
            ASSERT_EQ(Verified.VerificationErrors.size(), 1U);
            const auto Message = core::formatDiagnosticMessage(Verified.VerificationErrors.front()).Message;
            EXPECT_TRUE(Message.contains(Location)) << Message;
        };
        Check(*File, core::SourceRange::fromByteOffsets(0, 6), "other.ink@1:1..1:7");
        Check(*File, core::SourceRange::fromByteOffsets(3, 8), "other.ink@1:4..2:1");
        Check(*File, core::SourceRange::fromByteOffsets(8, 8), "other.ink@2:1..2:1");
        Check({}, {}, "<unknown>");
    }

    // Verify UiDiagnosticVerifier uses UTF-8 byte columns, rejects mid-codepoint offsets with INK-D0012, enforces exact SourceId matching across files, and checks 1-to-1 matching for duplicates.
    TEST(ToolchainUiVerifierTest, Utf8ByteColumnsCrossFileAttributionAndDuplicateMatching)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto& TempDir = Temp.path();
        std::error_code Ec;
        std::filesystem::create_directories(TempDir, Ec);
        ASSERT_FALSE(Ec);

        // 1) Multi-byte UTF-8 identifier `长度` (6 bytes): `const 长度 = 0b;` places `0b` at byte columns 16..18.
        {
            const std::filesystem::path Utf8Pass = TempDir / "utf8_pass.ink";
            writeFileText(Utf8Pass, "// expected-error INK-T0005 @2:16..2:18\nconst \xE9\x95\xBF\xE5\xBA\xA6 = 0b;\n");

            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            Diagnostics.addConsumer(Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);
            driver::DriverCompileRequest Req;
            Req.InputFiles = {Utf8Pass};
            Req.VerifyDiagnostics = true;
            const driver::DriverExecutionResult Res = Driver.compile(Req);
            Diagnostics.removeConsumer(Collector);
            EXPECT_EQ(Res.ExitCode, 0);
            EXPECT_TRUE(Res.Succeeded);
        }

        // 2) Byte offset 8 lands on a UTF-8 continuation byte inside `长` -> must be rejected with INK-D0012.
        {
            core::SourceManager Sources;
            const std::string Marker = "// expected-error INK-T0005 @2:8..2:10";
            const auto SrcId = Sources.tryAddSource("utf8_bad.ink", Marker + "\nconst \xE9\x95\xBF\xE5\xBA\xA6 = 0b;\n");
            ASSERT_TRUE(SrcId.has_value());
            const frontend::tokenizer::LineCommentRecord Rec{*SrcId, core::SourceRange::fromByteOffsets(0U, Marker.size())};
            const std::vector<frontend::tokenizer::LineCommentRecord> Comments = {Rec};
            std::vector<core::Diagnostic> Errors;
            const auto Specs = driver::UiDiagnosticVerifier::parseExpectations(*SrcId, Comments, Sources, Errors);
            EXPECT_TRUE(Specs.empty());
            ASSERT_EQ(Errors.size(), 1U);
            ink::test::expectDiagnostic(Errors[0], core::DiagnosticKind::DriverVerifyDiagnosticsMismatch);
        }

        // 3) Cross-file attribution: file A and file B expect the same span/code, while both actual diagnostics occur in file B -> verification fails.
        {
            core::SourceManager Sources;
            const auto FileA = Sources.tryAddSource("a.ink", "0b\n");
            const auto FileB = Sources.tryAddSource("b.ink", "0b\n");
            ASSERT_TRUE(FileA.has_value());
            ASSERT_TRUE(FileB.has_value());
            const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(2U)};

            driver::ExpectedDiagnosticSpec ExpA{*FileA, Span, core::DiagnosticSeverity::Error, "INK-T0005", std::nullopt, Span};
            driver::ExpectedDiagnosticSpec ExpB{*FileB, Span, core::DiagnosticSeverity::Error, "INK-T0005", std::nullopt, Span};
            core::Diagnostic ActB1 = core::makeDiagnostic<core::DiagnosticKind::MissingBaseDigits>(Span);
            ActB1.Source = *FileB;
            core::Diagnostic ActB2 = core::makeDiagnostic<core::DiagnosticKind::MissingBaseDigits>(Span);
            ActB2.Source = *FileB;

            const std::vector<driver::ExpectedDiagnosticSpec> Expected = {ExpA, ExpB};
            const std::vector<core::Diagnostic> Actual = {ActB1, ActB2};
            const driver::UiVerifyResult Verified = driver::UiDiagnosticVerifier::verify(Expected, Actual, Sources);
            EXPECT_FALSE(Verified.Passed);
            ASSERT_EQ(Verified.VerificationErrors.size(), 2U);
            ink::test::expectDiagnostic(Verified.VerificationErrors[0], core::DiagnosticKind::DriverVerifyDiagnosticsMismatch);

            // Duplicate 1-to-1 matching: 1 expectation in B vs 2 actual diagnostics in B must fail; 2 expectations in B vs 2 actuals in B must pass.
            const std::vector<driver::ExpectedDiagnosticSpec> OneB = {ExpB};
            EXPECT_FALSE(driver::UiDiagnosticVerifier::verify(OneB, Actual, Sources).Passed);
            const std::vector<driver::ExpectedDiagnosticSpec> TwoB = {ExpB, ExpB};
            EXPECT_TRUE(driver::UiDiagnosticVerifier::verify(TwoB, Actual, Sources).Passed);
        }
    }

    // Verify inkc CLI end-to-end: --emit=tokens,preproc,ast, --emit=hir,llvm-ir,obj, --verify-diagnostics pass/fail, conflicting flags, and INK-D0006 read/length failures.
    TEST(ToolchainInkcCliTest, EndToEndCliEmitsVerifyAndIoErrors)
    {
        const std::filesystem::path InkoExe(INK_TEST_INKC_EXE);
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto& TempDir = Temp.path();
        std::error_code Ec;
        std::filesystem::create_directories(TempDir, Ec);
        ASSERT_FALSE(Ec);

        const std::filesystem::path GoodSrc = TempDir / "sample.ink";
        writeFileText(GoodSrc, "public func diff(a: i32, b: i32) -> i32\n{\n    return a - b;\n}\n");

        // 1) --version exits 0.
        const ProcessResult VerRes = runProcess(InkoExe, {"--version"});
        ASSERT_TRUE(VerRes.Launched);
        ASSERT_TRUE(VerRes.Exited);
        EXPECT_EQ(VerRes.ExitCode, 0);
        EXPECT_TRUE(VerRes.Stdout.starts_with("inkc "));
        EXPECT_TRUE(VerRes.Stderr.empty());

        // 2) --emit=tokens,preproc,ast emits all three Stage 0 artifacts and exits 0.
        const std::filesystem::path FrontOutDir = TempDir / "front_out";
        const ProcessResult FrontRes = runProcess(InkoExe, {"--emit=tokens,preproc,ast", "--out-dir", ink::test::pathString(FrontOutDir), ink::test::pathString(GoodSrc)});
        ASSERT_TRUE(FrontRes.Launched);
        ASSERT_TRUE(FrontRes.Exited);
        EXPECT_EQ(FrontRes.ExitCode, 0);
        EXPECT_TRUE(std::filesystem::exists(FrontOutDir / "sample.tokens", Ec));
        EXPECT_FALSE(Ec);
        EXPECT_TRUE(std::filesystem::exists(FrontOutDir / "sample.preproc", Ec));
        EXPECT_FALSE(Ec);
        EXPECT_TRUE(std::filesystem::exists(FrontOutDir / "sample.ast", Ec));
        EXPECT_FALSE(Ec);
        EXPECT_NE(readFileText(FrontOutDir / "sample.ast").find("diff"), std::string::npos);

        // 3) --emit=hir,llvm-ir,obj emits HIR, LLVM IR, and native object file and exits 0.
        const std::filesystem::path BackOutDir = TempDir / "back_out";
        const ProcessResult BackRes = runProcess(InkoExe, {"--emit=hir,llvm-ir,obj", "--out-dir", ink::test::pathString(BackOutDir), ink::test::pathString(GoodSrc)});
        ASSERT_TRUE(BackRes.Launched);
        ASSERT_TRUE(BackRes.Exited);
        EXPECT_EQ(BackRes.ExitCode, 0);
        EXPECT_TRUE(std::filesystem::exists(BackOutDir / "sample.hir", Ec));
        EXPECT_FALSE(Ec);
        EXPECT_TRUE(std::filesystem::exists(BackOutDir / "sample.ll", Ec));
        EXPECT_FALSE(Ec);
        const auto Native = driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Native);
        const auto ObjectSize = std::filesystem::file_size(BackOutDir / ("sample" + Native->ObjectFileExtension), Ec);
        ASSERT_FALSE(Ec);
        EXPECT_GT(ObjectSize, 0U);
        EXPECT_TRUE(BackRes.Stdout.empty());
        EXPECT_TRUE(BackRes.Stderr.empty());
        const std::string HirDump = readFileText(BackOutDir / "sample.hir");
        EXPECT_NE(HirDump.find("func diff(i32, i32) -> i32"), std::string::npos);
        EXPECT_NE(readFileText(BackOutDir / "sample.ll").find("sub i32"), std::string::npos);

        // 4) --verify-diagnostics exits 0 on matching expected error and 1 on mismatch.
        const std::filesystem::path VerifyPass = TempDir / "ui_pass.ink";
        writeFileText(VerifyPass, "// expected-error INK-T0005 @2:1..2:3\n0b\n");
        const ProcessResult VerifyPassRes = runProcess(InkoExe, {"--verify-diagnostics", ink::test::pathString(VerifyPass)});
        ASSERT_TRUE(VerifyPassRes.Launched);
        ASSERT_TRUE(VerifyPassRes.Exited);
        EXPECT_EQ(VerifyPassRes.ExitCode, 0);

        const std::filesystem::path VerifyFail = TempDir / "ui_fail.ink";
        writeFileText(VerifyFail, "0b\n");
        const ProcessResult VerifyFailRes = runProcess(InkoExe, {"--verify-diagnostics", ink::test::pathString(VerifyFail)});
        ASSERT_TRUE(VerifyFailRes.Launched);
        ASSERT_TRUE(VerifyFailRes.Exited);
        EXPECT_EQ(VerifyFailRes.ExitCode, 1);

        // 5) Combining --verify-diagnostics with --emit returns exit code 2 (INK-D0001).
        const ProcessResult ConflictRes = runProcess(InkoExe, {"--verify-diagnostics", "--emit=ast", ink::test::pathString(GoodSrc)});
        ASSERT_TRUE(ConflictRes.Launched);
        ASSERT_TRUE(ConflictRes.Exited);
        EXPECT_EQ(ConflictRes.ExitCode, 2);
        EXPECT_TRUE(ConflictRes.Stdout.empty());
        EXPECT_TRUE(ConflictRes.Stderr.contains("INK-D0001"));
        EXPECT_FALSE(ConflictRes.Stderr.contains("\x1b["));

        // 6) Unreadable / missing source file emits INK-D0006 and returns exit code 2.
        const std::filesystem::path MissingFile = TempDir / "does_not_exist.ink";
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            Diagnostics.addConsumer(Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);
            driver::DriverCompileRequest Req;
            Req.InputFiles = {MissingFile};
            const driver::DriverExecutionResult Res = Driver.compile(Req);
            Diagnostics.removeConsumer(Collector);
            EXPECT_EQ(Res.ExitCode, 2);
            ASSERT_EQ(Collector.diagnostics().size(), 1U);
            ink::test::expectDiagnostic(Collector.diagnostics()[0], core::DiagnosticKind::DriverSourceReadFailed);
        }
        const ProcessResult MissingCliRes = runProcess(InkoExe, {ink::test::pathString(MissingFile)});
        ASSERT_TRUE(MissingCliRes.Launched);
        ASSERT_TRUE(MissingCliRes.Exited);
        EXPECT_EQ(MissingCliRes.ExitCode, 2);

        // 7) Oversized source length boundary check fails before allocating/registering source text.
        const auto TooBig = core::SourceManager::checkSourceLength(core::SourceLocation::MaxByteOffset + 1U);
        EXPECT_FALSE(TooBig.has_value());
    }
    // A file, its normalized path and a hard link must all be protected from every writer.
    TEST(ToolchainDriverTest, ProtectsSourceAndEarlierArtifacts)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Source = Temp.path() / "sample.ink";
        const auto Alias = Temp.path() / "alias.ink";
        const std::string Original = "func sample() -> i32 { return 7; }\n";
        writeFileText(Source, Original);
        std::error_code Ec;
        std::filesystem::create_hard_link(Source, Alias, Ec);
        ASSERT_FALSE(Ec);
        for (const auto Target : {Source, Temp.path() / "." / "sample.ink", Alias})
        {
            for (auto Kind : {driver::EmitKind::Tokens, driver::EmitKind::Preproc, driver::EmitKind::Ast, driver::EmitKind::Hir, driver::EmitKind::LlvmIr, driver::EmitKind::Asm, driver::EmitKind::Obj})
            {
                core::SourceManager Sources;
                core::CollectingDiagnosticConsumer Collector;
                core::DiagnosticEngine Diagnostics(Sources);
                Diagnostics.addConsumer(Collector);
                driver::CompilerDriver Driver(Sources, Diagnostics);
                driver::DriverCompileRequest Req;
                Req.InputFiles = {Source};
                Req.OutputFile = Target;
                Req.EmitKinds = {Kind};
                const auto Result = Driver.compile(Req);
                EXPECT_FALSE(Result.Succeeded);
                EXPECT_TRUE(Result.EmittedFiles.empty());
                EXPECT_EQ(readFileText(Source), Original);
                ASSERT_EQ(Collector.diagnostics().size(), 1U);
                ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::DriverArtifactWriteFailed);
            }
        }
        const auto Earlier = Temp.path() / "sample.tokens";
        writeFileText(Earlier, "keep");
        writeFileText(Source, "func missing(\n");
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        driver::CompilerDriver Driver(Sources, Diagnostics);
        driver::DriverCompileRequest Req;
        Req.InputFiles = {Source};
        Req.EmitKinds = {driver::EmitKind::Tokens, driver::EmitKind::Ast};
        const auto Result = Driver.compile(Req);
        EXPECT_FALSE(Result.Succeeded);
        EXPECT_TRUE(Result.EmittedFiles.empty());
        EXPECT_EQ(readFileText(Earlier), "keep");
        EXPECT_FALSE(std::filesystem::exists(Temp.path() / "sample.ast", Ec));
        EXPECT_FALSE(Ec);
        const auto Other = Temp.path() / "other" / "sample.ink";
        writeFileText(Other, Original);
        Req.InputFiles.push_back(Other);
        Req.PackageRoot = Temp.path();
        Req.PackageName = "pkg";
        Req.OutputFile = Temp.path() / "pkg.other.sample.tokens";
        Req.EmitKinds = {driver::EmitKind::Tokens};
        EXPECT_EQ(Driver.compile(Req).ExitCode, 2);
        EXPECT_EQ(readFileText(Earlier), "keep");
    }

    // Unsupported emit kinds must fail before source reads, and lexical output skips later phases.
    TEST(ToolchainDriverTest, PlansOnlyRequestedStages)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        core::SourceManager Sources;
        core::CollectingDiagnosticConsumer Collector;
        core::DiagnosticEngine Diagnostics(Sources);
        Diagnostics.addConsumer(Collector);
        driver::CompilerDriver Driver(Sources, Diagnostics);
        driver::DriverCompileRequest Req;
        EXPECT_FALSE(Driver.compile(Req).Succeeded);
        ASSERT_EQ(Collector.diagnostics().size(), 1U);
        ink::test::expectDiagnostic(Collector.diagnostics()[0], core::DiagnosticKind::DriverMissingInput);
        Req.InputFiles = {Temp.path() / "bad.ink"};
        for (unsigned I = 0; I <= static_cast<unsigned>(driver::EmitKind::Link); ++I)
        {
            const auto Kind = static_cast<driver::EmitKind>(I);
            EXPECT_EQ(driver::parseEmitKind(driver::emitKindName(Kind)), Kind);
        }
        for (auto Kind : {static_cast<driver::EmitKind>(255)})
        {
            Collector.clear();
            Req.EmitKinds = {driver::EmitKind::Tokens, Kind};
            EXPECT_EQ(Driver.compile(Req).ExitCode, 2);
            ASSERT_EQ(Collector.diagnostics().size(), 1U);
            ink::test::expectDiagnostic(Collector.diagnostics()[0], core::DiagnosticKind::DriverInvalidArgument);
        }
        writeFileText(Req.InputFiles.front(), "func missing(\n");
        for (auto Kind : {driver::EmitKind::Tokens, driver::EmitKind::Preproc})
        {
            Req.EmitKinds = {Kind, Kind};
            const auto Result = Driver.compile(Req);
            EXPECT_TRUE(Result.Succeeded);
            ASSERT_EQ(Result.EmittedFiles.size(), 1U);
            EXPECT_FALSE(readFileText(Result.EmittedFiles.front()).empty());
        }
    }

    // The primary output follows compilation stage and backend priority even when requests repeat or arrive in reverse order.
    TEST(ToolchainDriverTest, SelectsPrimaryOutputByStageAndPriority)
    {
        using driver::EmitKind;
        driver::DriverCompileRequest Request;
        const auto Default = driver::planEmits(Request);
        ASSERT_TRUE(Default);
        ASSERT_NE(Default->Primary, nullptr);
        EXPECT_EQ(Default->Primary->Kind, EmitKind::InkMeta);
        EXPECT_EQ(Default->Primary->Scope, driver::EmitScope::Package);
        Request.EmitKinds = {EmitKind::Ast, EmitKind::Tokens, EmitKind::Ast};
        auto Plan = driver::planEmits(Request);
        ASSERT_TRUE(Plan);
        ASSERT_NE(Plan->Primary, nullptr);
        EXPECT_EQ(Plan->stage(), driver::EmitStage::Parse);
        EXPECT_EQ(Plan->Outputs.size(), 2U);
        EXPECT_EQ(Plan->Primary->Kind, EmitKind::Ast);
        EXPECT_EQ(Plan->Primary->Scope, driver::EmitScope::File);
        for (const auto& Kinds : {std::vector{EmitKind::Asm, EmitKind::LlvmIr, EmitKind::Hir}, std::vector{EmitKind::Hir, EmitKind::LlvmIr, EmitKind::Asm}})
        {
            Request.EmitKinds = Kinds;
            Plan = driver::planEmits(Request);
            ASSERT_TRUE(Plan);
            ASSERT_NE(Plan->Primary, nullptr);
            EXPECT_EQ(Plan->Primary->Kind, EmitKind::Asm);
            Request.EmitKinds.push_back(EmitKind::Obj);
            Plan = driver::planEmits(Request);
            ASSERT_TRUE(Plan);
            ASSERT_NE(Plan->Primary, nullptr);
            EXPECT_EQ(Plan->Primary->Kind, EmitKind::Obj);
        }
        Request.VerifyDiagnostics = true;
        EXPECT_FALSE(driver::planEmits(Request));
        Request.EmitKinds.clear();
        const auto Verify = driver::planEmits(Request);
        ASSERT_TRUE(Verify);
        EXPECT_TRUE(Verify->Outputs.empty());
        EXPECT_EQ(Verify->stage(), driver::EmitStage::Sema);
    }

    // A separate option can consume a literal @value supplied outside the response file that introduced it.
    TEST(ToolchainDriverTest, PreservesOptionStateAcrossResponseFiles)
    {
        ink::test::TemporaryDirectory Temp;
        const auto Path = Temp.path() / "options.rsp";
        writeFileText(Path, "--cpu=generic --emit=hir -o");
        const auto Response = "@" + driver::pathToUtf8(Path);
        const std::string_view Args[] = {Response, "@literal.obj", "--", "@input.ink"};
        const auto Request = driver::parseDriverArguments(Args);
        ASSERT_TRUE(Request);
        EXPECT_EQ(Request->TargetInput.Cpu, "generic");
        EXPECT_EQ(Request->OutputFile, std::filesystem::path("@literal.obj"));
        ASSERT_EQ(Request->InputFiles.size(), 1U);
        EXPECT_EQ(Request->InputFiles.front(), std::filesystem::path("@input.ink"));
    }

    // A response file and input/output names containing spaces and non-ASCII characters round trip through inkc.
    TEST(ToolchainDriverTest, UnicodePathsAndOptionValues)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Dir = Temp.path() / std::filesystem::path(u8"路径 含空格");
        const auto Input = Dir / std::filesystem::path(u8"样例.ink");
        const auto Output = Dir / std::filesystem::path(u8"输出.hir");
        const auto Rsp = Dir / std::filesystem::path(u8"选项.rsp");
        writeFileText(Input, "func value() -> i32 { return 42; }\n");
        writeFileText(Rsp, "--emit hir -o \"" + driver::pathToUtf8(Output) + "\" \"" + driver::pathToUtf8(Input) + "\"");
        const auto Cli = runProcess(INK_TEST_INKC_EXE, {"@" + driver::pathToUtf8(Rsp)});
        ASSERT_TRUE(Cli.Exited);
        EXPECT_EQ(Cli.ExitCode, 0);
        EXPECT_NE(readFileText(Output).find("func value"), std::string::npos);
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        driver::CompilerDriver Driver(Sources, Diagnostics);
        const std::string_view Bad[] = {"--error-format=json", "--color", "never", "--out-dir="};
        auto Style = core::DiagnosticOutputStyle::Human;
        auto Color = core::ColorPolicy::Always;
        const auto Failed = Driver.parseArguments(Bad, {}, &Style, &Color);
        ASSERT_FALSE(Failed);
        EXPECT_EQ(Style, core::DiagnosticOutputStyle::JsonLines);
        EXPECT_EQ(Color, core::ColorPolicy::Never);
        const std::string_view Good[] = {"--target-cpu", "generic", "--target-feature=+avx2,-fma", "--feature", "debug=false", "--feature=local", "--emit=tokens", "--emit", "tokens,ast"};
        const auto Parsed = Driver.parseArguments(Good);
        ASSERT_TRUE(Parsed);
        EXPECT_EQ(Parsed->TargetInput.Cpu, "generic");
        EXPECT_EQ(Parsed->TargetInput.MachineFeatures, (std::vector<std::string>{"+avx2", "-fma"}));
        EXPECT_EQ(Parsed->Features, (std::vector<std::pair<std::string, bool>>{{"debug", false}, {"local", true}}));
        EXPECT_EQ(Parsed->EmitKinds.size(), 2U);
    }

    // An out-of-line byte column cannot point at the next line's first character.
    TEST(ToolchainUiVerifierTest, RejectsNextLineAliases)
    {
        for (const auto* Break : {"\n", "\r\n"})
        {
            core::SourceManager Sources;
            const auto Column = std::to_string(2U + std::string_view(Break).size());
            const std::string Marker = "// expected-error INK-T0005 @2:" + Column + "..3:1";
            const auto Id = Sources.tryAddSource("alias.ink", Marker + "\nx" + Break + "y");
            ASSERT_TRUE(Id);
            const frontend::tokenizer::LineCommentRecord Comments[] = {
                {*Id, {core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(Marker.size())}},
            };
            std::vector<core::Diagnostic> Errors;
            EXPECT_TRUE(driver::UiDiagnosticVerifier::parseExpectations(*Id, Comments, Sources, Errors).empty());
            ASSERT_EQ(Errors.size(), 1U);
            ink::test::expectDiagnostic(Errors.front(), core::DiagnosticKind::DriverVerifyDiagnosticsMismatch);
        }
    }

    // Timeout and launch failure must not appear as ordinary process exit codes.
    TEST(ToolchainDriverTest, ProcessFailuresAndTimeout)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Missing = runProcess(Temp.path() / "absent", {});
        EXPECT_FALSE(Missing.Launched);
        EXPECT_FALSE(Missing.Exited);
        const auto Timed = runProcess(INK_TEST_TIMEOUT_EXE, {}, 25);
        EXPECT_TRUE(Timed.Launched);
        EXPECT_TRUE(Timed.TimedOut);
        EXPECT_FALSE(Timed.Exited);
    }

    // Oversize and short reads cannot produce padded text for source registration.
    TEST(ToolchainDriverTest, SourceLengthBeforeAllocationAndShortRead)
    {
        std::istringstream Stream("abc");
        EXPECT_FALSE(driver::readSourceText(Stream, std::numeric_limits<std::uintmax_t>::max()));
        EXPECT_FALSE(driver::readSourceText(Stream, static_cast<std::uintmax_t>(core::SourceLocation::MaxByteOffset) + 1));
        EXPECT_EQ(Stream.tellg(), std::streampos(0));
        EXPECT_FALSE(driver::readSourceText(Stream, 4U));
        std::istringstream Complete("abc");
        const auto Text = driver::readSourceText(Complete, 3);
        ASSERT_TRUE(Text);
        EXPECT_EQ(*Text, "abc");
        std::istringstream Empty;
        ASSERT_TRUE(driver::readSourceText(Empty, 0));
    }

    // Report a staged backend write failure against the requested output without rewriting unrelated paths or descriptions.
    TEST(ToolchainDriverTest, RemapsOnlyKnownBackendArtifactPaths)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        driver::DriverCompileRequest Request;
        Request.InputFiles = {Temp.path() / "sample.ink"};
        Request.OutputFile = Temp.path() / "custom.obj";
        Request.OutputCrateType = driver::CrateType::Obj;
        writeFileText(Request.InputFiles.front(), "source");
        INK_ASSERT_OK_AND_ASSIGN(const auto Plan, driver::planEmits(Request));
        INK_ASSERT_OK_AND_ASSIGN(const auto Package, driver::planSourceInputs(Request));
        INK_ASSERT_OK_AND_ASSIGN(const auto TargetSpec, driver::TargetSpecResolver::resolve(Request.TargetInput));
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        driver::ArtifactWriter Writer(Request, Diagnostics);
        ASSERT_TRUE(Writer.prepare(Plan, Package, TargetSpec));
        const auto Staged = driver::pathToUtf8(Writer.staged(driver::EmitKind::Obj));
        ASSERT_FALSE(Staged.empty());
        auto Error = core::makeDiagnostic<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, Staged, Staged);
        Writer.remapDiagnosticPath(Error);
        EXPECT_EQ(Error, core::makeDiagnostic<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, driver::pathToUtf8(*Request.OutputFile), Staged));

        const core::Diagnostic Unmapped[] = {
            core::makeDiagnostic<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, "unknown.obj", "write failed"),
            core::makeDiagnostic<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, "\xFF", "write failed"),
            core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Staged, "write failed"),
        };
        for (const auto& Original : Unmapped)
        {
            auto Unchanged = Original;
            Writer.remapDiagnosticPath(Unchanged);
            EXPECT_EQ(Unchanged, Original);
        }
    }

    // Crate defaults select a link, object or object plus manifest. Explicit outputs replace these defaults.
    TEST(ToolchainDriverTest, CrateDefaultsAndExplicitOutputSets)
    {
        using driver::CrateType;
        using driver::EmitKind;
        driver::DriverCompileRequest Request;
        EXPECT_EQ(Request.OutputCrateType, CrateType::Lib);
        const std::pair<CrateType, EmitKind> Cases[] = {
            {CrateType::Obj, EmitKind::Obj},
            {CrateType::Lib, EmitKind::InkMeta},
            {CrateType::Bin, EmitKind::Link},
            {CrateType::StaticLib, EmitKind::Link},
            {CrateType::Dylib, EmitKind::Link},
        };
        for (const auto& [Crate, Primary] : Cases)
        {
            Request.OutputCrateType = Crate;
            Request.EmitKinds.clear();
            INK_ASSERT_OK_AND_ASSIGN(const auto Default, driver::planEmits(Request));
            ASSERT_NE(Default.Primary, nullptr);
            EXPECT_EQ(Default.Primary->Kind, Primary);
            EXPECT_TRUE(Default.publishesPackage());
            EXPECT_EQ(Default.Outputs.size(), Crate == CrateType::Lib ? 2U : 1U);
            EXPECT_EQ(Default.selects(EmitKind::Obj), Crate == CrateType::Lib || Crate == CrateType::Obj);
            Request.EmitKinds = {EmitKind::LlvmIr};
            INK_ASSERT_OK_AND_ASSIGN(const auto Explicit, driver::planEmits(Request));
            EXPECT_TRUE(Explicit.selects(EmitKind::LlvmIr));
            EXPECT_EQ(Explicit.Outputs.size(), 1U);
            EXPECT_FALSE(Explicit.publishesPackage());
        }
    }

    // Another writer can commit a newer manifest before staged link delivery. A missing companion rolls back every user output.
    TEST(ToolchainDriverTest, LinkCompanionRollbackPreservesNewerManifest)
    {
        namespace fs = std::filesystem;
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        driver::DriverCompileRequest Request;
        Request.InputFiles = {Temp.path() / "sample.ink"};
        Request.OutputFile = Temp.path() / "library.dll";
        Request.OutputCrateType = driver::CrateType::Dylib;
        Request.EmitKinds = {driver::EmitKind::InkMeta, driver::EmitKind::Link};
        const auto Import = Temp.path() / "library.lib";
        writeFileText(Request.InputFiles.front(), "source");
        writeFileText(*Request.OutputFile, "old image");
        writeFileText(Import, "old import");
        INK_ASSERT_OK_AND_ASSIGN(const auto Plan, driver::planEmits(Request));
        INK_ASSERT_OK_AND_ASSIGN(const auto Package, driver::planSourceInputs(Request));
        INK_ASSERT_OK_AND_ASSIGN(const auto TargetSpec, driver::TargetSpecResolver::resolve(Request.TargetInput));
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        driver::ArtifactWriter Writer(Request, Diagnostics);
        ASSERT_TRUE(Writer.prepare(Plan, Package, TargetSpec));
        const auto Manifest = Writer.outputPath(driver::EmitKind::InkMeta);
        EXPECT_TRUE(Writer.staged(driver::EmitKind::InkMeta).empty());
        writeFileText(Manifest, "generation 1");
        const auto Staged = Writer.staged(driver::EmitKind::Link);
        ASSERT_EQ(Staged.filename(), Request.OutputFile->filename());
        writeFileText(Staged, "new image");
        const fs::path StagedImport = Staged.parent_path() / Import.filename();
        writeFileText(StagedImport, "new import");
        ASSERT_TRUE(Writer.addLinkCompanion(driver::pathToUtf8(StagedImport)));
        ASSERT_TRUE(Writer.addLinkCompanion(driver::pathToUtf8(Staged.parent_path() / "missing.pdb")));
        writeFileText(Manifest, "generation 2");
        std::vector<fs::path> Delivered;
        EXPECT_FALSE(Writer.publish(Delivered));
        EXPECT_TRUE(Delivered.empty());
        EXPECT_EQ(readFileText(Manifest), "generation 2");
        EXPECT_EQ(readFileText(*Request.OutputFile), "old image");
        EXPECT_EQ(readFileText(Import), "old import");
    }

    // If a later replacement fails, restore old files and never register an earlier partial output.
    TEST(ToolchainDriverTest, PublicationFailureRestoresEveryBackup)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        driver::DriverCompileRequest Request;
        Request.InputFiles = {Temp.path() / "sample.ink"};
        Request.EmitKinds = {driver::EmitKind::Tokens, driver::EmitKind::Preproc, driver::EmitKind::Ast};
        const auto First = Temp.path() / "sample.tokens";
        const auto NewFile = Temp.path() / "sample.preproc";
        const auto Last = Temp.path() / "sample.ast";
        writeFileText(Request.InputFiles.front(), "source");
        writeFileText(First, "old tokens");
        writeFileText(Last, "old AST");
        core::SourceManager Sources;
        core::CollectingDiagnosticConsumer Collector;
        core::DiagnosticEngine Diagnostics(Sources);
        Diagnostics.addConsumer(Collector);
        std::vector<std::filesystem::path> Published;
        const auto Plan = driver::planEmits(Request);
        const auto Package = driver::planSourceInputs(Request);
        const auto TargetSpec = driver::TargetSpecResolver::resolve(Request.TargetInput);
        ASSERT_TRUE(Plan);
        ASSERT_TRUE(Package);
        ASSERT_TRUE(TargetSpec);
        {
            driver::ArtifactWriter Writer(Request, Diagnostics);
            ASSERT_TRUE(Writer.prepare(*Plan, *Package, *TargetSpec));
            ASSERT_TRUE(Writer.write(driver::EmitKind::Tokens, 0, "new tokens"));
            ASSERT_TRUE(Writer.write(driver::EmitKind::Preproc, 0, "new preproc"));
            // The missing final file must undo both a replacement and a newly created output.
            EXPECT_FALSE(Writer.publish(Published));
        }
        EXPECT_TRUE(Published.empty());
        EXPECT_EQ(readFileText(First), "old tokens");
        std::error_code Ec;
        EXPECT_FALSE(std::filesystem::exists(NewFile, Ec));
        EXPECT_FALSE(Ec);
        EXPECT_EQ(readFileText(Last), "old AST");
        ASSERT_EQ(Collector.diagnostics().size(), 1U);
        ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::DriverArtifactWriteFailed);
        {
            driver::ArtifactWriter Writer(Request, Diagnostics);
            ASSERT_TRUE(Writer.prepare(*Plan, *Package, *TargetSpec));
            ASSERT_TRUE(Writer.write(driver::EmitKind::Tokens, 0, "new tokens"));
            ASSERT_TRUE(Writer.write(driver::EmitKind::Preproc, 0, "new preproc"));
            ASSERT_TRUE(Writer.write(driver::EmitKind::Ast, 0, "new AST"));
            std::filesystem::remove(Last, Ec);
            ASSERT_FALSE(Ec);
            std::filesystem::create_hard_link(Request.InputFiles.front(), Last, Ec);
            ASSERT_FALSE(Ec);
            EXPECT_FALSE(Writer.publish(Published));
        }
        EXPECT_TRUE(Published.empty());
        EXPECT_EQ(readFileText(First), "old tokens");
        EXPECT_EQ(readFileText(Last), "source");
    }

    // Prior style changes survive nested response failures, and each structured channel remains valid JSON.
    TEST(ToolchainInkcCliTest, StructuredResponseAndBatchDiagnostics)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Response = Temp.path() / "batch.rsp";
        writeFileText(Response, "--error-format=json --color=always @unknown.rsp");
        const auto Json = runProcess(INK_TEST_INKC_EXE, {"@" + driver::pathToUtf8(Response)});
        ASSERT_TRUE(Json.Exited);
        EXPECT_EQ(Json.ExitCode, 2);
        EXPECT_TRUE(Json.Stdout.empty());
        EXPECT_FALSE(Json.Stderr.contains("\x1b["));
        auto Record = llvm::json::parse(Json.Stderr);
        if (!Record)
        {
            FAIL() << llvm::toString(Record.takeError()) << Json.Stderr;
        }
        const auto* Object = Record->getAsObject();
        ASSERT_NE(Object, nullptr);
        EXPECT_EQ(Object->getString("code").value_or(""), "INK-D0003");
        EXPECT_TRUE(Object->getString("message").value_or("").contains("batch.rsp"));

        const auto First = Temp.path() / "first.ink";
        const auto Second = Temp.path() / "second.ink";
        writeFileText(First, "0b\n");
        writeFileText(Second, "0b\n");
        const auto Sarif = runProcess(INK_TEST_INKC_EXE, {"--error-format=sarif", "--emit=tokens", "--package-root", driver::pathToUtf8(Temp.path()), "--package-name=batch", driver::pathToUtf8(First), driver::pathToUtf8(Second)});
        ASSERT_TRUE(Sarif.Exited);
        EXPECT_EQ(Sarif.ExitCode, 1);
        EXPECT_TRUE(Sarif.Stdout.empty());
        auto Log = llvm::json::parse(Sarif.Stderr);
        if (!Log)
        {
            FAIL() << llvm::toString(Log.takeError()) << Sarif.Stderr;
        }
        const auto* Root = Log->getAsObject();
        ASSERT_NE(Root, nullptr);
        EXPECT_EQ(Root->getString("version").value_or(""), "2.1.0");
        const auto* Runs = Root->getArray("runs");
        ASSERT_NE(Runs, nullptr);
        ASSERT_EQ(Runs->size(), 1U);
        const auto* Run = Runs->front().getAsObject();
        ASSERT_NE(Run, nullptr);
        const auto* Results = Run->getArray("results");
        ASSERT_NE(Results, nullptr);
        EXPECT_EQ(Results->size(), 2U);
        std::error_code Error;
        EXPECT_FALSE(std::filesystem::exists(Temp.path() / "batch.first.tokens", Error));
        EXPECT_FALSE(Error);
        EXPECT_FALSE(std::filesystem::exists(Temp.path() / "batch.second.tokens", Error));
        EXPECT_FALSE(Error);
    }

    // -o belongs to the deepest requested output in either order, and a failed request leaves no deliverable.
    TEST(ToolchainInkcCliTest, HonorsPrimaryPathAndRejectsUnsupportedCrates)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Source = Temp.path() / "sample.ink";
        writeFileText(Source, "public func value() -> i32 { return 42; }\n");
        for (const auto* Kinds : {"hir,obj", "obj,hir"})
        {
            const auto Directory = Temp.path() / Kinds;
            const auto Primary = Directory / "other.bin";
            const auto Extras = Directory / "extras";
            const auto Result = runProcess(INK_TEST_INKC_EXE, {"--emit", Kinds, "-o", driver::pathToUtf8(Primary), "--out-dir", driver::pathToUtf8(Extras), driver::pathToUtf8(Source)});
            ASSERT_TRUE(Result.Exited);
            ASSERT_EQ(Result.ExitCode, 0) << Result.Stderr;
            EXPECT_FALSE(readFileText(Primary).empty());
            EXPECT_TRUE(readFileText(Extras / "sample.hir").contains("func value"));
        }
        const auto Native = driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Native);
        const auto Failed = runProcess(INK_TEST_INKC_EXE, {"--crate-type=exe", driver::pathToUtf8(Source)});
        ASSERT_TRUE(Failed.Exited);
        EXPECT_EQ(Failed.ExitCode, 2);
        EXPECT_TRUE(Failed.Stderr.contains("INK-D0001"));
        std::error_code Error;
        EXPECT_FALSE(std::filesystem::exists(Temp.path() / ("sample" + Native->ObjectFileExtension), Error));
        EXPECT_FALSE(Error);
    }

    // Runtime operands and conditions are invalid in comptime expressions even when requesting native objects.
    TEST(ToolchainInkcCliTest, RejectsRuntimeComptimeDependenciesBeforeObjectEmission)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Native = driver::TargetSpecResolver::resolve({});
        ASSERT_TRUE(Native);
        const auto Source = Temp.path() / "sample.ink";
        const auto Object = Temp.path() / ("sample" + Native->ObjectFileExtension);
        for (const auto* Text : {"public func value(a: i32) -> i32 { return comptime(a + 1); }\n", "public func value(b: bool) -> i32 { return comptime if (b) 1 else 2; }\n"})
        {
            writeFileText(Source, Text);
            const auto Result = runProcess(INK_TEST_INKC_EXE, {"--emit=obj", driver::pathToUtf8(Source)});
            ASSERT_TRUE(Result.Exited);
            EXPECT_EQ(Result.ExitCode, 1) << Result.Stderr;
            EXPECT_TRUE(Result.Stderr.contains("INK-S0901")) << Result.Stderr;
            std::error_code Error;
            EXPECT_FALSE(std::filesystem::exists(Object, Error));
            EXPECT_FALSE(Error);
        }
    }

    // Registering two physical aliases or two modules with one canonical name cannot publish a partial package.
    TEST(ToolchainDriverTest, RejectsDuplicateInputsAndFailedRegistration)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Main = Temp.path() / "main.ink";
        const auto First = Temp.path() / "a" / "x.ink";
        const auto Second = Temp.path() / "b" / "x.ink";
        const auto Conflict = Temp.path() / "a" / "x" / "mod.ink";
        writeFileText(Main, "func entry() -> i32 { return 42; }\n");
        writeFileText(First, "func a() -> i32 { return 1; }\n");
        writeFileText(Second, "func b() -> i32 { return missing; }\n");
        writeFileText(Conflict, "func c() -> i32 { return 2; }\n");
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        core::CollectingDiagnosticConsumer Collector;
        core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
        driver::CompilerDriver Driver(Sources, Diagnostics);
        driver::DriverCompileRequest Request;
        Request.PackageRoot = Temp.path();
        Request.PackageName = "main";
        Request.EmitKinds = {driver::EmitKind::Hir};
        const auto HardLink = Temp.path() / "alias.ink";
        std::error_code LinkError;
        std::filesystem::create_hard_link(Main, HardLink, LinkError);
        ASSERT_FALSE(LinkError);
        using Inputs = std::vector<std::filesystem::path>;
        const std::pair<Inputs, std::string_view> AliasCases[] = {
            {Inputs{Main, Main}, "main.main"},
            {Inputs{Main, HardLink}, "main.alias"},
            {Inputs{Main, Temp.path() / "." / "main.ink"}, "main.main"},
        };
        for (const auto& [Files, ExpectedModule] : AliasCases)
        {
            Collector.clear();
            Request.InputFiles = Files;
            const auto Result = Driver.compile(Request);
            EXPECT_EQ(Result.ExitCode, 1);
            EXPECT_TRUE(Result.EmittedFiles.empty());
            ASSERT_EQ(Collector.diagnostics().size(), 1U);
            ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::SemaModulePhysicalFileAlias);
            EXPECT_TRUE(core::formatDiagnosticMessage(Collector.diagnostics().front()).Message.contains(ExpectedModule));
        }
        Collector.clear();
        Request.InputFiles = {Main, First, Conflict};
        {
            const auto Result = Driver.compile(Request);
            EXPECT_EQ(Result.ExitCode, 1);
            EXPECT_TRUE(Result.EmittedFiles.empty());
            ASSERT_EQ(Collector.diagnostics().size(), 1U);
            ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::SemaModuleLeafDirConflict);
            EXPECT_TRUE(core::formatDiagnosticMessage(Collector.diagnostics().front()).Message.contains("main.a.x"));
        }
        // Oversized source lengths fail before allocating or registering any buffer in SourceManager with INK-D0006.
        {
            core::SourceManager LengthSources;
            std::istringstream EmptyStream;
            INK_ASSERT_ERROR_DIAGNOSTIC(driver::readSourceStream(LengthSources, EmptyStream, static_cast<std::uintmax_t>(core::SourceLocation::MaxByteOffset) + 1U, Temp.path() / "huge.ink"), DriverSourceReadFailed);
            EXPECT_EQ(LengthSources.sourceCount(), 0U);
        }
        Collector.clear();
        Request.InputFiles = {Main, First, Second};
        const auto Plan = driver::planSourceInputs(Request);
        ASSERT_TRUE(Plan);
        ASSERT_EQ(Plan->Files.size(), 3U);
        EXPECT_EQ(Plan->Files[1].ModuleName, "main.a.x");
        EXPECT_EQ(Plan->Files[2].ModuleName, "main.b.x");
        EXPECT_EQ(Driver.compile(Request).ExitCode, 1);
        EXPECT_TRUE(Collector.hasErrors());
        Collector.clear();
        Request.InputFiles = {Main, First, Conflict};
        Request.EmitKinds.clear();
        Request.VerifyDiagnostics = true;
        EXPECT_EQ(Driver.compile(Request).ExitCode, 1);
        EXPECT_TRUE(Collector.hasErrors());
        std::error_code Error;
        EXPECT_FALSE(std::filesystem::exists(Temp.path() / "main.hir", Error));
        EXPECT_FALSE(Error);
    }

    // Multi-file requests require both identity options before touching the disk, including token-only runs.
    TEST(ToolchainInkcCliTest, RequiresExplicitMultiFilePackageIdentity)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto First = driver::pathToUtf8(Temp.path() / "first.ink");
        const auto Second = driver::pathToUtf8(Temp.path() / "second.ink");
        using Arguments = std::vector<std::string>;
        for (const auto& Args : {Arguments{First, Second}, Arguments{"--emit=tokens", "--package-name=pkg", Second, First}, Arguments{"--package-root", driver::pathToUtf8(Temp.path()), First, Second}})
        {
            const auto Result = runProcess(INK_TEST_INKC_EXE, Args);
            ASSERT_TRUE(Result.Exited);
            EXPECT_EQ(Result.ExitCode, 2);
            EXPECT_TRUE(Result.Stderr.contains("INK-D0001")) << Result.Stderr;
            EXPECT_TRUE(Result.Stderr.contains("--package-name")) << Result.Stderr;
        }
    }

    // Only an implicit single-file root gives an ordinary file the package's root-module identity.
    TEST(ToolchainDriverTest, DistinguishesStandaloneAndExplicitPackageRoots)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Source = Temp.path() / "entry.ink";
        writeFileText(Source, "");
        driver::DriverCompileRequest Request;
        Request.InputFiles = {Source};
        const auto Standalone = driver::planSourceInputs(Request);
        ASSERT_TRUE(Standalone);
        EXPECT_EQ(Standalone->PackageName, "entry");
        EXPECT_EQ(Standalone->Root, Standalone->Files.front().PhysicalPath.parent_path());
        EXPECT_EQ(Standalone->Files.front().ModuleName, "entry");
        EXPECT_TRUE(Standalone->Files.front().IsDirectoryMod);
        Request.PackageRoot = Temp.path();
        EXPECT_FALSE(driver::planSourceInputs(Request));
        Request.PackageName = "pkg";
        const auto Explicit = driver::planSourceInputs(Request);
        ASSERT_TRUE(Explicit);
        EXPECT_EQ(Explicit->Files.front().ModuleName, "pkg.entry");
        EXPECT_FALSE(Explicit->Files.front().IsDirectoryMod);
        Request.PackageRoot.reset();
        for (const auto* File : {"std.ink", "mod.ink", "bad-name.ink"})
        {
            Request.InputFiles = {Temp.path() / File};
            writeFileText(Request.InputFiles.front(), "");
            Request.PackageName.reset();
            EXPECT_FALSE(driver::planSourceInputs(Request));
            Request.PackageName = "pkg";
            const auto Named = driver::planSourceInputs(Request);
            ASSERT_TRUE(Named);
            EXPECT_EQ(Named->Files.front().ModuleName, "pkg");
            EXPECT_TRUE(Named->Files.front().IsDirectoryMod);
        }
    }

    // Equal basenames in different modules retain distinct frontend artifacts and share one package HIR in both input orders.
    TEST(ToolchainDriverTest, QualifiesFrontendOutputsByModule)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Main = Temp.path() / "mod.ink";
        const auto First = Temp.path() / "a" / "x.ink";
        const auto Second = Temp.path() / "b" / "x.ink";
        writeFileText(Main, "func entry() -> i32 { return 0; }\n");
        writeFileText(First, "func first() -> i32 { return 1; }\n");
        writeFileText(Second, "func second() -> i32 { return 2; }\n");
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        driver::CompilerDriver Driver(Sources, Diagnostics);
        driver::DriverCompileRequest Request;
        Request.PackageRoot = Temp.path();
        Request.PackageName = "pkg";
        Request.EmitKinds = {driver::EmitKind::Tokens, driver::EmitKind::Preproc, driver::EmitKind::Ast, driver::EmitKind::Hir};
        Request.OutDir = Temp.path() / "specified";
        std::string PreviousHir;
        for (const auto& Files : {std::vector{Main, First, Second}, std::vector{Second, First, Main}})
        {
            const auto Directory = Request.OutDir.value_or(Temp.path());
            Request.InputFiles = Files;
            const auto Result = Driver.compile(Request);
            ASSERT_EQ(Result.ExitCode, 0);
            ASSERT_EQ(Result.EmittedFiles.size(), 10U);
            for (const auto* Extension : {".tokens", ".preproc", ".ast"})
            {
                EXPECT_TRUE(readFileText(Directory / (std::string("pkg") + Extension)).contains("entry"));
                EXPECT_TRUE(readFileText(Directory / (std::string("pkg.a.x") + Extension)).contains("first"));
                EXPECT_TRUE(readFileText(Directory / (std::string("pkg.b.x") + Extension)).contains("second"));
            }
            EXPECT_EQ(Result.EmittedHirText, readFileText(Directory / "pkg.hir"));
            EXPECT_TRUE(Result.EmittedHirText.contains("hir_module pkg.a.x\n"));
            EXPECT_TRUE(Result.EmittedHirText.contains("hir_module pkg.b.x\n"));
            if (!PreviousHir.empty())
            {
                EXPECT_EQ(Result.EmittedHirText, PreviousHir);
            }
            PreviousHir = Result.EmittedHirText;
            Request.OutDir.reset();
        }
    }

    // Independent semantic failures follow canonical module order even when source registration order is reversed.
    TEST(ToolchainDriverTest, OrdersSemanticDiagnosticsByModule)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto First = Temp.path() / "a" / "x.ink";
        const auto Second = Temp.path() / "b" / "x.ink";
        writeFileText(First, "public func first(a: i32) -> i32 { return comptime(a + 1); }\n");
        writeFileText(Second, "public func second(b: bool) -> i32 { return comptime if (b) 1 else 2; }\n");
        driver::DriverCompileRequest Request;
        Request.PackageRoot = Temp.path();
        Request.PackageName = "pkg";
        Request.EmitKinds = {driver::EmitKind::Hir};
        for (const auto& Files : {std::vector{First, Second}, std::vector{Second, First}})
        {
            core::SourceManager Sources;
            core::DiagnosticEngine Diagnostics(Sources);
            core::CollectingDiagnosticConsumer Collector;
            core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);
            Request.InputFiles = Files;
            const auto Result = Driver.compile(Request);
            EXPECT_EQ(Result.ExitCode, 1);
            EXPECT_TRUE(Result.EmittedFiles.empty());
            EXPECT_TRUE(Result.EmittedHirText.empty());
            std::vector<std::string> Paths;
            for (const auto& Entry : Collector.diagnostics())
            {
                if (Entry.Kind == core::DiagnosticKind::SemaComptimeForbiddenOperation)
                {
                    const auto Source = Sources.findSource(Entry.Source);
                    ASSERT_NE(Source, nullptr);
                    Paths.push_back(Source->name());
                }
            }
            EXPECT_EQ(Paths, (std::vector{driver::pathToUtf8(First), driver::pathToUtf8(Second)}));
        }
    }

    // Explicit package roots use mod.ink as the directory module and reject sources outside that root.
    TEST(ToolchainDriverTest, PlansCanonicalPackageRelativeModuleNames)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Root = Temp.path() / "pkg";
        const auto Main = Root / "mod.ink";
        const auto Nested = Root / "nested" / "mod.ink";
        const auto Leaf = Root / "nested" / std::filesystem::path(u8"caf\u00e9.ink");
        const auto Outside = Temp.path() / "outside.ink";
        for (const auto& Path : {Main, Nested, Leaf, Outside})
        {
            writeFileText(Path, "");
        }
        driver::DriverCompileRequest Request;
        Request.PackageName = "pkg";
        Request.PackageRoot = Root;
        Request.InputFiles = {Main, Nested, Leaf};
        const auto Plan = driver::planSourceInputs(Request);
        ASSERT_TRUE(Plan);
        ASSERT_EQ(Plan->Files.size(), 3U);
        EXPECT_EQ(Plan->Files[0].ModuleName, "pkg");
        EXPECT_TRUE(Plan->Files[0].IsDirectoryMod);
        EXPECT_EQ(Plan->Files[1].ModuleName, "pkg.nested");
        EXPECT_TRUE(Plan->Files[1].IsDirectoryMod);
        EXPECT_EQ(Plan->Files[2].ModuleName, "pkg.nested.café");
        EXPECT_FALSE(Plan->Files[2].IsDirectoryMod);
        Request.InputFiles.push_back(Outside);
        INK_ASSERT_ERROR_DIAGNOSTIC(driver::planSourceInputs(Request), DriverInvalidArgument);
    }

    // One engine can serve failed, cancelled, and successful requests with isolated limits, version and sysroot.
    TEST(ToolchainDriverTest, AppliesRequestConfigAndCancellation)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Source = Temp.path() / "sample.ink";
        writeFileText(Source, "#if (ink.version == version(1, 2, 3))\nfunc configured() -> i32 { return (((((((42))))))); }\n#endif\n");
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        core::CollectingDiagnosticConsumer Collector;
        core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
        driver::CompilerDriver Driver(Sources, Diagnostics);
        driver::DriverCompileRequest Request;
        Request.Environment = {};
        Request.InputFiles = {Source};
        Request.EmitKinds = {driver::EmitKind::Ast};
        Request.ExplicitSysroot = Temp.path() / "missing";
        Request.Environment.setRaw(core::ConfigKind::InkVersion, "invalid");
        EXPECT_EQ(Driver.compile(Request).ExitCode, 2);
        Request.Environment.setRaw(core::ConfigKind::InkVersion, "1.2.3");
        Request.Environment.setRaw(core::ConfigKind::ParserMaxRecursionDepth, "1");
        EXPECT_EQ(Driver.compile(Request).ExitCode, 1);
        ASSERT_TRUE(Request.LimitOverrides.parseAndAddOverride("ParserMaxRecursionDepth=100"));
        Collector.clear();
        const auto Parsed = Driver.compile(Request);
        ASSERT_TRUE(Parsed.Succeeded);
        ASSERT_EQ(Parsed.EmittedFiles.size(), 1U);
        EXPECT_TRUE(readFileText(Parsed.EmittedFiles.front()).contains("configured"));
        EXPECT_FALSE(Parsed.Sysroot);
        Request.EmitKinds = {driver::EmitKind::Hir};
        EXPECT_EQ(Driver.compile(Request).ExitCode, 2);
        ASSERT_EQ(Collector.diagnostics().size(), 1U);
        ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::DriverSysrootNotFound);

        core::CancellationSource Cancellation;
        Cancellation.cancel();
        Request.Cancel = Cancellation.token();
        Request.ExplicitSysroot = Temp.path();
        Request.EmitKinds.clear();
        Request.VerifyDiagnostics = true;
        Collector.clear();
        const auto Cancelled = Driver.compile(Request);
        EXPECT_TRUE(Cancelled.Cancelled);
        EXPECT_FALSE(Cancelled.Succeeded);
        EXPECT_TRUE(Cancelled.EmittedFiles.empty());
        EXPECT_EQ(Cancelled.ExitCode, 3);
        EXPECT_TRUE(Collector.diagnostics().empty());
        Request.Cancel = {};
        EXPECT_TRUE(Driver.compile(Request).Succeeded);
    }

    // Target capability and metadata failures bypass verification even when no source diagnostics were emitted.
    TEST(ToolchainDriverTest, ForwardsSpecialSemanticFailures)
    {
        core::SourceManager Sources;
        core::DiagnosticEngine Diagnostics(Sources);
        core::CollectingDiagnosticConsumer Collector;
        core::ScopedDiagnosticConsumer Subscription(Diagnostics, Collector);
        const auto Id = Sources.tryAddSource("test.ink", "x");
        ASSERT_TRUE(Id);
        const auto Span = core::SourceRange::fromByteOffsets(0, 1);
        sema::SemaCompileOutput Output;
        EXPECT_FALSE(driver::reportSemaFailure(Diagnostics, Output, "target"));
        Output.TargetFailure = sema::TargetCapabilityFailure{*Id, Span, "unsupported"};
        EXPECT_EQ(driver::reportSemaFailure(Diagnostics, Output, "target"), 1);
        ASSERT_EQ(Collector.diagnostics().size(), 1U);
        const auto& Target = Collector.diagnostics().front();
        ink::test::expectDiagnostic(Target, core::DiagnosticKind::CodeGenTargetInitFailed);
        EXPECT_EQ(Target.Source, *Id);
        EXPECT_EQ(Target.Span, Span);
        Output.TargetFailure.reset();
        Output.LoadFailure.emplace();
        Output.LoadFailure->ArtifactPath = "broken.inkmeta";
        Output.LoadFailure->Message = "truncated";
        Output.LoadFailure->Kind = sema::ModuleLoadErrorKind::ContainerCorrupted;
        EXPECT_EQ(driver::reportSemaFailure(Diagnostics, Output, "target"), 1);
        ASSERT_EQ(Collector.diagnostics().size(), 2U);
        ink::test::expectDiagnostic(Collector.diagnostics().back(), core::DiagnosticKind::InkMetaContainerCorrupted);
        Output.LoadFailure->Kind = sema::ModuleLoadErrorKind::InvalidRecordPayload;
        EXPECT_EQ(driver::reportSemaFailure(Diagnostics, Output, "target"), 1);
        ASSERT_EQ(Collector.diagnostics().size(), 3U);
        ink::test::expectDiagnostic(Collector.diagnostics().back(), core::DiagnosticKind::InkMetaInvalidRecordPayload);
        Output.LoadFailure->Kind = sema::ModuleLoadErrorKind::IncompatibleDependency;
        EXPECT_EQ(driver::reportSemaFailure(Diagnostics, Output, "target"), 1);
        ASSERT_EQ(Collector.diagnostics().size(), 4U);
        ink::test::expectDiagnostic(Collector.diagnostics().back(), core::DiagnosticKind::InkMetaIncompatibleDependency);
        Output.LoadFailure->Kind = sema::ModuleLoadErrorKind::Io;
        EXPECT_EQ(driver::reportSemaFailure(Diagnostics, Output, "target"), 2);
        ASSERT_EQ(Collector.diagnostics().size(), 5U);
        ink::test::expectDiagnostic(Collector.diagnostics().back(), core::DiagnosticKind::DriverSourceReadFailed);
    }

    // Backend target and conflict errors are compiler failures while artifact and startup I/O errors use status two.
    TEST(ToolchainDriverTest, ClassifiesBackendFailureByKind)
    {
        EXPECT_EQ(driver::backendFailureExitCode(core::DiagnosticKind::CodeGenTargetInitFailed), 1);
        EXPECT_EQ(driver::backendFailureExitCode(core::DiagnosticKind::CodeGenProgramLinkConflict), 1);
        EXPECT_EQ(driver::backendFailureExitCode(core::DiagnosticKind::CodeGenArtifactWriteFailed), 2);
        EXPECT_EQ(driver::backendFailureExitCode(core::DiagnosticKind::CodeGenInitStubFailed), 2);
    }

    // A broad substring can be reassigned to another diagnostic when a later constraint only matches the first.
    TEST(ToolchainUiVerifierTest, RematchesOverlappingConstraintsWithinBucket)
    {
        core::SourceManager Sources;
        const auto Source = Sources.tryAddSource("sample.ink", "x");
        ASSERT_TRUE(Source);
        const auto Span = core::SourceRange::fromByteOffsets(0, 1);
        auto First = core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>(Span, "arg", "shared narrow");
        auto Second = core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>(Span, "arg", "shared other");
        First.Source = Second.Source = *Source;
        const core::Diagnostic Actual[] = {First, Second};
        const driver::ExpectedDiagnosticSpec Expected[] = {
            {*Source, Span, core::DiagnosticSeverity::Error, First.code(), "shared", Span},
            {*Source, Span, core::DiagnosticSeverity::Error, First.code(), "shared narrow", Span},
        };
        EXPECT_TRUE(driver::UiDiagnosticVerifier::verify(Expected, Actual, Sources).Passed);
        auto Wildcard = Expected[0];
        Wildcard.MessageSubstring.reset();
        const std::vector<driver::ExpectedDiagnosticSpec> Markers(2048, Wildcard);
        const std::vector<core::Diagnostic> Repeated(2048, First);
        EXPECT_TRUE(driver::UiDiagnosticVerifier::verify(Markers, Repeated, Sources).Passed);
    }

    // Verify outputs are validated before reading sources, growing streams and reserved 'mod' segments are rejected, and --error-format=sarif --version/--help emit no SARIF on stderr.
    TEST(ToolchainDriverTest, PreparesOutputBeforeReadRejectsModAndGrowingAndSuppressesInfoSarif)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        // 1) Output path colliding with source fails BEFORE reading/registering the source into SourceManager.
        const auto Src = Temp.path() / "sample.ink";
        writeFileText(Src, "public func f() -> i32 { return 1; }\n");
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Sub(Diagnostics, Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);
            driver::DriverCompileRequest Req;
            Req.InputFiles = {Src};
            Req.OutputFile = Src;
            Req.EmitKinds = {driver::EmitKind::Hir};
            const auto Res = Driver.compile(Req);
            EXPECT_EQ(Res.ExitCode, 2);
            EXPECT_EQ(Sources.sourceCount(), 0U);
            ASSERT_EQ(Collector.diagnostics().size(), 1U);
            ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::DriverArtifactWriteFailed);
        }

        // 2) readSourceText rejects a stream that grew beyond its queried size.
        {
            std::istringstream Grown("abcd");
            EXPECT_FALSE(driver::readSourceText(Grown, 3U).has_value());
        }

        // 3) planSourceInputs rejects reserved 'mod' intermediate path segments.
        {
            const auto BadMod = Temp.path() / "sub" / "mod" / "x.ink";
            writeFileText(BadMod, "func g() -> void {}\n");
            driver::DriverCompileRequest Req;
            Req.PackageRoot = Temp.path();
            Req.PackageName = "pkg";
            Req.InputFiles = {BadMod};
            INK_ASSERT_ERROR_DIAGNOSTIC(driver::planSourceInputs(Req), DriverInvalidArgument);
        }

        // 4) --error-format=sarif combined with --version or --help must not emit SARIF JSON on stderr.
        for (const auto* Flag : {"--version", "--help"})
        {
            const ProcessResult Res = runProcess(INK_TEST_INKC_EXE, {"--error-format=sarif", Flag});
            ASSERT_TRUE(Res.Exited);
            EXPECT_EQ(Res.ExitCode, 0);
            EXPECT_FALSE(Res.Stdout.empty());
            EXPECT_TRUE(Res.Stderr.empty()) << Flag << ": " << Res.Stderr;
        }
    }

    // Stage 2 member registration reports the duplicate name and the previous declaration in the CLI.
    TEST(ToolchainUiVerifierTest, ChecksDuplicateFieldRangeAndRelatedDeclaration)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Path = Temp.path() / "field_error.ink";
        const auto File = ink::test::pathString(Path);
        const auto Check = [&](const char* Range, bool Matches)
        {
            writeFileText(Path, std::string("// expected-error INK-S0211 @") + Range + R"ink(
struct Cell {
    var n: i32;
    var n: i32;
}
)ink");
            const auto Verified = runProcess(INK_TEST_INKC_EXE, {"--verify-diagnostics", File});
            ASSERT_TRUE(Verified.Exited);
            if (Matches)
            {
                EXPECT_EQ(Verified.ExitCode, 0) << Verified.Stderr;
                EXPECT_TRUE(Verified.Stderr.empty()) << Verified.Stderr;
            }
            else
            {
                EXPECT_NE(Verified.ExitCode, 0);
                EXPECT_TRUE(Verified.Stderr.contains("INK-D0012")) << Verified.Stderr;
            }
        };
        Check("3:9..3:10", false);
        Check("4:9..4:10", true);
        const auto Reported = runProcess(INK_TEST_INKC_EXE, {File});
        ASSERT_TRUE(Reported.Exited);
        EXPECT_NE(Reported.ExitCode, 0);
        EXPECT_TRUE(Reported.Stderr.contains("field_error.ink:4:9: error[INK-S0211]")) << Reported.Stderr;
        EXPECT_TRUE(Reported.Stderr.contains("field_error.ink:3:9: note: previous declaration")) << Reported.Stderr;
    }

    // Configuration lints reach the public sink once, with their final severity, independently of source verification.
    TEST(ToolchainUiVerifierTest, SeparatesUnknownCommandLineLintFromSourceMarkers)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const auto Path = Temp.path() / "config_lint.ink";
        const auto File = ink::test::pathString(Path);
        writeFileText(Path, "public func f() -> i32 { return 1; }\n");
        const auto Warn = runProcess(INK_TEST_INKC_EXE, {"--verify-diagnostics", "-W", "no_such_lint", File});
        ASSERT_TRUE(Warn.Exited);
        EXPECT_EQ(Warn.ExitCode, 0) << Warn.Stderr;
        EXPECT_TRUE(Warn.Stderr.contains("unknown lint name 'no_such_lint'")) << Warn.Stderr;
        EXPECT_FALSE(Warn.Stderr.contains("#[allow"));
        EXPECT_FALSE(Warn.Stderr.contains("INK-D0012"));
        ASSERT_NE(Warn.Stderr.find("INK-S9014"), std::string::npos);
        EXPECT_EQ(Warn.Stderr.find("INK-S9014"), Warn.Stderr.rfind("INK-S9014"));

        const auto Deny = runProcess(INK_TEST_INKC_EXE, {"--verify-diagnostics", "-W", "no_such_lint", "-D", "unknown_lint", File});
        ASSERT_TRUE(Deny.Exited);
        EXPECT_EQ(Deny.ExitCode, 1) << Deny.Stderr;
        EXPECT_TRUE(Deny.Stderr.contains("INK-S9014")) << Deny.Stderr;
        EXPECT_FALSE(Deny.Stderr.contains("INK-D0012")) << Deny.Stderr;

        writeFileText(Path, "// expected-error INK-S0201 @2:33..2:40\npublic func f() -> i32 { return missing; }\n");
        const auto Allow = runProcess(INK_TEST_INKC_EXE, {"--verify-diagnostics", "-W", "no_such_lint", "-A", "unknown_lint", File});
        ASSERT_TRUE(Allow.Exited);
        EXPECT_EQ(Allow.ExitCode, 0) << Allow.Stderr;
        EXPECT_TRUE(Allow.Stderr.empty()) << Allow.Stderr;
    }

    // Verify UiDiagnosticVerifier rejects unknown diagnostic codes with INK-D0012 and verifies Sema errors, warnings, and -D/-A overrides end-to-end.
    TEST(ToolchainUiVerifierTest, RejectsUnknownCodesAndVerifiesSemaDiagnosticsWithLintOverrides)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        // 1) Unknown diagnostic code fails marker parsing immediately with INK-D0012.
        {
            core::SourceManager Sources;
            const std::string Marker = "// expected-error INK-FOOBAR @2:1..2:2";
            const auto Src = Sources.tryAddSource("bad_code.ink", Marker + "\n0b\n");
            ASSERT_TRUE(Src);
            const frontend::tokenizer::LineCommentRecord Rec{*Src, core::SourceRange::fromByteOffsets(0U, Marker.size())};
            std::vector<core::Diagnostic> Errors;
            const auto Specs = driver::UiDiagnosticVerifier::parseExpectations(*Src, std::span<const frontend::tokenizer::LineCommentRecord>(&Rec, 1U), Sources, Errors);
            EXPECT_TRUE(Specs.empty());
            ASSERT_EQ(Errors.size(), 1U);
            ink::test::expectDiagnostic(Errors.front(), core::DiagnosticKind::DriverVerifyDiagnosticsMismatch);
        }

        // 2) End-to-end Sema --verify-diagnostics for undefined symbol (INK-S0201) and unused variable warning (INK-S9001) under default, -D, and -A.
        const auto SemaErrFile = Temp.path() / "sema_err.ink";
        writeFileText(SemaErrFile, R"ink(// expected-error INK-S0201 @4:12..4:19
public func f() -> i32
{
    return missing;
}
)ink");
        const ProcessResult ErrRes = runProcess(INK_TEST_INKC_EXE, {"--verify-diagnostics", ink::test::pathString(SemaErrFile)});
        ASSERT_TRUE(ErrRes.Exited);
        EXPECT_EQ(ErrRes.ExitCode, 0) << ErrRes.Stderr;

        const auto WarnFile = Temp.path() / "sema_warn.ink";
        writeFileText(WarnFile, R"ink(// expected-warning INK-S9001 @4:11..4:25
public func f(x: i32) -> i32
{
    const y: i32 = x + 1;
    return x;
}
)ink");
        const ProcessResult WarnRes = runProcess(INK_TEST_INKC_EXE, {"--verify-diagnostics", ink::test::pathString(WarnFile)});
        ASSERT_TRUE(WarnRes.Exited);
        EXPECT_EQ(WarnRes.ExitCode, 0) << WarnRes.Stderr;

        const auto DenyFile = Temp.path() / "sema_deny.ink";
        writeFileText(DenyFile, R"ink(// expected-error INK-S9001 @4:11..4:25
public func f(x: i32) -> i32
{
    const y: i32 = x + 1;
    return x;
}
)ink");
        const ProcessResult DenyRes = runProcess(INK_TEST_INKC_EXE, {"--verify-diagnostics", "-D", "unused_variable", ink::test::pathString(DenyFile)});
        ASSERT_TRUE(DenyRes.Exited);
        EXPECT_EQ(DenyRes.ExitCode, 0) << DenyRes.Stderr;

        const auto AllowFile = Temp.path() / "sema_allow.ink";
        writeFileText(AllowFile, R"ink(public func f(x: i32) -> i32
{
    const y: i32 = x + 1;
    return x;
}
)ink");
        const ProcessResult AllowRes = runProcess(INK_TEST_INKC_EXE, {"--verify-diagnostics", "-A", "unused_variable", ink::test::pathString(AllowFile)});
        ASSERT_TRUE(AllowRes.Exited);
        EXPECT_EQ(AllowRes.ExitCode, 0) << AllowRes.Stderr;

        // 3) Raw-byte errors (BOM / NUL), multiline spans, and zero-width spans in --verify-diagnostics.
        {
            const auto BomFile = Temp.path() / "bom_err.ink";
            writeFileText(BomFile, std::string("\xEF\xBB\xBF", 3U) + "func f() -> void {}\n");
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Sub(Diagnostics, Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);
            driver::DriverCompileRequest Req;
            Req.InputFiles = {BomFile};
            Req.VerifyDiagnostics = true;
            const auto Res = Driver.compile(Req);
            EXPECT_EQ(Res.ExitCode, 1);
            ASSERT_FALSE(Collector.diagnostics().empty());
            ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::DriverVerifyDiagnosticsMismatch);
        }
        {
            const auto MultiFile = Temp.path() / "multiline_span.ink";
            writeFileText(MultiFile, "// expected-error INK-T0019 @2:1..3:4\n/*\nend");
            const ProcessResult MultiRes = runProcess(INK_TEST_INKC_EXE, {"--verify-diagnostics", ink::test::pathString(MultiFile)});
            ASSERT_TRUE(MultiRes.Exited);
            EXPECT_EQ(MultiRes.ExitCode, 0) << MultiRes.Stderr;
        }
        {
            core::SourceManager Sources;
            const std::string Marker = "// expected-error INK-P0001 @2:5..2:5";
            const auto Src = Sources.tryAddSource("zero_width.ink", Marker + "\nfunc\n");
            ASSERT_TRUE(Src);
            const frontend::tokenizer::LineCommentRecord Rec{*Src, core::SourceRange::fromByteOffsets(0U, Marker.size())};
            std::vector<core::Diagnostic> Errors;
            const auto Specs = driver::UiDiagnosticVerifier::parseExpectations(*Src, std::span<const frontend::tokenizer::LineCommentRecord>(&Rec, 1U), Sources, Errors);
            EXPECT_TRUE(Errors.empty());
            ASSERT_EQ(Specs.size(), 1U);
            EXPECT_EQ(Specs.front().PrimaryRange.getBegin(), Specs.front().PrimaryRange.getEnd());
        }
    }

    // Verify driver rejects multi-file -o with INK-D0001, reports INK-D0006 before implicit stem check, guards oversized streams, and returns exit code 3 on cancellation in --verify-diagnostics.
    TEST(ToolchainDriverTest, RejectsMultiFileOutputMissingHyphenFileOversizedStreamAndVerifyCancel)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        // 1) Multi-file per-file emit combined with -o is rejected with INK-D0001.
        {
            const auto ModA = Temp.path() / "pkg" / "a.ink";
            const auto ModB = Temp.path() / "pkg" / "b.ink";
            writeFileText(ModA, "func a() -> void {}\n");
            writeFileText(ModB, "func b() -> void {}\n");
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Sub(Diagnostics, Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);
            driver::DriverCompileRequest Req;
            Req.PackageRoot = Temp.path() / "pkg";
            Req.PackageName = "pkg";
            Req.InputFiles = {ModA, ModB};
            Req.EmitKinds = {driver::EmitKind::Tokens};
            Req.OutputFile = Temp.path() / "combined.tokens";
            const auto Res = Driver.compile(Req);
            EXPECT_EQ(Res.ExitCode, 2);
            ASSERT_EQ(Collector.diagnostics().size(), 1U);
            ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::DriverInvalidArgument);
        }

        // 2) Missing input file with hyphenated stem reports INK-D0006 rather than INK-D0001 and registers zero sources.
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Sub(Diagnostics, Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);
            driver::DriverCompileRequest Req;
            Req.InputFiles = {Temp.path() / "non-existent.ink"};
            const auto Res = Driver.compile(Req);
            EXPECT_EQ(Res.ExitCode, 2);
            EXPECT_EQ(Sources.sourceCount(), 0U);
            ASSERT_EQ(Collector.diagnostics().size(), 1U);
            ink::test::expectDiagnostic(Collector.diagnostics().front(), core::DiagnosticKind::DriverSourceReadFailed);
        }

        // 3) readSourceText rejects oversized length before allocating or reading from stream.
        {
            std::istringstream Tiny("x");
            const auto Oversized = driver::readSourceText(Tiny, static_cast<std::uintmax_t>(core::SourceLocation::MaxByteOffset) + 1U);
            EXPECT_FALSE(Oversized.has_value());
            EXPECT_EQ(Tiny.tellg(), std::streampos(0));
        }

        // 4) Pre-cancelled --verify-diagnostics exits with code 3 and emits no public diagnostics.
        {
            const auto BadSrc = Temp.path() / "cancel_verify.ink";
            writeFileText(BadSrc, "0b\n");
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diagnostics(Sources);
            core::ScopedDiagnosticConsumer Sub(Diagnostics, Collector);
            driver::CompilerDriver Driver(Sources, Diagnostics);
            driver::DriverCompileRequest Req;
            Req.InputFiles = {BadSrc};
            Req.VerifyDiagnostics = true;
            core::CancellationSource CancelSrc;
            CancelSrc.cancel();
            Req.Cancel = CancelSrc.token();
            const auto Res = Driver.compile(Req);
            EXPECT_TRUE(Res.Cancelled);
            EXPECT_EQ(Res.ExitCode, 3);
            EXPECT_TRUE(Collector.diagnostics().empty());
        }
    }
} // namespace ink::toolchain::test
