#include "ink/core/name/name_pool.h"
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
#include <limits>
#include <optional>
#include <type_traits>
#include <vector>

#include <gtest/gtest.h>

namespace ink::hir
{
    namespace
    {
        target::TargetContext makeTarget(target::TargetArch Arch, target::TargetOS OS, std::string AbiEnv = "")
        {
            target::TargetContextMetadata Metadata;
            Metadata.AbiEnvironment = std::move(AbiEnv);
            auto Expected = target::TargetContext::tryCreate(Arch, OS, target::ByteOrder::LittleEndian, true, std::move(Metadata));
            EXPECT_TRUE(Expected.has_value());
            return *Expected;
        }
    } // namespace

    // Public scalar, ABI and operator lookups must agree with their defining tables on both pointer widths.
    TEST(HirTypeTableTest, BuiltinAndAbiDescriptors)
    {
        for (const auto Arch : {target::TargetArch::X86, target::TargetArch::X86_64})
        {
            HirArena Arena;
            const auto Target = makeTarget(Arch, target::TargetOS::Windows, "msvc");
            TypeTable Types(Arena, Target);
            for (const auto& Entry : BuiltinTypes)
            {
                const auto Id = Types.lookupBuiltin(Entry.Name);
                ASSERT_EQ(Id.valid(), Entry.Visible) << Entry.Name;
                if (Id.valid())
                {
                    const auto& Type = Types.get(Id);
                    EXPECT_EQ(Type.Kind, Entry.Kind);
                    EXPECT_EQ(TypeTable::builtinName(Type), Entry.Name);
                }
            }
            for (const auto& Abi : Abis)
            {
                EXPECT_EQ(describeAbi(Abi.Kind).Key, Abi.Key);
                if (!Abi.Key.empty())
                {
                    EXPECT_EQ(parseAbi(Abi.Key), Abi.Kind);
                }
            }
            EXPECT_FALSE(parseAbi("no_such_abi"));
            EXPECT_EQ(binaryOpDomain(frontend::ast::BinaryOpKind::OrElse), BinaryOpDomain::Unsupported);
            EXPECT_EQ(binaryOpDomain(frontend::ast::BinaryOpKind::LogicalAnd), BinaryOpDomain::Logical);
            EXPECT_EQ(binaryOpDomain(frontend::ast::BinaryOpKind::ShiftRight), BinaryOpDomain::Shift);
        }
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
        const target::TargetContext Target = makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc");
        auto Types = TypeTableTestAccess::withCollisions(Arena, Target);
        static_assert(std::is_constructible_v<TypeTable, HirArena&, const target::TargetContext&>);
        static_assert(!std::is_constructible_v<TypeTable, HirArena&, target::TargetContext&&>);

        const TypeId I32 = Types.builtinInt(32U, true);
        const TypeId U32 = Types.builtinInt(32U, false);
        const TypeId PtrI32 = Types.internPointer(I32, false);
        const TypeId PtrI32Again = Types.internPointer(I32, false);
        const TypeId ConstPtrI32 = Types.internPointer(I32, true);
        const TypeId PtrU32 = Types.internPointer(U32, false);
        const TypeId RefI32 = Types.internReference(I32, false);
        const TypeId ConstRefI32 = Types.internReference(I32, true);
        const TypeId SliceI32 = Types.internSlice(I32, false);
        const TypeId MutSliceI32 = Types.internSlice(I32, true);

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

    // Verify nominal flag updates propagate transitively to dependent compound types without clobbering IsFfiSafe.
    TEST(HirTypeTableTest, NominalFlagPropagationPreservesFfiSafe)
    {
        HirArena Arena;
        const target::TargetContext Target = makeTarget(target::TargetArch::X86_64, target::TargetOS::Linux, "gnu");
        TypeTable Types(Arena, Target);

        const TypeId Nominal = Types.internNominal(DefId{1U, 10U}, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        const TypeId Arr = Types.internArray(Nominal, 4U);
        const TypeId Ptr = Types.internPointer(Nominal, false);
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
    }

    // Verify MonomorphKey distinguishes ForwardModes and NominalInstance interning separates distinct instantiations.
    TEST(HirTypeTableTest, MonomorphKeyForwardModesAndNominalInstances)
    {
        HirArena Arena;
        const target::TargetContext Target = makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc");
        TypeTable Types(Arena, Target);

        const TypeId I32 = Types.builtinInt(32U, true);
        const std::array<GenericArg, 1> Args = {GenericArg{false, false, I32, {}, {}, {}}};
        const std::array<ForwardMode, 1> ModesA = {ForwardMode::MutRef};
        const std::array<ForwardMode, 1> ModesB = {ForwardMode::OwnedRvalue};

        auto* KeyA = Arena.create<MonomorphKey>();
        KeyA->TemplateDef = DefId{0U, 5U};
        KeyA->CanonicalArgs = Arena.copySlice<GenericArg>(Args);
        KeyA->ForwardModes = Arena.copySlice<ForwardMode>(ModesA);

        auto* KeyB = Arena.create<MonomorphKey>();
        KeyB->TemplateDef = DefId{0U, 5U};
        KeyB->CanonicalArgs = Arena.copySlice<GenericArg>(Args);
        KeyB->ForwardModes = Arena.copySlice<ForwardMode>(ModesB);

        EXPECT_FALSE(*KeyA == *KeyB);
        const TypeId InstA = Types.internNominalInstance(DefId{0U, 5U}, *KeyA, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        const TypeId InstB = Types.internNominalInstance(DefId{0U, 5U}, *KeyB, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);
        const TypeId InstAAgain = Types.internNominalInstance(DefId{0U, 5U}, *KeyA, TypeFlags::IsUnmanaged | TypeFlags::HasTrivialDrop);

        EXPECT_EQ(InstA, InstAAgain);
        EXPECT_NE(InstA, InstB);

        Types.bindTaskTemplate(DefId{0U, 5U});
        EXPECT_TRUE(Types.isTaskInstance(InstA));
        EXPECT_FALSE(Types.isTaskInstance(I32));
    }

    // Verify LayoutTable deep-copies slices into HirArena so destroying caller buffers leaves stored data valid and invalidateType clears all views.
    TEST(HirLayoutTableTest, DeepCopiesSlicesAndInvalidatesType)
    {
        HirArena Arena;
        const target::TargetContext Target = makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc");
        TypeTable Types(Arena, Target);
        LayoutTable Layouts(Types);

        const TypeId ClassTy = Types.internNominal(DefId{2U, 1U}, TypeFlags::None);
        const TypeId IfaceTy = Types.internNominal(DefId{2U, 2U}, TypeFlags::None);
        const TypeId I32 = Types.builtinInt(32U, true);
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

    // Verify computeWin32ParamStackBytes handles vectorcall rounding, 4 GiB parameters, and both rounding and sum overflows.
    TEST(HirLayoutTableTest, ComputeWin32ParamStackBytesAndOverflow)
    {
        HirArena Arena;
        const target::TargetContext Win64 = makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc");
        TypeTable Types(Arena, Win64);
        LayoutTable Layouts(Types);

        const TypeId I8 = Types.builtinInt(8U, true);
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
        EXPECT_EQ(computeWin32ParamStackBytes(Win64, Types, Layouts, VecSig), 16ULL);

        const std::array<SemFuncParam, 4> FourGiB = {SemFuncParam{BigStruct}, SemFuncParam{BigStruct}, SemFuncParam{BigStruct}, SemFuncParam{BigStruct}};
        SemFuncSig BigVecSig;
        BigVecSig.Abi = AbiKind::VectorCall;
        BigVecSig.Params = FourGiB;
        BigVecSig.ReturnType = Types.builtinVoid();
        EXPECT_EQ(computeWin32ParamStackBytes(Win64, Types, Layouts, BigVecSig), 4294967296ULL);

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
        EXPECT_FALSE(computeWin32ParamStackBytes(Win64, Types, Layouts, RoundOverflowSig).has_value());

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
        EXPECT_FALSE(computeWin32ParamStackBytes(Win64, Types, Layouts, SumOverflowSig).has_value());

        const TargetAbiClassifier Classifier(Types, Layouts);
        EXPECT_FALSE(Classifier.classifyFunctionSignature(RoundOverflowSig, false));
        EXPECT_FALSE(Classifier.classifyCallSignature(SumOverflowSig, false, {}));
        EXPECT_FALSE(Classifier.classifyInterfaceSlotSignature(SumOverflowSig));
        const auto Big = Classifier.classifyFunctionSignature(BigVecSig, false);
        ASSERT_TRUE(Big);
        EXPECT_EQ(Big->Win32ParamStackBytes, 4294967296ULL);

        Layouts.invalidateType(RoundOverflowStruct);
        EXPECT_FALSE(Classifier.classifyFunctionSignature(RoundOverflowSig, false));
        RoundOverflowSig.Abi = AbiKind::C;
        EXPECT_EQ(computeWin32ParamStackBytes(Win64, Types, Layouts, RoundOverflowSig), 0ULL);
        RoundOverflowSig.Abi = AbiKind::VectorCall;
        RoundOverflowSig.Params = {};
        const auto Zero = Classifier.classifyFunctionSignature(RoundOverflowSig, false);
        ASSERT_TRUE(Zero);
        EXPECT_EQ(Zero->Win32ParamStackBytes, 0U);

        // Non-Win32-decorated conventions return 0.
        SemFuncSig CSig = VecSig;
        CSig.Abi = AbiKind::C;
        EXPECT_EQ(computeWin32ParamStackBytes(Win64, Types, Layouts, CSig), 0ULL);
    }

    // Call arguments and index maps survive their temporary vectors, and dispatch exposes only the active target.
    TEST(HirBuilderTest, CallTargetsAndArgumentLifetime)
    {
        static_assert(std::is_trivially_destructible_v<HirCallPayload>);
        HirArena Arena;
        const auto Target = target::TargetContext::native();
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);
        const auto I32 = Types.builtinInt(32U, true);
        HirFunctionHeader Header;
        Header.OwnerDef = DefId{0U, 1U};
        Header.Signature.ReturnType = I32;
        const auto Scope = Builder.beginFunction(Header);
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
            Direct = static_cast<const HirCallExpr*>(Builder.buildCall(Desc));
            ASSERT_NE(Direct->OrderedEvalArgs.data(), Args.data());
            ASSERT_NE(Direct->ParamToEvalOrderMap.data(), Map.data());
            ASSERT_NE(Direct->VariadicEvalIndices.data(), Variadic.data());
        }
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
        Desc.Target = HirIndirectCallTarget{Function, true};
        EXPECT_EQ(Desc.dispatch(), HirCallDispatchKind::IndirectSingleSlotFuncPtr);
        Desc.Target = HirIndirectCallTarget{Function, false, true};
        const auto* Indirect = static_cast<const HirCallExpr*>(Builder.buildCall(Desc));
        Desc.Target = HirIntrinsicCallTarget{HirIntrinsicKind::DefaultInitElement, 0U, I32, Left};
        const auto* Intrinsic = static_cast<const HirCallExpr*>(Builder.buildCall(Desc));
        EXPECT_EQ(Indirect->dispatch(), HirCallDispatchKind::IndirectTwoSlotFunc);
        EXPECT_EQ(Indirect->directTarget(), nullptr);
        EXPECT_EQ(Indirect->calleeOrReceiver(), Function);
        ASSERT_NE(Indirect->indirectTarget(), nullptr);
        EXPECT_TRUE(Indirect->indirectTarget()->IsExplicitCalleeMove);
        EXPECT_EQ(Intrinsic->dispatch(), HirCallDispatchKind::CompilerIntrinsic);
        EXPECT_EQ(Intrinsic->calleeOrReceiver(), nullptr);
        EXPECT_EQ(Intrinsic->elementInit(), Left);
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

    // Verify manual HirBuilder construction, flow patching, freezing, origin preservation, and builder reuse after abandon.
    TEST(HirBuilderTest, ManualBuildFreezeOriginAndReuseAfterAbandon)
    {
        HirArena Arena;
        const target::TargetContext Target = makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc");
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);

        const TypeId I32 = Types.builtinInt(32U, true);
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
            const CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope, false, false);
            const HirBlockStmt* EmptyRoot = Builder.buildBlock(BodyScope, {}, Span);
            MutableHirFuncBody Abandoned = Builder.sealBeforeFlow(EmptyRoot);
            EXPECT_TRUE(Abandoned.isValid());
        }

        // Now reuse the same HirBuilder to construct diff(a, b) = a - b cleanly.
        const CleanupScopeId ParamScope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 2U}, .Signature = Sig, .Source = SrcA, .Span = Span, .Origin = HirOriginId{21U}});
        const LocalSlotId SlotA = Builder.allocateSlot(LocalSlotKind::Param, core::NamePool::instance().intern("a"), I32, false, false, Span);
        const LocalSlotId SlotB = Builder.allocateSlot(LocalSlotKind::Param, core::NamePool::instance().intern("b"), I32, false, false, Span);

        Builder.setCurrentSource(SrcB, HirOriginId{22U});
        const CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope, false, false);
        const HirExpr* RefA = Builder.buildSlotRef(SlotA, I32, PlaceCategory::ConstPlace, Span);
        const HirExpr* RefB = Builder.buildSlotRef(SlotB, I32, PlaceCategory::ConstPlace, Span);
        const HirExpr* SubExpr = Builder.buildBinaryArith(HirBinaryOpKind::Sub, RefA, RefB, I32, Span);
        const HirStmt* RetStmt = Builder.buildReturn(BodyScope, SubExpr, {}, Span);
        const std::array<const HirStmt*, 1> RootStmts = {RetStmt};
        const HirBlockStmt* RootBlock = Builder.buildBlock(BodyScope, RootStmts, Span);

        MutableHirFuncBody Mutable = Builder.sealBeforeFlow(RootBlock);
        MutableHirFuncBody Moved(std::move(Mutable));
        EXPECT_FALSE(Mutable.isValid());
        EXPECT_TRUE(Moved.isValid());
        EXPECT_EQ(Moved.slotCount(), 3U); // SretTarget + a + b

        const DropFlagId Flag = Moved.allocateStandaloneDropFlag();
        const HirStmt* InitFlag = Moved.buildSetDropFlag(Flag, false, SrcB, Span, HirOriginId{23U});
        Moved.prependStmtToBlock(RootBlock, InitFlag);
        ASSERT_EQ(RootBlock->Statements.size(), 2U);
        EXPECT_EQ(RootBlock->Statements.size(), Moved.blockStatements(RootBlock).size());
        EXPECT_EQ(RootBlock->Statements.front(), InitFlag);
        Moved.patchReturnTransfer(static_cast<const HirReturnStmt*>(RetStmt), ReturnTransferKind::ImplicitMove);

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
        ASSERT_EQ(Frozen->RootBlock->Statements.size(), 2U);
        EXPECT_EQ(Frozen->RootBlock->Statements[0]->kind(), HirStmtKind::SetDropFlag);
        EXPECT_EQ(Frozen->RootBlock->Statements[0]->origin(), (HirOriginId{23U}));
        EXPECT_EQ(Frozen->RootBlock->Statements[1]->kind(), HirStmtKind::Return);
        EXPECT_EQ(Frozen->RootBlock->Statements[1]->source(), SrcB);
        EXPECT_EQ(static_cast<const HirReturnStmt*>(Frozen->RootBlock->Statements[1])->TransferKind, ReturnTransferKind::ImplicitMove);

        HirModule Module(0U, "test.mod");
        Module.addConcreteFunction(Frozen);
        EXPECT_EQ(Module.functions().size(), 1U);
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
        const auto Scope = Builder.beginFunction(Header);
        const auto* Block = Builder.buildBlock(Scope, {}, {});
        const auto* Switch = static_cast<const HirSwitchStmt*>(Builder.buildSwitch(Scope, {}, Scope, nullptr, false, false, {}, Block, 1U, {}));
        const auto* Loop = static_cast<const HirForClassicStmt*>(Builder.buildForClassic(Scope, {}, nullptr, {}, true, Block, nullptr, 2U, {}));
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
        const auto I32 = Types.builtinInt(32U, true);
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
        Builder.defineDeserializedCleanupScope(ParamScope, {}, false, false, {});
        Builder.defineDeserializedCleanupScope(CleanupScopeId{0U}, ParamScope, true, false, {});
        const auto* Root = Builder.buildBlock(CleanupScopeId{0U}, {}, {});
        const auto* Restored = Builder.finishDeserializedFunction(Root);
        ASSERT_TRUE(Restored->IsFinalized);
        EXPECT_EQ(Restored->ParamCleanupScope, ParamScope);
        ASSERT_EQ(Restored->CleanupScopes.size(), 2U);
        EXPECT_EQ(Restored->CleanupScopes[0].Parent, ParamScope);
        EXPECT_EQ(Restored->Origin, Header.Origin);
        EXPECT_EQ(Restored->InheritedAllowLintMask, 17U);
        EXPECT_TRUE(Restored->IsCold);
        ASSERT_EQ(Restored->Signature.Params.size(), 1U);
        EXPECT_EQ(Restored->Signature.Params[0].Type, I32);
    }

    // Verify accessing a moved-from MutableHirFuncBody or finalizing twice terminates via internal invariant check.
    TEST(HirBuilderDeathTest, MovedFromAccessAndDoubleFinalizeAbort)
    {
        HirArena Arena;
        const target::TargetContext Target = makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc");
        TypeTable Types(Arena, Target);
        HirBuilder Builder(Arena, Types);

        const core::SourceId Src{1U};
        const core::SourceRange Span{core::SourceLocation::fromByteOffset(0U), core::SourceLocation::fromByteOffset(1U)};
        SemFuncSig Sig;
        Sig.ReturnType = Types.builtinVoid();

        EXPECT_DEATH(
            {
                const CleanupScopeId ParamScope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 1U}, .Signature = Sig, .Source = Src, .Span = Span, .Origin = HirOriginId{1U}});
                const CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope, false, false);
                const HirBlockStmt* Root = Builder.buildBlock(BodyScope, {}, Span);
                MutableHirFuncBody First = Builder.sealBeforeFlow(Root);
                MutableHirFuncBody Second(std::move(First));
                static_cast<void>(First.slotCount());
            },
            "");

        EXPECT_DEATH(
            {
                const CleanupScopeId ParamScope = Builder.beginFunction(HirFunctionHeader{.OwnerDef = DefId{0U, 2U}, .Signature = Sig, .Source = Src, .Span = Span, .Origin = HirOriginId{2U}});
                const CleanupScopeId BodyScope = Builder.pushCleanupScope(ParamScope, false, false);
                const HirBlockStmt* Root = Builder.buildBlock(BodyScope, {}, Span);
                MutableHirFuncBody Handle = Builder.sealBeforeFlow(Root);
                static_cast<void>(Builder.finalizeAfterFlow(std::move(Handle)));
                static_cast<void>(Builder.finalizeAfterFlow(std::move(Handle)));
            },
            "");
    }

    // Verify TargetAbiClassifier scalar classification across Win64, SysV AMD64, and Win32 fastcall without LLVM.
    TEST(HirTargetAbiTest, ScalarAbiClassificationAcrossTargets)
    {
        HirArena Arena;
        const target::TargetContext Win64 = makeTarget(target::TargetArch::X86_64, target::TargetOS::Windows, "msvc");
        TypeTable Win64Types(Arena, Win64);
        LayoutTable Win64Layouts(Win64Types);
        const TargetAbiClassifier Win64Classifier(Win64Types, Win64Layouts);

        const std::array<SemFuncParam, 2> Win64Params = {SemFuncParam{Win64Types.builtinBool()}, SemFuncParam{Win64Types.builtinInt(8U, true)}};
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

        const target::TargetContext Win32 = makeTarget(target::TargetArch::X86, target::TargetOS::Windows, "msvc");
        TypeTable Win32Types(Arena, Win32);
        LayoutTable Win32Layouts(Win32Types);
        const TargetAbiClassifier Win32Classifier(Win32Types, Win32Layouts);

        const std::array<SemFuncParam, 3> FastParams = {SemFuncParam{Win32Types.builtinInt(32U, true)}, SemFuncParam{Win32Types.builtinInt(16U, true)}, SemFuncParam{Win32Types.builtinInt(32U, true)}};
        SemFuncSig FastSig;
        FastSig.Abi = AbiKind::FastCall;
        FastSig.Params = FastParams;
        FastSig.ReturnType = Win32Types.builtinInt(32U, true);
        const auto FastAbi = Win32Classifier.classifyFunctionSignature(FastSig, false);
        ASSERT_TRUE(FastAbi);
        EXPECT_EQ(FastAbi->Win32ParamStackBytes, 12ULL);
        ASSERT_EQ(FastAbi->Params.size(), 3U);
        EXPECT_TRUE(FastAbi->Params[0].InReg);
        EXPECT_TRUE(FastAbi->Params[1].InReg);
        EXPECT_TRUE(FastAbi->Params[1].SignExt);
        EXPECT_FALSE(FastAbi->Params[2].InReg);

        const auto SysV = makeTarget(target::TargetArch::X86_64, target::TargetOS::Linux, "gnu");
        TypeTable SysVTypes(Arena, SysV);
        LayoutTable SysVLayouts(SysVTypes);
        const TargetAbiClassifier SysVClassifier(SysVTypes, SysVLayouts);
        const auto I8 = SysVTypes.builtinInt(8U, true);
        const auto U16 = SysVTypes.builtinInt(16U, false);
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
        const std::array<TypeId, 1> Promoted = {SysVTypes.builtinInt(32U, true)};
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

        EXPECT_TRUE(TargetHelperTable::findHelper(Win64, "memcpy").has_value());
        EXPECT_FALSE(TargetHelperTable::findHelper(Win64, "__nonexistent_helper").has_value());
    }
} // namespace ink::hir
