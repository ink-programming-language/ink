#ifndef INK_LIB_CODEGEN_TARGET_CHECKS_H
#define INK_LIB_CODEGEN_TARGET_CHECKS_H

#include "ink/core/support/macro_utils.h"
#include "ink/llvm_target/triple.h"

#include <llvm/IR/DataLayout.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Type.h>

namespace ink::codegen
{
    inline bool matchesTargetLayout(const target::TargetContext& Target, const llvm::DataLayout& Layout, llvm::LLVMContext& Context)
    {
        INK_RETURN_IF(Layout.getPointerSizeInBits() != static_cast<unsigned>(Target.pointerWidth()) || Layout.getPointerABIAlignment(0).value() != Target.pointerAlignment(), false);
        INK_RETURN_IF(Layout.isLittleEndian() != (Target.byteOrder() == target::ByteOrder::LittleEndian), false);
        auto* Integer = llvm::Type::getInt64Ty(Context);
        auto* Float = llvm::Type::getDoubleTy(Context);
        return Layout.getABITypeAlign(Integer).value() == Target.integerAlignment(Integer->getScalarSizeInBits()) && Layout.getABITypeAlign(Float).value() == Target.floatAlignment(Float->getScalarSizeInBits());
    }

    inline bool matchesConfiguredTarget(const target::TargetContext& Target, const llvm::Module& Module)
    {
        return llvm_target::matchesTargetTriple(Target, Module.getTargetTriple().str()) && !Module.getDataLayout().isDefault() && matchesTargetLayout(Target, Module.getDataLayout(), Module.getContext());
    }
} // namespace ink::codegen

#endif
