#ifndef INK_CODEGEN_COMPILER_SUPPORT_TRACKER_H
#define INK_CODEGEN_COMPILER_SUPPORT_TRACKER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/inkmeta/build_types.h"
#include "ink/target/target_context.h"

#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/ADT/StringRef.h>
#include <llvm/IR/Constant.h>
#include <llvm/IR/GlobalValue.h>
#include <llvm/IR/LegacyPassManager.h>
#include <llvm/IR/Module.h>

#include <map>
#include <memory>
#include <optional>
#include <string>

namespace ink::codegen
{
    struct PackageSymbols;

    struct SupportTracker
    {
            const target::TargetContext& Target;
            const llvm::Module& Module;
            std::map<std::string, inkmeta::CompilerSupportRef> Refs;
            std::string Error;
            const PackageSymbols* Symbols = nullptr;
            std::optional<core::Diagnostic> Conflict;

            void record(llvm::StringRef Name, const llvm::GlobalValue* Value = nullptr);
            void recordInitializer(const llvm::Constant& Init);

        private:
            void recordInitializerImpl(const llvm::Constant& Init, llvm::SmallPtrSetImpl<const llvm::Constant*>& Visited);
    };

    // LLVM 22's file pipeline ends with the target-specific printer and FreeMachineFunction.
    // Hold back the last function pass until this boundary is known, without relying on target-private pass IDs.
    class EmissionPipeline final : public llvm::legacy::PassManager
    {
        public:
            explicit EmissionPipeline(SupportTracker& Tracker);

            void add(llvm::Pass* Pass) override;

            bool Installed = false;

        private:
            SupportTracker& Tracker;
            std::unique_ptr<llvm::Pass> Pending;
            std::unique_ptr<llvm::Pass> FreePass;
    };
} // namespace ink::codegen

#endif
