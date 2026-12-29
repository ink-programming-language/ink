#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/frontend/context.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/docgen/doc_builder.h"
#include "ink/toolchain/docgen/doc_model.h"
#include "ink/toolchain/docgen/doc_renderer.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/workspace/workspace_check.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

namespace
{
    namespace fs = std::filesystem;
    namespace ws = ink::toolchain::workspace;
    namespace dg = ink::toolchain::docgen;
    namespace drv = ink::toolchain::driver;

    using ink::core::ColorPolicy;
    using ink::core::Diagnostic;
    using ink::core::DiagnosticKind;
    using ink::core::DiagnosticOutputStyle;
    using ink::core::ToolExitCode;

    fs::path fromUtf8Path(std::string_view Text)
    {
        if (auto Parsed = ink::core::pathFromUtf8(Text))
        {
            return std::move(*Parsed);
        }
        return fs::path(std::string(Text));
    }

    std::string utf8Path(const fs::path& Path)
    {
        const auto U8 = Path.u8string();
        return std::string(reinterpret_cast<const char*>(U8.data()), U8.size());
    }

    std::expected<std::vector<std::string>, std::string> collectUtf8Arguments(int Argc, char** Argv)
    {
#if defined(_WIN32)
        (void)Argc;
        (void)Argv;
        int WideArgc = 0;
        LPWSTR* WideArgv = CommandLineToArgvW(GetCommandLineW(), &WideArgc);
        if (WideArgv == nullptr)
        {
            return std::unexpected("failed to retrieve Windows command line");
        }
        std::vector<std::string> Result;
        Result.reserve(static_cast<std::size_t>(WideArgc));
        for (int I = 0; I < WideArgc; ++I)
        {
            const int Needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, WideArgv[I], -1, nullptr, 0, nullptr, nullptr);
            if (Needed <= 0)
            {
                LocalFree(WideArgv);
                return std::unexpected("command-line argument contains invalid UTF-16");
            }
            std::string Str(static_cast<std::size_t>(Needed - 1), '\0');
            WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, WideArgv[I], -1, Str.data(), Needed, nullptr, nullptr);
            Result.push_back(std::move(Str));
        }
        LocalFree(WideArgv);
        return Result;
#else
        std::vector<std::string> Result;
        Result.reserve(static_cast<std::size_t>(Argc));
        for (int I = 0; I < Argc; ++I)
        {
            Result.emplace_back(Argv[I] != nullptr ? Argv[I] : "");
        }
        return Result;
