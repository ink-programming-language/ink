#include "ink/hir/target_abi.h"

#include "ink/core/support/core_define.h"

#include <algorithm>
#include <limits>

namespace ink::hir
{
    struct TargetAbiClassifier::ArgumentState
    {
            std::uint32_t RemainingFastCallRegs = 0U;
    };

    struct TargetAbiClassifier::InkAggregateClassification
    {
            bool IsIndirectSret = false;
            LoweredParamRole ParamRole = LoweredParamRole::IndirectCallerCopyPtr;
            std::vector<PhysicalType> Components;
    };

    namespace
    {
        bool isValidTypeId(const TypeTable& Types, TypeId Type) noexcept
        {
            return Type.valid() && Type.Index < Types.typeCount();
        }

        bool isRuntimeValueType(const TypeTable& Types, TypeId Type) noexcept
        {
            if (!isValidTypeId(Types, Type))
            {
                return false;
            }
            const SemType& Entry = Types.get(Type);
            return Entry.Kind != SemTypeKind::Void && Entry.Kind != SemTypeKind::Error && !hasTypeFlag(Entry.Flags, TypeFlags::IsComptimeOnly);
        }

        TypeId unwrapEnumStorage(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type) noexcept
        {
            if (!isValidTypeId(Types, Type))
            {
                return {};
            }
            if (const TypeLayout* Layout = Layouts.findLayout(Type); Layout != nullptr && Layout->EnumStorageType.valid() && isValidTypeId(Types, Layout->EnumStorageType))
            {
                return Layout->EnumStorageType;
            }
            return Type;
        }

        bool isScalarOrSingleSlotPointer(const TypeTable& Types, const LayoutTable& Layouts, TypeId Type) noexcept
        {
            const TypeId Effective = unwrapEnumStorage(Types, Layouts, Type);
            if (!Effective.valid())
            {
                return false;
            }
            const SemType& Entry = Types.get(Effective);
            switch (Entry.Kind)
            {
            case SemTypeKind::Bool:
            case SemTypeKind::Char:
            case SemTypeKind::Int:
            case SemTypeKind::UInt:
            case SemTypeKind::ISize:
            case SemTypeKind::USize:
            case SemTypeKind::Float32:
            case SemTypeKind::Float64:
            case SemTypeKind::Pointer:
            case SemTypeKind::Reference:
                return true;
            case SemTypeKind::Function:
                return Entry.FuncSig != nullptr && isSingleSlotFunction(*Entry.FuncSig);
            default:
                return false;
            }
        }

        PhysicalType makeScalarPhysicalType(const target::TargetContext& Target, const TypeTable& Types, const LayoutTable& Layouts, TypeId Type, AbiKind Abi)
        {
            const TypeId Effective = unwrapEnumStorage(Types, Layouts, Type);
            const SemType& Entry = Types.get(Effective);
            PhysicalType Result;
            switch (Entry.Kind)
            {
            case SemTypeKind::Bool:
                Result.Form = PhysicalType::Kind::Integer;
                Result.BitWidth = Abi == AbiKind::Ink ? 8U : 1U;
                return Result;
            case SemTypeKind::Char:
                Result.Form = PhysicalType::Kind::Integer;
                Result.BitWidth = 32U;
                return Result;
            case SemTypeKind::Int:
            case SemTypeKind::UInt:
                Result.Form = PhysicalType::Kind::Integer;
                Result.BitWidth = Entry.BitWidth;
                return Result;
            case SemTypeKind::ISize:
            case SemTypeKind::USize:
                Result.Form = PhysicalType::Kind::Integer;
                Result.BitWidth = static_cast<std::uint32_t>(Target.pointerByteWidth() * 8U);
                return Result;
            case SemTypeKind::Float32:
                Result.Form = PhysicalType::Kind::Float;
                Result.BitWidth = 32U;
                return Result;
            case SemTypeKind::Float64:
                Result.Form = PhysicalType::Kind::Float;
                Result.BitWidth = 64U;
                return Result;
            case SemTypeKind::Pointer:
            case SemTypeKind::Reference:
            case SemTypeKind::Function:
                Result.Form = PhysicalType::Kind::Pointer;
                return Result;
            default:
                Result.Form = PhysicalType::Kind::Storage;
                Result.StorageType = Type;
                return Result;
            }
        }

