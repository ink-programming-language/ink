#include "../process.h"
#include "../sema/builtin_fixture.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/sha256.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/inkmeta/dependency_verifier.h"
#include "ink/inkmeta/inkmeta_module_provider.h"
#include "ink/inkmeta/inkmeta_serializer.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/inkmeta/program_link_verifier.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/target/target_context.h"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace ink::inkmeta::test
{
    namespace
    {
        std::optional<frontend::parser::ParsedUnit> parseSourceModule(frontend::FrontendContext& Frontend, const target::TargetContext& Target, std::string Name, std::string Code)
        {
            auto Added = Frontend.sourceManager().tryAddSource(std::move(Name), std::move(Code));
            if (!Added)
            {
                return std::nullopt;
            }
            const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, *Added);
            if (!Tokens.succeeded())
            {
                return std::nullopt;
            }
            frontend::preprocessor::PreprocessorStandardOptions PpOpts;
            PpOpts.Target = Target;
            auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PpOpts);
            if (!Env)
            {
                return std::nullopt;
            }
            const auto Preprocessed = frontend::preprocessor::preprocess(Frontend, Tokens, *Env);
            if (!Preprocessed.succeeded())
            {
                return std::nullopt;
            }
            auto Unit = frontend::parser::parse(Frontend, Preprocessed);
            if (!Unit.Succeeded || Unit.Root == nullptr)
            {
                return std::nullopt;
            }
            return Unit;
        }

        struct PublishedPackageResult
        {
                std::string MetaPath;
                std::string CodePath;
                std::array<std::uint8_t, 16> BuildUuid{};
        };

        std::expected<PublishedPackageResult, std::string> compileAndPublishPackage(const std::filesystem::path& OutDir, std::string_view PackageName, std::string_view ModulePath, std::string SourceCode, const target::TargetContext& Target, PackageStoreRegistry* ExistingDeps = nullptr, std::span<const core::Diagnostic> WarningsToSave = {}, const BuildInputSummary* Inputs = nullptr, const BackendBuildKey* BackendOverride = nullptr, std::span<const GeneratedLinkSymbol> GenSymbols = {}, std::optional<frontend::preprocessor::PreprocessorEnvDigest> PreprocDigest = std::nullopt)
        {
            core::SourceManager Sources;
            core::DiagnosticEngine Diags(Sources);
            core::CollectingDiagnosticConsumer Collector;
            core::ScopedDiagnosticConsumer Scope(Diags, Collector);
            frontend::FrontendContext Frontend(Sources, Diags);

            auto Parsed = parseSourceModule(Frontend, Target, std::string(PackageName) + ".ink", std::move(SourceCode));
            if (!Parsed)
            {
                return std::unexpected("failed to parse producer source for " + std::string(PackageName));
            }

            sema::SemaContext SemaCtx(Frontend, core::SemaConfigLimits{});
            sema::SemaSessionOptions Opts;
            Opts.CurrentPackageName = std::string(PackageName);
            Opts.Mode = sema::BootstrapMode::NoCore;
            Opts.PackageRootDir = ink::test::pathString(OutDir);
            sema::SemaSession Session(SemaCtx, Target, Opts);
            Session.setPreprocEnvDigest(PreprocDigest);
            sema::bindTestBuiltins(Session);

            PackageStoreRegistry LocalRegistry;
            if (ExistingDeps != nullptr)
            {
                if (auto Inh = LocalRegistry.inheritPinnedPackages(*ExistingDeps); !Inh)
                {
                    return std::unexpected("failed to inherit deps: " + Inh.error().Message);
                }
                if (auto Wire = LocalRegistry.wireAndVerifyAllDependencies(); !Wire)
                {
                    return std::unexpected("failed to wire deps: " + Wire.error().Message);
                }
                for (const auto& DepStore : LocalRegistry.stores())
                {
                    if (auto Att = DepStore->attachModulesToSession(Session); !Att)
                    {
                        return std::unexpected("failed to attach dep module: " + Att.error().Message);
                    }
                }
            }

            auto ModRes = Session.registerSourceModule(std::string(PackageName), std::string(ModulePath), std::string(PackageName) + ".ink", false, Parsed->Source, Parsed->Root);
            if (!ModRes)
            {
                return std::unexpected("failed to register source module");
            }

            sema::SemaDriver Driver(Session);
            const std::array<sema::ModuleId, 1> Mods = {*ModRes};
            auto Output = Driver.compilePackage(Mods);
            if (!Output.Succeeded || Collector.hasErrors())
            {
                std::string ErrDetail = "sema compilation failed for " + std::string(PackageName);
                for (const auto& D : Collector.diagnostics())
                {
                    ErrDetail += "\n  " + core::formatDiagnosticMessage(D).Message;
                }
                return std::unexpected(std::move(ErrDetail));
            }

            const std::string MetaPath = ink::test::pathString(OutDir / (std::string(PackageName) + ".inkmeta"));
            const std::string CodeBase = ink::test::pathString(OutDir / (std::string(PackageName) + ".o"));
            auto Pub = PackagePublication::begin(MetaPath, CodeBase);
            if (!Pub)
            {
                return std::unexpected("PackagePublication::begin failed: " + Pub.error().Message);
            }
            {
                std::ofstream CodeOut(std::string((*Pub)->codeArtifactPath()), std::ios::binary);
                CodeOut << "OBJ:" << PackageName;
            }

            BackendBuildKey Backend;
            if (BackendOverride != nullptr)
            {
                Backend = *BackendOverride;
            }
            else
            {
                Backend.CompilerVersion = "0.1.0";
                Backend.LlvmVersion = "22.1.8";
                Backend.TargetTriple = "x86_64-pc-windows-msvc";
                Backend.OptLevel = codegen::CodeGenOptLevel::O0;
                Backend.RelocModel = codegen::RelocModelKind::PIC;
            }

            InkMetaSerializer Serializer(Session, Output, Driver.mangler());
            const std::unordered_map<std::string, bool> Features;
            auto Published = Serializer.emitPackageMetadata(PackageName, Mods, **Pub, CompanionArtifactKind::ObjectFile, Backend, Features, WarningsToSave, GenSymbols, {}, {}, LocalRegistry, Inputs);
            if (!Published)
            {
                return std::unexpected("emitPackageMetadata failed: " + Published.error().Message);
            }

            PublishedPackageResult Res;
            Res.MetaPath = MetaPath;
            Res.CodePath = std::string((*Pub)->codeArtifactPath());
            std::memcpy(Res.BuildUuid.data(), (*Published)->buildUuid().data(), 16U);
            return Res;
        }
    } // namespace

    // Verify full producer-to-sourceless-consumer .inkmeta round-trip including comptime evaluation of id(7) == 7, constants, structs, and functions.
    TEST(InkMetaSemanticRoundTripTest, PublishAndConsumeSourcelessPackageWithComptimeEval)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const target::TargetContext Target = target::TargetContext::native();

        const std::string LibCode = R"(
