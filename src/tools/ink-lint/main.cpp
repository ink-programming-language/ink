#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/json_string.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/version.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/lint/fixit_engine.h"
#include "ink/toolchain/lint/lint_pass.h"
#include "ink/toolchain/workspace/source_discovery.h"
#include "ink/toolchain/workspace/workspace_check.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <expected>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace
{
    namespace fs = std::filesystem;
    namespace cli = ink::toolchain::cli;
    namespace ws = ink::toolchain::workspace;
    namespace lnt = ink::toolchain::lint;
    namespace drv = ink::toolchain::driver;

    using ink::core::ColorPolicy;
    using ink::core::Diagnostic;
    using ink::core::DiagnosticKind;
    using ink::core::DiagnosticOutputStyle;
    using ink::core::ToolExitCode;

    void emitDiagnostics(spdlog::logger& ErrLog, const ink::core::SourceManager& Sources, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color, bool SuppressSarif = false)
    {
        const ink::core::StructuredDiagnosticFormatter Formatter(Sources, Style, cli::useColor(Style, Color));
        for (const auto& Line : Formatter.formatBatch(Diags, "ink-lint", ink::core::DefaultInkVersion.toString(), false, SuppressSarif))
        {
            ErrLog.info("{}", Line);
        }
    }

    std::string buildFixUnifiedDiff(const lnt::FixBatch& Batch)
    {
        std::map<std::string, std::vector<ink::core::TextEdit>> ByFile;
        for (const auto& Sug : Batch.Suggestions)
        {
            if (!Sug.MachineApplicable)
            {
                continue;
            }
            for (const auto& [Path, Edits] : Sug.FileEdits)
            {
                auto& Dst = ByFile[Path];
                Dst.insert(Dst.end(), Edits.begin(), Edits.end());
            }
        }
        auto SplitLines = [](std::string_view Text)
        {
            std::vector<std::string> Lines;
            std::size_t Pos = 0U;
            while (Pos < Text.size())
            {
                const std::size_t Nl = Text.find('\n', Pos);
                if (Nl == std::string_view::npos)
                {
                    Lines.emplace_back(Text.substr(Pos));
                    break;
                }
                std::string_view Line = Text.substr(Pos, Nl - Pos);
                if (!Line.empty() && Line.back() == '\r')
                {
                    Line.remove_suffix(1U);
                }
                Lines.emplace_back(Line);
                Pos = Nl + 1U;
            }
            return Lines;
        };
        std::ostringstream Out;
        for (auto& [FilePath, Edits] : ByFile)
        {
            auto OrigRes = ink::core::readFileText(ink::core::validatedPath(FilePath));
            if (!OrigRes)
            {
                continue;
            }
            const std::string& Orig = *OrigRes;
            std::sort(Edits.begin(), Edits.end(), [](const ink::core::TextEdit& A, const ink::core::TextEdit& B)
                      {
                          return A.Span.getBegin().getByteOffset() < B.Span.getBegin().getByteOffset();
                      });
            std::string Patched;
            std::size_t Cursor = 0U;
            for (const auto& E : Edits)
            {
                const std::size_t B = E.Span.getBegin().getByteOffset();
                const std::size_t End = E.Span.getEnd().getByteOffset();
                if (B < Cursor || End < B || End > Orig.size())
                {
                    continue;
                }
                Patched.append(Orig.substr(Cursor, B - Cursor));
                Patched.append(E.Replacement);
                Cursor = End;
            }
            Patched.append(Orig.substr(Cursor));
            if (Patched == Orig)
            {
                continue;
            }
            const auto OrigLines = SplitLines(Orig);
            const auto NewLines = SplitLines(Patched);
            Out << "--- " << FilePath << "\n";
            Out << "+++ " << FilePath << " (fixed)\n";
            Out << "@@ -1," << OrigLines.size() << " +1," << NewLines.size() << " @@\n";
            for (const auto& L : OrigLines)
            {
                Out << "-" << L << "\n";
            }
            for (const auto& L : NewLines)
            {
                Out << "+" << L << "\n";
            }
        }
        return Out.str();
    }

    std::string applyInMemoryEdits(std::string_view Original, std::vector<ink::core::TextEdit> Edits)
    {
        std::sort(Edits.begin(), Edits.end(), [](const ink::core::TextEdit& A, const ink::core::TextEdit& B)
                  {
                      return A.Span.getBegin().getByteOffset() < B.Span.getBegin().getByteOffset();
                  });
        std::string Out;
        std::size_t Cursor = 0U;
        for (const auto& E : Edits)
        {
            const std::size_t B = E.Span.getBegin().getByteOffset();
            const std::size_t End = E.Span.getEnd().getByteOffset();
            if (B < Cursor || End < B || End > Original.size())
            {
                continue;
            }
            Out.append(Original.substr(Cursor, B - Cursor));
            Out.append(E.Replacement);
            Cursor = End;
        }
        Out.append(Original.substr(Cursor));
        return Out;
    }

    std::string_view lintCategoryName(lnt::LintCategory Cat) noexcept
    {
        switch (Cat)
        {
        case lnt::LintCategory::Correctness:
            return "correctness";
        case lnt::LintCategory::OwnershipAndPerf:
            return "ownership_and_perf";
        case lnt::LintCategory::FfiBoundary:
            return "ffi_boundary";
        case lnt::LintCategory::StyleAndComplexity:
            return "style_and_complexity";
        }
        return "correctness";
    }
} // namespace

