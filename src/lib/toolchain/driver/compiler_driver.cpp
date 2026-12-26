#include "ink/toolchain/driver/compiler_driver.h"

#include "artifact_writer.h"
#include "byte_range.h"
#include "source_reader.h"
#include "sema_failure.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/support/expected.h"
#include "ink/frontend/ast/ast_dumper.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/toolchain/driver/ui_verifier.h"
#include "ink/toolchain/inspect/hir_printer.h"

#include <iterator>
#include <sstream>

namespace ink::toolchain::driver
{
    namespace
    {
        class ErrorTracker final : public core::DiagnosticConsumer
        {
            public:
                void consume(const core::Diagnostic& Entry) override
                {
                    HasErrors |= Entry.effectiveSeverity() == core::DiagnosticSeverity::Error;
                }

                bool HasErrors = false;
        };

        int reportLoadFailure(core::DiagnosticEngine& Diagnostics, const sema::ModuleLoadError& Failure)
        {
            const auto& Path = Failure.ArtifactPath;
            const auto& Message = Failure.Message;
            switch (Failure.Kind)
            {
            case sema::ModuleLoadErrorKind::Io:
                Diagnostics.report<core::DiagnosticKind::DriverSourceReadFailed>({}, Path, Message);
                return 2;
            case sema::ModuleLoadErrorKind::ContainerCorrupted:
                Diagnostics.report<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Path, Message);
                break;
            case sema::ModuleLoadErrorKind::InvalidRecordPayload:
                Diagnostics.report<core::DiagnosticKind::InkMetaInvalidRecordPayload>({}, Path, Message);
                break;
            case sema::ModuleLoadErrorKind::IncompatibleDependency:
                Diagnostics.report<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Path, Message);
                break;
            }
            return 1;
        }

        std::string dumpTokenStream(const frontend::tokenizer::TokenBuffer& Buffer)
        {
            std::ostringstream Out;
            const auto* SrcBuf = Buffer.sourceBuffer();
            for (const frontend::tokenizer::Token& Tok : Buffer.tokens())
            {
                Out << frontend::tokenizer::tokenKindName(Tok.Kind);
                if (SrcBuf != nullptr && Tok.Span.isValid())
                {
                    Out << " ";
                    appendByteRange(Out, *SrcBuf, Tok.Span);
                }
                const std::string_view Raw = Buffer.raw(Tok);
                if (!Raw.empty())
                {
                    Out << " [" << Raw << "]";
                }
                Out << "\n";
            }
            return Out.str();
        }

        struct CompilationPlan
        {
                EmitPlan Emits;
                PackageInputs Package;
                ResolvedTargetSpec Target;
                core::ResolvedRequestConfig Limits;
                std::optional<ResolvedSysroot> Sysroot;
                frontend::preprocessor::PreprocessorEnvironment Environment;
        };

        core::Diagnostic invalidPreprocessorConfig(const frontend::preprocessor::PreprocessorKeyError& Error)
        {
            return core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "preprocessor", Error.Message);
        }

        std::expected<CompilationPlan, core::Diagnostic> planCompilation(const DriverCompileRequest& Request)
        {
            INK_TRY_ASSIGN(auto Emits, planEmits(Request));
            INK_TRY_ASSIGN(auto Package, planSourceInputs(Request));
            INK_TRY_ASSIGN(auto Target, TargetSpecResolver::resolve(Request.TargetInput));
            INK_TRY_ASSIGN(auto Limits, Request.LimitOverrides.resolve(Request.Environment));
            std::optional<ResolvedSysroot> Sysroot;
            if (Emits.stage() >= EmitStage::Sema && (Request.ExplicitSysroot || Request.ExecutablePath || (Request.EnvInkSysroot && !Request.EnvInkSysroot->empty())))
            {
                INK_TRY_ASSIGN(Sysroot, SysrootLocator::locate({Request.ExplicitSysroot, Request.EnvInkSysroot, Request.ExecutablePath, Target.NormalizedTriple}));
            }
            frontend::preprocessor::PreprocessorStandardOptions Options;
            Options.InkVersion = Limits.InkVersion;
            Options.Target = Target.Target;
            Options.FeatureEntries = Request.Features;
            INK_TRY_ASSIGN(auto Environment, frontend::preprocessor::PreprocessorEnvironment::createStandard(Options).transform_error(invalidPreprocessorConfig));
            return CompilationPlan{std::move(Emits), std::move(Package), std::move(Target), std::move(Limits), std::move(Sysroot), std::move(Environment)};
        }

        struct FrontendOutput
        {
                std::vector<frontend::parser::ParsedUnit> Units;
                std::vector<ExpectedDiagnosticSpec> Expectations;
                std::vector<core::Diagnostic> MarkerErrors;
                bool Failed = false;
                bool WriteFailed = false;
                bool Cancelled = false;
        };

        // Continue after source diagnostics to preserve the batch and all verification markers.
        FrontendOutput runFrontend(frontend::FrontendContext& Frontend, const DriverCompileRequest& Request, const CompilationPlan& Plan, ArtifactWriter& Writer)
        {
            FrontendOutput Output;
            const auto& Emits = Plan.Emits;
            for (std::size_t I = 0; I < Plan.Package.Files.size(); ++I)
            {
                if (Request.Cancel.isCancelled())
                {
                    Output.Cancelled = true;
                    return Output;
                }
                const auto Source = Plan.Package.Files[I].Source;
                frontend::tokenizer::CollectingLineCommentReceiver Comments;
                frontend::tokenizer::TokenizeOptions Options;
                if (Request.VerifyDiagnostics)
                {
                    Options.LineComments = &Comments;
                }
                const auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, Source, Options);
                if (Request.VerifyDiagnostics)
                {
                    auto Specs = UiDiagnosticVerifier::parseExpectations(Source, Comments.comments(), Frontend.sourceManager(), Output.MarkerErrors);
                    Output.Expectations.insert(Output.Expectations.end(), std::make_move_iterator(Specs.begin()), std::make_move_iterator(Specs.end()));
                }
                if (Emits.selects(EmitKind::Tokens) && !Writer.write(EmitKind::Tokens, I, dumpTokenStream(Tokens)))
                {
                    Output.WriteFailed = true;
                    return Output;
                }
                Output.Failed |= !Tokens.succeeded();
                if (!Tokens.succeeded() || Emits.stage() == EmitStage::Tokenize)
                {
                    continue;
                }
                const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, Plan.Environment);
                if (Emits.selects(EmitKind::Preproc) && !Writer.write(EmitKind::Preproc, I, dumpTokenStream(Preproc)))
                {
                    Output.WriteFailed = true;
                    return Output;
                }
                Output.Failed |= !Preproc.succeeded();
                if (!Preproc.succeeded() || Emits.stage() == EmitStage::Preprocess)
                {
                    continue;
                }
                auto Unit = frontend::parser::parse(Frontend, Preproc);
                if (Emits.selects(EmitKind::Ast) && Unit.Root && !Writer.write(EmitKind::Ast, I, frontend::ast::dumpAst(*Unit.Root)))
                {
                    Output.WriteFailed = true;
                    return Output;
                }
                Output.Failed |= !Unit.Succeeded;
                Output.Units.push_back(std::move(Unit));
            }
            return Output;
        }

        bool verifyDiagnostics(FrontendOutput& Output, const core::CollectingDiagnosticConsumer& Actual, const core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics)
        {
            auto Verified = UiDiagnosticVerifier::verify(Output.Expectations, Actual.diagnostics(), Sources);
            for (auto& Error : Output.MarkerErrors)
            {
                Diagnostics.report(std::move(Error));
            }
            for (auto& Error : Verified.VerificationErrors)
            {
                Diagnostics.report(std::move(Error));
            }
            return Output.MarkerErrors.empty() && Verified.Passed;
        }

        sema::SemaSessionOptions sessionOptions(const DriverCompileRequest& Request, const PackageInputs& Package)
        {
            sema::SemaSessionOptions Options;
            Options.CurrentPackageName = Package.PackageName;
            Options.PackageRootDir = pathToUtf8(Package.Root);
            if (!Request.PackageRoot)
            {
                Options.SingleFileRootSource = Package.Files.front().PhysicalKey;
            }
            Options.Cancel = Request.Cancel;
            Options.LintOverrides = Request.LintOverrides;
            return Options;
        }

        std::expected<sema::SemaCompileOutput, core::Diagnostic> checkPackage(sema::SemaSession& Session, sema::SemaDriver& Driver, const PackageInputs& Package, const FrontendOutput& Parsed)
        {
            std::vector<sema::ModuleId> Modules;
            Modules.reserve(Package.Files.size());
            for (std::size_t I = 0; I < Package.Files.size(); ++I)
            {
                const auto& Input = Package.Files[I];
                INK_TRY_ASSIGN(const auto Id, Session.registerSourceModule(Package.PackageName, Input.ModuleName, Input.PhysicalKey, Input.IsDirectoryMod, Input.Source, Parsed.Units[I].Root));
                Modules.push_back(Id);
            }
            return Driver.compilePackage(Modules);
        }

        codegen::BackendOutputPaths backendPaths(const DriverCompileRequest& Request, const EmitPlan& Plan, const ArtifactWriter& Writer)
        {
            codegen::BackendOutputPaths Paths;
            Paths.CaptureLlvmIr = Request.CaptureLlvmIr;
            if (Plan.selects(EmitKind::LlvmIr))
            {
                Paths.LlvmIrPath = Writer.staged(EmitKind::LlvmIr);
            }
            if (Plan.selects(EmitKind::Asm))
            {
                Paths.AsmPath = Writer.staged(EmitKind::Asm);
            }
            if (Plan.selects(EmitKind::Obj))
            {
                Paths.ObjectFilePath = Writer.staged(EmitKind::Obj);
            }
            return Paths;
        }
    } // namespace

    std::optional<int> reportSemaFailure(core::DiagnosticEngine& Diagnostics, const sema::SemaCompileOutput& Output, std::string_view Triple)
    {
        if (Output.LoadFailure)
        {
            return reportLoadFailure(Diagnostics, *Output.LoadFailure);
        }
        if (Output.TargetFailure)
        {
            const auto& Failure = *Output.TargetFailure;
            Diagnostics.report<core::DiagnosticKind::CodeGenTargetInitFailed>(Failure.Source, Failure.Span, std::string(Triple), Failure.Description);
            return 1;
        }
        return std::nullopt;
    }

    int backendFailureExitCode(core::DiagnosticKind Kind) noexcept
    {
        switch (Kind)
        {
        case core::DiagnosticKind::CodeGenArtifactWriteFailed:
        case core::DiagnosticKind::CodeGenInitStubFailed:
            return 2;
        default:
            return 1;
        }
    }

    CompilerDriver::CompilerDriver(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics)
        : Sources(Sources),
          Diagnostics(Diagnostics)
    {
    }

    std::expected<DriverCompileRequest, core::Diagnostic> CompilerDriver::parseArguments(std::span<const std::string_view> RawArgs, std::optional<std::filesystem::path> ExecutablePath, core::DiagnosticOutputStyle* ParsedStyle, core::ColorPolicy* ParsedColor) const
    {
        return parseDriverArguments(RawArgs, std::move(ExecutablePath), ParsedStyle, ParsedColor);
    }

    DriverExecutionResult CompilerDriver::compile(const DriverCompileRequest& Request)
    {
        DriverExecutionResult Result;
        ErrorTracker PublicErrors;
        core::ScopedDiagnosticConsumer PublicErrorSubscription(Diagnostics, PublicErrors);
        const auto Finish = [&](int ExitCode, bool Cancelled = false)
        {
            Result.ExitCode = ExitCode;
            Result.Succeeded = ExitCode == 0;
            Result.Cancelled = Cancelled;
            return std::move(Result);
        };
        const auto Cancel = [&]()
        {
            return Finish(PublicErrors.HasErrors ? 1 : 3, true);
        };
        if (Request.Cancel.isCancelled())
        {
            return Cancel();
        }
        if (Request.ShowHelp)
        {
            Result.StdoutText = buildHelpText();
            return Finish(0);
        }
        if (Request.ShowVersion)
        {
            const std::string_view Ver = core::ConfigManager::defaultValue<core::ConfigKind::InkVersion>();
            Result.StdoutText = "inkc " + std::string(Ver) + "\n";
            return Finish(0);
        }

        auto Plan = planCompilation(Request);
        if (!Plan)
        {
            const bool IsModuleConflict = Plan.error().Kind == core::DiagnosticKind::SemaModulePhysicalFileAlias || Plan.error().Kind == core::DiagnosticKind::SemaModuleLeafDirConflict;
            Diagnostics.report(std::move(Plan.error()));
            return Finish(IsModuleConflict ? 1 : 2);
        }
        Result.Sysroot = std::move(Plan->Sysroot);
        auto& Package = Plan->Package;
        ArtifactWriter Writer(Request, Diagnostics);
        if (!Request.VerifyDiagnostics && !Writer.prepare(Plan->Emits, Package, Plan->Target.ObjectFileExtension))
        {
            return Finish(2);
        }
        for (std::size_t I = 0; I < Package.Files.size(); ++I)
        {
            if (Request.Cancel.isCancelled())
            {
                return Cancel();
            }
            auto Source = readSourceFile(Sources, Package.Files[I].PhysicalPath, Request.InputFiles[I]);
            if (!Source)
            {
                Diagnostics.report(std::move(Source.error()));
                return Finish(2);
            }
            Package.Files[I].Source = *Source;
        }

        const auto Publish = [&]()
        {
            if (Request.Cancel.isCancelled())
            {
                return Cancel();
            }
            return Finish(Writer.publish(Result.EmittedFiles) ? 0 : 2);
        };

        // Verification consumes source diagnostics privately. Infrastructure errors always reach the caller.
        core::DiagnosticEngine VerifyEngine(Sources);
        core::CollectingDiagnosticConsumer Actual;
        ErrorTracker ActiveErrors;
        auto& ActiveDiagnostics = Request.VerifyDiagnostics ? VerifyEngine : Diagnostics;
        core::ScopedDiagnosticConsumer ErrorSubscription(ActiveDiagnostics, ActiveErrors);
        core::ScopedDiagnosticConsumer VerifySubscription(VerifyEngine, Actual);
        frontend::FrontendContext Frontend(Sources, ActiveDiagnostics, Plan->Limits.Frontend);
        auto Parsed = runFrontend(Frontend, Request, *Plan, Writer);
        if (Parsed.WriteFailed)
        {
            return Finish(2);
        }
        if (Parsed.Cancelled || Request.Cancel.isCancelled())
        {
            return Cancel();
        }
        const auto Verify = [&](bool Succeeded)
        {
            const bool Passed = verifyDiagnostics(Parsed, Actual, Sources, Diagnostics);
            if (Request.Cancel.isCancelled())
            {
                return Cancel();
            }
            if (Passed && !ActiveErrors.HasErrors && !Succeeded)
            {
                Diagnostics.report<core::DiagnosticKind::DriverVerifyDiagnosticsMismatch>({}, Package.PackageName, "compilation failed without emitting an error diagnostic");
                return Finish(1);
            }
            return Finish(Passed ? 0 : 1);
        };
        if (Parsed.Failed || Plan->Emits.stage() < EmitStage::Sema)
        {
            if (Request.VerifyDiagnostics)
            {
                return Verify(false);
            }
            return Parsed.Failed || ActiveErrors.HasErrors ? Finish(1) : Publish();
        }

        sema::SemaContext Context(Frontend, Plan->Limits.Sema);
        sema::SemaSession Session(Context, Plan->Target.Target, sessionOptions(Request, Package));
        auto Checked = [&]()
        {
            sema::SemaDriver Driver(Session);
            return checkPackage(Session, Driver, Package, Parsed);
        }();
        if (!Checked)
        {
            if (Request.VerifyDiagnostics)
            {
                VerifyEngine.report(std::move(Checked.error()));
                return Verify(false);
            }
            Diagnostics.report(std::move(Checked.error()));
            return Finish(1);
        }
        const bool SemaCancelled = Checked->Cancelled || Request.Cancel.isCancelled();
        if (const auto Failure = reportSemaFailure(Diagnostics, *Checked, Plan->Target.NormalizedTriple))
        {
            return Finish(*Failure, SemaCancelled);
        }
        if (SemaCancelled || Request.Cancel.isCancelled())
        {
            return Cancel();
        }
        if (Request.VerifyDiagnostics)
        {
            return Verify(Checked->Succeeded);
        }
        if (!Checked->Succeeded || ActiveErrors.HasErrors)
        {
            return Finish(1);
        }

        std::string HirText;
        if (Plan->Emits.selects(EmitKind::Hir))
        {
            for (const auto& Module : Checked->HirModules)
            {
                HirText += inspect::HirTextPrinter::printModule(Session, *Module);
            }
            if (!Writer.write(EmitKind::Hir, 0, HirText))
            {
                return Finish(2);
            }
        }
        std::optional<codegen::BackendEmitResult> Backend;
        if (Plan->Emits.stage() == EmitStage::Backend)
        {
            codegen::BackendOptions Options;
            Options.Target = Plan->Target.Target;
            Options.NormalizedTriple = Plan->Target.NormalizedTriple;
            Options.CompilerVersion = Plan->Limits.InkVersion.toString();
            Options.OptLevel = Request.OptLevel;
            auto Emitted = codegen::emitCheckedPackage(Package.PackageName, Session, *Checked, Options, backendPaths(Request, Plan->Emits, Writer), &Diagnostics);
            if (!Emitted)
            {
                core::Diagnostic Error = std::move(Emitted.error());
                const int ExitCode = backendFailureExitCode(Error.Kind);
                Writer.remapDiagnosticPath(Error);
                Diagnostics.report(std::move(Error));
                return Finish(ExitCode);
            }
            if (Request.Cancel.isCancelled())
            {
                return Cancel();
            }
            if (!Emitted->Succeeded || ActiveErrors.HasErrors || PublicErrors.HasErrors)
            {
                return Finish(1);
            }
            Backend = std::move(*Emitted);
        }
        auto Published = Publish();
        if (!Published.Succeeded)
        {
            return Published;
        }
        Published.EmittedHirText = std::move(HirText);
        if (Backend)
        {
            Published.EmittedLlvmIr = std::move(Backend->EmittedLlvmIr);
            Published.BuildKey = std::move(Backend->BuildKey);
            Published.RequiredCompilerSupport = std::move(Backend->RequiredCompilerSupport);
            Published.AssemblyCompilerSupport = std::move(Backend->AssemblyCompilerSupport);
        }
        return Published;
    }
} // namespace ink::toolchain::driver