#endif
    }

    std::optional<fs::path> resolveExecutablePath(std::string_view Argv0)
    {
#if defined(_WIN32)
        std::wstring Buf(32768U, L'\0');
        const DWORD Len = GetModuleFileNameW(nullptr, Buf.data(), static_cast<DWORD>(Buf.size()));
        if (Len > 0U && Len < Buf.size())
        {
            Buf.resize(Len);
            return fs::path(Buf);
        }
#endif
        if (Argv0.empty())
        {
            return std::nullopt;
        }
        std::error_code Ec;
        const fs::path Abs = fs::absolute(fromUtf8Path(Argv0), Ec);
        return Ec ? std::optional<fs::path>(fromUtf8Path(Argv0)) : std::optional<fs::path>(Abs);
    }

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color)
    {
        if (Diags.empty())
        {
            return;
        }
        ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, Color == ColorPolicy::Always);
        if (Style == DiagnosticOutputStyle::Sarif210)
        {
            ErrLog.info("{}", Formatter.formatSarifLog(Diags, "ink-doc", ink::core::DefaultInkVersion.toString(), false));
            return;
        }
        for (const auto& D : Diags)
        {
            ErrLog.info("{}", Formatter.formatDiagnostic(D));
        }
    }

    struct DocCliOptions
    {
            ws::BuildPlanOptions Plan;
            std::optional<std::string> OutDir;
            dg::DocOutputFormat Format = dg::DocOutputFormat::Html;
            bool NoDeps = false;
            bool DocumentPrivateItems = false;
            std::string BaseUrl;
            std::unordered_map<std::string, std::string> ExternHtmlRootUrls;
            bool CheckLinks = false;
            bool OpenBrowser = false;
            DiagnosticOutputStyle ErrorStyle = DiagnosticOutputStyle::Human;
            ColorPolicy Color = ColorPolicy::Auto;
            bool ShowHelp = false;
            bool ShowVersion = false;
    };

    std::string buildHelpText()
    {
        return "Usage: ink-doc [OPTIONS]\n"
               "Options:\n"
               "  -o, --out-dir <DIR>                   Output directory (default <target-dir>/doc)\n"
               "  --format <html|markdown|json>         Documentation output format (default html)\n"
               "  --no-deps                             Generate docs for selected workspace members only\n"
               "  --document-private-items              Include private declarations in documentation\n"
               "  --base-url <URL>                      Base URL prefix for generated HTML links\n"
               "  --extern-html-root-url <PKG=URL>      External documentation base URL for a dependency package\n"
               "  --check-links                         Verify ink: cross-links (INK-L0006) and coverage (INK-L0012)\n"
               "  --open                                Open generated index page in system browser\n"
               "  -p, --package <PKG>                   Select workspace package\n"
               "  --workspace                           Select all workspace members\n"
               "  --manifest-path <PATH>                Explicit path to ink.toml\n"
               "  --target <TRIPLE>                     Target triple\n"
               "  --sysroot <DIR>                       Explicit Ink sysroot directory\n"
               "  --features <LIST>                     Comma-separated features to enable\n"
               "  --all-features                        Enable all features\n"
               "  --no-default-features                 Disable default features\n"
               "  --error-format <human|short|json|sarif> Diagnostic output format\n"
               "  --color <auto|always|never>           Color policy\n"
               "  -h, --help                            Show help\n"
               "  -V, --version                         Show version";
    }

    std::expected<DocCliOptions, Diagnostic> parseArgs(std::span<const std::string> Args, const std::optional<fs::path>& ExePath)
    {
        DocCliOptions Opts;
        Opts.Plan.ExecutablePath = ExePath;
        Opts.Plan.CheckOnly = true;
        Opts.Plan.WriteLockfile = false;

        for (std::size_t I = 0U; I < Args.size(); ++I)
        {
            const std::string_view Arg = Args[I];
            std::string_view Flag = Arg;
            std::optional<std::string_view> InlineVal;
            if (Arg.starts_with("--"))
            {
                if (const std::size_t Eq = Arg.find('='); Eq != std::string_view::npos)
                {
                    Flag = Arg.substr(0U, Eq);
                    InlineVal = Arg.substr(Eq + 1U);
                }
            }
            auto TakeVal = [&]() -> std::expected<std::string_view, Diagnostic>
            {
                if (InlineVal.has_value())
                {
                    return *InlineVal;
                }
                if (I + 1U >= Args.size())
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "missing option value"));
                }
                return std::string_view(Args[++I]);
            };

            if (Flag == "-h" || Flag == "--help")
            {
                Opts.ShowHelp = true;
                return Opts;
            }
            if (Flag == "-V" || Flag == "--version")
            {
                Opts.ShowVersion = true;
                return Opts;
            }
            if (Flag == "-o" || Flag == "--out-dir")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Opts.OutDir = std::string(*V);
            }
            else if (Flag == "--format")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                if (*V == "html")
                {
                    Opts.Format = dg::DocOutputFormat::Html;
                }
                else if (*V == "markdown" || *V == "md")
                {
                    Opts.Format = dg::DocOutputFormat::Markdown;
                }
                else if (*V == "json")
                {
                    Opts.Format = dg::DocOutputFormat::Json;
                }
                else
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "--format", "expected html, markdown, or json"));
                }
            }
            else if (Flag == "--no-deps")
            {
                Opts.NoDeps = true;
            }
            else if (Flag == "--document-private-items")
            {
                Opts.DocumentPrivateItems = true;
            }
            else if (Flag == "--base-url")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Opts.BaseUrl = std::string(*V);
            }
            else if (Flag == "--extern-html-root-url")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                const std::size_t Eq = V->find('=');
                if (Eq == std::string_view::npos || Eq == 0U || Eq + 1U >= V->size())
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "--extern-html-root-url", "expected PKG=URL"));
                }
                Opts.ExternHtmlRootUrls.insert_or_assign(std::string(V->substr(0U, Eq)), std::string(V->substr(Eq + 1U)));
            }
            else if (Flag == "--check-links")
            {
                Opts.CheckLinks = true;
            }
            else if (Flag == "--open")
            {
                Opts.OpenBrowser = true;
            }
            else if (Flag == "-p" || Flag == "--package")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Opts.Plan.SelectedPackages.emplace_back(*V);
            }
            else if (Flag == "--workspace")
            {
                Opts.Plan.AllWorkspaceMembers = true;
            }
            else if (Flag == "--manifest-path")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Opts.Plan.ExplicitManifestPath = std::string(*V);
            }
            else if (Flag == "--target-dir")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Opts.Plan.TargetDir = std::string(*V);
            }
            else if (Flag == "--target")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Opts.Plan.TargetSpec.Triple = std::string(*V);
            }
            else if (Flag == "--sysroot")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                Opts.Plan.ExplicitSysroot = std::string(*V);
            }
            else if (Flag == "--features")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                std::string_view Rest = *V;
                while (!Rest.empty())
                {
                    const std::size_t Comma = Rest.find(',');
                    const std::string_view Part = Comma == std::string_view::npos ? Rest : Rest.substr(0U, Comma);
                    if (!Part.empty())
                    {
                        Opts.Plan.ExtraFeatures.emplace_back(Part);
                    }
                    if (Comma == std::string_view::npos)
                    {
                        break;
                    }
                    Rest.remove_prefix(Comma + 1U);
                }
            }
            else if (Flag == "--all-features")
            {
                Opts.Plan.AllFeatures = true;
            }
            else if (Flag == "--no-default-features")
            {
                Opts.Plan.NoDefaultFeatures = true;
            }
            else if (Flag == "--error-format")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                if (*V == "human")
                {
                    Opts.ErrorStyle = DiagnosticOutputStyle::Human;
                }
                else if (*V == "short")
                {
                    Opts.ErrorStyle = DiagnosticOutputStyle::Short;
                }
                else if (*V == "json")
                {
                    Opts.ErrorStyle = DiagnosticOutputStyle::JsonLines;
                }
                else if (*V == "sarif")
                {
                    Opts.ErrorStyle = DiagnosticOutputStyle::Sarif210;
                }
                else
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "--error-format", "unknown format"));
                }
            }
            else if (Flag == "--color")
            {
                auto V = TakeVal();
                if (!V)
                {
                    return std::unexpected(std::move(V.error()));
                }
                if (*V == "auto")
                {
                    Opts.Color = ColorPolicy::Auto;
                }
                else if (*V == "always")
                {
                    Opts.Color = ColorPolicy::Always;
                }
                else if (*V == "never")
                {
                    Opts.Color = ColorPolicy::Never;
                }
                else
                {
                    return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, "--color", "unknown color policy"));
                }
            }
            else
            {
                return std::unexpected(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidArgument>({}, std::string(Flag), "unknown option"));
            }
        }
        return Opts;
    }

    struct SourceLineCommentStore
    {
            std::vector<std::vector<ink::core::SourceRange>> PerSourceRanges;
            std::vector<dg::DocSourceInput> Inputs;
    };

    SourceLineCommentStore collectLineCommentsForCheckedPackage(const ws::CheckedPackage& Snapshot)
    {
        SourceLineCommentStore Store;
        const auto& SrcMgr = Snapshot.sourceManager();
        const auto& Session = Snapshot.session();

        std::unordered_set<std::uint64_t> SeenSourceIds;
        std::vector<ink::core::SourceId> PackageSources;
        for (const std::string& ModPath : Snapshot.modulePaths())
        {
            const auto ModId = Session.findModuleByPath(ModPath);
            if (!ModId)
            {
                continue;
            }
            const auto* SrcMod = Session.getSourceModule(*ModId);
            if (SrcMod == nullptr || !SrcMod->sourceId().valid())
            {
                continue;
            }
            if (SeenSourceIds.insert(SrcMod->sourceId().value()).second)
            {
                PackageSources.push_back(SrcMod->sourceId());
            }
        }

        Store.PerSourceRanges.reserve(PackageSources.size());
        Store.Inputs.reserve(PackageSources.size());

        ink::core::SourceManager TempSources;
        ink::core::CollectingDiagnosticConsumer Sink;
        ink::core::DiagnosticEngine TempDiag(TempSources);
        ink::core::ScopedDiagnosticConsumer Sub(TempDiag, Sink);
        ink::frontend::FrontendContext Frontend(TempSources, TempDiag);

        for (const ink::core::SourceId OrigId : PackageSources)
        {
            const auto Buf = SrcMgr.findSource(OrigId);
            if (Buf == nullptr || !Buf->hasSourceText())
            {
                continue;
            }
            auto TempId = TempSources.tryAddSource(std::string(Buf->name()), std::string(Buf->text()));
            if (!TempId)
            {
                continue;
            }
            ink::frontend::tokenizer::CollectingLineCommentReceiver CommentRec;
            ink::frontend::tokenizer::TokenizeOptions TokOpts;
            TokOpts.LineComments = &CommentRec;
            static_cast<void>(ink::frontend::tokenizer::tokenizeSource(Frontend, *TempId, TokOpts));

            std::vector<ink::core::SourceRange> Ranges;
            Ranges.reserve(CommentRec.comments().size());
            for (const auto& Rec : CommentRec.comments())
            {
                Ranges.push_back(Rec.Span);
            }
            Store.PerSourceRanges.push_back(std::move(Ranges));
            Store.Inputs.push_back(dg::DocSourceInput{OrigId, Store.PerSourceRanges.back()});
        }
        return Store;
    }
} // namespace

