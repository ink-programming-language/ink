#include "ink/codegen/global_data_emitter.h"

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
        if (Mangled.empty())
        {
            return nullptr;
        }
        const std::string LlvmName = formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi);

        llvm::Type* StorageTy = Abi.lowerStorageType(Global.Type);
        if (!StorageTy || !StorageTy->isSized() || Global.ExplicitAlign > llvm::Value::MaximumAlignment || (Global.ExplicitAlign && !std::has_single_bit(Global.ExplicitAlign)))
        {
            return nullptr;
        }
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
        if (AlignVal == 0U || !std::has_single_bit(AlignVal) || AlignVal > llvm::Value::MaximumAlignment)
        {
            return nullptr;
        }

        auto* GV = new llvm::GlobalVariable(LlvmMod, StorageTy, IsConstant, toLlvmLinkage(Linkage), nullptr, LlvmName);
        GV->setAlignment(llvm::Align(AlignVal));
        applyVisibilityAndComdat(LlvmMod, *GV, Linkage, Mangled.IsExplicitFfi, SourceVisibility);

        return GV;
    }

    llvm::GlobalVariable* GlobalDataEmitter::emitGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage, frontend::ast::VisibilityKind SourceVisibility)
    {
        llvm::GlobalVariable* GV = getOrDeclareGlobalVar(Global, Linkage, SourceVisibility);
        if (Global.InitKind == hir::GlobalInitKind::ExternImport || Linkage == sema::MachineLinkageKind::ExternalDecl)
        {
            return GV;
        }

        if (GV == nullptr || Global.InitKind != hir::GlobalInitKind::StaticMaterialized || !Global.MaterializedInit.valid())
        {
            return nullptr;
        }
        llvm::Constant* Init = lowerConstantValue(Global.MaterializedInit, Global.Type);
        if (Init == nullptr || Init->getType() != GV->getValueType())
        {
            return nullptr;
        }
        GV->setInitializer(Init);
        GV->setLinkage(toLlvmLinkage(Linkage));
        return GV;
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
        llvm::Type* StorageTy = Abi.lowerStorageType(ExpectedType);
        if (!StorageTy || !StorageTy->isSized() || !ValId.valid() || ValId.Index >= Session.constValPool().size())
        {
            return nullptr;
        }

        const sema::ComptimeValue& Val = Session.constValPool().get(ValId);
        llvm::LLVMContext& Ctx = Abi.llvmContext();

        switch (Val.Kind)
        {
        case sema::ComptimeValueKind::Bool:
            return StorageTy->isIntegerTy(8U) ? llvm::ConstantInt::get(StorageTy, Val.boolValue() ? 1U : 0U, false) : nullptr;
        case sema::ComptimeValueKind::Char:
            return StorageTy->isIntegerTy(32U) ? llvm::ConstantInt::get(StorageTy, static_cast<std::uint64_t>(Val.charValue()), false) : nullptr;
        case sema::ComptimeValueKind::SignedInt:
        case sema::ComptimeValueKind::UnsignedInt:
            {
                auto* IntTy = llvm::dyn_cast<llvm::IntegerType>(StorageTy);
                if (IntTy == nullptr)
                {
                    return nullptr;
                }
                const hir::SemType& ExpectedInfo = Session.typeTable().get(ExpectedType);
                const auto& IntVal = Val.intValue();
                if (Val.Kind == sema::ComptimeValueKind::SignedInt)
                {
                    if (!hir::isSignedIntegerType(ExpectedInfo))
                    {
                        return nullptr;
                    }
                    const auto Bits = IntVal.tryGetInt64();
                    return Bits && IntVal.fitsSigned(IntTy->getBitWidth()) ? llvm::ConstantInt::getSigned(IntTy, *Bits) : nullptr;
                }
                if (!hir::isUnsignedIntegerType(ExpectedInfo))
                {
                    return nullptr;
                }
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
                if (Mangled.empty())
                {
                    return nullptr;
                }
                const std::string LlvmName = formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi);
                return StorageTy->isPointerTy() ? LlvmMod.getFunction(LlvmName) : nullptr;
            }
        case sema::ComptimeValueKind::StaticGlobalAddr:
            {
                const sema::ComptimeGlobalAddr Addr = Val.globalAddrValue();
                const sema::SemVarDetail* Detail = Session.findVarDetail(Addr.GlobalDef, Addr.HostInstance);
                const std::uint32_t FieldOrd = Detail != nullptr ? Detail->DirectFieldOrdinal : hir::HirGlobalVar::InvalidFieldOrdinal;
                const sema::MangledSymbol Mangled = Mangler.mangleGlobalVarSymbol(Addr.GlobalDef, Addr.HostInstance, FieldOrd);
                if (Mangled.empty())
                {
                    return nullptr;
                }
                const std::string LlvmName = formatAotLlvmGlobalName(Mangled.Name, Mangled.IsExplicitFfi);
                return StorageTy->isPointerTy() ? LlvmMod.getNamedGlobal(LlvmName) : nullptr;
            }
        default:
            return nullptr;
        }
    }
} // namespace ink::codegen