int main(int Argc, char** Argv)
{
    auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger OutLog("ink_lint_stdout", StdoutSink);
    spdlog::logger ErrLog("ink_lint_stderr", StderrSink);
    OutLog.set_pattern("%v");
    ErrLog.set_pattern("%v");

    const auto Collected = cli::collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        ErrLog.error("unable to decode command line");
        return ToolExitCode::InvocationFailed;
    }
    const auto& Args = *Collected;

    ws::BuildPlanOptions PlanOpts;
    ws::WorkspacePlanParseState PlanState;
    std::string LintProfile = "default";
    std::vector<ink::core::LintOverrideEntry> RuleOverrides;
    bool ApplyFix = false;
    bool FixDryRun = false;
    bool AllowDirty = false;
    bool ListRules = false;
    std::optional<std::string> MigrateSnapshotPath;
    cli::CommonOptions Common;
    const auto CliArgs = std::span<const std::string>(Args).subspan(1U);
    cli::prescanDiagnosticFormat(CliArgs, Common.ErrorStyle, Common.Color);

    ink::core::SourceManager AllSources;
    auto Fail = [&](Diagnostic Entry)
    {
        const int ExitCode = ink::core::classifyDiagnosticExitCode(Entry);
        emitDiagnostics(ErrLog, AllSources, std::span(&Entry, 1U), Common.ErrorStyle, Common.Color);
        return ExitCode;
    };

    ws::WorkspacePlanRegisterOptions WsOpts;
    WsOpts.IncludeCodegen = false;
    WsOpts.IncludeLintOverrides = false;
    WsOpts.IncludeLinker = false;
    WsOpts.IncludeTargetDir = false;
    WsOpts.IncludeNativeToolchain = false;

    std::string ListRulesFormat = "text";
    cli::OptionParser Parser("Usage: ink-lint [OPTIONS]");
    cli::registerCommonOptions(Parser, Common);
    ws::registerWorkspacePlanOptions(Parser, PlanOpts, PlanState, WsOpts);
    Parser.string("--lint-profile", "<default|pedantic|perf|ffi|all>", LintProfile, "Select lint rule profile");
    cli::registerLintOverrideOptions(Parser, RuleOverrides, true);
    Parser.flag("--fix", ApplyFix, "Apply MachineApplicable fixes automatically");
    Parser.flag("--fix-dry-run", FixDryRun, "Validate and preview fixes without writing files");
    Parser.flag("--allow-dirty", AllowDirty, "Allow --fix in a dirty VCS working tree");
    Parser.optionalString("--migrate-member-access,--migrate-pointer-member", "<JSON>", MigrateSnapshotPath, "Plan pointer member migration from snapshot JSON");
    Parser.flag("--list-rules", ListRules, "List all registered extension lint rules");
    Parser.string("--format", "<text|json>", ListRulesFormat, "Output format for --list-rules (text or json)");

    auto ParseRes = Parser.parse(CliArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
    if (!ParseRes)
    {
        return Fail(std::move(ParseRes.error()));
    }
    if (!ParseRes->Positionals.empty())
    {
        return Fail(cli::invalidOption(ParseRes->Positionals.front(), "unexpected positional argument"));
    }
    if (auto Valid = Common.validate(); !Valid)
    {
        return Fail(std::move(Valid.error()));
    }
    if (Common.ShowHelp)
    {
        OutLog.info("{}", Parser.helpText());
        return ToolExitCode::Success;
    }
    if (Common.ShowVersion)
    {
        OutLog.info("ink-lint {}", ink::core::DefaultInkVersion.toString());
        return ToolExitCode::Success;
    }

    std::ofstream TraceFile;
    std::shared_ptr<spdlog::logger> TraceLog;
    if (Common.Verbose && Common.LogFile.has_value())
    {
        TraceFile.open(ink::core::validatedPath(*Common.LogFile), std::ios::app | std::ios::binary);
        if (!TraceFile)
        {
            return Fail(cli::invalidOption("--log-file", "could not open log file"));
        }
        auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
        TraceLog = std::make_shared<spdlog::logger>("ink_lint_trace", FileSink);
        TraceLog->set_pattern("%v");
    }
    auto& VerboseLog = TraceLog != nullptr ? *TraceLog : ErrLog;
    if (Common.Verbose)
    {
        VerboseLog.info("ink-lint: profile={} overrides={}", LintProfile, RuleOverrides.size());
    }

    lnt::LintPassManager Manager;
    lnt::registerBuiltinLintPasses(Manager);
    if (ListRules)
    {
        const bool EmitJson = (ListRulesFormat == "json") || (Common.ErrorStyle == DiagnosticOutputStyle::JsonLines);
        if (ListRulesFormat != "text" && ListRulesFormat != "json")
        {
            return Fail(cli::invalidOption("--format", "expected 'text' or 'json'"));
        }
        const auto Rules = Manager.allRuleMetadata();
        if (EmitJson)
        {
            std::ostringstream Js;
            Js << "[";
            for (std::size_t I = 0U; I < Rules.size(); ++I)
            {
                if (I > 0U)
                {
                    Js << ",";
                }
                const auto& Meta = Rules[I];
                const std::string_view Lv = (Meta.DefaultLevel == lnt::LintLevel::Allow) ? "allow" : (Meta.DefaultLevel == lnt::LintLevel::Deny ? "deny" : "warn");
                Js << "{\"name\":" << ink::core::quoteJsonString(Meta.RuleName) << ",\"category\":" << ink::core::quoteJsonString(lintCategoryName(Meta.Category)) << ",\"default_level\":" << ink::core::quoteJsonString(Lv) << ",\"summary\":" << ink::core::quoteJsonString(Meta.Summary) << "}";
            }
            Js << "]";
            OutLog.info("{}", Js.str());
        }
        else
        {
            for (const auto& Meta : Rules)
            {
                const std::string_view Lv = (Meta.DefaultLevel == lnt::LintLevel::Allow) ? "allow" : (Meta.DefaultLevel == lnt::LintLevel::Deny ? "deny" : "warn");
                OutLog.info("{} [{}]: {}", Meta.RuleName, Lv, Meta.Summary);
            }
        }
        return ToolExitCode::Success;
    }
    if (!Manager.applyProfile(LintProfile))
    {
        return Fail(cli::invalidOption("--lint-profile", "unknown lint profile '" + LintProfile + "'"));
    }

    auto ValidatedLints = std::make_shared<ink::sema::LintRegistry>();
    const auto ExtRegs = lnt::builtinExtensionLintRegistrations();
    std::string LintRegErr;
    if (!ValidatedLints->registerExtensions(ExtRegs, LintRegErr))
    {
        return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidConfigOverride>({}, "lint-extensions", "failed to register extension lints: " + LintRegErr));
    }

    const auto ExtRuleNames = Manager.allRuleNames();
    const std::unordered_set<std::string> ExtRuleSet(ExtRuleNames.begin(), ExtRuleNames.end());
    for (const auto& Entry : RuleOverrides)
    {
        if (ExtRuleSet.contains(Entry.LintName))
        {
            Manager.setRuleLevel(Entry.LintName, Entry.Level);
        }
        else if (ValidatedLints->resolveLintMask(Entry.LintName).has_value() || Entry.LintName == "all")
        {
            PlanOpts.LintOverrides.push_back(Entry);
        }
        else
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverInvalidConfigOverride>({}, Entry.LintName, "unknown lint rule name"));
        }
    }

    auto WorkingDirectory = cli::currentDirectory();
    if (!WorkingDirectory)
    {
        return Fail(std::move(WorkingDirectory.error()));
    }
    auto GraphRes = ws::WorkspaceResolver::resolve(*WorkingDirectory, PlanOpts);
    if (!GraphRes)
    {
        return Fail(std::move(GraphRes.error()));
    }
    const auto& Graph = *GraphRes;

    if (MigrateSnapshotPath.has_value())
    {
        auto JsonRes = ink::core::readFileText(ink::core::validatedPath(*MigrateSnapshotPath));
        if (!JsonRes)
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, *MigrateSnapshotPath, "failed to open migration snapshot"));
        }
        lnt::FixBatch MigBatch;
        MigBatch.Inputs.PackageName = Graph.RootSpec.WorkspaceRootDir;
        ink::core::Sha256Hasher SrcHasher;
        ink::core::Sha256Hasher DepHasher;
        ink::core::Sha256Hasher CfgHasher;
        for (const auto& [Path, Digest] : Graph.Baseline.ManifestRevisions)
        {
            const std::string Hex = ink::core::toLowerHex(Digest);
            MigBatch.FileDigests.emplace(Path, Hex);
            CfgHasher.update(Path);
            CfgHasher.update(Digest);
        }
        for (const auto& Node : Graph.Nodes)
        {
            if (Node.isPrebuilt())
            {
                if (Node.PrebuiltInkMetaPath.has_value())
                {
                    if (auto D = lnt::FixItEngine::computeFileDigestHex(*Node.PrebuiltInkMetaPath); D.has_value())
                    {
                        MigBatch.FileDigests.emplace(*Node.PrebuiltInkMetaPath, *D);
                        DepHasher.update(*D);
                    }
                }
                continue;
            }
            for (const std::string& SrcPath : Node.SourceFiles)
            {
                const std::string Norm = ink::core::normalizeForwardSlashes(SrcPath);
                if (auto D = lnt::FixItEngine::computeFileDigestHex(Norm); D.has_value())
                {
                    MigBatch.FileDigests.emplace(Norm, *D);
                    SrcHasher.update(Norm);
                    SrcHasher.update(*D);
                }
            }
        }
        MigBatch.Inputs.SourceDigest = ink::core::toLowerHex(SrcHasher.finalize());
        MigBatch.Inputs.DependencyDigest = ink::core::toLowerHex(DepHasher.finalize());
        MigBatch.Inputs.ConfigDigest = ink::core::toLowerHex(CfgHasher.finalize());

        // Real in-memory Recheck callback applying Trial.FileEdits without writing to disk (lint.md#arch-quality-member-migration).
        auto RecheckCb = [&](const lnt::FixSuggestion& Trial, ink::sema::MemberBindingObserver& Observer) -> std::expected<bool, Diagnostic>
        {
            std::unordered_map<std::string, std::string> InMemEdits;
            for (const auto& [Path, Edits] : Trial.FileEdits)
            {
                const std::string Norm = ink::core::normalizeForwardSlashes(Path);
                auto Orig = ink::core::readFileText(ink::core::validatedPath(Path));
                if (!Orig)
                {
                    return false;
                }
                InMemEdits.emplace(Norm, applyInMemoryEdits(*Orig, Edits));
            }
            std::unordered_map<std::uint32_t, std::shared_ptr<const ws::CheckedPackage>> TrialChecked;
            for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
            {
                const auto& Node = Graph.Nodes[NodeIdx];
                if (Node.isPrebuilt())
                {
                    continue;
                }
                auto Req = ws::makeCheckRequest(Graph, Node, PlanOpts, TrialChecked, Node.Manifest.Kind == drv::CrateType::Bin, Graph.Sysroot);
                if (!Req)
                {
                    return std::unexpected(std::move(Req.error()));
                }
                Req->ValidatedLints = ValidatedLints;
                Req->MemberObserver = &Observer;
                for (auto& Src : Req->Node.SourceFiles)
                {
                    const std::string Norm = ink::core::normalizeForwardSlashes(drv::pathToUtf8(Src.PhysicalPath));
                    if (const auto It = InMemEdits.find(Norm); It != InMemEdits.end())
                    {
                        Src.InMemoryContent = It->second;
                    }
                }
                auto Out = ws::WorkspaceChecker::checkPackage(*Req);
                if (!Out.Succeeded || Out.Snapshot == nullptr)
                {
                    return false;
                }
                TrialChecked[NodeIdx] = Out.Snapshot;
            }
            return true;
        };

        auto PlanRes = lnt::MemberMigration::plan(*JsonRes, MigBatch.Inputs, RecheckCb);
        if (!PlanRes)
        {
            return Fail(std::move(PlanRes.error()));
        }
        std::vector<Diagnostic> AllDiags;
        for (auto& F : *PlanRes)
        {
            AllDiags.push_back(F.Diag);
            for (auto& Sug : F.Fixes)
            {
                if (Sug.MachineApplicable)
                {
                    MigBatch.Suggestions.push_back(std::move(Sug));
                }
            }
        }
        if ((ApplyFix || FixDryRun) && !MigBatch.Suggestions.empty())
        {
            auto FixRes = lnt::FixItEngine::applyFixes(MigBatch, FixDryRun, AllowDirty);
            if (!FixRes)
            {
                AllDiags.push_back(std::move(FixRes.error()));
                emitDiagnostics(ErrLog, AllSources, AllDiags, Common.ErrorStyle, Common.Color);
                return ink::core::mergeBatchExitCode(AllDiags, false, true);
            }
            if (FixDryRun)
            {
                const std::string Diff = buildFixUnifiedDiff(MigBatch);
                if (!Diff.empty())
                {
                    OutLog.info("{}", Diff);
                }
            }
            OutLog.info("ink-lint: {} {} edit(s)", FixDryRun ? "validated (dry-run)" : "applied", *FixRes);
        }
        emitDiagnostics(ErrLog, AllSources, AllDiags, Common.ErrorStyle, Common.Color);
        return ink::core::mergeBatchExitCode(AllDiags, false);
    }

    std::unordered_map<std::uint32_t, std::shared_ptr<const ws::CheckedPackage>> CheckedByNode;
    std::unordered_set<std::uint32_t> SelectedSet(Graph.SelectedRootIndices.begin(), Graph.SelectedRootIndices.end());
    std::vector<Diagnostic> AllDiags;
    bool HasError = false;
    lnt::FixBatch PendingFixes;
    const bool CaptureInputs = ApplyFix || FixDryRun;
    if (CaptureInputs)
    {
        PendingFixes.Inputs.PackageName = Graph.RootSpec.WorkspaceRootDir;
        for (const auto& [Path, Digest] : Graph.Baseline.ManifestRevisions)
        {
            PendingFixes.FileDigests.emplace(Path, ink::core::toLowerHex(Digest));
        }
        const auto LockPath = ink::core::validatedPath(Graph.RootSpec.WorkspaceRootDir) / ink::core::LockfileFileName;
        std::error_code CwdEc;
        const bool HadLock = fs::exists(LockPath, CwdEc);
        if (CwdEc)
        {
            return Fail(cli::invalidOption(ink::core::LockfileFileName, CwdEc.message()));
        }
        if (HadLock)
        {
            const auto Lock = drv::pathToUtf8(LockPath);
            auto Digest = lnt::FixItEngine::computeFileDigestHex(Lock);
            if (!Digest)
            {
                return Fail(std::move(Digest.error()));
            }
            PendingFixes.FileDigests.emplace(Lock, std::move(*Digest));
        }
        PendingFixes.ValidateInputs = [&Graph, LockPath, HadLock](const lnt::MigrationInputs&, const auto&) -> std::expected<bool, Diagnostic>
        {
            std::error_code Ec;
            if (fs::exists(LockPath, Ec) != HadLock || Ec)
            {
                return false;
            }
            for (const auto& Node : Graph.Nodes)
            {
                if (Node.isPrebuilt())
                {
                    continue;
                }
                auto Current = ws::PackageSourceDiscovery::discoverAllForPackage(Node.Manifest, Node.IsUnitTestBuild, false, false);
                if (!Current || Current->SourceFiles != Node.SourceFiles)
                {
                    return false;
                }
            }
            return true;
        };
    }

    for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
    {
        const auto& Node = Graph.Nodes[NodeIdx];
        if (Node.isPrebuilt())
        {
            continue;
        }
        auto Request = ws::makeCheckRequest(Graph, Node, PlanOpts, CheckedByNode, Node.Manifest.Kind == drv::CrateType::Bin, Graph.Sysroot);
        if (!Request)
        {
            return Fail(std::move(Request.error()));
        }
        if (CaptureInputs)
        {
            for (const auto& Dep : Request->ExternalMetadataDeps)
            {
                if (!PendingFixes.FileDigests.contains(Dep.InkMetaPath))
                {
                    auto Digest = lnt::FixItEngine::computeFileDigestHex(Dep.InkMetaPath);
                    if (!Digest)
                    {
                        return Fail(std::move(Digest.error()));
                    }
                    PendingFixes.FileDigests.emplace(Dep.InkMetaPath, std::move(*Digest));
                }
            }
        }
        Request->ValidatedLints = ValidatedLints;
        auto CheckOut = ws::WorkspaceChecker::checkPackage(*Request);
        if (!CheckOut.Succeeded || CheckOut.Snapshot == nullptr)
        {
            if (CheckOut.DiagnosticSources != nullptr)
            {
                ink::core::importDiagnosticsFromSourceManager(AllSources, *CheckOut.DiagnosticSources, CheckOut.Diagnostics, AllDiags);
            }
            else
            {
                AllDiags.insert(AllDiags.end(), CheckOut.Diagnostics.begin(), CheckOut.Diagnostics.end());
            }
            HasError = true;
            if (CaptureInputs)
            {
                emitDiagnostics(ErrLog, AllSources, AllDiags, Common.ErrorStyle, Common.Color);
                return ink::core::mergeBatchExitCode(AllDiags, false, true);
            }
            continue;
        }
        CheckedByNode[NodeIdx] = CheckOut.Snapshot;

        const auto& Snap = *CheckOut.Snapshot;
        if (CaptureInputs)
        {
            for (const auto& Module : Snap.modulePaths())
            {
                const auto Id = Snap.session().findModuleByPath(Module);
                const auto* Source = Id ? Snap.session().getSourceModule(*Id) : nullptr;
                const auto Original = Source ? Snap.sourceManager().findSource(Source->sourceId()) : nullptr;
                if (!Original || !Original->hasSourceText())
                {
                    return Fail(cli::invalidOption(Module, "missing analysis snapshot"));
                }
                const auto& Text = Original->text();
                const auto Digest = ink::core::sha256(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size()));
                PendingFixes.FileDigests.try_emplace(ink::core::normalizeForwardSlashes(std::string(Original->name())), ink::core::toLowerHex(Digest));
            }
        }
        if (!SelectedSet.contains(NodeIdx))
        {
            continue;
        }

        std::vector<const ink::hir::HirModule*> HirMods;
        for (const std::string& ModPath : Snap.modulePaths())
        {
            if (const auto* M = Snap.findHirModule(ModPath); M != nullptr)
            {
                HirMods.push_back(M);
            }
        }
        auto Findings = Manager.runOnModules(Snap.session(), HirMods);
        std::vector<Diagnostic> LintDiags;
        for (auto& F : Findings)
        {
            if (F.Diag.effectiveSeverity() == ink::core::DiagnosticSeverity::Error)
            {
                HasError = true;
            }
            LintDiags.push_back(F.Diag);
            for (auto& Sug : F.Fixes)
            {
                if (Sug.MachineApplicable)
                {
                    PendingFixes.Suggestions.push_back(std::move(Sug));
                }
            }
        }
        ink::core::importDiagnosticsFromSourceManager(AllSources, Snap.sourceManager(), LintDiags, AllDiags);
    }

    if ((ApplyFix || FixDryRun) && !PendingFixes.Suggestions.empty())
    {
        auto FixRes = lnt::FixItEngine::applyFixes(PendingFixes, FixDryRun, AllowDirty);
        if (!FixRes)
        {
            AllDiags.push_back(std::move(FixRes.error()));
            emitDiagnostics(ErrLog, AllSources, AllDiags, Common.ErrorStyle, Common.Color);
            return ink::core::mergeBatchExitCode(AllDiags, false, true);
        }
        if (FixDryRun)
        {
            const std::string Diff = buildFixUnifiedDiff(PendingFixes);
            if (!Diff.empty())
            {
                OutLog.info("{}", Diff);
            }
        }
        OutLog.info("ink-lint: {} {} edit(s)", FixDryRun ? "validated (dry-run)" : "applied", *FixRes);
    }

    emitDiagnostics(ErrLog, AllSources, AllDiags, Common.ErrorStyle, Common.Color);
    return ink::core::mergeBatchExitCode(AllDiags, false, HasError);
}
