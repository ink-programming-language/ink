#include "ink/sema/comptime/sandbox_file_reader.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/native_path.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/unicode.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/module_interface.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <utility>

namespace ink::sema
{
    namespace
    {
        namespace fs = std::filesystem;

        template <core::DiagnosticKind Kind, typename... Args>
        core::Diagnostic makeError(core::SourceId Source, core::SourceRange Span, Args&&... Arguments)
        {
            return core::makeDiagnosticBuilder<Kind>(Span, std::forward<Args>(Arguments)...).source(Source).build();
        }

        PackageFilePermission lookupPermission(const SemaSessionOptions& Options, const std::string& PackageName) noexcept
        {
            if (const auto It = Options.PackageFileAccess.find(PackageName); It != Options.PackageFileAccess.end())
            {
                return It->second;
            }
            if (PackageName == Options.CurrentPackageName)
            {
                return Options.ComptimeFileRequest;
            }
            return {};
        }

        // Resolve the deepest existing prefix through symlinks, then append the normalized remaining tail.
        fs::path resolveWithMissingTail(const fs::path& Input)
        {
            std::error_code Ec;
            const fs::path Abs = fs::absolute(Input, Ec);
            const fs::path Norm = (Ec ? Input : Abs).lexically_normal();
            if (fs::exists(Norm, Ec) && !Ec)
            {
                const fs::path Canonical = fs::canonical(Norm, Ec);
                return Ec ? Norm : Canonical;
            }

            std::vector<fs::path> Tail;
            fs::path Cursor = Norm;
            while (!Cursor.empty())
            {
                const fs::path Parent = Cursor.parent_path();
                if (Parent == Cursor)
                {
                    break;
                }
                Tail.push_back(Cursor.filename());
                Cursor = Parent;
                Ec.clear();
                if (fs::exists(Cursor, Ec) && !Ec)
                {
                    const fs::path CanonicalPrefix = fs::canonical(Cursor, Ec);
                    fs::path Combined = Ec ? Cursor : CanonicalPrefix;
                    for (auto It = Tail.rbegin(); It != Tail.rend(); ++It)
                    {
                        Combined /= *It;
                    }
                    return Combined.lexically_normal();
                }
            }
            return Norm;
        }

        bool isPathInsideRoot(const fs::path& Candidate, const fs::path& Root)
        {
            const fs::path NormCand = Candidate.lexically_normal();
            const fs::path NormRoot = Root.lexically_normal();
            auto CandIt = NormCand.begin();
            auto RootIt = NormRoot.begin();
            for (; RootIt != NormRoot.end(); ++RootIt)
            {
                if (RootIt->empty())
                {
                    continue;
                }
                while (CandIt != NormCand.end() && CandIt->empty())
                {
                    ++CandIt;
                }
                if (CandIt == NormCand.end())
                {
                    return false;
                }
#if defined(_WIN32)
                std::string L = core::pathToUtf8(*CandIt).value_or("");
                std::string R = core::pathToUtf8(*RootIt).value_or("");
                std::transform(L.begin(), L.end(), L.begin(), [](unsigned char C)
                               {
                                   return static_cast<char>(std::tolower(C));
                               });
                std::transform(R.begin(), R.end(), R.begin(), [](unsigned char C)
                               {
                                   return static_cast<char>(std::tolower(C));
                               });
                if (L != R)
                {
                    return false;
                }
#else
                if (*CandIt != *RootIt)
                {
                    return false;
                }
#endif
                ++CandIt;
            }
            return true;
        }

        bool isStrictValidUtf8(std::span<const std::uint8_t> Bytes) noexcept
        {
            const std::string_view Text(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
            std::size_t Offset = 0U;
            while (Offset < Text.size())
            {
                const auto Decoded = core::decodeUtf8(Text, Offset);
                INK_RETURN_IF(!Decoded.Valid || Decoded.Length == 0U, false);
                Offset += Decoded.Length;
            }
            return true;
        }
    } // namespace

