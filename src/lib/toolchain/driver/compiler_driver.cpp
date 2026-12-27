#include "ink/toolchain/driver/compiler_driver.h"

#include "artifact_writer.h"
#include "byte_range.h"
#include "source_reader.h"
#include "sema_failure.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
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
#include <span>
#include <sstream>
#include <vector>

namespace ink::toolchain::driver
{
    using core::ToolExitCode;

    namespace
    {
        struct ErrorTracker final : core::DiagnosticConsumer
        {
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
                return ToolExitCode::InvocationFailed;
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
            return ToolExitCode::CheckFailed;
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
            return std::move(Out).str();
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
            const frontend::preprocessor::PreprocessorStandardOptions Options{.Target = Target.Target, .InkVersion = Limits.InkVersion, .FeatureEntries = Request.Features};
            INK_TRY_ASSIGN(auto Environment, frontend::preprocessor::PreprocessorEnvironment::createStandard(Options).transform_error(invalidPreprocessorConfig));
            return CompilationPlan{std::move(Emits), std::move(Package), std::move(Target), std::move(Limits), std::move(Sysroot), std::move(Environment)};
        }

        // Verification consumes source diagnostics privately. Infrastructure failures always stay public.
        struct DiagnosticVerification
        {
                const core::SourceManager& Sources;
                core::DiagnosticEngine Engine{Sources};
                core::CollectingDiagnosticConsumer Actual;
                core::ScopedDiagnosticConsumer Subscription{Engine, Actual};
                std::vector<ExpectedDiagnosticSpec> Expectations;
                std::vector<core::Diagnostic> MarkerErrors;

                frontend::tokenizer::TokenizedBuffer tokenize(frontend::FrontendContext& Frontend, core::SourceId Source)
                {
                    frontend::tokenizer::CollectingLineCommentReceiver Comments;
                    auto Tokens = frontend::tokenizer::tokenizeSource(Frontend, Source, {&Comments});
                    auto Specs = UiDiagnosticVerifier::parseExpectations(Source, Comments.comments(), Sources, MarkerErrors);
                    Expectations.insert(Expectations.end(), std::make_move_iterator(Specs.begin()), std::make_move_iterator(Specs.end()));
                    return Tokens;
                }

                auto verify(core::DiagnosticEngine& Diagnostics)
                {
                    const bool HadErrors = Actual.hasErrors();
                    auto Entries = Actual.takeDiagnostics();
                    // Command-line lint names have no source marker. Forward them with their effective severity.
                    std::erase_if(Entries, [&](const core::Diagnostic& Entry)
                                  {
                                      INK_RETURN_IF(Entry.Kind != core::DiagnosticKind::SemaWarnUnknownLint || Entry.Source.valid(), false);
                                      Diagnostics.report(Entry);
                                      return true;
                                  });
                    auto Verified = UiDiagnosticVerifier::verify(Expectations, Entries, Sources);
                    for (auto& Error : MarkerErrors)
                    {
                        Diagnostics.report(std::move(Error));
                    }
                    for (auto& Error : Verified.VerificationErrors)
                    {
                        Diagnostics.report(std::move(Error));
                    }
                    return std::pair{MarkerErrors.empty() && Verified.Passed, HadErrors};
                }
        };

        sema::BootstrapMode toSemaBootstrapMode(DriverBootstrapMode Mode) noexcept
        {
            switch (Mode)
            {
            case DriverBootstrapMode::Normal:
                return sema::BootstrapMode::Normal;
            case DriverBootstrapMode::NoCore:
                return sema::BootstrapMode::NoCore;
            case DriverBootstrapMode::BuildingBuiltin:
                return sema::BootstrapMode::BuildingBuiltin;
            case DriverBootstrapMode::BuildingCore:
                return sema::BootstrapMode::BuildingCore;
            case DriverBootstrapMode::BuildingStdConcurrency:
                return sema::BootstrapMode::BuildingStdConcurrency;
            }
            return sema::BootstrapMode::Normal;
        }

        sema::SemaSessionOptions sessionOptions(const DriverCompileRequest& Request, const PackageInputs& Package)
        {
            auto RootSource = Request.PackageRoot ? std::nullopt : std::optional(Package.Files.front().PhysicalKey);
            return {.Cancel = Request.Cancel, .CurrentPackageName = Package.PackageName, .PackageRootDir = pathToUtf8(Package.Root), .SingleFileRootSource = std::move(RootSource), .Mode = toSemaBootstrapMode(Request.BootstrapMode), .LintOverrides = Request.LintOverrides};
        }

