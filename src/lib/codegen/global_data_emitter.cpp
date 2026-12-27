#include "ink/codegen/global_data_emitter.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/types/type_key_encoder.h"

#include <llvm/IR/Comdat.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/Support/Alignment.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <bit>
#include <limits>

namespace ink::codegen
{
    GlobalDataEmitter::GlobalDataEmitter(llvm::Module& LlvmMod, sema::SemaSession& Session, const sema::SymbolMangler& Mangler, AbiLowering& Abi, const sema::RuntimeReflectPlan& ReflectPlan)
        : LlvmMod(LlvmMod),
          Session(Session),
          Mangler(Mangler),
          Abi(Abi),
          ReflectPlan(ReflectPlan)
    {
        static_cast<void>(this->ReflectPlan);
    }

    llvm::GlobalValue::LinkageTypes GlobalDataEmitter::toLlvmLinkage(sema::MachineLinkageKind Linkage) noexcept
    {
        switch (Linkage)
        {
        case sema::MachineLinkageKind::ExternalStrong:
        case sema::MachineLinkageKind::ExternalDecl:
            return llvm::GlobalValue::ExternalLinkage;
        case sema::MachineLinkageKind::LocalInternal:
            return llvm::GlobalValue::InternalLinkage;
        case sema::MachineLinkageKind::LinkOnceOdr:
            return llvm::GlobalValue::LinkOnceODRLinkage;
        case sema::MachineLinkageKind::AvailableExternally:
            return llvm::GlobalValue::AvailableExternallyLinkage;
        }
        return llvm::GlobalValue::ExternalLinkage;
    }

    void GlobalDataEmitter::applyVisibilityAndComdat(llvm::Module& Mod, llvm::GlobalObject& Obj, sema::MachineLinkageKind Linkage, bool IsExplicitFfi, frontend::ast::VisibilityKind SourceVisibility)
    {
        if (Linkage == sema::MachineLinkageKind::ExternalStrong && !IsExplicitFfi && SourceVisibility != frontend::ast::VisibilityKind::Public)
        {
            Obj.setVisibility(llvm::GlobalValue::HiddenVisibility);
        }
        if (Linkage == sema::MachineLinkageKind::LinkOnceOdr && !Mod.getTargetTriple().isOSBinFormatMachO())
        {
            Obj.setComdat(Mod.getOrInsertComdat(Obj.getName()));
        }
    }

    llvm::GlobalVariable* GlobalDataEmitter::findDeclaredGlobal(hir::DefId GlobalDef, const hir::MonomorphKey* Host) const noexcept
    {
        const auto It = DeclaredGlobals.find({GlobalDef, Host});
        return It != DeclaredGlobals.end() ? It->second : nullptr;
    }

    void GlobalDataEmitter::registerDeclaredGlobal(hir::DefId GlobalDef, const hir::MonomorphKey* Host, llvm::GlobalVariable* Value)
    {
        if (Value != nullptr)
        {
            DeclaredGlobals[{GlobalDef, Host}] = Value;
        }
    }

    llvm::Function* GlobalDataEmitter::findDeclaredFunction(const sema::BodyLookupKey& Key) const noexcept
    {
        const auto It = DeclaredFunctions.find(Key);
        return It != DeclaredFunctions.end() ? It->second : nullptr;
    }

    void GlobalDataEmitter::registerDeclaredFunction(const sema::BodyLookupKey& Key, llvm::Function* Value)
    {
        if (Value != nullptr)
        {
            DeclaredFunctions[Key] = Value;
        }
    }