    SandboxFileReader::SandboxFileReader(SemaSession& Session)
        : Session(Session)
    {
    }

    std::span<const ExternalFileDepEntry> SandboxFileReader::recordedDeps(ModuleId ConsumingModule) const noexcept
    {
        const auto It = DepsByModule.find(ConsumingModule.Index);
        return It != DepsByModule.end() ? std::span<const ExternalFileDepEntry>(It->second) : std::span<const ExternalFileDepEntry>{};
    }

    void SandboxFileReader::recordDep(ExternalFileDepEntry Entry)
    {
        const ModuleId Consuming = Entry.ConsumingModule;
        auto& List = DepsByModule[Consuming.Index];
        const std::size_t Index = List.size();
        List.push_back(std::move(Entry));
        Session.queryEngine().recordFileRead(FileReadRef{Consuming, Index});
    }

    std::expected<SandboxFileReader::ResolvedFileAccess, core::Diagnostic> SandboxFileReader::resolveAndCheckAccess(std::string_view RawPath, FileReadKind Kind, ModuleId BaseModule, ModuleId ConsumingModule, core::SourceId CallSource, core::SourceRange CallSpan)
    {
        const ModuleInterface* BaseMod = Session.getModule(BaseModule);
        const auto* SrcMod = Session.getSourceModule(BaseModule);
        ExternalFileDepEntry Entry;
        Entry.CallSource = CallSource;
        Entry.BaseModule = BaseModule;
        Entry.ConsumingModule = ConsumingModule;
        Entry.SourcePackage = BaseMod ? std::string(BaseMod->packageName()) : Session.options().CurrentPackageName;
        Entry.ExecutingPackage = Session.options().CurrentPackageName;
        Entry.ReadKind = Kind;
        Entry.RawPath = RawPath;
        // Interface-backed modules may only have the token's source identity. Rebase
        // package-relative identities at the mounted resource root, never the cwd.
        std::string_view FileName = SrcMod ? SrcMod->physicalFileKey() : std::string_view{};
        if (FileName.empty() || (SrcMod && CallSource.valid() && CallSource != SrcMod->sourceId()))
        {
            if (const auto Buf = Session.context().sourceManager().findSource(CallSource))
            {
                FileName = Buf->name();
            }
        }
        return resolvePath(std::move(Entry), FileName, CallSpan);
    }

