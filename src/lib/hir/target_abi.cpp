#include "ink/hir/target_abi.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"

#include <algorithm>
#include <utility>

namespace ink::hir
{
    struct TargetAbiClassifier::ArgumentState
    {
            std::uint32_t RemainingFastCallRegs = 0U;
    };

    struct TargetAbiClassifier::InkAggregateClassification
    {
            LoweredParamRole ParamRole = LoweredParamRole::IndirectCallerCopyPtr;
            std::vector<PhysicalType> Components;
    };

    namespace
    {
        constexpr std::uint32_t X86FastCallRegisterCount = 2U;
        constexpr std::uint64_t MaxDirectAggregateWords = 2U;

        bool isRuntimeValueType(const TypeTable& Types, TypeId Type) noexcept
        {
            INK_RETURN_IF(!Types.contains(Type), false);
            const SemType& Entry = Types.get(Type);
            return Entry.Kind != SemTypeKind::Void && Entry.Kind != SemTypeKind::Error && !hasTypeFlag(Entry.Flags, TypeFlags::IsComptimeOnly);
        }

        const SemType& abiStorageType(const TypeTable& Types, TypeId Type, const TypeLayout* Layout) noexcept
        {
            return Types.get(Layout && Types.contains(Layout->EnumStorageType) ? Layout->EnumStorageType : Type);
        }

        std::optional<PhysicalType> makeScalarPhysicalType(const SemType& Entry, AbiKind Abi)
        {
            PhysicalType Result;
            switch (Entry.Kind)
            {
            case SemTypeKind::Bool:
                Result.Form = PhysicalType::Kind::Integer;
                Result.BitWidth = Abi == AbiKind::Ink ? BoolStorageBits : Entry.BitWidth;
                return Result;
            case SemTypeKind::Char:
            case SemTypeKind::Int:
            case SemTypeKind::UInt:
            case SemTypeKind::ISize:
            case SemTypeKind::USize:
                Result.Form = PhysicalType::Kind::Integer;
                Result.BitWidth = Entry.BitWidth;
                return Result;
            case SemTypeKind::Float32:
            case SemTypeKind::Float64:
                Result.Form = PhysicalType::Kind::Float;
                Result.BitWidth = Entry.BitWidth;
                return Result;
            case SemTypeKind::Function:
                INK_RETURN_IF(!Entry.FuncSig || !isSingleSlotFunction(*Entry.FuncSig), std::nullopt);
                [[fallthrough]];
            case SemTypeKind::Pointer:
            case SemTypeKind::Reference:
                Result.Form = PhysicalType::Kind::Pointer;
                return Result;
            default:
                return std::nullopt;
            }
        }

        void applyScalarExtAttributes(const target::TargetContext& Target, const SemType& Entry, AbiKind Abi, bool& SignExt, bool& ZeroExt) noexcept
        {
            SignExt = false;
            ZeroExt = false;
            INK_RETURN_IF(Abi == AbiKind::Ink);

            if (Target.arch() == target::TargetArch::X86_64 && Target.os() == target::TargetOS::Windows)
            {
                ZeroExt = Entry.Kind == SemTypeKind::Bool;
                return;
            }

            if (Target.arch() == target::TargetArch::X86_64 || Target.arch() == target::TargetArch::X86 || (Target.arch() == target::TargetArch::AArch64 && Target.os() == target::TargetOS::MacOS))
            {
                const bool IsNarrow = Entry.BitWidth < Target.cIntBitWidth();
                SignExt = Entry.Kind == SemTypeKind::Int && IsNarrow;
                ZeroExt = Entry.Kind == SemTypeKind::Bool || (Entry.Kind == SemTypeKind::UInt && IsNarrow);
            }
        }

        PhysicalParam makeIndirectParam(const TypeLayout& Layout, LoweredParamRole Role)
        {
            PhysicalParam Param;
            Param.Type.Form = PhysicalType::Kind::Pointer;
            Param.Role = Role;
            Param.StorageType = Layout.Type;
            Param.ExplicitAlign = Layout.ByteAlign;
            return Param;
        }
    } // namespace

    TargetAbiClassifier::TargetAbiClassifier(const TypeTable& Types, const LayoutTable& Layouts)
        : Types(Types),
          Layouts(Layouts)
    {
    }

    TargetAbiClassifier::InkAggregateClassification TargetAbiClassifier::classifyInkAggregate(const TypeLayout& Layout) const
    {
        InkAggregateClassification Result;
        if (requiresInPlaceStorage(Types, Layouts, Layout.Type))
        {
            Result.ParamRole = LoweredParamRole::IndirectOwnedParamPtr;
            return Result;
        }
        const std::uint64_t WordBytes = Types.target().pointerByteWidth();
        INK_RETURN_IF(Layout.ByteSize > MaxDirectAggregateWords * WordBytes || Layout.ByteAlign > WordBytes, Result);

        // Even a zero-sized aggregate occupies one ABI word.
        const std::uint64_t WordCount = Layout.ByteSize == 0U ? 1U : (Layout.ByteSize + WordBytes - 1U) / WordBytes;
        Result.ParamRole = LoweredParamRole::DirectAggregate;
        Result.Components.reserve(WordCount);
        for (std::uint64_t Index = 0; Index < WordCount; ++Index)
        {
            PhysicalType Component;
            Component.Form = PhysicalType::Kind::Integer;
            Component.BitWidth = static_cast<std::uint32_t>(Types.target().pointerWidth());
            const std::uint64_t Start = Index * WordBytes;
            if (Start < Layout.ByteSize)
            {
                const std::uint64_t Count = std::min(WordBytes, Layout.ByteSize - Start);
                Component.ObjectBytes.push_back(PhysicalByteRange{Start, 0U, Count});
            }
            Result.Components.push_back(std::move(Component));
        }
        return Result;
    }