public comptime const Magic: i32 = 42;

public struct Pair
{
    public var x: i32;
    public var y: i32;
}

public enum Color
{
    case Red = 1;
    case Blue = 2;
}

public func add(a: i32, b: i32) -> i32
{
    return a + b;
}

public comptime func id(x: i32) -> i32
{
    return x;
}
)";
        auto Published = compileAndPublishPackage(Temp.path(), "libpkg", "libpkg", LibCode, Target);
        ASSERT_TRUE(Published.has_value()) << Published.error();
        EXPECT_TRUE(std::filesystem::exists(Published->MetaPath));
        EXPECT_TRUE(std::filesystem::exists(Published->CodePath));

        // Now compile a consumer package in a completely fresh SemaSession using ONLY libpkg.inkmeta (no libpkg source code).
        PackageStoreRegistry ConsumerRegistry;
        auto Loaded = ConsumerRegistry.loadAndRegisterPackage("libpkg", Published->MetaPath, true);
        ASSERT_TRUE(Loaded.has_value()) << Loaded.error().Message;
        ASSERT_TRUE(ConsumerRegistry.wireAndVerifyAllDependencies().has_value());
        ASSERT_TRUE((*Loaded)->verifyAllRecordsStructure().has_value());

        core::SourceManager ConsumerSources;
        core::DiagnosticEngine ConsumerDiags(ConsumerSources);
        core::CollectingDiagnosticConsumer ConsumerCollector;
        core::ScopedDiagnosticConsumer ConsumerScope(ConsumerDiags, ConsumerCollector);
        frontend::FrontendContext ConsumerFrontend(ConsumerSources, ConsumerDiags);

        const std::string AppCode = R"(
