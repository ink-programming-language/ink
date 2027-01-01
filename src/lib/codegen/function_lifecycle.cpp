#include "ink/codegen/function_emitter.h"

#include "function_storage.h"
#include "runtime_layouts.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"

#include <algorithm>
#include <vector>

namespace ink::codegen
{
    namespace
    {
        hir::HirCallPayload methodCall(hir::ResolvedMethodRef Method)
        {
            return {.Target = hir::HirDirectCallTarget{Method.MethodDef, Method.InstanceKey}};
        }

        // Private stdlib union wrappers (OptionalStorage, UninitStorage, ResultStorage)
        // never expose inactive bytes to user code, so full-payload memset(0) + freeze
        // on empty initialization is unnecessary overhead.
        bool isInternalStorageUnion(const sema::SemaSession& Session, hir::TypeId Type) noexcept
        {
            const auto& Info = Session.typeTable().get(Type);
            if (!Info.NominalDef.valid())
            {
                return false;
            }
            const auto* Header = Session.findLoadedDeclHeader(Info.NominalDef);
            if (!Header || Header->Kind != sema::SemDeclKind::Union || Header->Visibility != frontend::ast::VisibilityKind::Private || Header->Name == core::NAME_None)
            {
                return false;
            }
            const std::string_view Name = core::NamePool::instance().text(Header->Name);
            return Name == "OptionalStorage" || Name == "UninitStorage" || Name == "ResultStorage";
        }
    } // namespace

