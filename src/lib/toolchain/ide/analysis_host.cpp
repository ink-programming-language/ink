#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/toolchain/ide/analysis_host.h"

#include "ide_internal.h"

#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/version.h"
#include "ink/frontend/context.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/sema/comptime/sandbox_file_reader.h"
#include "ink/sema/session/module_interface.h"

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_set>

namespace ink::toolchain::ide
{
    namespace
    {
        namespace fs = std::filesystem;

        class MemberLookupRecorder final : public sema::MemberBindingObserver
        {
            public:
                void onMemberLookup(const sema::SemaSession&, const sema::MemberLookup& Lookup) override
                {
                    Lookups.push_back(Lookup);
                }

                std::vector<sema::MemberLookup> Lookups;
        };

        void checkForAnalysis(AnalyzedPackageEntry& Entry, workspace::PackageCheckRequest& Request)
        {
            MemberLookupRecorder Recorder;
            Request.MemberObserver = &Recorder;
            Entry.Outcome = workspace::WorkspaceChecker::checkPackage(Request);
            Request.MemberObserver = nullptr;
            if (Entry.Outcome.Snapshot)
            {
                Entry.MemberLookups = std::move(Recorder.Lookups);
            }
        }

        std::string toSlashUtf8(const fs::path& Path)
        {
            std::string Text = core::pathToUtf8(Path).value_or(std::string{});
            std::replace(Text.begin(), Text.end(), '\\', '/');
            return Text;
        }

        std::string deriveCanonicalModulePath(std::string_view PackageName, const fs::path& SourceRoot, const fs::path& FilePath, bool* OutIsDirMod)
        {
            std::error_code Ec;
            const fs::path Rel = fs::relative(FilePath, SourceRoot, Ec);
            const fs::path Effective = Ec ? FilePath.filename() : Rel;
            std::vector<std::string> Parts;
            for (const fs::path& Comp : Effective)
            {
                Parts.push_back(toSlashUtf8(Comp));
            }
            if (OutIsDirMod != nullptr)
            {
                *OutIsDirMod = false;
            }
            if (!Parts.empty())
            {
                std::string& Last = Parts.back();
                if (Last.ends_with(".ink"))
                {
                    Last.resize(Last.size() - 4U);
                }
                if (Last == "mod")
                {
                    Parts.pop_back();
                    if (OutIsDirMod != nullptr)
                    {
                        *OutIsDirMod = true;
                    }
                }
            }
            std::string Out(PackageName);
            for (const std::string& Seg : Parts)
            {
                if (!Seg.empty() && Seg != ".")
                {
                    Out.push_back('.');
                    Out.append(Seg);
                }
            }
            return Out;
        }

        FilePreprocInfo analyzeFileLexicalAndPreproc(const std::string& CanonicalPath, const std::string& PackageName, const DocumentSnapshot& Doc, const frontend::preprocessor::PreprocessorStandardOptions& PreprocOpts)
        {
            FilePreprocInfo Info;
            Info.CanonicalPath = CanonicalPath;
            Info.PackageName = PackageName;
            Info.Doc = Doc;
            Info.LocalSources = std::make_shared<core::SourceManager>();
            if (Doc.Utf8Text == nullptr)
            {
                return Info;
            }
            core::CollectingDiagnosticConsumer Sink;
            core::DiagnosticEngine Diag(*Info.LocalSources);
            core::ScopedDiagnosticConsumer Sub(Diag, Sink);
            frontend::FrontendContext Frontend(*Info.LocalSources, Diag);
            auto Added = Info.LocalSources->tryAddSource(CanonicalPath, *Doc.Utf8Text);
            if (!Added)
            {
                return Info;
            }
            Info.LocalSourceId = *Added;

            frontend::tokenizer::CollectingLineCommentReceiver CommentRec;
            frontend::tokenizer::CollectingTriviaReceiver TriviaRec;
            frontend::tokenizer::TokenizeOptions TokOpts;
            TokOpts.LineComments = &CommentRec;
            TokOpts.Trivia = &TriviaRec;
            auto TokBuf = frontend::tokenizer::tokenizeSource(Frontend, *Added, TokOpts);
            for (const auto& C : CommentRec.comments())
            {
                Info.LineComments.push_back(C.Span);
            }
            Info.Trivia = TriviaRec.takeTrivia();
            const auto AllToks = TokBuf.tokens();
            Info.RawTokens.assign(AllToks.begin(), AllToks.end());

            if (auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PreprocOpts); Env.has_value())
            {
                frontend::preprocessor::CollectingInactiveRangeReceiver InactiveRec;
                frontend::preprocessor::PreprocessOptions POpts;
                POpts.InactiveRanges = &InactiveRec;
                static_cast<void>(frontend::preprocessor::preprocess(Frontend, TokBuf, *Env, POpts));
                Info.InactiveRanges = InactiveRec.takeRanges();
            }
            return Info;
        }

        void collectDiagnosticsIntoMap(const AnalyzedPackageEntry& Entry, std::unordered_map<std::string, std::vector<core::Diagnostic>>& OutDiagsByPath, std::unordered_map<std::string, std::shared_ptr<const core::SourceManager>>& OutSourcesByPath)
        {
            const auto& DiagSources = Entry.Outcome.DiagnosticSources;
            for (const std::string& CanPath : Entry.OwnedCanonicalPaths)
            {
                OutDiagsByPath[CanPath];
                if (DiagSources != nullptr)
                {
                    OutSourcesByPath[CanPath] = DiagSources;
                }
            }
            for (const core::Diagnostic& D : Entry.Outcome.Diagnostics)
            {
                std::string TargetPath;
                if (DiagSources != nullptr && D.Source.valid())
                {
                    if (const auto Buf = DiagSources->findSource(D.Source); Buf != nullptr)
                    {
                        TargetPath = VirtualFileSystem::normalizePath(Buf->name());
                    }
                }
                if (TargetPath.empty() && !Entry.OwnedCanonicalPaths.empty())
                {
                    TargetPath = Entry.OwnedCanonicalPaths.front();
                }
                if (!TargetPath.empty())
                {
                    OutDiagsByPath[TargetPath].push_back(D);
                    if (DiagSources != nullptr)
                    {
                        OutSourcesByPath[TargetPath] = DiagSources;
                    }
                }
            }
        }