import libpkg;

public comptime const CheckedId: i32 = libpkg.id(7);
public comptime const CheckedMagic: i32 = libpkg.Magic;

public func useLib(p: libpkg.Pair) -> i32
{
    return libpkg.add(p.x, p.y) + CheckedId + CheckedMagic;
}
)";
        auto AppParsed = parseSourceModule(ConsumerFrontend, Target, "app.ink", AppCode);
        ASSERT_TRUE(AppParsed.has_value());

        sema::SemaContext ConsumerSemaCtx(ConsumerFrontend, core::SemaConfigLimits{});
        sema::SemaSessionOptions ConsumerOpts;
        ConsumerOpts.CurrentPackageName = "app";
        ConsumerOpts.Mode = sema::BootstrapMode::NoCore;
        sema::SemaSession ConsumerSession(ConsumerSemaCtx, Target, ConsumerOpts);
        sema::bindTestBuiltins(ConsumerSession);

        auto Attached = (*Loaded)->attachModulesToSession(ConsumerSession);
        ASSERT_TRUE(Attached.has_value()) << Attached.error().Message;
        ASSERT_EQ(Attached->size(), 1U);

        auto AppMod = ConsumerSession.registerSourceModule("app", "app", "app.ink", false, AppParsed->Source, AppParsed->Root);
        ASSERT_TRUE(AppMod.has_value());

        sema::SemaDriver ConsumerDriver(ConsumerSession);
        const std::array<sema::ModuleId, 1> AppMods = {*AppMod};
        auto ConsumerOut = ConsumerDriver.compilePackage(AppMods);
        if (!ConsumerOut.Succeeded)
        {
            for (const auto& D : ConsumerCollector.diagnostics())
            {
                ADD_FAILURE() << "Consumer diag: " << core::formatDiagnosticMessage(D).Message;
            }
        }
        ASSERT_TRUE(ConsumerOut.Succeeded);
        EXPECT_FALSE(ConsumerCollector.hasErrors());

        // Verify libpkg.id(7) evaluated to 7 and libpkg.Magic evaluated to 42 at compile time!
        bool VerifiedId = false;
        bool VerifiedMagic = false;
        for (const auto& H : ConsumerSession.declHeadersInModule(*AppMod))
        {
            const std::string_view Name = core::NamePool::instance().text(H.Name);
            if (Name == "CheckedId")
            {
                const auto ValId = ConsumerSession.findComptimeConstVal(H.Def, nullptr);
                ASSERT_TRUE(ValId.has_value());
                const auto& Val = ConsumerSession.constValPool().get(*ValId);
                EXPECT_EQ(Val.intValue().tryGetInt64(), std::optional<std::int64_t>{7LL});
                VerifiedId = true;
            }
            else if (Name == "CheckedMagic")
            {
                const auto ValId = ConsumerSession.findComptimeConstVal(H.Def, nullptr);
                ASSERT_TRUE(ValId.has_value());
                const auto& Val = ConsumerSession.constValPool().get(*ValId);
                EXPECT_EQ(Val.intValue().tryGetInt64(), std::optional<std::int64_t>{42LL});
                VerifiedMagic = true;
            }
        }
        EXPECT_TRUE(VerifiedId);
        EXPECT_TRUE(VerifiedMagic);

        // Verify ProgramLinkVerifier accepts the published libpkg snapshot cleanly.
        auto LinkCheck = ProgramLinkVerifier::verify(ConsumerRegistry, Target, {}, true);
        EXPECT_TRUE(LinkCheck.has_value());
    }

    // Verify InkMetaDependencyVerifier validates BuildInputs, detects source/artifact tampering, and restores saved semantic warnings.
    TEST(InkMetaSemanticRoundTripTest, DependencyVerifierCacheHitMissAndWarningReplay)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const target::TargetContext Target = target::TargetContext::native();

        BuildInputSummary Inputs;
        const std::string SrcText = "public func f() -> i32 { return 1; }\n";
        const core::Sha256Digest SrcSha = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(SrcText.data()), SrcText.size()));
        Inputs.SourceFiles.push_back({"mod.ink", SrcSha});
        Inputs.SessionOptions.push_back({"mode", "NoCore"});

        BackendBuildKey Backend;
        Backend.CompilerVersion = "0.1.0";
        Backend.LlvmVersion = "22.1.8";
        Backend.TargetTriple = "x86_64-pc-windows-msvc";
        Backend.OptLevel = codegen::CodeGenOptLevel::O2;
        Backend.RelocModel = codegen::RelocModelKind::PIC;

        // Attach a synthetic warning to verify lossless warning replay.
        core::Diagnostic SavedWarn;
        SavedWarn.Kind = core::DiagnosticKind::SemaWarnUnusedVariable;
        SavedWarn.Span = core::SourceRange::fromByteOffsets(0U, 3U);
        SavedWarn.Arguments.push_back({core::DiagnosticArgumentName::SymbolName, std::string("unused_x")});
        const std::array<core::Diagnostic, 1> Warnings = {SavedWarn};

        frontend::preprocessor::PreprocessorEnvDigest EnvDigest;
        EnvDigest.Sha256 = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>("preproc-env-v1"), 14U));

        auto Published = compileAndPublishPackage(Temp.path(), "cachepkg", "cachepkg", SrcText, Target, nullptr, Warnings, &Inputs, &Backend, {}, EnvDigest);
        ASSERT_TRUE(Published.has_value()) << Published.error();

        PackageStoreRegistry Reg;
        auto Store = Reg.loadAndRegisterPackage("cachepkg", Published->MetaPath, true);
        ASSERT_TRUE(Store.has_value());

        core::SourceManager Sm;
        core::DiagnosticEngine De;
        frontend::FrontendContext Fe(Sm, De);
        sema::SemaContext Sc(Fe, core::SemaConfigLimits{});
        sema::SemaSessionOptions SOpts;
        SOpts.CurrentPackageName = "cachepkg";
        SOpts.Mode = sema::BootstrapMode::NoCore;
        sema::SemaSession Session(Sc, Target, SOpts);
        Session.setPreprocEnvDigest(EnvDigest);

        const PackageResourceRootMap RootMap;
        const PackageStoreRegistry EmptyDeps;
        InkMetaDependencyVerifier Verifier(Session, RootMap, EmptyDeps);

        const std::unordered_map<std::string, bool> EmptyFeats;
        auto Hit = Verifier.verifyBuildInputs(**Store, Inputs, EmptyFeats);
        ASSERT_TRUE(Hit.has_value());
        EXPECT_TRUE(*Hit);

        // Dual-nullopt or missing PreprocEnvDigest must reject incremental reuse (schema.md#arch-inkmeta-reuse).
        Session.setPreprocEnvDigest(std::nullopt);
        auto MissNoDigest = Verifier.verifyTargetAndPreprocCompatibility(**Store, true);
        ASSERT_TRUE(MissNoDigest.has_value());
        EXPECT_FALSE(*MissNoDigest);
        Session.setPreprocEnvDigest(EnvDigest);

        auto CanReuse = Verifier.canReuseCodeArtifact(**Store, Backend, CompanionArtifactKind::ObjectFile);
        ASSERT_TRUE(CanReuse.has_value());
        EXPECT_TRUE(*CanReuse);

        // Changing OptLevel causes code artifact cache miss.
        BackendBuildKey DiffOpt = Backend;
        DiffOpt.OptLevel = codegen::CodeGenOptLevel::O0;
        auto ReuseDiffOpt = Verifier.canReuseCodeArtifact(**Store, DiffOpt, CompanionArtifactKind::ObjectFile);
        ASSERT_TRUE(ReuseDiffOpt.has_value());
        EXPECT_FALSE(*ReuseDiffOpt);

        // Changing source SHA causes BuildInputs miss.
        BuildInputSummary ChangedInputs = Inputs;
        ChangedInputs.SourceFiles[0].second[0] ^= 0xFFU;
        auto MissSrc = Verifier.verifyBuildInputs(**Store, ChangedInputs, EmptyFeats);
        ASSERT_TRUE(MissSrc.has_value());
        EXPECT_FALSE(*MissSrc);

        // Replay saved semantic warnings and verify exact DiagnosticKind and arguments.
        auto Replayed = Verifier.restoreSemanticWarnings(**Store);
        ASSERT_TRUE(Replayed.has_value());
        ASSERT_TRUE(Replayed->has_value());
        ASSERT_EQ((*Replayed)->size(), 1U);
        EXPECT_EQ((**Replayed)[0].Kind, core::DiagnosticKind::SemaWarnUnusedVariable);
        ASSERT_EQ((**Replayed)[0].Arguments.size(), 1U);
        EXPECT_EQ(std::get<std::string>((**Replayed)[0].Arguments[0].Value), "unused_x");

        // Tampering with companion artifact on disk invalidates canReuseCodeArtifact and triggers ContainerCorrupted in ProgramLinkVerifier.
        {
            std::ofstream Tamper(Published->CodePath, std::ios::binary | std::ios::app);
            Tamper << "TAMPERED";
        }
        auto ReuseAfterTamper = Verifier.canReuseCodeArtifact(**Store, Backend, CompanionArtifactKind::ObjectFile);
        ASSERT_TRUE(ReuseAfterTamper.has_value());
        EXPECT_FALSE(*ReuseAfterTamper);

        auto LinkAfterTamper = ProgramLinkVerifier::verify(Reg, Target);
        ASSERT_FALSE(LinkAfterTamper.has_value());
        ASSERT_TRUE(std::holds_alternative<MetaError>(LinkAfterTamper.error()));
        EXPECT_EQ(std::get<MetaError>(LinkAfterTamper.error()).Kind, MetaErrorKind::ContainerCorrupted);
    }

    // Verify ProgramLinkVerifier detects duplicate FFI symbol exports and non-PIC companion artifacts when RequirePic is true.
    TEST(InkMetaSemanticRoundTripTest, ProgramLinkVerifierDetectsExportConflictsAndNonPicArtifacts)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const target::TargetContext Target = target::TargetContext::native();

        const std::string ExportSrc = R"(
