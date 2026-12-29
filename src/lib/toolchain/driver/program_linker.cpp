#include "ink/toolchain/driver/program_linker.h"

#include "ink/codegen/aot_program_init_synthesizer.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/inkmeta/program_link_verifier.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/toolchain/demangle/symbol_demangler.h"

#include <llvm/Object/Archive.h>
#include <llvm/Object/ArchiveWriter.h>
#include <llvm/Object/COFF.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/Program.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace ink::toolchain::driver
{
    namespace
    {
        namespace fs = std::filesystem;

        unsigned long currentPid() noexcept
        {
#if defined(_WIN32)
            return static_cast<unsigned long>(GetCurrentProcessId());
#else
            return static_cast<unsigned long>(::getpid());
#endif
        }

        fs::path toNativePath(std::string_view Path)
        {
            if (auto P = pathFromUtf8(Path); P.has_value())
            {
                return std::move(*P);
            }
            return fs::path(std::string(Path));
        }

        bool sameNormalizedPath(const fs::path& Left, const fs::path& Right)
        {
#if defined(_WIN32)
            return CompareStringOrdinal(Left.c_str(), -1, Right.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
            return Left == Right;
#endif
        }

        fs::path normalizePath(const fs::path& Raw, std::error_code& Ec)
        {
            const auto Abs = fs::absolute(Raw, Ec);
            INK_RETURN_IF(Ec, {});
            const auto Parent = fs::weakly_canonical(Abs.parent_path(), Ec);
            INK_RETURN_IF(Ec, {});
            return (Parent / Abs.filename()).lexically_normal();
        }

        bool atomicReplaceFile(const fs::path& Src, const fs::path& Dst)
        {
#if defined(_WIN32)
            return MoveFileExW(Src.c_str(), Dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
#else
            std::error_code Ec;
            fs::rename(Src, Dst, Ec);
            return !Ec;
#endif
        }

        std::string readFileText(const fs::path& Path)
        {
            std::ifstream In(Path, std::ios::binary);
            if (!In.good())
            {
                return {};
            }
            return std::string(std::istreambuf_iterator<char>(In), std::istreambuf_iterator<char>());
        }

        std::vector<std::uint8_t> readFileBytes(const fs::path& Path, std::error_code& Ec)
        {
            Ec.clear();
            const auto Size = fs::file_size(Path, Ec);
            if (Ec)
            {
                return {};
            }
            std::ifstream In(Path, std::ios::binary);
            if (!In.good())
            {
                Ec = std::make_error_code(std::errc::io_error);
                return {};
            }
            std::vector<std::uint8_t> Data(static_cast<std::size_t>(Size));
            if (Size > 0U)
            {
                In.read(reinterpret_cast<char*>(Data.data()), static_cast<std::streamsize>(Size));
                if (!In.good() || static_cast<std::uintmax_t>(In.gcount()) != Size)
                {
                    Ec = std::make_error_code(std::errc::io_error);
                    return {};
                }
            }
            return Data;
        }

        core::Diagnostic metaErrorToDiagnostic(const inkmeta::MetaError& Error)
        {
            switch (Error.Kind)
            {
            case inkmeta::MetaErrorKind::Io:
                return core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, Error.ArtifactPath, Error.Message);
            case inkmeta::MetaErrorKind::ContainerCorrupted:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Error.ArtifactPath, Error.Message);
            case inkmeta::MetaErrorKind::InvalidRecordPayload:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaInvalidRecordPayload>({}, Error.ArtifactPath, Error.Message);
            case inkmeta::MetaErrorKind::IncompatibleDependency:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaIncompatibleDependency>({}, Error.ArtifactPath, Error.Message);
            case inkmeta::MetaErrorKind::CapacityExceeded:
                return core::makeDiagnostic<core::DiagnosticKind::InkMetaCapacityExceeded>({}, Error.ArtifactPath, Error.Message);
            }
            return core::makeDiagnostic<core::DiagnosticKind::InkMetaContainerCorrupted>({}, Error.ArtifactPath, Error.Message);
        }

        std::string appendDemangledNotes(std::string Message)
        {
            std::string Notes;
            std::size_t Pos = 0U;
            std::unordered_set<std::string> Seen;
            while ((Pos = Message.find("_INKv2_", Pos)) != std::string::npos)
            {
                std::size_t End = Pos;
                while (End < Message.size() && (std::isalnum(static_cast<unsigned char>(Message[End])) != 0 || Message[End] == '_'))
                {
                    ++End;
                }
                const std::string Sym = Message.substr(Pos, End - Pos);
                Pos = End;
                if (Seen.insert(Sym).second)
                {
                    if (const auto Dem = demangle::SymbolDemangler::parse(Sym); Dem && !Dem->Formatted.empty())
                    {
                        Notes += "\n  note: '" + Sym + "' demangles to '" + Dem->Formatted + "'";
                    }
                }
            }
            return Message + Notes;
        }

        struct SubprocessExecResult
        {
                bool Launched = false;
                bool Cancelled = false;
                int ExitCode = -1;
                std::string CombinedOutput;
        };

        SubprocessExecResult runSubprocessWithCancel(const std::string& ProgramPath, const std::vector<std::string>& Args, const fs::path& OutputCaptureFile, core::CancellationToken Cancel)
        {
            SubprocessExecResult Res;
            if (Cancel.isCancelled())
            {
                Res.Cancelled = true;
                return Res;
            }
            std::vector<llvm::StringRef> ArgRefs;
            ArgRefs.reserve(Args.size() + 1U);
            ArgRefs.push_back(ProgramPath);
            for (const std::string& A : Args)
            {
                ArgRefs.push_back(A);
            }
            const std::string CaptureStr = pathToUtf8(OutputCaptureFile);
            std::optional<llvm::StringRef> Redirects[3] = {std::nullopt, llvm::StringRef(CaptureStr), llvm::StringRef(CaptureStr)};
            std::string ErrMsg;
            bool ExecFailed = false;
            llvm::sys::ProcessInfo Pi = llvm::sys::ExecuteNoWait(ProgramPath, ArgRefs, std::nullopt, Redirects, 0U, &ErrMsg, &ExecFailed);
            if (ExecFailed || Pi.Pid == llvm::sys::ProcessInfo::InvalidPid)
            {
                Res.CombinedOutput = ErrMsg.empty() ? "failed to spawn process '" + ProgramPath + "'" : ErrMsg;
                return Res;
            }
            Res.Launched = true;

            for (;;)
            {
                if (Cancel.isCancelled())
                {
#if defined(_WIN32)
                    if (Pi.Process != nullptr)
                    {
                        TerminateProcess(Pi.Process, 1U);
                    }
#else
                    ::kill(Pi.Pid, SIGKILL);
#endif
                    (void)llvm::sys::Wait(Pi, /*SecondsToWait=*/std::nullopt, &ErrMsg);
                    Res.Cancelled = true;
                    return Res;
                }
                llvm::sys::ProcessInfo Done = llvm::sys::Wait(Pi, /*SecondsToWait=*/0U, &ErrMsg, nullptr, /*Polling=*/true);
                if (Done.Pid != 0)
                {
                    Res.ExitCode = Done.ReturnCode;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            Res.CombinedOutput = readFileText(OutputCaptureFile);
            return Res;
        }

        llvm::object::Archive::Kind archiveKindForTarget(const target::TargetContext& Target) noexcept
        {
            if (Target.os() == target::TargetOS::Windows)
            {
                return llvm::object::Archive::K_COFF;
            }
            if (Target.os() == target::TargetOS::MacOS)
            {
                return llvm::object::Archive::K_DARWIN;
            }
            return llvm::object::Archive::K_GNU;
        }

        std::expected<void, core::Diagnostic> createStaticArchiveImpl(const target::TargetContext& Target, std::span<const LinkArtifact> PackageArtifacts, std::span<const std::string> ExtraObjects, std::string_view OutputArchivePath)
        {
            std::vector<llvm::NewArchiveMember> Members;
            std::vector<std::string> OwnedNames;
            std::vector<std::unique_ptr<llvm::MemoryBuffer>> OwnedBuffers;
            OwnedNames.reserve(PackageArtifacts.size() + ExtraObjects.size() + 8U);

            const auto AddObjectBuffer = [&](std::string UniqueName, std::unique_ptr<llvm::MemoryBuffer> Buf) -> std::expected<void, core::Diagnostic>
            {
                auto ObjCheck = llvm::object::ObjectFile::createObjectFile(Buf->getMemBufferRef());
                if (!ObjCheck)
                {
                    const std::string Msg = llvm::toString(ObjCheck.takeError());
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "archive member '" + UniqueName + "' is not a valid object file: " + Msg));
                }
                OwnedNames.push_back(std::move(UniqueName));
                llvm::NewArchiveMember M(Buf->getMemBufferRef());
                M.Buf = std::move(Buf);
                M.MemberName = OwnedNames.back();
                Members.push_back(std::move(M));
                return {};
            };

            for (const LinkArtifact& Art : PackageArtifacts)
            {
                auto BufOrErr = llvm::MemoryBuffer::getFile(Art.AbsolutePath);
                if (!BufOrErr)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, Art.AbsolutePath, BufOrErr.getError().message()));
                }
                if (Art.Artifact.Kind == inkmeta::CompanionArtifactKind::StaticArchive)
                {
                    auto ArOrErr = llvm::object::Archive::create((*BufOrErr)->getMemBufferRef());
                    if (!ArOrErr)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "failed to read companion static archive '" + Art.AbsolutePath + "': " + llvm::toString(ArOrErr.takeError())));
                    }
                    llvm::Error ChildErr = llvm::Error::success();
                    std::size_t MemberIdx = 0U;
                    for (const auto& Child : (*ArOrErr)->children(ChildErr))
                    {
                        auto NameOrErr = Child.getName();
                        std::string BaseName = NameOrErr ? NameOrErr->str() : ("m" + std::to_string(MemberIdx));
                        if (!NameOrErr)
                        {
                            llvm::consumeError(NameOrErr.takeError());
                        }
                        auto DataOrErr = Child.getBuffer();
                        if (!DataOrErr)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "failed reading member from '" + Art.AbsolutePath + "': " + llvm::toString(DataOrErr.takeError())));
                        }
                        const std::string Unique = Art.PackageName + "_r" + std::to_string(Art.RecordIndex) + "_m" + std::to_string(MemberIdx++) + "_" + fs::path(BaseName).filename().string();
                        auto CopyBuf = llvm::MemoryBuffer::getMemBufferCopy(*DataOrErr, Unique);
                        INK_TRY(AddObjectBuffer(Unique, std::move(CopyBuf)));
                    }
                    if (ChildErr)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "error iterating archive '" + Art.AbsolutePath + "': " + llvm::toString(std::move(ChildErr))));
                    }
                    OwnedBuffers.push_back(std::move(*BufOrErr));
                }
                else
                {
                    const std::string Base = toNativePath(Art.AbsolutePath).filename().string();
                    const std::string Unique = Art.PackageName + "_r" + std::to_string(Art.RecordIndex) + "_" + Base;
                    INK_TRY(AddObjectBuffer(Unique, std::move(*BufOrErr)));
                }
            }

            for (std::size_t I = 0U; I < ExtraObjects.size(); ++I)
            {
                auto BufOrErr = llvm::MemoryBuffer::getFile(ExtraObjects[I]);
                if (!BufOrErr)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, ExtraObjects[I], BufOrErr.getError().message()));
                }
                const std::string Base = toNativePath(ExtraObjects[I]).filename().string();
                const std::string Unique = "extra_" + std::to_string(I) + "_" + Base;
                INK_TRY(AddObjectBuffer(Unique, std::move(*BufOrErr)));
            }

            if (llvm::Error Err = llvm::writeArchive(OutputArchivePath, Members, llvm::SymtabWritingMode::NormalSymtab, archiveKindForTarget(Target), /*Deterministic=*/true, /*Thin=*/false))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, std::string(OutputArchivePath), llvm::toString(std::move(Err))));
            }
            return {};
        }

        std::string normalizeNativeLibSpec(std::string_view Spec, const target::TargetContext& Target)
        {
            if (Spec.starts_with("static="))
            {
                Spec.remove_prefix(7U);
            }
            else if (Spec.starts_with("dylib="))
            {
                Spec.remove_prefix(6U);
            }
            else if (Spec.starts_with("framework="))
            {
                Spec.remove_prefix(10U);
            }
            if (Target.os() == target::TargetOS::Windows)
            {
                if (Spec.ends_with(".lib") || Spec.ends_with(".LIB") || Spec.find('/') != std::string_view::npos || Spec.find('\\') != std::string_view::npos)
                {
                    return std::string(Spec);
                }
                return std::string(Spec) + ".lib";
            }
            return std::string(Spec);
        }

        std::optional<fs::path> resolveExistingLibraryPath(std::string_view LibSpec, std::span<const std::string> SearchDirs, const target::TargetContext& Target)
        {
            std::string_view Raw = LibSpec;
            if (Raw.starts_with("static="))
            {
                Raw.remove_prefix(7U);
            }
            else if (Raw.starts_with("dylib="))
            {
                Raw.remove_prefix(6U);
            }
            const fs::path Direct = toNativePath(Raw);
            std::error_code Ec;
            if (fs::exists(Direct, Ec) && !Ec && fs::is_regular_file(Direct, Ec) && !Ec)
            {
                return Direct;
            }
            std::vector<std::string> Candidates;
            if (Target.os() == target::TargetOS::Windows)
            {
                Candidates.push_back(normalizeNativeLibSpec(Raw, Target));
            }
            else
            {
                Candidates.push_back("lib" + std::string(Raw) + ".a");
                Candidates.push_back(std::string(Raw));
            }
            for (const std::string& Dir : SearchDirs)
            {
                for (const std::string& Name : Candidates)
                {
                    const fs::path Cand = toNativePath(Dir) / toNativePath(Name);
                    Ec.clear();
                    if (fs::exists(Cand, Ec) && !Ec && fs::is_regular_file(Cand, Ec) && !Ec)
                    {
                        return Cand;
                    }
                }
            }
            return std::nullopt;
        }

        bool isCoffImportLibrary(const llvm::object::Archive& Ar)
        {
            llvm::Error Err = llvm::Error::success();
            for (const auto& Child : Ar.children(Err))
            {
                auto Buf = Child.getBuffer();
                if (!Buf)
                {
                    llvm::consumeError(Buf.takeError());
                    continue;
                }
                // Short COFF import headers start with sig1=0x0000, sig2=0xFFFF.
                if (Buf->size() >= 4U && static_cast<unsigned char>((*Buf)[0]) == 0x00U && static_cast<unsigned char>((*Buf)[1]) == 0x00U && static_cast<unsigned char>((*Buf)[2]) == 0xFFU && static_cast<unsigned char>((*Buf)[3]) == 0xFFU)
                {
                    return true;
                }
            }
            if (Err)
            {
                llvm::consumeError(std::move(Err));
            }
            return false;
        }

        std::expected<void, core::Diagnostic> checkPassthroughFlagConflicts(const ProgramLinkRequest& Request)
        {
            if (Request.StripSymbols && Request.DebugInfo != codegen::DebugInfoLevel::None)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--strip", "cannot combine --strip with non-none debug info"));
            }
            if (Request.Kind == LinkOutputKind::StaticLibrary && Request.StripSymbols)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--strip", "--strip is not valid for --kind=staticlib"));
            }
            for (const std::string& RawArg : Request.ExtraLinkerArgs)
            {
                std::string Upper;
                Upper.reserve(RawArg.size());
                for (const unsigned char Ch : RawArg)
                {
                    Upper.push_back(static_cast<char>(std::toupper(Ch)));
                }
                if (Request.DebugInfo == codegen::DebugInfoLevel::None && (Upper.starts_with("/DEBUG") || Upper.starts_with("-DEBUG")))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--link-arg", "debug flag '" + RawArg + "' conflicts with --debug-info=none"));
                }
                if (Upper.starts_with("/PDB:") || Upper.starts_with("-PDB:") || Upper.starts_with("/PDBALTPATH:") || Upper.starts_with("-PDBALTPATH:") || Upper.starts_with("/OUT:") || Upper.starts_with("-OUT:") || RawArg == "-o")
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--link-arg", "cannot override linker output/PDB path via passthrough argument '" + RawArg + "'"));
                }
                if (Request.DebugInfo != codegen::DebugInfoLevel::None && (RawArg == "-s" || RawArg == "--strip-all" || RawArg == "-S" || RawArg == "--strip-debug"))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--link-arg", "strip flag '" + RawArg + "' conflicts with enabled debug info"));
                }
            }
            return {};
        }

        std::string formatStartupPlanText(const sema::ProgramStartupPlan& Plan)
        {
            std::ostringstream Out;
            Out << "ProgramStartupPlan\n";
            Out << "Phase 1 (Negative-Priority Init Hooks): " << Plan.NegativeInitHooks.size() << "\n";
            for (std::size_t I = 0U; I < Plan.NegativeInitHooks.size(); ++I)
            {
                Out << "  [" << I << "] " << Plan.NegativeInitHooks[I] << "\n";
            }
            Out << "Phase 2 (Module Dynamic Global Inits): " << Plan.ModuleDynamicGlobalInits.size() << "\n";
            for (std::size_t I = 0U; I < Plan.ModuleDynamicGlobalInits.size(); ++I)
            {
                Out << "  [" << I << "] " << Plan.ModuleDynamicGlobalInits[I] << "\n";
            }
            Out << "Phase 3 (Non-Negative Init Hooks): " << Plan.NonNegativeInitHooks.size() << "\n";
            for (std::size_t I = 0U; I < Plan.NonNegativeInitHooks.size(); ++I)
            {
                Out << "  [" << I << "] " << Plan.NonNegativeInitHooks[I] << "\n";
            }
            Out << "Static Exit Destructors: " << Plan.StaticExits.size() << "\n";
            for (std::size_t I = 0U; I < Plan.StaticExits.size(); ++I)
            {
                Out << "  [" << I << "] " << Plan.StaticExits[I].StorageSymbol << " -> " << Plan.StaticExits[I].DropSymbol << "\n";
            }
            return std::move(Out).str();
        }

        class SubprocessLinkerInvoker final : public NativeLinkerInvoker
        {
            public:
                std::expected<LinkStatus, core::Diagnostic> invokeLink(const NativeLinkCommand& Command, core::CancellationToken Cancel) override
                {
                    if (Cancel.isCancelled())
                    {
                        return LinkStatus::Cancelled;
                    }
                    auto Args = buildNativeLinkerArguments(Command, /*ForLldWorker=*/false);
                    if (!Args)
                    {
                        return std::unexpected(std::move(Args.error()));
                    }
                    const fs::path CaptureFile = toNativePath(Command.TempDir) / "linker_output.log";
                    const auto Res = runSubprocessWithCancel(Command.Toolchain.Linker, *Args, CaptureFile, Cancel);
                    if (Res.Cancelled)
                    {
                        return LinkStatus::Cancelled;
                    }
                    if (!Res.Launched)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, Command.Toolchain.Linker, Res.CombinedOutput));
                    }
                    if (Res.ExitCode != 0)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, static_cast<std::int64_t>(Res.ExitCode), appendDemangledNotes(Res.CombinedOutput.empty() ? "native linker returned non-zero exit status" : Res.CombinedOutput)));
                    }

                    // On Mach-O with debug info enabled, run dsymutil while object leases are still alive.
                    if (Command.Target.os() == target::TargetOS::MacOS && Command.DebugInfo != codegen::DebugInfoLevel::None && Command.StagedSymbolPath.has_value())
                    {
                        const std::string DsymBin = Command.Toolchain.Dsymutil.value_or("dsymutil");
                        const fs::path DsymLog = toNativePath(Command.TempDir) / "dsymutil_output.log";
                        const auto DsRes = runSubprocessWithCancel(DsymBin, {Command.OutputPath, "-o", *Command.StagedSymbolPath}, DsymLog, Cancel);
                        if (DsRes.Cancelled)
                        {
                            return LinkStatus::Cancelled;
                        }
                        if (!DsRes.Launched || DsRes.ExitCode != 0)
                        {
                            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, static_cast<std::int64_t>(DsRes.ExitCode), "dsymutil failed: " + DsRes.CombinedOutput));
                        }
                    }
                    return LinkStatus::Succeeded;
                }

                std::expected<void, core::Diagnostic> createStaticArchive(const target::TargetContext& Target, std::span<const LinkArtifact> PackageArtifacts, std::span<const std::string> ExtraObjects, std::string_view OutputArchivePath) override
                {
                    return createStaticArchiveImpl(Target, PackageArtifacts, ExtraObjects, OutputArchivePath);
                }
        };

        class LldWorkerInvoker final : public NativeLinkerInvoker
        {
            public:
                std::expected<LinkStatus, core::Diagnostic> invokeLink(const NativeLinkCommand& Command, core::CancellationToken Cancel) override
                {
                    if (Cancel.isCancelled())
                    {
                        return LinkStatus::Cancelled;
                    }
                    auto LinkerArgs = buildNativeLinkerArguments(Command, /*ForLldWorker=*/true);
                    if (!LinkerArgs)
                    {
                        return std::unexpected(std::move(LinkerArgs.error()));
                    }
                    const fs::path ResultFile = toNativePath(Command.TempDir) / "lld_worker_result.bin";
                    const fs::path StdoutFile = toNativePath(Command.TempDir) / "lld_worker_stdio.log";
                    std::vector<std::string> WorkerArgs;
                    WorkerArgs.push_back("--flavor");
                    WorkerArgs.push_back(Command.Toolchain.LinkerFlavor);
                    WorkerArgs.push_back("--result-file");
                    WorkerArgs.push_back(pathToUtf8(ResultFile));
                    WorkerArgs.push_back("--");
                    for (std::string& A : *LinkerArgs)
                    {
                        WorkerArgs.push_back(std::move(A));
                    }

                    const auto Res = runSubprocessWithCancel(Command.Toolchain.Linker, WorkerArgs, StdoutFile, Cancel);
                    if (Res.Cancelled)
                    {
                        return LinkStatus::Cancelled;
                    }
                    if (!Res.Launched)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, Command.Toolchain.Linker, Res.CombinedOutput));
                    }

                    // Strict framing check: MUST receive complete {u32 retCode, u8 canRunAgain, u32 diagLen, diagBytes} AND exitCode == 0 AND retCode == 0 AND canRunAgain == 1.
                    std::error_code ReadEc;
                    const auto Raw = readFileBytes(ResultFile, ReadEc);
                    if (ReadEc || Raw.size() < 9U)
                    {
                        std::string Detail = "ink-lld-worker exited abnormally (code " + std::to_string(Res.ExitCode) + ") with missing or truncated result payload";
                        if (!Res.CombinedOutput.empty())
                        {
                            Detail += ": " + Res.CombinedOutput;
                        }
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, static_cast<std::int64_t>(Res.ExitCode == 0 ? 1 : Res.ExitCode), appendDemangledNotes(std::move(Detail))));
                    }
                    const auto ReadU32 = [&](std::size_t Off) -> std::uint32_t
                    {
                        return static_cast<std::uint32_t>(Raw[Off]) | (static_cast<std::uint32_t>(Raw[Off + 1U]) << 8U) | (static_cast<std::uint32_t>(Raw[Off + 2U]) << 16U) | (static_cast<std::uint32_t>(Raw[Off + 3U]) << 24U);
                    };
                    const std::uint32_t RetCode = ReadU32(0U);
                    const std::uint8_t CanRunAgain = Raw[4U];
                    const std::uint32_t DiagLen = ReadU32(5U);
                    if (Raw.size() != 9U + static_cast<std::size_t>(DiagLen))
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "ink-lld-worker returned a truncated diagnostic payload"));
                    }
                    const std::string DiagText(reinterpret_cast<const char*>(Raw.data() + 9U), DiagLen);
                    if (Res.ExitCode != 0 || RetCode != 0U || CanRunAgain != 1U)
                    {
                        std::string Msg = DiagText.empty() ? Res.CombinedOutput : DiagText;
                        if (CanRunAgain == 0U)
                        {
                            Msg = "ink-lld-worker reported non-reentrant state (canRunAgain=false)" + (Msg.empty() ? "" : ": " + Msg);
                        }
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, static_cast<std::int64_t>(RetCode != 0U ? RetCode : (Res.ExitCode != 0 ? Res.ExitCode : 1)), appendDemangledNotes(std::move(Msg))));
                    }
                    return LinkStatus::Succeeded;
                }

                std::expected<void, core::Diagnostic> createStaticArchive(const target::TargetContext& Target, std::span<const LinkArtifact> PackageArtifacts, std::span<const std::string> ExtraObjects, std::string_view OutputArchivePath) override
                {
                    return createStaticArchiveImpl(Target, PackageArtifacts, ExtraObjects, OutputArchivePath);
                }
        };

        class StandaloneArchiver final : public NativeLinkerInvoker
        {
            public:
                std::expected<LinkStatus, core::Diagnostic> invokeLink(const NativeLinkCommand&, core::CancellationToken) override
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--kind", "archiver invoker cannot link executable or dynamic library"));
                }

                std::expected<void, core::Diagnostic> createStaticArchive(const target::TargetContext& Target, std::span<const LinkArtifact> PackageArtifacts, std::span<const std::string> ExtraObjects, std::string_view OutputArchivePath) override
                {
                    return createStaticArchiveImpl(Target, PackageArtifacts, ExtraObjects, OutputArchivePath);
                }
        };
    } // namespace

    void DeliveryPlan::addInput(std::string Path)
    {
        if (!Path.empty())
        {
            InputPaths.push_back(std::move(Path));
        }
    }

    void DeliveryPlan::addOutput(std::string Path)
    {
        if (!Path.empty())
        {
            OutputPaths.push_back(std::move(Path));
        }
    }

    std::expected<void, core::Diagnostic> DeliveryPlan::validate() const
    {
        std::error_code Ec;
        std::vector<fs::path> NormalizedInputs;
        for (const std::string& In : InputPaths)
        {
            Ec.clear();
            const fs::path N = normalizePath(toNativePath(In), Ec);
            if (!Ec && !N.empty())
            {
                NormalizedInputs.push_back(N);
            }
        }
        std::vector<fs::path> NormalizedOutputs;
        for (const std::string& Out : OutputPaths)
        {
            const fs::path Raw = toNativePath(Out);
            Ec.clear();
            const fs::path N = normalizePath(Raw, Ec);
            if (Ec || !Raw.has_filename())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Out, "invalid output delivery path"));
            }
            const fs::file_status St = fs::symlink_status(N, Ec);
            if (Ec && St.type() != fs::file_type::not_found)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Out, "unable to inspect output delivery path"));
            }
            Ec.clear();
            const bool Exists = (St.type() != fs::file_type::not_found);
            if (Exists && (fs::is_symlink(St) || !fs::is_regular_file(St)))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Out, "output delivery path is a directory or symlink"));
            }
            for (const fs::path& Other : NormalizedInputs)
            {
                if (sameNormalizedPath(N, Other))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Out, "output path collides with an input file"));
                }
            }
            for (const fs::path& Other : NormalizedOutputs)
            {
                if (sameNormalizedPath(N, Other))
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Out, "duplicate output delivery path"));
                }
            }
            NormalizedOutputs.push_back(N);
        }
        return {};
    }

    std::expected<std::unique_ptr<NativeLinkerInvoker>, core::Diagnostic> DefaultLinkerInvokerFactory::create(std::string_view LinkerChoice, const ResolvedNativeToolchain&)
    {
        if (LinkerChoice == "lld")
        {
            return std::make_unique<LldWorkerInvoker>();
        }
        return std::make_unique<SubprocessLinkerInvoker>();
    }

    std::expected<std::unique_ptr<NativeLinkerInvoker>, core::Diagnostic> DefaultLinkerInvokerFactory::createArchiver(const target::TargetContext&)
    {
        return std::make_unique<StandaloneArchiver>();
    }

    std::vector<std::vector<std::size_t>> analyzeNativeStaticLibraryRescan(const NativeLinkCommand& Command)
    {
        if (Command.NativeLibraries.size() < 2U)
        {
            return {};
        }
        struct ArchiveInfo
        {
                bool IsUserStatic = false;
                std::unordered_set<std::string> DefinedSymbols;
                std::unordered_map<std::string, std::unordered_set<std::string>> MemberUndefined; // sym -> undefineds of defining member
        };

        std::vector<std::string> SearchDirs = Command.NativeSearchDirs;
        SearchDirs.insert(SearchDirs.end(), Command.Toolchain.LibrarySearchDirs.begin(), Command.Toolchain.LibrarySearchDirs.end());

        std::vector<ArchiveInfo> Infos(Command.NativeLibraries.size());
        for (std::size_t I = 0U; I < Command.NativeLibraries.size(); ++I)
        {
            const auto Resolved = resolveExistingLibraryPath(Command.NativeLibraries[I], SearchDirs, Command.Target);
            if (!Resolved)
            {
                continue;
            }
            auto Buf = llvm::MemoryBuffer::getFile(pathToUtf8(*Resolved));
            if (!Buf)
            {
                continue;
            }
            auto Ar = llvm::object::Archive::create((*Buf)->getMemBufferRef());
            if (!Ar)
            {
                llvm::consumeError(Ar.takeError());
                continue;
            }
            if (Command.Target.os() == target::TargetOS::Windows && isCoffImportLibrary(**Ar))
            {
                continue;
            }
            Infos[I].IsUserStatic = true;
            llvm::Error Err = llvm::Error::success();
            for (const auto& Child : (*Ar)->children(Err))
            {
                auto ChildBuf = Child.getBuffer();
                if (!ChildBuf)
                {
                    llvm::consumeError(ChildBuf.takeError());
                    continue;
                }
                auto Obj = llvm::object::ObjectFile::createObjectFile(llvm::MemoryBufferRef(*ChildBuf, "member"));
                if (!Obj)
                {
                    llvm::consumeError(Obj.takeError());
                    continue;
                }
                std::vector<std::string> Defs;
                std::unordered_set<std::string> Undefs;
                for (const auto& Sym : (*Obj)->symbols())
                {
                    auto Name = Sym.getName();
                    auto Flags = Sym.getFlags();
                    if (!Name || !Flags)
                    {
                        if (!Name)
                        {
                            llvm::consumeError(Name.takeError());
                        }
                        if (!Flags)
                        {
                            llvm::consumeError(Flags.takeError());
                        }
                        continue;
                    }
                    if ((*Flags & llvm::object::BasicSymbolRef::SF_Undefined) != 0U)
                    {
                        Undefs.insert(Name->str());
                    }
                    else if ((*Flags & llvm::object::BasicSymbolRef::SF_Global) != 0U)
                    {
                        Defs.push_back(Name->str());
                    }
                }
                for (const std::string& D : Defs)
                {
                    Infos[I].DefinedSymbols.insert(D);
                    Infos[I].MemberUndefined[D].insert(Undefs.begin(), Undefs.end());
                }
            }
            if (Err)
            {
                llvm::consumeError(std::move(Err));
            }
        }

        // Collect initial defined & undefined symbols from top-level objects (init stub + package objects + extra objects).
        std::unordered_set<std::string> Defined;
        std::unordered_set<std::string> Undefined;
        const auto ScanObject = [&](std::string_view ObjPath)
        {
            auto Buf = llvm::MemoryBuffer::getFile(ObjPath);
            if (!Buf)
            {
                return;
            }
            auto Obj = llvm::object::ObjectFile::createObjectFile((*Buf)->getMemBufferRef());
            if (!Obj)
            {
                llvm::consumeError(Obj.takeError());
                return;
            }
            for (const auto& Sym : (*Obj)->symbols())
            {
                auto Name = Sym.getName();
                auto Flags = Sym.getFlags();
                if (!Name || !Flags)
                {
                    if (!Name)
                    {
                        llvm::consumeError(Name.takeError());
                    }
                    if (!Flags)
                    {
                        llvm::consumeError(Flags.takeError());
                    }
                    continue;
                }
                if ((*Flags & llvm::object::BasicSymbolRef::SF_Undefined) != 0U)
                {
                    if (!Defined.contains(Name->str()))
                    {
                        Undefined.insert(Name->str());
                    }
                }
                else if ((*Flags & llvm::object::BasicSymbolRef::SF_Global) != 0U)
                {
                    Defined.insert(Name->str());
                    Undefined.erase(Name->str());
                }
            }
        };
        if (!Command.InitStubObjectFile.empty())
        {
            ScanObject(Command.InitStubObjectFile);
        }
        for (const auto& Art : Command.PackageArtifacts)
        {
            if (Art.Artifact.Kind == inkmeta::CompanionArtifactKind::ObjectFile)
            {
                ScanObject(Art.AbsolutePath);
            }
        }
        for (const auto& Extra : Command.ExtraObjectFiles)
        {
            ScanObject(Extra);
        }

        // First forward pass over NativeLibraries: simulate single-pass on-demand extraction.
        for (std::size_t I = 0U; I < Infos.size(); ++I)
        {
            if (!Infos[I].IsUserStatic)
            {
                continue;
            }
            bool Changed = true;
            while (Changed)
            {
                Changed = false;
                for (const std::string& Def : Infos[I].DefinedSymbols)
                {
                    if (Undefined.contains(Def))
                    {
                        Defined.insert(Def);
                        Undefined.erase(Def);
                        Changed = true;
                        for (const std::string& U : Infos[I].MemberUndefined[Def])
                        {
                            if (!Defined.contains(U))
                            {
                                Undefined.insert(U);
                            }
                        }
                    }
                }
            }
        }

        // Check if any remaining unresolved symbol is provided by an earlier user static archive (backward reference).
        std::vector<std::pair<std::size_t, std::size_t>> Ranges;
        for (const std::string& Sym : Undefined)
        {
            std::optional<std::size_t> FirstProvider;
            for (std::size_t I = 0U; I < Infos.size(); ++I)
            {
                if (Infos[I].IsUserStatic && Infos[I].DefinedSymbols.contains(Sym))
                {
                    FirstProvider = I;
                    break;
                }
            }
            if (!FirstProvider)
            {
                continue;
            }
            // Find the latest archive after FirstProvider that might have introduced the reference.
            std::size_t LastConsumer = *FirstProvider;
            for (std::size_t J = *FirstProvider + 1U; J < Infos.size(); ++J)
            {
                if (!Infos[J].IsUserStatic)
                {
                    continue;
                }
                for (const auto& [D, Us] : Infos[J].MemberUndefined)
                {
                    if (Defined.contains(D) && Us.contains(Sym))
                    {
                        LastConsumer = std::max(LastConsumer, J);
                    }
                }
            }
            if (LastConsumer > *FirstProvider)
            {
                Ranges.emplace_back(*FirstProvider, LastConsumer);
            }
        }
        if (Ranges.empty())
        {
            return {};
        }
        std::ranges::sort(Ranges);
        std::vector<std::pair<std::size_t, std::size_t>> Merged;
        for (const auto& [Lo, Hi] : Ranges)
        {
            if (Merged.empty() || Lo > Merged.back().second)
            {
                Merged.emplace_back(Lo, Hi);
            }
            else
            {
                Merged.back().second = std::max(Merged.back().second, Hi);
            }
        }
        std::vector<std::vector<std::size_t>> Groups;
        for (const auto& [Lo, Hi] : Merged)
        {
            std::vector<std::size_t> Group;
            for (std::size_t K = Lo; K <= Hi; ++K)
            {
                if (Infos[K].IsUserStatic)
                {
                    Group.push_back(K);
                }
            }
            if (Group.size() >= 2U)
            {
                Groups.push_back(std::move(Group));
            }
        }
        return Groups;
    }

    std::expected<std::vector<std::string>, core::Diagnostic> buildNativeLinkerArguments(const NativeLinkCommand& Command, bool ForLldWorker)
    {
        std::vector<std::string> Args;
        const bool IsCoff = (Command.Toolchain.LinkerFlavor == "coff" || Command.Target.os() == target::TargetOS::Windows);
        const bool IsDarwin = (Command.Toolchain.LinkerFlavor == "darwin" || Command.Target.os() == target::TargetOS::MacOS);
        const bool IsCcDriver = (!ForLldWorker && Command.Toolchain.LinkerFlavor == "cc");

        const auto AddLinkerFlag = [&](std::string Flag)
        {
            if (IsCcDriver)
            {
                Args.push_back("-Wl," + Flag);
            }
            else
            {
                Args.push_back(std::move(Flag));
            }
        };

        if (IsCoff)
        {
            Args.push_back("/NOLOGO");
            Args.push_back("/OUT:" + Command.OutputPath);
            if (Command.Kind == LinkOutputKind::DynamicLibrary)
            {
                Args.push_back("/DLL");
                if (!Command.CoffExports.empty())
                {
                    const fs::path DefPath = toNativePath(Command.TempDir) / "ink_exports.def";
                    std::ofstream DefOut(DefPath, std::ios::binary | std::ios::trunc);
                    if (!DefOut.good())
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(DefPath), "unable to write COFF .def export file"));
                    }
                    DefOut << "EXPORTS\n";
                    for (const CoffExport& E : Command.CoffExports)
                    {
                        DefOut << "  " << E.FinalSymbolName << (E.IsData ? " DATA" : "") << "\n";
                    }
                    DefOut.close();
                    Args.push_back("/DEF:" + pathToUtf8(DefPath));
                }
            }
            if (Command.DebugInfo != codegen::DebugInfoLevel::None)
            {
                Args.push_back("/DEBUG:FULL");
                if (Command.StagedSymbolPath.has_value())
                {
                    Args.push_back("/PDB:" + *Command.StagedSymbolPath);
                }
                if (Command.FinalSymbolFileName.has_value())
                {
                    Args.push_back("/PDBALTPATH:" + *Command.FinalSymbolFileName);
                }
            }
            else if (Command.StripSymbols)
            {
                Args.push_back("/DEBUG:NONE");
            }
            if (Command.GcSections)
            {
                Args.push_back("/OPT:REF");
            }
            else
            {
                Args.push_back("/OPT:NOREF");
            }
            for (const std::string& Dir : Command.Toolchain.LibrarySearchDirs)
            {
                Args.push_back("/LIBPATH:" + Dir);
            }
            for (const std::string& Dir : Command.NativeSearchDirs)
            {
                Args.push_back("/LIBPATH:" + Dir);
            }
            for (const std::string& Arg : Command.Toolchain.LinkArgs)
            {
                Args.push_back(Arg);
            }
            for (const std::string& Crt : Command.Toolchain.CrtBefore)
            {
                Args.push_back(Crt);
            }
            if (!Command.InitStubObjectFile.empty())
            {
                Args.push_back(Command.InitStubObjectFile);
            }
            for (const LinkArtifact& Art : Command.PackageArtifacts)
            {
                if (Art.Artifact.Kind == inkmeta::CompanionArtifactKind::StaticArchive)
                {
                    Args.push_back("/WHOLEARCHIVE:" + Art.AbsolutePath);
                }
                else
                {
                    Args.push_back(Art.AbsolutePath);
                }
            }
            for (const std::string& Obj : Command.ExtraObjectFiles)
            {
                Args.push_back(Obj);
            }
            if (!Command.RuntimeStaticLibPath.empty())
            {
                Args.push_back(Command.RuntimeStaticLibPath);
            }
            for (const std::string& Lib : Command.NativeLibraries)
            {
                Args.push_back(normalizeNativeLibSpec(Lib, Command.Target));
            }
            for (const std::string& Sup : Command.CompilerSupportLibraries)
            {
                Args.push_back(Sup);
            }
            for (const std::string& Crt : Command.Toolchain.CrtAfter)
            {
                Args.push_back(Crt);
            }
            for (const std::string& Extra : Command.ExtraLinkerArgs)
            {
                Args.push_back(Extra);
            }
            return Args;
        }

        // ELF / Mach-O argument assembly.
        Args.push_back("-o");
        Args.push_back(Command.OutputPath);
        if (Command.Kind == LinkOutputKind::DynamicLibrary)
        {
            Args.push_back(IsDarwin ? (IsCcDriver ? "-dynamiclib" : "-dylib") : "-shared");
        }
        if (Command.GcSections)
        {
            AddLinkerFlag(IsDarwin ? "-dead_strip" : "--gc-sections");
        }
        if (Command.StripSymbols)
        {
            AddLinkerFlag(IsDarwin ? "-x" : "--strip-all");
        }
        for (const std::string& Dir : Command.Toolchain.LibrarySearchDirs)
        {
            Args.push_back("-L" + Dir);
        }
        for (const std::string& Dir : Command.NativeSearchDirs)
        {
            Args.push_back("-L" + Dir);
        }
        for (const std::string& Arg : Command.Toolchain.LinkArgs)
        {
            Args.push_back(Arg);
        }
        for (const std::string& Crt : Command.Toolchain.CrtBefore)
        {
            Args.push_back(Crt);
        }
        if (!Command.InitStubObjectFile.empty())
        {
            Args.push_back(Command.InitStubObjectFile);
        }
        for (const LinkArtifact& Art : Command.PackageArtifacts)
        {
            if (Art.Artifact.Kind == inkmeta::CompanionArtifactKind::StaticArchive)
            {
                if (IsDarwin)
                {
                    AddLinkerFlag("-force_load");
                    AddLinkerFlag(Art.AbsolutePath);
                }
                else
                {
                    AddLinkerFlag("--whole-archive");
                    Args.push_back(Art.AbsolutePath);
                    AddLinkerFlag("--no-whole-archive");
                }
            }
            else
            {
                Args.push_back(Art.AbsolutePath);
            }
        }
        for (const std::string& Obj : Command.ExtraObjectFiles)
        {
            Args.push_back(Obj);
        }
        if (!Command.RuntimeStaticLibPath.empty())
        {
            Args.push_back(Command.RuntimeStaticLibPath);
        }

        // Emit NativeLibraries respecting RescanGroups (--start-group / --end-group on ELF).
        std::unordered_map<std::size_t, std::size_t> GroupStartToEnd;
        for (const auto& G : Command.RescanGroups)
        {
            if (G.size() >= 2U)
            {
                GroupStartToEnd[G.front()] = G.back();
            }
        }
        for (std::size_t I = 0U; I < Command.NativeLibraries.size(); ++I)
        {
            const bool StartsGroup = (!IsDarwin && GroupStartToEnd.contains(I));
            if (StartsGroup)
            {
                AddLinkerFlag("--start-group");
            }
            const std::string& Lib = Command.NativeLibraries[I];
            if (Lib.starts_with("framework=") && IsDarwin)
            {
                Args.push_back("-framework");
                Args.push_back(Lib.substr(10U));
            }
            else if (Lib.find('/') != std::string::npos || Lib.ends_with(".a") || Lib.ends_with(".so") || Lib.ends_with(".dylib"))
            {
                Args.push_back(Lib);
            }
            else
            {
                Args.push_back("-l" + normalizeNativeLibSpec(Lib, Command.Target));
            }
            for (const auto& [Start, End] : GroupStartToEnd)
            {
                if (!IsDarwin && End == I)
                {
                    AddLinkerFlag("--end-group");
                }
            }
        }
        for (const std::string& Sup : Command.CompilerSupportLibraries)
        {
            Args.push_back(Sup);
        }
        for (const std::string& Crt : Command.Toolchain.CrtAfter)
        {
            Args.push_back(Crt);
        }
        for (const std::string& Extra : Command.ExtraLinkerArgs)
        {
            Args.push_back(Extra);
        }
        return Args;
    }

    std::expected<void, core::Diagnostic> verifyPePdbDebugIdentityMatch(std::string_view PeImagePath, std::string_view PdbPath)
    {
        auto PeBuf = llvm::MemoryBuffer::getFile(PeImagePath);
        if (!PeBuf)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "unable to read PE image for PDB verification: " + PeBuf.getError().message()));
        }
        auto ObjOrErr = llvm::object::ObjectFile::createCOFFObjectFile((*PeBuf)->getMemBufferRef());
        if (!ObjOrErr)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "unable to parse PE image for PDB verification: " + llvm::toString(ObjOrErr.takeError())));
        }
        const llvm::codeview::DebugInfo* CvInfo = nullptr;
        llvm::StringRef PdbNameFromPe;
        if (llvm::Error Err = (*ObjOrErr)->getDebugPDBInfo(CvInfo, PdbNameFromPe))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "failed reading PE CodeView debug directory: " + llvm::toString(std::move(Err))));
        }
        if (CvInfo == nullptr || CvInfo->Signature.CVSignature != llvm::OMF::Signature::PDB70)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "linked PE image is missing PDB70 CodeView debug directory"));
        }

        // Read PDB MSF 7.00 superblock -> stream directory -> stream 1 (PDB info stream) header {Version(4), Signature(4), Age(4), Guid(16)}.
        std::error_code Ec;
        const auto PdbBytes = readFileBytes(toNativePath(PdbPath), Ec);
        if (Ec || PdbBytes.size() < 64U)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "companion PDB file missing or truncated: " + std::string(PdbPath)));
        }
        static constexpr char MsfMagic[32] = "Microsoft C/C++ MSF 7.00\r\n\x1a\x44\x53\x00\x00";
        if (std::memcmp(PdbBytes.data(), MsfMagic, 32U) != 0)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "companion PDB file has invalid MSF 7.00 magic header"));
        }
        const auto ReadLe32 = [&](std::size_t Off) -> std::uint32_t
        {
            if (Off + 4U > PdbBytes.size())
            {
                return 0U;
            }
            return static_cast<std::uint32_t>(PdbBytes[Off]) | (static_cast<std::uint32_t>(PdbBytes[Off + 1U]) << 8U) | (static_cast<std::uint32_t>(PdbBytes[Off + 2U]) << 16U) | (static_cast<std::uint32_t>(PdbBytes[Off + 3U]) << 24U);
        };
        const std::uint32_t BlockSize = ReadLe32(32U);
        const std::uint32_t NumDirectoryBytes = ReadLe32(44U);
        const std::uint32_t BlockMapAddr = ReadLe32(52U);
        if (BlockSize < 512U || NumDirectoryBytes < 12U)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "invalid MSF block layout in PDB"));
        }
        const std::size_t DirBlockMapOffset = static_cast<std::size_t>(BlockMapAddr) * static_cast<std::size_t>(BlockSize);
        const std::uint32_t NumDirBlocks = (NumDirectoryBytes + BlockSize - 1U) / BlockSize;
        if (DirBlockMapOffset + static_cast<std::size_t>(NumDirBlocks) * 4U > PdbBytes.size())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "truncated MSF directory block map in PDB"));
        }
        std::vector<std::uint8_t> DirBytes;
        DirBytes.reserve(static_cast<std::size_t>(NumDirBlocks) * BlockSize);
        for (std::uint32_t I = 0U; I < NumDirBlocks; ++I)
        {
            const std::uint32_t Blk = ReadLe32(DirBlockMapOffset + static_cast<std::size_t>(I) * 4U);
            const std::size_t Off = static_cast<std::size_t>(Blk) * BlockSize;
            if (Off + BlockSize > PdbBytes.size())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "out-of-bounds directory block in PDB"));
            }
            DirBytes.insert(DirBytes.end(), PdbBytes.begin() + static_cast<std::ptrdiff_t>(Off), PdbBytes.begin() + static_cast<std::ptrdiff_t>(Off + BlockSize));
        }
        const auto ReadDir32 = [&](std::size_t WordIdx) -> std::uint32_t
        {
            const std::size_t Off = WordIdx * 4U;
            if (Off + 4U > DirBytes.size())
            {
                return 0U;
            }
            return static_cast<std::uint32_t>(DirBytes[Off]) | (static_cast<std::uint32_t>(DirBytes[Off + 1U]) << 8U) | (static_cast<std::uint32_t>(DirBytes[Off + 2U]) << 16U) | (static_cast<std::uint32_t>(DirBytes[Off + 3U]) << 24U);
        };
        const std::uint32_t NumStreams = ReadDir32(0U);
        if (NumStreams < 2U)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "PDB missing PDB info stream 1"));
        }
        const std::uint32_t Stream0Size = ReadDir32(1U);
        const std::uint32_t Stream1Size = ReadDir32(2U);
        if (Stream1Size < 28U)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "PDB stream 1 header is truncated"));
        }
        const std::uint32_t Stream0Blocks = (Stream0Size == 0xFFFFFFFFU) ? 0U : (Stream0Size + BlockSize - 1U) / BlockSize;
        const std::uint32_t Stream1FirstBlk = ReadDir32(1U + NumStreams + Stream0Blocks);
        const std::size_t Stream1Off = static_cast<std::size_t>(Stream1FirstBlk) * BlockSize;
        if (Stream1Off + 28U > PdbBytes.size())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "PDB stream 1 block out of range"));
        }
        const std::uint32_t PdbAge = ReadLe32(Stream1Off + 8U);
        const bool GuidMatch = (std::memcmp(PdbBytes.data() + Stream1Off + 12U, CvInfo->PDB70.Signature, 16U) == 0);
        const bool AgeMatch = (PdbAge == CvInfo->PDB70.Age);
        if (!GuidMatch || !AgeMatch)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "PDB GUID/Age mismatch between PE image '" + std::string(PeImagePath) + "' and PDB '" + std::string(PdbPath) + "'"));
        }
        return {};
    }

    ProgramLinker::ProgramLinker(core::DiagnosticEngine& Diagnostics)
        : Diagnostics(Diagnostics)
    {
    }

    std::string ProgramLinker::buildHelpText()
    {
        return "Usage: ink-link [OPTIONS] --meta <PKG>=<PATH.inkmeta>... [-o <OUTPUT>]\n"
               "Options:\n"
               "  --meta <PKG>=<PATH>         Package metadata in closure (repeatable)\n"
               "  --kind <exe|dylib|staticlib> Output kind (default: exe)\n"
               "  -o <PATH>                   Output artifact path\n"
               "  --target <TRIPLE>           Target triple\n"
               "  --sysroot <DIR>             Target sysroot root directory\n"
               "  --runtime-lib <PATH>        Explicit ink_runtime static library path\n"
               "  --native-toolchain <PATH>   Explicit native toolchain configuration\n"
               "  --linker <lld|system|PATH>  Native linker selection (default: lld)\n"
               "  --object <FILE>             Additional native object file\n"
               "  -L <DIR> / -l <LIB>         Native library search directory / library\n"
               "  --link-arg <ARG> / -Wl,<A>  Pass raw argument to native linker\n"
               "  -g / --debug-info <LEVEL>   Debug info level (none|line-tables|full)\n"
               "  --strip                     Strip symbols from final image\n"
               "  --gc-sections / --no-gc-sections Control dead section elimination\n"
               "  --verify-only               Verify closure and startup plan only\n"
               "  --keep-init-stub <PATH>     Preserve synthesized startup stub object\n"
               "  --emit-startup-plan <PATH>  Write three-phase ProgramStartupPlan\n";
    }

    std::expected<ProgramLinkRequest, core::Diagnostic> ProgramLinker::parseArguments(std::span<const std::string_view> Args, std::optional<std::filesystem::path> ExecutablePath, core::DiagnosticOutputStyle* ParsedStyle, core::ColorPolicy* ParsedColor)
    {
        auto Expanded = ResponseFileExpander::expand(Args);
        if (!Expanded)
        {
            return std::unexpected(std::move(Expanded.error()));
        }

        ProgramLinkRequest Req;
        Req.ExecutablePath = std::move(ExecutablePath);
        TargetSpecInput TargetIn;

        for (std::size_t I = 0U; I < Expanded->size(); ++I)
        {
            const std::string_view Arg = (*Expanded)[I];
            const auto NextVal = [&](std::string_view OptName) -> std::expected<std::string_view, core::Diagnostic>
            {
                if (const std::size_t Eq = Arg.find('='); Eq != std::string_view::npos)
                {
                    return Arg.substr(Eq + 1U);
                }
                if (I + 1U >= Expanded->size())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, std::string(OptName), "option requires a value"));
                }
                return std::string_view((*Expanded)[++I]);
            };

            if (Arg == "-h" || Arg == "--help")
            {
                Req.ShowHelp = true;
                return Req;
            }
            if (Arg == "-V" || Arg == "--version")
            {
                Req.ShowVersion = true;
                return Req;
            }
            if (Arg == "--verify-only")
            {
                Req.VerifyOnly = true;
            }
            else if (Arg == "--strip")
            {
                Req.StripSymbols = true;
            }
            else if (Arg == "--gc-sections")
            {
                Req.GcSections = true;
            }
            else if (Arg == "--no-gc-sections")
            {
                Req.GcSections = false;
            }
            else if (Arg == "-g")
            {
                Req.DebugInfo = codegen::DebugInfoLevel::Full;
            }
            else if (Arg == "-v" || Arg == "--verbose")
            {
                continue;
            }
            else if (Arg == "--meta" || Arg.starts_with("--meta="))
            {
                auto Val = NextVal("--meta");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                const std::size_t Eq = Val->find('=');
                if (Eq == std::string_view::npos || Eq == 0U || Eq + 1U >= Val->size())
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--meta", "expected PKG=PATH.inkmeta"));
                }
                Req.ParticipatingPackages.push_back({std::string(Val->substr(0U, Eq)), std::string(Val->substr(Eq + 1U))});
            }
            else if (Arg == "--kind" || Arg.starts_with("--kind="))
            {
                auto Val = NextVal("--kind");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                if (*Val == "exe")
                {
                    Req.Kind = LinkOutputKind::Executable;
                }
                else if (*Val == "dylib")
                {
                    Req.Kind = LinkOutputKind::DynamicLibrary;
                }
                else if (*Val == "staticlib")
                {
                    Req.Kind = LinkOutputKind::StaticLibrary;
                }
                else
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--kind", "expected exe, dylib, or staticlib"));
                }
            }
            else if (Arg == "-o" || Arg == "--output" || Arg.starts_with("--output="))
            {
                auto Val = NextVal("-o");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.OutputPath = std::string(*Val);
            }
            else if (Arg == "--runtime-lib" || Arg.starts_with("--runtime-lib="))
            {
                auto Val = NextVal("--runtime-lib");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.ExplicitRuntimeLibPath = std::string(*Val);
            }
            else if (Arg == "--sysroot" || Arg.starts_with("--sysroot="))
            {
                auto Val = NextVal("--sysroot");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.ExplicitSysroot = std::string(*Val);
            }
            else if (Arg == "--native-toolchain" || Arg.starts_with("--native-toolchain="))
            {
                auto Val = NextVal("--native-toolchain");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.NativeToolchainPath = std::string(*Val);
            }
            else if (Arg == "--linker" || Arg.starts_with("--linker="))
            {
                auto Val = NextVal("--linker");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.LinkerChoice = std::string(*Val);
            }
            else if (Arg == "--object" || Arg.starts_with("--object="))
            {
                auto Val = NextVal("--object");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.ExtraObjectFiles.push_back(std::string(*Val));
            }
            else if (Arg == "-L")
            {
                auto Val = NextVal("-L");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.NativeSearchDirs.push_back(std::string(*Val));
            }
            else if (Arg.starts_with("-L") && Arg.size() > 2U)
            {
                Req.NativeSearchDirs.push_back(std::string(Arg.substr(2U)));
            }
            else if (Arg == "-l")
            {
                auto Val = NextVal("-l");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.NativeLibraries.push_back(std::string(*Val));
            }
            else if (Arg.starts_with("-l") && Arg.size() > 2U)
            {
                Req.NativeLibraries.push_back(std::string(Arg.substr(2U)));
            }
            else if (Arg == "--link-arg" || Arg.starts_with("--link-arg="))
            {
                auto Val = NextVal("--link-arg");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.ExtraLinkerArgs.push_back(std::string(*Val));
            }
            else if (Arg.starts_with("-Wl,"))
            {
                std::string_view Rest = Arg.substr(4U);
                while (!Rest.empty())
                {
                    const std::size_t Comma = Rest.find(',');
                    if (Comma == std::string_view::npos)
                    {
                        Req.ExtraLinkerArgs.push_back(std::string(Rest));
                        break;
                    }
                    Req.ExtraLinkerArgs.push_back(std::string(Rest.substr(0U, Comma)));
                    Rest.remove_prefix(Comma + 1U);
                }
            }
            else if (Arg == "--keep-init-stub" || Arg.starts_with("--keep-init-stub="))
            {
                auto Val = NextVal("--keep-init-stub");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.KeepInitStubPath = std::string(*Val);
            }
            else if (Arg == "--emit-startup-plan" || Arg.starts_with("--emit-startup-plan="))
            {
                auto Val = NextVal("--emit-startup-plan");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                Req.EmitStartupPlanPath = std::string(*Val);
            }
            else if (Arg == "--target" || Arg.starts_with("--target="))
            {
                auto Val = NextVal("--target");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                TargetIn.Triple = std::string(*Val);
            }
            else if (Arg == "--target-cpu" || Arg.starts_with("--target-cpu="))
            {
                auto Val = NextVal("--target-cpu");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                TargetIn.Cpu = std::string(*Val);
            }
            else if (Arg == "--target-feature" || Arg.starts_with("--target-feature="))
            {
                auto Val = NextVal("--target-feature");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                TargetIn.MachineFeatures.push_back(std::string(*Val));
            }
            else if (Arg == "--abi-env" || Arg.starts_with("--abi-env="))
            {
                auto Val = NextVal("--abi-env");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                TargetIn.AbiEnvironment = std::string(*Val);
            }
            else if (Arg == "--abi-flag" || Arg.starts_with("--abi-flag="))
            {
                auto Val = NextVal("--abi-flag");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                TargetIn.AbiFlags.push_back(std::string(*Val));
            }
            else if (Arg == "--debug-info" || Arg.starts_with("--debug-info="))
            {
                auto Val = NextVal("--debug-info");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                auto Parsed = codegen::parseDebugInfoLevel(*Val);
                if (!Parsed)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--debug-info", "expected none, line-tables, or full"));
                }
                Req.DebugInfo = *Parsed;
            }
            else if (Arg == "-O" || Arg.starts_with("-O"))
            {
                std::string_view LevelStr;
                if (Arg == "-O")
                {
                    auto Val = NextVal("-O");
                    if (!Val)
                    {
                        return std::unexpected(std::move(Val.error()));
                    }
                    LevelStr = *Val;
                }
                else
                {
                    LevelStr = Arg.substr(2U);
                }
                const std::string Full = "O" + std::string(LevelStr);
                auto Parsed = codegen::parseCodeGenOptLevel(Full);
                if (!Parsed)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "-O", "invalid optimization level"));
                }
                Req.OptLevel = *Parsed;
            }
            else if (Arg == "--reloc-model" || Arg.starts_with("--reloc-model="))
            {
                auto Val = NextVal("--reloc-model");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                auto Parsed = codegen::parseRelocModelKind(*Val);
                if (!Parsed)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--reloc-model", "invalid reloc model"));
                }
                Req.RelocModel = *Parsed;
            }
            else if (Arg == "--code-model" || Arg.starts_with("--code-model="))
            {
                auto Val = NextVal("--code-model");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                auto Parsed = codegen::parseCodeModelKind(*Val);
                if (!Parsed)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--code-model", "invalid code model"));
                }
                Req.CodeModel = *Parsed;
            }
            else if (Arg == "--error-format" || Arg.starts_with("--error-format="))
            {
                auto Val = NextVal("--error-format");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                if (ParsedStyle != nullptr)
                {
                    if (*Val == "human")
                    {
                        *ParsedStyle = core::DiagnosticOutputStyle::Human;
                    }
                    else if (*Val == "json")
                    {
                        *ParsedStyle = core::DiagnosticOutputStyle::JsonLines;
                    }
                    else if (*Val == "sarif")
                    {
                        *ParsedStyle = core::DiagnosticOutputStyle::Sarif210;
                    }
                    else
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--error-format", "expected human, json, or sarif"));
                    }
                }
            }
            else if (Arg == "--color" || Arg.starts_with("--color="))
            {
                auto Val = NextVal("--color");
                if (!Val)
                {
                    return std::unexpected(std::move(Val.error()));
                }
                if (ParsedColor != nullptr)
                {
                    if (*Val == "auto")
                    {
                        *ParsedColor = core::ColorPolicy::Auto;
                    }
                    else if (*Val == "always")
                    {
                        *ParsedColor = core::ColorPolicy::Always;
                    }
                    else if (*Val == "never")
                    {
                        *ParsedColor = core::ColorPolicy::Never;
                    }
                    else
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--color", "expected auto, always, or never"));
                    }
                }
            }
            else
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, std::string(Arg), "unknown option"));
            }
        }

        if (Req.ParticipatingPackages.empty())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, "ink-link", "at least one --meta <PKG>=<PATH.inkmeta> input is required"));
        }
        if (Req.VerifyOnly && (Req.KeepInitStubPath.has_value() || Req.EmitStartupPlanPath.has_value()))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--verify-only", "cannot be combined with --keep-init-stub or --emit-startup-plan"));
        }
        if (Req.Kind == LinkOutputKind::StaticLibrary && (Req.KeepInitStubPath.has_value() || Req.EmitStartupPlanPath.has_value()))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--kind", "staticlib does not produce a startup stub or startup plan"));
        }
        if (!Req.VerifyOnly && Req.OutputPath.empty())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, "ink-link", "missing required -o <OUTPUT> path"));
        }
        if (auto FlagOk = checkPassthroughFlagConflicts(Req); !FlagOk)
        {
            return std::unexpected(std::move(FlagOk.error()));
        }

        auto ResolvedTgt = TargetSpecResolver::resolve(TargetIn);
        if (!ResolvedTgt)
        {
            return std::unexpected(std::move(ResolvedTgt.error()));
        }
        Req.Target = std::move(*ResolvedTgt);
        return Req;
    }

    std::expected<ProgramLinkResult, core::Diagnostic> ProgramLinker::linkProgram(const ProgramLinkRequest& Request, NativeLinkerInvoker* CustomInvoker)
    {
        if (Request.Cancel.isCancelled())
        {
            return ProgramLinkResult{LinkStatus::Cancelled, {}};
        }

        // Validate mutually exclusive options even when called programmatically.
        if (Request.VerifyOnly && (Request.KeepInitStubPath.has_value() || Request.EmitStartupPlanPath.has_value()))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--verify-only", "cannot be combined with --keep-init-stub or --emit-startup-plan"));
        }
        if (Request.Kind == LinkOutputKind::StaticLibrary && (Request.KeepInitStubPath.has_value() || Request.EmitStartupPlanPath.has_value()))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--kind", "staticlib does not produce a startup stub or startup plan"));
        }
        if (!Request.VerifyOnly && Request.OutputPath.empty())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, "ink-link", "missing required output path"));
        }
        if (auto FlagOk = checkPassthroughFlagConflicts(Request); !FlagOk)
        {
            return std::unexpected(std::move(FlagOk.error()));
        }

        // Step 1: Mount and pin package generations inside a single PackageStoreRegistry lifetime.
        std::unique_ptr<inkmeta::PackageStoreRegistry> OwnedReg;
        inkmeta::PackageStoreRegistry* ActiveReg = Request.PinnedPackages;
        if (ActiveReg == nullptr)
        {
            OwnedReg = std::make_unique<inkmeta::PackageStoreRegistry>(Request.ResourceRoots);
            for (const LinkPackageInput& Pkg : Request.ParticipatingPackages)
            {
                auto Loaded = OwnedReg->loadAndRegisterPackage(Pkg.PackageName, Pkg.InkMetaPath, true);
                if (!Loaded)
                {
                    return std::unexpected(metaErrorToDiagnostic(Loaded.error()));
                }
            }
            if (auto Wired = OwnedReg->wireAndVerifyAllDependencies(); !Wired)
            {
                return std::unexpected(metaErrorToDiagnostic(Wired.error()));
            }
            ActiveReg = OwnedReg.get();
        }
        else if (auto Wired = ActiveReg->wireAndVerifyAllDependencies(); !Wired)
        {
            return std::unexpected(metaErrorToDiagnostic(Wired.error()));
        }

        // Sort stores by canonical package name for deterministic artifact ordering & diagnostics.
        std::vector<inkmeta::PackageMetadataStore*> SortedStores;
        SortedStores.reserve(ActiveReg->stores().size());
        for (const auto& S : ActiveReg->stores())
        {
            SortedStores.push_back(S.get());
        }
        std::ranges::sort(SortedStores, {}, &inkmeta::PackageMetadataStore::packageName);

        // Step 2: Program-level verification (entry adapter for exe + ProgramLinkVerifier::verify).
        if (Request.Kind == LinkOutputKind::Executable)
        {
            std::vector<std::string> EntryProviders;
            std::vector<std::string> AllPackages;
            for (inkmeta::PackageMetadataStore* S : SortedStores)
            {
                AllPackages.emplace_back(S->packageName());
                auto HasEntry = S->hasProgramEntryAdapter();
                if (!HasEntry)
                {
                    return std::unexpected(metaErrorToDiagnostic(HasEntry.error()));
                }
                if (*HasEntry)
                {
                    EntryProviders.emplace_back(S->packageName());
                }
            }
            if (EntryProviders.size() != 1U)
            {
                std::ostringstream Msg;
                if (EntryProviders.empty())
                {
                    Msg << "no participating package provides a program entry adapter (packages:";
                    for (const auto& P : AllPackages)
                    {
                        Msg << " " << P;
                    }
                    Msg << ")";
                }
                else
                {
                    Msg << "multiple participating packages provide a program entry adapter:";
                    for (const auto& P : EntryProviders)
                    {
                        Msg << " " << P;
                    }
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverEntryPointUnavailable>({}, std::move(Msg).str()));
            }
        }

        const bool RequirePic = (Request.Kind == LinkOutputKind::DynamicLibrary && Request.Target.Target.os() != target::TargetOS::Windows);
        auto LinkVerify = inkmeta::ProgramLinkVerifier::verify(*ActiveReg, Request.Target.Target, {}, RequirePic);
        if (!LinkVerify)
        {
            if (const auto* ME = std::get_if<inkmeta::MetaError>(&LinkVerify.error()))
            {
                return std::unexpected(metaErrorToDiagnostic(*ME));
            }
            const auto& Conflict = std::get<inkmeta::ProgramLinkConflict>(LinkVerify.error());
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Conflict.Context, appendDemangledNotes(Conflict.Description)));
        }

        // Step 3: Read-only startup verification (exe & dylib).
        std::optional<sema::ProgramStartupPlan> StartupPlan;
        if (Request.Kind != LinkOutputKind::StaticLibrary)
        {
            std::vector<core::ProgramInitHookDesc> AllHooks;
            std::vector<core::ProgramModuleDynamicInitDesc> AllDynInits;
            std::vector<core::ProgramModuleDepDesc> AllEdges;
            std::vector<core::ProgramInstanceStartupDesc> AllInstances;
            std::vector<core::ProgramStaticExitDesc> AllStaticExits;
            for (inkmeta::PackageMetadataStore* S : SortedStores)
            {
                auto Manifest = S->readStartupManifest();
                if (!Manifest)
                {
                    return std::unexpected(metaErrorToDiagnostic(Manifest.error()));
                }
                AllHooks.insert(AllHooks.end(), Manifest->InitHooks.begin(), Manifest->InitHooks.end());
                AllDynInits.insert(AllDynInits.end(), Manifest->ModuleDynamicInits.begin(), Manifest->ModuleDynamicInits.end());
                AllEdges.insert(AllEdges.end(), Manifest->ModuleDependencies.begin(), Manifest->ModuleDependencies.end());
                AllInstances.insert(AllInstances.end(), Manifest->InstanceStartups.begin(), Manifest->InstanceStartups.end());
                AllStaticExits.insert(AllStaticExits.end(), Manifest->StaticExits.begin(), Manifest->StaticExits.end());
            }
            auto Scheduled = sema::InitHookScheduler::scheduleProgramStartup(AllHooks, AllDynInits, AllEdges, AllInstances, AllStaticExits);
            if (!Scheduled)
            {
                return std::unexpected(std::move(Scheduled.error()));
            }
            StartupPlan.emplace(std::move(*Scheduled));
        }

        // Step 4: Unified VerifyOnly return point (zero linker probe, zero files written).
        if (Request.VerifyOnly)
        {
            return ProgramLinkResult{LinkStatus::Succeeded, {}};
        }

        // Collect companion artifacts deterministically by canonical package name and record index.
        DeliveryPlan Delivery = Request.OuterDelivery;
        std::vector<LinkArtifact> PackageArtifacts;
        for (inkmeta::PackageMetadataStore* S : SortedStores)
        {
            Delivery.addInput(std::string(S->artifactPath()));
            const fs::path MetaParent = toNativePath(S->artifactPath()).parent_path();
            const auto& Comps = S->companionArtifacts();
            for (std::uint32_t Idx = 0U; Idx < static_cast<std::uint32_t>(Comps.size()); ++Idx)
            {
                const fs::path Resolved = MetaParent / toNativePath(Comps[Idx].RelativePath);
                std::error_code ExistEc;
                if (!fs::exists(Resolved, ExistEc) || ExistEc)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, pathToUtf8(Resolved), "companion machine code artifact missing"));
                }
                LinkArtifact Art;
                Art.PackageName = std::string(S->packageName());
                std::copy(S->buildUuid().begin(), S->buildUuid().end(), Art.BuildUuid.begin());
                Art.RecordIndex = Idx;
                Art.Artifact = Comps[Idx];
                Art.AbsolutePath = pathToUtf8(Resolved);
                Delivery.addInput(Art.AbsolutePath);
                PackageArtifacts.push_back(std::move(Art));
            }
        }
        for (const std::string& ExtraObj : Request.ExtraObjectFiles)
        {
            Delivery.addInput(ExtraObj);
        }
        Delivery.addOutput(Request.OutputPath);
        if (Request.KeepInitStubPath.has_value())
        {
            Delivery.addOutput(*Request.KeepInitStubPath);
        }
        if (Request.EmitStartupPlanPath.has_value())
        {
            Delivery.addOutput(*Request.EmitStartupPlanPath);
        }

        // Create temporary staging directory on output filesystem.
        const fs::path FinalOutputPath = toNativePath(Request.OutputPath);
        const fs::path OutputParent = FinalOutputPath.has_parent_path() ? FinalOutputPath.parent_path() : fs::current_path();
        std::error_code DirEc;
        fs::create_directories(OutputParent, DirEc);
        if (DirEc)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Request.OutputPath, DirEc.message()));
        }
        static std::atomic<std::uint64_t> TempCounter{0U};
        const fs::path TempDir = OutputParent / (".ink-link-" + std::to_string(currentPid()) + "-" + std::to_string(TempCounter.fetch_add(1U, std::memory_order_relaxed)));
        fs::create_directories(TempDir, DirEc);
        if (DirEc)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Request.OutputPath, DirEc.message()));
        }
        struct TempDirGuard
        {
                fs::path Dir;
                ~TempDirGuard()
                {
                    std::error_code Ec;
                    fs::remove_all(Dir, Ec);
                }
        } TempGuard{TempDir};

        // Step 5 (StaticLibrary fast path): expand companion archives + extra objects into clean archive and deliver.
        if (Request.Kind == LinkOutputKind::StaticLibrary)
        {
            if (auto Valid = Delivery.validate(); !Valid)
            {
                return std::unexpected(std::move(Valid.error()));
            }
            std::unique_ptr<NativeLinkerInvoker> OwnedArchiver;
            NativeLinkerInvoker* Archiver = CustomInvoker;
            if (Archiver == nullptr)
            {
                auto Created = DefaultLinkerInvokerFactory::createArchiver(Request.Target.Target);
                if (!Created)
                {
                    return std::unexpected(std::move(Created.error()));
                }
                OwnedArchiver = std::move(*Created);
                Archiver = OwnedArchiver.get();
            }
            const fs::path StagedArchive = TempDir / FinalOutputPath.filename();
            if (auto ArRes = Archiver->createStaticArchive(Request.Target.Target, PackageArtifacts, Request.ExtraObjectFiles, pathToUtf8(StagedArchive)); !ArRes)
            {
                return std::unexpected(std::move(ArRes.error()));
            }
            if (Request.Cancel.isCancelled())
            {
                return ProgramLinkResult{LinkStatus::Cancelled, {}};
            }
            if (!atomicReplaceFile(StagedArchive, FinalOutputPath))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Request.OutputPath, "failed to move static archive into destination"));
            }
            return ProgramLinkResult{LinkStatus::Succeeded, {Request.OutputPath}};
        }

        // Step 5 (Executable / DynamicLibrary): resolve native toolchain & runtime static library.
        const NativeToolchainUse Use = (Request.Kind == LinkOutputKind::DynamicLibrary) ? NativeToolchainUse::LinkDynamicLibrary : NativeToolchainUse::LinkExecutable;
        ResolvedNativeToolchain Toolchain;
        if (Request.PreparedToolchain.has_value())
        {
            Toolchain = *Request.PreparedToolchain;
        }
        else
        {
            auto ResolvedTc = NativeToolchainResolver::resolve(Request.Target, Request.NativeToolchainPath, Use, Request.LinkerChoice, Request.ExecutablePath);
            if (!ResolvedTc)
            {
                return std::unexpected(std::move(ResolvedTc.error()));
            }
            Toolchain = std::move(*ResolvedTc);
        }

        std::optional<ResolvedSysroot> Sysroot = Request.PreparedSysroot;
        std::string RuntimeLibPath;
        if (Request.ExplicitRuntimeLibPath.has_value() && !Request.ExplicitRuntimeLibPath->empty())
        {
            RuntimeLibPath = *Request.ExplicitRuntimeLibPath;
            std::error_code ExistEc;
            if (!fs::exists(toNativePath(RuntimeLibPath), ExistEc) || ExistEc)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, RuntimeLibPath, "explicit --runtime-lib file does not exist"));
            }
        }
        else
        {
            if (!Sysroot.has_value())
            {
                SysrootLocateOptions LocOpts;
                if (!Request.ExplicitSysroot.empty())
                {
                    LocOpts.ExplicitSysroot = toNativePath(Request.ExplicitSysroot);
                }
                LocOpts.EnvInkSysroot = readSysrootEnvironment();
                LocOpts.ExecutablePath = Request.ExecutablePath;
                LocOpts.NormalizedTriple = Request.Target.NormalizedTriple;
                LocOpts.RequireRuntimeLib = true;
                auto Located = SysrootLocator::locate(LocOpts);
                if (!Located)
                {
                    return std::unexpected(std::move(Located.error()));
                }
                Sysroot = std::move(*Located);
            }
            if (!Sysroot->RuntimeStaticLibPath.has_value())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, pathToUtf8(Sysroot->TargetLibDir), "ink_runtime static library not found in sysroot"));
            }
            RuntimeLibPath = pathToUtf8(*Sysroot->RuntimeStaticLibPath);
        }
        Delivery.addInput(RuntimeLibPath);

        // Step 6: Synthesize startup stub object and optional startup plan text.
        const fs::path StagedInitStub = TempDir / ("ink_init_stub" + Request.Target.ObjectFileExtension);
        codegen::BackendOptions StubOpts;
        StubOpts.Target = Request.Target.Target;
        StubOpts.NormalizedTriple = Request.Target.NormalizedTriple;
        StubOpts.OptLevel = Request.OptLevel;
        StubOpts.DebugInfo = Request.DebugInfo;
        StubOpts.RelocModel = RequirePic ? codegen::RelocModelKind::PIC : Request.RelocModel;
        StubOpts.CodeModel = Request.CodeModel;
        codegen::BackendOutputPaths StubPaths;
        StubPaths.ObjectFilePath = StagedInitStub;

        codegen::AotProgramInitSynthesizer Synthesizer(&Diagnostics);
        auto StubRes = Synthesizer.emitProgramInitObject(*StartupPlan, StubOpts, StubPaths);
        if (!StubRes)
        {
            return std::unexpected(std::move(StubRes.error()));
        }
        if (!StubRes->RequiredCompilerSupport.empty())
        {
            auto ReVerify = inkmeta::ProgramLinkVerifier::verify(*ActiveReg, Request.Target.Target, StubRes->RequiredCompilerSupport, RequirePic);
            if (!ReVerify)
            {
                if (const auto* ME = std::get_if<inkmeta::MetaError>(&ReVerify.error()))
                {
                    return std::unexpected(metaErrorToDiagnostic(*ME));
                }
                const auto& Conflict = std::get<inkmeta::ProgramLinkConflict>(ReVerify.error());
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::CodeGenProgramLinkConflict>({}, Conflict.Context, appendDemangledNotes(Conflict.Description)));
            }
        }

        fs::path StagedStartupPlan;
        if (Request.EmitStartupPlanPath.has_value())
        {
            StagedStartupPlan = TempDir / "startup_plan.txt";
            std::ofstream PlanOut(StagedStartupPlan, std::ios::binary | std::ios::trunc);
            if (!PlanOut.good())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, *Request.EmitStartupPlanPath, "failed writing staged startup plan"));
            }
            PlanOut << formatStartupPlanText(*StartupPlan);
            PlanOut.close();
        }

        // Step 7: Assemble NativeLinkCommand (compiler support libs, COFF exports, native imports, debug paths, rescan groups).
        NativeLinkCommand Cmd;
        Cmd.Target = Request.Target.Target;
        Cmd.Kind = Request.Kind;
        Cmd.Toolchain = Toolchain;
        Cmd.PackageArtifacts = PackageArtifacts;
        Cmd.InitStubObjectFile = pathToUtf8(StagedInitStub);
        Cmd.ExtraObjectFiles = Request.ExtraObjectFiles;
        Cmd.RuntimeStaticLibPath = RuntimeLibPath;
        Cmd.NativeSearchDirs = Request.NativeSearchDirs;
        Cmd.NativeLibraries = Request.NativeLibraries;
        Cmd.ExtraLinkerArgs = Request.ExtraLinkerArgs;
        Cmd.TempDir = pathToUtf8(TempDir);
        const fs::path StagedImage = TempDir / FinalOutputPath.filename();
        Cmd.OutputPath = pathToUtf8(StagedImage);
        Cmd.DebugInfo = Request.DebugInfo;
        Cmd.StripSymbols = Request.StripSymbols;
        Cmd.GcSections = Request.GcSections;

        // Collect CompilerSupportLibraries from companion artifacts + init stub.
        std::set<std::string> RequiredSupportLibs;
        for (const auto& Art : PackageArtifacts)
        {
            for (const auto& Sup : Art.Artifact.RequiredCompilerSupport)
            {
                if (!Sup.LibraryName.empty())
                {
                    RequiredSupportLibs.insert(Sup.LibraryName);
                }
            }
        }
        for (const auto& Sup : StubRes->RequiredCompilerSupport)
        {
            if (!Sup.LibraryName.empty())
            {
                RequiredSupportLibs.insert(Sup.LibraryName);
            }
        }
        if (!RequiredSupportLibs.empty())
        {
            const fs::path SupportLibDir = Sysroot.has_value() ? (Sysroot->TargetLibDir / "lib") : toNativePath(RuntimeLibPath).parent_path();
            for (const std::string& Kind : RequiredSupportLibs)
            {
                const std::string FileName = Request.Target.Target.os() == target::TargetOS::Windows ? (Kind + ".lib") : ("lib" + Kind + ".a");
                const fs::path SupPath = SupportLibDir / toNativePath(FileName);
                std::error_code ExistEc;
                if (!fs::exists(SupPath, ExistEc) || ExistEc)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, pathToUtf8(SupPath), "required compiler support library '" + Kind + "' not found in target sysroot"));
                }
                Cmd.CompilerSupportLibraries.push_back(pathToUtf8(SupPath));
                Delivery.addInput(pathToUtf8(SupPath));
            }
        }

        // Collect COFF NativeImports libraries and DLL CoffExports.
        std::unordered_set<std::string> ExistingNativeLibs(Cmd.NativeLibraries.begin(), Cmd.NativeLibraries.end());
        for (const auto& Art : PackageArtifacts)
        {
            for (const auto& Imp : Art.Artifact.NativeImports)
            {
                if (!Imp.LibraryName.empty() && ExistingNativeLibs.insert(Imp.LibraryName).second)
                {
                    Cmd.NativeLibraries.push_back(Imp.LibraryName);
                }
            }
        }
        if (Request.Kind == LinkOutputKind::DynamicLibrary && Request.Target.Target.os() == target::TargetOS::Windows)
        {
            std::map<std::string, bool> ExportMap;
            for (inkmeta::PackageMetadataStore* S : SortedStores)
            {
                auto Syms = S->readAllRuntimeSymbols();
                if (!Syms)
                {
                    return std::unexpected(metaErrorToDiagnostic(Syms.error()));
                }
                for (const auto& Sym : *Syms)
                {
                    if (Sym.FfiDirection == "Export")
                    {
                        ExportMap[Sym.MangledSymbolName] = (Sym.SymbolKind != "Function");
                    }
                }
            }
            for (const auto& [SymName, IsData] : ExportMap)
            {
                Cmd.CoffExports.push_back({SymName, IsData});
            }
        }

        // Compute independent debug symbol file path (PDB on Windows COFF, dSYM on Mach-O).
        std::optional<fs::path> FinalSymbolPath;
        if (Request.DebugInfo != codegen::DebugInfoLevel::None)
        {
            static std::atomic<std::uint64_t> SymGenCounter{1U};
            const std::uint64_t GenTag = SymGenCounter.fetch_add(1U, std::memory_order_relaxed);
            if (Request.Target.Target.os() == target::TargetOS::Windows)
            {
                const std::string PdbFileName = pathToUtf8(FinalOutputPath.filename()) + "." + std::to_string(currentPid()) + "_" + std::to_string(GenTag) + ".pdb";
                FinalSymbolPath = OutputParent / toNativePath(PdbFileName);
                Cmd.StagedSymbolPath = pathToUtf8(TempDir / toNativePath(PdbFileName));
                Cmd.FinalSymbolFileName = PdbFileName;
                Delivery.addOutput(pathToUtf8(*FinalSymbolPath));
            }
            else if (Request.Target.Target.os() == target::TargetOS::MacOS)
            {
                const std::string DsymName = pathToUtf8(FinalOutputPath.filename()) + "." + std::to_string(currentPid()) + "_" + std::to_string(GenTag) + ".dSYM";
                FinalSymbolPath = OutputParent / toNativePath(DsymName);
                Cmd.StagedSymbolPath = pathToUtf8(TempDir / toNativePath(DsymName));
                Cmd.FinalSymbolFileName = DsymName;
            }
        }

        Cmd.RescanGroups = analyzeNativeStaticLibraryRescan(Cmd);
        if (auto Valid = Delivery.validate(); !Valid)
        {
            return std::unexpected(std::move(Valid.error()));
        }

        // Step 8: Invoke native linker.
        if (Request.Cancel.isCancelled())
        {
            return ProgramLinkResult{LinkStatus::Cancelled, {}};
        }
        std::unique_ptr<NativeLinkerInvoker> OwnedInvoker;
        NativeLinkerInvoker* Invoker = CustomInvoker;
        if (Invoker == nullptr)
        {
            auto Created = DefaultLinkerInvokerFactory::create(Request.LinkerChoice, Toolchain);
            if (!Created)
            {
                return std::unexpected(std::move(Created.error()));
            }
            OwnedInvoker = std::move(*Created);
            Invoker = OwnedInvoker.get();
        }
        auto InvokeStatus = Invoker->invokeLink(Cmd, Request.Cancel);
        if (!InvokeStatus)
        {
            return std::unexpected(std::move(InvokeStatus.error()));
        }
        if (*InvokeStatus == LinkStatus::Cancelled || Request.Cancel.isCancelled())
        {
            return ProgramLinkResult{LinkStatus::Cancelled, {}};
        }

        // Step 9: Verify artifact integrity & debug identity match, then atomically deliver.
        std::error_code ExistEc;
        if (!fs::exists(StagedImage, ExistEc) || ExistEc)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "linker succeeded but produced no output image at '" + pathToUtf8(StagedImage) + "'"));
        }
        if (Request.Target.Target.os() == target::TargetOS::Windows && Request.DebugInfo != codegen::DebugInfoLevel::None && Cmd.StagedSymbolPath.has_value())
        {
            if (auto PdbOk = verifyPePdbDebugIdentityMatch(pathToUtf8(StagedImage), *Cmd.StagedSymbolPath); !PdbOk)
            {
                return std::unexpected(std::move(PdbOk.error()));
            }
        }
        if (Request.Cancel.isCancelled())
        {
            return ProgramLinkResult{LinkStatus::Cancelled, {}};
        }

        std::vector<std::string> Emitted;
        if (Request.EmitStartupPlanPath.has_value())
        {
            const fs::path Dst = toNativePath(*Request.EmitStartupPlanPath);
            if (Dst.has_parent_path())
            {
                fs::create_directories(Dst.parent_path(), DirEc);
            }
            if (!atomicReplaceFile(StagedStartupPlan, Dst))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, *Request.EmitStartupPlanPath, "failed delivering startup plan"));
            }
            Emitted.push_back(*Request.EmitStartupPlanPath);
        }
        if (Request.KeepInitStubPath.has_value())
        {
            const fs::path Dst = toNativePath(*Request.KeepInitStubPath);
            if (Dst.has_parent_path())
            {
                fs::create_directories(Dst.parent_path(), DirEc);
            }
            if (!atomicReplaceFile(StagedInitStub, Dst))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, *Request.KeepInitStubPath, "failed delivering init stub object"));
            }
            Emitted.push_back(*Request.KeepInitStubPath);
        }
        if (FinalSymbolPath.has_value() && Cmd.StagedSymbolPath.has_value())
        {
            if (!atomicReplaceFile(toNativePath(*Cmd.StagedSymbolPath), *FinalSymbolPath))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(*FinalSymbolPath), "failed delivering companion debug symbols"));
            }
            Emitted.push_back(pathToUtf8(*FinalSymbolPath));
        }
        // On Windows DLL, also deliver generated import library (.lib) next to the DLL if present.
        if (Request.Kind == LinkOutputKind::DynamicLibrary && Request.Target.Target.os() == target::TargetOS::Windows)
        {
            fs::path StagedImpLib = StagedImage;
            StagedImpLib.replace_extension(".lib");
            std::error_code LibEc;
            if (fs::exists(StagedImpLib, LibEc) && !LibEc)
            {
                fs::path FinalImpLib = FinalOutputPath;
                FinalImpLib.replace_extension(".lib");
                if (atomicReplaceFile(StagedImpLib, FinalImpLib))
                {
                    Emitted.push_back(pathToUtf8(FinalImpLib));
                }
            }
        }
        if (!atomicReplaceFile(StagedImage, FinalOutputPath))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Request.OutputPath, "failed delivering final linked output"));
        }
        Emitted.push_back(Request.OutputPath);
        return ProgramLinkResult{LinkStatus::Succeeded, std::move(Emitted)};
    }
} // namespace ink::toolchain::driver
