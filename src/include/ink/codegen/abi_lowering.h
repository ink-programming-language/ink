#ifndef INK_CODEGEN_ABI_LOWERING_H
#define INK_CODEGEN_ABI_LOWERING_H

#include "ink/hir/layout.h"
#include "ink/hir/target_abi.h"
#include "ink/hir/target_helpers.h"
#include "ink/hir/types.h"

#include <llvm/IR/CallingConv.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Type.h>

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::codegen
{
    // Prefix explicit FFI symbol names with LLVM's literal '\01' marker so LLVM's target mangler does not double-decorate TargetContext::decorateExternalSymbol output.
    std::string formatAotLlvmGlobalName(std::string_view MangledName, bool IsExplicitFfiSymbol);

    struct LoweredArgMapping
    {
            std::uint32_t FirstLlvmArgIndex = 0;
            std::uint32_t LlvmArgCount = 0;
            hir::LoweredParamRole Role = hir::LoweredParamRole::DirectScalarOrPtr;
            std::vector<llvm::Type*> CoercedTypes;
    };

    struct LoweredFuncAbi
    {
            hir::PhysicalFuncAbi Physical;
            llvm::CallingConv::ID CallingConv = llvm::CallingConv::C;
            llvm::FunctionType* LlvmFuncType = nullptr;
            llvm::Type* ReturnCoercedType = nullptr;
            bool HasSretParam = false;
            bool HasClosureEnvParam = false;
            std::uint32_t SretArgIndex = 0;
            std::uint32_t ClosureEnvArgIndex = 0;
            std::vector<LoweredArgMapping> ParamMappings;
    };

    struct LoweredCallAbi
    {
            LoweredFuncAbi Fixed;
            std::vector<hir::PhysicalParam> VariadicParams;
            std::vector<LoweredArgMapping> VariadicMappings;
    };

    class AbiLowering final
    {
        public:
            AbiLowering(llvm::LLVMContext& LlvmCtx, const hir::TypeTable& Types, const hir::LayoutTable& Layouts);

            llvm::LLVMContext& llvmContext() const noexcept;
            const hir::TypeTable& typeTable() const noexcept;
            const hir::LayoutTable& layoutTable() const noexcept;
            const target::TargetContext& target() const noexcept;

            llvm::Type* lowerStorageType(hir::TypeId Type);
            llvm::Type* lowerPhysicalType(const hir::PhysicalType& Phys);
            llvm::Type* pointerSizedIntType() const;

            static llvm::FunctionType* nativeFunctionType(llvm::LLVMContext& Context, const hir::NativeSignature& Signature, unsigned PointerBits);
            static bool matchesNativeSignature(const llvm::GlobalValue& Value, const hir::NativeSignature& Signature, unsigned PointerBits);
            static llvm::CallingConv::ID toLlvmCallingConv(hir::AbiKind Abi) noexcept;

            std::optional<LoweredFuncAbi> lowerFunctionSignature(const hir::SemFuncSig& Sig, bool HasClosureEnvParam = false);
            std::optional<LoweredCallAbi> lowerCallSignature(const hir::SemFuncSig& Sig, std::span<const hir::TypeId> PromotedVariadicArgTypes, bool HasClosureEnvParam = false);

            void applyFunctionAttributes(llvm::Function& Fn, const LoweredFuncAbi& Abi) const;
            void applyCallAttributes(llvm::CallBase& Call, const LoweredCallAbi& Abi) const;

            bool isBoolCAbiScalar(hir::TypeId InkType, const hir::PhysicalParam& ParamAbi) const noexcept;
            bool isBoolCAbiReturn(hir::TypeId InkRetType, const hir::PhysicalFuncAbi& FuncAbi) const noexcept;

        private:
            bool hasStorageTypes(const hir::SemFuncSig& Sig, std::span<const hir::TypeId> VariadicTypes);
            std::optional<LoweredFuncAbi> lowerFixed(hir::PhysicalFuncAbi Physical);

            llvm::LLVMContext& LlvmCtx;
            const hir::TypeTable& Types;
            const hir::LayoutTable& Layouts;
            hir::TargetAbiClassifier Classifier;
            std::unordered_map<std::uint32_t, llvm::Type*> StorageTypeCache;
    };
} // namespace ink::codegen

#endif
