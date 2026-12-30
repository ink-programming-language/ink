#ifndef INK_HIR_TARGET_HELPERS_H
#define INK_HIR_TARGET_HELPERS_H

#include "ink/core/support/enum_codec.h"
#include "ink/hir/target_abi.h"
#include "ink/target/target_context.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::hir
{
    enum class CompilerSupportLibraryKind : std::uint8_t
    {
        CompilerBuiltins = 0,
        LibAtomic,
        CrtRuntime,
    };

    inline constexpr core::EnumEntry<CompilerSupportLibraryKind> CompilerSupportLibraryEntries[] = {
        {CompilerSupportLibraryKind::CompilerBuiltins, "compiler_builtins"},
        {CompilerSupportLibraryKind::LibAtomic, "libatomic"},
        {CompilerSupportLibraryKind::CrtRuntime, "crt"},
    };

    consteval auto inkEnumSpec(std::type_identity<CompilerSupportLibraryKind>, core::DefaultEnumTag) noexcept
    {
        return core::makeEnumSpec(CompilerSupportLibraryEntries, "compiler_builtins");
    }

    constexpr std::string_view compilerSupportLibraryName(CompilerSupportLibraryKind Kind) noexcept
    {
        return core::enumName(Kind);
    }

    enum class TargetHelperCategory : std::uint8_t
    {
        IntegerArith,
        SoftwareFloat,
        Atomic,
        MemoryOp,
    };

    enum class NativeScalar : std::uint8_t
    {
#define INK_NATIVE_SCALAR(Name, ...) Name,
#include "ink/hir/native_scalars.def"
#undef INK_NATIVE_SCALAR
    };

    struct NativeScalarDescriptor
    {
            std::string_view WireName;
            PhysicalType::Kind Form;
            SemTypeKind Kind;
            std::uint32_t BitWidth;
    };

    constexpr NativeScalarDescriptor describeNativeScalar(NativeScalar Scalar, std::uint32_t PointerBits) noexcept
    {
        switch (Scalar)
        {
#define INK_NATIVE_SCALAR(Name, Text, Form, Semantic, Width) \
    case NativeScalar::Name:                                 \
        return {Text, PhysicalType::Kind::Form, Semantic, Width};
#include "ink/hir/native_scalars.def"
#undef INK_NATIVE_SCALAR
        }
        return {};
    }

    inline ScalarExtension nativeExtension(const target::TargetContext& Target, AbiKind Abi, NativeScalar Scalar) noexcept
    {
        const auto Info = describeNativeScalar(Scalar, static_cast<std::uint32_t>(Target.pointerWidth()));
        return scalarExtension(Target, Abi, Info.Kind, Info.BitWidth);
    }

    struct NativeSignature
    {
            static constexpr std::size_t MaxParams = 5;
            AbiKind Abi = AbiKind::C;
            NativeScalar Result = NativeScalar::Void;
            std::array<NativeScalar, MaxParams> Params{};
            bool IsData = false;

            constexpr std::size_t paramCount() const noexcept
            {
                std::size_t Count = 0;
                while (Count != Params.size() && Params[Count] != NativeScalar::Void)
                {
                    ++Count;
                }
                return Count;
            }

            bool matches(const PhysicalFuncAbi& Physical, const target::TargetContext& Target) const noexcept;
    };

    struct RuntimeEntry
    {
            std::string_view SymbolName;
            NativeSignature Signature;
            bool NoReturn;
    };

    namespace runtime
    {
        using enum NativeScalar;
#define INK_RUNTIME_ENTRY(Id, Name, Abi, NoReturn, Result, ...) inline constexpr RuntimeEntry Id{#Name, {AbiKind::Abi, Result, {__VA_ARGS__}}, NoReturn};
#include "ink/hir/runtime_entries.def"
#undef INK_RUNTIME_ENTRY
        const RuntimeEntry* findEntry(const target::TargetContext& Target, std::string_view Decorated);
    } // namespace runtime

    enum class HelperLinkerDecoration : std::uint8_t
    {
        PlatformC = 0,
        CallingConvention,
    };

    struct TargetHelperEntry
    {
            // LLVM external symbol spelling before the target's global prefix.
            std::string_view SymbolName;
            TargetHelperCategory Category = TargetHelperCategory::IntegerArith;
            CompilerSupportLibraryKind ProviderLibrary = CompilerSupportLibraryKind::CompilerBuiltins;
            NativeSignature Signature;
            HelperLinkerDecoration LinkerDecoration = HelperLinkerDecoration::PlatformC;
            bool UsesCustomRegisterAbi = false;
    };

    inline constexpr std::string_view MsvcFloatUsedSymbol = "_fltused";

    inline constexpr TargetHelperEntry MemoryCompare{"memcmp", TargetHelperCategory::MemoryOp, CompilerSupportLibraryKind::CrtRuntime, {AbiKind::C, NativeScalar::I32, {NativeScalar::Pointer, NativeScalar::Pointer, NativeScalar::USize}}};

    // Pure target-side helper call registry without LLVM dependency.
    class TargetHelperTable final
    {
        public:
            static std::span<const TargetHelperEntry> entriesForTarget(const target::TargetContext& Target) noexcept;
            static std::string decoratedSymbolName(const target::TargetContext& Target, const TargetHelperEntry& Entry);
            static std::optional<TargetHelperEntry> findHelper(const target::TargetContext& Target, std::string_view LinkerName);
            static std::vector<std::uint8_t> encodeHelperPhysicalContract(const target::TargetContext& Target, const TargetHelperEntry& Entry);
            static bool validateHelperPhysicalContract(std::span<const std::uint8_t> Bytes) noexcept;
    };
} // namespace ink::hir

#endif
