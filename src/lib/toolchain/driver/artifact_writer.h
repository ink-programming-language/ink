#ifndef INK_DRIVER_ARTIFACT_WRITER_H
#define INK_DRIVER_ARTIFACT_WRITER_H

#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/toolchain/driver/arguments.h"

namespace ink::toolchain::driver
{
    struct PackageInputs;

    struct EmitPlan
    {
            std::vector<const EmitDescriptor*> Outputs;
            const EmitDescriptor* Primary = nullptr;

            bool selects(EmitKind Kind) const noexcept;
            EmitStage stage() const noexcept
            {
                // Verification runs through Sema without requesting artifacts.
                return Primary ? Primary->Stage : EmitStage::Sema;
            }
    };

    std::expected<EmitPlan, core::Diagnostic> planEmits(const DriverCompileRequest& Request);

    class ArtifactWriter final
    {
        public:
            ArtifactWriter(const DriverCompileRequest& Request, core::DiagnosticEngine& Diagnostics);
            ~ArtifactWriter();
            ArtifactWriter(const ArtifactWriter&) = delete;
            ArtifactWriter& operator=(const ArtifactWriter&) = delete;
            bool prepare(const EmitPlan& Plan, const PackageInputs& Package, const ResolvedTargetSpec& Target);
            bool write(EmitKind Kind, std::size_t Index, std::string_view Content);
            std::filesystem::path staged(EmitKind Kind, std::size_t Index = 0) const;
            std::filesystem::path outputPath(EmitKind Kind, std::size_t Index = 0) const;
            std::vector<std::filesystem::path> allNonDepInfoOutputs() const;
            void remapDiagnosticPath(core::Diagnostic& Error) const;
            bool publish(std::vector<std::filesystem::path>& Files);

        private:
            struct Entry
            {
                    EmitKind Kind;
                    std::size_t Index;
                    std::filesystem::path Output;
                    std::filesystem::path Directory;
                    bool BackedUp = false;
                    bool Published = false;

                    bool publish(bool KeepBackup);

                    std::filesystem::path stagedPath() const
                    {
                        return Directory / "output";
                    }

                    std::filesystem::path backupPath() const
                    {
                        return Directory / "previous";
                    }
            };
            const Entry* findEntry(EmitKind Kind, std::size_t Index) const noexcept;
            bool validate();
            void rollback();
            bool fail(const std::filesystem::path& Path, std::string_view Reason);
            std::optional<std::filesystem::path> outputForStaged(const std::filesystem::path& StagedPath) const;
            const DriverCompileRequest& Request;
            core::DiagnosticEngine& Diagnostics;
            std::vector<Entry> Entries;
    };
} // namespace ink::toolchain::driver
#endif
