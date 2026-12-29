#include "ink/toolchain/driver/compiler_driver.h"
#include "ink/toolchain/driver/program_linker.h"

#include "artifact_writer.h"
#include "byte_range.h"
#include "sema_failure.h"
#include "source_reader.h"
#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/package_compiler.h"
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
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/comptime/sandbox_file_reader.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/toolchain/driver/ui_verifier.h"
#include "ink/toolchain/inspect/hir_printer.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <span>
#include <sstream>
#include <unordered_set>
#include <vector>

namespace ink::toolchain::driver
{
    using core::ToolExitCode;

    namespace
    {
        namespace fs = std::filesystem;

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

        int reportMetaError(core::DiagnosticEngine& Diagnostics, const inkmeta::MetaError& Error)
        {
            switch (Error.Kind)
            {
            case inkmeta::MetaErrorKind::Io:
                Diagnostics.report<core::DiagnosticKind::DriverSourceReadFailed>({}, Error.ArtifactPath, Error.Message);
                return ToolExitCode::InvocationFailed;
            case inkmeta::MetaErrorKind::ContainerCorrupted:
                Diagnostics.report<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Error.ArtifactPath, Error.Message);
                break;
            case inkmeta::MetaErrorKind::InvalidRecordPayload:
                Diagnostics.report<core::DiagnosticKind::InkMetaInvalidRecordPayload>({}, Error.ArtifactPath, Error.Message);
                break;
            case inkmeta::MetaErrorKind::IncompatibleDependency:
                Diagnostics.report<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Error.ArtifactPath, Error.Message);
                break;
            case inkmeta::MetaErrorKind::CapacityExceeded:
                Diagnostics.report<core::DiagnosticKind::InkMetaCapacityExceeded>({}, Error.ArtifactPath, Error.Message);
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

        std::string escapeMakePath(std::string_view Path)
        {
            std::string Out;
            Out.reserve(Path.size());
            for (const char Ch : Path)
            {
                if (Ch == ' ' || Ch == ':' || Ch == '#')
                {
                    Out.push_back('\\');
                }
                else if (Ch == '$')
                {
                    Out.push_back('$');
                }
                Out.push_back(Ch);
            }
            return Out;
        }

        bool isRepresentableMakePath(std::string_view Path) noexcept
        {
            if (Path.empty())
            {
                return false;
            }
            for (const char Ch : Path)
            {
                if (Ch == '\n' || Ch == '\r' || Ch == '\0')
                {
                    return false;
                }
            }
            return true;
        }

