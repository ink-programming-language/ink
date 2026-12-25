#include "ink/codegen/abi_lowering.h"

#include "ink/core/support/hash.h"

#include "ink/core/support/core_define.h"

#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/Attributes.h>
#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Function.h>

#include <algorithm>
#include <bit>
#include <utility>

namespace ink::codegen
{
    std::string formatAotLlvmGlobalName(std::string_view MangledName, bool IsExplicitFfiSymbol)
    {
        if (!IsExplicitFfiSymbol)
        {
            return std::string(MangledName);
        }
        std::string Result;
        Result.reserve(MangledName.size() + 1U);
        Result.push_back('\x01');
        Result.append(MangledName);
        return Result;
    }

    AbiLowering::AbiLowering(llvm::LLVMContext& LlvmCtx, const hir::TypeTable& Types, const hir::LayoutTable& Layouts)
        : LlvmCtx(LlvmCtx),
          Types(Types),
          Layouts(Layouts),
          Classifier(Types, Layouts),
          CachedLayoutGeneration(Layouts.generation())
    {
    }

    void AbiLowering::invalidate() noexcept
    {
        StorageTypeCache.clear();
        FuncAbiCache.clear();
        CachedLayoutGeneration = Layouts.generation();
    }

    void AbiLowering::syncLayoutGeneration() noexcept
    {
        const std::uint64_t Current = Layouts.generation();
        if (Current != CachedLayoutGeneration)
        {
            StorageTypeCache.clear();
            FuncAbiCache.clear();
            CachedLayoutGeneration = Current;
        }
    }

    llvm::LLVMContext& AbiLowering::llvmContext() const noexcept
    {
        return LlvmCtx;
    }

    const hir::TypeTable& AbiLowering::typeTable() const noexcept
    {
        return Types;
    }

    const hir::LayoutTable& AbiLowering::layoutTable() const noexcept
    {
        return Layouts;
    }

    const target::TargetContext& AbiLowering::target() const noexcept
    {
        return Types.target();
    }

    llvm::Type* AbiLowering::pointerSizedIntType() const
    {
        const unsigned Bits = static_cast<unsigned>(Types.target().pointerWidth());
        return llvm::IntegerType::get(LlvmCtx, Bits);
    }

    namespace
    {
        llvm::Type* nativeScalarType(llvm::LLVMContext& Context, hir::NativeScalar Type, unsigned PointerBits)
        {
            using enum hir::NativeScalar;
            switch (Type)
            {
            case Void:
                return llvm::Type::getVoidTy(Context);
            case Bool:
                return llvm::Type::getInt1Ty(Context);
            case Pointer:
                return llvm::PointerType::getUnqual(Context);
            case USize:
                return llvm::IntegerType::get(Context, PointerBits);
            case I32:
            case U32:
                return llvm::Type::getInt32Ty(Context);
            case I64:
            case U64:
                return llvm::Type::getInt64Ty(Context);
            case F32:
                return llvm::Type::getFloatTy(Context);
            case F64:
                return llvm::Type::getDoubleTy(Context);
            }
            INK_PANIC("invalid native scalar type");
        }
    } // namespace

    llvm::FunctionType* AbiLowering::nativeFunctionType(llvm::LLVMContext& Context, const hir::NativeSignature& Signature, unsigned PointerBits)
    {
        llvm::SmallVector<llvm::Type*, 4> Params;
        for (std::size_t I = 0; I != Signature.paramCount(); ++I)
        {
            Params.push_back(nativeScalarType(Context, Signature.Params[I], PointerBits));
        }
        return llvm::FunctionType::get(nativeScalarType(Context, Signature.Result, PointerBits), Params, false);
    }

    bool AbiLowering::matchesNativeSignature(const llvm::GlobalValue& Value, const hir::NativeSignature& Signature, unsigned PointerBits)
    {
        if (Signature.IsData)
        {
            return llvm::isa<llvm::GlobalVariable>(Value) && Value.getValueType() == nativeScalarType(Value.getContext(), Signature.Result, PointerBits);
        }
        const auto* Function = llvm::dyn_cast<llvm::Function>(&Value);
        return Function && Function->getCallingConv() == toLlvmCallingConv(Signature.Abi) && Function->getFunctionType() == nativeFunctionType(Value.getContext(), Signature, PointerBits);
    }

