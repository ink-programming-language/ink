#ifndef INK_CODEGEN_PACKAGE_COMPILER_H
#define INK_CODEGEN_PACKAGE_COMPILER_H

#include "ink/codegen/backend_emitter.h"
#include "ink/codegen/codegen_options.h"
#include "ink/core/name/module_names.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/cancellation.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/inkmeta/build_types.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_session.h"
#include "ink/target/native_provider.h"
#include "ink/target/target_context.h"

#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ink::codegen
{
    struct DependencyInput
    {
            std::string ExpectedPackageName;
            std::string InkMetaPath;
            bool IsDirect = false;
    };

    struct FailedDependency
    {
            std::string ExpectedPackageName;
            std::string ManifestPath;
            std::string GenerationId;
    };

    using DependencySourceFallbackFn = std::function<std::expected<std::string, core::Diagnostic>(const FailedDependency& Failure)>;

    class PublicationPermit
    {
        public:
            virtual ~PublicationPermit() = default;
    };

    using AcquirePublicationPermitFn = std::function<std::unique_ptr<PublicationPermit>(const inkmeta::PackageStoreRegistry& Mounted)>;
    using BuildCompanionArchiveFn = std::function<std::expected<void, core::Diagnostic>(std::string_view ObjectPath, std::string_view ArchivePath)>;

    class PackageOutputSink
    {
        public:
            virtual ~PackageOutputSink() = default;
            virtual bool onTokens(const frontend::tokenizer::TokenizedBuffer& Tokens) = 0;
            virtual bool onPreprocessed(const frontend::preprocessor::PreprocessedBuffer& Tokens) = 0;
            virtual bool onParsed(const frontend::parser::ParsedUnit& Unit) = 0;
            virtual bool onChecked(sema::SemaSession& Session, const sema::SemaCompileOutput& Output) = 0;
            virtual void discardAttempt() noexcept = 0;
    };

    struct PackageSourceInput
    {
            std::string FilePath;
            std::string CanonicalModulePath;
            bool IsDirectoryMod = false;
    };

    struct PackageBuildOptions
    {
            std::string PackageName;
            std::string PackageSemVer = std::string(core::DefaultPackageSemVer);
            std::string PackageRootDir;
            std::vector<std::string> SourceFilePaths;
            // Optional explicit source mapping; when empty, derived from SourceFilePaths + PackageRootDir.
            std::vector<PackageSourceInput> SourceInputs;
            std::vector<DependencyInput> Dependencies;
            std::vector<target::NativeProviderSpec> NativeProviders;
            core::CancellationToken Cancel;
            inkmeta::PackageResourceRootMap DependencyResourceRoots;
            DependencySourceFallbackFn DependencySourceFallback;
            AcquirePublicationPermitFn AcquirePublicationPermit;
            target::TargetContext Target = target::TargetContext::native();
            std::string NormalizedTriple;
            frontend::preprocessor::PreprocessorStandardOptions PreprocOptions;
            sema::SemaSessionOptions SessionOptions;
            std::shared_ptr<const sema::LintRegistry> Lints;
            core::SemaConfigLimits Limits;
            bool EnableIncremental = true;
            bool PublishPackage = true;
            BuildCompanionArchiveFn BuildCompanionArchive;
            PackageOutputSink* IntermediateOutputs = nullptr;
            BackendOutputPaths BackendOutputs;
            DebugInfoLevel DebugInfo = DebugInfoLevel::None;
            CodeGenOptLevel OptLevel = CodeGenOptLevel::O2;
            RelocModelKind RelocModel = RelocModelKind::Default;
            CodeModelKind CodeModel = CodeModelKind::Default;
            std::string OutputInkMetaPath;
            std::string OutputCodeArtifactPath;
    };

    struct PackageBuildResult
    {
            bool Succeeded = false;
            bool ReusedIncrementalCache = false;
            bool NeedsReschedule = false;
            bool Cancelled = false;
            bool IoFailure = false;
            std::unique_ptr<inkmeta::PackageStoreRegistry> PinnedPackages;
            const inkmeta::PackageMetadataStore* PublishedPackage = nullptr;
            std::optional<inkmeta::BackendBuildKey> BuildKey;
            std::string EmittedLlvmIr;
            std::vector<inkmeta::CompilerSupportRef> RequiredCompilerSupport;
            std::vector<inkmeta::CompilerSupportRef> AssemblyCompilerSupport;
    };

    class PackageCompiler final
    {
        public:
            explicit PackageCompiler(frontend::FrontendContext& Frontend);

            PackageBuildResult compilePackage(const PackageBuildOptions& Options);

        private:
            frontend::FrontendContext& Frontend;
    };
} // namespace ink::codegen

#endif
