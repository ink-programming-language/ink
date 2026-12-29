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
#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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
    namespace ide = ink::toolchain::ide;
    namespace lsp = ink::toolchain::lsp;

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
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger Log("ink_lsp_log", StderrSink);
    Log.set_pattern("%v");

    const std::vector<std::string> Args = collectArgs(Argc, Argv);
    const auto ExePath = Args.empty() ? std::nullopt : resolveExecutablePath(Args[0]);

    lsp::LspServerOptions ServerOpts;
    ServerOpts.EnvOptions.ExecutablePath = ExePath;
    bool ShowHelp = false;
    bool ShowVersion = false;

    for (std::size_t I = 1U; I < Args.size(); ++I)
    {
        const std::string_view Arg = Args[I];
        if (Arg == "-h" || Arg == "--help")
        {
            ShowHelp = true;
        }
        else if (Arg == "-V" || Arg == "--version")
        {
            ShowVersion = true;
        }
        else if (Arg == "--stdio")
        {
            // Default mode.
        }
        else if (Arg == "--allow-comptime-io")
        {
            ServerOpts.AllowComptimeIo = true;
        }
        else if (Arg == "--log-file" && I + 1U < Args.size())
        {
            ServerOpts.LogFilePath = Args[++I];
        }
        else if (Arg == "--manifest-path" && I + 1U < Args.size())
        {
            ServerOpts.EnvOptions.ExplicitManifestPath = Args[++I];
        }
        else if (Arg == "--target" && I + 1U < Args.size())
        {
            ServerOpts.EnvOptions.TargetSpec.Triple = Args[++I];
        }
        else if (Arg == "--sysroot" && I + 1U < Args.size())
        {
            ServerOpts.EnvOptions.ExplicitSysroot = Args[++I];
        }
        else
        {
            Log.info("ink-lsp: unknown or incomplete option '{}'", Arg);
            return ink::core::ToolExitCode::InvocationFailed;
        }
    }

    if (ShowVersion)
    {
        auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
        spdlog::logger OutLog("ink_lsp_version", StdoutSink);
        OutLog.set_pattern("%v");
        OutLog.info("ink-lsp {}", ink::core::DefaultInkVersion.toString());
        return ink::core::ToolExitCode::Success;
    }
    if (ShowHelp)
    {
        auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
        spdlog::logger OutLog("ink_lsp_help", StdoutSink);
        OutLog.set_pattern("%v");
        OutLog.info("{}", buildHelpText());
        return ink::core::ToolExitCode::Success;
    }

    if (ServerOpts.LogFilePath.has_value())
    {
        auto FileSink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(*ServerOpts.LogFilePath, true);
        Log = spdlog::logger("ink_lsp_file", FileSink);
        Log.set_pattern("[%H:%M:%S] %v");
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
    std::error_code CwdEc;
    const fs::path Cwd = fs::current_path(CwdEc);
    if (!CwdEc)
    {
        auto GraphRes = ws::WorkspaceResolver::resolve(utf8Path(Cwd), ServerOpts.EnvOptions);
        if (GraphRes.has_value())
        {
            Host.configureWorkspace(std::move(*GraphRes), ServerOpts.EnvOptions, ServerOpts.AllowComptimeIo);
            Log.info("ink-lsp: workspace configured");
        }
        else if (ServerOpts.EnvOptions.ExplicitManifestPath.has_value())
        {
            Log.info("ink-lsp: failed to resolve explicit manifest '{}'", *ServerOpts.EnvOptions.ExplicitManifestPath);
            return ink::core::ToolExitCode::InvocationFailed;
        }
    }

    lsp::LspServer Server(lsp::createStdioJsonRpcTransport(), Host, Vfs, std::move(ServerOpts));
    return Server.run();
}
