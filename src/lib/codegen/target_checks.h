#ifndef INK_LIB_CODEGEN_TARGET_CHECKS_H
#define INK_LIB_CODEGEN_TARGET_CHECKS_H

#include "ink/llvm_target/triple.h"

#include <llvm/IR/DataLayout.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Type.h>

namespace ink::codegen
{
    inline bool matchesTargetLayout(const target::TargetContext& Target, const llvm::DataLayout& Layout, llvm::LLVMContext& Context)
    {
        return Layout.getPointerSizeInBits() == static_cast<unsigned>(Target.pointerWidth()) && Layout.isLittleEndian() == (Target.byteOrder() == target::ByteOrder::LittleEndian) && Layout.getPointerABIAlignment(0).value() == Target.pointerAlignment() && Layout.getABITypeAlign(llvm::Type::getInt64Ty(Context)).value() == Target.integerAlignment(64U) && Layout.getABITypeAlign(llvm::Type::getDoubleTy(Context)).value() == Target.floatAlignment(64U);
    }

    inline bool matchesConfiguredTarget(const target::TargetContext& Target, const llvm::Module& Module)
    {
        return llvm_target::matchesTargetTriple(Target, Module.getTargetTriple().str()) && !Module.getDataLayout().isDefault() && matchesTargetLayout(Target, Module.getDataLayout(), Module.getContext());
    }
} // namespace ink::codegen

#endif
