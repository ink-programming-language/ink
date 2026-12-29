#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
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

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color)
    {
        if (Diags.empty())
        {
            return;
        }
        ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, ink::toolchain::cli::useColor(Style, Color));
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

    std::expected<DocCliOptions, Diagnostic> parseArgs(std::span<const std::string> Args, const std::optional<fs::path>& ExePath, ink::toolchain::cli::CommonOptions& Common)
    {
        DocCliOptions Opts;
        Opts.Plan.ExecutablePath = ExePath;
        Opts.Plan.CheckOnly = true;
        Opts.Plan.WriteLockfile = false;
        ws::WorkspacePlanParseState PlanState;

        ws::WorkspacePlanRegisterOptions WsOpts;
        WsOpts.IncludeProfile = false;
        WsOpts.IncludeBuildControls = false;
        WsOpts.IncludeTargetCpuAndFeatures = false;
        WsOpts.IncludeCodegen = false;
        WsOpts.IncludeConfigAndLimits = false;
        WsOpts.IncludeLintOverrides = false;
        WsOpts.IncludeLinker = false;
        WsOpts.IncludeNativeToolchain = false;

        static constexpr ink::toolchain::cli::Choice<dg::DocOutputFormat> Formats[] = {
            {"html", dg::DocOutputFormat::Html},
            {"markdown", dg::DocOutputFormat::Markdown},
            {"md", dg::DocOutputFormat::Markdown},
            {"json", dg::DocOutputFormat::Json},
        };

        ink::toolchain::cli::OptionParser Parser("Usage: ink-doc [OPTIONS]");
        ink::toolchain::cli::registerCommonOptions(Parser, Common);
        ws::registerWorkspacePlanOptions(Parser, Opts.Plan, PlanState, WsOpts);
        Parser.optionalString("-o,--out-dir", "<DIR>", Opts.OutDir, "Output directory");
        Parser.choice("--format", "<html|markdown|json>", Formats, Opts.Format, "Documentation output format");
        Parser.flag("--no-deps", Opts.NoDeps, "Generate docs for selected workspace members only");
        Parser.flag("--document-private-items", Opts.DocumentPrivateItems, "Include private declarations in documentation");
        Parser.string("--base-url", "<URL>", Opts.BaseUrl, "Base URL prefix for generated HTML links");
        Parser.keyValueMap("--extern-html-root-url", "<PKG=URL>", Opts.ExternHtmlRootUrls, "External documentation base URL for dependency package");
        Parser.flag("--check-links", Opts.CheckLinks, "Verify ink: cross-links and coverage");
        Parser.flag("--open", Opts.OpenBrowser, "Open generated index page in system browser");

        auto Parsed = Parser.parse(Args, ink::toolchain::cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        if (!Parsed)
        {
            return std::unexpected(std::move(Parsed.error()));
        }
        if (!Parsed->Positionals.empty())
        {
            return std::unexpected(ink::toolchain::cli::invalidOption(Parsed->Positionals.front(), "unexpected positional argument"));
        }
        if (auto Valid = Common.validate(); !Valid)
        {
            return std::unexpected(std::move(Valid.error()));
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

    const auto Collected = ink::toolchain::cli::collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        ErrLog.info("error: failed to decode command-line arguments as UTF-8");
        return ToolExitCode::InvocationFailed;
    }
    const auto ExePath = ink::toolchain::cli::resolveExecutablePath((*Collected)[0]);
    ink::toolchain::cli::CommonOptions Common;
    auto OptsRes = parseArgs(std::span<const std::string>(*Collected).subspan(1U), ExePath, Common);
    if (!OptsRes)
    {
        ink::core::SourceManager Sources;
        std::vector<Diagnostic> Diags{std::move(OptsRes.error())};
        emitDiagnostics(ErrLog, Sources, Diags, Common.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }
    auto& Opts = *OptsRes;
    if (Common.ShowVersion)
    {
        OutLog.info("ink-doc {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }
    if (Common.ShowHelp)
    {
        OutLog.info("{}", buildHelpText());
        return ToolExitCode::Success;
    }

    ink::core::SourceManager DiagSources;
    auto WorkingDirectory = ink::toolchain::cli::currentDirectory();
    if (!WorkingDirectory)
    {
        emitDiagnostics(ErrLog, DiagSources, std::span(&WorkingDirectory.error(), 1U), Common.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }
    const auto& Cwd = *WorkingDirectory;
    auto GraphRes = ws::WorkspaceResolver::resolve(Cwd, Opts.Plan);
    if (!GraphRes)
    {
        std::vector<Diagnostic> Diags{std::move(GraphRes.error())};
        emitDiagnostics(ErrLog, DiagSources, Diags, Common.ErrorStyle, Common.Color);
        return ToolExitCode::InvocationFailed;
    }
    const auto& Graph = *GraphRes;

    std::unordered_set<std::uint32_t> SelectedSet(Graph.SelectedRootIndices.begin(), Graph.SelectedRootIndices.end());

    // Check every source package in topological order and collect CheckedPackage snapshots.
    ws::CheckedPackages CheckedSnapshots;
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

        auto Request = ws::makeCheckRequest(Graph, Node, Opts.Plan, CheckedSnapshots, Node.Manifest.Kind == drv::CrateType::Bin, Graph.Sysroot);
        if (!Request)
        {
            const std::vector<Diagnostic> Errors{std::move(Request.error())};
            emitDiagnostics(ErrLog, DiagSources, Errors, Common.ErrorStyle, Common.Color);
            return ToolExitCode::InvocationFailed;
        }
        auto Outcome = ws::WorkspaceChecker::checkPackage(*Request);
        if (!Outcome.Succeeded || Outcome.Snapshot == nullptr)
        {
            AnyCheckFailed = true;
            if (Outcome.DiagnosticSources != nullptr)
            {
                emitDiagnostics(ErrLog, *Outcome.DiagnosticSources, Outcome.Diagnostics, Common.ErrorStyle, Common.Color);
            }
            else
            {
                emitDiagnostics(ErrLog, DiagSources, Outcome.Diagnostics, Common.ErrorStyle, Common.Color);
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
        OutDir = ink::toolchain::driver::pathToUtf8(ink::core::validatedPath(Opts.Plan.TargetDir) / "doc");
    }
    else
    {
        OutDir = ink::toolchain::driver::pathToUtf8(ink::core::validatedPath(Graph.RootSpec.WorkspaceRootDir) / "target" / "doc");
    }

    auto Renderer = dg::createDocRenderer(Opts.Format, Opts.ExternHtmlRootUrls);
    if (auto RenderRes = Renderer->render(RenderPackages, OutDir, Opts.BaseUrl); !RenderRes)
    {
        AllDiags.push_back(std::move(RenderRes.error()));
    }

    if (!AllDiags.empty())
    {
        emitDiagnostics(ErrLog, DiagSources, AllDiags, Common.ErrorStyle, Common.Color);
        return ToolExitCode::CheckFailed;
    }

    OutLog.info("Generated documentation for {} package(s) in {}", RenderPackages.size(), OutDir);

    if (Opts.OpenBrowser && Opts.Format == dg::DocOutputFormat::Html)
    {
        const fs::path IndexPath = ink::core::validatedPath(OutDir) / "index.html";
#if defined(_WIN32)
        ShellExecuteW(nullptr, L"open", IndexPath.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
    }

    return ToolExitCode::Success;
}