    std::expected<SandboxFileReader::ResolvedFileAccess, core::Diagnostic> SandboxFileReader::resolvePath(ExternalFileDepEntry Entry, std::optional<std::string_view> SourceFile, core::SourceRange CallSpan)
    {
        const auto& Options = Session.options();
        const auto& SourcePkg = Entry.SourcePackage;
        const auto& ExecutingPkg = Entry.ExecutingPackage;
        const auto& RawPath = Entry.RawPath;
        const auto CallSource = Entry.CallSource;
        const auto Root = Options.PackageResourceRoots.find(SourcePkg);
        const bool UsePackageRoot = SourcePkg == ExecutingPkg && (!SourceFile || Session.getSourceModule(Entry.BaseModule));
        const auto NativeRoot = core::pathFromUtf8(Root != Options.PackageResourceRoots.end() ? Root->second : UsePackageRoot ? Options.PackageRootDir
                                                                                                                              : std::string{});
        const auto NativeRaw = core::pathFromUtf8(RawPath);
        if (!NativeRoot || NativeRoot->empty())
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaSandboxResourceRootUnavailable>(CallSource, CallSpan, SourcePkg));
        }
        if (!NativeRaw)
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaSandboxOutsidePackageDenied>(CallSource, CallSpan, RawPath));
        }
        fs::path BaseDir;
        if (SourceFile)
        {
            const auto File = core::pathFromUtf8(*SourceFile);
            if ((!File || File->empty()) && !NativeRaw->is_absolute())
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaSandboxResourceRootUnavailable>(CallSource, CallSpan, SourcePkg));
            }
            BaseDir = File ? (*NativeRoot / File->parent_path()) : *NativeRoot;
            // Preserve the original lexical base so a changed symlink is resolved again on replay.
            std::error_code Ec;
            const auto AbsoluteRoot = fs::absolute(*NativeRoot, Ec);
            if (!Ec)
            {
                const auto AbsoluteBase = fs::absolute(BaseDir, Ec);
                if (!Ec)
                {
                    Entry.BaseDirectory = core::pathToUtf8(AbsoluteBase.lexically_relative(AbsoluteRoot)).value_or("");
                }
            }
        }
        else
        {
            const auto Relative = core::pathFromUtf8(Entry.BaseDirectory);
            if (!Relative || Relative->empty() || Relative->has_root_path())
            {
                return std::unexpected(makeError<core::DiagnosticKind::SemaSandboxResourceRootUnavailable>(CallSource, CallSpan, SourcePkg));
            }
            BaseDir = *NativeRoot / *Relative;
        }

        const PackageFilePermission SourceAccess = lookupPermission(Options, SourcePkg);
        const PackageFilePermission ExecAccess = lookupPermission(Options, ExecutingPkg);

        const bool IsAbsoluteRaw = NativeRaw->is_absolute() || NativeRaw->has_root_directory() || NativeRaw->has_root_name();
        if (IsAbsoluteRaw && !(SourceAccess.AllowComptimeAbsIo && ExecAccess.AllowComptimeAbsIo))
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaSandboxAbsolutePathDenied>(CallSource, CallSpan, RawPath));
        }

        const fs::path CanonicalRoot = resolveWithMissingTail(*NativeRoot);
        const fs::path JoinedTarget = IsAbsoluteRaw ? *NativeRaw : (BaseDir / *NativeRaw);
        const fs::path ResolvedTarget = resolveWithMissingTail(JoinedTarget);

        if (!isPathInsideRoot(ResolvedTarget, CanonicalRoot) && !(SourceAccess.AllowComptimeOutsideIo && ExecAccess.AllowComptimeOutsideIo))
        {
            return std::unexpected(makeError<core::DiagnosticKind::SemaSandboxOutsidePackageDenied>(CallSource, CallSpan, RawPath));
        }

        Entry.SourceAccess = SourceAccess;
        Entry.ExecutionAccess = ExecAccess;
        Entry.ResolvedCanonicalPath = core::pathToUtf8(ResolvedTarget).value_or("");
        ResolvedFileAccess Result;
        Result.Entry = std::move(Entry);
        Result.TargetPath = ResolvedTarget;
        return Result;
    }

    std::expected<std::optional<std::vector<std::uint8_t>>, core::Diagnostic> SandboxFileReader::performRead(ResolvedFileAccess& Access, bool Record)
    {
        const auto Finish = [&](std::optional<std::vector<std::uint8_t>> Bytes) -> std::expected<std::optional<std::vector<std::uint8_t>>, core::Diagnostic>
        {
            Access.Entry.ReadSucceeded = Bytes.has_value();
            if (Bytes)
            {
                Access.Entry.ContentSize = static_cast<std::uint64_t>(Bytes->size());
                Access.Entry.ContentSha256 = core::sha256(*Bytes);
            }
            if (Record)
            {
                recordDep(std::move(Access.Entry));
            }
            return Bytes;
        };

        std::error_code Ec;
        const fs::file_status Status = fs::status(Access.TargetPath, Ec);
        if (Ec || !fs::is_regular_file(Status))
        {
            return Finish(std::nullopt);
        }
        const std::uintmax_t FileSize = fs::file_size(Access.TargetPath, Ec);
        const std::uint64_t MaxTargetSize = Session.target().maximumSignedPointerSizeValue();
        if (Ec || FileSize > MaxTargetSize)
        {
            return Finish(std::nullopt);
        }

        std::ifstream Input(Access.TargetPath, std::ios::binary);
        if (!Input.is_open())
        {
            return Finish(std::nullopt);
        }

        std::vector<std::uint8_t> Bytes(static_cast<std::size_t>(FileSize));
        if (FileSize > 0U)
        {
            Input.read(reinterpret_cast<char*>(Bytes.data()), static_cast<std::streamsize>(FileSize));
            if (static_cast<std::uint64_t>(Input.gcount()) != FileSize || Input.bad())
            {
                return Finish(std::nullopt);
            }
        }

        if (Access.Entry.ReadKind == FileReadKind::Utf8Text && !isStrictValidUtf8(Bytes))
        {
            return Finish(std::nullopt);
        }

        return Finish(std::move(Bytes));
    }

    bool SandboxFileReader::dependencyUnchanged(ModuleId ConsumingModule, std::size_t Index)
    {
        const auto Deps = recordedDeps(ConsumingModule);
        INK_RETURN_IF(Index >= Deps.size(), false);
        const auto& Old = Deps[Index];
        auto Access = resolveAndCheckAccess(Old.RawPath, Old.ReadKind, Old.BaseModule, ConsumingModule, Old.CallSource, {});
        return Access && Access->Entry.BaseDirectory == Old.BaseDirectory && matchesObservation(*Access, Old);
    }

    bool SandboxFileReader::replayDependency(const ExternalFileDepEntry& Old)
    {
        INK_RETURN_IF(Old.ExecutingPackage != Session.options().CurrentPackageName || Old.SourcePackage.empty() || Old.ResolvedCanonicalPath.empty(), false);
        auto Access = resolvePath(Old, std::nullopt, {});
        return Access && matchesObservation(*Access, Old);
    }

    bool SandboxFileReader::matchesObservation(ResolvedFileAccess& Access, const ExternalFileDepEntry& Old)
    {
        INK_RETURN_IF(Access.Entry.ResolvedCanonicalPath != Old.ResolvedCanonicalPath, false);
        Access.Entry.ContentSize = 0;
        Access.Entry.ContentSha256 = {};
        INK_RETURN_IF(!performRead(Access, false), false);
        return Old.ReadSucceeded == Access.Entry.ReadSucceeded && Old.ContentSize == Access.Entry.ContentSize && Old.ContentSha256 == Access.Entry.ContentSha256;
    }

    std::expected<std::optional<std::string>, core::Diagnostic> SandboxFileReader::readUtf8File(std::string_view RawPath, ModuleId BaseModule, ModuleId ConsumingModule, core::SourceId CallSource, core::SourceRange CallSpan)
    {
        auto Access = resolveAndCheckAccess(RawPath, FileReadKind::Utf8Text, BaseModule, ConsumingModule, CallSource, CallSpan);
        if (!Access)
        {
            return std::unexpected(std::move(Access.error()));
        }
        auto Bytes = performRead(*Access);
        if (!Bytes)
        {
            return std::unexpected(std::move(Bytes.error()));
        }
        if (!Bytes->has_value())
        {
            return std::nullopt;
        }
        return std::string(reinterpret_cast<const char*>((*Bytes)->data()), (*Bytes)->size());
    }

    std::expected<std::optional<std::uint32_t>, core::Diagnostic> SandboxFileReader::readRawBytesBlob(std::string_view RawPath, ModuleId BaseModule, ModuleId ConsumingModule, core::SourceId CallSource, core::SourceRange CallSpan)
    {
        auto Access = resolveAndCheckAccess(RawPath, FileReadKind::RawBytes, BaseModule, ConsumingModule, CallSource, CallSpan);
        if (!Access)
        {
            return std::unexpected(std::move(Access.error()));
        }
        auto Bytes = performRead(*Access);
        if (!Bytes)
        {
            return std::unexpected(std::move(Bytes.error()));
        }
        if (!Bytes->has_value())
        {
            return std::nullopt;
        }
        return Session.constValPool().internReadonlyBytes(std::move(**Bytes));
    }
} // namespace ink::sema
