#include "wire_codec.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <limits>
#include <unordered_map>

namespace ink::inkmeta::wire
{
    namespace
    {
        std::string_view localSlotKindName(hir::LocalSlotKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::LocalSlotKind::Param:
                return "Param";
            case hir::LocalSlotKind::ReceiverSelf:
                return "ReceiverSelf";
            case hir::LocalSlotKind::ClosureEnv:
                return "ClosureEnv";
            case hir::LocalSlotKind::SretTarget:
                return "SretTarget";
            case hir::LocalSlotKind::LocalVar:
                return "LocalVar";
            case hir::LocalSlotKind::StmtTemporary:
                return "StmtTemporary";
            case hir::LocalSlotKind::ScopeTemporary:
                return "ScopeTemporary";
            case hir::LocalSlotKind::AwaitTask:
                return "AwaitTask";
            case hir::LocalSlotKind::OuterComptimeVar:
                return "OuterComptimeVar";
            }
            return "LocalVar";
        }

        std::string_view placeCategoryName(hir::PlaceCategory Cat) noexcept
        {
            switch (Cat)
            {
            case hir::PlaceCategory::MutablePlace:
                return "MutablePlace";
            case hir::PlaceCategory::ConstPlace:
                return "ConstPlace";
            case hir::PlaceCategory::Rvalue:
                return "Rvalue";
            }
            return "Rvalue";
        }

