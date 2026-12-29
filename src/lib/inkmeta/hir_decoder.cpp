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
        std::optional<hir::LocalSlotKind> parseLocalSlotKind(std::string_view Name) noexcept
        {
            if (Name == "Param")
            {
                return hir::LocalSlotKind::Param;
            }
            if (Name == "ReceiverSelf")
            {
                return hir::LocalSlotKind::ReceiverSelf;
            }
            if (Name == "ClosureEnv")
            {
                return hir::LocalSlotKind::ClosureEnv;
            }
            if (Name == "SretTarget")
            {
                return hir::LocalSlotKind::SretTarget;
            }
            if (Name == "LocalVar")
            {
                return hir::LocalSlotKind::LocalVar;
            }
            if (Name == "StmtTemporary")
            {
                return hir::LocalSlotKind::StmtTemporary;
            }
            if (Name == "ScopeTemporary")
            {
                return hir::LocalSlotKind::ScopeTemporary;
            }
            if (Name == "AwaitTask")
            {
                return hir::LocalSlotKind::AwaitTask;
            }
            if (Name == "OuterComptimeVar")
            {
                return hir::LocalSlotKind::OuterComptimeVar;
            }
            return std::nullopt;
        }

        std::optional<hir::PlaceCategory> parsePlaceCategory(std::string_view Name) noexcept
        {
            if (Name == "MutablePlace")
            {
                return hir::PlaceCategory::MutablePlace;
            }
            if (Name == "ConstPlace")
            {
                return hir::PlaceCategory::ConstPlace;
            }
            if (Name == "Rvalue")
            {
                return hir::PlaceCategory::Rvalue;
            }
            return std::nullopt;
        }

        std::optional<hir::CleanupActionKind> parseCleanupActionKind(std::string_view Name) noexcept
        {
            if (Name == "DropSlotUnconditional")
            {
                return hir::CleanupActionKind::DropSlotUnconditional;
            }
            if (Name == "DropSlotIfFlagged")
            {
                return hir::CleanupActionKind::DropSlotIfFlagged;
            }
            if (Name == "DropSlotWithPartialExclusion")
            {
                return hir::CleanupActionKind::DropSlotWithPartialExclusion;
            }
            if (Name == "DeferStmtBlock")
            {
                return hir::CleanupActionKind::DeferStmtBlock;
            }
            if (Name == "Inactive")
            {
                return hir::CleanupActionKind::Inactive;
            }
            return std::nullopt;
        }

        std::optional<hir::PartialMoveStepKind> parsePartialMoveStepKind(std::string_view Name) noexcept
        {
            if (Name == "FieldOrTuple")
            {
                return hir::PartialMoveStepKind::FieldOrTuple;
            }
            if (Name == "ConstArrayIndex")
            {
                return hir::PartialMoveStepKind::ConstArrayIndex;
            }
            if (Name == "DynamicArrayIndex")
            {
                return hir::PartialMoveStepKind::DynamicArrayIndex;
            }
            return std::nullopt;
        }

        std::optional<hir::HirUnaryOpKind> parseHirUnaryOpWire(std::string_view Text) noexcept
        {
#define INK_HIR_UNARY_OP(Name, Spelling)  \
    if (Text == #Name)                    \
    {                                     \
        return hir::HirUnaryOpKind::Name; \
    }
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_UNARY_OP
            return std::nullopt;
        }

        std::optional<hir::HirBinaryOpKind> parseHirBinaryOpWire(std::string_view Text) noexcept
        {
#define INK_HIR_BINARY_OP(Name, Spelling)  \
    if (Text == #Name)                     \
    {                                      \
        return hir::HirBinaryOpKind::Name; \
    }
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_BINARY_OP
            return std::nullopt;
        }

        std::optional<hir::HirCastKind> parseHirCastWire(std::string_view Text) noexcept
        {
#define INK_HIR_CAST(Name, Spelling)   \
    if (Text == #Name)                 \
    {                                  \
        return hir::HirCastKind::Name; \
    }
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_CAST
            return std::nullopt;
        }

        std::optional<hir::HirIntrinsicKind> parseHirIntrinsicWire(std::string_view Text) noexcept
        {
#define INK_HIR_INTRINSIC(Name, Spelling)   \
    if (Text == #Name)                      \
    {                                       \
        return hir::HirIntrinsicKind::Name; \
    }
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_INTRINSIC
            return std::nullopt;
        }

        std::optional<hir::HirTrapKind> parseHirTrapWire(std::string_view Text) noexcept
        {
#define INK_HIR_TRAP(Name, Code, Spelling) \
    if (Text == #Name)                     \
    {                                      \
        return hir::HirTrapKind::Name;     \
    }
#include "ink/hir/hir_expr_kinds.def"
#undef INK_HIR_TRAP
            return std::nullopt;
        }

        std::optional<hir::AssignmentMode> parseAssignModeWire(std::string_view Name) noexcept
        {
            if (Name == "Undetermined")
            {
                return hir::AssignmentMode::Undetermined;
            }
            if (Name == "FirstOrRebuildInit")
            {
                return hir::AssignmentMode::FirstOrRebuildInit;
            }
            if (Name == "Update")
            {
                return hir::AssignmentMode::Update;
            }
            if (Name == "ConditionalInitOrUpdate")
            {
                return hir::AssignmentMode::ConditionalInitOrUpdate;
            }
            if (Name == "Unreachable")
            {
                return hir::AssignmentMode::Unreachable;
            }
            return std::nullopt;
        }

        std::optional<hir::AssignmentInitKind> parseAssignInitKindWire(std::string_view Name) noexcept
        {
            if (Name == "None")
            {
                return hir::AssignmentInitKind::None;
            }
            if (Name == "Direct")
            {
                return hir::AssignmentInitKind::Direct;
            }
            if (Name == "Copy")
            {
                return hir::AssignmentInitKind::Copy;
            }
            if (Name == "ClassValueSliceCopy")
            {
                return hir::AssignmentInitKind::ClassValueSliceCopy;
            }
            return std::nullopt;
        }

        std::optional<hir::AssignmentUpdateKind> parseAssignUpdateKindWire(std::string_view Name) noexcept
        {
            if (Name == "None")
            {
                return hir::AssignmentUpdateKind::None;
            }
            if (Name == "CopyAssign")
            {
                return hir::AssignmentUpdateKind::CopyAssign;
            }
            if (Name == "MoveAssign")
            {
                return hir::AssignmentUpdateKind::MoveAssign;
            }
            if (Name == "Elementwise")
            {
                return hir::AssignmentUpdateKind::Elementwise;
            }
            if (Name == "BuiltinCopy")
            {
                return hir::AssignmentUpdateKind::BuiltinCopy;
            }
            if (Name == "BuiltinMove")
            {
                return hir::AssignmentUpdateKind::BuiltinMove;
            }
            if (Name == "TrivialBitwiseStore")
            {
                return hir::AssignmentUpdateKind::TrivialBitwiseStore;
            }
            if (Name == "UnalignedPackedScalarOp")
            {
                return hir::AssignmentUpdateKind::UnalignedPackedScalarOp;
            }
            return std::nullopt;
        }

        std::optional<hir::ConstructTargetKind> parseConstructTargetKind(std::string_view Name) noexcept
        {
            if (Name == "CompleteObject")
            {
                return hir::ConstructTargetKind::CompleteObject;
            }
            if (Name == "BaseSubobject")
            {
                return hir::ConstructTargetKind::BaseSubobject;
            }
            if (Name == "DelegatedSelf")
            {
                return hir::ConstructTargetKind::DelegatedSelf;
            }
            return std::nullopt;
        }

        std::optional<hir::ConstructInitKind> parseConstructInitKind(std::string_view Name) noexcept
        {
            if (Name == "UserConstructorCall")
            {
                return hir::ConstructInitKind::UserConstructorCall;
            }
            if (Name == "AggregateFieldList")
            {
                return hir::ConstructInitKind::AggregateFieldList;
            }
            if (Name == "ActiveUnionField")
            {
                return hir::ConstructInitKind::ActiveUnionField;
            }
            if (Name == "SynthesizedMemberwiseCopy")
            {
                return hir::ConstructInitKind::SynthesizedMemberwiseCopy;
            }
            if (Name == "UserCopyCtorCall")
            {
                return hir::ConstructInitKind::UserCopyCtorCall;
            }
            if (Name == "ArrayElementsOrRepeat")
            {
                return hir::ConstructInitKind::ArrayElementsOrRepeat;
            }
            if (Name == "DirectValueInit")
            {
                return hir::ConstructInitKind::DirectValueInit;
            }
            return std::nullopt;
        }

        std::optional<hir::ConstructArrayMode> parseConstructArrayMode(std::string_view Name) noexcept
        {
            if (Name == "Elements")
            {
                return hir::ConstructArrayMode::Elements;
            }
            if (Name == "Repeat")
            {
                return hir::ConstructArrayMode::Repeat;
            }
            if (Name == "ElementDefault")
            {
                return hir::ConstructArrayMode::ElementDefault;
            }
            return std::nullopt;
        }

        std::optional<hir::ReturnTransferKind> parseReturnTransferKind(std::string_view Name) noexcept
        {
            if (Name == "DirectOrCopy")
            {
                return hir::ReturnTransferKind::DirectOrCopy;
            }
            if (Name == "ImplicitMove")
            {
                return hir::ReturnTransferKind::ImplicitMove;
            }
            return std::nullopt;
        }

        std::optional<hir::DynamicReflectQueryKind> parseDynamicReflectQueryKind(std::string_view Name) noexcept
        {
            if (Name == "TypeOf")
            {
                return hir::DynamicReflectQueryKind::TypeOf;
            }
            if (Name == "SizeOf")
            {
                return hir::DynamicReflectQueryKind::SizeOf;
            }
            if (Name == "AlignOf")
            {
                return hir::DynamicReflectQueryKind::AlignOf;
            }
            return std::nullopt;
        }

        std::optional<hir::ComptimeTypeQueryKind> parseComptimeTypeQueryKind(std::string_view Name) noexcept
        {
            if (Name == "TypeInfo")
            {
                return hir::ComptimeTypeQueryKind::TypeInfo;
            }
            if (Name == "DeclShape")
            {
                return hir::ComptimeTypeQueryKind::DeclShape;
            }
            if (Name == "RuntimeTypeInfo")
            {
                return hir::ComptimeTypeQueryKind::RuntimeTypeInfo;
            }
            if (Name == "IsUnmanaged")
            {
                return hir::ComptimeTypeQueryKind::IsUnmanaged;
            }
            if (Name == "IsMovable")
            {
                return hir::ComptimeTypeQueryKind::IsMovable;
            }
            if (Name == "IsCopyConstructible")
            {
                return hir::ComptimeTypeQueryKind::IsCopyConstructible;
            }
            if (Name == "IsCopyAssignable")
            {
                return hir::ComptimeTypeQueryKind::IsCopyAssignable;
            }
            if (Name == "IsMoveAssignable")
            {
                return hir::ComptimeTypeQueryKind::IsMoveAssignable;
            }
            if (Name == "HasEq")
            {
                return hir::ComptimeTypeQueryKind::HasEq;
            }
            if (Name == "HasLt")
            {
                return hir::ComptimeTypeQueryKind::HasLt;
            }
            if (Name == "HasLe")
            {
                return hir::ComptimeTypeQueryKind::HasLe;
            }
            if (Name == "HasGt")
            {
                return hir::ComptimeTypeQueryKind::HasGt;
            }
            if (Name == "HasGe")
            {
                return hir::ComptimeTypeQueryKind::HasGe;
            }
            return std::nullopt;
        }

        std::optional<hir::MetaTypeConstructKind> parseMetaTypeConstructKind(std::string_view Name) noexcept
        {
            if (Name == "Pointer")
            {
                return hir::MetaTypeConstructKind::Pointer;
            }
            if (Name == "Reference")
            {
                return hir::MetaTypeConstructKind::Reference;
            }
            if (Name == "Slice")
            {
                return hir::MetaTypeConstructKind::Slice;
            }
            if (Name == "Array")
            {
                return hir::MetaTypeConstructKind::Array;
            }
            if (Name == "Tuple")
            {
                return hir::MetaTypeConstructKind::Tuple;
            }
            if (Name == "Function")
            {
                return hir::MetaTypeConstructKind::Function;
            }
            if (Name == "CodeFragment")
            {
                return hir::MetaTypeConstructKind::CodeFragment;
            }
            if (Name == "NominalOrAliasInstance")
            {
                return hir::MetaTypeConstructKind::NominalOrAliasInstance;
            }
            return std::nullopt;
        }

        std::expected<hir::PartialMoveStep, MetaError> decodePartialMoveStep(const WireAtom& Atom, std::uint32_t SlotCount, std::string_view Path, MetaSectionKind Sec, std::uint32_t Rec)
        {
            if (Atom.Tag != AtomTag::Record)
            {
                return std::unexpected(makeWireError(Path, "PartialMoveStep must be a record", Sec, Rec));
            }
            const auto* KindF = findField(Atom.RecordVal, "Kind");
            const auto* OrdF = findField(Atom.RecordVal, "FieldOrTupleOrdinal");
            const auto* ConstF = findField(Atom.RecordVal, "ConstArrayIndex");
            const auto* DynF = findField(Atom.RecordVal, "DynamicIndexSlot");
            if (!KindF || !OrdF || !ConstF || !DynF || KindF->Value.Tag != AtomTag::Enum || OrdF->Value.Tag != AtomTag::Unsigned || ConstF->Value.Tag != AtomTag::Unsigned)
            {
                return std::unexpected(makeWireError(Path, "malformed PartialMoveStep fields", Sec, Rec));
            }
            const auto Kind = parsePartialMoveStepKind(KindF->Value.EnumOrStringVal);
            if (!Kind || OrdF->Value.UnsignedVal > std::numeric_limits<std::uint32_t>::max())
            {
                return std::unexpected(makeWireError(Path, "invalid PartialMoveStep kind or field ordinal", Sec, Rec));
            }
            hir::PartialMoveStep Out;
            Out.Kind = *Kind;
            Out.FieldOrTupleOrdinal = static_cast<std::uint32_t>(OrdF->Value.UnsignedVal);
            Out.ConstArrayIndex = ConstF->Value.UnsignedVal;
            if (DynF->Value.Tag == AtomTag::Unsigned)
            {
                if (DynF->Value.UnsignedVal >= SlotCount)
                {
                    return std::unexpected(makeWireError(Path, "PartialMoveStep DynamicIndexSlot out of range", Sec, Rec));
                }
                Out.DynamicIndexSlot = hir::LocalSlotId{static_cast<std::uint32_t>(DynF->Value.UnsignedVal)};
            }
            else if (DynF->Value.Tag != AtomTag::Null)
            {
                return std::unexpected(makeWireError(Path, "invalid DynamicIndexSlot tag", Sec, Rec));
            }
            return Out;
        }

        std::expected<std::vector<hir::PartialMovePath>, MetaError> decodePartialMovePaths(const WireAtom& Atom, hir::HirArena& Arena, std::uint32_t SlotCount, std::string_view Path, MetaSectionKind Sec, std::uint32_t Rec)
        {
            if (Atom.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeWireError(Path, "PartialMovePaths must be a sequence", Sec, Rec));
            }
            std::vector<hir::PartialMovePath> Out;
            Out.reserve(Atom.SequenceVal.size());
            for (const auto& PathAtom : Atom.SequenceVal)
            {
                if (PathAtom.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeWireError(Path, "PartialMovePath entry must be a sequence", Sec, Rec));
                }
                std::vector<hir::PartialMoveStep> Steps;
                Steps.reserve(PathAtom.SequenceVal.size());
                for (const auto& StepAtom : PathAtom.SequenceVal)
                {
                    auto Step = decodePartialMoveStep(StepAtom, SlotCount, Path, Sec, Rec);
                    if (!Step)
                    {
                        return std::unexpected(std::move(Step.error()));
                    }
                    Steps.push_back(*Step);
                }
                Out.push_back({Arena.copySlice<hir::PartialMoveStep>(Steps)});
            }
            return Out;
        }

        std::expected<std::vector<hir::StmtTemporaryCleanup>, MetaError> decodeStmtTemporaries(const WireAtom& Atom, hir::HirArena& Arena, std::uint32_t SlotCount, std::uint32_t DropFlagCount, std::string_view Path, MetaSectionKind Sec, std::uint32_t Rec)
        {
            if (Atom.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeWireError(Path, "StmtTemporaries must be a sequence", Sec, Rec));
            }
            std::vector<hir::StmtTemporaryCleanup> Out;
            Out.reserve(Atom.SequenceVal.size());
            for (const auto& Item : Atom.SequenceVal)
            {
                if (Item.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeWireError(Path, "StmtTemporaryCleanup entry must be a record", Sec, Rec));
                }
                const auto* SlotF = findField(Item.RecordVal, "Slot");
                const auto* FlagF = findField(Item.RecordVal, "ConditionFlag");
                const auto* ExclF = findField(Item.RecordVal, "PartialMoveExclusions");
                if (!SlotF || !FlagF || !ExclF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.UnsignedVal >= SlotCount)
                {
                    return std::unexpected(makeWireError(Path, "invalid StmtTemporaryCleanup Slot", Sec, Rec));
                }
                hir::StmtTemporaryCleanup Cleanup;
                Cleanup.Slot = hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.UnsignedVal)};
                if (FlagF->Value.Tag == AtomTag::Unsigned)
                {
                    if (FlagF->Value.UnsignedVal >= DropFlagCount)
                    {
                        return std::unexpected(makeWireError(Path, "StmtTemporaryCleanup ConditionFlag out of range", Sec, Rec));
                    }
                    Cleanup.ConditionFlag = hir::DropFlagId{static_cast<std::uint32_t>(FlagF->Value.UnsignedVal)};
                }
                else if (FlagF->Value.Tag != AtomTag::Null)
                {
                    return std::unexpected(makeWireError(Path, "invalid StmtTemporaryCleanup ConditionFlag tag", Sec, Rec));
                }
                auto Paths = decodePartialMovePaths(ExclF->Value, Arena, SlotCount, Path, Sec, Rec);
                if (!Paths)
                {
                    return std::unexpected(std::move(Paths.error()));
                }
                Cleanup.PartialMoveExclusions = Arena.copySlice<hir::PartialMovePath>(*Paths);
                Out.push_back(Cleanup);
            }
            return Out;
        }

        std::expected<hir::ResolvedMethodRef, MetaError> decodeMethodRef(const WireAtom& Atom, const HirDecodeCallbacks& Cb)
        {
            if (Atom.Tag == AtomTag::Null)
            {
                return hir::ResolvedMethodRef{};
            }
            if (Atom.Tag != AtomTag::Record)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "ResolvedMethodRef must be a record or null", Cb.Section, Cb.RecordIndex));
            }
            const auto* DefF = findField(Atom.RecordVal, "MethodDef");
            const auto* InstF = findField(Atom.RecordVal, "InstanceKey");
            if (!DefF || !InstF || DefF->Value.Tag != AtomTag::EntityRef)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed ResolvedMethodRef fields", Cb.Section, Cb.RecordIndex));
            }
            auto Def = Cb.DecodeEntity(DefF->Value.EntityVal);
            if (!Def)
            {
                return std::unexpected(std::move(Def.error()));
            }
            const hir::MonomorphKey* Inst = nullptr;
            if (InstF->Value.Tag == AtomTag::InstanceTypeRef)
            {
                auto DecodedInst = Cb.DecodeInstance(InstF->Value.RefVal);
                if (!DecodedInst)
                {
                    return std::unexpected(std::move(DecodedInst.error()));
                }
                Inst = *DecodedInst;
            }
            else if (InstF->Value.Tag != AtomTag::Null)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid ResolvedMethodRef InstanceKey tag", Cb.Section, Cb.RecordIndex));
            }
            return hir::ResolvedMethodRef{*Def, Inst};
        }

        std::expected<hir::AssignmentUpdate, MetaError> decodeAssignUpdate(const WireAtom& RootAtom, hir::HirArena& Arena, const HirDecodeCallbacks& Cb)
        {
            struct Frame
            {
                    hir::AssignmentUpdateKind Kind{};
                    hir::ResolvedMethodRef Method;
                    std::span<const WireAtom> ChildAtoms;
                    std::size_t NextChild = 0U;
                    std::vector<hir::AssignmentUpdate> Children;
            };
            const auto ParseHeader = [&](const WireAtom& Atom) -> std::expected<Frame, MetaError>
            {
                if (Atom.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "AssignmentUpdate must be a record", Cb.Section, Cb.RecordIndex));
                }
                const auto* KindF = findField(Atom.RecordVal, "Kind");
                const auto* MethodF = findField(Atom.RecordVal, "Method");
                const auto* ElemsF = findField(Atom.RecordVal, "Elements");
                if (!KindF || !MethodF || !ElemsF || KindF->Value.Tag != AtomTag::Enum || ElemsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed AssignmentUpdate fields", Cb.Section, Cb.RecordIndex));
                }
                const auto Kind = parseAssignUpdateKindWire(KindF->Value.EnumOrStringVal);
                if (!Kind)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown AssignmentUpdateKind '" + KindF->Value.EnumOrStringVal + "'", Cb.Section, Cb.RecordIndex));
                }
                auto Method = decodeMethodRef(MethodF->Value, Cb);
                if (!Method)
                {
                    return std::unexpected(std::move(Method.error()));
                }
                Frame Out;
                Out.Kind = *Kind;
                Out.Method = *Method;
                Out.ChildAtoms = ElemsF->Value.SequenceVal;
                Out.Children.reserve(Out.ChildAtoms.size());
                return Out;
            };

            auto RootFrame = ParseHeader(RootAtom);
            if (!RootFrame)
            {
                return std::unexpected(std::move(RootFrame.error()));
            }
            std::vector<Frame> Stack;
            Stack.push_back(std::move(*RootFrame));
            hir::AssignmentUpdate Completed;
            while (!Stack.empty())
            {
                auto& Top = Stack.back();
                if (Top.NextChild < Top.ChildAtoms.size())
                {
                    const auto& ChildAtom = Top.ChildAtoms[Top.NextChild++];
                    auto ChildFrame = ParseHeader(ChildAtom);
                    if (!ChildFrame)
                    {
                        return std::unexpected(std::move(ChildFrame.error()));
                    }
                    Stack.push_back(std::move(*ChildFrame));
                    continue;
                }
                Completed = hir::AssignmentUpdate{};
                Completed.Kind = Top.Kind;
                Completed.Method = Top.Method;
                Completed.Elements = Arena.copySlice<hir::AssignmentUpdate>(Top.Children);
                Stack.pop_back();
                if (!Stack.empty())
                {
                    Stack.back().Children.push_back(Completed);
                }
            }
            return Completed;
        }

        std::expected<hir::ConstructPlan, MetaError> decodeConstructPlan(const WireAtom& Atom, hir::HirArena& Arena, const HirDecodeCallbacks& Cb)
        {
            if (Atom.Tag != AtomTag::Record)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "ConstructPlan must be a record", Cb.Section, Cb.RecordIndex));
            }
            const auto* TargetF = findField(Atom.RecordVal, "TargetKind");
            const auto* InitF = findField(Atom.RecordVal, "InitKind");
            const auto* TypeF = findField(Atom.RecordVal, "ConstructedType");
            const auto* CtorF = findField(Atom.RecordVal, "SelectedCtorOrCopy");
            const auto* UnionF = findField(Atom.RecordVal, "ActiveUnionFieldIndex");
            const auto* VptrF = findField(Atom.RecordVal, "InstallTargetVptr");
            const auto* HooksF = findField(Atom.RecordVal, "InitHooksToRun");
            if (!TargetF || !InitF || !TypeF || !CtorF || !UnionF || !VptrF || !HooksF || TargetF->Value.Tag != AtomTag::Enum || InitF->Value.Tag != AtomTag::Enum || TypeF->Value.Tag != AtomTag::CanonicalType || UnionF->Value.Tag != AtomTag::Unsigned || VptrF->Value.Tag != AtomTag::Bool || HooksF->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed ConstructPlan fields", Cb.Section, Cb.RecordIndex));
            }
            const auto TargetKind = parseConstructTargetKind(TargetF->Value.EnumOrStringVal);
            const auto InitKind = parseConstructInitKind(InitF->Value.EnumOrStringVal);
            if (!TargetKind || !InitKind || UnionF->Value.UnsignedVal > std::numeric_limits<std::uint32_t>::max())
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid ConstructPlan enum or field index", Cb.Section, Cb.RecordIndex));
            }
            auto ConstructedType = Cb.DecodeType(TypeF->Value.RefVal);
            if (!ConstructedType)
            {
                return std::unexpected(std::move(ConstructedType.error()));
            }
            auto Selected = decodeMethodRef(CtorF->Value, Cb);
            if (!Selected)
            {
                return std::unexpected(std::move(Selected.error()));
            }
            std::vector<hir::ResolvedMethodRef> Hooks;
            Hooks.reserve(HooksF->Value.SequenceVal.size());
            for (const auto& HookAtom : HooksF->Value.SequenceVal)
            {
                auto Hook = decodeMethodRef(HookAtom, Cb);
                if (!Hook)
                {
                    return std::unexpected(std::move(Hook.error()));
                }
                Hooks.push_back(*Hook);
            }
            hir::ConstructPlan Plan;
            Plan.TargetKind = *TargetKind;
            Plan.InitKind = *InitKind;
            Plan.ConstructedType = *ConstructedType;
            Plan.SelectedCtorOrCopy = *Selected;
            Plan.ActiveUnionFieldIndex = static_cast<std::uint32_t>(UnionF->Value.UnsignedVal);
            Plan.InstallTargetVptr = VptrF->Value.BoolVal;
            Plan.InitHooksToRun = Arena.copySlice<hir::ResolvedMethodRef>(Hooks);
            return Plan;
        }
    } // namespace

    std::expected<const hir::HirFuncBody*, MetaError> decodeHirEvalBody(RecordPayloadReader& In, const sema::BodyLookupKey& ExpectedKey, const HirDecodeCallbacks& Cb)
    {
        auto& Session = *Cb.Session;
        auto& Arena = Session.hirArena();
        auto& Types = Session.typeTable();

        auto OwnerEntity = readWireEntityRef(In, *Cb.Container, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
        if (!OwnerEntity)
        {
            return std::unexpected(std::move(OwnerEntity.error()));
        }
        auto OwnerDef = Cb.DecodeEntity(*OwnerEntity);
        if (!OwnerDef)
        {
            return std::unexpected(std::move(OwnerDef.error()));
        }

        LocalRef InstRef;
        if (!In.readLocalRef(InstRef) || !InstRef.isWellFormed())
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid InstanceKey ref in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex, In.cursor()));
        }
        const hir::MonomorphKey* InstanceKey = nullptr;
        if (!InstRef.isNull())
        {
            auto Inst = Cb.DecodeInstance(InstRef);
            if (!Inst)
            {
                return std::unexpected(std::move(Inst.error()));
            }
            InstanceKey = *Inst;
        }

        // Signature
        std::string AbiStr;
        std::string SpellStr;
        bool IsCVariadic = false;
        LocalRef RecvTypeRef;
        std::uint32_t ParamCount = 0U;
        if (!In.readFramedString(AbiStr) || !In.readFramedString(SpellStr) || !In.readBool(IsCVariadic) || !In.readLocalRef(RecvTypeRef) || !RecvTypeRef.isWellFormed() || !In.readULEB32(ParamCount) || static_cast<std::uint64_t>(ParamCount) * LocalRefByteSize > In.remaining())
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed signature header in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex, In.cursor()));
        }
        const auto Abi = parseAbiKindWire(AbiStr);
        const auto Spelling = parseFuncTypeSpelling(SpellStr);
        if (!Abi || !Spelling)
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown Abi or Spelling in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex, In.cursor()));
        }

        hir::SemFuncSig Sig;
        Sig.Abi = *Abi;
        Sig.Spelling = *Spelling;
        Sig.IsCVariadic = IsCVariadic;
        if (!RecvTypeRef.isNull())
        {
            auto T = Cb.DecodeType(RecvTypeRef);
            if (!T)
            {
                return std::unexpected(std::move(T.error()));
            }
            Sig.ReceiverType = *T;
        }
        std::vector<hir::SemFuncParam> Params;
        Params.reserve(ParamCount);
        for (std::uint32_t I = 0U; I < ParamCount; ++I)
        {
            LocalRef PTypeRef;
            if (!In.readLocalRef(PTypeRef) || !PTypeRef.isValid())
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid param type ref in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex, In.cursor()));
            }
            auto T = Cb.DecodeType(PTypeRef);
            if (!T)
            {
                return std::unexpected(std::move(T.error()));
            }
            Params.push_back({*T});
        }
        Sig.Params = Arena.copySlice<hir::SemFuncParam>(Params);

        LocalRef RetTypeRef;
        LocalRef OriginRef;
        std::uint32_t WrapLayerDepth = 0U;
        std::string SynthStr;
        std::string InlineStr;
        bool IsCold = false;
        bool IsComptimeOnly = false;
        bool IsNoReturn = false;
        bool IsDelegatingCtor = false;
        bool HasClosureEnvParam = false;
        std::uint64_t AllowLintMask = 0ULL;
        std::uint32_t DropFlagCount = 0U;
        std::uint32_t ParamScopeRaw = 0U;
        if (!In.readLocalRef(RetTypeRef) || !RetTypeRef.isValid() || !In.readLocalRef(OriginRef) || !OriginRef.isValid() || !In.readULEB32(WrapLayerDepth) || !In.readFramedString(SynthStr) || !In.readFramedString(InlineStr) || !In.readBool(IsCold) || !In.readBool(IsComptimeOnly) || !In.readBool(IsNoReturn) || !In.readBool(IsDelegatingCtor) || !In.readBool(HasClosureEnvParam) || !In.readU64LE(AllowLintMask) || !In.readULEB32(DropFlagCount) || !In.readULEB32(ParamScopeRaw))
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed header flags in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex, In.cursor()));
        }
        auto RetType = Cb.DecodeType(RetTypeRef);
        if (!RetType)
        {
            return std::unexpected(std::move(RetType.error()));
        }
        Sig.ReturnType = *RetType;
        auto Origin = Cb.DecodeHirOrigin(OriginRef);
        if (!Origin)
        {
            return std::unexpected(std::move(Origin.error()));
        }
        const auto SynthTag = parseSynthLifecycleTagWire(SynthStr);
        const auto InlineHint = parseInlineHintWire(InlineStr);
        if (!SynthTag || !InlineHint)
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown SynthTag or InlineHint in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex, In.cursor()));
        }

        // Cross-check BodyLookupKey identity when requested.
        if (ExpectedKey.OwnerDef.valid() && (*OwnerDef != ExpectedKey.OwnerDef || InstanceKey != ExpectedKey.InstanceKey || WrapLayerDepth != ExpectedKey.WrapLayerDepth || *SynthTag != ExpectedKey.SynthTag))
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "CheckedHirEvalBody header does not match requested BodyLookupKey", Cb.Section, Cb.RecordIndex));
        }

        // Read raw LocalSlots, Nodes, RootBlock, CleanupScopes first so we know ScopeCount before calling HirBuilder::beginDeserializedFunction.
        std::uint32_t SlotCount = 0U;
        if (!In.readULEB32(SlotCount) || SlotCount > In.remaining())
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid LocalSlots count in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex, In.cursor()));
        }
        std::vector<std::vector<WireField>> RawSlots;
        RawSlots.reserve(SlotCount);
        for (std::uint32_t I = 0U; I < SlotCount; ++I)
        {
            auto F = readSortedFields(In, *Cb.Container, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex, false);
            if (!F)
            {
                return std::unexpected(std::move(F.error()));
            }
            RawSlots.push_back(std::move(*F));
        }

        std::uint32_t NodeCount = 0U;
        if (!In.readULEB32(NodeCount) || NodeCount > In.remaining())
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid Nodes count in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex, In.cursor()));
        }
        std::vector<WireNode> RawNodes;
        RawNodes.reserve(NodeCount);
        for (std::uint32_t I = 0U; I < NodeCount; ++I)
        {
            auto N = readWireNode(In, *Cb.Container, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
            if (!N)
            {
                return std::unexpected(std::move(N.error()));
            }
            RawNodes.push_back(std::move(*N));
        }

        std::uint32_t RootBlockOrd = 0U;
        std::uint32_t ScopeCount = 0U;
        if (!In.readULEB32(RootBlockOrd) || !In.readULEB32(ScopeCount) || RootBlockOrd >= NodeCount || ScopeCount > In.remaining())
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid RootBlock ordinal or CleanupScopes count", Cb.Section, Cb.RecordIndex, In.cursor()));
        }
        std::vector<std::vector<WireField>> RawScopes;
        RawScopes.reserve(ScopeCount);
        for (std::uint32_t I = 0U; I < ScopeCount; ++I)
        {
            auto F = readSortedFields(In, *Cb.Container, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex, false);
            if (!F)
            {
                return std::unexpected(std::move(F.error()));
            }
            RawScopes.push_back(std::move(*F));
        }
        if (!In.atEnd())
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "trailing bytes in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex, In.cursor()));
        }

        hir::CleanupScopeId ParamCleanupScope;
        if (ParamScopeRaw != std::numeric_limits<std::uint32_t>::max())
        {
            if (ParamScopeRaw >= ScopeCount)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "ParamCleanupScope out of range", Cb.Section, Cb.RecordIndex));
            }
            ParamCleanupScope = hir::CleanupScopeId{ParamScopeRaw};
        }

        hir::HirFunctionHeader Header;
        Header.OwnerDef = *OwnerDef;
        Header.InstanceKey = InstanceKey;
        Header.Signature = Sig;
        Header.IsComptimeOnly = IsComptimeOnly;
        Header.IsNoReturn = IsNoReturn;
        Header.IsDelegatingConstructor = IsDelegatingCtor;
        Header.HasClosureEnvParam = HasClosureEnvParam;
        Header.InheritedAllowLintMask = AllowLintMask;
        Header.Source = std::get<0>(*Origin);
        Header.Span = std::get<1>(*Origin);
        Header.Origin = std::get<2>(*Origin);
        Header.WrapLayerDepth = WrapLayerDepth;
        Header.SynthTag = *SynthTag;
        Header.InlineHint = *InlineHint;
        Header.IsCold = IsCold;

        hir::HirBuilder Builder(Arena, Types);
        if (!Builder.beginDeserializedFunction(Header, ScopeCount, ParamCleanupScope))
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirBuilder::beginDeserializedFunction rejected body header", Cb.Section, Cb.RecordIndex));
        }
        Builder.setDeserializedDropFlagCount(DropFlagCount);

        // Allocate slots in exact order.
        for (std::uint32_t I = 0U; I < SlotCount; ++I)
        {
            const auto& Fields = RawSlots[I];
            const auto* IdF = findField(Fields, "Id");
            const auto* KindF = findField(Fields, "Kind");
            const auto* NameF = findField(Fields, "Name");
            const auto* TypeF = findField(Fields, "Type");
            const auto* MutF = findField(Fields, "IsMutable");
            const auto* RefF = findField(Fields, "IsReferenceBinding");
            const auto* FlagF = findField(Fields, "DropFlag");
            const auto* ScopeF = findField(Fields, "DeclarationScope");
            const auto* LintF = findField(Fields, "AllowLintMask");
            const auto* OuterF = findField(Fields, "OuterComptimeVarKey");
            const auto* OrigF = findField(Fields, "Origin");
            const bool OrigTagOk = OrigF != nullptr && (OrigF->Value.Tag == AtomTag::TokenOrigin || OrigF->Value.Tag == AtomTag::Null);
            if (!IdF || !KindF || !NameF || !TypeF || !MutF || !RefF || !FlagF || !ScopeF || !LintF || !OuterF || !OrigTagOk || IdF->Value.Tag != AtomTag::Unsigned || IdF->Value.UnsignedVal != I || KindF->Value.Tag != AtomTag::Enum || TypeF->Value.Tag != AtomTag::CanonicalType || MutF->Value.Tag != AtomTag::Bool || RefF->Value.Tag != AtomTag::Bool || LintF->Value.Tag != AtomTag::Unsigned || OuterF->Value.Tag != AtomTag::Unsigned)
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirLocalSlot fields", Cb.Section, Cb.RecordIndex));
            }
            const auto SlotKind = parseLocalSlotKind(KindF->Value.EnumOrStringVal);
            if (!SlotKind)
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown LocalSlotKind", Cb.Section, Cb.RecordIndex));
            }
            auto SlotType = Cb.DecodeType(TypeF->Value.RefVal);
            if (!SlotType)
            {
                Builder.abandonDraft();
                return std::unexpected(std::move(SlotType.error()));
            }
            auto SlotOrig = Cb.DecodeHirOrigin(OrigF->Value.Tag == AtomTag::TokenOrigin ? OrigF->Value.RefVal : LocalRef::null());
            if (!SlotOrig)
            {
                Builder.abandonDraft();
                return std::unexpected(std::move(SlotOrig.error()));
            }
            core::Name SlotName = core::NAME_None;
            if (NameF->Value.Tag == AtomTag::Name)
            {
                auto Text = Cb.ReadString(NameF->Value.RefVal);
                if (!Text)
                {
                    Builder.abandonDraft();
                    return std::unexpected(std::move(Text.error()));
                }
                SlotName = core::NamePool::instance().intern(*Text);
            }
            else if (NameF->Value.Tag != AtomTag::Null)
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirLocalSlot Name tag", Cb.Section, Cb.RecordIndex));
            }
            hir::CleanupScopeId DeclScope;
            if (ScopeF->Value.Tag == AtomTag::Unsigned)
            {
                if (ScopeF->Value.UnsignedVal >= ScopeCount)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirLocalSlot DeclarationScope out of range", Cb.Section, Cb.RecordIndex));
                }
                DeclScope = hir::CleanupScopeId{static_cast<std::uint32_t>(ScopeF->Value.UnsignedVal)};
            }
            else if (ScopeF->Value.Tag != AtomTag::Null)
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirLocalSlot DeclarationScope tag", Cb.Section, Cb.RecordIndex));
            }
            hir::HirSlotDesc Desc;
            Desc.Kind = *SlotKind;
            Desc.Name = SlotName;
            Desc.Type = *SlotType;
            Desc.Mutability = MutF->Value.BoolVal ? hir::Qualifier::Mut : hir::Qualifier::Const;
            Desc.BindingKind = RefF->Value.BoolVal ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value;
            Desc.Span = std::get<1>(*SlotOrig);
            Desc.DeclarationScope = DeclScope;
            Desc.AllowLintMask = LintF->Value.UnsignedVal;
            Desc.OuterComptimeVarKey = OuterF->Value.UnsignedVal;
            Builder.setCurrentSource(std::get<0>(*SlotOrig), std::get<2>(*SlotOrig));
            const hir::LocalSlotId Allocated = Builder.allocateSlot(Desc);
            if (FlagF->Value.Tag == AtomTag::Unsigned)
            {
                if (FlagF->Value.UnsignedVal >= DropFlagCount)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirLocalSlot DropFlag out of range", Cb.Section, Cb.RecordIndex));
                }
                Builder.bindDeserializedSlotDropFlag(Allocated, hir::DropFlagId{static_cast<std::uint32_t>(FlagF->Value.UnsignedVal)});
            }
            else if (FlagF->Value.Tag != AtomTag::Null)
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirLocalSlot DropFlag tag", Cb.Section, Cb.RecordIndex));
            }
        }

        // Decode post-order Nodes.
        std::vector<const hir::HirExpr*> Exprs(NodeCount, nullptr);
        std::vector<const hir::HirStmt*> Stmts(NodeCount, nullptr);

        auto GetExpr = [&](const WireAtom& A, std::uint32_t CurrentIdx, bool Optional) -> std::expected<const hir::HirExpr*, MetaError>
        {
            if (A.Tag == AtomTag::Null)
            {
                if (Optional)
                {
                    return nullptr;
                }
                return std::unexpected(makeWireError(Cb.ArtifactPath, "required HIR expr ordinal is null", Cb.Section, Cb.RecordIndex));
            }
            if (A.Tag != AtomTag::NodeOrdinal || A.NodeOrdinalVal >= CurrentIdx || Exprs[A.NodeOrdinalVal] == nullptr)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid or non-post-order HIR expr reference", Cb.Section, Cb.RecordIndex));
            }
            return Exprs[A.NodeOrdinalVal];
        };

        auto GetStmt = [&](const WireAtom& A, std::uint32_t CurrentIdx, bool Optional) -> std::expected<const hir::HirStmt*, MetaError>
        {
            if (A.Tag == AtomTag::Null)
            {
                if (Optional)
                {
                    return nullptr;
                }
                return std::unexpected(makeWireError(Cb.ArtifactPath, "required HIR stmt ordinal is null", Cb.Section, Cb.RecordIndex));
            }
            if (A.Tag != AtomTag::NodeOrdinal || A.NodeOrdinalVal >= CurrentIdx || Stmts[A.NodeOrdinalVal] == nullptr)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid or non-post-order HIR stmt reference", Cb.Section, Cb.RecordIndex));
            }
            return Stmts[A.NodeOrdinalVal];
        };

        auto GetBlock = [&](const WireAtom& A, std::uint32_t CurrentIdx, bool Optional) -> std::expected<const hir::HirBlockStmt*, MetaError>
        {
            auto Stmt = GetStmt(A, CurrentIdx, Optional);
            if (!Stmt)
            {
                return std::unexpected(std::move(Stmt.error()));
            }
            if (*Stmt == nullptr)
            {
                return nullptr;
            }
            if ((*Stmt)->kind() != hir::HirStmtKind::Block)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "expected HirBlockStmt reference", Cb.Section, Cb.RecordIndex));
            }
            return static_cast<const hir::HirBlockStmt*>(*Stmt);
        };

        for (std::uint32_t I = 0U; I < NodeCount; ++I)
        {
            const auto& Node = RawNodes[I];
            auto NodeOrig = Cb.DecodeHirOrigin(Node.OriginRef);
            if (!NodeOrig)
            {
                Builder.abandonDraft();
                return std::unexpected(std::move(NodeOrig.error()));
            }
            const auto NodeSource = std::get<0>(*NodeOrig);
            const auto NodeSpan = std::get<1>(*NodeOrig);
            const auto NodeOriginId = std::get<2>(*NodeOrig);
            Builder.setCurrentSource(NodeSource, NodeOriginId);

            // Forbid coroutine nodes inside CheckedHirEvalBody.
            if (Node.KindName == "HirAwaitExpr" || Node.KindName == "HirYieldStmt" || Node.KindName == "HirGeneratorNextExpr")
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "coroutine HIR node '" + Node.KindName + "' is forbidden in CheckedHirEvalBody", Cb.Section, Cb.RecordIndex));
            }

            const auto& F = Node.Fields;
            if (Node.KindName.ends_with("Expr"))
            {
                const auto* TypeF = findField(F, "Type");
                const auto* CatF = findField(F, "Category");
                const auto* PackF = findField(F, "IsUnalignedPacked");
                if (!TypeF || !CatF || !PackF || TypeF->Value.Tag != AtomTag::CanonicalType || CatF->Value.Tag != AtomTag::Enum || PackF->Value.Tag != AtomTag::Bool)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed common HirExpr header fields", Cb.Section, Cb.RecordIndex));
                }
                auto ExprType = Cb.DecodeType(TypeF->Value.RefVal);
                const auto Cat = parsePlaceCategory(CatF->Value.EnumOrStringVal);
                if (!ExprType || !Cat)
                {
                    Builder.abandonDraft();
                    return std::unexpected(ExprType ? makeWireError(Cb.ArtifactPath, "unknown PlaceCategory", Cb.Section, Cb.RecordIndex) : std::move(ExprType.error()));
                }
                const auto Packed = PackF->Value.BoolVal ? hir::PackedAccess::UnalignedPacked : hir::PackedAccess::Aligned;

                if (Node.KindName == "HirConstValExpr")
                {
                    const auto* ValF = findField(F, "Value");
                    if (!ValF || ValF->Value.Tag != AtomTag::Value)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirConstValExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Val = Cb.DecodeConstVal(ValF->Value.RefVal);
                    if (!Val)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Val.error()));
                    }
                    Exprs[I] = Builder.buildConstVal(*Val, *ExprType, *Cat, NodeSpan);
                }
                else if (Node.KindName == "HirSlotRefExpr")
                {
                    const auto* SlotF = findField(F, "Slot");
                    if (!SlotF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.UnsignedVal >= SlotCount)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirSlotRefExpr Slot", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildSlotRef(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.UnsignedVal)}, *ExprType, *Cat, NodeSpan);
                }
                else if (Node.KindName == "HirGlobalRefExpr")
                {
                    const auto* DefF = findField(F, "GlobalDef");
                    const auto* InstF = findField(F, "HostInstance");
                    if (!DefF || !InstF || DefF->Value.Tag != AtomTag::EntityRef)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirGlobalRefExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Def = Cb.DecodeEntity(DefF->Value.EntityVal);
                    if (!Def)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Def.error()));
                    }
                    const hir::MonomorphKey* Inst = nullptr;
                    if (InstF->Value.Tag == AtomTag::InstanceTypeRef)
                    {
                        auto InstRes = Cb.DecodeInstance(InstF->Value.RefVal);
                        if (!InstRes)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(InstRes.error()));
                        }
                        Inst = *InstRes;
                    }
                    Exprs[I] = Builder.buildGlobalRef(*Def, Inst, *ExprType, *Cat, NodeSpan);
                }
                else if (Node.KindName == "HirFuncRefExpr")
                {
                    const auto* DefF = findField(F, "FuncDef");
                    const auto* InstF = findField(F, "InstanceKey");
                    if (!DefF || !InstF || DefF->Value.Tag != AtomTag::EntityRef)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirFuncRefExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Def = Cb.DecodeEntity(DefF->Value.EntityVal);
                    if (!Def)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Def.error()));
                    }
                    const hir::MonomorphKey* Inst = nullptr;
                    if (InstF->Value.Tag == AtomTag::InstanceTypeRef)
                    {
                        auto InstRes = Cb.DecodeInstance(InstF->Value.RefVal);
                        if (!InstRes)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(InstRes.error()));
                        }
                        Inst = *InstRes;
                    }
                    Exprs[I] = Builder.buildFuncRef(*Def, Inst, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirFieldAccessExpr")
                {
                    const auto* BaseF = findField(F, "Base");
                    const auto* IdxF = findField(F, "FieldIndex");
                    if (!BaseF || !IdxF || IdxF->Value.Tag != AtomTag::Unsigned)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirFieldAccessExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Base = GetExpr(BaseF->Value, I, false);
                    if (!Base)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Base.error()));
                    }
                    Exprs[I] = Builder.buildFieldAccess(*Base, static_cast<std::uint32_t>(IdxF->Value.UnsignedVal), *ExprType, *Cat, Packed, NodeSpan);
                }
                else if (Node.KindName == "HirTupleElementExpr")
                {
                    const auto* BaseF = findField(F, "Base");
                    const auto* IdxF = findField(F, "ElementIndex");
                    if (!BaseF || !IdxF || IdxF->Value.Tag != AtomTag::Unsigned)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirTupleElementExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Base = GetExpr(BaseF->Value, I, false);
                    if (!Base)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Base.error()));
                    }
                    Exprs[I] = Builder.buildTupleElement(*Base, static_cast<std::uint32_t>(IdxF->Value.UnsignedVal), *ExprType, *Cat, Packed, NodeSpan);
                }
                else if (Node.KindName == "HirArrayOrSliceIndexExpr")
                {
                    const auto* BaseF = findField(F, "Base");
                    const auto* IdxF = findField(F, "IndexExpr");
                    const auto* UnchkF = findField(F, "Unchecked");
                    if (!BaseF || !IdxF || !UnchkF || UnchkF->Value.Tag != AtomTag::Bool)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirArrayOrSliceIndexExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Base = GetExpr(BaseF->Value, I, false);
                    auto Idx = GetExpr(IdxF->Value, I, false);
                    if (!Base || !Idx)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(!Base ? std::move(Base.error()) : std::move(Idx.error()));
                    }
                    Exprs[I] = Builder.buildArrayOrSliceIndex(*Base, *Idx, *ExprType, *Cat, UnchkF->Value.BoolVal ? hir::BoundsCheckMode::Unchecked : hir::BoundsCheckMode::Checked, Packed, NodeSpan);
                }
                else if (Node.KindName == "HirSliceRangeExpr")
                {
                    const auto* BaseF = findField(F, "Base");
                    const auto* StartF = findField(F, "StartExpr");
                    const auto* EndF = findField(F, "EndExpr");
                    const auto* IncF = findField(F, "Inclusive");
                    if (!BaseF || !StartF || !EndF || !IncF || IncF->Value.Tag != AtomTag::Bool)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSliceRangeExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Base = GetExpr(BaseF->Value, I, false);
                    auto Start = GetExpr(StartF->Value, I, true);
                    auto End = GetExpr(EndF->Value, I, true);
                    if (!Base || !Start || !End)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirSliceRangeExpr operand", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildSliceRange(*Base, *Start, *End, IncF->Value.BoolVal, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirDerefExpr")
                {
                    const auto* PtrF = findField(F, "PtrExpr");
                    if (!PtrF)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirDerefExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Ptr = GetExpr(PtrF->Value, I, false);
                    if (!Ptr)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Ptr.error()));
                    }
                    Exprs[I] = Builder.buildDeref(*Ptr, *ExprType, *Cat, NodeSpan);
                }
                else if (Node.KindName == "HirBindRefExpr")
                {
                    const auto* TargetF = findField(F, "TargetPlace");
                    const auto* ConstF = findField(F, "IsConstRef");
                    if (!TargetF || !ConstF || ConstF->Value.Tag != AtomTag::Bool)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirBindRefExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Target = GetExpr(TargetF->Value, I, false);
                    if (!Target)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Target.error()));
                    }
                    Exprs[I] = Builder.buildBindRef(*Target, ConstF->Value.BoolVal ? hir::Qualifier::Const : hir::Qualifier::Mut, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirAddressOfExpr")
                {
                    const auto* PlaceF = findField(F, "PlaceExpr");
                    const auto* UnionF = findField(F, "IsDirectUnionFieldAddr");
                    if (!PlaceF || !UnionF || UnionF->Value.Tag != AtomTag::Bool)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirAddressOfExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Place = GetExpr(PlaceF->Value, I, false);
                    if (!Place)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Place.error()));
                    }
                    Exprs[I] = Builder.buildAddressOf(*Place, *ExprType, NodeSpan, UnionF->Value.BoolVal);
                }
                else if (Node.KindName == "HirMoveSlotExpr")
                {
                    const auto* SlotF = findField(F, "Slot");
                    const auto* PathF = findField(F, "PartialMovePath");
                    if (!SlotF || !PathF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.UnsignedVal >= SlotCount || PathF->Value.Tag != AtomTag::Sequence)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirMoveSlotExpr", Cb.Section, Cb.RecordIndex));
                    }
                    std::vector<hir::PartialMoveStep> Steps;
                    for (const auto& StepAtom : PathF->Value.SequenceVal)
                    {
                        auto Step = decodePartialMoveStep(StepAtom, SlotCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                        if (!Step)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(Step.error()));
                        }
                        Steps.push_back(*Step);
                    }
                    Exprs[I] = Builder.buildMoveSlot(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.UnsignedVal)}, *ExprType, NodeSpan, Steps);
                }
                else if (Node.KindName == "HirUnaryArithExpr")
                {
                    const auto* OpF = findField(F, "Op");
                    const auto* OperandF = findField(F, "Operand");
                    if (!OpF || !OperandF || OpF->Value.Tag != AtomTag::Enum)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirUnaryArithExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto Op = parseHirUnaryOpWire(OpF->Value.EnumOrStringVal);
                    auto Operand = GetExpr(OperandF->Value, I, false);
                    if (!Op || !Operand)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirUnaryArithExpr op or operand", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildUnaryArith(*Op, *Operand, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirBinaryArithExpr")
                {
                    const auto* OpF = findField(F, "Op");
                    const auto* LhsF = findField(F, "Lhs");
                    const auto* RhsF = findField(F, "Rhs");
                    if (!OpF || !LhsF || !RhsF || OpF->Value.Tag != AtomTag::Enum)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirBinaryArithExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto Op = parseHirBinaryOpWire(OpF->Value.EnumOrStringVal);
                    auto Lhs = GetExpr(LhsF->Value, I, false);
                    auto Rhs = GetExpr(RhsF->Value, I, false);
                    if (!Op || !Lhs || !Rhs)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirBinaryArithExpr", Cb.Section, Cb.RecordIndex));
                    }
                    // Structural type validation: arithmetic/bitwise/comparison operands must not be void/error.
                    if (Types.get((*Lhs)->type()).Kind == hir::SemTypeKind::Void || Types.get((*Rhs)->type()).Kind == hir::SemTypeKind::Void || Types.get((*Lhs)->type()).Kind == hir::SemTypeKind::Error || Types.get((*Rhs)->type()).Kind == hir::SemTypeKind::Error)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "HirBinaryArithExpr operand has invalid Void/Error type", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildBinaryArith(*Op, *Lhs, *Rhs, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirShortCircuitLogicalExpr")
                {
                    const auto* OpF = findField(F, "Op");
                    const auto* LhsF = findField(F, "Lhs");
                    const auto* RhsF = findField(F, "Rhs");
                    if (!OpF || !LhsF || !RhsF || OpF->Value.Tag != AtomTag::Enum)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirShortCircuitLogicalExpr", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirLogicalOpKind Op = hir::HirLogicalOpKind::And;
                    if (OpF->Value.EnumOrStringVal == "Or")
                    {
                        Op = hir::HirLogicalOpKind::Or;
                    }
                    else if (OpF->Value.EnumOrStringVal != "And")
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HirLogicalOpKind", Cb.Section, Cb.RecordIndex));
                    }
                    auto Lhs = GetExpr(LhsF->Value, I, false);
                    auto Rhs = GetExpr(RhsF->Value, I, false);
                    if (!Lhs || !Rhs)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirShortCircuitLogicalExpr operand", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildShortCircuitLogical(Op, *Lhs, *Rhs, NodeSpan);
                }
                else if (Node.KindName == "HirCastExpr")
                {
                    const auto* CastF = findField(F, "CastKind");
                    const auto* OpF = findField(F, "Operand");
                    const auto* TestF = findField(F, "TestedTargetType");
                    if (!CastF || !OpF || !TestF || CastF->Value.Tag != AtomTag::Enum)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCastExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto CastKind = parseHirCastWire(CastF->Value.EnumOrStringVal);
                    auto Operand = GetExpr(OpF->Value, I, false);
                    if (!CastKind || !Operand)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCastExpr", Cb.Section, Cb.RecordIndex));
                    }
                    hir::TypeId Tested;
                    if (TestF->Value.Tag == AtomTag::CanonicalType)
                    {
                        auto T = Cb.DecodeType(TestF->Value.RefVal);
                        if (!T)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(T.error()));
                        }
                        Tested = *T;
                    }
                    Exprs[I] = Builder.buildCast(*CastKind, *Operand, *ExprType, NodeSpan, Tested);
                }
                else if (Node.KindName == "HirCheckCastExpr")
                {
                    const auto* OpF = findField(F, "Operand");
                    if (!OpF)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCheckCastExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Operand = GetExpr(OpF->Value, I, false);
                    if (!Operand)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Operand.error()));
                    }
                    Exprs[I] = Builder.buildCheckCast(*Operand, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirCallExpr")
                {
                    const auto* KindF = findField(F, "TargetKind");
                    const auto* ArgsF = findField(F, "OrderedEvalArgs");
                    const auto* MapF = findField(F, "ParamToEvalOrderMap");
                    const auto* VarF = findField(F, "VariadicEvalIndices");
                    const auto* SretSlotF = findField(F, "SretDestSlot");
                    const auto* SretPlaceF = findField(F, "SretDestPlace");
                    const auto* SretKindF = findField(F, "SretTargetKind");
                    const auto* NoRetF = findField(F, "IsNoReturn");
                    const auto* ExplMoveF = findField(F, "IsExplicitCalleeMove");
                    if (!KindF || !ArgsF || !MapF || !VarF || !SretSlotF || !SretPlaceF || !SretKindF || !NoRetF || !ExplMoveF || KindF->Value.Tag != AtomTag::Enum || ArgsF->Value.Tag != AtomTag::Sequence || MapF->Value.Tag != AtomTag::Sequence || VarF->Value.Tag != AtomTag::Sequence || SretKindF->Value.Tag != AtomTag::Enum || NoRetF->Value.Tag != AtomTag::Bool || ExplMoveF->Value.Tag != AtomTag::Bool)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCallExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto SretKind = parseConstructTargetKind(SretKindF->Value.EnumOrStringVal);
                    if (!SretKind)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCallExpr SretTargetKind", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirCallDesc Desc;
                    Desc.ResultType = *ExprType;
                    Desc.Category = *Cat;
                    Desc.IsUnalignedPacked = PackF->Value.BoolVal;
                    Desc.Span = NodeSpan;
                    Desc.SretTargetKind = *SretKind;
                    Desc.IsNoReturn = NoRetF->Value.BoolVal;

                    std::vector<const hir::HirExpr*> EvalArgs;
                    for (const auto& A : ArgsF->Value.SequenceVal)
                    {
                        auto E = GetExpr(A, I, false);
                        if (!E)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(E.error()));
                        }
                        EvalArgs.push_back(*E);
                    }
                    std::vector<std::uint32_t> ParamMap;
                    for (const auto& M : MapF->Value.SequenceVal)
                    {
                        if (M.Tag != AtomTag::Unsigned || M.UnsignedVal >= EvalArgs.size())
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCallExpr ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        ParamMap.push_back(static_cast<std::uint32_t>(M.UnsignedVal));
                    }
                    std::vector<std::uint32_t> VarIdx;
                    for (const auto& V : VarF->Value.SequenceVal)
                    {
                        if (V.Tag != AtomTag::Unsigned || V.UnsignedVal >= EvalArgs.size())
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCallExpr VariadicEvalIndices", Cb.Section, Cb.RecordIndex));
                        }
                        VarIdx.push_back(static_cast<std::uint32_t>(V.UnsignedVal));
                    }
                    Desc.OrderedEvalArgs = EvalArgs;
                    Desc.ParamToEvalOrderMap = ParamMap;
                    Desc.VariadicEvalIndices = VarIdx;
                    if (SretSlotF->Value.Tag == AtomTag::Unsigned)
                    {
                        if (SretSlotF->Value.UnsignedVal >= SlotCount)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirCallExpr SretDestSlot out of range", Cb.Section, Cb.RecordIndex));
                        }
                        Desc.SretDestination = hir::HirDestination::slot(hir::LocalSlotId{static_cast<std::uint32_t>(SretSlotF->Value.UnsignedVal)});
                    }
                    else if (SretPlaceF->Value.Tag == AtomTag::NodeOrdinal)
                    {
                        auto Place = GetExpr(SretPlaceF->Value, I, false);
                        if (!Place)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(Place.error()));
                        }
                        Desc.SretDestination = hir::HirDestination::place(*Place);
                    }

                    const std::string_view TKind = KindF->Value.EnumOrStringVal;
                    if (TKind == "Direct")
                    {
                        const auto* DefF = findField(F, "CalleeDef");
                        const auto* InstF = findField(F, "CalleeInstance");
                        const auto* RecvF = findField(F, "ReceiverOrCalleeExpr");
                        if (!DefF || !InstF || !RecvF || DefF->Value.Tag != AtomTag::EntityRef || ExplMoveF->Value.BoolVal)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed Direct HirCallExpr", Cb.Section, Cb.RecordIndex));
                        }
                        auto Def = Cb.DecodeEntity(DefF->Value.EntityVal);
                        if (!Def)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(Def.error()));
                        }
                        const hir::MonomorphKey* Inst = nullptr;
                        if (InstF->Value.Tag == AtomTag::InstanceTypeRef)
                        {
                            auto InstRes = Cb.DecodeInstance(InstF->Value.RefVal);
                            if (!InstRes)
                            {
                                Builder.abandonDraft();
                                return std::unexpected(std::move(InstRes.error()));
                            }
                            Inst = *InstRes;
                        }
                        auto Recv = GetExpr(RecvF->Value, I, true);
                        if (!Recv)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(Recv.error()));
                        }
                        Desc.Target = hir::HirDirectCallTarget{*Def, Inst, *Recv};
                    }
                    else if (TKind == "IndirectTwoSlot" || TKind == "IndirectSingleSlot")
                    {
                        const auto* CalleeF = findField(F, "ReceiverOrCalleeExpr");
                        if (!CalleeF || (TKind == "IndirectSingleSlot" && ExplMoveF->Value.BoolVal))
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed Indirect HirCallExpr", Cb.Section, Cb.RecordIndex));
                        }
                        auto Callee = GetExpr(CalleeF->Value, I, false);
                        if (!Callee)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(Callee.error()));
                        }
                        const auto IndKind = (TKind == "IndirectSingleSlot") ? hir::IndirectCallKind::SingleSlotFuncPtr : (ExplMoveF->Value.BoolVal ? hir::IndirectCallKind::TwoSlotFuncExplicitMove : hir::IndirectCallKind::TwoSlotFunc);
                        Desc.Target = hir::HirIndirectCallTarget{*Callee, IndKind};
                    }
                    else if (TKind == "ClassVirtual" || TKind == "InterfaceVirtual")
                    {
                        const auto* RecvF = findField(F, "ReceiverOrCalleeExpr");
                        const auto* SlotIdxF = findField(F, "VirtualSlotIndex");
                        const auto* IfaceF = findField(F, "VirtualInterfaceType");
                        if (!RecvF || !SlotIdxF || !IfaceF || SlotIdxF->Value.Tag != AtomTag::Unsigned || ExplMoveF->Value.BoolVal)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed Virtual HirCallExpr", Cb.Section, Cb.RecordIndex));
                        }
                        auto Recv = GetExpr(RecvF->Value, I, false);
                        if (!Recv)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(Recv.error()));
                        }
                        std::optional<hir::TypeId> IfaceType;
                        if (IfaceF->Value.Tag == AtomTag::CanonicalType)
                        {
                            auto T = Cb.DecodeType(IfaceF->Value.RefVal);
                            if (!T)
                            {
                                Builder.abandonDraft();
                                return std::unexpected(std::move(T.error()));
                            }
                            IfaceType = *T;
                        }
                        Desc.Target = hir::HirVirtualCallTarget{*Recv, static_cast<std::uint32_t>(SlotIdxF->Value.UnsignedVal), IfaceType};
                    }
                    else if (TKind == "Intrinsic")
                    {
                        const auto* IntrKindF = findField(F, "IntrinsicKind");
                        const auto* SubOpF = findField(F, "IntrinsicSubOp");
                        const auto* TTypeF = findField(F, "IntrinsicTargetType");
                        const auto* ElemF = findField(F, "IntrinsicElementInit");
                        const auto* DirectF = findField(F, "IntrinsicDirectCallee");
                        const auto* DirectInstF = findField(F, "IntrinsicCalleeInstance");
                        if (!IntrKindF || !SubOpF || !TTypeF || !ElemF || !DirectF || !DirectInstF || IntrKindF->Value.Tag != AtomTag::Enum || SubOpF->Value.Tag != AtomTag::Unsigned)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed Intrinsic HirCallExpr", Cb.Section, Cb.RecordIndex));
                        }
                        const auto IntrKind = parseHirIntrinsicWire(IntrKindF->Value.EnumOrStringVal);
                        if (!IntrKind)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HirIntrinsicKind", Cb.Section, Cb.RecordIndex));
                        }
                        hir::HirIntrinsicCallTarget Target;
                        Target.Kind = *IntrKind;
                        if (SubOpF->Value.UnsignedVal > std::numeric_limits<std::uint16_t>::max() || !Target.setSubOpFromRaw(Target.Kind, static_cast<std::uint16_t>(SubOpF->Value.UnsignedVal)))
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid IntrinsicSubOp for HirIntrinsicKind", Cb.Section, Cb.RecordIndex));
                        }
                        if (TTypeF->Value.Tag == AtomTag::CanonicalType)
                        {
                            auto T = Cb.DecodeType(TTypeF->Value.RefVal);
                            if (!T)
                            {
                                Builder.abandonDraft();
                                return std::unexpected(std::move(T.error()));
                            }
                            Target.TargetType = *T;
                        }
                        auto ElemInit = GetExpr(ElemF->Value, I, true);
                        if (!ElemInit)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(ElemInit.error()));
                        }
                        Target.ElementInit = *ElemInit;
                        if (DirectF->Value.Tag == AtomTag::EntityRef)
                        {
                            auto D = Cb.DecodeEntity(DirectF->Value.EntityVal);
                            if (!D)
                            {
                                Builder.abandonDraft();
                                return std::unexpected(std::move(D.error()));
                            }
                            Target.DirectCallee = *D;
                        }
                        if (DirectInstF->Value.Tag == AtomTag::InstanceTypeRef)
                        {
                            auto Inst = Cb.DecodeInstance(DirectInstF->Value.RefVal);
                            if (!Inst)
                            {
                                Builder.abandonDraft();
                                return std::unexpected(std::move(Inst.error()));
                            }
                            Target.CalleeInstance = *Inst;
                        }
                        if (Target.Kind == hir::HirIntrinsicKind::TakeBufferElement)
                        {
                            const auto ExpectedTake = Session.wellKnownItems().tryGet(sema::WellKnownItemKind::TakeBufferElementIntrinsic);
                            if (!ExpectedTake || !Target.DirectCallee.valid() || Target.DirectCallee != *ExpectedTake)
                            {
                                Builder.abandonDraft();
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "unauthorized or mismatched TakeBufferElement intrinsic binding", Cb.Section, Cb.RecordIndex));
                            }
                        }
                        Desc.Target = Target;
                    }
                    else
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HirCallExpr TargetKind", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildCall(Desc);
                    if (Exprs[I] == nullptr)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCallExpr argument mapping", Cb.Section, Cb.RecordIndex));
                    }
                }
                else if (Node.KindName == "HirConstructExpr")
                {
                    const auto* PlanF = findField(F, "Plan");
                    const auto* SlotF = findField(F, "DestSlot");
                    const auto* PlaceF = findField(F, "DestPlace");
                    const auto* ModeF = findField(F, "ArrayMode");
                    const auto* ProjsF = findField(F, "ArrayProjections");
                    const auto* ArgsF = findField(F, "OrderedEvalArgs");
                    const auto* MapF = findField(F, "ParamToEvalOrderMap");
                    if (!PlanF || !SlotF || !PlaceF || !ModeF || !ProjsF || !ArgsF || !MapF || ModeF->Value.Tag != AtomTag::Enum || ProjsF->Value.Tag != AtomTag::Sequence || ArgsF->Value.Tag != AtomTag::Sequence || MapF->Value.Tag != AtomTag::Sequence)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirConstructExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Plan = decodeConstructPlan(PlanF->Value, Arena, Cb);
                    const auto ArrayMode = parseConstructArrayMode(ModeF->Value.EnumOrStringVal);
                    if (!Plan || !ArrayMode)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(!Plan ? std::move(Plan.error()) : makeWireError(Cb.ArtifactPath, "unknown ConstructArrayMode", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirDestination Dest;
                    if (SlotF->Value.Tag == AtomTag::Unsigned)
                    {
                        if (SlotF->Value.UnsignedVal >= SlotCount)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr DestSlot out of range", Cb.Section, Cb.RecordIndex));
                        }
                        Dest = hir::HirDestination::slot(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.UnsignedVal)});
                    }
                    else if (PlaceF->Value.Tag == AtomTag::NodeOrdinal)
                    {
                        auto P = GetExpr(PlaceF->Value, I, false);
                        if (!P)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(P.error()));
                        }
                        Dest = hir::HirDestination::place(*P);
                    }
                    std::vector<hir::HirArrayProjection> Projs;
                    for (const auto& PAtom : ProjsF->Value.SequenceVal)
                    {
                        if (PAtom.Tag != AtomTag::Record)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirArrayProjection", Cb.Section, Cb.RecordIndex));
                        }
                        const auto* FirstF = findField(PAtom.RecordVal, "FirstElement");
                        const auto* LenF = findField(PAtom.RecordVal, "Length");
                        const auto* SpreadF = findField(PAtom.RecordVal, "IsSpread");
                        const auto* CastF = findField(PAtom.RecordVal, "ElementCast");
                        if (!FirstF || !LenF || !SpreadF || !CastF || FirstF->Value.Tag != AtomTag::Unsigned || LenF->Value.Tag != AtomTag::Unsigned || SpreadF->Value.Tag != AtomTag::Bool)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirArrayProjection fields", Cb.Section, Cb.RecordIndex));
                        }
                        std::optional<hir::HirCastKind> ElemCast;
                        if (CastF->Value.Tag == AtomTag::Enum)
                        {
                            ElemCast = parseHirCastWire(CastF->Value.EnumOrStringVal);
                            if (!ElemCast)
                            {
                                Builder.abandonDraft();
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown ElementCast", Cb.Section, Cb.RecordIndex));
                            }
                        }
                        Projs.push_back({FirstF->Value.UnsignedVal, LenF->Value.UnsignedVal, SpreadF->Value.BoolVal, ElemCast});
                    }
                    std::vector<const hir::HirExpr*> EvalArgs;
                    for (const auto& A : ArgsF->Value.SequenceVal)
                    {
                        auto E = GetExpr(A, I, false);
                        if (!E)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(E.error()));
                        }
                        EvalArgs.push_back(*E);
                    }
                    std::vector<std::uint32_t> ParamMap;
                    for (const auto& M : MapF->Value.SequenceVal)
                    {
                        if (M.Tag != AtomTag::Unsigned || M.UnsignedVal >= EvalArgs.size())
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirConstructExpr ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        ParamMap.push_back(static_cast<std::uint32_t>(M.UnsignedVal));
                    }
                    if (Plan->InitKind == hir::ConstructInitKind::ArrayElementsOrRepeat)
                    {
                        if (!Types.contains(Plan->ConstructedType))
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr invalid array type", Cb.Section, Cb.RecordIndex));
                        }
                        const auto& ArrayInfo = Types.get(Plan->ConstructedType);
                        if (ArrayInfo.Kind != hir::SemTypeKind::Array || !ParamMap.empty())
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr array construction requires an array and empty ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        if (*ArrayMode != hir::ConstructArrayMode::Elements)
                        {
                            if (EvalArgs.size() != 1U || EvalArgs.front() == nullptr || !Projs.empty())
                            {
                                Builder.abandonDraft();
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr array repeat/default requires single arg and no projections", Cb.Section, Cb.RecordIndex));
                            }
                        }
                        else
                        {
                            if (!Projs.empty() && Projs.size() != EvalArgs.size())
                            {
                                Builder.abandonDraft();
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr array projection count mismatch", Cb.Section, Cb.RecordIndex));
                            }
                            std::uint64_t Offset = 0U;
                            for (std::size_t J = 0U; J < EvalArgs.size(); ++J)
                            {
                                const auto* Val = EvalArgs[J];
                                const auto Part = Projs.empty() ? hir::HirArrayProjection{Offset} : Projs[J];
                                if (Val == nullptr || Part.FirstElement != Offset || Part.Length > ArrayInfo.ArrayCount - Offset)
                                {
                                    Builder.abandonDraft();
                                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr invalid array projection interval", Cb.Section, Cb.RecordIndex));
                                }
                                if (Part.IsSpread)
                                {
                                    if (!Types.contains(Val->type()) || Types.get(Val->type()).Kind != hir::SemTypeKind::Array || Types.get(Val->type()).ArrayCount != Part.Length)
                                    {
                                        Builder.abandonDraft();
                                        return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr invalid array spread source", Cb.Section, Cb.RecordIndex));
                                    }
                                }
                                else if (Part.Length != 1U || Part.ElementCast.has_value())
                                {
                                    Builder.abandonDraft();
                                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr invalid array element projection", Cb.Section, Cb.RecordIndex));
                                }
                                Offset += Part.Length;
                            }
                            if (Offset != ArrayInfo.ArrayCount)
                            {
                                Builder.abandonDraft();
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr array construction does not cover all elements", Cb.Section, Cb.RecordIndex));
                            }
                        }
                    }
                    else if (*ArrayMode != hir::ConstructArrayMode::Elements || !Projs.empty())
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr non-array construction cannot use array mode or projections", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildConstruct(*Plan, Dest, EvalArgs, ParamMap, NodeSpan, *ArrayMode, Projs);
                }
                else if (Node.KindName == "HirHeapNewExpr")
                {
                    const auto* PlanF = findField(F, "Plan");
                    const auto* ArgsF = findField(F, "OrderedEvalArgs");
                    const auto* MapF = findField(F, "ParamToEvalOrderMap");
                    if (!PlanF || !ArgsF || !MapF || ArgsF->Value.Tag != AtomTag::Sequence || MapF->Value.Tag != AtomTag::Sequence)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirHeapNewExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Plan = decodeConstructPlan(PlanF->Value, Arena, Cb);
                    if (!Plan)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Plan.error()));
                    }
                    std::vector<const hir::HirExpr*> EvalArgs;
                    for (const auto& A : ArgsF->Value.SequenceVal)
                    {
                        auto E = GetExpr(A, I, false);
                        if (!E)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(E.error()));
                        }
                        EvalArgs.push_back(*E);
                    }
                    std::vector<std::uint32_t> ParamMap;
                    for (const auto& M : MapF->Value.SequenceVal)
                    {
                        if (M.Tag != AtomTag::Unsigned || M.UnsignedVal >= EvalArgs.size())
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirHeapNewExpr ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        ParamMap.push_back(static_cast<std::uint32_t>(M.UnsignedVal));
                    }
                    Exprs[I] = Builder.buildHeapNew(*Plan, EvalArgs, ParamMap, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirPlacementNewExpr")
                {
                    const auto* PlanF = findField(F, "Plan");
                    const auto* AddrF = findField(F, "PlacementAddress");
                    const auto* UnionF = findField(F, "IsDirectUnionFieldAddr");
                    const auto* ArgsF = findField(F, "OrderedEvalArgs");
                    const auto* MapF = findField(F, "ParamToEvalOrderMap");
                    if (!PlanF || !AddrF || !UnionF || !ArgsF || !MapF || UnionF->Value.Tag != AtomTag::Bool || ArgsF->Value.Tag != AtomTag::Sequence || MapF->Value.Tag != AtomTag::Sequence)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirPlacementNewExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Plan = decodeConstructPlan(PlanF->Value, Arena, Cb);
                    auto Addr = GetExpr(AddrF->Value, I, false);
                    if (!Plan || !Addr)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(!Plan ? std::move(Plan.error()) : std::move(Addr.error()));
                    }
                    std::vector<const hir::HirExpr*> EvalArgs;
                    for (const auto& A : ArgsF->Value.SequenceVal)
                    {
                        auto E = GetExpr(A, I, false);
                        if (!E)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(E.error()));
                        }
                        EvalArgs.push_back(*E);
                    }
                    std::vector<std::uint32_t> ParamMap;
                    for (const auto& M : MapF->Value.SequenceVal)
                    {
                        if (M.Tag != AtomTag::Unsigned || M.UnsignedVal >= EvalArgs.size())
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirPlacementNewExpr ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        ParamMap.push_back(static_cast<std::uint32_t>(M.UnsignedVal));
                    }
                    Exprs[I] = Builder.buildPlacementNew(*Plan, *Addr, EvalArgs, ParamMap, *ExprType, NodeSpan, UnionF->Value.BoolVal);
                }
                else if (Node.KindName == "HirHeapDeleteExpr")
                {
                    const auto* PtrF = findField(F, "PtrExpr");
                    auto Ptr = PtrF ? GetExpr(PtrF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirHeapDeleteExpr", Cb.Section, Cb.RecordIndex));
                    if (!Ptr)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Ptr.error()));
                    }
                    Exprs[I] = Builder.buildHeapDelete(*Ptr, NodeSpan);
                }
                else if (Node.KindName == "HirMovePlaceExpr")
                {
                    const auto* PlaceF = findField(F, "PlaceExpr");
                    auto Place = PlaceF ? GetExpr(PlaceF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirMovePlaceExpr", Cb.Section, Cb.RecordIndex));
                    if (!Place)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Place.error()));
                    }
                    Exprs[I] = Builder.buildMovePlace(*Place, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirExplicitDeinitExpr")
                {
                    const auto* PlaceF = findField(F, "PlaceExpr");
                    auto Place = PlaceF ? GetExpr(PlaceF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirExplicitDeinitExpr", Cb.Section, Cb.RecordIndex));
                    if (!Place)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Place.error()));
                    }
                    Exprs[I] = Builder.buildExplicitDeinit(*Place, NodeSpan);
                }
                else if (Node.KindName == "HirMakeClosureExpr")
                {
                    const auto* SlotF = findField(F, "DestSlot");
                    const auto* PlaceF = findField(F, "DestPlace");
                    const auto* CapsF = findField(F, "CaptureInits");
                    if (!SlotF || !PlaceF || !CapsF || CapsF->Value.Tag != AtomTag::Sequence)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirMakeClosureExpr", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirDestination Dest;
                    if (SlotF->Value.Tag == AtomTag::Unsigned)
                    {
                        if (SlotF->Value.UnsignedVal >= SlotCount)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirMakeClosureExpr DestSlot out of range", Cb.Section, Cb.RecordIndex));
                        }
                        Dest = hir::HirDestination::slot(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.UnsignedVal)});
                    }
                    else if (PlaceF->Value.Tag == AtomTag::NodeOrdinal)
                    {
                        auto P = GetExpr(PlaceF->Value, I, false);
                        if (!P)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(P.error()));
                        }
                        Dest = hir::HirDestination::place(*P);
                    }
                    std::vector<const hir::HirExpr*> Caps;
                    for (const auto& C : CapsF->Value.SequenceVal)
                    {
                        auto E = GetExpr(C, I, false);
                        if (!E)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(E.error()));
                        }
                        Caps.push_back(*E);
                    }
                    Exprs[I] = Builder.buildMakeClosure(*ExprType, Dest, Caps, NodeSpan);
                }
                else if (Node.KindName == "HirDynamicReflectQueryExpr")
                {
                    const auto* QKF = findField(F, "QueryKind");
                    const auto* OpF = findField(F, "Operand");
                    if (!QKF || !OpF || QKF->Value.Tag != AtomTag::Enum)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirDynamicReflectQueryExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto QK = parseDynamicReflectQueryKind(QKF->Value.EnumOrStringVal);
                    auto Op = GetExpr(OpF->Value, I, false);
                    if (!QK || !Op)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirDynamicReflectQueryExpr", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildDynamicReflectQuery(*QK, *Op, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirEvalQuoteExpr")
                {
                    const auto* QTF = findField(F, "QuoteTemplate");
                    const auto* SKF = findField(F, "SlotKind");
                    const auto* ArgsF = findField(F, "OrderedArgs");
                    if (!QTF || !SKF || !ArgsF || QTF->Value.Tag != AtomTag::QuoteTemplate || SKF->Value.Tag != AtomTag::Enum || ArgsF->Value.Tag != AtomTag::Sequence)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirEvalQuoteExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto SK = parseCodeSlotKindWire(SKF->Value.EnumOrStringVal);
                    auto QtId = Cb.DecodeQuoteTemplate(QTF->Value.RefVal);
                    if (!SK || !QtId)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(!QtId ? std::move(QtId.error()) : makeWireError(Cb.ArtifactPath, "unknown CodeSlotKind", Cb.Section, Cb.RecordIndex));
                    }
                    std::vector<hir::HirQuoteArg> QArgs;
                    for (const auto& QA : ArgsF->Value.SequenceVal)
                    {
                        if (QA.Tag != AtomTag::Record)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirQuoteArg", Cb.Section, Cb.RecordIndex));
                        }
                        const auto* EF = findField(QA.RecordVal, "Expr");
                        const auto* DF = findField(QA.RecordVal, "IsDynamicIdent");
                        if (!EF || !DF || DF->Value.Tag != AtomTag::Bool)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirQuoteArg fields", Cb.Section, Cb.RecordIndex));
                        }
                        auto E = GetExpr(EF->Value, I, false);
                        if (!E)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(E.error()));
                        }
                        QArgs.push_back({DF->Value.BoolVal, *E});
                    }
                    Exprs[I] = Builder.buildEvalQuote(*SK, *QtId, QArgs, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirConstructMetaTypeExpr")
                {
                    const auto* CKF = findField(F, "ConstructKind");
                    const auto* AbiF = findField(F, "FuncAbi");
                    const auto* SpellF = findField(F, "FuncSpelling");
                    const auto* VarF = findField(F, "IsCVariadic");
                    const auto* QualF = findField(F, "Qual");
                    const auto* TplF = findField(F, "TemplateDef");
                    const auto* ParF = findField(F, "ParentMetaTypeExpr");
                    const auto* OpsF = findField(F, "TypeOrValueOperands");
                    const auto* MapF = findField(F, "ParamIndexMap");
                    if (!CKF || !AbiF || !SpellF || !VarF || !QualF || !TplF || !ParF || !OpsF || !MapF || CKF->Value.Tag != AtomTag::Enum || AbiF->Value.Tag != AtomTag::Enum || SpellF->Value.Tag != AtomTag::Enum || VarF->Value.Tag != AtomTag::Bool || QualF->Value.Tag != AtomTag::Enum || OpsF->Value.Tag != AtomTag::Sequence || MapF->Value.Tag != AtomTag::Sequence)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirConstructMetaTypeExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto CK = parseMetaTypeConstructKind(CKF->Value.EnumOrStringVal);
                    const auto FA = parseAbiKindWire(AbiF->Value.EnumOrStringVal);
                    const auto FS = parseFuncTypeSpelling(SpellF->Value.EnumOrStringVal);
                    if (!CK || !FA || !FS)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown enum in HirConstructMetaTypeExpr", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirConstructMetaTypeDesc Desc;
                    Desc.ConstructKind = *CK;
                    Desc.FuncAbi = *FA;
                    Desc.FuncSpelling = *FS;
                    Desc.IsCVariadic = VarF->Value.BoolVal;
                    Desc.Qual = (QualF->Value.EnumOrStringVal == "Const") ? hir::Qualifier::Const : hir::Qualifier::Mut;
                    Desc.Span = NodeSpan;
                    if (TplF->Value.Tag == AtomTag::EntityRef)
                    {
                        auto D = Cb.DecodeEntity(TplF->Value.EntityVal);
                        if (!D)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(D.error()));
                        }
                        Desc.TemplateDef = *D;
                    }
                    auto Par = GetExpr(ParF->Value, I, true);
                    if (!Par)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Par.error()));
                    }
                    Desc.ParentMetaTypeExpr = *Par;
                    std::vector<const hir::HirExpr*> Ops;
                    for (const auto& OpA : OpsF->Value.SequenceVal)
                    {
                        auto E = GetExpr(OpA, I, false);
                        if (!E)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(E.error()));
                        }
                        Ops.push_back(*E);
                    }
                    std::vector<std::uint32_t> IdxMap;
                    for (const auto& M : MapF->Value.SequenceVal)
                    {
                        if (M.Tag != AtomTag::Unsigned)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid ParamIndexMap entry", Cb.Section, Cb.RecordIndex));
                        }
                        IdxMap.push_back(static_cast<std::uint32_t>(M.UnsignedVal));
                    }
                    Desc.Operands = Ops;
                    Desc.ParamIndexMap = IdxMap;
                    Exprs[I] = Builder.buildConstructMetaType(Desc);
                }
                else if (Node.KindName == "HirMetaTypeIsExpr")
                {
                    const auto* LhsF = findField(F, "LhsTypeExpr");
                    const auto* RhsF = findField(F, "RhsTypeExpr");
                    auto Lhs = LhsF ? GetExpr(LhsF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirMetaTypeIsExpr", Cb.Section, Cb.RecordIndex));
                    auto Rhs = RhsF ? GetExpr(RhsF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirMetaTypeIsExpr", Cb.Section, Cb.RecordIndex));
                    if (!Lhs || !Rhs)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(!Lhs ? std::move(Lhs.error()) : std::move(Rhs.error()));
                    }
                    Exprs[I] = Builder.buildMetaTypeIs(*Lhs, *Rhs, NodeSpan);
                }
                else if (Node.KindName == "HirComptimeTypeQueryExpr")
                {
                    const auto* QKF = findField(F, "QueryKind");
                    const auto* QModF = findField(F, "QueryingModuleIndex");
                    const auto* TModF = findField(F, "TemplateDefModuleIndex");
                    const auto* TypeEF = findField(F, "TypeExpr");
                    if (!QKF || !QModF || !TModF || !TypeEF || QKF->Value.Tag != AtomTag::Enum || QModF->Value.Tag != AtomTag::Name)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirComptimeTypeQueryExpr (missing required fields or invalid tag)", Cb.Section, Cb.RecordIndex));
                    }
                    const auto QK = parseComptimeTypeQueryKind(QKF->Value.EnumOrStringVal);
                    auto TypeE = GetExpr(TypeEF->Value, I, false);
                    auto QModStr = Cb.ReadString(QModF->Value.RefVal);
                    if (!QK || !TypeE || !QModStr)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirComptimeTypeQueryExpr fields", Cb.Section, Cb.RecordIndex));
                    }
                    auto QModIdx = Cb.ResolveModuleIndex(*QModStr);
                    if (!QModIdx)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(QModIdx.error()));
                    }
                    std::optional<std::uint32_t> TModIdx;
                    if (TModF->Value.Tag == AtomTag::Name)
                    {
                        auto TModStr = Cb.ReadString(TModF->Value.RefVal);
                        if (!TModStr)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(TModStr.error()));
                        }
                        auto Resolved = Cb.ResolveModuleIndex(*TModStr);
                        if (!Resolved)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(Resolved.error()));
                        }
                        TModIdx = *Resolved;
                    }
                    else if (TModF->Value.Tag != AtomTag::Null)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid TemplateDefModuleIndex tag in HirComptimeTypeQueryExpr", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildComptimeTypeQuery(*QK, *TypeE, *ExprType, *QModIdx, TModIdx, NodeSpan);
                }
                else if (Node.KindName == "HirCompileDiagExpr")
                {
                    const auto* WarnF = findField(F, "IsWarning");
                    const auto* MsgF = findField(F, "MessageExpr");
                    if (!WarnF || !MsgF || WarnF->Value.Tag != AtomTag::Bool)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCompileDiagExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Msg = GetExpr(MsgF->Value, I, false);
                    if (!Msg)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(Msg.error()));
                    }
                    Exprs[I] = Builder.buildCompileDiag(WarnF->Value.BoolVal, *Msg, NodeSpan);
                }
                else if (Node.KindName == "HirConditionalExpr")
                {
                    const auto* CondF = findField(F, "Cond");
                    const auto* ThenF = findField(F, "ThenExpr");
                    const auto* ElseF = findField(F, "ElseExpr");
                    auto Cond = CondF ? GetExpr(CondF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirConditionalExpr", Cb.Section, Cb.RecordIndex));
                    auto Then = ThenF ? GetExpr(ThenF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirConditionalExpr", Cb.Section, Cb.RecordIndex));
                    auto Else = ElseF ? GetExpr(ElseF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirConditionalExpr", Cb.Section, Cb.RecordIndex));
                    if (!Cond || !Then || !Else)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirConditionalExpr operand", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildConditional(*Cond, *Then, *Else, *ExprType, *Cat, Packed, NodeSpan);
                }
                else if (Node.KindName == "HirStmtExpr")
                {
                    const auto* BlkF = findField(F, "Block");
                    const auto* ResF = findField(F, "ResultExpr");
                    auto Blk = BlkF ? GetBlock(BlkF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirStmtExpr", Cb.Section, Cb.RecordIndex));
                    auto Res = ResF ? GetExpr(ResF->Value, I, true) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirStmtExpr", Cb.Section, Cb.RecordIndex));
                    if (!Blk || !Res)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(!Blk ? std::move(Blk.error()) : std::move(Res.error()));
                    }
                    Exprs[I] = Builder.buildStmtExpr(*Blk, *Res, NodeSpan);
                }
                else if (Node.KindName == "HirTrapExpr")
                {
                    const auto* TrapF = findField(F, "TrapKind");
                    if (!TrapF || TrapF->Value.Tag != AtomTag::Enum)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirTrapExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto Trap = parseHirTrapWire(TrapF->Value.EnumOrStringVal);
                    if (!Trap)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HirTrapKind '" + TrapF->Value.EnumOrStringVal + "'", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildTrap(*Trap, *ExprType, NodeSpan);
                }
                else
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HIR expression node kind '" + Node.KindName + "'", Cb.Section, Cb.RecordIndex));
                }
            }
            else if (Node.KindName == "HirBlockStmt")
            {
                const auto* ScopeF = findField(F, "Scope");
                const auto* BreakF = findField(F, "BreakTargetId");
                const auto* StmtsF = findField(F, "Statements");
                if (!ScopeF || !BreakF || !StmtsF || ScopeF->Value.Tag != AtomTag::Unsigned || ScopeF->Value.UnsignedVal >= ScopeCount || BreakF->Value.Tag != AtomTag::Unsigned || StmtsF->Value.Tag != AtomTag::Sequence)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirBlockStmt", Cb.Section, Cb.RecordIndex));
                }
                std::vector<const hir::HirStmt*> Children;
                for (const auto& C : StmtsF->Value.SequenceVal)
                {
                    auto S = GetStmt(C, I, false);
                    if (!S)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(S.error()));
                    }
                    Children.push_back(*S);
                }
                Stmts[I] = Builder.buildBlock(hir::CleanupScopeId{static_cast<std::uint32_t>(ScopeF->Value.UnsignedVal)}, Children, NodeSpan, static_cast<std::uint32_t>(BreakF->Value.UnsignedVal));
            }
            else if (Node.KindName == "HirSlotInitStmt")
            {
                const auto* SlotF = findField(F, "Slot");
                const auto* InitF = findField(F, "InitValue");
                const auto* TempsF = findField(F, "StmtTemporaries");
                const auto* BorrowF = findField(F, "RetainDirectBorrow");
                if (!SlotF || !InitF || !TempsF || !BorrowF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.UnsignedVal >= SlotCount || BorrowF->Value.Tag != AtomTag::Bool)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSlotInitStmt", Cb.Section, Cb.RecordIndex));
                }
                auto Init = GetExpr(InitF->Value, I, true);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                if (!Init || !Temps)
                {
                    Builder.abandonDraft();
                    return std::unexpected(!Init ? std::move(Init.error()) : std::move(Temps.error()));
                }
                Stmts[I] = Builder.buildSlotInit(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.UnsignedVal)}, *Init, *Temps, NodeSpan, BorrowF->Value.BoolVal);
            }
            else if (Node.KindName == "HirAssignStmt")
            {
                const auto* ModeF = findField(F, "Mode");
                const auto* TargetF = findField(F, "Target");
                const auto* ValF = findField(F, "Value");
                const auto* SrcTypeF = findField(F, "OriginalSourceType");
                const auto* SrcCatF = findField(F, "OriginalSourceCategory");
                const auto* BorrowF = findField(F, "BorrowsOwnedSubobject");
                const auto* CompF = findField(F, "CompoundOp");
                const auto* PlanF = findField(F, "Plan");
                const auto* TempsF = findField(F, "StmtTemporaries");
                if (!ModeF || !TargetF || !ValF || !SrcTypeF || !SrcCatF || !BorrowF || !CompF || !PlanF || !TempsF || ModeF->Value.Tag != AtomTag::Enum || SrcCatF->Value.Tag != AtomTag::Enum || BorrowF->Value.Tag != AtomTag::Bool || PlanF->Value.Tag != AtomTag::Record)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirAssignStmt", Cb.Section, Cb.RecordIndex));
                }
                const auto Mode = parseAssignModeWire(ModeF->Value.EnumOrStringVal);
                const auto SrcCat = parsePlaceCategory(SrcCatF->Value.EnumOrStringVal);
                auto Target = GetExpr(TargetF->Value, I, false);
                auto Val = GetExpr(ValF->Value, I, false);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                if (!Mode || *Mode == hir::AssignmentMode::Undetermined || !SrcCat || !Target || !Val || !Temps)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirAssignStmt fields", Cb.Section, Cb.RecordIndex));
                }
                hir::TypeId OrigSrcType;
                if (SrcTypeF->Value.Tag == AtomTag::CanonicalType)
                {
                    auto T = Cb.DecodeType(SrcTypeF->Value.RefVal);
                    if (!T)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(T.error()));
                    }
                    OrigSrcType = *T;
                }
                std::optional<hir::HirBinaryOpKind> CompOp;
                if (CompF->Value.Tag == AtomTag::Enum)
                {
                    CompOp = parseHirBinaryOpWire(CompF->Value.EnumOrStringVal);
                    if (!CompOp)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown CompoundOp", Cb.Section, Cb.RecordIndex));
                    }
                }
                const auto* PInitF = findField(PlanF->Value.RecordVal, "Init");
                const auto* PCopyF = findField(PlanF->Value.RecordVal, "CopyCtorMethod");
                const auto* PUpdF = findField(PlanF->Value.RecordVal, "Update");
                const auto* POwnF = findField(PlanF->Value.RecordVal, "OwnedSourceSlot");
                const auto* PFlagF = findField(PlanF->Value.RecordVal, "TargetDropFlag");
                if (!PInitF || !PCopyF || !PUpdF || !POwnF || !PFlagF || PInitF->Value.Tag != AtomTag::Enum)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirAssignStmt Plan", Cb.Section, Cb.RecordIndex));
                }
                const auto PInit = parseAssignInitKindWire(PInitF->Value.EnumOrStringVal);
                auto PCopy = decodeMethodRef(PCopyF->Value, Cb);
                auto PUpd = decodeAssignUpdate(PUpdF->Value, Arena, Cb);
                if (!PInit || !PCopy || !PUpd)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirAssignStmt Plan subfields", Cb.Section, Cb.RecordIndex));
                }
                // Structural constraint for AssignmentReachability (bit 13): Unreachable mode must have None init/update ops.
                if (*Mode == hir::AssignmentMode::Unreachable && (*PInit != hir::AssignmentInitKind::None || PUpd->Kind != hir::AssignmentUpdateKind::None))
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirAssignStmt with Mode=Unreachable must not carry Init or Update operations", Cb.Section, Cb.RecordIndex));
                }
                hir::AssignmentPlan Plan;
                Plan.Init = *PInit;
                Plan.CopyCtorMethod = *PCopy;
                Plan.Update = *PUpd;
                if (POwnF->Value.Tag == AtomTag::Unsigned)
                {
                    if (POwnF->Value.UnsignedVal >= SlotCount)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "AssignmentPlan OwnedSourceSlot out of range", Cb.Section, Cb.RecordIndex));
                    }
                    Plan.OwnedSourceSlot = hir::LocalSlotId{static_cast<std::uint32_t>(POwnF->Value.UnsignedVal)};
                }
                if (PFlagF->Value.Tag == AtomTag::Unsigned)
                {
                    if (PFlagF->Value.UnsignedVal >= DropFlagCount)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "AssignmentPlan TargetDropFlag out of range", Cb.Section, Cb.RecordIndex));
                    }
                    Plan.TargetDropFlag = hir::DropFlagId{static_cast<std::uint32_t>(PFlagF->Value.UnsignedVal)};
                }
                Stmts[I] = Builder.buildAssign(*Mode, *Target, *Val, OrigSrcType, Plan, *Temps, NodeSpan, CompOp, *SrcCat, BorrowF->Value.BoolVal);
                if (Stmts[I] == nullptr)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirAssignStmt invariants", Cb.Section, Cb.RecordIndex));
                }
            }
            else if (Node.KindName == "HirExprStmt")
            {
                const auto* ExprF = findField(F, "Expr");
                const auto* TempsF = findField(F, "StmtTemporaries");
                auto E = ExprF ? GetExpr(ExprF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirExprStmt", Cb.Section, Cb.RecordIndex));
                auto Temps = TempsF ? decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirExprStmt", Cb.Section, Cb.RecordIndex));
                if (!E || !Temps)
                {
                    Builder.abandonDraft();
                    return std::unexpected(!E ? std::move(E.error()) : std::move(Temps.error()));
                }
                Stmts[I] = Builder.buildExprStmt(*E, *Temps, NodeSpan);
            }
            else if (Node.KindName == "HirSetDropFlagStmt")
            {
                const auto* FlagF = findField(F, "Flag");
                const auto* ValF = findField(F, "Value");
                if (!FlagF || !ValF || FlagF->Value.Tag != AtomTag::Unsigned || FlagF->Value.UnsignedVal >= DropFlagCount || ValF->Value.Tag != AtomTag::Bool)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirSetDropFlagStmt Flag out of range", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildSetDropFlag(hir::DropFlagId{static_cast<std::uint32_t>(FlagF->Value.UnsignedVal)}, ValF->Value.BoolVal, NodeSpan);
            }
            else if (Node.KindName == "HirIfStmt")
            {
                const auto* CondF = findField(F, "Cond");
                const auto* TempsF = findField(F, "CondTemporaries");
                const auto* ThenF = findField(F, "ThenBlock");
                const auto* ElseF = findField(F, "ElseBlock");
                if (!CondF || !TempsF || !ThenF || !ElseF)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirIfStmt", Cb.Section, Cb.RecordIndex));
                }
                auto Cond = GetExpr(CondF->Value, I, false);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                auto ThenBlk = GetBlock(ThenF->Value, I, false);
                auto ElseBlk = GetBlock(ElseF->Value, I, true);
                if (!Cond || !Temps || !ThenBlk || !ElseBlk)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirIfStmt subnode", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildIf(*Cond, *Temps, *ThenBlk, *ElseBlk, NodeSpan);
            }
            else if (Node.KindName == "HirSwitchStmt")
            {
                const auto* InitScopeF = findField(F, "InitScope");
                const auto* InitStmtsF = findField(F, "InitStmts");
                const auto* ScrutScopeF = findField(F, "ScrutineeScope");
                const auto* ScrutF = findField(F, "Scrutinee");
                const auto* StrF = findField(F, "IsStringSwitch");
                const auto* FullF = findField(F, "CasesCoverFullDomain");
                const auto* ArmsF = findField(F, "Arms");
                const auto* DefF = findField(F, "DefaultBlock");
                const auto* TargetIdF = findField(F, "SwitchTargetId");
                if (!InitScopeF || !InitStmtsF || !ScrutScopeF || !ScrutF || !StrF || !FullF || !ArmsF || !DefF || !TargetIdF || InitStmtsF->Value.Tag != AtomTag::Sequence || StrF->Value.Tag != AtomTag::Bool || FullF->Value.Tag != AtomTag::Bool || ArmsF->Value.Tag != AtomTag::Sequence || TargetIdF->Value.Tag != AtomTag::Unsigned)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchStmt", Cb.Section, Cb.RecordIndex));
                }
                hir::CleanupScopeId InitScope;
                if (InitScopeF->Value.Tag == AtomTag::Unsigned && InitScopeF->Value.UnsignedVal < ScopeCount)
                {
                    InitScope = hir::CleanupScopeId{static_cast<std::uint32_t>(InitScopeF->Value.UnsignedVal)};
                }
                hir::CleanupScopeId ScrutScope;
                if (ScrutScopeF->Value.Tag == AtomTag::Unsigned && ScrutScopeF->Value.UnsignedVal < ScopeCount)
                {
                    ScrutScope = hir::CleanupScopeId{static_cast<std::uint32_t>(ScrutScopeF->Value.UnsignedVal)};
                }
                std::vector<const hir::HirStmt*> InitStmts;
                for (const auto& SAtom : InitStmtsF->Value.SequenceVal)
                {
                    auto S = GetStmt(SAtom, I, false);
                    if (!S)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(S.error()));
                    }
                    InitStmts.push_back(*S);
                }
                auto Scrut = GetExpr(ScrutF->Value, I, false);
                auto DefBlk = GetBlock(DefF->Value, I, true);
                if (!Scrut || !DefBlk)
                {
                    Builder.abandonDraft();
                    return std::unexpected(!Scrut ? std::move(Scrut.error()) : std::move(DefBlk.error()));
                }
                std::vector<hir::HirSwitchArm> Arms;
                for (const auto& ArmAtom : ArmsF->Value.SequenceVal)
                {
                    if (ArmAtom.Tag != AtomTag::Record)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchArm", Cb.Section, Cb.RecordIndex));
                    }
                    const auto* BodyF = findField(ArmAtom.RecordVal, "Body");
                    const auto* PatsF = findField(ArmAtom.RecordVal, "Patterns");
                    if (!BodyF || !PatsF || PatsF->Value.Tag != AtomTag::Sequence)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchArm fields", Cb.Section, Cb.RecordIndex));
                    }
                    auto BodyBlk = GetBlock(BodyF->Value, I, false);
                    if (!BodyBlk)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(BodyBlk.error()));
                    }
                    std::vector<hir::HirSwitchPattern> Pats;
                    for (const auto& PAtom : PatsF->Value.SequenceVal)
                    {
                        if (PAtom.Tag != AtomTag::Record)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchPattern", Cb.Section, Cb.RecordIndex));
                        }
                        const auto* PKF = findField(PAtom.RecordVal, "Kind");
                        const auto* LowF = findField(PAtom.RecordVal, "LowOrSingle");
                        const auto* HighF = findField(PAtom.RecordVal, "HighBound");
                        if (!PKF || !LowF || !HighF || PKF->Value.Tag != AtomTag::Enum || LowF->Value.Tag != AtomTag::Value)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchPattern fields", Cb.Section, Cb.RecordIndex));
                        }
                        auto LowVal = Cb.DecodeConstVal(LowF->Value.RefVal);
                        if (!LowVal)
                        {
                            Builder.abandonDraft();
                            return std::unexpected(std::move(LowVal.error()));
                        }
                        hir::ConstValId HighVal;
                        if (HighF->Value.Tag == AtomTag::Value)
                        {
                            auto HV = Cb.DecodeConstVal(HighF->Value.RefVal);
                            if (!HV)
                            {
                                Builder.abandonDraft();
                                return std::unexpected(std::move(HV.error()));
                            }
                            HighVal = *HV;
                        }
                        const auto PK = (PKF->Value.EnumOrStringVal == "ClosedRange") ? hir::SwitchPatternKind::ClosedRange : hir::SwitchPatternKind::SingleValue;
                        Pats.push_back({PK, *LowVal, HighVal});
                    }
                    Arms.push_back({Arena.copySlice<hir::HirSwitchPattern>(Pats), *BodyBlk});
                }
                Stmts[I] = Builder.buildSwitch(InitScope, InitStmts, ScrutScope, *Scrut, StrF->Value.BoolVal ? hir::SwitchDomainKind::String : hir::SwitchDomainKind::Scalar, FullF->Value.BoolVal ? hir::SwitchExhaustiveness::FullDomain : hir::SwitchExhaustiveness::Partial, Arms, *DefBlk, static_cast<std::uint32_t>(TargetIdF->Value.UnsignedVal), NodeSpan);
            }
            else if (Node.KindName == "HirWhileStmt" || Node.KindName == "HirDoWhileStmt")
            {
                const auto* ScopeF = findField(F, "OuterScope");
                const auto* CondF = findField(F, "Cond");
                const auto* TempsF = findField(F, "CondTemporaries");
                const auto* LitF = findField(F, "CondIsLiteralTrue");
                const auto* BodyF = findField(F, "BodyBlock");
                const auto* IdF = findField(F, "LoopTargetId");
                if (!ScopeF || !CondF || !TempsF || !LitF || !BodyF || !IdF || ScopeF->Value.Tag != AtomTag::Unsigned || ScopeF->Value.UnsignedVal >= ScopeCount || LitF->Value.Tag != AtomTag::Bool || IdF->Value.Tag != AtomTag::Unsigned)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirWhile/DoWhileStmt", Cb.Section, Cb.RecordIndex));
                }
                auto Cond = GetExpr(CondF->Value, I, false);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                auto BodyBlk = GetBlock(BodyF->Value, I, false);
                if (!Cond || !Temps || !BodyBlk)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirWhile/DoWhileStmt subnode", Cb.Section, Cb.RecordIndex));
                }
                const hir::CleanupScopeId Outer{static_cast<std::uint32_t>(ScopeF->Value.UnsignedVal)};
                const std::uint32_t LoopId = static_cast<std::uint32_t>(IdF->Value.UnsignedVal);
                Stmts[I] = (Node.KindName == "HirWhileStmt") ? Builder.buildWhile(Outer, *Cond, *Temps, LitF->Value.BoolVal, *BodyBlk, LoopId, NodeSpan) : Builder.buildDoWhile(Outer, *BodyBlk, *Cond, *Temps, LitF->Value.BoolVal, LoopId, NodeSpan);
            }
            else if (Node.KindName == "HirForClassicStmt")
            {
                const auto* InitScopeF = findField(F, "InitScope");
                const auto* InitStmtsF = findField(F, "InitStmts");
                const auto* CondF = findField(F, "Cond");
                const auto* TempsF = findField(F, "CondTemporaries");
                const auto* LitF = findField(F, "CondIsLiteralTrue");
                const auto* BodyF = findField(F, "BodyBlock");
                const auto* StepF = findField(F, "StepBlock");
                const auto* IdF = findField(F, "LoopTargetId");
                if (!InitScopeF || !InitStmtsF || !CondF || !TempsF || !LitF || !BodyF || !StepF || !IdF || InitScopeF->Value.Tag != AtomTag::Unsigned || InitScopeF->Value.UnsignedVal >= ScopeCount || InitStmtsF->Value.Tag != AtomTag::Sequence || LitF->Value.Tag != AtomTag::Bool || IdF->Value.Tag != AtomTag::Unsigned)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirForClassicStmt", Cb.Section, Cb.RecordIndex));
                }
                std::vector<const hir::HirStmt*> Inits;
                for (const auto& SAtom : InitStmtsF->Value.SequenceVal)
                {
                    auto S = GetStmt(SAtom, I, false);
                    if (!S)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(std::move(S.error()));
                    }
                    Inits.push_back(*S);
                }
                auto Cond = GetExpr(CondF->Value, I, true);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                auto BodyBlk = GetBlock(BodyF->Value, I, false);
                auto StepBlk = GetBlock(StepF->Value, I, true);
                if (!Cond || !Temps || !BodyBlk || !StepBlk)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirForClassicStmt subnode", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildForClassic(hir::CleanupScopeId{static_cast<std::uint32_t>(InitScopeF->Value.UnsignedVal)}, Inits, *Cond, *Temps, LitF->Value.BoolVal, *BodyBlk, *StepBlk, static_cast<std::uint32_t>(IdF->Value.UnsignedVal), NodeSpan);
            }
            else if (Node.KindName == "HirReturnStmt")
            {
                const auto* FromF = findField(F, "FromScope");
                const auto* ValF = findField(F, "Value");
                const auto* TransF = findField(F, "TransferKind");
                const auto* CopyF = findField(F, "CopyCtorMethod");
                const auto* TempsF = findField(F, "StmtTemporaries");
                if (!FromF || !ValF || !TransF || !CopyF || !TempsF || FromF->Value.Tag != AtomTag::Unsigned || FromF->Value.UnsignedVal >= ScopeCount || TransF->Value.Tag != AtomTag::Enum)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirReturnStmt", Cb.Section, Cb.RecordIndex));
                }
                const auto Transfer = parseReturnTransferKind(TransF->Value.EnumOrStringVal);
                auto Val = GetExpr(ValF->Value, I, true);
                auto Copy = decodeMethodRef(CopyF->Value, Cb);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                if (!Transfer || !Val || !Copy || !Temps)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirReturnStmt subfields", Cb.Section, Cb.RecordIndex));
                }
                if (*Transfer == hir::ReturnTransferKind::ImplicitMove && Copy->valid())
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirReturnStmt with ImplicitMove must not carry a CopyCtorMethod", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildReturn(hir::CleanupScopeId{static_cast<std::uint32_t>(FromF->Value.UnsignedVal)}, *Val, *Temps, NodeSpan, *Transfer, *Copy);
            }
            else if (Node.KindName == "HirBreakStmt" || Node.KindName == "HirContinueStmt")
            {
                const auto* FromF = findField(F, "FromScope");
                const auto* TargetF = findField(F, "TargetScope");
                const auto* LoopF = findField(F, "TargetLoopOrSwitchId");
                if (!FromF || !TargetF || !LoopF || FromF->Value.Tag != AtomTag::Unsigned || FromF->Value.UnsignedVal >= ScopeCount || TargetF->Value.Tag != AtomTag::Unsigned || TargetF->Value.UnsignedVal >= ScopeCount || LoopF->Value.Tag != AtomTag::Unsigned)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirJumpStmt", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildJump(Node.KindName == "HirBreakStmt" ? hir::JumpKind::Break : hir::JumpKind::Continue, hir::CleanupScopeId{static_cast<std::uint32_t>(FromF->Value.UnsignedVal)}, hir::CleanupScopeId{static_cast<std::uint32_t>(TargetF->Value.UnsignedVal)}, static_cast<std::uint32_t>(LoopF->Value.UnsignedVal), NodeSpan);
            }
            else if (Node.KindName == "HirDeferRegStmt")
            {
                const auto* ScopeF = findField(F, "Scope");
                const auto* ActF = findField(F, "ActionIndex");
                if (!ScopeF || !ActF || ScopeF->Value.Tag != AtomTag::Unsigned || ScopeF->Value.UnsignedVal >= ScopeCount || ActF->Value.Tag != AtomTag::Unsigned)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirDeferRegStmt", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildDeferReg(hir::CleanupScopeId{static_cast<std::uint32_t>(ScopeF->Value.UnsignedVal)}, static_cast<std::uint32_t>(ActF->Value.UnsignedVal), NodeSpan);
            }
            else if (Node.KindName == "HirRollbackClassVptrStmt")
            {
                const auto* SlotF = findField(F, "SelfSlot");
                const auto* BaseF = findField(F, "TargetBaseClass");
                if (!SlotF || !BaseF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.UnsignedVal >= SlotCount || BaseF->Value.Tag != AtomTag::CanonicalType)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirRollbackClassVptrStmt", Cb.Section, Cb.RecordIndex));
                }
                auto Base = Cb.DecodeType(BaseF->Value.RefVal);
                if (!Base)
                {
                    Builder.abandonDraft();
                    return std::unexpected(std::move(Base.error()));
                }
                Stmts[I] = Builder.buildRollbackClassVptr(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.UnsignedVal)}, *Base, NodeSpan);
            }
            else if (Node.KindName == "HirUnreachableStmt")
            {
                Stmts[I] = Builder.buildUnreachable(NodeSpan);
            }
            else
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HIR statement node kind '" + Node.KindName + "'", Cb.Section, Cb.RecordIndex));
            }
        }

        // Populate CleanupScopes and validate acyclicity of scope parent chain.
        std::vector<std::optional<std::uint32_t>> ScopeParents(ScopeCount, std::nullopt);
        for (std::uint32_t S = 0U; S < ScopeCount; ++S)
        {
            const auto& Fields = RawScopes[S];
            const auto* IdF = findField(Fields, "Id");
            const auto* ParentF = findField(Fields, "Parent");
            const auto* LoopF = findField(Fields, "IsLoopBodyScope");
            const auto* DeferF = findField(Fields, "IsDeferBoundary");
            const auto* ActionsF = findField(Fields, "Actions");
            if (!IdF || !ParentF || !LoopF || !DeferF || !ActionsF || IdF->Value.Tag != AtomTag::Unsigned || IdF->Value.UnsignedVal != S || LoopF->Value.Tag != AtomTag::Bool || DeferF->Value.Tag != AtomTag::Bool || ActionsF->Value.Tag != AtomTag::Sequence)
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed CleanupScope fields", Cb.Section, Cb.RecordIndex));
            }
            hir::CleanupScopeId ParentId;
            if (ParentF->Value.Tag == AtomTag::Unsigned)
            {
                if (ParentF->Value.UnsignedVal >= ScopeCount || ParentF->Value.UnsignedVal == S)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid or self-referential CleanupScope parent", Cb.Section, Cb.RecordIndex));
                }
                ParentId = hir::CleanupScopeId{static_cast<std::uint32_t>(ParentF->Value.UnsignedVal)};
                ScopeParents[S] = ParentId.Index;
            }
            else if (ParentF->Value.Tag != AtomTag::Null)
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid CleanupScope Parent tag", Cb.Section, Cb.RecordIndex));
            }
            hir::CleanupScopeFlags Flags = hir::CleanupScopeFlags::None;
            if (LoopF->Value.BoolVal)
            {
                Flags = Flags | hir::CleanupScopeFlags::LoopBody;
            }
            if (DeferF->Value.BoolVal)
            {
                Flags = Flags | hir::CleanupScopeFlags::DeferBoundary;
            }
            std::vector<hir::HirCleanupAction> Actions;
            for (const auto& ActAtom : ActionsF->Value.SequenceVal)
            {
                if (ActAtom.Tag != AtomTag::Record)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCleanupAction", Cb.Section, Cb.RecordIndex));
                }
                const auto* KindF = findField(ActAtom.RecordVal, "Kind");
                const auto* TargetF = findField(ActAtom.RecordVal, "TargetSlot");
                const auto* FlagF = findField(ActAtom.RecordVal, "ConditionFlag");
                const auto* ExclF = findField(ActAtom.RecordVal, "PartialMoveExclusions");
                const auto* DeferBodyF = findField(ActAtom.RecordVal, "DeferBody");
                const auto* OrigF = findField(ActAtom.RecordVal, "Origin");
                const bool ActOrigOk = OrigF != nullptr && (OrigF->Value.Tag == AtomTag::TokenOrigin || OrigF->Value.Tag == AtomTag::Null);
                if (!KindF || !TargetF || !FlagF || !ExclF || !DeferBodyF || !ActOrigOk || KindF->Value.Tag != AtomTag::Enum)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCleanupAction fields", Cb.Section, Cb.RecordIndex));
                }
                const auto ActKind = parseCleanupActionKind(KindF->Value.EnumOrStringVal);
                auto ActOrig = Cb.DecodeHirOrigin(OrigF->Value.Tag == AtomTag::TokenOrigin ? OrigF->Value.RefVal : LocalRef::null());
                auto Excl = decodePartialMovePaths(ExclF->Value, Arena, SlotCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                if (!ActKind || !ActOrig || !Excl)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCleanupAction subfields", Cb.Section, Cb.RecordIndex));
                }
                hir::HirCleanupAction Action;
                Action.Kind = *ActKind;
                Action.Source = std::get<0>(*ActOrig);
                Action.Span = std::get<1>(*ActOrig);
                Action.Origin = std::get<2>(*ActOrig);
                Action.PartialMoveExclusions = Arena.copySlice<hir::PartialMovePath>(*Excl);
                if (TargetF->Value.Tag == AtomTag::Unsigned)
                {
                    if (TargetF->Value.UnsignedVal >= SlotCount)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "HirCleanupAction TargetSlot out of range", Cb.Section, Cb.RecordIndex));
                    }
                    Action.TargetSlot = hir::LocalSlotId{static_cast<std::uint32_t>(TargetF->Value.UnsignedVal)};
                }
                if (FlagF->Value.Tag == AtomTag::Unsigned)
                {
                    if (FlagF->Value.UnsignedVal >= DropFlagCount)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "HirCleanupAction ConditionFlag out of range", Cb.Section, Cb.RecordIndex));
                    }
                    Action.ConditionFlag = hir::DropFlagId{static_cast<std::uint32_t>(FlagF->Value.UnsignedVal)};
                }
                if (DeferBodyF->Value.Tag == AtomTag::NodeOrdinal)
                {
                    if (DeferBodyF->Value.NodeOrdinalVal >= NodeCount || Stmts[DeferBodyF->Value.NodeOrdinalVal] == nullptr || Stmts[DeferBodyF->Value.NodeOrdinalVal]->kind() != hir::HirStmtKind::Block)
                    {
                        Builder.abandonDraft();
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid DeferBody block ordinal in HirCleanupAction", Cb.Section, Cb.RecordIndex));
                    }
                    Action.DeferBody = static_cast<const hir::HirBlockStmt*>(Stmts[DeferBodyF->Value.NodeOrdinalVal]);
                }
                Actions.push_back(Action);
            }
            Builder.defineDeserializedCleanupScope(hir::CleanupScopeId{S}, ParentId, Flags, Actions);
        }

        // Verify single root at ParamCleanupScope and acyclicity of every scope parent chain.
        if (!ParamCleanupScope.valid() || ParamCleanupScope.Index >= ScopeCount || ScopeParents[ParamCleanupScope.Index].has_value())
        {
            Builder.abandonDraft();
            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid or non-root ParamCleanupScope", Cb.Section, Cb.RecordIndex));
        }
        std::vector<std::uint8_t> VisitState(ScopeCount, 0U);
        for (std::uint32_t S = 0U; S < ScopeCount; ++S)
        {
            if (S != ParamCleanupScope.Index && !ScopeParents[S].has_value())
            {
                Builder.abandonDraft();
                return std::unexpected(makeWireError(Cb.ArtifactPath, "extra root CleanupScope disconnected from ParamCleanupScope", Cb.Section, Cb.RecordIndex));
            }
            if (VisitState[S] != 0U)
            {
                continue;
            }
            std::vector<std::uint32_t> Chain;
            std::optional<std::uint32_t> Cur = S;
            while (Cur.has_value())
            {
                if (VisitState[*Cur] == 1U)
                {
                    Builder.abandonDraft();
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "cycle detected in CleanupScope parent chain", Cb.Section, Cb.RecordIndex));
                }
                if (VisitState[*Cur] == 2U)
                {
                    break;
                }
                VisitState[*Cur] = 1U;
                Chain.push_back(*Cur);
                Cur = ScopeParents[*Cur];
            }
            for (const std::uint32_t Visited : Chain)
            {
                VisitState[Visited] = 2U;
            }
        }

        if (Stmts[RootBlockOrd] == nullptr || Stmts[RootBlockOrd]->kind() != hir::HirStmtKind::Block)
        {
            Builder.abandonDraft();
            return std::unexpected(makeWireError(Cb.ArtifactPath, "RootBlock ordinal does not refer to HirBlockStmt", Cb.Section, Cb.RecordIndex));
        }
        const auto* RootBlock = static_cast<const hir::HirBlockStmt*>(Stmts[RootBlockOrd]);
        if (!RootBlock->Scope.valid() || RootBlock->Scope.Index >= ScopeCount || ScopeParents[RootBlock->Scope.Index] != ParamCleanupScope.Index)
        {
            Builder.abandonDraft();
            return std::unexpected(makeWireError(Cb.ArtifactPath, "RootBlock scope must be a direct child of ParamCleanupScope", Cb.Section, Cb.RecordIndex));
        }
        return Builder.finishDeserializedFunction(RootBlock);
    }
} // namespace ink::inkmeta::wire
