#ifndef INK_INKMETA_INKMETA_SERIALIZER_H
#define INK_INKMETA_INKMETA_SERIALIZER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/inkmeta/build_types.h"
#include "ink/inkmeta/container_writer.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::inkmeta
{
    struct BuildInputSummary
    {
            std::vector<std::pair<std::string, core::Sha256Digest>> SourceFiles;
            std::vector<std::pair<std::string, std::string>> PackageRoots;
            std::vector<std::pair<std::string, std::string>> SessionOptions;
            std::vector<std::pair<std::string, sema::PackageFilePermission>> PackageFileAccess;
            std::vector<core::LintOverrideEntry> LintOverrides;
            std::vector<std::pair<std::string, std::uint64_t>> Limits;
            bool IncludeDependenciesSection = true;
    };

    class InkMetaSerializer final
    {
        public:
            InkMetaSerializer(sema::SemaSession& Session, const sema::SemaCompileOutput& CompileOutput, const sema::SymbolMangler& Mangler);

            std::expected<PackageMetadataStore*, MetaError> emitPackageMetadata(std::string_view PackageName, std::span<const sema::ModuleId> PackageModules, PackagePublication& Publication, CompanionArtifactKind ArtifactKind, const BackendBuildKey& Backend, const std::unordered_map<std::string, bool>& EffectiveFeatures, std::span<const core::Diagnostic> CommittedWarnings, std::span<const GeneratedLinkSymbol> GeneratedSymbols, std::span<const CompilerSupportRef> RequiredCompilerSupport, std::span<const NativeProviderBinding> NativeImports, PackageStoreRegistry& Registry, const BuildInputSummary* Inputs = nullptr);

        private:
            struct Impl;

            sema::SemaSession& Session;
            const sema::SemaCompileOutput& CompileOutput;
            const sema::SymbolMangler& Mangler;
    };
} // namespace ink::inkmeta

#endif
