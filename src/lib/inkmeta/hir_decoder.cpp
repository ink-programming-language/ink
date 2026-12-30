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
            const auto* KindF = findField(Atom.asRecord(), "Kind");
            const auto* OrdF = findField(Atom.asRecord(), "FieldOrTupleOrdinal");
            const auto* ConstF = findField(Atom.asRecord(), "ConstArrayIndex");
            const auto* DynF = findField(Atom.asRecord(), "DynamicIndexSlot");
            if (!KindF || !OrdF || !ConstF || !DynF || KindF->Value.Tag != AtomTag::Enum || OrdF->Value.Tag != AtomTag::Unsigned || ConstF->Value.Tag != AtomTag::Unsigned)
            {
                return std::unexpected(makeWireError(Path, "malformed PartialMoveStep fields", Sec, Rec));
            }
            const auto Kind = parsePartialMoveStepKind(KindF->Value.asEnum());
            if (!Kind || OrdF->Value.asUnsigned() > std::numeric_limits<std::uint32_t>::max())
            {
                return std::unexpected(makeWireError(Path, "invalid PartialMoveStep kind or field ordinal", Sec, Rec));
            }
            hir::PartialMoveStep Out;
            Out.Kind = *Kind;
            Out.FieldOrTupleOrdinal = static_cast<std::uint32_t>(OrdF->Value.asUnsigned());
            Out.ConstArrayIndex = ConstF->Value.asUnsigned();
            if (DynF->Value.Tag == AtomTag::Unsigned)
            {
                if (DynF->Value.asUnsigned() >= SlotCount)
                {
                    return std::unexpected(makeWireError(Path, "PartialMoveStep DynamicIndexSlot out of range", Sec, Rec));
                }
                Out.DynamicIndexSlot = hir::LocalSlotId{static_cast<std::uint32_t>(DynF->Value.asUnsigned())};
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
            Out.reserve(Atom.asSequence().size());
            for (const auto& PathAtom : Atom.asSequence())
            {
                if (PathAtom.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeWireError(Path, "PartialMovePath entry must be a sequence", Sec, Rec));
                }
                std::vector<hir::PartialMoveStep> Steps;
                Steps.reserve(PathAtom.asSequence().size());
                for (const auto& StepAtom : PathAtom.asSequence())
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
            Out.reserve(Atom.asSequence().size());
            for (const auto& Item : Atom.asSequence())
            {
                if (Item.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeWireError(Path, "StmtTemporaryCleanup entry must be a record", Sec, Rec));
                }
                const auto* SlotF = findField(Item.asRecord(), "Slot");
                const auto* FlagF = findField(Item.asRecord(), "ConditionFlag");
                const auto* ExclF = findField(Item.asRecord(), "PartialMoveExclusions");
                if (!SlotF || !FlagF || !ExclF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.asUnsigned() >= SlotCount)
                {
                    return std::unexpected(makeWireError(Path, "invalid StmtTemporaryCleanup Slot", Sec, Rec));
                }
                hir::StmtTemporaryCleanup Cleanup;
                Cleanup.Slot = hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.asUnsigned())};
                if (FlagF->Value.Tag == AtomTag::Unsigned)
                {
                    if (FlagF->Value.asUnsigned() >= DropFlagCount)
                    {
                        return std::unexpected(makeWireError(Path, "StmtTemporaryCleanup ConditionFlag out of range", Sec, Rec));
                    }
                    Cleanup.ConditionFlag = hir::DropFlagId{static_cast<std::uint32_t>(FlagF->Value.asUnsigned())};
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
            const auto* DefF = findField(Atom.asRecord(), "MethodDef");
            const auto* InstF = findField(Atom.asRecord(), "InstanceKey");
            if (!DefF || !InstF || DefF->Value.Tag != AtomTag::EntityRef)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed ResolvedMethodRef fields", Cb.Section, Cb.RecordIndex));
            }
            auto Def = Cb.DecodeEntity(DefF->Value.asEntity());
            if (!Def)
            {
                return std::unexpected(std::move(Def.error()));
            }
            const hir::MonomorphKey* Inst = nullptr;
            if (InstF->Value.Tag == AtomTag::InstanceTypeRef)
            {
                auto DecodedInst = Cb.DecodeInstance(InstF->Value.asRef());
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
                const auto* KindF = findField(Atom.asRecord(), "Kind");
                const auto* MethodF = findField(Atom.asRecord(), "Method");
                const auto* ElemsF = findField(Atom.asRecord(), "Elements");
                if (!KindF || !MethodF || !ElemsF || KindF->Value.Tag != AtomTag::Enum || ElemsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed AssignmentUpdate fields", Cb.Section, Cb.RecordIndex));
                }
                const auto Kind = parseAssignUpdateKindWire(KindF->Value.asEnum());
                if (!Kind)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown AssignmentUpdateKind '" + std::string(KindF->Value.asEnum()) + "'", Cb.Section, Cb.RecordIndex));
                }
                auto Method = decodeMethodRef(MethodF->Value, Cb);
                if (!Method)
                {
                    return std::unexpected(std::move(Method.error()));
                }
                Frame Out;
                Out.Kind = *Kind;
                Out.Method = *Method;
                Out.ChildAtoms = ElemsF->Value.asSequence();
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
            const auto* TargetF = findField(Atom.asRecord(), "TargetKind");
            const auto* InitF = findField(Atom.asRecord(), "InitKind");
            const auto* TypeF = findField(Atom.asRecord(), "ConstructedType");
            const auto* CtorF = findField(Atom.asRecord(), "SelectedCtorOrCopy");
            const auto* UnionF = findField(Atom.asRecord(), "ActiveUnionFieldIndex");
            const auto* VptrF = findField(Atom.asRecord(), "InstallTargetVptr");
            const auto* HooksF = findField(Atom.asRecord(), "InitHooksToRun");
            if (!TargetF || !InitF || !TypeF || !CtorF || !UnionF || !VptrF || !HooksF || TargetF->Value.Tag != AtomTag::Enum || InitF->Value.Tag != AtomTag::Enum || TypeF->Value.Tag != AtomTag::CanonicalType || UnionF->Value.Tag != AtomTag::Unsigned || VptrF->Value.Tag != AtomTag::Bool || HooksF->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed ConstructPlan fields", Cb.Section, Cb.RecordIndex));
            }
            const auto TargetKind = parseConstructTargetKind(TargetF->Value.asEnum());
            const auto InitKind = parseConstructInitKind(InitF->Value.asEnum());
            if (!TargetKind || !InitKind || UnionF->Value.asUnsigned() > std::numeric_limits<std::uint32_t>::max())
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid ConstructPlan enum or field index", Cb.Section, Cb.RecordIndex));
            }
            auto ConstructedType = Cb.DecodeType(TypeF->Value.asRef());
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
            Hooks.reserve(HooksF->Value.asSequence().size());
            for (const auto& HookAtom : HooksF->Value.asSequence())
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
            Plan.ActiveUnionFieldIndex = static_cast<std::uint32_t>(UnionF->Value.asUnsigned());
            Plan.InstallTargetVptr = VptrF->Value.asBool();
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
        struct ScopedDraftGuard final
        {
                hir::HirBuilder& Builder;
                bool Committed = false;

                explicit ScopedDraftGuard(hir::HirBuilder& Builder) noexcept
                    : Builder(Builder)
                {
                }

                ~ScopedDraftGuard() noexcept
                {
                    if (!Committed)
                    {
                        Builder.abandonDraft();
                    }
                }

                void commit() noexcept
                {
                    Committed = true;
                }
        };
        ScopedDraftGuard DraftGuard(Builder);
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
            if (!IdF || !KindF || !NameF || !TypeF || !MutF || !RefF || !FlagF || !ScopeF || !LintF || !OuterF || !OrigTagOk || IdF->Value.Tag != AtomTag::Unsigned || IdF->Value.asUnsigned() != I || KindF->Value.Tag != AtomTag::Enum || TypeF->Value.Tag != AtomTag::CanonicalType || MutF->Value.Tag != AtomTag::Bool || RefF->Value.Tag != AtomTag::Bool || LintF->Value.Tag != AtomTag::Unsigned || OuterF->Value.Tag != AtomTag::Unsigned)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirLocalSlot fields", Cb.Section, Cb.RecordIndex));
            }
            const auto SlotKind = parseLocalSlotKind(KindF->Value.asEnum());
            if (!SlotKind)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown LocalSlotKind", Cb.Section, Cb.RecordIndex));
            }
            auto SlotType = Cb.DecodeType(TypeF->Value.asRef());
            if (!SlotType)
            {
                return std::unexpected(std::move(SlotType.error()));
            }
            auto SlotOrig = Cb.DecodeHirOrigin(OrigF->Value.Tag == AtomTag::TokenOrigin ? OrigF->Value.asRef() : LocalRef::null());
            if (!SlotOrig)
            {
                return std::unexpected(std::move(SlotOrig.error()));
            }
            core::Name SlotName = core::NAME_None;
            if (NameF->Value.Tag == AtomTag::Name)
            {
                auto Text = Cb.ReadString(NameF->Value.asRef());
                if (!Text)
                {
                    return std::unexpected(std::move(Text.error()));
                }
                SlotName = core::NamePool::instance().intern(*Text);
            }
            else if (NameF->Value.Tag != AtomTag::Null)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirLocalSlot Name tag", Cb.Section, Cb.RecordIndex));
            }
            hir::CleanupScopeId DeclScope;
            if (ScopeF->Value.Tag == AtomTag::Unsigned)
            {
                if (ScopeF->Value.asUnsigned() >= ScopeCount)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirLocalSlot DeclarationScope out of range", Cb.Section, Cb.RecordIndex));
                }
                DeclScope = hir::CleanupScopeId{static_cast<std::uint32_t>(ScopeF->Value.asUnsigned())};
            }
            else if (ScopeF->Value.Tag != AtomTag::Null)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirLocalSlot DeclarationScope tag", Cb.Section, Cb.RecordIndex));
            }
            hir::HirSlotDesc Desc;
            Desc.Kind = *SlotKind;
            Desc.Name = SlotName;
            Desc.Type = *SlotType;
            Desc.Mutability = MutF->Value.asBool() ? hir::Qualifier::Mut : hir::Qualifier::Const;
            Desc.BindingKind = RefF->Value.asBool() ? hir::SlotBindingKind::Reference : hir::SlotBindingKind::Value;
            Desc.Span = std::get<1>(*SlotOrig);
            Desc.DeclarationScope = DeclScope;
            Desc.AllowLintMask = LintF->Value.asUnsigned();
            Desc.OuterComptimeVarKey = OuterF->Value.asUnsigned();
            Builder.setCurrentSource(std::get<0>(*SlotOrig), std::get<2>(*SlotOrig));
            const hir::LocalSlotId Allocated = Builder.allocateSlot(Desc);
            if (FlagF->Value.Tag == AtomTag::Unsigned)
            {
                if (FlagF->Value.asUnsigned() >= DropFlagCount)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirLocalSlot DropFlag out of range", Cb.Section, Cb.RecordIndex));
                }
                Builder.bindDeserializedSlotDropFlag(Allocated, hir::DropFlagId{static_cast<std::uint32_t>(FlagF->Value.asUnsigned())});
            }
            else if (FlagF->Value.Tag != AtomTag::Null)
            {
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
            if (A.Tag != AtomTag::NodeOrdinal || A.asNodeOrdinal() >= CurrentIdx || Exprs[A.asNodeOrdinal()] == nullptr)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid or non-post-order HIR expr reference", Cb.Section, Cb.RecordIndex));
            }
            return Exprs[A.asNodeOrdinal()];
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
            if (A.Tag != AtomTag::NodeOrdinal || A.asNodeOrdinal() >= CurrentIdx || Stmts[A.asNodeOrdinal()] == nullptr)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid or non-post-order HIR stmt reference", Cb.Section, Cb.RecordIndex));
            }
            return Stmts[A.asNodeOrdinal()];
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
                return std::unexpected(std::move(NodeOrig.error()));
            }
            const auto NodeSource = std::get<0>(*NodeOrig);
            const auto NodeSpan = std::get<1>(*NodeOrig);
            const auto NodeOriginId = std::get<2>(*NodeOrig);
            Builder.setCurrentSource(NodeSource, NodeOriginId);

            // Forbid coroutine nodes inside CheckedHirEvalBody.
            if (Node.KindName == "HirAwaitExpr" || Node.KindName == "HirYieldStmt" || Node.KindName == "HirGeneratorNextExpr")
            {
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
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed common HirExpr header fields", Cb.Section, Cb.RecordIndex));
                }
                auto ExprType = Cb.DecodeType(TypeF->Value.asRef());
                const auto Cat = parsePlaceCategory(CatF->Value.asEnum());
                if (!ExprType || !Cat)
                {
                    return std::unexpected(ExprType ? makeWireError(Cb.ArtifactPath, "unknown PlaceCategory", Cb.Section, Cb.RecordIndex) : std::move(ExprType.error()));
                }
                const auto Packed = PackF->Value.asBool() ? hir::PackedAccess::UnalignedPacked : hir::PackedAccess::Aligned;

                if (Node.KindName == "HirConstValExpr")
                {
                    const auto* ValF = findField(F, "Value");
                    if (!ValF || ValF->Value.Tag != AtomTag::Value)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirConstValExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Val = Cb.DecodeConstVal(ValF->Value.asRef());
                    if (!Val)
                    {
                        return std::unexpected(std::move(Val.error()));
                    }
                    Exprs[I] = Builder.buildConstVal(*Val, *ExprType, *Cat, NodeSpan);
                }
                else if (Node.KindName == "HirSlotRefExpr")
                {
                    const auto* SlotF = findField(F, "Slot");
                    if (!SlotF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.asUnsigned() >= SlotCount)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirSlotRefExpr Slot", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildSlotRef(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.asUnsigned())}, *ExprType, *Cat, NodeSpan);
                }
                else if (Node.KindName == "HirGlobalRefExpr")
                {
                    const auto* DefF = findField(F, "GlobalDef");
                    const auto* InstF = findField(F, "HostInstance");
                    if (!DefF || !InstF || DefF->Value.Tag != AtomTag::EntityRef)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirGlobalRefExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Def = Cb.DecodeEntity(DefF->Value.asEntity());
                    if (!Def)
                    {
                        return std::unexpected(std::move(Def.error()));
                    }
                    const hir::MonomorphKey* Inst = nullptr;
                    if (InstF->Value.Tag == AtomTag::InstanceTypeRef)
                    {
                        auto InstRes = Cb.DecodeInstance(InstF->Value.asRef());
                        if (!InstRes)
                        {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirFuncRefExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Def = Cb.DecodeEntity(DefF->Value.asEntity());
                    if (!Def)
                    {
                        return std::unexpected(std::move(Def.error()));
                    }
                    const hir::MonomorphKey* Inst = nullptr;
                    if (InstF->Value.Tag == AtomTag::InstanceTypeRef)
                    {
                        auto InstRes = Cb.DecodeInstance(InstF->Value.asRef());
                        if (!InstRes)
                        {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirFieldAccessExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Base = GetExpr(BaseF->Value, I, false);
                    if (!Base)
                    {
                        return std::unexpected(std::move(Base.error()));
                    }
                    Exprs[I] = Builder.buildFieldAccess(*Base, static_cast<std::uint32_t>(IdxF->Value.asUnsigned()), *ExprType, *Cat, Packed, NodeSpan);
                }
                else if (Node.KindName == "HirTupleElementExpr")
                {
                    const auto* BaseF = findField(F, "Base");
                    const auto* IdxF = findField(F, "ElementIndex");
                    if (!BaseF || !IdxF || IdxF->Value.Tag != AtomTag::Unsigned)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirTupleElementExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Base = GetExpr(BaseF->Value, I, false);
                    if (!Base)
                    {
                        return std::unexpected(std::move(Base.error()));
                    }
                    Exprs[I] = Builder.buildTupleElement(*Base, static_cast<std::uint32_t>(IdxF->Value.asUnsigned()), *ExprType, *Cat, Packed, NodeSpan);
                }
                else if (Node.KindName == "HirArrayOrSliceIndexExpr")
                {
                    const auto* BaseF = findField(F, "Base");
                    const auto* IdxF = findField(F, "IndexExpr");
                    const auto* UnchkF = findField(F, "Unchecked");
                    if (!BaseF || !IdxF || !UnchkF || UnchkF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirArrayOrSliceIndexExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Base = GetExpr(BaseF->Value, I, false);
                    auto Idx = GetExpr(IdxF->Value, I, false);
                    if (!Base || !Idx)
                    {
                        return std::unexpected(!Base ? std::move(Base.error()) : std::move(Idx.error()));
                    }
                    Exprs[I] = Builder.buildArrayOrSliceIndex(*Base, *Idx, *ExprType, *Cat, UnchkF->Value.asBool() ? hir::BoundsCheckMode::Unchecked : hir::BoundsCheckMode::Checked, Packed, NodeSpan);
                }
                else if (Node.KindName == "HirSliceRangeExpr")
                {
                    const auto* BaseF = findField(F, "Base");
                    const auto* StartF = findField(F, "StartExpr");
                    const auto* EndF = findField(F, "EndExpr");
                    const auto* IncF = findField(F, "Inclusive");
                    if (!BaseF || !StartF || !EndF || !IncF || IncF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSliceRangeExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Base = GetExpr(BaseF->Value, I, false);
                    auto Start = GetExpr(StartF->Value, I, true);
                    auto End = GetExpr(EndF->Value, I, true);
                    if (!Base || !Start || !End)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirSliceRangeExpr operand", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildSliceRange(*Base, *Start, *End, IncF->Value.asBool(), *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirDerefExpr")
                {
                    const auto* PtrF = findField(F, "PtrExpr");
                    if (!PtrF)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirDerefExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Ptr = GetExpr(PtrF->Value, I, false);
                    if (!Ptr)
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirBindRefExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Target = GetExpr(TargetF->Value, I, false);
                    if (!Target)
                    {
                        return std::unexpected(std::move(Target.error()));
                    }
                    Exprs[I] = Builder.buildBindRef(*Target, ConstF->Value.asBool() ? hir::Qualifier::Const : hir::Qualifier::Mut, *ExprType, NodeSpan);
                }
                else if (Node.KindName == "HirAddressOfExpr")
                {
                    const auto* PlaceF = findField(F, "PlaceExpr");
                    const auto* UnionF = findField(F, "IsDirectUnionFieldAddr");
                    if (!PlaceF || !UnionF || UnionF->Value.Tag != AtomTag::Bool)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirAddressOfExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Place = GetExpr(PlaceF->Value, I, false);
                    if (!Place)
                    {
                        return std::unexpected(std::move(Place.error()));
                    }
                    Exprs[I] = Builder.buildAddressOf(*Place, *ExprType, NodeSpan, UnionF->Value.asBool());
                }
                else if (Node.KindName == "HirMoveSlotExpr")
                {
                    const auto* SlotF = findField(F, "Slot");
                    const auto* PathF = findField(F, "PartialMovePath");
                    if (!SlotF || !PathF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.asUnsigned() >= SlotCount || PathF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirMoveSlotExpr", Cb.Section, Cb.RecordIndex));
                    }
                    std::vector<hir::PartialMoveStep> Steps;
                    for (const auto& StepAtom : PathF->Value.asSequence())
                    {
                        auto Step = decodePartialMoveStep(StepAtom, SlotCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                        if (!Step)
                        {
                            return std::unexpected(std::move(Step.error()));
                        }
                        Steps.push_back(*Step);
                    }
                    Exprs[I] = Builder.buildMoveSlot(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.asUnsigned())}, *ExprType, NodeSpan, Steps);
                }
                else if (Node.KindName == "HirUnaryArithExpr")
                {
                    const auto* OpF = findField(F, "Op");
                    const auto* OperandF = findField(F, "Operand");
                    if (!OpF || !OperandF || OpF->Value.Tag != AtomTag::Enum)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirUnaryArithExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto Op = parseHirUnaryOpWire(OpF->Value.asEnum());
                    auto Operand = GetExpr(OperandF->Value, I, false);
                    if (!Op || !Operand)
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirBinaryArithExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto Op = parseHirBinaryOpWire(OpF->Value.asEnum());
                    auto Lhs = GetExpr(LhsF->Value, I, false);
                    auto Rhs = GetExpr(RhsF->Value, I, false);
                    if (!Op || !Lhs || !Rhs)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirBinaryArithExpr", Cb.Section, Cb.RecordIndex));
                    }
                    // Structural type validation: arithmetic/bitwise/comparison operands must not be void/error.
                    if (Types.get((*Lhs)->type()).Kind == hir::SemTypeKind::Void || Types.get((*Rhs)->type()).Kind == hir::SemTypeKind::Void || Types.get((*Lhs)->type()).Kind == hir::SemTypeKind::Error || Types.get((*Rhs)->type()).Kind == hir::SemTypeKind::Error)
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirShortCircuitLogicalExpr", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirLogicalOpKind Op = hir::HirLogicalOpKind::And;
                    if (OpF->Value.asEnum() == "Or")
                    {
                        Op = hir::HirLogicalOpKind::Or;
                    }
                    else if (OpF->Value.asEnum() != "And")
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HirLogicalOpKind", Cb.Section, Cb.RecordIndex));
                    }
                    auto Lhs = GetExpr(LhsF->Value, I, false);
                    auto Rhs = GetExpr(RhsF->Value, I, false);
                    if (!Lhs || !Rhs)
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCastExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto CastKind = parseHirCastWire(CastF->Value.asEnum());
                    auto Operand = GetExpr(OpF->Value, I, false);
                    if (!CastKind || !Operand)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCastExpr", Cb.Section, Cb.RecordIndex));
                    }
                    hir::TypeId Tested;
                    if (TestF->Value.Tag == AtomTag::CanonicalType)
                    {
                        auto T = Cb.DecodeType(TestF->Value.asRef());
                        if (!T)
                        {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCheckCastExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Operand = GetExpr(OpF->Value, I, false);
                    if (!Operand)
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCallExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto SretKind = parseConstructTargetKind(SretKindF->Value.asEnum());
                    if (!SretKind)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCallExpr SretTargetKind", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirCallDesc Desc;
                    Desc.ResultType = *ExprType;
                    Desc.Category = *Cat;
                    Desc.IsUnalignedPacked = PackF->Value.asBool();
                    Desc.Span = NodeSpan;
                    Desc.SretTargetKind = *SretKind;
                    Desc.IsNoReturn = NoRetF->Value.asBool();

                    std::vector<const hir::HirExpr*> EvalArgs;
                    for (const auto& A : ArgsF->Value.asSequence())
                    {
                        auto E = GetExpr(A, I, false);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        EvalArgs.push_back(*E);
                    }
                    std::vector<std::uint32_t> ParamMap;
                    for (const auto& M : MapF->Value.asSequence())
                    {
                        if (M.Tag != AtomTag::Unsigned || M.asUnsigned() >= EvalArgs.size())
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCallExpr ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        ParamMap.push_back(static_cast<std::uint32_t>(M.asUnsigned()));
                    }
                    std::vector<std::uint32_t> VarIdx;
                    for (const auto& V : VarF->Value.asSequence())
                    {
                        if (V.Tag != AtomTag::Unsigned || V.asUnsigned() >= EvalArgs.size())
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirCallExpr VariadicEvalIndices", Cb.Section, Cb.RecordIndex));
                        }
                        VarIdx.push_back(static_cast<std::uint32_t>(V.asUnsigned()));
                    }
                    Desc.OrderedEvalArgs = EvalArgs;
                    Desc.ParamToEvalOrderMap = ParamMap;
                    Desc.VariadicEvalIndices = VarIdx;
                    if (SretSlotF->Value.Tag == AtomTag::Unsigned)
                    {
                        if (SretSlotF->Value.asUnsigned() >= SlotCount)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirCallExpr SretDestSlot out of range", Cb.Section, Cb.RecordIndex));
                        }
                        Desc.SretDestination = hir::HirDestination::slot(hir::LocalSlotId{static_cast<std::uint32_t>(SretSlotF->Value.asUnsigned())});
                    }
                    else if (SretPlaceF->Value.Tag == AtomTag::NodeOrdinal)
                    {
                        auto Place = GetExpr(SretPlaceF->Value, I, false);
                        if (!Place)
                        {
                            return std::unexpected(std::move(Place.error()));
                        }
                        Desc.SretDestination = hir::HirDestination::place(*Place);
                    }

                    const std::string_view TKind = KindF->Value.asEnum();
                    if (TKind == "Direct")
                    {
                        const auto* DefF = findField(F, "CalleeDef");
                        const auto* InstF = findField(F, "CalleeInstance");
                        const auto* RecvF = findField(F, "ReceiverOrCalleeExpr");
                        if (!DefF || !InstF || !RecvF || DefF->Value.Tag != AtomTag::EntityRef || ExplMoveF->Value.asBool())
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed Direct HirCallExpr", Cb.Section, Cb.RecordIndex));
                        }
                        auto Def = Cb.DecodeEntity(DefF->Value.asEntity());
                        if (!Def)
                        {
                            return std::unexpected(std::move(Def.error()));
                        }
                        const hir::MonomorphKey* Inst = nullptr;
                        if (InstF->Value.Tag == AtomTag::InstanceTypeRef)
                        {
                            auto InstRes = Cb.DecodeInstance(InstF->Value.asRef());
                            if (!InstRes)
                            {
                                return std::unexpected(std::move(InstRes.error()));
                            }
                            Inst = *InstRes;
                        }
                        auto Recv = GetExpr(RecvF->Value, I, true);
                        if (!Recv)
                        {
                            return std::unexpected(std::move(Recv.error()));
                        }
                        Desc.Target = hir::HirDirectCallTarget{*Def, Inst, *Recv};
                    }
                    else if (TKind == "IndirectTwoSlot" || TKind == "IndirectSingleSlot")
                    {
                        const auto* CalleeF = findField(F, "ReceiverOrCalleeExpr");
                        if (!CalleeF || (TKind == "IndirectSingleSlot" && ExplMoveF->Value.asBool()))
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed Indirect HirCallExpr", Cb.Section, Cb.RecordIndex));
                        }
                        auto Callee = GetExpr(CalleeF->Value, I, false);
                        if (!Callee)
                        {
                            return std::unexpected(std::move(Callee.error()));
                        }
                        const auto IndKind = (TKind == "IndirectSingleSlot") ? hir::IndirectCallKind::SingleSlotFuncPtr : (ExplMoveF->Value.asBool() ? hir::IndirectCallKind::TwoSlotFuncExplicitMove : hir::IndirectCallKind::TwoSlotFunc);
                        Desc.Target = hir::HirIndirectCallTarget{*Callee, IndKind};
                    }
                    else if (TKind == "ClassVirtual" || TKind == "InterfaceVirtual")
                    {
                        const auto* RecvF = findField(F, "ReceiverOrCalleeExpr");
                        const auto* SlotIdxF = findField(F, "VirtualSlotIndex");
                        const auto* IfaceF = findField(F, "VirtualInterfaceType");
                        if (!RecvF || !SlotIdxF || !IfaceF || SlotIdxF->Value.Tag != AtomTag::Unsigned || ExplMoveF->Value.asBool())
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed Virtual HirCallExpr", Cb.Section, Cb.RecordIndex));
                        }
                        auto Recv = GetExpr(RecvF->Value, I, false);
                        if (!Recv)
                        {
                            return std::unexpected(std::move(Recv.error()));
                        }
                        std::optional<hir::TypeId> IfaceType;
                        if (IfaceF->Value.Tag == AtomTag::CanonicalType)
                        {
                            auto T = Cb.DecodeType(IfaceF->Value.asRef());
                            if (!T)
                            {
                                return std::unexpected(std::move(T.error()));
                            }
                            IfaceType = *T;
                        }
                        Desc.Target = hir::HirVirtualCallTarget{*Recv, static_cast<std::uint32_t>(SlotIdxF->Value.asUnsigned()), IfaceType};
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
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed Intrinsic HirCallExpr", Cb.Section, Cb.RecordIndex));
                        }
                        const auto IntrKind = parseHirIntrinsicWire(IntrKindF->Value.asEnum());
                        if (!IntrKind)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HirIntrinsicKind", Cb.Section, Cb.RecordIndex));
                        }
                        hir::HirIntrinsicCallTarget Target;
                        Target.Kind = *IntrKind;
                        if (SubOpF->Value.asUnsigned() > std::numeric_limits<std::uint16_t>::max() || !Target.setSubOpFromRaw(Target.Kind, static_cast<std::uint16_t>(SubOpF->Value.asUnsigned())))
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid IntrinsicSubOp for HirIntrinsicKind", Cb.Section, Cb.RecordIndex));
                        }
                        if (TTypeF->Value.Tag == AtomTag::CanonicalType)
                        {
                            auto T = Cb.DecodeType(TTypeF->Value.asRef());
                            if (!T)
                            {
                                return std::unexpected(std::move(T.error()));
                            }
                            Target.TargetType = *T;
                        }
                        auto ElemInit = GetExpr(ElemF->Value, I, true);
                        if (!ElemInit)
                        {
                            return std::unexpected(std::move(ElemInit.error()));
                        }
                        Target.ElementInit = *ElemInit;
                        if (DirectF->Value.Tag == AtomTag::EntityRef)
                        {
                            auto D = Cb.DecodeEntity(DirectF->Value.asEntity());
                            if (!D)
                            {
                                return std::unexpected(std::move(D.error()));
                            }
                            Target.DirectCallee = *D;
                        }
                        if (DirectInstF->Value.Tag == AtomTag::InstanceTypeRef)
                        {
                            auto Inst = Cb.DecodeInstance(DirectInstF->Value.asRef());
                            if (!Inst)
                            {
                                return std::unexpected(std::move(Inst.error()));
                            }
                            Target.CalleeInstance = *Inst;
                        }
                        if (Target.Kind == hir::HirIntrinsicKind::TakeBufferElement)
                        {
                            const auto ExpectedTake = Session.wellKnownItems().tryGet(sema::WellKnownItemKind::TakeBufferElementIntrinsic);
                            if (!ExpectedTake || !Target.DirectCallee.valid() || Target.DirectCallee != *ExpectedTake)
                            {
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "unauthorized or mismatched TakeBufferElement intrinsic binding", Cb.Section, Cb.RecordIndex));
                            }
                        }
                        Desc.Target = Target;
                    }
                    else
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HirCallExpr TargetKind", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildCall(Desc);
                    if (Exprs[I] == nullptr)
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirConstructExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Plan = decodeConstructPlan(PlanF->Value, Arena, Cb);
                    const auto ArrayMode = parseConstructArrayMode(ModeF->Value.asEnum());
                    if (!Plan || !ArrayMode)
                    {
                        return std::unexpected(!Plan ? std::move(Plan.error()) : makeWireError(Cb.ArtifactPath, "unknown ConstructArrayMode", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirDestination Dest;
                    if (SlotF->Value.Tag == AtomTag::Unsigned)
                    {
                        if (SlotF->Value.asUnsigned() >= SlotCount)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr DestSlot out of range", Cb.Section, Cb.RecordIndex));
                        }
                        Dest = hir::HirDestination::slot(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.asUnsigned())});
                    }
                    else if (PlaceF->Value.Tag == AtomTag::NodeOrdinal)
                    {
                        auto P = GetExpr(PlaceF->Value, I, false);
                        if (!P)
                        {
                            return std::unexpected(std::move(P.error()));
                        }
                        Dest = hir::HirDestination::place(*P);
                    }
                    std::vector<hir::HirArrayProjection> Projs;
                    for (const auto& PAtom : ProjsF->Value.asSequence())
                    {
                        if (PAtom.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirArrayProjection", Cb.Section, Cb.RecordIndex));
                        }
                        const auto* FirstF = findField(PAtom.asRecord(), "FirstElement");
                        const auto* LenF = findField(PAtom.asRecord(), "Length");
                        const auto* SpreadF = findField(PAtom.asRecord(), "IsSpread");
                        const auto* CastF = findField(PAtom.asRecord(), "ElementCast");
                        if (!FirstF || !LenF || !SpreadF || !CastF || FirstF->Value.Tag != AtomTag::Unsigned || LenF->Value.Tag != AtomTag::Unsigned || SpreadF->Value.Tag != AtomTag::Bool)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirArrayProjection fields", Cb.Section, Cb.RecordIndex));
                        }
                        std::optional<hir::HirCastKind> ElemCast;
                        if (CastF->Value.Tag == AtomTag::Enum)
                        {
                            ElemCast = parseHirCastWire(CastF->Value.asEnum());
                            if (!ElemCast)
                            {
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown ElementCast", Cb.Section, Cb.RecordIndex));
                            }
                        }
                        Projs.push_back({FirstF->Value.asUnsigned(), LenF->Value.asUnsigned(), SpreadF->Value.asBool(), ElemCast});
                    }
                    std::vector<const hir::HirExpr*> EvalArgs;
                    for (const auto& A : ArgsF->Value.asSequence())
                    {
                        auto E = GetExpr(A, I, false);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        EvalArgs.push_back(*E);
                    }
                    std::vector<std::uint32_t> ParamMap;
                    for (const auto& M : MapF->Value.asSequence())
                    {
                        if (M.Tag != AtomTag::Unsigned || M.asUnsigned() >= EvalArgs.size())
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirConstructExpr ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        ParamMap.push_back(static_cast<std::uint32_t>(M.asUnsigned()));
                    }
                    if (Plan->InitKind == hir::ConstructInitKind::ArrayElementsOrRepeat)
                    {
                        if (!Types.contains(Plan->ConstructedType))
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr invalid array type", Cb.Section, Cb.RecordIndex));
                        }
                        const auto& ArrayInfo = Types.get(Plan->ConstructedType);
                        if (ArrayInfo.Kind != hir::SemTypeKind::Array || !ParamMap.empty())
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr array construction requires an array and empty ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        if (*ArrayMode != hir::ConstructArrayMode::Elements)
                        {
                            if (EvalArgs.size() != 1U || EvalArgs.front() == nullptr || !Projs.empty())
                            {
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr array repeat/default requires single arg and no projections", Cb.Section, Cb.RecordIndex));
                            }
                        }
                        else
                        {
                            if (!Projs.empty() && Projs.size() != EvalArgs.size())
                            {
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr array projection count mismatch", Cb.Section, Cb.RecordIndex));
                            }
                            std::uint64_t Offset = 0U;
                            for (std::size_t J = 0U; J < EvalArgs.size(); ++J)
                            {
                                const auto* Val = EvalArgs[J];
                                const auto Part = Projs.empty() ? hir::HirArrayProjection{Offset} : Projs[J];
                                if (Val == nullptr || Part.FirstElement != Offset || Part.Length > ArrayInfo.ArrayCount - Offset)
                                {
                                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr invalid array projection interval", Cb.Section, Cb.RecordIndex));
                                }
                                if (Part.IsSpread)
                                {
                                    if (!Types.contains(Val->type()) || Types.get(Val->type()).Kind != hir::SemTypeKind::Array || Types.get(Val->type()).ArrayCount != Part.Length)
                                    {
                                        return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr invalid array spread source", Cb.Section, Cb.RecordIndex));
                                    }
                                }
                                else if (Part.Length != 1U || Part.ElementCast.has_value())
                                {
                                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr invalid array element projection", Cb.Section, Cb.RecordIndex));
                                }
                                Offset += Part.Length;
                            }
                            if (Offset != ArrayInfo.ArrayCount)
                            {
                                return std::unexpected(makeWireError(Cb.ArtifactPath, "HirConstructExpr array construction does not cover all elements", Cb.Section, Cb.RecordIndex));
                            }
                        }
                    }
                    else if (*ArrayMode != hir::ConstructArrayMode::Elements || !Projs.empty())
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirHeapNewExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Plan = decodeConstructPlan(PlanF->Value, Arena, Cb);
                    if (!Plan)
                    {
                        return std::unexpected(std::move(Plan.error()));
                    }
                    std::vector<const hir::HirExpr*> EvalArgs;
                    for (const auto& A : ArgsF->Value.asSequence())
                    {
                        auto E = GetExpr(A, I, false);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        EvalArgs.push_back(*E);
                    }
                    std::vector<std::uint32_t> ParamMap;
                    for (const auto& M : MapF->Value.asSequence())
                    {
                        if (M.Tag != AtomTag::Unsigned || M.asUnsigned() >= EvalArgs.size())
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirHeapNewExpr ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        ParamMap.push_back(static_cast<std::uint32_t>(M.asUnsigned()));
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirPlacementNewExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Plan = decodeConstructPlan(PlanF->Value, Arena, Cb);
                    auto Addr = GetExpr(AddrF->Value, I, false);
                    if (!Plan || !Addr)
                    {
                        return std::unexpected(!Plan ? std::move(Plan.error()) : std::move(Addr.error()));
                    }
                    std::vector<const hir::HirExpr*> EvalArgs;
                    for (const auto& A : ArgsF->Value.asSequence())
                    {
                        auto E = GetExpr(A, I, false);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        EvalArgs.push_back(*E);
                    }
                    std::vector<std::uint32_t> ParamMap;
                    for (const auto& M : MapF->Value.asSequence())
                    {
                        if (M.Tag != AtomTag::Unsigned || M.asUnsigned() >= EvalArgs.size())
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirPlacementNewExpr ParamToEvalOrderMap", Cb.Section, Cb.RecordIndex));
                        }
                        ParamMap.push_back(static_cast<std::uint32_t>(M.asUnsigned()));
                    }
                    Exprs[I] = Builder.buildPlacementNew(*Plan, *Addr, EvalArgs, ParamMap, *ExprType, NodeSpan, UnionF->Value.asBool());
                }
                else if (Node.KindName == "HirHeapDeleteExpr")
                {
                    const auto* PtrF = findField(F, "PtrExpr");
                    auto Ptr = PtrF ? GetExpr(PtrF->Value, I, false) : std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirHeapDeleteExpr", Cb.Section, Cb.RecordIndex));
                    if (!Ptr)
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirMakeClosureExpr", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirDestination Dest;
                    if (SlotF->Value.Tag == AtomTag::Unsigned)
                    {
                        if (SlotF->Value.asUnsigned() >= SlotCount)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "HirMakeClosureExpr DestSlot out of range", Cb.Section, Cb.RecordIndex));
                        }
                        Dest = hir::HirDestination::slot(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.asUnsigned())});
                    }
                    else if (PlaceF->Value.Tag == AtomTag::NodeOrdinal)
                    {
                        auto P = GetExpr(PlaceF->Value, I, false);
                        if (!P)
                        {
                            return std::unexpected(std::move(P.error()));
                        }
                        Dest = hir::HirDestination::place(*P);
                    }
                    std::vector<const hir::HirExpr*> Caps;
                    for (const auto& C : CapsF->Value.asSequence())
                    {
                        auto E = GetExpr(C, I, false);
                        if (!E)
                        {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirDynamicReflectQueryExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto QK = parseDynamicReflectQueryKind(QKF->Value.asEnum());
                    auto Op = GetExpr(OpF->Value, I, false);
                    if (!QK || !Op)
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirEvalQuoteExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto SK = parseCodeSlotKindWire(SKF->Value.asEnum());
                    auto QtId = Cb.DecodeQuoteTemplate(QTF->Value.asRef());
                    if (!SK || !QtId)
                    {
                        return std::unexpected(!QtId ? std::move(QtId.error()) : makeWireError(Cb.ArtifactPath, "unknown CodeSlotKind", Cb.Section, Cb.RecordIndex));
                    }
                    std::vector<hir::HirQuoteArg> QArgs;
                    for (const auto& QA : ArgsF->Value.asSequence())
                    {
                        if (QA.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirQuoteArg", Cb.Section, Cb.RecordIndex));
                        }
                        const auto* EF = findField(QA.asRecord(), "Expr");
                        const auto* DF = findField(QA.asRecord(), "IsDynamicIdent");
                        if (!EF || !DF || DF->Value.Tag != AtomTag::Bool)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirQuoteArg fields", Cb.Section, Cb.RecordIndex));
                        }
                        auto E = GetExpr(EF->Value, I, false);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        QArgs.push_back({DF->Value.asBool(), *E});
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirConstructMetaTypeExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto CK = parseMetaTypeConstructKind(CKF->Value.asEnum());
                    const auto FA = parseAbiKindWire(AbiF->Value.asEnum());
                    const auto FS = parseFuncTypeSpelling(SpellF->Value.asEnum());
                    if (!CK || !FA || !FS)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown enum in HirConstructMetaTypeExpr", Cb.Section, Cb.RecordIndex));
                    }
                    hir::HirConstructMetaTypeDesc Desc;
                    Desc.ConstructKind = *CK;
                    Desc.FuncAbi = *FA;
                    Desc.FuncSpelling = *FS;
                    Desc.IsCVariadic = VarF->Value.asBool();
                    Desc.Qual = (QualF->Value.asEnum() == "Const") ? hir::Qualifier::Const : hir::Qualifier::Mut;
                    Desc.Span = NodeSpan;
                    if (TplF->Value.Tag == AtomTag::EntityRef)
                    {
                        auto D = Cb.DecodeEntity(TplF->Value.asEntity());
                        if (!D)
                        {
                            return std::unexpected(std::move(D.error()));
                        }
                        Desc.TemplateDef = *D;
                    }
                    auto Par = GetExpr(ParF->Value, I, true);
                    if (!Par)
                    {
                        return std::unexpected(std::move(Par.error()));
                    }
                    Desc.ParentMetaTypeExpr = *Par;
                    std::vector<const hir::HirExpr*> Ops;
                    for (const auto& OpA : OpsF->Value.asSequence())
                    {
                        auto E = GetExpr(OpA, I, false);
                        if (!E)
                        {
                            return std::unexpected(std::move(E.error()));
                        }
                        Ops.push_back(*E);
                    }
                    std::vector<std::uint32_t> IdxMap;
                    for (const auto& M : MapF->Value.asSequence())
                    {
                        if (M.Tag != AtomTag::Unsigned)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid ParamIndexMap entry", Cb.Section, Cb.RecordIndex));
                        }
                        IdxMap.push_back(static_cast<std::uint32_t>(M.asUnsigned()));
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirComptimeTypeQueryExpr (missing required fields or invalid tag)", Cb.Section, Cb.RecordIndex));
                    }
                    const auto QK = parseComptimeTypeQueryKind(QKF->Value.asEnum());
                    auto TypeE = GetExpr(TypeEF->Value, I, false);
                    auto QModStr = Cb.ReadString(QModF->Value.asRef());
                    if (!QK || !TypeE || !QModStr)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirComptimeTypeQueryExpr fields", Cb.Section, Cb.RecordIndex));
                    }
                    auto QModIdx = Cb.ResolveModuleIndex(*QModStr);
                    if (!QModIdx)
                    {
                        return std::unexpected(std::move(QModIdx.error()));
                    }
                    std::optional<std::uint32_t> TModIdx;
                    if (TModF->Value.Tag == AtomTag::Name)
                    {
                        auto TModStr = Cb.ReadString(TModF->Value.asRef());
                        if (!TModStr)
                        {
                            return std::unexpected(std::move(TModStr.error()));
                        }
                        auto Resolved = Cb.ResolveModuleIndex(*TModStr);
                        if (!Resolved)
                        {
                            return std::unexpected(std::move(Resolved.error()));
                        }
                        TModIdx = *Resolved;
                    }
                    else if (TModF->Value.Tag != AtomTag::Null)
                    {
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
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCompileDiagExpr", Cb.Section, Cb.RecordIndex));
                    }
                    auto Msg = GetExpr(MsgF->Value, I, false);
                    if (!Msg)
                    {
                        return std::unexpected(std::move(Msg.error()));
                    }
                    Exprs[I] = Builder.buildCompileDiag(WarnF->Value.asBool(), *Msg, NodeSpan);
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
                        return std::unexpected(!Blk ? std::move(Blk.error()) : std::move(Res.error()));
                    }
                    Exprs[I] = Builder.buildStmtExpr(*Blk, *Res, NodeSpan);
                }
                else if (Node.KindName == "HirTrapExpr")
                {
                    const auto* TrapF = findField(F, "TrapKind");
                    if (!TrapF || TrapF->Value.Tag != AtomTag::Enum)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirTrapExpr", Cb.Section, Cb.RecordIndex));
                    }
                    const auto Trap = parseHirTrapWire(TrapF->Value.asEnum());
                    if (!Trap)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HirTrapKind '" + std::string(TrapF->Value.asEnum()) + "'", Cb.Section, Cb.RecordIndex));
                    }
                    Exprs[I] = Builder.buildTrap(*Trap, *ExprType, NodeSpan);
                }
                else
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown HIR expression node kind '" + Node.KindName + "'", Cb.Section, Cb.RecordIndex));
                }
            }
            else if (Node.KindName == "HirBlockStmt")
            {
                const auto* ScopeF = findField(F, "Scope");
                const auto* BreakF = findField(F, "BreakTargetId");
                const auto* StmtsF = findField(F, "Statements");
                if (!ScopeF || !BreakF || !StmtsF || ScopeF->Value.Tag != AtomTag::Unsigned || ScopeF->Value.asUnsigned() >= ScopeCount || BreakF->Value.Tag != AtomTag::Unsigned || StmtsF->Value.Tag != AtomTag::Sequence)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirBlockStmt", Cb.Section, Cb.RecordIndex));
                }
                std::vector<const hir::HirStmt*> Children;
                for (const auto& C : StmtsF->Value.asSequence())
                {
                    auto S = GetStmt(C, I, false);
                    if (!S)
                    {
                        return std::unexpected(std::move(S.error()));
                    }
                    Children.push_back(*S);
                }
                Stmts[I] = Builder.buildBlock(hir::CleanupScopeId{static_cast<std::uint32_t>(ScopeF->Value.asUnsigned())}, Children, NodeSpan, static_cast<std::uint32_t>(BreakF->Value.asUnsigned()));
            }
            else if (Node.KindName == "HirSlotInitStmt")
            {
                const auto* SlotF = findField(F, "Slot");
                const auto* InitF = findField(F, "InitValue");
                const auto* TempsF = findField(F, "StmtTemporaries");
                const auto* BorrowF = findField(F, "RetainDirectBorrow");
                if (!SlotF || !InitF || !TempsF || !BorrowF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.asUnsigned() >= SlotCount || BorrowF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSlotInitStmt", Cb.Section, Cb.RecordIndex));
                }
                auto Init = GetExpr(InitF->Value, I, true);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                if (!Init || !Temps)
                {
                    return std::unexpected(!Init ? std::move(Init.error()) : std::move(Temps.error()));
                }
                Stmts[I] = Builder.buildSlotInit(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.asUnsigned())}, *Init, *Temps, NodeSpan, BorrowF->Value.asBool());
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
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirAssignStmt", Cb.Section, Cb.RecordIndex));
                }
                const auto Mode = parseAssignModeWire(ModeF->Value.asEnum());
                const auto SrcCat = parsePlaceCategory(SrcCatF->Value.asEnum());
                auto Target = GetExpr(TargetF->Value, I, false);
                auto Val = GetExpr(ValF->Value, I, false);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                if (!Mode || *Mode == hir::AssignmentMode::Undetermined || !SrcCat || !Target || !Val || !Temps)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirAssignStmt fields", Cb.Section, Cb.RecordIndex));
                }
                hir::TypeId OrigSrcType;
                if (SrcTypeF->Value.Tag == AtomTag::CanonicalType)
                {
                    auto T = Cb.DecodeType(SrcTypeF->Value.asRef());
                    if (!T)
                    {
                        return std::unexpected(std::move(T.error()));
                    }
                    OrigSrcType = *T;
                }
                std::optional<hir::HirBinaryOpKind> CompOp;
                if (CompF->Value.Tag == AtomTag::Enum)
                {
                    CompOp = parseHirBinaryOpWire(CompF->Value.asEnum());
                    if (!CompOp)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "unknown CompoundOp", Cb.Section, Cb.RecordIndex));
                    }
                }
                const auto* PInitF = findField(PlanF->Value.asRecord(), "Init");
                const auto* PCopyF = findField(PlanF->Value.asRecord(), "CopyCtorMethod");
                const auto* PUpdF = findField(PlanF->Value.asRecord(), "Update");
                const auto* POwnF = findField(PlanF->Value.asRecord(), "OwnedSourceSlot");
                const auto* PFlagF = findField(PlanF->Value.asRecord(), "TargetDropFlag");
                if (!PInitF || !PCopyF || !PUpdF || !POwnF || !PFlagF || PInitF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirAssignStmt Plan", Cb.Section, Cb.RecordIndex));
                }
                const auto PInit = parseAssignInitKindWire(PInitF->Value.asEnum());
                auto PCopy = decodeMethodRef(PCopyF->Value, Cb);
                auto PUpd = decodeAssignUpdate(PUpdF->Value, Arena, Cb);
                if (!PInit || !PCopy || !PUpd)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirAssignStmt Plan subfields", Cb.Section, Cb.RecordIndex));
                }
                // Structural constraint for AssignmentReachability (bit 13): Unreachable mode must have None init/update ops.
                if (*Mode == hir::AssignmentMode::Unreachable && (*PInit != hir::AssignmentInitKind::None || PUpd->Kind != hir::AssignmentUpdateKind::None))
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirAssignStmt with Mode=Unreachable must not carry Init or Update operations", Cb.Section, Cb.RecordIndex));
                }
                hir::AssignmentPlan Plan;
                Plan.Init = *PInit;
                Plan.CopyCtorMethod = *PCopy;
                Plan.Update = *PUpd;
                if (POwnF->Value.Tag == AtomTag::Unsigned)
                {
                    if (POwnF->Value.asUnsigned() >= SlotCount)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "AssignmentPlan OwnedSourceSlot out of range", Cb.Section, Cb.RecordIndex));
                    }
                    Plan.OwnedSourceSlot = hir::LocalSlotId{static_cast<std::uint32_t>(POwnF->Value.asUnsigned())};
                }
                if (PFlagF->Value.Tag == AtomTag::Unsigned)
                {
                    if (PFlagF->Value.asUnsigned() >= DropFlagCount)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "AssignmentPlan TargetDropFlag out of range", Cb.Section, Cb.RecordIndex));
                    }
                    Plan.TargetDropFlag = hir::DropFlagId{static_cast<std::uint32_t>(PFlagF->Value.asUnsigned())};
                }
                Stmts[I] = Builder.buildAssign(*Mode, *Target, *Val, OrigSrcType, Plan, *Temps, NodeSpan, CompOp, *SrcCat, BorrowF->Value.asBool());
                if (Stmts[I] == nullptr)
                {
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
                    return std::unexpected(!E ? std::move(E.error()) : std::move(Temps.error()));
                }
                Stmts[I] = Builder.buildExprStmt(*E, *Temps, NodeSpan);
            }
            else if (Node.KindName == "HirSetDropFlagStmt")
            {
                const auto* FlagF = findField(F, "Flag");
                const auto* ValF = findField(F, "Value");
                if (!FlagF || !ValF || FlagF->Value.Tag != AtomTag::Unsigned || FlagF->Value.asUnsigned() >= DropFlagCount || ValF->Value.Tag != AtomTag::Bool)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirSetDropFlagStmt Flag out of range", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildSetDropFlag(hir::DropFlagId{static_cast<std::uint32_t>(FlagF->Value.asUnsigned())}, ValF->Value.asBool(), NodeSpan);
            }
            else if (Node.KindName == "HirIfStmt")
            {
                const auto* CondF = findField(F, "Cond");
                const auto* TempsF = findField(F, "CondTemporaries");
                const auto* ThenF = findField(F, "ThenBlock");
                const auto* ElseF = findField(F, "ElseBlock");
                if (!CondF || !TempsF || !ThenF || !ElseF)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirIfStmt", Cb.Section, Cb.RecordIndex));
                }
                auto Cond = GetExpr(CondF->Value, I, false);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                auto ThenBlk = GetBlock(ThenF->Value, I, false);
                auto ElseBlk = GetBlock(ElseF->Value, I, true);
                if (!Cond || !Temps || !ThenBlk || !ElseBlk)
                {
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
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchStmt", Cb.Section, Cb.RecordIndex));
                }
                hir::CleanupScopeId InitScope;
                if (InitScopeF->Value.Tag == AtomTag::Unsigned && InitScopeF->Value.asUnsigned() < ScopeCount)
                {
                    InitScope = hir::CleanupScopeId{static_cast<std::uint32_t>(InitScopeF->Value.asUnsigned())};
                }
                hir::CleanupScopeId ScrutScope;
                if (ScrutScopeF->Value.Tag == AtomTag::Unsigned && ScrutScopeF->Value.asUnsigned() < ScopeCount)
                {
                    ScrutScope = hir::CleanupScopeId{static_cast<std::uint32_t>(ScrutScopeF->Value.asUnsigned())};
                }
                std::vector<const hir::HirStmt*> InitStmts;
                for (const auto& SAtom : InitStmtsF->Value.asSequence())
                {
                    auto S = GetStmt(SAtom, I, false);
                    if (!S)
                    {
                        return std::unexpected(std::move(S.error()));
                    }
                    InitStmts.push_back(*S);
                }
                auto Scrut = GetExpr(ScrutF->Value, I, false);
                auto DefBlk = GetBlock(DefF->Value, I, true);
                if (!Scrut || !DefBlk)
                {
                    return std::unexpected(!Scrut ? std::move(Scrut.error()) : std::move(DefBlk.error()));
                }
                std::vector<hir::HirSwitchArm> Arms;
                for (const auto& ArmAtom : ArmsF->Value.asSequence())
                {
                    if (ArmAtom.Tag != AtomTag::Record)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchArm", Cb.Section, Cb.RecordIndex));
                    }
                    const auto* BodyF = findField(ArmAtom.asRecord(), "Body");
                    const auto* PatsF = findField(ArmAtom.asRecord(), "Patterns");
                    if (!BodyF || !PatsF || PatsF->Value.Tag != AtomTag::Sequence)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchArm fields", Cb.Section, Cb.RecordIndex));
                    }
                    auto BodyBlk = GetBlock(BodyF->Value, I, false);
                    if (!BodyBlk)
                    {
                        return std::unexpected(std::move(BodyBlk.error()));
                    }
                    std::vector<hir::HirSwitchPattern> Pats;
                    for (const auto& PAtom : PatsF->Value.asSequence())
                    {
                        if (PAtom.Tag != AtomTag::Record)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchPattern", Cb.Section, Cb.RecordIndex));
                        }
                        const auto* PKF = findField(PAtom.asRecord(), "Kind");
                        const auto* LowF = findField(PAtom.asRecord(), "LowOrSingle");
                        const auto* HighF = findField(PAtom.asRecord(), "HighBound");
                        if (!PKF || !LowF || !HighF || PKF->Value.Tag != AtomTag::Enum || LowF->Value.Tag != AtomTag::Value)
                        {
                            return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirSwitchPattern fields", Cb.Section, Cb.RecordIndex));
                        }
                        auto LowVal = Cb.DecodeConstVal(LowF->Value.asRef());
                        if (!LowVal)
                        {
                            return std::unexpected(std::move(LowVal.error()));
                        }
                        hir::ConstValId HighVal;
                        if (HighF->Value.Tag == AtomTag::Value)
                        {
                            auto HV = Cb.DecodeConstVal(HighF->Value.asRef());
                            if (!HV)
                            {
                                return std::unexpected(std::move(HV.error()));
                            }
                            HighVal = *HV;
                        }
                        const auto PK = (PKF->Value.asEnum() == "ClosedRange") ? hir::SwitchPatternKind::ClosedRange : hir::SwitchPatternKind::SingleValue;
                        Pats.push_back({PK, *LowVal, HighVal});
                    }
                    Arms.push_back({Arena.copySlice<hir::HirSwitchPattern>(Pats), *BodyBlk});
                }
                Stmts[I] = Builder.buildSwitch(InitScope, InitStmts, ScrutScope, *Scrut, StrF->Value.asBool() ? hir::SwitchDomainKind::String : hir::SwitchDomainKind::Scalar, FullF->Value.asBool() ? hir::SwitchExhaustiveness::FullDomain : hir::SwitchExhaustiveness::Partial, Arms, *DefBlk, static_cast<std::uint32_t>(TargetIdF->Value.asUnsigned()), NodeSpan);
            }
            else if (Node.KindName == "HirWhileStmt" || Node.KindName == "HirDoWhileStmt")
            {
                const auto* ScopeF = findField(F, "OuterScope");
                const auto* CondF = findField(F, "Cond");
                const auto* TempsF = findField(F, "CondTemporaries");
                const auto* LitF = findField(F, "CondIsLiteralTrue");
                const auto* BodyF = findField(F, "BodyBlock");
                const auto* IdF = findField(F, "LoopTargetId");
                if (!ScopeF || !CondF || !TempsF || !LitF || !BodyF || !IdF || ScopeF->Value.Tag != AtomTag::Unsigned || ScopeF->Value.asUnsigned() >= ScopeCount || LitF->Value.Tag != AtomTag::Bool || IdF->Value.Tag != AtomTag::Unsigned)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirWhile/DoWhileStmt", Cb.Section, Cb.RecordIndex));
                }
                auto Cond = GetExpr(CondF->Value, I, false);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                auto BodyBlk = GetBlock(BodyF->Value, I, false);
                if (!Cond || !Temps || !BodyBlk)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirWhile/DoWhileStmt subnode", Cb.Section, Cb.RecordIndex));
                }
                const hir::CleanupScopeId Outer{static_cast<std::uint32_t>(ScopeF->Value.asUnsigned())};
                const std::uint32_t LoopId = static_cast<std::uint32_t>(IdF->Value.asUnsigned());
                Stmts[I] = (Node.KindName == "HirWhileStmt") ? Builder.buildWhile(Outer, *Cond, *Temps, LitF->Value.asBool(), *BodyBlk, LoopId, NodeSpan) : Builder.buildDoWhile(Outer, *BodyBlk, *Cond, *Temps, LitF->Value.asBool(), LoopId, NodeSpan);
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
                if (!InitScopeF || !InitStmtsF || !CondF || !TempsF || !LitF || !BodyF || !StepF || !IdF || InitScopeF->Value.Tag != AtomTag::Unsigned || InitScopeF->Value.asUnsigned() >= ScopeCount || InitStmtsF->Value.Tag != AtomTag::Sequence || LitF->Value.Tag != AtomTag::Bool || IdF->Value.Tag != AtomTag::Unsigned)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirForClassicStmt", Cb.Section, Cb.RecordIndex));
                }
                std::vector<const hir::HirStmt*> Inits;
                for (const auto& SAtom : InitStmtsF->Value.asSequence())
                {
                    auto S = GetStmt(SAtom, I, false);
                    if (!S)
                    {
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
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirForClassicStmt subnode", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildForClassic(hir::CleanupScopeId{static_cast<std::uint32_t>(InitScopeF->Value.asUnsigned())}, Inits, *Cond, *Temps, LitF->Value.asBool(), *BodyBlk, *StepBlk, static_cast<std::uint32_t>(IdF->Value.asUnsigned()), NodeSpan);
            }
            else if (Node.KindName == "HirReturnStmt")
            {
                const auto* FromF = findField(F, "FromScope");
                const auto* ValF = findField(F, "Value");
                const auto* TransF = findField(F, "TransferKind");
                const auto* CopyF = findField(F, "CopyCtorMethod");
                const auto* TempsF = findField(F, "StmtTemporaries");
                if (!FromF || !ValF || !TransF || !CopyF || !TempsF || FromF->Value.Tag != AtomTag::Unsigned || FromF->Value.asUnsigned() >= ScopeCount || TransF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirReturnStmt", Cb.Section, Cb.RecordIndex));
                }
                const auto Transfer = parseReturnTransferKind(TransF->Value.asEnum());
                auto Val = GetExpr(ValF->Value, I, true);
                auto Copy = decodeMethodRef(CopyF->Value, Cb);
                auto Temps = decodeStmtTemporaries(TempsF->Value, Arena, SlotCount, DropFlagCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                if (!Transfer || !Val || !Copy || !Temps)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid HirReturnStmt subfields", Cb.Section, Cb.RecordIndex));
                }
                if (*Transfer == hir::ReturnTransferKind::ImplicitMove && Copy->valid())
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "HirReturnStmt with ImplicitMove must not carry a CopyCtorMethod", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildReturn(hir::CleanupScopeId{static_cast<std::uint32_t>(FromF->Value.asUnsigned())}, *Val, *Temps, NodeSpan, *Transfer, *Copy);
            }
            else if (Node.KindName == "HirBreakStmt" || Node.KindName == "HirContinueStmt")
            {
                const auto* FromF = findField(F, "FromScope");
                const auto* TargetF = findField(F, "TargetScope");
                const auto* LoopF = findField(F, "TargetLoopOrSwitchId");
                if (!FromF || !TargetF || !LoopF || FromF->Value.Tag != AtomTag::Unsigned || FromF->Value.asUnsigned() >= ScopeCount || TargetF->Value.Tag != AtomTag::Unsigned || TargetF->Value.asUnsigned() >= ScopeCount || LoopF->Value.Tag != AtomTag::Unsigned)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirJumpStmt", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildJump(Node.KindName == "HirBreakStmt" ? hir::JumpKind::Break : hir::JumpKind::Continue, hir::CleanupScopeId{static_cast<std::uint32_t>(FromF->Value.asUnsigned())}, hir::CleanupScopeId{static_cast<std::uint32_t>(TargetF->Value.asUnsigned())}, static_cast<std::uint32_t>(LoopF->Value.asUnsigned()), NodeSpan);
            }
            else if (Node.KindName == "HirDeferRegStmt")
            {
                const auto* ScopeF = findField(F, "Scope");
                const auto* ActF = findField(F, "ActionIndex");
                if (!ScopeF || !ActF || ScopeF->Value.Tag != AtomTag::Unsigned || ScopeF->Value.asUnsigned() >= ScopeCount || ActF->Value.Tag != AtomTag::Unsigned)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirDeferRegStmt", Cb.Section, Cb.RecordIndex));
                }
                Stmts[I] = Builder.buildDeferReg(hir::CleanupScopeId{static_cast<std::uint32_t>(ScopeF->Value.asUnsigned())}, static_cast<std::uint32_t>(ActF->Value.asUnsigned()), NodeSpan);
            }
            else if (Node.KindName == "HirRollbackClassVptrStmt")
            {
                const auto* SlotF = findField(F, "SelfSlot");
                const auto* BaseF = findField(F, "TargetBaseClass");
                if (!SlotF || !BaseF || SlotF->Value.Tag != AtomTag::Unsigned || SlotF->Value.asUnsigned() >= SlotCount || BaseF->Value.Tag != AtomTag::CanonicalType)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirRollbackClassVptrStmt", Cb.Section, Cb.RecordIndex));
                }
                auto Base = Cb.DecodeType(BaseF->Value.asRef());
                if (!Base)
                {
                    return std::unexpected(std::move(Base.error()));
                }
                Stmts[I] = Builder.buildRollbackClassVptr(hir::LocalSlotId{static_cast<std::uint32_t>(SlotF->Value.asUnsigned())}, *Base, NodeSpan);
            }
            else if (Node.KindName == "HirUnreachableStmt")
            {
                Stmts[I] = Builder.buildUnreachable(NodeSpan);
            }
            else
            {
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
            if (!IdF || !ParentF || !LoopF || !DeferF || !ActionsF || IdF->Value.Tag != AtomTag::Unsigned || IdF->Value.asUnsigned() != S || LoopF->Value.Tag != AtomTag::Bool || DeferF->Value.Tag != AtomTag::Bool || ActionsF->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed CleanupScope fields", Cb.Section, Cb.RecordIndex));
            }
            hir::CleanupScopeId ParentId;
            if (ParentF->Value.Tag == AtomTag::Unsigned)
            {
                if (ParentF->Value.asUnsigned() >= ScopeCount || ParentF->Value.asUnsigned() == S)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid or self-referential CleanupScope parent", Cb.Section, Cb.RecordIndex));
                }
                ParentId = hir::CleanupScopeId{static_cast<std::uint32_t>(ParentF->Value.asUnsigned())};
                ScopeParents[S] = ParentId.Index;
            }
            else if (ParentF->Value.Tag != AtomTag::Null)
            {
                return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid CleanupScope Parent tag", Cb.Section, Cb.RecordIndex));
            }
            hir::CleanupScopeFlags Flags = hir::CleanupScopeFlags::None;
            if (LoopF->Value.asBool())
            {
                Flags = Flags | hir::CleanupScopeFlags::LoopBody;
            }
            if (DeferF->Value.asBool())
            {
                Flags = Flags | hir::CleanupScopeFlags::DeferBoundary;
            }
            std::vector<hir::HirCleanupAction> Actions;
            for (const auto& ActAtom : ActionsF->Value.asSequence())
            {
                if (ActAtom.Tag != AtomTag::Record)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCleanupAction", Cb.Section, Cb.RecordIndex));
                }
                const auto* KindF = findField(ActAtom.asRecord(), "Kind");
                const auto* TargetF = findField(ActAtom.asRecord(), "TargetSlot");
                const auto* FlagF = findField(ActAtom.asRecord(), "ConditionFlag");
                const auto* ExclF = findField(ActAtom.asRecord(), "PartialMoveExclusions");
                const auto* DeferBodyF = findField(ActAtom.asRecord(), "DeferBody");
                const auto* OrigF = findField(ActAtom.asRecord(), "Origin");
                const bool ActOrigOk = OrigF != nullptr && (OrigF->Value.Tag == AtomTag::TokenOrigin || OrigF->Value.Tag == AtomTag::Null);
                if (!KindF || !TargetF || !FlagF || !ExclF || !DeferBodyF || !ActOrigOk || KindF->Value.Tag != AtomTag::Enum)
                {
                    return std::unexpected(makeWireError(Cb.ArtifactPath, "malformed HirCleanupAction fields", Cb.Section, Cb.RecordIndex));
                }
                const auto ActKind = parseCleanupActionKind(KindF->Value.asEnum());
                auto ActOrig = Cb.DecodeHirOrigin(OrigF->Value.Tag == AtomTag::TokenOrigin ? OrigF->Value.asRef() : LocalRef::null());
                auto Excl = decodePartialMovePaths(ExclF->Value, Arena, SlotCount, Cb.ArtifactPath, Cb.Section, Cb.RecordIndex);
                if (!ActKind || !ActOrig || !Excl)
                {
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
                    if (TargetF->Value.asUnsigned() >= SlotCount)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "HirCleanupAction TargetSlot out of range", Cb.Section, Cb.RecordIndex));
                    }
                    Action.TargetSlot = hir::LocalSlotId{static_cast<std::uint32_t>(TargetF->Value.asUnsigned())};
                }
                if (FlagF->Value.Tag == AtomTag::Unsigned)
                {
                    if (FlagF->Value.asUnsigned() >= DropFlagCount)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "HirCleanupAction ConditionFlag out of range", Cb.Section, Cb.RecordIndex));
                    }
                    Action.ConditionFlag = hir::DropFlagId{static_cast<std::uint32_t>(FlagF->Value.asUnsigned())};
                }
                if (DeferBodyF->Value.Tag == AtomTag::NodeOrdinal)
                {
                    if (DeferBodyF->Value.asNodeOrdinal() >= NodeCount || Stmts[DeferBodyF->Value.asNodeOrdinal()] == nullptr || Stmts[DeferBodyF->Value.asNodeOrdinal()]->kind() != hir::HirStmtKind::Block)
                    {
                        return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid DeferBody block ordinal in HirCleanupAction", Cb.Section, Cb.RecordIndex));
                    }
                    Action.DeferBody = static_cast<const hir::HirBlockStmt*>(Stmts[DeferBodyF->Value.asNodeOrdinal()]);
                }
                Actions.push_back(Action);
            }
            Builder.defineDeserializedCleanupScope(hir::CleanupScopeId{S}, ParentId, Flags, Actions);
        }

        // Verify single root at ParamCleanupScope and acyclicity of every scope parent chain.
        if (!ParamCleanupScope.valid() || ParamCleanupScope.Index >= ScopeCount || ScopeParents[ParamCleanupScope.Index].has_value())
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "invalid or non-root ParamCleanupScope", Cb.Section, Cb.RecordIndex));
        }
        std::vector<std::uint8_t> VisitState(ScopeCount, 0U);
        for (std::uint32_t S = 0U; S < ScopeCount; ++S)
        {
            if (S != ParamCleanupScope.Index && !ScopeParents[S].has_value())
            {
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
            return std::unexpected(makeWireError(Cb.ArtifactPath, "RootBlock ordinal does not refer to HirBlockStmt", Cb.Section, Cb.RecordIndex));
        }
        const auto* RootBlock = static_cast<const hir::HirBlockStmt*>(Stmts[RootBlockOrd]);
        if (!RootBlock->Scope.valid() || RootBlock->Scope.Index >= ScopeCount || ScopeParents[RootBlock->Scope.Index] != ParamCleanupScope.Index)
        {
            return std::unexpected(makeWireError(Cb.ArtifactPath, "RootBlock scope must be a direct child of ParamCleanupScope", Cb.Section, Cb.RecordIndex));
        }
        DraftGuard.commit();
        return Builder.finishDeserializedFunction(RootBlock);
    }
} // namespace ink::inkmeta::wire