    llvm::CallingConv::ID AbiLowering::toLlvmCallingConv(hir::AbiKind Abi) noexcept
    {
        switch (hir::toCallingConvention(Abi))
        {
        case target::CallingConvention::Ink:
        case target::CallingConvention::DefaultC:
        case target::CallingConvention::CDecl:
            return llvm::CallingConv::C;
        case target::CallingConvention::StdCall:
            return llvm::CallingConv::X86_StdCall;
        case target::CallingConvention::FastCall:
            return llvm::CallingConv::X86_FastCall;
        case target::CallingConvention::VectorCall:
            return llvm::CallingConv::X86_VectorCall;
        }
        return llvm::CallingConv::C;
    }

    llvm::Type* AbiLowering::lowerStorageType(hir::TypeId Type)
    {
        syncLayoutGeneration();
        if (!Type.valid() || Type.Index >= Types.typeCount())
        {
            return nullptr;
        }
        if (const auto Found = StorageTypeCache.find(Type); Found != StorageTypeCache.end())
        {
            return Found->second;
        }

        if (const auto* Layout = Layouts.findLayout(Type); Layout && (!std::has_single_bit(Layout->ByteAlign) || Layout->ByteAlign > llvm::Value::MaximumAlignment))
        {
            return nullptr;
        }
        const hir::SemType& Info = Types.get(Type);
        llvm::Type* Lowered = nullptr;
        switch (Info.Kind)
        {
        case hir::SemTypeKind::Void:
            Lowered = llvm::Type::getVoidTy(LlvmCtx);
            break;
        case hir::SemTypeKind::Bool:
            Lowered = llvm::Type::getInt8Ty(LlvmCtx);
            break;
        case hir::SemTypeKind::Char:
            Lowered = llvm::Type::getInt32Ty(LlvmCtx);
            break;
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
            Lowered = llvm::IntegerType::get(LlvmCtx, Info.BitWidth);
            break;
        case hir::SemTypeKind::ISize:
        case hir::SemTypeKind::USize:
            Lowered = pointerSizedIntType();
            break;
        case hir::SemTypeKind::Float32:
            Lowered = llvm::Type::getFloatTy(LlvmCtx);
            break;
        case hir::SemTypeKind::Float64:
            Lowered = llvm::Type::getDoubleTy(LlvmCtx);
            break;
        case hir::SemTypeKind::Pointer:
        case hir::SemTypeKind::Reference:
        case hir::SemTypeKind::UntypedNullptr:
            Lowered = llvm::PointerType::getUnqual(LlvmCtx);
            break;
        case hir::SemTypeKind::String:
        case hir::SemTypeKind::Slice:
            Lowered = llvm::StructType::get(LlvmCtx, {llvm::PointerType::getUnqual(LlvmCtx), pointerSizedIntType()}, false);
            break;
        case hir::SemTypeKind::Function:
            if (!Info.FuncSig)
            {
                return nullptr;
            }
            if (hir::isSingleSlotFunction(*Info.FuncSig))
            {
                Lowered = llvm::PointerType::getUnqual(LlvmCtx);
            }
            else
            {
                Lowered = llvm::StructType::get(LlvmCtx, {llvm::PointerType::getUnqual(LlvmCtx), llvm::PointerType::getUnqual(LlvmCtx)}, false);
            }
            break;
        case hir::SemTypeKind::Array:
            if (Info.ArrayCount != 0U)
            {
                auto* Element = lowerStorageType(Info.ElementType);
                if (!Element || !Element->isSized())
                {
                    return nullptr;
                }
                Lowered = llvm::ArrayType::get(Element, Info.ArrayCount);
                break;
            }
            [[fallthrough]];
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
        case hir::SemTypeKind::Closure:
        case hir::SemTypeKind::Tuple:
            {
                const hir::TypeLayout* Layout = Layouts.findLayout(Type);
                if (!Layout)
                {
                    return nullptr;
                }
                if (Layout->EnumStorageType.valid() && Layout->EnumStorageType != Type)
                {
                    Lowered = lowerStorageType(Layout->EnumStorageType);
                    if (!Lowered)
                    {
                        return nullptr;
                    }
                    break;
                }
                Lowered = llvm::ArrayType::get(llvm::Type::getInt8Ty(LlvmCtx), Layout->ByteSize);
                break;
            }
        default:
            return nullptr;
        }

        StorageTypeCache[Type] = Lowered;
        return Lowered;
    }

