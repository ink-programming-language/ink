#include "ink/codegen/global_data_emitter.h"

#include "ink/core/support/macro_utils.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/Comdat.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/Support/Alignment.h>
#include <llvm/TargetParser/Triple.h>

#include <algorithm>
#include <bit>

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

    llvm::GlobalVariable* GlobalDataEmitter::getOrDeclareGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility)
    {
        const sema::MangledSymbol Mangled = Mangler.mangleGlobalVarSymbol(Global.GlobalDef, Global.HostInstanceKey, Global.DirectFieldOrdinal);
        INK_RETURN_IF(Mangled.empty(), nullptr);
        const std::string LlvmName = formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi);

        llvm::Type* StorageTy = Global.InitKind == hir::GlobalInitKind::StaticMaterialized && Global.MaterializedInit.valid() ? planInitializerType(Global.MaterializedInit, Global.Type) : Abi.lowerStorageType(Global.Type);
        INK_RETURN_IF(!StorageTy || !StorageTy->isSized() || Global.ExplicitAlign > llvm::Value::MaximumAlignment || (Global.ExplicitAlign && !std::has_single_bit(Global.ExplicitAlign)), nullptr);
        if (auto* Existing = LlvmMod.getNamedValue(LlvmName))
        {
            auto* Variable = llvm::dyn_cast<llvm::GlobalVariable>(Existing);
            return Variable && Variable->getValueType() == StorageTy ? Variable : nullptr;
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
        const auto* Detail = Session.findVarDetail(GlobalDef, Host);
        const auto Ordinal = Detail ? Detail->DirectFieldOrdinal : hir::HirGlobalVar::InvalidFieldOrdinal;
        const auto Mangled = Mangler.mangleGlobalVarSymbol(GlobalDef, Host, Ordinal);
        INK_RETURN_IF(Mangled.empty(), nullptr);
        auto* Global = LlvmMod.getNamedGlobal(formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi));
        INK_RETURN_IF(!Global || ByteOffset == 0U, Global);
        INK_RETURN_IF(ByteOffset > LlvmMod.getDataLayout().getTypeAllocSize(Global->getValueType()).getFixedValue(), nullptr);
        auto* Offset = llvm::ConstantInt::get(Abi.pointerSizedIntType(), ByteOffset);
        return llvm::ConstantExpr::getGetElementPtr(llvm::Type::getInt8Ty(Abi.llvmContext()), Global, Offset);
    }

    llvm::Constant* GlobalDataEmitter::lowerMaterializedConst(const sema::ComptimeValue& Val, hir::TypeId ExpectedType, llvm::Type* StorageTy)
    {
        llvm::LLVMContext& Ctx = Abi.llvmContext();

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
            return StorageTy->isPointerTy() ? llvm::ConstantPointerNull::get(llvm::PointerType::getUnqual(Ctx)) : nullptr;
        case sema::ComptimeValueKind::FuncSym:
            {
                const sema::ComptimeFuncSym Sym = Val.funcSymValue();
                const sema::MangledSymbol Mangled = Mangler.mangleFunctionSymbol(Sym.FuncDef, Sym.InstanceKey);
                INK_RETURN_IF(Mangled.empty(), nullptr);
                const std::string LlvmName = formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi);
                return StorageTy->isPointerTy() ? LlvmMod.getFunction(LlvmName) : nullptr;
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
        case sema::ComptimeValueKind::Union:
        case sema::ComptimeValueKind::Aggregate:
            return lowerAggregate(Val, ExpectedType, StorageTy);
        default:
            return nullptr;
        }
    }
} // namespace ink::codegen