        std::string buildDepInfoText(const ArtifactWriter& Writer, const PackageInputs& Package, const ResolvedTargetSpec& Target, std::span<const codegen::DependencyInput> Dependencies, const sema::SemaSession& Session, std::span<const sema::ModuleId> PackageModules)
        {
            std::vector<fs::path> Targets = Writer.allNonDepInfoOutputs();
            if (Targets.empty())
            {
                Targets.push_back(fs::path(Package.PackageName + Target.ObjectFileExtension));
            }

            std::vector<std::string> Prereqs;
            std::set<std::string> Seen;
            bool NeedsForceRevalidate = false;
            const auto AddPrereq = [&](std::string_view Raw)
            {
                if (!isRepresentableMakePath(Raw))
                {
                    NeedsForceRevalidate = true;
                    return;
                }
                std::string S(Raw);
                if (Seen.insert(S).second)
                {
                    Prereqs.push_back(std::move(S));
                }
            };

            for (const auto& File : Package.Files)
            {
                AddPrereq(File.PhysicalKey);
            }
            for (const auto& Dep : Dependencies)
            {
                AddPrereq(Dep.InkMetaPath);
            }
            for (const sema::ModuleId ModId : PackageModules)
            {
                for (const auto& Ext : Session.sandboxFileReader().recordedDeps(ModId))
                {
                    if (!Ext.ReadSucceeded || !isRepresentableMakePath(Ext.ResolvedCanonicalPath))
                    {
                        NeedsForceRevalidate = true;
                    }
                    else
                    {
                        AddPrereq(Ext.ResolvedCanonicalPath);
                    }
                }
            }

            std::ostringstream Out;
            for (std::size_t I = 0U; I < Targets.size(); ++I)
            {
                if (I > 0U)
                {
                    Out << ' ';
                }
                Out << escapeMakePath(pathToUtf8(Targets[I]));
            }
            Out << ":";
            for (const auto& P : Prereqs)
            {
                Out << ' ' << escapeMakePath(P);
            }
            std::string ForceTarget;
            if (NeedsForceRevalidate)
            {
                ForceTarget = ".ink-force-revalidate-" + Package.PackageName;
                Out << ' ' << escapeMakePath(ForceTarget);
            }
            Out << "\n";
            if (NeedsForceRevalidate)
            {
                Out << escapeMakePath(ForceTarget) << ":\n";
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
                frontend::preprocessor::PreprocessorStandardOptions PreprocOptions;
                frontend::preprocessor::PreprocessorEnvironment Environment;
                std::vector<codegen::DependencyInput> Dependencies;
                inkmeta::PackageResourceRootMap ResourceRoots;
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
            const std::optional<std::string_view> ExplicitVer = Request.ExplicitInkVersion ? std::optional<std::string_view>(*Request.ExplicitInkVersion) : std::nullopt;
            INK_TRY_ASSIGN(auto Limits, Request.LimitOverrides.resolve(Request.Environment, ExplicitVer));
            std::optional<ResolvedSysroot> Sysroot;
            if (Emits.stage() >= EmitStage::Sema && (Request.ExplicitSysroot || Request.ExecutablePath || (Request.EnvInkSysroot && !Request.EnvInkSysroot->empty())))
            {
                INK_TRY_ASSIGN(Sysroot, SysrootLocator::locate({Request.ExplicitSysroot, Request.EnvInkSysroot, Request.ExecutablePath, Target.NormalizedTriple}));
            }

            frontend::preprocessor::PreprocessorStandardOptions PreprocOpts;
            PreprocOpts.Target = Target.Target;
            PreprocOpts.Mode = Request.BuildMode == DriverBuildMode::Release ? frontend::preprocessor::BuildMode::Release : frontend::preprocessor::BuildMode::Debug;
            PreprocOpts.InkVersion = Limits.InkVersion;
            PreprocOpts.FeatureEntries = Request.Features;
            for (const auto& Cfg : Request.ConfigEntries)
            {
                if (const auto* B = std::get_if<bool>(&Cfg.Value))
                {
                    PreprocOpts.ConfigEntries.emplace_back(Cfg.Key, frontend::preprocessor::PreprocessorConfigValue(*B));
                }
                else if (const auto* I = std::get_if<std::int64_t>(&Cfg.Value))
                {
                    PreprocOpts.ConfigEntries.emplace_back(Cfg.Key, frontend::preprocessor::PreprocessorConfigValue(*I));
                }
                else if (const auto* S = std::get_if<std::string>(&Cfg.Value))
                {
                    PreprocOpts.ConfigEntries.emplace_back(Cfg.Key, frontend::preprocessor::PreprocessorConfigValue(*S));
                }
            }
            INK_TRY_ASSIGN(auto Environment, frontend::preprocessor::PreprocessorEnvironment::createStandard(PreprocOpts).transform_error(invalidPreprocessorConfig));

            // Assemble dependency closure: auto-mounted bootstrap packages + explicit --extern / --extern-transitive.
            std::vector<codegen::DependencyInput> Dependencies;
            const auto HasExplicitDep = [&](std::string_view PkgName) -> bool
            {
                return std::ranges::any_of(Request.ExternDeps, [&](const DriverExternDep& D)
                                           {
                                               return D.PackageName == PkgName;
                                           });
            };
            if (Emits.stage() >= EmitStage::Sema)
            {
                const bool NeedBuiltin = (Request.BootstrapMode != DriverBootstrapMode::BuildingBuiltin);
                const bool NeedCore = (Request.BootstrapMode == DriverBootstrapMode::Normal || Request.BootstrapMode == DriverBootstrapMode::BuildingStdConcurrency);
                if (NeedBuiltin && !HasExplicitDep("std.builtin"))
                {
                    if (Sysroot && Sysroot->BuiltinInkMetaPath)
                    {
                        Dependencies.push_back({"std.builtin", pathToUtf8(*Sysroot->BuiltinInkMetaPath), true});
                    }
                    else if (Request.BootstrapMode == DriverBootstrapMode::NoCore && Request.ExplicitSysroot.has_value())
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, pathToUtf8(Sysroot->TargetLibDir / "meta" / "std.builtin.inkmeta"), "required bootstrap package 'std.builtin.inkmeta' not found in sysroot"));
                    }
                }
                if (NeedCore && !HasExplicitDep("std.core") && Sysroot && Sysroot->CoreInkMetaPath)
                {
                    Dependencies.push_back({"std.core", pathToUtf8(*Sysroot->CoreInkMetaPath), true});
                }
                for (const auto& Ext : Request.ExternDeps)
                {
                    Dependencies.push_back({Ext.PackageName, pathToUtf8(Ext.InkMetaPath), Ext.IsDirect});
                }
            }

