#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/line_index.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/subprocess.h"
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
#include <spdlog/sinks/ostream_sink.h>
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
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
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

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color, bool SuppressSarif = false)
    {
        const ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, ink::toolchain::cli::useColor(Style, Color));
        for (const auto& Line : Formatter.formatBatch(Diags, "ink-doc", ink::core::DefaultInkVersion.toString(), false, SuppressSarif))
        {
            ErrLog.info("{}", Line);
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
            std::string HelpText;
    };

    std::expected<DocCliOptions, Diagnostic> parseArgs(std::span<const std::string> Args, const std::optional<fs::path>& ExePath, ink::toolchain::cli::CommonOptions& Common)
    {
        ink::toolchain::cli::prescanDiagnosticFormat(Args, Common.ErrorStyle, Common.Color);
        DocCliOptions Opts;
        Opts.Plan.ExecutablePath = ExePath;
        Opts.Plan.CheckOnly = true;
        Opts.Plan.WriteLockfile = false;
        ws::WorkspacePlanParseState PlanState;

        ws::WorkspacePlanRegisterOptions WsOpts;
        WsOpts.IncludeCodegen = false;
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
        Parser.optionalString("-o,--out-dir", "<DIR>", Opts.OutDir, "Output directory (default <target-dir>/doc)");
        Parser.choice("--format", "<html|markdown|json>", Formats, Opts.Format, "Documentation output format (default html)");
        Parser.flag("--no-deps", Opts.NoDeps, "Generate docs for selected workspace members only");
        Parser.flag("--document-private-items", Opts.DocumentPrivateItems, "Include private declarations in documentation");
        Parser.string("--base-url", "<URL>", Opts.BaseUrl, "Base URL prefix for generated HTML links");
        Parser.keyValueMap("--extern-html-root-url", "<PKG=URL>", Opts.ExternHtmlRootUrls, "External documentation base URL for dependency package");
        Parser.flag("--check-links", Opts.CheckLinks, "Verify ink: cross-links (INK-L0006) and coverage (INK-L0012)");
        Parser.flag("--open", Opts.OpenBrowser, "Open generated index page in system browser");

        Opts.HelpText = Parser.helpText();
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
        OutLog.info("{}", Opts.HelpText);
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
        return ink::core::mergeBatchExitCode(Diags, false, true);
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
                else
                {
                    AnyCheckFailed = true;
                    AllDiags.push_back(ink::inkmeta::metaErrorToDiagnostic(StoreRes.error()));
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
                ink::core::importDiagnosticsFromSourceManager(DiagSources, *Outcome.DiagnosticSources, Outcome.Diagnostics, AllDiags);
            }
            else
            {
                AllDiags.insert(AllDiags.end(), Outcome.Diagnostics.begin(), Outcome.Diagnostics.end());
            }
            continue;
        }
        CheckedSnapshots[NodeIdx] = std::move(Outcome.Snapshot);
        CommentStores[NodeIdx] = collectLineCommentsForCheckedPackage(*CheckedSnapshots[NodeIdx]);
    }

    if (AnyCheckFailed)
    {
        emitDiagnostics(ErrLog, DiagSources, AllDiags, Common.ErrorStyle, Common.Color);
        return ink::core::mergeBatchExitCode(AllDiags, false, true);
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
            auto ModelRes = Builder.buildFromSession(Snap.session(), ModIds, IndexOpts);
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
            auto ModelRes = Builder.buildFromSession(Snap.session(), ModIds, FinalOpts);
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

    // Check links & coverage gaps when --check-links is enabled (INK-L0006 & INK-L0012), mapping MarkdownSpan back to original source file spans.
    if (Opts.CheckLinks)
    {
        std::unordered_map<std::string, const ws::CheckedPackage*> SnapshotByPkg;
        for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
        {
            if (CheckedSnapshots[NodeIdx] != nullptr)
            {
                SnapshotByPkg.emplace(Graph.Nodes[NodeIdx].Manifest.Name, CheckedSnapshots[NodeIdx].get());
            }
        }
        std::unordered_map<std::string, ink::core::SourceId> ImportedSourceIds;
        const auto MapDocLinkSpan = [&](const std::string& PkgName, const dg::DocBody& Body, ink::core::SourceRange MdSpan) -> std::pair<ink::core::SourceId, ink::core::SourceRange>
        {
            if (!Body.OriginalSource.has_value() || Body.OriginalLines.empty())
            {
                return {};
            }
            const auto SnapIt = SnapshotByPkg.find(PkgName);
            if (SnapIt == SnapshotByPkg.end() || SnapIt->second == nullptr)
            {
                return {};
            }
            const auto Buf = SnapIt->second->sourceManager().findSource(*Body.OriginalSource);
            if (Buf == nullptr)
            {
                return {};
            }
            ink::core::SourceId DestSrc;
            const std::string BufKey = PkgName + ":" + std::to_string(Body.OriginalSource->value());
            if (const auto IdIt = ImportedSourceIds.find(BufKey); IdIt != ImportedSourceIds.end())
            {
                DestSrc = IdIt->second;
            }
            else
            {
                if (Buf->hasSourceText())
                {
                    DestSrc = DiagSources.tryAddSource(Buf->name(), Buf->text()).value_or(ink::core::SourceId{});
                }
                else
                {
                    DestSrc = DiagSources.addSourcelessLineTableBuffer(Buf->name(), Buf->byteLength(), Buf->lineStarts()).value_or(ink::core::SourceId{});
                }
                ImportedSourceIds.emplace(BufKey, DestSrc);
            }
            const auto LineStarts = ink::core::computeLineStarts(Body.Markdown);
            const std::size_t BeginOff = MdSpan.getBegin().getByteOffset();
            const std::size_t EndOff = MdSpan.getEnd().getByteOffset();
            const auto It = std::upper_bound(LineStarts.begin(), LineStarts.end(), BeginOff);
            const std::size_t LineIdx = It == LineStarts.begin() ? 0U : static_cast<std::size_t>((It - LineStarts.begin()) - 1);
            if (LineIdx >= Body.OriginalLines.size())
            {
                return {DestSrc, Body.OriginalLines.back()};
            }
            const ink::core::SourceRange OrigLine = Body.OriginalLines[LineIdx];
            const std::size_t OrigLen = OrigLine.getEnd().getByteOffset() - OrigLine.getBegin().getByteOffset();
            const std::size_t ColBegin = BeginOff >= LineStarts[LineIdx] ? (BeginOff - LineStarts[LineIdx]) : 0U;
            const std::size_t ColEnd = EndOff >= LineStarts[LineIdx] ? (EndOff - LineStarts[LineIdx]) : ColBegin;
            const std::size_t MappedBegin = OrigLine.getBegin().getByteOffset() + std::min(ColBegin, OrigLen);
            const std::size_t MappedEnd = OrigLine.getBegin().getByteOffset() + std::min(std::max(ColEnd, ColBegin), OrigLen);
            return {DestSrc, ink::core::SourceRange(ink::core::SourceLocation::fromByteOffset(MappedBegin), ink::core::SourceLocation::fromByteOffset(MappedEnd))};
        };

        for (const auto& Pkg : RenderPackages)
        {
            for (const auto& Item : Pkg.Items)
            {
                for (const auto& Bad : Item.InvalidLinkDetails)
                {
                    const auto [SrcId, Span] = MapDocLinkSpan(Pkg.PackageName, Item.DocMarkdown, Bad.MarkdownSpan);
                    auto Diag = ink::core::makeDiagnostic<DiagnosticKind::ToolDocBrokenLink>(Span, Bad.TargetText, Item.CanonicalPath);
                    Diag.Source = SrcId;
                    AllDiags.push_back(std::move(Diag));
                }
                for (const auto& Unv : Item.UnverifiedLinks)
                {
                    const auto [SrcId, Span] = MapDocLinkSpan(Pkg.PackageName, Item.DocMarkdown, Unv.MarkdownSpan);
                    auto Diag = ink::core::makeDiagnostic<DiagnosticKind::ToolDocCheckIncomplete>(Span, Item.CanonicalPath, Unv.Reason);
                    Diag.Source = SrcId;
                    AllDiags.push_back(std::move(Diag));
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
    else
    {
        const std::optional<std::string> ExplicitTargetDir = Opts.Plan.TargetDir.empty() ? std::nullopt : std::optional<std::string>(Opts.Plan.TargetDir);
        auto TargetDirRes = ws::resolveWorkspaceTargetDir(ExplicitTargetDir, Opts.Plan.ExplicitManifestPath, Cwd, Graph.RootSpec.WorkspaceRootDir);
        if (!TargetDirRes)
        {
            AllDiags.push_back(std::move(TargetDirRes.error()));
            emitDiagnostics(ErrLog, DiagSources, AllDiags, Common.ErrorStyle, Common.Color);
            return ink::core::mergeBatchExitCode(AllDiags, false);
        }
        OutDir = ink::toolchain::driver::pathToUtf8(ink::core::validatedPath(*TargetDirRes) / "doc");
    }

    std::ofstream TraceFile;
    std::shared_ptr<spdlog::logger> TraceLog;
    if (Common.Verbose && Common.LogFile.has_value())
    {
        TraceFile.open(ink::core::validatedPath(*Common.LogFile), std::ios::app | std::ios::binary);
        if (!TraceFile)
        {
            AllDiags.push_back(ink::toolchain::cli::invalidOption("--log-file", "could not open log file"));
            emitDiagnostics(ErrLog, DiagSources, AllDiags, Common.ErrorStyle, Common.Color);
            return ToolExitCode::InvocationFailed;
        }
        auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
        TraceLog = std::make_shared<spdlog::logger>("ink_doc_trace", FileSink);
        TraceLog->set_pattern("%v");
    }
    if (Common.Verbose)
    {
        auto& VerboseLog = TraceLog != nullptr ? *TraceLog : ErrLog;
        VerboseLog.info("ink-doc: rendering {} package(s) into {}", RenderPackages.size(), OutDir);
    }

    auto Renderer = dg::createDocRenderer(Opts.Format, Opts.ExternHtmlRootUrls);
    if (auto RenderRes = Renderer->render(RenderPackages, OutDir, Opts.BaseUrl); !RenderRes)
    {
        AllDiags.push_back(std::move(RenderRes.error()));
    }

    emitDiagnostics(ErrLog, DiagSources, AllDiags, Common.ErrorStyle, Common.Color);
    const int ExitCode = ink::core::mergeBatchExitCode(AllDiags, false);
    if (ExitCode != ToolExitCode::Success)
    {
        return ExitCode;
    }

    OutLog.info("Generated documentation for {} package(s) in {}", RenderPackages.size(), OutDir);

    if (Opts.OpenBrowser && Opts.Format == dg::DocOutputFormat::Html)
    {
        const fs::path IndexPath = ink::core::validatedPath(OutDir) / "index.html";
#if defined(_WIN32)
        ShellExecuteW(nullptr, L"open", IndexPath.wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__)
        ink::core::SubprocessOptions OpenOpts;
        OpenOpts.Executable = fs::path("open");
        OpenOpts.Args = {drv::pathToUtf8(IndexPath)};
        OpenOpts.ResolveInPath = true;
        static_cast<void>(ink::core::runSubprocess(OpenOpts));
#else
        ink::core::SubprocessOptions OpenOpts;
        OpenOpts.Executable = fs::path("xdg-open");
        OpenOpts.Args = {drv::pathToUtf8(IndexPath)};
        OpenOpts.ResolveInPath = true;
        static_cast<void>(ink::core::runSubprocess(OpenOpts));
#endif
    }

    return ToolExitCode::Success;
}
