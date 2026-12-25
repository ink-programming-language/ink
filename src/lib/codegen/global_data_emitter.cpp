#include "ink/codegen/global_data_emitter.h"

#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/sem_decl.h"

#include <llvm/IR/Constants.h>
#include <llvm/IR/DerivedTypes.h>
#include <llvm/Support/Alignment.h>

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

    llvm::GlobalVariable* GlobalDataEmitter::getOrDeclareGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage)
    {
        const std::string Mangled = Mangler.mangleGlobalVar(Global.GlobalDef, Global.HostInstanceKey, Global.DirectFieldOrdinal);
        if (Mangled.empty())
        {
            return nullptr;
        }
        const bool IsExplicitFfi = Global.IsLinkImport || Global.IsLinkExport;
        const std::string LlvmName = formatAotLlvmGlobalName(Mangled, IsExplicitFfi);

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
        auto* GV = new llvm::GlobalVariable(LlvmMod, StorageTy, IsConstant, toLlvmLinkage(Linkage), nullptr, LlvmName);

        std::uint64_t AlignVal = LlvmMod.getDataLayout().getABITypeAlign(StorageTy).value();
        if (const hir::TypeLayout* Layout = Session.layoutTable().findLayout(Global.Type))
        {
            AlignVal = Layout->ByteAlign;
        }
        if (Global.ExplicitAlign > 0U)
        {
            AlignVal = std::max(AlignVal, Global.ExplicitAlign);
        }
        GV->setAlignment(llvm::Align(AlignVal));

        return GV;
    }

    llvm::GlobalVariable* GlobalDataEmitter::emitGlobalVar(const hir::HirGlobalVar& Global, sema::MachineLinkageKind Linkage)
    {
        llvm::GlobalVariable* GV = getOrDeclareGlobalVar(Global, Linkage);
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
            return StorageTy->isIntegerTy(8U) ? llvm::ConstantInt::get(StorageTy, Val.BoolVal ? 1U : 0U, false) : nullptr;
        case sema::ComptimeValueKind::Char:
            return StorageTy->isIntegerTy(32U) ? llvm::ConstantInt::get(StorageTy, static_cast<std::uint64_t>(Val.CharVal), false) : nullptr;
        case sema::ComptimeValueKind::SignedInt:
        case sema::ComptimeValueKind::UnsignedInt:
        case sema::ComptimeValueKind::UntypedInt:
            {
                auto* IntTy = llvm::dyn_cast<llvm::IntegerType>(StorageTy);
                if (IntTy == nullptr)
                {
                    return nullptr;
                }
                const bool Signed = Val.Kind == sema::ComptimeValueKind::SignedInt || (Val.Kind == sema::ComptimeValueKind::UntypedInt && hir::isSignedIntegerType(Session.typeTable().get(ExpectedType)));
                if (Signed)
                {
                    const auto Bits = Val.IntVal.tryGetInt64();
                    return Bits && Val.IntVal.fitsSigned(IntTy->getBitWidth()) ? llvm::ConstantInt::getSigned(IntTy, *Bits) : nullptr;
                }
                const auto Bits = Val.IntVal.tryGetUInt64();
                return Bits && Val.IntVal.fitsUnsigned(IntTy->getBitWidth()) ? llvm::ConstantInt::get(IntTy, *Bits) : nullptr;
            }
        case sema::ComptimeValueKind::Float32:
            return StorageTy->isFloatTy() ? llvm::ConstantFP::get(StorageTy, Val.Float32Val) : nullptr;
        case sema::ComptimeValueKind::Float64:
        case sema::ComptimeValueKind::UntypedFloat:
            {
                const double Data = Val.Kind == sema::ComptimeValueKind::UntypedFloat ? Val.UntypedFloatVal.Value : Val.Float64Val;
                return StorageTy->isFloatingPointTy() ? llvm::ConstantFP::get(StorageTy, Data) : nullptr;
            }
        case sema::ComptimeValueKind::String:
            return ExpectedType == Session.typeTable().builtinString() ? emitStaticStringConstant(Val.StringVal) : nullptr;
        case sema::ComptimeValueKind::NullPtr:
            return StorageTy->isPointerTy() ? llvm::ConstantPointerNull::get(llvm::PointerType::getUnqual(Ctx)) : nullptr;
        case sema::ComptimeValueKind::FuncSym:
            {
                const std::string Mangled = Mangler.mangleFunction(Val.FuncSymVal.FuncDef, Val.FuncSymVal.InstanceKey);
                const sema::SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Val.FuncSymVal.FuncDef);
                const bool IsFfi = Hdr != nullptr && Hdr->DecodedAttrs != nullptr && (Hdr->DecodedAttrs->IsLinkImport || Hdr->DecodedAttrs->IsLinkExport);
                const std::string LlvmName = formatAotLlvmGlobalName(Mangled, IsFfi);
                return StorageTy->isPointerTy() ? LlvmMod.getFunction(LlvmName) : nullptr;
            }
        case sema::ComptimeValueKind::StaticGlobalAddr:
            {
                const std::string Mangled = Mangler.mangleGlobalVar(Val.GlobalAddrVal.GlobalDef, Val.GlobalAddrVal.HostInstance);
                const sema::SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Val.GlobalAddrVal.GlobalDef);
                const bool IsFfi = Hdr != nullptr && Hdr->DecodedAttrs != nullptr && (Hdr->DecodedAttrs->IsLinkImport || Hdr->DecodedAttrs->IsLinkExport);
                const std::string LlvmName = formatAotLlvmGlobalName(Mangled, IsFfi);
                return StorageTy->isPointerTy() ? LlvmMod.getNamedGlobal(LlvmName) : nullptr;
            }
        default:
            return nullptr;
        }
    }
} // namespace ink::codegen
