#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/toolchain/ide/analysis_host.h"
#include "ink/toolchain/ide/vfs.h"
#include "ink/toolchain/lint/lint_pass.h"
#include "ink/toolchain/lsp/lsp_server.h"
#include "ink/toolchain/lsp/transport.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
#include <fstream>
#include <spdlog/sinks/stdout_sinks.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    namespace ws = ink::toolchain::workspace;
    namespace ide = ink::toolchain::ide;
    namespace lsp = ink::toolchain::lsp;

    std::string buildHelpText()
    {
        return "Usage: ink-lsp [OPTIONS]\n"
               "Options:\n"
               "  --stdio                  Communicate using LSP JSON-RPC over stdin/stdout (default)\n"
               "  --log-file <PATH>        Write server diagnostic logs to file instead of stderr\n"
               "  --manifest-path <PATH>   Explicit workspace/package ink.toml path\n"
               "  --target <TRIPLE>        Target triple\n"
               "  --sysroot <DIR>          Explicit Ink sysroot directory\n"
               "  --allow-comptime-io      Allow comptime file I/O permitted by package manifest\n"
               "  -h, --help               Show help\n"
               "  -V, --version            Show version";
    }
} // namespace

int main(int Argc, char** Argv)
{
    // stdout is STRICTLY reserved for LSP Content-Length JSON-RPC frames! All logs go to stderr or --log-file.
    std::ofstream LogStream;
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger Log("ink_lsp_log", StderrSink);
    Log.set_pattern("%v");

    const auto Collected = ink::toolchain::cli::collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        Log.error("unable to decode command line");
        return ink::core::ToolExitCode::InvocationFailed;
    }
    const auto& Args = *Collected;
    const auto ExePath = Args.empty() ? std::nullopt : ink::toolchain::cli::resolveExecutablePath(Args[0]);

    lsp::LspServerOptions ServerOpts;
    ServerOpts.EnvOptions.ExecutablePath = ExePath;
    ink::toolchain::cli::CommonOptions Common;
    auto Fail = [&](const ink::core::Diagnostic& Entry)
    {
        ink::core::SourceManager Sources;
        ink::core::StructuredDiagnosticFormatter Formatter(Sources, Common.ErrorStyle, ink::toolchain::cli::useColor(Common.ErrorStyle, Common.Color));
        if (Common.ErrorStyle == ink::core::DiagnosticOutputStyle::Sarif210)
        {
            Log.error("{}", Formatter.formatSarifLog(std::span(&Entry, 1U), "ink-lsp", ink::core::DefaultInkVersion.toString(), false));
        }
        else
        {
            Log.error("{}", Formatter.formatDiagnostic(Entry));
        }
        return ink::core::ToolExitCode::InvocationFailed;
    };

    ws::WorkspacePlanParseState PlanState;
    ws::WorkspacePlanRegisterOptions WsOpts;
    WsOpts.IncludePackageSelection = false;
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

    bool StdioMode = true;
    ink::toolchain::cli::OptionParser Parser("Usage: ink-lsp [OPTIONS]");
    ink::toolchain::cli::registerCommonOptions(Parser, Common);
    ws::registerWorkspacePlanOptions(Parser, ServerOpts.EnvOptions, PlanState, WsOpts);
    Parser.flag("--stdio", StdioMode, "Communicate using LSP JSON-RPC over stdin/stdout (default)");
    Parser.flag("--allow-comptime-io", ServerOpts.AllowComptimeIo, "Allow comptime file I/O permitted by package manifest");

    auto ParseRes = Parser.parse(std::span<const std::string>(Args).subspan(1U), ink::toolchain::cli::OptionParseOptions{.CaptureDoubleDashTail = false});
    if (!ParseRes)
    {
        return Fail(ParseRes.error());
    }
    if (!ParseRes->Positionals.empty())
    {
        return Fail(ink::toolchain::cli::invalidOption(ParseRes->Positionals.front(), "unexpected positional argument"));
    }
    static_cast<void>(StdioMode);

    if (auto Valid = Common.validate(); !Valid)
    {
        return Fail(Valid.error());
    }
    ServerOpts.LogFilePath = Common.LogFile;
    if (Common.ShowVersion)
    {
        auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
        spdlog::logger OutLog("ink_lsp_version", StdoutSink);
        OutLog.set_pattern("%v");
        OutLog.info("ink-lsp {}", ink::core::DefaultInkVersion.toString());
        return ink::core::ToolExitCode::Success;
    }
    if (Common.ShowHelp)
    {
        auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
        spdlog::logger OutLog("ink_lsp_help", StdoutSink);
        OutLog.set_pattern("%v");
        OutLog.info("{}", buildHelpText());
        return ink::core::ToolExitCode::Success;
    }

    if (ServerOpts.LogFilePath.has_value())
    {
        LogStream.open(ink::core::validatedPath(*ServerOpts.LogFilePath), std::ios::app | std::ios::binary);
        if (!LogStream)
        {
            return Fail(ink::toolchain::cli::invalidOption("--log-file", "could not open log file"));
        }
        auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(LogStream, true);
        Log = spdlog::logger("ink_lsp_file", FileSink);
        Log.set_pattern("[%H:%M:%S] %v");
    }

    if (Common.Verbose)
    {
        Log.set_level(spdlog::level::debug);
        Log.debug("ink-lsp: starting stdio transport");
    }
    ide::VirtualFileSystem Vfs;
    ide::AnalysisHost Host(Vfs);

    auto LintRegistry = std::make_shared<ink::sema::LintRegistry>();
    const auto ExtRegs = ink::toolchain::lint::builtinExtensionLintRegistrations();
    std::string LintRegErr;
    if (LintRegistry->registerExtensions(ExtRegs, LintRegErr))
    {
        Host.setValidatedLints(LintRegistry);
    }

    auto LintManager = std::make_shared<ink::toolchain::lint::LintPassManager>();
    ink::toolchain::lint::registerBuiltinLintPasses(*LintManager);
    Host.setExtraCodeActionProvider([LintManager](const ws::CheckedPackage& Package, std::string_view CanonicalPath, ink::core::SourceRange Range, const ide::DocumentSnapshot& Doc, std::span<const ink::core::Diagnostic> BaseDiagnostics) -> std::vector<ide::CodeAction>
                                    {
                                        static_cast<void>(Doc);
                                        static_cast<void>(BaseDiagnostics);
                                        std::vector<const ink::hir::HirModule*> HirMods;
                                        for (const std::string& ModPath : Package.modulePaths())
                                        {
                                            if (const auto* Mod = Package.findHirModule(ModPath); Mod != nullptr)
                                            {
                                                HirMods.push_back(Mod);
                                            }
                                        }
                                        const auto Findings = LintManager->runOnModules(Package.session(), HirMods);
                                        std::vector<ide::CodeAction> Actions;
                                        for (const auto& F : Findings)
                                        {
                                            const std::size_t FB = F.Diag.Span.isValid() ? F.Diag.Span.getBegin().getByteOffset() : 0U;
                                            const std::size_t FE = F.Diag.Span.isValid() ? F.Diag.Span.getEnd().getByteOffset() : 0U;
                                            const std::size_t RB = Range.isValid() ? Range.getBegin().getByteOffset() : 0U;
                                            const std::size_t RE = Range.isValid() ? Range.getEnd().getByteOffset() : 0U;
                                            if (Range.isValid() && F.Diag.Span.isValid() && (FE < RB || FB > RE))
                                            {
                                                continue;
                                            }
                                            for (const auto& Fix : F.Fixes)
                                            {
                                                if (!Fix.FileEdits.contains(std::string(CanonicalPath)))
                                                {
                                                    continue;
                                                }
                                                ide::CodeAction Act;
                                                Act.Title = Fix.Message + " (" + F.RuleName + ")";
                                                Act.MachineApplicable = Fix.MachineApplicable;
                                                Act.Edit.FileEdits = Fix.FileEdits;
                                                Act.Edit.OriginalDocuments.emplace(std::string(CanonicalPath), Doc);
                                                Actions.push_back(std::move(Act));
                                            }
                                        }
                                        return Actions;
                                    });

    // Attempt to resolve workspace upfront if --manifest-path or a nearby ink.toml exists.
    auto Cwd = ink::toolchain::cli::currentDirectory();
    if (!Cwd)
    {
        return Fail(Cwd.error());
    }
    auto GraphRes = ws::WorkspaceResolver::resolve(*Cwd, ServerOpts.EnvOptions);
    if (GraphRes)
    {
        Host.configureWorkspace(std::move(*GraphRes), ServerOpts.EnvOptions, ServerOpts.AllowComptimeIo);
        Log.debug("ink-lsp: workspace configured");
    }
    else if (ServerOpts.EnvOptions.ExplicitManifestPath)
    {
        return Fail(GraphRes.error());
    }

    lsp::LspServer Server(lsp::createStdioJsonRpcTransport(), Host, Vfs, std::move(ServerOpts));
    return Server.run();
}
