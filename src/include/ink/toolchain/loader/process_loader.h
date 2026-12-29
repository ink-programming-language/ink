#ifndef INK_TOOLCHAIN_LOADER_PROCESS_LOADER_H
#define INK_TOOLCHAIN_LOADER_PROCESS_LOADER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/target/target_context.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ink::toolchain::loader
{
    struct SymbolKey
    {
            std::string FinalSymbolName;
    };

    struct LoadBatch
    {
            target::TargetContext Target = target::TargetContext::native();
            std::unique_ptr<inkmeta::PackageStoreRegistry> NewPackages;
            std::vector<std::string> NativeLibraries;
            // Optional callback executed during startup right before atomic snapshot publication (for concurrency/reentrancy tests).
            std::function<void()> OnBeforePublish;
    };

    class ProcessLoader final
    {
        public:
            // Verify an independent package set and its relocation kinds without mapping or publishing code.
            static std::expected<std::vector<SymbolKey>, core::Diagnostic> validate(const LoadBatch& Batch);
            std::expected<void, core::Diagnostic> loadInitial(LoadBatch&& Batch);
            std::expected<void, core::Diagnostic> append(LoadBatch&& Batch);
            std::optional<std::uintptr_t> lookup(SymbolKey Key) const;
            std::expected<void, core::Diagnostic> shutdown();
    };
} // namespace ink::toolchain::loader

#endif
