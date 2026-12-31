#include "ink/codegen/function_emitter.h"

#include "function_dispatch.h"
#include "function_storage.h"
#include "local_name_allocator.h"
#include "ink/codegen/debug_info_emitter.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/Constants.h>
#include <llvm/Support/SaveAndRestore.h>

#include <vector>

namespace ink::codegen
{
    bool FunctionEmitter::emitGeneratorNext(const hir::HirGeneratorNextExpr& Next, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        const auto Invalid = [&](const char* Reason)
        {
            fail(Next, Reason);
            return false;
        };
        const auto* Task = Session.findFunctionDetail(Next.TaskCtor.MethodDef, Next.TaskCtor.InstanceKey);
        const auto* Empty = Session.findFunctionDetail(Next.EmptyCtor.MethodDef, Next.EmptyCtor.InstanceKey);
        const auto* Value = Session.findFunctionDetail(Next.ValueCtor.MethodDef, Next.ValueCtor.InstanceKey);
        INK_RETURN_IF(!Task || !Empty || !Value || !Dest.Address || Next.SelfSlot.Index >= ActiveBody->LocalSlots.size(), Invalid("incomplete generator next adapter"));
        const auto& TaskSig = Task->Signature.CanonicalSig;
        const auto& EmptySig = Empty->Signature.CanonicalSig;
        const auto& ValueSig = Value->Signature.CanonicalSig;
        INK_RETURN_IF(TaskSig.Params.size() != 2U || !EmptySig.Params.empty() || ValueSig.Params.size() != 1U, Invalid("invalid generator next constructors"));
        const auto& Types = Session.typeTable();
        const auto& Self = Types.get(ActiveBody->LocalSlots[Next.SelfSlot.Index].Type);
        INK_RETURN_IF(Self.Kind != hir::SemTypeKind::Reference || Self.IsConstQual || !Types.isGeneratorInstance(Self.ElementType, hir::GeneratorKind::Async), Invalid("next requires a borrowed asynchronous generator"));
        const auto* Key = Types.get(Self.ElementType).InstanceKey;
        const auto* TaskKey = Types.isTaskInstance(Next.type()) ? Types.get(Next.type()).InstanceKey : nullptr;
        INK_RETURN_IF(!Key || Key->CanonicalArgs.size() != 1U || !Key->CanonicalArgs.front().isType() || !TaskKey || TaskKey->CanonicalArgs.size() != 1U || !TaskKey->CanonicalArgs.front().isType(), Invalid("invalid generator next instance"));
        const auto Optional = TaskKey->CanonicalArgs.front().typeArg();
        const auto Initializes = [&](const hir::SemFuncSig& Sig, hir::TypeId Owner)
        {
            INK_RETURN_IF(Sig.Abi != hir::AbiKind::Ink || Sig.IsCVariadic || Sig.ReturnType != Types.builtinVoid() || !Types.contains(Sig.ReceiverType), false);
            const auto& Receiver = Types.get(Sig.ReceiverType);
            return Receiver.Kind == hir::SemTypeKind::Reference && !Receiver.IsConstQual && Receiver.ElementType == Owner;
        };
        INK_RETURN_IF(!Initializes(TaskSig, Next.type()) || !Initializes(EmptySig, Optional) || !Initializes(ValueSig, Optional) || ValueSig.Params.front().Type != Key->CanonicalArgs.front().typeArg(), Invalid("mismatched generator next constructor types"));
        const auto* Layout = Session.layoutTable().findLayout(Self.ElementType);
        INK_RETURN_IF(!Layout || Layout->Fields.size() != 2U, Invalid("invalid asynchronous generator layout"));
        const auto Element = ValueSig.Params.front().Type;
        auto* Storage = Abi.lowerStorageType(Element);
        INK_RETURN_IF(!Storage || !Storage->isSized(), Invalid("missing yielded element storage"));
        const auto TaskCall = Abi.lowerCallSignature(TaskSig, false, {});
        const auto EmptyCall = Abi.lowerCallSignature(EmptySig, false, {});
        const auto ValueCall = Abi.lowerCallSignature(ValueSig, false, {});
        const auto FramePointer = Layout->Fields.front().FieldType;
        const auto Poll = lowerDispatchAbi(Abi, FramePointer, dispatch::PollSignature);
        const auto Destroy = lowerDispatchAbi(Abi, FramePointer, dispatch::DestroySignature);
        const auto Set = lowerDispatchAbi(Abi, FramePointer, dispatch::SetActiveSignature);
        auto* Allocate = getOrDeclareRuntime(hir::runtime::HeapAlloc);
        auto* Free = getOrDeclareRuntime(hir::runtime::HeapFree);
        auto* GroupsExit = getOrDeclareRuntime(hir::runtime::GroupsCheckExit);
        INK_RETURN_IF(!TaskCall || !EmptyCall || !ValueCall || !Poll || !Destroy || !Set || !Allocate || !Free || !GroupsExit, Invalid("invalid generator next ABI"));
        const auto Get = [&](hir::ResolvedMethodRef Method, const hir::SemFuncSig& Sig)
        {
            return getOrDeclareFunction(Method.MethodDef, Method.InstanceKey, Sig, sema::MachineLinkageKind::ExternalDecl);
        };
        auto* Wrap = Get(Next.TaskCtor, TaskSig);
        auto* None = Get(Next.EmptyCtor, EmptySig);
        auto* Some = Get(Next.ValueCtor, ValueSig);
        INK_RETURN_IF(!Wrap || !None || !Some || Wrap->arg_size() != 3U || None->arg_size() != 1U || !ValueCall->Fixed.ReceiverMapping || ValueCall->Fixed.ParamMappings.size() != 1U, Invalid("invalid generator next constructor ABI"));

        auto* Ptr = Builder.getPtrTy();
        const auto Width = LlvmMod.getDataLayout().getPointerSize();
        const auto Align = LlvmMod.getDataLayout().getPointerABIAlignment(0);
        // The task borrows the frame and dispatch pointers, never the receiver
        // slot. Outstanding and Started distinguish discard from cancellation.
        const auto Outstanding = Width * 2U;
        const auto Started = Outstanding + 1U;
        const hir::TypeLayout TaskFrame{.ByteSize = llvm::alignTo(Started + 1U, Align), .ByteAlign = Align.value()};
        const std::string_view RawHostName = ActiveFunction->getName();
        const std::string BaseName(!RawHostName.empty() && RawHostName.front() == '\x01' ? RawHostName.substr(1U) : RawHostName);
        const auto AllocLocal = [&](std::string_view Suffix) -> std::string
        {
            return Globals.localNames().allocate(BaseName + std::string(Suffix));
        };
        const auto Make = [&](std::string_view Suffix, const LoweredFuncAbi& Signature)
        {
            auto* Fn = llvm::Function::Create(Signature.LlvmFuncType, llvm::GlobalValue::InternalLinkage, AllocLocal(Suffix), &LlvmMod);
            Abi.applyFunctionAttributes(*Fn, Signature);
            return Fn;
        };
        auto* PollFn = Make(".next.poll", Poll->Fixed);
        auto* DestroyFn = Make(".next.destroy", Destroy->Fixed);
        auto* Table = dispatch::makeTable(PollFn, DestroyFn);
        auto* Dispatch = new llvm::GlobalVariable(LlvmMod, Table->getType(), true, llvm::GlobalValue::InternalLinkage, Table, AllocLocal(".next.dispatch"));
        const auto SetActive = [&](llvm::IRBuilder<>& Ir, llvm::Value* Frame, llvm::Value* Vtable, bool Acquire)
        {
            auto* Entry = dispatch::loadSlot(Vtable, dispatch::SetActive, Ir);
            auto* Call = Ir.CreateCall(Set->Fixed.LlvmFuncType, Entry, {Frame, Ir.getInt8(Acquire ? 1U : 0U)});
            Abi.applyCallAttributes(*Call, *Set);
        };
        const auto Slot = slotAddress(Next.SelfSlot);
        INK_RETURN_IF(!Slot.Address, Invalid("missing generator receiver slot"));
        auto* Handle = Builder.CreateAlignedLoad(Ptr, Slot.Address, Slot.GuaranteedAlign);
        auto* Frame = Builder.CreateLoad(Ptr, byteAddress(Handle, Layout->Fields[0].ByteOffset, Builder));
        auto* Vtable = Builder.CreateLoad(Ptr, byteAddress(Handle, Layout->Fields[1].ByteOffset, Builder));
        SetActive(Builder, Frame, Vtable, true);
        auto* State = allocateHeapStorage(Allocate, Abi.pointerSizedIntType(), TaskFrame, Builder);
        emitTrapIf(Builder.CreateIsNull(State), hir::HirTrapKind::OutOfMemory, "next.oom", "next.allocated", Builder);
        Builder.CreateStore(Frame, State);
        Builder.CreateStore(Vtable, byteAddress(State, Width, Builder));
        writeFlag(State, Outstanding, Builder.getTrue(), Builder);
        writeFlag(State, Started, Builder.getFalse(), Builder);
        Abi.applyCallAttributes(*Builder.CreateCall(Wrap, {Dest.Address, State, Dispatch}), *TaskCall);

        // Destruction after a terminal poll must not dereference the generator,
        // which is permitted to have been destroyed in the meantime.
        llvm::IRBuilder<> Ir(newBlock(DestroyFn, "entry"));
        if (DebugInfo != nullptr && DebugInfo->enabled())
        {
            auto* DestroySub = DebugInfo->attachSyntheticFunction(*DestroyFn, DestroyFn->getName(), Next.source(), Next.span());
            if (DestroySub != nullptr)
            {
                Ir.SetCurrentDebugLocation(DebugInfo->locationFor(DestroySub, Next.source(), Next.span()));
            }
        }
        auto* DropState = DestroyFn->getArg(0);
        auto* Release = newBlock(DestroyFn, "release");
        auto* Dispose = newBlock(DestroyFn, "dispose");
        Ir.CreateCondBr(readFlag(DropState, Outstanding, Ir), Release, Dispose);
        Ir.SetInsertPoint(Release);
        SetActive(Ir, Ir.CreateLoad(Ptr, DropState), Ir.CreateLoad(Ptr, byteAddress(DropState, Width, Ir)), false);
        Ir.CreateBr(Dispose);
        Ir.SetInsertPoint(Dispose);
        freeHeapStorage(Free, Abi.pointerSizedIntType(), TaskFrame, DropState, Ir);
        Ir.CreateRetVoid();

        llvm::SaveAndRestore Active(ActiveFunction, PollFn);
        llvm::DISubprogram* PollSub = (DebugInfo != nullptr && DebugInfo->enabled()) ? DebugInfo->attachSyntheticFunction(*PollFn, PollFn->getName(), Next.source(), Next.span()) : nullptr;
        llvm::SaveAndRestore SavedSub(CurrentSubprogram, PollSub);
        Ir.SetInsertPoint(newBlock(PollFn, "entry"));
        if (PollSub != nullptr)
        {
            Ir.SetCurrentDebugLocation(DebugInfo->locationFor(PollSub, Next.source(), Next.span()));
        }
        else
        {
            Ir.SetCurrentDebugLocation(llvm::DebugLoc());
        }
        auto* Current = PollFn->getArg(0);
        auto* Context = PollFn->getArg(1);
        auto* Out = PollFn->getArg(2);
        auto* Result = Ir.CreateAlloca(Storage, nullptr, "yielded");
        Result->setAlignment(alignmentOfType(Element));
        auto* Generator = Ir.CreateLoad(Ptr, Current);
        auto* Methods = Ir.CreateLoad(Ptr, byteAddress(Current, Width, Ir));
        auto* Cancel = dispatch::cancelled(Context, Ir);
        auto* Early = newBlock(PollFn, "unstarted.cancel");
        auto* Resume = newBlock(PollFn, "resume");
        auto* Suspended = newBlock(PollFn, "pending");
        auto* Yielded = newBlock(PollFn, "yielded.value");
        auto* ExhaustedBlock = newBlock(PollFn, "exhausted");
        auto* Done = newBlock(PollFn, "release");
        Ir.CreateCondBr(Ir.CreateAnd(Cancel, Ir.CreateNot(readFlag(Current, Started, Ir))), Early, Resume);
        Ir.SetInsertPoint(Early);
        Ir.CreateCall(GroupsExit, {dispatch::owner(Context, Ir)});
        Ir.CreateBr(Done);
        Ir.SetInsertPoint(Resume);
        writeFlag(Current, Started, Ir.getTrue(), Ir);
        auto* Status = Ir.CreateCall(Poll->Fixed.LlvmFuncType, dispatch::loadSlot(Methods, dispatch::PollOrResume, Ir), {Generator, Context, Result});
        Abi.applyCallAttributes(*Status, *Poll);
        auto* Branch = Ir.CreateSwitch(Status, Done);
        Branch->addCase(Ir.getInt8(Pending), Suspended);
        Branch->addCase(Ir.getInt8(Ready), Yielded);
        Branch->addCase(Ir.getInt8(Exhausted), ExhaustedBlock);
        Ir.SetInsertPoint(Suspended);
        Ir.CreateRet(Ir.getInt8(Pending));
        Ir.SetInsertPoint(ExhaustedBlock);
        Abi.applyCallAttributes(*Ir.CreateCall(None, {Out}), *EmptyCall);
        Ir.CreateBr(Done);
        Ir.SetInsertPoint(Yielded);
        const auto& Fixed = ValueCall->Fixed;
        const auto& Mapping = Fixed.ParamMappings.front();
        std::vector<llvm::Value*> Args(Some->arg_size(), nullptr);
        Args[Fixed.ReceiverMapping->FirstLlvmArgIndex] = Out;
        for (std::uint32_t I = 0; I < Mapping.LlvmArgCount; ++I)
        {
            const auto Index = Mapping.FirstLlvmArgIndex + I;
            const auto& Physical = Fixed.Physical.Params[Index];
            switch (Mapping.Role)
            {
            case hir::LoweredParamRole::DirectScalarOrPtr:
                Args[Index] = Ir.CreateAlignedLoad(Storage, Result, Result->getAlign());
                break;
            case hir::LoweredParamRole::IndirectOwnedParamPtr:
            case hir::LoweredParamRole::IndirectCallerCopyPtr:
                // Poll already initialized a fresh, naturally aligned
                // caller slot. The constructor takes ownership in both cases.
                Args[Index] = Result;
                break;
            case hir::LoweredParamRole::DirectAggregate:
                Args[Index] = packComponent({Result, Result->getAlign()}, Physical.Type, Ir);
                break;
            default:
                return Invalid("invalid optional element handoff");
            }
        }
        INK_RETURN_IF(std::ranges::find(Args, nullptr) != Args.end(), Invalid("incomplete optional argument mapping"));
        Abi.applyCallAttributes(*Ir.CreateCall(Some, Args), *ValueCall);
        Ir.CreateBr(Done);
        Ir.SetInsertPoint(Done);
        auto* ReturnStatus = Ir.CreatePHI(Ir.getInt8Ty(), 4);
        ReturnStatus->addIncoming(Ir.getInt8(Cancelled), Early);
        ReturnStatus->addIncoming(Ir.getInt8(Cancelled), Resume);
        ReturnStatus->addIncoming(Ir.getInt8(Ready), Yielded);
        ReturnStatus->addIncoming(Ir.getInt8(Ready), ExhaustedBlock);
        SetActive(Ir, Generator, Methods, false);
        writeFlag(Current, Outstanding, Ir.getFalse(), Ir);
        Ir.CreateRet(ReturnStatus);
        return true;
    }
} // namespace ink::codegen