        void applyScalarExtAttributes(const target::TargetContext& Target, const TypeTable& Types, const LayoutTable& Layouts, TypeId Type, AbiKind Abi, bool& SignExt, bool& ZeroExt) noexcept
        {
            SignExt = false;
            ZeroExt = false;
            if (Abi == AbiKind::Ink)
            {
                return;
            }

            const TypeId Effective = unwrapEnumStorage(Types, Layouts, Type);
            const SemType& Entry = Types.get(Effective);

            if (Target.arch() == target::TargetArch::X86_64 && Target.os() == target::TargetOS::Windows)
            {
                if (Entry.Kind == SemTypeKind::Bool)
                {
                    ZeroExt = true;
                }
                return;
            }

            if (Target.arch() == target::TargetArch::AArch64 && Target.os() != target::TargetOS::MacOS)
            {
                return;
            }

            if (Target.arch() == target::TargetArch::X86_64 || Target.arch() == target::TargetArch::X86 || (Target.arch() == target::TargetArch::AArch64 && Target.os() == target::TargetOS::MacOS))
            {
                if (Entry.Kind == SemTypeKind::Bool)
                {
                    ZeroExt = true;
                }
                else if (Entry.Kind == SemTypeKind::Int && (Entry.BitWidth == 8U || Entry.BitWidth == 16U))
                {
                    SignExt = true;
                }
                else if (Entry.Kind == SemTypeKind::UInt && (Entry.BitWidth == 8U || Entry.BitWidth == 16U))
                {
                    ZeroExt = true;
                }
            }
        }

        bool isFastCallRegEligibleScalar(const target::TargetContext& Target, const TypeTable& Types, const LayoutTable& Layouts, TypeId Type) noexcept
        {
            const TypeId Effective = unwrapEnumStorage(Types, Layouts, Type);
            const SemType& Entry = Types.get(Effective);
            switch (Entry.Kind)
            {
            case SemTypeKind::Bool:
            case SemTypeKind::Char:
            case SemTypeKind::Pointer:
            case SemTypeKind::Reference:
                return true;
            case SemTypeKind::Int:
            case SemTypeKind::UInt:
                return Entry.BitWidth <= 32U;
            case SemTypeKind::ISize:
            case SemTypeKind::USize:
                return Target.pointerByteWidth() <= 4U;
            case SemTypeKind::Function:
                return Entry.FuncSig != nullptr && isSingleSlotFunction(*Entry.FuncSig);
            default:
                return false;
            }
        }
    } // namespace

    TargetAbiClassifier::TargetAbiClassifier(const TypeTable& Types, const LayoutTable& Layouts)
        : Types(Types),
          Layouts(Layouts)
    {
    }

    std::optional<TargetAbiClassifier::InkAggregateClassification> TargetAbiClassifier::classifyInkAggregate(TypeId Type, bool IsReturn) const
    {
        const target::TargetContext& Target = Types.target();
        const TypeLayout* Layout = Layouts.findLayout(Type);
        if (Layout == nullptr)
        {
            return std::nullopt;
        }
        InkAggregateClassification Result;
        if (requiresInPlaceStorage(Types, Layouts, Type))
        {
            Result.IsIndirectSret = IsReturn;
            Result.ParamRole = LoweredParamRole::IndirectOwnedParamPtr;
            return Result;
        }
        const std::uint64_t WordBytes = static_cast<std::uint64_t>(Target.pointerByteWidth());
        if (Layout->ByteSize > 2U * WordBytes || Layout->ByteAlign > WordBytes)
        {
            Result.IsIndirectSret = IsReturn;
            Result.ParamRole = LoweredParamRole::IndirectCallerCopyPtr;
            return Result;
        }

        // Phase 1 scalar & single-slot aggregates (e.g. string / slice / two-slot pointers): pack by words.
        const std::uint64_t WordCount = Layout->ByteSize == 0U ? 1U : (Layout->ByteSize + WordBytes - 1U) / WordBytes;
        Result.IsIndirectSret = false;
        Result.ParamRole = LoweredParamRole::DirectAggregate;
        for (std::uint64_t Index = 0; Index < WordCount; ++Index)
        {
            PhysicalType Component;
            Component.Form = PhysicalType::Kind::Integer;
            Component.BitWidth = static_cast<std::uint32_t>(WordBytes * 8U);
            const std::uint64_t Start = Index * WordBytes;
            if (Start < Layout->ByteSize)
            {
                const std::uint64_t Count = std::min(WordBytes, Layout->ByteSize - Start);
                Component.ObjectBytes.push_back(PhysicalByteRange{Start, 0U, Count});
            }
            Result.Components.push_back(std::move(Component));
        }
        return Result;
    }

