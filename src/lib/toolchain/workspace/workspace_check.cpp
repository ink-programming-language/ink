#include "ink/toolchain/workspace/workspace_path.h"
#include "ink/toolchain/workspace/workspace_check.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/name/module_names.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace ink::toolchain::workspace
{
    namespace fs = std::filesystem;

    frontend::preprocessor::PreprocessorStandardOptions buildPreprocOptions(const PackageNode& Node, const ProfileSpec& Profile, const driver::ResolvedTargetSpec& Target, const core::Version& InkVersion)
    {
        frontend::preprocessor::PreprocessorStandardOptions Opts;
        Opts.Target = Target.Target;
        Opts.Mode = Profile.BuildModeValue;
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

    namespace
    {

        std::expected<std::vector<PackageSourceFile>, core::Diagnostic> makeCheckSourceFiles(const PackageNode& Node)
        {
            std::vector<PackageSourceFile> Out;
            Out.reserve(Node.SourceFiles.size());
            INK_TRY_ASSIGN(const auto SrcRoot, packageSourceRoot(Node.Manifest.RootDir, Node.Manifest.SourceRootRelPath));
            for (const std::string& File : Node.SourceFiles)
            {
                const auto Path = core::pathFromUtf8(File);
                if (!Path)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, File, "invalid source path"));
                }
                PackageSourceFile Item;
                Item.PhysicalPath = *Path;
                const fs::path Rel = Item.PhysicalPath.lexically_relative(SrcRoot);
                const std::string FileName = driver::pathToUtf8(Rel.filename());
                Item.IsDirectoryMod = (FileName == core::DirectoryModuleFile);
                std::string ModPath = Node.Manifest.Name;
                fs::path CompBase = Rel.parent_path();
                if (!Item.IsDirectoryMod)
                {
                    CompBase /= Rel.stem();
                }
                for (const auto& Part : CompBase)
                {
                    const std::string Seg = driver::pathToUtf8(Part);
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

        std::atomic<std::uint64_t> NextSnapshotId{1U};

        std::string pathToUtf8(const std::filesystem::path& Path)
        {
            const auto U8 = Path.u8string();
            return std::string(reinterpret_cast<const char*>(U8.data()), U8.size());
        }

        std::expected<std::string, core::Diagnostic> readFileText(const std::filesystem::path& Path)
        {
            std::error_code Ec;
            const auto Size = std::filesystem::file_size(Path, Ec);
            INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, pathToUtf8(Path), Ec.message()));
            INK_RETURN_UNEXPECTED_IF(!core::SourceManager::checkSourceLength(static_cast<std::size_t>(Size)), core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, pathToUtf8(Path), "source file exceeds maximum length"));
            std::ifstream In(Path, std::ios::binary);
            INK_RETURN_UNEXPECTED_IF(!In.is_open(), core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, pathToUtf8(Path), "unable to open source file"));
            std::string Content(static_cast<std::size_t>(Size), '\0');
            if (Size > 0U)
            {
                In.read(Content.data(), static_cast<std::streamsize>(Size));
                INK_RETURN_UNEXPECTED_IF(!In.good() || static_cast<std::uintmax_t>(In.gcount()) != Size, core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, pathToUtf8(Path), "incomplete source file read"));
            }
            return Content;
        }

        std::string canonicalPhysicalKey(const std::filesystem::path& Path, std::string_view FallbackPath)
        {
            if (Path.empty())
            {
                return std::string(FallbackPath);
            }
            std::error_code Ec;
            const auto Weak = std::filesystem::weakly_canonical(Path, Ec);
            return Ec ? pathToUtf8(Path) : pathToUtf8(Weak);
        }

    } // namespace

    SnapshotOriginRef FrozenOriginTable::originOfDecl(hir::DefId Def) const noexcept
    {
        if (const auto It = DeclOrigins.find(Def); It != DeclOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::Decl, Def.ModuleIndex, Def.LocalDefIndex};
    }

    SnapshotOriginRef FrozenOriginTable::originOfReadonlySlot(std::uint32_t SlotId) const noexcept
    {
        if (const auto It = ReadonlySlotOrigins.find(SlotId); It != ReadonlySlotOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::ReadonlySlot, SlotId, 0U};
    }

    SnapshotOriginRef FrozenOriginTable::originOfReadonlyBytes(std::uint32_t BlobId) const noexcept
    {
        if (const auto It = ReadonlyBytesOrigins.find(BlobId); It != ReadonlyBytesOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::ReadonlyBytes, BlobId, 0U};
    }

    SnapshotOriginRef FrozenOriginTable::originOfAttrRecordSlot(std::uint32_t SlotId) const noexcept
    {
        if (const auto It = AttrRecordSlotOrigins.find(SlotId); It != AttrRecordSlotOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::AttrRecordSlot, SlotId, 0U};
    }

    SnapshotOriginRef FrozenOriginTable::originOfCodeFragment(sema::CodeFragmentId Id) const noexcept
    {
        if (const auto It = CodeFragmentOrigins.find(Id); It != CodeFragmentOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::CodeFragment, Id.Index, 0U};
    }

    SnapshotOriginRef FrozenOriginTable::originOfStageView(sema::StageViewId Id) const noexcept
    {
        if (const auto It = StageViewOrigins.find(Id); It != StageViewOrigins.end())
        {
            return It->second;
        }
        return SnapshotOriginRef{SelfSnapshotId, SnapshotOriginKind::StageView, Id.Index, 0U};
    }

    std::expected<PackageCheckRequest, core::Diagnostic> makeCheckRequest(const WorkspaceGraph& Graph, const PackageNode& Node, const BuildPlanOptions& Options, const CheckedPackages& CheckedLibByNode, bool IsExecutableRoot, const std::optional<driver::ResolvedSysroot>& ActiveSysroot)
    {
        auto ResolvedReqCfg = core::resolveRequestConfig(Options.Environment, Node.Manifest.LimitOverrides.rawOverrides(), Options.LimitOverrides.rawOverrides(), Node.Manifest.ManifestPath);
        if (!ResolvedReqCfg)
        {
            return std::unexpected(ResolvedReqCfg.error().toDiagnostic());
        }

        auto Root = core::pathFromUtf8(Node.Manifest.RootDir);
        if (!Root)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::WorkspaceManifestParseFailed>({}, Node.Manifest.ManifestPath, "invalid package root"));
        }
        PackageCheckRequest Req;
        Req.Node.NodeIndex = Node.NodeIndex;
        Req.Node.PackageName = Node.Manifest.Name;
        Req.Node.PackageSemVer = Node.Manifest.Version.toString();
        Req.Node.PackageRootDir = *Root;
        Req.Node.BootstrapMode = Node.BootstrapMode;
        Req.Node.IsExecutableRoot = IsExecutableRoot;
        Req.Node.IsUnitTestBuild = Node.IsUnitTestBuild;
        auto Sources = makeCheckSourceFiles(Node);
        if (!Sources)
        {
            return std::unexpected(std::move(Sources.error()));
        }
        Req.Node.SourceFiles = std::move(*Sources);
        Req.Node.DirectDepIndices = Node.DirectDepIndices;
        Req.Node.ComptimeFileRequest = Node.Manifest.ComptimeFileRequest;
        Req.Node.PackageResourceRoots.emplace(Node.Manifest.Name, Node.Manifest.RootDir);

        // Collect transitive closure dependencies (both in-memory CheckedPackage and prebuilt .inkmeta).
        const std::vector<std::uint32_t> Closure = Graph.transitiveClosure(Node.NodeIndex);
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
                Ext.InkMetaPath = driver::pathToUtf8(*ActiveSysroot->BuiltinInkMetaPath);
                Ext.IsDirect = true;
                Req.ExternalMetadataDeps.push_back(std::move(Ext));
            }
            if (Node.BootstrapMode == driver::DriverBootstrapMode::Normal && !Graph.findNode(core::CoreModulePath).has_value() && ActiveSysroot->CoreInkMetaPath.has_value())
            {
                ExternalMetadataDep Ext;
                Ext.PackageName = std::string(core::CoreModulePath);
                Ext.InkMetaPath = driver::pathToUtf8(*ActiveSysroot->CoreInkMetaPath);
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

        return Req;
    }

    struct CheckedPackage::Storage
    {
            SnapshotIdentity Identity;
            std::string PackageName;
            std::string PackageRootDir;
            sema::BootstrapMode Mode = sema::BootstrapMode::Normal;
            // Pin transitive dependencies first so their ASTs and sessions outlive this session.
            std::vector<std::shared_ptr<const CheckedPackage>> PinnedDependencies;
            std::unique_ptr<inkmeta::PackageStoreRegistry> MountedMetadataRegistry;
            std::vector<ExternalMetadataDep> PinnedMetadataDeps;
            std::shared_ptr<core::SourceManager> Sources;
            std::unique_ptr<core::CollectingDiagnosticConsumer> Collector;
            std::unique_ptr<core::DiagnosticEngine> Diagnostics;
            std::unique_ptr<core::ScopedDiagnosticConsumer> Subscription;
            std::unique_ptr<frontend::FrontendContext> Frontend;
            std::optional<target::TargetContext> Target;
            std::vector<frontend::parser::ParsedUnit> ParsedUnits;
            std::unique_ptr<sema::SemaContext> Context;
            std::shared_ptr<CrossSessionIdentityMap> IdentityMap;
            std::unique_ptr<sema::SemaSession> Session;
            sema::SemaCompileOutput SealedOutput;
            std::vector<std::string> ModulePaths;
            std::vector<std::string> IntermediateDirectories;
            FrozenOriginTable FrozenOrigins;
    };

    CheckedPackage::CheckedPackage(std::unique_ptr<Storage> Impl)
        : Impl(std::move(Impl))
    {
    }

    CheckedPackage::~CheckedPackage() = default;

    const SnapshotIdentity& CheckedPackage::identity() const noexcept
    {
        return Impl->Identity;
    }

    std::string_view CheckedPackage::packageName() const noexcept
    {
        return Impl->PackageName;
    }

    std::string_view CheckedPackage::packageRootDir() const noexcept
    {
        return Impl->PackageRootDir;
    }

    sema::BootstrapMode CheckedPackage::bootstrapMode() const noexcept
    {
        return Impl->Mode;
    }

    const target::TargetContext& CheckedPackage::target() const noexcept
    {
        return *Impl->Target;
    }

    const core::SourceManager& CheckedPackage::sourceManager() const noexcept
    {
        return *Impl->Sources;
    }

    const sema::SemaSession& CheckedPackage::session() const noexcept
    {
        return *Impl->Session;
    }

    std::span<const std::string> CheckedPackage::modulePaths() const noexcept
    {
        return Impl->ModulePaths;
    }

    std::span<const std::string> CheckedPackage::intermediateDirectories() const noexcept
    {
        return Impl->IntermediateDirectories;
    }

    std::span<const std::shared_ptr<const CheckedPackage>> CheckedPackage::pinnedDependencies() const noexcept
    {
        return Impl->PinnedDependencies;
    }

    std::span<const ExternalMetadataDep> CheckedPackage::pinnedMetadataDeps() const noexcept
    {
        return Impl->PinnedMetadataDeps;
    }

    const FrozenOriginTable& CheckedPackage::frozenOrigins() const noexcept
    {
        return Impl->FrozenOrigins;
    }

    std::shared_ptr<const CheckedPackage> CheckedPackage::findSnapshotInClosure(std::uint64_t SnapshotId) const noexcept
    {
        return Impl->IdentityMap->findMountedSnapshot(SnapshotId);
    }

    const hir::HirModule* CheckedPackage::findHirModule(std::string_view CanonicalPath) const noexcept
    {
        for (const auto& Mod : Impl->SealedOutput.HirModules)
        {
            if (Mod != nullptr && Mod->canonicalPath() == CanonicalPath)
            {
                return Mod.get();
            }
        }
        return nullptr;
    }

    PackageCheckOutcome WorkspaceChecker::checkPackage(const PackageCheckRequest& Request)
    {
        PackageCheckOutcome Outcome;
        Outcome.NodeIndex = Request.Node.NodeIndex;
        Outcome.PackageName = Request.Node.PackageName;

        if (Request.Cancel.isCancelled())
        {
            Outcome.Cancelled = true;
            return Outcome;
        }

        auto Store = std::make_unique<CheckedPackage::Storage>();
        Store->Identity = SnapshotIdentity{NextSnapshotId.fetch_add(1U, std::memory_order_relaxed), Request.Node.PackageName};
        Store->PackageName = Request.Node.PackageName;
        Store->PackageRootDir = pathToUtf8(Request.Node.PackageRootDir);
        Store->Mode = toSemaBootstrapMode(Request.Node.BootstrapMode);
        Store->Sources = std::make_shared<core::SourceManager>();
        Store->Collector = std::make_unique<core::CollectingDiagnosticConsumer>();
        Store->Diagnostics = std::make_unique<core::DiagnosticEngine>(*Store->Sources);
        Store->Subscription = std::make_unique<core::ScopedDiagnosticConsumer>(*Store->Diagnostics, *Store->Collector);
        Store->Frontend = std::make_unique<frontend::FrontendContext>(*Store->Sources, *Store->Diagnostics, Request.FrontendLimits);
        Outcome.DiagnosticSources = Store->Sources;

        if (Request.Target == nullptr)
        {
            Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>(core::SourceRange{}, "", "WorkspaceChecker::checkPackage requires a valid TargetContext"));
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }
        Store->Target.emplace(*Request.Target);

        Store->PinnedDependencies.assign(Request.PinnedDependencies.begin(), Request.PinnedDependencies.end());

        // Load, tokenize, preprocess, and parse all source files of this package.
        struct LoadedModuleFile
        {
                std::string CanonicalPath;
                std::string PhysicalKey;
                bool IsDirectoryMod = false;
                core::SourceId Source;
                std::size_t UnitIndex = 0;
        };

        std::vector<LoadedModuleFile> LoadedFiles;
        LoadedFiles.reserve(Request.Node.SourceFiles.size());

        if (Request.Preprocessor && Request.Preprocessor->Target != *Store->Target)
        {
            Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidTargetSpec>({}, Request.NormalizedTriple, "preprocessor and package targets differ"));
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }
        const frontend::preprocessor::PreprocessorStandardOptions Defaults{.Target = *Store->Target};
        const auto PreprocEnvRes = frontend::preprocessor::PreprocessorEnvironment::createStandard(Request.Preprocessor ? *Request.Preprocessor : Defaults);
        if (!PreprocEnvRes)
        {
            Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidConfigOverride>(core::SourceRange{}, "target", PreprocEnvRes.error().Message));
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }
        const auto& PreprocEnv = *PreprocEnvRes;

        core::PhysicalFileSet PhysicalFiles;
        bool FrontendOk = true;
        for (const auto& File : Request.Node.SourceFiles)
        {
            if (Request.Cancel.isCancelled())
            {
                Outcome.Cancelled = true;
                return Outcome;
            }
            std::string Content;
            if (File.InMemoryContent.has_value())
            {
                Content = *File.InMemoryContent;
            }
            else
            {
                auto ReadRes = readFileText(File.PhysicalPath);
                if (!ReadRes)
                {
                    Store->Diagnostics->report(std::move(ReadRes.error()));
                    FrontendOk = false;
                    continue;
                }
                const auto Inserted = PhysicalFiles.insert(File.PhysicalPath);
                if (!Inserted || !*Inserted)
                {
                    const auto Name = pathToUtf8(File.PhysicalPath);
                    Store->Diagnostics->report(Inserted ? core::makeDiagnostic<core::DiagnosticKind::SemaModulePhysicalFileAlias>({}, File.CanonicalModulePath, Name) : core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, Name, "unable to compare source file identities"));
                    FrontendOk = false;
                    continue;
                }
                Content = std::move(*ReadRes);
            }
            const std::string DisplayName = File.PhysicalPath.empty() ? (File.CanonicalModulePath + ".ink") : pathToUtf8(File.PhysicalPath);
            const auto Added = Store->Sources->tryAddSource(DisplayName, std::move(Content));
            if (!Added.has_value())
            {
                Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, DisplayName, "failed to register source buffer"));
                FrontendOk = false;
                continue;
            }
            const auto Tokens = frontend::tokenizer::tokenizeSource(*Store->Frontend, *Added);
            if (!Tokens.succeeded())
            {
                FrontendOk = false;
                continue;
            }
            const auto Preproc = frontend::preprocessor::preprocess(*Store->Frontend, Tokens, PreprocEnv);
            if (!Preproc.succeeded())
            {
                FrontendOk = false;
                continue;
            }
            const std::size_t UnitIdx = Store->ParsedUnits.size();
            const auto& Unit = Store->ParsedUnits.emplace_back(frontend::parser::parse(*Store->Frontend, Preproc));
            if (!Unit.Succeeded || Unit.Root == nullptr)
            {
                FrontendOk = false;
                continue;
            }
            LoadedFiles.push_back(LoadedModuleFile{File.CanonicalModulePath, canonicalPhysicalKey(File.PhysicalPath, DisplayName), File.IsDirectoryMod, *Added, UnitIdx});
        }

        if (Request.Cancel.isCancelled())
        {
            Outcome.Cancelled = true;
            return Outcome;
        }
        if (!FrontendOk)
        {
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }

        // Compute concrete module paths and intermediate empty directory modules.
        std::set<std::string> ConcretePaths;
        for (const auto& LF : LoadedFiles)
        {
            ConcretePaths.insert(LF.CanonicalPath);
        }
        std::set<std::string> IntermediateDirs;
        for (const std::string& Path : ConcretePaths)
        {
            std::size_t Pos = Path.find('.');
            while (Pos != std::string::npos)
            {
                const std::string Prefix = Path.substr(0U, Pos);
                if (!ConcretePaths.contains(Prefix))
                {
                    IntermediateDirs.insert(Prefix);
                }
                Pos = Path.find('.', Pos + 1U);
            }
        }
        Store->ModulePaths.assign(ConcretePaths.begin(), ConcretePaths.end());
        Store->IntermediateDirectories.assign(IntermediateDirs.begin(), IntermediateDirs.end());

        // Construct independent SemaContext and SemaSession for this package.
        Store->Context = Request.ValidatedLints != nullptr ? std::make_unique<sema::SemaContext>(*Store->Frontend, Request.SemaLimits, Request.ValidatedLints) : std::make_unique<sema::SemaContext>(*Store->Frontend, Request.SemaLimits);
        sema::SemaSessionOptions SemaOpts;
        SemaOpts.Cancel = Request.Cancel;
        SemaOpts.CurrentPackageName = Request.Node.PackageName;
        SemaOpts.PackageSemVer = Request.Node.PackageSemVer;
        SemaOpts.PackageRootDir = Store->PackageRootDir;
        SemaOpts.IsExecutableRoot = Request.Node.IsExecutableRoot;
        SemaOpts.IsUnitTestBuild = Request.Node.IsUnitTestBuild;
        SemaOpts.PackageResourceRoots = Request.Node.PackageResourceRoots;
        SemaOpts.Mode = Store->Mode;
        SemaOpts.ComptimeFileRequest = sema::PackageFilePermission{Request.Node.ComptimeFileRequest.AllowComptimeAbsIo, Request.Node.ComptimeFileRequest.AllowComptimeOutsideIo};
        for (const auto& [Pkg, Grant] : Request.BuildFileAccess)
        {
            SemaOpts.PackageFileAccess.emplace(Pkg, sema::PackageFilePermission{Grant.AllowComptimeAbsIo, Grant.AllowComptimeOutsideIo});
        }
        SemaOpts.LintOverrides = Request.LintOverrides;
        if (Request.EnforceDirectDependencies || !Request.DirectDependencyNames.empty())
        {
            std::unordered_set<std::string> DirectPkgs(Request.DirectDependencyNames.begin(), Request.DirectDependencyNames.end());
            DirectPkgs.insert(Request.Node.PackageName);
            DirectPkgs.insert("std.builtin");
            if (Store->Mode != sema::BootstrapMode::NoCore && Store->Mode != sema::BootstrapMode::BuildingBuiltin)
            {
                DirectPkgs.insert("std.core");
            }
            SemaOpts.DirectDependencyPackages = std::move(DirectPkgs);
        }
        Store->Session = std::make_unique<sema::SemaSession>(*Store->Context, *Store->Target, std::move(SemaOpts));
        Store->IdentityMap = std::make_shared<CrossSessionIdentityMap>(*Store->Session);

        // Mount external .inkmeta dependencies (both directly requested and inherited from pinned CheckedPackage dependencies).
        {
            std::unordered_map<std::string, ExternalMetadataDep> MergedMetaDeps;
            auto MergeOne = [&](const ExternalMetadataDep& Dep) -> std::expected<void, core::Diagnostic>
            {
                auto It = MergedMetaDeps.find(Dep.PackageName);
                if (It == MergedMetaDeps.end())
                {
                    MergedMetaDeps.emplace(Dep.PackageName, Dep);
                    return {};
                }
                if (Dep.IsDirect)
                {
                    It->second.IsDirect = true;
                }
                if (Dep.ExpectedBuildUuid.has_value())
                {
                    if (It->second.ExpectedBuildUuid.has_value() && *It->second.ExpectedBuildUuid != *Dep.ExpectedBuildUuid)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>(core::SourceRange{}, Dep.PackageName, "conflicting pinned build UUIDs for external metadata dependency '" + Dep.PackageName + "'"));
                    }
                    It->second.ExpectedBuildUuid = Dep.ExpectedBuildUuid;
                }
                return {};
            };
            bool MetaMergeOk = true;
            for (const auto& Pinned : Store->PinnedDependencies)
            {
                if (Pinned == nullptr)
                {
                    continue;
                }
                for (const auto& Inherited : Pinned->pinnedMetadataDeps())
                {
                    ExternalMetadataDep Copy = Inherited;
                    Copy.IsDirect = false;
                    if (auto Res = MergeOne(Copy); !Res)
                    {
                        Store->Diagnostics->report(std::move(Res.error()));
                        MetaMergeOk = false;
                    }
                }
            }
            for (const auto& DirectMeta : Request.ExternalMetadataDeps)
            {
                if (auto Res = MergeOne(DirectMeta); !Res)
                {
                    Store->Diagnostics->report(std::move(Res.error()));
                    MetaMergeOk = false;
                }
            }
            if (!MetaMergeOk)
            {
                Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                return Outcome;
            }
            if (!MergedMetaDeps.empty())
            {
                inkmeta::PackageResourceRootMap ResMap;
                ResMap.PackageNameToDirectory = Request.DependencyResourceRoots;
                for (const auto& [Pkg, Dir] : Request.Node.PackageResourceRoots)
                {
                    ResMap.PackageNameToDirectory.emplace(Pkg, Dir);
                }
                Store->MountedMetadataRegistry = std::make_unique<inkmeta::PackageStoreRegistry>(ResMap);
                std::vector<ExternalMetadataDep> OrderedMetaDeps;
                OrderedMetaDeps.reserve(MergedMetaDeps.size());
                for (auto& [Name, Dep] : MergedMetaDeps)
                {
                    (void)Name;
                    OrderedMetaDeps.push_back(std::move(Dep));
                }
                std::ranges::sort(OrderedMetaDeps, {}, &ExternalMetadataDep::PackageName);

                auto ReportMetaErr = [&](const inkmeta::MetaError& Err, std::string_view Pkg)
                {
                    switch (Err.Kind)
                    {
                    case inkmeta::MetaErrorKind::Io:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>(core::SourceRange{}, Err.ArtifactPath, Err.Message));
                        break;
                    case inkmeta::MetaErrorKind::InvalidRecordPayload:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>(core::SourceRange{}, std::string(Pkg), Err.Message));
                        break;
                    case inkmeta::MetaErrorKind::IncompatibleDependency:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>(core::SourceRange{}, std::string(Pkg), Err.Message));
                        break;
                    case inkmeta::MetaErrorKind::CapacityExceeded:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaCapacityExceeded>(core::SourceRange{}, Err.ArtifactPath, Err.Message));
                        break;
                    case inkmeta::MetaErrorKind::ContainerCorrupted:
                        Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>(core::SourceRange{}, Err.ArtifactPath, Err.Message));
                        break;
                    }
                };

                for (const auto& Dep : OrderedMetaDeps)
                {
                    auto Loaded = Store->MountedMetadataRegistry->loadAndRegisterPackage(Dep.PackageName, Dep.InkMetaPath, Dep.IsDirect);
                    if (!Loaded)
                    {
                        ReportMetaErr(Loaded.error(), Dep.PackageName);
                        Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                        return Outcome;
                    }
                    if (Dep.ExpectedBuildUuid.has_value())
                    {
                        std::array<std::uint8_t, 16> ActualUuid{};
                        const auto Span = (*Loaded)->buildUuid();
                        std::copy(Span.begin(), Span.end(), ActualUuid.begin());
                        if (ActualUuid != *Dep.ExpectedBuildUuid)
                        {
                            Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>(core::SourceRange{}, Dep.PackageName, "mounted prebuilt metadata build UUID does not match pinned generation"));
                            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                            return Outcome;
                        }
                    }
                }
                if (auto Wired = Store->MountedMetadataRegistry->wireAndVerifyAllDependencies(); !Wired)
                {
                    ReportMetaErr(Wired.error(), Request.Node.PackageName);
                    Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                    return Outcome;
                }
                for (const auto& MetaStore : Store->MountedMetadataRegistry->stores())
                {
                    auto Attached = MetaStore->attachModulesToSession(*Store->Session);
                    if (!Attached)
                    {
                        ReportMetaErr(Attached.error(), MetaStore->packageName());
                        Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                        return Outcome;
                    }
                    ExternalMetadataDep PinnedRec;
                    PinnedRec.PackageName = std::string(MetaStore->packageName());
                    PinnedRec.InkMetaPath = std::string(MetaStore->artifactPath());
                    PinnedRec.IsDirect = Store->MountedMetadataRegistry->isDirectDependency(MetaStore->packageName());
                    std::array<std::uint8_t, 16> Uuid{};
                    const auto Span = MetaStore->buildUuid();
                    std::copy(Span.begin(), Span.end(), Uuid.begin());
                    PinnedRec.ExpectedBuildUuid = Uuid;
                    Store->PinnedMetadataDeps.push_back(std::move(PinnedRec));
                }
            }
        }

        if (auto Mount = mountDependencies(*Store->Session, Store->PinnedDependencies, Store->IdentityMap); !Mount)
        {
            Store->Diagnostics->report(std::move(Mount.error()));
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }

        // Register this package's source modules.
        std::vector<sema::ModuleId> PackageModules;
        PackageModules.reserve(LoadedFiles.size());
        for (const auto& LF : LoadedFiles)
        {
            auto ModRes = Store->Session->registerSourceModule(Request.Node.PackageName, LF.CanonicalPath, LF.PhysicalKey, LF.IsDirectoryMod, LF.Source, Store->ParsedUnits[LF.UnitIndex].Root);
            if (!ModRes)
            {
                Store->Diagnostics->report(std::move(ModRes.error()));
                Outcome.Diagnostics = Store->Collector->takeDiagnostics();
                return Outcome;
            }
            PackageModules.push_back(*ModRes);
        }

        // Run real SemaDriver::compilePackage (Phase 0..5 seal, zero codegen/publish/link).
        sema::SemaDriver Driver(*Store->Session);
        Store->SealedOutput = Driver.compilePackage(PackageModules);

        if (Store->SealedOutput.Cancelled || Request.Cancel.isCancelled())
        {
            Outcome.Cancelled = true;
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }
        if (Store->SealedOutput.LoadFailure.has_value())
        {
            const auto& Err = *Store->SealedOutput.LoadFailure;
            if (Err.Kind == sema::ModuleLoadErrorKind::IncompatibleDependency)
            {
                Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>(core::SourceRange{}, Request.Node.PackageName, Err.Message));
            }
            else if (Err.Kind == sema::ModuleLoadErrorKind::InvalidRecordPayload)
            {
                Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>(core::SourceRange{}, Request.Node.PackageName, Err.Message));
            }
            else
            {
                Store->Diagnostics->report(core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>(core::SourceRange{}, Err.ArtifactPath, Err.Message));
            }
            Outcome.Diagnostics = Store->Collector->takeDiagnostics();
            return Outcome;
        }

        if (Store->SealedOutput.TargetFailure)
        {
            const auto& Target = *Store->Target;
            const auto Triple = Request.NormalizedTriple.empty() ? std::string(target::targetArchName(Target.arch())) + "-" + std::string(target::targetOSName(Target.os())) + "-" + std::string(Target.abiEnvironment()) : Request.NormalizedTriple;
            const auto& Failure = *Store->SealedOutput.TargetFailure;
            Store->Diagnostics->report(driver::targetCapabilityDiagnostic(Failure.Source, Failure.Span, Triple, Failure.Description));
        }
        Outcome.Diagnostics = Store->Collector->takeDiagnostics();
        if (!Store->SealedOutput.Succeeded || Store->SealedOutput.TargetFailure)
        {
            // Failure never delivers a snapshot.
            return Outcome;
        }

        Store->FrozenOrigins = Store->IdentityMap->freezeOrigins(Store->Identity.SnapshotId);
        Outcome.Succeeded = true;
        Outcome.Snapshot = std::shared_ptr<const CheckedPackage>(new CheckedPackage(std::move(Store)));
        return Outcome;
    }

    std::vector<PackageCheckOutcome> WorkspaceChecker::checkGraph(const WorkspaceCheckGraph& Graph, const WorkspaceCheckOptions& Options)
    {
        std::vector<PackageCheckOutcome> Outcomes(Graph.Nodes.size());
        std::vector<std::shared_ptr<const CheckedPackage>> Snapshots(Graph.Nodes.size());
        std::vector<bool> NodeFailed(Graph.Nodes.size(), false);

        for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
        {
            const auto& Node = Graph.Nodes[NodeIdx];
            if (Options.Cancel.isCancelled())
            {
                Outcomes[NodeIdx].NodeIndex = NodeIdx;
                Outcomes[NodeIdx].PackageName = Node.PackageName;
                Outcomes[NodeIdx].Cancelled = true;
                NodeFailed[NodeIdx] = true;
                continue;
            }

            // Never fall back to any historical snapshot if an upstream dependency failed.
            // Each edge pins its direct provider. mountDependencies walks the shared DAG once per consumer.
            bool UpstreamFailed = false;
            std::string FailedDepName;
            std::vector<std::shared_ptr<const CheckedPackage>> PinnedDeps;
            PinnedDeps.reserve(Node.DirectDepIndices.size());
            for (const std::uint32_t DepIdx : Node.DirectDepIndices)
            {
                if (NodeFailed[DepIdx] || Snapshots[DepIdx] == nullptr)
                {
                    UpstreamFailed = true;
                    FailedDepName = Graph.Nodes[DepIdx].PackageName;
                    break;
                }
                PinnedDeps.push_back(Snapshots[DepIdx]);
            }
            if (UpstreamFailed)
            {
                Outcomes[NodeIdx].NodeIndex = NodeIdx;
                Outcomes[NodeIdx].PackageName = Node.PackageName;
                Outcomes[NodeIdx].Succeeded = false;
                Outcomes[NodeIdx].Diagnostics.push_back(core::makeDiagnostic<core::DiagnosticKind::WorkspaceDependencyResolutionFailed>(core::SourceRange{}, FailedDepName, "upstream dependency check failed; no snapshot delivered"));
                NodeFailed[NodeIdx] = true;
                continue;
            }

            PackageCheckRequest Req;
            Req.Node = Node;
            Req.PinnedDependencies = std::move(PinnedDeps);
            for (const std::uint32_t DirectDep : Node.DirectDepIndices)
            {
                Req.DirectDependencyNames.push_back(Graph.Nodes[DirectDep].PackageName);
            }
            Req.EnforceDirectDependencies = true;
            Req.Target = Options.Target;
            Req.NormalizedTriple = Options.NormalizedTriple;
            if (const auto It = Options.PackagePreprocessors.find(Node.PackageName); It != Options.PackagePreprocessors.end())
            {
                Req.Preprocessor = It->second;
            }
            Req.FrontendLimits = Options.FrontendLimits;
            Req.SemaLimits = Options.SemaLimits;
            Req.Cancel = Options.Cancel;
            Req.LintOverrides = Options.LintOverrides;
            Req.ValidatedLints = Options.ValidatedLints;
            Req.ExternalMetadataDeps = Options.ExternalMetadataDeps;
            Req.BuildFileAccess = Graph.BuildFileAccess;

            PackageCheckOutcome Res = checkPackage(Req);
            if (Res.Succeeded && Res.Snapshot != nullptr)
            {
                Snapshots[NodeIdx] = Res.Snapshot;
            }
            else
            {
                NodeFailed[NodeIdx] = true;
            }
            Outcomes[NodeIdx] = std::move(Res);
        }

        return Outcomes;
    }
} // namespace ink::toolchain::workspace
