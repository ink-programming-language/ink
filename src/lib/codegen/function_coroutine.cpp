#include "ink/codegen/function_emitter.h"

#include "function_dispatch.h"
#include "function_storage.h"
#include "local_name_allocator.h"
#include "ink/codegen/debug_info_emitter.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/InstIterator.h>
#include <llvm/Transforms/Utils/Local.h>

#include <algorithm>
#include <array>
#include <limits>
#include <unordered_set>
#include <vector>

namespace ink::codegen
{
    namespace
    {
        constexpr std::uint32_t Terminal = std::numeric_limits<std::uint32_t>::max();
        // Offset zero holds the continuation number. The byte flags are
        // separate because cancellation may need more than one driver turn.
        constexpr unsigned ActiveOffset = 4;
        constexpr unsigned CancellingOffset = 5;
        constexpr unsigned ChildDoneOffset = 6;
        constexpr unsigned GroupDoneOffset = 7;
        constexpr unsigned RaceReadyOffset = 8;
        constexpr unsigned FrameHeaderSize = 16;

        // Dispatch adds new paths into the middle of an expression. Spill
        // exactly the definitions bypassed on the way to one of their uses.
        // A PHI operand is used on its incoming edge, not in the PHI block.
        void spillAcrossSuspensions(llvm::Function& Drive)
        {
            auto& Entry = Drive.getEntryBlock();
            const llvm::DominatorTree Dominators(Drive);
            std::vector<llvm::Instruction*> Values;
            for (auto& Inst : llvm::instructions(Drive))
            {
                if (Inst.getParent() == &Entry || Inst.getType()->isVoidTy() || llvm::isa<llvm::AllocaInst>(Inst))
                {
                    continue;
                }
                for (const auto& Use : Inst.uses())
                {
                    if (!Dominators.dominates(&Inst, Use))
                    {
                        Values.push_back(&Inst);
                        break;
                    }
                }
            }
            for (auto* Value : Values)
            {
                llvm::DemoteRegToStack(*Value, false, Entry.getTerminator()->getIterator());
            }
        }

        struct FrameInput
        {
                std::size_t Slot;
                llvm::AllocaInst* Storage;
                bool Transfer;
                std::uint64_t Offset = 0;
        };

        using PollStorage = std::unordered_set<llvm::AllocaInst*>;

