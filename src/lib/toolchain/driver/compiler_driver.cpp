#include "ink/toolchain/driver/compiler_driver.h"

#include "artifact_writer.h"
#include "source_reader.h"
#include "sema_failure.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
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
                    const std::size_t Begin = Tok.Span.getBegin().getByteOffset();
                    const std::size_t End = Tok.Span.getEnd().getByteOffset();
                    const std::size_t L1 = SrcBuf->lineNumber(Begin);
                    const std::size_t C1 = SrcBuf->byteColumn(L1, Begin);
                    const std::size_t L2 = SrcBuf->lineNumber(End);
                    const std::size_t C2 = SrcBuf->byteColumn(L2, End);
                    Out << " @" << L1 << ":" << C1 << ".." << L2 << ":" << C2;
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

        std::expected<CompilationPlan, core::Diagnostic> planCompilation(const DriverCompileRequest& Request)
        {
            auto Emits = planEmits(Request);
            if (!Emits)
            {
                return std::unexpected(std::move(Emits.error()));
            }
            auto Package = planSourceInputs(Request);
            if (!Package)
            {
                return std::unexpected(std::move(Package.error()));
            }
            auto Target = TargetSpecResolver::resolve(Request.TargetInput);
            if (!Target)
            {
                return std::unexpected(std::move(Target.error()));
            }
            auto Limits = Request.LimitOverrides.resolve(Request.Environment);
            if (!Limits)
            {
                return std::unexpected(std::move(Limits.error()));
            }
            std::optional<ResolvedSysroot> Sysroot;
            if (Emits->stage() >= EmitStage::Sema && (Request.ExplicitSysroot || Request.ExecutablePath || (Request.EnvInkSysroot && !Request.EnvInkSysroot->empty())))
            {
                auto Located = SysrootLocator::locate({Request.ExplicitSysroot, Request.EnvInkSysroot, Request.ExecutablePath, Target->NormalizedTriple});
                if (!Located)
                {
                    return std::unexpected(std::move(Located.error()));
                }
                Sysroot = std::move(*Located);
            }
            frontend::preprocessor::PreprocessorStandardOptions Options;
            Options.InkVersion = Limits->InkVersion;
            Options.Target = Target->Target;
            Options.FeatureEntries = Request.Features;
            auto Environment = frontend::preprocessor::PreprocessorEnvironment::createStandard(Options);
            if (!Environment)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "preprocessor", Environment.error().Message));
            }
            return CompilationPlan{std::move(*Emits), std::move(*Package), std::move(*Target), std::move(*Limits), std::move(Sysroot), std::move(*Environment)};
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
                auto Id = Session.registerSourceModule(Package.PackageName, Input.ModuleName, Input.PhysicalKey, Input.IsDirectoryMod, Input.Source, Parsed.Units[I].Root);
                if (!Id)
                {
                    return std::unexpected(std::move(Id.error()));
                }
                Modules.push_back(*Id);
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
        const auto Cancelled = [&]()
        {
            if (Request.Cancel.isCancelled() || Result.Cancelled)
            {
                Result.Cancelled = true;
                Result.ExitCode = PublicErrors.HasErrors ? 1 : 3;
                return true;
            }
            return false;
        };
        if (Cancelled())
        {
            return Result;
        }
        if (Request.ShowHelp)
        {
            Result.StdoutText = buildHelpText();
            Result.ExitCode = 0;
            Result.Succeeded = true;
            return Result;
        }
        if (Request.ShowVersion)
        {
            const std::string_view Ver = core::ConfigManager::defaultValue<core::ConfigKind::InkVersion>();
            Result.StdoutText = "inkc " + std::string(Ver) + "\n";
            Result.ExitCode = 0;
            Result.Succeeded = true;
            return Result;
        }

        auto Plan = planCompilation(Request);
        if (!Plan)
        {
            Result.ExitCode = Plan.error().Kind == core::DiagnosticKind::SemaModulePhysicalFileAlias ? 1 : 2;
            Diagnostics.report(std::move(Plan.error()));
            return Result;
        }
        Result.Sysroot = std::move(Plan->Sysroot);
        auto& Package = Plan->Package;
        ArtifactWriter Writer(Request, Diagnostics);
        if (!Request.VerifyDiagnostics && !Writer.prepare(Plan->Emits, Package, Plan->Target.ObjectFileExtension))
        {
            Result.ExitCode = 2;
            return Result;
        }
        for (std::size_t I = 0; I < Package.Files.size(); ++I)
        {
            if (Cancelled())
            {
                return Result;
            }
            auto Source = readSourceFile(Sources, Package.Files[I].PhysicalPath, Request.InputFiles[I]);
            if (!Source)
            {
                Diagnostics.report(std::move(Source.error()));
                Result.ExitCode = 2;
                return Result;
            }
            Package.Files[I].Source = *Source;
        }

        const auto Publish = [&]()
        {
            if (!Cancelled())
            {
                Result.Succeeded = Writer.publish(Result.EmittedFiles);
                Result.ExitCode = Result.Succeeded ? 0 : 2;
            }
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
            Result.ExitCode = 2;
            return Result;
        }
        if (Parsed.Cancelled || Cancelled())
        {
            Result.Cancelled = true;
            Result.ExitCode = PublicErrors.HasErrors ? 1 : 3;
            return Result;
        }
        const auto Verify = [&](bool Succeeded)
        {
            const bool Passed = verifyDiagnostics(Parsed, Actual, Sources, Diagnostics);
            if (!Cancelled())
            {
                if (Passed && !ActiveErrors.HasErrors && !Succeeded)
                {
                    Diagnostics.report<core::DiagnosticKind::DriverVerifyDiagnosticsMismatch>({}, Package.PackageName, "compilation failed without emitting an error diagnostic");
                    Result.Succeeded = false;
                    Result.ExitCode = 1;
                    return;
                }
                Result.Succeeded = Passed && (ActiveErrors.HasErrors || Succeeded);
                Result.ExitCode = Result.Succeeded ? 0 : 1;
            }
        };
        if (Parsed.Failed || Plan->Emits.stage() < EmitStage::Sema)
        {
            if (Request.VerifyDiagnostics)
            {
                Verify(false);
            }
            else if (Parsed.Failed || ActiveErrors.HasErrors)
            {
                Result.ExitCode = 1;
            }
            else
            {
                Publish();
            }
            return Result;
        }

        sema::SemaContext Context(Frontend, Plan->Limits.Sema);
        sema::SemaSession Session(Context, Plan->Target.Target, sessionOptions(Request, Package));
        sema::SemaDriver Driver(Session);
        auto Checked = checkPackage(Session, Driver, Package, Parsed);
        if (!Checked)
        {
            if (Request.VerifyDiagnostics)
            {
                VerifyEngine.report(std::move(Checked.error()));
                Verify(false);
            }
            else
            {
                Diagnostics.report(std::move(Checked.error()));
                Result.ExitCode = 1;
            }
            return Result;
        }
        Result.Cancelled = Checked->Cancelled || Request.Cancel.isCancelled();
        if (const auto Failure = reportSemaFailure(Diagnostics, *Checked, Plan->Target.NormalizedTriple))
        {
            Result.ExitCode = *Failure;
            return Result;
        }
        if (Cancelled())
        {
            return Result;
        }
        if (Request.VerifyDiagnostics)
        {
            Verify(Checked->Succeeded);
            return Result;
        }
        if (!Checked->Succeeded || ActiveErrors.HasErrors)
        {
            Result.ExitCode = 1;
            return Result;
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
                Result.ExitCode = 2;
                return Result;
            }
        }
        std::optional<codegen::BackendEmitResult> Backend;
        if (Plan->Emits.stage() == EmitStage::Backend)
        {
            codegen::BackendOptions Options;
            Options.Target = Plan->Target.Target;
            Options.NormalizedTriple = Plan->Target.NormalizedTriple;
            Options.OptLevel = Request.OptLevel;
            auto Emitted = codegen::emitCheckedPackage(Package.PackageName, Session, Driver.mangler(), *Checked, Options, backendPaths(Request, Plan->Emits, Writer), &Diagnostics);
            if (!Emitted)
            {
                core::Diagnostic Error = std::move(Emitted.error());
                Result.ExitCode = backendFailureExitCode(Error.Kind);
                if (Error.Kind == core::DiagnosticKind::CodeGenArtifactWriteFailed)
                {
                    for (core::DiagnosticArgument& Arg : Error.Arguments)
                    {
                        if (Arg.Name == core::DiagnosticArgumentName::Path)
                        {
                            if (const auto* Text = std::get_if<std::string>(&Arg.Value))
                            {
                                if (auto StagedPath = pathFromUtf8(*Text))
                                {
                                    if (auto PublicPath = Writer.outputForStaged(*StagedPath))
                                    {
                                        Arg.Value = pathToUtf8(*PublicPath);
                                    }
                                }
                            }
                        }
                    }
                }
                Diagnostics.report(std::move(Error));
                return Result;
            }
            if (Cancelled())
            {
                return Result;
            }
            if (!Emitted->Succeeded || ActiveErrors.HasErrors || PublicErrors.HasErrors)
            {
                Result.ExitCode = 1;
                return Result;
            }
            Backend = std::move(*Emitted);
        }
        Publish();
        if (!Result.Succeeded)
        {
            return Result;
        }
        Result.EmittedHirText = std::move(HirText);
        if (Backend)
        {
            Result.EmittedLlvmIr = std::move(Backend->EmittedLlvmIr);
            Result.BuildKey = std::move(Backend->BuildKey);
            Result.RequiredCompilerSupport = std::move(Backend->RequiredCompilerSupport);
            Result.AssemblyCompilerSupport = std::move(Backend->AssemblyCompilerSupport);
        }
        return Result;
    }
} // namespace ink::toolchain::driver
