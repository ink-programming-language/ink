#ifndef INK_CODEGEN_DEBUG_INFO_EMITTER_H
#define INK_CODEGEN_DEBUG_INFO_EMITTER_H

#include "ink/codegen/codegen_options.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_session.h"

#include <llvm/IR/DIBuilder.h>
#include <llvm/IR/DebugInfoMetadata.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Value.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ink::codegen
{
    class DebugInfoEmitter final
    {
        public:
            DebugInfoEmitter(llvm::Module& Mod, const sema::SemaSession& Session, DebugInfoLevel Level, bool IsOptimized, std::string_view ProducerName = "inkc");
            ~DebugInfoEmitter();

            DebugInfoEmitter(const DebugInfoEmitter&) = delete;
            DebugInfoEmitter& operator=(const DebugInfoEmitter&) = delete;

            bool enabled() const noexcept
            {
                return Level != DebugInfoLevel::None && Builder != nullptr;
            }

            DebugInfoLevel level() const noexcept
            {
                return Level;
            }

            bool isFull() const noexcept
            {
                return Level == DebugInfoLevel::Full && Builder != nullptr;
            }

            llvm::DIFile* getOrCreateFile(core::SourceId Source);
            llvm::DISubprogram* attachFunction(llvm::Function& Fn, const hir::HirFuncBody& Body);
            llvm::DISubprogram* attachSyntheticFunction(llvm::Function& Fn, std::string_view Name, core::SourceId Source, core::SourceRange Span);
            void attachGlobalVariable(llvm::GlobalVariable& GV, const hir::HirGlobalVar& Global);
            llvm::DILocation* locationFor(llvm::DIScope* Scope, core::SourceId Source, core::SourceRange Span, hir::HirOriginId Origin = {});
            llvm::DIType* getOrCreateType(hir::TypeId Type);
            void declareLocal(llvm::DIScope* Scope, llvm::Value* Storage, std::string_view Name, hir::TypeId Type, core::SourceId Source, core::SourceRange Span, std::uint32_t ArgNo, llvm::IRBuilder<>& IrBuilder);
            void finalize();

        private:
            struct LineCol
            {
                    unsigned Line = 1U;
                    unsigned Column = 1U;
            };

            LineCol resolveLineColumn(core::SourceId Source, core::SourceRange Span) const noexcept;
            llvm::DIScope* getOrCreateModuleScope(sema::ModuleId Module);
            llvm::DISubroutineType* createSubroutineType(const hir::SemFuncSig& Sig);
            llvm::DIType* u8DebugType();
            llvm::DIType* usizeDebugType();
            llvm::DIType* voidPtrDebugType();
            llvm::DIType* createTypeImpl(hir::TypeId Type);

            llvm::Module& Mod;
            const sema::SemaSession& Session;
            DebugInfoLevel Level = DebugInfoLevel::None;
            std::unique_ptr<llvm::DIBuilder> Builder;
            llvm::DICompileUnit* CompileUnit = nullptr;
            llvm::DIFile* FallbackFile = nullptr;
            llvm::DIType* CachedU8Type = nullptr;
            llvm::DIType* CachedUSizeType = nullptr;
            llvm::DIType* CachedVoidPtrType = nullptr;
            std::unordered_map<std::uint32_t, llvm::DIFile*> FilesBySourceId;
            std::unordered_map<std::uint32_t, llvm::DIScope*> ScopesByModuleId;
            std::unordered_map<std::string, llvm::DIScope*> ScopesByNamespacePath;
            std::unordered_map<std::uint32_t, llvm::DIType*> TypesById;
            bool Finalized = false;
    };
} // namespace ink::codegen

#endif