            inkmeta::PackageResourceRootMap ResourceRoots;
            for (const auto& [Pkg, Dir] : Request.ResourceRoots)
            {
                ResourceRoots.PackageNameToDirectory[Pkg] = pathToUtf8(Dir);
            }

            return CompilationPlan{std::move(Emits), std::move(Package), std::move(Target), std::move(Limits), std::move(Sysroot), std::move(PreprocOpts), std::move(Environment), std::move(Dependencies), std::move(ResourceRoots)};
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

        sema::SemaSessionOptions sessionOptions(const DriverCompileRequest& Request, const CompilationPlan& Plan)
        {
            auto RootSource = Request.PackageRoot ? std::nullopt : std::optional(Plan.Package.Files.front().PhysicalKey);
            sema::SemaSessionOptions Opts;
            Opts.Cancel = Request.Cancel;
            Opts.CurrentPackageName = Plan.Package.PackageName;
            Opts.PackageSemVer = Request.PackageSemVer;
            Opts.PackageRootDir = pathToUtf8(Plan.Package.Root);
            Opts.IsExecutableRoot = (Request.OutputCrateType == CrateType::Bin);
            Opts.SingleFileRootSource = std::move(RootSource);
            Opts.PackageResourceRoots = Plan.ResourceRoots.PackageNameToDirectory;
            Opts.Mode = toSemaBootstrapMode(Request.BootstrapMode);
            Opts.AuthorizedStdPackage = Request.StdPackageName;
            Opts.ComptimeFileRequest = {Request.AllowComptimeAbsIo, Request.AllowComptimeOutsideIo};
            Opts.PackageFileAccess[Plan.Package.PackageName] = Opts.ComptimeFileRequest;
            Opts.LintOverrides = Request.LintOverrides;
            if (!Plan.Dependencies.empty())
            {
                std::unordered_set<std::string> Directs;
                for (const auto& Dep : Plan.Dependencies)
                {
                    if (Dep.IsDirect)
                    {
                        Directs.insert(Dep.ExpectedPackageName);
                    }
                }
                Opts.DirectDependencyPackages = std::move(Directs);
            }
            return Opts;
        }

        std::expected<sema::SemaCompileOutput, core::Diagnostic> checkPackage(sema::SemaSession& Session, const PackageInputs& Package, std::span<const frontend::parser::ParsedUnit> Units, std::vector<sema::ModuleId>& OutModules)
        {
            sema::SemaDriver Driver(Session);
            OutModules.clear();
            OutModules.reserve(Package.Files.size());
            for (std::size_t I = 0; I < Package.Files.size(); ++I)
            {
                const auto& Input = Package.Files[I];
                INK_TRY_ASSIGN(const auto Id, Session.registerSourceModule(Package.PackageName, Input.ModuleName, Input.PhysicalKey, Input.IsDirectoryMod, Input.Source, Units[I].Root));
                OutModules.push_back(Id);
            }
            return Driver.compilePackage(OutModules);
        }

        struct SemanticPackage
        {
                SemanticPackage(frontend::FrontendContext& Frontend, const CompilationPlan& Plan, const DriverCompileRequest& Request)
                    : Registry(Plan.ResourceRoots),
                      Context(Frontend, Plan.Limits.Sema),
                      Session(Context, Plan.Target.Target, sessionOptions(Request, Plan))
                {
                    Session.setPreprocEnvDigest(Plan.Environment.computeDigest());
                }