        std::string_view cleanupActionKindName(hir::CleanupActionKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::CleanupActionKind::DropSlotUnconditional:
                return "DropSlotUnconditional";
            case hir::CleanupActionKind::DropSlotIfFlagged:
                return "DropSlotIfFlagged";
            case hir::CleanupActionKind::DropSlotWithPartialExclusion:
                return "DropSlotWithPartialExclusion";
            case hir::CleanupActionKind::DeferStmtBlock:
                return "DeferStmtBlock";
            case hir::CleanupActionKind::Inactive:
                return "Inactive";
            }
            return "Inactive";
        }

        std::string_view partialMoveStepKindName(hir::PartialMoveStepKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::PartialMoveStepKind::FieldOrTuple:
                return "FieldOrTuple";
            case hir::PartialMoveStepKind::ConstArrayIndex:
                return "ConstArrayIndex";
            case hir::PartialMoveStepKind::DynamicArrayIndex:
                return "DynamicArrayIndex";
            }
            return "FieldOrTuple";
        }

        std::string_view hirUnaryOpWireName(hir::HirUnaryOpKind Op) noexcept
        {
            switch (Op)
            {
#define INK_HIR_UNARY_OP(Name, Spelling) \
    case hir::HirUnaryOpKind::Name:      \
        return #Name;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_UNARY_OP
            }
            return "Plus";
        }

        std::string_view hirBinaryOpWireName(hir::HirBinaryOpKind Op) noexcept
        {
            switch (Op)
            {
#define INK_HIR_BINARY_OP(Name, Spelling) \
    case hir::HirBinaryOpKind::Name:      \
        return #Name;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_BINARY_OP
            }
            return "Add";
        }

        std::string_view hirCastWireName(hir::HirCastKind Kind) noexcept
        {
            switch (Kind)
            {
#define INK_HIR_CAST(Name, Spelling) \
    case hir::HirCastKind::Name:     \
        return #Name;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_CAST
            }
            return "IntExtendOrTrunc";
        }

        std::string_view hirIntrinsicWireName(hir::HirIntrinsicKind Kind) noexcept
        {
            switch (Kind)
            {
#define INK_HIR_INTRINSIC(Name, Spelling) \
    case hir::HirIntrinsicKind::Name:     \
        return #Name;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_INTRINSIC
            }
            return "None";
        }

        std::string_view hirTrapWireName(hir::HirTrapKind Kind) noexcept
        {
            switch (Kind)
            {
#define INK_HIR_TRAP(Name, Code, Spelling) \
    case hir::HirTrapKind::Name:           \
        return #Name;
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_TRAP
            }
            return "Unreachable";
        }

        std::string_view assignModeWireName(hir::AssignmentMode Mode) noexcept
        {
            switch (Mode)
            {
            case hir::AssignmentMode::Undetermined:
                return "Undetermined";
            case hir::AssignmentMode::FirstOrRebuildInit:
                return "FirstOrRebuildInit";
            case hir::AssignmentMode::Update:
                return "Update";
            case hir::AssignmentMode::ConditionalInitOrUpdate:
                return "ConditionalInitOrUpdate";
            case hir::AssignmentMode::Unreachable:
                return "Unreachable";
            }
            return "Undetermined";
        }

        std::string_view assignInitKindWireName(hir::AssignmentInitKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::AssignmentInitKind::None:
                return "None";
            case hir::AssignmentInitKind::Direct:
                return "Direct";
            case hir::AssignmentInitKind::Copy:
                return "Copy";
            case hir::AssignmentInitKind::ClassValueSliceCopy:
                return "ClassValueSliceCopy";
            }
            return "None";
        }

        std::string_view assignUpdateKindWireName(hir::AssignmentUpdateKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::AssignmentUpdateKind::None:
                return "None";
            case hir::AssignmentUpdateKind::CopyAssign:
                return "CopyAssign";
            case hir::AssignmentUpdateKind::MoveAssign:
                return "MoveAssign";
            case hir::AssignmentUpdateKind::Elementwise:
                return "Elementwise";
            case hir::AssignmentUpdateKind::BuiltinCopy:
                return "BuiltinCopy";
            case hir::AssignmentUpdateKind::BuiltinMove:
                return "BuiltinMove";
            case hir::AssignmentUpdateKind::TrivialBitwiseStore:
                return "TrivialBitwiseStore";
            case hir::AssignmentUpdateKind::UnalignedPackedScalarOp:
                return "UnalignedPackedScalarOp";
            }
            return "None";
        }

        std::string_view constructTargetKindName(hir::ConstructTargetKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::ConstructTargetKind::CompleteObject:
                return "CompleteObject";
            case hir::ConstructTargetKind::BaseSubobject:
                return "BaseSubobject";
            case hir::ConstructTargetKind::DelegatedSelf:
                return "DelegatedSelf";
            }
            return "CompleteObject";
        }

        std::string_view constructInitKindName(hir::ConstructInitKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::ConstructInitKind::UserConstructorCall:
                return "UserConstructorCall";
            case hir::ConstructInitKind::AggregateFieldList:
                return "AggregateFieldList";
            case hir::ConstructInitKind::ActiveUnionField:
                return "ActiveUnionField";
            case hir::ConstructInitKind::SynthesizedMemberwiseCopy:
                return "SynthesizedMemberwiseCopy";
            case hir::ConstructInitKind::UserCopyCtorCall:
                return "UserCopyCtorCall";
            case hir::ConstructInitKind::ArrayElementsOrRepeat:
                return "ArrayElementsOrRepeat";
            case hir::ConstructInitKind::DirectValueInit:
                return "DirectValueInit";
            }
            return "AggregateFieldList";
        }

        std::string_view constructArrayModeName(hir::ConstructArrayMode Mode) noexcept
        {
            switch (Mode)
            {
            case hir::ConstructArrayMode::Elements:
                return "Elements";
            case hir::ConstructArrayMode::Repeat:
                return "Repeat";
            case hir::ConstructArrayMode::ElementDefault:
                return "ElementDefault";
            }
            return "Elements";
        }

        std::string_view returnTransferKindName(hir::ReturnTransferKind Kind) noexcept
        {
            return Kind == hir::ReturnTransferKind::ImplicitMove ? "ImplicitMove" : "DirectOrCopy";
        }

        std::string_view dynamicReflectQueryKindName(hir::DynamicReflectQueryKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::DynamicReflectQueryKind::TypeOf:
                return "TypeOf";
            case hir::DynamicReflectQueryKind::SizeOf:
                return "SizeOf";
            case hir::DynamicReflectQueryKind::AlignOf:
                return "AlignOf";
            }
            return "TypeOf";
        }

        std::string_view comptimeTypeQueryKindName(hir::ComptimeTypeQueryKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::ComptimeTypeQueryKind::TypeInfo:
                return "TypeInfo";
            case hir::ComptimeTypeQueryKind::DeclShape:
                return "DeclShape";
            case hir::ComptimeTypeQueryKind::RuntimeTypeInfo:
                return "RuntimeTypeInfo";
            case hir::ComptimeTypeQueryKind::IsUnmanaged:
                return "IsUnmanaged";
            case hir::ComptimeTypeQueryKind::IsMovable:
                return "IsMovable";
            case hir::ComptimeTypeQueryKind::IsCopyConstructible:
                return "IsCopyConstructible";
            case hir::ComptimeTypeQueryKind::IsCopyAssignable:
                return "IsCopyAssignable";
            case hir::ComptimeTypeQueryKind::IsMoveAssignable:
                return "IsMoveAssignable";
            case hir::ComptimeTypeQueryKind::HasEq:
                return "HasEq";
            case hir::ComptimeTypeQueryKind::HasLt:
                return "HasLt";
            case hir::ComptimeTypeQueryKind::HasLe:
                return "HasLe";
            case hir::ComptimeTypeQueryKind::HasGt:
                return "HasGt";
            case hir::ComptimeTypeQueryKind::HasGe:
                return "HasGe";
            }
            return "TypeInfo";
        }

        std::string_view metaTypeConstructKindName(hir::MetaTypeConstructKind Kind) noexcept
        {
            switch (Kind)
            {
            case hir::MetaTypeConstructKind::Pointer:
                return "Pointer";
            case hir::MetaTypeConstructKind::Reference:
                return "Reference";
            case hir::MetaTypeConstructKind::Slice:
                return "Slice";
            case hir::MetaTypeConstructKind::Array:
                return "Array";
            case hir::MetaTypeConstructKind::Tuple:
                return "Tuple";
            case hir::MetaTypeConstructKind::Function:
                return "Function";
            case hir::MetaTypeConstructKind::CodeFragment:
                return "CodeFragment";
            case hir::MetaTypeConstructKind::NominalOrAliasInstance:
                return "NominalOrAliasInstance";
            }
            return "Pointer";
        }

        WireAtom encodePartialMoveStep(const hir::PartialMoveStep& Step)
        {
            std::vector<WireField> Fields;
            Fields.push_back({"ConstArrayIndex", WireAtom::makeUnsigned(Step.ConstArrayIndex)});
            Fields.push_back({"DynamicIndexSlot", Step.DynamicIndexSlot.valid() ? WireAtom::makeUnsigned(Step.DynamicIndexSlot.Index) : WireAtom::makeNull()});
            Fields.push_back({"FieldOrTupleOrdinal", WireAtom::makeUnsigned(Step.FieldOrTupleOrdinal)});
            Fields.push_back({"Kind", WireAtom::makeEnum(std::string(partialMoveStepKindName(Step.Kind)))});
            return WireAtom::makeRecord(std::move(Fields));
        }

        WireAtom encodePartialMovePaths(std::span<const hir::PartialMovePath> Paths)
        {
            std::vector<WireAtom> Items;
            Items.reserve(Paths.size());
            for (const auto& Path : Paths)
            {
                std::vector<WireAtom> Steps;
                Steps.reserve(Path.Steps.size());
                for (const auto& Step : Path.Steps)
                {
                    Steps.push_back(encodePartialMoveStep(Step));
                }
                Items.push_back(WireAtom::makeSequence(std::move(Steps)));
            }
            return WireAtom::makeSequence(std::move(Items));
        }

        WireAtom encodeStmtTemporaries(std::span<const hir::StmtTemporaryCleanup> Temps)
        {
            std::vector<WireAtom> Out;
            Out.reserve(Temps.size());
            for (const auto& T : Temps)
            {
                std::vector<WireField> Fields;
                Fields.push_back({"ConditionFlag", T.ConditionFlag.valid() ? WireAtom::makeUnsigned(T.ConditionFlag.Index) : WireAtom::makeNull()});
                Fields.push_back({"PartialMoveExclusions", encodePartialMovePaths(T.PartialMoveExclusions)});
                Fields.push_back({"Slot", WireAtom::makeUnsigned(T.Slot.Index)});
                Out.push_back(WireAtom::makeRecord(std::move(Fields)));
            }
            return WireAtom::makeSequence(std::move(Out));
        }

        WireAtom encodeMethodRef(const hir::ResolvedMethodRef& Method, const HirEncodeCallbacks& Cb)
        {
            if (!Method.valid())
            {
                return WireAtom::makeNull();
            }
            std::vector<WireField> Fields;
            Fields.push_back({"InstanceKey", Method.InstanceKey != nullptr ? WireAtom::makeInstanceTypeRef(Cb.EncodeInstance(Method.InstanceKey)) : WireAtom::makeNull()});
            Fields.push_back({"MethodDef", WireAtom::makeEntityRef(Cb.EncodeEntity(Method.MethodDef))});
            return WireAtom::makeRecord(std::move(Fields));
        }

        WireAtom encodeAssignUpdate(const hir::AssignmentUpdate& RootUpdate, const HirEncodeCallbacks& Cb)
        {
            struct Frame
            {
                    const hir::AssignmentUpdate* Update = nullptr;
                    std::size_t NextChild = 0U;
                    std::vector<WireAtom> Elems;
            };
            std::vector<Frame> Stack;
            Stack.push_back({&RootUpdate, 0U, {}});
            Stack.back().Elems.reserve(RootUpdate.Elements.size());
            WireAtom Completed;
            while (!Stack.empty())
            {
                auto& Top = Stack.back();
                if (Top.NextChild < Top.Update->Elements.size())
                {
                    const auto& Child = Top.Update->Elements[Top.NextChild++];
                    Frame ChildFrame{&Child, 0U, {}};
                    ChildFrame.Elems.reserve(Child.Elements.size());
                    Stack.push_back(std::move(ChildFrame));
                    continue;
                }
                const hir::AssignmentUpdate& Update = *Top.Update;
                std::vector<WireField> Fields;
                Fields.push_back({"Elements", WireAtom::makeSequence(std::move(Top.Elems))});
                Fields.push_back({"Kind", WireAtom::makeEnum(std::string(assignUpdateKindWireName(Update.Kind)))});
                Fields.push_back({"Method", encodeMethodRef(Update.Method, Cb)});
                Completed = WireAtom::makeRecord(std::move(Fields));
                Stack.pop_back();
                if (!Stack.empty())
                {
                    Stack.back().Elems.push_back(std::move(Completed));
                }
            }
            return Completed;
        }

        WireAtom encodeConstructPlan(const hir::ConstructPlan& Plan, const HirEncodeCallbacks& Cb)
        {
            std::vector<WireField> Fields;
            Fields.push_back({"ActiveUnionFieldIndex", WireAtom::makeUnsigned(Plan.ActiveUnionFieldIndex)});
            Fields.push_back({"ConstructedType", WireAtom::makeCanonicalType(Cb.EncodeType(Plan.ConstructedType))});
            Fields.push_back({"InitKind", WireAtom::makeEnum(std::string(constructInitKindName(Plan.InitKind)))});
            std::vector<WireAtom> Hooks;
            Hooks.reserve(Plan.InitHooksToRun.size());
            for (const auto& Hook : Plan.InitHooksToRun)
            {
                Hooks.push_back(encodeMethodRef(Hook, Cb));
            }
            Fields.push_back({"InitHooksToRun", WireAtom::makeSequence(std::move(Hooks))});
            Fields.push_back({"InstallTargetVptr", WireAtom::makeBool(Plan.InstallTargetVptr)});
            Fields.push_back({"SelectedCtorOrCopy", encodeMethodRef(Plan.SelectedCtorOrCopy, Cb)});
            Fields.push_back({"TargetKind", WireAtom::makeEnum(std::string(constructTargetKindName(Plan.TargetKind)))});
            return WireAtom::makeRecord(std::move(Fields));
        }

        class HirBodyEncoder final
        {
            public:
                HirBodyEncoder(const HirEncodeCallbacks& Cb, bool AllowCoroutineNodes)
                    : Cb(Cb),
                      AllowCoroutineNodes(AllowCoroutineNodes)
                {
                }

                std::expected<std::uint32_t, MetaError> encodeExpr(const hir::HirExpr* Expr)
                {
                    if (Expr == nullptr)
                    {
                        return std::unexpected(makeWireError({}, "null HIR expression pointer", MetaSectionKind::Bodies, 0U));
                    }
                    if (const auto It = PtrToOrdinal.find(Expr); It != PtrToOrdinal.end())
                    {
                        return It->second;
                    }
                    std::vector<WireField> Fields;
                    Fields.push_back({"Category", WireAtom::makeEnum(std::string(placeCategoryName(Expr->category())))});
                    Fields.push_back({"IsUnalignedPacked", WireAtom::makeBool(Expr->isUnalignedPacked())});
                    Fields.push_back({"Type", WireAtom::makeCanonicalType(Cb.EncodeType(Expr->type()))});

                    std::string KindName;
                    switch (Expr->kind())
                    {
                    case hir::HirExprKind::ConstVal:
                        {
                            KindName = "HirConstValExpr";
                            const auto* E = static_cast<const hir::HirConstValExpr*>(Expr);
                            Fields.push_back({"Value", WireAtom::makeValue(Cb.EncodeConstVal(E->Value))});
                            break;
                        }
                    case hir::HirExprKind::SlotRef:
                        {
                            KindName = "HirSlotRefExpr";
                            const auto* E = static_cast<const hir::HirSlotRefExpr*>(Expr);
                            Fields.push_back({"Slot", WireAtom::makeUnsigned(E->Slot.Index)});
                            break;
                        }
                    case hir::HirExprKind::GlobalRef:
                        {
                            KindName = "HirGlobalRefExpr";
                            const auto* E = static_cast<const hir::HirGlobalRefExpr*>(Expr);
                            Fields.push_back({"GlobalDef", WireAtom::makeEntityRef(Cb.EncodeEntity(E->GlobalDef))});
                            Fields.push_back({"HostInstance", E->HostInstance != nullptr ? WireAtom::makeInstanceTypeRef(Cb.EncodeInstance(E->HostInstance)) : WireAtom::makeNull()});
                            break;
                        }
                    case hir::HirExprKind::FuncRef:
                        {
                            KindName = "HirFuncRefExpr";
                            const auto* E = static_cast<const hir::HirFuncRefExpr*>(Expr);
                            Fields.push_back({"FuncDef", WireAtom::makeEntityRef(Cb.EncodeEntity(E->FuncDef))});
                            Fields.push_back({"InstanceKey", E->InstanceKey != nullptr ? WireAtom::makeInstanceTypeRef(Cb.EncodeInstance(E->InstanceKey)) : WireAtom::makeNull()});
                            break;
                        }
                    case hir::HirExprKind::FieldAccess:
                        {
                            KindName = "HirFieldAccessExpr";
                            const auto* E = static_cast<const hir::HirFieldAccessExpr*>(Expr);
                            auto BaseOrd = encodeExpr(E->Base);
                            if (!BaseOrd)
                            {
                                return std::unexpected(std::move(BaseOrd.error()));
                            }
                            Fields.push_back({"Base", WireAtom::makeNodeOrdinal(*BaseOrd)});
                            Fields.push_back({"FieldIndex", WireAtom::makeUnsigned(E->FieldIndex)});
                            break;
                        }
                    case hir::HirExprKind::TupleElement:
                        {
                            KindName = "HirTupleElementExpr";
                            const auto* E = static_cast<const hir::HirTupleElementExpr*>(Expr);
                            auto BaseOrd = encodeExpr(E->Base);
                            if (!BaseOrd)
                            {
                                return std::unexpected(std::move(BaseOrd.error()));
                            }
                            Fields.push_back({"Base", WireAtom::makeNodeOrdinal(*BaseOrd)});
                            Fields.push_back({"ElementIndex", WireAtom::makeUnsigned(E->ElementIndex)});
                            break;
                        }
                    case hir::HirExprKind::ArrayOrSliceIndex:
                        {
                            KindName = "HirArrayOrSliceIndexExpr";
                            const auto* E = static_cast<const hir::HirArrayOrSliceIndexExpr*>(Expr);
                            auto BaseOrd = encodeExpr(E->Base);
                            if (!BaseOrd)
                            {
                                return std::unexpected(std::move(BaseOrd.error()));
                            }
                            auto IdxOrd = encodeExpr(E->IndexExpr);
                            if (!IdxOrd)
                            {
                                return std::unexpected(std::move(IdxOrd.error()));
                            }
                            Fields.push_back({"Base", WireAtom::makeNodeOrdinal(*BaseOrd)});
                            Fields.push_back({"IndexExpr", WireAtom::makeNodeOrdinal(*IdxOrd)});
                            Fields.push_back({"Unchecked", WireAtom::makeBool(E->Unchecked)});
                            break;
                        }
                    case hir::HirExprKind::SliceRange:
                        {
                            KindName = "HirSliceRangeExpr";
                            const auto* E = static_cast<const hir::HirSliceRangeExpr*>(Expr);
                            auto BaseOrd = encodeExpr(E->Base);
                            if (!BaseOrd)
                            {
                                return std::unexpected(std::move(BaseOrd.error()));
                            }
                            Fields.push_back({"Base", WireAtom::makeNodeOrdinal(*BaseOrd)});
                            if (E->StartExpr != nullptr)
                            {
                                auto Ord = encodeExpr(E->StartExpr);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Fields.push_back({"StartExpr", WireAtom::makeNodeOrdinal(*Ord)});
                            }
                            else
                            {
                                Fields.push_back({"StartExpr", WireAtom::makeNull()});
                            }
                            if (E->EndExpr != nullptr)
                            {
                                auto Ord = encodeExpr(E->EndExpr);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Fields.push_back({"EndExpr", WireAtom::makeNodeOrdinal(*Ord)});
                            }
                            else
                            {
                                Fields.push_back({"EndExpr", WireAtom::makeNull()});
                            }
                            Fields.push_back({"Inclusive", WireAtom::makeBool(E->Inclusive)});
                            break;
                        }
                    case hir::HirExprKind::Deref:
                        {
                            KindName = "HirDerefExpr";
                            const auto* E = static_cast<const hir::HirDerefExpr*>(Expr);
                            auto PtrOrd = encodeExpr(E->PtrExpr);
                            if (!PtrOrd)
                            {
                                return std::unexpected(std::move(PtrOrd.error()));
                            }
                            Fields.push_back({"PtrExpr", WireAtom::makeNodeOrdinal(*PtrOrd)});
                            break;
                        }
                    case hir::HirExprKind::BindRef:
                        {
                            KindName = "HirBindRefExpr";
                            const auto* E = static_cast<const hir::HirBindRefExpr*>(Expr);
                            auto TargetOrd = encodeExpr(E->TargetPlace);
                            if (!TargetOrd)
                            {
                                return std::unexpected(std::move(TargetOrd.error()));
                            }
                            Fields.push_back({"IsConstRef", WireAtom::makeBool(E->IsConstRef)});
                            Fields.push_back({"TargetPlace", WireAtom::makeNodeOrdinal(*TargetOrd)});
                            break;
                        }
                    case hir::HirExprKind::AddressOf:
                        {
                            KindName = "HirAddressOfExpr";
                            const auto* E = static_cast<const hir::HirAddressOfExpr*>(Expr);
                            auto PlaceOrd = encodeExpr(E->PlaceExpr);
                            if (!PlaceOrd)
                            {
                                return std::unexpected(std::move(PlaceOrd.error()));
                            }
                            Fields.push_back({"IsDirectUnionFieldAddr", WireAtom::makeBool(E->IsDirectUnionFieldAddr)});
                            Fields.push_back({"PlaceExpr", WireAtom::makeNodeOrdinal(*PlaceOrd)});
                            break;
                        }
                    case hir::HirExprKind::MoveSlot:
                        {
                            KindName = "HirMoveSlotExpr";
                            const auto* E = static_cast<const hir::HirMoveSlotExpr*>(Expr);
                            std::vector<WireAtom> Steps;
                            Steps.reserve(E->PartialMovePath.size());
                            for (const auto& Step : E->PartialMovePath)
                            {
                                Steps.push_back(encodePartialMoveStep(Step));
                            }
                            Fields.push_back({"PartialMovePath", WireAtom::makeSequence(std::move(Steps))});
                            Fields.push_back({"Slot", WireAtom::makeUnsigned(E->Slot.Index)});
                            break;
                        }
                    case hir::HirExprKind::UnaryArith:
                        {
                            KindName = "HirUnaryArithExpr";
                            const auto* E = static_cast<const hir::HirUnaryArithExpr*>(Expr);
                            auto OpOrd = encodeExpr(E->Operand);
                            if (!OpOrd)
                            {
                                return std::unexpected(std::move(OpOrd.error()));
                            }
                            Fields.push_back({"Op", WireAtom::makeEnum(std::string(hirUnaryOpWireName(E->Op)))});
                            Fields.push_back({"Operand", WireAtom::makeNodeOrdinal(*OpOrd)});
                            break;
                        }
                    case hir::HirExprKind::BinaryArith:
                        {
                            KindName = "HirBinaryArithExpr";
                            const auto* E = static_cast<const hir::HirBinaryArithExpr*>(Expr);
                            auto LhsOrd = encodeExpr(E->Lhs);
                            if (!LhsOrd)
                            {
                                return std::unexpected(std::move(LhsOrd.error()));
                            }
                            auto RhsOrd = encodeExpr(E->Rhs);
                            if (!RhsOrd)
                            {
                                return std::unexpected(std::move(RhsOrd.error()));
                            }
                            Fields.push_back({"Lhs", WireAtom::makeNodeOrdinal(*LhsOrd)});
                            Fields.push_back({"Op", WireAtom::makeEnum(std::string(hirBinaryOpWireName(E->Op)))});
                            Fields.push_back({"Rhs", WireAtom::makeNodeOrdinal(*RhsOrd)});
                            break;
                        }
                    case hir::HirExprKind::ShortCircuitLogical:
                        {
                            KindName = "HirShortCircuitLogicalExpr";
                            const auto* E = static_cast<const hir::HirShortCircuitLogicalExpr*>(Expr);
                            auto LhsOrd = encodeExpr(E->Lhs);
                            if (!LhsOrd)
                            {
                                return std::unexpected(std::move(LhsOrd.error()));
                            }
                            auto RhsOrd = encodeExpr(E->Rhs);
                            if (!RhsOrd)
                            {
                                return std::unexpected(std::move(RhsOrd.error()));
                            }
                            Fields.push_back({"Lhs", WireAtom::makeNodeOrdinal(*LhsOrd)});
                            Fields.push_back({"Op", WireAtom::makeEnum(E->Op == hir::HirLogicalOpKind::And ? "And" : "Or")});
                            Fields.push_back({"Rhs", WireAtom::makeNodeOrdinal(*RhsOrd)});
                            break;
                        }
                    case hir::HirExprKind::Cast:
                        {
                            KindName = "HirCastExpr";
                            const auto* E = static_cast<const hir::HirCastExpr*>(Expr);
                            auto OpOrd = encodeExpr(E->Operand);
                            if (!OpOrd)
                            {
                                return std::unexpected(std::move(OpOrd.error()));
                            }
                            Fields.push_back({"CastKind", WireAtom::makeEnum(std::string(hirCastWireName(E->CastKind)))});
                            Fields.push_back({"Operand", WireAtom::makeNodeOrdinal(*OpOrd)});
                            Fields.push_back({"TestedTargetType", E->TestedTargetType.valid() ? WireAtom::makeCanonicalType(Cb.EncodeType(E->TestedTargetType)) : WireAtom::makeNull()});
                            break;
                        }
                    case hir::HirExprKind::CheckCast:
                        {
                            KindName = "HirCheckCastExpr";
                            const auto* E = static_cast<const hir::HirCheckCastExpr*>(Expr);
                            auto OpOrd = encodeExpr(E->Operand);
                            if (!OpOrd)
                            {
                                return std::unexpected(std::move(OpOrd.error()));
                            }
                            Fields.push_back({"Operand", WireAtom::makeNodeOrdinal(*OpOrd)});
                            break;
                        }
                    case hir::HirExprKind::Call:
                        {
                            KindName = "HirCallExpr";
                            const auto* E = static_cast<const hir::HirCallExpr*>(Expr);
                            if (const auto* Direct = E->directTarget())
                            {
                                Fields.push_back({"TargetKind", WireAtom::makeEnum("Direct")});
                                Fields.push_back({"CalleeDef", WireAtom::makeEntityRef(Cb.EncodeEntity(Direct->Callee))});
                                Fields.push_back({"CalleeInstance", Direct->Instance != nullptr ? WireAtom::makeInstanceTypeRef(Cb.EncodeInstance(Direct->Instance)) : WireAtom::makeNull()});
                                if (Direct->Receiver != nullptr)
                                {
                                    auto RecvOrd = encodeExpr(Direct->Receiver);
                                    if (!RecvOrd)
                                    {
                                        return std::unexpected(std::move(RecvOrd.error()));
                                    }
                                    Fields.push_back({"ReceiverOrCalleeExpr", WireAtom::makeNodeOrdinal(*RecvOrd)});
                                }
                                else
                                {
                                    Fields.push_back({"ReceiverOrCalleeExpr", WireAtom::makeNull()});
                                }
                                Fields.push_back({"IsExplicitCalleeMove", WireAtom::makeBool(false)});
                            }
                            else if (const auto* Indirect = E->indirectTarget())
                            {
                                Fields.push_back({"TargetKind", WireAtom::makeEnum(Indirect->isSingleSlot() ? "IndirectSingleSlot" : "IndirectTwoSlot")});
                                auto CalleeOrd = encodeExpr(Indirect->Callee);
                                if (!CalleeOrd)
                                {
                                    return std::unexpected(std::move(CalleeOrd.error()));
                                }
                                Fields.push_back({"ReceiverOrCalleeExpr", WireAtom::makeNodeOrdinal(*CalleeOrd)});
                                Fields.push_back({"IsExplicitCalleeMove", WireAtom::makeBool(Indirect->isExplicitCalleeMove())});
                            }
                            else if (const auto* Virtual = E->virtualTarget())
                            {
                                Fields.push_back({"TargetKind", WireAtom::makeEnum(Virtual->InterfaceType ? "InterfaceVirtual" : "ClassVirtual")});
                                auto RecvOrd = encodeExpr(Virtual->Receiver);
                                if (!RecvOrd)
                                {
                                    return std::unexpected(std::move(RecvOrd.error()));
                                }
                                Fields.push_back({"ReceiverOrCalleeExpr", WireAtom::makeNodeOrdinal(*RecvOrd)});
                                Fields.push_back({"VirtualSlotIndex", WireAtom::makeUnsigned(Virtual->SlotIndex)});
                                Fields.push_back({"VirtualInterfaceType", Virtual->InterfaceType ? WireAtom::makeCanonicalType(Cb.EncodeType(*Virtual->InterfaceType)) : WireAtom::makeNull()});
                                Fields.push_back({"IsExplicitCalleeMove", WireAtom::makeBool(false)});
                            }
                            else if (const auto* Intr = E->intrinsicTarget())
                            {
                                Fields.push_back({"TargetKind", WireAtom::makeEnum("Intrinsic")});
                                Fields.push_back({"IntrinsicKind", WireAtom::makeEnum(std::string(hirIntrinsicWireName(Intr->Kind)))});
                                Fields.push_back({"IntrinsicSubOp", WireAtom::makeUnsigned(Intr->rawSubOp())});
                                Fields.push_back({"IntrinsicTargetType", Intr->TargetType.valid() ? WireAtom::makeCanonicalType(Cb.EncodeType(Intr->TargetType)) : WireAtom::makeNull()});
                                if (Intr->ElementInit != nullptr)
                                {
                                    auto ElemOrd = encodeExpr(Intr->ElementInit);
                                    if (!ElemOrd)
                                    {
                                        return std::unexpected(std::move(ElemOrd.error()));
                                    }
                                    Fields.push_back({"IntrinsicElementInit", WireAtom::makeNodeOrdinal(*ElemOrd)});
                                }
                                else
                                {
                                    Fields.push_back({"IntrinsicElementInit", WireAtom::makeNull()});
                                }
                                Fields.push_back({"IntrinsicDirectCallee", Intr->DirectCallee.valid() ? WireAtom::makeEntityRef(Cb.EncodeEntity(Intr->DirectCallee)) : WireAtom::makeNull()});
                                Fields.push_back({"IntrinsicCalleeInstance", Intr->CalleeInstance != nullptr ? WireAtom::makeInstanceTypeRef(Cb.EncodeInstance(Intr->CalleeInstance)) : WireAtom::makeNull()});
                                Fields.push_back({"IsExplicitCalleeMove", WireAtom::makeBool(false)});
                            }
                            std::vector<WireAtom> ArgOrds;
                            ArgOrds.reserve(E->OrderedEvalArgs.size());
                            for (const auto* Arg : E->OrderedEvalArgs)
                            {
                                auto Ord = encodeExpr(Arg);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                ArgOrds.push_back(WireAtom::makeNodeOrdinal(*Ord));
                            }
                            Fields.push_back({"OrderedEvalArgs", WireAtom::makeSequence(std::move(ArgOrds))});
                            std::vector<WireAtom> MapAtoms;
                            for (const std::uint32_t V : E->ParamToEvalOrderMap)
                            {
                                MapAtoms.push_back(WireAtom::makeUnsigned(V));
                            }
                            Fields.push_back({"ParamToEvalOrderMap", WireAtom::makeSequence(std::move(MapAtoms))});
                            std::vector<WireAtom> VarAtoms;
                            for (const std::uint32_t V : E->VariadicEvalIndices)
                            {
                                VarAtoms.push_back(WireAtom::makeUnsigned(V));
                            }
                            Fields.push_back({"VariadicEvalIndices", WireAtom::makeSequence(std::move(VarAtoms))});
                            if (E->SretDestination.isSlot())
                            {
                                Fields.push_back({"SretDestSlot", WireAtom::makeUnsigned(E->SretDestination.slotId().Index)});
                                Fields.push_back({"SretDestPlace", WireAtom::makeNull()});
                            }
                            else if (E->SretDestination.isPlace())
                            {
                                auto PlaceOrd = encodeExpr(E->SretDestination.placeExpr());
                                if (!PlaceOrd)
                                {
                                    return std::unexpected(std::move(PlaceOrd.error()));
                                }
                                Fields.push_back({"SretDestSlot", WireAtom::makeNull()});
                                Fields.push_back({"SretDestPlace", WireAtom::makeNodeOrdinal(*PlaceOrd)});
                            }
                            else
                            {
                                Fields.push_back({"SretDestSlot", WireAtom::makeNull()});
                                Fields.push_back({"SretDestPlace", WireAtom::makeNull()});
                            }
                            Fields.push_back({"SretTargetKind", WireAtom::makeEnum(std::string(constructTargetKindName(E->SretTargetKind)))});
                            Fields.push_back({"IsNoReturn", WireAtom::makeBool(E->IsNoReturn)});
                            break;
                        }
                    case hir::HirExprKind::Await:
                        {
                            if (!AllowCoroutineNodes)
                            {
                                return std::unexpected(makeWireError({}, "HirAwaitExpr is forbidden inside CheckedHirEvalBody", MetaSectionKind::Bodies, 0U));
                            }
                            KindName = "HirAwaitExpr";
                            const auto* E = static_cast<const hir::HirAwaitExpr*>(Expr);
                            auto OpOrd = encodeExpr(E->Operand);
                            if (!OpOrd)
                            {
                                return std::unexpected(std::move(OpOrd.error()));
                            }
                            Fields.push_back({"Operand", WireAtom::makeNodeOrdinal(*OpOrd)});
                            Fields.push_back({"SuspendId", WireAtom::makeUnsigned(E->SuspendId)});
                            Fields.push_back({"TaskSlot", E->TaskSlot.valid() ? WireAtom::makeUnsigned(E->TaskSlot.Index) : WireAtom::makeNull()});
                            break;
                        }
                    case hir::HirExprKind::GeneratorNext:
                        {
                            if (!AllowCoroutineNodes)
                            {
                                return std::unexpected(makeWireError({}, "HirGeneratorNextExpr is forbidden inside CheckedHirEvalBody", MetaSectionKind::Bodies, 0U));
                            }
                            KindName = "HirGeneratorNextExpr";
                            const auto* E = static_cast<const hir::HirGeneratorNextExpr*>(Expr);
                            Fields.push_back({"EmptyCtor", encodeMethodRef(E->EmptyCtor, Cb)});
                            Fields.push_back({"SelfSlot", WireAtom::makeUnsigned(E->SelfSlot.Index)});
                            Fields.push_back({"TaskCtor", encodeMethodRef(E->TaskCtor, Cb)});
                            Fields.push_back({"ValueCtor", encodeMethodRef(E->ValueCtor, Cb)});
                            break;
                        }
                    case hir::HirExprKind::Construct:
                        {
                            KindName = "HirConstructExpr";
                            const auto* E = static_cast<const hir::HirConstructExpr*>(Expr);
                            Fields.push_back({"Plan", encodeConstructPlan(E->Plan, Cb)});
                            if (E->Destination.isSlot())
                            {
                                Fields.push_back({"DestSlot", WireAtom::makeUnsigned(E->Destination.slotId().Index)});
                                Fields.push_back({"DestPlace", WireAtom::makeNull()});
                            }
                            else if (E->Destination.isPlace())
                            {
                                auto PlaceOrd = encodeExpr(E->Destination.placeExpr());
                                if (!PlaceOrd)
                                {
                                    return std::unexpected(std::move(PlaceOrd.error()));
                                }
                                Fields.push_back({"DestSlot", WireAtom::makeNull()});
                                Fields.push_back({"DestPlace", WireAtom::makeNodeOrdinal(*PlaceOrd)});
                            }
                            else
                            {
                                Fields.push_back({"DestSlot", WireAtom::makeNull()});
                                Fields.push_back({"DestPlace", WireAtom::makeNull()});
                            }
                            Fields.push_back({"ArrayMode", WireAtom::makeEnum(std::string(constructArrayModeName(E->ArrayMode)))});
                            std::vector<WireAtom> Projs;
                            for (const auto& P : E->ArrayProjections)
                            {
                                std::vector<WireField> PF;
                                PF.push_back({"ElementCast", P.ElementCast ? WireAtom::makeEnum(std::string(hirCastWireName(*P.ElementCast))) : WireAtom::makeNull()});
                                PF.push_back({"FirstElement", WireAtom::makeUnsigned(P.FirstElement)});
                                PF.push_back({"IsSpread", WireAtom::makeBool(P.IsSpread)});
                                PF.push_back({"Length", WireAtom::makeUnsigned(P.Length)});
                                Projs.push_back(WireAtom::makeRecord(std::move(PF)));
                            }
                            Fields.push_back({"ArrayProjections", WireAtom::makeSequence(std::move(Projs))});
                            std::vector<WireAtom> Args;
                            for (const auto* Arg : E->OrderedEvalArgs)
                            {
                                auto Ord = encodeExpr(Arg);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Args.push_back(WireAtom::makeNodeOrdinal(*Ord));
                            }
                            Fields.push_back({"OrderedEvalArgs", WireAtom::makeSequence(std::move(Args))});
                            std::vector<WireAtom> MapAtoms;
                            for (const std::uint32_t V : E->ParamToEvalOrderMap)
                            {
                                MapAtoms.push_back(WireAtom::makeUnsigned(V));
                            }
                            Fields.push_back({"ParamToEvalOrderMap", WireAtom::makeSequence(std::move(MapAtoms))});
                            break;
                        }
                    case hir::HirExprKind::HeapNew:
                        {
                            KindName = "HirHeapNewExpr";
                            const auto* E = static_cast<const hir::HirHeapNewExpr*>(Expr);
                            Fields.push_back({"Plan", encodeConstructPlan(E->Plan, Cb)});
                            std::vector<WireAtom> Args;
                            for (const auto* Arg : E->OrderedEvalArgs)
                            {
                                auto Ord = encodeExpr(Arg);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Args.push_back(WireAtom::makeNodeOrdinal(*Ord));
                            }
                            Fields.push_back({"OrderedEvalArgs", WireAtom::makeSequence(std::move(Args))});
                            std::vector<WireAtom> MapAtoms;
                            for (const std::uint32_t V : E->ParamToEvalOrderMap)
                            {
                                MapAtoms.push_back(WireAtom::makeUnsigned(V));
                            }
                            Fields.push_back({"ParamToEvalOrderMap", WireAtom::makeSequence(std::move(MapAtoms))});
                            break;
                        }
                    case hir::HirExprKind::PlacementNew:
                        {
                            KindName = "HirPlacementNewExpr";
                            const auto* E = static_cast<const hir::HirPlacementNewExpr*>(Expr);
                            auto AddrOrd = encodeExpr(E->PlacementAddress);
                            if (!AddrOrd)
                            {
                                return std::unexpected(std::move(AddrOrd.error()));
                            }
                            Fields.push_back({"IsDirectUnionFieldAddr", WireAtom::makeBool(E->IsDirectUnionFieldAddr)});
                            Fields.push_back({"PlacementAddress", WireAtom::makeNodeOrdinal(*AddrOrd)});
                            Fields.push_back({"Plan", encodeConstructPlan(E->Plan, Cb)});
                            std::vector<WireAtom> Args;
                            for (const auto* Arg : E->OrderedEvalArgs)
                            {
                                auto Ord = encodeExpr(Arg);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Args.push_back(WireAtom::makeNodeOrdinal(*Ord));
                            }
                            Fields.push_back({"OrderedEvalArgs", WireAtom::makeSequence(std::move(Args))});
                            std::vector<WireAtom> MapAtoms;
                            for (const std::uint32_t V : E->ParamToEvalOrderMap)
                            {
                                MapAtoms.push_back(WireAtom::makeUnsigned(V));
                            }
                            Fields.push_back({"ParamToEvalOrderMap", WireAtom::makeSequence(std::move(MapAtoms))});
                            break;
                        }
                    case hir::HirExprKind::HeapDelete:
                        {
                            KindName = "HirHeapDeleteExpr";
                            const auto* E = static_cast<const hir::HirHeapDeleteExpr*>(Expr);
                            auto PtrOrd = encodeExpr(E->PtrExpr);
                            if (!PtrOrd)
                            {
                                return std::unexpected(std::move(PtrOrd.error()));
                            }
                            Fields.push_back({"PtrExpr", WireAtom::makeNodeOrdinal(*PtrOrd)});
                            break;
                        }
                    case hir::HirExprKind::MovePlace:
                        {
                            KindName = "HirMovePlaceExpr";
                            const auto* E = static_cast<const hir::HirMovePlaceExpr*>(Expr);
                            auto PlaceOrd = encodeExpr(E->PlaceExpr);
                            if (!PlaceOrd)
                            {
                                return std::unexpected(std::move(PlaceOrd.error()));
                            }
                            Fields.push_back({"PlaceExpr", WireAtom::makeNodeOrdinal(*PlaceOrd)});
                            break;
                        }
                    case hir::HirExprKind::ExplicitDeinit:
                        {
                            KindName = "HirExplicitDeinitExpr";
                            const auto* E = static_cast<const hir::HirExplicitDeinitExpr*>(Expr);
                            auto PlaceOrd = encodeExpr(E->PlaceExpr);
                            if (!PlaceOrd)
                            {
                                return std::unexpected(std::move(PlaceOrd.error()));
                            }
                            Fields.push_back({"PlaceExpr", WireAtom::makeNodeOrdinal(*PlaceOrd)});
                            break;
                        }
                    case hir::HirExprKind::MakeClosure:
                        {
                            KindName = "HirMakeClosureExpr";
                            const auto* E = static_cast<const hir::HirMakeClosureExpr*>(Expr);
                            if (E->Destination.isSlot())
                            {
                                Fields.push_back({"DestSlot", WireAtom::makeUnsigned(E->Destination.slotId().Index)});
                                Fields.push_back({"DestPlace", WireAtom::makeNull()});
                            }
                            else if (E->Destination.isPlace())
                            {
                                auto PlaceOrd = encodeExpr(E->Destination.placeExpr());
                                if (!PlaceOrd)
                                {
                                    return std::unexpected(std::move(PlaceOrd.error()));
                                }
                                Fields.push_back({"DestSlot", WireAtom::makeNull()});
                                Fields.push_back({"DestPlace", WireAtom::makeNodeOrdinal(*PlaceOrd)});
                            }
                            else
                            {
                                Fields.push_back({"DestSlot", WireAtom::makeNull()});
                                Fields.push_back({"DestPlace", WireAtom::makeNull()});
                            }
                            std::vector<WireAtom> Captures;
                            for (const auto* Cap : E->CaptureInits)
                            {
                                auto Ord = encodeExpr(Cap);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Captures.push_back(WireAtom::makeNodeOrdinal(*Ord));
                            }
                            Fields.push_back({"CaptureInits", WireAtom::makeSequence(std::move(Captures))});
                            break;
                        }
                    case hir::HirExprKind::DynamicReflectQuery:
                        {
                            KindName = "HirDynamicReflectQueryExpr";
                            const auto* E = static_cast<const hir::HirDynamicReflectQueryExpr*>(Expr);
                            auto OpOrd = encodeExpr(E->Operand);
                            if (!OpOrd)
                            {
                                return std::unexpected(std::move(OpOrd.error()));
                            }
                            Fields.push_back({"Operand", WireAtom::makeNodeOrdinal(*OpOrd)});
                            Fields.push_back({"QueryKind", WireAtom::makeEnum(std::string(dynamicReflectQueryKindName(E->QueryKind)))});
                            break;
                        }
                    case hir::HirExprKind::EvalQuote:
                        {
                            KindName = "HirEvalQuoteExpr";
                            const auto* E = static_cast<const hir::HirEvalQuoteExpr*>(Expr);
                            Fields.push_back({"QuoteTemplate", WireAtom::makeQuoteTemplate(Cb.EncodeQuoteTemplate(E->QuoteTemplateId))});
                            Fields.push_back({"SlotKind", WireAtom::makeEnum(std::string(codeSlotKindWireName(E->SlotKind)))});
                            std::vector<WireAtom> Args;
                            for (const auto& QA : E->OrderedArgs)
                            {
                                auto Ord = encodeExpr(QA.Expr);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                std::vector<WireField> QF;
                                QF.push_back({"Expr", WireAtom::makeNodeOrdinal(*Ord)});
                                QF.push_back({"IsDynamicIdent", WireAtom::makeBool(QA.IsDynamicIdent)});
                                Args.push_back(WireAtom::makeRecord(std::move(QF)));
                            }
                            Fields.push_back({"OrderedArgs", WireAtom::makeSequence(std::move(Args))});
                            break;
                        }
                    case hir::HirExprKind::ConstructMetaType:
                        {
                            KindName = "HirConstructMetaTypeExpr";
                            const auto* E = static_cast<const hir::HirConstructMetaTypeExpr*>(Expr);
                            Fields.push_back({"ConstructKind", WireAtom::makeEnum(std::string(metaTypeConstructKindName(E->ConstructKind)))});
                            Fields.push_back({"FuncAbi", WireAtom::makeEnum(std::string(abiKindWireName(E->FuncAbi)))});
                            Fields.push_back({"FuncSpelling", WireAtom::makeEnum(std::string(funcTypeSpellingName(E->FuncSpelling)))});
                            Fields.push_back({"IsCVariadic", WireAtom::makeBool(E->IsCVariadic)});
                            Fields.push_back({"Qual", WireAtom::makeEnum(E->Qual == hir::Qualifier::Const ? "Const" : "Mut")});
                            Fields.push_back({"TemplateDef", E->TemplateDef.valid() ? WireAtom::makeEntityRef(Cb.EncodeEntity(E->TemplateDef)) : WireAtom::makeNull()});
                            if (E->ParentMetaTypeExpr != nullptr)
                            {
                                auto Ord = encodeExpr(E->ParentMetaTypeExpr);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Fields.push_back({"ParentMetaTypeExpr", WireAtom::makeNodeOrdinal(*Ord)});
                            }
                            else
                            {
                                Fields.push_back({"ParentMetaTypeExpr", WireAtom::makeNull()});
                            }
                            std::vector<WireAtom> Ops;
                            for (const auto* Op : E->TypeOrValueOperands)
                            {
                                auto Ord = encodeExpr(Op);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Ops.push_back(WireAtom::makeNodeOrdinal(*Ord));
                            }
                            Fields.push_back({"TypeOrValueOperands", WireAtom::makeSequence(std::move(Ops))});
                            std::vector<WireAtom> IdxMap;
                            for (const std::uint32_t V : E->ParamIndexMap)
                            {
                                IdxMap.push_back(WireAtom::makeUnsigned(V));
                            }
                            Fields.push_back({"ParamIndexMap", WireAtom::makeSequence(std::move(IdxMap))});
                            break;
                        }
                    case hir::HirExprKind::MetaTypeIs:
                        {
                            KindName = "HirMetaTypeIsExpr";
                            const auto* E = static_cast<const hir::HirMetaTypeIsExpr*>(Expr);
                            auto LhsOrd = encodeExpr(E->LhsTypeExpr);
                            if (!LhsOrd)
                            {
                                return std::unexpected(std::move(LhsOrd.error()));
                            }
                            auto RhsOrd = encodeExpr(E->RhsTypeExpr);
                            if (!RhsOrd)
                            {
                                return std::unexpected(std::move(RhsOrd.error()));
                            }
                            Fields.push_back({"LhsTypeExpr", WireAtom::makeNodeOrdinal(*LhsOrd)});
                            Fields.push_back({"RhsTypeExpr", WireAtom::makeNodeOrdinal(*RhsOrd)});
                            break;
                        }
                    case hir::HirExprKind::ComptimeTypeQuery:
                        {
                            KindName = "HirComptimeTypeQueryExpr";
                            const auto* E = static_cast<const hir::HirComptimeTypeQueryExpr*>(Expr);
                            auto TypeOrd = encodeExpr(E->TypeExpr);
                            if (!TypeOrd)
                            {
                                return std::unexpected(std::move(TypeOrd.error()));
                            }
                            Fields.push_back({"QueryKind", WireAtom::makeEnum(std::string(comptimeTypeQueryKindName(E->QueryKind)))});
                            Fields.push_back({"QueryingModuleIndex", WireAtom::makeName(Cb.InternString(Cb.ModulePathOf(E->QueryingModuleIndex)))});
                            Fields.push_back({"TemplateDefModuleIndex", E->TemplateDefModuleIndex ? WireAtom::makeName(Cb.InternString(Cb.ModulePathOf(*E->TemplateDefModuleIndex))) : WireAtom::makeNull()});
                            Fields.push_back({"TypeExpr", WireAtom::makeNodeOrdinal(*TypeOrd)});
                            break;
                        }
                    case hir::HirExprKind::CompileDiag:
                        {
                            KindName = "HirCompileDiagExpr";
                            const auto* E = static_cast<const hir::HirCompileDiagExpr*>(Expr);
                            auto MsgOrd = encodeExpr(E->MessageExpr);
                            if (!MsgOrd)
                            {
                                return std::unexpected(std::move(MsgOrd.error()));
                            }
                            Fields.push_back({"IsWarning", WireAtom::makeBool(E->IsWarning)});
                            Fields.push_back({"MessageExpr", WireAtom::makeNodeOrdinal(*MsgOrd)});
                            break;
                        }
                    case hir::HirExprKind::Conditional:
                        {
                            KindName = "HirConditionalExpr";
                            const auto* E = static_cast<const hir::HirConditionalExpr*>(Expr);
                            auto CondOrd = encodeExpr(E->Cond);
                            if (!CondOrd)
                            {
                                return std::unexpected(std::move(CondOrd.error()));
                            }
                            auto ThenOrd = encodeExpr(E->ThenExpr);
                            if (!ThenOrd)
                            {
                                return std::unexpected(std::move(ThenOrd.error()));
                            }
                            auto ElseOrd = encodeExpr(E->ElseExpr);
                            if (!ElseOrd)
                            {
                                return std::unexpected(std::move(ElseOrd.error()));
                            }
                            Fields.push_back({"Cond", WireAtom::makeNodeOrdinal(*CondOrd)});
                            Fields.push_back({"ElseExpr", WireAtom::makeNodeOrdinal(*ElseOrd)});
                            Fields.push_back({"ThenExpr", WireAtom::makeNodeOrdinal(*ThenOrd)});
                            break;
                        }
                    case hir::HirExprKind::StmtExpr:
                        {
                            KindName = "HirStmtExpr";
                            const auto* E = static_cast<const hir::HirStmtExpr*>(Expr);
                            auto BlockOrd = encodeStmt(E->Block);
                            if (!BlockOrd)
                            {
                                return std::unexpected(std::move(BlockOrd.error()));
                            }
                            Fields.push_back({"Block", WireAtom::makeNodeOrdinal(*BlockOrd)});
                            if (E->ResultExpr != nullptr)
                            {
                                auto ResOrd = encodeExpr(E->ResultExpr);
                                if (!ResOrd)
                                {
                                    return std::unexpected(std::move(ResOrd.error()));
                                }
                                Fields.push_back({"ResultExpr", WireAtom::makeNodeOrdinal(*ResOrd)});
                            }
                            else
                            {
                                Fields.push_back({"ResultExpr", WireAtom::makeNull()});
                            }
                            break;
                        }
                    case hir::HirExprKind::Trap:
                        {
                            KindName = "HirTrapExpr";
                            const auto* E = static_cast<const hir::HirTrapExpr*>(Expr);
                            Fields.push_back({"TrapKind", WireAtom::makeEnum(std::string(hirTrapWireName(E->TrapKind)))});
                            break;
                        }
                    }

                    const std::uint32_t Ordinal = static_cast<std::uint32_t>(Nodes.size());
                    Nodes.push_back({std::move(KindName), Cb.InternHirOrigin(Expr->source(), Expr->span(), Expr->origin()), std::move(Fields)});
                    PtrToOrdinal.emplace(Expr, Ordinal);
                    return Ordinal;
                }

                std::expected<std::uint32_t, MetaError> encodeStmt(const hir::HirStmt* Stmt)
                {
                    if (Stmt == nullptr)
                    {
                        return std::unexpected(makeWireError({}, "null HIR statement pointer", MetaSectionKind::Bodies, 0U));
                    }
                    if (const auto It = PtrToOrdinal.find(Stmt); It != PtrToOrdinal.end())
                    {
                        return It->second;
                    }
                    std::vector<WireField> Fields;
                    std::string KindName;
                    switch (Stmt->kind())
                    {
                    case hir::HirStmtKind::Block:
                        {
                            KindName = "HirBlockStmt";
                            const auto* S = static_cast<const hir::HirBlockStmt*>(Stmt);
                            Fields.push_back({"BreakTargetId", WireAtom::makeUnsigned(S->BreakTargetId)});
                            Fields.push_back({"Scope", WireAtom::makeUnsigned(S->Scope.Index)});
                            std::vector<WireAtom> Stmts;
                            Stmts.reserve(S->Statements.size());
                            for (const auto* Child : S->Statements)
                            {
                                auto Ord = encodeStmt(Child);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Stmts.push_back(WireAtom::makeNodeOrdinal(*Ord));
                            }
                            Fields.push_back({"Statements", WireAtom::makeSequence(std::move(Stmts))});
                            break;
                        }
                    case hir::HirStmtKind::SlotInit:
                        {
                            KindName = "HirSlotInitStmt";
                            const auto* S = static_cast<const hir::HirSlotInitStmt*>(Stmt);
                            if (S->InitValue != nullptr)
                            {
                                auto Ord = encodeExpr(S->InitValue);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Fields.push_back({"InitValue", WireAtom::makeNodeOrdinal(*Ord)});
                            }
                            else
                            {
                                Fields.push_back({"InitValue", WireAtom::makeNull()});
                            }
                            Fields.push_back({"RetainDirectBorrow", WireAtom::makeBool(S->RetainDirectBorrow)});
                            Fields.push_back({"Slot", WireAtom::makeUnsigned(S->Slot.Index)});
                            Fields.push_back({"StmtTemporaries", encodeStmtTemporaries(S->StmtTemporaries)});
                            break;
                        }
                    case hir::HirStmtKind::Assign:
                        {
                            KindName = "HirAssignStmt";
                            const auto* S = static_cast<const hir::HirAssignStmt*>(Stmt);
                            auto TargetOrd = encodeExpr(S->Target);
                            if (!TargetOrd)
                            {
                                return std::unexpected(std::move(TargetOrd.error()));
                            }
                            auto ValOrd = encodeExpr(S->Value);
                            if (!ValOrd)
                            {
                                return std::unexpected(std::move(ValOrd.error()));
                            }
                            Fields.push_back({"BorrowsOwnedSubobject", WireAtom::makeBool(S->BorrowsOwnedSubobject)});
                            Fields.push_back({"CompoundOp", S->CompoundOp ? WireAtom::makeEnum(std::string(hirBinaryOpWireName(*S->CompoundOp))) : WireAtom::makeNull()});
                            Fields.push_back({"Mode", WireAtom::makeEnum(std::string(assignModeWireName(S->Mode)))});
                            Fields.push_back({"OriginalSourceCategory", WireAtom::makeEnum(std::string(placeCategoryName(S->OriginalSourceCategory)))});
                            Fields.push_back({"OriginalSourceType", S->OriginalSourceType.valid() ? WireAtom::makeCanonicalType(Cb.EncodeType(S->OriginalSourceType)) : WireAtom::makeNull()});
                            {
                                std::vector<WireField> PF;
                                PF.push_back({"CopyCtorMethod", encodeMethodRef(S->Plan.CopyCtorMethod, Cb)});
                                PF.push_back({"Init", WireAtom::makeEnum(std::string(assignInitKindWireName(S->Plan.Init)))});
                                PF.push_back({"OwnedSourceSlot", S->Plan.OwnedSourceSlot.valid() ? WireAtom::makeUnsigned(S->Plan.OwnedSourceSlot.Index) : WireAtom::makeNull()});
                                PF.push_back({"TargetDropFlag", S->Plan.TargetDropFlag.valid() ? WireAtom::makeUnsigned(S->Plan.TargetDropFlag.Index) : WireAtom::makeNull()});
                                PF.push_back({"Update", encodeAssignUpdate(S->Plan.Update, Cb)});
                                Fields.push_back({"Plan", WireAtom::makeRecord(std::move(PF))});
                            }
                            Fields.push_back({"StmtTemporaries", encodeStmtTemporaries(S->StmtTemporaries)});
                            Fields.push_back({"Target", WireAtom::makeNodeOrdinal(*TargetOrd)});
                            Fields.push_back({"Value", WireAtom::makeNodeOrdinal(*ValOrd)});
                            break;
                        }
                    case hir::HirStmtKind::Expr:
                        {
                            KindName = "HirExprStmt";
                            const auto* S = static_cast<const hir::HirExprStmt*>(Stmt);
                            auto ExprOrd = encodeExpr(S->Expr);
                            if (!ExprOrd)
                            {
                                return std::unexpected(std::move(ExprOrd.error()));
                            }
                            Fields.push_back({"Expr", WireAtom::makeNodeOrdinal(*ExprOrd)});
                            Fields.push_back({"StmtTemporaries", encodeStmtTemporaries(S->StmtTemporaries)});
                            break;
                        }
                    case hir::HirStmtKind::SetDropFlag:
                        {
                            KindName = "HirSetDropFlagStmt";
                            const auto* S = static_cast<const hir::HirSetDropFlagStmt*>(Stmt);
                            Fields.push_back({"Flag", WireAtom::makeUnsigned(S->Flag.Index)});
                            Fields.push_back({"Value", WireAtom::makeBool(S->Value)});
                            break;
                        }
                    case hir::HirStmtKind::If:
                        {
                            KindName = "HirIfStmt";
                            const auto* S = static_cast<const hir::HirIfStmt*>(Stmt);
                            auto CondOrd = encodeExpr(S->Cond);
                            if (!CondOrd)
                            {
                                return std::unexpected(std::move(CondOrd.error()));
                            }
                            auto ThenOrd = encodeStmt(S->ThenBlock);
                            if (!ThenOrd)
                            {
                                return std::unexpected(std::move(ThenOrd.error()));
                            }
                            Fields.push_back({"Cond", WireAtom::makeNodeOrdinal(*CondOrd)});
                            Fields.push_back({"CondTemporaries", encodeStmtTemporaries(S->CondTemporaries)});
                            if (S->ElseBlock != nullptr)
                            {
                                auto ElseOrd = encodeStmt(S->ElseBlock);
                                if (!ElseOrd)
                                {
                                    return std::unexpected(std::move(ElseOrd.error()));
                                }
                                Fields.push_back({"ElseBlock", WireAtom::makeNodeOrdinal(*ElseOrd)});
                            }
                            else
                            {
                                Fields.push_back({"ElseBlock", WireAtom::makeNull()});
                            }
                            Fields.push_back({"ThenBlock", WireAtom::makeNodeOrdinal(*ThenOrd)});
                            break;
                        }
                    case hir::HirStmtKind::Switch:
                        {
                            KindName = "HirSwitchStmt";
                            const auto* S = static_cast<const hir::HirSwitchStmt*>(Stmt);
                            std::vector<WireAtom> Inits;
                            for (const auto* Init : S->InitStmts)
                            {
                                auto Ord = encodeStmt(Init);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Inits.push_back(WireAtom::makeNodeOrdinal(*Ord));
                            }
                            auto ScrutOrd = encodeExpr(S->Scrutinee);
                            if (!ScrutOrd)
                            {
                                return std::unexpected(std::move(ScrutOrd.error()));
                            }
                            std::vector<WireAtom> Arms;
                            for (const auto& Arm : S->Arms)
                            {
                                auto BodyOrd = encodeStmt(Arm.Body);
                                if (!BodyOrd)
                                {
                                    return std::unexpected(std::move(BodyOrd.error()));
                                }
                                std::vector<WireAtom> Pats;
                                for (const auto& Pat : Arm.Patterns)
                                {
                                    std::vector<WireField> PF;
                                    PF.push_back({"HighBound", Pat.HighBound.valid() ? WireAtom::makeValue(Cb.EncodeConstVal(Pat.HighBound)) : WireAtom::makeNull()});
                                    PF.push_back({"Kind", WireAtom::makeEnum(Pat.Kind == hir::SwitchPatternKind::ClosedRange ? "ClosedRange" : "SingleValue")});
                                    PF.push_back({"LowOrSingle", WireAtom::makeValue(Cb.EncodeConstVal(Pat.LowOrSingle))});
                                    Pats.push_back(WireAtom::makeRecord(std::move(PF)));
                                }
                                std::vector<WireField> AF;
                                AF.push_back({"Body", WireAtom::makeNodeOrdinal(*BodyOrd)});
                                AF.push_back({"Patterns", WireAtom::makeSequence(std::move(Pats))});
                                Arms.push_back(WireAtom::makeRecord(std::move(AF)));
                            }
                            Fields.push_back({"Arms", WireAtom::makeSequence(std::move(Arms))});
                            Fields.push_back({"CasesCoverFullDomain", WireAtom::makeBool(S->CasesCoverFullDomain)});
                            if (S->DefaultBlock != nullptr)
                            {
                                auto DefOrd = encodeStmt(S->DefaultBlock);
                                if (!DefOrd)
                                {
                                    return std::unexpected(std::move(DefOrd.error()));
                                }
                                Fields.push_back({"DefaultBlock", WireAtom::makeNodeOrdinal(*DefOrd)});
                            }
                            else
                            {
                                Fields.push_back({"DefaultBlock", WireAtom::makeNull()});
                            }
                            Fields.push_back({"InitScope", S->InitScope.valid() ? WireAtom::makeUnsigned(S->InitScope.Index) : WireAtom::makeNull()});
                            Fields.push_back({"InitStmts", WireAtom::makeSequence(std::move(Inits))});
                            Fields.push_back({"IsStringSwitch", WireAtom::makeBool(S->IsStringSwitch)});
                            Fields.push_back({"Scrutinee", WireAtom::makeNodeOrdinal(*ScrutOrd)});
                            Fields.push_back({"ScrutineeScope", S->ScrutineeScope.valid() ? WireAtom::makeUnsigned(S->ScrutineeScope.Index) : WireAtom::makeNull()});
                            Fields.push_back({"SwitchTargetId", WireAtom::makeUnsigned(S->SwitchTargetId)});
                            break;
                        }
                    case hir::HirStmtKind::While:
                        {
                            KindName = "HirWhileStmt";
                            const auto* S = static_cast<const hir::HirWhileStmt*>(Stmt);
                            auto CondOrd = encodeExpr(S->Cond);
                            if (!CondOrd)
                            {
                                return std::unexpected(std::move(CondOrd.error()));
                            }
                            auto BodyOrd = encodeStmt(S->BodyBlock);
                            if (!BodyOrd)
                            {
                                return std::unexpected(std::move(BodyOrd.error()));
                            }
                            Fields.push_back({"BodyBlock", WireAtom::makeNodeOrdinal(*BodyOrd)});
                            Fields.push_back({"Cond", WireAtom::makeNodeOrdinal(*CondOrd)});
                            Fields.push_back({"CondIsLiteralTrue", WireAtom::makeBool(S->CondIsLiteralTrue)});
                            Fields.push_back({"CondTemporaries", encodeStmtTemporaries(S->CondTemporaries)});
                            Fields.push_back({"LoopTargetId", WireAtom::makeUnsigned(S->LoopTargetId)});
                            Fields.push_back({"OuterScope", WireAtom::makeUnsigned(S->OuterScope.Index)});
                            break;
                        }
                    case hir::HirStmtKind::DoWhile:
                        {
                            KindName = "HirDoWhileStmt";
                            const auto* S = static_cast<const hir::HirDoWhileStmt*>(Stmt);
                            auto BodyOrd = encodeStmt(S->BodyBlock);
                            if (!BodyOrd)
                            {
                                return std::unexpected(std::move(BodyOrd.error()));
                            }
                            auto CondOrd = encodeExpr(S->Cond);
                            if (!CondOrd)
                            {
                                return std::unexpected(std::move(CondOrd.error()));
                            }
                            Fields.push_back({"BodyBlock", WireAtom::makeNodeOrdinal(*BodyOrd)});
                            Fields.push_back({"Cond", WireAtom::makeNodeOrdinal(*CondOrd)});
                            Fields.push_back({"CondIsLiteralTrue", WireAtom::makeBool(S->CondIsLiteralTrue)});
                            Fields.push_back({"CondTemporaries", encodeStmtTemporaries(S->CondTemporaries)});
                            Fields.push_back({"LoopTargetId", WireAtom::makeUnsigned(S->LoopTargetId)});
                            Fields.push_back({"OuterScope", WireAtom::makeUnsigned(S->OuterScope.Index)});
                            break;
                        }
                    case hir::HirStmtKind::ForClassic:
                        {
                            KindName = "HirForClassicStmt";
                            const auto* S = static_cast<const hir::HirForClassicStmt*>(Stmt);
                            std::vector<WireAtom> Inits;
                            for (const auto* Init : S->InitStmts)
                            {
                                auto Ord = encodeStmt(Init);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Inits.push_back(WireAtom::makeNodeOrdinal(*Ord));
                            }
                            if (S->Cond != nullptr)
                            {
                                auto CondOrd = encodeExpr(S->Cond);
                                if (!CondOrd)
                                {
                                    return std::unexpected(std::move(CondOrd.error()));
                                }
                                Fields.push_back({"Cond", WireAtom::makeNodeOrdinal(*CondOrd)});
                            }
                            else
                            {
                                Fields.push_back({"Cond", WireAtom::makeNull()});
                            }
                            auto BodyOrd = encodeStmt(S->BodyBlock);
                            if (!BodyOrd)
                            {
                                return std::unexpected(std::move(BodyOrd.error()));
                            }
                            if (S->StepBlock != nullptr)
                            {
                                auto StepOrd = encodeStmt(S->StepBlock);
                                if (!StepOrd)
                                {
                                    return std::unexpected(std::move(StepOrd.error()));
                                }
                                Fields.push_back({"StepBlock", WireAtom::makeNodeOrdinal(*StepOrd)});
                            }
                            else
                            {
                                Fields.push_back({"StepBlock", WireAtom::makeNull()});
                            }
                            Fields.push_back({"BodyBlock", WireAtom::makeNodeOrdinal(*BodyOrd)});
                            Fields.push_back({"CondIsLiteralTrue", WireAtom::makeBool(S->CondIsLiteralTrue)});
                            Fields.push_back({"CondTemporaries", encodeStmtTemporaries(S->CondTemporaries)});
                            Fields.push_back({"InitScope", WireAtom::makeUnsigned(S->InitScope.Index)});
                            Fields.push_back({"InitStmts", WireAtom::makeSequence(std::move(Inits))});
                            Fields.push_back({"LoopTargetId", WireAtom::makeUnsigned(S->LoopTargetId)});
                            break;
                        }
                    case hir::HirStmtKind::Yield:
                        {
                            if (!AllowCoroutineNodes)
                            {
                                return std::unexpected(makeWireError({}, "HirYieldStmt is forbidden inside CheckedHirEvalBody", MetaSectionKind::Bodies, 0U));
                            }
                            KindName = "HirYieldStmt";
                            const auto* S = static_cast<const hir::HirYieldStmt*>(Stmt);
                            if (S->Value != nullptr)
                            {
                                auto Ord = encodeExpr(S->Value);
                                if (!Ord)
                                {
                                    return std::unexpected(std::move(Ord.error()));
                                }
                                Fields.push_back({"Value", WireAtom::makeNodeOrdinal(*Ord)});
                            }
                            else
                            {
                                Fields.push_back({"Value", WireAtom::makeNull()});
                            }
                            Fields.push_back({"StmtTemporaries", encodeStmtTemporaries(S->StmtTemporaries)});
                            Fields.push_back({"SuspendId", WireAtom::makeUnsigned(S->SuspendId)});
                            break;
                        }
                    case hir::HirStmtKind::Return:
                        {
                            KindName = "HirReturnStmt";
                            const auto* S = static_cast<const hir::HirReturnStmt*>(Stmt);
                            Fields.push_back({"CopyCtorMethod", encodeMethodRef(S->CopyCtorMethod, Cb)});
                            Fields.push_back({"FromScope", WireAtom::makeUnsigned(S->FromScope.Index)});
                            Fields.push_back({"StmtTemporaries", encodeStmtTemporaries(S->StmtTemporaries)});
                            Fields.push_back({"TransferKind", WireAtom::makeEnum(std::string(returnTransferKindName(S->TransferKind)))});
                            if (S->Value != nullptr)
                            {
                                auto ValOrd = encodeExpr(S->Value);
                                if (!ValOrd)
                                {
                                    return std::unexpected(std::move(ValOrd.error()));
                                }
                                Fields.push_back({"Value", WireAtom::makeNodeOrdinal(*ValOrd)});
                            }
                            else
                            {
                                Fields.push_back({"Value", WireAtom::makeNull()});
                            }
                            break;
                        }
                    case hir::HirStmtKind::Break:
                    case hir::HirStmtKind::Continue:
                        {
                            KindName = (Stmt->kind() == hir::HirStmtKind::Break) ? "HirBreakStmt" : "HirContinueStmt";
                            const auto* S = static_cast<const hir::HirJumpStmt*>(Stmt);
                            Fields.push_back({"FromScope", WireAtom::makeUnsigned(S->FromScope.Index)});
                            Fields.push_back({"TargetLoopOrSwitchId", WireAtom::makeUnsigned(S->TargetLoopOrSwitchId)});
                            Fields.push_back({"TargetScope", WireAtom::makeUnsigned(S->TargetScope.Index)});
                            break;
                        }
                    case hir::HirStmtKind::DeferReg:
                        {
                            KindName = "HirDeferRegStmt";
                            const auto* S = static_cast<const hir::HirDeferRegStmt*>(Stmt);
                            Fields.push_back({"ActionIndex", WireAtom::makeUnsigned(S->ActionIndex)});
                            Fields.push_back({"Scope", WireAtom::makeUnsigned(S->Scope.Index)});
                            break;
                        }
                    case hir::HirStmtKind::RollbackClassVptr:
                        {
                            KindName = "HirRollbackClassVptrStmt";
                            const auto* S = static_cast<const hir::HirRollbackClassVptrStmt*>(Stmt);
                            Fields.push_back({"SelfSlot", WireAtom::makeUnsigned(S->SelfSlot.Index)});
                            Fields.push_back({"TargetBaseClass", WireAtom::makeCanonicalType(Cb.EncodeType(S->TargetBaseClass))});
                            break;
                        }
                    case hir::HirStmtKind::Unreachable:
                        {
                            KindName = "HirUnreachableStmt";
                            break;
                        }
                    }

                    const std::uint32_t Ordinal = static_cast<std::uint32_t>(Nodes.size());
                    Nodes.push_back({std::move(KindName), Cb.InternHirOrigin(Stmt->source(), Stmt->span(), Stmt->origin()), std::move(Fields)});
                    PtrToOrdinal.emplace(Stmt, Ordinal);
                    return Ordinal;
                }

                std::vector<WireNode> Nodes;
                std::unordered_map<const void*, std::uint32_t> PtrToOrdinal;

            private:
                const HirEncodeCallbacks& Cb;
                bool AllowCoroutineNodes = false;
        };
    } // namespace

    std::expected<void, MetaError> encodeHirEvalBody(const hir::HirFuncBody& Body, RecordPayloadWriter& Out, const HirEncodeCallbacks& Cb, bool AllowCoroutineNodes)
    {
        if (!AllowCoroutineNodes && Body.CoroutinePlan != nullptr)
        {
            return std::unexpected(makeWireError({}, "coroutine function body cannot be serialized as CheckedHirEvalBody", MetaSectionKind::Bodies, 0U));
        }
        HirBodyEncoder Encoder(Cb, AllowCoroutineNodes);
        auto RootOrd = Encoder.encodeStmt(Body.RootBlock);
        if (!RootOrd)
        {
            return std::unexpected(std::move(RootOrd.error()));
        }
        // Encode all defer bodies in cleanup scope registration order.
        std::vector<std::vector<WireField>> CleanupScopeTables;
        CleanupScopeTables.reserve(Body.CleanupScopes.size());
        for (const auto& Scope : Body.CleanupScopes)
        {
            std::vector<WireField> SF;
            SF.push_back({"Id", WireAtom::makeUnsigned(Scope.Id.Index)});
            SF.push_back({"IsDeferBoundary", WireAtom::makeBool(Scope.IsDeferBoundary)});
            SF.push_back({"IsLoopBodyScope", WireAtom::makeBool(Scope.IsLoopBodyScope)});
            SF.push_back({"Parent", Scope.Parent.valid() ? WireAtom::makeUnsigned(Scope.Parent.Index) : WireAtom::makeNull()});
            std::vector<WireAtom> Actions;
            Actions.reserve(Scope.Actions.size());
            for (const auto& Action : Scope.Actions)
            {
                std::vector<WireField> AF;
                AF.push_back({"ConditionFlag", Action.ConditionFlag.valid() ? WireAtom::makeUnsigned(Action.ConditionFlag.Index) : WireAtom::makeNull()});
                if (Action.DeferBody != nullptr)
                {
                    auto DeferOrd = Encoder.encodeStmt(Action.DeferBody);
                    if (!DeferOrd)
                    {
                        return std::unexpected(std::move(DeferOrd.error()));
                    }
                    AF.push_back({"DeferBody", WireAtom::makeNodeOrdinal(*DeferOrd)});
                }
                else
                {
                    AF.push_back({"DeferBody", WireAtom::makeNull()});
                }
                AF.push_back({"Kind", WireAtom::makeEnum(std::string(cleanupActionKindName(Action.Kind)))});
                const LocalRef ActOrigRef = Cb.InternHirOrigin(Action.Source, Action.Span, Action.Origin);
                AF.push_back({"Origin", ActOrigRef.isValid() ? WireAtom::makeTokenOrigin(ActOrigRef) : WireAtom::makeNull()});
                AF.push_back({"PartialMoveExclusions", encodePartialMovePaths(Action.PartialMoveExclusions)});
                AF.push_back({"TargetSlot", Action.TargetSlot.valid() ? WireAtom::makeUnsigned(Action.TargetSlot.Index) : WireAtom::makeNull()});
                Actions.push_back(WireAtom::makeRecord(std::move(AF)));
            }
            SF.push_back({"Actions", WireAtom::makeSequence(std::move(Actions))});
            CleanupScopeTables.push_back(std::move(SF));
        }

        // Write CheckedHirEvalBody payload fields.
        writeWireEntityRef(Out, Cb.EncodeEntity(Body.OwnerDef), Cb.InternString, Cb.InternBlob);
        Out.writeLocalRef(Body.InstanceKey != nullptr ? Cb.EncodeInstance(Body.InstanceKey) : LocalRef::null());
        // CanonicalFuncSigRef is written by caller or embedded inline via Signature encoding;
        // encode inline signature fields for self-contained eval body decoding:
        Out.writeFramedString(abiKindWireName(Body.Signature.Abi));
        Out.writeFramedString(funcTypeSpellingName(Body.Signature.Spelling));
        Out.writeBool(Body.Signature.IsCVariadic);
        Out.writeLocalRef(Body.Signature.ReceiverType.valid() ? Cb.EncodeType(Body.Signature.ReceiverType) : LocalRef::null());
        Out.writeULEB32(static_cast<std::uint32_t>(Body.Signature.Params.size()));
        for (const auto& Param : Body.Signature.Params)
        {
            Out.writeLocalRef(Cb.EncodeType(Param.Type));
        }
        Out.writeLocalRef(Cb.EncodeType(Body.Signature.ReturnType));

        Out.writeLocalRef(Cb.InternHirOrigin(Body.Source, Body.Span, Body.Origin));
        Out.writeULEB32(Body.WrapLayerDepth);
        Out.writeFramedString(synthLifecycleTagWireName(Body.SynthTag));
        Out.writeFramedString(inlineHintWireName(Body.InlineHint));
        Out.writeBool(Body.IsCold);
        Out.writeBool(Body.IsComptimeOnly);
        Out.writeBool(Body.IsNoReturn);
        Out.writeBool(Body.IsDelegatingConstructor);
        Out.writeBool(Body.HasClosureEnvParam);
        Out.writeU64LE(Body.InheritedAllowLintMask);
        Out.writeULEB32(Body.DropFlagCount);
        Out.writeULEB32(Body.ParamCleanupScope.valid() ? Body.ParamCleanupScope.Index : std::numeric_limits<std::uint32_t>::max());

        // LocalSlots: [[Field]]
        Out.writeULEB32(static_cast<std::uint32_t>(Body.LocalSlots.size()));
        for (const auto& Slot : Body.LocalSlots)
        {
            std::vector<WireField> LF;
            LF.push_back({"AllowLintMask", WireAtom::makeUnsigned(Slot.AllowLintMask)});
            LF.push_back({"DeclarationScope", Slot.DeclarationScope.valid() ? WireAtom::makeUnsigned(Slot.DeclarationScope.Index) : WireAtom::makeNull()});
            LF.push_back({"DropFlag", Slot.DropFlag.valid() ? WireAtom::makeUnsigned(Slot.DropFlag.Index) : WireAtom::makeNull()});
            LF.push_back({"Id", WireAtom::makeUnsigned(Slot.Id.Index)});
            LF.push_back({"IsMutable", WireAtom::makeBool(Slot.IsMutable)});
            LF.push_back({"IsReferenceBinding", WireAtom::makeBool(Slot.IsReferenceBinding)});
            LF.push_back({"Kind", WireAtom::makeEnum(std::string(localSlotKindName(Slot.Kind)))});
            LF.push_back({"Name", Slot.Name != core::NAME_None ? WireAtom::makeName(Cb.InternString(core::NamePool::instance().text(Slot.Name))) : WireAtom::makeNull()});
            const LocalRef SlotOrigRef = Cb.InternHirOrigin(Slot.Source, Slot.Span, Slot.Origin);
            LF.push_back({"Origin", SlotOrigRef.isValid() ? WireAtom::makeTokenOrigin(SlotOrigRef) : WireAtom::makeNull()});
            LF.push_back({"OuterComptimeVarKey", WireAtom::makeUnsigned(Slot.OuterComptimeVarKey)});
            LF.push_back({"Type", WireAtom::makeCanonicalType(Cb.EncodeType(Slot.Type))});
            writeSortedFields(Out, std::move(LF), Cb.InternString, Cb.InternBlob);
        }

        // Nodes: [Node]
        Out.writeULEB32(static_cast<std::uint32_t>(Encoder.Nodes.size()));
        for (const auto& Node : Encoder.Nodes)
        {
            writeWireNode(Out, Node, Cb.InternString, Cb.InternBlob);
        }
        Out.writeULEB32(*RootOrd);

        // CleanupScopes: [[Field]]
        Out.writeULEB32(static_cast<std::uint32_t>(CleanupScopeTables.size()));
        for (auto& ScopeFields : CleanupScopeTables)
        {
            writeSortedFields(Out, std::move(ScopeFields), Cb.InternString, Cb.InternBlob);
        }
        return {};
    }

    std::vector<std::uint8_t> projectHirBodyForOdr(const hir::HirFuncBody& Body, const sema::SemaSession& Session, const sema::TypeKeyEncoder& KeyEncoder)
    {
        RecordPayloadWriter Out;
        Out.writeFramedString(abiKindWireName(Body.Signature.Abi));
        Out.writeFramedString(funcTypeSpellingName(Body.Signature.Spelling));
        Out.writeBool(Body.Signature.IsCVariadic);
        if (Body.Signature.ReceiverType.valid())
        {
            Out.writeBool(true);
            Out.writeFramedBytes(KeyEncoder.encodeType(Body.Signature.ReceiverType).Bytes);
        }
        else
        {
            Out.writeBool(false);
        }
        Out.writeULEB32(static_cast<std::uint32_t>(Body.Signature.Params.size()));
        for (const auto& P : Body.Signature.Params)
        {
            Out.writeFramedBytes(KeyEncoder.encodeType(P.Type).Bytes);
        }
        Out.writeFramedBytes(KeyEncoder.encodeType(Body.Signature.ReturnType).Bytes);
        // Project target PhysicalContract into ODR summary (schema.md#arch-inkmeta-link).
        {
            hir::TargetAbiClassifier Classifier(Session.typeTable(), Session.layoutTable());
            const auto PhysAbi = Classifier.classifyFunctionSignature(Body.Signature, Body.HasClosureEnvParam);
            Out.writeBool(PhysAbi.has_value());
            if (PhysAbi.has_value())
            {
                const auto ContractBytes = encodeFunctionPhysicalContractBytes(*PhysAbi, Session.typeTable(), Session.layoutTable(), &KeyEncoder);
                Out.writeFramedBytes(ContractBytes);
            }
        }
        Out.writeBool(Body.IsComptimeOnly);
        Out.writeBool(Body.IsNoReturn);
        Out.writeBool(Body.IsDelegatingConstructor);
        Out.writeBool(Body.HasClosureEnvParam);
        Out.writeULEB32(Body.WrapLayerDepth);
        Out.writeFramedString(synthLifecycleTagWireName(Body.SynthTag));
        Out.writeFramedString(inlineHintWireName(Body.InlineHint));
        Out.writeBool(Body.IsCold);
        Out.writeULEB32(Body.DropFlagCount);
        Out.writeULEB32(static_cast<std::uint32_t>(Body.LocalSlots.size()));
        for (const auto& Slot : Body.LocalSlots)
        {
            Out.writeFramedString(localSlotKindName(Slot.Kind));
            Out.writeFramedBytes(KeyEncoder.encodeType(Slot.Type).Bytes);
            Out.writeBool(Slot.IsMutable);
            Out.writeBool(Slot.IsReferenceBinding);
            Out.writeBool(Slot.DropFlag.valid());
            if (Slot.DropFlag.valid())
            {
                Out.writeULEB32(Slot.DropFlag.Index);
            }
        }
        // Encode canonical structural skeleton of statements/expressions (location-stripped).
        std::unordered_map<std::string, LocalRef> StrMap;
        std::vector<std::string> StrList;
        std::unordered_map<std::string, LocalRef> BlobMap;
        std::vector<std::vector<std::uint8_t>> BlobList;
        HirEncodeCallbacks StrippedCb;
        StrippedCb.InternString = [&](std::string_view S)
        {
            std::string Key(S);
            if (const auto It = StrMap.find(Key); It != StrMap.end())
            {
                return It->second;
            }
            const LocalRef Ref{MetaSectionKind::Names, static_cast<std::uint32_t>(StrList.size())};
            StrList.push_back(Key);
            StrMap.emplace(std::move(Key), Ref);
            return Ref;
        };
        StrippedCb.InternBlob = [&](std::span<const std::uint8_t> B)
        {
            std::string Key(reinterpret_cast<const char*>(B.data()), B.size());
            if (const auto It = BlobMap.find(Key); It != BlobMap.end())
            {
                return It->second;
            }
            const LocalRef Ref{MetaSectionKind::Names, static_cast<std::uint32_t>(BlobList.size())};
            BlobList.emplace_back(B.begin(), B.end());
            BlobMap.emplace(std::move(Key), Ref);
            return Ref;
        };
        StrippedCb.InternHirOrigin = [](core::SourceId, core::SourceRange, hir::HirOriginId)
        {
            // Strip source locations for location-independent ODR comparison.
            return LocalRef{MetaSectionKind::Origins, 0U};
        };
        StrippedCb.EncodeEntity = [&](hir::DefId Def)
        {
            WireEntityRef E;
            E.DepPackageOrdinal = 1U;
            if (const auto* Mod = Session.getModule(sema::ModuleId{Def.ModuleIndex}))
            {
                E.ModulePath = std::string(Mod->canonicalPath());
            }
            E.StableDeclKey = KeyEncoder.encodeStableDeclKey(Def);
            if (E.StableDeclKey.empty())
            {
                if (const auto* Hdr = Session.findLoadedDeclHeader(Def))
                {
                    RecordPayloadWriter Fallback;
                    Fallback.writeFramedString(semDeclKindName(Hdr->Kind));
                    Fallback.writeFramedString(Hdr->Name != core::NAME_None ? core::NamePool::instance().text(Hdr->Name) : std::string_view{});
                    E.StableDeclKey = Fallback.takeBytes();
                }
            }
            return E;
        };
        std::unordered_map<std::uint32_t, LocalRef> TypeMap;
        std::vector<std::vector<std::uint8_t>> TypeKeys;
        StrippedCb.EncodeType = [&](hir::TypeId T)
        {
            if (const auto It = TypeMap.find(T.Index); It != TypeMap.end())
            {
                return It->second;
            }
            const LocalRef Ref{MetaSectionKind::Types, static_cast<std::uint32_t>(TypeKeys.size())};
            TypeKeys.push_back(KeyEncoder.encodeType(T).Bytes);
            TypeMap.emplace(T.Index, Ref);
            return Ref;
        };
        std::unordered_map<const hir::MonomorphKey*, LocalRef> InstMap;
        std::vector<std::vector<std::uint8_t>> InstKeys;
        StrippedCb.EncodeInstance = [&](const hir::MonomorphKey* Inst)
        {
            if (const auto It = InstMap.find(Inst); It != InstMap.end())
            {
                return It->second;
            }
            const LocalRef Ref{MetaSectionKind::Types, static_cast<std::uint32_t>(InstKeys.size())};
            InstKeys.push_back(KeyEncoder.encodeInstanceKey(Inst));
            InstMap.emplace(Inst, Ref);
            return Ref;
        };
        std::unordered_map<std::string, LocalRef> ValMap;
        std::vector<std::vector<std::uint8_t>> ValKeys;
        auto EncodeCanonicalConst = [&](auto& Self, const sema::ComptimeValue& V, RecordPayloadWriter& W) -> void
        {
            W.writeU8(static_cast<std::uint8_t>(V.Kind));
            W.writeFramedBytes(V.Type.valid() ? KeyEncoder.encodeType(V.Type).Bytes : std::vector<std::uint8_t>{});
            switch (V.Kind)
            {
            case sema::ComptimeValueKind::Bool:
                W.writeBool(V.boolValue());
                break;
            case sema::ComptimeValueKind::Char:
                W.writeU32LE(static_cast<std::uint32_t>(V.charValue()));
                break;
            case sema::ComptimeValueKind::SignedInt:
            case sema::ComptimeValueKind::UnsignedInt:
                {
                    const auto& Bits = V.intValue();
                    W.writeULEB32(Bits.bitWidth());
                    const auto Words = Bits.words();
                    for (std::uint64_t Word : Words)
                    {
                        W.writeU64LE(Word);
                    }
                    break;
                }
            case sema::ComptimeValueKind::Float32:
                W.writeU32LE(V.float32Bits());
                break;
            case sema::ComptimeValueKind::Float64:
                W.writeU64LE(V.float64Bits());
                break;
            case sema::ComptimeValueKind::String:
            case sema::ComptimeValueKind::UntypedFloatLiteral:
                W.writeFramedString(V.stringValue());
                break;
            case sema::ComptimeValueKind::MetaType:
            case sema::ComptimeValueKind::RuntimeTypeInfoVal:
                W.writeFramedBytes(V.metaTypeValue().valid() ? KeyEncoder.encodeType(V.metaTypeValue()).Bytes : std::vector<std::uint8_t>{});
                break;
            case sema::ComptimeValueKind::FuncSym:
                {
                    const auto Sym = V.funcSymValue();
                    W.writeFramedBytes(KeyEncoder.encodeDeclPath(Sym.FuncDef, Sym.InstanceKey));
                    break;
                }
            case sema::ComptimeValueKind::ClosureEntry:
                {
                    const auto CE = V.closureEntryValue();
                    W.writeFramedBytes(KeyEncoder.encodeType(CE.ClosureType).Bytes);
                    W.writeFramedBytes(KeyEncoder.encodeType(CE.TargetFuncType).Bytes);
                    break;
                }
            case sema::ComptimeValueKind::StaticGlobalAddr:
                {
                    const auto GA = V.globalAddrValue();
                    W.writeFramedBytes(KeyEncoder.encodeDeclPath(GA.GlobalDef, GA.HostInstance));
                    W.writeULEB128(GA.ByteOffset);
                    break;
                }
            case sema::ComptimeValueKind::Aggregate:
            case sema::ComptimeValueKind::Union:
                {
                    W.writeBool(V.IsArrayRepeat);
                    W.writeULEB32(V.ActiveUnionFieldIndex);
                    W.writeULEB32(static_cast<std::uint32_t>(V.Elements.size()));
                    for (const auto& Elem : V.Elements)
                    {
                        Self(Self, Elem, W);
                    }
                    break;
                }
            case sema::ComptimeValueKind::SliceView:
            case sema::ComptimeValueKind::Pointer:
            case sema::ComptimeValueKind::FuncValue:
                {
                    const auto EncodePtr = [&](const sema::ConstPtrVal& Ptr)
                    {
                        W.writeU8(static_cast<std::uint8_t>(Ptr.Origin));
                        W.writeBool(Ptr.isNull());
                        W.writeBool(Ptr.IsReadonly);
                        W.writeBool(Ptr.Position.UsesLogicalSlot);
                        W.writeULEB128(Ptr.Position.ByteOffset);
                        W.writeULEB128(Ptr.Position.SlotIndex);
                        W.writeULEB128(Ptr.Position.InnerByteOffset);
                        W.writeBool(Ptr.Position.IsRawOffset);
                        W.writeULEB32(static_cast<std::uint32_t>(Ptr.Position.SubobjectPath.size()));
                        for (const std::uint64_t Step : Ptr.Position.SubobjectPath)
                        {
                            W.writeULEB128(Step);
                        }
                        if (Ptr.TargetSymbolDef.valid())
                        {
                            W.writeFramedBytes(KeyEncoder.encodeDeclPath(Ptr.TargetSymbolDef, Ptr.TargetInstance));
                        }
                        if (Ptr.ClosureEntry.has_value())
                        {
                            W.writeFramedBytes(KeyEncoder.encodeType(Ptr.ClosureEntry->ClosureType).Bytes);
                            W.writeFramedBytes(KeyEncoder.encodeType(Ptr.ClosureEntry->TargetFuncType).Bytes);
                        }
                        const auto& Pool = Session.constValPool();
                        if (Ptr.Origin == sema::PtrOriginKind::StaticReadonlyBytes && Ptr.AllocOrBlobId < Pool.readonlyBlobCount())
                        {
                            W.writeFramedBytes(Pool.getReadonlyBytes(Ptr.AllocOrBlobId));
                        }
                        else if ((Ptr.Origin == sema::PtrOriginKind::ReadonlySequence || Ptr.Origin == sema::PtrOriginKind::ComptimeReadonlyCopy || Ptr.Origin == sema::PtrOriginKind::RetainedStringBytes) && Ptr.AllocOrBlobId < Pool.readonlySlotCount())
                        {
                            const auto& Slot = Pool.getReadonlySlot(Ptr.AllocOrBlobId);
                            W.writeFramedBytes(Slot.ElementType.valid() ? KeyEncoder.encodeType(Slot.ElementType).Bytes : std::vector<std::uint8_t>{});
                            W.writeULEB128(Slot.LogicalLength);
                            if (Slot.PackedElements != nullptr)
                            {
                                W.writeBool(true);
                                W.writeFramedBytes(*Slot.PackedElements);
                            }
                            else
                            {
                                W.writeBool(false);
                                W.writeULEB32(static_cast<std::uint32_t>(Slot.Elements.size()));
                                for (const auto& Elem : Slot.Elements)
                                {
                                    Self(Self, Elem, W);
                                }
                            }
                        }
                        else if (Ptr.Origin == sema::PtrOriginKind::AttrRecordSlot && Ptr.AllocOrBlobId < Pool.attrRecordSlotCount())
                        {
                            Self(Self, Pool.getAttrRecordSlot(Ptr.AllocOrBlobId), W);
                        }
                    };
                    EncodePtr(V.ptrValue());
                    if (V.Kind == sema::ComptimeValueKind::SliceView)
                    {
                        W.writeULEB128(V.SliceLen);
                    }
                    else if (V.Kind == sema::ComptimeValueKind::FuncValue)
                    {
                        EncodePtr(V.ClosureEnvPtr);
                        W.writeBool(V.InlineClosureEnv != nullptr);
                        if (V.InlineClosureEnv != nullptr)
                        {
                            Self(Self, *V.InlineClosureEnv, W);
                        }
                    }
                    break;
                }
            default:
                break;
            }
        };
        StrippedCb.EncodeConstVal = [&](hir::ConstValId C)
        {
            if (!C.valid() || C.Index >= Session.constValPool().size())
            {
                return LocalRef::null();
            }
            RecordPayloadWriter VW;
            EncodeCanonicalConst(EncodeCanonicalConst, Session.constValPool().get(C), VW);
            auto Bytes = VW.takeBytes();
            std::string Key(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
            if (const auto It = ValMap.find(Key); It != ValMap.end())
            {
                return It->second;
            }
            const LocalRef Ref{MetaSectionKind::Values, static_cast<std::uint32_t>(ValKeys.size())};
            ValKeys.push_back(std::move(Bytes));
            ValMap.emplace(std::move(Key), Ref);
            return Ref;
        };
        std::vector<std::vector<std::uint8_t>> QuoteKeys;
        std::unordered_map<std::string, LocalRef> QuoteMap;
        StrippedCb.EncodeQuoteTemplate = [&](std::uint32_t Q)
        {
            RecordPayloadWriter QW;
            if (const auto* Tpl = Session.findQuoteTemplate(Q))
            {
                QW.writeBool(true);
                QW.writeU8(static_cast<std::uint8_t>(Tpl->SlotKind));
                frontend::ast::QuoteTraversal Walk(Tpl->Tokens);
                while (const auto Step = Walk.next())
                {
                    QW.writeBool(Step->Closing);
                    QW.writeU8(static_cast<std::uint8_t>(Step->Item.kind()));
                    if (Step->Closing)
                    {
                        continue;
                    }
                    if (const auto* Raw = Step->Item.raw())
                    {
                        QW.writeU16LE(static_cast<std::uint16_t>(Raw->Kind));
                        QW.writeU8(static_cast<std::uint8_t>(Raw->Payload.index()));
                        if (const auto* N = std::get_if<core::Name>(&Raw->Payload))
                        {
                            QW.writeFramedString(core::NamePool::instance().text(*N));
                        }
                        else if (const auto* Num = std::get_if<frontend::ast::QuoteNumericPayload>(&Raw->Payload))
                        {
                            QW.writeU8(static_cast<std::uint8_t>(Num->Base));
                            QW.writeFramedString(Num->Raw);
                        }
                        else if (const auto* Str = std::get_if<frontend::ast::QuoteStringPayload>(&Raw->Payload))
                        {
                            QW.writeU8(static_cast<std::uint8_t>(Str->Mode));
                            QW.writeFramedString(Str->Decoded);
                        }
                        else if (const auto* Ch = std::get_if<frontend::ast::QuoteCharPayload>(&Raw->Payload))
                        {
                            QW.writeU32LE(static_cast<std::uint32_t>(Ch->Value));
                            QW.writeBool(Ch->Raw);
                        }
                    }
                    else if (const auto* Ph = Step->Item.placeholder())
                    {
                        QW.writeBool(Ph->IsDynamicIdent);
                        QW.writeBool(Ph->Substitution.isBound());
                        QW.writeULEB32(Ph->Substitution.Index);
                    }
                    else if (const auto* Grp = Step->Item.group())
                    {
                        QW.writeU8(static_cast<std::uint8_t>(Grp->Delimiter));
                        QW.writeULEB32(Grp->DollarCount);
                        QW.writeBool(Grp->IsDynamicIdent);
                    }
                }
            }
            else
            {
                QW.writeBool(false);
                QW.writeULEB32(Q);
            }
            auto Bytes = QW.takeBytes();
            std::string Key(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
            if (const auto It = QuoteMap.find(Key); It != QuoteMap.end())
            {
                return It->second;
            }
            const LocalRef Ref{MetaSectionKind::Fragments, static_cast<std::uint32_t>(QuoteKeys.size())};
            QuoteKeys.push_back(std::move(Bytes));
            QuoteMap.emplace(std::move(Key), Ref);
            return Ref;
        };
        StrippedCb.ModulePathOf = [&](std::uint32_t ModIdx)
        {
            const auto* Mod = Session.getModule(sema::ModuleId{ModIdx});
            return Mod ? std::string(Mod->canonicalPath()) : std::string{};
        };

        HirBodyEncoder BodyEnc(StrippedCb, true);
        if (Body.RootBlock != nullptr)
        {
            (void)BodyEnc.encodeStmt(Body.RootBlock);
        }
        auto EncodePartialMovePath = [&](const hir::PartialMovePath& Path)
        {
            Out.writeULEB32(static_cast<std::uint32_t>(Path.Steps.size()));
            for (const auto& Step : Path.Steps)
            {
                Out.writeU8(static_cast<std::uint8_t>(Step.Kind));
                Out.writeULEB32(Step.FieldOrTupleOrdinal);
                Out.writeULEB128(Step.ConstArrayIndex);
                Out.writeBool(Step.DynamicIndexSlot.valid());
                if (Step.DynamicIndexSlot.valid())
                {
                    Out.writeULEB32(Step.DynamicIndexSlot.Index);
                }
            }
        };
        // Project CleanupScopes and DeferBody statements into ODR summary (schema.md#arch-inkmeta-link).
        Out.writeBool(Body.ParamCleanupScope.valid());
        if (Body.ParamCleanupScope.valid())
        {
            Out.writeULEB32(Body.ParamCleanupScope.Index);
        }
        Out.writeULEB32(static_cast<std::uint32_t>(Body.CleanupScopes.size()));
        for (const auto& Scope : Body.CleanupScopes)
        {
            Out.writeULEB32(Scope.Id.Index);
            Out.writeBool(Scope.Parent.valid());
            if (Scope.Parent.valid())
            {
                Out.writeULEB32(Scope.Parent.Index);
            }
            Out.writeBool(Scope.IsLoopBodyScope);
            Out.writeBool(Scope.IsDeferBoundary);
            Out.writeULEB32(static_cast<std::uint32_t>(Scope.Actions.size()));
            for (const auto& Act : Scope.Actions)
            {
                Out.writeU8(static_cast<std::uint8_t>(Act.Kind));
                Out.writeBool(Act.TargetSlot.valid());
                if (Act.TargetSlot.valid())
                {
                    Out.writeULEB32(Act.TargetSlot.Index);
                }
                Out.writeBool(Act.ConditionFlag.valid());
                if (Act.ConditionFlag.valid())
                {
                    Out.writeULEB32(Act.ConditionFlag.Index);
                }
                Out.writeULEB32(static_cast<std::uint32_t>(Act.PartialMoveExclusions.size()));
                for (const auto& Excl : Act.PartialMoveExclusions)
                {
                    EncodePartialMovePath(Excl);
                }
                Out.writeBool(Act.DeferBody != nullptr);
                if (Act.DeferBody != nullptr)
                {
                    const auto DeferOrd = BodyEnc.encodeStmt(Act.DeferBody);
                    Out.writeULEB32(DeferOrd.value_or(0U));
                }
            }
        }
        // Encode coroutine plan (logical result, element type, handle ctor, sorted reservations, suspend points) when present.
        Out.writeBool(Body.CoroutinePlan != nullptr);
        if (Body.CoroutinePlan != nullptr)
        {
            const auto& Plan = *Body.CoroutinePlan;
            Out.writeU8(static_cast<std::uint8_t>(Plan.Kind));
            Out.writeFramedBytes(Plan.BodyResultType.valid() ? KeyEncoder.encodeType(Plan.BodyResultType).Bytes : std::vector<std::uint8_t>{});
            Out.writeFramedBytes(Plan.ElementType.valid() ? KeyEncoder.encodeType(Plan.ElementType).Bytes : std::vector<std::uint8_t>{});
            if (Plan.HandleCtor.valid())
            {
                Out.writeBool(true);
                Out.writeFramedBytes(KeyEncoder.encodeDeclPath(Plan.HandleCtor.MethodDef, Plan.HandleCtor.InstanceKey));
            }
            else
            {
                Out.writeBool(false);
            }
            const auto& ExprOrder = BodyEnc.PtrToOrdinal;

            // Sort Reservations canonically by (OwnerOrdinal, KindTag, EvalIndex).
            struct CanonRes
            {
                    std::uint32_t OwnerOrd = 0U;
                    std::uint8_t KindTag = 0U;
                    std::optional<std::uint32_t> EvalIndex;
                    std::uint32_t SlotIdx = 0U;
            };
            std::vector<CanonRes> SortedRes;
            SortedRes.reserve(Plan.Reservations.size());
            for (const auto& Res : Plan.Reservations)
            {
                const auto It = ExprOrder.find(Res.Owner);
                SortedRes.push_back({It != ExprOrder.end() ? It->second : 0xFFFF'FFFFU, static_cast<std::uint8_t>(Res.Kind), Res.EvalIndex, Res.Slot.Index});
            }
            std::sort(SortedRes.begin(), SortedRes.end(), [](const CanonRes& A, const CanonRes& B)
                      {
                          if (A.OwnerOrd != B.OwnerOrd)
                          {
                              return A.OwnerOrd < B.OwnerOrd;
                          }
                          if (A.KindTag != B.KindTag)
                          {
                              return A.KindTag < B.KindTag;
                          }
                          if (A.EvalIndex.has_value() != B.EvalIndex.has_value())
                          {
                              return !A.EvalIndex.has_value();
                          }
                          if (A.EvalIndex && B.EvalIndex && *A.EvalIndex != *B.EvalIndex)
                          {
                              return *A.EvalIndex < *B.EvalIndex;
                          }
                          return A.SlotIdx < B.SlotIdx;
                      });
            Out.writeULEB32(static_cast<std::uint32_t>(SortedRes.size()));
            for (const auto& R : SortedRes)
            {
                Out.writeULEB32(R.OwnerOrd);
                Out.writeU8(R.KindTag);
                Out.writeBool(R.EvalIndex.has_value());
                if (R.EvalIndex)
                {
                    Out.writeULEB32(*R.EvalIndex);
                }
                Out.writeULEB32(R.SlotIdx);
            }

            Out.writeULEB32(static_cast<std::uint32_t>(Plan.SuspendPoints.size()));
            for (const auto& SP : Plan.SuspendPoints)
            {
                Out.writeBool(SP.IsReachable);
                std::vector<std::uint32_t> LiveSlots;
                for (const auto S : SP.LiveSlots)
                {
                    LiveSlots.push_back(S.Index);
                }
                std::sort(LiveSlots.begin(), LiveSlots.end());
                Out.writeULEB32(static_cast<std::uint32_t>(LiveSlots.size()));
                for (const auto S : LiveSlots)
                {
                    Out.writeULEB32(S);
                }

                std::vector<std::uint32_t> LiveFlags;
                for (const auto Fl : SP.LiveFlags)
                {
                    LiveFlags.push_back(Fl.Index);
                }
                std::sort(LiveFlags.begin(), LiveFlags.end());
                Out.writeULEB32(static_cast<std::uint32_t>(LiveFlags.size()));
                for (const auto Fl : LiveFlags)
                {
                    Out.writeULEB32(Fl);
                }

                std::vector<std::uint32_t> SavedPlaces;
                for (const auto* Place : SP.SavedPlaces)
                {
                    const auto It = ExprOrder.find(Place);
                    SavedPlaces.push_back(It != ExprOrder.end() ? It->second : 0xFFFF'FFFFU);
                }
                std::sort(SavedPlaces.begin(), SavedPlaces.end());
                Out.writeULEB32(static_cast<std::uint32_t>(SavedPlaces.size()));
                for (const auto P : SavedPlaces)
                {
                    Out.writeULEB32(P);
                }

                Out.writeULEB32(static_cast<std::uint32_t>(SP.PendingArgs.size()));
                for (const auto S : SP.PendingArgs)
                {
                    Out.writeULEB32(S.Index);
                }
                Out.writeULEB32(static_cast<std::uint32_t>(SP.Cleanup.size()));
                for (const auto& C : SP.Cleanup)
                {
                    Out.writeU8(static_cast<std::uint8_t>(C.Kind));
                    Out.writeULEB32(C.Scope.Index);
                    Out.writeULEB32(C.DeferEnd);
                    Out.writeBool(C.Value.Slot.valid());
                    if (C.Value.Slot.valid())
                    {
                        Out.writeULEB32(C.Value.Slot.Index);
                    }
                    Out.writeBool(C.Value.ConditionFlag.valid());
                    if (C.Value.ConditionFlag.valid())
                    {
                        Out.writeULEB32(C.Value.ConditionFlag.Index);
                    }
                    Out.writeULEB32(static_cast<std::uint32_t>(C.Value.PartialMoveExclusions.size()));
                    for (const auto& Excl : C.Value.PartialMoveExclusions)
                    {
                        EncodePartialMovePath(Excl);
                    }
                    EncodePartialMovePath(C.Part);
                }
            }
        }
        Out.writeULEB32(static_cast<std::uint32_t>(StrList.size()));
        for (const auto& S : StrList)
        {
            Out.writeFramedString(S);
        }
        Out.writeULEB32(static_cast<std::uint32_t>(BlobList.size()));
        for (const auto& B : BlobList)
        {
            Out.writeFramedBytes(B);
        }
        Out.writeULEB32(static_cast<std::uint32_t>(TypeKeys.size()));
        for (const auto& TK : TypeKeys)
        {
            Out.writeFramedBytes(TK);
        }
        Out.writeULEB32(static_cast<std::uint32_t>(InstKeys.size()));
        for (const auto& IK : InstKeys)
        {
            Out.writeFramedBytes(IK);
        }
        Out.writeULEB32(static_cast<std::uint32_t>(ValKeys.size()));
        for (const auto& VK : ValKeys)
        {
            Out.writeFramedBytes(VK);
        }
        Out.writeULEB32(static_cast<std::uint32_t>(QuoteKeys.size()));
        for (const auto& QK : QuoteKeys)
        {
            Out.writeFramedBytes(QK);
        }
        Out.writeULEB32(static_cast<std::uint32_t>(BodyEnc.Nodes.size()));
        for (const auto& Node : BodyEnc.Nodes)
        {
            writeWireNode(Out, Node, StrippedCb.InternString, StrippedCb.InternBlob);
        }
        return Out.takeBytes();
    }
} // namespace ink::inkmeta::wire