    bool TargetAbiClassifier::classifyReturn(const SemFuncSig& Sig, PhysicalFuncAbi& Out) const
    {
        const target::TargetContext& Target = Types.target();
        if (!Sig.ReturnType.valid())
        {
            Out.ReturnRole = LoweredReturnRole::Void;
            Out.ReturnType.Form = PhysicalType::Kind::Void;
            return true;
        }
        if (Sig.ReturnType.Index >= Types.typeCount())
        {
            return false;
        }

        const SemType& RetEntry = Types.get(Sig.ReturnType);
        if (RetEntry.Kind == SemTypeKind::Void)
        {
            Out.ReturnRole = LoweredReturnRole::Void;
            Out.ReturnType.Form = PhysicalType::Kind::Void;
            return true;
        }
        if (RetEntry.Kind == SemTypeKind::Error || hasTypeFlag(RetEntry.Flags, TypeFlags::IsComptimeOnly))
        {
            return false;
        }

        if (isScalarOrSingleSlotPointer(Types, Layouts, Sig.ReturnType))
        {
            Out.ReturnRole = LoweredReturnRole::DirectScalarOrPtr;
            Out.ReturnType = makeScalarPhysicalType(Target, Types, Layouts, Sig.ReturnType, Sig.Abi);
            applyScalarExtAttributes(Target, Types, Layouts, Sig.ReturnType, Sig.Abi, Out.ReturnAttrs.SignExt, Out.ReturnAttrs.ZeroExt);
            return true;
        }

        const TypeLayout* Layout = Layouts.findLayout(Sig.ReturnType);
        if (Layout == nullptr)
        {
            return false;
        }

        if (Sig.Abi == AbiKind::Ink)
        {
            auto Agg = classifyInkAggregate(Sig.ReturnType, true);
            if (!Agg)
            {
                return false;
            }
            if (Agg->IsIndirectSret)
            {
                Out.ReturnRole = LoweredReturnRole::IndirectSret;
                Out.ReturnType.Form = PhysicalType::Kind::Void;
                PhysicalParam SretParam;
                SretParam.Type.Form = PhysicalType::Kind::Pointer;
                SretParam.Role = LoweredParamRole::SretPointer;
                SretParam.StorageType = Sig.ReturnType;
                SretParam.ExplicitAlign = Layout->ByteAlign;
                Out.Params.push_back(std::move(SretParam));
                return true;
            }
            Out.ReturnRole = LoweredReturnRole::DirectAggregate;
            if (Agg->Components.size() == 1U)
            {
                Out.ReturnType = std::move(Agg->Components[0]);
            }
            else
            {
                Out.ReturnType.Form = PhysicalType::Kind::Aggregate;
                Out.ReturnType.IsPacked = false;
                Out.ReturnType.Elements = std::move(Agg->Components);
            }
            return true;
        }

        // C-family aggregate return fallback (Stage 1 focuses on scalar/pointer FFI; aggregates default to indirect sret).
        Out.ReturnRole = LoweredReturnRole::IndirectSret;
        Out.ReturnType.Form = PhysicalType::Kind::Void;
        PhysicalParam SretParam;
        SretParam.Type.Form = PhysicalType::Kind::Pointer;
        SretParam.Role = LoweredParamRole::SretPointer;
        SretParam.StorageType = Sig.ReturnType;
        SretParam.ExplicitAlign = Layout->ByteAlign;
        Out.Params.push_back(std::move(SretParam));
        return true;
    }

    PhysicalParam TargetAbiClassifier::classifyScalarParam(TypeId Type, AbiKind Abi, bool IsVariadicTail, ArgumentState& State) const
    {
        const target::TargetContext& Target = Types.target();
        PhysicalParam Param;
        Param.Type = makeScalarPhysicalType(Target, Types, Layouts, Type, Abi);
        Param.Role = LoweredParamRole::DirectScalarOrPtr;
        applyScalarExtAttributes(Target, Types, Layouts, Type, Abi, Param.SignExt, Param.ZeroExt);

        if (!IsVariadicTail && Target.arch() == target::TargetArch::X86 && (Abi == AbiKind::FastCall || (Abi == AbiKind::VectorCall && Target.os() == target::TargetOS::Windows)))
        {
            if (State.RemainingFastCallRegs > 0U && isFastCallRegEligibleScalar(Target, Types, Layouts, Type))
            {
                Param.InReg = true;
                --State.RemainingFastCallRegs;
            }
        }
        return Param;
    }

