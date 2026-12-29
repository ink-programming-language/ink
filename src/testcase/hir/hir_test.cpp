#include "../expected_assertions.h"
#include "ink/core/name/name_pool.h"
#include "ink/hir/aggregate_mapping.h"
#include "ink/hir/hir_arena.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/hir/layout.h"
#include "ink/hir/target_abi.h"
#include "ink/hir/target_helpers.h"
#include "ink/hir/types.h"
#include "ink/target/target_context.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <string_view>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

namespace ink::hir
{
    namespace
    {
        std::expected<target::TargetContext, target::TargetValidationError> makeTarget(target::TargetArch Arch, target::TargetOS OS, std::string AbiEnv = "")
        {
            target::TargetContextMetadata Metadata;
            Metadata.AbiEnvironment = std::move(AbiEnv);
            return target::TargetContext::tryCreate(Arch, OS, target::ByteOrder::LittleEndian, true, std::move(Metadata));
        }
    } // namespace

    // The Ink ABI uses memory-order byte positions on either endianness. A
    // cross-word field must not consume the padding between the two fields.
    TEST(HirTargetAbiTest, RejectsCorruptedAggregateByteRanges)
    {
        for (const auto Order : target::allByteOrders())
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto Target, target::TargetContext::tryCreate(target::TargetArch::AArch64, target::TargetOS::Linux, Order));
            HirArena Arena;
            TypeTable Types(Arena, Target);
            LayoutTable Layouts(Arena, Types);
            const auto Type = Types.internNominal({0U, 1U}, TypeFlags::HasTrivialDrop);
            const FieldLayout Fields[] = {
                {.FieldType = Types.builtinInt(8U, Signedness::Unsigned), .ByteOffset = 0U, .ByteSize = 1U, .EffectiveAlign = 1U},
                {.FieldType = Types.builtinFloat(64U), .ByteOffset = 2U, .ByteSize = 8U, .EffectiveAlign = 1U},
            };
            Layouts.storeLayout(Type, {.Type = Type, .ByteSize = 10U, .ByteAlign = 1U, .Fields = Fields});
            const TargetAbiClassifier Classifier(Types, Layouts);
            const auto Output = Classifier.classifyFunctionSignature({.ReturnType = Type}, false);
            ASSERT_TRUE(Output);
            const auto& Components = Output->ReturnType.Elements;
            ASSERT_EQ(Components.size(), 2U);
            EXPECT_EQ(Components[0].ObjectBytes, (std::vector<PhysicalByteRange>{{0U, 0U, 1U}, {2U, 2U, 6U}}));
            EXPECT_EQ(Components[1].ObjectBytes, (std::vector<PhysicalByteRange>{{8U, 0U, 2U}}));
            EXPECT_TRUE(verifyAggregateMapping(Types, Layouts, Type, AbiKind::Ink, Components));
            const PhysicalByteRange Invalid[] = {
                {2U, 1U, 6U},
                {1U, 1U, 7U},
                {2U, 2U, 5U},
                {2U, 2U, std::numeric_limits<std::uint64_t>::max()},
                {std::numeric_limits<std::uint64_t>::max(), 2U, 6U},
            };
            for (const auto& Replacement : Invalid)
            {
                auto Modified = Components;
                Modified[0].ObjectBytes.back() = Replacement;
                EXPECT_FALSE(verifyAggregateMapping(Types, Layouts, Type, AbiKind::Ink, Modified));
            }
        }
    }

    // Keep printed spellings, unknown-kind fallbacks and runtime trap codes independent of the HIR definition table.
    TEST(HirExprTest, PreservesSpellingsAndTrapCodes)
    {
        EXPECT_EQ(unaryOpName(HirUnaryOpKind::Negate), "-");
        EXPECT_EQ(binaryOpName(HirBinaryOpKind::Shr), ">>");
        EXPECT_EQ(intrinsicKindName(HirIntrinsicKind::MutSliceFromRawParts), "mut_slice_from_raw_parts");
        EXPECT_EQ(castKindName(HirCastKind::MakeInterfaceFatPtr), "make_iface_ptr");
        EXPECT_EQ(trapKindName(HirTrapKind::NegativeShift), "negative_shift");
        EXPECT_EQ(static_cast<std::uint32_t>(HirTrapKind::DivideByZero), 1U);
        EXPECT_EQ(static_cast<std::uint32_t>(HirTrapKind::CheckCastFailed), 7U);
        EXPECT_EQ(static_cast<std::uint32_t>(HirTrapKind::NegativeShift), 12U);

        EXPECT_EQ(unaryOpName(static_cast<HirUnaryOpKind>(0xFFU)), "?");
        EXPECT_EQ(binaryOpName(static_cast<HirBinaryOpKind>(0xFFU)), "?");
        EXPECT_EQ(intrinsicKindName(static_cast<HirIntrinsicKind>(0xFFU)), "unknown_intrinsic");
        EXPECT_EQ(castKindName(static_cast<HirCastKind>(0xFFU)), "cast");
        EXPECT_EQ(trapKindName(static_cast<HirTrapKind>(0xFFU)), "unknown_trap");
    }

    // Verify independent golden expectations for visible builtin scalar types, pointer-width isize/usize bit widths, ABI keys, and operator mapping.
    TEST(HirTypeTableTest, BuiltinAndAbiDescriptors)
    {
        struct GoldenBuiltin
        {
                std::string_view Name;
                SemTypeKind Kind;
                std::uint16_t ExpectedBits32;
                std::uint16_t ExpectedBits64;
        };

        constexpr GoldenBuiltin ExpectedVisible[] = {
            {"void", SemTypeKind::Void, 0U, 0U},
            {"bool", SemTypeKind::Bool, 1U, 1U},
            {"char", SemTypeKind::Char, 32U, 32U},
            {"i8", SemTypeKind::Int, 8U, 8U},
            {"i16", SemTypeKind::Int, 16U, 16U},
            {"i32", SemTypeKind::Int, 32U, 32U},
            {"i64", SemTypeKind::Int, 64U, 64U},
            {"u8", SemTypeKind::UInt, 8U, 8U},
            {"u16", SemTypeKind::UInt, 16U, 16U},
            {"u32", SemTypeKind::UInt, 32U, 32U},
            {"u64", SemTypeKind::UInt, 64U, 64U},
            {"isize", SemTypeKind::ISize, 32U, 64U},
            {"usize", SemTypeKind::USize, 32U, 64U},
            {"f32", SemTypeKind::Float32, 32U, 32U},
            {"f64", SemTypeKind::Float64, 64U, 64U},
            {"string", SemTypeKind::String, 0U, 0U},
            {"type", SemTypeKind::MetaType, 0U, 0U},
        };

        for (const auto Arch : {target::TargetArch::X86, target::TargetArch::X86_64})
        {
            HirArena Arena;
            INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(Arch, target::TargetOS::Windows, "msvc"));
            TypeTable Types(Arena, Target);
            const bool Is64 = Arch == target::TargetArch::X86_64;
            for (const auto& Golden : ExpectedVisible)
            {
                const auto Id = Types.lookupBuiltin(Golden.Name);
                ASSERT_TRUE(Id.valid()) << Golden.Name;
                const auto& Type = Types.get(Id);
                EXPECT_EQ(Type.Kind, Golden.Kind) << Golden.Name;
                EXPECT_EQ(Type.BitWidth, Is64 ? Golden.ExpectedBits64 : Golden.ExpectedBits32) << Golden.Name;
                EXPECT_EQ(TypeTable::builtinName(Type), Golden.Name);
            }
            EXPECT_EQ(integerBitWidth(Types.get(Types.builtinSizeInt(Signedness::Signed)), Target), Is64 ? 64U : 32U);
            EXPECT_EQ(integerBitWidth(Types.get(Types.builtinSizeInt(Signedness::Unsigned)), Target), Is64 ? 64U : 32U);
            EXPECT_FALSE(Types.lookupBuiltin("<error>").valid());
            EXPECT_FALSE(Types.lookupBuiltin("comptime_int").valid());
            EXPECT_EQ(parseAbi("C"), AbiKind::C);
            EXPECT_EQ(parseAbi("cdecl"), AbiKind::CDecl);
            EXPECT_EQ(parseAbi("stdcall"), AbiKind::StdCall);
            EXPECT_EQ(parseAbi("fastcall"), AbiKind::FastCall);
            EXPECT_EQ(parseAbi("vectorcall"), AbiKind::VectorCall);
            EXPECT_FALSE(parseAbi("Ink").has_value());
            EXPECT_FALSE(parseAbi("no_such_abi").has_value());
        }
    }

    // Numeric and code slot lookups keep the registered IDs and reject unsupported numeric widths.
    TEST(HirTypeTableTest, BuiltinIndicesMatchRegistrationOrder)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        for (std::uint32_t Index = 0; Index < std::size(BuiltinTypes); ++Index)
        {
            const auto& Entry = BuiltinTypes[Index];
            const auto Builtin = static_cast<BuiltinType>(Index);
            EXPECT_EQ(TypeTable::builtin(Builtin), TypeId{Index});
            EXPECT_EQ(&describeBuiltin(Builtin), &Entry);
            if (Entry.Kind == SemTypeKind::Int || Entry.Kind == SemTypeKind::UInt)
            {
                const auto Sign = Entry.Kind == SemTypeKind::Int ? Signedness::Signed : Signedness::Unsigned;
                EXPECT_EQ(Types.builtinInt(Entry.FixedWidth, Sign), TypeId{Index});
            }
            else if (Entry.Kind == SemTypeKind::Float32 || Entry.Kind == SemTypeKind::Float64)
            {
                EXPECT_EQ(Types.builtinFloat(Entry.FixedWidth), TypeId{Index});
            }
        }
        const auto Invalid = static_cast<BuiltinType>(std::size(BuiltinTypes));
        EXPECT_EQ(TypeTable::builtin(Invalid), Types.builtinError());
        EXPECT_EQ(describeBuiltin(Invalid).Kind, SemTypeKind::Error);
        EXPECT_EQ(Types.builtinInt(0U, Signedness::Signed), Types.builtinError());
        EXPECT_EQ(Types.builtinInt(24U, Signedness::Unsigned), Types.builtinError());
        EXPECT_EQ(Types.builtinFloat(16U), Types.builtinError());
        for (std::uint32_t Index = 0; Index < frontend::ast::CodeSlotKindCount; ++Index)
        {
            const auto Slot = static_cast<frontend::ast::CodeSlotKind>(Index);
            const auto Id = Types.builtinCodeFragment(Slot);
            EXPECT_EQ(Id.Index, std::size(BuiltinTypes) + Index);
            EXPECT_EQ(Types.get(Id).Kind, SemTypeKind::CodeFragment);
            EXPECT_EQ(Types.get(Id).CodeKind, Slot);
        }
    }

    // A type ID can be well formed before the table contains an entry at its index.
    TEST(HirTypeTableTest, ContainsTracksRegisteredTypeIds)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        EXPECT_TRUE(Types.contains(Types.builtinError()));
        EXPECT_FALSE(Types.contains(TypeId{}));

        const TypeId Next{Types.typeCount()};
        EXPECT_FALSE(Types.contains(Next));
        EXPECT_EQ(Types.internPointer(Types.builtinBool(), Qualifier::Mut), Next);
        EXPECT_TRUE(Types.contains(Next));
    }

    struct TypeTableTestAccess
    {
            static TypeTable withCollisions(HirArena& Arena, const target::TargetContext& Target)
            {
                const auto ConstantHash = [](const SemType&) noexcept -> std::size_t
                {
                    return 0U;
                };
                return TypeTable(Arena, Target, ConstantHash);
            }
    };

    // Verify TypeTable interning deduplicates identical types and handles forced hash bucket collisions accurately.
    TEST(HirTypeTableTest, InterningAndHashCollisionResolution)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        auto Types = TypeTableTestAccess::withCollisions(Arena, Target);
        static_assert(std::is_constructible_v<TypeTable, HirArena&, const target::TargetContext&>);
        static_assert(!std::is_constructible_v<TypeTable, HirArena&, target::TargetContext&&>);

        const TypeId I32 = Types.builtinInt(32U, Signedness::Signed);
        const TypeId U32 = Types.builtinInt(32U, Signedness::Unsigned);
        const TypeId PtrI32 = Types.internPointer(I32, Qualifier::Mut);
        const TypeId PtrI32Again = Types.internPointer(I32, Qualifier::Mut);
        const TypeId ConstPtrI32 = Types.internPointer(I32, Qualifier::Const);
        const TypeId PtrU32 = Types.internPointer(U32, Qualifier::Mut);
        const TypeId RefI32 = Types.internReference(I32, Qualifier::Mut);
        const TypeId ConstRefI32 = Types.internReference(I32, Qualifier::Const);
        const TypeId SliceI32 = Types.internSlice(I32, Qualifier::Const);
        const TypeId MutSliceI32 = Types.internSlice(I32, Qualifier::Mut);

        EXPECT_EQ(PtrI32, PtrI32Again);
        EXPECT_NE(PtrI32, ConstPtrI32);
        EXPECT_NE(PtrI32, PtrU32);
        EXPECT_NE(RefI32, ConstRefI32);
        EXPECT_NE(SliceI32, MutSliceI32);
        EXPECT_TRUE(Types.get(SliceI32).IsConstQual);
        EXPECT_FALSE(Types.get(MutSliceI32).IsConstQual);

        std::array<TypeId, 2> TupleElems = {I32, PtrI32};
        const TypeId TupleA = Types.internTuple(TupleElems);
        TupleElems[0] = U32;
        const TypeId TupleB = Types.internTuple(TupleElems);
        EXPECT_NE(TupleA, TupleB);
        EXPECT_EQ(Types.get(TupleA).TupleElements[0], I32);

        std::array<SemFuncParam, 2> Params = {SemFuncParam{I32}, SemFuncParam{I32}};
        SemFuncSig InkSig;
        InkSig.Abi = AbiKind::Ink;
        InkSig.Spelling = frontend::ast::FuncTypeSpelling::Func;
        InkSig.Params = Params;
        InkSig.ReturnType = I32;
        const TypeId FnInk = Types.internFunc(InkSig);

        SemFuncSig CSig = InkSig;
        CSig.Abi = AbiKind::C;
        const TypeId FnC = Types.internFunc(CSig);
        EXPECT_NE(FnInk, FnC);
        EXPECT_EQ(FnInk, Types.internFunc(InkSig));
        EXPECT_FALSE(hasTypeFlag(Types.get(FnInk).Flags, TypeFlags::IsUnmanaged));
        EXPECT_TRUE(hasTypeFlag(Types.get(FnC).Flags, TypeFlags::IsUnmanaged));

        std::array<FieldMeta, 1> Captures{};
        Captures[0].FieldType = I32;
        const TypeId Closure = Types.internClosure(DefId{42U, 7U}, nullptr, Captures, InkSig, false);
        Params[0].Type = U32;
        Captures[0].FieldType = U32;
        EXPECT_NE(FnInk, Types.internFunc(InkSig));
        EXPECT_EQ(Types.get(FnInk).FuncSig->Params[0].Type, I32);
        EXPECT_EQ(Types.get(Closure).FuncSig->Params[0].Type, I32);
        EXPECT_EQ(Types.get(Closure).ClosureCaptures[0].FieldType, I32);
        EXPECT_EQ(Types.internClosure(DefId{42U, 7U}, nullptr, Captures, InkSig, false), Closure);
    }

    // Forced collisions must still distinguish each identity field and the full ordered parameter sequence.
    TEST(HirTypeTableTest, FunctionIdentityAndSignatureDependencies)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Linux, "gnu"));
        auto Types = TypeTableTestAccess::withCollisions(Arena, Target);
        const auto Receiver = Types.internNominal({3U, 1U}, TypeFlags::None);
        const auto Return = Types.internNominal({3U, 2U}, TypeFlags::None);
        const auto Param = Types.internNominal({3U, 3U}, TypeFlags::None);
        const auto Bool = Types.builtinBool();
        const std::array Params = {SemFuncParam{Param}, SemFuncParam{Bool}};
        const SemFuncSig Base{.ReceiverType = Receiver, .Params = Params, .ReturnType = Return};
        TypeId Function;
        {
            auto Temporary = Params;
            auto Copy = Base;
            Copy.Params = Temporary;
            Function = Types.internFunc(Copy);
        }
        EXPECT_EQ(Types.internFunc(Base), Function);
        const auto Closure = Types.internClosure({3U, 4U}, nullptr, {}, Base, false);
        auto Changed = Base;
        Changed.Abi = AbiKind::C;
        EXPECT_NE(Types.internFunc(Changed), Function);
        Changed = Base;
        Changed.Spelling = frontend::ast::FuncTypeSpelling::FuncPtr;
        EXPECT_NE(Types.internFunc(Changed), Function);
        Changed = Base;
        Changed.IsCVariadic = true;
        EXPECT_NE(Types.internFunc(Changed), Function);
        Changed = Base;
        Changed.ReceiverType = {};
        EXPECT_NE(Types.internFunc(Changed), Function);
        Changed = Base;
        Changed.ReturnType = Bool;
        EXPECT_NE(Types.internFunc(Changed), Function);
        Changed = Base;
        const std::array Reversed = {Params[1], Params[0]};
        Changed.Params = Reversed;
        EXPECT_NE(Types.internFunc(Changed), Function);
        Changed.Params = {};
        EXPECT_NE(Types.internFunc(Changed), Function);
        for (const auto Type : {Receiver, Return, Param})
        {
            const auto Direct = Types.directDependentTypes(Type);
            EXPECT_TRUE(std::ranges::contains(Direct, Function));
            EXPECT_TRUE(std::ranges::contains(Direct, Closure));
            Types.updateNominalFlags(Type, TypeFlags::IsComptimeOnly);
            EXPECT_TRUE(hasTypeFlag(Types.get(Function).Flags, TypeFlags::IsComptimeOnly));
            EXPECT_TRUE(hasTypeFlag(Types.get(Closure).Flags, TypeFlags::IsComptimeOnly));
            Types.updateNominalFlags(Type, TypeFlags::None);
            EXPECT_FALSE(hasTypeFlag(Types.get(Function).Flags, TypeFlags::IsComptimeOnly));
            EXPECT_FALSE(hasTypeFlag(Types.get(Closure).Flags, TypeFlags::IsComptimeOnly));
        }
    }

    // A structural chain reaches both arms of a diamond, one nominal field and another array exactly once.
    TEST(HirLayoutTableTest, MixedCascadeUsesDirectEdgesAndDeduplicatesDiamonds)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Linux, "gnu"));
        TypeTable Types(Arena, Target);
        LayoutTable Layouts(Arena, Types);
        const auto Root = Types.internNominal({8U, 1U}, TypeFlags::None);
        auto Last = Root;
        constexpr std::size_t Depth = 4096U;
        for (std::size_t Index = 0U; Index < Depth; ++Index)
        {
            const auto Next = Types.internArray(Last, 1U);
            const auto Direct = Types.directDependentTypes(Last);
            ASSERT_EQ(Direct.size(), 1U);
            ASSERT_EQ(Direct.front(), Next);
            Last = Next;
        }
        const auto Left = Types.internArray(Last, 2U);
        const auto Right = Types.internArray(Last, 3U);
        const std::array Arms = {Left, Right};
        const auto Diamond = Types.internTuple(Arms);
        const auto Owner = Types.internNominal({8U, 2U}, TypeFlags::None);
        const std::array Fields = {FieldMeta{.FieldType = Diamond}};
        Layouts.storeNominalInfo(Owner, NominalTypeInfo{.Fields = Fields});
        const auto Tail = Types.internArray(Owner, 2U);
        const auto Pointer = Types.internPointer(Last, Qualifier::Const);
        const auto Ref = Types.internReference(Last, Qualifier::Const);
        const auto Unrelated = Types.builtinBool();
        for (const auto Type : {Root, Last, Left, Right, Diamond, Owner, Tail, Pointer, Ref, Unrelated})
        {
            Layouts.storeLayout(Type, TypeLayout{.ByteSize = 4U});
        }
        const auto Structural = Types.collectDependentTypes(Root);
        EXPECT_TRUE(std::ranges::contains(Structural, Pointer));
        EXPECT_FALSE(std::ranges::contains(Structural, Owner));
        const auto Affected = Layouts.invalidateLayout(Root);
        ASSERT_EQ(Affected.size(), Depth + 6U);
        EXPECT_EQ(Affected.front(), Root);
        EXPECT_EQ(Affected.back(), Tail);
        EXPECT_EQ(std::ranges::count(Affected, Diamond), 1);
        for (const auto Type : {Root, Last, Left, Right, Diamond, Owner, Tail})
        {
            EXPECT_EQ(Layouts.findLayout(Type), nullptr);
        }
        for (const auto Type : {Pointer, Ref, Unrelated})
        {
            EXPECT_NE(Layouts.findLayout(Type), nullptr);
        }
        EXPECT_NE(Layouts.findNominalInfo(Owner), nullptr);
    }

    // A path from an enclosing type through a reference back to itself terminates without erasing the handle layout.
    TEST(HirLayoutTableTest, MixedReferenceCyclePreservesHandleLayout)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Linux, "gnu"));
        TypeTable Types(Arena, Target);
        LayoutTable Layouts(Arena, Types);
        const auto Owner = Types.internNominal({5U, 1U}, TypeFlags::None);
        const auto Ref = Types.internReference(Owner, Qualifier::Const);
        const std::array Fields = {FieldMeta{.FieldType = Ref, .IsRef = true}};
        Layouts.storeNominalInfo(Owner, NominalTypeInfo{.Fields = Fields});
        Layouts.storeLayout(Ref, TypeLayout{.ByteSize = 8U});
        Layouts.storeLayout(Owner, TypeLayout{.ByteSize = 8U});
        const auto Affected = Layouts.invalidateTypeAndDependents(Owner);
        ASSERT_EQ(Affected.size(), 1U);
        EXPECT_EQ(Affected.front(), Owner);
        EXPECT_EQ(Layouts.findLayout(Owner), nullptr);
        EXPECT_EQ(Layouts.findNominalInfo(Owner), nullptr);
        EXPECT_NE(Layouts.findLayout(Ref), nullptr);
    }

    // Verify nominal flag updates propagate transitively to dependent compound types without clobbering IsFfiSafe, and closure ref captures remain unmanaged/trivially-droppable.
    TEST(HirTypeTableTest, NominalFlagPropagationPreservesFfiSafeAndClosureRefSemantics)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Linux, "gnu"));
        TypeTable Types(Arena, Target);

        const TypeId Nominal = Types.internNominal(DefId{1U, 10U}, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        const TypeId Arr = Types.internArray(Nominal, 4U);
        const TypeId Ptr = Types.internPointer(Nominal, Qualifier::Mut);
        const std::array<TypeId, 1> TupleArgs = {Arr};
        const TypeId Tup = Types.internTuple(TupleArgs);

        EXPECT_TRUE(hasTypeFlag(Types.get(Arr).Flags, TypeFlags::IsUnmanaged));
        EXPECT_FALSE(hasTypeFlag(Types.get(Ptr).Flags, TypeFlags::IsComptimeOnly));
        EXPECT_TRUE(Types.requiresTargetLayout(Arr));

        Types.setFfiSafeFlag(Nominal, true);
        Types.setFfiSafeFlag(Arr, true);
        Types.updateNominalFlags(Nominal, TypeFlags::IsComptimeOnly | TypeFlags::IsNonMovable);

        EXPECT_TRUE(hasTypeFlag(Types.get(Nominal).Flags, TypeFlags::IsFfiSafe));
        EXPECT_TRUE(hasTypeFlag(Types.get(Arr).Flags, TypeFlags::IsFfiSafe));
        EXPECT_TRUE(hasTypeFlag(Types.get(Arr).Flags, TypeFlags::IsComptimeOnly));
        EXPECT_TRUE(hasTypeFlag(Types.get(Arr).Flags, TypeFlags::IsNonMovable));
        EXPECT_FALSE(hasTypeFlag(Types.get(Arr).Flags, TypeFlags::IsUnmanaged));
        EXPECT_TRUE(hasTypeFlag(Types.get(Ptr).Flags, TypeFlags::IsComptimeOnly));
        EXPECT_TRUE(hasTypeFlag(Types.get(Tup).Flags, TypeFlags::IsComptimeOnly));
        EXPECT_FALSE(Types.requiresTargetLayout(Arr));
        EXPECT_FALSE(Types.requiresTargetLayout(Ptr));

        // Non-movable runtime nominal captured by reference stays unmanaged & trivially droppable; by value propagates IsNonMovable.
        const TypeId NonMovable = Types.internNominal(DefId{1U, 11U}, TypeFlags::IsNonMovable);
        SemFuncSig CallSig;
        CallSig.ReturnType = Types.builtinVoid();
        FieldMeta RefCap;
        RefCap.FieldType = NonMovable;
        RefCap.IsRef = true;
        FieldMeta ValCap;
        ValCap.FieldType = NonMovable;
        ValCap.IsRef = false;
        const std::array<FieldMeta, 1> RefCaps = {RefCap};
        const std::array<FieldMeta, 1> ValCaps = {ValCap};
        const TypeId RefClosure = Types.internClosure(DefId{1U, 12U}, nullptr, RefCaps, CallSig, false);
        const TypeId ValClosure = Types.internClosure(DefId{1U, 13U}, nullptr, ValCaps, CallSig, false);
        EXPECT_FALSE(hasTypeFlag(Types.get(RefClosure).Flags, TypeFlags::IsNonMovable));
        EXPECT_TRUE(hasTypeFlag(Types.get(RefClosure).Flags, TypeFlags::IsUnmanaged));
        EXPECT_TRUE(hasTypeFlag(Types.get(RefClosure).Flags, TypeFlags::HasTrivialDrop));
        EXPECT_TRUE(hasTypeFlag(Types.get(ValClosure).Flags, TypeFlags::IsNonMovable));
        EXPECT_FALSE(hasTypeFlag(Types.get(ValClosure).Flags, TypeFlags::IsUnmanaged));
    }

    // Verify MonomorphKey distinguishes ForwardModes, stack-allocated keys are deep-interned into HirArena without dangling, and NominalInstance interning separates distinct instantiations.
    TEST(HirTypeTableTest, MonomorphKeyForwardModesAndStackInterning)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        TypeTable Types(Arena, Target);

        const TypeId I32 = Types.builtinInt(32U, Signedness::Signed);
        TypeId InstA;
        TypeId InstB;
        {
            std::vector<GenericArg> StackArgs = {GenericArg::makeType(I32)};
            std::vector<ForwardMode> ModesA = {ForwardMode::MutRef};
            std::vector<ForwardMode> ModesB = {ForwardMode::OwnedRvalue};

            MonomorphKey KeyA;
            KeyA.TemplateDef = DefId{0U, 5U};
            KeyA.CanonicalArgs = StackArgs;
            KeyA.ForwardModes = ModesA;

            MonomorphKey KeyB;
            KeyB.TemplateDef = DefId{0U, 5U};
            KeyB.CanonicalArgs = StackArgs;
            KeyB.ForwardModes = ModesB;

            EXPECT_FALSE(KeyA == KeyB);
            InstA = Types.internNominalInstance(DefId{0U, 5U}, KeyA, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
            InstB = Types.internNominalInstance(DefId{0U, 5U}, KeyB, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
            const TypeId InstAAgain = Types.internNominalInstance(DefId{0U, 5U}, KeyA, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
            EXPECT_EQ(InstA, InstAAgain);
            EXPECT_NE(InstA, InstB);
            EXPECT_NE(Types.get(InstA).InstanceKey, &KeyA);
            StackArgs[0] = GenericArg::makeType(Types.builtinBool());
            ModesA[0] = ForwardMode::ConstRef;
        }

        ASSERT_NE(Types.get(InstA).InstanceKey, nullptr);
        ASSERT_EQ(Types.get(InstA).InstanceKey->CanonicalArgs.size(), 1U);
        EXPECT_EQ(Types.get(InstA).InstanceKey->CanonicalArgs[0].typeArg(), I32);
        ASSERT_EQ(Types.get(InstA).InstanceKey->ForwardModes.size(), 1U);
        EXPECT_EQ(Types.get(InstA).InstanceKey->ForwardModes[0], ForwardMode::MutRef);

        Types.bindTaskTemplate(DefId{0U, 5U});
        EXPECT_TRUE(Types.isTaskInstance(InstA));
        EXPECT_FALSE(Types.isTaskInstance(I32));
    }

    // Verify LayoutTable deep-copies slices into HirArena, invalidates stale layouts when nominal info is updated, and clears all views on invalidateType.
    TEST(HirLayoutTableTest, DeepCopiesSlicesAndInvalidatesType)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        TypeTable Types(Arena, Target);
        LayoutTable Layouts(Arena, Types);

        const TypeId ClassTy = Types.internNominal(DefId{2U, 1U}, TypeFlags::None);
        const TypeId IfaceTy = Types.internNominal(DefId{2U, 2U}, TypeFlags::None);
        const TypeId I32 = Types.builtinInt(32U, Signedness::Signed);
        const core::Name FieldName = core::NamePool::instance().intern("value");

        {
            std::vector<FieldMeta> Fields = {FieldMeta{DefId{2U, 3U}, ClassTy, FieldName, I32, 0U, false, false, false}};
            std::vector<TypeId> Ifaces = {IfaceTy};
            NominalTypeInfo Info;
            Info.Fields = Fields;
            Info.DirectParentInterfaces = Ifaces;
            Info.HasUserConstructor = true;
            Layouts.storeNominalInfo(ClassTy, Info);

            std::vector<FieldLayout> FieldLayouts = {FieldLayout{DefId{2U, 3U}, ClassTy, FieldName, I32, 8U, 4U, 4U, false, false, false}};
            TypeLayout Layout;
            Layout.ByteSize = 16U;
            Layout.ByteAlign = 8U;
            Layout.Fields = FieldLayouts;
            Layouts.storeLayout(ClassTy, Layout);

            std::vector<ResolvedMethodRef> Slots = {ResolvedMethodRef{DefId{2U, 4U}, nullptr}};
            VTableLayout VTable;
            VTable.VirtualIntroDecls = Slots;
            VTable.MethodSlots = Slots;
            VTable.ImplementedInterfaces = Ifaces;
            Layouts.storeClassVTable(ClassTy, VTable);

            std::vector<InterfaceMethodSlotEntry> IfaceSlots = {InterfaceMethodSlotEntry{ResolvedMethodRef{DefId{2U, 4U}, nullptr}, false, {}}};
            InterfaceTableLayout ITable;
            ITable.MethodImplSlots = IfaceSlots;
            Layouts.storeInterfaceTable(ClassTy, IfaceTy, ITable);
        }

        const NominalTypeInfo* FoundInfo = Layouts.findNominalInfo(ClassTy);
        ASSERT_NE(FoundInfo, nullptr);
        ASSERT_EQ(FoundInfo->Fields.size(), 1U);
        EXPECT_EQ(FoundInfo->Fields[0].Name, FieldName);
        EXPECT_TRUE(requiresInPlaceStorage(Types, Layouts, ClassTy));

        const VTableLayout* FoundVTable = Layouts.findClassVTable(ClassTy);
        ASSERT_NE(FoundVTable, nullptr);
        ASSERT_EQ(FoundVTable->MethodSlots.size(), 1U);
        EXPECT_EQ(FoundVTable->MethodSlots[0].MethodDef, (DefId{2U, 4U}));
        EXPECT_NE(Layouts.findInterfaceTable(ClassTy, IfaceTy), nullptr);

        Layouts.invalidateLayout(ClassTy);
        EXPECT_EQ(Layouts.findLayout(ClassTy), nullptr);
        EXPECT_NE(Layouts.findNominalInfo(ClassTy), nullptr);
        EXPECT_NE(Layouts.findClassVTable(ClassTy), nullptr);
        EXPECT_NE(Layouts.findInterfaceTable(ClassTy, IfaceTy), nullptr);
        Layouts.invalidateType(ClassTy);
        EXPECT_EQ(Layouts.findNominalInfo(ClassTy), nullptr);
        EXPECT_EQ(Layouts.findLayout(ClassTy), nullptr);
        EXPECT_EQ(Layouts.findClassVTable(ClassTy), nullptr);
        EXPECT_EQ(Layouts.findInterfaceTable(ClassTy, IfaceTy), nullptr);
    }

    // Verify updateNominalFlags preserves immutable nominal kind flags, advances LayoutTable generation, hides comptime-only layouts, and cascades nominal/structural layout invalidation without clobbering unrelated pointer layouts.
    TEST(HirLayoutTableTest, NominalFlagPreservationAndCascadeInvalidation)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        TypeTable Types(Arena, Target);
        LayoutTable Layouts(Arena, Types);

        const TypeId I32 = Types.builtinInt(32U, Signedness::Signed);
        const TypeId RefI32 = Types.internReference(I32, Qualifier::Const);
        const TypeId Inner = Types.internNominal(DefId{3U, 1U}, TypeFlags::IsClass | TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        const TypeId Outer = Types.internNominal(DefId{3U, 2U}, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        const TypeId ArrInner = Types.internArray(Inner, 4U);
        const TypeId OpaqueTy = Types.internNominal(DefId{3U, 3U}, TypeFlags::IsOpaqueFfi);

        // First-time storage of I32 layout must not erase an already stored reference layout.
        TypeLayout PtrLayout;
        PtrLayout.ByteSize = 8U;
        PtrLayout.ByteAlign = 8U;
        Layouts.storeLayout(RefI32, PtrLayout);
        TypeLayout I32Layout;
        I32Layout.ByteSize = 4U;
        I32Layout.ByteAlign = 4U;
        Layouts.storeLayout(I32, I32Layout);
        EXPECT_NE(Layouts.findLayout(RefI32), nullptr);

        // Preserves IsClass and IsOpaqueFfi across updateNominalFlags and bumps LayoutTable::generation().
        const std::uint64_t GenBefore = Layouts.generation();
        Types.updateNominalFlags(Inner, TypeFlags::IsNonMovable);
        EXPECT_TRUE(hasTypeFlag(Types.get(Inner).Flags, TypeFlags::IsClass));
        EXPECT_TRUE(hasTypeFlag(Types.get(Inner).Flags, TypeFlags::IsNonMovable));
        EXPECT_GT(Layouts.generation(), GenBefore);

        Types.updateNominalFlags(OpaqueTy, TypeFlags::None);
        EXPECT_TRUE(hasTypeFlag(Types.get(OpaqueTy).Flags, TypeFlags::IsOpaqueFfi));

        // Nominal dependency cascade: Outer contains Inner by value, ArrInner is [Inner; 4].
        const std::array<FieldMeta, 1> OuterFields = {FieldMeta{DefId{3U, 4U}, Outer, core::NamePool::instance().intern("inner"), Inner, 0U, false, false, false}};
        NominalTypeInfo OuterInfo;
        OuterInfo.Fields = OuterFields;
        Layouts.storeNominalInfo(Outer, OuterInfo);

        TypeLayout InnerLayout;
        InnerLayout.ByteSize = 4U;
        InnerLayout.ByteAlign = 4U;
        Layouts.storeLayout(Inner, InnerLayout);
        TypeLayout ArrLayout;
        ArrLayout.ByteSize = 16U;
        ArrLayout.ByteAlign = 4U;
        Layouts.storeLayout(ArrInner, ArrLayout);
        TypeLayout OuterLayout;
        OuterLayout.ByteSize = 4U;
        OuterLayout.ByteAlign = 4U;
        Layouts.storeLayout(Outer, OuterLayout);

        // Changing Inner's layout invalidates both ArrInner and Outer.
        InnerLayout.ByteSize = 8U;
        InnerLayout.ByteAlign = 8U;
        Layouts.storeLayout(Inner, InnerLayout);
        EXPECT_EQ(Layouts.findLayout(ArrInner), nullptr);
        EXPECT_EQ(Layouts.findLayout(Outer), nullptr);

        // Re-storing and calling invalidateLayout(Inner) also cascades to both dependents.
        Layouts.storeLayout(ArrInner, ArrLayout);
        Layouts.storeLayout(Outer, OuterLayout);
        Layouts.invalidateLayout(Inner);
        EXPECT_EQ(Layouts.findLayout(Inner), nullptr);
        EXPECT_EQ(Layouts.findLayout(ArrInner), nullptr);
        EXPECT_EQ(Layouts.findLayout(Outer), nullptr);

        // Marking Inner IsComptimeOnly hides its cached layout immediately via findLayout.
        Layouts.storeLayout(Inner, InnerLayout);
        ASSERT_NE(Layouts.findLayout(Inner), nullptr);
        Types.updateNominalFlags(Inner, TypeFlags::IsComptimeOnly);
        EXPECT_EQ(Layouts.findLayout(Inner), nullptr);
    }

    // Verify computeWin32ParamStackBytes handles vectorcall rounding, 4 GiB parameters, typed errors (MissingLayout, Overflow, InvalidType, UnsupportedCallingConvention), and strict ABI rejection on missing layouts.
    TEST(HirLayoutTableTest, ComputeWin32ParamStackBytesAndOverflow)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Win64, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        TypeTable Types(Arena, Win64);
        LayoutTable Layouts(Arena, Types);

        const TypeId I8 = Types.builtinInt(8U, Signedness::Signed);
        const TypeId BigStruct = Types.internNominal(DefId{1U, 1U}, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        TypeLayout BigLayout;
        BigLayout.ByteSize = 1024ULL * 1024ULL * 1024ULL;
        BigLayout.ByteAlign = 1U;
        Layouts.storeLayout(BigStruct, BigLayout);

        const std::array<SemFuncParam, 2> TwoI8 = {SemFuncParam{I8}, SemFuncParam{I8}};
        SemFuncSig VecSig;
        VecSig.Abi = AbiKind::VectorCall;
        VecSig.Params = TwoI8;
        VecSig.ReturnType = Types.builtinVoid();
        EXPECT_EQ(computeWin32ParamStackBytes(Types, Layouts, VecSig), 16ULL);

        const std::array<SemFuncParam, 4> FourGiB = {SemFuncParam{BigStruct}, SemFuncParam{BigStruct}, SemFuncParam{BigStruct}, SemFuncParam{BigStruct}};
        SemFuncSig BigVecSig;
        BigVecSig.Abi = AbiKind::VectorCall;
        BigVecSig.Params = FourGiB;
        BigVecSig.ReturnType = Types.builtinVoid();
        EXPECT_EQ(computeWin32ParamStackBytes(Types, Layouts, BigVecSig), 4294967296ULL);

        // Trigger rounding overflow with a synthetic layout near UINT64_MAX.
        const TypeId RoundOverflowStruct = Types.internNominal(DefId{1U, 2U}, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        TypeLayout RoundOverflowLayout;
        RoundOverflowLayout.ByteSize = std::numeric_limits<std::uint64_t>::max() - 2ULL;
        RoundOverflowLayout.ByteAlign = 1U;
        Layouts.storeLayout(RoundOverflowStruct, RoundOverflowLayout);
        const std::array<SemFuncParam, 1> OneRoundingOverflow = {SemFuncParam{RoundOverflowStruct}};
        SemFuncSig RoundOverflowSig;
        RoundOverflowSig.Abi = AbiKind::VectorCall;
        RoundOverflowSig.Params = OneRoundingOverflow;
        RoundOverflowSig.ReturnType = Types.builtinVoid();
        const auto RoundErr = computeWin32ParamStackBytes(Types, Layouts, RoundOverflowSig);
        ASSERT_FALSE(RoundErr.has_value());
        EXPECT_EQ(RoundErr.error(), ParamStackBytesError::Overflow);

        // Trigger accumulation overflow across two aligned parameters.
        const TypeId HalfMaxStruct = Types.internNominal(DefId{1U, 3U}, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        TypeLayout HalfMaxLayout;
        HalfMaxLayout.ByteSize = (std::numeric_limits<std::uint64_t>::max() / 2ULL) + 8ULL;
        HalfMaxLayout.ByteSize -= HalfMaxLayout.ByteSize % 8ULL;
        HalfMaxLayout.ByteAlign = 8U;
        Layouts.storeLayout(HalfMaxStruct, HalfMaxLayout);
        const std::array<SemFuncParam, 2> TwoHalfMax = {SemFuncParam{HalfMaxStruct}, SemFuncParam{HalfMaxStruct}};
        SemFuncSig SumOverflowSig;
        SumOverflowSig.Abi = AbiKind::VectorCall;
        SumOverflowSig.Params = TwoHalfMax;
        SumOverflowSig.ReturnType = Types.builtinVoid();
        const auto SumErr = computeWin32ParamStackBytes(Types, Layouts, SumOverflowSig);
        ASSERT_FALSE(SumErr.has_value());
        EXPECT_EQ(SumErr.error(), ParamStackBytesError::Overflow);

        const TargetAbiClassifier Classifier(Types, Layouts);
        EXPECT_FALSE(Classifier.classifyFunctionSignature(RoundOverflowSig, false));
        EXPECT_FALSE(Classifier.classifyCallSignature(SumOverflowSig, false, {}));
        EXPECT_FALSE(Classifier.classifyInterfaceSlotSignature(SumOverflowSig));
        const auto Big = Classifier.classifyFunctionSignature(BigVecSig, false);
        ASSERT_TRUE(Big);
        EXPECT_EQ(Big->Win32ParamStackBytes, 4294967296ULL);

        Layouts.invalidateType(RoundOverflowStruct);
        const auto MissingErr = computeWin32ParamStackBytes(Types, Layouts, RoundOverflowSig);
        ASSERT_FALSE(MissingErr.has_value());
        EXPECT_EQ(MissingErr.error(), ParamStackBytesError::MissingLayout);
        EXPECT_FALSE(Classifier.classifyFunctionSignature(RoundOverflowSig, false));
        RoundOverflowSig.Abi = AbiKind::C;
        EXPECT_EQ(computeWin32ParamStackBytes(Types, Layouts, RoundOverflowSig), 0ULL);
        // Missing layout on C aggregate parameter or return must still be rejected by TargetAbiClassifier and usesIndirectSretReturn.
        EXPECT_FALSE(Classifier.classifyFunctionSignature(RoundOverflowSig, false));
        SemFuncSig MissingRetSig;
        MissingRetSig.Abi = AbiKind::Ink;
        MissingRetSig.ReturnType = RoundOverflowStruct;
        EXPECT_FALSE(usesIndirectSretReturn(Types, Layouts, MissingRetSig).has_value());
        EXPECT_FALSE(Classifier.classifyFunctionSignature(MissingRetSig, false));

        // Invalid TypeId and unsupported calling convention must fail cleanly without OOB.
        const std::array<SemFuncParam, 1> InvalidParam = {SemFuncParam{TypeId{}}};
        SemFuncSig InvalidSig;
        InvalidSig.Abi = AbiKind::VectorCall;
        InvalidSig.Params = InvalidParam;
        InvalidSig.ReturnType = Types.builtinVoid();
        const auto InvalidErr = computeWin32ParamStackBytes(Types, Layouts, InvalidSig);
        ASSERT_FALSE(InvalidErr.has_value());
        EXPECT_EQ(InvalidErr.error(), ParamStackBytesError::InvalidType);
        EXPECT_FALSE(Classifier.classifyFunctionSignature(InvalidSig, false));

        SemFuncSig BadAbiSig;
        BadAbiSig.Abi = AbiKind::StdCall;
        BadAbiSig.ReturnType = Types.builtinVoid();
        const auto BadAbiErr = computeWin32ParamStackBytes(Types, Layouts, BadAbiSig);
        ASSERT_FALSE(BadAbiErr.has_value());
        EXPECT_EQ(BadAbiErr.error(), ParamStackBytesError::UnsupportedCallingConvention);
        EXPECT_FALSE(Classifier.classifyFunctionSignature(BadAbiSig, false));

        RoundOverflowSig.Abi = AbiKind::VectorCall;
        RoundOverflowSig.Params = {};
        const auto Zero = Classifier.classifyFunctionSignature(RoundOverflowSig, false);
        ASSERT_TRUE(Zero);
        EXPECT_EQ(Zero->Win32ParamStackBytes, 0U);

        // Non-Win32-decorated conventions return 0.
        SemFuncSig CSig = VecSig;
        CSig.Abi = AbiKind::C;
        EXPECT_EQ(computeWin32ParamStackBytes(Types, Layouts, CSig), 0ULL);
    }

    // A common result type has one reverse edge per distinct signature even when multiple parameters repeat it.
    TEST(HirTypeTableTest, RepeatedChildrenKeepOneEdgePerNewParent)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        const auto I32 = Types.builtinInt(32U, Signedness::Signed);
        const auto Bool = Types.builtinBool();
        std::vector<TypeId> Expected;
        for (const auto Width : {1024U, 2048U, 4096U})
        {
            while (Expected.size() < Width)
            {
                const auto Array = Types.internArray(Bool, Expected.size() + 1U);
                const std::array Params = {SemFuncParam{I32}, SemFuncParam{Array}, SemFuncParam{I32}};
                const SemFuncSig Sig{.Params = Params, .ReturnType = I32};
                Expected.push_back(Types.internFunc(Sig));
                ASSERT_EQ(Types.internFunc(Sig), Expected.back());
            }
            EXPECT_TRUE(std::ranges::equal(Types.directDependentTypes(I32), Expected));
        }
    }

    // A fresh body must be a direct child of the parameter scope. A second root or an intervening scope is invalid.
    TEST(HirBuilderDeathTest, SourceRootScopeMustBeBelowParameters)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        const auto Params = Builder.beginFunction({.Signature = {.ReturnType = Types.builtinVoid()}});
        EXPECT_DEATH(Builder.pushCleanupScope({}), "");
        const auto Body = Builder.pushCleanupScope(Params);
        const auto Nested = Builder.pushCleanupScope(Body);
        for (const auto Scope : {Params, Nested})
        {
            const auto* Root = Builder.buildBlock(Scope, {}, {});
            EXPECT_DEATH(Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root)), "");
        }
        const auto* Root = Builder.buildBlock(Body, {}, {});
        ASSERT_NE(Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root)), nullptr);
    }

    // Restored scope IDs may point forward. Check a long reverse-numbered chain without following every suffix again.
    TEST(HirBuilderTest, RestoredScopesMayReferToLaterParents)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        constexpr std::uint32_t Count = 16384U;
        const CleanupScopeId Params{Count - 1U};
        ASSERT_TRUE(Builder.beginDeserializedFunction({.Signature = {.ReturnType = Types.builtinVoid()}}, Count, Params));
        for (std::uint32_t Index = 0U; Index < Count - 1U; ++Index)
        {
            Builder.defineDeserializedCleanupScope({Index}, {Index + 1U}, CleanupScopeFlags::None, {});
        }
        Builder.defineDeserializedCleanupScope(Params, {}, CleanupScopeFlags::None, {});
        const auto* Body = Builder.finishDeserializedFunction(Builder.buildBlock({Count - 2U}, {}, {}));
        ASSERT_NE(Body, nullptr);
        EXPECT_EQ(Body->CleanupScopes.size(), Count);
        EXPECT_EQ(Body->CleanupScopes.front().Parent, CleanupScopeId{1U});
    }

    // Even disconnected restored scopes must reach the parameter root without an invalid parent or cycle.
    TEST(HirBuilderDeathTest, RestoredScopesRejectExtraRootsAndCycles)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        for (const auto Parent : {CleanupScopeId{}, CleanupScopeId{2U}, CleanupScopeId{4U}})
        {
            ASSERT_TRUE(Builder.beginDeserializedFunction({.Signature = {.ReturnType = Types.builtinVoid()}}, 4U, {0U}));
            Builder.defineDeserializedCleanupScope({0U}, {}, CleanupScopeFlags::None, {});
            Builder.defineDeserializedCleanupScope({1U}, {0U}, CleanupScopeFlags::None, {});
            Builder.defineDeserializedCleanupScope({2U}, {3U}, CleanupScopeFlags::None, {});
            Builder.defineDeserializedCleanupScope({3U}, Parent, CleanupScopeFlags::None, {});
            const auto* Root = Builder.buildBlock({1U}, {}, {});
            EXPECT_DEATH(Builder.finishDeserializedFunction(Root), "");
            Builder.abandonDraft();
        }
    }

    // Explicitly unreachable points count as written. Patches may arrive out of order but cannot overwrite or omit a point.
    TEST(HirBuilderDeathTest, CoroutineRequiresHandleAndExactlyOnePatchPerSuspension)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        const auto I32 = Types.builtinInt(32U, Signedness::Signed);
        const HirFunctionHeader Header{.Signature = {.ReturnType = Types.internNominal({0U, 1U}, TypeFlags::None)}};
        const HirCoroutineInfo Info{.Kind = CoroutineKind::AsyncGenerator, .BodyResultType = Types.builtinVoid(), .ElementType = I32};
        const auto Params = Builder.beginFunction(Header, Info);
        const auto Scope = Builder.pushCleanupScope(Params);
        const auto* EmptyRoot = Builder.buildBlock(Scope, {}, {});
        EXPECT_DEATH(Builder.finalizeAfterFlow(Builder.sealBeforeFlow(EmptyRoot)), "");
        Builder.setHandleCtor({.MethodDef = {0U, 2U}});
        const auto Slot = Builder.allocateSlot({.Type = I32, .DeclarationScope = Scope});
        const auto* Value = Builder.buildSlotRef(Slot, I32, PlaceCategory::ConstPlace, {});
        const auto* Await = Builder.buildAwait(Value, Slot, I32, PlaceCategory::Rvalue, {});
        const auto* Yield = Builder.buildYield(Await, {}, {});
        const std::array<const HirStmt*, 1> Statements = {Yield};
        auto Draft = Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, {}));
        Draft.setSuspendPoint(Yield->SuspendId, {});
        EXPECT_DEATH(Draft.setSuspendPoint(Yield->SuspendId, {}), "");
        EXPECT_DEATH(Builder.finalizeAfterFlow(std::move(Draft)), "");
        std::array Live = {Slot};
        Draft.setSuspendPoint(Await->SuspendId, {.IsReachable = true, .LiveSlots = Live});
        Live[0] = {};
        const auto* Body = Builder.finalizeAfterFlow(std::move(Draft));
        ASSERT_NE(Body->CoroutinePlan, nullptr);
        const auto Points = Body->CoroutinePlan->SuspendPoints;
        ASSERT_EQ(Points.size(), 2U);
        ASSERT_EQ(Points.front().LiveSlots.size(), 1U);
        EXPECT_EQ(Points.front().LiveSlots.front(), Slot);
        EXPECT_FALSE(Points.back().IsReachable);
    }

    // A next adapter must directly return a task and bind both constructors of the matching optional instance.
    TEST(HirBuilderDeathTest, RejectsMisplacedOrMismatchedGeneratorAdapter)
    {
        const auto Build = [](unsigned Error)
        {
            HirArena Arena;
            const auto Target = target::TargetContext::native();
            TypeTable Types(Arena, Target);
            const auto Instance = [&](DefId Template, TypeId Item)
            {
                const auto Arg = GenericArg::makeType(Item);
                return Types.internNominalInstance(Template, {.TemplateDef = Template, .CanonicalArgs = {&Arg, 1U}}, TypeFlags::None);
            };
            Types.bindTaskTemplate({0U, 1U});
            Types.bindGeneratorTemplate({0U, 2U}, GeneratorKind::Async);
            const auto Item = Types.builtinInt(32U, Signedness::Signed);
            const auto Generator = Instance({0U, 2U}, Item);
            const auto Optional = Instance({0U, 3U}, Error == 1U ? Types.builtinBool() : Item);
            const auto Task = Instance({0U, 1U}, Optional);
            const auto Self = Types.internReference(Generator, Error == 2U ? Qualifier::Const : Qualifier::Mut);
            const auto* Key = Types.get(Optional).InstanceKey;
            HirBuilder Builder(Arena, Types);
            const auto Params = Builder.beginFunction({.OwnerDef = {0U, 4U}, .InstanceKey = Types.get(Generator).InstanceKey, .Signature = {.ReceiverType = Self, .ReturnType = Task}});
            const auto Slot = Builder.allocateSlot({.Kind = LocalSlotKind::ReceiverSelf, .Type = Self, .BindingKind = SlotBindingKind::Reference, .DeclarationScope = Params});
            const auto Scope = Builder.pushCleanupScope(Params);
            const auto* Adapter = Builder.buildGeneratorNext(Slot, {{0U, 5U}, Types.get(Task).InstanceKey}, {{0U, 6U}, Key}, {{0U, 7U}, Error == 3U ? nullptr : Key}, Task, {});
            std::vector<const HirStmt*> Statements;
            if (Error == 4U)
            {
                Statements.push_back(Builder.buildExprStmt(Adapter, {}, {}));
            }
            Statements.push_back(Builder.buildReturn(Scope, Adapter, {}, {}));
            const auto* Body = Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, {})));
            EXPECT_EQ(Body->CoroutinePlan, nullptr);
            EXPECT_EQ(cast<HirReturnStmt>(Body->RootBlock->Statements.back())->Value, Adapter);
        };
        Build(0U);
        for (unsigned Error = 1U; Error <= 4U; ++Error)
        {
            EXPECT_DEATH(Build(Error), "");
        }
    }

    // Metadata cannot bind a detached call, alias storage, reuse an argument key, or omit a cancellation dependency.
    TEST(HirBuilderDeathTest, RejectsDetachedAndIncompleteCoroutinePlans)
    {
        const auto Run = [](unsigned Error)
        {
            HirArena Arena;
            const auto Target = target::TargetContext::native();
            TypeTable Types(Arena, Target);
            HirBuilder Builder(Arena, Types);
            const auto I32 = Types.builtinInt(32U, Signedness::Signed);
            const auto Task = Types.internNominal({0U, 1U}, TypeFlags::None);
            const HirFunctionHeader Header{.Signature = {.ReturnType = Task}};
            const HirCoroutineInfo Info{.Kind = CoroutineKind::Async, .BodyResultType = Types.builtinVoid()};
            const auto Scope = Builder.pushCleanupScope(Builder.beginFunction(Header, Info));
            Builder.setHandleCtor({.MethodDef = {0U, 2U}});
            const auto Input = Builder.allocateSlot({.Type = Task, .DeclarationScope = Scope});
            const auto Child = Builder.allocateSlot({.Kind = LocalSlotKind::AwaitTask, .Type = Task, .DeclarationScope = Scope});
            const auto Flag = Builder.allocateDropFlagForSlot(Child);
            const auto Arg = Builder.allocateSlot({.Kind = LocalSlotKind::StmtTemporary, .Type = I32, .DeclarationScope = Scope});
            const auto* Operand = Builder.buildMoveSlot(Input, Task, {});
            const auto* Await = Builder.buildAwait(Operand, Child, I32, PlaceCategory::Rvalue, {});
            HirCallDesc Desc;
            const std::array<const HirExpr*, 1> Args{Await};
            const std::array Map{0U};
            Desc.Target = HirDirectCallTarget{{0U, 3U}};
            Desc.OrderedEvalArgs = Args;
            Desc.ParamToEvalOrderMap = Map;
            Desc.ResultType = Types.builtinVoid();
            const auto* Call = Builder.buildCall(Desc);
            Builder.registerReservation({Error == 1U ? Builder.buildCall(Desc) : Call, ReservationKind::Argument, 0U, Arg});
            if (Error == 2U)
            {
                Builder.registerReservation({Call, ReservationKind::Argument, 0U, Builder.allocateSlot({.Type = I32, .DeclarationScope = Scope})});
            }
            const std::array Statements{Builder.buildExprStmt(Call, {}, {})};
            const auto* Root = Error == 3U ? Builder.buildBlock(Scope, {}, {}) : Builder.buildBlock(Scope, Statements, {});
            auto Draft = Builder.sealBeforeFlow(Root);
            const std::array Slots{Child, Arg};
            const std::array Flags{Flag};
            const std::array Pending{Arg};
            const std::array Cleanup{HirSuspendCleanup{.Kind = SuspendCleanupKind::ArgumentStorage, .Value = {Arg}}, HirSuspendCleanup{.Scope = Scope}};
            HirSuspendPoint Point{.IsReachable = true, .LiveSlots = Slots, .LiveFlags = Flags, .PendingArgs = Pending, .Cleanup = Cleanup};
            if (Error == 4U)
            {
                Point.LiveFlags = {};
            }
            if (Error == 5U)
            {
                Point.Cleanup = Point.Cleanup.last(1U);
            }
            if (Error == 6U)
            {
                Point.IsReachable = false;
            }
            Draft.setSuspendPoint(0U, Point);
            const auto* Body = Builder.finalizeAfterFlow(std::move(Draft));
            EXPECT_EQ(Body->CoroutinePlan->Reservations.front().Owner, Call);
        };
        Run(0U);
        for (unsigned I = 1U; I <= 6U; ++I)
        {
            SCOPED_TRACE(I);
            EXPECT_DEATH(Run(I), "inconsistent coroutine");
        }
    }

    // The interval map owns its storage and the structural visitor sees one operand even for a long spread.
    TEST(HirBuilderDeathTest, ValidatesArrayProjectionIntervalsAndSourceEdges)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        const auto I32 = Types.builtinInt(32U, Signedness::Signed);
        const auto Pair = Types.internArray(I32, 2U);
        const auto Scope = Builder.pushCleanupScope(Builder.beginFunction({.Signature = {.ReturnType = Types.builtinVoid()}}));
        const auto Slot = Builder.allocateSlot({.Type = Pair, .DeclarationScope = Scope});
        const auto* Value = Builder.buildSlotRef(Slot, Pair, PlaceCategory::ConstPlace, {});
        const ConstructPlan Plan{.InitKind = ConstructInitKind::ArrayElementsOrRepeat, .ConstructedType = Pair};
        std::array Projections{HirArrayProjection{0U, 2U, true}};
        const auto Build = [&]()
        {
            return Builder.buildConstruct(Plan, HirDestination::none(), std::array{Value}, {}, {}, ConstructArrayMode::Elements, Projections);
        };
        const auto* Array = hir::cast<HirConstructExpr>(Build());
        Projections[0].FirstElement = 1U;
        EXPECT_DEATH(Build(), "projection interval");
        Projections[0] = {0U, 1U, true};
        EXPECT_DEATH(Build(), "spread");
        EXPECT_DEATH(Builder.buildConstruct(Plan, HirDestination::none(), {}, {}, {}, ConstructArrayMode::Repeat), "single source");
        ASSERT_EQ(Array->ArrayProjections.size(), 1U);
        EXPECT_EQ(Array->ArrayProjections.front().FirstElement, 0U);
        EXPECT_EQ(Array->ArrayProjections.front().Length, 2U);
        std::vector<const HirExpr*> Visited;
        const auto OnExpr = [&](const HirExpr& Child)
        {
            Visited.push_back(&Child);
        };
        const auto OnStmt = [](const HirStmt&)
        {
            ADD_FAILURE() << "Unexpected statement edge";
        };
        forEachChild(*Array, OnExpr, OnStmt);
        ASSERT_EQ(Visited.size(), 1U);
        EXPECT_EQ(Visited.front(), Value);
    }

    // Call arguments and index maps survive their temporary vectors, dispatch exposes only the active target, and hir::isa/cast/dynCast validate concrete node kinds.
    TEST(HirBuilderTest, CallTargetsArgumentLifetimeAndHirCast)
    {
        static_assert(std::is_trivially_destructible_v<HirCallPayload>);
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        const auto I32 = Types.builtinInt(32U, Signedness::Signed);
        HirFunctionHeader Header;
        Header.OwnerDef = DefId{0U, 1U};
        Header.Signature.ReturnType = I32;
        const auto Scope = Builder.pushCleanupScope(Builder.beginFunction(Header));
        const auto* Left = Builder.buildConstVal(ConstValId{1U}, I32, PlaceCategory::Rvalue, {});
        const auto* Right = Builder.buildConstVal(ConstValId{2U}, I32, PlaceCategory::Rvalue, {});
        const DefId Callee{0U, 2U};
        const HirCallExpr* Direct = nullptr;
        {
            std::vector<const HirExpr*> Args = {Left, Right};
            std::vector<std::uint32_t> Map = {1U};
            std::vector<std::uint32_t> Variadic = {0U};
            HirCallDesc Desc;
            Desc.Target = HirDirectCallTarget{Callee};
            Desc.OrderedEvalArgs = Args;
            Desc.ParamToEvalOrderMap = Map;
            Desc.VariadicEvalIndices = Variadic;
            Desc.ResultType = I32;
            Desc.IsNoReturn = true;
            Direct = hir::cast<HirCallExpr>(Builder.buildCall(Desc));
            ASSERT_NE(Direct->OrderedEvalArgs.data(), Args.data());
            ASSERT_NE(Direct->ParamToEvalOrderMap.data(), Map.data());
            ASSERT_NE(Direct->VariadicEvalIndices.data(), Variadic.data());
        }
        const HirExpr* DirectExpr = Direct;
        EXPECT_TRUE(hir::isa<HirCallExpr>(DirectExpr));
        EXPECT_EQ(hir::dynCast<HirConstValExpr>(DirectExpr), nullptr);
        EXPECT_TRUE(Direct->IsNoReturn);
        ASSERT_NE(Direct->directTarget(), nullptr);
        EXPECT_EQ(Direct->directTarget()->Callee, Callee);
        EXPECT_EQ(Direct->dispatch(), HirCallDispatchKind::DirectStatic);
        EXPECT_EQ(Direct->calleeOrReceiver(), nullptr);
        EXPECT_EQ(Direct->indirectTarget(), nullptr);
        ASSERT_EQ(Direct->OrderedEvalArgs.size(), 2U);
        ASSERT_EQ(Direct->ParamToEvalOrderMap.size(), 1U);
        ASSERT_EQ(Direct->VariadicEvalIndices.size(), 1U);
        EXPECT_EQ(Direct->ParamToEvalOrderMap[0], 1U);
        EXPECT_EQ(Direct->VariadicEvalIndices[0], 0U);
        EXPECT_EQ(Direct->OrderedEvalArgs[0], Left);
        EXPECT_EQ(Direct->OrderedEvalArgs[1], Right);

        HirCallDesc Desc;
        Desc.ResultType = I32;
        const auto* Function = Builder.buildFuncRef(Callee, nullptr, Types.internFunc(Header.Signature), {});
        Desc.Target = HirVirtualCallTarget{Left, 1U, std::nullopt};
        EXPECT_EQ(Desc.dispatch(), HirCallDispatchKind::ClassVirtualSlot);
        EXPECT_EQ(Desc.calleeOrReceiver(), Left);
        Desc.Target = HirVirtualCallTarget{Right, 2U, I32};
        EXPECT_EQ(Desc.dispatch(), HirCallDispatchKind::InterfaceVirtualSlot);
        EXPECT_EQ(Desc.calleeOrReceiver(), Right);
        Desc.Target = HirIndirectCallTarget{Function, IndirectCallKind::SingleSlotFuncPtr};
        EXPECT_EQ(Desc.dispatch(), HirCallDispatchKind::IndirectSingleSlotFuncPtr);
        Desc.Target = HirIndirectCallTarget{Function, IndirectCallKind::TwoSlotFuncExplicitMove};
        const auto* Indirect = hir::cast<HirCallExpr>(Builder.buildCall(Desc));
        Desc.Target = HirIntrinsicCallTarget{HirIntrinsicKind::DefaultInitElement, 0U, I32, Left, Callee, nullptr};
        const auto* Intrinsic = hir::cast<HirCallExpr>(Builder.buildCall(Desc));
        EXPECT_EQ(Indirect->dispatch(), HirCallDispatchKind::IndirectTwoSlotFunc);
        EXPECT_EQ(Indirect->directTarget(), nullptr);
        EXPECT_EQ(Indirect->calleeOrReceiver(), Function);
        ASSERT_NE(Indirect->indirectTarget(), nullptr);
        EXPECT_TRUE(Indirect->indirectTarget()->isExplicitCalleeMove());
        EXPECT_EQ(Intrinsic->dispatch(), HirCallDispatchKind::CompilerIntrinsic);
        EXPECT_EQ(Intrinsic->calleeOrReceiver(), nullptr);
        EXPECT_EQ(Intrinsic->elementInit(), Left);
        ASSERT_NE(Intrinsic->intrinsicTarget(), nullptr);
        EXPECT_EQ(Intrinsic->intrinsicTarget()->DirectCallee, Callee);
        const HirStmt* Brk = Builder.buildJump(JumpKind::Break, Scope, Scope, 1U, {});
        const HirStmt* Cont = Builder.buildJump(JumpKind::Continue, Scope, Scope, 1U, {});
        EXPECT_TRUE(hir::isa<HirJumpStmt>(Brk));
        EXPECT_TRUE(hir::isa<HirJumpStmt>(Cont));
        EXPECT_EQ(hir::dynCast<HirReturnStmt>(Brk), nullptr);

        std::vector<const HirExpr*> Children;
        const auto Record = [&](const HirExpr& Expr)
        {
            Children.push_back(&Expr);
        };
        const auto IgnoreStmt = [](const HirStmt&)
        {
        };
        forEachChild(*Indirect, Record, IgnoreStmt);
        forEachChild(*Intrinsic, Record, IgnoreStmt);
        const std::vector<const HirExpr*> Expected = {Function, Left};
        EXPECT_EQ(Children, Expected);
        const std::array Statements = {Builder.buildReturn(Scope, Direct, {}, {})};
        const auto* Body = Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Builder.buildBlock(Scope, Statements, {})));
        ASSERT_NE(Body, nullptr);
        EXPECT_TRUE(Body->IsFinalized);
    }

    // Verify manual HirBuilder construction, flow patching, buildCast unaligned propagation, patchAssignStmt non-duplication, and builder reuse after abandon.
    TEST(HirBuilderTest, ManualBuildFreezeOriginAndReuseAfterAbandon)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);

        const TypeId I32 = Types.builtinInt(32U, Signedness::Signed);
        const core::SourceId SrcA{1U};
        const core::SourceId SrcB{2U};
        const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(10U)};
        const std::array<SemFuncParam, 2> Params = {SemFuncParam{I32}, SemFuncParam{I32}};
        SemFuncSig Sig;
        Sig.Abi = AbiKind::Ink;
        Sig.Params = Params;
        Sig.ReturnType = I32;

        // First start a draft and abandon it by letting MutableHirFuncBody go out of scope without finalizing.
        {
            const CleanupScopeId ParamScope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 1U}, .Signature = Sig, .Source = SrcA, .Span = Span, .Origin = HirOriginId{11U}});
            const CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope);
            const HirBlockStmt* EmptyRoot = Builder.buildBlock(BodyScope, {}, Span);
            MutableHirFuncBody Abandoned = Builder.sealBeforeFlow(EmptyRoot);
            EXPECT_TRUE(Abandoned.isValid());
        }

        // Now reuse the same HirBuilder to construct diff(a, b) = a - b cleanly.
        const CleanupScopeId ParamScope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 2U}, .Signature = Sig, .Source = SrcA, .Span = Span, .Origin = HirOriginId{21U}});
        const LocalSlotId SlotA = Builder.allocateSlot(HirSlotDesc{.Kind = LocalSlotKind::Param, .Name = core::NamePool::instance().intern("a"), .Type = I32, .Mutability = Qualifier::Mut, .BindingKind = SlotBindingKind::Value, .Span = Span});
        const LocalSlotId SlotB = Builder.allocateSlot(HirSlotDesc{.Kind = LocalSlotKind::Param, .Name = core::NamePool::instance().intern("b"), .Type = I32, .Mutability = Qualifier::Const, .BindingKind = SlotBindingKind::Value, .Span = Span});

        Builder.setCurrentSource(SrcB, HirOriginId{22U});
        const CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope);
        const HirExpr* RefA = Builder.buildSlotRef(SlotA, I32, PlaceCategory::MutablePlace, Span);
        const HirExpr* RefB = Builder.buildSlotRef(SlotB, I32, PlaceCategory::ConstPlace, Span);
        const HirExpr* PackedField = Builder.buildFieldAccess(RefA, 0U, I32, PlaceCategory::ConstPlace, PackedAccess::UnalignedPacked, Span);
        const HirExpr* BuilderCast = Builder.buildCast(HirCastKind::IntExtendOrTrunc, PackedField, I32, Span);
        EXPECT_TRUE(BuilderCast->isUnalignedPacked());

        const std::array<StmtTemporaryCleanup, 1> Temps = {StmtTemporaryCleanup{SlotB, {}, {}}};
        const auto* AssignStmt = hir::cast<HirAssignStmt>(Builder.buildAssign(AssignmentMode::Undetermined, RefA, RefB, I32, {}, Temps, Span));
        const StmtTemporaryCleanup* OriginalTempPtr = AssignStmt->StmtTemporaries.data();
        const HirExpr* SubExpr = Builder.buildBinaryArith(HirBinaryOpKind::Sub, RefA, RefB, I32, Span);
        const HirStmt* RetStmt = Builder.buildReturn(BodyScope, SubExpr, {}, Span);
        const std::array<const HirStmt*, 2> RootStmts = {AssignStmt, RetStmt};
        const HirBlockStmt* RootBlock = Builder.buildBlock(BodyScope, RootStmts, Span);

        MutableHirFuncBody Mutable = Builder.sealBeforeFlow(RootBlock);
        MutableHirFuncBody Moved(std::move(Mutable));
        EXPECT_FALSE(Mutable.isValid());
        EXPECT_TRUE(Moved.isValid());
        EXPECT_EQ(Moved.slotCount(), 3U); // SretTarget + a + b
        ASSERT_EQ(Moved.assignStmts().size(), 1U);
        EXPECT_EQ(Moved.assignStmts()[0], AssignStmt);

        const HirExpr* ViewCast = Moved.buildCast(HirCastKind::IntExtendOrTrunc, PackedField, I32, SrcB, Span, HirOriginId{24U});
        EXPECT_TRUE(ViewCast->isUnalignedPacked());

        Moved.patchAssignStmt(AssignStmt, AssignmentMode::Update, AssignmentPlan{}, AssignStmt->StmtTemporaries);
        EXPECT_EQ(AssignStmt->StmtTemporaries.data(), OriginalTempPtr);

        const DropFlagId Flag = Moved.allocateStandaloneDropFlag();
        const HirStmt* InitFlag = Moved.buildSetDropFlag(Flag, false, SrcB, Span, HirOriginId{23U});
        Moved.prependStmtToBlock(RootBlock, InitFlag);
        ASSERT_EQ(RootBlock->Statements.size(), 3U);
        EXPECT_EQ(RootBlock->Statements.size(), Moved.blockStatements(RootBlock).size());
        EXPECT_EQ(RootBlock->Statements.front(), InitFlag);
        Moved.patchReturnTransfer(hir::cast<HirReturnStmt>(RetStmt), ReturnTransferKind::ImplicitMove);

        const HirFuncBody* Frozen = Builder.finalizeAfterFlow(std::move(Moved));
        ASSERT_NE(Frozen, nullptr);
        EXPECT_FALSE(Moved.isValid());
        EXPECT_TRUE(Frozen->IsFinalized);
        EXPECT_EQ(Frozen->Origin, (HirOriginId{21U}));
        EXPECT_EQ(Frozen->DropFlagCount, 1U);
        ASSERT_EQ(Frozen->LocalSlots.size(), 3U);
        EXPECT_EQ(Frozen->LocalSlots[0].Kind, LocalSlotKind::SretTarget);
        EXPECT_EQ(Frozen->LocalSlots[1].Kind, LocalSlotKind::Param);
        EXPECT_EQ(Frozen->LocalSlots[2].Kind, LocalSlotKind::Param);
        ASSERT_EQ(Frozen->RootBlock->Statements.size(), 3U);
        EXPECT_EQ(Frozen->RootBlock->Statements[0]->kind(), HirStmtKind::SetDropFlag);
        EXPECT_EQ(Frozen->RootBlock->Statements[0]->origin(), (HirOriginId{23U}));
        EXPECT_EQ(Frozen->RootBlock->Statements[2]->kind(), HirStmtKind::Return);
        EXPECT_EQ(Frozen->RootBlock->Statements[2]->source(), SrcB);
        EXPECT_EQ(hir::cast<HirReturnStmt>(Frozen->RootBlock->Statements[2])->TransferKind, ReturnTransferKind::ImplicitMove);

        HirModule Module(0U, "test.mod");
        const auto OtherBody = *Frozen;
        Module.addConcreteFunction(Frozen);
        Module.addConcreteFunction(&OtherBody);
        Module.addConcreteFunction(Frozen);
        ASSERT_EQ(Module.functions().size(), 2U);
        EXPECT_EQ(Module.functions()[0], Frozen);
        EXPECT_EQ(Module.functions()[1], &OtherBody);
        EXPECT_EQ(Module.canonicalPath(), "test.mod");
    }

    // Reacquiring any statement list after each prepend must reveal the latest address, order and length.
    TEST(HirBuilderTest, DraftListsTrackGrowthBeforeAndAfterFreeze)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        HirFunctionHeader Header;
        Header.OwnerDef = DefId{0U, 1U};
        Header.Signature.ReturnType = Types.builtinVoid();
        const auto Scope = Builder.pushCleanupScope(Builder.beginFunction(Header));
        const auto* Block = Builder.buildBlock(Scope, {}, {});
        const auto* Switch = hir::cast<HirSwitchStmt>(Builder.buildSwitch(Scope, {}, Scope, nullptr, SwitchDomainKind::Scalar, SwitchExhaustiveness::Partial, {}, Block, 1U, {}));
        const auto* Loop = hir::cast<HirForClassicStmt>(Builder.buildForClassic(Scope, {}, nullptr, {}, true, Block, nullptr, 2U, {}));
        const std::array<const HirStmt*, 2> Children = {Switch, Loop};
        const auto* Root = Builder.buildBlock(Scope, Children, {});
        auto Body = Builder.sealBeforeFlow(Root);
        std::vector<const HirStmt*> Expected;
        auto Check = [&]()
        {
            EXPECT_TRUE(std::ranges::equal(Block->Statements, Expected));
            EXPECT_TRUE(std::ranges::equal(Switch->InitStmts, Expected));
            EXPECT_TRUE(std::ranges::equal(Loop->InitStmts, Expected));
        };
        for (unsigned Index = 0; Index < 32U; ++Index)
        {
            const auto* Reset = Body.buildSetDropFlag(Body.allocateStandaloneDropFlag(), false, {}, {}, {});
            Expected.insert(Expected.begin(), Reset);
            Body.prependStmtToBlock(Block, Reset);
            Body.prependStmtToSwitchInit(Switch, Reset);
            Body.prependStmtToForInit(Loop, Reset);
            Check();
        }
        EXPECT_EQ(Builder.finalizeAfterFlow(std::move(Body))->RootBlock, Root);
        Check();
    }

    // A restored body preserves disk scope numbering, header metadata and the deep copy of its signature.
    TEST(HirBuilderTest, DeserializedHeaderAndScopeOwnership)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        const auto I32 = Types.builtinInt(32U, Signedness::Signed);
        std::array<SemFuncParam, 1> Params = {SemFuncParam{I32}};
        HirFunctionHeader Header;
        Header.OwnerDef = DefId{0U, 7U};
        Header.Signature.Params = Params;
        Header.Signature.ReturnType = Types.builtinVoid();
        Header.IsCold = true;
        Header.Origin = HirOriginId{4U};
        Header.InheritedAllowLintMask = 17U;
        const CleanupScopeId ParamScope{1U};
        EXPECT_FALSE(Builder.beginDeserializedFunction(Header, 0U, ParamScope));
        EXPECT_FALSE(Builder.beginDeserializedFunction(Header, 1U, ParamScope));
        ASSERT_TRUE(Builder.beginDeserializedFunction(Header, 2U, ParamScope));
        Params[0].Type = Types.builtinBool();
        Builder.defineDeserializedCleanupScope(ParamScope, {}, CleanupScopeFlags::None, {});
        Builder.defineDeserializedCleanupScope(CleanupScopeId{0U}, ParamScope, CleanupScopeFlags::LoopBody, {});
        const auto* Root = Builder.buildBlock(CleanupScopeId{0U}, {}, {});
        const auto* Restored = Builder.finishDeserializedFunction(Root);
        ASSERT_TRUE(Restored->IsFinalized);
        EXPECT_EQ(Restored->ParamCleanupScope, ParamScope);
        ASSERT_EQ(Restored->CleanupScopes.size(), 2U);
        EXPECT_EQ(Restored->CleanupScopes[0].Parent, ParamScope);
        EXPECT_TRUE(Restored->CleanupScopes[0].IsLoopBodyScope);
        EXPECT_EQ(Restored->Origin, Header.Origin);
        EXPECT_EQ(Restored->InheritedAllowLintMask, 17U);
        EXPECT_TRUE(Restored->IsCold);
        ASSERT_EQ(Restored->Signature.Params.size(), 1U);
        EXPECT_EQ(Restored->Signature.Params[0].Type, I32);
    }

    // A shared arena and identical scope numbers do not confer ownership of another draft's mutable nodes.
    TEST(HirBuilderDeathTest, RejectsForeignRootsAndNestedPatches)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Owner(Arena, Types);
        HirBuilder Other(Arena, Types);
        HirFunctionHeader Header;
        Header.Signature.ReturnType = Types.builtinVoid();
        const auto ParamScope = Owner.beginFunction(Header);
        ASSERT_EQ(ParamScope, Other.beginFunction(Header));
        const auto Scope = Owner.pushCleanupScope(ParamScope);
        ASSERT_EQ(Scope, Other.pushCleanupScope(ParamScope));
        const auto I32 = Types.builtinInt(32U, Signedness::Signed);
        const auto* Value = Other.buildConstVal(ConstValId{1U}, I32, PlaceCategory::Rvalue, {});
        const auto* Foreign = Other.buildBlock(Scope, {}, {});
        const auto* Assign = Other.buildAssign(AssignmentMode::Update, Value, Value, I32, {}, {}, {});
        const auto* Return = Other.buildReturn(Scope, nullptr, {}, {});
        auto OtherBody = Other.sealBeforeFlow(Foreign);
        EXPECT_DEATH(Owner.sealBeforeFlow(OtherBody.rootBlock()), "");
        const auto* Nested = Owner.buildExprStmt(Owner.buildStmtExpr(Foreign, nullptr, {}), {}, {});
        for (const auto* Child : {Assign, Return, Nested})
        {
            const std::array<const HirStmt*, 1> Statements = {Child};
            const auto* Root = Owner.buildBlock(Scope, Statements, {});
            EXPECT_DEATH(Owner.sealBeforeFlow(Root), "");
        }
        const auto* Root = Owner.buildBlock(Scope, {}, {});
        auto Body = Owner.sealBeforeFlow(Root);
        const auto PrependForeign = [&]()
        {
            Body.prependStmtToBlock(Root, Return);
            Owner.finalizeAfterFlow(std::move(Body));
        };
        EXPECT_DEATH(PrependForeign(), "");
        const auto RegisterForeign = [&]()
        {
            Body.registerCleanupAction(Scope, HirCleanupAction{.Kind = CleanupActionKind::DeferStmtBlock, .DeferBody = Foreign});
            Owner.finalizeAfterFlow(std::move(Body));
        };
        EXPECT_DEATH(RegisterForeign(), "");
        ASSERT_NE(Owner.finalizeAfterFlow(std::move(Body)), nullptr);
        ASSERT_TRUE(Owner.beginDeserializedFunction(Header, 2U, ParamScope));
        Owner.defineDeserializedCleanupScope(ParamScope, {}, CleanupScopeFlags::None, {});
        Owner.defineDeserializedCleanupScope(Scope, ParamScope, CleanupScopeFlags::None, {});
        EXPECT_EQ(Owner.finishDeserializedFunction(Foreign), nullptr);
        ASSERT_TRUE(Owner.beginDeserializedFunction(Header, 2U, ParamScope));
        Owner.defineDeserializedCleanupScope(ParamScope, {}, CleanupScopeFlags::None, {});
        Owner.defineDeserializedCleanupScope(Scope, ParamScope, CleanupScopeFlags::None, {});
        const auto* Local = Owner.buildBlock(Scope, {}, {});
        ASSERT_NE(Owner.finishDeserializedFunction(Local), nullptr);
    }

    // Both normal and restored calls require every evaluated argument to occur in exactly one mapping.
    TEST(HirBuilderDeathTest, CallMappingsPartitionEvaluationOrder)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        HirFunctionHeader Header;
        Header.Signature.ReturnType = Types.builtinVoid();
        const auto Scope = Builder.beginFunction(Header);
        const auto I32 = Types.builtinInt(32U, Signedness::Signed);
        const auto* Value = Builder.buildConstVal(ConstValId{1U}, I32, PlaceCategory::Rvalue, {});
        const std::array<const HirExpr*, 2> Args = {Value, Value};
        const std::array<std::uint32_t, 2> Duplicate = {1U, 1U};
        const std::array<std::uint32_t, 1> One = {1U};
        const std::array<std::uint32_t, 1> Outside = {2U};
        const std::array<std::uint32_t, 1> Zero = {0U};
        HirCallDesc Desc;
        Desc.ResultType = I32;
        Desc.Target = HirDirectCallTarget{DefId{0U, 2U}};
        Desc.OrderedEvalArgs = Args;
        Desc.ParamToEvalOrderMap = One;
        EXPECT_DEATH(Builder.buildCall(Desc), "");
        Desc.ParamToEvalOrderMap = Duplicate;
        EXPECT_DEATH(Builder.buildCall(Desc), "");
        Desc.ParamToEvalOrderMap = One;
        Desc.VariadicEvalIndices = One;
        EXPECT_DEATH(Builder.buildCall(Desc), "");
        Desc.VariadicEvalIndices = Outside;
        EXPECT_DEATH(Builder.buildCall(Desc), "");
        Builder.abandonDraft();
        ASSERT_TRUE(Builder.beginDeserializedFunction(Header, 2U, Scope));
        Builder.defineDeserializedCleanupScope(Scope, {}, CleanupScopeFlags::None, {});
        Builder.defineDeserializedCleanupScope(CleanupScopeId{1U}, Scope, CleanupScopeFlags::None, {});
        EXPECT_EQ(Builder.buildCall(Desc), nullptr);
        Desc.VariadicEvalIndices = Zero;
        const auto* Call = Builder.buildCall(Desc);
        ASSERT_NE(Call, nullptr);
        const std::array<const HirStmt*, 1> Statements = {Builder.buildExprStmt(Call, {}, {})};
        EXPECT_NE(Builder.finishDeserializedFunction(Builder.buildBlock(CleanupScopeId{1U}, Statements, {})), nullptr);
    }

    // Verify HirBuilder invariant checks terminate cleanly in all build configurations on moved-from access, double finalize, Idle builds, frozen-node patching, and OOB deserialized drop flags.
    TEST(HirBuilderDeathTest, MovedFromAccessAndDoubleFinalizeAbort)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);

        const core::SourceId Src{1U};
        const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(1U)};
        SemFuncSig Sig;
        Sig.ReturnType = Types.builtinVoid();

        EXPECT_DEATH(
            {
                const CleanupScopeId ParamScope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 1U}, .Signature = Sig, .Source = Src, .Span = Span, .Origin = HirOriginId{1U}});
                const CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope);
                const HirBlockStmt* Root = Builder.buildBlock(BodyScope, {}, Span);
                MutableHirFuncBody First = Builder.sealBeforeFlow(Root);
                MutableHirFuncBody Second(std::move(First));
                static_cast<void>(First.slotCount());
            },
            "");

        EXPECT_DEATH(
            {
                const CleanupScopeId ParamScope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 2U}, .Signature = Sig, .Source = Src, .Span = Span, .Origin = HirOriginId{2U}});
                const CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope);
                const HirBlockStmt* Root = Builder.buildBlock(BodyScope, {}, Span);
                MutableHirFuncBody Handle = Builder.sealBeforeFlow(Root);
                static_cast<void>(Builder.finalizeAfterFlow(std::move(Handle)));
                static_cast<void>(Builder.finalizeAfterFlow(std::move(Handle)));
            },
            "");

        EXPECT_DEATH(
            {
                static_cast<void>(Builder.buildUnreachable(Span));
            },
            "");

        auto PatchFrozenAssign = [&]()
        {
            const TypeId I32 = Types.builtinInt(32U, Signedness::Signed);
            const CleanupScopeId ParamScope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 3U}, .Signature = Sig, .Source = Src, .Span = Span});
            const LocalSlotId Slot = Builder.allocateSlot(HirSlotDesc{.Kind = LocalSlotKind::LocalVar, .Type = I32, .Mutability = Qualifier::Mut, .BindingKind = SlotBindingKind::Value, .Span = Span});
            const HirExpr* Ref = Builder.buildSlotRef(Slot, I32, PlaceCategory::MutablePlace, Span);
            const auto* FrozenAssign = hir::cast<HirAssignStmt>(Builder.buildAssign(AssignmentMode::Update, Ref, Ref, I32, {}, {}, Span));
            const std::array<const HirStmt*, 1> Stmts = {FrozenAssign};
            const HirBlockStmt* RootA = Builder.buildBlock(Builder.pushCleanupScope(ParamScope), Stmts, Span);
            static_cast<void>(Builder.finalizeAfterFlow(Builder.sealBeforeFlow(RootA)));

            const CleanupScopeId ParamScopeB = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 4U}, .Signature = Sig, .Source = Src, .Span = Span});
            const HirBlockStmt* RootB = Builder.buildBlock(Builder.pushCleanupScope(ParamScopeB), {}, Span);
            MutableHirFuncBody BodyB = Builder.sealBeforeFlow(RootB);
            BodyB.patchAssignStmt(FrozenAssign, AssignmentMode::Update, {}, {});
        };
        EXPECT_DEATH(PatchFrozenAssign(), "");

        auto BindOobDropFlag = [&]()
        {
            HirFunctionHeader Header;
            Header.OwnerDef = DefId{0U, 5U};
            Header.Signature = Sig;
            if (Builder.beginDeserializedFunction(Header, 1U, CleanupScopeId{0U}))
            {
                const LocalSlotId Slot = Builder.allocateSlot(HirSlotDesc{.Kind = LocalSlotKind::LocalVar, .Type = Types.builtinBool(), .Mutability = Qualifier::Mut, .BindingKind = SlotBindingKind::Value, .Span = Span});
                Builder.setDeserializedDropFlagCount(1U);
                Builder.bindDeserializedSlotDropFlag(Slot, DropFlagId{1U});
            }
        };
        EXPECT_DEATH(BindOobDropFlag(), "");

        auto DeserializeUndeterminedAssign = [&]()
        {
            HirFunctionHeader Header;
            Header.OwnerDef = DefId{0U, 6U};
            Header.Signature = Sig;
            if (Builder.beginDeserializedFunction(Header, 1U, CleanupScopeId{0U}))
            {
                const TypeId I32 = Types.builtinInt(32U, Signedness::Signed);
                const LocalSlotId Slot = Builder.allocateSlot(HirSlotDesc{.Kind = LocalSlotKind::LocalVar, .Type = I32, .Mutability = Qualifier::Mut, .BindingKind = SlotBindingKind::Value, .Span = Span});
                const HirExpr* Ref = Builder.buildSlotRef(Slot, I32, PlaceCategory::MutablePlace, Span);
                static_cast<void>(Builder.buildAssign(AssignmentMode::Undetermined, Ref, Ref, I32, {}, {}, Span));
            }
        };
        EXPECT_DEATH(DeserializeUndeterminedAssign(), "");
    }

    // Native helper spellings and C ABI widths stay stable across 32-bit and 64-bit targets, including one-bit bool and pointer-sized usize.
    TEST(HirTargetAbiTest, NativeScalarContracts)
    {
        struct ExpectedScalar
        {
                NativeScalar Scalar;
                std::string_view WireName;
                PhysicalType::Kind Form;
                std::uint32_t Bits32;
                std::uint32_t Bits64;
        };

        using Form = PhysicalType::Kind;
        constexpr ExpectedScalar Expected[] = {
            {NativeScalar::Void, "void", Form::Void, 0U, 0U},
            {NativeScalar::Bool, "bool", Form::Integer, 1U, 1U},
            {NativeScalar::Pointer, "ptr", Form::Pointer, 32U, 64U},
            {NativeScalar::USize, "usize", Form::Integer, 32U, 64U},
            {NativeScalar::U8, "u8", Form::Integer, 8U, 8U},
            {NativeScalar::I32, "i32", Form::Integer, 32U, 32U},
            {NativeScalar::U32, "u32", Form::Integer, 32U, 32U},
            {NativeScalar::I64, "i64", Form::Integer, 64U, 64U},
            {NativeScalar::U64, "u64", Form::Integer, 64U, 64U},
            {NativeScalar::F32, "f32", Form::Float, 32U, 32U},
            {NativeScalar::F64, "f64", Form::Float, 64U, 64U},
        };

        for (const auto Arch : {target::TargetArch::X86, target::TargetArch::X86_64})
        {
            INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(Arch, target::TargetOS::Windows, "msvc"));
            for (const auto& Entry : Expected)
            {
                const auto Info = describeNativeScalar(Entry.Scalar, static_cast<std::uint32_t>(Target.pointerWidth()));
                const auto Bits = Arch == target::TargetArch::X86 ? Entry.Bits32 : Entry.Bits64;
                EXPECT_EQ(Info.WireName, Entry.WireName);
                EXPECT_EQ(Info.Form, Entry.Form) << Entry.WireName;
                EXPECT_EQ(Info.BitWidth, Bits) << Entry.WireName;

                const NativeSignature Signature{AbiKind::C, Entry.Scalar};
                PhysicalFuncAbi Physical;
                Physical.CallingConv = AbiKind::C;
                Physical.ReturnRole = Entry.Form == Form::Void ? LoweredReturnRole::Void : LoweredReturnRole::DirectScalarOrPtr;
                Physical.ReturnType.Form = Entry.Form;
                Physical.ReturnType.BitWidth = Entry.Form == Form::Pointer ? 0U : Bits;
                Physical.ReturnAttrs.ZeroExt = Entry.Scalar == NativeScalar::Bool || (Entry.Scalar == NativeScalar::U8 && Arch == target::TargetArch::X86);
                EXPECT_TRUE(Signature.matches(Physical, Target)) << Entry.WireName;
                if (Entry.Form == Form::Integer || Entry.Form == Form::Float)
                {
                    ++Physical.ReturnType.BitWidth;
                    EXPECT_FALSE(Signature.matches(Physical, Target)) << Entry.WireName;
                }
            }
        }
    }

    // ffi-link-symbol. Every decorated runtime symbol must identify its own entry, including targets with a C underscore prefix.
    TEST(HirTargetAbiTest, RuntimeEntriesRoundTripAcrossTargets)
    {
        static constexpr const RuntimeEntry* Entries[] = {
#define INK_RUNTIME_ENTRY(Id, ...) &runtime::Id,
#include "ink/hir/runtime_entries.def"
#undef INK_RUNTIME_ENTRY
        };
        EXPECT_TRUE(runtime::Trap.NoReturn);
        EXPECT_EQ(runtime::TaskPollChild.Signature.paramCount(), 5U);
        EXPECT_EQ(runtime::TaskPollChild.Signature.Params[3], NativeScalar::U8);
        for (const auto Arch : target::allTargetArches())
        {
            const auto Width = target::defaultPointerWidth(Arch).value_or(target::PointerWidth::Bits64);
            for (const auto OS : target::allTargetOSes())
            {
                INK_ASSERT_OK_AND_ASSIGN(const auto Target, target::TargetContext::tryCreate(Width, target::ByteOrder::LittleEndian, Arch, OS));
                for (const auto* Entry : Entries)
                {
                    const auto Decorated = Target.decorateExternalSymbol(Entry->SymbolName, toCallingConvention(Entry->Signature.Abi), true);
                    EXPECT_EQ(runtime::findEntry(Target, Decorated), Entry) << Decorated;
                }
            }
        }
    }

    // Verify TargetAbiClassifier scalar classification across Win64, SysV AMD64, Win32 fastcall, and TargetHelperTable Win32 shift/contract stability without LLVM.
    TEST(HirTargetAbiTest, ScalarAbiClassificationAcrossTargets)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Win64, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        TypeTable Win64Types(Arena, Win64);
        LayoutTable Win64Layouts(Arena, Win64Types);
        const TargetAbiClassifier Win64Classifier(Win64Types, Win64Layouts);

        const std::array<SemFuncParam, 2> Win64Params = {SemFuncParam{Win64Types.builtinBool()}, SemFuncParam{Win64Types.builtinInt(8U, Signedness::Signed)}};
        SemFuncSig Win64CSig;
        Win64CSig.Abi = AbiKind::C;
        Win64CSig.Params = Win64Params;
        Win64CSig.ReturnType = Win64Types.builtinBool();
        const auto Win64Abi = Win64Classifier.classifyFunctionSignature(Win64CSig, false);
        ASSERT_TRUE(Win64Abi);
        EXPECT_EQ(Win64Abi->ReturnRole, LoweredReturnRole::DirectScalarOrPtr);
        EXPECT_EQ(Win64Abi->ReturnType.BitWidth, 1U);
        EXPECT_TRUE(Win64Abi->ReturnAttrs.ZeroExt);
        ASSERT_EQ(Win64Abi->Params.size(), 2U);
        EXPECT_TRUE(Win64Abi->Params[0].ZeroExt);
        EXPECT_FALSE(Win64Abi->Params[1].SignExt);
        // Non-variadic call signature must reject trailing promoted variadic arguments.
        const std::array<TypeId, 1> ExtraVar = {Win64Types.builtinInt(32U, Signedness::Signed)};
        EXPECT_FALSE(Win64Classifier.classifyCallSignature(Win64CSig, false, ExtraVar).has_value());

        INK_ASSERT_OK_AND_ASSIGN(const auto Win32, makeTarget(target::TargetArch::X86, target::TargetOS::Windows, "msvc"));
        TypeTable Win32Types(Arena, Win32);
        LayoutTable Win32Layouts(Arena, Win32Types);
        const TargetAbiClassifier Win32Classifier(Win32Types, Win32Layouts);

        const std::array<SemFuncParam, 3> FastParams = {SemFuncParam{Win32Types.builtinInt(32U, Signedness::Signed)}, SemFuncParam{Win32Types.builtinInt(16U, Signedness::Signed)}, SemFuncParam{Win32Types.builtinInt(32U, Signedness::Signed)}};
        SemFuncSig FastSig;
        FastSig.Abi = AbiKind::FastCall;
        FastSig.Params = FastParams;
        FastSig.ReturnType = Win32Types.builtinInt(32U, Signedness::Signed);
        const auto FastAbi = Win32Classifier.classifyFunctionSignature(FastSig, false);
        ASSERT_TRUE(FastAbi);
        EXPECT_EQ(FastAbi->Win32ParamStackBytes, 12ULL);
        ASSERT_EQ(FastAbi->Params.size(), 3U);
        EXPECT_TRUE(FastAbi->Params[0].InReg);
        EXPECT_TRUE(FastAbi->Params[1].InReg);
        EXPECT_TRUE(FastAbi->Params[1].SignExt);
        EXPECT_FALSE(FastAbi->Params[2].InReg);

        INK_ASSERT_OK_AND_ASSIGN(const auto SysV, makeTarget(target::TargetArch::X86_64, target::TargetOS::Linux, "gnu"));
        TypeTable SysVTypes(Arena, SysV);
        LayoutTable SysVLayouts(Arena, SysVTypes);
        const TargetAbiClassifier SysVClassifier(SysVTypes, SysVLayouts);
        const auto I8 = SysVTypes.builtinInt(8U, Signedness::Signed);
        const auto U16 = SysVTypes.builtinInt(16U, Signedness::Unsigned);
        const std::array<SemFuncParam, 2> Params = {SemFuncParam{I8}, SemFuncParam{U16}};
        SemFuncSig Sig;
        Sig.Abi = AbiKind::C;
        Sig.IsCVariadic = true;
        Sig.Params = Params;
        Sig.ReturnType = I8;
        const auto Definition = SysVClassifier.classifyFunctionSignature(Sig, false);
        ASSERT_TRUE(Definition);
        EXPECT_TRUE(Definition->ReturnAttrs.SignExt);
        ASSERT_EQ(Definition->Params.size(), 2U);
        EXPECT_TRUE(Definition->Params[0].SignExt);
        EXPECT_TRUE(Definition->Params[1].ZeroExt);
        const std::array<TypeId, 1> Promoted = {SysVTypes.builtinInt(32U, Signedness::Signed)};
        for (auto Tail : {std::span<const TypeId>{}, std::span<const TypeId>(Promoted)})
        {
            const auto Call = SysVClassifier.classifyCallSignature(Sig, false, Tail);
            ASSERT_TRUE(Call);
            EXPECT_TRUE(Call->Fixed.ReturnAttrs.SignExt);
            ASSERT_EQ(Call->Fixed.Params.size(), 2U);
            EXPECT_TRUE(Call->Fixed.Params[0].SignExt);
            EXPECT_TRUE(Call->Fixed.Params[1].ZeroExt);
            ASSERT_EQ(Call->VariadicMappings.size(), Tail.size());
            if (!Tail.empty())
            {
                EXPECT_EQ(Call->VariadicMappings.front().FirstPhysicalArgIndex, 2U);
            }
        }

        const auto Memcpy = TargetHelperTable::findHelper(Win64, "memcpy");
        ASSERT_TRUE(Memcpy.has_value());
        EXPECT_EQ(compilerSupportLibraryName(Memcpy->ProviderLibrary), "crt");
        EXPECT_FALSE(TargetHelperTable::findHelper(Win64, "__nonexistent_helper").has_value());
        // Win32 MSVC 64-bit shift helpers, FastCall security cookie decoration, freestanding TargetOS::None, and distinct physical contract bytes.
        EXPECT_TRUE(TargetHelperTable::findHelper(Win32, "__allshl").has_value());
        EXPECT_TRUE(TargetHelperTable::findHelper(Win32, "__allshr").has_value());
        EXPECT_TRUE(TargetHelperTable::findHelper(Win32, "__aullshr").has_value());
        const auto Win32Cookie = TargetHelperTable::findHelper(Win32, "@__security_check_cookie@4");
        ASSERT_TRUE(Win32Cookie.has_value());
        EXPECT_EQ(Win32Cookie->Signature.Abi, AbiKind::FastCall);
        EXPECT_FALSE(TargetHelperTable::findHelper(Win32, "___security_check_cookie").has_value());
        INK_ASSERT_OK_AND_ASSIGN(const auto Freestanding, makeTarget(target::TargetArch::RiscV64, target::TargetOS::None, ""));
        EXPECT_TRUE(TargetHelperTable::findHelper(Freestanding, "memcpy").has_value());
        EXPECT_FALSE(TargetHelperTable::findHelper(Freestanding, "bzero").has_value());
        EXPECT_FALSE(TargetHelperTable::findHelper(Freestanding, "bcmp").has_value());
        // Invalid ReturnType must be rejected instead of silently treated as Void.
        SemFuncSig InvalidRetSig;
        InvalidRetSig.Abi = AbiKind::Ink;
        EXPECT_FALSE(Win64Classifier.classifyFunctionSignature(InvalidRetSig, false).has_value());
        // Interface slot classification rejects non-Ink ABIs; Win32 param stack bytes count valid ReceiverType.
        SemFuncSig NonInkIfaceSig;
        NonInkIfaceSig.Abi = AbiKind::C;
        NonInkIfaceSig.ReturnType = Win64Types.builtinVoid();
        EXPECT_FALSE(Win64Classifier.classifyInterfaceSlotSignature(NonInkIfaceSig).has_value());
        SemFuncSig Win32MethodSig;
        Win32MethodSig.Abi = AbiKind::StdCall;
        Win32MethodSig.ReceiverType = Win32Types.internPointer(Win32Types.builtinInt(32U, Signedness::Signed), Qualifier::Mut);
        const std::array<SemFuncParam, 1> Win32MethodParams = {SemFuncParam{Win32Types.builtinInt(64U, Signedness::Signed)}};
        Win32MethodSig.Params = Win32MethodParams;
        Win32MethodSig.ReturnType = Win32Types.builtinVoid();
        const auto MethodStackBytes = computeWin32ParamStackBytes(Win32Types, Win32Layouts, Win32MethodSig);
        ASSERT_TRUE(MethodStackBytes.has_value());
        EXPECT_EQ(*MethodStackBytes, 12U);
        const auto Win64Contract = TargetHelperTable::encodeHelperPhysicalContract(Win64, *Memcpy);
        const auto SysVContract = TargetHelperTable::encodeHelperPhysicalContract(SysV, *Memcpy);
        EXPECT_FALSE(Win64Contract.empty());
        EXPECT_EQ(Win64Contract[0], 0x03U);
        EXPECT_NE(Win64Contract, SysVContract);
    }

    // NominalInstance registers generic type arguments in the dependency graph, findNominal resolves O(1), IsInterface skips target layout, IsClass requires in-place storage, and storeNominalInfo cascades dependent layout invalidation.
    TEST(HirTypeAndLayoutTest, NominalInstanceDependencyInvalidationAndExplicitNominalKindFlags)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        TypeTable Types(Arena, Target);
        LayoutTable Layouts(Arena, Types);

        const TypeId Inner = Types.internNominal(DefId{1U, 100U}, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        const TypeId InterfaceTy = Types.internNominal(DefId{1U, 101U}, TypeFlags::IsInterface);
        const TypeId ClassTy = Types.internNominal(DefId{1U, 102U}, TypeFlags::IsClass);
        EXPECT_FALSE(Types.requiresTargetLayout(InterfaceTy));
        EXPECT_TRUE(Types.requiresTargetLayout(ClassTy));
        EXPECT_TRUE(requiresInPlaceStorage(Types, Layouts, ClassTy));
        EXPECT_EQ(Types.findNominal(DefId{1U, 100U}), Inner);
        EXPECT_EQ(Types.findNominal(DefId{1U, 999U}), std::nullopt);

        const std::array<GenericArg, 1> Args = {GenericArg::makeType(Inner)};
        MonomorphKey Key;
        Key.TemplateDef = DefId{1U, 200U};
        Key.CanonicalArgs = Args;
        const TypeId BoxOfInner = Types.internNominalInstance(DefId{1U, 200U}, Key, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        EXPECT_EQ(Types.findNominal(DefId{1U, 200U}, &Key), BoxOfInner);

        TypeLayout InnerLayout;
        InnerLayout.ByteSize = 8U;
        InnerLayout.ByteAlign = 8U;
        Layouts.storeLayout(Inner, InnerLayout);
        TypeLayout BoxLayout;
        BoxLayout.ByteSize = 8U;
        BoxLayout.ByteAlign = 8U;
        Layouts.storeLayout(BoxOfInner, BoxLayout);
        const std::uint64_t GenBefore = Layouts.generation();

        NominalTypeInfo UpdatedInner;
        Layouts.storeNominalInfo(Inner, UpdatedInner);
        EXPECT_GT(Layouts.generation(), GenBefore);
        EXPECT_EQ(Layouts.findLayout(Inner), nullptr);
        EXPECT_EQ(Layouts.findLayout(BoxOfInner), nullptr);
    }

    // HirBuilder aborts on unpatched Undetermined assignments, incomplete deserialized cleanup scopes, and beginFunction re-entry during FlowPatching.
    TEST(HirBuilderDeathTest, FreezeInvariantsAndFlowPatchingReentryAbort)
    {
        HirArena Arena;
        INK_ASSERT_OK_AND_ASSIGN(const auto Target, makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc"));
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(1U)};
        SemFuncSig Sig;
        Sig.ReturnType = Types.builtinVoid();

        auto UnpatchedAssign = [&]()
        {
            const TypeId I32 = Types.builtinInt(32U, Signedness::Signed);
            const CleanupScopeId Scope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 10U}, .Signature = Sig, .Span = Span});
            const LocalSlotId Slot = Builder.allocateSlot(HirSlotDesc{.Kind = LocalSlotKind::LocalVar, .Type = I32, .Mutability = Qualifier::Mut, .BindingKind = SlotBindingKind::Value, .Span = Span});
            const HirExpr* Ref = Builder.buildSlotRef(Slot, I32, PlaceCategory::MutablePlace, Span);
            const HirStmt* Unpatched = Builder.buildAssign(AssignmentMode::Undetermined, Ref, Ref, I32, {}, {}, Span);
            const std::array<const HirStmt*, 1> Stmts = {Unpatched};
            const HirBlockStmt* Root = Builder.buildBlock(Builder.pushCleanupScope(Scope), Stmts, Span);
            static_cast<void>(Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root)));
        };
        EXPECT_DEATH(UnpatchedAssign(), "");

        auto IncompleteDeserializedScopes = [&]()
        {
            HirFunctionHeader Header;
            Header.OwnerDef = DefId{0U, 11U};
            Header.Signature = Sig;
            if (Builder.beginDeserializedFunction(Header, 3U, CleanupScopeId{0U}))
            {
                Builder.defineDeserializedCleanupScope(CleanupScopeId{0U}, {}, CleanupScopeFlags::None, {});
                Builder.defineDeserializedCleanupScope(CleanupScopeId{1U}, CleanupScopeId{0U}, CleanupScopeFlags::None, {});
                const HirBlockStmt* Root = Builder.buildBlock(CleanupScopeId{1U}, {}, Span);
                static_cast<void>(Builder.finishDeserializedFunction(Root));
            }
        };
        EXPECT_DEATH(IncompleteDeserializedScopes(), "");

        auto ReenterDuringFlowPatching = [&]()
        {
            const CleanupScopeId Scope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 12U}, .Signature = Sig, .Span = Span});
            const HirBlockStmt* Root = Builder.buildBlock(Builder.pushCleanupScope(Scope), {}, Span);
            MutableHirFuncBody Active = Builder.sealBeforeFlow(Root);
            static_cast<void>(Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 13U}, .Signature = Sig, .Span = Span}));
        };
        EXPECT_DEATH(ReenterDuringFlowPatching(), "");
    }

    // Interning owns each level of a nested argument pack, including empty packs between siblings.
    TEST(HirTypeTableTest, NestedPacksRetainTheirElementsAndOrder)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        std::array Inner = {GenericArg::makeType(Types.builtinBool())};
        std::array Outer = {GenericArg::makePack(Inner), GenericArg::makePack({}), GenericArg::makeType(Types.builtinChar())};
        std::array Args = {GenericArg::makePack(Outer)};
        const auto* Key = Types.internMonomorphKey(MonomorphKey{.TemplateDef = DefId{0U, 1U}, .CanonicalArgs = Args});
        Inner[0] = {};
        Outer[0] = {};
        Args[0] = {};

        ASSERT_EQ(Key->CanonicalArgs.size(), 1U);
        const auto Pack = Key->CanonicalArgs.front().packElements();
        ASSERT_EQ(Pack.size(), 3U);
        ASSERT_EQ(Pack[0].packElements().size(), 1U);
        EXPECT_EQ(Pack[0].packElements().front().typeArg(), Types.builtinBool());
        EXPECT_TRUE(Pack[1].isPack());
        EXPECT_TRUE(Pack[1].packElements().empty());
        EXPECT_EQ(Pack[2].typeArg(), Types.builtinChar());
    }

    // Assignment updates and temporary cleanup paths must not borrow the caller's nested arrays.
    TEST(HirBuilderTest, AssignmentOwnsNestedUpdatesAndPartialMoveSteps)
    {
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        HirFunctionHeader Header;
        Header.OwnerDef = DefId{0U, 1U};
        Header.Signature.ReturnType = Types.builtinVoid();
        const auto Scope = Builder.pushCleanupScope(Builder.beginFunction(Header));
        const auto Type = Types.internArray(Types.builtinBool(), 4U);
        const auto Slot = Builder.allocateSlot(HirSlotDesc{.Kind = LocalSlotKind::LocalVar, .Type = Type, .Mutability = Qualifier::Mut});
        const auto* Place = Builder.buildSlotRef(Slot, Type, PlaceCategory::MutablePlace, {});
        std::array Steps = {PartialMoveStep{.Kind = PartialMoveStepKind::ConstArrayIndex, .ConstArrayIndex = 2U}};
        std::array Paths = {PartialMovePath{Steps}};
        std::array Temps = {StmtTemporaryCleanup{Slot, {}, Paths}};
        std::array Leaves = {AssignmentUpdate{.Kind = AssignmentUpdateKind::BuiltinCopy}};
        std::array Updates = {AssignmentUpdate{.Kind = AssignmentUpdateKind::Elementwise, .Elements = Leaves}};
        AssignmentPlan Plan;
        Plan.Update = AssignmentUpdate{.Kind = AssignmentUpdateKind::Elementwise, .Elements = Updates};
        const auto* Assign = hir::cast<HirAssignStmt>(Builder.buildAssign(AssignmentMode::Update, Place, Place, Type, Plan, Temps, {}));
        const std::array<const HirStmt*, 1> Statements = {Assign};
        const auto* Root = Builder.buildBlock(Scope, Statements, {});
        Steps[0].ConstArrayIndex = 0U;
        Paths[0] = {};
        Temps[0] = {};
        Leaves[0] = {};
        Updates[0] = {};
        ASSERT_NE(Builder.finalizeAfterFlow(Builder.sealBeforeFlow(Root)), nullptr);

        ASSERT_EQ(Assign->Plan.Update.Elements.size(), 1U);
        const auto CopiedLeaves = Assign->Plan.Update.Elements.front().Elements;
        ASSERT_EQ(CopiedLeaves.size(), 1U);
        EXPECT_EQ(CopiedLeaves.front().Kind, AssignmentUpdateKind::BuiltinCopy);
        ASSERT_EQ(Assign->StmtTemporaries.size(), 1U);
        const auto Exclusions = Assign->StmtTemporaries.front().PartialMoveExclusions;
        ASSERT_EQ(Exclusions.size(), 1U);
        ASSERT_EQ(Exclusions.front().Steps.size(), 1U);
        EXPECT_EQ(Exclusions.front().Steps.front().ConstArrayIndex, 2U);
    }

    // Verifies RISC-V external C ABI scalar extensions (including RV64 u32 SignExt), hard-float struct flattening ({double, double} and {double, i32}), quota exhaustion fallback without deducting speculative quota, independent return quotas, soft-float ILP32/LP64 integer fallback, and variadic tail integer classification across all four ABIs (ilp32, ilp32d, lp64, lp64d).
    TEST(HirTypeAndLayoutTest, RiscVExternalCAbiAllFourAbis)
    {
        auto MakeRiscVTarget = [](target::TargetArch Arch, std::string_view AbiFlag) -> target::TargetContext
        {
            target::TargetContextMetadata Meta;
            Meta.AbiEnvironment = "gnu";
            Meta.AbiFlags = {std::string(AbiFlag)};
            if (AbiFlag == "ilp32d" || AbiFlag == "lp64d")
            {
                Meta.EnabledFeatures = {"d", "f"};
            }
            auto Res = target::TargetContext::tryCreate(Arch, target::TargetOS::Linux, target::ByteOrder::LittleEndian, true, std::move(Meta));
            EXPECT_TRUE(Res.has_value());
            return *Res;
        };

        const auto Ilp32 = MakeRiscVTarget(target::TargetArch::RiscV32, "ilp32");
        const auto Ilp32d = MakeRiscVTarget(target::TargetArch::RiscV32, "ilp32d");
        const auto Lp64 = MakeRiscVTarget(target::TargetArch::RiscV64, "lp64");
        const auto Lp64d = MakeRiscVTarget(target::TargetArch::RiscV64, "lp64d");

        // 1. Scalar extensions across RV32 and RV64 (including RV64 u32 SignExt!).
        EXPECT_TRUE(scalarExtension(Ilp32, AbiKind::C, SemTypeKind::Bool, 1U).ZeroExt);
        EXPECT_TRUE(scalarExtension(Ilp32, AbiKind::C, SemTypeKind::Int, 16U).SignExt);
        EXPECT_TRUE(scalarExtension(Ilp32, AbiKind::C, SemTypeKind::UInt, 16U).ZeroExt);
        EXPECT_FALSE(scalarExtension(Ilp32, AbiKind::C, SemTypeKind::UInt, 32U).SignExt);
        EXPECT_FALSE(scalarExtension(Ilp32, AbiKind::C, SemTypeKind::UInt, 32U).ZeroExt);

        EXPECT_TRUE(scalarExtension(Lp64, AbiKind::C, SemTypeKind::Bool, 1U).ZeroExt);
        EXPECT_TRUE(scalarExtension(Lp64, AbiKind::C, SemTypeKind::UInt, 16U).ZeroExt);
        EXPECT_TRUE(scalarExtension(Lp64, AbiKind::C, SemTypeKind::UInt, 32U).SignExt);
        EXPECT_FALSE(scalarExtension(Lp64, AbiKind::C, SemTypeKind::UInt, 32U).ZeroExt);
        EXPECT_TRUE(scalarExtension(Lp64, AbiKind::C, SemTypeKind::Int, 32U).SignExt);
        EXPECT_FALSE(scalarExtension(Lp64, AbiKind::C, SemTypeKind::UInt, 64U).SignExt);
        EXPECT_FALSE(scalarExtension(Lp64, AbiKind::C, SemTypeKind::UInt, 64U).ZeroExt);

        auto BuildPairAndMixedTypes = [](HirArena& Arena, TypeTable& Types, LayoutTable& Layouts, TypeId& DoublePairOut, TypeId& DoubleIntOut)
        {
            const TypeId F64 = Types.builtinFloat(64U);
            const TypeId I32 = Types.builtinInt(32U, Signedness::Signed);

            DoublePairOut = Types.internNominal(DefId{1U, 10U}, TypeFlags::IsFfiSafe | TypeFlags::HasTrivialDrop);
            std::array<FieldLayout, 2> PairFields = {
                FieldLayout{DefId{1U, 11U}, DoublePairOut, core::NAME_None, F64, 0U, 8U, 8U},
                FieldLayout{DefId{1U, 12U}, DoublePairOut, core::NAME_None, F64, 8U, 8U, 8U},
            };
            TypeLayout PairLay;
            PairLay.Type = DoublePairOut;
            PairLay.ByteSize = 16U;
            PairLay.ByteAlign = 8U;
            PairLay.RequiredAlign = 1U;
            PairLay.IsReprC = true;
            PairLay.Fields = Arena.copySlice(std::span<const FieldLayout>(PairFields));
            Layouts.storeLayout(DoublePairOut, PairLay);

            DoubleIntOut = Types.internNominal(DefId{1U, 20U}, TypeFlags::IsFfiSafe | TypeFlags::HasTrivialDrop);
            std::array<FieldLayout, 2> MixedFields = {
                FieldLayout{DefId{1U, 21U}, DoubleIntOut, core::NAME_None, F64, 0U, 8U, 8U},
                FieldLayout{DefId{1U, 22U}, DoubleIntOut, core::NAME_None, I32, 8U, 4U, 4U},
            };
            TypeLayout MixedLay;
            MixedLay.Type = DoubleIntOut;
            MixedLay.ByteSize = 16U;
            MixedLay.ByteAlign = 8U;
            MixedLay.RequiredAlign = 1U;
            MixedLay.IsReprC = true;
            MixedLay.Fields = Arena.copySlice(std::span<const FieldLayout>(MixedFields));
            Layouts.storeLayout(DoubleIntOut, MixedLay);
        };

        // 2. ILP32D: { double, double } passes as 2 direct f64 params & returns { double, double }; after 8 doubles, param falls back to IndirectCallerCopyPtr while return stays direct!
        {
            HirArena Arena;
            TypeTable Types(Arena, Ilp32d);
            LayoutTable Layouts(Arena, Types);
            TypeId DoublePair;
            TypeId DoubleInt;
            BuildPairAndMixedTypes(Arena, Types, Layouts, DoublePair, DoubleInt);
            TargetAbiClassifier Cls(Types, Layouts);

            std::array<SemFuncParam, 1> OnePair = {SemFuncParam{DoublePair}};
            SemFuncSig DirectSig;
            DirectSig.Abi = AbiKind::C;
            DirectSig.Params = OnePair;
            DirectSig.ReturnType = DoublePair;
            const auto DirectAbi = Cls.classifyFunctionSignature(DirectSig, false);
            ASSERT_TRUE(DirectAbi.has_value());
            EXPECT_EQ(DirectAbi->ReturnRole, LoweredReturnRole::DirectAggregate);
            ASSERT_EQ(DirectAbi->ReturnType.Elements.size(), 2U);
            EXPECT_EQ(DirectAbi->ReturnType.Elements[0].Form, PhysicalType::Kind::Float);
            EXPECT_EQ(DirectAbi->ReturnType.Elements[1].Form, PhysicalType::Kind::Float);
            ASSERT_EQ(DirectAbi->Params.size(), 2U);
            EXPECT_EQ(DirectAbi->Params[0].Role, LoweredParamRole::DirectAggregate);
            EXPECT_EQ(DirectAbi->Params[0].Type.Form, PhysicalType::Kind::Float);
            EXPECT_EQ(DirectAbi->Params[1].Type.Form, PhysicalType::Kind::Float);

            // Exhaust 8 FP regs before DoublePair -> param spills to IndirectCallerCopyPtr, return STILL uses independent return quota!
            const TypeId F64 = Types.builtinFloat(64U);
            std::array<SemFuncParam, 9> ManyFloats = {
                SemFuncParam{F64},
                SemFuncParam{F64},
                SemFuncParam{F64},
                SemFuncParam{F64},
                SemFuncParam{F64},
                SemFuncParam{F64},
                SemFuncParam{F64},
                SemFuncParam{F64},
                SemFuncParam{DoublePair},
            };
            SemFuncSig SpillSig;
            SpillSig.Abi = AbiKind::C;
            SpillSig.Params = ManyFloats;
            SpillSig.ReturnType = DoublePair;
            const auto SpillAbi = Cls.classifyFunctionSignature(SpillSig, false);
            ASSERT_TRUE(SpillAbi.has_value());
            EXPECT_EQ(SpillAbi->ReturnRole, LoweredReturnRole::DirectAggregate);
            ASSERT_EQ(SpillAbi->Params.size(), 9U);
            EXPECT_EQ(SpillAbi->Params[8].Role, LoweredParamRole::IndirectCallerCopyPtr);

            // Mixed { double, i32 } passes as (f64, i32) with no signext/zeroext on aggregate slot, and as variadic tail falls back to IndirectCallerCopyPtr on RV32 (16 bytes > 2*4)!
            std::array<SemFuncParam, 1> MixedFixed = {SemFuncParam{DoubleInt}};
            SemFuncSig MixedSig;
            MixedSig.Abi = AbiKind::C;
            MixedSig.IsCVariadic = true;
            MixedSig.Params = MixedFixed;
            MixedSig.ReturnType = DoubleInt;
            std::array<TypeId, 1> VarTail = {DoubleInt};
            const auto CallAbi = Cls.classifyCallSignature(MixedSig, false, VarTail);
            ASSERT_TRUE(CallAbi.has_value());
            EXPECT_EQ(CallAbi->Fixed.ReturnRole, LoweredReturnRole::DirectAggregate);
            ASSERT_EQ(CallAbi->Fixed.Params.size(), 2U);
            EXPECT_EQ(CallAbi->Fixed.Params[0].Type.Form, PhysicalType::Kind::Float);
            EXPECT_EQ(CallAbi->Fixed.Params[1].Type.Form, PhysicalType::Kind::Integer);
            EXPECT_FALSE(CallAbi->Fixed.Params[1].SignExt);
            ASSERT_EQ(CallAbi->VariadicParams.size(), 1U);
            EXPECT_EQ(CallAbi->VariadicParams[0].Role, LoweredParamRole::IndirectCallerCopyPtr);
        }

        // 3. Soft-float ILP32: { double, double } (16 bytes > 8) uses IndirectSret return and IndirectCallerCopyPtr param!
        {
            HirArena Arena;
            TypeTable Types(Arena, Ilp32);
            LayoutTable Layouts(Arena, Types);
            TypeId DoublePair;
            TypeId DoubleInt;
            BuildPairAndMixedTypes(Arena, Types, Layouts, DoublePair, DoubleInt);
            TargetAbiClassifier Cls(Types, Layouts);

            std::array<SemFuncParam, 1> OnePair = {SemFuncParam{DoublePair}};
            SemFuncSig Sig;
            Sig.Abi = AbiKind::C;
            Sig.Params = OnePair;
            Sig.ReturnType = DoublePair;
            const auto Abi = Cls.classifyFunctionSignature(Sig, false);
            ASSERT_TRUE(Abi.has_value());
            EXPECT_EQ(Abi->ReturnRole, LoweredReturnRole::IndirectSret);
            ASSERT_EQ(Abi->Params.size(), 2U);
            EXPECT_EQ(Abi->Params[0].Role, LoweredParamRole::SretPointer);
            EXPECT_EQ(Abi->Params[1].Role, LoweredParamRole::IndirectCallerCopyPtr);
        }

        // 4. LP64 vs LP64D: { double, double } (16 bytes == 2*8) passes as [2 x i64] on LP64 soft-float vs (double, double) on LP64D hard-float!
        {
            HirArena Arena;
            TypeTable Types(Arena, Lp64);
            LayoutTable Layouts(Arena, Types);
            TypeId DoublePair;
            TypeId DoubleInt;
            BuildPairAndMixedTypes(Arena, Types, Layouts, DoublePair, DoubleInt);
            TargetAbiClassifier Cls(Types, Layouts);

            std::array<SemFuncParam, 1> OnePair = {SemFuncParam{DoublePair}};
            SemFuncSig Sig;
            Sig.Abi = AbiKind::C;
            Sig.Params = OnePair;
            Sig.ReturnType = DoublePair;
            const auto Abi = Cls.classifyFunctionSignature(Sig, false);
            ASSERT_TRUE(Abi.has_value());
            EXPECT_EQ(Abi->ReturnRole, LoweredReturnRole::DirectAggregate);
            EXPECT_EQ(Abi->ReturnType.Form, PhysicalType::Kind::Array);
            EXPECT_EQ(Abi->ReturnType.ElementCount, 2U);
            ASSERT_EQ(Abi->Params.size(), 1U);
            EXPECT_EQ(Abi->Params[0].Type.Form, PhysicalType::Kind::Array);
            EXPECT_EQ(Abi->Params[0].Type.ElementCount, 2U);
        }
        {
            HirArena Arena;
            TypeTable Types(Arena, Lp64d);
            LayoutTable Layouts(Arena, Types);
            TypeId DoublePair;
            TypeId DoubleInt;
            BuildPairAndMixedTypes(Arena, Types, Layouts, DoublePair, DoubleInt);
            TargetAbiClassifier Cls(Types, Layouts);

            std::array<SemFuncParam, 1> OnePair = {SemFuncParam{DoublePair}};
            SemFuncSig Sig;
            Sig.Abi = AbiKind::C;
            Sig.Params = OnePair;
            Sig.ReturnType = DoublePair;
            const auto Abi = Cls.classifyFunctionSignature(Sig, false);
            ASSERT_TRUE(Abi.has_value());
            EXPECT_EQ(Abi->ReturnRole, LoweredReturnRole::DirectAggregate);
            ASSERT_EQ(Abi->ReturnType.Elements.size(), 2U);
            EXPECT_EQ(Abi->ReturnType.Elements[0].Form, PhysicalType::Kind::Float);
            EXPECT_EQ(Abi->ReturnType.Elements[1].Form, PhysicalType::Kind::Float);
            ASSERT_EQ(Abi->Params.size(), 2U);
            EXPECT_EQ(Abi->Params[0].Type.Form, PhysicalType::Kind::Float);
            EXPECT_EQ(Abi->Params[1].Type.Form, PhysicalType::Kind::Float);
        }
    }
} // namespace ink::hir
