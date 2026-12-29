#include "ink/hir/target_abi.h"

#include "aggregate_abi.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/optional.h"
#include "ink/hir/aggregate_mapping.h"

#include <algorithm>
#include <utility>

namespace ink::hir
{
    namespace
    {
        constexpr std::uint32_t X86FastCallRegisterCount = 2U;

        bool isRuntimeValueType(const TypeTable& Types, TypeId Type) noexcept
        {
            INK_RETURN_IF(!Types.contains(Type), false);
            const SemType& Entry = Types.get(Type);
            return Entry.Kind != SemTypeKind::Void && Entry.Kind != SemTypeKind::Error && !hasTypeFlag(Entry.Flags, TypeFlags::IsComptimeOnly);
        }

        bool isInterfaceHandle(const TypeTable& Types, const SemType& Entry) noexcept
        {
            return (Entry.Kind == SemTypeKind::Pointer || Entry.Kind == SemTypeKind::Reference) && Entry.ElementType.valid() && Types.contains(Entry.ElementType) && hasTypeFlag(Types.get(Entry.ElementType).Flags, TypeFlags::IsInterface);
        }

        std::optional<PhysicalType> makeScalarPhysicalType(const TypeTable& Types, const SemType& Entry, AbiKind Abi)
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
                INK_RETURN_IF(isInterfaceHandle(Types, Entry), std::nullopt);
                Result.Form = PhysicalType::Kind::Pointer;
                return Result;
            default:
                return std::nullopt;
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

    ScalarExtension scalarExtension(const target::TargetContext& Target, AbiKind Abi, SemTypeKind Kind, std::uint32_t Width) noexcept
    {
        INK_RETURN_IF(Abi == AbiKind::Ink, {});
        if (Target.arch() == target::TargetArch::RiscV32 || Target.arch() == target::TargetArch::RiscV64)
        {
            const std::uint32_t XLen = static_cast<std::uint32_t>(Target.pointerWidth());
            INK_RETURN_IF(Width >= XLen, {});
            if (Target.arch() == target::TargetArch::RiscV64 && Width == 32U && (Kind == SemTypeKind::UInt || Kind == SemTypeKind::Char))
            {
                return {.SignExt = true};
            }
            return {.SignExt = Kind == SemTypeKind::Int, .ZeroExt = Kind == SemTypeKind::Bool || Kind == SemTypeKind::UInt || Kind == SemTypeKind::Char};
        }
        if (Target.arch() == target::TargetArch::X86_64 && Target.os() == target::TargetOS::Windows)
        {
            return {.ZeroExt = Kind == SemTypeKind::Bool};
        }
        if (Target.arch() == target::TargetArch::X86_64 || Target.arch() == target::TargetArch::X86 || (Target.arch() == target::TargetArch::AArch64 && Target.os() == target::TargetOS::MacOS))
        {
            const bool Narrow = Width < Target.cIntBitWidth();
            return {.SignExt = Kind == SemTypeKind::Int && Narrow, .ZeroExt = Kind == SemTypeKind::Bool || (Kind == SemTypeKind::UInt && Narrow)};
        }
        return {};
    }

    TargetAbiClassifier::TargetAbiClassifier(const TypeTable& Types, const LayoutTable& Layouts)
        : Types(Types),
          Layouts(Layouts)
    {
    }

    bool TargetAbiClassifier::classifyReturn(const SemFuncSig& Sig, PhysicalFuncAbi& Out, ArgumentState& State) const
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
        if (auto Scalar = makeScalarPhysicalType(Types, Storage, Sig.Abi))
        {
            Out.ReturnRole = LoweredReturnRole::DirectScalarOrPtr;
            Out.ReturnType = std::move(*Scalar);
            Out.ReturnAttrs = scalarExtension(Target, Sig.Abi, Storage.Kind, Storage.BitWidth);
            return true;
        }
        INK_RETURN_IF(!Layout, false);