    llvm::Type* AbiLowering::lowerPhysicalType(const hir::PhysicalType& Phys)
    {
        switch (Phys.Form)
        {
        case hir::PhysicalType::Kind::Void:
            return llvm::Type::getVoidTy(LlvmCtx);
        case hir::PhysicalType::Kind::Integer:
            return Phys.BitWidth > 0U && Phys.BitWidth <= llvm::IntegerType::MAX_INT_BITS ? llvm::IntegerType::get(LlvmCtx, Phys.BitWidth) : nullptr;
        case hir::PhysicalType::Kind::Float:
            if (Phys.BitWidth != 32U && Phys.BitWidth != 64U)
            {
                return nullptr;
            }
            return Phys.BitWidth == 32U ? llvm::Type::getFloatTy(LlvmCtx) : llvm::Type::getDoubleTy(LlvmCtx);
        case hir::PhysicalType::Kind::Pointer:
            return llvm::PointerType::getUnqual(LlvmCtx);
        case hir::PhysicalType::Kind::Array:
        case hir::PhysicalType::Kind::Vector:
            {
                auto* Element = Phys.Elements.size() == 1U ? lowerPhysicalType(Phys.Elements.front()) : nullptr;
                if (!Element || !Element->isSized())
                {
                    return nullptr;
                }
                if (Phys.Form == hir::PhysicalType::Kind::Array)
                {
                    return llvm::ArrayType::get(Element, Phys.ElementCount);
                }
                if (!llvm::VectorType::isValidElementType(Element) || Phys.ElementCount == 0U || !std::in_range<unsigned>(Phys.ElementCount))
                {
                    return nullptr;
                }
                return llvm::FixedVectorType::get(Element, static_cast<unsigned>(Phys.ElementCount));
            }
        case hir::PhysicalType::Kind::Aggregate:
            {
                std::vector<llvm::Type*> MemberTypes;
                MemberTypes.reserve(Phys.Elements.size());
                for (const hir::PhysicalType& Elem : Phys.Elements)
                {
                    auto* Member = lowerPhysicalType(Elem);
                    if (!Member || !Member->isSized())
                    {
                        return nullptr;
                    }
                    MemberTypes.push_back(Member);
                }
                return llvm::StructType::get(LlvmCtx, MemberTypes, Phys.IsPacked);
            }
        case hir::PhysicalType::Kind::Storage:
            return lowerStorageType(Phys.StorageType);
        }
        return nullptr;
    }

    std::size_t AbiLowering::FuncAbiCacheKeyHash::operator()(const FuncAbiCacheKey& Key) const noexcept
    {
        std::size_t Hash = core::hashCombine(static_cast<std::size_t>(Key.Abi), static_cast<std::size_t>(Key.Spelling));
        Hash = core::hashCombine(Hash, static_cast<std::size_t>(Key.IsCVariadic));
        Hash = core::hashCombine(Hash, static_cast<std::size_t>(Key.HasClosureEnvParam));
        Hash = core::hashCombine(Hash, std::hash<hir::TypeId>{}(Key.ReceiverType));
        Hash = core::hashCombine(Hash, std::hash<hir::TypeId>{}(Key.ReturnType));
        for (const hir::TypeId Param : Key.ParamTypes)
        {
            Hash = core::hashCombine(Hash, std::hash<hir::TypeId>{}(Param));
        }
        return Hash;
    }

    bool AbiLowering::hasStorageTypes(const hir::SemFuncSig& Sig, std::span<const hir::TypeId> VariadicTypes)
    {
        const auto IsSized = [&](hir::TypeId Id)
        {
            auto* Type = lowerStorageType(Id);
            return Type && Type->isSized();
        };
        if (!lowerStorageType(Sig.ReturnType) || (Sig.ReceiverType.valid() && !IsSized(Sig.ReceiverType)))
        {
            return false;
        }
        return std::ranges::all_of(Sig.Params, IsSized, &hir::SemFuncParam::Type) && std::ranges::all_of(VariadicTypes, IsSized);
    }

