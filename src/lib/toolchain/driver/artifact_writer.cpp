#include "artifact_writer.h"
#include "source_reader.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"
#include "ink/core/support/file_io.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <tuple>
#include <variant>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ink::toolchain::driver
{
    namespace fs = std::filesystem;
    namespace
    {
        unsigned long currentProcessId() noexcept
        {
            return core::currentProcessId();
        }

        bool atomicReplaceFile(const fs::path& Source, const fs::path& Destination)
        {
            std::error_code Ec;
            return core::atomicReplaceFile(Source, Destination, Ec);
        }

        bool samePath(const fs::path& A, const fs::path& B)
        {
#ifdef _WIN32
            return CompareStringOrdinal(A.c_str(), -1, B.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
            return A == B;
#endif
        }

        bool isTextInspectionEmit(EmitKind Kind) noexcept
        {
            switch (Kind)
            {
            case EmitKind::Tokens:
            case EmitKind::Preproc:
            case EmitKind::Ast:
            case EmitKind::ExpandedAst:
            case EmitKind::Hir:
            case EmitKind::DepInfo:
            case EmitKind::LlvmIr:
            case EmitKind::Asm:
                return true;
            default:
                return false;
            }
        }

        bool isBundleDirectoryPath(const fs::path& Path)
        {
            return pathToUtf8(Path).ends_with(".dSYM");
        }

        bool atomicReplaceArtifact(const fs::path& Source, const fs::path& Destination)
        {
            std::error_code Ec;
            if (fs::is_directory(Source, Ec) && !Ec)
            {
                if (fs::exists(Destination, Ec) && !Ec)
                {
                    fs::remove_all(Destination, Ec);
                    if (Ec)
                    {
                        return false;
                    }
                }
                fs::rename(Source, Destination, Ec);
                return !Ec;
            }
            return atomicReplaceFile(Source, Destination);
        }

        fs::path normalizedPath(const fs::path& Path, std::error_code& Ec)
        {
            const auto Absolute = fs::absolute(Path, Ec);
            INK_RETURN_IF(Ec, {});
            const auto Parent = fs::weakly_canonical(Absolute.parent_path(), Ec);
            return (Parent / Absolute.filename()).lexically_normal();
        }
    } // namespace

    fs::path reserveArtifactDirectory(const fs::path& Parent)
    {
        static std::atomic<unsigned long long> Sequence{};
        constexpr unsigned MaxStagingAttempts = 32;
        std::error_code Ec;
        for (unsigned Attempt = 0; Attempt < MaxStagingAttempts; ++Attempt)
        {
            auto Candidate = Parent / (".ink-" + std::to_string(currentProcessId()) + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(++Sequence));
            INK_RETURN_IF(fs::create_directory(Candidate, Ec), Candidate);
            INK_RETURN_IF(Ec, {});
        }
        return {};
    }

    bool EmitPlan::selects(EmitKind Kind) const noexcept
    {
        return std::ranges::contains(Outputs, Kind, &EmitDescriptor::Kind);
    }

    std::expected<EmitPlan, core::Diagnostic> planEmits(const DriverCompileRequest& Request)
    {
        INK_RETURN_UNEXPECTED_IF(Request.VerifyDiagnostics && !Request.EmitKinds.empty(), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--verify-diagnostics", "cannot be combined with explicit --emit"));
        const auto Crates = crateDescriptors();
        const auto Crate = std::ranges::find(Crates, Request.OutputCrateType, &CrateDescriptor::Kind);
        INK_RETURN_UNEXPECTED_IF(Crate == Crates.end() || !Crate->Supported, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--crate-type", "unsupported crate type '" + std::string(crateTypeName(Request.OutputCrateType)) + "'"));
        EmitPlan Plan;
        const auto Kinds = Request.EmitKinds.empty() && !Request.VerifyDiagnostics ? Crate->DefaultOutputs : std::span<const EmitKind>(Request.EmitKinds);
        for (const auto Kind : Kinds)
        {
            const auto* Desc = describeEmit(Kind);
            INK_RETURN_UNEXPECTED_IF(!Desc || Desc->Stage == EmitStage::Unsupported, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--emit", "unsupported output kind '" + std::string(emitKindName(Kind)) + "'"));
            if (Plan.selects(Kind))
            {
                continue;
            }
            Plan.Outputs.push_back(Desc);
            if (!Plan.Primary || std::tie(Desc->Stage, Desc->PrimaryPriority) > std::tie(Plan.Primary->Stage, Plan.Primary->PrimaryPriority))
            {
                Plan.Primary = Desc;
            }
        }
        if (Plan.selects(EmitKind::Link) && !std::ranges::contains(Crate->DefaultOutputs, EmitKind::Link))
        {
            return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--emit=link", "requires --crate-type=bin, dylib, or staticlib"));
        }
        if (Request.OutputInkMetaFile.has_value() && Request.OutputFile.has_value() && Plan.Primary != nullptr && Plan.Primary->Kind == EmitKind::InkMeta)
        {
            std::error_code Ec;
            const auto NormA = normalizedPath(*Request.OutputInkMetaFile, Ec);
            const auto NormB = normalizedPath(*Request.OutputFile, Ec);
            if (!Ec && !samePath(NormA, NormB))
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--output-inkmeta", "conflicts with -o when inkmeta is the primary output"));
            }
        }
        INK_RETURN_UNEXPECTED_IF(Request.OutputFile.has_value() && Plan.Primary != nullptr && Plan.Primary->Scope == EmitScope::File && Request.InputFiles.size() > 1U, core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "-o", "cannot be used with multiple per-file outputs"));
        return Plan;
    }

    ArtifactWriter::ArtifactWriter(const DriverCompileRequest& Request, core::DiagnosticEngine& Diagnostics)
        : Request(Request),
          Diagnostics(Diagnostics)
    {
    }

    ArtifactWriter::~ArtifactWriter()
    {
        std::error_code Ec;
        for (const auto& E : Entries)
        {
            if (!E.Directory.empty())
            {
                fs::remove_all(E.Directory, Ec);
            }
        }
    }

    bool ArtifactWriter::fail(const fs::path& Path, std::string_view Reason)
    {
        Diagnostics.report<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(Path), std::string(Reason));
        return false;
    }

    void ArtifactWriter::protectInput(std::string Path)
    {
        ProtectedInputs.addInput(std::move(Path));
    }

    DeliveryPlan ArtifactWriter::deliveryPlan(bool PackagePublished) const
    {
        DeliveryPlan Plan = ProtectedInputs;
        for (const auto& Input : Request.InputFiles)
        {
            Plan.addInput(pathToUtf8(Input));
        }
        for (const auto& E : Entries)
        {
            if (E.ToStdout)
            {
                continue;
            }
            if (PackagePublished && E.Kind == EmitKind::InkMeta)
            {
                Plan.addInput(pathToUtf8(E.Output));
            }
            else
            {
                Plan.addOutput(pathToUtf8(E.Output));
            }
        }
        return Plan;
    }

    std::expected<void, core::Diagnostic> DeliveryPlan::validate() const
    {
        std::error_code Ec;
        std::vector<fs::path> Occupied;
        Occupied.reserve(InputPaths.size() + OutputPaths.size());
        for (const auto& Input : InputPaths)
        {
            const auto Native = pathFromUtf8(Input);
            INK_RETURN_UNEXPECTED_IF(!Native, core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Input, "invalid input path"));
            Occupied.push_back(normalizedPath(*Native, Ec));
            INK_RETURN_UNEXPECTED_IF(Ec, core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Input, "cannot resolve input path"));
        }
        for (const auto& Output : OutputPaths)
        {
            const auto Fail = [&](std::string_view Reason)
            {
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, Output, std::string(Reason)));
            };
            const auto Native = pathFromUtf8(Output);
            INK_RETURN_IF(!Native || !Native->has_filename(), Fail("invalid output path"));
            const auto Path = normalizedPath(*Native, Ec);
            INK_RETURN_IF(Ec, Fail("invalid output path"));
            const fs::file_status LinkStatus = fs::symlink_status(Path, Ec);
            INK_RETURN_IF(Ec && LinkStatus.type() != fs::file_type::not_found, Fail("unable to inspect output path"));
            Ec.clear();
            const bool Exists = LinkStatus.type() != fs::file_type::not_found;
            const bool AllowDirBundle = isBundleDirectoryPath(Path);
            INK_RETURN_IF(Exists && (fs::is_symlink(LinkStatus) || (AllowDirBundle ? (!fs::is_directory(LinkStatus) && !fs::is_regular_file(LinkStatus)) : !fs::is_regular_file(LinkStatus))), Fail("output is not a regular file"));
            for (const auto& Other : Occupied)
            {
                INK_RETURN_IF(samePath(Path, Other) || (Exists && fs::exists(Other, Ec) && !Ec && fs::equivalent(Path, Other, Ec)), Fail("output would overwrite a source or another output"));
                INK_RETURN_IF(Ec, Fail("unable to compare file identities"));
            }
            Occupied.push_back(Path);
        }
        return {};
    }

    bool ArtifactWriter::validate(bool PackagePublished)
    {
        auto Valid = deliveryPlan(PackagePublished).validate();
        if (!Valid)
        {
            Diagnostics.report(std::move(Valid.error()));
        }
        return Valid.has_value();
    }

    bool ArtifactWriter::prepare(const EmitPlan& Plan, const PackageInputs& Package, const ResolvedTargetSpec& Target)
    {
        const bool ExplicitDashStdout = Request.OutputFile.has_value() && pathToUtf8(*Request.OutputFile) == "-";
        const bool SingleTextCandidate = (Plan.Outputs.size() == 1U && isTextInspectionEmit(Plan.Outputs.front()->Kind) && (Plan.Outputs.front()->Scope == EmitScope::Package || Package.Files.size() == 1U));
        StdoutOnly = SingleTextCandidate && ((Request.SingleTextEmitToStdout && !Request.OutputFile.has_value() && !Request.OutDir.has_value()) || ExplicitDashStdout);

        const auto Directory = Request.OutDir.value_or(Request.PackageRoot.value_or(Request.InputFiles.front().parent_path()));
        auto Outputs = Plan.Outputs;
        // Reserve the cache manifest even when only a user object or link image is requested.
        if (Plan.publishesPackage() && !Plan.selects(EmitKind::InkMeta))
        {
            Outputs.push_back(describeEmit(EmitKind::InkMeta));
        }
        for (const auto* Desc : Outputs)
        {
            const bool PerFile = Desc->Scope == EmitScope::File;
            const auto Count = PerFile ? Package.Files.size() : 1U;
            for (std::size_t I = 0; I < Count; ++I)
            {
                if (StdoutOnly)
                {
                    Entries.push_back(Entry{Desc->Kind, I, {}, {}, true, true});
                    continue;
                }
                // Qualified module names distinguish a/x.ink and b/x.ink in the same output directory.
                auto Stem = pathFromUtf8(PerFile ? Package.Files[I].ModuleName : Package.PackageName);
                INK_RETURN_IF(!Stem || Stem->has_parent_path() || Stem->empty(), fail({}, "invalid artifact file name"));
                if (PerFile && Count == 1)
                {
                    *Stem = Request.InputFiles[I].stem();
                }
                if (Desc->Kind == EmitKind::Obj)
                {
                    *Stem += Target.ObjectFileExtension;
                }
                else if (Desc->Kind == EmitKind::Link)
                {
                    if (Request.OutputCrateType == CrateType::Dylib)
                    {
                        *Stem += Target.DynamicLibExtension;
                    }
                    else if (Request.OutputCrateType == CrateType::StaticLib)
                    {
                        *Stem += Target.StaticLibExtension;
                    }
                    else
                    {
                        *Stem += Target.ExecutableExtension;
                    }
                }
                else
                {
                    *Stem += Desc->Extension;
                }
                fs::path Output = Directory / *Stem;
                if (Desc->Kind == EmitKind::InkMeta && Request.OutputInkMetaFile.has_value())
                {
                    Output = *Request.OutputInkMetaFile;
                }
                else if (Desc == Plan.Primary && I == 0 && Request.OutputFile)
                {
                    Output = *Request.OutputFile;
                }
                Entries.push_back(Entry{Desc->Kind, I, Output, {}, Plan.selects(Desc->Kind), false});
            }
        }
        INK_RETURN_IF(!validate(false), false);
        std::error_code Ec;
        for (auto& E : Entries)
        {
            if (E.ToStdout)
            {
                // Backend text emits (LLVM IR / ASM) write into a temp file that publish() reads into stdout.
                if (E.Kind == EmitKind::LlvmIr || E.Kind == EmitKind::Asm)
                {
                    const auto TmpParent = fs::temp_directory_path(Ec);
                    INK_RETURN_IF(Ec || TmpParent.empty(), fail({}, "could not locate temporary directory for stdout staging"));
                    E.Directory = reserveArtifactDirectory(TmpParent);
                    INK_RETURN_IF(E.Directory.empty(), fail({}, "could not reserve temporary stdout staging directory"));
                }
                continue;
            }
            const auto Parent = E.Output.parent_path();
            if (!Parent.empty())
            {
                fs::create_directories(Parent, Ec);
                INK_RETURN_IF(Ec, fail(E.Output, "unable to create output directory"));
            }
            // Only PackageCompiler may commit the generation manifest.
            if (E.Kind == EmitKind::InkMeta)
            {
                continue;
            }
            E.Directory = reserveArtifactDirectory(Parent);
            INK_RETURN_IF(E.Directory.empty(), fail(E.Output, "could not reserve temporary output"));
        }
        return true;
    }

    const ArtifactWriter::Entry* ArtifactWriter::findEntry(EmitKind Kind, std::size_t Index) const noexcept
    {
        for (const auto& E : Entries)
        {
            INK_RETURN_IF(E.Kind == Kind && E.Index == Index, &E);
        }
        return nullptr;
    }

    fs::path ArtifactWriter::staged(EmitKind Kind, std::size_t Index) const
    {
        const auto* Target = findEntry(Kind, Index);
        return Target ? Target->stagedPath() : fs::path{};
    }

    fs::path ArtifactWriter::outputPath(EmitKind Kind, std::size_t Index) const
    {
        const auto* Target = findEntry(Kind, Index);
        return Target ? Target->Output : fs::path{};
    }

    std::vector<fs::path> ArtifactWriter::allNonDepInfoOutputs() const
    {
        std::vector<fs::path> Result;
        for (const auto& E : Entries)
        {
            if (E.Requested && E.Kind != EmitKind::DepInfo)
            {
                Result.push_back(E.Output);
            }
        }
        return Result;
    }

    std::optional<fs::path> ArtifactWriter::outputForStaged(const fs::path& StagedPath) const
    {
        for (const auto& E : Entries)
        {
            INK_RETURN_IF(!E.Directory.empty() && samePath(E.stagedPath(), StagedPath), E.Output);
        }
        return std::nullopt;
    }

    void ArtifactWriter::consume(const core::Diagnostic& Entry)
    {
        if (Entry.Kind == core::DiagnosticKind::CodeGenArtifactWriteFailed)
        {
            auto Error = Entry;
            remapDiagnosticPath(Error);
            Diagnostics.report(std::move(Error));
            return;
        }
        Diagnostics.report(Entry);
    }

    void ArtifactWriter::remapDiagnosticPath(core::Diagnostic& Error) const
    {
        INK_RETURN_IF(Error.Kind != core::DiagnosticKind::CodeGenArtifactWriteFailed);
        for (auto& Arg : Error.Arguments)
        {
            auto* Text = std::get_if<std::string>(&Arg.Value);
            if (Arg.Name != core::DiagnosticArgumentName::Path || !Text)
            {
                continue;
            }
            const auto StagedPath = pathFromUtf8(*Text);
            if (!StagedPath)
            {
                continue;
            }
            if (const auto PublicPath = outputForStaged(*StagedPath))
            {
                *Text = pathToUtf8(*PublicPath);
            }
        }
    }

    void ArtifactWriter::discardStdoutBuffer() noexcept
    {
        StdoutBuffer.clear();
    }

    bool ArtifactWriter::write(EmitKind Kind, std::size_t Index, std::string_view Content)
    {
        const auto* Target = findEntry(Kind, Index);
        INK_RETURN_IF(Target == nullptr, fail({}, "unprepared artifact output"));
        if (Target->ToStdout)
        {
            StdoutBuffer.assign(Content.data(), Content.size());
            return true;
        }
        INK_RETURN_IF(Target->Directory.empty(), fail({}, "unprepared artifact output"));
        std::ofstream Out(Target->stagedPath(), std::ios::binary | std::ios::trunc);
        Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
        Out.close();
        return Out.good() || fail(Target->Output, "failed to write or close output artifact");
    }

    bool ArtifactWriter::addLinkCompanion(std::string_view Path)
    {
        const auto Native = pathFromUtf8(Path);
        const auto* Link = findEntry(EmitKind::Link, 0);
        INK_RETURN_IF(!Native || !Link || Native->parent_path() != Link->Directory || !Native->has_filename() || Native->filename() == "." || Native->filename() == "..", fail({}, "invalid staged link companion"));
        Entries.push_back({EmitKind::Link, Entries.size(), Link->Output.parent_path() / Native->filename(), Link->Directory, true, false});
        return true;
    }

    std::expected<void, core::Diagnostic> publishArtifacts(std::span<const PendingArtifact> Artifacts)
    {
        struct Replacement
        {
                fs::path BackupDir;
                bool BackedUp = false;
                bool Published = false;
        };

        std::vector<Replacement> Changes(Artifacts.size());
        std::error_code Ec;
        for (std::size_t I = 0; I < Artifacts.size(); ++I)
        {
            const auto& Art = Artifacts[I];
            auto& Change = Changes[I];
            bool Ready = true;
            if (Artifacts.size() > 1U && fs::exists(Art.Output, Ec))
            {
                // Store backups outside the producer's temporary directory so a failed restore can be recovered.
                Change.BackupDir = reserveArtifactDirectory(Art.Output.parent_path());
                Change.BackedUp = !Change.BackupDir.empty() && atomicReplaceArtifact(Art.Output, Change.BackupDir / "previous");
                Ready = Change.BackedUp;
            }
            Change.Published = Ready && !Ec && atomicReplaceArtifact(Art.Staged, Art.Output);
            if (!Change.Published)
            {
                std::string Reason = "could not publish output";
                for (std::size_t N = I + 1; N > 0; --N)
                {
                    const auto& Previous = Changes[N - 1];
                    const auto& Output = Artifacts[N - 1].Output;
                    if (Previous.BackedUp)
                    {
                        const auto Backup = Previous.BackupDir / "previous";
                        if (!atomicReplaceArtifact(Backup, Output))
                        {
                            Reason += ", could not restore previous output, backup retained at " + pathToUtf8(Backup);
                        }
                    }
                    else if (Previous.Published)
                    {
                        fs::remove_all(Output, Ec);
                    }
                    if (!Previous.BackupDir.empty())
                    {
                        fs::remove_all(Previous.BackupDir, Ec);
                    }
                }
                return std::unexpected(core::makeDiagnostic<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(Art.Output), Reason));
            }
        }
        for (const auto& Change : Changes)
        {
            if (Change.BackedUp)
            {
                fs::remove_all(Change.BackupDir, Ec);
            }
        }
        return {};
    }

    bool ArtifactWriter::publish(std::vector<fs::path>& Files, std::string* OutStdoutText)
    {
        if (StdoutOnly)
        {
            if (Entries.size() == 1U && Entries.front().ToStdout && (Entries.front().Kind == EmitKind::LlvmIr || Entries.front().Kind == EmitKind::Asm))
            {
                auto Text = core::readFileText(Entries.front().stagedPath());
                if (!Text)
                {
                    return fail(Entries.front().stagedPath(), "unable to read staged text artifact for stdout");
                }
                if (OutStdoutText != nullptr)
                {
                    *OutStdoutText = std::move(*Text);
                }
                return true;
            }
            if (OutStdoutText != nullptr)
            {
                *OutStdoutText = std::move(StdoutBuffer);
            }
            return true;
        }
        INK_RETURN_IF(!validate(true), false);
        std::vector<PendingArtifact> Pending;
        for (const auto& E : Entries)
        {
            if (E.Kind != EmitKind::InkMeta)
            {
                Pending.push_back({E.stagedPath(), E.Output});
            }
        }
        if (auto Published = publishArtifacts(Pending); !Published)
        {
            Diagnostics.report(std::move(Published.error()));
            return false;
        }
        for (const auto& E : Entries)
        {
            if (E.Requested)
            {
                Files.push_back(E.Output);
            }
        }
        return true;
    }
} // namespace ink::toolchain::driver