        bool hasResourceChangedOnDisk(const ResourceObservation& Obs)
        {
            if (Obs.Dependency.ResolvedCanonicalPath.empty())
            {
                return false;
            }
            const auto PathRes = core::pathFromUtf8(Obs.Dependency.ResolvedCanonicalPath);
            if (!PathRes)
            {
                return Obs.Dependency.ReadSucceeded;
            }
            const auto DiskRes = core::readFileText(*PathRes);
            if (!DiskRes)
            {
                return Obs.Dependency.ReadSucceeded;
            }
            if (!Obs.Dependency.ReadSucceeded)
            {
                return true;
            }
            const auto Digest = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(DiskRes->data()), DiskRes->size()));
            return Digest != Obs.Dependency.ContentSha256;
        }

        void populateStandalonePreprocOptions(const workspace::BuildPlanOptions& EnvOptions, const target::TargetContext& Target, const core::Version& InkVersion, frontend::preprocessor::PreprocessorStandardOptions& Out)
        {
            Out.Target = Target;
            Out.Mode = EnvOptions.ProfileOptions.BuildModeValue.value_or(frontend::preprocessor::BuildMode::Debug);
            Out.InkVersion = InkVersion;
            std::unordered_map<std::string, bool> FeatureMap;
            for (const std::string& Feat : EnvOptions.ExtraFeatures)
            {
                FeatureMap[Feat] = true;
            }
            for (const std::string& Feat : EnvOptions.RequiredDisabledFeatures)
            {
                FeatureMap[Feat] = false;
            }
            Out.FeatureEntries.clear();
            for (const auto& [K, V] : FeatureMap)
            {
                Out.FeatureEntries.emplace_back(K, V);
            }
            std::sort(Out.FeatureEntries.begin(), Out.FeatureEntries.end(), [](const auto& A, const auto& B)
                      {
                          return A.first < B.first;
                      });
            Out.ConfigEntries.clear();
            for (const auto& [K, V] : EnvOptions.ConfigOverrides)
            {
                frontend::preprocessor::PreprocessorConfigValue Val;
                if (const auto* B = std::get_if<bool>(&V))
                {
                    Val.Storage = *B;
                }
                else if (const auto* I = std::get_if<std::int64_t>(&V))
                {
                    Val.Storage = *I;
                }
                else if (const auto* S = std::get_if<std::string>(&V))
                {
                    Val.Storage = *S;
                }
                Out.ConfigEntries.emplace_back(K, std::move(Val));
            }
            std::sort(Out.ConfigEntries.begin(), Out.ConfigEntries.end(), [](const auto& A, const auto& B)
                      {
                          return A.first < B.first;
                      });
        }

        void collectResourceObservations(const VirtualFileSystem& Vfs, AnalyzedPackageEntry& Entry)
        {
            Entry.ResourceObservations.clear();
            if (Entry.Outcome.Snapshot == nullptr)
            {
                return;
            }
            const auto& Session = Entry.Outcome.Snapshot->session();
            for (std::size_t I = 0U; I < Session.moduleCount(); ++I)
            {
                const sema::ModuleId ModId{static_cast<std::uint32_t>(I)};
                if (Session.getSourceModule(ModId) == nullptr)
                {
                    continue;
                }
                for (const auto& Dep : Session.sandboxFileReader().recordedDeps(ModId))
                {
                    ResourceObservation Obs;
                    Obs.Dependency = Dep;
                    Obs.Revision = Vfs.globalRevision();
                    const std::string CanRes = VirtualFileSystem::normalizePath(Dep.ResolvedCanonicalPath);
                    if (!CanRes.empty() && Vfs.hasOverlay(CanRes))
                    {
                        if (auto OverlayText = Vfs.readFile(CanRes); OverlayText.has_value())
                        {
                            const auto Digest = core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(OverlayText->data()), OverlayText->size()));
                            Obs.OverlayDiffers = !Dep.ReadSucceeded || Digest != Dep.ContentSha256;
                        }
                    }
                    Entry.ResourceObservations.push_back(std::move(Obs));
                }
            }
        }
    } // namespace

    struct AnalysisHost::HostState
    {
            mutable std::mutex BuildMutex;
            mutable std::mutex SnapshotMutex;
            std::atomic<std::uint64_t> CurrentGeneration{0U};
            std::shared_ptr<core::CancellationSource> InFlightCancel = std::make_shared<core::CancellationSource>();

            bool IsConfigured = false;
            bool IsWorkspaceMode = false;
            bool AllowComptimeIoInIde = false;
            std::optional<workspace::WorkspaceGraph> WorkspaceGraphValue;
            std::vector<std::string> StandaloneCanonicalPaths;
            workspace::BuildPlanOptions EnvOptions;
            std::optional<TestAnalysisTarget> TestTarget;
            ExtraCodeActionProvider CodeActionExt;
            std::shared_ptr<const sema::LintRegistry> ValidatedLints;

            std::shared_ptr<const AnalysisSnapshot::SnapshotData> LatestSnapshot;

            void commitSnapshot(std::shared_ptr<const AnalysisSnapshot::SnapshotData> NextData)
            {
                std::lock_guard<std::mutex> Lock(SnapshotMutex);
                LatestSnapshot = std::move(NextData);
            }

            void rebuildSnapshotLocked(VirtualFileSystem& Vfs, const std::unordered_set<std::string>* DirtyPaths);
    };

    void AnalysisHost::HostState::rebuildSnapshotLocked(VirtualFileSystem& Vfs, const std::unordered_set<std::string>* DirtyPaths)
    {
        std::shared_ptr<const AnalysisSnapshot::SnapshotData> PrevSnapshot;
        core::CancellationToken ActiveCancel;
        {
            std::lock_guard<std::mutex> Lock(SnapshotMutex);
            PrevSnapshot = LatestSnapshot;
            ActiveCancel = InFlightCancel != nullptr ? InFlightCancel->token() : core::CancellationToken{};
        }

        auto NextData = std::make_shared<AnalysisSnapshot::SnapshotData>();
        NextData->Generation = CurrentGeneration.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        NextData->IsWorkspaceMode = IsWorkspaceMode;
        NextData->AllowComptimeIoInIde = AllowComptimeIoInIde;
        NextData->WorkspaceGraphCopy = WorkspaceGraphValue;
        NextData->EnvOptions = EnvOptions;
        NextData->TestTarget = TestTarget;
        NextData->CodeActionExt = CodeActionExt;

        if (!IsWorkspaceMode)
        {
            // Standalone mode (supports one or more open independent files with incremental reuse).
            target::TargetContext Target = target::TargetContext::native();
            std::string Triple = driver::TargetSpecResolver::hostDefaultTriple();
            if (auto ResolvedTgt = driver::TargetSpecResolver::resolve(EnvOptions.TargetSpec); ResolvedTgt.has_value())
            {
                Target = ResolvedTgt->Target;
                Triple = ResolvedTgt->NormalizedTriple;
            }

            frontend::preprocessor::PreprocessorStandardOptions PreprocOpts;
            auto ResolvedCfg = core::resolveRequestConfig(EnvOptions.Environment, {}, EnvOptions.LimitOverrides.rawOverrides(), "standalone");
            const core::Version InkVer = ResolvedCfg.has_value() ? ResolvedCfg->InkVersion : core::DefaultInkVersion;
            const core::SemaConfigLimits StandaloneSemaLimits = ResolvedCfg.has_value() ? ResolvedCfg->Sema : core::SemaConfigLimits{};
            populateStandalonePreprocOptions(EnvOptions, Target, InkVer, PreprocOpts);

            std::unordered_map<std::string, workspace::PackageFileGrant> StandaloneFileAccess;
            if (AllowComptimeIoInIde)
            {
                StandaloneFileAccess = EnvOptions.FileAccessGrants;
            }
            else
            {
                for (const auto& [Pkg, Grant] : EnvOptions.FileAccessGrants)
                {
                    static_cast<void>(Grant);
                    StandaloneFileAccess.emplace(Pkg, workspace::PackageFileGrant{false, false});
                }
            }

            std::optional<driver::ResolvedSysroot> Sysroot;
            std::string SysrootErr;
            {
                driver::SysrootLocateOptions SysReq;
                if (!EnvOptions.ExplicitSysroot.empty())
                {
                    if (const auto Native = core::pathFromUtf8(EnvOptions.ExplicitSysroot))
                    {
                        SysReq.ExplicitSysroot = *Native;
                    }
                    else
                    {
                        SysrootErr = "invalid sysroot path";
                    }
                }
                if (SysrootErr.empty())
                {
                    SysReq.EnvInkSysroot = EnvOptions.EnvInkSysroot;
                    SysReq.ExecutablePath = EnvOptions.ExecutablePath;
                    SysReq.NormalizedTriple = Triple;
                    if (auto Sys = driver::SysrootLocator::locate(SysReq); Sys.has_value() && Sys->Exists)
                    {
                        Sysroot = std::move(*Sys);
                    }
                }
            }

            bool AnyCancelled = ActiveCancel.isCancelled();
            for (std::size_t FileIdx = 0U; FileIdx < StandaloneCanonicalPaths.size(); ++FileIdx)
            {
                if (ActiveCancel.isCancelled())
                {
                    AnyCancelled = true;
                    break;
                }
                const std::string CanPath = VirtualFileSystem::normalizePath(StandaloneCanonicalPaths[FileIdx]);
                if (CanPath.empty())
                {
                    NextData->DiagnosticsByPath[CanPath].push_back(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, StandaloneCanonicalPaths[FileIdx], "invalid standalone source path"));
                    continue;
                }
                if (!SysrootErr.empty())
                {
                    NextData->DiagnosticsByPath[CanPath].push_back(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, EnvOptions.ExplicitSysroot, SysrootErr));
                    continue;
                }
                if (!ResolvedCfg)
                {
                    NextData->DiagnosticsByPath[CanPath].push_back(ResolvedCfg.error().toDiagnostic());
                    continue;
                }

                // Reuse previous standalone analysis when this file and its observed resources are unaffected.
                if (PrevSnapshot != nullptr && !PrevSnapshot->IsWorkspaceMode && DirtyPaths != nullptr && !DirtyPaths->contains(CanPath))
                {
                    if (const auto PrevPIt = PrevSnapshot->PathToPackage.find(CanPath); PrevPIt != PrevSnapshot->PathToPackage.end())
                    {
                        if (const auto PrevEIt = PrevSnapshot->PackagesByName.find(PrevPIt->second); PrevEIt != PrevSnapshot->PackagesByName.end())
                        {
                            const bool ResourceDirty = std::ranges::any_of(PrevEIt->second.ResourceObservations, [&](const ResourceObservation& Obs)
                                                                           {
                                                                               return DirtyPaths->contains(VirtualFileSystem::normalizePath(Obs.Dependency.ResolvedCanonicalPath)) || hasResourceChangedOnDisk(Obs);
                                                                           });
                            if (!ResourceDirty)
                            {
                                if (const auto DocIt = PrevSnapshot->Documents.find(CanPath); DocIt != PrevSnapshot->Documents.end())
                                {
                                    NextData->Documents[CanPath] = DocIt->second;
                                }
                                if (const auto InfoIt = PrevSnapshot->FileInfo.find(CanPath); InfoIt != PrevSnapshot->FileInfo.end())
                                {
                                    NextData->FileInfo[CanPath] = InfoIt->second;
                                }
                                NextData->PathToPackage[CanPath] = PrevPIt->second;
                                NextData->PackageOrder.push_back(PrevPIt->second);
                                NextData->PackagesByName.emplace(PrevPIt->second, PrevEIt->second);
                                collectDiagnosticsIntoMap(PrevEIt->second, NextData->DiagnosticsByPath, NextData->DiagSourcesByPath);
                                continue;
                            }
                        }
                    }
                }

                DocumentSnapshot Doc;
                if (auto Cap = Vfs.capture(CanPath); Cap.has_value())
                {
                    Doc = std::move(*Cap);
                }
                else
                {
                    Doc.Utf8Text = std::make_shared<const std::string>();
                }
                NextData->Documents[CanPath] = Doc;

                const fs::path FileFs = core::validatedPath(CanPath);
                const std::string PkgName = FileFs.stem().empty() ? std::string("main") : toSlashUtf8(FileFs.stem());
                const std::string MapKey = NextData->PackagesByName.contains(PkgName) ? (PkgName + "#" + std::to_string(FileIdx)) : PkgName;
                std::error_code CwdError;
                const fs::path RootDir = FileFs.has_parent_path() ? FileFs.parent_path() : fs::current_path(CwdError);
                if (CwdError)
                {
                    NextData->DiagnosticsByPath[CanPath].push_back(core::makeDiagnostic<core::DiagnosticKind::WorkspaceCacheIoFailed>({}, CanPath, CwdError.message()));
                    continue;
                }

                NextData->FileInfo[CanPath] = analyzeFileLexicalAndPreproc(CanPath, PkgName, Doc, PreprocOpts);

                workspace::PackageCheckRequest Req;
                Req.Node.NodeIndex = static_cast<std::uint32_t>(FileIdx);
                Req.Node.PackageName = PkgName;
                Req.Node.PackageSemVer = "0.0.0";
                Req.Node.PackageRootDir = RootDir;
                Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
                Req.Node.IsExecutableRoot = false;
                Req.Node.PackageResourceRoots.emplace(PkgName, toSlashUtf8(RootDir));
                if (AllowComptimeIoInIde)
                {
                    if (const auto GIt = StandaloneFileAccess.find(PkgName); GIt != StandaloneFileAccess.end())
                    {
                        Req.Node.ComptimeFileRequest = GIt->second;
                    }
                }
                workspace::PackageSourceFile SrcFile;
                SrcFile.PhysicalPath = FileFs;
                SrcFile.CanonicalModulePath = PkgName;
                SrcFile.IsDirectoryMod = true;
                if (Doc.Utf8Text != nullptr)
                {
                    SrcFile.InMemoryContent = *Doc.Utf8Text;
                }
                Req.Node.SourceFiles.push_back(std::move(SrcFile));
                Req.Target = &Target;
                Req.NormalizedTriple = Triple;
                Req.Preprocessor = PreprocOpts;
                Req.SemaLimits = StandaloneSemaLimits;
                Req.LintOverrides = EnvOptions.LintOverrides;
                Req.BuildFileAccess = StandaloneFileAccess;
                Req.ValidatedLints = ValidatedLints;
                Req.Cancel = ActiveCancel;

                if (Sysroot.has_value())
                {
                    if (Sysroot->BuiltinInkMetaPath.has_value())
                    {
                        Req.ExternalMetadataDeps.push_back({std::string(core::BuiltinModulePath), toSlashUtf8(*Sysroot->BuiltinInkMetaPath), true, std::nullopt});
                    }
                    if (Sysroot->CoreInkMetaPath.has_value())
                    {
                        Req.ExternalMetadataDeps.push_back({std::string(core::CoreModulePath), toSlashUtf8(*Sysroot->CoreInkMetaPath), true, std::nullopt});
                    }
                    for (const auto& [StdName, StdPath] : Sysroot->StdPackages)
                    {
                        if (StdName != core::BuiltinModulePath && StdName != core::CoreModulePath)
                        {
                            Req.ExternalMetadataDeps.push_back({StdName, toSlashUtf8(StdPath), false, std::nullopt});
                        }
                    }
                }
                else
                {
                    Req.Node.BootstrapMode = driver::DriverBootstrapMode::NoCore;
                }

                AnalyzedPackageEntry Entry;
                Entry.NodeIndex = static_cast<std::uint32_t>(FileIdx);
                Entry.PackageName = PkgName;
                Entry.PackageRootDir = toSlashUtf8(RootDir);
                Entry.OwnedTarget = Target;
                Entry.OwnedCanonicalPaths.push_back(CanPath);
                checkForAnalysis(Entry, Req);
                if (Entry.Outcome.Cancelled || ActiveCancel.isCancelled())
                {
                    AnyCancelled = true;
                    break;
                }
                Entry.CheckRequest = std::move(Req);
                Entry.CheckRequest.Target = nullptr;
                Entry.CheckRequest.Cancel = {};
                collectResourceObservations(Vfs, Entry);
                collectDiagnosticsIntoMap(Entry, NextData->DiagnosticsByPath, NextData->DiagSourcesByPath);

                NextData->PathToPackage[CanPath] = MapKey;
                NextData->PackageOrder.push_back(MapKey);
                NextData->PackagesByName.emplace(MapKey, std::move(Entry));
            }
            if (!AnyCancelled && !ActiveCancel.isCancelled())
            {
                NextData->CapturedVfsRevision = Vfs.globalRevision();
                commitSnapshot(std::move(NextData));
            }
            return;
        }

        // Workspace mode: pick base graph or active TestAnalysisTarget sub-graph.
        const workspace::WorkspaceGraph* ActiveGraph = &*WorkspaceGraphValue;
        const workspace::TestGraphSpec* ActiveTestSpec = nullptr;
        bool ForceUnitTestBuild = false;
        if (TestTarget.has_value())
        {
            ActiveTestSpec = WorkspaceGraphValue->findTestGraph(TestTarget->OwnerPackageName, TestTarget->Kind);
            if (ActiveTestSpec == nullptr || ActiveTestSpec->Graph == nullptr)
            {
                const std::string RootKey = VirtualFileSystem::normalizePath(WorkspaceGraphValue->RootSpec.ManifestPath);
                NextData->DiagnosticsByPath[RootKey].push_back(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>({}, TestTarget->OwnerPackageName, "requested TestAnalysisTarget has no matching test graph in workspace"));
                if (!ActiveCancel.isCancelled())
                {
                    NextData->CapturedVfsRevision = Vfs.globalRevision();
                    commitSnapshot(std::move(NextData));
                }
                return;
            }
            ActiveGraph = ActiveTestSpec->Graph.get();
            ForceUnitTestBuild = (TestTarget->Kind == workspace::TestGraphKind::Unit);
        }

        // Compute affected package set for incremental invalidation when PrevSnapshot exists and DirtyPaths is non-null.
        std::unordered_set<std::string> AffectedPackages;
        if (PrevSnapshot == nullptr || DirtyPaths == nullptr)
        {
            for (const auto& Node : ActiveGraph->Nodes)
            {
                AffectedPackages.insert(Node.Manifest.Name);
            }
        }
        else
        {
            // Mark directly changed packages (by owned source file OR observed comptime resource file).
            for (const std::string& DirtyRaw : *DirtyPaths)
            {
                const std::string Dirty = VirtualFileSystem::normalizePath(DirtyRaw);
                if (const auto It = PrevSnapshot->PathToPackage.find(Dirty); It != PrevSnapshot->PathToPackage.end())
                {
                    AffectedPackages.insert(It->second);
                }
                for (const auto& [PkgName, PrevEntry] : PrevSnapshot->PackagesByName)
                {
                    for (const auto& Obs : PrevEntry.ResourceObservations)
                    {
                        if (VirtualFileSystem::normalizePath(Obs.Dependency.ResolvedCanonicalPath) == Dirty)
                        {
                            AffectedPackages.insert(PkgName);
                        }
                    }
                }
            }
            // Re-verify all recorded resource observations against disk even when not listed in DirtyPaths.
            for (const auto& [PkgName, PrevEntry] : PrevSnapshot->PackagesByName)
            {
                if (AffectedPackages.contains(PkgName))
                {
                    continue;
                }
                for (const auto& Obs : PrevEntry.ResourceObservations)
                {
                    if (hasResourceChangedOnDisk(Obs))
                    {
                        AffectedPackages.insert(PkgName);
                        break;
                    }
                }
            }
            // Propagate downstream in topological order: if any direct dep is affected, this package is affected too!
            for (const std::uint32_t NodeIdx : ActiveGraph->TopologicalOrder)
            {
                const auto& Node = ActiveGraph->Nodes[NodeIdx];
                if (AffectedPackages.contains(Node.Manifest.Name))
                {
                    continue;
                }
                for (const std::uint32_t DepIdx : Node.DirectDepIndices)
                {
                    if (AffectedPackages.contains(ActiveGraph->Nodes[DepIdx].Manifest.Name))
                    {
                        AffectedPackages.insert(Node.Manifest.Name);
                        break;
                    }
                }
            }
        }

        // Build effective IDE BuildFileAccess: intersect manifest/workspace grant with AllowComptimeIoInIde!
        std::unordered_map<std::string, workspace::PackageFileGrant> EffectiveFileAccess;
        if (AllowComptimeIoInIde)
        {
            EffectiveFileAccess = ActiveGraph->BuildFileAccess;
        }
        else
        {
            for (const auto& [Pkg, Grant] : ActiveGraph->BuildFileAccess)
            {
                static_cast<void>(Grant);
                EffectiveFileAccess.emplace(Pkg, workspace::PackageFileGrant{false, false});
            }
        }

        std::unordered_map<std::uint32_t, std::shared_ptr<const workspace::CheckedPackage>> CheckedByNode;
        bool AnyCancelled = ActiveCancel.isCancelled();

        for (const std::uint32_t NodeIdx : ActiveGraph->TopologicalOrder)
        {
            if (ActiveCancel.isCancelled())
            {
                AnyCancelled = true;
                break;
            }
            const workspace::PackageNode& Node = ActiveGraph->Nodes[NodeIdx];
            if (Node.isPrebuilt())
            {
                continue;
            }

            // Reuse immutable CheckedPackage snapshot if unaffected by DirtyPaths!
            if (PrevSnapshot != nullptr && !AffectedPackages.contains(Node.Manifest.Name))
            {
                if (const auto PrevIt = PrevSnapshot->PackagesByName.find(Node.Manifest.Name); PrevIt != PrevSnapshot->PackagesByName.end())
                {
                    AnalyzedPackageEntry Reused = PrevIt->second;
                    for (const std::string& CanPath : Reused.OwnedCanonicalPaths)
                    {
                        if (const auto DocIt = PrevSnapshot->Documents.find(CanPath); DocIt != PrevSnapshot->Documents.end())
                        {
                            NextData->Documents[CanPath] = DocIt->second;
                        }
                        if (const auto InfoIt = PrevSnapshot->FileInfo.find(CanPath); InfoIt != PrevSnapshot->FileInfo.end())
                        {
                            NextData->FileInfo[CanPath] = InfoIt->second;
                        }
                        NextData->PathToPackage[CanPath] = Node.Manifest.Name;
                    }
                    collectDiagnosticsIntoMap(Reused, NextData->DiagnosticsByPath, NextData->DiagSourcesByPath);
                    if (Reused.Outcome.Snapshot != nullptr)
                    {
                        CheckedByNode[NodeIdx] = Reused.Outcome.Snapshot;
                    }
                    NextData->PackageOrder.push_back(Node.Manifest.Name);
                    NextData->PackagesByName.emplace(Node.Manifest.Name, std::move(Reused));
                    continue;
                }
            }

            AnalyzedPackageEntry Entry;
            Entry.NodeIndex = NodeIdx;
            Entry.PackageName = Node.Manifest.Name;
            Entry.PackageRootDir = Node.Manifest.RootDir;
            auto Prepared = workspace::makeCheckRequest(*ActiveGraph, Node, EnvOptions, CheckedByNode, Node.Manifest.Kind == driver::CrateType::Bin, ActiveGraph->Sysroot);
            if (!Prepared)
            {
                Entry.Outcome.Diagnostics.push_back(std::move(Prepared.error()));
                collectDiagnosticsIntoMap(Entry, NextData->DiagnosticsByPath, NextData->DiagSourcesByPath);
                NextData->PackagesByName.emplace(Node.Manifest.Name, std::move(Entry));
                continue;
            }
            auto& Req = *Prepared;
            const auto& PreprocOpts = *Req.Preprocessor;
            Req.Node.IsUnitTestBuild |= ForceUnitTestBuild && TestTarget.has_value() && Node.Manifest.Name == TestTarget->OwnerPackageName;
            Req.Node.ComptimeFileRequest = AllowComptimeIoInIde ? Node.Manifest.ComptimeFileRequest : workspace::PackageFileGrant{false, false};
            Req.BuildFileAccess = EffectiveFileAccess;
            Req.ValidatedLints = ValidatedLints;
            Req.Cancel = ActiveCancel;
            for (auto& Src : Req.Node.SourceFiles)
            {
                const auto CanPath = VirtualFileSystem::normalizePath(toSlashUtf8(Src.PhysicalPath));
                Entry.OwnedCanonicalPaths.push_back(CanPath);
                if (auto Cap = Vfs.capture(CanPath); Cap && Cap->Utf8Text)
                {
                    Src.InMemoryContent = *Cap->Utf8Text;
                    NextData->Documents[CanPath] = *Cap;
                }
            }

            for (const std::string& CanPath : Entry.OwnedCanonicalPaths)
            {
                NextData->PathToPackage[CanPath] = Node.Manifest.Name;
                if (const auto DocIt = NextData->Documents.find(CanPath); DocIt != NextData->Documents.end())
                {
                    NextData->FileInfo[CanPath] = analyzeFileLexicalAndPreproc(CanPath, Node.Manifest.Name, DocIt->second, PreprocOpts);
                }
            }

            Entry.OwnedTarget = ActiveGraph->EffectiveTarget.Target;
            checkForAnalysis(Entry, Req);
            if (Entry.Outcome.Cancelled || ActiveCancel.isCancelled())
            {
                AnyCancelled = true;
                break;
            }
            Entry.CheckRequest = std::move(Req);
            Entry.CheckRequest.Target = nullptr;
            Entry.CheckRequest.Cancel = {};
            collectResourceObservations(Vfs, Entry);
            collectDiagnosticsIntoMap(Entry, NextData->DiagnosticsByPath, NextData->DiagSourcesByPath);
            if (Entry.Outcome.Snapshot != nullptr)
            {
                CheckedByNode[NodeIdx] = Entry.Outcome.Snapshot;
            }

            NextData->PackageOrder.push_back(Node.Manifest.Name);
            NextData->PackagesByName.emplace(Node.Manifest.Name, std::move(Entry));
        }

        // For Integration / CompileFailUi TestAnalysisTarget, also check the selected test case files against the test graph closure!
        if (!AnyCancelled && !ActiveCancel.isCancelled() && TestTarget.has_value() && ActiveTestSpec != nullptr && (TestTarget->Kind == workspace::TestGraphKind::Integration || TestTarget->Kind == workspace::TestGraphKind::CompileFailUi))
        {
            if (const auto OwnerSubIdx = ActiveGraph->findNode(TestTarget->OwnerPackageName); OwnerSubIdx.has_value())
            {
                const auto& OwnerNode = ActiveGraph->Nodes[*OwnerSubIdx];
                auto OwnerBaseReq = workspace::makeCheckRequest(*ActiveGraph, OwnerNode, EnvOptions, CheckedByNode, false, ActiveGraph->Sysroot);
                if (OwnerBaseReq.has_value())
                {
                    const auto AttachTestDeps = [&](workspace::PackageCheckRequest& TestReq)
                    {
                        TestReq.Target = &ActiveGraph->EffectiveTarget.Target;
                        TestReq.NormalizedTriple = ActiveGraph->EffectiveTarget.NormalizedTriple;
                        TestReq.Preprocessor = OwnerBaseReq->Preprocessor;
                        TestReq.SemaLimits = OwnerBaseReq->SemaLimits;
                        TestReq.LintOverrides = OwnerBaseReq->LintOverrides;
                        TestReq.BuildFileAccess = EffectiveFileAccess;
                        TestReq.ValidatedLints = ValidatedLints;
                        TestReq.Cancel = ActiveCancel;
                        TestReq.ExternalMetadataDeps = OwnerBaseReq->ExternalMetadataDeps;
                        TestReq.DependencyResourceRoots = OwnerBaseReq->DependencyResourceRoots;
                        TestReq.DirectDependencyNames.push_back(OwnerNode.Manifest.Name);
                        if (const auto CIt = CheckedByNode.find(*OwnerSubIdx); CIt != CheckedByNode.end() && CIt->second != nullptr)
                        {
                            TestReq.PinnedDependencies.push_back(CIt->second);
                        }
                        for (const std::uint32_t ExtraDep : ActiveTestSpec->DirectDepIndices)
                        {
                            const auto& DepNode = ActiveGraph->Nodes[ExtraDep];
                            TestReq.DirectDependencyNames.push_back(DepNode.Manifest.Name);
                            if (const auto CIt = CheckedByNode.find(ExtraDep); CIt != CheckedByNode.end() && CIt->second != nullptr)
                            {
                                TestReq.PinnedDependencies.push_back(CIt->second);
                            }
                        }
                    };

                    if (TestTarget->Kind == workspace::TestGraphKind::Integration)
                    {
                        for (std::size_t Idx = 0U; Idx < OwnerNode.IntegrationSourceFiles.size(); ++Idx)
                        {
                            if (ActiveCancel.isCancelled())
                            {
                                AnyCancelled = true;
                                break;
                            }
                            const std::string CanPath = VirtualFileSystem::normalizePath(OwnerNode.IntegrationSourceFiles[Idx]);
                            const std::string CaseStem = core::validatedPath(CanPath).stem().string();
                            if (!TestTarget->CaseName.empty() && TestTarget->CaseName != CaseStem && CanPath.find(TestTarget->CaseName) == std::string::npos)
                            {
                                continue;
                            }
                            const std::string SynthPkg = "__ide_integ_" + std::to_string(Idx) + "_" + CaseStem;
                            workspace::PackageCheckRequest TestReq;
                            TestReq.Node.NodeIndex = static_cast<std::uint32_t>(ActiveGraph->Nodes.size() + Idx);
                            TestReq.Node.PackageName = SynthPkg;
                            TestReq.Node.PackageSemVer = "0.0.0";
                            TestReq.Node.PackageRootDir = core::validatedPath(CanPath).parent_path();
                            TestReq.Node.BootstrapMode = OwnerNode.BootstrapMode;
                            TestReq.Node.IsExecutableRoot = true;
                            workspace::PackageSourceFile Src;
                            Src.PhysicalPath = core::validatedPath(CanPath);
                            Src.CanonicalModulePath = SynthPkg;
                            Src.IsDirectoryMod = true;
                            if (auto Cap = Vfs.capture(CanPath); Cap && Cap->Utf8Text)
                            {
                                Src.InMemoryContent = *Cap->Utf8Text;
                                NextData->Documents[CanPath] = *Cap;
                            }
                            TestReq.Node.SourceFiles.push_back(std::move(Src));
                            AttachTestDeps(TestReq);

                            AnalyzedPackageEntry TestEntry;
                            TestEntry.NodeIndex = TestReq.Node.NodeIndex;
                            TestEntry.PackageName = SynthPkg;
                            TestEntry.PackageRootDir = toSlashUtf8(TestReq.Node.PackageRootDir);
                            TestEntry.OwnedTarget = ActiveGraph->EffectiveTarget.Target;
                            TestEntry.OwnedCanonicalPaths.push_back(CanPath);
                            NextData->PathToPackage[CanPath] = SynthPkg;
                            if (const auto DocIt = NextData->Documents.find(CanPath); DocIt != NextData->Documents.end())
                            {
                                NextData->FileInfo[CanPath] = analyzeFileLexicalAndPreproc(CanPath, SynthPkg, DocIt->second, *TestReq.Preprocessor);
                            }
                            checkForAnalysis(TestEntry, TestReq);
                            if (TestEntry.Outcome.Cancelled || ActiveCancel.isCancelled())
                            {
                                AnyCancelled = true;
                                break;
                            }
                            TestEntry.CheckRequest = std::move(TestReq);
                            TestEntry.CheckRequest.Target = nullptr;
                            TestEntry.CheckRequest.Cancel = {};
                            collectResourceObservations(Vfs, TestEntry);
                            collectDiagnosticsIntoMap(TestEntry, NextData->DiagnosticsByPath, NextData->DiagSourcesByPath);
                            NextData->PackageOrder.push_back(SynthPkg);
                            NextData->PackagesByName.emplace(SynthPkg, std::move(TestEntry));
                        }
                    }
                    else if (TestTarget->Kind == workspace::TestGraphKind::CompileFailUi)
                    {
                        for (std::size_t Idx = 0U; Idx < OwnerNode.UiGroups.size(); ++Idx)
                        {
                            if (ActiveCancel.isCancelled())
                            {
                                AnyCancelled = true;
                                break;
                            }
                            const auto& Group = OwnerNode.UiGroups[Idx];
                            if (!TestTarget->CaseName.empty() && TestTarget->CaseName != Group.PackageName)
                            {
                                continue;
                            }
                            workspace::PackageCheckRequest TestReq;
                            TestReq.Node.NodeIndex = static_cast<std::uint32_t>(ActiveGraph->Nodes.size() + Idx);
                            TestReq.Node.PackageName = Group.PackageName;
                            TestReq.Node.PackageSemVer = "0.0.0";
                            TestReq.Node.PackageRootDir = core::validatedPath(Group.RootDir);
                            TestReq.Node.BootstrapMode = OwnerNode.BootstrapMode;
                            TestReq.Node.IsExecutableRoot = false;
                            AnalyzedPackageEntry TestEntry;
                            TestEntry.NodeIndex = TestReq.Node.NodeIndex;
                            TestEntry.PackageName = Group.PackageName;
                            TestEntry.PackageRootDir = Group.RootDir;
                            TestEntry.OwnedTarget = ActiveGraph->EffectiveTarget.Target;
                            for (const std::string& RawSrc : Group.SourceFiles)
                            {
                                const std::string CanPath = VirtualFileSystem::normalizePath(RawSrc);
                                TestEntry.OwnedCanonicalPaths.push_back(CanPath);
                                workspace::PackageSourceFile Src;
                                Src.PhysicalPath = core::validatedPath(CanPath);
                                Src.CanonicalModulePath = Group.SourceFiles.size() == 1U ? Group.PackageName : deriveCanonicalModulePath(Group.PackageName, TestReq.Node.PackageRootDir, Src.PhysicalPath, &Src.IsDirectoryMod);
                                if (auto Cap = Vfs.capture(CanPath); Cap && Cap->Utf8Text)
                                {
                                    Src.InMemoryContent = *Cap->Utf8Text;
                                    NextData->Documents[CanPath] = *Cap;
                                }
                                TestReq.Node.SourceFiles.push_back(std::move(Src));
                            }
                            AttachTestDeps(TestReq);
                            for (const std::string& CanPath : TestEntry.OwnedCanonicalPaths)
                            {
                                NextData->PathToPackage[CanPath] = Group.PackageName;
                                if (const auto DocIt = NextData->Documents.find(CanPath); DocIt != NextData->Documents.end())
                                {
                                    NextData->FileInfo[CanPath] = analyzeFileLexicalAndPreproc(CanPath, Group.PackageName, DocIt->second, *TestReq.Preprocessor);
                                }
                            }
                            checkForAnalysis(TestEntry, TestReq);
                            if (TestEntry.Outcome.Cancelled || ActiveCancel.isCancelled())
                            {
                                AnyCancelled = true;
                                break;
                            }
                            TestEntry.CheckRequest = std::move(TestReq);
                            TestEntry.CheckRequest.Target = nullptr;
                            TestEntry.CheckRequest.Cancel = {};
                            collectResourceObservations(Vfs, TestEntry);
                            collectDiagnosticsIntoMap(TestEntry, NextData->DiagnosticsByPath, NextData->DiagSourcesByPath);
                            NextData->PackageOrder.push_back(Group.PackageName);
                            NextData->PackagesByName.emplace(Group.PackageName, std::move(TestEntry));
                        }
                    }
                }
            }
        }

        if (!AnyCancelled && !ActiveCancel.isCancelled())
        {
            NextData->CapturedVfsRevision = Vfs.globalRevision();
            commitSnapshot(std::move(NextData));
        }
    }

    AnalysisHost::AnalysisHost(VirtualFileSystem& Vfs)
        : Vfs(Vfs),
          State(std::make_unique<HostState>())
    {
    }

    AnalysisHost::~AnalysisHost() = default;

    void AnalysisHost::configureWorkspace(workspace::WorkspaceGraph Graph, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde, std::optional<TestAnalysisTarget> TestTarget)
    {
        std::lock_guard<std::mutex> BuildLock(State->BuildMutex);
        {
            std::lock_guard<std::mutex> SnapLock(State->SnapshotMutex);
            State->InFlightCancel->cancel();
            State->InFlightCancel = std::make_shared<core::CancellationSource>();
            State->LatestSnapshot.reset();
        }
        State->IsConfigured = true;
        State->IsWorkspaceMode = true;
        State->AllowComptimeIoInIde = AllowComptimeIoInIde;
        State->WorkspaceGraphValue = std::move(Graph);
        State->StandaloneCanonicalPaths.clear();
        State->EnvOptions = std::move(EnvOptions);
        State->TestTarget = std::move(TestTarget);
        State->rebuildSnapshotLocked(Vfs, nullptr);
    }

    void AnalysisHost::configureStandalone(std::string CanonicalPath, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde)
    {
        std::lock_guard<std::mutex> BuildLock(State->BuildMutex);
        {
            std::lock_guard<std::mutex> SnapLock(State->SnapshotMutex);
            State->InFlightCancel->cancel();
            State->InFlightCancel = std::make_shared<core::CancellationSource>();
            State->LatestSnapshot.reset();
        }
        State->IsConfigured = true;
        State->IsWorkspaceMode = false;
        State->AllowComptimeIoInIde = AllowComptimeIoInIde;
        State->WorkspaceGraphValue.reset();
        State->StandaloneCanonicalPaths = {VirtualFileSystem::normalizePath(CanonicalPath)};
        State->EnvOptions = std::move(EnvOptions);
        State->TestTarget.reset();
        State->rebuildSnapshotLocked(Vfs, nullptr);
    }

    void AnalysisHost::openStandaloneFile(std::string CanonicalPath, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde)
    {
        std::lock_guard<std::mutex> BuildLock(State->BuildMutex);
        {
            std::lock_guard<std::mutex> SnapLock(State->SnapshotMutex);
            State->InFlightCancel->cancel();
            State->InFlightCancel = std::make_shared<core::CancellationSource>();
        }
        const std::string Norm = VirtualFileSystem::normalizePath(CanonicalPath);
        if (!State->IsConfigured || State->IsWorkspaceMode)
        {
            {
                std::lock_guard<std::mutex> SnapLock(State->SnapshotMutex);
                State->LatestSnapshot.reset();
            }
            State->IsConfigured = true;
            State->IsWorkspaceMode = false;
            State->AllowComptimeIoInIde = AllowComptimeIoInIde;
            State->WorkspaceGraphValue.reset();
            State->StandaloneCanonicalPaths = {Norm};
            State->EnvOptions = std::move(EnvOptions);
            State->TestTarget.reset();
            State->rebuildSnapshotLocked(Vfs, nullptr);
            return;
        }
        if (!std::ranges::contains(State->StandaloneCanonicalPaths, Norm))
        {
            State->StandaloneCanonicalPaths.push_back(Norm);
        }
        const std::unordered_set<std::string> Dirty{Norm};
        State->rebuildSnapshotLocked(Vfs, &Dirty);
    }

    void AnalysisHost::closeStandaloneFile(std::string_view CanonicalPath)
    {
        std::lock_guard<std::mutex> BuildLock(State->BuildMutex);
        if (!State->IsConfigured || State->IsWorkspaceMode)
        {
            return;
        }
        const std::string Norm = VirtualFileSystem::normalizePath(CanonicalPath);
        if (std::erase(State->StandaloneCanonicalPaths, Norm) == 0U)
        {
            return;
        }
        {
            std::lock_guard<std::mutex> SnapLock(State->SnapshotMutex);
            State->InFlightCancel->cancel();
            State->InFlightCancel = std::make_shared<core::CancellationSource>();
        }
        const std::unordered_set<std::string> Dirty{Norm};
        State->rebuildSnapshotLocked(Vfs, &Dirty);
    }

    void AnalysisHost::setExtraCodeActionProvider(ExtraCodeActionProvider Provider)
    {
        std::lock_guard<std::mutex> BuildLock(State->BuildMutex);
        State->CodeActionExt = std::move(Provider);
        if (State->IsConfigured)
        {
            State->rebuildSnapshotLocked(Vfs, nullptr);
        }
    }

    void AnalysisHost::setValidatedLints(std::shared_ptr<const sema::LintRegistry> Lints)
    {
        std::lock_guard<std::mutex> BuildLock(State->BuildMutex);
        State->ValidatedLints = std::move(Lints);
        if (State->IsConfigured)
        {
            State->rebuildSnapshotLocked(Vfs, nullptr);
        }
    }

    void AnalysisHost::applyFileChanges(std::span<const std::string> ChangedCanonicalPaths)
    {
        std::lock_guard<std::mutex> BuildLock(State->BuildMutex);
        {
            std::lock_guard<std::mutex> SnapLock(State->SnapshotMutex);
            State->InFlightCancel->cancel();
            State->InFlightCancel = std::make_shared<core::CancellationSource>();
        }
        if (!State->IsConfigured)
        {
            return;
        }
        std::unordered_set<std::string> Dirty;
        for (const std::string& P : ChangedCanonicalPaths)
        {
            Dirty.insert(VirtualFileSystem::normalizePath(P));
        }
        State->rebuildSnapshotLocked(Vfs, Dirty.empty() ? nullptr : &Dirty);
    }

    void AnalysisHost::cancelInFlightQueries() noexcept
    {
        std::lock_guard<std::mutex> SnapLock(State->SnapshotMutex);
        if (State->InFlightCancel != nullptr)
        {
            State->InFlightCancel->cancel();
        }
        State->CurrentGeneration.fetch_add(1U, std::memory_order_acq_rel);
    }

    AnalysisSnapshot AnalysisHost::snapshot() const
    {
        std::lock_guard<std::mutex> SnapLock(State->SnapshotMutex);
        AnalysisSnapshot Snap;
        Snap.Data = State->LatestSnapshot;
        return Snap;
    }

    bool AnalysisHost::isCurrent(const AnalysisSnapshot& Snapshot) const
    {
        std::shared_ptr<const AnalysisSnapshot::SnapshotData> Data;
        {
            std::lock_guard<std::mutex> SnapLock(State->SnapshotMutex);
            if (Snapshot.Data == nullptr || State->LatestSnapshot == nullptr || Snapshot.Data->Generation != State->LatestSnapshot->Generation || Snapshot.Data->Generation != State->CurrentGeneration.load(std::memory_order_acquire))
            {
                return false;
            }
            Data = Snapshot.Data;
        }
        if (Data->CapturedVfsRevision != Vfs.globalRevision())
        {
            return false;
        }
        for (const auto& [Path, DocSnap] : Data->Documents)
        {
            const auto CurRev = Vfs.currentFileRevision(Path);
            if (DocSnap.FileRevision != 0U)
            {
                if (!CurRev.has_value() || *CurRev != DocSnap.FileRevision)
                {
                    return false;
                }
            }
            else if (CurRev.has_value())
            {
                return false;
            }
        }
        for (const auto& [PkgName, Entry] : Data->PackagesByName)
        {
            static_cast<void>(PkgName);
            for (const auto& Obs : Entry.ResourceObservations)
            {
                if (hasResourceChangedOnDisk(Obs))
                {
                    return false;
                }
            }
        }
        return true;
    }
} // namespace ink::toolchain::ide
