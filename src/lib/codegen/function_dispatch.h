#ifndef INK_CODEGEN_FUNCTION_DISPATCH_H
#define INK_CODEGEN_FUNCTION_DISPATCH_H

#include "ink/codegen/function_emitter.h"
#include "ink/core/support/macro_utils.h"

#include <llvm/IR/Constants.h>

#include <array>
#include <optional>

namespace ink::codegen
{
#define INK_POLL_STATUS(CName, CppName, Code) inline constexpr std::uint8_t CppName = Code;
#include "ink/runtime/coroutine_abi.def"
#undef INK_POLL_STATUS

    namespace gen_status
    {
#define INK_GEN_STATUS(CName, CppName, Code) inline constexpr std::uint8_t CppName = Code;
#include "ink/runtime/coroutine_abi.def"
#undef INK_GEN_STATUS
    } // namespace gen_status

    inline constexpr std::uint8_t Exhausted = gen_status::Exhausted;
    static_assert(Pending == 0 && Ready == 1 && Cancelled == 2 && Exhausted == 3);

    // Dispatch entries and executor helpers cross a C boundary. The raw
    // LLVM i8 type does not encode a target's unsigned extension rules.
    // Reuse the bound frame pointer to avoid interning types after Sema.
    inline std::optional<LoweredCallAbi> lowerDispatchAbi(AbiLowering& Abi, hir::TypeId FramePointer, const hir::NativeSignature& Signature)
    {
        const auto& Types = Abi.typeTable();
        INK_RETURN_IF(!Types.contains(FramePointer) || Types.get(FramePointer).Kind != hir::SemTypeKind::Pointer, std::nullopt);
        const auto Byte = Types.builtinInt(8U, hir::Signedness::Unsigned);
        using enum hir::NativeScalar;
        INK_RETURN_IF(Signature.Result != Void && Signature.Result != U8, std::nullopt);
        std::array<hir::SemFuncParam, hir::NativeSignature::MaxParams> Params{};
        const auto Count = Signature.paramCount();
        for (std::size_t Index = 0U; Index < Count; ++Index)
        {
            const auto Kind = Signature.Params[Index];
            INK_RETURN_IF(Kind != Pointer && Kind != U8, std::nullopt);
            Params[Index].Type = Kind == Pointer ? FramePointer : Byte;
        }
        return Abi.lowerCallSignature({.Abi = Signature.Abi, .Params = {Params.data(), Count}, .ReturnType = Signature.Result == Void ? Types.builtinVoid() : Byte}, false, {});
    }

    inline llvm::Value* byteAddress(llvm::Value* Base, std::uint64_t Offset, llvm::IRBuilder<>& Builder)
    {
        return Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), Base, Offset);
    }

    inline llvm::Value* readFlag(llvm::Value* Frame, unsigned Offset, llvm::IRBuilder<>& Builder)
    {
        return Builder.CreateICmpNE(Builder.CreateLoad(Builder.getInt8Ty(), byteAddress(Frame, Offset, Builder)), Builder.getInt8(0));
    }

    namespace dispatch
    {
        using enum hir::NativeScalar;
        inline constexpr hir::NativeSignature PollSignature{hir::AbiKind::C, U8, {Pointer, Pointer, Pointer}};
        inline constexpr hir::NativeSignature DestroySignature{hir::AbiKind::C, Void, {Pointer}};
        inline constexpr hir::NativeSignature SetActiveSignature{hir::AbiKind::C, Void, {Pointer, U8}};

        // A task uses the common prefix. Only a generator exposes SetActive.
        enum Slot : unsigned
        {
            PollOrResume,
            Destroy,
            SetActive,
            Count,
        };

        inline llvm::Constant* makeTable(llvm::Function* PollFn, llvm::Function* DestroyFn, llvm::Function* SetFn = nullptr)
        {
            std::array<llvm::Constant*, Count> Entries{};
            Entries[PollOrResume] = PollFn;
            Entries[Destroy] = DestroyFn;
            Entries[SetActive] = SetFn;
            return llvm::ConstantStruct::getAnon(PollFn->getContext(), {Entries.data(), SetFn ? Count : SetActive});
        }

        inline llvm::Value* loadSlot(llvm::Value* Table, Slot Index, llvm::IRBuilder<>& Builder)
        {
            const auto Width = Builder.GetInsertBlock()->getDataLayout().getPointerSize();
            return Builder.CreateLoad(Builder.getPtrTy(), Index == 0U ? Table : byteAddress(Table, Index * Width, Builder));
        }

        // InkPollContext starts with the wake token and owner pointers followed by the cancellation byte.
        inline llvm::Value* owner(llvm::Value* Context, llvm::IRBuilder<>& Builder)
        {
            const auto Width = Builder.GetInsertBlock()->getDataLayout().getPointerSize();
            return Builder.CreateLoad(Builder.getPtrTy(), byteAddress(Context, Width, Builder));
        }

        inline llvm::Value* cancelled(llvm::Value* Context, llvm::IRBuilder<>& Builder)
        {
            const auto Width = Builder.GetInsertBlock()->getDataLayout().getPointerSize();
            return readFlag(Context, Width * 2U, Builder);
        }
    } // namespace dispatch

    inline void writeFlag(llvm::Value* Frame, unsigned Offset, llvm::Value* Value, llvm::IRBuilder<>& Builder)
    {
        Builder.CreateStore(Builder.CreateZExtOrTrunc(Value, Builder.getInt8Ty()), byteAddress(Frame, Offset, Builder));
    }

    inline llvm::BasicBlock* newBlock(llvm::Function* Function, llvm::StringRef Name)
    {
        return llvm::BasicBlock::Create(Function->getContext(), Name, Function);
    }
} // namespace ink::codegen

#endif