int main(int Argc, char** Argv)
{
    auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger OutLog("ink_doc_stdout", StdoutSink);
    spdlog::logger ErrLog("ink_doc_stderr", StderrSink);
    OutLog.set_pattern("%v");
    ErrLog.set_pattern("%v");

    const auto Collected = collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        ErrLog.info("error: failed to decode command-line arguments as UTF-8");
        return ToolExitCode::InvocationFailed;
    }
    const auto ExePath = resolveExecutablePath((*Collected)[0]);
    std::vector<std::string_view> RawViews;
    for (std::size_t I = 1U; I < Collected->size(); ++I)
    {
        RawViews.emplace_back((*Collected)[I]);
    }
    auto Expanded = drv::ResponseFileExpander::expand(RawViews);
    if (!Expanded)
    {
        ink::core::SourceManager Sources;
        std::vector<Diagnostic> Diags{std::move(Expanded.error())};
        emitDiagnostics(ErrLog, Sources, Diags, DiagnosticOutputStyle::Human, ColorPolicy::Auto);
        return ToolExitCode::InvocationFailed;
    }

    auto OptsRes = parseArgs(*Expanded, ExePath);
    if (!OptsRes)
    {
        ink::core::SourceManager Sources;
        std::vector<Diagnostic> Diags{std::move(OptsRes.error())};
        emitDiagnostics(ErrLog, Sources, Diags, DiagnosticOutputStyle::Human, ColorPolicy::Auto);
        return ToolExitCode::InvocationFailed;
    }
    auto& Opts = *OptsRes;
    if (Opts.ShowVersion)
    {
        OutLog.info("ink-doc {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }
    if (Opts.ShowHelp)
    {
        OutLog.info("{}", buildHelpText());
        return ToolExitCode::Success;
    }

    ink::core::SourceManager DiagSources;
    const std::string Cwd = utf8Path(fs::current_path());
    auto GraphRes = ws::WorkspaceResolver::resolve(Cwd, Opts.Plan);
    if (!GraphRes)
    {
        std::vector<Diagnostic> Diags{std::move(GraphRes.error())};
        emitDiagnostics(ErrLog, DiagSources, Diags, Opts.ErrorStyle, Opts.Color);
        return ToolExitCode::InvocationFailed;
    }
    const auto& Graph = *GraphRes;

    std::unordered_set<std::uint32_t> SelectedSet(Graph.SelectedRootIndices.begin(), Graph.SelectedRootIndices.end());

    // Helper to map PackageNode -> PreprocessorStandardOptions + PackageSourceFile list.
    auto BuildPreproc = [&](const ws::PackageNode& Node) -> ink::frontend::preprocessor::PreprocessorStandardOptions
    {
        ink::frontend::preprocessor::PreprocessorStandardOptions P;
        P.Target = Graph.EffectiveTarget.Target;
        P.Mode = (Graph.EffectiveProfile.BuildModeValue == drv::DriverBuildMode::Release) ? ink::frontend::preprocessor::BuildMode::Release : ink::frontend::preprocessor::BuildMode::Debug;
        P.InkVersion = ink::core::DefaultInkVersion;
        for (const auto& [K, V] : Node.FeatureInputs)
        {
            P.FeatureEntries.emplace_back(K, V);
        }
        std::sort(P.FeatureEntries.begin(), P.FeatureEntries.end());
        for (const auto& [K, V] : Node.EffectiveConfig)
        {
            if (const auto* B = std::get_if<bool>(&V))
            {
                P.ConfigEntries.emplace_back(K, ink::frontend::preprocessor::PreprocessorConfigValue{*B});
            }
            else if (const auto* I = std::get_if<std::int64_t>(&V))
            {
                P.ConfigEntries.emplace_back(K, ink::frontend::preprocessor::PreprocessorConfigValue{*I});
            }
            else if (const auto* S = std::get_if<std::string>(&V))
            {
                P.ConfigEntries.emplace_back(K, ink::frontend::preprocessor::PreprocessorConfigValue{*S});
            }
        }
        return P;
    };

    auto BuildSourceFiles = [](const ws::PackageNode& Node) -> std::vector<ws::PackageSourceFile>
    {
        std::vector<ws::PackageSourceFile> Out;
        const fs::path SrcRoot = fromUtf8Path(Node.Manifest.RootDir) / fromUtf8Path(Node.Manifest.SourceRootRelPath);
        for (const std::string& FileStr : Node.SourceFiles)
        {
            ws::PackageSourceFile Entry;
            Entry.PhysicalPath = fromUtf8Path(FileStr);
            std::error_code Ec;
            const fs::path Rel = fs::relative(Entry.PhysicalPath, SrcRoot, Ec);
            std::string RelStr = Ec ? utf8Path(Entry.PhysicalPath.filename()) : utf8Path(Rel);
            std::replace(RelStr.begin(), RelStr.end(), '\\', '/');
            if (RelStr.ends_with(".ink"))
            {
                RelStr.resize(RelStr.size() - 4U);
            }
            if (RelStr == "mod")
            {
                Entry.CanonicalModulePath = Node.Manifest.Name;
                Entry.IsDirectoryMod = true;
            }
            else if (RelStr.ends_with("/mod"))
            {
                RelStr.resize(RelStr.size() - 4U);
                std::replace(RelStr.begin(), RelStr.end(), '/', '.');
                Entry.CanonicalModulePath = Node.Manifest.Name + "." + RelStr;
                Entry.IsDirectoryMod = true;
            }
            else
            {
                std::replace(RelStr.begin(), RelStr.end(), '/', '.');
                Entry.CanonicalModulePath = Node.Manifest.Name + "." + RelStr;
            }
            Out.push_back(std::move(Entry));
        }
        return Out;
    };

    // Build sysroot metadata deps list for CheckOnly checks.
    std::vector<ws::ExternalMetadataDep> SysrootDeps;
    if (Graph.Sysroot.has_value())
    {
        for (const auto& [PkgName, MetaPath] : Graph.Sysroot->StdPackages)
        {
            ws::ExternalMetadataDep Dep;
            Dep.PackageName = PkgName;
            Dep.InkMetaPath = utf8Path(MetaPath);
            Dep.IsDirect = (PkgName == "std.builtin" || PkgName == "std.core");
            SysrootDeps.push_back(std::move(Dep));
        }
    }

    // Check every source package in topological order and collect CheckedPackage snapshots.
    std::vector<std::shared_ptr<const ws::CheckedPackage>> CheckedSnapshots(Graph.Nodes.size());
    std::vector<SourceLineCommentStore> CommentStores(Graph.Nodes.size());
    std::vector<std::unique_ptr<ink::inkmeta::PackageStoreRegistry>> PrebuiltRegistries(Graph.Nodes.size());
    std::vector<ink::inkmeta::PackageMetadataStore*> PrebuiltStores(Graph.Nodes.size(), nullptr);

    std::vector<Diagnostic> AllDiags;
    bool AnyCheckFailed = false;

    for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
    {
        const ws::PackageNode& Node = Graph.Nodes[NodeIdx];
        if (Node.isPrebuilt())
        {
            if (Node.PrebuiltInkMetaPath.has_value())
            {
                auto Reg = std::make_unique<ink::inkmeta::PackageStoreRegistry>();
                auto StoreRes = Reg->loadAndRegisterPackage(Node.Manifest.Name, *Node.PrebuiltInkMetaPath);
                if (StoreRes)
                {
                    PrebuiltStores[NodeIdx] = *StoreRes;
                    PrebuiltRegistries[NodeIdx] = std::move(Reg);
                }
            }
            continue;
        }

        ws::PackageCheckRequest Req;
        Req.Node.NodeIndex = NodeIdx;
        Req.Node.PackageName = Node.Manifest.Name;
        Req.Node.PackageSemVer = Node.Manifest.Version.toString();
        Req.Node.PackageRootDir = fromUtf8Path(Node.Manifest.RootDir);
        Req.Node.SourceFiles = BuildSourceFiles(Node);
        Req.Node.BootstrapMode = Node.BootstrapMode;
        Req.Node.IsExecutableRoot = (Node.Manifest.Kind == drv::CrateType::Bin);
        Req.Target = &Graph.EffectiveTarget.Target;
        Req.NormalizedTriple = Graph.EffectiveTarget.NormalizedTriple;
        Req.Preprocessor = BuildPreproc(Node);
        Req.ExternalMetadataDeps = SysrootDeps;
        Req.BuildFileAccess = Graph.BuildFileAccess;
        Req.EnforceDirectDependencies = true;
        for (const std::uint32_t DepIdx : Node.DirectDepIndices)
        {
            Req.DirectDependencyNames.push_back(Graph.Nodes[DepIdx].Manifest.Name);
            if (CheckedSnapshots[DepIdx] != nullptr)
            {
                Req.PinnedDependencies.push_back(CheckedSnapshots[DepIdx]);
            }
            else if (Graph.Nodes[DepIdx].PrebuiltInkMetaPath.has_value())
            {
                ws::ExternalMetadataDep Dep;
                Dep.PackageName = Graph.Nodes[DepIdx].Manifest.Name;
                Dep.InkMetaPath = *Graph.Nodes[DepIdx].PrebuiltInkMetaPath;
                Dep.IsDirect = true;
                Req.ExternalMetadataDeps.push_back(std::move(Dep));
            }
        }

        auto Outcome = ws::WorkspaceChecker::checkPackage(Req);
        if (!Outcome.Succeeded || Outcome.Snapshot == nullptr)
        {
            AnyCheckFailed = true;
            if (Outcome.DiagnosticSources != nullptr)
            {
                emitDiagnostics(ErrLog, *Outcome.DiagnosticSources, Outcome.Diagnostics, Opts.ErrorStyle, Opts.Color);
            }
            else
            {
                emitDiagnostics(ErrLog, DiagSources, Outcome.Diagnostics, Opts.ErrorStyle, Opts.Color);
            }
            continue;
        }
        CheckedSnapshots[NodeIdx] = std::move(Outcome.Snapshot);
        CommentStores[NodeIdx] = collectLineCommentsForCheckedPackage(*CheckedSnapshots[NodeIdx]);
    }

    if (AnyCheckFailed)
    {
        return ToolExitCode::CheckFailed;
    }

    // Pass 1: Build index models for ALL packages in closure so cross-package ink: links can resolve even under --no-deps.
    dg::DocBuildOptions IndexOpts;
    IndexOpts.IncludePrivateItems = Opts.DocumentPrivateItems;
    IndexOpts.CheckCrossLinks = false;
    IndexOpts.ExternHtmlRootUrls = Opts.ExternHtmlRootUrls;

    std::vector<dg::DocPackageModel> AllIndexModels;
    AllIndexModels.reserve(Graph.TopologicalOrder.size());
    for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
    {
        if (CheckedSnapshots[NodeIdx] != nullptr)
        {
            const auto& Snap = *CheckedSnapshots[NodeIdx];
            dg::DocCommentExtractor Extractor(Snap.sourceManager(), CommentStores[NodeIdx].Inputs);
            dg::DocModelBuilder Builder(&Extractor);
            std::vector<ink::sema::ModuleId> ModIds;
            for (const std::string& MP : Snap.modulePaths())
            {
                if (auto M = Snap.session().findModuleByPath(MP))
                {
                    ModIds.push_back(*M);
                }
            }
            // Note: SemaSession inside CheckedPackage is const; we cast away const only for read-only lazy cache lookups inside buildFromSession.
            auto ModelRes = Builder.buildFromSession(const_cast<ink::sema::SemaSession&>(Snap.session()), ModIds, IndexOpts);
            if (ModelRes)
            {
                AllIndexModels.push_back(std::move(*ModelRes));
            }
            else
            {
                AllDiags.push_back(std::move(ModelRes.error()));
            }
        }
        else if (PrebuiltStores[NodeIdx] != nullptr)
        {
            dg::DocModelBuilder Builder(nullptr);
            auto ModelRes = Builder.buildFromMetadata(*PrebuiltStores[NodeIdx], IndexOpts, nullptr);
            if (ModelRes)
            {
                AllIndexModels.push_back(std::move(*ModelRes));
            }
            else
            {
                AllDiags.push_back(std::move(ModelRes.error()));
            }
        }
    }

    // Pass 2: Build final models for rendered packages with full TargetIndexes and cross-link validation.
    dg::DocBuildOptions FinalOpts;
    FinalOpts.IncludePrivateItems = Opts.DocumentPrivateItems;
    FinalOpts.CheckCrossLinks = Opts.CheckLinks;
    FinalOpts.ExternHtmlRootUrls = Opts.ExternHtmlRootUrls;
    FinalOpts.TargetIndexes = AllIndexModels;

    std::vector<dg::DocPackageModel> RenderPackages;
    for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
    {
        if (Opts.NoDeps && !SelectedSet.contains(NodeIdx))
        {
            continue;
        }
        if (CheckedSnapshots[NodeIdx] != nullptr)
        {
            const auto& Snap = *CheckedSnapshots[NodeIdx];
            dg::DocCommentExtractor Extractor(Snap.sourceManager(), CommentStores[NodeIdx].Inputs);
            dg::DocModelBuilder Builder(&Extractor);
            std::vector<ink::sema::ModuleId> ModIds;
            for (const std::string& MP : Snap.modulePaths())
            {
                if (auto M = Snap.session().findModuleByPath(MP))
                {
                    ModIds.push_back(*M);
                }
            }
            auto ModelRes = Builder.buildFromSession(const_cast<ink::sema::SemaSession&>(Snap.session()), ModIds, FinalOpts);
            if (!ModelRes)
            {
                AllDiags.push_back(std::move(ModelRes.error()));
                continue;
            }
            RenderPackages.push_back(std::move(*ModelRes));
        }
        else if (PrebuiltStores[NodeIdx] != nullptr)
        {
            dg::DocModelBuilder Builder(nullptr);
            auto ModelRes = Builder.buildFromMetadata(*PrebuiltStores[NodeIdx], FinalOpts, nullptr);
            if (!ModelRes)
            {
                AllDiags.push_back(std::move(ModelRes.error()));
                continue;
            }
            RenderPackages.push_back(std::move(*ModelRes));
        }
    }

    // Check links & coverage gaps when --check-links is enabled (INK-L0006 & INK-L0012).
    if (Opts.CheckLinks)
    {
        for (const auto& Pkg : RenderPackages)
        {
            for (const auto& Item : Pkg.Items)
            {
                for (const auto& Bad : Item.InvalidLinkDetails)
                {
                    AllDiags.push_back(ink::core::makeDiagnostic<DiagnosticKind::ToolDocBrokenLink>({}, Bad.TargetText, Item.CanonicalPath));
                }
                for (const auto& Unv : Item.UnverifiedLinks)
                {
                    AllDiags.push_back(ink::core::makeDiagnostic<DiagnosticKind::ToolDocCheckIncomplete>({}, Item.CanonicalPath, Unv.Reason));
                }
            }
            for (const auto& UnvItem : Pkg.UnverifiedItems)
            {
                AllDiags.push_back(ink::core::makeDiagnostic<DiagnosticKind::ToolDocCheckIncomplete>({}, Pkg.PackageName, "documentation body unavailable for unverified item (" + std::to_string(UnvItem.size()) + " key bytes)"));
            }
        }
    }

    // Determine output directory and render documentation.
    std::string OutDir;
    if (Opts.OutDir.has_value())
    {
        OutDir = *Opts.OutDir;
    }
    else if (!Opts.Plan.TargetDir.empty())
    {
        OutDir = utf8Path(fromUtf8Path(Opts.Plan.TargetDir) / "doc");
    }
    else
    {
        OutDir = utf8Path(fromUtf8Path(Graph.RootSpec.WorkspaceRootDir) / "target" / "doc");
    }

    auto Renderer = dg::createDocRenderer(Opts.Format, Opts.ExternHtmlRootUrls);
    if (auto RenderRes = Renderer->render(RenderPackages, OutDir, Opts.BaseUrl); !RenderRes)
    {
        AllDiags.push_back(std::move(RenderRes.error()));
    }

    if (!AllDiags.empty())
    {
        emitDiagnostics(ErrLog, DiagSources, AllDiags, Opts.ErrorStyle, Opts.Color);
        return ToolExitCode::CheckFailed;
    }

    OutLog.info("Generated documentation for {} package(s) in {}", RenderPackages.size(), OutDir);

    if (Opts.OpenBrowser && Opts.Format == dg::DocOutputFormat::Html)
    {
        const fs::path IndexPath = fromUtf8Path(OutDir) / "index.html";
#if defined(_WIN32)
        ShellExecuteW(nullptr, L"open", IndexPath.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
    }

    return ToolExitCode::Success;
}
