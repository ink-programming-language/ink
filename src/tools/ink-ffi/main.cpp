#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/ffigen/c_header_exporter.h"
#include "ink/toolchain/ffigen/clang_header_importer.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#endif

namespace
{
    namespace fs = std::filesystem;
    namespace ffi = ink::toolchain::ffigen;
    namespace drv = ink::toolchain::driver;

    using ink::core::ColorPolicy;
    using ink::core::Diagnostic;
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
        return "Usage:\n"
               "  ink-ffi export-header --meta <PKG.inkmeta> -o <OUT.h> [OPTIONS]\n"
               "  ink-ffi import-header <INPUT.h> -o <OUT.ink> [OPTIONS] [-- CLANG_ARGS...]\n"
               "Options (export-header):\n"
               "  --meta <PATH>                  Target package .inkmeta file\n"
               "  --with-dep <PKG=PATH>          Dependency .inkmeta file (repeatable)\n"
               "  -o <OUT.h>                     Output header path\n"
               "  --lang <c11|cpp17>             Output language dialect (default: c11)\n"
               "  --guard <MACRO>                Include guard macro name\n"
               "  --namespace <NS>               C++ namespace wrapper (cpp17 only)\n"
               "  --dll-import-macro <MACRO>     Optional DLL import/export macro prefix\n"
               "  --emit-static-asserts          Emit sizeof/alignof/offsetof asserts (default)\n"
               "  --no-static-asserts            Omit static layout assertions\n"
               "  --target <TRIPLE>              Target triple\n"
               "Options (import-header):\n"
               "  -o <OUT.ink>                   Output Ink module path\n"
               "  --target <TRIPLE>              Target triple\n"
               "  --allowlist-func <PATTERN>     Function name allowlist pattern\n"
               "  --allowlist-type <PATTERN>     Type name allowlist pattern\n"
               "  --allowlist-var <PATTERN>      Global variable allowlist pattern\n"
               "  --blocklist-item <PATTERN>     Item name blocklist pattern\n"
               "  --opaque-type <PATTERN>        Force matching types to be opaque\n"
               "  -- <CLANG_ARGS...>             Passthrough Clang arguments (-I, -D, etc.)\n"
               "Common options:\n"
               "  --error-format <human|short|json|sarif> Diagnostic format\n"
               "  --color <auto|always|never>    Color policy\n"
               "  -h, --help                     Show help\n"
               "  -V, --version                  Show version";
    }

    void emitDiagnostics(spdlog::logger& ErrLog, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color)
    {
        if (Diags.empty())
        {
            return;
        }
        ink::core::SourceManager EmptySources;
        ink::core::StructuredDiagnosticFormatter Formatter(EmptySources, Style, Color == ColorPolicy::Always);
        if (Style == DiagnosticOutputStyle::Sarif210)
        {
            ErrLog.info("{}", Formatter.formatSarifLog(Diags, "ink-ffi", ink::core::DefaultInkVersion.toString(), false));
            return;
        }
        for (const auto& D : Diags)
        {
            ErrLog.info("{}", Formatter.formatDiagnostic(D));
        }
    }

    bool writeOutputFile(const fs::path& Path, std::string_view Content, std::string& ErrorOut)
    {
        std::error_code MkEc;
        if (Path.has_parent_path())
        {
            fs::create_directories(Path.parent_path(), MkEc);
        }
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        if (!Out.is_open())
        {
            ErrorOut = "unable to open output file for writing";
            return false;
        }
        Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
        Out.flush();
        if (!Out.good())
        {
            ErrorOut = "failed to write output file";
            return false;
        }
        return true;
    }
} // namespace