    llvm::GlobalVariable* GlobalDataEmitter::getOrDeclareGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility, std::string_view LlvmNameOverride)
    {
        llvm::Type* StorageTy = Global.InitKind == hir::GlobalInitKind::StaticMaterialized && Global.MaterializedInit.valid() ? planInitializerType(Global.MaterializedInit, Global.Type) : Abi.lowerStorageType(Global.Type);
        INK_RETURN_IF(!StorageTy || !StorageTy->isSized() || Global.ExplicitAlign > llvm::Value::MaximumAlignment || (Global.ExplicitAlign && !std::has_single_bit(Global.ExplicitAlign)), nullptr);
        if (auto* Registered = findDeclaredGlobal(Global.GlobalDef, Global.HostInstanceKey))
        {
            return Registered->getValueType() == StorageTy ? Registered : nullptr;
        }
        const sema::MangledSymbol Mangled = Mangler.mangleGlobalVarSymbol(Global.GlobalDef, Global.HostInstanceKey, Global.DirectFieldOrdinal);
        INK_RETURN_IF(Mangled.empty() && LlvmNameOverride.empty(), nullptr);
        const std::string LlvmName = !LlvmNameOverride.empty() ? std::string(LlvmNameOverride) : formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi);
        if (auto* Existing = LlvmMod.getNamedValue(LlvmName))
        {
            auto* Variable = llvm::dyn_cast<llvm::GlobalVariable>(Existing);
            if (Variable && Variable->getValueType() == StorageTy)
            {
                registerDeclaredGlobal(Global.GlobalDef, Global.HostInstanceKey, Variable);
                return Variable;
            }
            return nullptr;
        }

        const bool IsConstant = Global.IsConst && !Global.HasInteriorMutability && Global.InitKind == hir::GlobalInitKind::StaticMaterialized;
        std::uint64_t AlignVal = LlvmMod.getDataLayout().getABITypeAlign(StorageTy).value();
        if (const hir::TypeLayout* Layout = Session.layoutTable().findLayout(Global.Type); Layout && Layout->ByteAlign > 0U)
        {
            AlignVal = Layout->ByteAlign;
        }
        if (Global.ExplicitAlign > 0U)
        {
            AlignVal = std::max(AlignVal, Global.ExplicitAlign);
        }
        INK_RETURN_IF(AlignVal == 0U || !std::has_single_bit(AlignVal) || AlignVal > llvm::Value::MaximumAlignment, nullptr);

        auto* GV = new llvm::GlobalVariable(LlvmMod, StorageTy, IsConstant, toLlvmLinkage(Linkage), nullptr, LlvmName);
        GV->setAlignment(llvm::Align(AlignVal));
        applyVisibilityAndComdat(LlvmMod, *GV, Linkage, Mangled.IsExplicitFfi, SourceVisibility);
        registerDeclaredGlobal(Global.GlobalDef, Global.HostInstanceKey, GV);

        return GV;
    }

    llvm::GlobalVariable* GlobalDataEmitter::emitGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility)
    {
        llvm::GlobalVariable* GV = getOrDeclareGlobalVar(Global, Linkage, SourceVisibility);
        INK_RETURN_IF(Global.InitKind == hir::GlobalInitKind::ExternImport || Linkage == sema::MachineLinkageKind::ExternalDecl, GV);

        return GV && emitGlobalInitializer(*GV, Global, Linkage) ? GV : nullptr;
    }

    bool GlobalDataEmitter::emitGlobalInitializer(llvm::GlobalVariable& Declaration, const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage)
    {
        INK_RETURN_IF(Declaration.hasInitializer() || Global.InitKind == hir::GlobalInitKind::ExternImport, false);
        llvm::Constant* Init = Global.InitKind == hir::GlobalInitKind::DynamicRuntime ? llvm::Constant::getNullValue(Declaration.getValueType()) : lowerConstantValue(Global.MaterializedInit, Global.Type);
        INK_RETURN_IF(Init == nullptr || Init->getType() != Declaration.getValueType(), false);
        Declaration.setInitializer(Init);
        Declaration.setLinkage(toLlvmLinkage(Linkage));
        return true;
    }

    llvm::Constant* GlobalDataEmitter::emitStaticStringConstant(std::string_view Utf8Text)
    {
        const std::string Key(Utf8Text);
        if (const auto Found = StaticStringCache.find(Key); Found != StaticStringCache.end())
        {
            return Found->second;
        }

        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Constant* BytesConst = llvm::ConstantDataArray::getString(Ctx, Utf8Text, true);
        const std::string BufName = ".ink.str." + std::to_string(NextStringId++);
        auto* BufGlobal = new llvm::GlobalVariable(LlvmMod, BytesConst->getType(), true, llvm::GlobalValue::PrivateLinkage, BytesConst, BufName);
        BufGlobal->setAlignment(llvm::Align(1U));

        const unsigned PtrBits = static_cast<unsigned>(Session.target().pointerWidth());
        const std::uint64_t StaticTagBit = std::uint64_t{1U} << (PtrBits - 1U);
        const std::uint64_t TaggedLen = StaticTagBit | static_cast<std::uint64_t>(Utf8Text.size());

        llvm::Type* StrStructTy = Abi.lowerStorageType(Session.typeTable().builtinString());
        llvm::Constant* LenConst = llvm::ConstantInt::get(Abi.pointerSizedIntType(), TaggedLen, false);
        llvm::Constant* Result = llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(StrStructTy), {BufGlobal, LenConst});
        StaticStringCache[Key] = Result;
        return Result;
    }

    llvm::Constant* GlobalDataEmitter::lowerConstantValue(hir::ConstValId ValId, hir::TypeId ExpectedType)
    {
        auto* Planned = planInitializerType(ValId, ExpectedType);
        return Planned ? lowerMaterializedConst(Session.constValPool().get(ValId), ExpectedType, Planned) : nullptr;
    }

    llvm::Constant* GlobalDataEmitter::globalAddress(hir::DefId GlobalDef, const hir::MonomorphKey* Host, std::uint64_t ByteOffset)
    {
        llvm::GlobalVariable* Global = findDeclaredGlobal(GlobalDef, Host);
        if (!Global)
        {
            const auto* Detail = Session.findVarDetail(GlobalDef, Host);
            const auto Ordinal = Detail ? Detail->DirectFieldOrdinal : hir::HirGlobalVar::InvalidFieldOrdinal;
            const auto Mangled = Mangler.mangleGlobalVarSymbol(GlobalDef, Host, Ordinal);
            INK_RETURN_IF(Mangled.empty(), nullptr);
            Global = LlvmMod.getNamedGlobal(formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi));
        }
        INK_RETURN_IF(!Global || ByteOffset == 0U, Global);
        INK_RETURN_IF(ByteOffset > LlvmMod.getDataLayout().getTypeAllocSize(Global->getValueType()).getFixedValue(), nullptr);
        auto* Offset = llvm::ConstantInt::get(Abi.pointerSizedIntType(), ByteOffset);
        return llvm::ConstantExpr::getGetElementPtr(llvm::Type::getInt8Ty(Abi.llvmContext()), Global, Offset);
    }

    llvm::GlobalVariable* GlobalDataEmitter::emitReadonlyBlobGlobal(std::uint32_t BlobId)
    {
        if (const auto It = EmittedReadonlyBlobs.find(BlobId); It != EmittedReadonlyBlobs.end())
        {
            return It->second;
        }
        const auto Bytes = Session.constValPool().getReadonlyBytes(BlobId);
        llvm::LLVMContext& Ctx = Abi.llvmContext();
        llvm::Constant* Data = llvm::ConstantDataArray::get(Ctx, llvm::ArrayRef<std::uint8_t>(Bytes.data(), Bytes.size()));
        const std::string Name = ".ink.robytes." + std::to_string(BlobId);
        auto* Global = new llvm::GlobalVariable(LlvmMod, Data->getType(), true, llvm::GlobalValue::PrivateLinkage, Data, Name);
        Global->setAlignment(llvm::Align(1U));
        Global->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
        EmittedReadonlyBlobs.emplace(BlobId, Global);
        return Global;
    }

    llvm::GlobalVariable* GlobalDataEmitter::emitReadonlySlotGlobal(std::uint32_t SlotId)
    {
        if (const auto It = EmittedReadonlySlots.find(SlotId); It != EmittedReadonlySlots.end())
        {
            return It->second;
        }
        INK_RETURN_IF(SlotId >= Session.constValPool().readonlySlotCount(), nullptr);
        const auto& Slot = Session.constValPool().getReadonlySlot(SlotId);
        llvm::Constant* Init = nullptr;
        if (Slot.PackedElements)
        {
            Init = llvm::ConstantDataArray::get(Abi.llvmContext(), llvm::ArrayRef<std::uint8_t>(Slot.PackedElements->data(), Slot.PackedElements->size()));
        }
        else if (Slot.Elements.size() == 1U && Slot.LogicalLength <= 1U)
        {
            const auto ValId = Session.constValPool().intern(Slot.Elements.front());
            Init = lowerConstantValue(ValId, Slot.ElementType);
        }
        else
        {
            const auto ArrTy = Session.typeTable().internArray(Slot.ElementType, Slot.Elements.size());
            const auto ValId = Session.constValPool().intern(sema::ComptimeValue::makeAggregate(ArrTy, Slot.Elements));
            Init = lowerConstantValue(ValId, ArrTy);
        }
        INK_RETURN_IF(!Init, nullptr);
        const std::string Name = ".ink.roslot." + std::to_string(SlotId);
        auto* Global = new llvm::GlobalVariable(LlvmMod, Init->getType(), true, llvm::GlobalValue::PrivateLinkage, Init, Name);
        if (const auto* Layout = Session.layoutTable().findLayout(Slot.ElementType); Layout && Layout->ByteAlign > 0U)
        {
            Global->setAlignment(llvm::Align(Layout->ByteAlign));
        }
        EmittedReadonlySlots.emplace(SlotId, Global);
        return Global;
    }

    llvm::Constant* GlobalDataEmitter::lowerConstPtrValue(const sema::ConstPtrVal& Ptr)
    {
        switch (Ptr.Origin)
        {
        case sema::PtrOriginKind::Null:
            return llvm::ConstantPointerNull::get(llvm::PointerType::getUnqual(Abi.llvmContext()));
        case sema::PtrOriginKind::StaticGlobal:
            return globalAddress(Ptr.TargetSymbolDef, Ptr.TargetInstance, Ptr.Position.ByteOffset);
        case sema::PtrOriginKind::StaticReadonlyBytes:
            {
                auto* Blob = emitReadonlyBlobGlobal(Ptr.AllocOrBlobId);
                INK_RETURN_IF(!Blob, nullptr);
                INK_RETURN_IF(Ptr.Position.ByteOffset == 0U, Blob);
                auto* Offset = llvm::ConstantInt::get(Abi.pointerSizedIntType(), Ptr.Position.ByteOffset);
                return llvm::ConstantExpr::getGetElementPtr(llvm::Type::getInt8Ty(Abi.llvmContext()), Blob, Offset);
            }
        case sema::PtrOriginKind::ComptimeReadonlyCopy:
            {
                if (Ptr.TargetSymbolDef.valid())
                {
                    return globalAddress(Ptr.TargetSymbolDef, Ptr.TargetInstance, Ptr.Position.ByteOffset);
                }
                auto* SlotGlobal = emitReadonlySlotGlobal(Ptr.AllocOrBlobId);
                INK_RETURN_IF(!SlotGlobal, nullptr);
                INK_RETURN_IF(Ptr.Position.ByteOffset == 0U, SlotGlobal);
                auto* Offset = llvm::ConstantInt::get(Abi.pointerSizedIntType(), Ptr.Position.ByteOffset);
                return llvm::ConstantExpr::getGetElementPtr(llvm::Type::getInt8Ty(Abi.llvmContext()), SlotGlobal, Offset);
            }
        default:
            return nullptr;
        }
    }

    llvm::Constant* GlobalDataEmitter::lowerMaterializedConst(const sema::ComptimeValue& Val, hir::TypeId ExpectedType, llvm::Type* StorageTy)
    {
        switch (Val.Kind)
        {
        case sema::ComptimeValueKind::Bool:
            return StorageTy->isIntegerTy(hir::BoolStorageBits) ? llvm::ConstantInt::get(StorageTy, Val.boolValue() ? 1U : 0U, false) : nullptr;
        case sema::ComptimeValueKind::Char:
            return StorageTy->isIntegerTy(hir::CharStorageBits) ? llvm::ConstantInt::get(StorageTy, static_cast<std::uint64_t>(Val.charValue()), false) : nullptr;
        case sema::ComptimeValueKind::SignedInt:
        case sema::ComptimeValueKind::UnsignedInt:
            {
                auto* IntTy = llvm::dyn_cast<llvm::IntegerType>(StorageTy);
                INK_RETURN_IF(IntTy == nullptr, nullptr);
                const auto* Layout = Session.layoutTable().findLayout(ExpectedType);
                const bool IsEnum = Layout && Layout->EnumStorageType.valid();
                const auto* Nominal = IsEnum ? Session.layoutTable().findNominalInfo(ExpectedType) : nullptr;
                INK_RETURN_IF(IsEnum && (!Nominal || !Nominal->EnumTagType.valid()), nullptr);
                // The value pool follows the declared tag. A nonnegative
                // implicit i64 tag may be stored as u8, including 128..255.
                const auto& Logical = Session.typeTable().get(IsEnum ? Nominal->EnumTagType : ExpectedType);
                const bool Signed = Val.Kind == sema::ComptimeValueKind::SignedInt;
                INK_RETURN_IF(Signed ? !hir::isSignedIntegerType(Logical) : !hir::isUnsignedIntegerType(Logical), nullptr);
                const auto& Storage = Session.typeTable().get(IsEnum ? Layout->EnumStorageType : ExpectedType);
                const auto& IntVal = Val.intValue();
                if (hir::isSignedIntegerType(Storage))
                {
                    const auto Bits = IntVal.tryGetInt64();
                    return Bits && IntVal.fitsSigned(IntTy->getBitWidth()) ? llvm::ConstantInt::getSigned(IntTy, *Bits) : nullptr;
                }
                INK_RETURN_IF(!hir::isUnsignedIntegerType(Storage) || (Signed && IntVal.isNegative()), nullptr);
                const auto Bits = IntVal.tryGetUInt64();
                return Bits && IntVal.fitsUnsigned(IntTy->getBitWidth()) ? llvm::ConstantInt::get(IntTy, *Bits) : nullptr;
            }
        case sema::ComptimeValueKind::Float32:
            return StorageTy->isFloatTy() ? llvm::ConstantFP::get(StorageTy, Val.float32Value()) : nullptr;
        case sema::ComptimeValueKind::Float64:
            return StorageTy->isDoubleTy() ? llvm::ConstantFP::get(StorageTy, Val.float64Value()) : nullptr;
        case sema::ComptimeValueKind::String:
            return ExpectedType == Session.typeTable().builtinString() ? emitStaticStringConstant(Val.stringValue()) : nullptr;
        case sema::ComptimeValueKind::NullPtr:
            return (StorageTy->isPointerTy() || StorageTy->isStructTy()) ? llvm::Constant::getNullValue(StorageTy) : nullptr;
        case sema::ComptimeValueKind::FuncSym:
            {
                const sema::ComptimeFuncSym Sym = Val.funcSymValue();
                const auto& ExpectedInfo = Session.typeTable().get(ExpectedType);
                if (StorageTy->isStructTy() && ExpectedInfo.Kind == hir::SemTypeKind::Function && ExpectedInfo.FuncSig != nullptr && !hir::isSingleSlotFunction(*ExpectedInfo.FuncSig))
                {
                    auto* VTable = getOrEmitFuncDispatchTable(sema::FuncDispatchTargetKind::NamedFunc, Sym.FuncDef, Sym.InstanceKey, ExpectedType, *ExpectedInfo.FuncSig);
                    INK_RETURN_IF(!VTable, nullptr);
                    auto* StructTy = llvm::cast<llvm::StructType>(StorageTy);
                    return llvm::ConstantStruct::get(StructTy, {llvm::Constant::getNullValue(StructTy->getElementType(0U)), VTable});
                }
                if (auto* Registered = findDeclaredFunction({Sym.FuncDef, Sym.InstanceKey, 0U, hir::SynthLifecycleTag::None}))
                {
                    return StorageTy->isPointerTy() ? Registered : nullptr;
                }
                const sema::MangledSymbol Mangled = Mangler.mangleFunctionSymbol(Sym.FuncDef, Sym.InstanceKey);
                INK_RETURN_IF(Mangled.empty(), nullptr);
                const std::string LlvmName = formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi);
                return StorageTy->isPointerTy() ? LlvmMod.getFunction(LlvmName) : nullptr;
            }
        case sema::ComptimeValueKind::ClosureEntry:
            {
                const sema::ComptimeClosureEntry Entry = Val.closureEntryValue();
                INK_RETURN_IF(!StorageTy->isPointerTy(), nullptr);
                return getOrDeclareClosureEntry({Entry.ClosureType, Entry.TargetFuncType});
            }
        case sema::ComptimeValueKind::StaticGlobalAddr:
            {
                const sema::ComptimeGlobalAddr Addr = Val.globalAddrValue();
                return StorageTy->isPointerTy() ? globalAddress(Addr.GlobalDef, Addr.HostInstance, Addr.ByteOffset) : nullptr;
            }
        case sema::ComptimeValueKind::StaticGlobalSlice:
            {
                const auto& Type = Session.typeTable().get(ExpectedType);
                INK_RETURN_IF(Type.Kind != hir::SemTypeKind::Slice, nullptr);
                const auto Slice = Val.globalSliceValue();
                INK_RETURN_IF(Slice.Length == 0U, llvm::Constant::getNullValue(StorageTy));
                const auto* Base = Session.findVarDetail(Slice.GlobalDef, Slice.HostInstance);
                INK_RETURN_IF(!Base || !Session.typeTable().contains(Base->Type), nullptr);
                const auto& Array = Session.typeTable().get(Base->Type);
                INK_RETURN_IF(Array.Kind != hir::SemTypeKind::Array || Array.ElementType != Type.ElementType || Slice.Offset > Array.ArrayCount || Slice.Length > Array.ArrayCount - Slice.Offset, nullptr);
                auto* Element = Abi.lowerStorageType(Type.ElementType);
                INK_RETURN_IF(!Element || !Element->isSized(), nullptr);
                const auto Stride = LlvmMod.getDataLayout().getTypeAllocSize(Element).getFixedValue();
                INK_RETURN_IF(Stride == 0U || Slice.Offset > UINT64_MAX / Stride, nullptr);
                auto* Pointer = globalAddress(Slice.GlobalDef, Slice.HostInstance, Slice.Offset * Stride);
                INK_RETURN_IF(!Pointer, nullptr);
                return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(StorageTy), {Pointer, llvm::ConstantInt::get(Abi.pointerSizedIntType(), Slice.Length)});
            }
        case sema::ComptimeValueKind::Pointer:
            return StorageTy->isPointerTy() ? lowerConstPtrValue(Val.PtrPayload) : nullptr;
        case sema::ComptimeValueKind::SliceView:
            {
                INK_RETURN_IF(!StorageTy->isStructTy(), nullptr);
                INK_RETURN_IF(Val.SliceLen == 0U, llvm::Constant::getNullValue(StorageTy));
                auto* Ptr = lowerConstPtrValue(Val.PtrPayload);
                INK_RETURN_IF(!Ptr, nullptr);
                return llvm::ConstantStruct::get(llvm::cast<llvm::StructType>(StorageTy), {Ptr, llvm::ConstantInt::get(Abi.pointerSizedIntType(), Val.SliceLen)});
            }
        case sema::ComptimeValueKind::RuntimeTypeInfoVal:
            {
                auto* RttiGV = getOrEmitRuntimeTypeMetadata(Val.metaTypeValue());
                INK_RETURN_IF(!RttiGV, nullptr);
                if (auto* StructTy = llvm::dyn_cast<llvm::StructType>(StorageTy))
                {
                    return llvm::ConstantStruct::get(StructTy, {RttiGV});
                }
                return StorageTy->isPointerTy() ? static_cast<llvm::Constant*>(RttiGV) : nullptr;
            }
        case sema::ComptimeValueKind::FuncValue:
            {
                if (Val.PtrPayload.Origin == sema::PtrOriginKind::Null)
                {
                    return (StorageTy->isPointerTy() || StorageTy->isStructTy()) ? llvm::Constant::getNullValue(StorageTy) : nullptr;
                }
                if (Val.PtrPayload.Origin == sema::PtrOriginKind::FunctionSym)
                {
                    const auto SyntheticSym = sema::ComptimeValue::makeFuncSym(ExpectedType, Val.PtrPayload.TargetSymbolDef, Val.PtrPayload.TargetInstance);
                    return lowerMaterializedConst(SyntheticSym, ExpectedType, StorageTy);
                }
                return nullptr;
            }
        case sema::ComptimeValueKind::Union:
        case sema::ComptimeValueKind::Aggregate:
            return lowerAggregate(Val, ExpectedType, StorageTy);
        default:
            return nullptr;
        }
    }

    namespace
    {
        std::uint64_t packRuntimeInterfaceKey(hir::TypeId ImplType, hir::TypeId InterfaceType) noexcept
        {
            return (static_cast<std::uint64_t>(ImplType.Index) << std::numeric_limits<decltype(InterfaceType.Index)>::digits) | InterfaceType.Index;
        }

        sema::ReflectTypeKind fallbackTypeKind(const sema::SemaSession& Session, hir::TypeId Type) noexcept
        {
            const auto& T = Session.typeTable().get(Type);
            if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsOpaqueFfi))
            {
                return sema::ReflectTypeKind::Opaque;
            }
            if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface))
            {
                return sema::ReflectTypeKind::Interface;
            }
            if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsClass))
            {
                return sema::ReflectTypeKind::Class;
            }
            if ((T.Kind == hir::SemTypeKind::Nominal || T.Kind == hir::SemTypeKind::NominalInstance) && T.NominalDef.valid())
            {
                if (const auto* Hdr = Session.findLoadedDeclHeader(T.NominalDef))
                {
                    if (Hdr->Kind == sema::SemDeclKind::Union)
                    {
                        return sema::ReflectTypeKind::Union;
                    }
                    if (Hdr->Kind == sema::SemDeclKind::Enum)
                    {
                        return sema::ReflectTypeKind::Enum;
                    }
                }
            }
            return sema::ReflectTypeKind::Struct;
        }
    } // namespace

    sema::MachineLinkageKind GlobalDataEmitter::linkageForRuntimeType(hir::TypeId Type) const noexcept
    {
        if (const auto* Record = ReflectPlan.findTypeDesc(Type))
        {
            switch (Record->Linkage)
            {
            case sema::ReflectMetadataLinkage::ExternalStrong:
                return sema::MachineLinkageKind::ExternalStrong;
            case sema::ReflectMetadataLinkage::ExternalWeak:
                return sema::MachineLinkageKind::LinkOnceOdr;
            case sema::ReflectMetadataLinkage::ExternalDecl:
                return sema::MachineLinkageKind::ExternalDecl;
            case sema::ReflectMetadataLinkage::LocalInternal:
                return sema::MachineLinkageKind::LocalInternal;
            }
        }
        return sema::MachineLinkageKind::LinkOnceOdr;
    }

    frontend::ast::VisibilityKind GlobalDataEmitter::visibilityForRuntimeType(hir::TypeId Type) const noexcept
    {
        if (Session.typeTable().contains(Type))
        {
            const auto Def = Session.typeTable().get(Type).NominalDef;
            if (Def.valid())
            {
                if (const auto* Hdr = Session.findLoadedDeclHeader(Def))
                {
                    return Hdr->Visibility;
                }
            }
        }
        return frontend::ast::VisibilityKind::Default;
    }

    llvm::StructType* GlobalDataEmitter::typeDescStructType()
    {
        auto& Ctx = Abi.llvmContext();
        auto* Ptr = llvm::PointerType::getUnqual(Ctx);
        auto* USize = Abi.pointerSizedIntType();
        auto* SliceTy = llvm::StructType::get(Ctx, {Ptr, USize}, false);
        return llvm::StructType::get(Ctx, {llvm::Type::getInt32Ty(Ctx), Ptr, llvm::Type::getInt64Ty(Ctx), SliceTy}, false);
    }

    llvm::StructType* GlobalDataEmitter::interfaceIndexEntryType()
    {
        auto* Ptr = llvm::PointerType::getUnqual(Abi.llvmContext());
        return llvm::StructType::get(Abi.llvmContext(), {Ptr, Ptr}, false);
    }

    llvm::StructType* GlobalDataEmitter::interfaceIndexHeaderType()
    {
        auto* Ptr = llvm::PointerType::getUnqual(Abi.llvmContext());
        return llvm::StructType::get(Abi.llvmContext(), {Abi.pointerSizedIntType(), Ptr}, false);
    }

    llvm::StructType* GlobalDataEmitter::vtableHeaderType()
    {
        auto* Ptr = llvm::PointerType::getUnqual(Abi.llvmContext());
        auto* USize = Abi.pointerSizedIntType();
        // { type_desc_ptr, rtti_ptr, iface_table_ptr, size, align, drop_in_place, delete_thunk }
        return llvm::StructType::get(Abi.llvmContext(), {Ptr, Ptr, Ptr, USize, USize, Ptr, Ptr}, false);
    }

    llvm::GlobalVariable* GlobalDataEmitter::getOrEmitTypeDescriptor(hir::TypeId Type)
    {
        INK_RETURN_IF(!Type.valid() || !Session.typeTable().contains(Type), nullptr);
        if (const auto It = EmittedTypeDescs.find(Type); It != EmittedTypeDescs.end())
        {
            return It->second;
        }
        const std::string Name = Mangler.mangleTypeDesc(Type);
        INK_RETURN_IF(Name.empty(), nullptr);
        if (auto* Existing = LlvmMod.getNamedGlobal(Name))
        {
            EmittedTypeDescs[Type] = Existing;
            return Existing;
        }

        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* DescTy = typeDescStructType();
        const auto Linkage = linkageForRuntimeType(Type);
        const auto Vis = visibilityForRuntimeType(Type);

        auto* GV = new llvm::GlobalVariable(LlvmMod, DescTy, true, toLlvmLinkage(Linkage), nullptr, Name);
        GV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
        applyVisibilityAndComdat(LlvmMod, *GV, Linkage, false, Vis);
        EmittedTypeDescs[Type] = GV;

        std::uint32_t KindOrd = 0U;
        hir::TypeId BaseType;
        std::uint64_t Hash64 = 0U;
        std::vector<std::uint8_t> KeyBytes;
        if (const auto* Rec = ReflectPlan.findTypeDesc(Type))
        {
            KindOrd = Rec->TypeKindOrdinal;
            BaseType = Rec->DirectBaseType;
            Hash64 = Rec->TypeKeyHash64;
            KeyBytes = Rec->TypeKeyBytes;
        }
        else
        {
            KindOrd = static_cast<std::uint32_t>(fallbackTypeKind(Session, Type));
            if (const auto* Info = Session.layoutTable().findNominalInfo(Type))
            {
                BaseType = Info->DirectBaseType;
            }
            const sema::TypeKeyEncoder Encoder(Session);
            const auto Encoded = Encoder.encodeType(Type);
            Hash64 = Encoded.Hash64;
            KeyBytes = Encoded.Bytes;
        }

        llvm::Constant* BaseConst = llvm::ConstantPointerNull::get(PtrTy);
        if (BaseType.valid())
        {
            auto* BaseDesc = getOrEmitTypeDescriptor(BaseType);
            INK_RETURN_IF(!BaseDesc, nullptr);
            BaseConst = BaseDesc;
        }

        llvm::Constant* KeyPtrConst = llvm::ConstantPointerNull::get(PtrTy);
        if (!KeyBytes.empty())
        {
            auto* BytesArr = llvm::ConstantDataArray::get(Ctx, llvm::ArrayRef<std::uint8_t>(KeyBytes.data(), KeyBytes.size()));
            auto* KeyBuf = new llvm::GlobalVariable(LlvmMod, BytesArr->getType(), true, llvm::GlobalValue::PrivateLinkage, BytesArr, ".ink.tkey." + std::to_string(NextKeyBufId++));
            KeyBuf->setAlignment(llvm::Align(1U));
            KeyPtrConst = KeyBuf;
        }
        auto* SliceTy = llvm::cast<llvm::StructType>(DescTy->getElementType(3U));
        auto* KeySlice = llvm::ConstantStruct::get(SliceTy, {KeyPtrConst, llvm::ConstantInt::get(USizeTy, KeyBytes.size())});
        auto* Init = llvm::ConstantStruct::get(DescTy, {llvm::ConstantInt::get(llvm::Type::getInt32Ty(Ctx), KindOrd), BaseConst, llvm::ConstantInt::get(llvm::Type::getInt64Ty(Ctx), Hash64), KeySlice});
        GV->setInitializer(Init);
        return GV;
    }

    llvm::Function* GlobalDataEmitter::getOrDeclareDropInPlaceThunk(hir::TypeId Type)
    {
        const std::string Name = Mangler.mangleDropInPlace(Type);
        INK_RETURN_IF(Name.empty(), nullptr);
        auto& Ctx = Abi.llvmContext();
        auto* FnTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), {llvm::PointerType::getUnqual(Ctx)}, false);
        if (auto* Existing = LlvmMod.getFunction(Name))
        {
            return Existing->getFunctionType() == FnTy ? Existing : nullptr;
        }
        const auto Linkage = linkageForRuntimeType(Type);
        auto* Fn = llvm::Function::Create(FnTy, toLlvmLinkage(Linkage), Name, &LlvmMod);
        Fn->addFnAttr(llvm::Attribute::NoUnwind);
        applyVisibilityAndComdat(LlvmMod, *Fn, Linkage, false, visibilityForRuntimeType(Type));
        PendingDrops.push_back({Type, Fn});
        return Fn;
    }

    llvm::Function* GlobalDataEmitter::getOrDeclareDeleteThunk(hir::TypeId Type)
    {
        const std::string Name = Mangler.mangleDeleteThunk(Type);
        INK_RETURN_IF(Name.empty(), nullptr);
        auto& Ctx = Abi.llvmContext();
        auto* FnTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), {llvm::PointerType::getUnqual(Ctx)}, false);
        if (auto* Existing = LlvmMod.getFunction(Name))
        {
            return Existing->getFunctionType() == FnTy ? Existing : nullptr;
        }
        const auto Linkage = linkageForRuntimeType(Type);
        auto* Fn = llvm::Function::Create(FnTy, toLlvmLinkage(Linkage), Name, &LlvmMod);
        Fn->addFnAttr(llvm::Attribute::NoUnwind);
        applyVisibilityAndComdat(LlvmMod, *Fn, Linkage, false, visibilityForRuntimeType(Type));
        PendingDeletes.push_back({Type, Fn});
        return Fn;
    }

    llvm::Function* GlobalDataEmitter::getOrDeclareInterfaceDefaultAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, hir::TypeId DefaultOriginInterface, hir::DefId MethodDef, const hir::SemFuncSig& SlotSig)
    {
        const std::string Name = Mangler.mangleInterfaceDefaultAdapter(ImplType, InterfaceType, DefaultOriginInterface, MethodDef);
        INK_RETURN_IF(Name.empty(), nullptr);
        const auto SlotAbi = Abi.lowerInterfaceSlotSignature(SlotSig);
        INK_RETURN_IF(!SlotAbi, nullptr);
        if (auto* Existing = LlvmMod.getFunction(Name))
        {
            return Existing->getFunctionType() == SlotAbi->LlvmFuncType ? Existing : nullptr;
        }
        const auto Linkage = linkageForRuntimeType(ImplType);
        auto* Fn = llvm::Function::Create(SlotAbi->LlvmFuncType, toLlvmLinkage(Linkage), Name, &LlvmMod);
        Abi.applyFunctionAttributes(*Fn, *SlotAbi);
        applyVisibilityAndComdat(LlvmMod, *Fn, Linkage, false, visibilityForRuntimeType(ImplType));
        PendingDefaults.push_back({ImplType, InterfaceType, DefaultOriginInterface, MethodDef, Fn, SlotSig});
        return Fn;
    }

    llvm::Function* GlobalDataEmitter::getOrDeclareInterfaceSlotAdapter(hir::TypeId ImplType, hir::TypeId InterfaceType, std::uint32_t SlotIndex, hir::ResolvedMethodRef ImplMethod, const hir::SemFuncSig& SlotSig)
    {
        const std::string Name = Mangler.mangleInterfaceSlotAdapter(ImplType, InterfaceType, SlotIndex);
        INK_RETURN_IF(Name.empty(), nullptr);
        const auto SlotAbi = Abi.lowerInterfaceSlotSignature(SlotSig);
        INK_RETURN_IF(!SlotAbi, nullptr);
        if (auto* Existing = LlvmMod.getFunction(Name))
        {
            return Existing->getFunctionType() == SlotAbi->LlvmFuncType ? Existing : nullptr;
        }
        const auto Linkage = linkageForRuntimeType(ImplType);
        auto* Fn = llvm::Function::Create(SlotAbi->LlvmFuncType, toLlvmLinkage(Linkage), Name, &LlvmMod);
        Abi.applyFunctionAttributes(*Fn, *SlotAbi);
        applyVisibilityAndComdat(LlvmMod, *Fn, Linkage, false, visibilityForRuntimeType(ImplType));
        PendingSlotAdapters.push_back({ImplType, InterfaceType, SlotIndex, ImplMethod, Fn, SlotSig});
        return Fn;
    }

    llvm::Constant* GlobalDataEmitter::buildVTableHeaderConstant(hir::TypeId TargetType)
    {
        auto* PtrTy = llvm::PointerType::getUnqual(Abi.llvmContext());
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* TypeDesc = getOrEmitTypeDescriptor(TargetType);
        auto* IfaceIndex = getOrEmitInterfaceIndex(TargetType);
        auto* DropFn = getOrDeclareDropInPlaceThunk(TargetType);
        auto* DeleteFn = getOrDeclareDeleteThunk(TargetType);
        const auto* Layout = Session.layoutTable().findLayout(TargetType);
        INK_RETURN_IF(!TypeDesc || !IfaceIndex || !DropFn || !DeleteFn || !Layout, nullptr);
        llvm::Constant* RttiPtr = llvm::ConstantPointerNull::get(PtrTy);
        if (ReflectPlan.findTypeMetadata(TargetType) != nullptr)
        {
            if (auto* RttiGV = getOrEmitRuntimeTypeMetadata(TargetType))
            {
                RttiPtr = RttiGV;
            }
        }
        return llvm::ConstantStruct::get(vtableHeaderType(), {TypeDesc, RttiPtr, IfaceIndex, llvm::ConstantInt::get(USizeTy, Layout->ByteSize), llvm::ConstantInt::get(USizeTy, Layout->ByteAlign), DropFn, DeleteFn});
    }

    llvm::GlobalVariable* GlobalDataEmitter::getOrEmitInterfaceIndex(hir::TypeId ImplType)
    {
        INK_RETURN_IF(!ImplType.valid() || !Session.typeTable().contains(ImplType), nullptr);
        if (const auto It = EmittedInterfaceIndices.find(ImplType); It != EmittedInterfaceIndices.end())
        {
            return It->second;
        }
        const std::string Name = Mangler.mangleInterfaceIndex(ImplType);
        INK_RETURN_IF(Name.empty(), nullptr);
        if (auto* Existing = LlvmMod.getNamedGlobal(Name))
        {
            EmittedInterfaceIndices[ImplType] = Existing;
            return Existing;
        }

        auto* HeaderTy = interfaceIndexHeaderType();
        const auto Linkage = linkageForRuntimeType(ImplType);
        const auto Vis = visibilityForRuntimeType(ImplType);
        auto* GV = new llvm::GlobalVariable(LlvmMod, HeaderTy, true, toLlvmLinkage(Linkage), nullptr, Name);
        GV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
        applyVisibilityAndComdat(LlvmMod, *GV, Linkage, false, Vis);
        EmittedInterfaceIndices[ImplType] = GV;

        std::vector<hir::TypeId> SortedIfaces;
        if (const auto* Rec = ReflectPlan.findTypeDesc(ImplType))
        {
            SortedIfaces.reserve(Rec->InterfaceIndex.size());
            for (const auto& Entry : Rec->InterfaceIndex)
            {
                SortedIfaces.push_back(Entry.InterfaceType);
            }
        }
        else if (const auto* Hier = Session.findNominalHierarchy(ImplType); Hier && !hir::hasTypeFlag(Session.typeTable().get(ImplType).Flags, hir::TypeFlags::IsInterface))
        {
            const sema::TypeKeyEncoder Encoder(Session);
            struct SortItem
            {
                    hir::TypeId Iface;
                    std::uint64_t Hash64;
                    std::vector<std::uint8_t> Bytes;
            };
            std::vector<SortItem> Items;
            for (const hir::TypeId Iface : Hier->AllInterfaces)
            {
                const auto Key = Encoder.encodeType(Iface);
                Items.push_back({Iface, Key.Hash64, Key.Bytes});
            }
            std::sort(Items.begin(), Items.end(), [](const SortItem& A, const SortItem& B)
                      {
                          INK_RETURN_IF(A.Hash64 != B.Hash64, A.Hash64 < B.Hash64);
                          return A.Bytes < B.Bytes;
                      });
            for (const auto& Item : Items)
            {
                SortedIfaces.push_back(Item.Iface);
            }
        }

        auto* PtrTy = llvm::PointerType::getUnqual(Abi.llvmContext());
        auto* USizeTy = Abi.pointerSizedIntType();
        llvm::Constant* EntriesPtr = llvm::ConstantPointerNull::get(PtrTy);
        if (!SortedIfaces.empty())
        {
            auto* EntryTy = interfaceIndexEntryType();
            std::vector<llvm::Constant*> Entries;
            Entries.reserve(SortedIfaces.size());
            for (const hir::TypeId Iface : SortedIfaces)
            {
                auto* IfaceDesc = getOrEmitTypeDescriptor(Iface);
                auto* ITable = getOrEmitInterfaceTable(ImplType, Iface);
                INK_RETURN_IF(!IfaceDesc || !ITable, nullptr);
                Entries.push_back(llvm::ConstantStruct::get(EntryTy, {IfaceDesc, ITable}));
            }
            auto* ArrTy = llvm::ArrayType::get(EntryTy, Entries.size());
            auto* EntriesGV = new llvm::GlobalVariable(LlvmMod, ArrTy, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(ArrTy, Entries), ".ink.iidx." + std::to_string(NextKeyBufId++));
            EntriesGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
            EntriesPtr = EntriesGV;
        }
        GV->setInitializer(llvm::ConstantStruct::get(HeaderTy, {llvm::ConstantInt::get(USizeTy, SortedIfaces.size()), EntriesPtr}));
        return GV;
    }

    llvm::GlobalVariable* GlobalDataEmitter::getOrEmitInterfaceTable(hir::TypeId ImplType, hir::TypeId InterfaceType)
    {
        INK_RETURN_IF(!ImplType.valid() || !InterfaceType.valid(), nullptr);
        const std::uint64_t CacheKey = packRuntimeInterfaceKey(ImplType, InterfaceType);
        if (const auto It = EmittedInterfaceTables.find(CacheKey); It != EmittedInterfaceTables.end())
        {
            return It->second;
        }
        const std::string Name = Mangler.mangleInterfaceTable(ImplType, InterfaceType);
        INK_RETURN_IF(Name.empty(), nullptr);
        if (auto* Existing = LlvmMod.getNamedGlobal(Name))
        {
            EmittedInterfaceTables[CacheKey] = Existing;
            return Existing;
        }

        const auto* Layout = Session.layoutTable().findInterfaceTable(ImplType, InterfaceType);
        const auto* IfaceHier = Session.findNominalHierarchy(InterfaceType);
        INK_RETURN_IF(!Layout || !IfaceHier, nullptr);
        const auto BindIt = IfaceHier->InterfaceBindings.find(InterfaceType);
        INK_RETURN_IF(BindIt == IfaceHier->InterfaceBindings.end(), nullptr);

        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* HeaderTy = vtableHeaderType();
        auto* ParentsArrTy = llvm::ArrayType::get(PtrTy, Layout->DirectParentInterfaces.size());
        auto* MethodsArrTy = llvm::ArrayType::get(PtrTy, Layout->MethodImplSlots.size());
        auto* TableTy = llvm::StructType::get(Ctx, {HeaderTy, ParentsArrTy, MethodsArrTy}, false);

        const auto Linkage = linkageForRuntimeType(ImplType);
        const auto Vis = visibilityForRuntimeType(ImplType);
        auto* GV = new llvm::GlobalVariable(LlvmMod, TableTy, true, toLlvmLinkage(Linkage), nullptr, Name);
        GV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
        applyVisibilityAndComdat(LlvmMod, *GV, Linkage, false, Vis);
        EmittedInterfaceTables[CacheKey] = GV;

        auto* HeaderConst = buildVTableHeaderConstant(ImplType);
        INK_RETURN_IF(!HeaderConst, nullptr);

        std::vector<llvm::Constant*> ParentTables;
        ParentTables.reserve(Layout->DirectParentInterfaces.size());
        for (const hir::TypeId ParentIface : Layout->DirectParentInterfaces)
        {
            auto* ParentTbl = getOrEmitInterfaceTable(ImplType, ParentIface);
            INK_RETURN_IF(!ParentTbl, nullptr);
            ParentTables.push_back(ParentTbl);
        }

        std::vector<llvm::Constant*> MethodEntries;
        MethodEntries.reserve(Layout->MethodImplSlots.size());
        for (std::uint32_t SlotIdx = 0U; SlotIdx < Layout->MethodImplSlots.size(); ++SlotIdx)
        {
            const auto& Entry = Layout->MethodImplSlots[SlotIdx];
            INK_RETURN_IF(SlotIdx >= BindIt->second.size() || !Entry.ImplMethod.valid(), nullptr);
            const auto* ReqDetail = Session.findFunctionDetail(BindIt->second[SlotIdx].Requirement.MethodDef);
            INK_RETURN_IF(!ReqDetail, nullptr);
            const hir::SemFuncSig& SlotSig = ReqDetail->Signature.CanonicalSig;

            llvm::Function* SlotFn = nullptr;
            if (Entry.IsAdoptedDefault)
            {
                SlotFn = getOrDeclareInterfaceDefaultAdapter(ImplType, InterfaceType, Entry.DefaultOriginInterface, Entry.ImplMethod.MethodDef, SlotSig);
            }
            else
            {
                llvm::Function* ImplFn = findDeclaredFunction({Entry.ImplMethod.MethodDef, Entry.ImplMethod.InstanceKey, 0U, hir::SynthLifecycleTag::None});
                if (!ImplFn)
                {
                    const auto Mangled = Mangler.mangleFunctionSymbol(Entry.ImplMethod.MethodDef, Entry.ImplMethod.InstanceKey);
                    ImplFn = !Mangled.empty() ? LlvmMod.getFunction(formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi)) : nullptr;
                }
                INK_RETURN_IF(!ImplFn, nullptr);
                const auto SlotAbi = Abi.lowerInterfaceSlotSignature(SlotSig);
                INK_RETURN_IF(!SlotAbi, nullptr);
                if (ImplFn->getFunctionType() == SlotAbi->LlvmFuncType && ImplFn->getCallingConv() == SlotAbi->CallingConv)
                {
                    SlotFn = ImplFn;
                }
                else
                {
                    SlotFn = getOrDeclareInterfaceSlotAdapter(ImplType, InterfaceType, SlotIdx, Entry.ImplMethod, SlotSig);
                }
            }
            INK_RETURN_IF(!SlotFn, nullptr);
            MethodEntries.push_back(SlotFn);
        }

        auto* Init = llvm::ConstantStruct::get(TableTy, {HeaderConst, llvm::ConstantArray::get(ParentsArrTy, ParentTables), llvm::ConstantArray::get(MethodsArrTy, MethodEntries)});
        GV->setInitializer(Init);
        return GV;
    }

    llvm::GlobalVariable* GlobalDataEmitter::getOrEmitClassVTable(hir::TypeId ClassType)
    {
        INK_RETURN_IF(!ClassType.valid() || !Session.typeTable().contains(ClassType), nullptr);
        if (const auto It = EmittedClassVTables.find(ClassType); It != EmittedClassVTables.end())
        {
            return It->second;
        }
        const std::string Name = Mangler.mangleClassVTable(ClassType);
        INK_RETURN_IF(Name.empty(), nullptr);
        if (auto* Existing = LlvmMod.getNamedGlobal(Name))
        {
            EmittedClassVTables[ClassType] = Existing;
            return Existing;
        }

        const auto* VTable = Session.layoutTable().findClassVTable(ClassType);
        const std::size_t SlotCount = VTable ? VTable->MethodSlots.size() : 0U;
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* HeaderTy = vtableHeaderType();
        auto* MethodsArrTy = llvm::ArrayType::get(PtrTy, SlotCount);
        auto* TableTy = llvm::StructType::get(Ctx, {HeaderTy, MethodsArrTy}, false);

        const auto Linkage = linkageForRuntimeType(ClassType);
        const auto Vis = visibilityForRuntimeType(ClassType);
        auto* GV = new llvm::GlobalVariable(LlvmMod, TableTy, true, toLlvmLinkage(Linkage), nullptr, Name);
        GV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
        applyVisibilityAndComdat(LlvmMod, *GV, Linkage, false, Vis);
        EmittedClassVTables[ClassType] = GV;

        auto* HeaderConst = buildVTableHeaderConstant(ClassType);
        INK_RETURN_IF(!HeaderConst, nullptr);

        std::vector<llvm::Constant*> MethodEntries;
        MethodEntries.reserve(SlotCount);
        if (VTable)
        {
            for (const auto& Slot : VTable->MethodSlots)
            {
                llvm::Function* Fn = findDeclaredFunction({Slot.MethodDef, Slot.InstanceKey, 0U, hir::SynthLifecycleTag::None});
                if (!Fn)
                {
                    const auto Mangled = Mangler.mangleFunctionSymbol(Slot.MethodDef, Slot.InstanceKey);
                    Fn = !Mangled.empty() ? LlvmMod.getFunction(formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi)) : nullptr;
                }
                INK_RETURN_IF(!Fn, nullptr);
                MethodEntries.push_back(Fn);
            }
        }
        GV->setInitializer(llvm::ConstantStruct::get(TableTy, {HeaderConst, llvm::ConstantArray::get(MethodsArrTy, MethodEntries)}));
        return GV;
    }

    llvm::StructType* GlobalDataEmitter::funcDispatchTableType()
    {
        auto* PtrTy = llvm::PointerType::getUnqual(Abi.llvmContext());
        return llvm::StructType::get(Abi.llvmContext(), {PtrTy, PtrTy, PtrTy}, false);
    }

    ClosureStorageMode GlobalDataEmitter::closureStorageMode(hir::TypeId ClosureType) const noexcept
    {
        if (!ClosureType.valid() || !Session.typeTable().contains(ClosureType))
        {
            return ClosureStorageMode::ZeroCapture;
        }
        const auto& Info = Session.typeTable().get(ClosureType);
        if (Info.Kind != hir::SemTypeKind::Closure || Info.ClosureCaptures.empty())
        {
            return ClosureStorageMode::ZeroCapture;
        }
        const auto* Layout = Session.layoutTable().findLayout(ClosureType);
        if (!Layout)
        {
            return ClosureStorageMode::Heap;
        }
        const std::uint64_t StorageBytes = std::max<std::uint64_t>(Session.target().pointerByteWidth(), Session.target().functionPointerByteWidth());
        const std::uint64_t StorageAlign = std::max<std::uint64_t>(Session.target().pointerAlignment(), Session.target().functionPointerAlignment());
        return (Layout->ByteSize <= StorageBytes && Layout->ByteAlign <= StorageAlign) ? ClosureStorageMode::Inline : ClosureStorageMode::Heap;
    }

    llvm::Function* GlobalDataEmitter::getOrDeclareClosureEntry(const sema::ClosureEntryKey& Key, sema::MachineLinkageKind Linkage)
    {
        INK_RETURN_IF(!Key.ClosureType.valid() || !Key.TargetFuncType.valid(), nullptr);
        const std::string Name = Mangler.mangleClosureEntry(Key);
        INK_RETURN_IF(Name.empty(), nullptr);
        if (const auto It = EmittedClosureEntries.find(Name); It != EmittedClosureEntries.end())
        {
            return It->second;
        }
        const auto& TargetInfo = Session.typeTable().get(Key.TargetFuncType);
        INK_RETURN_IF(TargetInfo.Kind != hir::SemTypeKind::Function || TargetInfo.FuncSig == nullptr, nullptr);
        const auto Lowered = Abi.lowerFunctionSignature(*TargetInfo.FuncSig, false);
        INK_RETURN_IF(!Lowered, nullptr);
        auto* Fn = LlvmMod.getFunction(Name);
        if (!Fn)
        {
            Fn = llvm::Function::Create(Lowered->LlvmFuncType, toLlvmLinkage(Linkage), Name, &LlvmMod);
            Fn->setCallingConv(Lowered->CallingConv);
            Abi.applyFunctionAttributes(*Fn, *Lowered);
            applyVisibilityAndComdat(LlvmMod, *Fn, Linkage, false, frontend::ast::VisibilityKind::Private);
            PendingClosureEntries.push_back({Key, Fn});
        }
        EmittedClosureEntries[Name] = Fn;
        return Fn;
    }

    llvm::GlobalVariable* GlobalDataEmitter::getOrEmitFuncDispatchTable(sema::FuncDispatchTargetKind TargetKind, hir::DefId TargetDef, const hir::MonomorphKey* InstanceKey, hir::TypeId ClosureOrFuncType, const hir::SemFuncSig& Sig, sema::MachineLinkageKind Linkage)
    {
        const std::string TableName = Mangler.mangleFuncDispatchTable(TargetKind, TargetDef, InstanceKey, ClosureOrFuncType);
        INK_RETURN_IF(TableName.empty(), nullptr);
        if (const auto It = EmittedFuncDispatchTables.find(TableName); It != EmittedFuncDispatchTables.end())
        {
            return It->second;
        }
        if (auto* Existing = LlvmMod.getNamedGlobal(TableName))
        {
            EmittedFuncDispatchTables[TableName] = Existing;
            return Existing;
        }

        const auto InvokeAbi = Abi.lowerFunctionSignature(Sig, true);
        INK_RETURN_IF(!InvokeAbi, nullptr);
        const std::string InvokeName = Mangler.mangleFuncInvokeThunk(TargetKind, TargetDef, InstanceKey, ClosureOrFuncType);
        INK_RETURN_IF(InvokeName.empty(), nullptr);
        auto* InvokeFn = LlvmMod.getFunction(InvokeName);
        if (!InvokeFn)
        {
            InvokeFn = llvm::Function::Create(InvokeAbi->LlvmFuncType, toLlvmLinkage(Linkage), InvokeName, &LlvmMod);
            InvokeFn->setCallingConv(InvokeAbi->CallingConv);
            Abi.applyFunctionAttributes(*InvokeFn, *InvokeAbi);
            applyVisibilityAndComdat(LlvmMod, *InvokeFn, Linkage, false, frontend::ast::VisibilityKind::Private);
        }

        const ClosureStorageMode Mode = TargetKind == sema::FuncDispatchTargetKind::Closure ? closureStorageMode(ClosureOrFuncType) : ClosureStorageMode::ZeroCapture;
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        llvm::Function* DestroyFn = nullptr;
        llvm::Function* TakeInvokeFn = nullptr;
        if (TargetKind == sema::FuncDispatchTargetKind::Closure && Mode != ClosureStorageMode::ZeroCapture)
        {
            const auto& ClosureInfo = Session.typeTable().get(ClosureOrFuncType);
            const bool NeedsDestroy = Mode == ClosureStorageMode::Heap || !hir::hasTypeFlag(ClosureInfo.Flags, hir::TypeFlags::HasTrivialDrop);
            if (NeedsDestroy)
            {
                const std::string DestroyName = Mangler.mangleFuncDestroyThunk(TargetKind, TargetDef, InstanceKey, ClosureOrFuncType);
                INK_RETURN_IF(DestroyName.empty(), nullptr);
                auto* DestroyTy = llvm::FunctionType::get(llvm::Type::getVoidTy(Ctx), {PtrTy}, false);
                DestroyFn = LlvmMod.getFunction(DestroyName);
                if (!DestroyFn)
                {
                    DestroyFn = llvm::Function::Create(DestroyTy, toLlvmLinkage(Linkage), DestroyName, &LlvmMod);
                    DestroyFn->addFnAttr(llvm::Attribute::NoUnwind);
                    applyVisibilityAndComdat(LlvmMod, *DestroyFn, Linkage, false, frontend::ast::VisibilityKind::Private);
                }
            }
            const auto* ClosureHdr = TargetDef.valid() ? Session.findLoadedDeclHeader(TargetDef) : nullptr;
            if (ClosureHdr && ClosureHdr->IsAsync)
            {
                const std::string TakeName = Mangler.mangleFuncTakeInvokeThunk(TargetKind, TargetDef, InstanceKey, ClosureOrFuncType);
                INK_RETURN_IF(TakeName.empty(), nullptr);
                TakeInvokeFn = LlvmMod.getFunction(TakeName);
                if (!TakeInvokeFn)
                {
                    TakeInvokeFn = llvm::Function::Create(InvokeAbi->LlvmFuncType, toLlvmLinkage(Linkage), TakeName, &LlvmMod);
                    TakeInvokeFn->setCallingConv(InvokeAbi->CallingConv);
                    Abi.applyFunctionAttributes(*TakeInvokeFn, *InvokeAbi);
                    applyVisibilityAndComdat(LlvmMod, *TakeInvokeFn, Linkage, false, frontend::ast::VisibilityKind::Private);
                }
            }
        }

        auto* TableTy = funcDispatchTableType();
        auto* Init = llvm::ConstantStruct::get(TableTy, {
                                                            InvokeFn,
                                                            DestroyFn ? static_cast<llvm::Constant*>(DestroyFn) : llvm::ConstantPointerNull::get(PtrTy),
                                                            TakeInvokeFn ? static_cast<llvm::Constant*>(TakeInvokeFn) : llvm::ConstantPointerNull::get(PtrTy),
                                                        });
        auto* GV = new llvm::GlobalVariable(LlvmMod, TableTy, true, toLlvmLinkage(Linkage), Init, TableName);
        GV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
        applyVisibilityAndComdat(LlvmMod, *GV, Linkage, false, frontend::ast::VisibilityKind::Private);
        EmittedFuncDispatchTables[TableName] = GV;
        PendingFuncThunks.push_back({TargetKind, TargetDef, InstanceKey, ClosureOrFuncType, Sig, Mode, InvokeFn, DestroyFn, TakeInvokeFn});
        return GV;
    }

    llvm::StructType* GlobalDataEmitter::rttiKeySliceType()
    {
        auto& Ctx = Abi.llvmContext();
        return llvm::StructType::get(Ctx, {llvm::PointerType::getUnqual(Ctx), Abi.pointerSizedIntType(), llvm::Type::getInt64Ty(Ctx)}, false);
    }

    llvm::StructType* GlobalDataEmitter::rttiTagMetadataType()
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* StrTy = Abi.lowerStorageType(Session.typeTable().builtinString());
        auto* KeyTy = rttiKeySliceType();
        // { name, tagTypeRtti, rawDataPtr, targetKey, targetKind(i8), recordTypeKey, typeOccurrence(i32) }
        return llvm::StructType::get(Ctx, {StrTy, PtrTy, PtrTy, KeyTy, llvm::Type::getInt8Ty(Ctx), KeyTy, llvm::Type::getInt32Ty(Ctx)}, false);
    }

    llvm::StructType* GlobalDataEmitter::rttiFieldMetadataType()
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* StrTy = Abi.lowerStorageType(Session.typeTable().builtinString());
        auto* KeyTy = rttiKeySliceType();
        // { name, offset, size, effectiveAlign, fieldTypeRtti, flags(i8), tagsPtr, tagsLen, queryHostKey, ownerKey, fieldTypeKey }
        return llvm::StructType::get(Ctx, {StrTy, USizeTy, USizeTy, USizeTy, PtrTy, llvm::Type::getInt8Ty(Ctx), PtrTy, USizeTy, KeyTy, KeyTy, KeyTy}, false);
    }

    llvm::StructType* GlobalDataEmitter::rttiMethodMetadataType()
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* StrTy = Abi.lowerStorageType(Session.typeTable().builtinString());
        auto* KeyTy = rttiKeySliceType();
        // { sourceIfaceRtti, name, flags(i8), paramCount(usize), tagsPtr, tagsLen, queryHostKey, declIdentityKey, sourceIfaceKey }
        return llvm::StructType::get(Ctx, {PtrTy, StrTy, llvm::Type::getInt8Ty(Ctx), USizeTy, PtrTy, USizeTy, KeyTy, KeyTy, KeyTy}, false);
    }

    llvm::StructType* GlobalDataEmitter::rttiVariantMetadataType()
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* StrTy = Abi.lowerStorageType(Session.typeTable().builtinString());
        auto* KeyTy = rttiKeySliceType();
        // { name, isSigned(i8), signedVal(i64), unsignedVal(i64), tagsPtr, tagsLen, enumKey }
        return llvm::StructType::get(Ctx, {StrTy, llvm::Type::getInt8Ty(Ctx), llvm::Type::getInt64Ty(Ctx), llvm::Type::getInt64Ty(Ctx), PtrTy, USizeTy, KeyTy}, false);
    }

    llvm::StructType* GlobalDataEmitter::rttiTypeMetadataType()
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* StrTy = Abi.lowerStorageType(Session.typeTable().builtinString());
        auto* KeyTy = rttiKeySliceType();
        // 0:name, 1:typeKind(i32), 2:size, 3:align, 4:baseTypeRtti, 5:directIfacesPtr, 6:directIfacesLen,
        // 7:allIfacesPtr, 8:allIfacesLen, 9:fieldsPtr, 10:fieldsLen, 11:methodsPtr, 12:methodsLen,
        // 13:tagStorageSignedState(i8: 0=none,1=false,2=true), 14:variantsPtr, 15:variantsLen, 16:tagsPtr, 17:tagsLen, 18:selfTypeKey
        return llvm::StructType::get(Ctx, {StrTy, llvm::Type::getInt32Ty(Ctx), USizeTy, USizeTy, PtrTy, PtrTy, USizeTy, PtrTy, USizeTy, PtrTy, USizeTy, PtrTy, USizeTy, llvm::Type::getInt8Ty(Ctx), PtrTy, USizeTy, PtrTy, USizeTy, KeyTy}, false);
    }

    llvm::Constant* GlobalDataEmitter::emitKeySliceConstant(std::uint64_t Hash64, std::span<const std::uint8_t> Bytes)
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        llvm::Constant* DataPtr = llvm::ConstantPointerNull::get(PtrTy);
        if (!Bytes.empty())
        {
            llvm::Constant* DataConst = llvm::ConstantDataArray::get(Ctx, llvm::ArrayRef<std::uint8_t>(Bytes.data(), Bytes.size()));
            auto* DataGV = new llvm::GlobalVariable(LlvmMod, DataConst->getType(), true, llvm::GlobalValue::PrivateLinkage, DataConst, ".ink.rkey." + std::to_string(NextKeyBufId++));
            DataGV->setAlignment(llvm::Align(1U));
            DataGV->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
            DataPtr = DataGV;
        }
        return llvm::ConstantStruct::get(rttiKeySliceType(), {DataPtr, llvm::ConstantInt::get(USizeTy, Bytes.size()), llvm::ConstantInt::get(llvm::Type::getInt64Ty(Ctx), Hash64)});
    }

    llvm::GlobalVariable* GlobalDataEmitter::getOrEmitKeySliceGlobal(std::uint64_t Hash64, std::span<const std::uint8_t> Bytes)
    {
        auto* Init = emitKeySliceConstant(Hash64, Bytes);
        auto* GV = new llvm::GlobalVariable(LlvmMod, Init->getType(), true, llvm::GlobalValue::PrivateLinkage, Init, ".ink.rkslice." + std::to_string(NextKeyBufId++));
        GV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
        GV->setUnnamedAddr(llvm::GlobalValue::UnnamedAddr::Global);
        return GV;
    }

    std::pair<llvm::Constant*, llvm::Constant*> GlobalDataEmitter::emitRuntimeTagsHandleSlice(std::span<const sema::RuntimeTagRecord> Tags)
    {
        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        if (Tags.empty())
        {
            return {llvm::ConstantPointerNull::get(PtrTy), llvm::ConstantInt::get(USizeTy, 0U)};
        }
        auto* TagMetaTy = rttiTagMetadataType();
        auto* HandleTy = llvm::StructType::get(Ctx, {PtrTy}, false);
        std::vector<llvm::Constant*> Handles;
        Handles.reserve(Tags.size());
        for (const auto& Tag : Tags)
        {
            llvm::Constant* RawDataPtr = llvm::ConstantPointerNull::get(PtrTy);
            if (Tag.MaterializedRecordConst.valid())
            {
                if (auto* RecConst = lowerConstantValue(Tag.MaterializedRecordConst, Tag.RecordType))
                {
                    auto* RecGV = new llvm::GlobalVariable(LlvmMod, RecConst->getType(), true, llvm::GlobalValue::PrivateLinkage, RecConst, ".ink.rtagdata." + std::to_string(NextKeyBufId++));
                    if (const auto* RecLayout = Session.layoutTable().findLayout(Tag.RecordType); RecLayout && RecLayout->ByteAlign > 0U)
                    {
                        RecGV->setAlignment(llvm::Align(RecLayout->ByteAlign));
                    }
                    RawDataPtr = RecGV;
                }
            }
            llvm::Constant* TagTypeRtti = llvm::ConstantPointerNull::get(PtrTy);
            if (Tag.TagTypeHasRtti)
            {
                if (auto* GV = getOrEmitRuntimeTypeMetadata(Tag.RecordType))
                {
                    TagTypeRtti = GV;
                }
            }
            auto* TagInit = llvm::ConstantStruct::get(TagMetaTy, {
                                                                     emitStaticStringConstant(Tag.AttrName),
                                                                     TagTypeRtti,
                                                                     RawDataPtr,
                                                                     emitKeySliceConstant(Tag.TargetIdentityKeyHash64, Tag.TargetIdentityKeyBytes),
                                                                     llvm::ConstantInt::get(llvm::Type::getInt8Ty(Ctx), static_cast<std::uint8_t>(Tag.TargetKind)),
                                                                     emitKeySliceConstant(Tag.RecordTypeKeyHash64, Tag.RecordTypeKeyBytes),
                                                                     llvm::ConstantInt::get(llvm::Type::getInt32Ty(Ctx), Tag.TypeOccurrence),
                                                                 });
            auto* TagGV = new llvm::GlobalVariable(LlvmMod, TagMetaTy, true, llvm::GlobalValue::PrivateLinkage, TagInit, ".ink.rtag." + std::to_string(NextKeyBufId++));
            TagGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
            Handles.push_back(llvm::ConstantStruct::get(HandleTy, {TagGV}));
        }
        auto* ArrTy = llvm::ArrayType::get(HandleTy, Handles.size());
        auto* ArrGV = new llvm::GlobalVariable(LlvmMod, ArrTy, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(ArrTy, Handles), ".ink.rtags." + std::to_string(NextKeyBufId++));
        ArrGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
        return {ArrGV, llvm::ConstantInt::get(USizeTy, Handles.size())};
    }

    llvm::GlobalVariable* GlobalDataEmitter::getOrEmitRuntimeTypeMetadata(hir::TypeId Type)
    {
        INK_RETURN_IF(!Type.valid() || !Session.typeTable().contains(Type), nullptr);
        if (const auto It = EmittedRuntimeTypeMetas.find(Type); It != EmittedRuntimeTypeMetas.end())
        {
            return It->second;
        }
        const sema::RuntimeTypeMetadataRecord* Rec = ReflectPlan.findTypeMetadata(Type);
        INK_RETURN_IF(Rec == nullptr, nullptr);

        const std::string Name = Mangler.mangleRuntimeTypeMetadata(Type);
        INK_RETURN_IF(Name.empty(), nullptr);
        if (auto* Existing = LlvmMod.getNamedGlobal(Name))
        {
            EmittedRuntimeTypeMetas[Type] = Existing;
            return Existing;
        }

        auto& Ctx = Abi.llvmContext();
        auto* PtrTy = llvm::PointerType::getUnqual(Ctx);
        auto* USizeTy = Abi.pointerSizedIntType();
        auto* HandleTy = llvm::StructType::get(Ctx, {PtrTy}, false);
        auto* MetaTy = rttiTypeMetadataType();

        const auto Linkage = linkageForRuntimeType(Type);
        const auto Vis = visibilityForRuntimeType(Type);
        auto* GV = new llvm::GlobalVariable(LlvmMod, MetaTy, true, toLlvmLinkage(Linkage), nullptr, Name);
        GV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
        applyVisibilityAndComdat(LlvmMod, *GV, Linkage, false, Vis);
        // Insert before recursive references (baseType, fields, interfaces, tags) to break self-referential cycles cleanly!
        EmittedRuntimeTypeMetas[Type] = GV;

        llvm::Constant* BaseRtti = llvm::ConstantPointerNull::get(PtrTy);
        if (Rec->DirectBaseReflectType.valid())
        {
            if (auto* BaseGV = getOrEmitRuntimeTypeMetadata(Rec->DirectBaseReflectType))
            {
                BaseRtti = BaseGV;
            }
        }

        const auto EmitTypeHandleSlice = [&](std::span<const hir::TypeId> TypesList) -> std::pair<llvm::Constant*, llvm::Constant*>
        {
            if (TypesList.empty())
            {
                return {llvm::ConstantPointerNull::get(PtrTy), llvm::ConstantInt::get(USizeTy, 0U)};
            }
            std::vector<llvm::Constant*> Handles;
            Handles.reserve(TypesList.size());
            for (const hir::TypeId Item : TypesList)
            {
                auto* ItemGV = getOrEmitRuntimeTypeMetadata(Item);
                Handles.push_back(llvm::ConstantStruct::get(HandleTy, {ItemGV ? static_cast<llvm::Constant*>(ItemGV) : llvm::ConstantPointerNull::get(PtrTy)}));
            }
            auto* ArrTy = llvm::ArrayType::get(HandleTy, Handles.size());
            auto* ArrGV = new llvm::GlobalVariable(LlvmMod, ArrTy, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(ArrTy, Handles), ".ink.rifaces." + std::to_string(NextKeyBufId++));
            ArrGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
            return {ArrGV, llvm::ConstantInt::get(USizeTy, Handles.size())};
        };

        const auto [DirectIfacesPtr, DirectIfacesLen] = EmitTypeHandleSlice(Rec->DirectReflectInterfaces);
        const auto [AllIfacesPtr, AllIfacesLen] = EmitTypeHandleSlice(Rec->AllReflectInterfaces);

        // Fields array of handles.
        llvm::Constant* FieldsPtr = llvm::ConstantPointerNull::get(PtrTy);
        llvm::Constant* FieldsLen = llvm::ConstantInt::get(USizeTy, Rec->Fields.size());
        if (!Rec->Fields.empty())
        {
            auto* FieldMetaTy = rttiFieldMetadataType();
            std::vector<llvm::Constant*> FieldHandles;
            FieldHandles.reserve(Rec->Fields.size());
            for (const auto& F : Rec->Fields)
            {
                llvm::Constant* FieldTypeRtti = llvm::ConstantPointerNull::get(PtrTy);
                if (F.FieldTypeHasRtti)
                {
                    if (auto* FTGV = getOrEmitRuntimeTypeMetadata(F.FieldType))
                    {
                        FieldTypeRtti = FTGV;
                    }
                }
                std::uint8_t Flags = 0U;
                if (F.IsPublic)
                {
                    Flags |= 1U << 0U;
                }
                if (F.IsConst)
                {
                    Flags |= 1U << 1U;
                }
                if (F.IsMutable)
                {
                    Flags |= 1U << 2U;
                }
                if (F.IsPacked)
                {
                    Flags |= 1U << 3U;
                }
                if (F.IsRef)
                {
                    Flags |= 1U << 4U;
                }
                const auto [FTagsPtr, FTagsLen] = emitRuntimeTagsHandleSlice(F.Tags);
                auto* FInit = llvm::ConstantStruct::get(FieldMetaTy, {
                                                                         emitStaticStringConstant(F.Name),
                                                                         llvm::ConstantInt::get(USizeTy, F.Offset),
                                                                         llvm::ConstantInt::get(USizeTy, F.Size),
                                                                         llvm::ConstantInt::get(USizeTy, F.EffectiveAlign),
                                                                         FieldTypeRtti,
                                                                         llvm::ConstantInt::get(llvm::Type::getInt8Ty(Ctx), Flags),
                                                                         FTagsPtr,
                                                                         FTagsLen,
                                                                         emitKeySliceConstant(F.QueryHostTypeKeyHash64, F.QueryHostTypeKeyBytes),
                                                                         emitKeySliceConstant(F.OwnerTypeKeyHash64, F.OwnerTypeKeyBytes),
                                                                         emitKeySliceConstant(F.FieldTypeKeyHash64, F.FieldTypeKeyBytes),
                                                                     });
                auto* FGV = new llvm::GlobalVariable(LlvmMod, FieldMetaTy, true, llvm::GlobalValue::PrivateLinkage, FInit, ".ink.rfield." + std::to_string(NextKeyBufId++));
                FGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
                FieldHandles.push_back(llvm::ConstantStruct::get(HandleTy, {FGV}));
            }
            auto* ArrTy = llvm::ArrayType::get(HandleTy, FieldHandles.size());
            auto* ArrGV = new llvm::GlobalVariable(LlvmMod, ArrTy, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(ArrTy, FieldHandles), ".ink.rfields." + std::to_string(NextKeyBufId++));
            ArrGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
            FieldsPtr = ArrGV;
        }

        // Methods array of handles.
        llvm::Constant* MethodsPtr = llvm::ConstantPointerNull::get(PtrTy);
        llvm::Constant* MethodsLen = llvm::ConstantInt::get(USizeTy, Rec->Methods.size());
        if (!Rec->Methods.empty())
        {
            auto* MethodMetaTy = rttiMethodMetadataType();
            std::vector<llvm::Constant*> MethodHandles;
            MethodHandles.reserve(Rec->Methods.size());
            for (const auto& M : Rec->Methods)
            {
                llvm::Constant* SrcIfaceRtti = llvm::ConstantPointerNull::get(PtrTy);
                if (M.SourceIfaceHasRtti && M.SourceInterface.valid())
                {
                    if (auto* IGV = getOrEmitRuntimeTypeMetadata(M.SourceInterface))
                    {
                        SrcIfaceRtti = IGV;
                    }
                }
                std::uint8_t Flags = 0U;
                if (M.IsPublic)
                {
                    Flags |= 1U << 0U;
                }
                if (M.IsStatic)
                {
                    Flags |= 1U << 1U;
                }
                if (M.IsVirtual)
                {
                    Flags |= 1U << 2U;
                }
                const auto [MTagsPtr, MTagsLen] = emitRuntimeTagsHandleSlice(M.Tags);
                auto* MInit = llvm::ConstantStruct::get(MethodMetaTy, {
                                                                          SrcIfaceRtti,
                                                                          emitStaticStringConstant(M.Name),
                                                                          llvm::ConstantInt::get(llvm::Type::getInt8Ty(Ctx), Flags),
                                                                          llvm::ConstantInt::get(USizeTy, M.ParamCount),
                                                                          MTagsPtr,
                                                                          MTagsLen,
                                                                          emitKeySliceConstant(M.QueryHostTypeKeyHash64, M.QueryHostTypeKeyBytes),
                                                                          emitKeySliceConstant(M.DeclIdentityKeyHash64, M.DeclIdentityKey),
                                                                          emitKeySliceConstant(M.SourceIfaceKeyHash64, M.SourceIfaceKeyBytes),
                                                                      });
                auto* MGV = new llvm::GlobalVariable(LlvmMod, MethodMetaTy, true, llvm::GlobalValue::PrivateLinkage, MInit, ".ink.rmethod." + std::to_string(NextKeyBufId++));
                MGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
                MethodHandles.push_back(llvm::ConstantStruct::get(HandleTy, {MGV}));
            }
            auto* ArrTy = llvm::ArrayType::get(HandleTy, MethodHandles.size());
            auto* ArrGV = new llvm::GlobalVariable(LlvmMod, ArrTy, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(ArrTy, MethodHandles), ".ink.rmethods." + std::to_string(NextKeyBufId++));
            ArrGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
            MethodsPtr = ArrGV;
        }

        // Variants array of handles.
        llvm::Constant* VariantsPtr = llvm::ConstantPointerNull::get(PtrTy);
        llvm::Constant* VariantsLen = llvm::ConstantInt::get(USizeTy, Rec->Variants.size());
        if (!Rec->Variants.empty())
        {
            auto* VarMetaTy = rttiVariantMetadataType();
            std::vector<llvm::Constant*> VarHandles;
            VarHandles.reserve(Rec->Variants.size());
            for (const auto& V : Rec->Variants)
            {
                const auto [VTagsPtr, VTagsLen] = emitRuntimeTagsHandleSlice(V.Tags);
                auto* VInit = llvm::ConstantStruct::get(VarMetaTy, {
                                                                       emitStaticStringConstant(V.Name),
                                                                       llvm::ConstantInt::get(llvm::Type::getInt8Ty(Ctx), V.IsSigned ? 1U : 0U),
                                                                       llvm::ConstantInt::get(llvm::Type::getInt64Ty(Ctx), static_cast<std::uint64_t>(V.SignedVal)),
                                                                       llvm::ConstantInt::get(llvm::Type::getInt64Ty(Ctx), V.UnsignedVal),
                                                                       VTagsPtr,
                                                                       VTagsLen,
                                                                       emitKeySliceConstant(V.EnumTypeKeyHash64, V.EnumTypeKeyBytes),
                                                                   });
                auto* VGV = new llvm::GlobalVariable(LlvmMod, VarMetaTy, true, llvm::GlobalValue::PrivateLinkage, VInit, ".ink.rvar." + std::to_string(NextKeyBufId++));
                VGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
                VarHandles.push_back(llvm::ConstantStruct::get(HandleTy, {VGV}));
            }
            auto* ArrTy = llvm::ArrayType::get(HandleTy, VarHandles.size());
            auto* ArrGV = new llvm::GlobalVariable(LlvmMod, ArrTy, true, llvm::GlobalValue::PrivateLinkage, llvm::ConstantArray::get(ArrTy, VarHandles), ".ink.rvars." + std::to_string(NextKeyBufId++));
            ArrGV->setAlignment(llvm::Align(Session.target().pointerAlignment()));
            VariantsPtr = ArrGV;
        }

        const auto [TypeTagsPtr, TypeTagsLen] = emitRuntimeTagsHandleSlice(Rec->Tags);
        const std::uint8_t TagSignedState = !Rec->TagStorageIsSigned.has_value() ? 0U : (*Rec->TagStorageIsSigned ? 2U : 1U);

        auto* Init = llvm::ConstantStruct::get(MetaTy, {
                                                           emitStaticStringConstant(Rec->CanonicalName),
                                                           llvm::ConstantInt::get(llvm::Type::getInt32Ty(Ctx), Rec->TypeKindOrdinal),
                                                           llvm::ConstantInt::get(USizeTy, Rec->Size),
                                                           llvm::ConstantInt::get(USizeTy, Rec->Align),
                                                           BaseRtti,
                                                           DirectIfacesPtr,
                                                           DirectIfacesLen,
                                                           AllIfacesPtr,
                                                           AllIfacesLen,
                                                           FieldsPtr,
                                                           FieldsLen,
                                                           MethodsPtr,
                                                           MethodsLen,
                                                           llvm::ConstantInt::get(llvm::Type::getInt8Ty(Ctx), TagSignedState),
                                                           VariantsPtr,
                                                           VariantsLen,
                                                           TypeTagsPtr,
                                                           TypeTagsLen,
                                                           emitKeySliceConstant(Rec->TypeKeyHash64, Rec->TypeKeyBytes),
                                                       });
        GV->setInitializer(Init);
        return GV;
    }

    bool GlobalDataEmitter::emitAllPlannedRuntimeTables()
    {
        for (const auto& Rec : ReflectPlan.typeDescs())
        {
            INK_RETURN_IF(!getOrEmitTypeDescriptor(Rec.TargetType), false);
            const auto& T = Session.typeTable().get(Rec.TargetType);
            if (hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsClass))
            {
                INK_RETURN_IF(!getOrEmitClassVTable(Rec.TargetType), false);
            }
            else if (!Rec.InterfaceIndex.empty() && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface))
            {
                INK_RETURN_IF(!getOrEmitInterfaceIndex(Rec.TargetType), false);
            }
        }
        for (const auto& Meta : ReflectPlan.typeMetadatas())
        {
            INK_RETURN_IF(!getOrEmitRuntimeTypeMetadata(Meta.TargetType), false);
        }
        return true;
    }
} // namespace ink::codegen