        std::expected<sema::SemaCompileOutput, core::Diagnostic> checkPackage(sema::SemaSession& Session, const PackageInputs& Package, std::span<const frontend::parser::ParsedUnit> Units)
        {
            sema::SemaDriver Driver(Session);
            std::vector<sema::ModuleId> Modules;
            Modules.reserve(Package.Files.size());
            for (std::size_t I = 0; I < Package.Files.size(); ++I)
            {
                const auto& Input = Package.Files[I];
                INK_TRY_ASSIGN(const auto Id, Session.registerSourceModule(Package.PackageName, Input.ModuleName, Input.PhysicalKey, Input.IsDirectoryMod, Input.Source, Units[I].Root));
                Modules.push_back(Id);
            }
            return Driver.compilePackage(Modules);
        }

        struct SemanticPackage
        {
                SemanticPackage(frontend::FrontendContext& Frontend, const CompilationPlan& Plan, const DriverCompileRequest& Request)
                    : Context(Frontend, Plan.Limits.Sema),
                      Session(Context, Plan.Target.Target, sessionOptions(Request, Plan.Package))
                {
                }

                sema::SemaContext Context;
                sema::SemaSession Session;
                sema::SemaCompileOutput Checked;
        };

        // A stage returns a complete result on any terminal path, including successful verification.
        using StageResult = std::optional<DriverExecutionResult>;

        class CompilationSession final
        {
            public:
                CompilationSession(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics, const DriverCompileRequest& Request)
                    : Sources(Sources),
                      Diagnostics(Diagnostics),
                      Request(Request),
                      PublicErrorSubscription(Diagnostics, PublicErrors),
                      Writer(Request, Diagnostics)
                {
                }

                [[nodiscard]] StageResult prepare()
                {
                    INK_RETURN_IF(Request.Cancel.isCancelled(), cancel());
                    if (Request.ShowHelp || Request.ShowVersion)
                    {
                        Result.StdoutText = Request.ShowHelp ? buildHelpText() : std::string(CompilerName) + " " + std::string(core::ConfigManager::defaultValue<core::ConfigKind::InkVersion>()) + "\n";
                        return finish(ToolExitCode::Success);
                    }

                    auto Planned = planCompilation(Request);
                    if (!Planned)
                    {
                        const auto Kind = Planned.error().Kind;
                        const bool ModuleConflict = Kind == core::DiagnosticKind::SemaModulePhysicalFileAlias || Kind == core::DiagnosticKind::SemaModuleLeafDirConflict || Kind == core::DiagnosticKind::SemaSubmoduleUnderLeafModule || Kind == core::DiagnosticKind::SemaModulePathCaseOrNfcMismatch;
                        Diagnostics.report(std::move(Planned.error()));
                        return finish(ModuleConflict ? ToolExitCode::CheckFailed : ToolExitCode::InvocationFailed);
                    }
                    Plan.emplace(std::move(*Planned));
                    Result.Sysroot = std::move(Plan->Sysroot);
                    INK_RETURN_IF(!Request.VerifyDiagnostics && !Writer.prepare(Plan->Emits, Plan->Package, Plan->Target.ObjectFileExtension), finish(ToolExitCode::InvocationFailed));
                    return std::nullopt;
                }

                EmitStage stage() const noexcept
                {
                    return Plan->Emits.stage();
                }

                [[nodiscard]] StageResult loadSources()
                {
                    auto& Files = Plan->Package.Files;
                    for (std::size_t I = 0; I < Files.size(); ++I)
                    {
                        INK_RETURN_IF(Request.Cancel.isCancelled(), cancel());
                        auto Source = readSourceFile(Sources, Files[I].PhysicalPath, Request.InputFiles[I]);
                        if (!Source)
                        {
                            Diagnostics.report(std::move(Source.error()));
                            return finish(ToolExitCode::InvocationFailed);
                        }
                        Files[I].Source = *Source;
                    }
                    return std::nullopt;
                }

                frontend::FrontendContext createFrontend()
                {
                    auto& Active = Request.VerifyDiagnostics ? Verification.emplace(Sources).Engine : Diagnostics;
                    return frontend::FrontendContext(Sources, Active, Plan->Limits.Frontend);
                }