                inkmeta::PackageStoreRegistry Registry;
                sema::SemaContext Context;
                sema::SemaSession Session;
                std::vector<sema::ModuleId> PackageModules;
                sema::SemaCompileOutput Checked;
        };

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
                    Result.Sysroot = Plan->Sysroot;
                    INK_RETURN_IF(!Request.VerifyDiagnostics && !Writer.prepare(Plan->Emits, Plan->Package, Plan->Target), finish(ToolExitCode::InvocationFailed));
                    return std::nullopt;
                }

                EmitStage stage() const noexcept
                {
                    return Plan->Emits.stage();
                }

                bool shouldUsePackageCompiler() const noexcept
                {
                    if (Request.VerifyDiagnostics)
                    {
                        return false;
                    }
                    return Plan->Emits.selects(EmitKind::InkMeta) || Plan->Emits.selects(EmitKind::Link) || Request.OutputInkMetaFile.has_value();
                }

                DriverExecutionResult runPackageCompilerPath()
                {
                    const auto StartTime = std::chrono::steady_clock::now();
                    frontend::FrontendContext Frontend(Sources, Diagnostics, Plan->Limits.Frontend);
                    codegen::PackageCompiler Compiler(Frontend);

                    codegen::PackageBuildOptions Opts;
                    Opts.PackageName = Plan->Package.PackageName;
                    Opts.PackageSemVer = Request.PackageSemVer;
                    Opts.PackageRootDir = pathToUtf8(Plan->Package.Root);
                    for (const auto& F : Plan->Package.Files)
                    {
                        Opts.SourceFilePaths.push_back(F.PhysicalKey);
                        Opts.SourceInputs.push_back({F.PhysicalKey, F.ModuleName, F.IsDirectoryMod});
                    }
                    Opts.Dependencies = Plan->Dependencies;
                    Opts.NativeProviders = Request.NativeProviders;
                    Opts.Cancel = Request.Cancel;
                    Opts.DependencyResourceRoots = Plan->ResourceRoots;
                    Opts.Target = Plan->Target.Target;
                    Opts.NormalizedTriple = Plan->Target.NormalizedTriple;
                    Opts.PreprocOptions = Plan->PreprocOptions;
                    Opts.SessionOptions = sessionOptions(Request, *Plan);
                    Opts.Limits = Plan->Limits.Sema;
                    Opts.EnableIncremental = Request.EnableIncremental;
                    Opts.PublishPackage = true;
                    Opts.DebugInfo = Request.DebugInfo;
                    Opts.OptLevel = Request.OptLevel;
                    Opts.RelocModel = Request.RelocModel;
                    Opts.CodeModel = Request.CodeModel;

                    const fs::path FinalInkMetaPath = Plan->Emits.selects(EmitKind::InkMeta) ? Writer.outputPath(EmitKind::InkMeta) : (Request.OutputInkMetaFile.has_value() ? *Request.OutputInkMetaFile : (Writer.staged(EmitKind::Link).parent_path() / (Plan->Package.PackageName + ".inkmeta")));
                    const fs::path CompanionDir = FinalInkMetaPath.has_parent_path() ? FinalInkMetaPath.parent_path() : Plan->Package.Root;
                    const fs::path CompanionBase = CompanionDir / (Plan->Package.PackageName + Plan->Target.ObjectFileExtension);
                    Opts.OutputInkMetaPath = pathToUtf8(FinalInkMetaPath);
                    Opts.OutputCodeArtifactPath = pathToUtf8(CompanionBase);

                    const auto OptionalPath = [&](EmitKind Kind) -> std::optional<fs::path>
                    {
                        return Plan->Emits.selects(Kind) ? std::optional(Writer.staged(Kind)) : std::nullopt;
                    };
                    Opts.BackendOutputs.LlvmIrPath = OptionalPath(EmitKind::LlvmIr);
                    Opts.BackendOutputs.BitcodePath = OptionalPath(EmitKind::LlvmBc);
                    Opts.BackendOutputs.AsmPath = OptionalPath(EmitKind::Asm);
                    Opts.BackendOutputs.CaptureLlvmIr = Request.CaptureLlvmIr;

                    struct DriverOutputSink final : codegen::PackageOutputSink
                    {
                            ArtifactWriter& Writer;
                            const EmitPlan& Emits;
                            const PackageInputs& Package;
                            const ResolvedTargetSpec& Target;
                            std::span<const codegen::DependencyInput> Dependencies;
                            std::string& EmittedHirText;
                            std::size_t TokenIdx = 0U;
                            std::size_t PreprocIdx = 0U;
                            std::size_t AstIdx = 0U;

                            DriverOutputSink(ArtifactWriter& Writer, const EmitPlan& Emits, const PackageInputs& Package, const ResolvedTargetSpec& Target, std::span<const codegen::DependencyInput> Dependencies, std::string& EmittedHirText)
                                : Writer(Writer),
                                  Emits(Emits),
                                  Package(Package),
                                  Target(Target),
                                  Dependencies(Dependencies),
                                  EmittedHirText(EmittedHirText)
                            {
                            }

                            bool onTokens(const frontend::tokenizer::TokenizedBuffer& Tokens) override
                            {
                                const std::size_t Idx = TokenIdx++;
                                return !Emits.selects(EmitKind::Tokens) || Writer.write(EmitKind::Tokens, Idx, dumpTokenStream(Tokens));
                            }

                            bool onPreprocessed(const frontend::preprocessor::PreprocessedBuffer& Tokens) override
                            {
                                const std::size_t Idx = PreprocIdx++;
                                return !Emits.selects(EmitKind::Preproc) || Writer.write(EmitKind::Preproc, Idx, dumpTokenStream(Tokens));
                            }

                            bool onParsed(const frontend::parser::ParsedUnit& Unit) override
                            {
                                const std::size_t Idx = AstIdx++;
                                return !Emits.selects(EmitKind::Ast) || !Unit.Root || Writer.write(EmitKind::Ast, Idx, frontend::ast::dumpAst(*Unit.Root));
                            }

                            bool onChecked(sema::SemaSession& Session, const sema::SemaCompileOutput& Output) override
                            {
                                if (Emits.selects(EmitKind::ExpandedAst))
                                {
                                    std::string Dumped;
                                    for (const auto& Mod : Output.HirModules)
                                    {
                                        if (const auto* SrcMod = Session.getSourceModule(sema::ModuleId{Mod->moduleId()}); SrcMod != nullptr && SrcMod->astRoot() != nullptr)
                                        {
                                            Dumped += frontend::ast::dumpAst(*SrcMod->astRoot());
                                        }
                                    }
                                    INK_RETURN_IF(!Writer.write(EmitKind::ExpandedAst, 0U, Dumped), false);
                                }
                                if (Emits.selects(EmitKind::Hir))
                                {
                                    EmittedHirText.clear();
                                    for (const auto& Mod : Output.HirModules)
                                    {
                                        EmittedHirText += inspect::HirTextPrinter::printModule(Session, *Mod);
                                    }
                                    INK_RETURN_IF(!Writer.write(EmitKind::Hir, 0U, EmittedHirText), false);
                                }
                                if (Emits.selects(EmitKind::DepInfo))
                                {
                                    std::vector<sema::ModuleId> Mods;
                                    for (const auto& Mod : Output.HirModules)
                                    {
                                        Mods.push_back(sema::ModuleId{Mod->moduleId()});
                                    }
                                    const std::string DepText = buildDepInfoText(Writer, Package, Target, Dependencies, Session, Mods);
                                    INK_RETURN_IF(!Writer.write(EmitKind::DepInfo, 0U, DepText), false);
                                }
                                return true;
                            }

                            void discardAttempt() noexcept override
                            {
                                TokenIdx = 0U;
                                PreprocIdx = 0U;
                                AstIdx = 0U;
                                EmittedHirText.clear();
                            }
                    };

                    const bool NeedSink = Plan->Emits.selects(EmitKind::Tokens) || Plan->Emits.selects(EmitKind::Preproc) || Plan->Emits.selects(EmitKind::Ast) || Plan->Emits.selects(EmitKind::ExpandedAst) || Plan->Emits.selects(EmitKind::Hir) || Plan->Emits.selects(EmitKind::DepInfo);
                    std::optional<DriverOutputSink> Sink;
                    if (NeedSink)
                    {
                        Sink.emplace(Writer, Plan->Emits, Plan->Package, Plan->Target, Plan->Dependencies, Result.EmittedHirText);
                        Opts.IntermediateOutputs = &*Sink;
                    }

                    auto Built = Compiler.compilePackage(Opts);
                    recordPass("package_compile", StartTime);
                    if (Built.Cancelled)
                    {
                        return cancel();
                    }
                    if (!Built.Succeeded || Built.PublishedPackage == nullptr || PublicErrors.HasErrors)
                    {
                        return finish(Built.IoFailure ? ToolExitCode::InvocationFailed : ToolExitCode::CheckFailed);
                    }

                    // Copy the verified generation's companion object to staged Obj output when Obj was also requested.
                    if (Plan->Emits.selects(EmitKind::Obj))
                    {
                        const auto& Arts = Built.PublishedPackage->companionArtifacts();
                        if (Arts.empty())
                        {
                            Diagnostics.report<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(Writer.outputPath(EmitKind::Obj)), "published package has no companion code artifact");
                            return finish(ToolExitCode::InvocationFailed);
                        }
                        const fs::path ManifestParent = FinalInkMetaPath.has_parent_path() ? FinalInkMetaPath.parent_path() : fs::path(".");
                        const auto RelArt = pathFromUtf8(Arts.front().RelativePath);
                        const fs::path SourceObj = RelArt ? (ManifestParent / *RelArt) : fs::path{};
                        std::error_code CopyEc;
                        fs::copy_file(SourceObj, Writer.staged(EmitKind::Obj), fs::copy_options::overwrite_existing, CopyEc);
                        if (CopyEc)
                        {
                            Diagnostics.report<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(Writer.outputPath(EmitKind::Obj)), CopyEc.message());
                            return finish(ToolExitCode::InvocationFailed);
                        }
                    }

                    // If --emit=link was requested, invoke ProgramLinker directly on Built.PinnedPackages while leases are pinned!
                    if (Plan->Emits.selects(EmitKind::Link))
                    {
                        const auto LinkStart = std::chrono::steady_clock::now();
                        ProgramLinkRequest LinkReq;
                        LinkReq.Kind = Request.OutputCrateType == CrateType::Dylib ? LinkOutputKind::DynamicLibrary : (Request.OutputCrateType == CrateType::StaticLib ? LinkOutputKind::StaticLibrary : LinkOutputKind::Executable);
                        LinkReq.Target = Plan->Target;
                        LinkReq.PinnedPackages = Built.PinnedPackages.get();
                        LinkReq.PreparedSysroot = Plan->Sysroot;
                        LinkReq.DebugInfo = Request.DebugInfo;
                        LinkReq.OptLevel = Request.OptLevel;
                        LinkReq.RelocModel = Request.RelocModel;
                        LinkReq.CodeModel = Request.CodeModel;
                        if (Request.ExplicitSysroot.has_value())
                        {
                            LinkReq.ExplicitSysroot = pathToUtf8(*Request.ExplicitSysroot);
                        }
                        if (Request.NativeToolchainPath.has_value())
                        {
                            LinkReq.NativeToolchainPath = pathToUtf8(*Request.NativeToolchainPath);
                        }
                        LinkReq.ExecutablePath = Request.ExecutablePath;
                        LinkReq.ResourceRoots = Plan->ResourceRoots;
                        for (const auto& Dir : Request.SearchDirs)
                        {
                            LinkReq.NativeSearchDirs.push_back(pathToUtf8(Dir.Directory));
                        }
                        for (const auto& Lib : Request.NativeLibs)
                        {
                            LinkReq.NativeLibraries.push_back(Lib.Kind.empty() ? Lib.Name : (Lib.Kind + "=" + Lib.Name));
                        }
                        LinkReq.ExtraLinkerArgs = Request.LinkerArgs;
                        LinkReq.LinkerChoice = Request.LinkerChoice;
                        LinkReq.OutputPath = pathToUtf8(Writer.staged(EmitKind::Link));
                        LinkReq.Cancel = Request.Cancel;

                        ProgramLinker Linker(Diagnostics);
                        auto Linked = Linker.linkProgram(LinkReq);
                        recordPass("program_link", LinkStart);
                        if (!Linked)
                        {
                            const auto Kind = Linked.error().Kind;
                            Diagnostics.report(std::move(Linked.error()));
                            Built.PinnedPackages.reset();
                            Built.PublishedPackage = nullptr;
                            const bool CheckErr = (Kind == core::DiagnosticKind::CodeGenProgramLinkConflict || Kind == core::DiagnosticKind::DriverEntryPointUnavailable);
                            return finish(CheckErr ? ToolExitCode::CheckFailed : ToolExitCode::InvocationFailed);
                        }
                        if (Linked->Status == LinkStatus::Cancelled)
                        {
                            Built.PinnedPackages.reset();
                            Built.PublishedPackage = nullptr;
                            return cancel();
                        }
                        // Also copy companion PDB/import lib from staged directory to final output directory if produced alongside staged image.
                        const fs::path StagedDir = Writer.staged(EmitKind::Link).parent_path();
                        const fs::path FinalLinkPath = Writer.outputPath(EmitKind::Link);
                        const fs::path FinalDir = FinalLinkPath.has_parent_path() ? FinalLinkPath.parent_path() : fs::current_path();
                        for (const std::string& EmittedArt : Linked->EmittedArtifacts)
                        {
                            if (EmittedArt == LinkReq.OutputPath)
                            {
                                continue;
                            }
                            const fs::path ArtPath = pathFromUtf8(EmittedArt).value_or(fs::path(EmittedArt));
                            std::error_code MoveEc;
                            if (ArtPath.parent_path() == StagedDir)
                            {
                                fs::copy_file(ArtPath, FinalDir / ArtPath.filename(), fs::copy_options::overwrite_existing, MoveEc);
                                Result.EmittedFiles.push_back(FinalDir / ArtPath.filename());
                            }
                        }
                    }

                    // PackageCompiler already atomically published FinalInkMetaPath; stage a copy if Writer expects InkMeta entry, or deliver remaining files.
                    if (Plan->Emits.selects(EmitKind::InkMeta))
                    {
                        Built.PinnedPackages.reset();
                        Built.PublishedPackage = nullptr;
                        std::error_code CopyEc;
                        fs::copy_file(FinalInkMetaPath, Writer.staged(EmitKind::InkMeta), fs::copy_options::overwrite_existing, CopyEc);
                        if (CopyEc)
                        {
                            Diagnostics.report<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(FinalInkMetaPath), CopyEc.message());
                            return finish(ToolExitCode::InvocationFailed);
                        }
                    }
                    Built.PinnedPackages.reset();
                    Built.PublishedPackage = nullptr;

                    Result.ReusedIncrementalCache = Built.ReusedIncrementalCache;
                    Result.PublishedInkMetaPath = FinalInkMetaPath;
                    Result.BuildKey = std::move(Built.BuildKey);
                    Result.EmittedLlvmIr = std::move(Built.EmittedLlvmIr);
                    Result.RequiredCompilerSupport = std::move(Built.RequiredCompilerSupport);
                    Result.AssemblyCompilerSupport = std::move(Built.AssemblyCompilerSupport);
                    return publish();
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
                    const auto StartTime = std::chrono::steady_clock::now();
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
                    recordPass("frontend", StartTime);
                    INK_RETURN_IF(Request.Cancel.isCancelled(), cancel());
                    return Succeeded && stage() >= EmitStage::Sema ? std::nullopt : finishSourceChecks(Succeeded);
                }

                SemanticPackage createSema(frontend::FrontendContext& Frontend) const
                {
                    return SemanticPackage(Frontend, *Plan, Request);
                }

                [[nodiscard]] StageResult runSema(SemanticPackage& Sema, std::span<const frontend::parser::ParsedUnit> Units)
                {
                    const auto StartTime = std::chrono::steady_clock::now();
                    for (const auto& Dep : Plan->Dependencies)
                    {
                        auto Loaded = Sema.Registry.loadAndRegisterPackage(Dep.ExpectedPackageName, Dep.InkMetaPath, Dep.IsDirect);
                        if (!Loaded)
                        {
                            return finish(reportMetaError(Diagnostics, Loaded.error()));
                        }
                    }
                    if (!Plan->Dependencies.empty())
                    {
                        if (auto Wired = Sema.Registry.wireAndVerifyAllDependencies(); !Wired)
                        {
                            return finish(reportMetaError(Diagnostics, Wired.error()));
                        }
                        for (const auto& Store : Sema.Registry.stores())
                        {
                            if (auto Attached = Store->attachModulesToSession(Sema.Session); !Attached)
                            {
                                return finish(reportMetaError(Diagnostics, Attached.error()));
                            }
                        }
                    }

                    auto Output = checkPackage(Sema.Session, Plan->Package, Units, Sema.PackageModules);
                    recordPass("sema", StartTime);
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
                    if (Plan->Emits.selects(EmitKind::ExpandedAst))
                    {
                        std::string Dumped;
                        for (const auto& Unit : Units)
                        {
                            if (Unit.Root != nullptr)
                            {
                                Dumped += frontend::ast::dumpAst(*Unit.Root);
                            }
                        }
                        INK_RETURN_IF(!Writer.write(EmitKind::ExpandedAst, 0, Dumped), finish(ToolExitCode::InvocationFailed));
                    }
                    if (Plan->Emits.selects(EmitKind::Hir))
                    {
                        for (const auto& Module : Output->HirModules)
                        {
                            Result.EmittedHirText += inspect::HirTextPrinter::printModule(Sema.Session, *Module);
                        }
                        INK_RETURN_IF(!Writer.write(EmitKind::Hir, 0, Result.EmittedHirText), finish(ToolExitCode::InvocationFailed));
                    }
                    if (Plan->Emits.selects(EmitKind::DepInfo))
                    {
                        const std::string DepText = buildDepInfoText(Writer, Plan->Package, Plan->Target, Plan->Dependencies, Sema.Session, Sema.PackageModules);
                        INK_RETURN_IF(!Writer.write(EmitKind::DepInfo, 0, DepText), finish(ToolExitCode::InvocationFailed));
                    }
                    Sema.Checked = std::move(*Output);
                    return std::nullopt;
                }

                [[nodiscard]] StageResult runBackend(SemanticPackage& Sema)
                {
                    const auto StartTime = std::chrono::steady_clock::now();
                    const auto OptionalPath = [&](EmitKind Kind) -> std::optional<std::filesystem::path>
                    {
                        return Plan->Emits.selects(Kind) ? std::optional(Writer.staged(Kind)) : std::nullopt;
                    };
                    const codegen::BackendOutputPaths Paths{
                        .ObjectFilePath = Writer.staged(EmitKind::Obj),
                        .LlvmIrPath = OptionalPath(EmitKind::LlvmIr),
                        .BitcodePath = OptionalPath(EmitKind::LlvmBc),
                        .AsmPath = OptionalPath(EmitKind::Asm),
                        .CaptureLlvmIr = Request.CaptureLlvmIr,
                    };
                    const codegen::BackendOptions Options{
                        .Target = Plan->Target.Target,
                        .NormalizedTriple = Plan->Target.NormalizedTriple,
                        .CompilerVersion = Plan->Limits.InkVersion.toString(),
                        .OptLevel = Request.OptLevel,
                        .RelocModel = Request.RelocModel,
                        .CodeModel = Request.CodeModel,
                        .DebugInfo = Request.DebugInfo,
                    };
                    auto Emitted = codegen::emitCheckedPackage(Plan->Package.PackageName, Sema.Session, Sema.Checked, Options, Paths, &Diagnostics);
                    recordPass("codegen", StartTime);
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
                    const bool Ok = Writer.publish(Result.EmittedFiles);
                    if (Ok && Request.TimePasses && !Result.PassTimingsMicros.empty())
                    {
                        std::ostringstream Out;
                        for (const auto& [PassName, Micros] : Result.PassTimingsMicros)
                        {
                            Out << "pass " << PassName << ": " << Micros << " us\n";
                        }
                        Result.StdoutText += std::move(Out).str();
                    }
                    return finish(Ok ? ToolExitCode::Success : ToolExitCode::InvocationFailed);
                }

            private:
                void recordPass(std::string_view Name, std::chrono::steady_clock::time_point Start)
                {
                    if (!Request.TimePasses)
                    {
                        return;
                    }
                    const auto Elapsed = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - Start).count();
                    Result.PassTimingsMicros.emplace_back(std::string(Name), Elapsed < 0 ? 0U : static_cast<std::uint64_t>(Elapsed));
                }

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
            Diagnostics.report(targetCapabilityDiagnostic(Failure.Source, Failure.Span, Triple, Failure.Description));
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
        if (Session.shouldUsePackageCompiler())
        {
            return Session.runPackageCompilerPath();
        }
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
