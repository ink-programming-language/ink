#ifndef INK_CODEGEN_GLOBAL_DATA_EMITTER_H
#define INK_CODEGEN_GLOBAL_DATA_EMITTER_H

#include "ink/codegen/abi_lowering.h"
#include "ink/codegen/package_emitter.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/types/symbol_mangler.h"

#include <llvm/IR/Constant.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Module.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ink::sema
{
    struct ComptimeValue;
} // namespace ink::sema

namespace ink::codegen
{
    class GlobalDataEmitter final
    {
        public:
            GlobalDataEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, AbiLowering& Abi, const sema::RuntimeReflectPlan& ReflectPlan);

            llvm::GlobalVariable* getOrDeclareGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Public);
            llvm::GlobalVariable* emitGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility = frontend::ast::VisibilityKind::Public);
            llvm::Constant* emitStaticStringConstant(std::string_view Utf8Text);
            llvm::Type* planInitializerType(hir::ConstValId ValId, hir::TypeId ExpectedType);
            llvm::Constant* lowerConstantValue(hir::ConstValId ValId, hir::TypeId ExpectedType);

            static llvm::GlobalValue::LinkageTypes toLlvmLinkage(sema::MachineLinkageKind Linkage) noexcept;
            static void applyVisibilityAndComdat(llvm::Module& Mod, llvm::GlobalObject& Obj, sema::MachineLinkageKind Linkage, bool IsExplicitFfi, frontend::ast::VisibilityKind SourceVisibility);

        private:
            friend std::expected<void, core::Diagnostic> emitCheckedModules(llvm::Module&, sema::SemaSession&, const sema::SymbolMangler&, const sema::SemaCompileOutput&, std::span<const inkmeta::NativeProviderBinding>);
            bool emitGlobalInitializer(llvm::GlobalVariable& Declaration, const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage);
            llvm::Type* planInitializerType(const sema::ComptimeValue& Value, hir::TypeId ExpectedType);
            llvm::Constant* lowerMaterializedConst(const sema::ComptimeValue& Value, hir::TypeId ExpectedType, llvm::Type* PlannedType);
            llvm::Constant* lowerAggregate(const sema::ComptimeValue& Value, hir::TypeId ExpectedType, llvm::Type* PlannedType);
            llvm::Constant* globalAddress(hir::DefId GlobalDef, const hir::MonomorphKey* Host, std::uint64_t ByteOffset);

            llvm::Module& LlvmMod;
            sema::SemaSession& Session;
            const sema::SymbolMangler& Mangler;
            AbiLowering& Abi;
            const sema::RuntimeReflectPlan& ReflectPlan;
            std::unordered_map<std::string, llvm::Constant*> StaticStringCache;
            std::uint64_t NextStringId = 0;
    };
} // namespace ink::codegen

#endif
