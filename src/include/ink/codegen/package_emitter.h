#ifndef INK_CODEGEN_PACKAGE_EMITTER_H
#define INK_CODEGEN_PACKAGE_EMITTER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/inkmeta/build_types.h"

#include <llvm/IR/Module.h>

#include <expected>
#include <span>

namespace ink::sema
{
    class SemaSession;
    class SymbolMangler;
    struct SemaCompileOutput;
} // namespace ink::sema

namespace ink::codegen
{
    std::expected<void, core::Diagnostic> emitCheckedModules(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, const sema::SemaCompileOutput& Output, std::span<const inkmeta::NativeProviderBinding> NativeImports = {});
} // namespace ink::codegen

#endif
