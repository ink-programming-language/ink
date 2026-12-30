#include "ink/codegen/abi_lowering.h"

#include "ink/core/support/core_define.h"
#include "ink/core/support/hash.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"
#include "record_members.h"
#include "runtime_layouts.h"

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
        INK_RETURN_IF(!IsExplicitFfiSymbol, std::string(MangledName));
        std::string Result;
        Result.reserve(MangledName.size() + AotLlvmLiteralPrefix.size());
        Result.append(AotLlvmLiteralPrefix);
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
        if (Layouts.generation() != CachedLayoutGeneration)
        {
            invalidate();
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
        bool isValidAlignment(std::uint64_t Alignment) noexcept
        {
            return std::has_single_bit(Alignment) && Alignment <= llvm::Value::MaximumAlignment;
        }

        bool isBoolCAbiType(const hir::TypeTable& Types, hir::TypeId InkType, const hir::PhysicalType& Physical) noexcept
        {
            return InkType.valid() && Types.get(InkType).Kind == hir::SemTypeKind::Bool && Physical.Form == hir::PhysicalType::Kind::Integer && Physical.BitWidth == hir::describeBuiltin(hir::BuiltinType::Bool).FixedWidth;
        }

        llvm::Type* lowerFloatType(llvm::LLVMContext& Context, std::uint32_t BitWidth)
        {
            INK_RETURN_IF(BitWidth == hir::describeBuiltin(hir::BuiltinType::F32).FixedWidth, llvm::Type::getFloatTy(Context));
            INK_RETURN_IF(BitWidth == hir::describeBuiltin(hir::BuiltinType::F64).FixedWidth, llvm::Type::getDoubleTy(Context));
            return nullptr;
        }

        llvm::Type* nativeScalarType(llvm::LLVMContext& Context, hir::NativeScalar Type, unsigned PointerBits)
        {
            const auto Info = hir::describeNativeScalar(Type, PointerBits);
            INK_PANIC_IF(Info.WireName.empty(), "invalid native scalar type");
            switch (Info.Form)
            {
            case hir::PhysicalType::Kind::Void:
                return llvm::Type::getVoidTy(Context);
            case hir::PhysicalType::Kind::Pointer:
                return llvm::PointerType::getUnqual(Context);
            case hir::PhysicalType::Kind::Integer:
                return llvm::IntegerType::get(Context, Info.BitWidth);
            case hir::PhysicalType::Kind::Float:
                return lowerFloatType(Context, Info.BitWidth);
            default:
                INK_PANIC("unsupported native scalar form");
            }
        }
    } // namespace

    llvm::FunctionType* AbiLowering::nativeFunctionType(llvm::LLVMContext& Context, const hir::NativeSignature& Signature, unsigned PointerBits)
    {
        llvm::SmallVector<llvm::Type*, hir::NativeSignature::MaxParams> Params;
        for (std::size_t I = 0; I != Signature.paramCount(); ++I)
        {
            Params.push_back(nativeScalarType(Context, Signature.Params[I], PointerBits));
        }
        return llvm::FunctionType::get(nativeScalarType(Context, Signature.Result, PointerBits), Params, false);
    }

    bool AbiLowering::matchesNativeDataType(llvm::Type* Type, const hir::NativeSignature& Signature, unsigned PointerBits)
    {
        return Type && Signature.IsData && Type == nativeScalarType(Type->getContext(), Signature.Result, PointerBits);
    }

    bool AbiLowering::matchesNativeSignature(const llvm::GlobalValue& Value, const hir::NativeSignature& Signature, const target::TargetContext& Target)
    {
        const auto PointerBits = static_cast<unsigned>(Target.pointerWidth());
        INK_RETURN_IF(Signature.IsData, llvm::isa<llvm::GlobalVariable>(Value) && matchesNativeDataType(Value.getValueType(), Signature, PointerBits));
        const auto* Function = llvm::dyn_cast<llvm::Function>(&Value);
        INK_RETURN_IF(!Function || Function->getCallingConv() != toLlvmCallingConv(Signature.Abi) || Function->getFunctionType() != nativeFunctionType(Value.getContext(), Signature, PointerBits), false);
        const auto Matches = [&](unsigned Index, hir::NativeScalar Scalar)
        {
            const auto Ext = hir::nativeExtension(Target, Signature.Abi, Scalar);
            const auto Attributes = Function->getAttributes();
            return Attributes.hasAttributeAtIndex(Index, llvm::Attribute::SExt) == Ext.SignExt && Attributes.hasAttributeAtIndex(Index, llvm::Attribute::ZExt) == Ext.ZeroExt;
        };
        INK_RETURN_IF(!Matches(llvm::AttributeList::ReturnIndex, Signature.Result), false);
        for (unsigned I = 0; I < Signature.paramCount(); ++I)
        {
            INK_RETURN_IF(!Matches(llvm::AttributeList::FirstArgIndex + I, Signature.Params[I]), false);
        }
        return true;
    }

    namespace
    {
        template <typename TargetT>
        void applyNativeExtensionsImpl(TargetT& TargetInst, const hir::NativeSignature& Signature, const target::TargetContext& Target)
        {
            const auto Apply = [&](unsigned Index, hir::NativeScalar Scalar)
            {
                const auto Ext = hir::nativeExtension(Target, Signature.Abi, Scalar);
                if (Ext.SignExt || Ext.ZeroExt)
                {
                    TargetInst.addAttributeAtIndex(Index, llvm::Attribute::get(TargetInst.getContext(), Ext.SignExt ? llvm::Attribute::SExt : llvm::Attribute::ZExt));
                }
            };
            Apply(llvm::AttributeList::ReturnIndex, Signature.Result);
            for (unsigned I = 0; I < Signature.paramCount(); ++I)
            {
                Apply(llvm::AttributeList::FirstArgIndex + I, Signature.Params[I]);
            }
        }
    } // namespace

    void AbiLowering::applyNativeExtensions(llvm::Function& Function, const hir::NativeSignature& Signature, const target::TargetContext& Target)
    {
        applyNativeExtensionsImpl(Function, Signature, Target);
    }

    void AbiLowering::applyNativeExtensions(llvm::CallBase& Call, const hir::NativeSignature& Signature, const target::TargetContext& Target)
    {
        applyNativeExtensionsImpl(Call, Signature, Target);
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
        INK_RETURN_IF(!Types.contains(Type), nullptr);
        if (const auto Found = StorageTypeCache.find(Type); Found != StorageTypeCache.end())
        {
            return Found->second;
        }

        const auto* Layout = Layouts.findLayout(Type);
        INK_RETURN_IF(Layout && !isValidAlignment(Layout->ByteAlign), nullptr);
        const hir::SemType& Info = Types.get(Type);
        llvm::Type* Lowered = nullptr;
        switch (Info.Kind)
        {
        case hir::SemTypeKind::Void:
            Lowered = llvm::Type::getVoidTy(LlvmCtx);
            break;
        case hir::SemTypeKind::Bool:
            Lowered = llvm::IntegerType::get(LlvmCtx, hir::BoolStorageBits);
            break;
        case hir::SemTypeKind::Char:
        case hir::SemTypeKind::Int:
        case hir::SemTypeKind::UInt:
            Lowered = llvm::IntegerType::get(LlvmCtx, Info.BitWidth);
            break;
        case hir::SemTypeKind::ISize:
        case hir::SemTypeKind::USize:
            Lowered = pointerSizedIntType();
            break;
        case hir::SemTypeKind::Float32:
        case hir::SemTypeKind::Float64:
            Lowered = lowerFloatType(LlvmCtx, Info.BitWidth);
            break;
        case hir::SemTypeKind::Pointer:
        case hir::SemTypeKind::Reference:
            if (hir::isInterfaceHandle(Types, Info))
            {
                auto* Ptr = llvm::PointerType::getUnqual(LlvmCtx);
                Lowered = llvm::StructType::get(LlvmCtx, {Ptr, Ptr}, false);
                break;
            }
            [[fallthrough]];
        case hir::SemTypeKind::UntypedNullptr:
            Lowered = llvm::PointerType::getUnqual(LlvmCtx);
            break;
        case hir::SemTypeKind::String:
        case hir::SemTypeKind::Slice:
            Lowered = llvm::StructType::get(LlvmCtx, {llvm::PointerType::getUnqual(LlvmCtx), pointerSizedIntType()}, false);
            break;
        case hir::SemTypeKind::Function:
            INK_RETURN_IF(!Info.FuncSig, nullptr);
            if (hir::isSingleSlotFunction(*Info.FuncSig))
            {
                Lowered = llvm::PointerType::getUnqual(LlvmCtx);
            }
            else
            {
                const auto Bytes = funcValueStorageBytes(target());
                Lowered = llvm::StructType::get(LlvmCtx, {llvm::ArrayType::get(llvm::Type::getInt8Ty(LlvmCtx), Bytes), llvm::PointerType::getUnqual(LlvmCtx)}, true);
            }
            break;
        case hir::SemTypeKind::Array:
            if (Info.ArrayCount != 0U)
            {
                auto* Element = lowerStorageType(Info.ElementType);
                INK_RETURN_IF(!Element || !Element->isSized(), nullptr);
                Lowered = llvm::ArrayType::get(Element, Info.ArrayCount);
                break;
            }
            [[fallthrough]];
        case hir::SemTypeKind::Nominal:
        case hir::SemTypeKind::NominalInstance:
        case hir::SemTypeKind::Closure:
        case hir::SemTypeKind::Tuple:
            {
                INK_RETURN_IF(!Layout, nullptr);
                if (Layout->EnumStorageType.valid() && Layout->EnumStorageType != Type)
                {
                    Lowered = lowerStorageType(Layout->EnumStorageType);
                    INK_RETURN_IF(!Lowered, nullptr);
                    break;
                }
                if (Types.isRuntimeReflectHandle(Type))
                {
                    auto* Ptr = llvm::PointerType::getUnqual(LlvmCtx);
                    Lowered = llvm::StructType::get(LlvmCtx, {Ptr}, false);
                    break;
                }
                if (Types.isTaskInstance(Type) || Types.isGeneratorInstance(Type, hir::GeneratorKind::Sync) || Types.isGeneratorInstance(Type, hir::GeneratorKind::Async))
                {
                    auto* Ptr = llvm::PointerType::getUnqual(LlvmCtx);
                    Lowered = llvm::StructType::get(LlvmCtx, {Ptr, Ptr}, false);
                    break;
                }
                auto* Byte = llvm::Type::getInt8Ty(LlvmCtx);
                if (Layout->IsUnion || Layout->Fields.empty())
                {
                    Lowered = llvm::ArrayType::get(Byte, Layout->ByteSize);
                    break;
                }
                // The semantic layout controls offsets even for nested packed
                // records. Never let LLVM insert another layer of padding.
                llvm::SmallVector<llvm::Type*, 8> Members;
                const auto LowerField = [&](std::size_t, const hir::FieldLayout& Field) -> llvm::Type*
                {
                    INK_RETURN_IF(Field.FieldType == Type, nullptr);
                    auto* Member = lowerStorageType(Field.FieldType);
                    return Member && Member->isSized() ? Member : nullptr;
                };
                const auto Padding = [&](std::uint64_t Bytes)
                {
                    return llvm::ArrayType::get(Byte, Bytes);
                };
                INK_RETURN_IF(!appendRecordMembers(*Layout, Members, LowerField, Padding), nullptr);
                Lowered = llvm::StructType::get(LlvmCtx, Members, true);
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
            return lowerFloatType(LlvmCtx, Phys.BitWidth);
        case hir::PhysicalType::Kind::Pointer:
            return llvm::PointerType::getUnqual(LlvmCtx);
        case hir::PhysicalType::Kind::Array:
        case hir::PhysicalType::Kind::Vector:
            {
                auto* Element = Phys.Elements.size() == 1U ? lowerPhysicalType(Phys.Elements.front()) : nullptr;
                INK_RETURN_IF(!Element || !Element->isSized(), nullptr);
                INK_RETURN_IF(Phys.Form == hir::PhysicalType::Kind::Array, llvm::ArrayType::get(Element, Phys.ElementCount));
                INK_RETURN_IF(!llvm::VectorType::isValidElementType(Element) || Phys.ElementCount == 0U || !std::in_range<unsigned>(Phys.ElementCount), nullptr);
                return llvm::FixedVectorType::get(Element, static_cast<unsigned>(Phys.ElementCount));
            }
        case hir::PhysicalType::Kind::Aggregate:
            {
                std::vector<llvm::Type*> MemberTypes;
                MemberTypes.reserve(Phys.Elements.size());
                for (const hir::PhysicalType& Elem : Phys.Elements)
                {
                    auto* Member = lowerPhysicalType(Elem);
                    INK_RETURN_IF(!Member || !Member->isSized(), nullptr);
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
        INK_RETURN_IF(!lowerStorageType(Sig.ReturnType) || (Sig.ReceiverType.valid() && !IsSized(Sig.ReceiverType)), false);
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
        INK_RETURN_IF(!hasStorageTypes(Sig, {}), std::nullopt);
        INK_TRY_OPTIONAL_ASSIGN(auto&& Physical, Classifier.classifyFunctionSignature(Sig, HasClosureEnvParam));
        INK_TRY_OPTIONAL_ASSIGN(auto Lowered, lowerFixed(std::move(Physical)));
        FuncAbiCache.emplace(std::move(Key), Lowered);
        return Lowered;
    }

    std::optional<LoweredFuncAbi> AbiLowering::lowerInterfaceSlotSignature(const hir::SemFuncSig& StaticMethodSig)
    {
        syncLayoutGeneration();
        hir::SemFuncSig WithoutReceiver = StaticMethodSig;
        WithoutReceiver.ReceiverType = hir::TypeId{};
        INK_RETURN_IF(!hasStorageTypes(WithoutReceiver, {}), std::nullopt);
        INK_TRY_OPTIONAL_ASSIGN(auto&& Physical, Classifier.classifyInterfaceSlotSignature(StaticMethodSig));
        return lowerFixed(std::move(Physical));
    }

    namespace
    {
        std::optional<llvm::SmallVector<llvm::Type*, 8>> lowerParamTypes(AbiLowering& Abi, std::span<const hir::PhysicalParam> Params, std::vector<llvm::Type*>& ByValTypes)
        {
            llvm::SmallVector<llvm::Type*, 8> Types;
            Types.reserve(Params.size());
            ByValTypes.assign(Params.size(), nullptr);
            for (std::size_t Index = 0U; Index < Params.size(); ++Index)
            {
                const hir::PhysicalParam& Param = Params[Index];
                INK_RETURN_IF(Param.ExplicitAlign != 0U && !isValidAlignment(Param.ExplicitAlign), std::nullopt);
                if (Param.Role == hir::LoweredParamRole::IndirectByValPtr)
                {
                    llvm::Type* StorageType = Abi.lowerStorageType(Param.StorageType);
                    INK_RETURN_IF(!StorageType || !StorageType->isSized(), std::nullopt);
                    ByValTypes[Index] = StorageType;
                }
                llvm::Type* Type = Abi.lowerPhysicalType(Param.Type);
                INK_RETURN_IF(!Type || !Type->isSized(), std::nullopt);
                Types.push_back(Type);
            }
            return Types;
        }

        std::optional<LoweredArgMapping> lowerArgMapping(const hir::PhysicalArgMapping& Map, std::span<const hir::PhysicalParam> Params, std::span<llvm::Type* const> Types, std::size_t IndexOffset = 0U)
        {
            // Variadic mappings use absolute argument indices but have their own parameter array.
            INK_RETURN_IF(Map.FirstPhysicalArgIndex < IndexOffset, std::nullopt);
            const std::size_t Start = Map.FirstPhysicalArgIndex - IndexOffset;
            INK_RETURN_IF(Start > Params.size() || Map.PhysicalArgCount > Params.size() - Start, std::nullopt);
            LoweredArgMapping Result;
            Result.FirstLlvmArgIndex = Map.FirstPhysicalArgIndex;
            Result.LlvmArgCount = Map.PhysicalArgCount;
            if (Map.PhysicalArgCount > 0U)
            {
                Result.Role = Params[Start].Role;
                const auto Coerced = Types.subspan(Start, Map.PhysicalArgCount);
                Result.CoercedTypes.assign(Coerced.begin(), Coerced.end());
            }
            return Result;
        }
    } // namespace

    std::optional<LoweredFuncAbi> AbiLowering::lowerFixed(hir::PhysicalFuncAbi Physical)
    {
        LoweredFuncAbi Out;
        Out.Physical = std::move(Physical);
        Out.CallingConv = toLlvmCallingConv(Out.Physical.CallingConv);
        Out.HasSretParam = Out.Physical.ReturnRole == hir::LoweredReturnRole::IndirectSret;
        INK_TRY_OPTIONAL_ASSIGN(auto&& ParamTypes, lowerParamTypes(*this, Out.Physical.Params, Out.ParamByValTypes));
        for (std::uint32_t I = 0U; I < Out.Physical.Params.size(); ++I)
        {
            const hir::PhysicalParam& Param = Out.Physical.Params[I];
            if (Param.Role == hir::LoweredParamRole::SretPointer)
            {
                Out.SretArgIndex = I;
                llvm::Type* SretTy = lowerStorageType(Param.StorageType);
                INK_RETURN_IF(!SretTy || !SretTy->isSized(), std::nullopt);
                Out.SretElementType = SretTy;
            }
            else if (Param.Role == hir::LoweredParamRole::ClosureEnvPtr)
            {
                Out.HasClosureEnvParam = true;
                Out.ClosureEnvArgIndex = I;
            }
        }
        INK_RETURN_IF(Out.HasSretParam && Out.SretElementType == nullptr, std::nullopt);

        llvm::Type* RetTy = Out.Physical.ReturnRole == hir::LoweredReturnRole::Void || Out.Physical.ReturnRole == hir::LoweredReturnRole::IndirectSret ? llvm::Type::getVoidTy(LlvmCtx) : lowerPhysicalType(Out.Physical.ReturnType);
        INK_RETURN_IF(!RetTy, std::nullopt);
        Out.ReturnCoercedType = RetTy;

        if (Out.Physical.ReceiverMapping)
        {
            INK_TRY_OPTIONAL_ASSIGN(Out.ReceiverMapping, lowerArgMapping(*Out.Physical.ReceiverMapping, Out.Physical.Params, ParamTypes));
        }

        Out.ParamMappings.reserve(Out.Physical.ParamMappings.size());
        for (const hir::PhysicalArgMapping& Map : Out.Physical.ParamMappings)
        {
            INK_TRY_OPTIONAL_ASSIGN(auto&& Mapping, lowerArgMapping(Map, Out.Physical.Params, ParamTypes));
            Out.ParamMappings.push_back(std::move(Mapping));
        }

        Out.LlvmFuncType = llvm::FunctionType::get(RetTy, ParamTypes, Out.Physical.IsCVariadic);
        return Out;
    }

    std::optional<LoweredCallAbi> AbiLowering::lowerCallSignature(const hir::SemFuncSig& Sig, bool HasClosureEnvParam, std::span<const hir::TypeId> PromotedVariadicArgTypes)
    {
        syncLayoutGeneration();
        if (PromotedVariadicArgTypes.empty())
        {
            LoweredCallAbi Out;
            INK_TRY_OPTIONAL_ASSIGN(Out.Fixed, lowerFunctionSignature(Sig, HasClosureEnvParam));
            return Out;
        }
        INK_RETURN_IF(!hasStorageTypes(Sig, PromotedVariadicArgTypes), std::nullopt);
        INK_TRY_OPTIONAL_ASSIGN(auto&& Physical, Classifier.classifyCallSignature(Sig, HasClosureEnvParam, PromotedVariadicArgTypes));
        LoweredCallAbi Out;
        INK_TRY_OPTIONAL_ASSIGN(Out.Fixed, lowerFixed(std::move(Physical.Fixed)));
        Out.VariadicParams = std::move(Physical.VariadicParams);
        INK_TRY_OPTIONAL_ASSIGN(auto&& ParamTypes, lowerParamTypes(*this, Out.VariadicParams, Out.VariadicByValTypes));
        Out.VariadicMappings.reserve(Physical.VariadicMappings.size());
        for (const hir::PhysicalArgMapping& Map : Physical.VariadicMappings)
        {
            INK_TRY_OPTIONAL_ASSIGN(auto&& Mapping, lowerArgMapping(Map, Out.VariadicParams, ParamTypes, Out.Fixed.Physical.Params.size()));
            Out.VariadicMappings.push_back(std::move(Mapping));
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
                    if (isValidAlignment(Param.ExplicitAlign))
                    {
                        const auto Alignment = llvm::Align(Param.ExplicitAlign);
                        const auto Attr = Param.Role == hir::LoweredParamRole::DirectAggregate ? llvm::Attribute::getWithStackAlignment(Value.getContext(), Alignment) : llvm::Attribute::getWithAlignment(Value.getContext(), Alignment);
                        Value.addParamAttr(Index, Attr);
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
        return isBoolCAbiType(Types, InkType, ParamAbi.Type);
    }

    bool AbiLowering::isBoolCAbiReturn(hir::TypeId InkRetType, const hir::PhysicalFuncAbi& FuncAbi) const noexcept
    {
        return isBoolCAbiType(Types, InkRetType, FuncAbi.ReturnType);
    }
} // namespace ink::codegen
