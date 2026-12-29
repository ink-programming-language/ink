#include "ink/toolchain/ide/analysis_host.h"

#include "ide_internal.h"

#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/module_names.h"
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

        fs::path toFsPath(std::string_view Path)
        {
            if (auto Parsed = core::pathFromUtf8(Path))
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Path));
        }

        std::string toUtf8Path(const fs::path& Path)
        {
            const auto U8 = Path.u8string();
            std::string Text(reinterpret_cast<const char*>(U8.data()), U8.size());
            std::replace(Text.begin(), Text.end(), '\\', '/');
            return Text;
        }

        frontend::preprocessor::PreprocessorStandardOptions buildPreprocOptions(const workspace::PackageNode& Node, const workspace::WorkspaceGraph& Graph)
        {
            frontend::preprocessor::PreprocessorStandardOptions Opts;
            Opts.Target = Graph.EffectiveTarget.Target;
            Opts.Mode = (Graph.EffectiveProfile.BuildModeValue == driver::DriverBuildMode::Release) ? frontend::preprocessor::BuildMode::Release : frontend::preprocessor::BuildMode::Debug;
            Opts.InkVersion = core::DefaultInkVersion;
            for (const auto& [K, V] : Node.FeatureInputs)
            {
                Opts.FeatureEntries.emplace_back(K, V);
            }
            std::sort(Opts.FeatureEntries.begin(), Opts.FeatureEntries.end());
            for (const auto& [K, V] : Node.EffectiveConfig)
            {
                if (const auto* B = std::get_if<bool>(&V))
                {
                    Opts.ConfigEntries.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*B});
                }
                else if (const auto* I = std::get_if<std::int64_t>(&V))
                {
                    Opts.ConfigEntries.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*I});
                }
                else if (const auto* S = std::get_if<std::string>(&V))
                {
                    Opts.ConfigEntries.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*S});
                }
            }
            std::sort(Opts.ConfigEntries.begin(), Opts.ConfigEntries.end(), [](const auto& A, const auto& B)
                      {
                          return A.first < B.first;
                      });
            return Opts;
        }

        std::vector<workspace::PackageSourceFile> buildPackageSourceFiles(const workspace::PackageNode& Node, const VirtualFileSystem& Vfs, std::unordered_map<std::string, DocumentSnapshot>& OutDocs, std::vector<std::string>& OutCanonicalPaths)
        {
            std::vector<workspace::PackageSourceFile> Out;
            const fs::path SrcRoot = (Node.Manifest.SourceRootRelPath == ".") ? toFsPath(Node.Manifest.RootDir) : (toFsPath(Node.Manifest.RootDir) / toFsPath(Node.Manifest.SourceRootRelPath));
            for (const std::string& File : Node.SourceFiles)
            {
                workspace::PackageSourceFile Entry;
                Entry.PhysicalPath = toFsPath(File);
                const std::string CanPath = VirtualFileSystem::normalizePath(File);
                OutCanonicalPaths.push_back(CanPath);

                std::error_code RelEc;
                const fs::path Rel = fs::relative(Entry.PhysicalPath, SrcRoot, RelEc);
                const fs::path EffectiveRel = RelEc ? Entry.PhysicalPath.lexically_relative(SrcRoot) : Rel;
                const std::string FileName = toUtf8Path(EffectiveRel.filename());
                Entry.IsDirectoryMod = (FileName == core::DirectoryModuleFile);
                std::string ModPath = Node.Manifest.Name;
                fs::path CompBase = EffectiveRel.parent_path();
                if (!Entry.IsDirectoryMod)
                {
                    CompBase /= EffectiveRel.stem();
                }
                for (const auto& Part : CompBase)
                {
                    const std::string Seg = toUtf8Path(Part);
                    if (!Seg.empty() && Seg != ".")
                    {
                        ModPath.push_back('.');
                        ModPath.append(Seg);
                    }
                }
                Entry.CanonicalModulePath = std::move(ModPath);

                if (auto Cap = Vfs.capture(CanPath); Cap.has_value() && Cap->Utf8Text != nullptr)
                {
                    Entry.InMemoryContent = *Cap->Utf8Text;
                    OutDocs[CanPath] = *Cap;
                }
                Out.push_back(std::move(Entry));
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
            mutable std::mutex Mutex;
            std::atomic<std::uint64_t> CurrentGeneration{0U};
            std::shared_ptr<core::CancellationSource> InFlightCancel = std::make_shared<core::CancellationSource>();

            bool IsConfigured = false;
            bool IsWorkspaceMode = false;
            bool AllowComptimeIoInIde = false;
            std::optional<workspace::WorkspaceGraph> WorkspaceGraphValue;
            std::string StandaloneCanonicalPath;
            workspace::BuildPlanOptions EnvOptions;
            std::optional<TestAnalysisTarget> TestTarget;
            ExtraCodeActionProvider CodeActionExt;
            std::shared_ptr<const sema::LintRegistry> ValidatedLints;

            std::shared_ptr<const AnalysisSnapshot::SnapshotData> LatestSnapshot;

            void rebuildSnapshotLocked(VirtualFileSystem& Vfs, const std::unordered_set<std::string>* DirtyPaths);
    };

    void AnalysisHost::HostState::rebuildSnapshotLocked(VirtualFileSystem& Vfs, const std::unordered_set<std::string>* DirtyPaths)
    {
        auto NextData = std::make_shared<AnalysisSnapshot::SnapshotData>();
        NextData->Generation = CurrentGeneration.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        NextData->IsWorkspaceMode = IsWorkspaceMode;
        NextData->AllowComptimeIoInIde = AllowComptimeIoInIde;
        NextData->WorkspaceGraphCopy = WorkspaceGraphValue;
        NextData->EnvOptions = EnvOptions;
        NextData->TestTarget = TestTarget;
        NextData->CodeActionExt = CodeActionExt;

        const auto ActiveCancel = InFlightCancel != nullptr ? InFlightCancel->token() : core::CancellationToken{};

        if (!IsWorkspaceMode)
        {
            // Standalone single-file mode.
            const std::string CanPath = VirtualFileSystem::normalizePath(StandaloneCanonicalPath);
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

            const fs::path FileFs = toFsPath(CanPath);
            const std::string PkgName = FileFs.stem().empty() ? std::string("main") : toUtf8Path(FileFs.stem());
            const fs::path RootDir = FileFs.has_parent_path() ? FileFs.parent_path() : fs::current_path();

            target::TargetContext Target = target::TargetContext::native();
            std::string Triple = driver::TargetSpecResolver::hostDefaultTriple();
            if (auto ResolvedTgt = driver::TargetSpecResolver::resolve(EnvOptions.TargetSpec); ResolvedTgt.has_value())
            {
                Target = ResolvedTgt->Target;
                Triple = ResolvedTgt->NormalizedTriple;
            }

            frontend::preprocessor::PreprocessorStandardOptions PreprocOpts;
            PreprocOpts.Target = Target;
            PreprocOpts.Mode = frontend::preprocessor::BuildMode::Debug;
            PreprocOpts.InkVersion = core::DefaultInkVersion;

            NextData->FileInfo[CanPath] = analyzeFileLexicalAndPreproc(CanPath, PkgName, Doc, PreprocOpts);

            workspace::PackageCheckRequest Req;
            Req.Node.NodeIndex = 0U;
            Req.Node.PackageName = PkgName;
            Req.Node.PackageSemVer = "0.0.0";
            Req.Node.PackageRootDir = RootDir;
            Req.Node.BootstrapMode = driver::DriverBootstrapMode::Normal;
            Req.Node.IsExecutableRoot = false;
            Req.Node.PackageResourceRoots.emplace(PkgName, toUtf8Path(RootDir));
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
            Req.ValidatedLints = ValidatedLints;
            Req.Cancel = ActiveCancel;

            // Attach sysroot stdlib packages if available.
            driver::SysrootLocateOptions SysReq;
            if (!EnvOptions.ExplicitSysroot.empty())
            {
                SysReq.ExplicitSysroot = toFsPath(EnvOptions.ExplicitSysroot);
            }
            SysReq.EnvInkSysroot = EnvOptions.EnvInkSysroot;
            SysReq.ExecutablePath = EnvOptions.ExecutablePath;
            SysReq.NormalizedTriple = Triple;
            if (auto Sys = driver::SysrootLocator::locate(SysReq); Sys.has_value() && Sys->Exists)
            {
                if (Sys->BuiltinInkMetaPath.has_value())
                {
                    Req.ExternalMetadataDeps.push_back({std::string(core::BuiltinModulePath), toUtf8Path(*Sys->BuiltinInkMetaPath), true, std::nullopt});
                }
                if (Sys->CoreInkMetaPath.has_value())
                {
                    Req.ExternalMetadataDeps.push_back({std::string(core::CoreModulePath), toUtf8Path(*Sys->CoreInkMetaPath), true, std::nullopt});
                }
                for (const auto& [StdName, StdPath] : Sys->StdPackages)
                {
                    if (StdName != core::BuiltinModulePath && StdName != core::CoreModulePath)
                    {
                        Req.ExternalMetadataDeps.push_back({StdName, toUtf8Path(StdPath), false, std::nullopt});
                    }
                }
            }
            else
            {
                Req.Node.BootstrapMode = driver::DriverBootstrapMode::BuildingBuiltin;
            }

            AnalyzedPackageEntry Entry;
            Entry.NodeIndex = 0U;
            Entry.PackageName = PkgName;
            Entry.PackageRootDir = toUtf8Path(RootDir);
            Entry.OwnedTarget = Target;
            Entry.OwnedCanonicalPaths.push_back(CanPath);
            Entry.CheckRequest = Req;
            Entry.CheckRequest.Target = &Entry.OwnedTarget;
            Entry.Outcome = workspace::WorkspaceChecker::checkPackage(Entry.CheckRequest);
            collectResourceObservations(Vfs, Entry);
            collectDiagnosticsIntoMap(Entry, NextData->DiagnosticsByPath, NextData->DiagSourcesByPath);

            NextData->PathToPackage[CanPath] = PkgName;
            NextData->PackageOrder.push_back(PkgName);
            NextData->PackagesByName.emplace(PkgName, std::move(Entry));
            LatestSnapshot = std::move(NextData);
            return;
        }

        // Workspace mode: pick base graph or active TestAnalysisTarget sub-graph.
        const workspace::WorkspaceGraph* ActiveGraph = &*WorkspaceGraphValue;
        bool ForceUnitTestBuild = false;
        if (TestTarget.has_value())
        {
            if (const auto* Spec = WorkspaceGraphValue->findTestGraph(TestTarget->OwnerPackageName, TestTarget->Kind); Spec != nullptr && Spec->Graph != nullptr)
            {
                ActiveGraph = Spec->Graph.get();
            }
            ForceUnitTestBuild = (TestTarget->Kind == workspace::TestGraphKind::Unit);
        }

        // Compute affected package set for incremental invalidation when PreviousSnapshot exists and DirtyPaths is non-null.
        std::unordered_set<std::string> AffectedPackages;
        if (LatestSnapshot == nullptr || DirtyPaths == nullptr)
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
                if (const auto It = LatestSnapshot->PathToPackage.find(Dirty); It != LatestSnapshot->PathToPackage.end())
                {
                    AffectedPackages.insert(It->second);
                }
                for (const auto& [PkgName, PrevEntry] : LatestSnapshot->PackagesByName)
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

        for (const std::uint32_t NodeIdx : ActiveGraph->TopologicalOrder)
        {
            const workspace::PackageNode& Node = ActiveGraph->Nodes[NodeIdx];
            if (Node.isPrebuilt())
            {
                continue;
            }

            // Reuse immutable CheckedPackage snapshot if unaffected by DirtyPaths!
            if (LatestSnapshot != nullptr && !AffectedPackages.contains(Node.Manifest.Name))
            {
                if (const auto PrevIt = LatestSnapshot->PackagesByName.find(Node.Manifest.Name); PrevIt != LatestSnapshot->PackagesByName.end())
                {
                    AnalyzedPackageEntry Reused = PrevIt->second;
                    for (const std::string& CanPath : Reused.OwnedCanonicalPaths)
                    {
                        if (const auto DocIt = LatestSnapshot->Documents.find(CanPath); DocIt != LatestSnapshot->Documents.end())
                        {
                            NextData->Documents[CanPath] = DocIt->second;
                        }
                        if (const auto InfoIt = LatestSnapshot->FileInfo.find(CanPath); InfoIt != LatestSnapshot->FileInfo.end())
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

            const auto PreprocOpts = buildPreprocOptions(Node, *ActiveGraph);
            AnalyzedPackageEntry Entry;
            Entry.NodeIndex = NodeIdx;
            Entry.PackageName = Node.Manifest.Name;
            Entry.PackageRootDir = Node.Manifest.RootDir;

            workspace::PackageCheckRequest Req;
            Req.Node.NodeIndex = NodeIdx;
            Req.Node.PackageName = Node.Manifest.Name;
            Req.Node.PackageSemVer = Node.Manifest.Version.toString();
            Req.Node.PackageRootDir = toFsPath(Node.Manifest.RootDir);
            Req.Node.BootstrapMode = Node.BootstrapMode;
            const bool HasSysrootBuiltin = ActiveGraph->Sysroot.has_value() && ActiveGraph->Sysroot->BuiltinInkMetaPath.has_value();
            if (!HasSysrootBuiltin && !ActiveGraph->findNode(core::BuiltinModulePath).has_value() && (Req.Node.BootstrapMode == driver::DriverBootstrapMode::NoCore || Req.Node.BootstrapMode == driver::DriverBootstrapMode::Normal))
            {
                Req.Node.BootstrapMode = driver::DriverBootstrapMode::BuildingBuiltin;
            }
            Req.Node.IsExecutableRoot = false;
            Req.Node.IsUnitTestBuild = Node.IsUnitTestBuild || (ForceUnitTestBuild && TestTarget.has_value() && Node.Manifest.Name == TestTarget->OwnerPackageName);
            Req.Node.DirectDepIndices = Node.DirectDepIndices;
            Req.Node.ComptimeFileRequest = AllowComptimeIoInIde ? Node.Manifest.ComptimeFileRequest : workspace::PackageFileGrant{false, false};
            Req.Node.PackageResourceRoots.emplace(Node.Manifest.Name, Node.Manifest.RootDir);
            Req.Node.SourceFiles = buildPackageSourceFiles(Node, Vfs, NextData->Documents, Entry.OwnedCanonicalPaths);
            Req.Target = &ActiveGraph->EffectiveTarget.Target;
            Req.NormalizedTriple = ActiveGraph->EffectiveTarget.NormalizedTriple;
            Req.Preprocessor = PreprocOpts;
            Req.BuildFileAccess = EffectiveFileAccess;
            Req.ValidatedLints = ValidatedLints;
            Req.Cancel = ActiveCancel;

            for (const std::string& CanPath : Entry.OwnedCanonicalPaths)
            {
                NextData->PathToPackage[CanPath] = Node.Manifest.Name;
                if (const auto DocIt = NextData->Documents.find(CanPath); DocIt != NextData->Documents.end())
                {
                    NextData->FileInfo[CanPath] = analyzeFileLexicalAndPreproc(CanPath, Node.Manifest.Name, DocIt->second, PreprocOpts);
                }
            }

            const std::vector<std::uint32_t> Closure = ActiveGraph->transitiveClosure(NodeIdx);
            const std::unordered_set<std::uint32_t> DirectSet(Node.DirectDepIndices.begin(), Node.DirectDepIndices.end());
            for (const std::uint32_t DepIdx : Closure)
            {
                const auto& DepNode = ActiveGraph->Nodes[DepIdx];
                const bool IsDir = DirectSet.contains(DepIdx);
                if (IsDir)
                {
                    Req.DirectDependencyNames.push_back(DepNode.Manifest.Name);
                }
                if (DepNode.ExplicitResourceRoot.has_value())
                {
                    Req.DependencyResourceRoots.emplace(DepNode.Manifest.Name, *DepNode.ExplicitResourceRoot);
                }
                else if (!DepNode.isPrebuilt())
                {
                    Req.DependencyResourceRoots.emplace(DepNode.Manifest.Name, DepNode.Manifest.RootDir);
                }
                if (DepNode.isPrebuilt() && DepNode.PrebuiltInkMetaPath.has_value())
                {
                    Req.ExternalMetadataDeps.push_back({DepNode.Manifest.Name, *DepNode.PrebuiltInkMetaPath, IsDir, DepNode.PrebuiltBuildUuid});
                }
                else if (IsDir)
                {
                    if (const auto CIt = CheckedByNode.find(DepIdx); CIt != CheckedByNode.end())
                    {
                        Req.PinnedDependencies.push_back(CIt->second);
                    }
                }
            }

            if (ActiveGraph->Sysroot.has_value())
            {
                const auto& Sys = *ActiveGraph->Sysroot;
                if ((Node.BootstrapMode == driver::DriverBootstrapMode::Normal || Node.BootstrapMode == driver::DriverBootstrapMode::NoCore) && !ActiveGraph->findNode(core::BuiltinModulePath).has_value() && Sys.BuiltinInkMetaPath.has_value())
                {
                    Req.ExternalMetadataDeps.push_back({std::string(core::BuiltinModulePath), toUtf8Path(*Sys.BuiltinInkMetaPath), true, std::nullopt});
                }
                if (Node.BootstrapMode == driver::DriverBootstrapMode::Normal && !ActiveGraph->findNode(core::CoreModulePath).has_value() && Sys.CoreInkMetaPath.has_value())
                {
                    Req.ExternalMetadataDeps.push_back({std::string(core::CoreModulePath), toUtf8Path(*Sys.CoreInkMetaPath), true, std::nullopt});
                }
                for (const auto& [StdName, StdPath] : Sys.StdPackages)
                {
                    if (StdName != core::BuiltinModulePath && StdName != core::CoreModulePath && !ActiveGraph->findNode(StdName).has_value())
                    {
                        Req.ExternalMetadataDeps.push_back({StdName, toUtf8Path(StdPath), false, std::nullopt});
                    }
                }
            }

            Entry.OwnedTarget = ActiveGraph->EffectiveTarget.Target;
            Entry.CheckRequest = Req;
            Entry.CheckRequest.Target = &Entry.OwnedTarget;
            Entry.Outcome = workspace::WorkspaceChecker::checkPackage(Entry.CheckRequest);
            collectResourceObservations(Vfs, Entry);
            collectDiagnosticsIntoMap(Entry, NextData->DiagnosticsByPath, NextData->DiagSourcesByPath);
            if (Entry.Outcome.Snapshot != nullptr)
            {
                CheckedByNode[NodeIdx] = Entry.Outcome.Snapshot;
            }

            NextData->PackageOrder.push_back(Node.Manifest.Name);
            NextData->PackagesByName.emplace(Node.Manifest.Name, std::move(Entry));
        }

        LatestSnapshot = std::move(NextData);
    }

    AnalysisHost::AnalysisHost(VirtualFileSystem& Vfs)
        : Vfs(Vfs),
          State(std::make_unique<HostState>())
    {
    }

    AnalysisHost::~AnalysisHost() = default;

    void AnalysisHost::configureWorkspace(workspace::WorkspaceGraph Graph, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde, std::optional<TestAnalysisTarget> TestTarget)
    {
        std::lock_guard<std::mutex> Lock(State->Mutex);
        State->InFlightCancel->cancel();
        State->InFlightCancel = std::make_shared<core::CancellationSource>();
        State->IsConfigured = true;
        State->IsWorkspaceMode = true;
        State->AllowComptimeIoInIde = AllowComptimeIoInIde;
        State->WorkspaceGraphValue = std::move(Graph);
        State->StandaloneCanonicalPath.clear();
        State->EnvOptions = std::move(EnvOptions);
        State->TestTarget = std::move(TestTarget);
        State->LatestSnapshot.reset();
        State->rebuildSnapshotLocked(Vfs, nullptr);
    }

    void AnalysisHost::configureStandalone(std::string CanonicalPath, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde)
    {
        std::lock_guard<std::mutex> Lock(State->Mutex);
        State->InFlightCancel->cancel();
        State->InFlightCancel = std::make_shared<core::CancellationSource>();
        State->IsConfigured = true;
        State->IsWorkspaceMode = false;
        State->AllowComptimeIoInIde = AllowComptimeIoInIde;
        State->WorkspaceGraphValue.reset();
        State->StandaloneCanonicalPath = VirtualFileSystem::normalizePath(CanonicalPath);
        State->EnvOptions = std::move(EnvOptions);
        State->TestTarget.reset();
        State->LatestSnapshot.reset();
        State->rebuildSnapshotLocked(Vfs, nullptr);
    }

    void AnalysisHost::setExtraCodeActionProvider(ExtraCodeActionProvider Provider)
    {
        std::lock_guard<std::mutex> Lock(State->Mutex);
        State->CodeActionExt = std::move(Provider);
        if (State->IsConfigured)
        {
            State->rebuildSnapshotLocked(Vfs, nullptr);
        }
    }

    void AnalysisHost::setValidatedLints(std::shared_ptr<const sema::LintRegistry> Lints)
    {
        std::lock_guard<std::mutex> Lock(State->Mutex);
        State->ValidatedLints = std::move(Lints);
        if (State->IsConfigured)
        {
            State->rebuildSnapshotLocked(Vfs, nullptr);
        }
    }

    void AnalysisHost::applyFileChanges(std::span<const std::string> ChangedCanonicalPaths)
    {
        std::lock_guard<std::mutex> Lock(State->Mutex);
        State->InFlightCancel->cancel();
        State->InFlightCancel = std::make_shared<core::CancellationSource>();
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
        std::lock_guard<std::mutex> Lock(State->Mutex);
        if (State->InFlightCancel != nullptr)
        {
            State->InFlightCancel->cancel();
        }
        State->CurrentGeneration.fetch_add(1U, std::memory_order_acq_rel);
    }

    AnalysisSnapshot AnalysisHost::snapshot() const
    {
        std::lock_guard<std::mutex> Lock(State->Mutex);
        AnalysisSnapshot Snap;
        Snap.Data = State->LatestSnapshot;
        return Snap;
    }

    bool AnalysisHost::isCurrent(const AnalysisSnapshot& Snapshot) const
    {
        std::lock_guard<std::mutex> Lock(State->Mutex);
        return Snapshot.Data != nullptr && State->LatestSnapshot != nullptr && Snapshot.Data->Generation == State->LatestSnapshot->Generation && Snapshot.Data->Generation == State->CurrentGeneration.load(std::memory_order_acquire);
    }
} // namespace ink::toolchain::ide
