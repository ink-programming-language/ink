#include "ink/toolchain/workspace/build_scheduler.h"

#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/frontend/context.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/manifest_lite.h"
#include "ink/sema/diagnostics/lint_registry.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace ink::toolchain::workspace
{
    namespace
    {
        namespace fs = std::filesystem;

        struct TaskKey
        {
                std::uint32_t NodeIndex = 0;
                bool IsExecutableRoot = false;

                bool operator==(const TaskKey&) const noexcept = default;
                auto operator<=>(const TaskKey&) const noexcept = default;
        };

        struct TaskKeyHash
        {
                std::size_t operator()(const TaskKey& Key) const noexcept
                {
                    return (static_cast<std::size_t>(Key.NodeIndex) << 1U) | (Key.IsExecutableRoot ? 1U : 0U);
                }
        };

        struct RebuildKey
        {
                std::string PackageName;
                std::string FingerprintHex;
                std::string FailedGenerationId;

                bool operator==(const RebuildKey&) const noexcept = default;
                auto operator<=>(const RebuildKey&) const noexcept = default;
        };

        std::string toForwardSlashes(std::string Text)
        {
            std::replace(Text.begin(), Text.end(), '\\', '/');
            return Text;
        }

        std::string utf8Path(const fs::path& Path)
        {
            return toForwardSlashes(driver::pathToUtf8(Path));
        }

        fs::path fromUtf8Path(std::string_view Text)
        {
            if (auto Parsed = core::pathFromUtf8(Text); Parsed.has_value())
            {
                return std::move(*Parsed);
            }
            return fs::path(std::string(Text));
        }

        frontend::preprocessor::PreprocessorStandardOptions buildPreprocOptions(const PackageNode& Node, const ProfileSpec& Profile, const driver::ResolvedTargetSpec& Target, const core::Version& InkVersion)
        {
            frontend::preprocessor::PreprocessorStandardOptions Opts;
            Opts.Target = Target.Target;
            Opts.Mode = (Profile.BuildModeValue == driver::DriverBuildMode::Release) ? frontend::preprocessor::BuildMode::Release : frontend::preprocessor::BuildMode::Debug;
            Opts.InkVersion = InkVersion;

            std::vector<std::pair<std::string, bool>> Feats(Node.FeatureInputs.begin(), Node.FeatureInputs.end());
            std::ranges::sort(Feats, {}, &std::pair<std::string, bool>::first);
            Opts.FeatureEntries = std::move(Feats);

            std::vector<std::pair<std::string, frontend::preprocessor::PreprocessorConfigValue>> Cfgs;
            Cfgs.reserve(Node.EffectiveConfig.size());
            for (const auto& [K, V] : Node.EffectiveConfig)
            {
                if (const auto* B = std::get_if<bool>(&V))
                {
                    Cfgs.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*B});
                }
                else if (const auto* I = std::get_if<std::int64_t>(&V))
                {
                    Cfgs.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*I});
                }
                else if (const auto* S = std::get_if<std::string>(&V))
                {
                    Cfgs.emplace_back(K, frontend::preprocessor::PreprocessorConfigValue{*S});
                }
            }
            std::ranges::sort(Cfgs, {}, &std::pair<std::string, frontend::preprocessor::PreprocessorConfigValue>::first);
            Opts.ConfigEntries = std::move(Cfgs);
            return Opts;
        }

        sema::BootstrapMode toSemaBootstrapMode(driver::DriverBootstrapMode Mode) noexcept
        {
            switch (Mode)
            {
            case driver::DriverBootstrapMode::Normal:
                return sema::BootstrapMode::Normal;
            case driver::DriverBootstrapMode::NoCore:
                return sema::BootstrapMode::NoCore;
            case driver::DriverBootstrapMode::BuildingBuiltin:
                return sema::BootstrapMode::BuildingBuiltin;
            case driver::DriverBootstrapMode::BuildingCore:
                return sema::BootstrapMode::BuildingCore;
            case driver::DriverBootstrapMode::BuildingStdConcurrency:
                return sema::BootstrapMode::BuildingStdConcurrency;
            }
            return sema::BootstrapMode::Normal;
        }

        std::vector<PackageSourceFile> makeCheckSourceFiles(const PackageNode& Node)
        {
            std::vector<PackageSourceFile> Out;
            Out.reserve(Node.SourceFiles.size());
            const fs::path SrcRoot = (Node.Manifest.SourceRootRelPath == ".") ? fromUtf8Path(Node.Manifest.RootDir) : (fromUtf8Path(Node.Manifest.RootDir) / fromUtf8Path(Node.Manifest.SourceRootRelPath));
            for (const std::string& File : Node.SourceFiles)
            {
                PackageSourceFile Item;
                Item.PhysicalPath = fromUtf8Path(File);
                const fs::path Rel = Item.PhysicalPath.lexically_relative(SrcRoot);
                const std::string FileName = utf8Path(Rel.filename());
                Item.IsDirectoryMod = (FileName == core::DirectoryModuleFile);
                std::string ModPath = Node.Manifest.Name;
                fs::path CompBase = Rel.parent_path();
                if (!Item.IsDirectoryMod)
                {
                    CompBase /= Rel.stem();
                }
                for (const auto& Part : CompBase)
                {
                    const std::string Seg = utf8Path(Part);
                    if (!Seg.empty() && Seg != ".")
                    {
                        ModPath.push_back('.');
                        ModPath.append(Seg);
                    }
                }
                Item.CanonicalModulePath = std::move(ModPath);
                Out.push_back(std::move(Item));
            }
            return Out;
        }

        codegen::RelocModelKind resolveConcreteRelocModel(codegen::RelocModelKind Requested, driver::CrateType Crate, const target::TargetContext& Target) noexcept
        {
            if (Requested != codegen::RelocModelKind::Default)
            {
                return Requested;
            }
            if (Crate == driver::CrateType::Dylib || Target.os() != target::TargetOS::Windows)
            {
                return codegen::RelocModelKind::PIC;
            }
            return codegen::RelocModelKind::PIC;
        }

        struct ScopedPublicationPermit final : codegen::PublicationPermit
        {
                ScopedPublicationPermit(std::mutex& Mutex, std::condition_variable& Cv, std::uint32_t& ActiveCount)
                    : Mutex(Mutex),
                      Cv(Cv),
                      ActiveCount(ActiveCount)
                {
                }

                ~ScopedPublicationPermit() override
                {
                    std::lock_guard<std::mutex> Lock(Mutex);
                    if (ActiveCount > 0U)
                    {
                        --ActiveCount;
                    }
                    if (ActiveCount == 0U)
                    {
                        Cv.notify_all();
                    }
                }

                std::mutex& Mutex;
                std::condition_variable& Cv;
                std::uint32_t& ActiveCount;
        };

        struct SelectedGenEntry
        {
                std::string InkMetaPath;
                std::array<std::uint8_t, 16> BuildUuid{};
                std::uint64_t GenerationEpoch = 0U;
                std::shared_ptr<const codegen::PackageBuildResult> PinnedBuild;
        };

        struct RebuildSlot
        {
                std::mutex Mutex;
                std::condition_variable Cv;
                bool Done = false;
                std::expected<std::string, core::Diagnostic> Result = std::string{};
        };

        enum class TaskState : std::uint8_t
        {
            Pending,
            Queued,
            Running,
            Completed,
            Failed,
            Skipped,
        };

        struct TaskRecord
        {
                TaskKey Key;
                TaskState State = TaskState::Pending;
                std::uint64_t Epoch = 1U;
                std::uint32_t RescheduleCount = 0U;
                PackageBuildOutcome Outcome;
                AttemptDiagnostics CommittedDiagnostics;
                bool HasCommittedDiagnostics = false;
        };
    } // namespace

    const PackageBuildOutcome* BuildExecutionResult::findOutcome(std::uint32_t NodeIndex, bool IsExecutableRoot) const noexcept
    {
        for (const auto& Item : Outcomes)
        {
            if (Item.NodeIndex == NodeIndex && Item.IsExecutableRoot == IsExecutableRoot)
            {
                return &Item;
            }
        }
        return nullptr;
    }

    ParallelBuildScheduler::ParallelBuildScheduler(const WorkspaceGraph& Graph, ArtifactCacheStore& Cache, core::SourceManager& DeliverySources, core::DiagnosticEngine& Diagnostics)
        : Graph(Graph),
          Cache(Cache),
          DeliverySources(DeliverySources),
          Diagnostics(Diagnostics)
    {
    }

    void ParallelBuildScheduler::setLinkerInvokerFactory(LinkerInvokerFactory Factory)
    {
        CustomLinkerFactory = std::move(Factory);
    }

    void ParallelBuildScheduler::setPrePermitHook(PrePermitHook Hook)
    {
        OnPrePermit = std::move(Hook);
    }

    void ParallelBuildScheduler::setIntermediateSinkFactory(IntermediateSinkFactory Factory)
    {
        SinkFactory = std::move(Factory);
    }

    void ParallelBuildScheduler::setCompanionArchiveCallbackFactory(CompanionArchiveCallbackFactory Factory)
    {
        ArchiveFactory = std::move(Factory);
    }

    void ParallelBuildScheduler::setSkipFinalLink(bool Skip) noexcept
    {
        SkipFinalLink = Skip;
    }

    void ParallelBuildScheduler::deliver(const AttemptDiagnostics& Batch)
    {
        std::unordered_map<core::SourceId, core::SourceId> RemapCache;

        const auto MapSource = [&](core::SourceId Orig) -> core::SourceId
        {
            if (!Orig.valid() || Batch.Sources == nullptr)
            {
                return core::SourceId{};
            }
            if (const auto It = RemapCache.find(Orig); It != RemapCache.end())
            {
                return It->second;
            }
            const auto Buf = Batch.Sources->findSource(Orig);
            if (Buf == nullptr)
            {
                return core::SourceId{};
            }
            core::SourceId Mapped;
            if (Buf->hasSourceText())
            {
                auto Added = DeliverySources.tryAddSource(Buf->name(), Buf->text());
                Mapped = Added.value_or(core::SourceId{});
            }
            else
            {
                auto Added = DeliverySources.addSourcelessLineTableBuffer(Buf->name(), Buf->byteLength(), Buf->lineStarts());
                Mapped = Added.value_or(core::SourceId{});
            }
            RemapCache.emplace(Orig, Mapped);
            return Mapped;
        };

        for (const core::Diagnostic& Entry : Batch.Entries)
        {
            core::Diagnostic Copy = Entry;
            Copy.Source = MapSource(Entry.Source);
            for (auto& Rel : Copy.Related)
            {
                Rel.Source = MapSource(Rel.Source);
            }
            Diagnostics.report(std::move(Copy));
        }
    }

    std::expected<BuildExecutionResult, core::Diagnostic> ParallelBuildScheduler::execute(const BuildPlanOptions& Options)
    {
        BuildExecutionResult FinalResult;
        if (Options.Cancel.isCancelled())
        {
            FinalResult.Cancelled = true;
            return FinalResult;
        }

        // Determine the full set of tasks keyed by (NodeIndex, IsExecutableRoot).
        std::set<TaskKey> RequiredTasks;
        std::vector<TaskKey> OrderedTaskKeys;
        std::unordered_set<std::uint32_t> NeededAsLibrary;

        for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
        {
            for (const std::uint32_t DepIdx : Graph.Nodes[NodeIdx].DirectDepIndices)
            {
                NeededAsLibrary.insert(DepIdx);
            }
        }
        for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
        {
            const auto& Node = Graph.Nodes[NodeIdx];
            const bool NeedLib = NeededAsLibrary.contains(NodeIdx) || !Node.IsSelectedRoot || Node.IsUnitTestBuild || Node.Manifest.Kind != driver::CrateType::Bin;
            const bool NeedExe = Node.IsSelectedRoot && !Node.IsUnitTestBuild && Node.Manifest.Kind == driver::CrateType::Bin;
            if (NeedLib)
            {
                const TaskKey K{NodeIdx, false};
                if (RequiredTasks.insert(K).second)
                {
                    OrderedTaskKeys.push_back(K);
                }
            }
            if (NeedExe)
            {
                const TaskKey K{NodeIdx, true};
                if (RequiredTasks.insert(K).second)
                {
                    OrderedTaskKeys.push_back(K);
                }
            }
        }

        // Locate bootstrap sysroot packages if any source node needs Normal or NoCore bootstrap.
        std::optional<driver::ResolvedSysroot> ActiveSysroot = Graph.Sysroot;
        bool AnyNeedsBuiltin = false;
        bool AnyNeedsCore = false;
        for (const auto& K : OrderedTaskKeys)
        {
            const auto& Node = Graph.Nodes[K.NodeIndex];
            if (Node.isPrebuilt())
            {
                continue;
            }
            if (Node.BootstrapMode == driver::DriverBootstrapMode::Normal)
            {
                AnyNeedsBuiltin = true;
                AnyNeedsCore = true;
            }
            else if (Node.BootstrapMode == driver::DriverBootstrapMode::NoCore)
            {
                AnyNeedsBuiltin = true;
            }
        }
        if ((AnyNeedsBuiltin || AnyNeedsCore) && (!ActiveSysroot.has_value() || !ActiveSysroot->Exists || (AnyNeedsBuiltin && !ActiveSysroot->BuiltinInkMetaPath.has_value()) || (AnyNeedsCore && !ActiveSysroot->CoreInkMetaPath.has_value())))
        {
            driver::SysrootLocateOptions SysOpts;
            if (!Options.ExplicitSysroot.empty())
            {
                SysOpts.ExplicitSysroot = fromUtf8Path(Options.ExplicitSysroot);
            }
            SysOpts.EnvInkSysroot = Options.EnvInkSysroot.has_value() ? Options.EnvInkSysroot : driver::readSysrootEnvironment();
            SysOpts.ExecutablePath = Options.ExecutablePath;
            SysOpts.NormalizedTriple = Graph.EffectiveTarget.NormalizedTriple;
            SysOpts.RequireTargetLibDir = true;
            SysOpts.BootstrapMode = AnyNeedsCore ? driver::DriverBootstrapMode::Normal : driver::DriverBootstrapMode::NoCore;
            SysOpts.RequireRuntimeLib = !Options.CheckOnly && !SkipFinalLink;
            auto Located = driver::SysrootLocator::locate(SysOpts);
            if (!Located)
            {
                return std::unexpected(std::move(Located.error()));
            }
            ActiveSysroot = std::move(*Located);
        }

        // ---- CheckOnly Mode (Zero Codegen, Publish, or Link) ----
        if (Options.CheckOnly)
        {
            std::unordered_map<TaskKey, TaskRecord, TaskKeyHash> Records;
            std::unordered_map<std::uint32_t, std::shared_ptr<const CheckedPackage>> CheckedLibByNode;

            for (const TaskKey& Key : OrderedTaskKeys)
            {
                if (Options.Cancel.isCancelled())
                {
                    FinalResult.Cancelled = true;
                    break;
                }
                const auto& Node = Graph.Nodes[Key.NodeIndex];
                TaskRecord Rec;
                Rec.Key = Key;
                Rec.Outcome.NodeIndex = Key.NodeIndex;
                Rec.Outcome.PackageName = Node.Manifest.Name;
                Rec.Outcome.IsExecutableRoot = Key.IsExecutableRoot;

                if (Node.isPrebuilt())
                {
                    Rec.State = TaskState::Completed;
                    Rec.Outcome.Succeeded = true;
                    Rec.Outcome.ReusedFromCache = true;
                    Records.emplace(Key, std::move(Rec));
                    continue;
                }

                // Verify upstream dependencies succeeded.
                bool UpstreamFailed = false;
                for (const std::uint32_t DepIdx : Node.DirectDepIndices)
                {
                    const auto DepIt = Records.find(TaskKey{DepIdx, false});
                    if (DepIt == Records.end() || DepIt->second.State != TaskState::Completed)
                    {
                        UpstreamFailed = true;
                        break;
                    }
                }
                if (UpstreamFailed)
                {
                    Rec.State = TaskState::Skipped;
                    Rec.Outcome.Succeeded = false;
                    Records.emplace(Key, std::move(Rec));
                    if (!Options.KeepGoing)
                    {
                        break;
                    }
                    continue;
                }

                auto ResolvedReqCfg = core::resolveRequestConfig(Options.Environment, Node.Manifest.LimitOverrides.rawOverrides(), Options.LimitOverrides.rawOverrides(), Node.Manifest.ManifestPath);
                if (!ResolvedReqCfg)
                {
                    return std::unexpected(ResolvedReqCfg.error().toDiagnostic());
                }

                const auto StartTime = std::chrono::steady_clock::now();
                PackageCheckRequest Req;
                Req.Node.NodeIndex = Node.NodeIndex;
                Req.Node.PackageName = Node.Manifest.Name;
                Req.Node.PackageSemVer = Node.Manifest.Version.toString();
                Req.Node.PackageRootDir = fromUtf8Path(Node.Manifest.RootDir);
                Req.Node.BootstrapMode = Node.BootstrapMode;
                Req.Node.IsExecutableRoot = Key.IsExecutableRoot;
                Req.Node.IsUnitTestBuild = Node.IsUnitTestBuild;
                Req.Node.SourceFiles = makeCheckSourceFiles(Node);
                Req.Node.DirectDepIndices = Node.DirectDepIndices;
                Req.Node.ComptimeFileRequest = Node.Manifest.ComptimeFileRequest;
                Req.Node.PackageResourceRoots.emplace(Node.Manifest.Name, Node.Manifest.RootDir);

                // Collect transitive closure dependencies (both in-memory CheckedPackage and prebuilt .inkmeta).
                const std::vector<std::uint32_t> Closure = Graph.transitiveClosure(Key.NodeIndex);
                const std::unordered_set<std::uint32_t> DirectSet(Node.DirectDepIndices.begin(), Node.DirectDepIndices.end());
                for (const std::uint32_t DepIdx : Closure)
                {
                    const auto& DepNode = Graph.Nodes[DepIdx];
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
                    if (DepNode.isPrebuilt())
                    {
                        ExternalMetadataDep Ext;
                        Ext.PackageName = DepNode.Manifest.Name;
                        Ext.InkMetaPath = *DepNode.PrebuiltInkMetaPath;
                        Ext.IsDirect = IsDir;
                        Ext.ExpectedBuildUuid = DepNode.PrebuiltBuildUuid;
                        Req.ExternalMetadataDeps.push_back(std::move(Ext));
                    }
                    else if (IsDir)
                    {
                        if (const auto CIt = CheckedLibByNode.find(DepIdx); CIt != CheckedLibByNode.end())
                        {
                            Req.PinnedDependencies.push_back(CIt->second);
                        }
                    }
                }
                // Mount bootstrap std.builtin / std.core from sysroot if not already in workspace graph.
                if (ActiveSysroot.has_value())
                {
                    if ((Node.BootstrapMode == driver::DriverBootstrapMode::Normal || Node.BootstrapMode == driver::DriverBootstrapMode::NoCore) && !Graph.findNode(core::BuiltinModulePath).has_value() && ActiveSysroot->BuiltinInkMetaPath.has_value())
                    {
                        ExternalMetadataDep Ext;
                        Ext.PackageName = std::string(core::BuiltinModulePath);
                        Ext.InkMetaPath = utf8Path(*ActiveSysroot->BuiltinInkMetaPath);
                        Ext.IsDirect = true;
                        Req.ExternalMetadataDeps.push_back(std::move(Ext));
                    }
                    if (Node.BootstrapMode == driver::DriverBootstrapMode::Normal && !Graph.findNode(core::CoreModulePath).has_value() && ActiveSysroot->CoreInkMetaPath.has_value())
                    {
                        ExternalMetadataDep Ext;
                        Ext.PackageName = std::string(core::CoreModulePath);
                        Ext.InkMetaPath = utf8Path(*ActiveSysroot->CoreInkMetaPath);
                        Ext.IsDirect = true;
                        Req.ExternalMetadataDeps.push_back(std::move(Ext));
                    }
                }

                Req.EnforceDirectDependencies = true;
                Req.Target = &Graph.EffectiveTarget.Target;
                Req.NormalizedTriple = Graph.EffectiveTarget.NormalizedTriple;
                Req.FrontendLimits = ResolvedReqCfg->Frontend;
                Req.SemaLimits = ResolvedReqCfg->Sema;
                Req.Cancel = Options.Cancel;
                Req.LintOverrides = Options.LintOverrides;
                Req.BuildFileAccess = Graph.BuildFileAccess;
                Req.Preprocessor = buildPreprocOptions(Node, Graph.EffectiveProfile, Graph.EffectiveTarget, ResolvedReqCfg->InkVersion);

                PackageCheckOutcome CheckRes = WorkspaceChecker::checkPackage(Req);
                const auto EndTime = std::chrono::steady_clock::now();
                Rec.Outcome.DurationMicros = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(EndTime - StartTime).count());

                if (CheckRes.Cancelled || Options.Cancel.isCancelled())
                {
                    FinalResult.Cancelled = true;
                    break;
                }

                Rec.CommittedDiagnostics.Sources = CheckRes.DiagnosticSources;
                Rec.CommittedDiagnostics.Entries = std::move(CheckRes.Diagnostics);
                Rec.HasCommittedDiagnostics = true;
                Rec.Outcome.Succeeded = CheckRes.Succeeded;
                Rec.Outcome.Checked = CheckRes.Snapshot;
                Rec.State = CheckRes.Succeeded ? TaskState::Completed : TaskState::Failed;
                if (CheckRes.Succeeded && !Key.IsExecutableRoot && CheckRes.Snapshot != nullptr)
                {
                    CheckedLibByNode[Key.NodeIndex] = CheckRes.Snapshot;
                }
                Records.emplace(Key, std::move(Rec));
                if (!CheckRes.Succeeded && !Options.KeepGoing)
                {
                    break;
                }
            }

            // Deliver committed diagnostics in topological order.
            for (const TaskKey& Key : OrderedTaskKeys)
            {
                const auto It = Records.find(Key);
                if (It == Records.end())
                {
                    continue;
                }
                if (It->second.HasCommittedDiagnostics)
                {
                    deliver(It->second.CommittedDiagnostics);
                }
                FinalResult.Outcomes.push_back(std::move(It->second.Outcome));
            }
            return FinalResult;
        }

        // ---- Full Parallel Build & Link Mode ----
        std::mutex StateMutex;
        std::condition_variable WorkCv;
        std::condition_variable PermitCv;
        std::uint32_t ActivePermitCount = 0U;
        std::uint64_t GlobalGenEpoch = 1U;
        bool StopDispatching = false;
        bool ObservedCancel = false;
        std::optional<core::Diagnostic> FatalSchedulerError;

        std::unordered_map<TaskKey, TaskRecord, TaskKeyHash> Tasks;
        std::unordered_map<std::string, SelectedGenEntry> SelectedGenerations;
        std::unordered_map<TaskKey, std::vector<TaskKey>, TaskKeyHash> DependentsOf;
        std::deque<TaskKey> ReadyQueue;
        std::size_t ActiveWorkers = 0U;

        // Shared concurrent rebuild coalescing table (guarded by its own mutex, NEVER held across I/O or waiting!).
        std::mutex RebuildMutex;
        std::map<RebuildKey, std::shared_ptr<RebuildSlot>> RebuildSlots;

        // Initialize tasks and reverse dependency edges.
        for (const TaskKey& Key : OrderedTaskKeys)
        {
            TaskRecord Rec;
            Rec.Key = Key;
            Rec.Outcome.NodeIndex = Key.NodeIndex;
            Rec.Outcome.PackageName = Graph.Nodes[Key.NodeIndex].Manifest.Name;
            Rec.Outcome.IsExecutableRoot = Key.IsExecutableRoot;
            Tasks.emplace(Key, std::move(Rec));

            const auto& Node = Graph.Nodes[Key.NodeIndex];
            for (const std::uint32_t DepIdx : Node.DirectDepIndices)
            {
                DependentsOf[TaskKey{DepIdx, false}].push_back(Key);
            }
            if (Node.isPrebuilt())
            {
                SelectedGenEntry Gen;
                Gen.InkMetaPath = *Node.PrebuiltInkMetaPath;
                if (Node.PrebuiltBuildUuid.has_value())
                {
                    Gen.BuildUuid = *Node.PrebuiltBuildUuid;
                }
                Gen.GenerationEpoch = GlobalGenEpoch;
                SelectedGenerations[Node.Manifest.Name] = std::move(Gen);
            }
        }

        // Helper (caller holds StateMutex): check if all direct dependencies of Key are Completed.
        auto AllDepsCompleted = [&](const TaskKey& Key) -> bool
        {
            for (const std::uint32_t DepIdx : Graph.Nodes[Key.NodeIndex].DirectDepIndices)
            {
                const auto It = Tasks.find(TaskKey{DepIdx, false});
                if (It == Tasks.end() || It->second.State != TaskState::Completed)
                {
                    return false;
                }
            }
            return true;
        };

        auto AnyDepFailedOrSkipped = [&](const TaskKey& Key) -> bool
        {
            for (const std::uint32_t DepIdx : Graph.Nodes[Key.NodeIndex].DirectDepIndices)
            {
                const auto It = Tasks.find(TaskKey{DepIdx, false});
                if (It != Tasks.end() && (It->second.State == TaskState::Failed || It->second.State == TaskState::Skipped))
                {
                    return true;
                }
            }
            return false;
        };

        auto EnqueueReadyTasksLocked = [&]()
        {
            if (StopDispatching || Options.Cancel.isCancelled())
            {
                if (Options.Cancel.isCancelled())
                {
                    ObservedCancel = true;
                    StopDispatching = true;
                }
                return;
            }
            for (const TaskKey& Key : OrderedTaskKeys)
            {
                auto& Rec = Tasks.at(Key);
                if (Rec.State != TaskState::Pending)
                {
                    continue;
                }
                if (AnyDepFailedOrSkipped(Key))
                {
                    Rec.State = TaskState::Skipped;
                    Rec.Outcome.Succeeded = false;
                    continue;
                }
                if (AllDepsCompleted(Key))
                {
                    Rec.State = TaskState::Queued;
                    ReadyQueue.push_back(Key);
                }
            }
        };

        // Helper (caller holds StateMutex): invalidate transitive consumers of UpdatedDepKey when its generation changed.
        auto InvalidateReverseDependentsLocked = [&](const TaskKey& UpdatedDepKey)
        {
            std::deque<TaskKey> Q;
            std::unordered_set<TaskKey, TaskKeyHash> Visited;
            if (const auto It = DependentsOf.find(UpdatedDepKey); It != DependentsOf.end())
            {
                for (const TaskKey& Cons : It->second)
                {
                    if (Visited.insert(Cons).second)
                    {
                        Q.push_back(Cons);
                    }
                }
            }
            while (!Q.empty())
            {
                const TaskKey Cur = Q.front();
                Q.pop_front();
                auto& Rec = Tasks.at(Cur);
                ++Rec.Epoch;
                if (Rec.State == TaskState::Completed || Rec.State == TaskState::Failed)
                {
                    Rec.State = TaskState::Pending;
                    Rec.Outcome.Succeeded = false;
                    Rec.Outcome.Build.reset();
                    Rec.CommittedDiagnostics = AttemptDiagnostics{};
                    Rec.HasCommittedDiagnostics = false;
                }
                if (const auto It = DependentsOf.find(Cur); It != DependentsOf.end())
                {
                    for (const TaskKey& Next : It->second)
                    {
                        if (Visited.insert(Next).second)
                        {
                            Q.push_back(Next);
                        }
                    }
                }
            }
            EnqueueReadyTasksLocked();
        };

        auto BuildCompileOptionsForNode = [&](std::uint32_t NodeIndex, bool IsExecRoot, bool EnableIncremental, std::uint64_t AttemptEpoch, const std::unordered_map<std::string, SelectedGenEntry>& SnapshotGens, codegen::DependencySourceFallbackFn FallbackFn) -> std::expected<codegen::PackageBuildOptions, core::Diagnostic>
        {
            const auto& Node = Graph.Nodes[NodeIndex];
            auto ResolvedReqCfg = core::resolveRequestConfig(Options.Environment, Node.Manifest.LimitOverrides.rawOverrides(), Options.LimitOverrides.rawOverrides(), Node.Manifest.ManifestPath);
            if (!ResolvedReqCfg)
            {
                return std::unexpected(ResolvedReqCfg.error().toDiagnostic());
            }

            const std::string& Triple = Graph.EffectiveTarget.NormalizedTriple;
            const std::string& ProfileName = Graph.EffectiveProfile.Name;

            codegen::PackageBuildOptions Opts;
            Opts.PackageName = Node.Manifest.Name;
            Opts.PackageSemVer = Node.Manifest.Version.toString();
            Opts.PackageRootDir = (Node.Manifest.SourceRootRelPath == ".") ? Node.Manifest.RootDir : utf8Path(fromUtf8Path(Node.Manifest.RootDir) / fromUtf8Path(Node.Manifest.SourceRootRelPath));
            Opts.SourceFilePaths = Node.SourceFiles;
            Opts.NativeProviders = Node.Manifest.NativeProviders;
            Opts.Cancel = Options.Cancel;
            Opts.Target = Graph.EffectiveTarget.Target;
            Opts.NormalizedTriple = Triple;
            Opts.PreprocOptions = buildPreprocOptions(Node, Graph.EffectiveProfile, Graph.EffectiveTarget, ResolvedReqCfg->InkVersion);
            Opts.Limits = ResolvedReqCfg->Sema;
            Opts.Lints = sema::LintRegistry::defaultInstance();
            Opts.EnableIncremental = EnableIncremental;
            Opts.PublishPackage = true;
            Opts.DebugInfo = Graph.EffectiveProfile.DebugInfo;
            Opts.OptLevel = Graph.EffectiveProfile.OptLevel;
            const driver::CrateType EffectiveCrate = IsExecRoot ? driver::CrateType::Bin : (Node.Manifest.Kind == driver::CrateType::Bin ? driver::CrateType::Lib : Node.Manifest.Kind);
            Opts.RelocModel = resolveConcreteRelocModel(Graph.EffectiveProfile.RelocModel, EffectiveCrate, Graph.EffectiveTarget.Target);
            Opts.CodeModel = Graph.EffectiveProfile.CodeModel;
            Opts.OutputInkMetaPath = Cache.packageInkMetaPath(Node, Triple, ProfileName, IsExecRoot);
            Opts.OutputCodeArtifactPath = Cache.packageObjectPath(Node, Triple, ProfileName, Graph.EffectiveTarget.ObjectFileExtension, IsExecRoot);
            Opts.DependencySourceFallback = std::move(FallbackFn);

            if (ArchiveFactory)
            {
                Opts.BuildCompanionArchive = ArchiveFactory(NodeIndex, IsExecRoot);
            }

            // Session options & file access permissions.
            Opts.SessionOptions.Cancel = Options.Cancel;
            Opts.SessionOptions.CurrentPackageName = Node.Manifest.Name;
            Opts.SessionOptions.PackageSemVer = Node.Manifest.Version.toString();
            Opts.SessionOptions.PackageRootDir = Node.Manifest.RootDir;
            Opts.SessionOptions.IsExecutableRoot = IsExecRoot;
            Opts.SessionOptions.IsUnitTestBuild = Node.IsUnitTestBuild;
            Opts.SessionOptions.Mode = toSemaBootstrapMode(Node.BootstrapMode);
            Opts.SessionOptions.ComptimeFileRequest = sema::PackageFilePermission{Node.Manifest.ComptimeFileRequest.AllowComptimeAbsIo, Node.Manifest.ComptimeFileRequest.AllowComptimeOutsideIo};
            for (const auto& [Pkg, Grant] : Graph.BuildFileAccess)
            {
                Opts.SessionOptions.PackageFileAccess.emplace(Pkg, sema::PackageFilePermission{Grant.AllowComptimeAbsIo, Grant.AllowComptimeOutsideIo});
            }
            Opts.SessionOptions.LintOverrides = Options.LintOverrides;
            Opts.SessionOptions.PackageResourceRoots.emplace(Node.Manifest.Name, Node.Manifest.RootDir);

            // Dependency closure & direct edges.
            const std::vector<std::uint32_t> Closure = Graph.transitiveClosure(NodeIndex);
            const std::unordered_set<std::uint32_t> DirectSet(Node.DirectDepIndices.begin(), Node.DirectDepIndices.end());
            std::unordered_set<std::string> DirectPkgNames;
            DirectPkgNames.insert(Node.Manifest.Name);
            for (const std::uint32_t DepIdx : Closure)
            {
                const auto& DepNode = Graph.Nodes[DepIdx];
                const bool IsDir = DirectSet.contains(DepIdx);
                if (IsDir)
                {
                    DirectPkgNames.insert(DepNode.Manifest.Name);
                }
                std::string MetaPath;
                if (const auto GIt = SnapshotGens.find(DepNode.Manifest.Name); GIt != SnapshotGens.end())
                {
                    MetaPath = GIt->second.InkMetaPath;
                }
                else if (DepNode.isPrebuilt())
                {
                    MetaPath = *DepNode.PrebuiltInkMetaPath;
                }
                else
                {
                    MetaPath = Cache.packageInkMetaPath(DepNode, Triple, ProfileName, false);
                }
                Opts.Dependencies.push_back(codegen::DependencyInput{DepNode.Manifest.Name, std::move(MetaPath), IsDir});
                if (DepNode.ExplicitResourceRoot.has_value())
                {
                    Opts.DependencyResourceRoots.PackageNameToDirectory.emplace(DepNode.Manifest.Name, *DepNode.ExplicitResourceRoot);
                    Opts.SessionOptions.PackageResourceRoots.emplace(DepNode.Manifest.Name, *DepNode.ExplicitResourceRoot);
                }
                else if (!DepNode.isPrebuilt())
                {
                    Opts.DependencyResourceRoots.PackageNameToDirectory.emplace(DepNode.Manifest.Name, DepNode.Manifest.RootDir);
                    Opts.SessionOptions.PackageResourceRoots.emplace(DepNode.Manifest.Name, DepNode.Manifest.RootDir);
                }
            }
            if (ActiveSysroot.has_value())
            {
                if ((Node.BootstrapMode == driver::DriverBootstrapMode::Normal || Node.BootstrapMode == driver::DriverBootstrapMode::NoCore) && !Graph.findNode(core::BuiltinModulePath).has_value() && ActiveSysroot->BuiltinInkMetaPath.has_value())
                {
                    Opts.Dependencies.push_back(codegen::DependencyInput{std::string(core::BuiltinModulePath), utf8Path(*ActiveSysroot->BuiltinInkMetaPath), true});
                    DirectPkgNames.insert(std::string(core::BuiltinModulePath));
                }
                if (Node.BootstrapMode == driver::DriverBootstrapMode::Normal && !Graph.findNode(core::CoreModulePath).has_value() && ActiveSysroot->CoreInkMetaPath.has_value())
                {
                    Opts.Dependencies.push_back(codegen::DependencyInput{std::string(core::CoreModulePath), utf8Path(*ActiveSysroot->CoreInkMetaPath), true});
                    DirectPkgNames.insert(std::string(core::CoreModulePath));
                }
            }
            Opts.SessionOptions.DirectDependencyPackages = std::move(DirectPkgNames);

            // Bind AcquirePublicationPermit!
            const TaskKey ThisKey{NodeIndex, IsExecRoot};
            Opts.AcquirePublicationPermit = [&, ThisKey, AttemptEpoch](const inkmeta::PackageStoreRegistry& Mounted) -> std::unique_ptr<codegen::PublicationPermit>
            {
                const bool IsCacheHit = Mounted.findPackage(Graph.Nodes[ThisKey.NodeIndex].Manifest.Name) != nullptr;
                if (OnPrePermit)
                {
                    OnPrePermit(ThisKey.NodeIndex, ThisKey.IsExecutableRoot, IsCacheHit);
                }
                std::lock_guard<std::mutex> Lock(StateMutex);
                if (Options.Cancel.isCancelled())
                {
                    ObservedCancel = true;
                    StopDispatching = true;
                    return nullptr;
                }
                if (const auto TIt = Tasks.find(ThisKey); TIt != Tasks.end() && TIt->second.Epoch != AttemptEpoch)
                {
                    return nullptr;
                }
                for (const auto& Store : Mounted.stores())
                {
                    const std::string Pkg(Store->packageName());
                    const auto GIt = SelectedGenerations.find(Pkg);
                    if (GIt == SelectedGenerations.end())
                    {
                        continue;
                    }
                    std::array<std::uint8_t, 16> MountedUuid{};
                    const auto Span = Store->buildUuid();
                    std::copy(Span.begin(), Span.end(), MountedUuid.begin());
                    if (MountedUuid != GIt->second.BuildUuid)
                    {
                        return nullptr;
                    }
                }
                ++ActivePermitCount;
                return std::make_unique<ScopedPublicationPermit>(StateMutex, PermitCv, ActivePermitCount);
            };

            return Opts;
        };

        // Shared concurrent dependency source fallback (coalesced by RebuildKey, never holding RebuildMutex during I/O!).
        std::function<std::expected<std::string, core::Diagnostic>(const codegen::FailedDependency&)> RebuildDep;
        RebuildDep = [&](const codegen::FailedDependency& Failure) -> std::expected<std::string, core::Diagnostic>
        {
            if (Options.Cancel.isCancelled())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Failure.ExpectedPackageName, "rebuild cancelled"));
            }
            const auto DepIdxOpt = Graph.findNode(Failure.ExpectedPackageName);
            if (!DepIdxOpt.has_value())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Failure.ExpectedPackageName, "cannot rebuild external dependency '" + Failure.ExpectedPackageName + "' from source"));
            }
            const auto& DepNode = Graph.Nodes[*DepIdxOpt];
            if (DepNode.isPrebuilt())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Failure.ManifestPath, "cannot rebuild prebuilt dependency '" + Failure.ExpectedPackageName + "' from source"));
            }

            const RebuildKey RKey{DepNode.Manifest.Name, DepNode.FingerprintHex, Failure.GenerationId};
            std::shared_ptr<RebuildSlot> Slot;
            bool IsLeader = false;
            {
                std::lock_guard<std::mutex> Lock(RebuildMutex);
                auto& Entry = RebuildSlots[RKey];
                if (Entry == nullptr)
                {
                    Entry = std::make_shared<RebuildSlot>();
                    IsLeader = true;
                }
                Slot = Entry;
            }

            if (!IsLeader)
            {
                std::unique_lock<std::mutex> SlotLock(Slot->Mutex);
                Slot->Cv.wait(SlotLock, [&]()
                              {
                                  return Slot->Done;
                              });
                return Slot->Result;
            }

            // Leader executes the rebuild with EnableIncremental = false on the current worker thread.
            std::expected<std::string, core::Diagnostic> Outcome = std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, DepNode.Manifest.Name, "rebuild failed"));
            {
                std::unordered_map<std::string, SelectedGenEntry> SnapGens;
                std::uint64_t DepEpoch = 0U;
                {
                    std::lock_guard<std::mutex> Lock(StateMutex);
                    SnapGens = SelectedGenerations;
                    if (const auto TIt = Tasks.find(TaskKey{*DepIdxOpt, false}); TIt != Tasks.end())
                    {
                        DepEpoch = TIt->second.Epoch;
                    }
                }
                auto BuildOpts = BuildCompileOptionsForNode(*DepIdxOpt, false, false, DepEpoch, SnapGens, RebuildDep);
                if (!BuildOpts)
                {
                    Outcome = std::unexpected(std::move(BuildOpts.error()));
                }
                else
                {
                    // Do not deadlock waiting for our own permit inside rebuild: clear permit check for the rebuilt dependency itself,
                    // we synchronize via ActivePermitCount == 0 when publishing the new selected generation below.
                    BuildOpts->AcquirePublicationPermit = nullptr;

                    auto LocalSources = std::make_shared<core::SourceManager>();
                    core::CollectingDiagnosticConsumer LocalCollector;
                    core::DiagnosticEngine LocalDiag(*LocalSources);
                    core::ScopedDiagnosticConsumer LocalSub(LocalDiag, LocalCollector);
                    frontend::FrontendContext LocalFrontend(*LocalSources, LocalDiag);
                    codegen::PackageCompiler Compiler(LocalFrontend);
                    auto ResPtr = std::make_shared<codegen::PackageBuildResult>(Compiler.compilePackage(*BuildOpts));

                    if (ResPtr->Cancelled || Options.Cancel.isCancelled())
                    {
                        Outcome = std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, DepNode.Manifest.Name, "dependency rebuild cancelled"));
                    }
                    else if (!ResPtr->Succeeded || ResPtr->PublishedPackage == nullptr)
                    {
                        auto Diags = LocalCollector.takeDiagnostics();
                        if (!Diags.empty())
                        {
                            Outcome = std::unexpected(std::move(Diags.front()));
                        }
                        else
                        {
                            Outcome = std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, DepNode.Manifest.Name, "dependency source rebuild failed"));
                        }
                    }
                    else
                    {
                        std::array<std::uint8_t, 16> NewUuid{};
                        const auto Span = ResPtr->PublishedPackage->buildUuid();
                        std::copy(Span.begin(), Span.end(), NewUuid.begin());

                        // Wait until no active publication permits hold conflicting views, then update SelectedGenerations and invalidate consumers!
                        {
                            std::unique_lock<std::mutex> Lock(StateMutex);
                            PermitCv.wait(Lock, [&]()
                                          {
                                              return ActivePermitCount == 0U;
                                          });
                            ++GlobalGenEpoch;
                            SelectedGenEntry NewGen;
                            NewGen.InkMetaPath = BuildOpts->OutputInkMetaPath;
                            NewGen.BuildUuid = NewUuid;
                            NewGen.GenerationEpoch = GlobalGenEpoch;
                            NewGen.PinnedBuild = ResPtr;
                            SelectedGenerations[DepNode.Manifest.Name] = std::move(NewGen);

                            // Update the library task outcome for DepIdxOpt and invalidate its reverse dependents.
                            if (const auto TIt = Tasks.find(TaskKey{*DepIdxOpt, false}); TIt != Tasks.end())
                            {
                                TIt->second.State = TaskState::Completed;
                                TIt->second.Outcome.Succeeded = true;
                                TIt->second.Outcome.ReusedFromCache = false;
                                TIt->second.Outcome.Build = ResPtr;
                                TIt->second.Outcome.OutputInkMetaPath = BuildOpts->OutputInkMetaPath;
                                TIt->second.Outcome.OutputCodeArtifactPath = BuildOpts->OutputCodeArtifactPath;
                                TIt->second.CommittedDiagnostics = AttemptDiagnostics{LocalSources, LocalCollector.takeDiagnostics()};
                                TIt->second.HasCommittedDiagnostics = true;
                            }
                            InvalidateReverseDependentsLocked(TaskKey{*DepIdxOpt, false});
                            WorkCv.notify_all();
                        }
                        Outcome = BuildOpts->OutputInkMetaPath;
                    }
                }
            }

            {
                std::lock_guard<std::mutex> SlotLock(Slot->Mutex);
                Slot->Result = Outcome;
                Slot->Done = true;
            }
            Slot->Cv.notify_all();
            return Outcome;
        };

        auto RunLinkStep = [&](const TaskKey& Key, const codegen::PackageBuildResult& BuildRes, AttemptDiagnostics& DiagBatch) -> std::expected<driver::ProgramLinkResult, core::Diagnostic>
        {
            const auto& Node = Graph.Nodes[Key.NodeIndex];
            driver::ProgramLinkRequest LinkReq;
            if (Key.IsExecutableRoot || Node.Manifest.Kind == driver::CrateType::Bin)
            {
                LinkReq.Kind = driver::LinkOutputKind::Executable;
            }
            else if (Node.Manifest.Kind == driver::CrateType::Dylib)
            {
                LinkReq.Kind = driver::LinkOutputKind::DynamicLibrary;
            }
            else
            {
                LinkReq.Kind = driver::LinkOutputKind::StaticLibrary;
            }
            LinkReq.Target = Graph.EffectiveTarget;
            LinkReq.PinnedPackages = BuildRes.PinnedPackages.get();
            LinkReq.PreparedSysroot = ActiveSysroot;
            LinkReq.DebugInfo = Graph.EffectiveProfile.DebugInfo;
            LinkReq.OptLevel = Graph.EffectiveProfile.OptLevel;
            LinkReq.RelocModel = resolveConcreteRelocModel(Graph.EffectiveProfile.RelocModel, Node.Manifest.Kind, Graph.EffectiveTarget.Target);
            LinkReq.CodeModel = Graph.EffectiveProfile.CodeModel;
            LinkReq.StripSymbols = Graph.EffectiveProfile.StripSymbols;
            LinkReq.ExplicitSysroot = Options.ExplicitSysroot;
            LinkReq.NativeToolchainPath = Options.NativeToolchainPath;
            LinkReq.ExecutablePath = Options.ExecutablePath;
            LinkReq.LinkerChoice = Options.LinkerChoice.empty() ? std::string("lld") : Options.LinkerChoice;
            LinkReq.OutputPath = Cache.finalArtifactPath(Node, Graph.EffectiveTarget.NormalizedTriple, Graph.EffectiveProfile.Name, Graph.EffectiveTarget);
            LinkReq.Cancel = Options.Cancel;

            // Gather participating packages & native inputs in TopologicalOrder!
            const std::vector<std::uint32_t> Closure = Graph.transitiveClosure(Key.NodeIndex);
            std::unordered_set<std::uint32_t> ClosureSet(Closure.begin(), Closure.end());
            ClosureSet.insert(Key.NodeIndex);

            std::unordered_map<std::string, SelectedGenEntry> SnapGens;
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                SnapGens = SelectedGenerations;
            }

            for (const std::uint32_t TopoIdx : Graph.TopologicalOrder)
            {
                if (!ClosureSet.contains(TopoIdx))
                {
                    continue;
                }
                const auto& PNode = Graph.Nodes[TopoIdx];
                std::string MetaPath;
                if (TopoIdx == Key.NodeIndex)
                {
                    MetaPath = Cache.packageInkMetaPath(PNode, Graph.EffectiveTarget.NormalizedTriple, Graph.EffectiveProfile.Name, Key.IsExecutableRoot);
                }
                else if (const auto GIt = SnapGens.find(PNode.Manifest.Name); GIt != SnapGens.end())
                {
                    MetaPath = GIt->second.InkMetaPath;
                }
                else if (PNode.isPrebuilt())
                {
                    MetaPath = *PNode.PrebuiltInkMetaPath;
                }
                else
                {
                    MetaPath = Cache.packageInkMetaPath(PNode, Graph.EffectiveTarget.NormalizedTriple, Graph.EffectiveProfile.Name, false);
                }
                LinkReq.ParticipatingPackages.push_back(driver::LinkPackageInput{PNode.Manifest.Name, std::move(MetaPath)});
                if (PNode.ExplicitResourceRoot.has_value())
                {
                    LinkReq.ResourceRoots.PackageNameToDirectory.emplace(PNode.Manifest.Name, *PNode.ExplicitResourceRoot);
                }
                else if (!PNode.isPrebuilt())
                {
                    LinkReq.ResourceRoots.PackageNameToDirectory.emplace(PNode.Manifest.Name, PNode.Manifest.RootDir);
                }
                for (const std::string& Dir : PNode.Manifest.NativeSearchDirs)
                {
                    LinkReq.NativeSearchDirs.push_back(Dir);
                }
                for (const std::string& Lib : PNode.Manifest.NativeLibraries)
                {
                    LinkReq.NativeLibraries.push_back(Lib);
                }
                for (const std::string& Arg : PNode.Manifest.NativeLinkArgs)
                {
                    LinkReq.ExtraLinkerArgs.push_back(Arg);
                }
            }

            // Also include sysroot std.builtin / std.core in ParticipatingPackages if needed and not already present.
            if (ActiveSysroot.has_value())
            {
                auto HasPkg = [&](std::string_view Name)
                {
                    return std::ranges::any_of(LinkReq.ParticipatingPackages, [&](const driver::LinkPackageInput& In)
                                               {
                                                   return In.PackageName == Name;
                                               });
                };
                if ((Node.BootstrapMode == driver::DriverBootstrapMode::Normal || Node.BootstrapMode == driver::DriverBootstrapMode::NoCore) && !HasPkg(core::BuiltinModulePath) && ActiveSysroot->BuiltinInkMetaPath.has_value())
                {
                    LinkReq.ParticipatingPackages.insert(LinkReq.ParticipatingPackages.begin(), driver::LinkPackageInput{std::string(core::BuiltinModulePath), utf8Path(*ActiveSysroot->BuiltinInkMetaPath)});
                }
                if (Node.BootstrapMode == driver::DriverBootstrapMode::Normal && !HasPkg(core::CoreModulePath) && ActiveSysroot->CoreInkMetaPath.has_value())
                {
                    const auto Pos = HasPkg(core::BuiltinModulePath) ? (LinkReq.ParticipatingPackages.begin() + 1) : LinkReq.ParticipatingPackages.begin();
                    LinkReq.ParticipatingPackages.insert(Pos, driver::LinkPackageInput{std::string(core::CoreModulePath), utf8Path(*ActiveSysroot->CoreInkMetaPath)});
                }
            }

            auto LinkSources = std::make_shared<core::SourceManager>();
            core::CollectingDiagnosticConsumer LinkCollector;
            core::DiagnosticEngine LinkDiag(*LinkSources);
            core::ScopedDiagnosticConsumer LinkSub(LinkDiag, LinkCollector);
            driver::ProgramLinker Linker(LinkDiag);

            std::unique_ptr<driver::NativeLinkerInvoker> CustomInvoker = CustomLinkerFactory ? CustomLinkerFactory() : nullptr;
            auto Res = Linker.linkProgram(LinkReq, CustomInvoker.get());
            auto LinkDiags = LinkCollector.takeDiagnostics();
            for (auto& D : LinkDiags)
            {
                DiagBatch.Entries.push_back(std::move(D));
            }
            return Res;
        };

        auto ExecuteSingleTask = [&](const TaskKey& Key, std::uint64_t AttemptEpoch)
        {
            const auto& Node = Graph.Nodes[Key.NodeIndex];
            const auto StartTime = std::chrono::steady_clock::now();

            if (Options.Cancel.isCancelled())
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                ObservedCancel = true;
                StopDispatching = true;
                Tasks.at(Key).State = TaskState::Skipped;
                return;
            }

            if (Node.isPrebuilt())
            {
                // Verify prebuilt generation on disk matches pinned node record!
                auto Reader = inkmeta::InkMetaContainerReader::openFile(*Node.PrebuiltInkMetaPath);
                std::optional<core::Diagnostic> PrebuiltErr;
                if (!Reader)
                {
                    PrebuiltErr = core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, *Node.PrebuiltInkMetaPath, Reader.error().Message);
                }
                else
                {
                    auto Lite = inkmeta::readPackageManifestLite(**Reader, *Node.PrebuiltInkMetaPath, Node.Manifest.Name);
                    if (!Lite)
                    {
                        PrebuiltErr = core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Node.Manifest.Name, Lite.error().Message);
                    }
                    else if (Node.PrebuiltBuildUuid.has_value() && Lite->BuildUuid != *Node.PrebuiltBuildUuid)
                    {
                        PrebuiltErr = core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Node.Manifest.Name, "prebuilt metadata '" + *Node.PrebuiltInkMetaPath + "' generation changed on disk");
                    }
                }
                std::lock_guard<std::mutex> Lock(StateMutex);
                auto& Rec = Tasks.at(Key);
                if (PrebuiltErr.has_value())
                {
                    Rec.State = TaskState::Failed;
                    Rec.Outcome.Succeeded = false;
                    Rec.CommittedDiagnostics.Entries.push_back(std::move(*PrebuiltErr));
                    Rec.HasCommittedDiagnostics = true;
                    if (!Options.KeepGoing)
                    {
                        StopDispatching = true;
                    }
                }
                else
                {
                    Rec.State = TaskState::Completed;
                    Rec.Outcome.Succeeded = true;
                    Rec.Outcome.ReusedFromCache = true;
                    Rec.Outcome.OutputInkMetaPath = *Node.PrebuiltInkMetaPath;
                }
                EnqueueReadyTasksLocked();
                return;
            }

            std::unordered_map<std::string, SelectedGenEntry> SnapGens;
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                SnapGens = SelectedGenerations;
            }

            auto BuildOpts = BuildCompileOptionsForNode(Key.NodeIndex, Key.IsExecutableRoot, true, AttemptEpoch, SnapGens, RebuildDep);
            if (!BuildOpts)
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                FatalSchedulerError = std::move(BuildOpts.error());
                StopDispatching = true;
                Tasks.at(Key).State = TaskState::Failed;
                return;
            }

            std::unique_ptr<codegen::PackageOutputSink> CustomSink = SinkFactory ? SinkFactory(Key.NodeIndex, Key.IsExecutableRoot) : nullptr;
            BuildOpts->IntermediateOutputs = CustomSink.get();

            auto AttemptSources = std::make_shared<core::SourceManager>();
            core::CollectingDiagnosticConsumer AttemptCollector;
            core::DiagnosticEngine AttemptDiag(*AttemptSources);
            core::ScopedDiagnosticConsumer AttemptSub(AttemptDiag, AttemptCollector);
            frontend::FrontendContext AttemptFrontend(*AttemptSources, AttemptDiag);
            codegen::PackageCompiler Compiler(AttemptFrontend);
            auto ResPtr = std::make_shared<codegen::PackageBuildResult>(Compiler.compilePackage(*BuildOpts));
            auto AttemptEntries = AttemptCollector.takeDiagnostics();

            // Check cancellation BEFORE NeedsReschedule!
            if (Options.Cancel.isCancelled() || ResPtr->Cancelled)
            {
                std::lock_guard<std::mutex> Lock(StateMutex);
                ObservedCancel = true;
                StopDispatching = true;
                Tasks.at(Key).State = TaskState::Skipped;
                return;
            }

            if (ResPtr->NeedsReschedule)
            {
                // Discard attempt diagnostics completely and re-queue with bumped epoch!
                std::lock_guard<std::mutex> Lock(StateMutex);
                auto& Rec = Tasks.at(Key);
                ++Rec.RescheduleCount;
                if (Rec.RescheduleCount > 8U)
                {
                    Rec.State = TaskState::Failed;
                    Rec.Outcome.Succeeded = false;
                    Rec.CommittedDiagnostics.Sources = AttemptSources;
                    Rec.CommittedDiagnostics.Entries.push_back(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>({}, Node.Manifest.Name, "exceeded maximum reschedule retries due to concurrent dependency generation changes"));
                    Rec.HasCommittedDiagnostics = true;
                    if (!Options.KeepGoing)
                    {
                        StopDispatching = true;
                    }
                }
                else
                {
                    ++Rec.Epoch;
                    Rec.State = TaskState::Pending;
                    EnqueueReadyTasksLocked();
                }
                return;
            }

            AttemptDiagnostics Batch{AttemptSources, std::move(AttemptEntries)};
            std::optional<std::string> FinalLinkedPath;
            std::vector<std::string> LinkedArtifacts;
            bool OverallSuccess = ResPtr->Succeeded;

            // Execute final link step for selected roots that produce bin / staticlib / dylib!
            const bool ShouldLink = OverallSuccess && !SkipFinalLink && Node.IsSelectedRoot && !Node.IsUnitTestBuild && (Key.IsExecutableRoot || Node.Manifest.Kind == driver::CrateType::StaticLib || Node.Manifest.Kind == driver::CrateType::Dylib);
            if (ShouldLink)
            {
                if (Options.Cancel.isCancelled())
                {
                    std::lock_guard<std::mutex> Lock(StateMutex);
                    ObservedCancel = true;
                    StopDispatching = true;
                    Tasks.at(Key).State = TaskState::Skipped;
                    return;
                }
                auto LinkRes = RunLinkStep(Key, *ResPtr, Batch);
                if (!LinkRes)
                {
                    if (Options.Cancel.isCancelled())
                    {
                        std::lock_guard<std::mutex> Lock(StateMutex);
                        ObservedCancel = true;
                        StopDispatching = true;
                        Tasks.at(Key).State = TaskState::Skipped;
                        return;
                    }
                    Batch.Entries.push_back(std::move(LinkRes.error()));
                    OverallSuccess = false;
                }
                else if (LinkRes->Status == driver::LinkStatus::Cancelled || Options.Cancel.isCancelled())
                {
                    std::lock_guard<std::mutex> Lock(StateMutex);
                    ObservedCancel = true;
                    StopDispatching = true;
                    Tasks.at(Key).State = TaskState::Skipped;
                    return;
                }
                else
                {
                    LinkedArtifacts = std::move(LinkRes->EmittedArtifacts);
                    FinalLinkedPath = Cache.finalArtifactPath(Node, Graph.EffectiveTarget.NormalizedTriple, Graph.EffectiveProfile.Name, Graph.EffectiveTarget);
                }
            }

            const auto EndTime = std::chrono::steady_clock::now();
            const std::uint64_t ElapsedMicros = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(EndTime - StartTime).count());

            // Commit outcome under StateMutex, checking epoch validity and cancellation!
            std::lock_guard<std::mutex> Lock(StateMutex);
            if (Options.Cancel.isCancelled())
            {
                ObservedCancel = true;
                StopDispatching = true;
                Tasks.at(Key).State = TaskState::Skipped;
                return;
            }
            auto& Rec = Tasks.at(Key);
            if (Rec.Epoch != AttemptEpoch)
            {
                // Generation changed while we were running/linking -> discard stale diagnostics & reschedule!
                Rec.State = TaskState::Pending;
                EnqueueReadyTasksLocked();
                return;
            }

            Rec.Outcome.DurationMicros = ElapsedMicros;
            Rec.Outcome.Succeeded = OverallSuccess;
            Rec.Outcome.ReusedFromCache = ResPtr->ReusedIncrementalCache;
            Rec.Outcome.Build = ResPtr;
            Rec.Outcome.OutputInkMetaPath = BuildOpts->OutputInkMetaPath;
            Rec.Outcome.OutputCodeArtifactPath = BuildOpts->OutputCodeArtifactPath;
            Rec.Outcome.FinalLinkedArtifactPath = std::move(FinalLinkedPath);
            Rec.Outcome.LinkedArtifacts = std::move(LinkedArtifacts);
            Rec.CommittedDiagnostics = std::move(Batch);
            Rec.HasCommittedDiagnostics = true;

            if (OverallSuccess)
            {
                Rec.State = TaskState::Completed;
                if (!Key.IsExecutableRoot && ResPtr->PublishedPackage != nullptr)
                {
                    std::array<std::uint8_t, 16> Uuid{};
                    const auto Span = ResPtr->PublishedPackage->buildUuid();
                    std::copy(Span.begin(), Span.end(), Uuid.begin());
                    auto& GenSlot = SelectedGenerations[Node.Manifest.Name];
                    GenSlot.InkMetaPath = BuildOpts->OutputInkMetaPath;
                    GenSlot.BuildUuid = Uuid;
                    GenSlot.GenerationEpoch = ++GlobalGenEpoch;
                    GenSlot.PinnedBuild = ResPtr;
                }
            }
            else
            {
                Rec.State = TaskState::Failed;
                if (!Options.KeepGoing)
                {
                    StopDispatching = true;
                }
            }
            EnqueueReadyTasksLocked();
        };

        // Seed ready queue.
        {
            std::lock_guard<std::mutex> Lock(StateMutex);
            EnqueueReadyTasksLocked();
        }

        const std::uint32_t RequestedJobs = Options.ParallelJobs == 0U ? std::max<std::uint32_t>(1U, std::thread::hardware_concurrency()) : Options.ParallelJobs;
        const std::uint32_t WorkerCount = std::min<std::uint32_t>(RequestedJobs, std::max<std::uint32_t>(1U, static_cast<std::uint32_t>(OrderedTaskKeys.size())));

        auto WorkerMain = [&]()
        {
            while (true)
            {
                TaskKey NextKey{};
                std::uint64_t AttemptEpoch = 0U;
                {
                    std::unique_lock<std::mutex> Lock(StateMutex);
                    WorkCv.wait(Lock, [&]()
                                {
                                    if (!ReadyQueue.empty())
                                    {
                                        return true;
                                    }
                                    if (ActiveWorkers == 0U)
                                    {
                                        return true;
                                    }
                                    return false;
                                });
                    if (ReadyQueue.empty())
                    {
                        return;
                    }
                    NextKey = ReadyQueue.front();
                    ReadyQueue.pop_front();
                    if (StopDispatching || Options.Cancel.isCancelled())
                    {
                        if (Options.Cancel.isCancelled())
                        {
                            ObservedCancel = true;
                            StopDispatching = true;
                        }
                        Tasks.at(NextKey).State = TaskState::Skipped;
                        if (ReadyQueue.empty() && ActiveWorkers == 0U)
                        {
                            WorkCv.notify_all();
                        }
                        continue;
                    }
                    auto& Rec = Tasks.at(NextKey);
                    Rec.State = TaskState::Running;
                    AttemptEpoch = Rec.Epoch;
                    ++ActiveWorkers;
                }

                ExecuteSingleTask(NextKey, AttemptEpoch);

                {
                    std::lock_guard<std::mutex> Lock(StateMutex);
                    --ActiveWorkers;
                    WorkCv.notify_all();
                }
            }
        };

        if (WorkerCount <= 1U)
        {
            WorkerMain();
        }
        else
        {
            std::vector<std::thread> Threads;
            Threads.reserve(WorkerCount);
            for (std::uint32_t I = 0U; I < WorkerCount; ++I)
            {
                Threads.emplace_back(WorkerMain);
            }
            for (auto& T : Threads)
            {
                T.join();
            }
        }

        if (FatalSchedulerError.has_value())
        {
            return std::unexpected(std::move(*FatalSchedulerError));
        }

        FinalResult.Cancelled = ObservedCancel || Options.Cancel.isCancelled();

        // Deliver ONLY committed final-round attempts in deterministic topological order!
        for (const TaskKey& Key : OrderedTaskKeys)
        {
            auto& Rec = Tasks.at(Key);
            if (Rec.HasCommittedDiagnostics)
            {
                deliver(Rec.CommittedDiagnostics);
            }
            FinalResult.Outcomes.push_back(std::move(Rec.Outcome));
        }
        return FinalResult;
    }
} // namespace ink::toolchain::workspace
