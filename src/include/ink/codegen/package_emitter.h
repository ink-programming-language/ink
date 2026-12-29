#ifndef INK_CODEGEN_PACKAGE_EMITTER_H
#define INK_CODEGEN_PACKAGE_EMITTER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/inkmeta/build_types.h"
#include "ink/inkmeta/package_metadata_store.h"

#include <llvm/IR/Module.h>

#include <expected>
#include <span>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class SymbolMangler;
    struct CompactSymbol;
    struct SemaCompileOutput;
} // namespace ink::sema

namespace ink::codegen
{
    class DebugInfoEmitter;

    std::expected<void, core::Diagnostic> validateCompactSymbols(std::span<const sema::CompactSymbol> Symbols);

    std::expected<void, core::Diagnostic> emitCheckedModules(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, std::span<const inkmeta::NativeProviderBinding> NativeImports = {}, DebugInfoEmitter* DebugInfo = nullptr, std::vector<inkmeta::GeneratedLinkSymbol>* OutGeneratedSymbols = nullptr);
} // namespace ink::codegen

#endif
