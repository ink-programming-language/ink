#include "ink/core/support/native_path.h"

#include <lld/Common/Driver.h>
#include <lld/Common/ErrorHandler.h>
#include <llvm/Support/raw_ostream.h>
#include <spdlog/logger.h>
#include <spdlog/sinks/stdout_sinks.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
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

    void writeLe32(std::vector<std::uint8_t>& Out, std::uint32_t Value)
    {
        Out.push_back(static_cast<std::uint8_t>(Value & 0xFFU));
        Out.push_back(static_cast<std::uint8_t>((Value >> 8U) & 0xFFU));
        Out.push_back(static_cast<std::uint8_t>((Value >> 16U) & 0xFFU));
        Out.push_back(static_cast<std::uint8_t>((Value >> 24U) & 0xFFU));
    }

    bool writeResultFile(std::string_view ResultPath, std::uint32_t RetCode, bool CanRunAgain, std::string_view DiagText)
    {
        auto Path = ink::core::pathFromUtf8(ResultPath);
        if (!Path)
        {
            return false;
        }
        std::vector<std::uint8_t> Payload;
        Payload.reserve(9U + DiagText.size());
        writeLe32(Payload, RetCode);
        Payload.push_back(CanRunAgain ? 1U : 0U);
        writeLe32(Payload, static_cast<std::uint32_t>(DiagText.size()));
        Payload.insert(Payload.end(), DiagText.begin(), DiagText.end());
        std::ofstream Out(*Path, std::ios::binary | std::ios::trunc);
        if (!Out.good())
        {
            return false;
        }
        Out.write(reinterpret_cast<const char*>(Payload.data()), static_cast<std::streamsize>(Payload.size()));
        Out.close();
        return Out.good();
    }
} // namespace

int main(int Argc, char** Argv)
{
    auto StderrSink = std::make_shared<spdlog::sinks::stderr_sink_mt>();
    auto StderrLog = std::make_shared<spdlog::logger>("ink_lld_worker_stderr", std::move(StderrSink));
    StderrLog->set_pattern("%v");

    std::string Flavor;
    std::string ResultFile;
    std::vector<const char*> LinkerArgs;
    bool SeenSeparator = false;
    for (int I = 1; I < Argc; ++I)
    {
        const std::string_view Arg(Argv[I]);
        if (SeenSeparator)
        {
            LinkerArgs.push_back(Argv[I]);
            continue;
        }
        if (Arg == "--")
        {
            SeenSeparator = true;
            continue;
        }
        if (Arg == "--flavor" && I + 1 < Argc)
        {
            Flavor = Argv[++I];
        }
        else if (Arg == "--result-file" && I + 1 < Argc)
        {
            ResultFile = Argv[++I];
        }
    }

    if (Flavor.empty() || ResultFile.empty())
    {
        StderrLog->error("ink-lld-worker: missing --flavor or --result-file");
        return 2;
    }

    std::vector<const char*> FullArgs;
    FullArgs.reserve(LinkerArgs.size() + 1U);
    if (Flavor == "coff")
    {
        FullArgs.push_back("lld-link");
    }
    else if (Flavor == "darwin")
    {
        FullArgs.push_back("ld64.lld");
    }
    else
    {
        FullArgs.push_back("ld.lld");
    }
    FullArgs.insert(FullArgs.end(), LinkerArgs.begin(), LinkerArgs.end());

    lld::DriverDef SelectedDriver;
    if (Flavor == "coff")
    {
        SelectedDriver = {lld::WinLink, &lld::coff::link};
    }
    else if (Flavor == "darwin")
    {
        SelectedDriver = {lld::Darwin, &lld::macho::link};
    }
    else
    {
        SelectedDriver = {lld::Gnu, &lld::elf::link};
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
        (void)writeResultFile(ResultFile, static_cast<std::uint32_t>(Res.retCode), Res.canRunAgain, Combined);
        if (!Res.canRunAgain)
        {
            lld::exitLld(1);
        }
    }
    return Res.retCode == 0 ? 0 : 1;
}
