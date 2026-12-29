#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/file_io.h"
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
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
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
    std::vector<std::pair<std::string, lnt::LintLevel>> RuleOverrides;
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
    WsOpts.IncludeProfile = false;
    WsOpts.IncludeFeatures = false;
    WsOpts.IncludeBuildControls = false;
    WsOpts.IncludeTargetCpuAndFeatures = false;
    WsOpts.IncludeCodegen = false;
    WsOpts.IncludeConfigAndLimits = false;
    WsOpts.IncludeLintOverrides = false;
    WsOpts.IncludeLinker = false;
    WsOpts.IncludeTargetDir = false;
    WsOpts.IncludeNativeToolchain = false;

    cli::OptionParser Parser("Usage: ink-lint [OPTIONS]");
    cli::registerCommonOptions(Parser, Common);
    ws::registerWorkspacePlanOptions(Parser, PlanOpts, PlanState, WsOpts);
    Parser.string("--lint-profile", "<default|pedantic|perf|ffi|all>", LintProfile, "Select lint rule profile");
    Parser.value("-A,--allow", "<RULE>", [&RuleOverrides](std::string_view Rule) -> std::expected<void, Diagnostic>
                 {
                     RuleOverrides.emplace_back(std::string(Rule), lnt::LintLevel::Allow);
                     return {};
                 },
                 "Allow (suppress) lint rule");
    Parser.value("-W,--warn", "<RULE>", [&RuleOverrides](std::string_view Rule) -> std::expected<void, Diagnostic>
                 {
                     RuleOverrides.emplace_back(std::string(Rule), lnt::LintLevel::Warn);
                     return {};
                 },
                 "Set lint rule to warning");
    Parser.value("-D,--deny", "<RULE>", [&RuleOverrides](std::string_view Rule) -> std::expected<void, Diagnostic>
                 {
                     RuleOverrides.emplace_back(std::string(Rule), lnt::LintLevel::Deny);
                     return {};
                 },
                 "Deny lint rule (treat as error)");
    Parser.flag("--fix", ApplyFix, "Apply MachineApplicable fixes automatically");
    Parser.flag("--fix-dry-run", FixDryRun, "Validate and preview fixes without writing files");
    Parser.flag("--allow-dirty", AllowDirty, "Allow --fix in a dirty VCS working tree");
    Parser.optionalString("--migrate-member-access,--migrate-pointer-member", "<JSON>", MigrateSnapshotPath, "Plan pointer member migration from snapshot JSON");
    Parser.flag("--list-rules", ListRules, "List all registered extension lint rules");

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

    lnt::LintPassManager Manager;
    lnt::registerBuiltinLintPasses(Manager);
    if (ListRules)
    {
        for (const auto& Meta : Manager.allRuleMetadata())
        {
            const std::string_view Lv = (Meta.DefaultLevel == lnt::LintLevel::Allow) ? "allow" : (Meta.DefaultLevel == lnt::LintLevel::Deny ? "deny" : "warn");
            OutLog.info("{} [{}]: {}", Meta.RuleName, Lv, Meta.Summary);
        }
        return ToolExitCode::Success;
    }
    if (!Manager.applyProfile(LintProfile))
    {
        return Fail(cli::invalidOption("--lint-profile", "unknown lint profile '" + LintProfile + "'"));
    }
    for (const auto& [Rule, Level] : RuleOverrides)
    {
        Manager.setRuleLevel(Rule, Level);
    }

    auto ValidatedLints = std::make_shared<ink::sema::LintRegistry>();
    const auto ExtRegs = lnt::builtinExtensionLintRegistrations();
    std::string LintRegErr;
    if (!ValidatedLints->registerExtensions(ExtRegs, LintRegErr))
    {
        return Fail(cli::invalidOption("ink-lint", "failed to register extension lints: " + LintRegErr));
    }

    if (MigrateSnapshotPath.has_value())
    {
        auto JsonRes = ink::core::readFileText(ink::core::validatedPath(*MigrateSnapshotPath));
        if (!JsonRes)
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverSourceReadFailed>({}, *MigrateSnapshotPath, "failed to open migration snapshot"));
        }
        lnt::MigrationInputs Inputs;
        Inputs.PackageName = *MigrateSnapshotPath;
        auto PlanRes = lnt::MemberMigration::plan(*JsonRes, Inputs, {});
        if (!PlanRes)
        {
            return Fail(std::move(PlanRes.error()));
        }
        std::vector<Diagnostic> AllDiags;
        for (const auto& F : *PlanRes)
        {
            AllDiags.push_back(F.Diag);
        }
        emitDiagnostics(ErrLog, AllSources, AllDiags, Common.ErrorStyle, Common.Color);
        return ink::core::mergeBatchExitCode(AllDiags, false);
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
        const auto LockPath = ink::core::validatedPath(Graph.RootSpec.WorkspaceRootDir) / "ink.lock";
        std::error_code CwdEc;
        const bool HadLock = fs::exists(LockPath, CwdEc);
        if (CwdEc)
        {
            return Fail(cli::invalidOption("ink.lock", CwdEc.message()));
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
        OutLog.info("ink-lint: {} {} edit(s)", FixDryRun ? "validated (dry-run)" : "applied", *FixRes);
    }

    emitDiagnostics(ErrLog, AllSources, AllDiags, Common.ErrorStyle, Common.Color);
    return ink::core::mergeBatchExitCode(AllDiags, false, HasError);
}