int main(int Argc, char** Argv)
{
    auto StdoutSink = std::make_shared<spdlog::sinks::stdout_sink_mt>();
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    spdlog::logger OutLog("ink_ffi_stdout", StdoutSink);
    spdlog::logger ErrLog("ink_ffi_stderr", StderrSink);
    OutLog.set_pattern("%v");
    ErrLog.set_pattern("%v");

    const std::vector<std::string> Args = collectArgs(Argc, Argv);
    if (Args.size() < 2U)
    {
        OutLog.info("{}", buildHelpText());
        return ToolExitCode::InvocationFailed;
    }

    const std::string_view Subcmd = Args[1];
    if (Subcmd == "-h" || Subcmd == "--help")
    {
        OutLog.info("{}", buildHelpText());
        return ToolExitCode::Success;
    }
    if (Subcmd == "-V" || Subcmd == "--version")
    {
        OutLog.info("ink-ffi {} (clang-import={})", ink::core::DefaultInkVersion.toString(), ffi::ClangHeaderImporter::isClangImportEnabled() ? "enabled" : "disabled");
        return ToolExitCode::Success;
    }

    DiagnosticOutputStyle ErrorStyle = DiagnosticOutputStyle::Human;
    ColorPolicy Color = ColorPolicy::Auto;

    if (Subcmd == "export-header")
    {
        std::string MetaPath;
        std::string OutputPath;
        std::vector<std::pair<std::string, std::string>> Deps;
        drv::TargetSpecInput TargetSpec;
        ffi::HeaderExportOptions ExportOpts;

        for (std::size_t I = 2U; I < Args.size(); ++I)
        {
            const std::string_view Arg = Args[I];
            if (Arg == "-h" || Arg == "--help")
            {
                OutLog.info("{}", buildHelpText());
                return ToolExitCode::Success;
            }
            if (Arg == "--meta" && I + 1U < Args.size())
            {
                MetaPath = Args[++I];
            }
            else if (Arg == "--with-dep" && I + 1U < Args.size())
            {
                const std::string Val = Args[++I];
                const std::size_t Eq = Val.find('=');
                if (Eq == std::string::npos || Eq == 0U || Eq + 1U >= Val.size())
                {
                    ErrLog.info("ink-ffi: --with-dep expects PKG=PATH, got '{}'", Val);
                    return ToolExitCode::InvocationFailed;
                }
                Deps.emplace_back(Val.substr(0U, Eq), Val.substr(Eq + 1U));
            }
            else if (Arg == "-o" && I + 1U < Args.size())
            {
                OutputPath = Args[++I];
            }
            else if (Arg == "--lang" && I + 1U < Args.size())
            {
                const std::string_view L = Args[++I];
                if (L == "c11")
                {
                    ExportOpts.Language = ffi::ExportLanguage::C11;
                }
                else if (L == "cpp17")
                {
                    ExportOpts.Language = ffi::ExportLanguage::Cpp17;
                }
                else
                {
                    ErrLog.info("ink-ffi: unsupported --lang '{}'", L);
                    return ToolExitCode::InvocationFailed;
                }
            }
            else if (Arg == "--guard" && I + 1U < Args.size())
            {
                ExportOpts.IncludeGuardMacro = Args[++I];
            }
            else if (Arg == "--namespace" && I + 1U < Args.size())
            {
                ExportOpts.CppNamespace = Args[++I];
            }
            else if (Arg == "--dll-import-macro" && I + 1U < Args.size())
            {
                ExportOpts.DllImportMacro = Args[++I];
            }
            else if (Arg == "--emit-static-asserts")
            {
                ExportOpts.EmitStaticLayoutAsserts = true;
            }
            else if (Arg == "--no-static-asserts")
            {
                ExportOpts.EmitStaticLayoutAsserts = false;
            }
            else if (Arg == "--target" && I + 1U < Args.size())
            {
                TargetSpec.Triple = Args[++I];
            }
            else if (Arg == "--error-format" && I + 1U < Args.size())
            {
                const std::string_view V = Args[++I];
                ErrorStyle = (V == "short") ? DiagnosticOutputStyle::Short : ((V == "json") ? DiagnosticOutputStyle::JsonLines : ((V == "sarif") ? DiagnosticOutputStyle::Sarif210 : DiagnosticOutputStyle::Human));
            }
            else if (Arg == "--color" && I + 1U < Args.size())
            {
                const std::string_view V = Args[++I];
                Color = (V == "always") ? ColorPolicy::Always : ((V == "never") ? ColorPolicy::Never : ColorPolicy::Auto);
            }
            else
            {
                ErrLog.info("ink-ffi: unknown option '{}'", Arg);
                return ToolExitCode::InvocationFailed;
            }
        }

        if (MetaPath.empty() || OutputPath.empty())
        {
            ErrLog.info("ink-ffi export-header: --meta and -o are required");
            return ToolExitCode::InvocationFailed;
        }

        auto ResolvedTarget = drv::TargetSpecResolver::resolve(TargetSpec);
        if (!ResolvedTarget)
        {
            std::vector<Diagnostic> Diags{std::move(ResolvedTarget.error())};
            emitDiagnostics(ErrLog, Diags, ErrorStyle, Color);
            return ToolExitCode::InvocationFailed;
        }

        ink::inkmeta::PackageStoreRegistry Registry;
        for (const auto& [Pkg, Path] : Deps)
        {
            if (auto Loaded = Registry.loadAndRegisterPackage(Pkg, Path, false); !Loaded)
            {
                ErrLog.info("ink-ffi: failed to load dependency '{}': {}", Pkg, Loaded.error().Message);
                return ToolExitCode::CheckFailed;
            }
        }
        auto TargetStoreRes = Registry.loadInspectionRoot(MetaPath);
        if (!TargetStoreRes)
        {
            ErrLog.info("ink-ffi: failed to load target metadata '{}': {}", MetaPath, TargetStoreRes.error().Message);
            return ToolExitCode::CheckFailed;
        }
        if (auto Wired = Registry.wireAndVerifyAllDependencies(); !Wired)
        {
            ErrLog.info("ink-ffi: failed to wire dependencies: {}", Wired.error().Message);
            return ToolExitCode::CheckFailed;
        }

        auto HeaderRes = ffi::CHeaderExporter::exportHeader(Registry, **TargetStoreRes, ResolvedTarget->Target, ExportOpts);
        if (!HeaderRes)
        {
            std::vector<Diagnostic> Diags{std::move(HeaderRes.error())};
            emitDiagnostics(ErrLog, Diags, ErrorStyle, Color);
            return ToolExitCode::CheckFailed;
        }

        std::string WriteErr;
        if (!writeOutputFile(fromUtf8Path(OutputPath), *HeaderRes, WriteErr))
        {
            ErrLog.info("ink-ffi: {}: {}", OutputPath, WriteErr);
            return ToolExitCode::InvocationFailed;
        }
        return ToolExitCode::Success;
    }

    if (Subcmd == "import-header")
    {
        std::string InputHeader;
        std::string OutputPath;
        ffi::HeaderImportOptions ImportOpts;
        bool Passthrough = false;

        for (std::size_t I = 2U; I < Args.size(); ++I)
        {
            const std::string_view Arg = Args[I];
            if (Passthrough)
            {
                ImportOpts.ClangArgs.emplace_back(Arg);
                continue;
            }
            if (Arg == "--")
            {
                Passthrough = true;
                continue;
            }
            if (Arg == "-h" || Arg == "--help")
            {
                OutLog.info("{}", buildHelpText());
                return ToolExitCode::Success;
            }
            if (Arg == "-o" && I + 1U < Args.size())
            {
                OutputPath = Args[++I];
            }
            else if (Arg == "--target" && I + 1U < Args.size())
            {
                ImportOpts.TargetSpec.Triple = Args[++I];
            }
            else if (Arg == "--allowlist-func" && I + 1U < Args.size())
            {
                ImportOpts.AllowlistFunctions.push_back(Args[++I]);
            }
            else if (Arg == "--allowlist-type" && I + 1U < Args.size())
            {
                ImportOpts.AllowlistTypes.push_back(Args[++I]);
            }
            else if (Arg == "--allowlist-var" && I + 1U < Args.size())
            {
                ImportOpts.AllowlistVars.push_back(Args[++I]);
            }
            else if (Arg == "--blocklist-item" && I + 1U < Args.size())
            {
                ImportOpts.BlocklistItems.push_back(Args[++I]);
            }
            else if (Arg == "--opaque-type" && I + 1U < Args.size())
            {
                ImportOpts.OpaqueTypes.push_back(Args[++I]);
            }
            else if (Arg == "--error-format" && I + 1U < Args.size())
            {
                const std::string_view V = Args[++I];
                ErrorStyle = (V == "short") ? DiagnosticOutputStyle::Short : ((V == "json") ? DiagnosticOutputStyle::JsonLines : ((V == "sarif") ? DiagnosticOutputStyle::Sarif210 : DiagnosticOutputStyle::Human));
            }
            else if (Arg == "--color" && I + 1U < Args.size())
            {
                const std::string_view V = Args[++I];
                Color = (V == "always") ? ColorPolicy::Always : ((V == "never") ? ColorPolicy::Never : ColorPolicy::Auto);
            }
            else if (!Arg.starts_with('-') && InputHeader.empty())
            {
                InputHeader = std::string(Arg);
            }
            else
            {
                ErrLog.info("ink-ffi: unknown option '{}'", Arg);
                return ToolExitCode::InvocationFailed;
            }
        }

        if (InputHeader.empty() || OutputPath.empty())
        {
            ErrLog.info("ink-ffi import-header: <INPUT.h> and -o <OUT.ink> are required");
            return ToolExitCode::InvocationFailed;
        }

        auto InkRes = ffi::ClangHeaderImporter::importHeader(InputHeader, ImportOpts);
        if (!InkRes)
        {
            std::vector<Diagnostic> Diags{std::move(InkRes.error())};
            emitDiagnostics(ErrLog, Diags, ErrorStyle, Color);
            return ToolExitCode::CheckFailed;
        }

        std::string WriteErr;
        if (!writeOutputFile(fromUtf8Path(OutputPath), *InkRes, WriteErr))
        {
            ErrLog.info("ink-ffi: {}: {}", OutputPath, WriteErr);
            return ToolExitCode::InvocationFailed;
        }
        return ToolExitCode::Success;
    }

    ErrLog.info("ink-ffi: unknown subcommand '{}'", Subcmd);
    return ToolExitCode::InvocationFailed;
}
