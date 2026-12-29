#ifndef INK_CODEGEN_BACKEND_EMITTER_H
#define INK_CODEGEN_BACKEND_EMITTER_H

#include "ink/codegen/codegen_options.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/inkmeta/build_types.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/target/target_context.h"

#include <llvm/IR/Module.h>
#include <llvm/Target/TargetMachine.h>

#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class SymbolMangler;
    struct SemaCompileOutput;
} // namespace ink::sema

namespace ink::codegen
{
    struct BackendOptions
    {
            target::TargetContext Target = target::TargetContext::native();
            std::string NormalizedTriple;
            std::optional<std::string> CompilerVersion;
            std::vector<inkmeta::NativeProviderBinding> NativeProviders;
            CodeGenOptLevel OptLevel = CodeGenOptLevel::O0;
            RelocModelKind RelocModel = RelocModelKind::Default;
            CodeModelKind CodeModel = CodeModelKind::Default;
            DebugInfoLevel DebugInfo = DebugInfoLevel::None;
    };

    // Borrowed for one emission. Handwritten LLVM modules have no sealed package.
    struct PackageSymbols
    {
            const sema::SemaSession& Session;
            const sema::SemaCompileOutput& Output;

            [[nodiscard]] bool isSealedForSession() const noexcept;
    };

    struct BackendOutputPaths
    {
            std::filesystem::path ObjectFilePath;
            std::optional<std::filesystem::path> LlvmIrPath;
            std::optional<std::filesystem::path> BitcodePath;
            std::optional<std::filesystem::path> AsmPath;
            bool CaptureLlvmIr = false;
    };

    struct BackendEmitResult
    {
            bool Succeeded = false;
            inkmeta::BackendBuildKey BuildKey;
            std::string EmittedLlvmIr;
            std::vector<inkmeta::CompilerSupportRef> RequiredCompilerSupport;
            std::vector<inkmeta::CompilerSupportRef> AssemblyCompilerSupport;
            std::vector<inkmeta::GeneratedLinkSymbol> GeneratedSymbols;
    };

    // Cancellation before artifact emission returns an empty, unsuccessful result.
    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine = nullptr);
    std::expected<BackendEmitResult, core::Diagnostic> emitCheckedPackage(std::string_view PackageName, sema::SemaSession& Session, const sema::SemaCompileOutput& Output, const BackendOptions& Options, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine = nullptr);

    class BackendEmitter final
    {
        public:
            static std::expected<std::unique_ptr<BackendEmitter>, core::Diagnostic> create(const BackendOptions& Options, const PackageSymbols* Symbols = nullptr);
            ~BackendEmitter();

            BackendEmitter(const BackendEmitter&) = delete;
            BackendEmitter& operator=(const BackendEmitter&) = delete;

            const BackendOptions& options() const noexcept;
            auto& targetMachine(this auto&& Self) noexcept
            {
                return std::forward_like<decltype(Self)&>(*Self.Machine);
            }

            inkmeta::BackendBuildKey buildKey() const;

            void configureModule(llvm::Module& Mod) const;
            void runMiddleEndOptimizations(llvm::Module& Mod, core::DiagnosticEngine* DiagEngine = nullptr) const;
            std::expected<BackendEmitResult, core::Diagnostic> emitAotObjectFile(llvm::Module& Mod, const BackendOutputPaths& Paths, core::DiagnosticEngine* DiagEngine = nullptr, const PackageSymbols* Symbols = nullptr) const;

            static std::string printModuleIr(const llvm::Module& Mod);

        private:
            BackendEmitter(BackendOptions Options, std::unique_ptr<llvm::TargetMachine> Machine);

            BackendOptions Options;
            std::unique_ptr<llvm::TargetMachine> Machine;
    };
} // namespace ink::codegen

#endif