    ResultAddress FunctionEmitter::fieldAddress(hir::TypeId Type, ResultAddress Base, std::size_t Index, llvm::IRBuilder<>& Builder)
    {
        const auto* Layout = Session.layoutTable().findLayout(Type);
        if (!Layout || Index >= Layout->Fields.size() || !Base.Address)
        {
            fail(ActiveBody ? ActiveBody->Source : core::SourceId{}, ActiveBody ? ActiveBody->Span : core::SourceRange{}, "invalid field address or missing aggregate layout");
            return {};
        }
        const auto Offset = Layout->Fields[Index].ByteOffset;
        return {Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), Base.Address, Offset), llvm::commonAlignment(Base.GuaranteedAlign, Offset)};
    }

    bool FunctionEmitter::emitConstruct(const hir::HirConstructExpr& Expr, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        return emitConstructPlan(Expr, Expr.Plan, Expr.OrderedEvalArgs, Expr.ParamToEvalOrderMap, Dest, Builder);
    }

    bool FunctionEmitter::emitConstructPlan(const hir::HirExpr& Expr, const hir::ConstructPlan& Plan, std::span<const hir::HirExpr* const> Args, std::span<const std::uint32_t> Map, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        const auto Invalid = [&]()
        {
            fail(Expr, "invalid constructor arguments or destination");
            return false;
        };
        INK_RETURN_IF(!Dest.Address || !Plan.ConstructedType.valid(), Invalid());
        if (Plan.InitKind != hir::ConstructInitKind::UserConstructorCall && Plan.InitKind != hir::ConstructInitKind::DirectValueInit)
        {
            Dest = selectResultAddress(Dest, Builder);
        }
        switch (Plan.InitKind)
        {
        case hir::ConstructInitKind::ArrayElementsOrRepeat:
            return Expr.kind() == hir::HirExprKind::Construct ? emitArrayConstruct(*hir::cast<hir::HirConstructExpr>(&Expr), Dest, Builder) : Invalid();
        case hir::ConstructInitKind::DirectValueInit:
            return Args.size() == 1U ? emitInto(Args.front(), Dest, Builder) : Invalid();
        case hir::ConstructInitKind::SynthesizedMemberwiseCopy:
        case hir::ConstructInitKind::UserCopyCtorCall:
            INK_RETURN_IF(Args.size() != 1U, Invalid());
            return emitCopy(Plan.ConstructedType, emitPlaceAddr(Args.front(), Builder), Dest, Builder);
        case hir::ConstructInitKind::UserConstructorCall:
            {
                auto Call = methodCall(Plan.SelectedCtorOrCopy);
                Call.OrderedEvalArgs = Args;
                Call.ParamToEvalOrderMap = Map;
                INK_RETURN_IF(emitCallPayload(Call, &Expr, Dest, {}, Builder).stopsControlFlow(), false);
                Dest = selectedResultAddress(Dest, Builder);
                break;
            }
        case hir::ConstructInitKind::AggregateFieldList:
        case hir::ConstructInitKind::ActiveUnionField:
            {
                const auto* Layout = Session.layoutTable().findLayout(Plan.ConstructedType);
                const bool Union = Plan.InitKind == hir::ConstructInitKind::ActiveUnionField;
                if (!Union && Plan.SelectedCtorOrCopy.valid())
                {
                    // Synthesized class default constructor whose ancestor has a user default constructor.
                    const auto* BaseCtorDetail = Session.findFunctionDetail(Plan.SelectedCtorOrCopy.MethodDef, Plan.SelectedCtorOrCopy.InstanceKey);
                    INK_RETURN_IF(!Layout || !BaseCtorDetail, Invalid());
                    const std::size_t BaseArgCount = BaseCtorDetail->Signature.Params.size();
                    INK_RETURN_IF(Args.size() < BaseArgCount, Invalid());
                    const std::size_t DirectCount = Args.size() - BaseArgCount;
                    INK_RETURN_IF(DirectCount > Layout->Fields.size(), Invalid());
                    std::vector<std::uint32_t> IdentityMap(BaseArgCount);
                    for (std::size_t I = 0U; I < BaseArgCount; ++I)
                    {
                        IdentityMap[I] = static_cast<std::uint32_t>(I);
                    }
                    auto Call = methodCall(Plan.SelectedCtorOrCopy);
                    Call.OrderedEvalArgs = Args.subspan(0U, BaseArgCount);
                    Call.ParamToEvalOrderMap = IdentityMap;
                    INK_RETURN_IF(emitCallPayload(Call, &Expr, Dest, {}, Builder).stopsControlFlow(), false);
                    const std::size_t FieldStart = Layout->Fields.size() - DirectCount;
                    for (std::size_t I = 0U; I < DirectCount; ++I)
                    {
                        const auto Field = fieldAddress(Plan.ConstructedType, Dest, FieldStart + I, Builder);
                        INK_RETURN_IF(!emitInto(Args[BaseArgCount + I], Field, Builder), false);
                    }
                    break;
                }
                INK_RETURN_IF(!Layout || Args.size() != (Union ? 1U : Layout->Fields.size()), Invalid());
                // Named arguments are evaluated in source order, directly into
                // the field selected by the inverse of the binding permutation.
                std::vector<std::uint32_t> Fields(Args.size());
                INK_RETURN_IF(!hir::invertArgumentMapping(Map, Fields), Invalid());
                const bool NeedsPlainUnionZero = Union && hir::hasTypeFlag(Session.typeTable().get(Plan.ConstructedType).Flags, hir::TypeFlags::IsPlainUnion) && !isInternalStorageUnion(Session, Plan.ConstructedType);
                if (NeedsPlainUnionZero)
                {
                    INK_RETURN_IF(Plan.ActiveUnionFieldIndex >= Layout->Fields.size(), Invalid());
                    Builder.CreateMemSet(Dest.Address, Builder.getInt8(0), Layout->ByteSize, Dest.GuaranteedAlign);
                }
                for (std::size_t I = 0; I < Args.size(); ++I)
                {
                    const auto Field = fieldAddress(Plan.ConstructedType, Dest, Union ? Plan.ActiveUnionFieldIndex : Fields[I], Builder);
                    INK_RETURN_IF(!emitInto(Args[I], Field, Builder), false);
                }
                if (NeedsPlainUnionZero && Layout->ByteSize > 0U)
                {
                    // Freeze any internal padding bytes left undef/poison by the active field write.
                    auto* BytesTy = llvm::ArrayType::get(Builder.getInt8Ty(), Layout->ByteSize);
                    auto* RawVal = Builder.CreateAlignedLoad(BytesTy, Dest.Address, Dest.GuaranteedAlign, "union.raw");
                    auto* Frozen = Builder.CreateFreeze(RawVal, "union.frozen");
                    Builder.CreateAlignedStore(Frozen, Dest.Address, Dest.GuaranteedAlign);
                }
                break;
            }
        }
        if (Plan.InstallTargetVptr)
        {
            auto* VTable = Globals.getOrEmitClassVTable(Plan.ConstructedType);
            INK_RETURN_IF(!VTable, Invalid());
            Builder.CreateAlignedStore(VTable, Dest.Address, llvm::Align(Session.target().pointerAlignment()));
        }
        for (const auto Hook : Plan.InitHooksToRun)
        {
            INK_RETURN_IF(emitCallPayload(methodCall(Hook), &Expr, Dest, {}, Builder).stopsControlFlow(), false);
        }
        return true;
    }

    bool FunctionEmitter::emitCopy(hir::TypeId Type, ResultAddress Src, ResultAddress Dest, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!Src.Address || !Dest.Address, false);
        if (Type == Session.typeTable().builtinString())
        {
            auto* Copy = getOrDeclareRuntime(hir::runtime::StringCopy);
            auto* StrTy = Abi.lowerStorageType(Type);
            INK_RETURN_IF(!Copy || !StrTy, false);
            auto& Ctx = Abi.llvmContext();
            auto* SizeTy = Abi.pointerSizedIntType();
            const llvm::Align PtrAlign(Session.target().pointerAlignment());
            auto* TaggedLen = Builder.CreateAlignedLoad(SizeTy, Builder.CreateStructGEP(StrTy, Src.Address, StringField::TaggedLen), PtrAlign, "str.copy.tlen");
            auto* NonHeapMask = llvm::ConstantInt::get(SizeTy, stringNonHeapTagMask(Session.target()));
            auto* IsNonHeap = Builder.CreateICmpNE(Builder.CreateAnd(TaggedLen, NonHeapMask), llvm::ConstantInt::get(SizeTy, 0U), "str.copy.fast");
            auto* FastBB = llvm::BasicBlock::Create(Ctx, "str.copy.inline", ActiveFunction);
            auto* HeapBB = llvm::BasicBlock::Create(Ctx, "str.copy.heap", ActiveFunction);
            auto* DoneBB = llvm::BasicBlock::Create(Ctx, "str.copy.done", ActiveFunction);
            Builder.CreateCondBr(IsNonHeap, FastBB, HeapBB);
            Builder.SetInsertPoint(FastBB);
            auto* RawStr = Builder.CreateAlignedLoad(StrTy, Src.Address, Src.GuaranteedAlign, "str.copy.val");
            Builder.CreateAlignedStore(RawStr, Dest.Address, Dest.GuaranteedAlign);
            Builder.CreateBr(DoneBB);
            Builder.SetInsertPoint(HeapBB);
            Builder.CreateCall(Copy, {Dest.Address, Src.Address});
            Builder.CreateBr(DoneBB);
            Builder.SetInsertPoint(DoneBB);
            return true;
        }
        const auto* Info = Session.layoutTable().findNominalInfo(Type);
        if (Info && Info->CopyCtor.valid())
        {
            return !emitCallPayload(methodCall(Info->CopyCtor), nullptr, Src, Dest, Builder).stopsControlFlow();
        }
        const auto& Value = Session.typeTable().get(Type);
        const auto* Layout = Session.layoutTable().findLayout(Type);
        if (Value.Kind == hir::SemTypeKind::Array)
        {
            const auto* Element = Session.layoutTable().findLayout(Value.ElementType);
            INK_RETURN_IF(!Element, false);
            const auto Copy = [&](llvm::Value* Index)
            {
                return emitCopy(Value.ElementType, arrayElement(Src, Index, Element->ByteSize, Builder), arrayElement(Dest, Index, Element->ByteSize, Builder), Builder);
            };
            return emitRange(Value.ArrayCount, LlvmMod.getDataLayout().getIntPtrType(Builder.getContext()), Builder, Copy);
        }
        if (Layout && !Layout->IsUnion && hir::hasTypeFlag(Value.Flags, hir::TypeFlags::IsClass))
        {
            const std::size_t StartIdx = (Info && Info->DirectBaseType.valid()) ? static_cast<std::size_t>(Info->DirectFieldStartIndex) : 0U;
            if (Info && Info->DirectBaseType.valid())
            {
                INK_RETURN_IF(!emitCopy(Info->DirectBaseType, Src, Dest, Builder), false);
            }
            for (std::size_t I = StartIdx; I < Layout->Fields.size(); ++I)
            {
                const auto From = fieldAddress(Type, Src, I, Builder);
                const auto To = fieldAddress(Type, Dest, I, Builder);
                INK_RETURN_IF(!emitCopy(Layout->Fields[I].FieldType, From, To, Builder), false);
            }
            auto* VTable = Globals.getOrEmitClassVTable(Type);
            INK_RETURN_IF(!VTable, false);
            Builder.CreateAlignedStore(VTable, Dest.Address, llvm::Align(Session.target().pointerAlignment()));
            return true;
        }
        if (Layout && !Layout->IsUnion && !Layout->Fields.empty())
        {
            for (std::size_t I = 0; I < Layout->Fields.size(); ++I)
            {
                const auto From = fieldAddress(Type, Src, I, Builder);
                const auto To = fieldAddress(Type, Dest, I, Builder);
                INK_RETURN_IF(!emitCopy(Layout->Fields[I].FieldType, From, To, Builder), false);
            }
        }
        else
        {
            auto* Storage = Abi.lowerStorageType(Type);
            INK_RETURN_IF(!Storage || !Storage->isSized(), false);
            const auto Size = LlvmMod.getDataLayout().getTypeAllocSize(Storage).getFixedValue();
            Builder.CreateMemCpy(Dest.Address, Dest.GuaranteedAlign, Src.Address, Src.GuaranteedAlign, Size);
        }
        // Synthesized copy preserves the initialized fields. Only an ordinary
        // construction, including one inside a user copy method, runs hooks.
        return true;
    }

    llvm::Value* FunctionEmitter::partialMoveIndex(const hir::PartialMoveStep& Step, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(Step.Kind == hir::PartialMoveStepKind::ConstArrayIndex, llvm::ConstantInt::get(Abi.pointerSizedIntType(), Step.ConstArrayIndex));
        INK_RETURN_IF(Step.Kind != hir::PartialMoveStepKind::DynamicArrayIndex || Step.DynamicIndexSlot.Index >= ActiveBody->LocalSlots.size(), nullptr);
        const auto Source = slotAddress(Step.DynamicIndexSlot);
        INK_RETURN_IF(!Source.Address || Abi.lowerStorageType(ActiveBody->LocalSlots[Step.DynamicIndexSlot.Index].Type) != Abi.pointerSizedIntType(), nullptr);
        return Builder.CreateAlignedLoad(Abi.pointerSizedIntType(), Source.Address, Source.GuaranteedAlign);
    }

    ResultAddress FunctionEmitter::projectStorage(hir::TypeId& Type, ResultAddress Address, std::span<const hir::PartialMoveStep> Path, llvm::IRBuilder<>& Builder, bool CheckBounds)
    {
        for (const auto& Step : Path)
        {
            INK_RETURN_IF(!Address.Address, {});
            if (Step.Kind == hir::PartialMoveStepKind::FieldOrTuple)
            {
                const auto* Layout = Session.layoutTable().findLayout(Type);
                const auto I = Step.FieldOrTupleOrdinal;
                INK_RETURN_IF(!Layout || I >= Layout->Fields.size() || Layout->Fields[I].IsRef, {});
                Address = fieldAddress(Type, Address, I, Builder);
                Type = Layout->Fields[I].FieldType;
                continue;
            }
            const auto& Array = Session.typeTable().get(Type);
            INK_RETURN_IF(Array.Kind != hir::SemTypeKind::Array, {});
            const auto* Element = Session.layoutTable().findLayout(Array.ElementType);
            auto* Index = partialMoveIndex(Step, Builder);
            INK_RETURN_IF(!Element || !Index, {});
            if (CheckBounds)
            {
                auto* Limit = llvm::ConstantInt::get(Abi.pointerSizedIntType(), Array.ArrayCount);
                emitTrapIf(Builder.CreateICmpUGE(Index, Limit), hir::HirTrapKind::BoundsCheck, "index.fail", "index.ok", Builder);
            }
            Type = Array.ElementType;
            Address = arrayElement(Address, Index, Element->ByteSize, Builder);
        }
        return Address;
    }

    void FunctionEmitter::emitDrop(hir::TypeId Type, ResultAddress Addr, llvm::IRBuilder<>& Builder, std::span<const hir::PartialMovePath> Exclusions)
    {
        const auto& Value = Session.typeTable().get(Type);
        INK_RETURN_IF(hir::hasTypeFlag(Value.Flags, hir::TypeFlags::HasTrivialDrop) || !canEmit(Builder));
        const auto* Layout = Session.layoutTable().findLayout(Type);
        if (!Addr.Address || !Layout)
        {
            fail(ActiveBody ? ActiveBody->Source : core::SourceId{}, ActiveBody ? ActiveBody->Span : core::SourceRange{}, "drop requires a laid out object");
            return;
        }
        if (Value.Kind == hir::SemTypeKind::String)
        {
            auto* Free = getOrDeclareRuntime(hir::runtime::StringFree);
            auto* StrTy = Abi.lowerStorageType(Type);
            INK_RETURN_IF(!Free || !StrTy);
            auto& Ctx = Abi.llvmContext();
            auto* SizeTy = Abi.pointerSizedIntType();
            const llvm::Align PtrAlign(Session.target().pointerAlignment());
            auto* TaggedLen = Builder.CreateAlignedLoad(SizeTy, Builder.CreateStructGEP(StrTy, Addr.Address, StringField::TaggedLen), PtrAlign, "str.drop.tlen");
            auto* NonHeapMask = llvm::ConstantInt::get(SizeTy, stringNonHeapTagMask(Session.target()));
            auto* IsHeap = Builder.CreateICmpEQ(Builder.CreateAnd(TaggedLen, NonHeapMask), llvm::ConstantInt::get(SizeTy, 0U), "str.drop.is_heap");
            auto* HeapBB = llvm::BasicBlock::Create(Ctx, "str.drop.heap", ActiveFunction);
            auto* DoneBB = llvm::BasicBlock::Create(Ctx, "str.drop.done", ActiveFunction);
            Builder.CreateCondBr(IsHeap, HeapBB, DoneBB);
            Builder.SetInsertPoint(HeapBB);
            Builder.CreateCall(Free, {Addr.Address});
            Builder.CreateBr(DoneBB);
            Builder.SetInsertPoint(DoneBB);
            return;
        }
        if (Value.Kind == hir::SemTypeKind::Function && Value.FuncSig != nullptr && !hir::isSingleSlotFunction(*Value.FuncSig))
        {
            auto& Ctx = Abi.llvmContext();
            auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
            const auto PtrAlign = llvm::Align(Session.target().pointerAlignment());
            const std::uint64_t StorageBytes = funcValueStorageBytes(Session.target());
            auto* VTableSlot = Builder.CreateConstInBoundsGEP1_64(Builder.getInt8Ty(), Addr.Address, StorageBytes);
            auto* VTablePtr = Builder.CreateAlignedLoad(PtrTy, VTableSlot, PtrAlign, "fn.vtable");
            auto* HasVTable = Builder.CreateIsNotNull(VTablePtr);
            auto* CheckDestroy = llvm::BasicBlock::Create(Ctx, "fn.check_destroy", ActiveFunction);
            auto* DoDrop = llvm::BasicBlock::Create(Ctx, "fn.drop", ActiveFunction);
            auto* Done = llvm::BasicBlock::Create(Ctx, "fn.drop_done", ActiveFunction);
            Builder.CreateCondBr(HasVTable, CheckDestroy, Done);
            Builder.SetInsertPoint(CheckDestroy);
            auto* DestroySlot = Builder.CreateStructGEP(Globals.funcDispatchTableType(), VTablePtr, FuncDispatchTableField::Destroy);
            auto* DestroyFn = Builder.CreateAlignedLoad(PtrTy, DestroySlot, PtrAlign, "fn.destroy");
            auto* HasDestroy = Builder.CreateIsNotNull(DestroyFn);
            Builder.CreateCondBr(HasDestroy, DoDrop, Done);
            Builder.SetInsertPoint(DoDrop);
            auto* DestroyTy = llvm::FunctionType::get(Builder.getVoidTy(), {PtrTy}, false);
            Builder.CreateCall(DestroyTy, DestroyFn, {Addr.Address});
            Builder.CreateBr(Done);
            Builder.SetInsertPoint(Done);
            return;
        }
        const auto* Info = Session.layoutTable().findNominalInfo(Type);
        if (Info && Info->LayerDeinit.valid())
        {
            INK_RETURN_IF(emitCallPayload(methodCall(Info->LayerDeinit), nullptr, Addr, {}, Builder).stopsControlFlow());
        }
        // For class destruction (drop-raii-aggregate): roll back vptr to DirectBaseType
        // BEFORE destroying this layer's direct fields and recursing into DirectBaseType!
        if (hir::hasTypeFlag(Value.Flags, hir::TypeFlags::IsClass) && Info)
        {
            if (Info->DirectBaseType.valid())
            {
                auto* BaseVTable = Globals.getOrEmitClassVTable(Info->DirectBaseType);
                if (!BaseVTable)
                {
                    fail(ActiveBody ? ActiveBody->Source : core::SourceId{}, ActiveBody ? ActiveBody->Span : core::SourceRange{}, "missing base class vtable during drop rollback");
                    return;
                }
                Builder.CreateAlignedStore(BaseVTable, Addr.Address, llvm::Align(Session.target().pointerAlignment()));
            }
            const std::size_t DirectStart = Info->DirectBaseType.valid() ? static_cast<std::size_t>(Info->DirectFieldStartIndex) : 0U;
            for (std::size_t I = Layout->Fields.size(); I > DirectStart && canEmit(Builder); --I)
            {
                const auto& Field = Layout->Fields[I - 1U];
                if (Field.IsRef || hir::hasTypeFlag(Session.typeTable().get(Field.FieldType).Flags, hir::TypeFlags::HasTrivialDrop))
                {
                    continue;
                }
                emitDrop(Field.FieldType, fieldAddress(Type, Addr, I - 1U, Builder), Builder);
            }
            if (Info->DirectBaseType.valid() && canEmit(Builder))
            {
                emitDrop(Info->DirectBaseType, Addr, Builder);
            }
            return;
        }
        if (Value.Kind == hir::SemTypeKind::Array)
        {
            const auto* Element = Session.layoutTable().findLayout(Value.ElementType);
            if (!Element)
            {
                fail(ActiveBody ? ActiveBody->Source : core::SourceId{}, ActiveBody ? ActiveBody->Span : core::SourceRange{}, "missing array element layout or invalid array cleanup path");
                return;
            }
            const auto Drop = [&](llvm::Value* Index)
            {
                auto* Reverse = Builder.CreateSub(llvm::ConstantInt::get(Index->getType(), Value.ArrayCount - 1U), Index);
                const auto Item = arrayElement(Addr, Reverse, Element->ByteSize, Builder);
                llvm::BasicBlock* Done = nullptr;
                for (std::size_t I = 0; I < Exclusions.size(); ++I)
                {
                    const auto Steps = Exclusions[I].Steps;
                    INK_RETURN_IF(Steps.empty(), false);
                    auto* IndexValue = partialMoveIndex(Steps.front(), Builder);
                    if (!IndexValue)
                    {
                        fail(ActiveBody ? ActiveBody->Source : core::SourceId{}, ActiveBody ? ActiveBody->Span : core::SourceRange{}, "missing array cleanup index");
                        return false;
                    }
                    if (!Done)
                    {
                        Done = llvm::BasicBlock::Create(Builder.getContext(), "element.done", ActiveFunction);
                    }
                    auto* Skip = llvm::BasicBlock::Create(Builder.getContext(), "element.next", ActiveFunction);
                    auto* Match = Steps.size() == 1U ? Done : llvm::BasicBlock::Create(Builder.getContext(), "element.partial", ActiveFunction);
                    Builder.CreateCondBr(Builder.CreateICmpEQ(Reverse, IndexValue), Match, Skip);
                    if (Match != Done)
                    {
                        Builder.SetInsertPoint(Match);
                        std::vector<hir::PartialMovePath> Children;
                        for (const auto Other : Exclusions)
                        {
                            INK_RETURN_IF(Other.Steps.empty(), false);
                            const auto& First = Other.Steps.front();
                            if (First.Kind == Steps.front().Kind && First.ConstArrayIndex == Steps.front().ConstArrayIndex && First.DynamicIndexSlot == Steps.front().DynamicIndexSlot)
                            {
                                Children.push_back({Other.Steps.subspan(1)});
                            }
                        }
                        emitDrop(Value.ElementType, Item, Builder, Children);
                        branchIfOpen(Done, Builder);
                    }
                    Builder.SetInsertPoint(Skip);
                }
                emitDrop(Value.ElementType, Item, Builder);
                if (Done)
                {
                    branchIfOpen(Done, Builder);
                    Builder.SetInsertPoint(Done);
                }
                return canEmit(Builder);
            };
            emitRange(Value.ArrayCount, LlvmMod.getDataLayout().getIntPtrType(Builder.getContext()), Builder, Drop);
            return;
        }
        INK_RETURN_IF(Layout->IsUnion);
        for (std::size_t I = Layout->Fields.size(); I > 0 && canEmit(Builder); --I)
        {
            const auto& Field = Layout->Fields[I - 1U];
            if (Field.IsRef || hir::hasTypeFlag(Session.typeTable().get(Field.FieldType).Flags, hir::TypeFlags::HasTrivialDrop))
            {
                continue;
            }
            std::vector<hir::PartialMovePath> Children;
            bool Moved = false;
            for (const auto Path : Exclusions)
            {
                if (!Path.Steps.empty() && Path.Steps.front().FieldOrTupleOrdinal == I - 1U)
                {
                    Moved |= Path.Steps.size() == 1U;
                    Children.push_back({Path.Steps.subspan(1)});
                }
            }
            if (!Moved)
            {
                emitDrop(Field.FieldType, fieldAddress(Type, Addr, I - 1U, Builder), Builder, Children);
            }
        }
    }

    void FunctionEmitter::emitSlotCleanup(hir::LocalSlotId Slot, hir::DropFlagId Flag, std::span<const hir::PartialMovePath> Exclusions, llvm::IRBuilder<>& Builder)
    {
        INK_RETURN_IF(!canEmit(Builder));
        if (Slot.Index >= ActiveBody->LocalSlots.size() || (Flag.valid() && Flag.Index >= CurrentDropFlagAllocas.size()))
        {
            fail(ActiveBody->Source, ActiveBody->Span, "invalid cleanup slot or drop flag");
            return;
        }
        llvm::BasicBlock* Exit = nullptr;
        if (Flag.valid())
        {
            auto* Live = Builder.CreateAlignedLoad(Builder.getInt1Ty(), CurrentDropFlagAllocas[Flag.Index], llvm::Align(1U));
            auto* Drop = llvm::BasicBlock::Create(Builder.getContext(), "drop.live", ActiveFunction);
            Exit = llvm::BasicBlock::Create(Builder.getContext(), "drop.done", ActiveFunction);
            Builder.CreateCondBr(Live, Drop, Exit);
            Builder.SetInsertPoint(Drop);
            emitDropFlagStore(Flag, false, Builder);
        }
        emitDrop(ActiveBody->LocalSlots[Slot.Index].Type, slotAddress(Slot), Builder, Exclusions);
        if (Exit)
        {
            branchIfOpen(Exit, Builder);
            Builder.SetInsertPoint(Exit);
        }
    }

    void FunctionEmitter::emitTemporaryCleanups(std::span<const hir::StmtTemporaryCleanup> Items, llvm::IRBuilder<>& Builder)
    {
        for (const auto& Item : Items)
        {
            if (Item.Slot.Index >= ActiveBody->LocalSlots.size() || ActiveBody->LocalSlots[Item.Slot.Index].Kind != hir::LocalSlotKind::StmtTemporary)
            {
                fail(ActiveBody->Source, ActiveBody->Span, "statement cleanup must identify a statement temporary");
                return;
            }
            emitSlotCleanup(Item.Slot, Item.ConditionFlag, Item.PartialMoveExclusions, Builder);
        }
    }
} // namespace ink::codegen