    bool TargetAbiClassifier::classifyReturn(const SemFuncSig& Sig, PhysicalFuncAbi& Out) const
    {
        const target::TargetContext& Target = Types.target();
        INK_RETURN_IF(!Types.contains(Sig.ReturnType), false);

        const SemType& RetEntry = Types.get(Sig.ReturnType);
        if (RetEntry.Kind == SemTypeKind::Void)
        {
            Out.ReturnRole = LoweredReturnRole::Void;
            Out.ReturnType.Form = PhysicalType::Kind::Void;
            return true;
        }
        INK_RETURN_IF(RetEntry.Kind == SemTypeKind::Error || hasTypeFlag(RetEntry.Flags, TypeFlags::IsComptimeOnly), false);

        const TypeLayout* Layout = Layouts.findLayout(Sig.ReturnType);
        const SemType& Storage = abiStorageType(Types, Sig.ReturnType, Layout);
        if (auto Scalar = makeScalarPhysicalType(Storage, Sig.Abi))
        {
            Out.ReturnRole = LoweredReturnRole::DirectScalarOrPtr;
            Out.ReturnType = std::move(*Scalar);
            applyScalarExtAttributes(Target, Storage, Sig.Abi, Out.ReturnAttrs.SignExt, Out.ReturnAttrs.ZeroExt);
            return true;
        }
        INK_RETURN_IF(!Layout, false);

        // C-family aggregates currently use an indirect return regardless of size.
        auto Agg = Sig.Abi == AbiKind::Ink ? classifyInkAggregate(*Layout) : InkAggregateClassification{};
        if (Agg.ParamRole != LoweredParamRole::DirectAggregate)
        {
            Out.ReturnRole = LoweredReturnRole::IndirectSret;
            Out.ReturnType.Form = PhysicalType::Kind::Void;
            Out.Params.push_back(makeIndirectParam(*Layout, LoweredParamRole::SretPointer));
            return true;
        }

        Out.ReturnRole = LoweredReturnRole::DirectAggregate;
        if (Agg.Components.size() == 1U)
        {
            Out.ReturnType = std::move(Agg.Components.front());
        }
        else
        {
            Out.ReturnType.Form = PhysicalType::Kind::Aggregate;
            Out.ReturnType.Elements = std::move(Agg.Components);
        }
        return true;
    }

    std::optional<PhysicalParam> TargetAbiClassifier::classifyScalarParam(const SemType& Entry, AbiKind Abi, bool IsVariadicTail, ArgumentState& State) const
    {
        const target::TargetContext& Target = Types.target();
        PhysicalParam Param;
        INK_TRY_OPTIONAL_ASSIGN(Param.Type, makeScalarPhysicalType(Entry, Abi));
        applyScalarExtAttributes(Target, Entry, Abi, Param.SignExt, Param.ZeroExt);

        const bool RegisterEligible = Param.Type.Form == PhysicalType::Kind::Pointer || (Param.Type.Form == PhysicalType::Kind::Integer && Param.Type.BitWidth <= static_cast<std::uint32_t>(Target.pointerWidth()));
        if (!IsVariadicTail && State.RemainingFastCallRegs > 0U && RegisterEligible)
        {
            Param.InReg = true;
            --State.RemainingFastCallRegs;
        }
        return Param;
    }