    std::optional<LoweredFuncAbi> AbiLowering::lowerFunctionSignature(const hir::SemFuncSig& Sig, bool HasClosureEnvParam)
    {
        syncLayoutGeneration();
        FuncAbiCacheKey Key;
        Key.Abi = Sig.Abi;
        Key.Spelling = Sig.Spelling;
        Key.IsCVariadic = Sig.IsCVariadic;
        Key.HasClosureEnvParam = HasClosureEnvParam;
        Key.ReceiverType = Sig.ReceiverType;
        Key.ReturnType = Sig.ReturnType;
        Key.ParamTypes.reserve(Sig.Params.size());
        for (const hir::SemFuncParam& Param : Sig.Params)
        {
            Key.ParamTypes.push_back(Param.Type);
        }
        if (const auto Found = FuncAbiCache.find(Key); Found != FuncAbiCache.end())
        {
            return Found->second;
        }
        if (!hasStorageTypes(Sig, {}))
        {
            return std::nullopt;
        }
        auto Physical = Classifier.classifyFunctionSignature(Sig, HasClosureEnvParam);
        if (!Physical)
        {
            return std::nullopt;
        }
        auto Lowered = lowerFixed(std::move(*Physical));
        if (!Lowered)
        {
            return std::nullopt;
        }
        FuncAbiCache.emplace(std::move(Key), *Lowered);
        return Lowered;
    }

    std::optional<LoweredFuncAbi> AbiLowering::lowerFixed(hir::PhysicalFuncAbi Physical)
    {
        LoweredFuncAbi Out;
        Out.Physical = std::move(Physical);
        Out.CallingConv = toLlvmCallingConv(Out.Physical.CallingConv);
        Out.HasSretParam = Out.Physical.ReturnRole == hir::LoweredReturnRole::IndirectSret;
        Out.ParamByValTypes.assign(Out.Physical.Params.size(), nullptr);
        for (std::uint32_t I = 0U; I < Out.Physical.Params.size(); ++I)
        {
            const hir::PhysicalParam& Param = Out.Physical.Params[I];
            if (Param.ExplicitAlign > 0U && (!std::has_single_bit(Param.ExplicitAlign) || Param.ExplicitAlign > llvm::Value::MaximumAlignment))
            {
                return std::nullopt;
            }
            if (Param.Role == hir::LoweredParamRole::SretPointer)
            {
                Out.SretArgIndex = I;
                llvm::Type* SretTy = lowerStorageType(Param.StorageType);
                if (!SretTy || !SretTy->isSized())
                {
                    return std::nullopt;
                }
                Out.SretElementType = SretTy;
            }
            else if (Param.Role == hir::LoweredParamRole::IndirectByValPtr)
            {
                llvm::Type* ByValTy = lowerStorageType(Param.StorageType);
                if (!ByValTy || !ByValTy->isSized())
                {
                    return std::nullopt;
                }
                Out.ParamByValTypes[I] = ByValTy;
            }
            else if (Param.Role == hir::LoweredParamRole::ClosureEnvPtr)
            {
                Out.HasClosureEnvParam = true;
                Out.ClosureEnvArgIndex = I;
            }
        }
        if (Out.HasSretParam && Out.SretElementType == nullptr)
        {
            return std::nullopt;
        }

        llvm::Type* RetTy = Out.Physical.ReturnRole == hir::LoweredReturnRole::Void || Out.Physical.ReturnRole == hir::LoweredReturnRole::IndirectSret ? llvm::Type::getVoidTy(LlvmCtx) : lowerPhysicalType(Out.Physical.ReturnType);
        if (!RetTy)
        {
            return std::nullopt;
        }
        Out.ReturnCoercedType = RetTy;

        std::vector<llvm::Type*> ParamTypes;
        ParamTypes.reserve(Out.Physical.Params.size());
        for (const hir::PhysicalParam& Param : Out.Physical.Params)
        {
            auto* ParamType = lowerPhysicalType(Param.Type);
            if (!ParamType || !ParamType->isSized())
            {
                return std::nullopt;
            }
            ParamTypes.push_back(ParamType);
        }

        const auto LowerMapping = [&](const hir::PhysicalArgMapping& Map) -> std::optional<LoweredArgMapping>
        {
            if (Map.FirstPhysicalArgIndex > ParamTypes.size() || Map.PhysicalArgCount > ParamTypes.size() - Map.FirstPhysicalArgIndex)
            {
                return std::nullopt;
            }
            LoweredArgMapping LM;
            LM.FirstLlvmArgIndex = Map.FirstPhysicalArgIndex;
            LM.LlvmArgCount = Map.PhysicalArgCount;
            if (Map.PhysicalArgCount > 0U)
            {
                LM.Role = Out.Physical.Params[Map.FirstPhysicalArgIndex].Role;
            }
            LM.CoercedTypes.reserve(Map.PhysicalArgCount);
            for (std::uint32_t I = 0U; I < Map.PhysicalArgCount; ++I)
            {
                LM.CoercedTypes.push_back(ParamTypes[Map.FirstPhysicalArgIndex + I]);
            }
            return LM;
        };

        if (Out.Physical.ReceiverMapping)
        {
            auto RecvMap = LowerMapping(*Out.Physical.ReceiverMapping);
            if (!RecvMap)
            {
                return std::nullopt;
            }
            Out.ReceiverMapping = std::move(*RecvMap);
        }

        Out.ParamMappings.reserve(Out.Physical.ParamMappings.size());
        for (const hir::PhysicalArgMapping& Map : Out.Physical.ParamMappings)
        {
            auto LM = LowerMapping(Map);
            if (!LM)
            {
                return std::nullopt;
            }
            Out.ParamMappings.push_back(std::move(*LM));
        }

        Out.LlvmFuncType = llvm::FunctionType::get(RetTy, ParamTypes, Out.Physical.IsCVariadic);
        return Out;
    }