                [[nodiscard]] StageResult runFrontend(frontend::FrontendContext& Frontend, std::vector<frontend::parser::ParsedUnit>& Units)
                {
                    // Accumulate source errors across files so verification sees every marker.
                    bool Succeeded = true;
                    const auto& Emits = Plan->Emits;
                    for (std::size_t I = 0; I < Plan->Package.Files.size(); ++I)
                    {
                        INK_RETURN_IF(Request.Cancel.isCancelled(), cancel());
                        const auto Source = Plan->Package.Files[I].Source;
                        const auto Tokens = Verification ? Verification->tokenize(Frontend, Source) : frontend::tokenizer::tokenizeSource(Frontend, Source);
                        INK_RETURN_IF(Emits.selects(EmitKind::Tokens) && !Writer.write(EmitKind::Tokens, I, dumpTokenStream(Tokens)), finish(ToolExitCode::InvocationFailed));
                        Succeeded &= Tokens.succeeded();
                        if (!Tokens.succeeded() || Emits.stage() == EmitStage::Tokenize)
                        {
                            continue;
                        }
                        const auto Preproc = frontend::preprocessor::preprocess(Frontend, Tokens, Plan->Environment);
                        INK_RETURN_IF(Emits.selects(EmitKind::Preproc) && !Writer.write(EmitKind::Preproc, I, dumpTokenStream(Preproc)), finish(ToolExitCode::InvocationFailed));
                        Succeeded &= Preproc.succeeded();
                        if (!Preproc.succeeded() || Emits.stage() == EmitStage::Preprocess)
                        {
                            continue;
                        }
                        const auto& Unit = Units.emplace_back(frontend::parser::parse(Frontend, Preproc));
                        INK_RETURN_IF(Emits.selects(EmitKind::Ast) && Unit.Root && !Writer.write(EmitKind::Ast, I, frontend::ast::dumpAst(*Unit.Root)), finish(ToolExitCode::InvocationFailed));
                        Succeeded &= Unit.Succeeded;
                    }
                    INK_RETURN_IF(Request.Cancel.isCancelled(), cancel());
                    return Succeeded && stage() >= EmitStage::Sema ? std::nullopt : finishSourceChecks(Succeeded);
                }

                SemanticPackage createSema(frontend::FrontendContext& Frontend) const
                {
                    return SemanticPackage(Frontend, *Plan, Request);
                }

                [[nodiscard]] StageResult runSema(SemanticPackage& Sema, std::span<const frontend::parser::ParsedUnit> Units)
                {
                    auto Output = checkPackage(Sema.Session, Plan->Package, Units);
                    if (!Output)
                    {
                        Sema.Context.diagnostics().report(std::move(Output.error()));
                        return finishSourceChecks(false);
                    }
                    const bool Cancelled = Output->Cancelled || Request.Cancel.isCancelled();
                    if (const auto Failure = reportSemaFailure(Diagnostics, *Output, Plan->Target.NormalizedTriple))
                    {
                        return finish(*Failure, Cancelled);
                    }
                    INK_RETURN_IF(Cancelled || Request.Cancel.isCancelled(), cancel());
                    if (auto Finished = finishSourceChecks(Output->Succeeded))
                    {
                        return Finished;
                    }
                    if (Plan->Emits.selects(EmitKind::Hir))
                    {
                        for (const auto& Module : Output->HirModules)
                        {
                            Result.EmittedHirText += inspect::HirTextPrinter::printModule(Sema.Session, *Module);
                        }
                        INK_RETURN_IF(!Writer.write(EmitKind::Hir, 0, Result.EmittedHirText), finish(ToolExitCode::InvocationFailed));
                    }
                    Sema.Checked = std::move(*Output);
                    return std::nullopt;
                }

                [[nodiscard]] StageResult runBackend(SemanticPackage& Sema)
                {
                    const auto OptionalPath = [&](EmitKind Kind) -> std::optional<std::filesystem::path>
                    {
                        return Plan->Emits.selects(Kind) ? std::optional(Writer.staged(Kind)) : std::nullopt;
                    };
                    const codegen::BackendOutputPaths Paths{.ObjectFilePath = Writer.staged(EmitKind::Obj), .LlvmIrPath = OptionalPath(EmitKind::LlvmIr), .AsmPath = OptionalPath(EmitKind::Asm), .CaptureLlvmIr = Request.CaptureLlvmIr};
                    const codegen::BackendOptions Options{.Target = Plan->Target.Target, .NormalizedTriple = Plan->Target.NormalizedTriple, .CompilerVersion = Plan->Limits.InkVersion.toString(), .OptLevel = Request.OptLevel};
                    auto Emitted = codegen::emitCheckedPackage(Plan->Package.PackageName, Sema.Session, Sema.Checked, Options, Paths, &Diagnostics);
                    if (!Emitted)
                    {
                        auto& Error = Emitted.error();
                        const int ExitCode = backendFailureExitCode(Error.Kind);
                        Writer.remapDiagnosticPath(Error);
                        Diagnostics.report(std::move(Error));
                        return finish(ExitCode);
                    }
                    INK_RETURN_IF(Request.Cancel.isCancelled(), cancel());
                    INK_RETURN_IF(!Emitted->Succeeded || PublicErrors.HasErrors, finish(ToolExitCode::CheckFailed));
                    Result.EmittedLlvmIr = std::move(Emitted->EmittedLlvmIr);
                    Result.BuildKey = std::move(Emitted->BuildKey);
                    Result.RequiredCompilerSupport = std::move(Emitted->RequiredCompilerSupport);
                    Result.AssemblyCompilerSupport = std::move(Emitted->AssemblyCompilerSupport);
                    return std::nullopt;
                }

