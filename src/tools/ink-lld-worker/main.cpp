#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/diagnostic/tool_exit_code.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/native_path.h"
#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/lld_worker_protocol.h"
#include "ink/toolchain/cli/option_parser.h"

#include <lld/Common/Driver.h>
#include <lld/Common/ErrorHandler.h>
#include <llvm/Support/raw_ostream.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

LLD_HAS_DRIVER(coff)
LLD_HAS_DRIVER(elf)
LLD_HAS_DRIVER(macho)

namespace
{
    std::mutex& embeddedLldMutex()
    {
        static std::mutex Mutex;
        return Mutex;
    }

    enum class WorkerFlavor : std::uint8_t
    {
        None,
        Coff,
        Darwin,
        Elf,
    };

    bool writeResultFile(std::string_view ResultPath, const ink::toolchain::cli::LldWorkerResult& Result)
    {
        auto Path = ink::core::pathFromUtf8(ResultPath);
        if (!Path)
        {
            return false;
        }
        auto Payload = ink::toolchain::cli::encodeLldWorkerResult(Result);
        if (!Payload)
        {
            return false;
        }
        return ink::core::writeFileBytes(*Path, *Payload).has_value();
    }
} // namespace

int main(int Argc, char** Argv)
{
    namespace cli = ink::toolchain::cli;
    using ink::core::ToolExitCode;

    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    auto StderrLog = std::make_shared<spdlog::logger>("ink_lld_worker_stderr", std::move(StderrSink));
    StderrLog->set_pattern("%v");

    const auto Collected = cli::collectUtf8Arguments(Argc, Argv);
    if (!Collected || Collected->empty())
    {
        StderrLog->error("ink-lld-worker: unable to decode command line");
        return ToolExitCode::InvocationFailed;
    }

    WorkerFlavor Flavor = WorkerFlavor::None;
    std::string ResultFile;

    static constexpr cli::Choice<WorkerFlavor> Flavors[] = {
        {"coff", WorkerFlavor::Coff},
        {"darwin", WorkerFlavor::Darwin},
        {"elf", WorkerFlavor::Elf},
        {"gnu", WorkerFlavor::Elf},
    };

    cli::OptionParser Parser("Usage: ink-lld-worker --flavor <coff|darwin|elf> --result-file <PATH> -- <LINKER_ARGS...>");
    Parser.choice("--flavor", "<coff|darwin|elf>", Flavors, Flavor, "Target LLD flavor");
    Parser.string("--result-file", "<PATH>", ResultFile, "Binary result file output path");

    auto Parsed = Parser.parse(std::span<const std::string>(*Collected).subspan(1U), cli::OptionParseOptions{.CaptureDoubleDashTail = true});
    if (!Parsed)
    {
        StderrLog->error("ink-lld-worker: {}", ink::core::formatDiagnosticMessage(Parsed.error()).Message);
        return ToolExitCode::InvocationFailed;
    }
    if (!Parsed->Positionals.empty())
    {
        StderrLog->error("ink-lld-worker: unexpected positional argument '{}'", Parsed->Positionals.front());
        return ToolExitCode::InvocationFailed;
    }
    if (Flavor == WorkerFlavor::None || ResultFile.empty())
    {
        StderrLog->error("ink-lld-worker: missing --flavor or --result-file");
        return ToolExitCode::InvocationFailed;
    }

    std::vector<const char*> FullArgs;
    FullArgs.reserve(Parsed->PassthroughArgs.size() + 1U);
    lld::DriverDef SelectedDriver;
    if (Flavor == WorkerFlavor::Coff)
    {
        FullArgs.push_back("lld-link");
        SelectedDriver = {lld::WinLink, &lld::coff::link};
    }
    else if (Flavor == WorkerFlavor::Darwin)
    {
        FullArgs.push_back("ld64.lld");
        SelectedDriver = {lld::Darwin, &lld::macho::link};
    }
    else
    {
        FullArgs.push_back("ld.lld");
        SelectedDriver = {lld::Gnu, &lld::elf::link};
    }
    for (const std::string& Arg : Parsed->PassthroughArgs)
    {
        FullArgs.push_back(Arg.c_str());
    }

    std::string StdoutStr;
    std::string StderrStr;
    llvm::raw_string_ostream OutStream(StdoutStr);
    llvm::raw_string_ostream ErrStream(StderrStr);

    lld::Result Res;
    {
        std::lock_guard<std::mutex> Guard(embeddedLldMutex());
        Res = lld::lldMain(FullArgs, OutStream, ErrStream, {SelectedDriver});
        OutStream.flush();
        ErrStream.flush();
        std::string Combined = StderrStr;
        if (!StdoutStr.empty())
        {
            if (!Combined.empty())
            {
                Combined.push_back('\n');
            }
            Combined += StdoutStr;
        }
        static_cast<void>(writeResultFile(ResultFile, cli::LldWorkerResult{static_cast<std::uint32_t>(Res.retCode), Res.canRunAgain, std::move(Combined)}));
        if (!Res.canRunAgain)
        {
            lld::exitLld(1);
        }
    }
    return Res.retCode == 0 ? ToolExitCode::Success : ToolExitCode::CheckFailed;
}