        bool layOutFrame(llvm::Function& Drive, hir::TypeLayout& Layout, std::vector<FrameInput>& Inputs, const PollStorage& Local)
        {
            const auto& Data = Drive.getDataLayout();
            const auto Limit = Data.getPointerSizeInBits() == 32U ? static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) : static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
            Layout.ByteSize = FrameHeaderSize;
            Layout.ByteAlign = 8U;
            std::vector<llvm::AllocaInst*> Objects;
            for (auto& Inst : llvm::instructions(Drive))
            {
                if (auto* Storage = llvm::dyn_cast<llvm::AllocaInst>(&Inst); Storage && !Local.contains(Storage))
                {
                    Objects.push_back(Storage);
                }
            }
            llvm::IRBuilder<> Entry(&Drive.getEntryBlock(), Drive.getEntryBlock().begin());
            for (auto* Storage : Objects)
            {
                const auto Size = Storage->getAllocationSize(Data);
                INK_RETURN_IF(!Size || Size->isScalable(), false);
                const auto Alignment = Storage->getAlign();
                const auto Offset = llvm::alignTo(Layout.ByteSize, Alignment);
                INK_RETURN_IF(Offset > Limit || std::max<std::uint64_t>(1, Size->getFixedValue()) > Limit - Offset, false);
                Layout.ByteSize = Offset + std::max<std::uint64_t>(1, Size->getFixedValue());
                Layout.ByteAlign = std::max(Layout.ByteAlign, Alignment.value());
                for (auto& Param : Inputs)
                {
                    if (Param.Storage == Storage)
                    {
                        Param.Offset = Offset;
                    }
                }
                auto* Address = byteAddress(Drive.getArg(0), Offset, Entry);
                Storage->replaceAllUsesWith(Address);
            }
            for (auto* Storage : Objects)
            {
                Storage->eraseFromParent();
            }
            Layout.ByteSize = llvm::alignTo(Layout.ByteSize, Layout.ByteAlign);
            return Layout.ByteSize <= Limit;
        }
    } // namespace

    struct FunctionEmitter::CoroutineLoweringPlan
    {
            llvm::Value* Frame = nullptr;
            llvm::Value* Context = nullptr;
            llvm::Value* Out = nullptr;
            llvm::Value* Destroying = nullptr;
            llvm::SwitchInst* Resume = nullptr;
            llvm::SwitchInst* Cancel = nullptr;
            std::vector<FrameInput> Inputs;
    };

    bool FunctionEmitter::emitCoroutineBody(llvm::Function& Factory, const hir::HirFuncBody& Body)
    {
        const auto& Plan = *Body.CoroutinePlan;
        const auto* Ctor = Session.findFunctionDetail(Plan.HandleCtor.MethodDef, Plan.HandleCtor.InstanceKey);
        const auto* Layout = Session.layoutTable().findLayout(Body.Signature.ReturnType);
        const auto Invalid = [&](const char* Reason)
        {
            fail(Body.Source, Body.Span, Reason);
            return false;
        };
        INK_RETURN_IF(!Ctor || !Layout || Layout->Fields.size() != 2U || Ctor->Signature.CanonicalSig.Params.size() != 2U, Invalid("invalid coroutine handle or constructor signature"));
        auto& Ctx = Factory.getContext();
        auto* Ptr = llvm::PointerType::getUnqual(Ctx);
        auto* I8 = llvm::Type::getInt8Ty(Ctx);
        const std::string_view RawFactoryName = Factory.getName();
        const std::string BaseName(!RawFactoryName.empty() && RawFactoryName.front() == '\x01' ? RawFactoryName.substr(1U) : RawFactoryName);
        const auto AllocLocal = [&](std::string_view Suffix) -> std::string
        {
            return Globals.localNames().allocate(BaseName + std::string(Suffix));
        };
        const auto MakeDispatch = [&](std::string_view Suffix, const hir::NativeSignature& Signature) -> llvm::Function*
        {
            const auto Call = lowerDispatchAbi(Abi, Layout->Fields.front().FieldType, Signature);
            INK_RETURN_IF(!Call, nullptr);
            auto* Fn = llvm::Function::Create(Call->Fixed.LlvmFuncType, llvm::GlobalValue::InternalLinkage, AllocLocal(Suffix), &LlvmMod);
            Abi.applyFunctionAttributes(*Fn, Call->Fixed);
            return Fn;
        };
        // The extra private argument separates synchronous discard from a
        // public poll. No runtime context exists for an unstarted discard.
        auto* Drive = llvm::Function::Create(llvm::FunctionType::get(I8, {Ptr, Ptr, Ptr, llvm::Type::getInt1Ty(Ctx)}, false), llvm::GlobalValue::InternalLinkage, AllocLocal(".drive"), &LlvmMod);
        Drive->addFnAttr(llvm::Attribute::NoUnwind);
        auto* Poll = MakeDispatch(Plan.isGenerator() ? ".resume" : ".poll", dispatch::PollSignature);
        auto* Destroy = MakeDispatch(".destroy", dispatch::DestroySignature);
        INK_RETURN_IF(!Poll || !Destroy, Invalid("invalid coroutine dispatch signature"));
        auto* Null = llvm::ConstantPointerNull::get(Ptr);
        llvm::IRBuilder<> Builder(newBlock(Drive, "entry"));
        llvm::DISubprogram* DriveSubprogram = (DebugInfo != nullptr && DebugInfo->enabled()) ? DebugInfo->attachSyntheticFunction(*Drive, Drive->getName(), Body.Source, Body.Span) : nullptr;
        CurrentSubprogram = DriveSubprogram;
        if (CurrentSubprogram != nullptr)
        {
            Builder.SetCurrentDebugLocation(DebugInfo->locationFor(CurrentSubprogram, Body.Source, Body.Span));
        }
        CoroutineLoweringPlan State{Drive->getArg(0), Drive->getArg(1), Drive->getArg(2), Drive->getArg(3)};
        Coroutine = &State;
        ActiveFunction = Drive;
        Cleanups.emplace(Body);
        Cleanups->enterScope(Body.ParamCleanupScope);
        CurrentSlots.assign(Body.LocalSlots.size(), {});
        CurrentDropFlagAllocas.resize(Body.DropFlagCount);
        PollStorage Local;
        std::vector<bool> LiveSlots(Body.LocalSlots.size());
        std::vector<bool> LiveFlags(Body.DropFlagCount);
        for (const auto& Point : Plan.SuspendPoints)
        {
            for (const auto Slot : Point.LiveSlots)
            {
                LiveSlots[Slot.Index] = true;
            }
            for (const auto Flag : Point.LiveFlags)
            {
                LiveFlags[Flag.Index] = true;
            }
        }
        for (std::size_t I = 0; I < LiveFlags.size(); ++I)
        {
            auto* Flag = Builder.CreateAlloca(Builder.getInt1Ty(), nullptr, "drop.flag");
            CurrentDropFlagAllocas[I] = Flag;
            if (!LiveFlags[I])
            {
                Local.insert(Flag);
                Builder.CreateStore(Builder.getFalse(), Flag);
            }
        }
        std::size_t Param = 0;
        for (std::size_t I = 0; I < Body.LocalSlots.size(); ++I)
        {
            const auto& Slot = Body.LocalSlots[I];
            const LoweredArgMapping* Mapping = nullptr;
            bool IsClosureEnvInput = false;
            if (Slot.Kind == hir::LocalSlotKind::Param)
            {
                INK_RETURN_IF(Param >= ActiveAbi.ParamMappings.size(), Invalid("missing coroutine parameter mapping"));
                Mapping = &ActiveAbi.ParamMappings[Param++];
            }
            else if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf && ActiveAbi.ReceiverMapping)
            {
                Mapping = &*ActiveAbi.ReceiverMapping;
            }
            else if (Slot.Kind == hir::LocalSlotKind::ClosureEnv && ActiveAbi.HasClosureEnvParam)
            {
                IsClosureEnvInput = true;
            }
            const bool ClosureTransfer = IsClosureEnvInput && !Session.typeTable().get(Slot.Type).ClosureCaptures.empty();
            const bool Transfer = (Mapping && Mapping->Role == hir::LoweredParamRole::IndirectTransferParamPtr) || ClosureTransfer;
            const auto Reservation = std::ranges::find(Plan.Reservations, Slot.Id, &hir::HirReservation::Slot);
            const bool PointerStorage = Transfer || (Reservation != Plan.Reservations.end() && (Reservation->Kind == hir::ReservationKind::Allocation || isTransferReservation(*Reservation)));
            auto* Type = PointerStorage ? Ptr : Abi.lowerStorageType(Slot.Type);
            INK_RETURN_IF(!Type || !Type->isSized(), Invalid("unsized coroutine slot"));
            // Even a parameter last used before the first await must cross
            // the factory/first-poll boundary (including unstarted discard).
            const bool StoredInFrame = Mapping || IsClosureEnvInput || LiveSlots[I];
            const std::string SlotName = Slot.Name != core::NAME_None ? std::string(core::NamePool::instance().text(Slot.Name)) : (StoredInFrame ? "frame.slot" : "poll.slot");
            auto* Storage = Builder.CreateAlloca(Type, nullptr, SlotName);
            if (!StoredInFrame)
            {
                Local.insert(Storage);
            }
            const auto Align = alignmentOfType(Slot.Type);
            const auto StorageAlign = PointerStorage ? LlvmMod.getDataLayout().getPointerABIAlignment(0) : Align;
            Storage->setAlignment(StorageAlign);
            CurrentSlots[I] = {Transfer ? static_cast<llvm::Value*>(Builder.CreateLoad(Ptr, Storage)) : Storage, Transfer ? Align : StorageAlign};
            if (DebugInfo != nullptr && DebugInfo->isFull() && DriveSubprogram != nullptr && Slot.Name != core::NAME_None && (Slot.Kind == hir::LocalSlotKind::LocalVar || Slot.Kind == hir::LocalSlotKind::Param || Slot.Kind == hir::LocalSlotKind::ReceiverSelf))
            {
                DebugInfo->declareLocal(DriveSubprogram, CurrentSlots[I].Address, SlotName, Slot.Type, Body.Source, Slot.Span.isValid() ? Slot.Span : Body.Span, 0U, Builder);
            }
            if (Mapping || IsClosureEnvInput)
            {
                State.Inputs.push_back({I, Storage, Transfer});
            }
        }
        auto* Dispatch = newBlock(Drive, "dispatch");
        auto* DropDispatch = newBlock(Drive, "cancel.dispatch");
        auto* Initial = newBlock(Drive, "start");
        auto* InitialDrop = newBlock(Drive, "drop.unstarted");
        auto* Done = newBlock(Drive, "terminal");
        auto* InvalidState = newBlock(Drive, "invalid.state");
        auto* Number = Builder.CreateLoad(Builder.getInt32Ty(), State.Frame, "continuation");
        auto* Choose = newBlock(Drive, "select");
        Builder.CreateCondBr(Builder.CreateICmpEQ(Number, Builder.getInt32(Terminal)), Done, Choose);
        Builder.SetInsertPoint(Done);
        Builder.CreateRet(Builder.getInt8(Plan.isGenerator() ? Exhausted : Cancelled));
        Builder.SetInsertPoint(InvalidState);
        emitTrap(hir::HirTrapKind::ContractAssertion, Builder);
        Builder.SetInsertPoint(Choose);
        if (Plan.isAsync())
        {
            auto* WithContext = newBlock(Drive, "context");
            Builder.CreateCondBr(State.Destroying, DropDispatch, WithContext);
            Builder.SetInsertPoint(WithContext);
            auto* Cancel = dispatch::cancelled(State.Context, Builder);
            Builder.CreateCondBr(Builder.CreateOr(Cancel, readFlag(State.Frame, CancellingOffset, Builder)), DropDispatch, Dispatch);
        }
        else
        {
            Builder.CreateCondBr(State.Destroying, DropDispatch, Dispatch);
        }
        Builder.SetInsertPoint(Dispatch);
        State.Resume = Builder.CreateSwitch(Number, InvalidState);
        State.Resume->addCase(Builder.getInt32(0), Initial);
        Builder.SetInsertPoint(DropDispatch);
        State.Cancel = Builder.CreateSwitch(Number, InvalidState);
        State.Cancel->addCase(Builder.getInt32(0), InitialDrop);
        const auto InitializeFlags = [&]()
        {
            for (const auto& ParamInput : State.Inputs)
            {
                emitDropFlagStore(Body.LocalSlots[ParamInput.Slot].DropFlag, true, Builder);
            }
        };
        Builder.SetInsertPoint(InitialDrop);
        InitializeFlags();
        Cleanups->emitCleanupChain(*this, Builder, Body.ParamCleanupScope, {});
        INK_RETURN_IF(Failed, false);
        finishCoroutine(Cancelled, {}, {}, Builder);
        Builder.SetInsertPoint(Initial);
        InitializeFlags();
        emitBlock(Body.RootBlock, Builder);
        if (canEmit(Builder))
        {
            emitCoroutineReturn(nullptr, Builder);
        }
        INK_RETURN_IF(Failed, false);
        spillAcrossSuspensions(*Drive);
        hir::TypeLayout FrameLayout;
        INK_RETURN_IF(!layOutFrame(*Drive, FrameLayout, State.Inputs, Local), Invalid("coroutine frame size exceeds the target address space"));
        auto* Allocate = getOrDeclareRuntime(hir::runtime::HeapAlloc);
        auto* Free = getOrDeclareRuntime(hir::runtime::HeapFree);
        INK_RETURN_IF(!Allocate || !Free, false);
        const auto Width = Abi.pointerSizedIntType();
        const auto SetSubprogram = [&](llvm::Function& Fn, llvm::DISubprogram* Sub)
        {
            CurrentSubprogram = Sub;
            if (Sub != nullptr)
            {
                Builder.SetCurrentDebugLocation(DebugInfo->locationFor(Sub, Body.Source, Body.Span));
            }
            else
            {
                Builder.SetCurrentDebugLocation(llvm::DebugLoc());
            }
            ActiveFunction = &Fn;
        };
        Builder.SetInsertPoint(newBlock(Poll, "entry"));
        SetSubprogram(*Poll, (DebugInfo != nullptr && DebugInfo->enabled()) ? DebugInfo->attachSyntheticFunction(*Poll, Poll->getName(), Body.Source, Body.Span) : nullptr);
        Builder.CreateRet(Builder.CreateCall(Drive, {Poll->getArg(0), Poll->getArg(1), Poll->getArg(2), Builder.getFalse()}));
        Builder.SetInsertPoint(newBlock(Destroy, "entry"));
        SetSubprogram(*Destroy, (DebugInfo != nullptr && DebugInfo->enabled()) ? DebugInfo->attachSyntheticFunction(*Destroy, Destroy->getName(), Body.Source, Body.Span) : nullptr);
        llvm::Function* Set = nullptr;
        if (Plan.isGenerator())
        {
            emitTrapIf(readFlag(Destroy->getArg(0), ActiveOffset, Builder), hir::HirTrapKind::ContractAssertion, "active", "idle", Builder);
        }
        Builder.CreateCall(Drive, {Destroy->getArg(0), Null, Null, Builder.getTrue()});
        freeHeapStorage(Free, Width, FrameLayout, Destroy->getArg(0), Builder);
        Builder.CreateRetVoid();
        if (Plan.isGenerator())
        {
            Set = MakeDispatch(".set_active", dispatch::SetActiveSignature);
            INK_RETURN_IF(!Set, Invalid("invalid generator activation signature"));
            Builder.SetInsertPoint(newBlock(Set, "entry"));
            SetSubprogram(*Set, (DebugInfo != nullptr && DebugInfo->enabled()) ? DebugInfo->attachSyntheticFunction(*Set, Set->getName(), Body.Source, Body.Span) : nullptr);
            auto* Acquire = Builder.CreateICmpNE(Set->getArg(1), Builder.getInt8(0));
            emitTrapIf(Builder.CreateAnd(readFlag(Set->getArg(0), ActiveOffset, Builder), Acquire), hir::HirTrapKind::ContractAssertion, "active", "acquire", Builder);
            writeFlag(Set->getArg(0), ActiveOffset, Acquire, Builder);
            Builder.CreateRetVoid();
        }
        auto* Table = dispatch::makeTable(Poll, Destroy, Set);
        auto* DispatchTable = new llvm::GlobalVariable(LlvmMod, Table->getType(), true, llvm::GlobalValue::InternalLinkage, Table, AllocLocal(".dispatch"));
        Builder.SetInsertPoint(newBlock(&Factory, "entry"));
        SetSubprogram(Factory, (DebugInfo != nullptr && DebugInfo->enabled()) ? DebugInfo->attachFunction(Factory, Body) : nullptr);
        allocateEntryFrameSlots(Body, ActiveAbi, Factory, Builder);
        INK_RETURN_IF(Failed, false);
        auto* Frame = allocateHeapStorage(Allocate, Width, FrameLayout, Builder);
        emitTrapIf(Builder.CreateIsNull(Frame), hir::HirTrapKind::OutOfMemory, "frame.oom", "frame.ready", Builder);
        Builder.CreateMemSet(Frame, Builder.getInt8(0), FrameLayout.ByteSize, llvm::Align(FrameLayout.ByteAlign));
        for (const auto& Input : State.Inputs)
        {
            const auto& Slot = Body.LocalSlots[Input.Slot];
            auto* Address = byteAddress(Frame, Input.Offset, Builder);
            const auto Source = CurrentSlots[Input.Slot];
            if (Input.Transfer)
            {
                Builder.CreateStore(Source.Address, Address);
            }
            else if (Slot.Kind == hir::LocalSlotKind::ClosureEnv)
            {
                if (!Session.typeTable().get(Slot.Type).ClosureCaptures.empty() && Source.Address)
                {
                    const auto Bytes = LlvmMod.getDataLayout().getTypeAllocSize(Abi.lowerStorageType(Slot.Type)).getFixedValue();
                    Builder.CreateMemCpy(Address, alignmentOfType(Slot.Type), Source.Address, Source.GuaranteedAlign, Bytes);
                }
            }
            else
            {
                const auto Bytes = LlvmMod.getDataLayout().getTypeAllocSize(Abi.lowerStorageType(Slot.Type)).getFixedValue();
                Builder.CreateMemCpy(Address, alignmentOfType(Slot.Type), Source.Address, Source.GuaranteedAlign, Bytes);
            }
        }
        auto Handle = ActiveAbi.HasSretParam ? ResultAddress{Factory.getArg(ActiveAbi.SretArgIndex), llvm::Align(Layout->ByteAlign)} : temporaryStorage(Body.Signature.ReturnType, "handle");
        const auto& Sig = Ctor->Signature.CanonicalSig;
        auto* Constructor = getOrDeclareFunction(Plan.HandleCtor.MethodDef, Plan.HandleCtor.InstanceKey, Sig, sema::MachineLinkageKind::ExternalDecl);
        const auto Call = Abi.lowerCallSignature(Sig, false, {});
        INK_RETURN_IF(!Constructor || !Call || Constructor->arg_size() != 3U || !Constructor->getReturnType()->isVoidTy(), Invalid("cannot lower coroutine handle construction"));
        auto* Init = Builder.CreateCall(Constructor, {Handle.Address, Frame, DispatchTable});
        Abi.applyCallAttributes(*Init, *Call);
        if (ActiveAbi.HasSretParam)
        {
            Builder.CreateRetVoid();
        }
        else
        {
            auto* Result = packReturn(Handle, Builder);
            INK_RETURN_IF(!Result, Invalid("cannot pack coroutine handle"));
            Builder.CreateRet(Result);
        }
        CurrentSubprogram = nullptr;
        return true;
    }

    void FunctionEmitter::finishCoroutine(std::uint8_t Status, ResultAddress Value, hir::TypeId Type, llvm::IRBuilder<>& Builder)
    {
        const auto& Plan = *ActiveBody->CoroutinePlan;
        auto& State = *Coroutine;
        if (Status != Pending && !(Plan.isGenerator() && Status == Ready))
        {
            Builder.CreateStore(Builder.getInt32(Terminal), State.Frame);
            for (const auto& Param : State.Inputs)
            {
                if (Param.Transfer)
                {
                    const auto& Slot = ActiveBody->LocalSlots[Param.Slot];
                    const auto* Layout = Session.layoutTable().findLayout(Slot.Type);
                    auto* Free = getOrDeclareRuntime(hir::runtime::HeapFree);
                    INK_RETURN_IF(!Layout || !Free, fail(ActiveBody->Source, Slot.Span, "invalid coroutine argument storage"));
                    freeHeapStorage(Free, Abi.pointerSizedIntType(), *Layout, CurrentSlots[Param.Slot].Address, Builder);
                }
            }
        }
        if (Plan.isAsync())
        {
            auto* Notify = getOrDeclareRuntime(Status == Pending ? hir::runtime::GroupsPending : hir::runtime::GroupsCheckExit);
            INK_RETURN_IF(!Notify);
            auto* Enter = newBlock(ActiveFunction, "notify");
            auto* Deliver = newBlock(ActiveFunction, "deliver");
            Builder.CreateCondBr(State.Destroying, Deliver, Enter);
            Builder.SetInsertPoint(Enter);
            auto* Owner = dispatch::owner(State.Context, Builder);
            Builder.CreateCall(Notify, {Owner});
            Builder.CreateBr(Deliver);
            Builder.SetInsertPoint(Deliver);
        }
        if (Value.Address && Status == Ready)
        {
            const auto Bytes = LlvmMod.getDataLayout().getTypeAllocSize(Abi.lowerStorageType(Type)).getFixedValue();
            Builder.CreateMemCpy(State.Out, alignmentOfType(Type), Value.Address, Value.GuaranteedAlign, Bytes);
        }
        Builder.CreateRet(Builder.getInt8(Status));
    }

    void FunctionEmitter::emitCoroutineReturn(const hir::HirReturnStmt* Return, llvm::IRBuilder<>& Builder)
    {
        const auto& Plan = *ActiveBody->CoroutinePlan;
        const auto Type = Plan.BodyResultType;
        ResultAddress Result;
        if (Return && Return->Value)
        {
            if (Type == Session.typeTable().builtinVoid())
            {
                INK_RETURN_IF(emitExpression(Return->Value, Builder).stopsControlFlow());
            }
            else
            {
                Result = temporaryStorage(Type, "logical.result");
                const bool Initialized = Return->CopyCtorMethod.valid() ? emitCopy(Type, emitPlaceAddr(Return->Value, Builder), Result, Builder) : emitInto(Return->Value, Result, Builder);
                INK_RETURN_IF(!Initialized);
                if (Return->TransferKind == hir::ReturnTransferKind::ImplicitMove && Return->Value->kind() == hir::HirExprKind::SlotRef)
                {
                    const auto Slot = hir::cast<hir::HirSlotRefExpr>(Return->Value)->Slot;
                    emitDropFlagStore(ActiveBody->LocalSlots[Slot.Index].DropFlag, false, Builder);
                }
            }
        }
        else if (Type != Session.typeTable().builtinVoid() && !Plan.isGenerator())
        {
            fail(ActiveBody->Source, ActiveBody->Span, "missing coroutine result");
            return;
        }
        if (Return)
        {
            emitTemporaryCleanups(Return->StmtTemporaries, Builder);
        }
        Cleanups->emitCleanupChain(*this, Builder, Return ? Return->FromScope : ActiveBody->ParamCleanupScope, {});
        INK_RETURN_IF(!canEmit(Builder));
        finishCoroutine(Plan.isGenerator() ? Exhausted : Ready, Result, Type, Builder);
    }

    void FunctionEmitter::emitCancellation(std::uint32_t Id, llvm::IRBuilder<>& Builder)
    {
        const auto& Point = ActiveBody->CoroutinePlan->SuspendPoints[Id];
        for (const auto& Action : Point.Cleanup)
        {
            INK_RETURN_IF(!canEmit(Builder));
            if (Action.Kind == hir::SuspendCleanupKind::Scope)
            {
                const auto Scope = Action.Scope;
                INK_RETURN_IF(Scope.Index >= ActiveBody->CleanupScopes.size(), fail(ActiveBody->Source, ActiveBody->Span, "invalid cancellation scope"));
                LexicalCleanupStack Stack(*ActiveBody);
                Stack.enterScope(Scope);
                if (Action.DeferEnd)
                {
                    Stack.recordDefer(Scope, Action.DeferEnd - 1U);
                }
                Stack.emitCleanupChain(*this, Builder, Scope, ActiveBody->CleanupScopes[Scope.Index].Parent);
            }
            else
            {
                const auto Slot = Action.Value.Slot;
                INK_RETURN_IF(Slot.Index >= ActiveBody->LocalSlots.size(), fail(ActiveBody->Source, ActiveBody->Span, "invalid suspended cleanup slot"));
                const auto Reservations = ActiveBody->CoroutinePlan->Reservations;
                const auto Found = std::ranges::find(Reservations, Slot, &hir::HirReservation::Slot);
                const bool Transfer = Found != Reservations.end() && isTransferReservation(*Found);
                const bool Allocation = Found != Reservations.end() && Found->Kind == hir::ReservationKind::Allocation;
                auto Type = ActiveBody->LocalSlots[Slot.Index].Type;
                auto Address = slotAddress(Slot);
                if (Allocation || Transfer)
                {
                    if (Allocation)
                    {
                        const auto* Heap = hir::dynCast<hir::HirHeapNewExpr>(Found->Owner);
                        INK_RETURN_IF(!Heap, fail(ActiveBody->Source, ActiveBody->Span, "missing heap allocation owner"));
                        Type = Heap->Plan.ConstructedType;
                    }
                    Address = {Builder.CreateAlignedLoad(Builder.getPtrTy(), Address.Address, Address.GuaranteedAlign), alignmentOfType(Type)};
                }
                if (Action.Kind == hir::SuspendCleanupKind::Allocation || Action.Kind == hir::SuspendCleanupKind::ArgumentStorage)
                {
                    if (Allocation || Transfer)
                    {
                        const auto* Layout = Session.layoutTable().findLayout(Type);
                        auto* Free = getOrDeclareRuntime(hir::runtime::HeapFree);
                        INK_RETURN_IF(!Layout || !Free, fail(ActiveBody->Source, ActiveBody->Span, "invalid suspended allocation"));
                        freeHeapStorage(Free, Abi.pointerSizedIntType(), *Layout, Address.Address, Builder);
                    }
                }
                else if (Action.Kind == hir::SuspendCleanupKind::InitializedPart)
                {
                    Address = selectedResultAddress(Address, Builder);
                    // Only complete subobjects have a lifetime on this edge.
                    // The outer constructor has not reached its completion hook.
                    const auto& Host = Session.typeTable().get(Type);
                    if (!Allocation && !Transfer && Host.Kind == hir::SemTypeKind::Pointer)
                    {
                        // Placement construction borrowed external storage.
                        // Follow the address saved before argument evaluation
                        // without releasing the allocation that owns it.
                        Type = Host.ElementType;
                        Address = {Builder.CreateAlignedLoad(Builder.getPtrTy(), Address.Address, Address.GuaranteedAlign), alignmentOfType(Type)};
                    }
                    Address = projectStorage(Type, Address, Action.Part.Steps, Builder, false);
                    INK_RETURN_IF(!Address.Address, fail(ActiveBody->Source, ActiveBody->Span, "invalid suspended object path"));
                    emitDrop(Type, Address, Builder);
                }
                else
                {
                    const auto Saved = CurrentSlots[Slot.Index];
                    CurrentSlots[Slot.Index] = Address;
                    emitSlotCleanup(Slot, Action.Value.ConditionFlag, Action.Value.PartialMoveExclusions, Builder);
                    CurrentSlots[Slot.Index] = Saved;
                }
            }
        }
        INK_RETURN_IF(!canEmit(Builder));
        finishCoroutine(Cancelled, {}, {}, Builder);
    }

    void FunctionEmitter::emitYield(const hir::HirYieldStmt& Yield, llvm::IRBuilder<>& Builder)
    {
        const auto Id = Yield.SuspendId;
        if (!Coroutine || !ActiveBody->CoroutinePlan->isGenerator() || Id >= ActiveBody->CoroutinePlan->SuspendPoints.size())
        {
            fail(Yield, "yield outside a generator or invalid suspension number");
            return;
        }
        const auto Type = ActiveBody->CoroutinePlan->ElementType;
        const auto Result = temporaryStorage(Type, "yield.result");
        INK_RETURN_IF(!emitInto(Yield.Value, Result, Builder));
        emitTemporaryCleanups(Yield.StmtTemporaries, Builder);
        INK_RETURN_IF(!canEmit(Builder));
        auto* Number = Builder.getInt32(Id + 1U);
        auto* Next = newBlock(ActiveFunction, "yield.resume");
        auto* Drop = newBlock(ActiveFunction, "yield.drop");
        Coroutine->Resume->addCase(Number, Next);
        Coroutine->Cancel->addCase(Number, Drop);
        Builder.CreateStore(Number, Coroutine->Frame);
        finishCoroutine(Ready, Result, Type, Builder);
        Builder.SetInsertPoint(Drop);
        emitCancellation(Id, Builder);
        Builder.SetInsertPoint(Next);
    }

    FunctionEmitter::ExpressionResult FunctionEmitter::emitAwait(const hir::HirAwaitExpr& Await, bool AsPlace, llvm::IRBuilder<>& Builder)
    {
        const auto Id = Await.SuspendId;
        INK_RETURN_IF(!Coroutine || !ActiveBody->CoroutinePlan->isAsync() || Id >= ActiveBody->CoroutinePlan->SuspendPoints.size() || Await.TaskSlot.Index >= CurrentSlots.size(), failExpression(Await, "invalid task suspension"));
        auto& State = *Coroutine;
        const auto Task = slotAddress(Await.TaskSlot);
        const auto& Slot = ActiveBody->LocalSlots[Await.TaskSlot.Index];
        const auto* Layout = Session.layoutTable().findLayout(Slot.Type);
        INK_RETURN_IF(!Layout || Layout->Fields.size() != 2U || !Task.Address, failExpression(Await, "invalid task handle layout"));
        const bool Reference = Await.category() != hir::PlaceCategory::Rvalue;
        const bool IsInterfaceRef = Reference && hir::hasTypeFlag(Session.typeTable().get(Await.type()).Flags, hir::TypeFlags::IsInterface);
        const bool HasOutput = Await.type() != Session.typeTable().builtinVoid();
        llvm::Type* RefSlotTy = IsInterfaceRef ? static_cast<llvm::Type*>(llvm::StructType::get(Abi.llvmContext(), {Builder.getPtrTy(), Builder.getPtrTy()}, false)) : static_cast<llvm::Type*>(Builder.getPtrTy());
        ResultAddress Result;
        if (HasOutput)
        {
            if (Reference)
            {
                llvm::IRBuilder<> Entry(&ActiveFunction->getEntryBlock(), ActiveFunction->getEntryBlock().begin());
                Result = {Entry.CreateAlloca(RefSlotTy, nullptr, IsInterfaceRef ? "await.iref" : "await.ref"), LlvmMod.getDataLayout().getPointerABIAlignment(0)};
            }
            else
            {
                Result = temporaryStorage(Await.type(), "await.result");
            }
        }
        auto* Output = HasOutput ? Result.Address : llvm::ConstantPointerNull::get(Builder.getPtrTy());
        auto* Child = getOrDeclareRuntime(hir::runtime::TaskPollChild);
        auto* CancelGroups = getOrDeclareRuntime(hir::runtime::GroupsCancel);
        auto* Drained = getOrDeclareRuntime(hir::runtime::GroupsDrained);
        INK_RETURN_IF(!Child || !CancelGroups || !Drained, ExpressionStatus::Failed);
        const auto ChildAbi = lowerDispatchAbi(Abi, Layout->Fields.front().FieldType, hir::runtime::TaskPollChild.Signature);
        const auto DrainedAbi = lowerDispatchAbi(Abi, Layout->Fields.front().FieldType, hir::runtime::GroupsDrained.Signature);
        INK_RETURN_IF(!ChildAbi || !DrainedAbi || ChildAbi->Fixed.LlvmFuncType != Child->getFunctionType() || DrainedAbi->Fixed.LlvmFuncType != Drained->getFunctionType(), failExpression(Await, "invalid executor helper signature"));
        Abi.applyFunctionAttributes(*Child, ChildAbi->Fixed);
        Abi.applyFunctionAttributes(*Drained, DrainedAbi->Fixed);
        INK_RETURN_IF(!emitInto(Await.Operand, Task, Builder), ExpressionStatus::Failed);
        emitDropFlagStore(Slot.DropFlag, true, Builder);
        auto* Number = Builder.getInt32(Id + 1U);
        Builder.CreateStore(Number, State.Frame);
        auto* Poll = newBlock(ActiveFunction, "await.poll");
        auto* Continue = newBlock(ActiveFunction, "await.ready");
        auto* Save = newBlock(ActiveFunction, "await.pending");
        auto* Cancel = newBlock(ActiveFunction, "await.cancel");
        auto* ChildStopped = newBlock(ActiveFunction, "child.cancelled");
        State.Resume->addCase(Number, Poll);
        State.Cancel->addCase(Number, Cancel);
        Builder.CreateBr(Poll);
        const auto Owner = [&]()
        {
            return dispatch::owner(State.Context, Builder);
        };
        const auto PollChild = [&](bool IsCancel)
        {
            auto* ChildFrame = Builder.CreateLoad(Builder.getPtrTy(), fieldAddress(Slot.Type, Task, 0, Builder).Address);
            auto* Table = Builder.CreateLoad(Builder.getPtrTy(), fieldAddress(Slot.Type, Task, 1, Builder).Address);
            auto* Call = Builder.CreateCall(Child, {Owner(), ChildFrame, Table, Builder.getInt8(IsCancel ? 1 : 0), Output});
            Abi.applyCallAttributes(*Call, *ChildAbi);
            return Call;
        };
        Builder.SetInsertPoint(Poll);
        auto* Status = PollChild(false);
        auto* Branch = Builder.CreateSwitch(Status, ChildStopped);
        Branch->addCase(Builder.getInt8(Pending), Save);
        Branch->addCase(Builder.getInt8(Ready), Continue);
        Builder.SetInsertPoint(Save);
        finishCoroutine(Pending, {}, {}, Builder);
        Builder.SetInsertPoint(ChildStopped);
        writeFlag(State.Frame, ChildDoneOffset, Builder.getTrue(), Builder);
        Builder.CreateBr(Cancel);

        // A child and its task groups may acknowledge cancellation on different
        // turns. Preserve their progress independently and never resume user code.
        Builder.SetInsertPoint(Cancel);
        auto* Begin = newBlock(ActiveFunction, "cancel.begin");
        auto* Progress = newBlock(ActiveFunction, "cancel.progress");
        Builder.CreateCondBr(readFlag(State.Frame, CancellingOffset, Builder), Progress, Begin);
        Builder.SetInsertPoint(Begin);
        writeFlag(State.Frame, CancellingOffset, Builder.getTrue(), Builder);
        Builder.CreateCall(CancelGroups, {Owner()});
        Builder.CreateBr(Progress);
        Builder.SetInsertPoint(Progress);
        auto* PollCancel = newBlock(ActiveFunction, "cancel.child");
        auto* Groups = newBlock(ActiveFunction, "cancel.groups");
        auto* Check = newBlock(ActiveFunction, "cancel.check");
        auto* Cleanup = newBlock(ActiveFunction, "cancel.cleanup");
        Builder.CreateCondBr(readFlag(State.Frame, ChildDoneOffset, Builder), Groups, PollCancel);
        Builder.SetInsertPoint(PollCancel);
        auto* ChildStatus = PollChild(true);
        writeFlag(State.Frame, ChildDoneOffset, Builder.CreateICmpNE(ChildStatus, Builder.getInt8(Pending)), Builder);
        writeFlag(State.Frame, RaceReadyOffset, Builder.CreateICmpEQ(ChildStatus, Builder.getInt8(Ready)), Builder);
        Builder.CreateBr(Groups);
        Builder.SetInsertPoint(Groups);
        auto* WaitGroups = newBlock(ActiveFunction, "cancel.drain");
        Builder.CreateCondBr(readFlag(State.Frame, GroupDoneOffset, Builder), Check, WaitGroups);
        Builder.SetInsertPoint(WaitGroups);
        auto* GroupsDrained = Builder.CreateCall(Drained, {Owner()});
        Abi.applyCallAttributes(*GroupsDrained, *DrainedAbi);
        writeFlag(State.Frame, GroupDoneOffset, GroupsDrained, Builder);
        Builder.CreateBr(Check);
        Builder.SetInsertPoint(Check);
        auto* Done = Builder.CreateAnd(readFlag(State.Frame, ChildDoneOffset, Builder), readFlag(State.Frame, GroupDoneOffset, Builder));
        Builder.CreateCondBr(Done, Cleanup, Save);
        Builder.SetInsertPoint(Cleanup);
        if (HasOutput && !Reference && !hir::hasTypeFlag(Session.typeTable().get(Await.type()).Flags, hir::TypeFlags::HasTrivialDrop))
        {
            auto* Race = newBlock(ActiveFunction, "cancel.result");
            auto* DropTask = newBlock(ActiveFunction, "cancel.task");
            Builder.CreateCondBr(readFlag(State.Frame, RaceReadyOffset, Builder), Race, DropTask);
            Builder.SetInsertPoint(Race);
            emitDrop(Await.type(), Result, Builder);
            branchIfOpen(DropTask, Builder);
            Builder.SetInsertPoint(DropTask);
        }
        emitSlotCleanup(Await.TaskSlot, Slot.DropFlag, {}, Builder);
        emitCancellation(Id, Builder);
        Builder.SetInsertPoint(Continue);
        emitSlotCleanup(Await.TaskSlot, Slot.DropFlag, {}, Builder);
        INK_RETURN_IF(!HasOutput, ExpressionStatus::Void);
        if (Reference)
        {
            if (IsInterfaceRef)
            {
                INK_RETURN_IF(!AsPlace, failExpression(Await, "cannot load unsized interface value from await"));
                return Builder.CreateAlignedLoad(RefSlotTy, Result.Address, Result.GuaranteedAlign, "await.iref.value");
            }
            auto* Place = Builder.CreateAlignedLoad(Builder.getPtrTy(), Result.Address, Result.GuaranteedAlign, "await.ref.value");
            INK_RETURN_IF(AsPlace, Place);
            Result = {Place, alignmentOfType(Await.type())};
        }
        return Builder.CreateAlignedLoad(Abi.lowerStorageType(Await.type()), Result.Address, Result.GuaranteedAlign);
    }
} // namespace ink::codegen