        auto Agg = Sig.Abi == AbiKind::Ink ? classifyInkAggregate(*Layout) : classifyExternalAggregate(Sig, *Layout, nullptr, false);
        if (Agg.HasUnmappedUnionTail)
        {
            State.UnsupportedTail.Type = Sig.ReturnType;
            return false;
        }
        if (Agg.ParamRole != LoweredParamRole::DirectAggregate)
        {
            Out.ReturnRole = LoweredReturnRole::IndirectSret;
            Out.ReturnType.Form = PhysicalType::Kind::Void;
            Out.Params.push_back(makeIndirectParam(*Layout, LoweredParamRole::SretPointer));
            return true;
        }

        INK_RETURN_IF(!verifyAggregateMapping(Types, Layouts, Sig.ReturnType, Sig.Abi, Agg.Components), false);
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
        INK_TRY_OPTIONAL_ASSIGN(Param.Type, makeScalarPhysicalType(Types, Entry, Abi));
        const auto Ext = scalarExtension(Target, Abi, Entry.Kind, Entry.BitWidth);
        Param.SignExt = Ext.SignExt;
        Param.ZeroExt = Ext.ZeroExt;

        if ((Target.arch() == target::TargetArch::RiscV32 || Target.arch() == target::TargetArch::RiscV64) && Abi != AbiKind::Ink)
        {
            const std::uint64_t XLenBytes = Target.pointerByteWidth();
            if (!IsVariadicTail && Param.Type.Form == PhysicalType::Kind::Float && State.RemainingRiscVFP != 0U)
            {
                --State.RemainingRiscVFP;
            }
            else
            {
                const std::uint64_t Bytes = Param.Type.Form == PhysicalType::Kind::Pointer ? XLenBytes : target::bytesForBits(Param.Type.BitWidth);
                const std::uint64_t Align = Param.Type.Form == PhysicalType::Kind::Pointer ? XLenBytes : (Param.Type.Form == PhysicalType::Kind::Float ? Target.floatAlignment(Param.Type.BitWidth) : Target.integerAlignment(Param.Type.BitWidth));
                if (IsVariadicTail && Align >= 2U * XLenBytes && (State.RemainingGP % 2U) == 1U)
                {
                    --State.RemainingGP;
                }
                const std::uint32_t RegsNeeded = static_cast<std::uint32_t>(std::max<std::uint64_t>(1U, (Bytes + XLenBytes - 1U) / XLenBytes));
                State.RemainingGP -= std::min(State.RemainingGP, RegsNeeded);
            }
        }
        if (Target.arch() == target::TargetArch::X86_64 && Target.os() != target::TargetOS::Windows && Abi != AbiKind::Ink)
        {
            auto& Remaining = Param.Type.Form == PhysicalType::Kind::Float ? State.RemainingSSE : State.RemainingGP;
            if (Remaining != 0U)
            {
                --Remaining;
            }
        }
        if (Abi == AbiKind::VectorCall && Param.Type.Form == PhysicalType::Kind::Float && State.PreassignedVectorScalars != 0U)
        {
            Param.InReg = Target.arch() == target::TargetArch::X86;
            --State.PreassignedVectorScalars;
        }
        const bool RegisterEligible = Param.Type.Form == PhysicalType::Kind::Pointer || (Param.Type.Form == PhysicalType::Kind::Integer && Param.Type.BitWidth <= static_cast<std::uint32_t>(Target.pointerWidth()));
        if (!IsVariadicTail && State.RemainingFastCallRegs > 0U && RegisterEligible)
        {
            Param.InReg = true;
            --State.RemainingFastCallRegs;
        }
        return Param;
    }

