#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/version.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/ffigen/c_header_exporter.h"
#include "ink/toolchain/ffigen/clang_header_importer.h"

#include <spdlog/logger.h>
#include <spdlog/sinks/ostream_sink.h>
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

namespace
{
    namespace fs = std::filesystem;
    namespace cli = ink::toolchain::cli;
    namespace ffi = ink::toolchain::ffigen;
    namespace drv = ink::toolchain::driver;

    using ink::core::ColorPolicy;
    using ink::core::Diagnostic;
    using ink::core::DiagnosticKind;
    using ink::core::DiagnosticOutputStyle;
    using ink::core::ToolExitCode;

    void emitDiagnostics(spdlog::logger& ErrLog, std::span<const Diagnostic> Diags, DiagnosticOutputStyle Style, ColorPolicy Color, bool SuppressSarif = false)
    {
        ink::core::SourceManager EmptySources;
        const ink::core::StructuredDiagnosticFormatter Formatter(EmptySources, Style, cli::useColor(Style, Color));
        for (const auto& Line : Formatter.formatBatch(Diags, "ink-ffi", ink::core::DefaultInkVersion.toString(), false, SuppressSarif))
        {
            ErrLog.info("{}", Line);
        }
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

    const auto Collected = cli::collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        ErrLog.error("unable to decode command line");
        return ToolExitCode::InvocationFailed;
    }

    cli::CommonOptions Common;
    const auto RawArgs = std::span<const std::string>(*Collected).subspan(1U);
    cli::prescanDiagnosticFormat(RawArgs, Common.ErrorStyle, Common.Color);

    auto Fail = [&](Diagnostic Entry, std::optional<int> OverrideExit = std::nullopt)
    {
        const int Code = OverrideExit.value_or(ink::core::classifyDiagnosticExitCode(Entry));
        emitDiagnostics(ErrLog, std::span(&Entry, 1U), Common.ErrorStyle, Common.Color);
        return Code;
    };

    auto Expanded = drv::ResponseFileExpander::expand(RawArgs);
    if (!Expanded)
    {
        return Fail(std::move(Expanded.error()), ToolExitCode::InvocationFailed);
    }
    const auto& Args = *Expanded;

