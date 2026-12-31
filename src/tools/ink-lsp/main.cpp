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
    const auto CliArgs = std::span<const std::string>(Args).subspan(1U);
    ink::toolchain::cli::prescanDiagnosticFormat(CliArgs, Common.ErrorStyle, Common.Color);
    auto Fail = [&](const ink::core::Diagnostic& Entry)
    {
        ink::core::SourceManager Sources;
        ink::core::StructuredDiagnosticFormatter Formatter(Sources, Common.ErrorStyle, ink::toolchain::cli::useColor(Common.ErrorStyle, Common.Color));
        for (const auto& Line : Formatter.formatBatch(std::span(&Entry, 1U), "ink-lsp", ink::core::DefaultInkVersion.toString()))
        {
            Log.error("{}", Line);
        }
        return ink::core::classifyDiagnosticExitCode(Entry);
    };

    ws::WorkspacePlanParseState PlanState;
    ws::WorkspacePlanRegisterOptions WsOpts;
    WsOpts.IncludePackageSelection = false;
    WsOpts.IncludeProfile = false;
    WsOpts.IncludeFeatures = true;
    WsOpts.IncludeBuildControls = false;
    WsOpts.IncludeTargetCpuAndFeatures = false;
    WsOpts.IncludeCodegen = false;
    WsOpts.IncludeConfigAndLimits = true;
    WsOpts.IncludeLintOverrides = false;
    WsOpts.IncludeLinker = false;
    WsOpts.IncludeTargetDir = false;
    WsOpts.IncludeNativeToolchain = false;

    bool ExplicitStdio = false;
    std::optional<std::string> SocketAddr;
    std::optional<std::string> PipeName;
    std::uint64_t MemoryLimitMb = 0U;
    spdlog::level::level_enum LogLevel = spdlog::level::info;
    bool ExplicitLogLevel = false;

    static constexpr ink::toolchain::cli::Choice<spdlog::level::level_enum> LogLevels[] = {
        {"trace", spdlog::level::trace},
        {"debug", spdlog::level::debug},
        {"info", spdlog::level::info},
        {"warn", spdlog::level::warn},
        {"error", spdlog::level::err},
    };

    ink::toolchain::cli::OptionParser Parser("Usage: ink-lsp [OPTIONS]");
    ink::toolchain::cli::registerCommonOptions(Parser, Common);
    ws::registerWorkspacePlanOptions(Parser, ServerOpts.EnvOptions, PlanState, WsOpts);
    Parser.flag("--stdio", ExplicitStdio, "Communicate using LSP JSON-RPC over stdin/stdout (default)");
    Parser.optionalString("--socket", "<HOST:PORT>", SocketAddr, "Communicate using LSP JSON-RPC over TCP socket");
    Parser.optionalString("--pipe", "<NAME>", PipeName, "Communicate using LSP JSON-RPC over platform named pipe / Unix socket");
    Parser.optionalString("--workspace", "<DIR>", ServerOpts.InitialWorkspaceDir, "Initial workspace root directory");
    Parser.choice("--log-level", "<trace|debug|info|warn|error>", LogLevels, LogLevel, "Set diagnostic log verbosity");
    Parser.uint32("--worker-threads", "<N>", ServerOpts.WorkerThreads, "Background query worker pool thread count");
    Parser.uint64("--memory-limit-mb", "<N>", MemoryLimitMb, "Cache memory limit in MiB");
    Parser.flag("--allow-ide-comptime-io,--allow-comptime-io", ServerOpts.AllowComptimeIo, "Allow comptime file I/O permitted by package manifest");

    auto ParseRes = Parser.parse(CliArgs, ink::toolchain::cli::OptionParseOptions{.CaptureDoubleDashTail = false});
    if (!ParseRes)
    {
        return Fail(ParseRes.error());
    }
    if (!ParseRes->Positionals.empty())
    {
        return Fail(ink::toolchain::cli::invalidOption(ParseRes->Positionals.front(), "unexpected positional argument"));
    }
    const int TransportCount = (ExplicitStdio ? 1 : 0) + (SocketAddr.has_value() ? 1 : 0) + (PipeName.has_value() ? 1 : 0);
    if (TransportCount > 1)
    {
        return Fail(ink::toolchain::cli::invalidOption("--stdio/--socket/--pipe", "transport options are mutually exclusive"));
    }
    for (const std::string& Arg : CliArgs)
    {
        if (Arg == "--log-level" || Arg.starts_with("--log-level="))
        {
            ExplicitLogLevel = true;
            break;
        }
    }
    if (MemoryLimitMb > 0U)
    {
        ServerOpts.MemoryLimitBytes = MemoryLimitMb * 1024ULL * 1024ULL;
    }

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
        OutLog.info("{}", Parser.helpText());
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

    if (ExplicitLogLevel)
    {
        Log.set_level(LogLevel);
    }
    else if (Common.Verbose)
    {
        Log.set_level(spdlog::level::debug);
    }

    std::unique_ptr<lsp::JsonRpcTransport> Transport;
    if (SocketAddr.has_value())
    {
        auto Res = lsp::createSocketJsonRpcTransport(*SocketAddr);
        if (!Res)
        {
            return Fail(ink::toolchain::cli::invalidOption("--socket", Res.error()));
        }
        Transport = std::move(*Res);
        Log.debug("ink-lsp: connected TCP socket transport {}", *SocketAddr);
    }
    else if (PipeName.has_value())
    {
        auto Res = lsp::createPipeJsonRpcTransport(*PipeName);
        if (!Res)
        {
            return Fail(ink::toolchain::cli::invalidOption("--pipe", Res.error()));
        }
        Transport = std::move(*Res);
        Log.debug("ink-lsp: connected pipe transport {}", *PipeName);
    }
    else
    {
        Transport = lsp::createStdioJsonRpcTransport();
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
    Host.setExtraCodeActionProvider([LintManager, &Vfs](const ws::CheckedPackage& Package, std::string_view CanonicalPath, ink::core::SourceRange Range, const ide::DocumentSnapshot& Doc, std::span<const ink::core::Diagnostic> BaseDiagnostics) -> std::vector<ide::CodeAction>
                                    {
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
                                        const std::string NormCanon = ide::VirtualFileSystem::normalizePath(CanonicalPath);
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
                                            std::optional<std::uint32_t> MatchedDiagIdx;
                                            for (std::uint32_t I = 0U; I < static_cast<std::uint32_t>(BaseDiagnostics.size()); ++I)
                                            {
                                                if (BaseDiagnostics[I].Kind == F.Diag.Kind && BaseDiagnostics[I].Span == F.Diag.Span)
                                                {
                                                    MatchedDiagIdx = I;
                                                    break;
                                                }
                                            }
                                            for (const auto& Fix : F.Fixes)
                                            {
                                                if (!Fix.FileEdits.contains(std::string(CanonicalPath)) && !Fix.FileEdits.contains(NormCanon))
                                                {
                                                    continue;
                                                }
                                                ide::CodeAction Act;
                                                Act.Title = Fix.Message + " (" + F.RuleName + ")";
                                                Act.DiagnosticIndex = MatchedDiagIdx;
                                                Act.MachineApplicable = Fix.MachineApplicable;
                                                bool AllOriginalsCaptured = true;
                                                for (const auto& [EditPath, Edits] : Fix.FileEdits)
                                                {
                                                    const std::string NormEdit = ide::VirtualFileSystem::normalizePath(EditPath);
                                                    Act.Edit.FileEdits[NormEdit] = Edits;
                                                    if (NormEdit == NormCanon)
                                                    {
                                                        Act.Edit.OriginalDocuments.emplace(NormEdit, Doc);
                                                    }
                                                    else if (auto Cap = Vfs.capture(NormEdit); Cap.has_value())
                                                    {
                                                        Act.Edit.OriginalDocuments.emplace(NormEdit, std::move(*Cap));
                                                    }
                                                    else
                                                    {
                                                        AllOriginalsCaptured = false;
                                                        break;
                                                    }
                                                }
                                                if (AllOriginalsCaptured)
                                                {
                                                    Actions.push_back(std::move(Act));
                                                }
                                            }
                                        }
                                        return Actions;
                                    });

    // Attempt to resolve workspace upfront if --workspace, --manifest-path, or a nearby ink.toml exists.
    auto Cwd = ink::toolchain::cli::currentDirectory();
    if (!Cwd)
    {
        return Fail(Cwd.error());
    }
    const std::string StartDir = ServerOpts.InitialWorkspaceDir.has_value() ? *ServerOpts.InitialWorkspaceDir : *Cwd;
    auto GraphRes = ws::WorkspaceResolver::resolve(StartDir, ServerOpts.EnvOptions);
    if (GraphRes)
    {
        Host.configureWorkspace(std::move(*GraphRes), ServerOpts.EnvOptions, ServerOpts.AllowComptimeIo);
        Log.debug("ink-lsp: workspace configured from {}", StartDir);
    }
    else if (ServerOpts.EnvOptions.ExplicitManifestPath || ServerOpts.InitialWorkspaceDir.has_value())
    {
        return Fail(GraphRes.error());
    }

    lsp::LspServer Server(std::move(Transport), Host, Vfs, std::move(ServerOpts));
    return Server.run();
}
