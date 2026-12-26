#include "ink/hir/target_helpers.h"

#include "ink/core/support/byte_io.h"

#include <algorithm>
#include <array>

namespace ink::hir
{
    namespace
    {
        using enum NativeScalar;
        using enum CompilerSupportLibraryKind;
        using enum TargetHelperCategory;

        constexpr std::string_view helperCategoryName(TargetHelperCategory Category) noexcept
        {
            switch (Category)
            {
            case TargetHelperCategory::IntegerArith:
                return "int_arith";
            case TargetHelperCategory::SoftwareFloat:
                return "soft_float";
            case TargetHelperCategory::Atomic:
                return "atomic";
            case TargetHelperCategory::MemoryOp:
                return "memory_op";
            }
            return "int_arith";
        }

        constexpr std::string_view nativeScalarWireName(NativeScalar Scalar) noexcept
        {
            switch (Scalar)
            {
            case NativeScalar::Void:
                return "void";
            case NativeScalar::Bool:
                return "bool";
            case NativeScalar::Pointer:
                return "ptr";
            case NativeScalar::USize:
                return "usize";
            case NativeScalar::I32:
                return "i32";
            case NativeScalar::U32:
                return "u32";
            case NativeScalar::I64:
                return "i64";
            case NativeScalar::U64:
                return "u64";
            case NativeScalar::F32:
                return "f32";
            case NativeScalar::F64:
                return "f64";
            }
            return "void";
        }

        constexpr TargetHelperEntry CommonHelpers[] = {
            {"memcpy", MemoryOp, CrtRuntime, {AbiKind::C, Pointer, {Pointer, Pointer, USize}}},
            {"memmove", MemoryOp, CrtRuntime, {AbiKind::C, Pointer, {Pointer, Pointer, USize}}},
            {"memset", MemoryOp, CrtRuntime, {AbiKind::C, Pointer, {Pointer, I32, USize}}},
            {"memcmp", MemoryOp, CrtRuntime, {AbiKind::C, I32, {Pointer, Pointer, USize}}},
        };

        constexpr TargetHelperEntry UnixMemoryHelpers[] = {
            {"bcmp", MemoryOp, CrtRuntime, {AbiKind::C, I32, {Pointer, Pointer, USize}}},
            {"bzero", MemoryOp, CrtRuntime, {AbiKind::C, Void, {Pointer, USize}}},
        };