    cli::OptionParser TopParser("Usage: ink-ffi <export-header|import-header> [OPTIONS]");
    TopParser.helpSection("Subcommands:")
        .subcommand("export-header --meta <PKG.inkmeta> -o <OUT.h>", "Export C11/C++17 header from .inkmeta")
        .subcommand("import-header <INPUT.h> -o <OUT.ink> [-- CLANG_ARGS...]", "Import C header declarations to Ink");
    cli::registerCommonOptions(TopParser, Common);
    auto TopRes = TopParser.parse(Args, cli::OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false});
    if (!TopRes)
    {
        return Fail(std::move(TopRes.error()), ToolExitCode::InvocationFailed);
    }

    std::ofstream TraceFile;
    std::shared_ptr<spdlog::logger> TraceLog;
    auto FinishOptions = [&](const cli::OptionParser& ActiveParser) -> std::optional<int>
    {
        auto Action = cli::evaluateCommonOptions(Common);
        if (!Action)
        {
            return Fail(std::move(Action.error()), ToolExitCode::InvocationFailed);
        }
        if (*Action == cli::CommonOptionAction::ShowHelp)
        {
            OutLog.info("{}", ActiveParser.helpText());
            return ToolExitCode::Success;
        }
        if (*Action == cli::CommonOptionAction::ShowVersion)
        {
            OutLog.info("ink-ffi {} (clang-import={})", ink::core::DefaultInkVersion.toString(), ffi::ClangHeaderImporter::isClangImportEnabled() ? "enabled" : "disabled");
            return ToolExitCode::Success;
        }
        if (Common.Verbose && Common.LogFile.has_value() && TraceLog == nullptr)
        {
            TraceFile.open(ink::core::validatedPath(*Common.LogFile), std::ios::app | std::ios::binary);
            if (!TraceFile)
            {
                return Fail(cli::invalidOption("--log-file", "could not open log file"), ToolExitCode::InvocationFailed);
            }
            auto FileSink = std::make_shared<spdlog::sinks::ostream_sink_mt>(TraceFile);
            TraceLog = std::make_shared<spdlog::logger>("ink_ffi_trace", FileSink);
            TraceLog->set_pattern("%v");
        }
        return std::nullopt;
    };

    const std::size_t SubIdx = TopRes->NextIndex;
    if (SubIdx >= Args.size() || Common.ShowHelp || Common.ShowVersion)
    {
        if (auto Exit = FinishOptions(TopParser))
        {
            return *Exit;
        }
        return Fail(cli::invalidOption("ink-ffi", "expected a subcommand"), ToolExitCode::InvocationFailed);
    }

    const std::string_view Subcmd = Args[SubIdx];
    const auto SubArgs = std::span<const std::string>(Args).subspan(SubIdx + 1U);

    if (Subcmd == "export-header")
    {
        std::string MetaPath;
        std::string OutputPath;
        std::vector<std::pair<std::string, std::string>> Deps;
        drv::TargetSpecInput TargetSpec;
        ffi::HeaderExportOptions ExportOpts;

        static constexpr cli::Choice<ffi::ExportLanguage> Languages[] = {
            {"c11", ffi::ExportLanguage::C11},
            {"cpp17", ffi::ExportLanguage::Cpp17},
        };

        cli::OptionParser Parser("Usage: ink-ffi export-header --meta <PKG.inkmeta> -o <OUT.h> [OPTIONS]");
        cli::registerCommonOptions(Parser, Common);
        drv::registerTargetSpecOptions(Parser, TargetSpec, false);
        Parser.string("--meta", "<PATH>", MetaPath, "Target package .inkmeta file");
        Parser.keyValue("--with-dep", "<PKG=PATH>", Deps, "Dependency .inkmeta file");
        Parser.string("-o,--output", "<OUT.h>", OutputPath, "Output header path");
        Parser.choice("--lang", "<c11|cpp17>", Languages, ExportOpts.Language, "Output language dialect");
        Parser.optionalString("--guard", "<MACRO>", ExportOpts.IncludeGuardMacro, "Include guard macro name");
        Parser.optionalString("--namespace", "<NS>", ExportOpts.CppNamespace, "C++ namespace wrapper");
        Parser.optionalString("--dll-import-macro", "<MACRO>", ExportOpts.DllImportMacro, "DLL import/export macro prefix");
        Parser.flag("--emit-static-asserts", ExportOpts.EmitStaticLayoutAsserts, "Emit static layout assertions");
        Parser.flag("--no-static-asserts", [&ExportOpts]() -> std::expected<void, Diagnostic>
                    {
                        ExportOpts.EmitStaticLayoutAsserts = false;
                        return {};
                    },
                    "Omit static layout assertions");

        auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        if (!Parsed)
        {
            return Fail(std::move(Parsed.error()), ToolExitCode::InvocationFailed);
        }
        if (auto Exit = FinishOptions(Parser))
        {
            return *Exit;
        }
        if (!Parsed->Positionals.empty())
        {
            return Fail(cli::invalidOption(Parsed->Positionals.front(), "unexpected positional argument"), ToolExitCode::InvocationFailed);
        }
        if (MetaPath.empty() || OutputPath.empty())
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "ink-ffi export-header", "--meta and -o are required"), ToolExitCode::InvocationFailed);
        }
        if (Common.Verbose)
        {
            auto& VerboseLog = TraceLog != nullptr ? *TraceLog : ErrLog;
            VerboseLog.info("ink-ffi export-header: meta={} out={} deps={}", MetaPath, OutputPath, Deps.size());
        }

        auto ResolvedTarget = drv::TargetSpecResolver::resolve(TargetSpec);
        if (!ResolvedTarget)
        {
            return Fail(std::move(ResolvedTarget.error()));
        }

        ink::inkmeta::PackageStoreRegistry Registry;
        for (const auto& [Pkg, Path] : Deps)
        {
            if (auto Loaded = Registry.loadAndRegisterPackage(Pkg, Path, false); !Loaded)
            {
                return Fail(ink::inkmeta::metaErrorToDiagnostic(Loaded.error()));
            }
        }
        auto TargetStoreRes = Registry.loadInspectionRoot(MetaPath);
        if (!TargetStoreRes)
        {
            return Fail(ink::inkmeta::metaErrorToDiagnostic(TargetStoreRes.error()));
        }
        if (auto Wired = Registry.wireAndVerifyAllDependencies(); !Wired)
        {
            return Fail(ink::inkmeta::metaErrorToDiagnostic(Wired.error()));
        }

        auto HeaderRes = ffi::CHeaderExporter::exportHeader(Registry, **TargetStoreRes, ResolvedTarget->Target, ExportOpts);
        if (!HeaderRes)
        {
            return Fail(std::move(HeaderRes.error()));
        }

        const fs::path OutPath = ink::core::validatedPath(OutputPath);
        if (OutPath.has_parent_path())
        {
            std::error_code MkEc;
            fs::create_directories(OutPath.parent_path(), MkEc);
        }
        if (auto Written = ink::core::writeFileText(OutPath, *HeaderRes); !Written)
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, OutputPath, Written.error().message()));
        }
        emitDiagnostics(ErrLog, {}, Common.ErrorStyle, Common.Color);
        return ToolExitCode::Success;
    }

    if (Subcmd == "import-header")
    {
        std::string OutputPath;
        ffi::HeaderImportOptions ImportOpts;

        cli::OptionParser Parser("Usage: ink-ffi import-header <INPUT.h> -o <OUT.ink> [OPTIONS] [-- CLANG_ARGS...]");
        cli::registerCommonOptions(Parser, Common);
        drv::registerTargetSpecOptions(Parser, ImportOpts.TargetSpec, false);
        Parser.string("-o,--output", "<OUT.ink>", OutputPath, "Output Ink module path");
        Parser.repeatableString("--allowlist-func", "<PATTERN>", ImportOpts.AllowlistFunctions, "Function name allowlist pattern");
        Parser.repeatableString("--allowlist-type", "<PATTERN>", ImportOpts.AllowlistTypes, "Type name allowlist pattern");
        Parser.repeatableString("--allowlist-var", "<PATTERN>", ImportOpts.AllowlistVars, "Global variable allowlist pattern");
        Parser.repeatableString("--blocklist-item", "<PATTERN>", ImportOpts.BlocklistItems, "Item name blocklist pattern");
        Parser.repeatableString("--opaque-type", "<PATTERN>", ImportOpts.OpaqueTypes, "Force matching types to be opaque");

        auto Parsed = Parser.parse(SubArgs, cli::OptionParseOptions{.CaptureDoubleDashTail = true});
        if (!Parsed)
        {
            return Fail(std::move(Parsed.error()), ToolExitCode::InvocationFailed);
        }
        if (auto Exit = FinishOptions(Parser))
        {
            return *Exit;
        }
        if (Parsed->Positionals.size() > 1U)
        {
            return Fail(cli::invalidOption(Parsed->Positionals[1U], "unexpected positional argument"), ToolExitCode::InvocationFailed);
        }
        if (Parsed->Positionals.empty() || OutputPath.empty())
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverMissingInput>({}, "ink-ffi import-header", "<INPUT.h> and -o <OUT.ink> are required"), ToolExitCode::InvocationFailed);
        }
        const std::string& InputHeader = Parsed->Positionals[0U];
        ImportOpts.ClangArgs = std::move(Parsed->PassthroughArgs);
        if (Common.Verbose)
        {
            auto& VerboseLog = TraceLog != nullptr ? *TraceLog : ErrLog;
            VerboseLog.info("ink-ffi import-header: input={} out={} clang-args={}", InputHeader, OutputPath, ImportOpts.ClangArgs.size());
        }

        auto InkRes = ffi::ClangHeaderImporter::importHeader(InputHeader, ImportOpts);
        if (!InkRes)
        {
            return Fail(std::move(InkRes.error()));
        }

        const fs::path OutPath = ink::core::validatedPath(OutputPath);
        if (OutPath.has_parent_path())
        {
            std::error_code MkEc;
            fs::create_directories(OutPath.parent_path(), MkEc);
        }
        if (auto Written = ink::core::writeFileText(OutPath, *InkRes); !Written)
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, OutputPath, Written.error().message()));
        }
        emitDiagnostics(ErrLog, {}, Common.ErrorStyle, Common.Color);
        return ToolExitCode::Success;
    }

    return Fail(cli::invalidOption(Subcmd, "unknown subcommand"), ToolExitCode::InvocationFailed);
}
