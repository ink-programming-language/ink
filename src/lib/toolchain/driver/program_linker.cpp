#include "ink/toolchain/cli/arguments.h"
#include "ink/toolchain/cli/lld_worker_protocol.h"
#include "ink/toolchain/cli/option_parser.h"
#include "ink/toolchain/driver/program_linker.h"
#include "artifact_writer.h"

#include "ink/codegen/aot_program_init_synthesizer.h"
#include "ink/core/config/config_manager.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/hex.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/subprocess.h"
#include "ink/core/support/symbol_format.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/inkmeta/program_link_verifier.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/toolchain/demangle/symbol_demangler.h"

#include <llvm/Object/Archive.h>
#include <llvm/Object/ArchiveWriter.h>
#include <llvm/Object/COFF.h>
#include <llvm/Object/MachO.h>
#include <llvm/Object/MachOUniversal.h>
#include <llvm/Object/ObjectFile.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/TargetParser/Triple.h>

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

namespace ink::toolchain::driver
{
    namespace
    {
        namespace fs = std::filesystem;

        using inkmeta::metaErrorToDiagnostic;

        std::string appendDemangledNotes(std::string Message)
        {
            std::string Notes;
            std::size_t Pos = 0U;
            std::unordered_set<std::string> Seen;
            while ((Pos = Message.find(core::symbol::Prefix, Pos)) != std::string::npos)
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

        SubprocessExecResult runSubprocessWithCancel(const std::string& ProgramPath, const std::vector<std::string>& Args, core::CancellationToken Cancel)
        {
            SubprocessExecResult Res;
            if (Cancel.isCancelled())
            {
                Res.Cancelled = true;
                return Res;
            }
            const auto ExePath = core::pathFromUtf8(ProgramPath);
            if (!ExePath)
            {
                Res.CombinedOutput = "invalid executable path '" + ProgramPath + "'";
                return Res;
            }
            core::SubprocessOptions Opts;
            Opts.Executable = *ExePath;
            Opts.Args = Args;
            Opts.ResolveInPath = ProgramPath.find_first_of("/\\") == std::string::npos;
            Opts.CaptureStdout = true;
            Opts.MergeStderrIntoStdout = true;
            Opts.NoWindow = true;
            Opts.Cancel = Cancel;
            auto Sub = core::runSubprocess(Opts);
            if (Sub.Cancelled)
            {
                Res.Cancelled = true;
                return Res;
            }
            if (Sub.SpawnFailed)
            {
                Res.CombinedOutput = Sub.ErrorMessage.empty() ? ("failed to spawn process '" + ProgramPath + "'") : std::move(Sub.ErrorMessage);
                return Res;
            }
            Res.Launched = true;
            Res.ExitCode = Sub.ExitCode;
            Res.CombinedOutput = std::move(Sub.Stdout);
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
            INK_TRY(cli::parsePath(OutputArchivePath, "archive output"));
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
                INK_TRY_ASSIGN(const auto ObjectPath, cli::parsePath(Art.AbsolutePath, "archive input"));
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
                        INK_TRY_ASSIGN(const auto MemberPath, cli::parsePath(BaseName, "archive member"));
                        const std::string Unique = Art.PackageName + "_r" + std::to_string(Art.RecordIndex) + "_m" + std::to_string(MemberIdx++) + "_" + pathToUtf8(MemberPath.filename());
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
                    const std::string Base = pathToUtf8(ObjectPath.filename());
                    const std::string Unique = Art.PackageName + "_r" + std::to_string(Art.RecordIndex) + "_" + Base;
                    INK_TRY(AddObjectBuffer(Unique, std::move(*BufOrErr)));
                }
            }