    std::optional<PhysicalFuncAbi> TargetAbiClassifier::classifyFixed(const SemFuncSig& Sig, bool HasClosureEnvParam, ArgumentState& State) const
    {
        const target::TargetContext& Target = Types.target();
        const target::CallingConvention Conv = toCallingConvention(Sig.Abi);
        if (!Target.supportsCallingConvention(Conv))
        {
            return std::nullopt;
        }
        if (Sig.IsCVariadic && !Target.supportsVariadicCallingConvention(Conv))
        {
            return std::nullopt;
        }
        if (Target.arch() == target::TargetArch::X86 && (Sig.Abi == AbiKind::FastCall || (Sig.Abi == AbiKind::VectorCall && Target.os() == target::TargetOS::Windows)))
        {
            State.RemainingFastCallRegs = 2U;
        }

        PhysicalFuncAbi Out;
        Out.CallingConv = Sig.Abi;
        Out.IsCVariadic = Sig.IsCVariadic;

        const auto StackBytes = computeWin32ParamStackBytes(Types, Layouts, Sig);
        if (!StackBytes)
        {
            return std::nullopt;
        }
        Out.Win32ParamStackBytes = *StackBytes;

        if (!classifyReturn(Sig, Out))
        {
            return std::nullopt;
        }

        if (HasClosureEnvParam)
        {
            PhysicalParam EnvParam;
            EnvParam.Type.Form = PhysicalType::Kind::Pointer;
            EnvParam.Role = LoweredParamRole::ClosureEnvPtr;
            Out.Params.push_back(std::move(EnvParam));
        }

        auto AppendParam = [this, &Sig, &Out, &State](TypeId ParamType) -> std::optional<PhysicalArgMapping>
        {
            if (!isRuntimeValueType(Types, ParamType))
            {
                return std::nullopt;
            }
            const auto FirstIndex = static_cast<std::uint32_t>(Out.Params.size());
            if (isScalarOrSingleSlotPointer(Types, Layouts, ParamType))
            {
                Out.Params.push_back(classifyScalarParam(ParamType, Sig.Abi, false, State));
                return PhysicalArgMapping{FirstIndex, 1U};
            }
            const TypeLayout* Layout = Layouts.findLayout(ParamType);
            if (Layout == nullptr)
            {
                return std::nullopt;
            }
            if (Sig.Abi == AbiKind::Ink)
            {
                auto Agg = classifyInkAggregate(ParamType, false);
                if (!Agg)
                {
                    return std::nullopt;
                }
                if (Agg->ParamRole == LoweredParamRole::DirectAggregate)
                {
                    for (PhysicalType& Component : Agg->Components)
                    {
                        PhysicalParam Param;
                        Param.Type = std::move(Component);
                        Param.Role = LoweredParamRole::DirectAggregate;
                        Out.Params.push_back(std::move(Param));
                    }
                    return PhysicalArgMapping{FirstIndex, static_cast<std::uint32_t>(Out.Params.size() - FirstIndex)};
                }
                PhysicalParam Indirect;
                Indirect.Type.Form = PhysicalType::Kind::Pointer;
                Indirect.Role = Agg->ParamRole;
                Indirect.StorageType = ParamType;
                Indirect.ExplicitAlign = Layout->ByteAlign;
                Out.Params.push_back(std::move(Indirect));
                return PhysicalArgMapping{FirstIndex, 1U};
            }
            PhysicalParam Indirect;
            Indirect.Type.Form = PhysicalType::Kind::Pointer;
            Indirect.Role = LoweredParamRole::IndirectCallerCopyPtr;
            Indirect.StorageType = ParamType;
            Indirect.ExplicitAlign = Layout->ByteAlign;
            Out.Params.push_back(std::move(Indirect));
            return PhysicalArgMapping{FirstIndex, 1U};
        };

        if (Sig.ReceiverType.valid())
        {
            const auto Mapping = AppendParam(Sig.ReceiverType);
            if (!Mapping)
            {
                return std::nullopt;
            }
            Out.ReceiverMapping = *Mapping;
        }

        Out.ParamMappings.reserve(Sig.Params.size());
        for (const SemFuncParam& Param : Sig.Params)
        {
            const auto Mapping = AppendParam(Param.Type);
            if (!Mapping)
            {
                return std::nullopt;
            }
            Out.ParamMappings.push_back(*Mapping);
        }

        const bool ReturnsCoroutineHandle = Sig.Abi == AbiKind::Ink && (Types.isTaskInstance(Sig.ReturnType) || Types.isGeneratorInstance(Sig.ReturnType, false) || Types.isGeneratorInstance(Sig.ReturnType, true));
        if (ReturnsCoroutineHandle)
        {
            for (PhysicalParam& Param : Out.Params)
            {
                if (Param.Role == LoweredParamRole::IndirectOwnedParamPtr)
                {
                    Param.Role = LoweredParamRole::IndirectTransferParamPtr;
                }
            }
        }

        return Out;
    }