    std::optional<LoweredCallAbi> AbiLowering::lowerCallSignature(const hir::SemFuncSig& Sig, bool HasClosureEnvParam, std::span<const hir::TypeId> PromotedVariadicArgTypes)
    {
        syncLayoutGeneration();
        if (PromotedVariadicArgTypes.empty())
        {
            auto Fixed = lowerFunctionSignature(Sig, HasClosureEnvParam);
            if (!Fixed)
            {
                return std::nullopt;
            }
            LoweredCallAbi Out;
            Out.Fixed = std::move(*Fixed);
            return Out;
        }
        if (!hasStorageTypes(Sig, PromotedVariadicArgTypes))
        {
            return std::nullopt;
        }
        auto Physical = Classifier.classifyCallSignature(Sig, HasClosureEnvParam, PromotedVariadicArgTypes);
        if (!Physical)
        {
            return std::nullopt;
        }
        LoweredCallAbi Out;
        auto Fixed = lowerFixed(std::move(Physical->Fixed));
        if (!Fixed)
        {
            return std::nullopt;
        }
        Out.Fixed = std::move(*Fixed);
        Out.VariadicParams = std::move(Physical->VariadicParams);
        Out.VariadicByValTypes.assign(Out.VariadicParams.size(), nullptr);
        for (std::size_t I = 0U; I < Out.VariadicParams.size(); ++I)
        {
            const hir::PhysicalParam& Param = Out.VariadicParams[I];
            if (Param.ExplicitAlign > 0U && (!std::has_single_bit(Param.ExplicitAlign) || Param.ExplicitAlign > llvm::Value::MaximumAlignment))
            {
                return std::nullopt;
            }
            if (Param.Role == hir::LoweredParamRole::IndirectByValPtr)
            {
                llvm::Type* ByValTy = lowerStorageType(Param.StorageType);
                if (!ByValTy || !ByValTy->isSized())
                {
                    return std::nullopt;
                }
                Out.VariadicByValTypes[I] = ByValTy;
            }
        }
        Out.VariadicMappings.reserve(Physical->VariadicMappings.size());
        const auto FixedParamCount = static_cast<std::uint32_t>(Out.Fixed.Physical.Params.size());
        for (const hir::PhysicalArgMapping& Map : Physical->VariadicMappings)
        {
            if (Map.FirstPhysicalArgIndex < FixedParamCount)
            {
                return std::nullopt;
            }
            const std::uint32_t BaseIdx = Map.FirstPhysicalArgIndex - FixedParamCount;
            if (BaseIdx > Out.VariadicParams.size() || Map.PhysicalArgCount > Out.VariadicParams.size() - BaseIdx)
            {
                return std::nullopt;
            }
            LoweredArgMapping LM;
            LM.FirstLlvmArgIndex = Map.FirstPhysicalArgIndex;
            LM.LlvmArgCount = Map.PhysicalArgCount;
            if (Map.PhysicalArgCount > 0U)
            {
                LM.Role = Out.VariadicParams[BaseIdx].Role;
            }
            for (std::uint32_t I = 0U; I < Map.PhysicalArgCount; ++I)
            {
                const std::uint32_t VarIdx = BaseIdx + I;
                auto* ParamType = lowerPhysicalType(Out.VariadicParams[VarIdx].Type);
                if (!ParamType || !ParamType->isSized())
                {
                    return std::nullopt;
                }
                LM.CoercedTypes.push_back(ParamType);
            }
            Out.VariadicMappings.push_back(std::move(LM));
        }
        return Out;
    }

