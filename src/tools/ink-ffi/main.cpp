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
#include <spdlog/sinks/stdout_sinks.h>

#include <filesystem>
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
        ink::core::StructuredDiagnosticFormatter Formatter(EmptySources, Style, cli::useColor(Style, Color));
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
    cli::registerCommonOptions(TopParser, Common);
    auto TopRes = TopParser.parse(Args, cli::OptionParseOptions{.StopAtFirstPositional = true, .CaptureDoubleDashTail = false});
    if (!TopRes)
    {
        return Fail(std::move(TopRes.error()), ToolExitCode::InvocationFailed);
    }

    auto FinishOptions = [&]() -> std::optional<int>
    {
        if (auto Valid = Common.validate(); !Valid)
        {
            return Fail(std::move(Valid.error()), ToolExitCode::InvocationFailed);
        }
        if (Common.ShowHelp)
        {
            OutLog.info("{}", buildHelpText());
            return ToolExitCode::Success;
        }
        if (Common.ShowVersion)
        {
            OutLog.info("ink-ffi {} (clang-import={})", ink::core::DefaultInkVersion.toString(), ffi::ClangHeaderImporter::isClangImportEnabled() ? "enabled" : "disabled");
            return ToolExitCode::Success;
        }
        return std::nullopt;
    };

    const std::size_t SubIdx = TopRes->NextIndex;
    if (SubIdx >= Args.size() || Common.ShowHelp || Common.ShowVersion)
    {
        if (auto Exit = FinishOptions())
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
        if (auto Exit = FinishOptions())
        {
            return *Exit;
        }
        if (!Parsed->Positionals.empty())
        {
            return Fail(cli::invalidOption(Parsed->Positionals.front(), "unexpected positional argument"), ToolExitCode::InvocationFailed);
        }
        if (MetaPath.empty() || OutputPath.empty())
        {
            return Fail(cli::invalidOption(Subcmd, "--meta and -o are required"), ToolExitCode::InvocationFailed);
        }

        auto ResolvedTarget = drv::TargetSpecResolver::resolve(TargetSpec);
        if (!ResolvedTarget)
        {
            return Fail(std::move(ResolvedTarget.error()), ToolExitCode::InvocationFailed);
        }

        ink::inkmeta::PackageStoreRegistry Registry;
        for (const auto& [Pkg, Path] : Deps)
        {
            if (auto Loaded = Registry.loadAndRegisterPackage(Pkg, Path, false); !Loaded)
            {
                return Fail(ink::inkmeta::metaErrorToDiagnostic(Loaded.error()), ToolExitCode::CheckFailed);
            }
        }
        auto TargetStoreRes = Registry.loadInspectionRoot(MetaPath);
        if (!TargetStoreRes)
        {
            return Fail(ink::inkmeta::metaErrorToDiagnostic(TargetStoreRes.error()), ToolExitCode::CheckFailed);
        }
        if (auto Wired = Registry.wireAndVerifyAllDependencies(); !Wired)
        {
            return Fail(ink::inkmeta::metaErrorToDiagnostic(Wired.error()), ToolExitCode::CheckFailed);
        }

        auto HeaderRes = ffi::CHeaderExporter::exportHeader(Registry, **TargetStoreRes, ResolvedTarget->Target, ExportOpts);
        if (!HeaderRes)
        {
            return Fail(std::move(HeaderRes.error()), ToolExitCode::CheckFailed);
        }

        const fs::path OutPath = ink::core::validatedPath(OutputPath);
        if (OutPath.has_parent_path())
        {
            std::error_code MkEc;
            fs::create_directories(OutPath.parent_path(), MkEc);
        }
        if (auto Written = ink::core::writeFileText(OutPath, *HeaderRes); !Written)
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, OutputPath, Written.error().message()), ToolExitCode::InvocationFailed);
        }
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
        if (auto Exit = FinishOptions())
        {
            return *Exit;
        }
        if (Parsed->Positionals.size() > 1U)
        {
            return Fail(cli::invalidOption(Parsed->Positionals[1U], "unexpected positional argument"), ToolExitCode::InvocationFailed);
        }
        if (Parsed->Positionals.empty() || OutputPath.empty())
        {
            return Fail(cli::invalidOption(Subcmd, "<INPUT.h> and -o <OUT.ink> are required"), ToolExitCode::InvocationFailed);
        }
        const std::string& InputHeader = Parsed->Positionals[0U];
        ImportOpts.ClangArgs = std::move(Parsed->PassthroughArgs);

        auto InkRes = ffi::ClangHeaderImporter::importHeader(InputHeader, ImportOpts);
        if (!InkRes)
        {
            return Fail(std::move(InkRes.error()), ToolExitCode::CheckFailed);
        }

        const fs::path OutPath = ink::core::validatedPath(OutputPath);
        if (OutPath.has_parent_path())
        {
            std::error_code MkEc;
            fs::create_directories(OutPath.parent_path(), MkEc);
        }
        if (auto Written = ink::core::writeFileText(OutPath, *InkRes); !Written)
        {
            return Fail(ink::core::makeDiagnostic<DiagnosticKind::DriverArtifactWriteFailed>({}, OutputPath, Written.error().message()), ToolExitCode::InvocationFailed);
        }
        return ToolExitCode::Success;
    }

    return Fail(cli::invalidOption(Subcmd, "unknown subcommand"), ToolExitCode::InvocationFailed);
}