    std::optional<PhysicalFuncAbi> TargetAbiClassifier::classifyFunctionSignature(const SemFuncSig& Sig, bool HasClosureEnvParam) const
    {
        ArgumentState State;
        return classifyFixed(Sig, HasClosureEnvParam, State);
    }

    std::optional<PhysicalFuncAbi> TargetAbiClassifier::classifyInterfaceSlotSignature(const SemFuncSig& StaticMethodSig) const
    {
        SemFuncSig SlotSig = StaticMethodSig;
        SlotSig.ReceiverType = TypeId{};
        ArgumentState State;
        auto Fixed = classifyFixed(SlotSig, false, State);
        if (!Fixed)
        {
            return std::nullopt;
        }
        PhysicalFuncAbi& Out = *Fixed;

        const std::size_t InsertPos = Out.ReturnRole == LoweredReturnRole::IndirectSret ? 1U : 0U;
        PhysicalParam ReceiverParam;
        ReceiverParam.Type.Form = PhysicalType::Kind::Pointer;
        ReceiverParam.Role = LoweredParamRole::DirectScalarOrPtr;
        Out.Params.insert(Out.Params.begin() + static_cast<std::ptrdiff_t>(InsertPos), std::move(ReceiverParam));
        Out.ReceiverMapping = PhysicalArgMapping{static_cast<std::uint32_t>(InsertPos), 1U};
        for (PhysicalArgMapping& Mapping : Out.ParamMappings)
        {
            ++Mapping.FirstPhysicalArgIndex;
        }
        return Fixed;
    }

    std::optional<PhysicalCallAbi> TargetAbiClassifier::classifyCallSignature(const SemFuncSig& Sig, bool HasClosureEnvParam, std::span<const TypeId> PromotedVariadicTypes) const
    {
        if (!Sig.IsCVariadic && !PromotedVariadicTypes.empty())
        {
            return std::nullopt;
        }
        ArgumentState State;
        auto Fixed = classifyFixed(Sig, HasClosureEnvParam, State);
        if (!Fixed)
        {
            return std::nullopt;
        }
        PhysicalCallAbi CallAbi;
        CallAbi.Fixed = std::move(*Fixed);
        auto NextArgIndex = static_cast<std::uint32_t>(CallAbi.Fixed.Params.size());
        for (TypeId VarType : PromotedVariadicTypes)
        {
            if (!isRuntimeValueType(Types, VarType))
            {
                return std::nullopt;
            }
            if (isScalarOrSingleSlotPointer(Types, Layouts, VarType))
            {
                CallAbi.VariadicParams.push_back(classifyScalarParam(VarType, Sig.Abi, true, State));
                CallAbi.VariadicMappings.push_back(PhysicalArgMapping{NextArgIndex, 1U});
                ++NextArgIndex;
            }
            else
            {
                const TypeLayout* Layout = Layouts.findLayout(VarType);
                if (Layout == nullptr)
                {
                    return std::nullopt;
                }
                PhysicalParam Indirect;
                Indirect.Type.Form = PhysicalType::Kind::Pointer;
                Indirect.Role = LoweredParamRole::IndirectCallerCopyPtr;
                Indirect.StorageType = VarType;
                Indirect.ExplicitAlign = Layout->ByteAlign;
                CallAbi.VariadicParams.push_back(std::move(Indirect));
                CallAbi.VariadicMappings.push_back(PhysicalArgMapping{NextArgIndex, 1U});
                ++NextArgIndex;
            }
        }
        return CallAbi;
    }

    std::optional<bool> usesIndirectSretReturn(const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept
    {
        const TargetAbiClassifier Classifier(Types, Layouts);
        PhysicalFuncAbi Return;
        if (!Classifier.classifyReturn(Sig, Return))
        {
            return std::nullopt;
        }
        return Return.ReturnRole == LoweredReturnRole::IndirectSret;
    }
} // namespace ink::hir