    namespace
    {
        template <typename Callable>
        void applyAbiAttributes(Callable& Value, const LoweredFuncAbi& Abi, std::span<const hir::PhysicalParam> Variadic = {}, std::span<llvm::Type* const> VariadicByValTypes = {})
        {
            Value.setCallingConv(Abi.CallingConv);
            const auto& Ret = Abi.Physical.ReturnAttrs;
            if (Ret.SignExt || Ret.ZeroExt)
            {
                Value.addRetAttr(Ret.SignExt ? llvm::Attribute::SExt : llvm::Attribute::ZExt);
            }

            std::uint32_t Index = 0;
            const auto ApplyGroup = [&](std::span<const hir::PhysicalParam> Params, std::span<llvm::Type* const> ByValTypes)
            {
                for (std::size_t Pos = 0U; Pos < Params.size(); ++Pos)
                {
                    const hir::PhysicalParam& Param = Params[Pos];
                    if (Param.Role == hir::LoweredParamRole::SretPointer && Abi.SretElementType != nullptr)
                    {
                        Value.addParamAttr(Index, llvm::Attribute::getWithStructRetType(Value.getContext(), Abi.SretElementType));
                    }
                    else if (Param.Role == hir::LoweredParamRole::IndirectByValPtr && Pos < ByValTypes.size() && ByValTypes[Pos] != nullptr)
                    {
                        Value.addParamAttr(Index, llvm::Attribute::getWithByValType(Value.getContext(), ByValTypes[Pos]));
                    }
                    if (Param.SignExt || Param.ZeroExt)
                    {
                        Value.addParamAttr(Index, Param.SignExt ? llvm::Attribute::SExt : llvm::Attribute::ZExt);
                    }
                    if (Param.InReg)
                    {
                        Value.addParamAttr(Index, llvm::Attribute::InReg);
                    }
                    if (Param.ExplicitAlign > 0U && std::has_single_bit(Param.ExplicitAlign) && Param.ExplicitAlign <= llvm::Value::MaximumAlignment)
                    {
                        Value.addParamAttr(Index, llvm::Attribute::getWithAlignment(Value.getContext(), llvm::Align(Param.ExplicitAlign)));
                    }
                    ++Index;
                }
            };
            ApplyGroup(Abi.Physical.Params, Abi.ParamByValTypes);
            ApplyGroup(Variadic, VariadicByValTypes);
        }
    } // namespace

    void AbiLowering::applyFunctionAttributes(llvm::Function& Fn, const LoweredFuncAbi& Abi) const
    {
        applyAbiAttributes(Fn, Abi);
        Fn.addFnAttr(llvm::Attribute::NoUnwind);
    }

    void AbiLowering::applyCallAttributes(llvm::CallBase& Call, const LoweredCallAbi& Abi) const
    {
        applyAbiAttributes(Call, Abi.Fixed, Abi.VariadicParams, Abi.VariadicByValTypes);
    }

    bool AbiLowering::isBoolCAbiScalar(hir::TypeId InkType, const hir::PhysicalParam& ParamAbi) const noexcept
    {
        return InkType.valid() && Types.get(InkType).Kind == hir::SemTypeKind::Bool && ParamAbi.Type.Form == hir::PhysicalType::Kind::Integer && ParamAbi.Type.BitWidth == 1U;
    }

    bool AbiLowering::isBoolCAbiReturn(hir::TypeId InkRetType, const hir::PhysicalFuncAbi& FuncAbi) const noexcept
    {
        return InkRetType.valid() && Types.get(InkRetType).Kind == hir::SemTypeKind::Bool && FuncAbi.ReturnType.Form == hir::PhysicalType::Kind::Integer && FuncAbi.ReturnType.BitWidth == 1U;
    }
} // namespace ink::codegen
