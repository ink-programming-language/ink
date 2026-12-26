#include "artifact_writer.h"
#include "source_reader.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/expected.h"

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
#ifdef _WIN32
            return static_cast<unsigned long>(GetCurrentProcessId());
#else
            return static_cast<unsigned long>(getpid());
#endif
        }

        bool atomicReplaceFile(const fs::path& Source, const fs::path& Destination, std::error_code& Ec)
        {
#ifdef _WIN32
            if (MoveFileExW(Source.c_str(), Destination.c_str(), MOVEFILE_REPLACE_EXISTING) != 0)
            {
                Ec.clear();
                return true;
            }
            Ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
            return false;
#else
            fs::rename(Source, Destination, Ec);
            return !Ec;
#endif
        }

        bool samePath(const fs::path& A, const fs::path& B)
        {
#ifdef _WIN32
            return CompareStringOrdinal(A.c_str(), -1, B.c_str(), -1, TRUE) == CSTR_EQUAL;
#else
            return A == B;
#endif
        }

        fs::path normalizedPath(const fs::path& Path, std::error_code& Ec)
        {
            const auto Absolute = fs::absolute(Path, Ec);
            if (Ec)
            {
                return {};
            }
            const auto Parent = fs::weakly_canonical(Absolute.parent_path(), Ec);
            return (Parent / Absolute.filename()).lexically_normal();
        }
    } // namespace

    bool EmitPlan::selects(EmitKind Kind) const noexcept
    {
        return std::ranges::find(Outputs, Kind, &EmitDescriptor::Kind) != Outputs.end();
    }

    std::expected<EmitPlan, core::Diagnostic> planEmits(const DriverCompileRequest& Request)
    {
        INK_RETURN_UNEXPECTED_IF(Request.VerifyDiagnostics && !Request.EmitKinds.empty(), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--verify-diagnostics", "cannot be combined with explicit --emit"));
        INK_RETURN_UNEXPECTED_IF(!supportsCrateType(Request.OutputCrateType), core::makeDiagnostic<core::DiagnosticKind::DriverInvalidArgument>({}, "--crate-type", "unsupported crate type '" + std::string(crateTypeName(Request.OutputCrateType)) + "'"));
        EmitPlan Plan;
        for (const auto Kind : Request.EmitKinds)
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
        if (Plan.Outputs.empty() && !Request.VerifyDiagnostics)
        {
            Plan.Primary = describeEmit(EmitKind::Obj);
            Plan.Outputs.push_back(Plan.Primary);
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
        for (auto& E : Entries)
        {
            if (!E.Directory.empty())
            {
                fs::remove(E.Directory / "output", Ec);
                fs::remove(E.Directory, Ec);
            }
        }
    }

    bool ArtifactWriter::fail(const fs::path& Path, std::string_view Reason)
    {
        Diagnostics.report<core::DiagnosticKind::DriverArtifactWriteFailed>({}, pathToUtf8(Path), std::string(Reason));
        return false;
    }

    bool ArtifactWriter::validate()
    {
        std::error_code Ec;
        std::vector<fs::path> Occupied;
        for (const auto& Input : Request.InputFiles)
        {
            Occupied.push_back(normalizedPath(Input, Ec));
            if (Ec)
            {
                return fail(Input, "cannot resolve input path");
            }
        }
        for (const Entry& E : Entries)
        {
            const auto Path = normalizedPath(E.Output, Ec);
            if (Ec || !E.Output.has_filename())
            {
                return fail(E.Output, "invalid output path");
            }
            const fs::file_status LinkStatus = fs::symlink_status(Path, Ec);
            if (Ec && LinkStatus.type() != fs::file_type::not_found)
            {
                return fail(E.Output, "unable to inspect output path");
            }
            Ec.clear();
            const bool Exists = LinkStatus.type() != fs::file_type::not_found;
            if (Exists && (fs::is_symlink(LinkStatus) || !fs::is_regular_file(LinkStatus)))
            {
                return fail(E.Output, "output is not a regular file");
            }
            for (const auto& Other : Occupied)
            {
                if (samePath(Path, Other) || (Exists && fs::exists(Other, Ec) && !Ec && fs::equivalent(Path, Other, Ec)))
                {
                    return fail(E.Output, "output would overwrite a source or another output");
                }
                if (Ec)
                {
                    return fail(E.Output, "unable to compare file identities");
                }
            }
            Occupied.push_back(Path);
        }
        return true;
    }

    bool ArtifactWriter::prepare(const EmitPlan& Plan, const PackageInputs& Package, std::string_view ObjectExtension)
    {
        const auto Directory = Request.OutDir.value_or(Request.PackageRoot.value_or(Request.InputFiles.front().parent_path()));
        for (const auto* Desc : Plan.Outputs)
        {
            const bool PerFile = Desc->Scope == EmitScope::File;
            const auto Count = PerFile ? Package.Files.size() : 1U;
            for (std::size_t I = 0; I < Count; ++I)
            {
                // Qualified module names distinguish a/x.ink and b/x.ink in the same output directory.
                auto Stem = pathFromUtf8(PerFile ? Package.Files[I].ModuleName : Package.PackageName);
                if (!Stem || Stem->has_parent_path() || Stem->empty())
                {
                    return fail({}, "invalid artifact file name");
                }
                if (PerFile && Count == 1)
                {
                    *Stem = Request.InputFiles[I].stem();
                }
                *Stem += Desc->Kind == EmitKind::Obj ? ObjectExtension : Desc->Extension;
                const auto Output = Desc == Plan.Primary && I == 0 && Request.OutputFile ? *Request.OutputFile : Directory / *Stem;
                Entries.push_back(Entry{Desc->Kind, I, Output, {}});
            }
        }
        if (!validate())
        {
            return false;
        }
        static std::atomic<unsigned long long> Sequence{};
        std::error_code Ec;
        for (auto& E : Entries)
        {
            const auto Parent = E.Output.parent_path();
            if (!Parent.empty())
            {
                fs::create_directories(Parent, Ec);
                if (Ec)
                {
                    return fail(E.Output, "unable to create output directory");
                }
            }
            // Exclusive creation reserves both names on the destination volume.
            for (unsigned Attempt = 0; Attempt < 32; ++Attempt)
            {
                auto Candidate = Parent / (".ink-" + std::to_string(currentProcessId()) + "-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(++Sequence));
                if (fs::create_directory(Candidate, Ec))
                {
                    E.Directory = std::move(Candidate);
                    break;
                }
                if (Ec)
                {
                    break;
                }
            }
            if (E.Directory.empty())
            {
                return fail(E.Output, "could not reserve temporary output");
            }
        }
        return true;
    }

    fs::path ArtifactWriter::staged(EmitKind Kind, std::size_t Index) const
    {
        for (const auto& E : Entries)
        {
            if (E.Kind == Kind && E.Index == Index)
            {
                return E.Directory / "output";
            }
        }
        return {};
    }

    std::optional<fs::path> ArtifactWriter::outputForStaged(const fs::path& StagedPath) const
    {
        for (const auto& E : Entries)
        {
            if (!E.Directory.empty() && samePath(E.Directory / "output", StagedPath))
            {
                return E.Output;
            }
        }
        return std::nullopt;
    }

    void ArtifactWriter::remapDiagnosticPath(core::Diagnostic& Error) const
    {
        if (Error.Kind != core::DiagnosticKind::CodeGenArtifactWriteFailed)
        {
            return;
        }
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

    bool ArtifactWriter::write(EmitKind Kind, std::size_t Index, std::string_view Content)
    {
        const Entry* Target = nullptr;
        for (const auto& E : Entries)
        {
            if (E.Kind == Kind && E.Index == Index)
            {
                Target = &E;
                break;
            }
        }
        if (Target == nullptr || Target->Directory.empty())
        {
            return fail({}, "unprepared artifact output");
        }
        const auto Path = Target->Directory / "output";
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        Out.write(Content.data(), static_cast<std::streamsize>(Content.size()));
        Out.close();
        return Out.good() || fail(Target->Output, "failed to write or close output artifact");
    }

    bool ArtifactWriter::publish(std::vector<fs::path>& Files)
    {
        if (!validate())
        {
            return false;
        }
        std::error_code Ec;
        if (Entries.size() == 1U)
        {
            auto& E = Entries.front();
            if (!atomicReplaceFile(E.Directory / "output", E.Output, Ec))
            {
                return fail(E.Output, "could not publish output");
            }
            E.Published = true;
            Files.push_back(E.Output);
            return true;
        }
        for (auto& E : Entries)
        {
            if (fs::exists(E.Output, Ec))
            {
                if (atomicReplaceFile(E.Output, E.Directory / "previous", Ec))
                {
                    E.BackedUp = true;
                }
            }
            if (!Ec)
            {
                if (atomicReplaceFile(E.Directory / "output", E.Output, Ec))
                {
                    E.Published = true;
                }
            }
            if (Ec)
            {
                // Undo earlier publishes atomically. Never discard a backup if restoring it fails.
                for (auto It = Entries.rbegin(); It != Entries.rend(); ++It)
                {
                    if (It->BackedUp)
                    {
                        if (!atomicReplaceFile(It->Directory / "previous", It->Output, Ec))
                        {
                            fail(It->Directory / "previous", "could not restore previous output, backup retained");
                        }
                    }
                    else if (It->Published)
                    {
                        fs::remove(It->Output, Ec);
                    }
                }
                return fail(E.Output, "could not publish output");
            }
        }
        for (const auto& E : Entries)
        {
            if (E.BackedUp)
            {
                fs::remove(E.Directory / "previous", Ec);
            }
            Files.push_back(E.Output);
        }
        return true;
    }
} // namespace ink::toolchain::driver
