#ifndef INK_TOOLCHAIN_DRIVER_PROGRAM_LINKER_H
#define INK_TOOLCHAIN_DRIVER_PROGRAM_LINKER_H

#include "ink/codegen/codegen_options.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/core/support/cancellation.h"
#include "ink/inkmeta/build_types.h"
#include "ink/toolchain/driver/driver_options.h"
#include "ink/toolchain/driver/native_toolchain.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::inkmeta
{
    class PackageStoreRegistry;
} // namespace ink::inkmeta

namespace ink::toolchain::driver
{
    enum class LinkOutputKind : std::uint8_t
    {
        Executable,
        DynamicLibrary,
        StaticLibrary,
    };

    enum class LinkStatus
    {
        Succeeded,
        Cancelled,
    };

    struct DeliveryPlan
    {
            std::vector<std::string> InputPaths;
            std::vector<std::string> OutputPaths;

            void addInput(std::string Path);
            void addOutput(std::string Path);
            std::expected<void, core::Diagnostic> validate() const;
    };

    struct ProgramLinkResult
    {
            LinkStatus Status = LinkStatus::Succeeded;
            std::vector<std::string> EmittedArtifacts;
    };

    struct LinkPackageInput
    {
            std::string PackageName;
            std::string InkMetaPath;
    };

    struct ProgramLinkRequest
    {
            LinkOutputKind Kind = LinkOutputKind::Executable;
            ResolvedTargetSpec Target;
            inkmeta::PackageStoreRegistry* PinnedPackages = nullptr; // Borrowed until linkProgram returns.
            std::optional<ResolvedSysroot> PreparedSysroot;
            DeliveryPlan OuterDelivery;
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::None;
            codegen::CodeGenOptLevel OptLevel = codegen::CodeGenOptLevel::O0;
            codegen::RelocModelKind RelocModel = codegen::RelocModelKind::Default;
            codegen::CodeModelKind CodeModel = codegen::CodeModelKind::Small;
            std::string ExplicitSysroot;
            std::optional<std::string> NativeToolchainPath;
            std::optional<ResolvedNativeToolchain> PreparedToolchain;
            std::optional<std::string> ExplicitRuntimeLibPath;
            std::optional<std::filesystem::path> ExecutablePath;
            std::vector<LinkPackageInput> ParticipatingPackages;
            inkmeta::PackageResourceRootMap ResourceRoots;
            std::vector<std::string> ExtraObjectFiles;
            std::vector<std::string> NativeSearchDirs;
            std::vector<std::string> NativeLibraries;
            std::vector<std::string> ExtraLinkerArgs;
            std::string LinkerChoice = "lld";
            std::string OutputPath;
            std::optional<std::string> KeepInitStubPath;
            std::optional<std::string> EmitStartupPlanPath;
            core::CancellationToken Cancel;
            bool VerifyOnly = false;
            bool StripSymbols = false;
            bool GcSections = true;
            bool Verbose = false;
            std::optional<std::string> LogFile;
            bool ShowHelp = false;
            bool ShowVersion = false;
    };

    struct LinkArtifact
    {
            std::string PackageName;
            std::array<std::uint8_t, 16> BuildUuid{};
            std::uint32_t RecordIndex = 0U;
            inkmeta::CompanionArtifactDesc Artifact;
            std::string AbsolutePath;
    };

    struct CoffExport
    {
            std::string FinalSymbolName;
            bool IsData = false;
    };

    struct NativeLinkCommand
    {
            target::TargetContext Target = target::TargetContext::native();
            LinkOutputKind Kind = LinkOutputKind::Executable;
            ResolvedNativeToolchain Toolchain;
            std::vector<LinkArtifact> PackageArtifacts;
            std::string InitStubObjectFile; // Non-empty only for Executable / DynamicLibrary.
            std::vector<std::string> ExtraObjectFiles;
            std::string RuntimeStaticLibPath;
            std::vector<std::string> CompilerSupportLibraries;
            std::vector<CoffExport> CoffExports;
            std::vector<std::string> NativeSearchDirs;
            std::vector<std::string> NativeLibraries;
            std::vector<std::vector<std::size_t>> RescanGroups;
            std::vector<std::string> ExtraLinkerArgs;
            std::string OutputPath; // Staged output path inside temp directory.
            std::string TempDir;
            codegen::DebugInfoLevel DebugInfo = codegen::DebugInfoLevel::None;
            std::optional<std::string> StagedSymbolPath;
            std::optional<std::string> FinalSymbolFileName;
            bool StripSymbols = false;
            bool GcSections = true;
    };