    std::optional<PhysicalFuncAbi> TargetAbiClassifier::classifyFixed(const SemFuncSig& Sig, bool HasClosureEnvParam, ArgumentState& State) const
    {
        const target::TargetContext& Target = Types.target();
        const target::CallingConvention Conv = toCallingConvention(Sig.Abi);
        INK_RETURN_IF(!Target.supportsCallingConvention(Conv), std::nullopt);
        INK_RETURN_IF(Sig.IsCVariadic && !Target.supportsVariadicCallingConvention(Conv), std::nullopt);
        if (Target.arch() == target::TargetArch::X86 && (Sig.Abi == AbiKind::FastCall || (Sig.Abi == AbiKind::VectorCall && Target.os() == target::TargetOS::Windows)))
        {
            State.RemainingFastCallRegs = X86FastCallRegisterCount;
        }

        PhysicalFuncAbi Out;
        Out.CallingConv = Sig.Abi;
        Out.IsCVariadic = Sig.IsCVariadic;

        const auto StackBytes = computeWin32ParamStackBytes(Types, Layouts, Sig);
        INK_RETURN_IF(!StackBytes, std::nullopt);
        Out.Win32ParamStackBytes = *StackBytes;

        INK_RETURN_IF(!classifyReturn(Sig, Out), std::nullopt);

        if (HasClosureEnvParam)
        {
            PhysicalParam EnvParam;
            EnvParam.Type.Form = PhysicalType::Kind::Pointer;
            EnvParam.Role = LoweredParamRole::ClosureEnvPtr;
            Out.Params.push_back(std::move(EnvParam));
        }

        auto AppendParam = [this, &Sig, &Out, &State](TypeId ParamType) -> std::optional<PhysicalArgMapping>
        {
            INK_RETURN_IF(!isRuntimeValueType(Types, ParamType), std::nullopt);
            const auto FirstIndex = static_cast<std::uint32_t>(Out.Params.size());
            const TypeLayout* Layout = Layouts.findLayout(ParamType);
            const SemType& Storage = abiStorageType(Types, ParamType, Layout);
            if (auto Scalar = classifyScalarParam(Storage, Sig.Abi, false, State))
            {
                Out.Params.push_back(std::move(*Scalar));
                return PhysicalArgMapping{FirstIndex, 1U};
            }
            INK_RETURN_IF(!Layout, std::nullopt);

            auto Agg = Sig.Abi == AbiKind::Ink ? classifyInkAggregate(*Layout) : InkAggregateClassification{};
            if (Agg.ParamRole != LoweredParamRole::DirectAggregate)
            {
                Out.Params.push_back(makeIndirectParam(*Layout, Agg.ParamRole));
                return PhysicalArgMapping{FirstIndex, 1U};
            }
            for (PhysicalType& Component : Agg.Components)
            {
                PhysicalParam Param;
                Param.Type = std::move(Component);
                Param.Role = LoweredParamRole::DirectAggregate;
                Out.Params.push_back(std::move(Param));
            }
            return PhysicalArgMapping{FirstIndex, static_cast<std::uint32_t>(Agg.Components.size())};
        };

        if (Sig.ReceiverType.valid())
        {
            INK_TRY_OPTIONAL_ASSIGN(Out.ReceiverMapping, AppendParam(Sig.ReceiverType));
        }

        Out.ParamMappings.reserve(Sig.Params.size());
        for (const SemFuncParam& Param : Sig.Params)
        {
            INK_TRY_OPTIONAL_ASSIGN(const auto Mapping, AppendParam(Param.Type));
            Out.ParamMappings.push_back(Mapping);
        }

        const bool ReturnsCoroutineHandle = Sig.Abi == AbiKind::Ink && (Types.isTaskInstance(Sig.ReturnType) || Types.isGeneratorInstance(Sig.ReturnType, GeneratorKind::Sync) || Types.isGeneratorInstance(Sig.ReturnType, GeneratorKind::Async));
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
        INK_RETURN_IF(StaticMethodSig.Abi != AbiKind::Ink, std::nullopt);
        SemFuncSig SlotSig = StaticMethodSig;
        SlotSig.ReceiverType = TypeId{};
        ArgumentState State;
        INK_TRY_OPTIONAL_ASSIGN(auto Out, classifyFixed(SlotSig, false, State));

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
        return Out;
    }

    std::optional<PhysicalCallAbi> TargetAbiClassifier::classifyCallSignature(const SemFuncSig& Sig, bool HasClosureEnvParam, std::span<const TypeId> PromotedVariadicTypes) const
    {
        INK_RETURN_IF(!Sig.IsCVariadic && !PromotedVariadicTypes.empty(), std::nullopt);
        ArgumentState State;
        PhysicalCallAbi CallAbi;
        INK_TRY_OPTIONAL_ASSIGN(CallAbi.Fixed, classifyFixed(Sig, HasClosureEnvParam, State));
        auto NextArgIndex = static_cast<std::uint32_t>(CallAbi.Fixed.Params.size());
        for (TypeId VarType : PromotedVariadicTypes)
        {
            INK_RETURN_IF(!isRuntimeValueType(Types, VarType), std::nullopt);
            const TypeLayout* Layout = Layouts.findLayout(VarType);
            const SemType& Storage = abiStorageType(Types, VarType, Layout);
            if (auto Scalar = classifyScalarParam(Storage, Sig.Abi, true, State))
            {
                CallAbi.VariadicParams.push_back(std::move(*Scalar));
            }
            else if (Layout)
            {
                CallAbi.VariadicParams.push_back(makeIndirectParam(*Layout, LoweredParamRole::IndirectCallerCopyPtr));
            }
            else
            {
                return std::nullopt;
            }
            CallAbi.VariadicMappings.push_back(PhysicalArgMapping{NextArgIndex, 1U});
            ++NextArgIndex;
        }
        return CallAbi;
    }

    std::optional<bool> usesIndirectSretReturn(const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept
    {
        const TargetAbiClassifier Classifier(Types, Layouts);
        PhysicalFuncAbi Return;
        INK_RETURN_IF(!Classifier.classifyReturn(Sig, Return), std::nullopt);
        return Return.ReturnRole == LoweredReturnRole::IndirectSret;
    }
} // namespace ink::hir