                DriverExecutionResult publish()
                {
                    INK_RETURN_IF(Request.Cancel.isCancelled(), cancel());
                    return finish(Writer.publish(Result.EmittedFiles) ? ToolExitCode::Success : ToolExitCode::InvocationFailed);
                }

            private:
                StageResult finishSourceChecks(bool Succeeded)
                {
                    if (!Verification)
                    {
                        INK_RETURN_IF(!Succeeded || PublicErrors.HasErrors, finish(ToolExitCode::CheckFailed));
                        return std::nullopt;
                    }
                    const auto [Passed, HadErrors] = Verification->verify(Diagnostics);
                    INK_RETURN_IF(Request.Cancel.isCancelled(), cancel());
                    if (Passed && !HadErrors && !Succeeded)
                    {
                        Diagnostics.report<core::DiagnosticKind::DriverVerifyDiagnosticsMismatch>({}, Plan->Package.PackageName, "compilation failed without emitting an error diagnostic");
                        return finish(ToolExitCode::CheckFailed);
                    }
                    return finish(Passed && !PublicErrors.HasErrors ? ToolExitCode::Success : ToolExitCode::CheckFailed);
                }

                DriverExecutionResult cancel()
                {
                    return finish(PublicErrors.HasErrors ? ToolExitCode::CheckFailed : ToolExitCode::Cancelled, true);
                }

                DriverExecutionResult finish(int ExitCode, bool Cancelled = false)
                {
                    // A failed publication must not expose staged artifacts, even in memory.
                    INK_RETURN_IF(ExitCode != ToolExitCode::Success, DriverExecutionResult{.ExitCode = ExitCode, .Cancelled = Cancelled, .Sysroot = std::move(Result.Sysroot)});
                    Result.Succeeded = true;
                    return std::move(Result);
                }

                core::SourceManager& Sources;
                core::DiagnosticEngine& Diagnostics;
                const DriverCompileRequest& Request;
                DriverExecutionResult Result;
                ErrorTracker PublicErrors;
                core::ScopedDiagnosticConsumer PublicErrorSubscription;
                ArtifactWriter Writer;
                std::optional<CompilationPlan> Plan;
                std::optional<DiagnosticVerification> Verification;
        };
    } // namespace

    std::optional<int> reportSemaFailure(core::DiagnosticEngine& Diagnostics, const sema::SemaCompileOutput& Output, std::string_view Triple)
    {
        INK_RETURN_IF(Output.LoadFailure, reportLoadFailure(Diagnostics, *Output.LoadFailure));
        if (Output.TargetFailure)
        {
            const auto& Failure = *Output.TargetFailure;
            Diagnostics.report<core::DiagnosticKind::CodeGenTargetInitFailed>(Failure.Source, Failure.Span, std::string(Triple), Failure.Description);
            return ToolExitCode::CheckFailed;
        }
        return std::nullopt;
    }

    int backendFailureExitCode(core::DiagnosticKind Kind) noexcept
    {
        switch (Kind)
        {
        case core::DiagnosticKind::CodeGenArtifactWriteFailed:
        case core::DiagnosticKind::CodeGenInitStubFailed:
            return ToolExitCode::InvocationFailed;
        default:
            return ToolExitCode::CheckFailed;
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

#define INK_RETURN_IF_FINISHED(Step)                   \
    do                                                 \
    {                                                  \
        auto Finished = (Step);                        \
        INK_RETURN_IF(Finished, std::move(*Finished)); \
    } while (false)

    DriverExecutionResult CompilerDriver::compile(const DriverCompileRequest& Request)
    {
        CompilationSession Session(Sources, Diagnostics, Request);
        INK_RETURN_IF_FINISHED(Session.prepare());
        INK_RETURN_IF_FINISHED(Session.loadSources());

        auto Frontend = Session.createFrontend();
        std::vector<frontend::parser::ParsedUnit> Units;
        INK_RETURN_IF_FINISHED(Session.runFrontend(Frontend, Units));

        if (Session.stage() >= EmitStage::Sema)
        {
            auto Sema = Session.createSema(Frontend);
            INK_RETURN_IF_FINISHED(Session.runSema(Sema, Units));
            if (Session.stage() == EmitStage::Backend)
            {
                INK_RETURN_IF_FINISHED(Session.runBackend(Sema));
            }
        }
        return Session.publish();
    }

#undef INK_RETURN_IF_FINISHED
} // namespace ink::toolchain::driver