#[abi("C")]
#[linkExport("shared_c_symbol")]
public func exported_fn(x: i32) -> i32
{
    return x + 1;
}
)";
        BackendBuildKey StaticBackend;
        StaticBackend.CompilerVersion = "0.1.0";
        StaticBackend.LlvmVersion = "22.1.8";
        StaticBackend.TargetTriple = "x86_64-pc-windows-msvc";
        StaticBackend.RelocModel = codegen::RelocModelKind::Static;

        auto PubA = compileAndPublishPackage(Temp.path(), "pkga", "pkga", ExportSrc, Target, nullptr, {}, nullptr, &StaticBackend);
        ASSERT_TRUE(PubA.has_value()) << PubA.error();
        auto PubB = compileAndPublishPackage(Temp.path(), "pkgb", "pkgb", ExportSrc, Target);
        ASSERT_TRUE(PubB.has_value()) << PubB.error();

        // Single package with Static RelocModel fails with INK-M0003 (IncompatibleDependency) when RequirePic = true.
        {
            PackageStoreRegistry RegStatic;
            ASSERT_TRUE(RegStatic.loadAndRegisterPackage("pkga", PubA->MetaPath, true).has_value());
            auto PicCheck = ProgramLinkVerifier::verify(RegStatic, Target, {}, true);
            ASSERT_FALSE(PicCheck.has_value());
            ASSERT_TRUE(std::holds_alternative<MetaError>(PicCheck.error()));
            EXPECT_EQ(std::get<MetaError>(PicCheck.error()).Kind, MetaErrorKind::IncompatibleDependency);
            EXPECT_NE(std::get<MetaError>(PicCheck.error()).Message.find("non-PIC"), std::string::npos);
        }

        // Two packages exporting the same C link symbol must report ProgramLinkConflict.
        {
            PackageStoreRegistry RegConflict;
            ASSERT_TRUE(RegConflict.loadAndRegisterPackage("pkga", PubA->MetaPath, true).has_value());
            ASSERT_TRUE(RegConflict.loadAndRegisterPackage("pkgb", PubB->MetaPath, true).has_value());
            auto ConflictRes = ProgramLinkVerifier::verify(RegConflict, Target, {}, false);
            ASSERT_FALSE(ConflictRes.has_value());
            ASSERT_TRUE(std::holds_alternative<ProgramLinkConflict>(ConflictRes.error()));
            EXPECT_NE(std::get<ProgramLinkConflict>(ConflictRes.error()).Description.find("duplicate exported"), std::string::npos);
        }
    }

    // Verify structural validation rejects invalid ConstScalarOrString.Bits width (64/257 for i32) and IsAsync on non-function DeclHeader (INK-M0002).
    TEST(InkMetaSemanticRoundTripTest, StructuralValidationRejectsMalformedBitsAndAsyncStruct)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const target::TargetContext Target = target::TargetContext::native();

        auto BuildMinimalManifestWriter = [&](InkMetaContainerWriter& W, std::uint32_t TableAbiVer = CurrentTableAbiVer)
        {
            RecordPayloadWriter StrW;
            StrW.writeFramedString("badpkg");
            const LocalRef PkgStr = *W.appendRecord(MetaSectionKind::Names, MetaRecordKind::Utf8String, StrW.bytes());
            RecordPayloadWriter RootW;
            RootW.writeFramedString("");
            const LocalRef RootStr = *W.appendRecord(MetaSectionKind::Names, MetaRecordKind::Utf8String, RootW.bytes());

            RecordPayloadWriter MP;
            MP.writeLocalRef(PkgStr);
            MP.writeFramedString("0.1.0");
            const std::array<std::uint8_t, 16> Uuid = {7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7};
            MP.writeUuid(Uuid);
            MP.writeFramedString("0.1.0");
            MP.writeFramedString(CurrentSemanticsVer);
            MP.writeULEB32(CurrentTypeKeyVer);
            MP.writeULEB32(TableAbiVer);
            MP.writeULEB32(CurrentInkCallAbiVersion);
            MP.writeFramedString("NoCore");
            MP.writeFramedString(target::targetArchName(Target.arch()));
            MP.writeFramedString(target::targetOSName(Target.os()));
            MP.writeFramedString(target::targetBackendName(Target.backend()));
            MP.writeFramedString(Target.abiEnvironment());
            MP.writeULEB32(0U);
            MP.writeULEB32(static_cast<std::uint32_t>(Target.pointerWidth()));
            MP.writeULEB32(Target.cIntBitWidth());
            MP.writeBool(Target.supportsCVariadic());
            MP.writeULEB128(Target.maxAlignment());
            MP.writeFramedString(target::byteOrderName(Target.byteOrder()));
            MP.writeBool(false);
            MP.writeULEB32(0U);
            MP.writeBool(false);
            MP.writeBool(false);
            MP.writeLocalRef(RootStr);
            MP.writeULEB32(0U);
            MP.writeULEB32(0U);
            MP.writeULEB32(0U);
            MP.writeBool(false);
            MP.writeLocalRef(LocalRef::null());
            MP.writeULEB32(0U);
            MP.writeULEB32(0U);
            (void)W.appendRecord(MetaSectionKind::Manifest, MetaRecordKind::PackageManifest, MP.bytes());
        };

        // 1. Incompatible TableAbiVer -> IncompatibleDependency (INK-M0003).
        {
            InkMetaContainerWriter W;
            BuildMinimalManifestWriter(W, CurrentTableAbiVer + 99U);
            auto Sealed = W.seal(CurrentSemanticFeatures, 0ULL);
            ASSERT_TRUE(Sealed.has_value());
            const std::string Path = ink::test::pathString(Temp.path() / "bad_abi.inkmeta");
            ASSERT_TRUE(W.writeAtomicallyToFile(Path).has_value());
            PackageStoreRegistry Reg;
            auto LoadRes = Reg.loadAndRegisterPackage("badpkg", Path, true);
            ASSERT_FALSE(LoadRes.has_value());
            EXPECT_EQ(LoadRes.error().Kind, MetaErrorKind::IncompatibleDependency);
        }

        // 2. ConstScalarOrString.Bits width mismatch (64 bits for i32) -> InvalidRecordPayload (INK-M0002).
        {
            InkMetaContainerWriter W;
            BuildMinimalManifestWriter(W);
            RecordPayloadWriter TypeW;
            TypeW.writeFramedString("Int");
            TypeW.writeULEB32(0U);
            TypeW.writeULEB32(32U);
            TypeW.writeBool(false);
            TypeW.writeBool(false);
            TypeW.writeFramedString("Expr");
            TypeW.writeLocalRef(LocalRef::null());
            TypeW.writeULEB128(0ULL);
            TypeW.writeULEB32(0U);
            TypeW.writeLocalRef(LocalRef::null());
            TypeW.writeBool(false);
            TypeW.writeLocalRef(LocalRef::null());
            TypeW.writeLocalRef(LocalRef::null());
            TypeW.writeLocalRef(LocalRef::null());
            const LocalRef I32Ref = *W.appendRecord(MetaSectionKind::Types, MetaRecordKind::CanonicalType, TypeW.bytes());

            RecordPayloadWriter BadValW;
            BadValW.writeLocalRef(I32Ref);
            BadValW.writeFramedString("Bits");
            BadValW.writeULEB32(64U); // Wrong width for i32!
            const std::array<std::uint8_t, 8> Zero8{};
            BadValW.writeFramedBytes(Zero8);
            const LocalRef BadValRef = *W.appendRecord(MetaSectionKind::Values, MetaRecordKind::ConstScalarOrString, BadValW.bytes());

            auto Sealed = W.seal(CurrentSemanticFeatures, 0ULL);
            ASSERT_TRUE(Sealed.has_value());
            const std::string Path = ink::test::pathString(Temp.path() / "bad_bits.inkmeta");
            ASSERT_TRUE(W.writeAtomicallyToFile(Path).has_value());

            PackageStoreRegistry Reg;
            auto Store = Reg.loadAndRegisterPackage("badpkg", Path, true);
            ASSERT_TRUE(Store.has_value());
            core::SourceManager Sm;
            core::DiagnosticEngine De;
            frontend::FrontendContext Fe(Sm, De);
            sema::SemaContext Sc(Fe, core::SemaConfigLimits{});
            sema::SemaSessionOptions SOpts;
            SOpts.Mode = sema::BootstrapMode::NoCore;
            sema::SemaSession Session(Sc, Target, SOpts);
            auto Dec = (*Store)->decodeOrGetConstVal(Session, BadValRef);
            ASSERT_FALSE(Dec.has_value());
            EXPECT_EQ(Dec.error().Kind, MetaErrorKind::InvalidRecordPayload);
        }

        // 3. IsAsync = true on a Struct DeclHeader -> InvalidRecordPayload (INK-M0002).
        {
            InkMetaContainerWriter W;
            BuildMinimalManifestWriter(W);
            RecordPayloadWriter KeyW;
            KeyW.writeU8(static_cast<std::uint8_t>(CurrentTypeKeyVer));
            KeyW.writeFramedString("badpkg");
            KeyW.writeU8(1U);
            RecordPayloadWriter DeclW;
            DeclW.writeFramedBytes(KeyW.bytes());
            DeclW.writeBool(false);
            DeclW.writeLocalRef(LocalRef::null());
            DeclW.writeFramedString("Struct");
            DeclW.writeLocalRef(LocalRef::null());
            DeclW.writeFramedString("Public");
            DeclW.writeBool(false);
            DeclW.writeBool(false);
            DeclW.writeBool(true); // IsAsync on Struct -> illegal!
            DeclW.writeBool(false);
            DeclW.writeBool(false);
            DeclW.writeBool(false);
            DeclW.writeBool(false);
            DeclW.writeULEB32(0U);
            DeclW.writeU64LE(0ULL);
            DeclW.writeLocalRef(LocalRef::null());
            DeclW.writeLocalRef(LocalRef::null());
            DeclW.writeLocalRef(LocalRef::null());
            DeclW.writeBool(false);
            DeclW.writeULEB32(0U);
            DeclW.writeLocalRef(LocalRef::null());
            DeclW.writeLocalRef(LocalRef::null());
            DeclW.writeLocalRef(LocalRef::null());
            DeclW.writeU64LE(0ULL);
            const LocalRef BadDeclRef = *W.appendRecord(MetaSectionKind::Decls, MetaRecordKind::DeclHeader, DeclW.bytes());

            auto Sealed = W.seal(CurrentSemanticFeatures, 0ULL);
            ASSERT_TRUE(Sealed.has_value());
            const std::string Path = ink::test::pathString(Temp.path() / "bad_async_struct.inkmeta");
            ASSERT_TRUE(W.writeAtomicallyToFile(Path).has_value());

            PackageStoreRegistry Reg;
            auto Store = Reg.loadAndRegisterPackage("badpkg", Path, true);
            ASSERT_TRUE(Store.has_value());
            core::SourceManager Sm;
            core::DiagnosticEngine De;
            frontend::FrontendContext Fe(Sm, De);
            sema::SemaContext Sc(Fe, core::SemaConfigLimits{});
            sema::SemaSessionOptions SOpts;
            SOpts.Mode = sema::BootstrapMode::NoCore;
            sema::SemaSession Session(Sc, Target, SOpts);
            auto Dec = (*Store)->decodeOrGetDeclHeader(Session, BadDeclRef, hir::DefId{0U, 0U});
            ASSERT_FALSE(Dec.has_value());
            EXPECT_EQ(Dec.error().Kind, MetaErrorKind::InvalidRecordPayload);
        }
    }

    // Verify true lazy loading skips CheckedHirEvalBody and TemplateAstBody on runtime-only calls, and verify BackendBuildKey canonicalizes MachineFeatures.
    TEST(InkMetaSemanticRoundTripTest, LazyLoadingSkipsUnusedEvalBodiesAndCanonicalizesFeatures)
    {
        BackendBuildKey KeyA;
        KeyA.OptLevel = codegen::CodeGenOptLevel::O2;
        KeyA.MachineFeatures = {"sse4.2", "avx2", "sse4.2"};
        BackendBuildKey KeyB;
        KeyB.OptLevel = codegen::CodeGenOptLevel::O2;
        KeyB.MachineFeatures = {"avx2", "sse4.2"};
        EXPECT_EQ(KeyA, KeyB);
        EXPECT_EQ(KeyA.canonicalDigest(), KeyB.canonicalDigest());

        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const target::TargetContext Target = target::TargetContext::native();

        const std::string LibCode = R"(
public func add(a: i32, b: i32) -> i32
{
    return a + b;
}

public comptime func unusedComptime(x: i32) -> i32
{
    return x * 2;
}
)";
        auto Published = compileAndPublishPackage(Temp.path(), "lazypkg", "lazypkg", LibCode, Target);
        ASSERT_TRUE(Published.has_value()) << Published.error();

        PackageStoreRegistry Reg;
        auto Store = Reg.loadAndRegisterPackage("lazypkg", Published->MetaPath, true);
        ASSERT_TRUE(Store.has_value()) << Store.error().Message;

        core::SourceManager Sm;
        core::DiagnosticEngine De(Sm);
        core::CollectingDiagnosticConsumer Collector;
        core::ScopedDiagnosticConsumer Scope(De, Collector);
        frontend::FrontendContext Fe(Sm, De);
        sema::SemaContext Sc(Fe, core::SemaConfigLimits{});
        sema::SemaSessionOptions Opts;
        Opts.CurrentPackageName = "caller";
        Opts.Mode = sema::BootstrapMode::NoCore;
        sema::SemaSession Session(Sc, Target, Opts);
        sema::bindTestBuiltins(Session);
        ASSERT_TRUE((*Store)->attachModulesToSession(Session).has_value());

        const std::string CallerCode = R"(
import lazypkg;

public func run(x: i32) -> i32
{
    return lazypkg.add(x, 1);
}
)";
        auto Parsed = parseSourceModule(Fe, Target, "caller.ink", CallerCode);
        ASSERT_TRUE(Parsed.has_value());
        auto Mod = Session.registerSourceModule("caller", "caller", "caller.ink", false, Parsed->Source, Parsed->Root);
        ASSERT_TRUE(Mod.has_value());

        sema::SemaDriver Driver(Session);
        const std::array<sema::ModuleId, 1> Mods = {*Mod};
        auto Out = Driver.compilePackage(Mods);
        ASSERT_TRUE(Out.Succeeded);
        EXPECT_FALSE(Collector.hasErrors());
        // Calling runtime-only lazypkg.add must not eagerly decode unusedComptime's CheckedHirEvalBody.
        EXPECT_EQ((*Store)->decodedHirBodyCount(), 0U);
        EXPECT_EQ((*Store)->decodedTemplateCount(), 0U);
    }
} // namespace ink::inkmeta::test