    std::optional<PhysicalArgMapping> TargetAbiClassifier::appendParam(const SemFuncSig& Sig, TypeId Type, ArgumentState& State, std::vector<PhysicalParam>& Params, std::uint32_t IndexBase, bool IsVariadicTail) const
    {
        INK_RETURN_IF(!isRuntimeValueType(Types, Type), std::nullopt);
        auto FirstIndex = IndexBase + static_cast<std::uint32_t>(Params.size());
        const TypeLayout* Layout = Layouts.findLayout(Type);
        const SemType& Storage = abiStorageType(Types, Type, Layout);
        if (auto Scalar = classifyScalarParam(Storage, Sig.Abi, IsVariadicTail, State))
        {
            Params.push_back(std::move(*Scalar));
            return PhysicalArgMapping{FirstIndex, 1U};
        }
        INK_RETURN_IF(!Layout, std::nullopt);
        auto Agg = Sig.Abi == AbiKind::Ink ? classifyInkAggregate(*Layout) : classifyExternalAggregate(Sig, *Layout, &State, IsVariadicTail);
        if (Agg.HasUnmappedUnionTail)
        {
            State.UnsupportedTail.Type = Type;
            return std::nullopt;
        }
        if (Agg.Components.empty())
        {
            auto Param = makeIndirectParam(*Layout, Agg.ParamRole);
            Param.InReg = Agg.InReg;
            if (Agg.StackAlign != 0U)
            {
                Param.ExplicitAlign = Agg.StackAlign;
            }
            Params.push_back(std::move(Param));
            return PhysicalArgMapping{FirstIndex, 1U};
        }
        INK_RETURN_IF(!verifyAggregateMapping(Types, Layouts, Type, Sig.Abi, Agg.Components), std::nullopt);
        if (Agg.AddPadding)
        {
            PhysicalParam Padding;
            Padding.Type.Form = PhysicalType::Kind::Integer;
            Padding.Type.BitWidth = 32U;
            Padding.Role = LoweredParamRole::InRegPadding;
            Padding.InReg = true;
            Params.push_back(std::move(Padding));
            ++FirstIndex;
        }
        for (PhysicalType& Component : Agg.Components)
        {
            PhysicalParam Param;
            Param.Type = std::move(Component);
            Param.Role = Agg.ParamRole;
            Param.InReg = Agg.InReg;
            Param.ExplicitAlign = Agg.StackAlign;
            Params.push_back(std::move(Param));
        }
        return PhysicalArgMapping{FirstIndex, static_cast<std::uint32_t>(Agg.Components.size())};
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
        if ((Target.arch() == target::TargetArch::RiscV32 || Target.arch() == target::TargetArch::RiscV64) && Sig.Abi != AbiKind::Ink)
        {
            State.RemainingGP = 8U;
            State.RemainingRiscVFP = Target.isRiscVHardFloatDoubleAbi() ? 8U : 0U;
        }

        PhysicalFuncAbi Out;
        Out.CallingConv = Sig.Abi;
        Out.IsCVariadic = Sig.IsCVariadic;

        const auto StackBytes = computeWin32ParamStackBytes(Types, Layouts, Sig);
        INK_RETURN_IF(!StackBytes, std::nullopt);
        Out.Win32ParamStackBytes = *StackBytes;

        INK_RETURN_IF(!classifyReturn(Sig, Out, State), std::nullopt);

        if (HasClosureEnvParam)
        {
            PhysicalParam EnvParam;
            EnvParam.Type.Form = PhysicalType::Kind::Pointer;
            EnvParam.Role = LoweredParamRole::ClosureEnvPtr;
            Out.Params.push_back(std::move(EnvParam));
        }

        if (Target.arch() == target::TargetArch::X86_64 && Target.os() != target::TargetOS::Windows && Sig.Abi != AbiKind::Ink)
        {
            State.RemainingGP -= static_cast<std::uint32_t>(Out.Params.size());
        }
        if ((Target.arch() == target::TargetArch::RiscV32 || Target.arch() == target::TargetArch::RiscV64) && Sig.Abi != AbiKind::Ink)
        {
            State.RemainingGP -= std::min<std::uint32_t>(State.RemainingGP, static_cast<std::uint32_t>(Out.Params.size()));
        }
        if (Sig.Abi == AbiKind::VectorCall)
        {
            // Vectorcall assigns ordinary floating-point arguments before HFAs.
            // Only x64 limits this first pass to the first six source positions.
            std::uint32_t Position = 0;
            const auto Reserve = [&](TypeId Type)
            {
                const bool Eligible = Target.arch() != target::TargetArch::X86_64 || Position < 6U;
                ++Position;
                INK_RETURN_IF(!Eligible || !Types.contains(Type) || State.RemainingVectorCallRegs == 0U);
                const auto Kind = Types.get(Type).Kind;
                if (Kind == SemTypeKind::Float32 || Kind == SemTypeKind::Float64)
                {
                    --State.RemainingVectorCallRegs;
                    ++State.PreassignedVectorScalars;
                }
            };
            if (Sig.ReceiverType.valid())
            {
                Reserve(Sig.ReceiverType);
            }
            for (const auto& Param : Sig.Params)
            {
                Reserve(Param.Type);
            }
        }

        if (Sig.ReceiverType.valid())
        {
            INK_TRY_OPTIONAL_ASSIGN(Out.ReceiverMapping, appendParam(Sig, Sig.ReceiverType, State, Out.Params, 0U, false));
        }

        Out.ParamMappings.reserve(Sig.Params.size());
        for (const SemFuncParam& Param : Sig.Params)
        {
            const auto Mapping = appendParam(Sig, Param.Type, State, Out.Params, 0U, false);
            if (!Mapping)
            {
                State.UnsupportedTail.ParameterIndex = Out.ParamMappings.size();
                return std::nullopt;
            }
            Out.ParamMappings.push_back(*Mapping);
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

    std::optional<UnmappedUnionTail> TargetAbiClassifier::findUnmappedUnionTail(const SemFuncSig& Sig) const
    {
        const auto& Target = Types.target();
        INK_RETURN_IF(Sig.Abi == AbiKind::Ink || Target.arch() != target::TargetArch::X86_64 || Target.os() == target::TargetOS::Windows, std::nullopt);
        const auto HasFields = [&](TypeId Type)
        {
            const auto* Layout = Layouts.findLayout(Type);
            return Layout && !Layout->Fields.empty();
        };
        INK_RETURN_IF(!HasFields(Sig.ReturnType) && std::ranges::none_of(Sig.Params, HasFields, &SemFuncParam::Type), std::nullopt);
        // Reuse register allocation, including hidden sret. A spilled argument
        // uses byval storage and does not have the direct mapping limitation.
        ArgumentState State;
        INK_RETURN_IF(classifyFixed(Sig, false, State) || !State.UnsupportedTail.Type.valid(), std::nullopt);
        return State.UnsupportedTail;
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
        const auto IndexBase = static_cast<std::uint32_t>(CallAbi.Fixed.Params.size());
        for (TypeId VarType : PromotedVariadicTypes)
        {
            INK_TRY_OPTIONAL_ASSIGN(const auto Mapping, appendParam(Sig, VarType, State, CallAbi.VariadicParams, IndexBase, true));
            CallAbi.VariadicMappings.push_back(Mapping);
        }
        return CallAbi;
    }

    std::optional<bool> usesIndirectSretReturn(const TypeTable& Types, const LayoutTable& Layouts, const SemFuncSig& Sig) noexcept
    {
        INK_RETURN_IF(Types.contains(Sig.ReturnType) && hasTypeFlag(Types.get(Sig.ReturnType).Flags, TypeFlags::IsComptimeOnly), false);
        const TargetAbiClassifier Classifier(Types, Layouts);
        PhysicalFuncAbi Return;
        TargetAbiClassifier::ArgumentState State;
        INK_RETURN_IF(!Classifier.classifyReturn(Sig, Return, State), std::nullopt);
        return Return.ReturnRole == LoweredReturnRole::IndirectSret;
    }
} // namespace ink::hir