            for (std::size_t I = 0U; I < ExtraObjects.size(); ++I)
            {
                INK_TRY_ASSIGN(const auto ObjectPath, cli::parsePath(ExtraObjects[I], "archive input"));
                auto BufOrErr = llvm::MemoryBuffer::getFile(ExtraObjects[I]);
                if (!BufOrErr)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSourceReadFailed>({}, ExtraObjects[I], BufOrErr.getError().message()));
                }
                const std::string Base = pathToUtf8(ObjectPath.filename());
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
            const auto Direct = core::pathFromUtf8(Raw);
            INK_RETURN_IF(!Direct, std::nullopt);
            std::error_code Ec;
            if (fs::exists(*Direct, Ec) && !Ec && fs::is_regular_file(*Direct, Ec) && !Ec)
            {
                return *Direct;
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
                const auto Directory = core::pathFromUtf8(Dir);
                INK_RETURN_IF(!Directory, std::nullopt);
                for (const std::string& Name : Candidates)
                {
                    const auto Candidate = core::pathFromUtf8(Name);
                    INK_RETURN_IF(!Candidate, std::nullopt);
                    const fs::path Cand = *Directory / *Candidate;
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

        core::Diagnostic makeArchiveVerificationError(core::DiagnosticKind FailureKind, std::string_view ArchivePath, std::string Message)
        {
            switch (FailureKind)
            {
            case core::DiagnosticKind::DriverInvalidArgument:
                return core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, std::string(ArchivePath), std::move(Message));
            case core::DiagnosticKind::DriverLinkerInvocationFailed:
                return core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, std::move(Message));
            case core::DiagnosticKind::DriverSysrootNotFound:
            default:
                return core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, std::string(ArchivePath), std::move(Message));
            }
        }

        bool objectArchMatchesTarget(llvm::Triple::ArchType ObjArch, const target::TargetContext& Target) noexcept
        {
            switch (Target.arch())
            {
            case target::TargetArch::X86_64:
                return ObjArch == llvm::Triple::x86_64;
            case target::TargetArch::X86:
                return ObjArch == llvm::Triple::x86;
            case target::TargetArch::AArch64:
                return ObjArch == llvm::Triple::aarch64 || ObjArch == llvm::Triple::aarch64_be;
            case target::TargetArch::RiscV64:
                return ObjArch == llvm::Triple::riscv64;
            case target::TargetArch::RiscV32:
                return ObjArch == llvm::Triple::riscv32;
            default:
                return true;
            }
        }

        bool objectFormatMatchesTarget(const llvm::object::ObjectFile& Obj, const target::TargetContext& Target) noexcept
        {
            switch (Target.os())
            {
            case target::TargetOS::Windows:
                return Obj.isCOFF();
            case target::TargetOS::MacOS:
                return Obj.isMachO();
            case target::TargetOS::Linux:
            case target::TargetOS::None:
                return Obj.isELF();
            default:
                return true;
            }
        }

        void collectObjectDefinedSymbols(const llvm::object::ObjectFile& Obj, bool StripLeadingUnderscore, std::unordered_set<std::string>& DefinedSymbols)
        {
            for (const auto& Sym : Obj.symbols())
            {
                auto NameOrErr = Sym.getName();
                auto FlagsOrErr = Sym.getFlags();
                if (!NameOrErr || !FlagsOrErr)
                {
                    if (!NameOrErr)
                    {
                        llvm::consumeError(NameOrErr.takeError());
                    }
                    if (!FlagsOrErr)
                    {
                        llvm::consumeError(FlagsOrErr.takeError());
                    }
                    continue;
                }
                if ((*FlagsOrErr & llvm::object::BasicSymbolRef::SF_Undefined) != 0U)
                {
                    continue;
                }
                if ((*FlagsOrErr & llvm::object::BasicSymbolRef::SF_Global) == 0U && (*FlagsOrErr & llvm::object::BasicSymbolRef::SF_Weak) == 0U)
                {
                    continue;
                }
                std::string SymName = NameOrErr->str();
                DefinedSymbols.insert(SymName);
                if (StripLeadingUnderscore && SymName.size() > 1U && SymName.front() == '_')
                {
                    DefinedSymbols.insert(SymName.substr(1U));
                }
            }
        }

        std::expected<std::map<std::string, std::array<std::uint8_t, 16>>, core::Diagnostic> readMachOUuidsByArch(std::string_view BinaryPath, std::string_view RoleLabel)
        {
            auto BufOrErr = llvm::MemoryBuffer::getFile(BinaryPath);
            if (!BufOrErr)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "unable to read " + std::string(RoleLabel) + " '" + std::string(BinaryPath) + "': " + BufOrErr.getError().message()));
            }
            const llvm::MemoryBufferRef Ref = (*BufOrErr)->getMemBufferRef();
            const llvm::StringRef Raw = Ref.getBuffer();
            const bool IsUniversalMachO = Raw.size() >= 4U && ((static_cast<unsigned char>(Raw[0]) == 0xCAU && static_cast<unsigned char>(Raw[1]) == 0xFEU && static_cast<unsigned char>(Raw[2]) == 0xBAU && (static_cast<unsigned char>(Raw[3]) == 0xBEU || static_cast<unsigned char>(Raw[3]) == 0xBFU)) || ((static_cast<unsigned char>(Raw[0]) == 0xBEU || static_cast<unsigned char>(Raw[0]) == 0xBFU) && static_cast<unsigned char>(Raw[1]) == 0xBAU && static_cast<unsigned char>(Raw[2]) == 0xFEU && static_cast<unsigned char>(Raw[3]) == 0xCAU));
            std::map<std::string, std::array<std::uint8_t, 16>> Uuids;

            const auto ExtractFromMachO = [&](const llvm::object::MachOObjectFile& MachO, std::string ArchKey) -> std::expected<void, core::Diagnostic>
            {
                const llvm::ArrayRef<std::uint8_t> RawUuid = MachO.getUuid();
                if (RawUuid.size() != 16U)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, std::string(RoleLabel) + " '" + std::string(BinaryPath) + "' (arch " + ArchKey + ") is missing a valid 16-byte LC_UUID load command"));
                }
                std::array<std::uint8_t, 16> Copy{};
                std::copy_n(RawUuid.begin(), 16U, Copy.begin());
                Uuids.emplace(std::move(ArchKey), Copy);
                return {};
            };

            if (IsUniversalMachO)
            {
                auto FatOrErr = llvm::object::MachOUniversalBinary::create(Ref);
                if (!FatOrErr)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "unable to parse universal Mach-O " + std::string(RoleLabel) + ": " + llvm::toString(FatOrErr.takeError())));
                }
                for (const auto& Slice : (*FatOrErr)->objects())
                {
                    auto ObjOrErr = Slice.getAsObjectFile();
                    if (!ObjOrErr)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "unable to parse universal Mach-O slice in " + std::string(RoleLabel) + ": " + llvm::toString(ObjOrErr.takeError())));
                    }
                    std::string ArchKey = Slice.getArchFlagName();
                    if (ArchKey.empty())
                    {
                        ArchKey = Slice.getTriple().getArchName().str();
                    }
                    INK_TRY(ExtractFromMachO(**ObjOrErr, std::move(ArchKey)));
                }
            }
            else
            {
                auto ObjOrErr = llvm::object::ObjectFile::createMachOObjectFile(Ref);
                if (!ObjOrErr)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "unable to parse Mach-O " + std::string(RoleLabel) + " '" + std::string(BinaryPath) + "': " + llvm::toString(ObjOrErr.takeError())));
                }
                std::string ArchKey = (*ObjOrErr)->getArchTriple().getArchName().str();
                if (ArchKey.empty())
                {
                    ArchKey = "single";
                }
                INK_TRY(ExtractFromMachO(**ObjOrErr, std::move(ArchKey)));
            }

            if (Uuids.empty())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, std::string(RoleLabel) + " '" + std::string(BinaryPath) + "' contained no Mach-O architecture slices"));
            }
            return Uuids;
        }

        struct BackwardArchiveRef
        {
                std::string ConsumerArchive;
                std::string UnresolvedSymbol;
                std::string ProviderArchive;
        };

        struct RescanAnalysisResult
        {
                std::vector<std::vector<std::size_t>> Groups;
                std::vector<BackwardArchiveRef> BackwardRefs;
        };

        RescanAnalysisResult analyzeNativeStaticLibraryRescanDetailed(const NativeLinkCommand& Command)
        {
            RescanAnalysisResult Result;
            if (Command.NativeLibraries.size() < 2U)
            {
                return Result;
            }
            struct ArchiveInfo
            {
                    bool IsUserStatic = false;
                    std::unordered_set<std::string> DefinedSymbols;
                    std::unordered_map<std::string, std::unordered_set<std::string>> MemberUndefined;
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
                    Result.BackwardRefs.push_back({Command.NativeLibraries[LastConsumer], Sym, Command.NativeLibraries[*FirstProvider]});
                }
            }
            if (Ranges.empty())
            {
                return Result;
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
                    Result.Groups.push_back(std::move(Group));
                }
            }
            return Result;
        }

        std::string formatBackwardArchiveNotes(std::span<const BackwardArchiveRef> Refs)
        {
            if (Refs.empty())
            {
                return {};
            }
            std::ostringstream Out;
            std::set<std::string> Seen;
            for (const BackwardArchiveRef& Ref : Refs)
            {
                const std::string Line = "archive '" + Ref.ConsumerArchive + "' references symbol '" + Ref.UnresolvedSymbol + "' defined earlier in '" + Ref.ProviderArchive + "'; repeat '-l " + Ref.ProviderArchive + "' after '" + Ref.ConsumerArchive + "'";
                if (Seen.insert(Line).second)
                {
                    Out << "\n  note: " << Line;
                }
            }
            return std::move(Out).str();
        }

        std::expected<void, core::Diagnostic> validatePreparedToolchain(const ResolvedNativeToolchain& Prepared, const ProgramLinkRequest& Request, NativeToolchainUse ExpectedUse)
        {
            if (Prepared.Target.NormalizedTriple != Request.Target.NormalizedTriple)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "PreparedToolchain", "prepared toolchain target '" + Prepared.Target.NormalizedTriple + "' does not match requested target '" + Request.Target.NormalizedTriple + "'"));
            }
            if (Prepared.Use != ExpectedUse)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "PreparedToolchain", "prepared toolchain use does not match requested link output kind"));
            }
            if (Prepared.Linker.empty())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverNativeToolchainUnavailable>({}, Request.Target.NormalizedTriple, "prepared toolchain has no linker executable"));
            }
            if (Request.LinkerChoice == "lld")
            {
                if (Prepared.LinkerFlavor == "cc")
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "PreparedToolchain", "prepared toolchain uses cc driver flavor, incompatible with --linker=lld"));
                }
            }
            else if (!Request.LinkerChoice.empty() && Request.LinkerChoice != "system")
            {
                if (Prepared.Linker != Request.LinkerChoice)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "PreparedToolchain", "prepared toolchain linker '" + Prepared.Linker + "' does not match requested --linker='" + Request.LinkerChoice + "'"));
                }
            }
            return {};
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
                    const auto Res = runSubprocessWithCancel(Command.Toolchain.Linker, *Args, Cancel);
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
                    INK_TRY_ASSIGN(const auto TempDir, cli::parsePath(Command.TempDir, "linker temporary directory"));
                    const fs::path ResultFile = TempDir / "lld_worker_result.bin";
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

                    const auto Res = runSubprocessWithCancel(Command.Toolchain.Linker, WorkerArgs, Cancel);
                    if (Res.Cancelled)
                    {
                        return LinkStatus::Cancelled;
                    }
                    if (!Res.Launched)
                    {
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerNotFound>({}, Command.Toolchain.Linker, Res.CombinedOutput));
                    }

                    // Strict framing check: MUST receive complete {u32 retCode, u8 canRunAgain, u32 diagLen, diagBytes} AND exitCode == 0 AND retCode == 0 AND canRunAgain == 1.
                    const auto RawRes = core::readFileBytes(ResultFile);
                    const auto Decoded = RawRes ? cli::decodeLldWorkerResult(*RawRes) : std::nullopt;
                    if (!Decoded)
                    {
                        std::string Detail = !RawRes ? ("ink-lld-worker exited abnormally (code " + std::to_string(Res.ExitCode) + ") with missing result payload") : "ink-lld-worker returned a truncated or malformed result payload";
                        if (!Res.CombinedOutput.empty())
                        {
                            Detail += ": " + Res.CombinedOutput;
                        }
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, static_cast<std::int64_t>(Res.ExitCode == 0 ? 1 : Res.ExitCode), appendDemangledNotes(std::move(Detail))));
                    }
                    if (Res.ExitCode != 0 || Decoded->ReturnCode != 0U || !Decoded->CanRunAgain)
                    {
                        std::string Msg = Decoded->Diagnostics.empty() ? Res.CombinedOutput : Decoded->Diagnostics;
                        if (!Decoded->CanRunAgain)
                        {
                            Msg = "ink-lld-worker reported non-reentrant state (canRunAgain=false)" + (Msg.empty() ? "" : ": " + Msg);
                        }
                        return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, static_cast<std::int64_t>(Decoded->ReturnCode != 0U ? Decoded->ReturnCode : (Res.ExitCode != 0 ? Res.ExitCode : 1)), appendDemangledNotes(std::move(Msg))));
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
        return analyzeNativeStaticLibraryRescanDetailed(Command).Groups;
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
                    INK_TRY_ASSIGN(const auto TempDir, cli::parsePath(Command.TempDir, "linker temporary directory"));
                    const fs::path DefPath = TempDir / "ink_exports.def";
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

        // Emit NativeLibraries respecting RescanGroups without sweeping intervening non-static libraries.
        const auto EmitNativeLibArg = [&](const std::string& Lib)
        {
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
        };

        std::unordered_map<std::size_t, std::size_t> ContiguousGroupStartToEnd;
        std::unordered_map<std::size_t, std::vector<std::size_t>> NonContiguousRepeatsAfter;
        for (const auto& G : Command.RescanGroups)
        {
            if (G.size() < 2U)
            {
                continue;
            }
            const bool IsContiguous = (G.back() - G.front() + 1U == G.size());
            if (!IsDarwin && IsContiguous)
            {
                ContiguousGroupStartToEnd[G.front()] = G.back();
            }
            else if (!IsDarwin)
            {
                // Preserve original positions of intervening non-static libraries by repeating only the group's static archives in a trailing group.
                auto& Dest = NonContiguousRepeatsAfter[G.back()];
                for (const std::size_t MemberIdx : G)
                {
                    if (MemberIdx < Command.NativeLibraries.size())
                    {
                        Dest.push_back(MemberIdx);
                    }
                }
            }
        }
        for (std::size_t I = 0U; I < Command.NativeLibraries.size(); ++I)
        {
            const bool StartsGroup = (!IsDarwin && ContiguousGroupStartToEnd.contains(I));
            if (StartsGroup)
            {
                AddLinkerFlag("--start-group");
            }
            EmitNativeLibArg(Command.NativeLibraries[I]);
            for (const auto& [Start, End] : ContiguousGroupStartToEnd)
            {
                if (!IsDarwin && End == I)
                {
                    AddLinkerFlag("--end-group");
                }
            }
            if (const auto RepeatIt = NonContiguousRepeatsAfter.find(I); RepeatIt != NonContiguousRepeatsAfter.end() && RepeatIt->second.size() >= 2U)
            {
                AddLinkerFlag("--start-group");
                for (const std::size_t MemberIdx : RepeatIt->second)
                {
                    EmitNativeLibArg(Command.NativeLibraries[MemberIdx]);
                }
                AddLinkerFlag("--end-group");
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
        INK_TRY(cli::parsePath(PeImagePath, "PE image"));
        INK_TRY_ASSIGN(const auto PdbFile, cli::parsePath(PdbPath, "PDB"));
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
        const auto PdbBytesRes = core::readFileBytes(PdbFile);
        if (!PdbBytesRes || PdbBytesRes->size() < 64U)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "companion PDB file missing or truncated: " + std::string(PdbPath)));
        }
        const auto& PdbBytes = *PdbBytesRes;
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

    std::expected<void, core::Diagnostic> verifyMachODsymUuidMatch(std::string_view MachOImagePath, std::string_view DsymBundlePath)
    {
        INK_TRY_ASSIGN(const auto ImagePath, cli::parsePath(MachOImagePath, "Mach-O image"));
        INK_TRY_ASSIGN(const auto BundlePath, cli::parsePath(DsymBundlePath, "dSYM bundle"));
        INK_TRY_ASSIGN(const auto ImageUuids, readMachOUuidsByArch(MachOImagePath, "Mach-O image"));

        const fs::path DwarfDir = BundlePath / "Contents" / "Resources" / "DWARF";
        fs::path DwarfBinary = DwarfDir / ImagePath.filename();
        std::error_code Ec;
        if (!fs::is_regular_file(DwarfBinary, Ec) || Ec)
        {
            Ec.clear();
            std::vector<fs::path> Candidates;
            if (fs::is_directory(DwarfDir, Ec) && !Ec)
            {
                for (const auto& Entry : fs::directory_iterator(DwarfDir, Ec))
                {
                    if (!Ec && Entry.is_regular_file(Ec))
                    {
                        Candidates.push_back(Entry.path());
                    }
                }
            }
            if (Candidates.size() != 1U)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "companion dSYM DWARF binary missing under '" + pathToUtf8(DwarfDir) + "'"));
            }
            DwarfBinary = std::move(Candidates.front());
        }

        INK_TRY_ASSIGN(const auto DsymUuids, readMachOUuidsByArch(pathToUtf8(DwarfBinary), "dSYM DWARF binary"));
        if (ImageUuids != DsymUuids)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "Mach-O LC_UUID mismatch between image '" + std::string(MachOImagePath) + "' and dSYM bundle '" + std::string(DsymBundlePath) + "'"));
        }
        return {};
    }

    std::expected<void, core::Diagnostic> verifyStaticArchiveForTarget(std::string_view ArchivePath, const target::TargetContext& Target, std::span<const std::string> RequiredSymbols, bool RequireSymtab, core::DiagnosticKind FailureKind)
    {
        auto BufOrErr = llvm::MemoryBuffer::getFile(ArchivePath);
        if (!BufOrErr)
        {
            return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "unable to read archive '" + std::string(ArchivePath) + "': " + BufOrErr.getError().message()));
        }
        const llvm::MemoryBufferRef Ref = (*BufOrErr)->getMemBufferRef();
        const bool IsArchive = Ref.getBuffer().starts_with("!<arch>\n") || Ref.getBuffer().starts_with("!<thin>\n");
        const bool ExpectLittleEndian = (Target.byteOrder() == target::ByteOrder::LittleEndian);
        const bool StripLeadingUnderscore = (Target.os() == target::TargetOS::MacOS || (Target.os() == target::TargetOS::Windows && Target.arch() == target::TargetArch::X86));
        std::unordered_set<std::string> DefinedSymbols;

        const auto VerifyObject = [&](const llvm::object::ObjectFile& Obj, std::string_view MemberLabel) -> std::expected<void, core::Diagnostic>
        {
            if (!objectFormatMatchesTarget(Obj, Target))
            {
                return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "archive member '" + std::string(MemberLabel) + "' object format '" + Obj.getFileFormatName().str() + "' does not match target '" + Target.formatTriple() + "'"));
            }
            if (!objectArchMatchesTarget(Obj.getArch(), Target))
            {
                return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "archive member '" + std::string(MemberLabel) + "' architecture '" + std::string(llvm::Triple::getArchTypeName(Obj.getArch())) + "' does not match target '" + Target.formatTriple() + "'"));
            }
            if (Obj.isLittleEndian() != ExpectLittleEndian)
            {
                return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "archive member '" + std::string(MemberLabel) + "' endianness does not match target '" + Target.formatTriple() + "'"));
            }
            collectObjectDefinedSymbols(Obj, StripLeadingUnderscore, DefinedSymbols);
            return {};
        };

        if (IsArchive)
        {
            auto ArOrErr = llvm::object::Archive::create(Ref);
            if (!ArOrErr)
            {
                return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "invalid static archive '" + std::string(ArchivePath) + "': " + llvm::toString(ArOrErr.takeError())));
            }
            if (RequireSymtab && !(*ArOrErr)->isEmpty() && !(*ArOrErr)->hasSymbolTable())
            {
                return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "static archive '" + std::string(ArchivePath) + "' is missing its symbol table index"));
            }
            llvm::Error ChildErr = llvm::Error::success();
            std::size_t ObjectMembers = 0U;
            for (const auto& Child : (*ArOrErr)->children(ChildErr))
            {
                auto NameOrErr = Child.getName();
                std::string MemberName = NameOrErr ? NameOrErr->str() : "<member>";
                if (!NameOrErr)
                {
                    llvm::consumeError(NameOrErr.takeError());
                }
                auto ChildBufOrErr = Child.getMemoryBufferRef();
                if (!ChildBufOrErr)
                {
                    return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "failed reading member '" + MemberName + "' in archive '" + std::string(ArchivePath) + "': " + llvm::toString(ChildBufOrErr.takeError())));
                }
                auto ObjOrErr = llvm::object::ObjectFile::createObjectFile(*ChildBufOrErr);
                if (!ObjOrErr)
                {
                    llvm::consumeError(ObjOrErr.takeError());
                    continue;
                }
                ++ObjectMembers;
                INK_TRY(VerifyObject(**ObjOrErr, MemberName));
            }
            if (ChildErr)
            {
                return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "failed iterating static archive '" + std::string(ArchivePath) + "': " + llvm::toString(std::move(ChildErr))));
            }
            if (RequireSymtab && ObjectMembers == 0U)
            {
                return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "static archive '" + std::string(ArchivePath) + "' contains no valid target object members"));
            }
        }
        else
        {
            auto ObjOrErr = llvm::object::ObjectFile::createObjectFile(Ref);
            if (!ObjOrErr)
            {
                return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "file '" + std::string(ArchivePath) + "' is neither a valid static archive nor an object file: " + llvm::toString(ObjOrErr.takeError())));
            }
            INK_TRY(VerifyObject(**ObjOrErr, ArchivePath));
        }

        for (const std::string& Required : RequiredSymbols)
        {
            if (Required.empty())
            {
                continue;
            }
            if (!DefinedSymbols.contains(Required) && !(StripLeadingUnderscore && DefinedSymbols.contains("_" + Required)))
            {
                return std::unexpected(makeArchiveVerificationError(FailureKind, ArchivePath, "required compiler support symbol '" + Required + "' is not defined in '" + std::string(ArchivePath) + "'"));
            }
        }
        return {};
    }

    ProgramLinker::ProgramLinker(core::DiagnosticEngine& Diagnostics)
        : Diagnostics(Diagnostics)
    {
    }

    namespace
    {
        cli::OptionParser buildProgramLinkerParser(ProgramLinkRequest& Req, TargetSpecInput& TargetIn, cli::CommonOptions& Common)
        {
            static constexpr cli::Choice<LinkOutputKind> LinkKinds[] = {
                {"exe", LinkOutputKind::Executable},
                {"dylib", LinkOutputKind::DynamicLibrary},
                {"staticlib", LinkOutputKind::StaticLibrary},
            };

            cli::OptionParser Parser("Usage: ink-link [OPTIONS] --meta <PKG>=<PATH.inkmeta>... [-o <OUTPUT>]");
            cli::registerCommonOptions(Parser, Common);
            Parser.flag("--verify-only", Req.VerifyOnly, "Verify closure and startup plan only");
            Parser.optionalBoolFlag("--strip", "[true|false]", Req.StripSymbols, "Strip symbols from final image");
            Parser.flag("--no-strip", [&Req]() -> std::expected<void, core::Diagnostic>
                        {
                            Req.StripSymbols = false;
                            return {};
                        },
                        "Preserve symbols in final image");
            Parser.flag("--gc-sections", Req.GcSections, "Enable dead section elimination");
            Parser.flag("--no-gc-sections", [&Req]() -> std::expected<void, core::Diagnostic>
                        {
                            Req.GcSections = false;
                            return {};
                        },
                        "Disable dead section elimination");
            Parser.value("--meta", "<PKG=PATH.inkmeta>", [&Req](std::string_view Val) -> std::expected<void, core::Diagnostic>
                         {
                             INK_TRY_ASSIGN(auto Kv, cli::splitKeyValue(Val, "--meta", "PKG=PATH.inkmeta"));
                             Req.ParticipatingPackages.push_back({std::move(Kv.first), std::move(Kv.second)});
                             return {};
                         },
                         "Package metadata in closure (repeatable)");
            Parser.choice("--kind", "<exe|dylib|staticlib>", LinkKinds, Req.Kind, "Output kind (default: exe)");
            Parser.string("-o,--output", "<PATH>", Req.OutputPath, "Output artifact path");
            Parser.optionalString("--runtime-lib", "<PATH>", Req.ExplicitRuntimeLibPath, "Explicit ink_runtime static library path");
            Parser.string("--sysroot", "<DIR>", Req.ExplicitSysroot, "Target sysroot root directory");
            Parser.optionalString("--native-toolchain", "<PATH>", Req.NativeToolchainPath, "Explicit native toolchain configuration");
            Parser.string("--linker", "<lld|system|PATH>", Req.LinkerChoice, "Native linker selection (default: lld)");
            Parser.repeatableString("--object", "<FILE>", Req.ExtraObjectFiles, "Additional native object file");
            Parser.repeatableString("-L", "<DIR>", Req.NativeSearchDirs, "Native library search directory", true);
            Parser.repeatableString("-l", "<LIB>", Req.NativeLibraries, "Native library", true);
            Parser.repeatableString("--link-arg", "<ARG>", Req.ExtraLinkerArgs, "Pass raw argument to native linker");
            Parser.value("-Wl,", "<ARG,...>", [&Req](std::string_view Rest) -> std::expected<void, core::Diagnostic>
                         {
                             while (!Rest.empty())
                             {
                                 const std::size_t Comma = Rest.find(',');
                                 if (Comma == std::string_view::npos)
                                 {
                                     Req.ExtraLinkerArgs.emplace_back(Rest);
                                     break;
                                 }
                                 Req.ExtraLinkerArgs.emplace_back(Rest.substr(0U, Comma));
                                 Rest.remove_prefix(Comma + 1U);
                             }
                             return {};
                         },
                         "Pass comma-separated arguments to native linker", true);
            Parser.optionalString("--keep-init-stub", "<PATH>", Req.KeepInitStubPath, "Preserve synthesized startup stub object");
            Parser.optionalString("--emit-startup-plan", "<PATH>", Req.EmitStartupPlanPath, "Write three-phase ProgramStartupPlan");
            registerTargetSpecOptions(Parser, TargetIn, true);
            registerCodegenOptions(Parser, CodegenOptionTargets{&Req.OptLevel, &Req.DebugInfo, &Req.RelocModel, &Req.CodeModel, true});
            return Parser;
        }

        std::expected<void, core::Diagnostic> validateProgramLinkRequest(const ProgramLinkRequest& Request, bool RequireParticipatingPackages)
        {
            if (RequireParticipatingPackages && Request.ParticipatingPackages.empty())
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, "ink-link", "at least one --meta <PKG>=<PATH.inkmeta> input is required"));
            }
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
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverMissingInput>({}, "ink-link", "missing required -o <OUTPUT> path"));
            }
            return checkPassthroughFlagConflicts(Request);
        }
    } // namespace

    std::string staticArchiveFileName(const target::TargetContext& Target, std::string_view BaseName)
    {
        const bool UseMsvcLib = Target.os() == target::TargetOS::Windows && Target.abiEnvironment() != "gnu";
        if (UseMsvcLib)
        {
            if (BaseName.ends_with(".lib"))
            {
                return std::string(BaseName);
            }
            return std::string(BaseName) + ".lib";
        }
        if (BaseName.ends_with(".a"))
        {
            return std::string(BaseName);
        }
        if (BaseName.starts_with("lib"))
        {
            return std::string(BaseName) + ".a";
        }
        return "lib" + std::string(BaseName) + ".a";
    }

    std::string ProgramLinker::buildHelpText()
    {
        ProgramLinkRequest Dummy;
        TargetSpecInput DummyTarget;
        cli::CommonOptions Common;
        return buildProgramLinkerParser(Dummy, DummyTarget, Common).helpText();
    }

    std::expected<ProgramLinkRequest, core::Diagnostic> ProgramLinker::parseArguments(std::span<const std::string_view> Args, std::optional<std::filesystem::path> ExecutablePath, core::DiagnosticOutputStyle* ParsedStyle, core::ColorPolicy* ParsedColor)
    {
        cli::CommonOptions Common;
        static constexpr std::string_view SkipFlags[] = {"--link-arg"};
        cli::prescanDiagnosticFormat(Args, Common.ErrorStyle, Common.Color, SkipFlags);
        if (ParsedStyle)
        {
            *ParsedStyle = Common.ErrorStyle;
        }
        if (ParsedColor)
        {
            *ParsedColor = Common.Color;
        }

        ProgramLinkRequest Req;
        Req.ExecutablePath = std::move(ExecutablePath);
        TargetSpecInput TargetIn;
        cli::OptionParser Parser = buildProgramLinkerParser(Req, TargetIn, Common);

        const auto TakesSeparateValue = [&Parser](std::string_view Arg) -> bool
        {
            return Parser.takesSeparateValue(Arg);
        };
        auto Expanded = ResponseFileExpander::expand(Args, TakesSeparateValue);
        if (!Expanded)
        {
            return std::unexpected(std::move(Expanded.error()));
        }

        auto ParseRes = Parser.parse(*Expanded, cli::OptionParseOptions{.CaptureDoubleDashTail = false});
        if (ParsedStyle)
        {
            *ParsedStyle = Common.ErrorStyle;
        }
        if (ParsedColor)
        {
            *ParsedColor = Common.Color;
        }
        if (!ParseRes)
        {
            return std::unexpected(std::move(ParseRes.error()));
        }
        if (!ParseRes->Positionals.empty())
        {
            return std::unexpected(cli::invalidOption(ParseRes->Positionals.front(), "unexpected positional argument"));
        }

        if (auto Valid = Common.validate(); !Valid)
        {
            return std::unexpected(std::move(Valid.error()));
        }
        Req.Verbose = Common.Verbose;
        Req.LogFile = Common.LogFile;
        if (Common.ShowHelp || Common.ShowVersion)
        {
            Req.ShowHelp = Common.ShowHelp;
            Req.ShowVersion = Common.ShowVersion;
            return Req;
        }
        INK_TRY(validateProgramLinkRequest(Req, true));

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

        INK_TRY(validateProgramLinkRequest(Request, false));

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
            auto Scheduled = inkmeta::ProgramLinkVerifier::scheduleProgramStartup(SortedStores);
            if (!Scheduled)
            {
                if (const auto* ME = std::get_if<inkmeta::MetaError>(&Scheduled.error()))
                {
                    return std::unexpected(metaErrorToDiagnostic(*ME));
                }
                return std::unexpected(std::move(std::get<core::Diagnostic>(Scheduled.error())));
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
            INK_TRY_ASSIGN(const auto MetadataPath, cli::parsePath(S->artifactPath(), "metadata"));
            const fs::path MetaParent = MetadataPath.parent_path();
            const auto& Comps = S->companionArtifacts();
            for (std::uint32_t Idx = 0U; Idx < static_cast<std::uint32_t>(Comps.size()); ++Idx)
            {
                INK_TRY_ASSIGN(const auto RelativePath, cli::parsePath(Comps[Idx].RelativePath, "companion artifact"));
                const fs::path Resolved = MetaParent / RelativePath;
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
        INK_TRY_ASSIGN(const auto FinalOutputPath, cli::parsePath(Request.OutputPath, "-o"));
        const fs::path OutputParent = FinalOutputPath.has_parent_path() ? FinalOutputPath.parent_path() : fs::path(".");
        std::error_code DirEc;
        fs::create_directories(OutputParent, DirEc);
        if (DirEc)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Request.OutputPath, DirEc.message()));
        }
        const auto TempDir = reserveArtifactDirectory(OutputParent);
        if (TempDir.empty())
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Request.OutputPath, "could not reserve temporary link directory"));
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
            const PendingArtifact Archive[] = {{StagedArchive, FinalOutputPath}};
            if (auto Delivered = publishArtifacts(Archive); !Delivered)
            {
                return std::unexpected(std::move(Delivered.error()));
            }
            return ProgramLinkResult{LinkStatus::Succeeded, {Request.OutputPath}};
        }

        // Step 5 (Executable / DynamicLibrary): resolve native toolchain & runtime static library.
        const NativeToolchainUse Use = (Request.Kind == LinkOutputKind::DynamicLibrary) ? NativeToolchainUse::LinkDynamicLibrary : NativeToolchainUse::LinkExecutable;
        ResolvedNativeToolchain Toolchain;
        if (Request.PreparedToolchain.has_value())
        {
            INK_TRY(validatePreparedToolchain(*Request.PreparedToolchain, Request, Use));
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
        fs::path NativeRuntimePath;
        if (Request.ExplicitRuntimeLibPath.has_value() && !Request.ExplicitRuntimeLibPath->empty())
        {
            INK_TRY_ASSIGN(NativeRuntimePath, cli::parsePath(*Request.ExplicitRuntimeLibPath, "--runtime-lib"));
            std::error_code ExistEc;
            if (!fs::exists(NativeRuntimePath, ExistEc) || ExistEc)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, *Request.ExplicitRuntimeLibPath, "explicit --runtime-lib file does not exist"));
            }
        }
        else
        {
            if (!Sysroot.has_value())
            {
                SysrootLocateOptions LocOpts;
                if (!Request.ExplicitSysroot.empty())
                {
                    INK_TRY_ASSIGN(LocOpts.ExplicitSysroot, cli::parsePath(Request.ExplicitSysroot, "--sysroot"));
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
            NativeRuntimePath = *Sysroot->RuntimeStaticLibPath;
        }
        INK_TRY_ASSIGN(const auto RuntimeLibPath, cli::formatPath(NativeRuntimePath, "--runtime-lib"));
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

        // Collect CompilerSupportLibraries and required helper symbols from companion artifacts + init stub.
        std::map<std::string, std::set<std::string>> RequiredSupportSymbols;
        for (const auto& Art : PackageArtifacts)
        {
            for (const auto& Sup : Art.Artifact.RequiredCompilerSupport)
            {
                if (!Sup.LibraryName.empty())
                {
                    auto& Syms = RequiredSupportSymbols[Sup.LibraryName];
                    if (!Sup.HelperName.empty())
                    {
                        Syms.insert(Sup.HelperName);
                    }
                }
            }
        }
        for (const auto& Sup : StubRes->RequiredCompilerSupport)
        {
            if (!Sup.LibraryName.empty())
            {
                auto& Syms = RequiredSupportSymbols[Sup.LibraryName];
                if (!Sup.HelperName.empty())
                {
                    Syms.insert(Sup.HelperName);
                }
            }
        }
        if (!RequiredSupportSymbols.empty())
        {
            if (!Sysroot.has_value())
            {
                SysrootLocateOptions LocOpts;
                if (!Request.ExplicitSysroot.empty())
                {
                    INK_TRY_ASSIGN(LocOpts.ExplicitSysroot, cli::parsePath(Request.ExplicitSysroot, "--sysroot"));
                }
                LocOpts.EnvInkSysroot = readSysrootEnvironment();
                LocOpts.ExecutablePath = Request.ExecutablePath;
                LocOpts.NormalizedTriple = Request.Target.NormalizedTriple;
                LocOpts.RequireRuntimeLib = false;
                auto Located = SysrootLocator::locate(LocOpts);
                if (Located)
                {
                    Sysroot = std::move(*Located);
                }
            }
            const fs::path SupportLibDir = Sysroot.has_value() ? (Sysroot->TargetLibDir / "lib") : NativeRuntimePath.parent_path();
            for (const auto& [Kind, RequiredSyms] : RequiredSupportSymbols)
            {
                fs::path SupPath;
                if (Sysroot.has_value())
                {
                    if (const auto Found = Sysroot->findSupportLib(Kind); Found.has_value())
                    {
                        SupPath = *Found;
                    }
                }
                if (SupPath.empty())
                {
                    const std::string FileName = Request.Target.Target.os() == target::TargetOS::Windows ? (Kind + ".lib") : ("lib" + Kind + ".a");
                    INK_TRY_ASSIGN(const auto SupportLibrary, cli::parsePath(FileName, "compiler support library"));
                    SupPath = SupportLibDir / SupportLibrary;
                }
                std::error_code ExistEc;
                if (!fs::exists(SupPath, ExistEc) || ExistEc)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverSysrootNotFound>({}, pathToUtf8(SupPath), "required compiler support library '" + Kind + "' not found in target sysroot"));
                }
                const std::vector<std::string> SymbolList(RequiredSyms.begin(), RequiredSyms.end());
                INK_TRY(verifyStaticArchiveForTarget(pathToUtf8(SupPath), Request.Target.Target, SymbolList, false, core::DiagnosticKind::DriverSysrootNotFound));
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
                    if (Sym.FfiDirection == inkmeta::RuntimeFfiDirection::Export)
                    {
                        ExportMap[Sym.MangledSymbolName] = (Sym.SymbolKind != inkmeta::RuntimeSymbolKind::Function);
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
        std::optional<fs::path> StagedSymbol;
        const auto TargetOS = Request.Target.Target.os();
        if (Request.DebugInfo != codegen::DebugInfoLevel::None && (TargetOS == target::TargetOS::Windows || TargetOS == target::TargetOS::MacOS))
        {
            static std::atomic<std::uint64_t> SymGenCounter{1U};
            const std::uint64_t GenTag = SymGenCounter.fetch_add(1U, std::memory_order_relaxed);
            auto SymbolFileName = FinalOutputPath.filename();
            SymbolFileName += "." + std::to_string(core::currentProcessId()) + "_" + std::to_string(GenTag) + (TargetOS == target::TargetOS::Windows ? ".pdb" : ".dSYM");
            FinalSymbolPath = OutputParent / SymbolFileName;
            StagedSymbol = TempDir / SymbolFileName;
            Cmd.StagedSymbolPath = pathToUtf8(*StagedSymbol);
            Cmd.FinalSymbolFileName = pathToUtf8(SymbolFileName);
            Delivery.addOutput(pathToUtf8(*FinalSymbolPath));
        }
        const RescanAnalysisResult RescanAnalysis = analyzeNativeStaticLibraryRescanDetailed(Cmd);
        Cmd.RescanGroups = RescanAnalysis.Groups;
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
            core::Diagnostic LinkErr = std::move(InvokeStatus.error());
            const bool LacksElfRescan = (TargetOS == target::TargetOS::MacOS || TargetOS == target::TargetOS::Windows);
            if (LacksElfRescan && !RescanAnalysis.BackwardRefs.empty() && LinkErr.Kind == core::DiagnosticKind::DriverLinkerInvocationFailed && LinkErr.Arguments.size() >= 2U)
            {
                if (auto* Desc = std::get_if<std::string>(&LinkErr.Arguments[1U].Value); Desc != nullptr)
                {
                    *Desc += formatBackwardArchiveNotes(RescanAnalysis.BackwardRefs);
                }
            }
            return std::unexpected(std::move(LinkErr));
        }
        if (*InvokeStatus == LinkStatus::Cancelled || Request.Cancel.isCancelled())
        {
            return ProgramLinkResult{LinkStatus::Cancelled, {}};
        }

        // On Mach-O with debug info enabled, run dsymutil while object leases are still alive (unified for both LldWorkerInvoker and SubprocessLinkerInvoker).
        if (CustomInvoker == nullptr && TargetOS == target::TargetOS::MacOS && Request.DebugInfo != codegen::DebugInfoLevel::None && Cmd.StagedSymbolPath.has_value())
        {
            const std::string DsymBin = Toolchain.Dsymutil.value_or("dsymutil");
            const auto DsRes = runSubprocessWithCancel(DsymBin, {Cmd.OutputPath, "-o", *Cmd.StagedSymbolPath}, Request.Cancel);
            if (DsRes.Cancelled)
            {
                return ProgramLinkResult{LinkStatus::Cancelled, {}};
            }
            if (!DsRes.Launched || DsRes.ExitCode != 0)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, static_cast<std::int64_t>(DsRes.ExitCode), "dsymutil failed: " + DsRes.CombinedOutput));
            }
        }

        // Step 9: Verify artifact integrity & debug identity match, then atomically deliver.
        std::error_code ExistEc;
        if (!fs::exists(StagedImage, ExistEc) || ExistEc)
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverLinkerInvocationFailed>({}, 1, "linker succeeded but produced no output image at '" + pathToUtf8(StagedImage) + "'"));
        }
        if (TargetOS == target::TargetOS::Windows && Request.DebugInfo != codegen::DebugInfoLevel::None && Cmd.StagedSymbolPath.has_value())
        {
            if (auto PdbOk = verifyPePdbDebugIdentityMatch(pathToUtf8(StagedImage), *Cmd.StagedSymbolPath); !PdbOk)
            {
                return std::unexpected(std::move(PdbOk.error()));
            }
        }
        if (TargetOS == target::TargetOS::MacOS && Request.DebugInfo != codegen::DebugInfoLevel::None && Cmd.StagedSymbolPath.has_value())
        {
            if (auto DsymOk = verifyMachODsymUuidMatch(pathToUtf8(StagedImage), *Cmd.StagedSymbolPath); !DsymOk)
            {
                return std::unexpected(std::move(DsymOk.error()));
            }
        }
        if (Request.Cancel.isCancelled())
        {
            return ProgramLinkResult{LinkStatus::Cancelled, {}};
        }

        std::vector<PendingArtifact> Pending;
        if (Request.EmitStartupPlanPath)
        {
            INK_TRY_ASSIGN(const auto Destination, cli::parsePath(*Request.EmitStartupPlanPath));
            Pending.push_back({StagedStartupPlan, Destination});
        }
        if (Request.KeepInitStubPath)
        {
            INK_TRY_ASSIGN(const auto Destination, cli::parsePath(*Request.KeepInitStubPath));
            Pending.push_back({StagedInitStub, Destination});
        }
        if (FinalSymbolPath && StagedSymbol)
        {
            Pending.push_back({*StagedSymbol, *FinalSymbolPath});
        }
        if (Request.Kind == LinkOutputKind::DynamicLibrary && Request.Target.Target.os() == target::TargetOS::Windows)
        {
            auto StagedImpLib = StagedImage;
            StagedImpLib.replace_extension(Request.Target.StaticLibExtension);
            std::error_code LibEc;
            const auto Exists = fs::exists(StagedImpLib, LibEc);
            if (LibEc)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(StagedImpLib), LibEc.message()));
            }
            if (Exists)
            {
                auto FinalImpLib = FinalOutputPath;
                FinalImpLib.replace_extension(Request.Target.StaticLibExtension);
                Delivery.addOutput(pathToUtf8(FinalImpLib));
                Pending.push_back({StagedImpLib, FinalImpLib});
            }
        }
        Pending.push_back({StagedImage, FinalOutputPath});
        if (auto Valid = Delivery.validate(); !Valid)
        {
            return std::unexpected(std::move(Valid.error()));
        }
        std::vector<std::string> Emitted;
        for (const auto& Art : Pending)
        {
            if (Art.Output.has_parent_path())
            {
                fs::create_directories(Art.Output.parent_path(), DirEc);
                if (DirEc)
                {
                    return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(Art.Output), DirEc.message()));
                }
            }
            Emitted.push_back(pathToUtf8(Art.Output));
        }
        if (auto Delivered = publishArtifacts(Pending); !Delivered)
        {
            return std::unexpected(std::move(Delivered.error()));
        }
        return ProgramLinkResult{LinkStatus::Succeeded, std::move(Emitted)};
    }
} // namespace ink::toolchain::driver
