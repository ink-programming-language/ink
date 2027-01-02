#include "ink/hir/target_helpers.h"

#include "ink/core/support/byte_io.h"
#include "ink/core/support/macro_utils.h"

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

        constexpr std::uint8_t HelperPhysicalContractVersion = 0x03U;

        constexpr TargetHelperEntry CommonHelpers[] = {
            {"memcpy", MemoryOp, CrtRuntime, {AbiKind::C, Pointer, {Pointer, Pointer, USize}}},
            {"memmove", MemoryOp, CrtRuntime, {AbiKind::C, Pointer, {Pointer, Pointer, USize}}},
            {"memset", MemoryOp, CrtRuntime, {AbiKind::C, Pointer, {Pointer, I32, USize}}},
            MemoryCompare,
        };

        constexpr TargetHelperEntry HostedMemoryHelpers[] = {
            {"strlen", MemoryOp, CrtRuntime, {AbiKind::C, USize, {Pointer}}},
            {"memchr", MemoryOp, CrtRuntime, {AbiKind::C, Pointer, {Pointer, I32, USize}}},
        };

        constexpr TargetHelperEntry UnixMemoryHelpers[] = {
            {"bcmp", MemoryOp, CrtRuntime, {AbiKind::C, I32, {Pointer, Pointer, USize}}},
            {"bzero", MemoryOp, CrtRuntime, {AbiKind::C, Void, {Pointer, USize}}},
        };

        constexpr TargetHelperEntry DarwinMemoryHelpers[] = {
            {"__bzero", MemoryOp, CrtRuntime, {AbiKind::C, Void, {Pointer, USize}}},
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
            {"__eqsf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F32, F32}}},
            {"__nesf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F32, F32}}},
            {"__ltsf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F32, F32}}},
            {"__lesf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F32, F32}}},
            {"__gtsf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F32, F32}}},
            {"__gesf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F32, F32}}},
            {"__unordsf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F32, F32}}},
            {"__eqdf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F64, F64}}},
            {"__nedf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F64, F64}}},
            {"__ltdf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F64, F64}}},
            {"__ledf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F64, F64}}},
            {"__gtdf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F64, F64}}},
            {"__gedf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F64, F64}}},
            {"__unorddf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F64, F64}}},
            {"__extendsfdf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F64, {F32}}},
            {"__truncdfsf2", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F32, {F64}}},
            {"__floatsisf", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F32, {I32}}},
            {"__floatunsisf", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F32, {U32}}},
            {"__floatsidf", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F64, {I32}}},
            {"__floatunsidf", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F64, {U32}}},
            {"__floatdisf", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F32, {I64}}},
            {"__floatundisf", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F32, {U64}}},
            {"__floatdidf", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F64, {I64}}},
            {"__floatundidf", SoftwareFloat, CompilerBuiltins, {AbiKind::C, F64, {U64}}},
            {"__fixsfsi", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F32}}},
            {"__fixunssfsi", SoftwareFloat, CompilerBuiltins, {AbiKind::C, U32, {F32}}},
            {"__fixdfsi", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I32, {F64}}},
            {"__fixunsdfsi", SoftwareFloat, CompilerBuiltins, {AbiKind::C, U32, {F64}}},
            {"__fixsfdi", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I64, {F32}}},
            {"__fixunssfdi", SoftwareFloat, CompilerBuiltins, {AbiKind::C, U64, {F32}}},
            {"__fixdfdi", SoftwareFloat, CompilerBuiltins, {AbiKind::C, I64, {F64}}},
            {"__fixunsdfdi", SoftwareFloat, CompilerBuiltins, {AbiKind::C, U64, {F64}}},
            {"__atomic_load", Atomic, LibAtomic, {AbiKind::C, Void, {USize, Pointer, Pointer, I32}}},
            {"__atomic_load_1", Atomic, LibAtomic, {AbiKind::C, U8, {Pointer, I32}}},
            {"__atomic_load_2", Atomic, LibAtomic, {AbiKind::C, U16, {Pointer, I32}}},
            {"__atomic_load_4", Atomic, LibAtomic, {AbiKind::C, U32, {Pointer, I32}}},
            {"__atomic_load_8", Atomic, LibAtomic, {AbiKind::C, U64, {Pointer, I32}}},
            {"__atomic_store", Atomic, LibAtomic, {AbiKind::C, Void, {USize, Pointer, Pointer, I32}}},
            {"__atomic_store_1", Atomic, LibAtomic, {AbiKind::C, Void, {Pointer, U8, I32}}},
            {"__atomic_store_2", Atomic, LibAtomic, {AbiKind::C, Void, {Pointer, U16, I32}}},
            {"__atomic_store_4", Atomic, LibAtomic, {AbiKind::C, Void, {Pointer, U32, I32}}},
            {"__atomic_store_8", Atomic, LibAtomic, {AbiKind::C, Void, {Pointer, U64, I32}}},
            {"__atomic_exchange", Atomic, LibAtomic, {AbiKind::C, Void, {USize, Pointer, Pointer, Pointer, I32}}},
            {"__atomic_exchange_1", Atomic, LibAtomic, {AbiKind::C, U8, {Pointer, U8, I32}}},
            {"__atomic_exchange_2", Atomic, LibAtomic, {AbiKind::C, U16, {Pointer, U16, I32}}},
            {"__atomic_exchange_4", Atomic, LibAtomic, {AbiKind::C, U32, {Pointer, U32, I32}}},
            {"__atomic_exchange_8", Atomic, LibAtomic, {AbiKind::C, U64, {Pointer, U64, I32}}},
            {"__atomic_compare_exchange", Atomic, LibAtomic, {AbiKind::C, Bool, {USize, Pointer, Pointer, Pointer, I32, I32}}},
            {"__atomic_compare_exchange_1", Atomic, LibAtomic, {AbiKind::C, Bool, {Pointer, Pointer, U8, I32, I32}}},
            {"__atomic_compare_exchange_2", Atomic, LibAtomic, {AbiKind::C, Bool, {Pointer, Pointer, U16, I32, I32}}},
            {"__atomic_compare_exchange_4", Atomic, LibAtomic, {AbiKind::C, Bool, {Pointer, Pointer, U32, I32, I32}}},
            {"__atomic_compare_exchange_8", Atomic, LibAtomic, {AbiKind::C, Bool, {Pointer, Pointer, U64, I32, I32}}},
            {"__atomic_fetch_add_1", Atomic, LibAtomic, {AbiKind::C, U8, {Pointer, U8, I32}}},
            {"__atomic_fetch_add_2", Atomic, LibAtomic, {AbiKind::C, U16, {Pointer, U16, I32}}},
            {"__atomic_fetch_add_4", Atomic, LibAtomic, {AbiKind::C, U32, {Pointer, U32, I32}}},
            {"__atomic_fetch_add_8", Atomic, LibAtomic, {AbiKind::C, U64, {Pointer, U64, I32}}},
            {"__atomic_fetch_sub_1", Atomic, LibAtomic, {AbiKind::C, U8, {Pointer, U8, I32}}},
            {"__atomic_fetch_sub_2", Atomic, LibAtomic, {AbiKind::C, U16, {Pointer, U16, I32}}},
            {"__atomic_fetch_sub_4", Atomic, LibAtomic, {AbiKind::C, U32, {Pointer, U32, I32}}},
            {"__atomic_fetch_sub_8", Atomic, LibAtomic, {AbiKind::C, U64, {Pointer, U64, I32}}},
            {"__atomic_fetch_and_1", Atomic, LibAtomic, {AbiKind::C, U8, {Pointer, U8, I32}}},
            {"__atomic_fetch_and_2", Atomic, LibAtomic, {AbiKind::C, U16, {Pointer, U16, I32}}},
            {"__atomic_fetch_and_4", Atomic, LibAtomic, {AbiKind::C, U32, {Pointer, U32, I32}}},
            {"__atomic_fetch_and_8", Atomic, LibAtomic, {AbiKind::C, U64, {Pointer, U64, I32}}},
            {"__atomic_fetch_or_1", Atomic, LibAtomic, {AbiKind::C, U8, {Pointer, U8, I32}}},
            {"__atomic_fetch_or_2", Atomic, LibAtomic, {AbiKind::C, U16, {Pointer, U16, I32}}},
            {"__atomic_fetch_or_4", Atomic, LibAtomic, {AbiKind::C, U32, {Pointer, U32, I32}}},
            {"__atomic_fetch_or_8", Atomic, LibAtomic, {AbiKind::C, U64, {Pointer, U64, I32}}},
            {"__atomic_fetch_xor_1", Atomic, LibAtomic, {AbiKind::C, U8, {Pointer, U8, I32}}},
            {"__atomic_fetch_xor_2", Atomic, LibAtomic, {AbiKind::C, U16, {Pointer, U16, I32}}},
            {"__atomic_fetch_xor_4", Atomic, LibAtomic, {AbiKind::C, U32, {Pointer, U32, I32}}},
            {"__atomic_fetch_xor_8", Atomic, LibAtomic, {AbiKind::C, U64, {Pointer, U64, I32}}},
        };

        constexpr TargetHelperEntry MsvcCommonHelpers[] = {
            {MsvcFloatUsedSymbol, SoftwareFloat, CrtRuntime, {AbiKind::C, I32, {}, true}},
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

        bool matchesScalar(NativeScalar Scalar, const PhysicalType& Type, ScalarExtension Actual, AbiKind Abi, const target::TargetContext& Target)
        {
            const auto Info = describeNativeScalar(Scalar, static_cast<std::uint32_t>(Target.pointerWidth()));
            INK_RETURN_IF(Info.WireName.empty() || Type.Form != Info.Form, false);
            const auto Expected = scalarExtension(Target, Abi, Info.Kind, Info.BitWidth);
            INK_RETURN_IF(Expected.SignExt != Actual.SignExt || Expected.ZeroExt != Actual.ZeroExt, false);
            return Info.Form == PhysicalType::Kind::Void || Info.Form == PhysicalType::Kind::Pointer || Type.BitWidth == Info.BitWidth;
        }

        std::uint64_t helperParamStackBytes(const target::TargetContext& Target, const NativeSignature& Sig) noexcept
        {
            const std::uint64_t SlotWidth = static_cast<std::uint64_t>(Target.pointerByteWidth());
            INK_RETURN_IF(SlotWidth == 0U, 0U);
            std::uint64_t Total = 0U;
            const std::size_t Count = Sig.paramCount();
            for (std::size_t I = 0U; I < Count; ++I)
            {
                const auto Info = describeNativeScalar(Sig.Params[I], static_cast<std::uint32_t>(Target.pointerWidth()));
                const auto Size = target::bytesForBits(Info.BitWidth);
                Total += ((Size + SlotWidth - 1U) / SlotWidth) * SlotWidth;
            }
            return Total;
        }
    } // namespace

    bool NativeSignature::matches(const PhysicalFuncAbi& Physical, const target::TargetContext& Target) const noexcept
    {
        INK_RETURN_IF(IsData || Physical.IsCVariadic || (Abi != Physical.CallingConv && !(Abi == AbiKind::C && Physical.CallingConv == AbiKind::CDecl)) || Physical.Params.size() != paramCount() || Physical.ReturnRole == LoweredReturnRole::IndirectSret || !matchesScalar(Result, Physical.ReturnType, Physical.ReturnAttrs, Abi, Target), false);
        for (std::size_t I = 0; I < Physical.Params.size(); ++I)
        {
            INK_RETURN_IF(Physical.Params[I].Role != LoweredParamRole::DirectScalarOrPtr || !matchesScalar(Params[I], Physical.Params[I].Type, {Physical.Params[I].SignExt, Physical.Params[I].ZeroExt}, Abi, Target), false);
        }
        return true;
    }

    namespace
    {
        consteval bool validRuntimeEntries(std::span<const RuntimeEntry* const> Entries)
        {
            // NativeSignature zero-fills every unused parameter slot.
            static_assert(NativeScalar{} == NativeScalar::Void);
            for (std::size_t I = 0U; I < Entries.size(); ++I)
            {
                const auto& Entry = *Entries[I];
                INK_RETURN_IF(Entry.SymbolName.empty(), false);
                for (const auto* Prev : Entries.first(I))
                {
                    INK_RETURN_IF(Entry.SymbolName == Prev->SymbolName, false);
                }
                for (std::size_t P = Entry.Signature.paramCount(); P < Entry.Signature.Params.size(); ++P)
                {
                    INK_RETURN_IF(Entry.Signature.Params[P] != NativeScalar::Void, false);
                }
            }
            return !Entries.empty();
        }

        constexpr RuntimeEntry DuplicateTrap{runtime::Trap.SymbolName, {}, false};
        constexpr RuntimeEntry BrokenParams{"broken", {AbiKind::C, NativeScalar::Void, {NativeScalar::Pointer, NativeScalar::Void, NativeScalar::U8}}, false};
        static_assert(!validRuntimeEntries(std::array{&runtime::Trap, &DuplicateTrap}));
        static_assert(!validRuntimeEntries(std::array{&BrokenParams}));
    } // namespace

    const RuntimeEntry* runtime::findEntry(const target::TargetContext& Target, std::string_view Decorated)
    {
        static constexpr const RuntimeEntry* Entries[] = {
#define INK_RUNTIME_ENTRY(Id, ...) &Id,
#include "ink/hir/runtime_entries.def"
#undef INK_RUNTIME_ENTRY
        };
        static_assert(validRuntimeEntries(Entries));
        for (const auto* Entry : Entries)
        {
            INK_RETURN_IF(Target.decorateExternalSymbol(Entry->SymbolName, toCallingConvention(Entry->Signature.Abi), true) == Decorated, Entry);
        }
        return nullptr;
    }

    std::span<const TargetHelperEntry> TargetHelperTable::entriesForTarget(const target::TargetContext& Target) noexcept
    {
        static constexpr auto Freestanding = combine(CommonHelpers, BuiltinHelpers);
        static constexpr auto Unix = combine(CommonHelpers, HostedMemoryHelpers, UnixMemoryHelpers, BuiltinHelpers);
        static constexpr auto DarwinX86 = combine(CommonHelpers, HostedMemoryHelpers, UnixMemoryHelpers, DarwinMemoryHelpers, BuiltinHelpers);
        static constexpr auto Mingw = combine(CommonHelpers, HostedMemoryHelpers, BuiltinHelpers, MingwHelpers);
        static constexpr auto MingwX86 = combine(CommonHelpers, HostedMemoryHelpers, BuiltinHelpers, MingwHelpers, MingwX86Helpers);
        static constexpr auto Msvc = combine(CommonHelpers, HostedMemoryHelpers, MsvcCommonHelpers, MsvcNonX86Helpers);
        static constexpr auto MsvcX86 = combine(CommonHelpers, HostedMemoryHelpers, MsvcCommonHelpers, MsvcX86Helpers);
        INK_RETURN_IF(Target.os() == target::TargetOS::None || Target.os() == target::TargetOS::Unknown, Freestanding);
        INK_RETURN_IF(Target.os() == target::TargetOS::MacOS && (Target.arch() == target::TargetArch::X86 || Target.arch() == target::TargetArch::X86_64), DarwinX86);
        INK_RETURN_IF(Target.os() != target::TargetOS::Windows, Unix);
        if (Target.abiEnvironment() == target::GnuAbiEnvironment)
        {
            INK_RETURN_IF(Target.arch() == target::TargetArch::X86, MingwX86);
            return Mingw;
        }
        INK_RETURN_IF(Target.arch() == target::TargetArch::X86, MsvcX86);
        return Msvc;
    }

    std::string TargetHelperTable::decoratedSymbolName(const target::TargetContext& Target, const TargetHelperEntry& Entry)
    {
        if (Entry.LinkerDecoration == HelperLinkerDecoration::CallingConvention)
        {
            const target::CallingConvention Conv = toCallingConvention(Entry.Signature.Abi);
            const std::uint64_t StackBytes = Target.needsParamStackBytes(Conv) ? helperParamStackBytes(Target, Entry.Signature) : 0U;
            return Target.decorateExternalSymbol(Entry.SymbolName, Conv, !Entry.Signature.IsData, StackBytes);
        }
        return Target.decorateExternalSymbol(Entry.SymbolName, target::CallingConvention::DefaultC, !Entry.Signature.IsData);
    }

    std::optional<TargetHelperEntry> TargetHelperTable::findHelper(const target::TargetContext& Target, std::string_view LinkerName)
    {
        for (const TargetHelperEntry& Entry : entriesForTarget(Target))
        {
            INK_RETURN_IF(decoratedSymbolName(Target, Entry) == LinkerName, Entry);
        }
        return std::nullopt;
    }

    std::vector<std::uint8_t> TargetHelperTable::encodeHelperPhysicalContract(const target::TargetContext& Target, const TargetHelperEntry& Entry)
    {
        std::vector<std::uint8_t> Bytes;
        Bytes.push_back(HelperPhysicalContractVersion);
        core::appendFramedString(Bytes, target::targetArchName(Target.arch()));
        core::appendFramedString(Bytes, target::targetOSName(Target.os()));
        core::appendFramedString(Bytes, target::byteOrderName(Target.byteOrder()));
        Bytes.push_back(static_cast<std::uint8_t>(Target.pointerWidth()));
        core::appendFramedString(Bytes, Target.abiEnvironment());
        core::appendFramedString(Bytes, compilerSupportLibraryName(Entry.ProviderLibrary));
        core::appendFramedString(Bytes, helperCategoryName(Entry.Category));
        core::appendFramedString(Bytes, describeAbi(Entry.Signature.Abi).Key);
        Bytes.push_back(Entry.Signature.IsData ? 1U : 0U);
        const auto AppendScalar = [&](NativeScalar Scalar)
        {
            const auto Info = describeNativeScalar(Scalar, static_cast<std::uint32_t>(Target.pointerWidth()));
            core::appendFramedString(Bytes, Info.WireName.empty() ? "void" : Info.WireName);
        };
        AppendScalar(Entry.Signature.Result);
        const std::size_t ParamCount = Entry.Signature.paramCount();
        core::appendLeb128(Bytes, ParamCount);
        for (std::size_t I = 0; I < ParamCount; ++I)
        {
            AppendScalar(Entry.Signature.Params[I]);
        }
        return Bytes;
    }

    bool TargetHelperTable::validateHelperPhysicalContract(std::span<const std::uint8_t> Bytes) noexcept
    {
        INK_RETURN_IF(Bytes.empty() || Bytes[0] != HelperPhysicalContractVersion, false);
        core::ByteReader In(Bytes);
        const auto ReadNonEmptyString = [&]() noexcept -> bool
        {
            const auto Slice = In.readFramedBytes();
            return Slice.has_value() && !Slice->empty();
        };
        const auto Ver = In.readByte();
        INK_RETURN_IF(!Ver || *Ver != HelperPhysicalContractVersion, false);
        INK_RETURN_IF(!ReadNonEmptyString() || !ReadNonEmptyString() || !ReadNonEmptyString(), false);
        const auto PtrWidth = In.readByte();
        INK_RETURN_IF(!PtrWidth || (*PtrWidth != 32U && *PtrWidth != 64U), false);
        INK_RETURN_IF(!In.readFramedBytes().has_value(), false); // AbiEnv may be empty
        INK_RETURN_IF(!ReadNonEmptyString() || !ReadNonEmptyString() || !ReadNonEmptyString(), false);
        const auto IsData = In.readByte();
        INK_RETURN_IF(!IsData || *IsData > 1U, false);
        INK_RETURN_IF(!ReadNonEmptyString(), false);
        const auto ParamCount = In.readLeb128();
        INK_RETURN_IF(!ParamCount || *ParamCount > 64ULL, false);
        for (std::uint64_t I = 0ULL; I < *ParamCount; ++I)
        {
            INK_RETURN_IF(!ReadNonEmptyString(), false);
        }
        return In.atEnd();
    }
} // namespace ink::hir
