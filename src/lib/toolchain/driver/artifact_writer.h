#ifndef INK_DRIVER_ARTIFACT_WRITER_H
#define INK_DRIVER_ARTIFACT_WRITER_H

#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/toolchain/driver/arguments.h"
#include "ink/toolchain/driver/program_linker.h"

namespace ink::toolchain::driver
{
    struct PackageInputs;

    struct PendingArtifact
    {
            std::filesystem::path Staged;
            std::filesystem::path Output;
    };

    // An empty result means no exclusive directory could be reserved.
    std::filesystem::path reserveArtifactDirectory(const std::filesystem::path& Parent);
    std::expected<void, core::Diagnostic> publishArtifacts(std::span<const PendingArtifact> Artifacts);

    struct EmitPlan
    {
            std::vector<const EmitDescriptor*> Outputs;
            const EmitDescriptor* Primary = nullptr;

            bool selects(EmitKind Kind) const noexcept;
            bool publishesPackage() const noexcept
            {
                return selects(EmitKind::Obj) || selects(EmitKind::InkMeta) || selects(EmitKind::Link);
            }

            EmitStage stage() const noexcept
            {
                // Verification runs through Sema without requesting artifacts.
                return Primary ? Primary->Stage : EmitStage::Sema;
            }
    };

    std::expected<EmitPlan, core::Diagnostic> planEmits(const DriverCompileRequest& Request);

    class ArtifactWriter final : public core::DiagnosticConsumer
    {
        public:
            ArtifactWriter(const DriverCompileRequest& Request, core::DiagnosticEngine& Diagnostics);
            ~ArtifactWriter() override;
            ArtifactWriter(const ArtifactWriter&) = delete;
            ArtifactWriter& operator=(const ArtifactWriter&) = delete;
            bool prepare(const EmitPlan& Plan, const PackageInputs& Package, const ResolvedTargetSpec& Target);
            void protectInput(std::string Path);
            DeliveryPlan deliveryPlan(bool PackagePublished) const;
            bool addLinkCompanion(std::string_view Path);
            bool write(EmitKind Kind, std::size_t Index, std::string_view Content);
            std::filesystem::path staged(EmitKind Kind, std::size_t Index = 0) const;
            std::filesystem::path outputPath(EmitKind Kind, std::size_t Index = 0) const;
            std::vector<std::filesystem::path> allNonDepInfoOutputs() const;
            void consume(const core::Diagnostic& Entry) override;
            void remapDiagnosticPath(core::Diagnostic& Error) const;
            void discardStdoutBuffer() noexcept;
            bool deliversToStdout() const noexcept
            {
                return StdoutOnly;
            }
            bool publish(std::vector<std::filesystem::path>& Files, std::string* OutStdoutText = nullptr);

        private:
            struct Entry
            {
                    EmitKind Kind;
                    std::size_t Index;
                    std::filesystem::path Output;
                    std::filesystem::path Directory;
                    bool Requested = true;
                    bool ToStdout = false;

                    std::filesystem::path stagedPath() const
                    {
                        if (Directory.empty())
                        {
                            return {};
                        }
                        return Directory / (Kind == EmitKind::Link ? Output.filename() : std::filesystem::path("output"));
                    }
            };
            const Entry* findEntry(EmitKind Kind, std::size_t Index) const noexcept;
            bool validate(bool PackagePublished);
            bool fail(const std::filesystem::path& Path, std::string_view Reason);
            std::optional<std::filesystem::path> outputForStaged(const std::filesystem::path& StagedPath) const;
            const DriverCompileRequest& Request;
            core::DiagnosticEngine& Diagnostics;
            DeliveryPlan ProtectedInputs;
            std::vector<Entry> Entries;
            bool StdoutOnly = false;
            std::string StdoutBuffer;
    };
} // namespace ink::toolchain::driver
#endif
