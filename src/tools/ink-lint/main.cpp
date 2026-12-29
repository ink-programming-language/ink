#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/lint/fixit_engine.h"
#include "ink/toolchain/lint/lint_pass.h"
#include "ink/toolchain/workspace/workspace_check.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <algorithm>
#include <expected>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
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
    namespace lnt = ink::toolchain::lint;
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
        std::string S(reinterpret_cast<const char*>(U8.data()), U8.size());
        std::replace(S.begin(), S.end(), '\\', '/');
        return S;
    }

    std::vector<std::string> collectArgs(int Argc, char** Argv)
    {
        std::vector<std::string> Out;
#if defined(_WIN32)
        static_cast<void>(Argc);
        static_cast<void>(Argv);
        int WideArgc = 0;
        if (LPWSTR* WideArgv = CommandLineToArgvW(GetCommandLineW(), &WideArgc); WideArgv != nullptr)
        {
            for (int I = 0; I < WideArgc; ++I)
            {
                const int Need = WideCharToMultiByte(CP_UTF8, 0, WideArgv[I], -1, nullptr, 0, nullptr, nullptr);
                if (Need > 0)
                {
                    std::string S(static_cast<std::size_t>(Need - 1), '\0');
                    WideCharToMultiByte(CP_UTF8, 0, WideArgv[I], -1, S.data(), Need, nullptr, nullptr);
                    Out.push_back(std::move(S));
                }
            }
            LocalFree(WideArgv);
            return Out;
        }
#endif
        for (int I = 0; I < Argc; ++I)
        {
            Out.emplace_back(Argv[I] != nullptr ? Argv[I] : "");
        }
        return Out;
    }

    std::string buildHelpText()
    {
        return "Usage: ink-lint [OPTIONS]\n"
               "Options:\n"
               "  --lint-profile <default|pedantic|perf|ffi|all> Select lint rule profile\n"
               "  -A <RULE>                      Allow (suppress) lint rule\n"
               "  -W <RULE>                      Set lint rule to warning\n"
               "  -D <RULE>                      Deny lint rule (treat as error)\n"
               "  --fix                          Apply MachineApplicable fixes automatically\n"
               "  --fix-dry-run                  Validate and preview fixes without writing files\n"
               "  --allow-dirty                  Allow --fix in a dirty VCS working tree\n"
               "  --migrate-member-access <JSON> Plan pointer member migration from snapshot JSON\n"
               "  --list-rules                   List all registered extension lint rules\n"
               "  -p, --package <PKG>            Select workspace package\n"
               "  --workspace                    Lint all workspace members\n"
               "  --manifest-path <PATH>         Explicit ink.toml path\n"
               "  --target <TRIPLE>              Target triple\n"
               "  --sysroot <DIR>                Explicit Ink sysroot\n"
               "  --error-format <human|short|json|sarif> Diagnostic format\n"
               "  --color <auto|always|never>    Color policy\n"
               "  -h, --help                     Show help\n"
               "  -V, --version                  Show version";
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
            ErrLog.info("{}", Formatter.formatSarifLog(Diags, "ink-lint", ink::core::DefaultInkVersion.toString(), false));
            return;
        }
        for (const auto& D : Diags)
        {
            ErrLog.info("{}", Formatter.formatDiagnostic(D));
        }
    }

    std::vector<ws::PackageSourceFile> buildPackageSourceFiles(const ws::PackageNode& Node)
    {
        std::vector<ws::PackageSourceFile> Out;
        const fs::path SrcRoot = (Node.Manifest.SourceRootRelPath == ".") ? fromUtf8Path(Node.Manifest.RootDir) : (fromUtf8Path(Node.Manifest.RootDir) / fromUtf8Path(Node.Manifest.SourceRootRelPath));
        for (const std::string& File : Node.SourceFiles)
        {
            ws::PackageSourceFile Entry;
            Entry.PhysicalPath = fromUtf8Path(File);
            std::error_code Ec;
            const fs::path Rel = fs::relative(Entry.PhysicalPath, SrcRoot, Ec);
            const fs::path EffRel = Ec ? Entry.PhysicalPath.lexically_relative(SrcRoot) : Rel;
            const std::string FileName = utf8Path(EffRel.filename());
            Entry.IsDirectoryMod = (FileName == ink::core::DirectoryModuleFile);
            std::string ModPath = Node.Manifest.Name;
            fs::path Base = EffRel.parent_path();
            if (!Entry.IsDirectoryMod)
            {
                Base /= EffRel.stem();
            }
            for (const auto& Part : Base)
            {
                const std::string Seg = utf8Path(Part);
                if (!Seg.empty() && Seg != ".")
                {
                    ModPath.push_back('.');
                    ModPath.append(Seg);
                }
            }
            Entry.CanonicalModulePath = std::move(ModPath);
            Out.push_back(std::move(Entry));
        }
        return Out;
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

    const std::vector<std::string> Args = collectArgs(Argc, Argv);
    ws::BuildPlanOptions PlanOpts;
    std::string LintProfile = "default";
    std::vector<std::pair<std::string, lnt::LintLevel>> RuleOverrides;
    bool ApplyFix = false;
    bool FixDryRun = false;
    bool AllowDirty = false;
    bool ListRules = false;
    std::optional<std::string> MigrateSnapshotPath;
    DiagnosticOutputStyle ErrorStyle = DiagnosticOutputStyle::Human;
    ColorPolicy Color = ColorPolicy::Auto;

    for (std::size_t I = 1U; I < Args.size(); ++I)
    {
        const std::string_view Arg = Args[I];
        if (Arg == "-h" || Arg == "--help")
        {
            OutLog.info("{}", buildHelpText());
            return ToolExitCode::Success;
        }
        if (Arg == "-V" || Arg == "--version")
        {
            OutLog.info("ink-lint {}", ink::core::DefaultInkVersion.toString());
            return ToolExitCode::Success;
        }
        if (Arg == "--fix")
        {
            ApplyFix = true;
        }
        else if (Arg == "--fix-dry-run")
        {
            FixDryRun = true;
        }
        else if (Arg == "--allow-dirty")
        {
            AllowDirty = true;
        }
        else if (Arg == "--workspace")
        {
            PlanOpts.AllWorkspaceMembers = true;
        }
        else if (Arg == "--lint-profile" && I + 1U < Args.size())
        {
            LintProfile = Args[++I];
        }
        else if (Arg == "-A" && I + 1U < Args.size())
        {
            RuleOverrides.emplace_back(Args[++I], lnt::LintLevel::Allow);
        }
        else if (Arg == "-W" && I + 1U < Args.size())
        {
            RuleOverrides.emplace_back(Args[++I], lnt::LintLevel::Warn);
        }
        else if (Arg == "-D" && I + 1U < Args.size())
        {
            RuleOverrides.emplace_back(Args[++I], lnt::LintLevel::Deny);
        }
        else if ((Arg == "--migrate-member-access" || Arg == "--migrate-pointer-member") && I + 1U < Args.size())
        {
            MigrateSnapshotPath = Args[++I];
        }
        else if (Arg == "--list-rules")
        {
            ListRules = true;
        }
        else if ((Arg == "-p" || Arg == "--package") && I + 1U < Args.size())
        {
            PlanOpts.SelectedPackages.push_back(Args[++I]);
        }
        else if (Arg == "--manifest-path" && I + 1U < Args.size())
        {
            PlanOpts.ExplicitManifestPath = Args[++I];
        }
        else if (Arg == "--target" && I + 1U < Args.size())
        {
            PlanOpts.TargetSpec.Triple = Args[++I];
        }
        else if (Arg == "--sysroot" && I + 1U < Args.size())
        {
            PlanOpts.ExplicitSysroot = Args[++I];
        }
        else if (Arg == "--error-format" && I + 1U < Args.size())
        {
            const std::string_view V = Args[++I];
            if (V == "human")
            {
                ErrorStyle = DiagnosticOutputStyle::Human;
            }
            else if (V == "short")
            {
                ErrorStyle = DiagnosticOutputStyle::Short;
            }
            else if (V == "json")
            {
                ErrorStyle = DiagnosticOutputStyle::JsonLines;
            }
            else if (V == "sarif")
            {
                ErrorStyle = DiagnosticOutputStyle::Sarif210;
            }
            else
            {
                ErrLog.info("ink-lint: unknown error format '{}'", V);
                return ToolExitCode::InvocationFailed;
            }
        }
        else if (Arg == "--color" && I + 1U < Args.size())
        {
            const std::string_view V = Args[++I];
            Color = (V == "always") ? ColorPolicy::Always : (V == "never" ? ColorPolicy::Never : ColorPolicy::Auto);
        }
        else
        {
            ErrLog.info("ink-lint: unknown option '{}'", Arg);
            return ToolExitCode::InvocationFailed;
        }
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
        ErrLog.info("ink-lint: unknown lint profile '{}'", LintProfile);
        return ToolExitCode::InvocationFailed;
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
        ErrLog.info("ink-lint: failed to register extension lints: {}", LintRegErr);
        return ToolExitCode::InvocationFailed;
    }

    ink::core::SourceManager FallbackSources;
    if (MigrateSnapshotPath.has_value())
    {
        std::ifstream In(fromUtf8Path(*MigrateSnapshotPath), std::ios::binary);
        if (!In.is_open())
        {
            ErrLog.info("ink-lint: failed to open migration snapshot '{}'", *MigrateSnapshotPath);
            return ToolExitCode::InvocationFailed;
        }
        std::string Json((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
        lnt::MigrationInputs Inputs;
        Inputs.PackageName = *MigrateSnapshotPath;
        auto PlanRes = lnt::MemberMigration::plan(Json, Inputs, {});
        if (!PlanRes)
        {
            std::vector<Diagnostic> Diags{std::move(PlanRes.error())};
            emitDiagnostics(ErrLog, FallbackSources, Diags, ErrorStyle, Color);
            return ToolExitCode::InvocationFailed;
        }
        std::vector<Diagnostic> AllDiags;
        for (const auto& F : *PlanRes)
        {
            AllDiags.push_back(F.Diag);
        }
        emitDiagnostics(ErrLog, FallbackSources, AllDiags, ErrorStyle, Color);
        return ToolExitCode::Success;
    }

    std::error_code CwdEc;
    const std::string Cwd = utf8Path(fs::current_path(CwdEc));
    auto GraphRes = ws::WorkspaceResolver::resolve(Cwd, PlanOpts);
    if (!GraphRes)
    {
        std::vector<Diagnostic> Diags{std::move(GraphRes.error())};
        emitDiagnostics(ErrLog, FallbackSources, Diags, ErrorStyle, Color);
        return ToolExitCode::InvocationFailed;
    }
    const auto& Graph = *GraphRes;

    std::unordered_map<std::uint32_t, std::shared_ptr<const ws::CheckedPackage>> CheckedByNode;
    std::unordered_set<std::uint32_t> SelectedSet(Graph.SelectedRootIndices.begin(), Graph.SelectedRootIndices.end());
    bool HasError = false;
    lnt::FixBatch PendingFixes;

    for (const std::uint32_t NodeIdx : Graph.TopologicalOrder)
    {
        const auto& Node = Graph.Nodes[NodeIdx];
        if (Node.isPrebuilt())
        {
            continue;
        }
        ws::PackageCheckRequest Req;
        Req.Node.NodeIndex = NodeIdx;
        Req.Node.PackageName = Node.Manifest.Name;
        Req.Node.PackageSemVer = Node.Manifest.Version.toString();
        Req.Node.PackageRootDir = fromUtf8Path(Node.Manifest.RootDir);
        Req.Node.BootstrapMode = Node.BootstrapMode;
        const bool HasSysrootBuiltin = Graph.Sysroot.has_value() && Graph.Sysroot->BuiltinInkMetaPath.has_value();
        if (!HasSysrootBuiltin && !Graph.findNode(ink::core::BuiltinModulePath).has_value() && (Req.Node.BootstrapMode == drv::DriverBootstrapMode::NoCore || Req.Node.BootstrapMode == drv::DriverBootstrapMode::Normal))
        {
            Req.Node.BootstrapMode = drv::DriverBootstrapMode::BuildingBuiltin;
        }
        Req.Node.SourceFiles = buildPackageSourceFiles(Node);
        Req.Target = &Graph.EffectiveTarget.Target;
        Req.NormalizedTriple = Graph.EffectiveTarget.NormalizedTriple;
        Req.ValidatedLints = ValidatedLints;
        Req.BuildFileAccess = Graph.BuildFileAccess;

        for (const std::uint32_t DepIdx : Node.DirectDepIndices)
        {
            if (const auto CIt = CheckedByNode.find(DepIdx); CIt != CheckedByNode.end())
            {
                Req.PinnedDependencies.push_back(CIt->second);
            }
        }
        if (Graph.Sysroot.has_value())
        {
            const auto& Sys = *Graph.Sysroot;
            if (Sys.BuiltinInkMetaPath.has_value())
            {
                Req.ExternalMetadataDeps.push_back({std::string(ink::core::BuiltinModulePath), utf8Path(*Sys.BuiltinInkMetaPath), true, std::nullopt});
            }
            if (Node.BootstrapMode == drv::DriverBootstrapMode::Normal && Sys.CoreInkMetaPath.has_value())
            {
                Req.ExternalMetadataDeps.push_back({std::string(ink::core::CoreModulePath), utf8Path(*Sys.CoreInkMetaPath), true, std::nullopt});
            }
        }

        auto CheckOut = ws::WorkspaceChecker::checkPackage(Req);
        if (!CheckOut.Succeeded || CheckOut.Snapshot == nullptr)
        {
            emitDiagnostics(ErrLog, CheckOut.DiagnosticSources != nullptr ? *CheckOut.DiagnosticSources : FallbackSources, CheckOut.Diagnostics, ErrorStyle, Color);
            HasError = true;
            continue;
        }
        CheckedByNode[NodeIdx] = CheckOut.Snapshot;

        if (!SelectedSet.contains(NodeIdx))
        {
            continue;
        }

        const auto& Snap = *CheckOut.Snapshot;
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
                    for (const auto& [Path, Edits] : Sug.FileEdits)
                    {
                        static_cast<void>(Edits);
                        if (!PendingFixes.FileDigests.contains(Path))
                        {
                            if (auto Dig = lnt::FixItEngine::computeFileDigestHex(Path); Dig.has_value())
                            {
                                PendingFixes.FileDigests.emplace(Path, *Dig);
                            }
                        }
                    }
                    PendingFixes.Suggestions.push_back(std::move(Sug));
                }
            }
        }
        emitDiagnostics(ErrLog, Snap.sourceManager(), LintDiags, ErrorStyle, Color);
    }

    if ((ApplyFix || FixDryRun) && !PendingFixes.Suggestions.empty())
    {
        PendingFixes.Inputs.PackageName = Graph.RootSpec.WorkspaceRootDir;
        auto FixRes = lnt::FixItEngine::applyFixes(PendingFixes, FixDryRun, AllowDirty);
        if (!FixRes)
        {
            std::vector<Diagnostic> Diags{std::move(FixRes.error())};
            emitDiagnostics(ErrLog, FallbackSources, Diags, ErrorStyle, Color);
            return ToolExitCode::CheckFailed;
        }
        OutLog.info("ink-lint: {} {} edit(s)", FixDryRun ? "validated (dry-run)" : "applied", *FixRes);
    }

    return HasError ? ToolExitCode::CheckFailed : ToolExitCode::Success;
}
