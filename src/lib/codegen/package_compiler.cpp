#include "ink/codegen/package_compiler.h"

#include "ink/codegen/debug_info_emitter.h"
#include "ink/codegen/package_emitter.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/inkmeta/dependency_verifier.h"
#include "ink/inkmeta/inkmeta_serializer.h"
#include "ink/llvm_target/triple.h"
#include "ink/sema/session/sema_context.h"

#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace ink::codegen
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string pathToUtf8Str(const fs::path& Path)
        {
            return core::pathToUtf8(Path).value_or("<invalid path>");
        }

        fs::path utf8ToPath(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text); Parsed.has_value())
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Text));
        }

        bool isRecoverableMetaIoError(const inkmeta::MetaError& Error) noexcept
        {
            if (Error.Kind != inkmeta::MetaErrorKind::Io)
            {
                return true;
            }
            return Error.IoStage == inkmeta::MetaIoStage::OpenInput || Error.IoStage == inkmeta::MetaIoStage::Read;
        }

        std::string canonicalGenerationTag(std::string_view Path, const inkmeta::PackageStoreRegistry* Registry)
        {
            if (Registry != nullptr)
            {
                for (const auto& Store : Registry->stores())
                {
                    if (Store->artifactPath() == Path)
                    {
                        return core::toLowerHex(Store->buildUuid());
                    }
                }
            }
            auto Frozen = inkmeta::openFileFrozenBytes(Path);
            if (!Frozen)
            {
                return "missing";
            }
            auto Hash = inkmeta::hashFrozenBytes(**Frozen);
            if (!Hash)
            {
                return "unreadable";
            }
            return core::toLowerHex(*Hash);
        }

        std::string resolveNormalizedTriple(const PackageBuildOptions& Options)
        {
            if (!Options.NormalizedTriple.empty())
            {
                return Options.NormalizedTriple;
            }
            return llvm_target::canonicalTripleString(Options.Target);
        }

        std::expected<std::vector<inkmeta::NativeProviderBinding>, core::Diagnostic> resolveNativeProvidersForTarget(const PackageBuildOptions& Options, std::string_view NormalizedTriple)
        {
            const std::string TargetTripleNorm = llvm::Triple::normalize(NormalizedTriple);
            std::map<std::string, inkmeta::NativeProviderBinding> Resolved;
            for (const auto& Spec : Options.NativeProviders)
            {
                if (!Spec.Target.empty() && llvm::Triple::normalize(Spec.Target) != TargetTripleNorm)
                {
                    continue;
                }
                for (const auto& Sym : Spec.Symbols)
                {
                    inkmeta::NativeProviderBinding Binding;
                    Binding.SymbolName = Sym;
                    Binding.LibraryName = Spec.Library;
                    Binding.ProviderKind = Spec.Kind;
                    const auto [It, Inserted] = Resolved.emplace(Sym, Binding);
                    if (!Inserted && (It->second.LibraryName != Binding.LibraryName || It->second.ProviderKind != Binding.ProviderKind))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Sym, "conflicting native provider specs for '" + Sym + "'"));
                    }
                }
            }
            std::vector<inkmeta::NativeProviderBinding> Out;
            Out.reserve(Resolved.size());
            for (auto& [Key, Val] : Resolved)
            {
                Out.push_back(std::move(Val));
            }
            return Out;
        }

        std::expected<std::vector<PackageSourceInput>, core::Diagnostic> resolveSourceInputs(const PackageBuildOptions& Options)
        {
            if (!Options.SourceInputs.empty())
            {
                return Options.SourceInputs;
            }
            std::vector<PackageSourceInput> Out;
            Out.reserve(Options.SourceFilePaths.size());
            std::error_code Ec;
            const fs::path RootDir = Options.PackageRootDir.empty() ? fs::path{} : fs::weakly_canonical(utf8ToPath(Options.PackageRootDir), Ec);
            const bool SingleVirtual = Options.SourceFilePaths.size() == 1U && Options.SessionOptions.SingleFileRootSource.has_value();
            for (const std::string& RawPath : Options.SourceFilePaths)
            {
                PackageSourceInput Item;
                Item.FilePath = RawPath;
                if (SingleVirtual)
                {
                    Item.CanonicalModulePath = Options.PackageName;
                    Item.IsDirectoryMod = true;
                }
                else
                {
                    Ec.clear();
                    const fs::path FullPath = fs::weakly_canonical(utf8ToPath(RawPath), Ec);
                    const fs::path Rel = RootDir.empty() ? FullPath.filename() : FullPath.lexically_relative(RootDir);
                    const std::string FileName = pathToUtf8Str(Rel.filename());
                    Item.IsDirectoryMod = (FileName == core::DirectoryModuleFile);
                    std::string ModPath = Options.PackageName;
                    fs::path CompBase = Rel.parent_path();
                    if (!Item.IsDirectoryMod)
                    {
                        CompBase /= Rel.stem();
                    }
                    for (const auto& Part : CompBase)
                    {
                        const std::string Seg = pathToUtf8Str(Part);
                        if (Seg.empty() || Seg == ".")
                        {
                            continue;
                        }
                        ModPath.push_back('.');
                        ModPath.append(Seg);
                    }
                    Item.CanonicalModulePath = std::move(ModPath);
                }
                Out.push_back(std::move(Item));
            }
            return Out;
        }

        inkmeta::BuildInputSummary buildInputSummary(const PackageBuildOptions& Options, const std::vector<std::pair<std::string, core::Sha256Digest>>& SourceDigests, const sema::SemaSessionOptions& EffectiveSessionOpts, const core::FrontendConfigLimits& FrontendLimits, std::span<const PackageSourceInput> Sources)
        {
            inkmeta::BuildInputSummary Summary;
            Summary.SourceFiles = SourceDigests;
            for (const auto& [Pkg, Dir] : EffectiveSessionOpts.PackageResourceRoots)
            {
                Summary.PackageRoots.emplace_back(Pkg, Dir);
            }
            Summary.SessionOptions.emplace_back("package_name", EffectiveSessionOpts.CurrentPackageName);
            Summary.SessionOptions.emplace_back("package_semver", EffectiveSessionOpts.PackageSemVer);
            Summary.SessionOptions.emplace_back("is_executable_root", EffectiveSessionOpts.IsExecutableRoot ? "true" : "false");
            Summary.SessionOptions.emplace_back("is_unit_test_build", EffectiveSessionOpts.IsUnitTestBuild ? "true" : "false");
            Summary.SessionOptions.emplace_back("single_file_root", EffectiveSessionOpts.SingleFileRootSource.value_or(""));
            Summary.SessionOptions.emplace_back("bootstrap_mode", std::to_string(static_cast<int>(EffectiveSessionOpts.Mode)));
            Summary.SessionOptions.emplace_back("allow_abs_io", EffectiveSessionOpts.ComptimeFileRequest.AllowComptimeAbsIo ? "true" : "false");
            Summary.SessionOptions.emplace_back("allow_outside_io", EffectiveSessionOpts.ComptimeFileRequest.AllowComptimeOutsideIo ? "true" : "false");
            for (const auto& [Pkg, Perm] : EffectiveSessionOpts.PackageFileAccess)
            {
                Summary.PackageFileAccess.emplace_back(Pkg, Perm);
            }
            Summary.LintOverrides = EffectiveSessionOpts.LintOverrides;
#define INK_CONFIG_FRONTEND_LIMIT(Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) Summary.Limits.emplace_back(#Kind, FrontendLimits.Kind);
#define INK_CONFIG_SEMA_LIMIT(Kind, EnvironmentName, SnakeKey, CliFlag, TomlKey, Type, DefaultValue, Minimum) Summary.Limits.emplace_back(#Kind, Options.Limits.Kind);
#include "ink/core/config/config.def"
#undef INK_CONFIG_SEMA_LIMIT
#undef INK_CONFIG_FRONTEND_LIMIT
            Summary.IncludeDependenciesSection = true;
            // Keep the binding from a module to its package-relative source, including directory modules.
            for (const auto& Src : Sources)
            {
                const auto File = utf8ToPath(Src.FilePath);
                auto Relative = File.lexically_relative(utf8ToPath(Options.PackageRootDir));
                if (Relative.empty())
                {
                    Relative = File;
                }
                auto Name = pathToUtf8Str(Relative.lexically_normal());
#ifdef _WIN32
                std::replace(Name.begin(), Name.end(), '\\', '/');
#endif
                Summary.SessionOptions.emplace_back((Src.IsDirectoryMod ? "directory_module:" : "leaf_module:") + Src.CanonicalModulePath, std::move(Name));
            }
            return Summary;
        }

        std::unordered_map<std::string, bool> buildEffectiveFeatureMap(const PackageBuildOptions& Options)
        {
            std::unordered_map<std::string, bool> Out;
            for (const auto& [Name, Enabled] : Options.PreprocOptions.FeatureEntries)
            {
                Out[Name] = Enabled;
            }
            return Out;
        }

        bool hasExplicitIntermediateBackendOutputs(const BackendOutputPaths& Paths) noexcept
        {
            return Paths.LlvmIrPath.has_value() || Paths.BitcodePath.has_value() || Paths.AsmPath.has_value() || Paths.CaptureLlvmIr;
        }

        std::expected<std::string, core::Diagnostic> readWholeFileBytes(std::string_view FilePath)
        {
            auto Content = core::readFileText(utf8ToPath(FilePath));
            if (!Content)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, std::string(FilePath), Content.error().message()));
            }
            return std::move(*Content);
        }

        std::vector<inkmeta::NativeProviderBinding> filterUsedNativeBindings(std::span<const inkmeta::NativeProviderBinding> AllBindings, const sema::SemaCompileOutput& CompileOutput)
        {
            std::unordered_set<std::string_view> ImportNames;
            for (const auto& Sym : CompileOutput.ExplicitSymbols)
            {
                if (!Sym.IsExport)
                {
                    ImportNames.insert(Sym.Name);
                }
            }
            std::vector<inkmeta::NativeProviderBinding> Used;
            for (const auto& Binding : AllBindings)
            {
                if (ImportNames.contains(Binding.SymbolName))
                {
                    Used.push_back(Binding);
                }
            }
            return Used;
        }
    } // namespace

    PackageCompiler::PackageCompiler(frontend::FrontendContext& Frontend)
        : Frontend(Frontend)
    {
    }

    PackageBuildResult PackageCompiler::compilePackage(const PackageBuildOptions& Options)
    {
        PackageBuildResult Result;
        if (Options.Cancel.isCancelled())
        {
            Result.Cancelled = true;
            return Result;
        }

        const std::string NormalizedTriple = resolveNormalizedTriple(Options);
        auto ResolvedNativeProviders = resolveNativeProvidersForTarget(Options, NormalizedTriple);
        if (!ResolvedNativeProviders)
        {
            Frontend.diagnosticEngine().report(std::move(ResolvedNativeProviders.error()));
            return Result;
        }

        auto ResolvedSources = resolveSourceInputs(Options);
        if (!ResolvedSources)
        {
            Frontend.diagnosticEngine().report(std::move(ResolvedSources.error()));
            return Result;
        }

        // Normalize and deduplicate dependency inputs with strict bidirectional consistency checks.
        std::vector<DependencyInput> WorkingDeps;
        {
            std::unordered_map<std::string, std::size_t> ByName;
            std::unordered_map<std::string, std::string> PathToName;
            for (const auto& Dep : Options.Dependencies)
            {
                if (Dep.ExpectedPackageName.empty() || Dep.InkMetaPath.empty())
                {
                    Frontend.diagnosticEngine().report<core::DiagnosticKind::DriverInvalidArgument>({}, "--extern", "dependency package name and metadata path must be non-empty");
                    return Result;
                }
                if (const auto PIt = PathToName.find(Dep.InkMetaPath); PIt != PathToName.end() && PIt->second != Dep.ExpectedPackageName)
                {
                    Frontend.diagnosticEngine().report<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Dep.ExpectedPackageName, "dependency path '" + Dep.InkMetaPath + "' maps to multiple package names");
                    return Result;
                }
                if (const auto NIt = ByName.find(Dep.ExpectedPackageName); NIt != ByName.end())
                {
                    if (WorkingDeps[NIt->second].InkMetaPath != Dep.InkMetaPath)
                    {
                        Frontend.diagnosticEngine().report<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Dep.ExpectedPackageName, "conflicting metadata paths for package '" + Dep.ExpectedPackageName + "'");
                        return Result;
                    }
                    WorkingDeps[NIt->second].IsDirect = WorkingDeps[NIt->second].IsDirect || Dep.IsDirect;
                }
                else
                {
                    ByName.emplace(Dep.ExpectedPackageName, WorkingDeps.size());
                    PathToName.emplace(Dep.InkMetaPath, Dep.ExpectedPackageName);
                    WorkingDeps.push_back(Dep);
                }
            }
        }

        // Prepare PreprocessorEnvironment once from Options.Target + Options.PreprocOptions.
        frontend::preprocessor::PreprocessorStandardOptions EffectivePreproc = Options.PreprocOptions;
        EffectivePreproc.Target = Options.Target;
        auto EnvRes = frontend::preprocessor::PreprocessorEnvironment::createStandard(EffectivePreproc);
        if (!EnvRes)
        {
            Frontend.diagnosticEngine().report<core::DiagnosticKind::DriverInvalidConfigOverride>({}, "preprocessor", EnvRes.error().Message);
            return Result;
        }
        const auto PreprocEnv = std::move(*EnvRes);
        const auto PreprocDigest = PreprocEnv.computeDigest();
        const auto EffectiveFeatures = buildEffectiveFeatureMap(Options);

        // Delay target-machine construction until the inputs match or code generation is required.
        BackendOptions BackendOpts;
        BackendOpts.Target = Options.Target;
        BackendOpts.NormalizedTriple = NormalizedTriple;
        BackendOpts.CompilerVersion = EffectivePreproc.InkVersion.toString();
        BackendOpts.OptLevel = Options.OptLevel;
        BackendOpts.RelocModel = Options.RelocModel;
        BackendOpts.CodeModel = Options.CodeModel;
        BackendOpts.DebugInfo = Options.DebugInfo;

        const inkmeta::CompanionArtifactKind ArtifactKind = Options.BuildCompanionArchive ? inkmeta::CompanionArtifactKind::StaticArchive : inkmeta::CompanionArtifactKind::ObjectFile;
        const bool CanProbeCache = Options.EnableIncremental && Options.PublishPackage && !Options.OutputInkMetaPath.empty() && Options.IntermediateOutputs == nullptr && !hasExplicitIntermediateBackendOutputs(Options.BackendOutputs);

        std::unique_ptr<BackendEmitter> Backend;
        std::optional<inkmeta::BackendBuildKey> ProbeBackendKey;
        std::set<std::tuple<std::string, std::string, std::string>> RetriedFailures;
        bool SkipSamePackageCache = !CanProbeCache;

        for (;;)
        {
            if (Options.Cancel.isCancelled())
            {
                if (Options.IntermediateOutputs != nullptr)
                {
                    Options.IntermediateOutputs->discardAttempt();
                }
                Result.Cancelled = true;
                return Result;
            }

            // Ensure any failed, cancelled, or rescheduled attempt discards partial intermediate outputs.
            struct AttemptOutputGuard
            {
                    PackageOutputSink* Sink = nullptr;
                    bool Committed = false;
                    ~AttemptOutputGuard()
                    {
                        if (Sink != nullptr && !Committed)
                        {
                            Sink->discardAttempt();
                        }
                    }
            } OutputGuard{Options.IntermediateOutputs, false};

            // Capture diagnostics for this attempt in a private buffer; flush only when committed or terminal.
            core::CollectingDiagnosticConsumer AttemptDiags;
            core::DiagnosticEngine AttemptDiagEngine(Frontend.sourceManager());
            core::ScopedDiagnosticConsumer AttemptSub(AttemptDiagEngine, AttemptDiags);
            frontend::FrontendContext AttemptFrontend(Frontend.sourceManager(), AttemptDiagEngine, Frontend.limits());

            const auto FlushDiagnostics = [&]()
            {
                for (const auto& Diag : AttemptDiags.diagnostics())
                {
                    Frontend.diagnosticEngine().report(Diag);
                }
            };

            const auto TryDependencyFallback = [&](const std::string& FailedArtifactPath, const std::string& FallbackPkgName, const inkmeta::PackageStoreRegistry* ActiveReg, const core::Diagnostic& OriginalDiag, bool Recoverable = true) -> bool
            {
                if (Options.Cancel.isCancelled())
                {
                    Result.Cancelled = true;
                    return false;
                }
                const auto ReportFailure = [&](const core::Diagnostic* FallbackError = nullptr)
                {
                    FlushDiagnostics();
                    Frontend.diagnosticEngine().report(OriginalDiag);
                    if (FallbackError)
                    {
                        Frontend.diagnosticEngine().report(*FallbackError);
                    }
                    return false;
                };
                INK_RETURN_IF(!Recoverable || !Options.DependencySourceFallback, ReportFailure());
                std::size_t MatchIdx = WorkingDeps.size();
                for (std::size_t I = 0U; I < WorkingDeps.size(); ++I)
                {
                    if (!FailedArtifactPath.empty() && WorkingDeps[I].InkMetaPath == FailedArtifactPath)
                    {
                        MatchIdx = I;
                        break;
                    }
                    if (!FallbackPkgName.empty() && WorkingDeps[I].ExpectedPackageName == FallbackPkgName)
                    {
                        MatchIdx = I;
                    }
                }
                INK_RETURN_IF(MatchIdx >= WorkingDeps.size(), ReportFailure());

                FailedDependency Failure;
                Failure.ExpectedPackageName = WorkingDeps[MatchIdx].ExpectedPackageName;
                Failure.ManifestPath = WorkingDeps[MatchIdx].InkMetaPath;
                Failure.GenerationId = canonicalGenerationTag(Failure.ManifestPath, ActiveReg);

                const auto RetryKey = std::make_tuple(Failure.ExpectedPackageName, Failure.ManifestPath, Failure.GenerationId);
                INK_RETURN_IF(!RetriedFailures.insert(RetryKey).second, ReportFailure());

                if (Options.IntermediateOutputs != nullptr)
                {
                    Options.IntermediateOutputs->discardAttempt();
                }
                auto RebuiltPath = Options.DependencySourceFallback(Failure);
                if (Options.Cancel.isCancelled())
                {
                    Result.Cancelled = true;
                    return false;
                }
                INK_RETURN_IF(!RebuiltPath, ReportFailure(&RebuiltPath.error()));
                WorkingDeps[MatchIdx].InkMetaPath = std::move(*RebuiltPath);
                return true;
            };

            // Step 1: Mount and verify all dependency packages into a fresh registry.
            auto Registry = std::make_unique<inkmeta::PackageStoreRegistry>(Options.DependencyResourceRoots);
            bool NeedsRetry = false;
            for (const auto& Dep : WorkingDeps)
            {
                auto Loaded = Registry->loadAndRegisterPackage(Dep.ExpectedPackageName, Dep.InkMetaPath, Dep.IsDirect);
                if (!Loaded)
                {
                    const auto& Err = Loaded.error();
                    const core::Diagnostic Diag = inkmeta::metaErrorToDiagnostic(Err);
                    if (TryDependencyFallback(Dep.InkMetaPath, Dep.ExpectedPackageName, Registry.get(), Diag, isRecoverableMetaIoError(Err)))
                    {
                        NeedsRetry = true;
                        break;
                    }
                    Result.IoFailure = !Result.Cancelled && Err.Kind == inkmeta::MetaErrorKind::Io;
                    return Result;
                }
            }
            if (NeedsRetry)
            {
                continue;
            }
            if (auto Wired = Registry->wireAndVerifyAllDependencies(); !Wired)
            {
                const auto& Err = Wired.error();
                const core::Diagnostic Diag = inkmeta::metaErrorToDiagnostic(Err);
                if (TryDependencyFallback(Err.ArtifactPath, "", Registry.get(), Diag, isRecoverableMetaIoError(Err)))
                {
                    continue;
                }
                Result.IoFailure = !Result.Cancelled && Err.Kind == inkmeta::MetaErrorKind::Io;
                return Result;
            }

            // Build effective SemaSessionOptions & SemaContext.
            sema::SemaSessionOptions EffectiveSessionOpts = Options.SessionOptions;
            EffectiveSessionOpts.CurrentPackageName = Options.PackageName;
            EffectiveSessionOpts.PackageSemVer = Options.PackageSemVer;
            EffectiveSessionOpts.PackageRootDir = Options.PackageRootDir;
            EffectiveSessionOpts.Cancel = Options.Cancel;
            for (const auto& [Pkg, Dir] : Options.DependencyResourceRoots.PackageNameToDirectory)
            {
                EffectiveSessionOpts.PackageResourceRoots.try_emplace(Pkg, Dir);
            }
            if (!WorkingDeps.empty())
            {
                std::unordered_set<std::string> Directs;
                for (const auto& Dep : WorkingDeps)
                {
                    if (Dep.IsDirect)
                    {
                        Directs.insert(Dep.ExpectedPackageName);
                    }
                }
                EffectiveSessionOpts.DirectDependencyPackages = std::move(Directs);
            }

            auto SemaCtx = Options.Lints ? std::make_unique<sema::SemaContext>(AttemptFrontend, Options.Limits, Options.Lints) : std::make_unique<sema::SemaContext>(AttemptFrontend, Options.Limits);
            auto Session = std::make_unique<sema::SemaSession>(*SemaCtx, Options.Target, EffectiveSessionOpts);
            Session->setPreprocEnvDigest(PreprocDigest);

            // Hash source files and compute BuildInputSummary.
            std::vector<std::string> SourceContents;
            std::vector<std::pair<std::string, core::Sha256Digest>> SourceDigests;
            SourceContents.reserve(ResolvedSources->size());
            SourceDigests.reserve(ResolvedSources->size());
            for (const auto& Src : *ResolvedSources)
            {
                auto Bytes = readWholeFileBytes(Src.FilePath);
                if (!Bytes)
                {
                    Frontend.diagnosticEngine().report(std::move(Bytes.error()));
                    Result.IoFailure = true;
                    return Result;
                }
                SourceDigests.emplace_back(Src.CanonicalModulePath, core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Bytes->data()), Bytes->size())));
                SourceContents.push_back(std::move(*Bytes));
            }
            const auto InputSummary = buildInputSummary(Options, SourceDigests, EffectiveSessionOpts, Frontend.limits(), *ResolvedSources);

            // Step 2: Same-package incremental cache probe (isolated registry).
            if (!SkipSamePackageCache)
            {
                std::error_code ExistEc;
                if (fs::exists(utf8ToPath(Options.OutputInkMetaPath), ExistEc) && !ExistEc)
                {
                    auto IsoReg = std::make_unique<inkmeta::PackageStoreRegistry>(Options.DependencyResourceRoots);
                    if (IsoReg->inheritPinnedPackages(*Registry).has_value())
                    {
                        auto Cand = IsoReg->loadAndRegisterPackage(Options.PackageName, Options.OutputInkMetaPath, false);
                        if (Cand && IsoReg->wireAndVerifyAllDependencies().has_value())
                        {
                            inkmeta::InkMetaDependencyVerifier Verifier(*Session, Options.DependencyResourceRoots, *Registry);
                            auto InputsOk = Verifier.verifyBuildInputs(**Cand, InputSummary, EffectiveFeatures);
                            if (InputsOk && *InputsOk && !ProbeBackendKey)
                            {
                                auto Probe = BackendEmitter::create(BackendOpts, nullptr);
                                if (!Probe)
                                {
                                    Frontend.diagnosticEngine().report(std::move(Probe.error()));
                                    return Result;
                                }
                                Backend = std::move(*Probe);
                                ProbeBackendKey = Backend->buildKey();
                                ProbeBackendKey->NativeProviders = *ResolvedNativeProviders;
                            }
                            auto CodeOk = (InputsOk && *InputsOk) ? Verifier.canReuseCodeArtifact(**Cand, *ProbeBackendKey, ArtifactKind) : std::expected<bool, inkmeta::MetaError>{false};
                            if (CodeOk && *CodeOk)
                            {
                                auto Warnings = Verifier.restoreSemanticWarnings(**Cand);
                                if (Warnings && Warnings->has_value())
                                {
                                    if (Options.Cancel.isCancelled())
                                    {
                                        Result.Cancelled = true;
                                        return Result;
                                    }
                                    std::unique_ptr<PublicationPermit> Permit;
                                    if (Options.AcquirePublicationPermit)
                                    {
                                        Permit = Options.AcquirePublicationPermit(*IsoReg);
                                        if (Options.Cancel.isCancelled())
                                        {
                                            Result.Cancelled = true;
                                            return Result;
                                        }
                                        if (!Permit)
                                        {
                                            Result.NeedsReschedule = true;
                                            return Result;
                                        }
                                    }
                                    for (const auto& W : **Warnings)
                                    {
                                        Frontend.diagnosticEngine().report(W);
                                    }
                                    IsoReg->clearAllSessionBindings();
                                    Result.PublishedPackage = *Cand;
                                    Result.PinnedPackages = std::move(IsoReg);
                                    Result.BuildKey = ProbeBackendKey;
                                    Result.ReusedIncrementalCache = true;
                                    Result.Succeeded = true;
                                    OutputGuard.Committed = true;
                                    return Result;
                                }
                            }
                        }
                    }
                    // Same-package cache miss or unreadable candidate: fall through to source compilation without invoking DependencySourceFallback.
                }
            }

            // Attach mounted dependencies into Session.
            for (const auto& Store : Registry->stores())
            {
                auto Attached = Store->attachModulesToSession(*Session);
                if (!Attached)
                {
                    const auto& Err = Attached.error();
                    const core::Diagnostic Diag = inkmeta::metaErrorToDiagnostic(Err);
                    if (TryDependencyFallback(std::string(Store->artifactPath()), std::string(Store->packageName()), Registry.get(), Diag, isRecoverableMetaIoError(Err)))
                    {
                        NeedsRetry = true;
                        break;
                    }
                    Result.IoFailure = !Result.Cancelled && Err.Kind == inkmeta::MetaErrorKind::Io;
                    return Result;
                }
            }
            if (NeedsRetry)
            {
                continue;
            }

            // Parse package source files.
            std::vector<frontend::parser::ParsedUnit> ParsedUnits;
            std::vector<sema::ModuleId> PackageModules;
            ParsedUnits.reserve(ResolvedSources->size());
            PackageModules.reserve(ResolvedSources->size());
            bool FrontendOk = true;
            for (std::size_t I = 0U; I < ResolvedSources->size(); ++I)
            {
                if (Options.Cancel.isCancelled())
                {
                    if (Options.IntermediateOutputs != nullptr)
                    {
                        Options.IntermediateOutputs->discardAttempt();
                    }
                    Result.Cancelled = true;
                    return Result;
                }
                auto Added = Frontend.sourceManager().tryAddSource((*ResolvedSources)[I].FilePath, std::move(SourceContents[I]));
                if (!Added)
                {
                    Frontend.diagnosticEngine().report<core::DiagnosticKind::DriverSourceReadFailed>({}, (*ResolvedSources)[I].FilePath, Added.error().Message);
                    Result.IoFailure = true;
                    return Result;
                }
                const core::SourceId SrcId = *Added;
                auto Tokens = frontend::tokenizer::tokenizeSource(AttemptFrontend, SrcId);
                if (Options.IntermediateOutputs != nullptr && !Options.IntermediateOutputs->onTokens(Tokens))
                {
                    FlushDiagnostics();
                    return Result;
                }
                if (!Tokens.succeeded())
                {
                    FrontendOk = false;
                    continue;
                }
                auto Preproc = frontend::preprocessor::preprocess(AttemptFrontend, Tokens, PreprocEnv);
                if (Options.IntermediateOutputs != nullptr && !Options.IntermediateOutputs->onPreprocessed(Preproc))
                {
                    FlushDiagnostics();
                    return Result;
                }
                if (!Preproc.succeeded())
                {
                    FrontendOk = false;
                    continue;
                }
                auto Unit = frontend::parser::parse(AttemptFrontend, Preproc);
                if (Options.IntermediateOutputs != nullptr && !Options.IntermediateOutputs->onParsed(Unit))
                {
                    FlushDiagnostics();
                    return Result;
                }
                if (!Unit.Succeeded || Unit.Root == nullptr)
                {
                    FrontendOk = false;
                    continue;
                }
                auto ModId = Session->registerSourceModule(Options.PackageName, (*ResolvedSources)[I].CanonicalModulePath, (*ResolvedSources)[I].FilePath, (*ResolvedSources)[I].IsDirectoryMod, SrcId, Unit.Root);
                if (!ModId)
                {
                    AttemptDiagEngine.report(std::move(ModId.error()));
                    FrontendOk = false;
                    continue;
                }
                PackageModules.push_back(*ModId);
                ParsedUnits.push_back(std::move(Unit));
            }
            if (!FrontendOk || AttemptDiags.hasErrors())
            {
                FlushDiagnostics();
                return Result;
            }

            // Step 3: Run SemaDriver and collect committed warnings.
            auto Driver = std::make_unique<sema::SemaDriver>(*Session);
            sema::SemaCompileOutput CompileOutput = Driver->compilePackage(PackageModules);
            if (CompileOutput.Cancelled || Options.Cancel.isCancelled())
            {
                if (Options.IntermediateOutputs != nullptr)
                {
                    Options.IntermediateOutputs->discardAttempt();
                }
                Result.Cancelled = true;
                return Result;
            }
            if (CompileOutput.LoadFailure)
            {
                const auto& Failure = *CompileOutput.LoadFailure;
                const core::Diagnostic Diag = inkmeta::moduleLoadErrorToDiagnostic(Failure);
                if (TryDependencyFallback(Failure.ArtifactPath, "", Registry.get(), Diag))
                {
                    continue;
                }
                Result.IoFailure = !Result.Cancelled && Failure.Kind == sema::ModuleLoadErrorKind::Io;
                return Result;
            }
            if (CompileOutput.TargetFailure)
            {
                FlushDiagnostics();
                const auto& TF = *CompileOutput.TargetFailure;
                Frontend.diagnosticEngine().report(core::makeDiagnosticBuilder<core::DiagnosticKind::CodeGenTargetInitFailed>(TF.Span, NormalizedTriple, TF.Description).source(TF.Source).build());
                return Result;
            }

            std::vector<core::Diagnostic> CommittedWarnings;
            for (const auto& D : AttemptDiags.diagnostics())
            {
                if (D.effectiveSeverity() == core::DiagnosticSeverity::Warning)
                {
                    CommittedWarnings.push_back(D);
                }
            }
            if (!CompileOutput.Succeeded || AttemptDiags.hasErrors())
            {
                FlushDiagnostics();
                return Result;
            }
            if (Options.IntermediateOutputs != nullptr && !Options.IntermediateOutputs->onChecked(*Session, CompileOutput))
            {
                FlushDiagnostics();
                return Result;
            }

            // Check CompactSymbol collisions before emitting.
            if (auto CompactOk = validateCompactSymbols(CompileOutput.CompactSymbols); !CompactOk)
            {
                FlushDiagnostics();
                Frontend.diagnosticEngine().report(std::move(CompactOk.error()));
                return Result;
            }

            // Step 4: Emit LLVM IR, DebugInfo, Host Entry Adapter, and Backend artifacts.
            const std::vector<inkmeta::NativeProviderBinding> UsedNativeImports = filterUsedNativeBindings(*ResolvedNativeProviders, CompileOutput);
            const PackageSymbols Symbols{*Session, CompileOutput};
            // A failed companion check can still reuse the target machine. Native binding validation needs sealed symbols.
            if (!Backend || !UsedNativeImports.empty())
            {
                BackendOpts.NativeProviders = UsedNativeImports;
                auto Created = BackendEmitter::create(BackendOpts, &Symbols);
                if (!Created)
                {
                    FlushDiagnostics();
                    Frontend.diagnosticEngine().report(std::move(Created.error()));
                    return Result;
                }
                Backend = std::move(*Created);
            }

            llvm::LLVMContext LlvmCtx;
            llvm::Module LlvmMod(Options.PackageName, LlvmCtx);
            Backend->configureModule(LlvmMod);
            DebugInfoEmitter DebugEmitter(LlvmMod, *Session, Options.DebugInfo, Options.OptLevel != CodeGenOptLevel::O0);
            std::vector<inkmeta::GeneratedLinkSymbol> GeneratedSymbols;
            if (auto EmitRes = emitCheckedModules(LlvmMod, *Session, Driver->mangler(), CompileOutput, Backend->options().NativeProviders, &DebugEmitter, &GeneratedSymbols); !EmitRes)
            {
                FlushDiagnostics();
                Frontend.diagnosticEngine().report(std::move(EmitRes.error()));
                return Result;
            }
            DebugEmitter.finalize();
            if (Options.Cancel.isCancelled())
            {
                Result.Cancelled = true;
                return Result;
            }

            if (!Options.PublishPackage)
            {
                auto BackRes = Backend->emitAotObjectFile(LlvmMod, Options.BackendOutputs, &AttemptDiagEngine, &Symbols);
                if (!BackRes)
                {
                    FlushDiagnostics();
                    Result.IoFailure = BackRes.error().Kind == core::DiagnosticKind::CodeGenArtifactWriteFailed;
                    Frontend.diagnosticEngine().report(std::move(BackRes.error()));
                    return Result;
                }
                if (Options.Cancel.isCancelled())
                {
                    Result.Cancelled = true;
                    return Result;
                }
                FlushDiagnostics();
                Result.BuildKey = std::move(BackRes->BuildKey);
                Result.EmittedLlvmIr = std::move(BackRes->EmittedLlvmIr);
                Result.RequiredCompilerSupport = std::move(BackRes->RequiredCompilerSupport);
                Result.AssemblyCompilerSupport = std::move(BackRes->AssemblyCompilerSupport);
                Result.Succeeded = true;
                OutputGuard.Committed = true;
                return Result;
            }

            // Publish generational companion artifact + .inkmeta.
            auto Publication = inkmeta::PackagePublication::begin(Options.OutputInkMetaPath, Options.OutputCodeArtifactPath);
            if (!Publication)
            {
                FlushDiagnostics();
                Frontend.diagnosticEngine().report(inkmeta::metaErrorToDiagnostic(Publication.error()));
                Result.IoFailure = (Publication.error().Kind == inkmeta::MetaErrorKind::Io);
                return Result;
            }

            static std::atomic<std::uint64_t> TempSeq{0U};
            const fs::path FinalCodePath = utf8ToPath((*Publication)->codeArtifactPath());
            const fs::path CodeDir = FinalCodePath.has_parent_path() ? FinalCodePath.parent_path() : fs::path(".");
            std::error_code DirEc;
            fs::create_directories(CodeDir, DirEc);
            if (DirEc)
            {
                FlushDiagnostics();
                Frontend.diagnosticEngine().report<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, pathToUtf8Str(FinalCodePath), DirEc.message());
                Result.IoFailure = true;
                return Result;
            }

            const std::string Suffix = std::to_string(core::currentProcessId()) + "." + std::to_string(TempSeq.fetch_add(1U, std::memory_order_relaxed));
            const fs::path TempObjPath = CodeDir / (".ink-obj-" + Suffix + ".tmp");
            const fs::path TempArchivePath = CodeDir / (".ink-ar-" + Suffix + ".tmp");

            struct TempCleanup
            {
                    fs::path Obj;
                    fs::path Ar;
                    ~TempCleanup()
                    {
                        std::error_code Ec;
                        if (!Obj.empty())
                        {
                            fs::remove(Obj, Ec);
                        }
                        if (!Ar.empty())
                        {
                            fs::remove(Ar, Ec);
                        }
                    }
            } Cleanup{TempObjPath, TempArchivePath};

            BackendOutputPaths EmitPaths = Options.BackendOutputs;
            EmitPaths.ObjectFilePath = TempObjPath;
            auto BackRes = Backend->emitAotObjectFile(LlvmMod, EmitPaths, &AttemptDiagEngine, &Symbols);
            if (!BackRes)
            {
                FlushDiagnostics();
                Result.IoFailure = BackRes.error().Kind == core::DiagnosticKind::CodeGenArtifactWriteFailed;
                Frontend.diagnosticEngine().report(std::move(BackRes.error()));
                return Result;
            }
            if (Options.Cancel.isCancelled())
            {
                Result.Cancelled = true;
                return Result;
            }

            fs::path ReadyCodePath = TempObjPath;
            if (Options.BuildCompanionArchive)
            {
                auto ArRes = Options.BuildCompanionArchive(pathToUtf8Str(TempObjPath), pathToUtf8Str(TempArchivePath));
                if (!ArRes)
                {
                    FlushDiagnostics();
                    Frontend.diagnosticEngine().report(std::move(ArRes.error()));
                    Result.IoFailure = true;
                    return Result;
                }
                ReadyCodePath = TempArchivePath;
            }
            std::error_code ReplaceEc;
            if (!core::atomicReplaceFile(ReadyCodePath, FinalCodePath, ReplaceEc))
            {
                FlushDiagnostics();
                Frontend.diagnosticEngine().report<core::DiagnosticKind::CodeGenArtifactWriteFailed>({}, pathToUtf8Str(FinalCodePath), "failed to move code artifact into published generation slot");
                Result.IoFailure = true;
                return Result;
            }

            // Step 5: Acquire publication permit, serialize and commit .inkmeta.
            if (Options.Cancel.isCancelled())
            {
                Result.Cancelled = true;
                return Result;
            }
            std::unique_ptr<PublicationPermit> Permit;
            if (Options.AcquirePublicationPermit)
            {
                Permit = Options.AcquirePublicationPermit(*Registry);
                if (Options.Cancel.isCancelled())
                {
                    Result.Cancelled = true;
                    return Result;
                }
                if (!Permit)
                {
                    Result.NeedsReschedule = true;
                    return Result;
                }
            }

            inkmeta::BackendBuildKey PublishedKey = BackRes->BuildKey;
            PublishedKey.NativeProviders = *ResolvedNativeProviders;

            inkmeta::InkMetaSerializer Serializer(*Session, CompileOutput, Driver->mangler());
            auto Published = Serializer.emitPackageMetadata(Options.PackageName, PackageModules, **Publication, ArtifactKind, PublishedKey, EffectiveFeatures, CommittedWarnings, GeneratedSymbols, BackRes->RequiredCompilerSupport, UsedNativeImports, *Registry, &InputSummary);
            if (!Published)
            {
                FlushDiagnostics();
                Frontend.diagnosticEngine().report(inkmeta::metaErrorToDiagnostic(Published.error()));
                Result.IoFailure = (Published.error().Kind == inkmeta::MetaErrorKind::Io);
                return Result;
            }

            // Release Driver and SemaSession BEFORE clearing session bindings and transferring pinned registry ownership.
            Driver.reset();
            Session.reset();
            SemaCtx.reset();
            Registry->clearAllSessionBindings();

            FlushDiagnostics();
            Result.PublishedPackage = *Published;
            Result.PinnedPackages = std::move(Registry);
            Result.BuildKey = std::move(PublishedKey);
            Result.EmittedLlvmIr = std::move(BackRes->EmittedLlvmIr);
            Result.RequiredCompilerSupport = std::move(BackRes->RequiredCompilerSupport);
            Result.AssemblyCompilerSupport = std::move(BackRes->AssemblyCompilerSupport);
            Result.Succeeded = true;
            OutputGuard.Committed = true;
            return Result;
        }
    }
} // namespace ink::codegen
