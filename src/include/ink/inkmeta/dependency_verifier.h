#ifndef INK_INKMETA_DEPENDENCY_VERIFIER_H
#define INK_INKMETA_DEPENDENCY_VERIFIER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/inkmeta/build_types.h"
#include "ink/inkmeta/inkmeta_serializer.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/session/query_key.h"
#include "ink/sema/session/sema_session.h"

#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace ink::inkmeta
{
    struct DecodedBuildInputs;

    class InkMetaDependencyVerifier final
    {
        public:
            InkMetaDependencyVerifier(sema::SemaSession& Session, const PackageResourceRootMap& ResourceRoots, const PackageStoreRegistry& CurrentDependencies);

            // Returns false on cache miss; returns MetaError on corruption or incompatible published dependency.
            std::expected<bool, MetaError> verifyTargetAndPreprocCompatibility(const PackageMetadataStore& Store, bool IsSamePackageIncrementalReuse) const;
            std::expected<bool, MetaError> verifyBuildInputs(const PackageMetadataStore& Store, const BuildInputSummary& CurrentInputs, const std::unordered_map<std::string, bool>& CurrentEffectiveFeatures) const;
            std::expected<bool, MetaError> verifyExternalFileDependencies(const PackageMetadataStore& Store, std::span<const LocalRef> FileDepRefs) const;
            std::expected<bool, MetaError> verifyCachedQueryDependencies(PackageMetadataStore& Store, const sema::QueryKey& Key) const;
            std::expected<bool, MetaError> canReuseCodeArtifact(const PackageMetadataStore& Store, const BackendBuildKey& Backend, CompanionArtifactKind ArtifactKind) const;
            std::expected<std::optional<std::vector<core::Diagnostic>>, MetaError> restoreSemanticWarnings(PackageMetadataStore& Store) const;

        private:
            std::expected<const DecodedBuildInputs*, MetaError> inputsFor(const PackageMetadataStore& Store) const;
            mutable std::shared_ptr<const DecodedBuildInputs> CachedInputs;
            sema::SemaSession& Session;
            const PackageResourceRootMap& ResourceRoots;
            const PackageStoreRegistry& CurrentDependencies;
    };
} // namespace ink::inkmeta

#endif