    class NativeLinkerInvoker
    {
        public:
            virtual ~NativeLinkerInvoker() = default;
            virtual std::expected<LinkStatus, core::Diagnostic> invokeLink(const NativeLinkCommand& Command, core::CancellationToken Cancel) = 0;
            virtual std::expected<void, core::Diagnostic> createStaticArchive(const target::TargetContext& Target, std::span<const LinkArtifact> PackageArtifacts, std::span<const std::string> ExtraObjects, std::string_view OutputArchivePath) = 0;
    };

    class DefaultLinkerInvokerFactory final
    {
        public:
            static std::expected<std::unique_ptr<NativeLinkerInvoker>, core::Diagnostic> create(std::string_view LinkerChoice, const ResolvedNativeToolchain& Toolchain);
            static std::expected<std::unique_ptr<NativeLinkerInvoker>, core::Diagnostic> createArchiver(const target::TargetContext& Target);
    };

    // Builds the platform command-line arguments for a NativeLinkCommand (shared by SubprocessLinkerInvoker and LldWorkerInvoker).
    std::expected<std::vector<std::string>, core::Diagnostic> buildNativeLinkerArguments(const NativeLinkCommand& Command, bool ForLldWorker);

    // Analyzes user static archives in Command.NativeLibraries for backward symbol references and populates RescanGroups.
    std::vector<std::vector<std::size_t>> analyzeNativeStaticLibraryRescan(const NativeLinkCommand& Command);

    // Verifies PE RSDS CodeView GUID/Age matches the companion PDB stream 1 header GUID/Age on Windows COFF.
    std::expected<void, core::Diagnostic> verifyPePdbDebugIdentityMatch(std::string_view PeImagePath, std::string_view PdbPath);

    // Verifies Mach-O LC_UUID load commands match between linked image and companion .dSYM DWARF binary.
    std::expected<void, core::Diagnostic> verifyMachODsymUuidMatch(std::string_view MachOImagePath, std::string_view DsymBundlePath);

    // Returns the canonical static archive file name for Target (e.g. ink_runtime.lib on MSVC, libink_runtime.a / libatomic.a on Unix & Windows-GNU).
    std::string staticArchiveFileName(const target::TargetContext& Target, std::string_view BaseName);

    // Verifies a static archive or object file matches Target arch/format/endianness and optionally contains a symbol table and required global symbols.
    std::expected<void, core::Diagnostic> verifyStaticArchiveForTarget(std::string_view ArchivePath, const target::TargetContext& Target, std::span<const std::string> RequiredSymbols = {}, bool RequireSymtab = false, core::DiagnosticKind FailureKind = core::DiagnosticKind::DriverSysrootNotFound);

    class ProgramLinker final
    {
        public:
            explicit ProgramLinker(core::DiagnosticEngine& Diagnostics);

            static std::expected<ProgramLinkRequest, core::Diagnostic> parseArguments(std::span<const std::string_view> Args, std::optional<std::filesystem::path> ExecutablePath = std::nullopt, core::DiagnosticOutputStyle* ParsedStyle = nullptr, core::ColorPolicy* ParsedColor = nullptr);
            static std::string buildHelpText();
            std::expected<ProgramLinkResult, core::Diagnostic> linkProgram(const ProgramLinkRequest& Request, NativeLinkerInvoker* CustomInvoker = nullptr);

        private:
            core::DiagnosticEngine& Diagnostics;
    };
} // namespace ink::toolchain::driver

#endif