        constexpr TargetHelperEntry BuiltinHelpers[] = {
            {"__divdi3", IntegerArith, CompilerBuiltins, {AbiKind::C, I64, {I64, I64}}},
            {"__udivdi3", IntegerArith, CompilerBuiltins, {AbiKind::C, U64, {U64, U64}}},
            {"__moddi3", IntegerArith, CompilerBuiltins, {AbiKind::C, I64, {I64, I64}}},
            {"__umoddi3", IntegerArith, CompilerBuiltins, {AbiKind::C, U64, {U64, U64}}},
            {"__muldi3", IntegerArith, CompilerBuiltins, {AbiKind::C, I64, {I64, I64}}},
            {"__ashldi3", IntegerArith, CompilerBuiltins, {AbiKind::C, I64, {I64, I32}}},
            {"__ashrdi3", IntegerArith, CompilerBuiltins, {AbiKind::C, I64, {I64, I32}}},
            {"__lshrdi3", IntegerArith, CompilerBuiltins, {AbiKind::C, U64, {U64, I32}}},
            {"__addsf3", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F32, {F32, F32}}},
            {"__subsf3", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F32, {F32, F32}}},
            {"__mulsf3", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F32, {F32, F32}}},
            {"__divsf3", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F32, {F32, F32}}},
            {"__adddf3", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F64, {F64, F64}}},
            {"__subdf3", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F64, {F64, F64}}},
            {"__muldf3", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F64, {F64, F64}}},
            {"__divdf3", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F64, {F64, F64}}},
            {"__atomic_load", Atomic, LibAtomic, {AbiKind::C, Void, {USize, Pointer, Pointer, I32}}},
            {"__atomic_load_8", Atomic, LibAtomic, {AbiKind::C, U64, {Pointer, I32}}},
            {"__atomic_store", Atomic, LibAtomic, {AbiKind::C, Void, {USize, Pointer, Pointer, I32}}},
            {"__atomic_store_8", Atomic, LibAtomic, {AbiKind::C, Void, {Pointer, U64, I32}}},
        };

        constexpr TargetHelperEntry MsvcCommonHelpers[] = {
            {"_fltused", SoftwareFloat, CrtRuntime, {AbiKind::C, I32, {}, true}},
        };

        constexpr TargetHelperEntry MsvcNonX86Helpers[] = {
            {"__security_check_cookie", MemoryOp, CrtRuntime, {AbiKind::C, Void, {USize}}},
            {"__chkstk", MemoryOp, CrtRuntime, {AbiKind::C, Void}, HelperLinkerDecoration::PlatformC, true},
        };

        constexpr TargetHelperEntry MsvcX86Helpers[] = {
            {"__security_check_cookie", MemoryOp, CrtRuntime, {AbiKind::FastCall, Void, {USize}}, HelperLinkerDecoration::CallingConvention},
            {"_alldiv", IntegerArith, CrtRuntime, {AbiKind::StdCall, I64, {I64, I64}}},
            {"_aulldiv", IntegerArith, CrtRuntime, {AbiKind::StdCall, U64, {U64, U64}}},
            {"_allrem", IntegerArith, CrtRuntime, {AbiKind::StdCall, I64, {I64, I64}}},
            {"_aullrem", IntegerArith, CrtRuntime, {AbiKind::StdCall, U64, {U64, U64}}},
            {"_allmul", IntegerArith, CrtRuntime, {AbiKind::StdCall, I64, {I64, I64}}},
            {"_allshl", IntegerArith, CrtRuntime, {AbiKind::C, I64, {I64, I32}}, HelperLinkerDecoration::PlatformC, true},
            {"_allshr", IntegerArith, CrtRuntime, {AbiKind::C, I64, {I64, I32}}, HelperLinkerDecoration::PlatformC, true},
            {"_aullshr", IntegerArith, CrtRuntime, {AbiKind::C, U64, {U64, I32}}, HelperLinkerDecoration::PlatformC, true},
            {"_chkstk", MemoryOp, CrtRuntime, {AbiKind::C, Void}, HelperLinkerDecoration::PlatformC, true},
        };

        constexpr TargetHelperEntry MingwHelpers[] = {
            {"___chkstk_ms", MemoryOp, CompilerBuiltins, {AbiKind::C, Void}, HelperLinkerDecoration::PlatformC, true},
        };

        constexpr TargetHelperEntry MingwX86Helpers[] = {
            {"_alloca", MemoryOp, CompilerBuiltins, {AbiKind::C, Void}, HelperLinkerDecoration::PlatformC, true},
        };

        template <std::size_t... Sizes>
        consteval auto combine(const TargetHelperEntry (&... Tables)[Sizes])
        {
            std::array<TargetHelperEntry, (Sizes + ...)> Entries{};
            auto It = Entries.begin();
            ((It = std::copy(std::begin(Tables), std::end(Tables), It)), ...);
            return Entries;
        }

        bool matchesScalar(NativeScalar Scalar, const PhysicalType& Type, const target::TargetContext& Target)
        {
            using Form = PhysicalType::Kind;
            switch (Scalar)
            {
            case Void:
                return Type.Form == Form::Void;
            case Pointer:
                return Type.Form == Form::Pointer;
            case Bool:
                return Type.Form == Form::Integer && Type.BitWidth == 1U;
            case USize:
                return Type.Form == Form::Integer && Type.BitWidth == static_cast<unsigned>(Target.pointerWidth());
            case I32:
            case U32:
                return Type.Form == Form::Integer && Type.BitWidth == 32U;
            case I64:
            case U64:
                return Type.Form == Form::Integer && Type.BitWidth == 64U;
            case F32:
                return Type.Form == Form::Float && Type.BitWidth == 32U;
            case F64:
                return Type.Form == Form::Float && Type.BitWidth == 64U;
            }
            return false;
        }
        std::uint64_t nativeScalarByteSize(NativeScalar Scalar, const target::TargetContext& Target) noexcept
        {
            switch (Scalar)
            {
            case Void:
                return 0U;
            case Bool:
                return 1U;
            case Pointer:
            case USize:
                return static_cast<std::uint64_t>(Target.pointerByteWidth());
            case I32:
            case U32:
            case F32:
                return 4U;
            case I64:
            case U64:
            case F64:
                return 8U;
            }
            return 0U;
        }

        std::uint64_t helperParamStackBytes(const target::TargetContext& Target, const NativeSignature& Sig) noexcept
        {
            const std::uint64_t SlotWidth = static_cast<std::uint64_t>(Target.pointerByteWidth());
            if (SlotWidth == 0U)
            {
                return 0U;
            }
            std::uint64_t Total = 0U;
            const std::size_t Count = Sig.paramCount();
            for (std::size_t I = 0U; I < Count; ++I)
            {
                const std::uint64_t Size = nativeScalarByteSize(Sig.Params[I], Target);
                Total += ((Size + SlotWidth - 1U) / SlotWidth) * SlotWidth;
            }
            return Total;
        }
    } // namespace

    bool NativeSignature::matches(const PhysicalFuncAbi& Physical, const target::TargetContext& Target) const noexcept
    {
        if (IsData || Physical.IsCVariadic || (Abi != Physical.CallingConv && !(Abi == AbiKind::C && Physical.CallingConv == AbiKind::CDecl)) || Physical.Params.size() != paramCount() || Physical.ReturnRole == LoweredReturnRole::IndirectSret || !matchesScalar(Result, Physical.ReturnType, Target))
        {
            return false;
        }
        for (std::size_t I = 0; I < Physical.Params.size(); ++I)
        {
            if (Physical.Params[I].Role != LoweredParamRole::DirectScalarOrPtr || !matchesScalar(Params[I], Physical.Params[I].Type, Target))
            {
                return false;
            }
        }
        return true;
    }

    const RuntimeEntry* runtime::findEntry(const target::TargetContext& Target, std::string_view Decorated)
    {
        static constexpr const RuntimeEntry* Entries[] = {
#define INK_RUNTIME_ENTRY(Id, ...) &Id,
#include "ink/hir/runtime_entries.def"
#undef INK_RUNTIME_ENTRY
        };
        for (const auto* Entry : Entries)
        {
            if (Target.decorateExternalSymbol(Entry->SymbolName, toCallingConvention(Entry->Signature.Abi), true) == Decorated)
            {
                return Entry;
            }
        }
        return nullptr;
    }

    std::span<const TargetHelperEntry> TargetHelperTable::entriesForTarget(const target::TargetContext& Target) noexcept
    {
        static constexpr auto Freestanding = combine(CommonHelpers, BuiltinHelpers);
        static constexpr auto Unix = combine(CommonHelpers, UnixMemoryHelpers, BuiltinHelpers);
        static constexpr auto Mingw = combine(CommonHelpers, BuiltinHelpers, MingwHelpers);
        static constexpr auto MingwX86 = combine(CommonHelpers, BuiltinHelpers, MingwHelpers, MingwX86Helpers);
        static constexpr auto Msvc = combine(CommonHelpers, MsvcCommonHelpers, MsvcNonX86Helpers);
        static constexpr auto MsvcX86 = combine(CommonHelpers, MsvcCommonHelpers, MsvcX86Helpers);
        if (Target.os() == target::TargetOS::None || Target.os() == target::TargetOS::Unknown)
        {
            return Freestanding;
        }
        if (Target.os() != target::TargetOS::Windows)
        {
            return Unix;
        }
        if (Target.abiEnvironment() == "gnu")
        {
            if (Target.arch() == target::TargetArch::X86)
            {
                return MingwX86;
            }
            return Mingw;
        }
        if (Target.arch() == target::TargetArch::X86)
        {
            return MsvcX86;
        }
        return Msvc;
    }

    std::optional<TargetHelperEntry> TargetHelperTable::findHelper(const target::TargetContext& Target, std::string_view LinkerName)
    {
        for (const TargetHelperEntry& Entry : entriesForTarget(Target))
        {
            std::string Expected;
            if (Entry.LinkerDecoration == HelperLinkerDecoration::CallingConvention)
            {
                const target::CallingConvention Conv = toCallingConvention(Entry.Signature.Abi);
                const std::uint64_t StackBytes = Target.needsParamStackBytes(Conv) ? helperParamStackBytes(Target, Entry.Signature) : 0U;
                Expected = Target.decorateExternalSymbol(Entry.SymbolName, Conv, !Entry.Signature.IsData, StackBytes);
            }
            else
            {
                Expected = Target.decorateExternalSymbol(Entry.SymbolName, target::CallingConvention::DefaultC, !Entry.Signature.IsData);
            }
            if (Expected == LinkerName)
            {
                return Entry;
            }
        }
        return std::nullopt;
    }

    std::vector<std::uint8_t> TargetHelperTable::encodeHelperPhysicalContract(const target::TargetContext& Target, const TargetHelperEntry& Entry)
    {
        std::vector<std::uint8_t> Bytes;
        Bytes.push_back(0x03U);
        core::appendFramedString(Bytes, target::targetArchName(Target.arch()));
        core::appendFramedString(Bytes, target::targetOSName(Target.os()));
        core::appendFramedString(Bytes, target::byteOrderName(Target.byteOrder()));
        Bytes.push_back(static_cast<std::uint8_t>(Target.pointerWidth()));
        core::appendFramedString(Bytes, Target.abiEnvironment());
        core::appendFramedString(Bytes, compilerSupportLibraryName(Entry.ProviderLibrary));
        core::appendFramedString(Bytes, helperCategoryName(Entry.Category));
        core::appendFramedString(Bytes, describeAbi(Entry.Signature.Abi).Key);
        Bytes.push_back(Entry.Signature.IsData ? 1U : 0U);
        core::appendFramedString(Bytes, nativeScalarWireName(Entry.Signature.Result));
        const std::size_t ParamCount = Entry.Signature.paramCount();
        core::appendLeb128(Bytes, ParamCount);
        for (std::size_t I = 0; I < ParamCount; ++I)
        {
            core::appendFramedString(Bytes, nativeScalarWireName(Entry.Signature.Params[I]));
        }
        return Bytes;
    }
} // namespace ink::hir
