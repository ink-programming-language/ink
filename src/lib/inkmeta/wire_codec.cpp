#include "wire_codec.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/sha256.h"
#include "ink/inkmeta/manifest_lite.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <unordered_map>

namespace ink::inkmeta::wire
{
    namespace
    {
        MetaError makeWireError(std::string_view ArtifactPath, std::string Message, MetaSectionKind Section, std::uint32_t RecordIndex, std::uint64_t Offset = 0ULL)
        {
            MetaError Error;
            Error.Kind = MetaErrorKind::InvalidRecordPayload;
            Error.ArtifactPath = std::string(ArtifactPath);
            Error.Message = std::move(Message);
            Error.Section = Section;
            Error.RecordIndex = RecordIndex;
            Error.ByteOffset = Offset;
            return Error;
        }

        const WireField* findField(std::span<const WireField> Fields, std::string_view Name) noexcept
        {
            const auto It = std::lower_bound(Fields.begin(), Fields.end(), Name, [](const WireField& Entry, std::string_view Key)
                                             {
                                                 return Entry.Name < Key;
                                             });
            if (It != Fields.end() && It->Name == Name)
            {
                return &(*It);
            }
            return nullptr;
        }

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

        std::string_view returnTransferKindName(hir::ReturnTransferKind Kind) noexcept
        {
            return Kind == hir::ReturnTransferKind::ImplicitMove ? "ImplicitMove" : "DirectOrCopy";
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

        WireAtom encodeLayoutForContract(const hir::TypeLayout& Layout, const sema::TypeKeyEncoder* KeyEncoder)
        {
            std::vector<WireField> Fields;
            Fields.push_back({"ByteAlign", WireAtom::makeUnsigned(Layout.ByteAlign)});
            Fields.push_back({"ByteSize", WireAtom::makeUnsigned(Layout.ByteSize)});
            std::vector<WireAtom> FieldAtoms;
            FieldAtoms.reserve(Layout.Fields.size());
            for (const hir::FieldLayout& F : Layout.Fields)
            {
                std::vector<WireField> FFields;
                FFields.push_back({"ByteOffset", WireAtom::makeUnsigned(F.ByteOffset)});
                FFields.push_back({"ByteSize", WireAtom::makeUnsigned(F.ByteSize)});
                FFields.push_back({"EffectiveAlign", WireAtom::makeUnsigned(F.EffectiveAlign)});
                if (KeyEncoder != nullptr && F.FieldType.valid())
                {
                    FFields.push_back({"FieldType", WireAtom::makeRawContractBytes(KeyEncoder->encodeType(F.FieldType).Bytes)});
                }
                else
                {
                    FFields.push_back({"FieldType", WireAtom::makeNull()});
                }
                FFields.push_back({"IsConst", WireAtom::makeBool(F.IsConst)});
                FFields.push_back({"IsMutableAttr", WireAtom::makeBool(F.IsMutableAttr)});
                FFields.push_back({"IsRef", WireAtom::makeBool(F.IsRef)});
                FieldAtoms.push_back(WireAtom::makeRecord(std::move(FFields)));
            }
            Fields.push_back({"Fields", WireAtom::makeSequence(std::move(FieldAtoms))});
            Fields.push_back({"IsPacked", WireAtom::makeBool(Layout.IsPacked)});
            Fields.push_back({"IsReprC", WireAtom::makeBool(Layout.IsReprC)});
            Fields.push_back({"IsUnion", WireAtom::makeBool(Layout.IsUnion)});
            Fields.push_back({"RequiredAlign", WireAtom::makeUnsigned(Layout.RequiredAlign)});
            return WireAtom::makeRecord(std::move(Fields));
        }

        WireAtom encodeStorageTypeForContract(hir::TypeId Type, const hir::TypeTable& Types, const hir::LayoutTable& Layouts, const sema::TypeKeyEncoder* KeyEncoder)
        {
            if (!Type.valid())
            {
                return WireAtom::makeNull();
            }
            std::vector<WireField> Fields;
            if (const auto* Layout = Layouts.findLayout(Type))
            {
                Fields.push_back({"Layout", encodeLayoutForContract(*Layout, KeyEncoder)});
            }
            else
            {
                Fields.push_back({"Layout", WireAtom::makeNull()});
            }
            if (KeyEncoder != nullptr)
            {
                Fields.push_back({"TypeKey", WireAtom::makeRawContractBytes(KeyEncoder->encodeType(Type).Bytes)});
            }
            else
            {
                // Fallback deterministic structural tag when no SemaSession/TypeKeyEncoder is available.
                RecordPayloadWriter Fallback;
                const auto& Entry = Types.get(Type);
                Fallback.writeFramedString(semTypeKindName(Entry.Kind));
                Fallback.writeULEB32(Entry.BitWidth);
                Fallback.writeBool(Entry.IsConstQual);
                Fallback.writeULEB128(Entry.ArrayCount);
                Fields.push_back({"TypeKey", WireAtom::makeRawContractBytes(Fallback.takeBytes())});
            }
            return WireAtom::makeRecord(std::move(Fields));
        }

        WireAtom encodePhysicalTypeAtom(const hir::PhysicalType& Type, const hir::TypeTable& Types, const hir::LayoutTable& Layouts, const sema::TypeKeyEncoder* KeyEncoder)
        {
            std::vector<WireField> Fields;
            Fields.push_back({"BitWidth", WireAtom::makeUnsigned(Type.BitWidth)});
            Fields.push_back({"ElementCount", WireAtom::makeUnsigned(Type.ElementCount)});
            std::vector<WireAtom> ElemAtoms;
            ElemAtoms.reserve(Type.Elements.size());
            for (const auto& Elem : Type.Elements)
            {
                ElemAtoms.push_back(encodePhysicalTypeAtom(Elem, Types, Layouts, KeyEncoder));
            }
            Fields.push_back({"Elements", WireAtom::makeSequence(std::move(ElemAtoms))});
            Fields.push_back({"Form", WireAtom::makeEnum(std::string(physicalTypeKindName(Type.Form)))});
            Fields.push_back({"IsPacked", WireAtom::makeBool(Type.IsPacked)});
            std::vector<WireAtom> RangeAtoms;
            RangeAtoms.reserve(Type.ObjectBytes.size());
            for (const auto& R : Type.ObjectBytes)
            {
                std::vector<WireField> RF;
                RF.push_back({"ByteCount", WireAtom::makeUnsigned(R.ByteCount)});
                RF.push_back({"ComponentOffset", WireAtom::makeUnsigned(R.ComponentOffset)});
                RF.push_back({"ObjectOffset", WireAtom::makeUnsigned(R.ObjectOffset)});
                RangeAtoms.push_back(WireAtom::makeRecord(std::move(RF)));
            }
            Fields.push_back({"ObjectBytes", WireAtom::makeSequence(std::move(RangeAtoms))});
            Fields.push_back({"StorageType", encodeStorageTypeForContract(Type.StorageType, Types, Layouts, KeyEncoder)});
            return WireAtom::makeRecord(std::move(Fields));
        }

        WireAtom encodePhysicalArgMappingAtom(const hir::PhysicalArgMapping& Mapping)
        {
            std::vector<WireField> Fields;
            Fields.push_back({"FirstPhysicalArgIndex", WireAtom::makeUnsigned(Mapping.FirstPhysicalArgIndex)});
            Fields.push_back({"PhysicalArgCount", WireAtom::makeUnsigned(Mapping.PhysicalArgCount)});
            return WireAtom::makeRecord(std::move(Fields));
        }
    } // namespace

    WireAtom WireAtom::makeNull() noexcept
    {
        return WireAtom{};
    }

    WireAtom WireAtom::makeBool(bool Value) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Bool;
        Atom.BoolVal = Value;
        return Atom;
    }

    WireAtom WireAtom::makeUnsigned(std::uint64_t Value) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Unsigned;
        Atom.UnsignedVal = Value;
        return Atom;
    }

    WireAtom WireAtom::makeSigned(std::int64_t Value) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Signed;
        Atom.SignedVal = Value;
        return Atom;
    }

    WireAtom WireAtom::makeEnum(std::string Name)
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Enum;
        Atom.EnumOrStringVal = std::move(Name);
        return Atom;
    }

    WireAtom WireAtom::makeName(LocalRef StrRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Name;
        Atom.RefVal = StrRef;
        return Atom;
    }

    WireAtom WireAtom::makeBlob(LocalRef BlobRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Blob;
        Atom.RefVal = BlobRef;
        return Atom;
    }

    WireAtom WireAtom::makeTokenOrigin(LocalRef OriginRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::TokenOrigin;
        Atom.RefVal = OriginRef;
        return Atom;
    }

    WireAtom WireAtom::makeNodeOrdinal(std::uint32_t Ordinal) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::NodeOrdinal;
        Atom.NodeOrdinalVal = Ordinal;
        return Atom;
    }

    WireAtom WireAtom::makeEntityRef(WireEntityRef Entity)
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::EntityRef;
        Atom.EntityVal = std::move(Entity);
        return Atom;
    }

    WireAtom WireAtom::makeCanonicalType(LocalRef TypeRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::CanonicalType;
        Atom.RefVal = TypeRef;
        return Atom;
    }

    WireAtom WireAtom::makeInstanceTypeRef(LocalRef InstRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::InstanceTypeRef;
        Atom.RefVal = InstRef;
        return Atom;
    }

    WireAtom WireAtom::makeValue(LocalRef ValRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Value;
        Atom.RefVal = ValRef;
        return Atom;
    }

    WireAtom WireAtom::makeQuoteTemplate(LocalRef QuoteRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::QuoteTemplate;
        Atom.RefVal = QuoteRef;
        return Atom;
    }

    WireAtom WireAtom::makeFragmentRef(std::array<std::uint8_t, 16> BuildUuid, LocalRef FragRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::FragmentRef;
        Atom.QualifiedVal = {BuildUuid, FragRef};
        return Atom;
    }

    WireAtom WireAtom::makeHygieneContext(LocalRef HygieneRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::HygieneContext;
        Atom.RefVal = HygieneRef;
        return Atom;
    }

    WireAtom WireAtom::makeSequence(std::vector<WireAtom> Items)
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Sequence;
        Atom.SequenceVal = std::move(Items);
        return Atom;
    }

    WireAtom WireAtom::makeRecord(std::vector<WireField> Fields)
    {
        std::sort(Fields.begin(), Fields.end(), [](const WireField& A, const WireField& B)
                  {
                      return A.Name < B.Name;
                  });
        WireAtom Atom;
        Atom.Tag = AtomTag::Record;
        Atom.RecordVal = std::move(Fields);
        return Atom;
    }

    WireAtom WireAtom::makeSubstitution(std::array<std::uint8_t, 16> BuildUuid, LocalRef SubRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::Substitution;
        Atom.QualifiedVal = {BuildUuid, SubRef};
        return Atom;
    }

    WireAtom WireAtom::makeSourceFile(LocalRef SourceFileRef) noexcept
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::SourceFile;
        Atom.RefVal = SourceFileRef;
        return Atom;
    }

    WireAtom WireAtom::makeRawContractBytes(std::vector<std::uint8_t> Bytes)
    {
        WireAtom Atom;
        Atom.Tag = AtomTag::RawContractBytes;
        Atom.RawBytesVal = std::move(Bytes);
        return Atom;
    }

    void writeWireEntityRef(RecordPayloadWriter& Out, const WireEntityRef& Entity, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob)
    {
        Out.writeU16LE(Entity.DepPackageOrdinal);
        if (Entity.DepPackageOrdinal == 0U)
        {
            Out.writeLocalRef(Entity.LocalDeclRef);
        }
        else
        {
            Out.writeLocalRef(InternStr(Entity.ModulePath));
            Out.writeLocalRef(InternBlob(Entity.StableDeclKey));
        }
    }

    std::expected<WireEntityRef, MetaError> readWireEntityRef(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex)
    {
        WireEntityRef Entity;
        if (!In.readU16LE(Entity.DepPackageOrdinal))
        {
            return std::unexpected(makeWireError(ArtifactPath, "truncated EntityRef DepPackageOrdinal", Section, RecordIndex, In.cursor()));
        }
        if (Entity.DepPackageOrdinal == 0U)
        {
            if (!In.readLocalRef(Entity.LocalDeclRef) || !Entity.LocalDeclRef.isValid())
            {
                return std::unexpected(makeWireError(ArtifactPath, "invalid local EntityRef DeclHeader reference", Section, RecordIndex, In.cursor()));
            }
            return Entity;
        }
        LocalRef ModStrRef;
        LocalRef KeyBlobRef;
        if (!In.readLocalRef(ModStrRef) || !ModStrRef.isValid() || !In.readLocalRef(KeyBlobRef) || !KeyBlobRef.isValid())
        {
            return std::unexpected(makeWireError(ArtifactPath, "invalid cross-package EntityRef references", Section, RecordIndex, In.cursor()));
        }
        auto ModStr = readContainerUtf8String(Container, ModStrRef, ArtifactPath);
        if (!ModStr)
        {
            return std::unexpected(std::move(ModStr.error()));
        }
        auto KeyBytes = readContainerBlobBytes(Container, KeyBlobRef, ArtifactPath);
        if (!KeyBytes)
        {
            return std::unexpected(std::move(KeyBytes.error()));
        }
        Entity.ModulePath = std::move(*ModStr);
        Entity.StableDeclKey = std::move(*KeyBytes);
        return Entity;
    }

    void writeAtom(RecordPayloadWriter& Out, const WireAtom& RootAtom, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob)
    {
        struct WriteFrame
        {
                enum class Kind : std::uint8_t
                {
                    Atom,
                    FieldHeaderAndAtom,
                };

                Kind Mode = Kind::Atom;
                const WireAtom* AtomPtr = nullptr;
                const WireField* FieldPtr = nullptr;
        };

        std::vector<WriteFrame> Stack;
        Stack.push_back({WriteFrame::Kind::Atom, &RootAtom, nullptr});
        while (!Stack.empty())
        {
            const WriteFrame Frame = Stack.back();
            Stack.pop_back();

            const WireAtom* Atom = Frame.AtomPtr;
            if (Frame.Mode == WriteFrame::Kind::FieldHeaderAndAtom)
            {
                Out.writeFramedString(Frame.FieldPtr->Name);
                Atom = &Frame.FieldPtr->Value;
            }
            Out.writeU8(static_cast<std::uint8_t>(Atom->Tag));
            switch (Atom->Tag)
            {
            case AtomTag::Null:
                break;
            case AtomTag::Bool:
                Out.writeBool(Atom->BoolVal);
                break;
            case AtomTag::Unsigned:
                Out.writeULEB128(Atom->UnsignedVal);
                break;
            case AtomTag::Signed:
                Out.writeSLEB128(Atom->SignedVal);
                break;
            case AtomTag::Enum:
                Out.writeFramedString(Atom->EnumOrStringVal);
                break;
            case AtomTag::Name:
            case AtomTag::Blob:
            case AtomTag::TokenOrigin:
            case AtomTag::CanonicalType:
            case AtomTag::InstanceTypeRef:
            case AtomTag::Value:
            case AtomTag::QuoteTemplate:
            case AtomTag::HygieneContext:
            case AtomTag::SourceFile:
                Out.writeLocalRef(Atom->RefVal);
                break;
            case AtomTag::NodeOrdinal:
                Out.writeULEB32(Atom->NodeOrdinalVal);
                break;
            case AtomTag::EntityRef:
                writeWireEntityRef(Out, Atom->EntityVal, InternStr, InternBlob);
                break;
            case AtomTag::FragmentRef:
            case AtomTag::Substitution:
                Out.writeUuid(Atom->QualifiedVal.OriginBuildUuid);
                Out.writeLocalRef(Atom->QualifiedVal.Ref);
                break;
            case AtomTag::RawContractBytes:
                Out.writeFramedBytes(Atom->RawBytesVal);
                break;
            case AtomTag::Sequence:
                Out.writeULEB32(static_cast<std::uint32_t>(Atom->SequenceVal.size()));
                for (std::size_t I = Atom->SequenceVal.size(); I > 0U; --I)
                {
                    Stack.push_back({WriteFrame::Kind::Atom, &Atom->SequenceVal[I - 1U], nullptr});
                }
                break;
            case AtomTag::Record:
                Out.writeULEB32(static_cast<std::uint32_t>(Atom->RecordVal.size()));
                for (std::size_t I = Atom->RecordVal.size(); I > 0U; --I)
                {
                    Stack.push_back({WriteFrame::Kind::FieldHeaderAndAtom, nullptr, &Atom->RecordVal[I - 1U]});
                }
                break;
            }
        }
    }

    std::expected<WireAtom, MetaError> readAtom(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes)
    {
        struct ReadFrame
        {
                bool IsRecord = false;
                std::uint32_t Remaining = 0U;
                WireAtom Target;
                std::string PendingFieldName;
        };

        std::vector<ReadFrame> Stack;
        auto CommitAtom = [&](WireAtom Completed) -> std::optional<WireAtom>
        {
            while (!Stack.empty())
            {
                auto& Top = Stack.back();
                if (Top.IsRecord)
                {
                    Top.Target.RecordVal.push_back({std::move(Top.PendingFieldName), std::move(Completed)});
                }
                else
                {
                    Top.Target.SequenceVal.push_back(std::move(Completed));
                }
                --Top.Remaining;
                if (Top.Remaining > 0U)
                {
                    return std::nullopt;
                }
                Completed = std::move(Top.Target);
                Stack.pop_back();
            }
            return Completed;
        };

        for (;;)
        {
            if (!Stack.empty() && Stack.back().IsRecord)
            {
                auto& Top = Stack.back();
                std::string FieldName;
                if (!In.readFramedString(FieldName))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "truncated record field name in Atom", Section, RecordIndex, In.cursor()));
                }
                if (!Top.Target.RecordVal.empty() && !(Top.Target.RecordVal.back().Name < FieldName))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "record fields must be strictly sorted by UTF-8 name without duplicates", Section, RecordIndex, In.cursor()));
                }
                Top.PendingFieldName = std::move(FieldName);
            }

            std::uint8_t RawTag = 0U;
            if (!In.readU8(RawTag) || RawTag > static_cast<std::uint8_t>(AtomTag::RawContractBytes))
            {
                return std::unexpected(makeWireError(ArtifactPath, "invalid or truncated Atom tag", Section, RecordIndex, In.cursor()));
            }
            const auto Tag = static_cast<AtomTag>(RawTag);
            if (Tag == AtomTag::RawContractBytes && !AllowRawContractBytes)
            {
                return std::unexpected(makeWireError(ArtifactPath, "AtomTag 0x14 (RawContractBytes) is forbidden in ordinary node payloads", Section, RecordIndex, In.cursor()));
            }

            if (Tag == AtomTag::Sequence || Tag == AtomTag::Record)
            {
                std::uint32_t Count = 0U;
                if (!In.readULEB32(Count))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "truncated sequence/record count in Atom", Section, RecordIndex, In.cursor()));
                }
                const std::uint64_t MinBytesPerElem = (Tag == AtomTag::Record) ? 2ULL : 1ULL;
                if (static_cast<std::uint64_t>(Count) * MinBytesPerElem > In.remaining())
                {
                    return std::unexpected(makeWireError(ArtifactPath, "Atom sequence/record count exceeds remaining payload bytes", Section, RecordIndex, In.cursor()));
                }
                WireAtom ContainerAtom;
                ContainerAtom.Tag = Tag;
                if (Count == 0U)
                {
                    if (auto Done = CommitAtom(std::move(ContainerAtom)))
                    {
                        return std::move(*Done);
                    }
                    continue;
                }
                if (Tag == AtomTag::Record)
                {
                    ContainerAtom.RecordVal.reserve(std::min<std::uint32_t>(Count, 4096U));
                }
                else
                {
                    ContainerAtom.SequenceVal.reserve(std::min<std::uint32_t>(Count, 4096U));
                }
                Stack.push_back({Tag == AtomTag::Record, Count, std::move(ContainerAtom), {}});
                continue;
            }

            WireAtom Leaf;
            Leaf.Tag = Tag;
            switch (Tag)
            {
            case AtomTag::Null:
                break;
            case AtomTag::Bool:
                if (!In.readBool(Leaf.BoolVal))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid Bool Atom", Section, RecordIndex, In.cursor()));
                }
                break;
            case AtomTag::Unsigned:
                if (!In.readULEB128(Leaf.UnsignedVal))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid Unsigned Atom", Section, RecordIndex, In.cursor()));
                }
                break;
            case AtomTag::Signed:
                if (!In.readSLEB128(Leaf.SignedVal))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid Signed Atom", Section, RecordIndex, In.cursor()));
                }
                break;
            case AtomTag::Enum:
                if (!In.readFramedString(Leaf.EnumOrStringVal))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid Enum Atom", Section, RecordIndex, In.cursor()));
                }
                break;
            case AtomTag::Name:
            case AtomTag::Blob:
            case AtomTag::TokenOrigin:
            case AtomTag::CanonicalType:
            case AtomTag::InstanceTypeRef:
            case AtomTag::Value:
            case AtomTag::QuoteTemplate:
            case AtomTag::HygieneContext:
            case AtomTag::SourceFile:
                if (!In.readLocalRef(Leaf.RefVal) || !Leaf.RefVal.isValid())
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid LocalRef Atom (tag=" + std::to_string(static_cast<unsigned>(Leaf.Tag)) + ", section=" + std::to_string(static_cast<unsigned>(Section)) + ", record=" + std::to_string(RecordIndex) + ")", Section, RecordIndex, In.cursor()));
                }
                break;
            case AtomTag::NodeOrdinal:
                if (!In.readULEB32(Leaf.NodeOrdinalVal))
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid NodeOrdinal Atom", Section, RecordIndex, In.cursor()));
                }
                break;
            case AtomTag::EntityRef:
                {
                    auto Entity = readWireEntityRef(In, Container, ArtifactPath, Section, RecordIndex);
                    if (!Entity)
                    {
                        return std::unexpected(std::move(Entity.error()));
                    }
                    Leaf.EntityVal = std::move(*Entity);
                    break;
                }
            case AtomTag::FragmentRef:
            case AtomTag::Substitution:
                if (!In.readUuid(Leaf.QualifiedVal.OriginBuildUuid) || !In.readLocalRef(Leaf.QualifiedVal.Ref) || !Leaf.QualifiedVal.Ref.isValid())
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid origin-qualified ref Atom", Section, RecordIndex, In.cursor()));
                }
                break;
            case AtomTag::RawContractBytes:
                {
                    std::span<const std::uint8_t> Slice;
                    if (!In.readFramedBytes(Slice))
                    {
                        return std::unexpected(makeWireError(ArtifactPath, "invalid RawContractBytes Atom", Section, RecordIndex, In.cursor()));
                    }
                    Leaf.RawBytesVal.assign(Slice.begin(), Slice.end());
                    break;
                }
            case AtomTag::Sequence:
            case AtomTag::Record:
                break;
            }

            if (auto Done = CommitAtom(std::move(Leaf)))
            {
                return std::move(*Done);
            }
        }
    }

    void writeSortedFields(RecordPayloadWriter& Out, std::vector<WireField> Fields, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob)
    {
        std::sort(Fields.begin(), Fields.end(), [](const WireField& A, const WireField& B)
                  {
                      return A.Name < B.Name;
                  });
        Out.writeULEB32(static_cast<std::uint32_t>(Fields.size()));
        for (const auto& Field : Fields)
        {
            Out.writeFramedString(Field.Name);
            writeAtom(Out, Field.Value, InternStr, InternBlob);
        }
    }

    std::expected<std::vector<WireField>, MetaError> readSortedFields(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes)
    {
        std::uint32_t Count = 0U;
        if (!In.readULEB32(Count) || static_cast<std::uint64_t>(Count) * 2ULL > In.remaining())
        {
            return std::unexpected(makeWireError(ArtifactPath, "invalid field table count", Section, RecordIndex, In.cursor()));
        }
        std::vector<WireField> Fields;
        Fields.reserve(std::min<std::uint32_t>(Count, 4096U));
        for (std::uint32_t I = 0U; I < Count; ++I)
        {
            std::string Name;
            if (!In.readFramedString(Name))
            {
                return std::unexpected(makeWireError(ArtifactPath, "failed to read field name", Section, RecordIndex, In.cursor()));
            }
            if (!Fields.empty() && !(Fields.back().Name < Name))
            {
                return std::unexpected(makeWireError(ArtifactPath, "field table names are out of order or duplicated: '" + Name + "'", Section, RecordIndex, In.cursor()));
            }
            auto Atom = readAtom(In, Container, ArtifactPath, Section, RecordIndex, AllowRawContractBytes);
            if (!Atom)
            {
                return std::unexpected(std::move(Atom.error()));
            }
            Fields.push_back({std::move(Name), std::move(*Atom)});
        }
        return Fields;
    }

    void writeWireNode(RecordPayloadWriter& Out, const WireNode& Node, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob)
    {
        Out.writeFramedString(Node.KindName);
        Out.writeLocalRef(Node.OriginRef);
        writeSortedFields(Out, Node.Fields, InternStr, InternBlob);
    }

    std::expected<WireNode, MetaError> readWireNode(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex)
    {
        WireNode Node;
        if (!In.readFramedString(Node.KindName) || !In.readLocalRef(Node.OriginRef) || !Node.OriginRef.isValid())
        {
            return std::unexpected(makeWireError(ArtifactPath, "failed to read WireNode header", Section, RecordIndex, In.cursor()));
        }
        auto Fields = readSortedFields(In, Container, ArtifactPath, Section, RecordIndex, false);
        if (!Fields)
        {
            return std::unexpected(std::move(Fields.error()));
        }
        Node.Fields = std::move(*Fields);
        return Node;
    }

    void writeGenericArgRecord(RecordPayloadWriter& Out, const WireGenericArg& Root)
    {
        std::vector<const WireGenericArg*> Stack;
        Stack.push_back(&Root);
        while (!Stack.empty())
        {
            const WireGenericArg* Current = Stack.back();
            Stack.pop_back();
            switch (Current->Tag)
            {
            case WireGenericArg::Kind::SingleType:
                Out.writeFramedString("SingleType");
                Out.writeLocalRef(Current->TypeRef);
                break;
            case WireGenericArg::Kind::SingleValue:
                Out.writeFramedString("SingleValue");
                Out.writeLocalRef(Current->TypeRef);
                Out.writeLocalRef(Current->ValueRef);
                break;
            case WireGenericArg::Kind::ArgPack:
                Out.writeFramedString("ArgPack");
                Out.writeULEB32(static_cast<std::uint32_t>(Current->PackItems.size()));
                for (std::size_t I = Current->PackItems.size(); I > 0U; --I)
                {
                    Stack.push_back(&Current->PackItems[I - 1U]);
                }
                break;
            }
        }
    }

    std::expected<WireGenericArg, MetaError> readGenericArgRecord(RecordPayloadReader& In, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex)
    {
        struct PackFrame
        {
                WireGenericArg Pack;
                std::uint32_t Remaining = 0U;
        };

        std::vector<PackFrame> Stack;
        auto Commit = [&](WireGenericArg Done) -> std::optional<WireGenericArg>
        {
            while (!Stack.empty())
            {
                auto& Top = Stack.back();
                Top.Pack.PackItems.push_back(std::move(Done));
                --Top.Remaining;
                if (Top.Remaining > 0U)
                {
                    return std::nullopt;
                }
                Done = std::move(Top.Pack);
                Stack.pop_back();
            }
            return Done;
        };

        for (;;)
        {
            std::string Variant;
            if (!In.readFramedString(Variant))
            {
                return std::unexpected(makeWireError(ArtifactPath, "truncated GenericArgRecord variant tag", Section, RecordIndex, In.cursor()));
            }
            if (Variant == "SingleType")
            {
                WireGenericArg Arg;
                Arg.Tag = WireGenericArg::Kind::SingleType;
                if (!In.readLocalRef(Arg.TypeRef) || !Arg.TypeRef.isValid())
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid SingleType ref in GenericArgRecord", Section, RecordIndex, In.cursor()));
                }
                if (auto Res = Commit(std::move(Arg)))
                {
                    return std::move(*Res);
                }
            }
            else if (Variant == "SingleValue")
            {
                WireGenericArg Arg;
                Arg.Tag = WireGenericArg::Kind::SingleValue;
                if (!In.readLocalRef(Arg.TypeRef) || !Arg.TypeRef.isValid() || !In.readLocalRef(Arg.ValueRef) || !Arg.ValueRef.isValid())
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid SingleValue refs in GenericArgRecord", Section, RecordIndex, In.cursor()));
                }
                if (auto Res = Commit(std::move(Arg)))
                {
                    return std::move(*Res);
                }
            }
            else if (Variant == "ArgPack")
            {
                std::uint32_t Count = 0U;
                if (!In.readULEB32(Count) || static_cast<std::uint64_t>(Count) * 2ULL > In.remaining())
                {
                    return std::unexpected(makeWireError(ArtifactPath, "invalid ArgPack length in GenericArgRecord", Section, RecordIndex, In.cursor()));
                }
                WireGenericArg Pack;
                Pack.Tag = WireGenericArg::Kind::ArgPack;
                if (Count == 0U)
                {
                    if (auto Res = Commit(std::move(Pack)))
                    {
                        return std::move(*Res);
                    }
                    continue;
                }
                Pack.PackItems.reserve(std::min<std::uint32_t>(Count, 4096U));
                Stack.push_back({std::move(Pack), Count});
            }
            else
            {
                return std::unexpected(makeWireError(ArtifactPath, "unknown GenericArgRecord variant '" + Variant + "'", Section, RecordIndex, In.cursor()));
            }
        }
    }

    // ---- Stable Enum Tables ----

    std::string_view bootstrapModeName(sema::BootstrapMode Mode) noexcept
    {
        switch (Mode)
        {
        case sema::BootstrapMode::Normal:
            return "Normal";
        case sema::BootstrapMode::NoCore:
            return "NoCore";
        case sema::BootstrapMode::BuildingBuiltin:
            return "BuildingBuiltin";
        case sema::BootstrapMode::BuildingCore:
            return "BuildingCore";
        case sema::BootstrapMode::BuildingStdConcurrency:
            return "BuildingStdConcurrency";
        }
        return "Normal";
    }

    std::optional<sema::BootstrapMode> parseBootstrapMode(std::string_view Name) noexcept
    {
        if (Name == "Normal")
        {
            return sema::BootstrapMode::Normal;
        }
        if (Name == "NoCore")
        {
            return sema::BootstrapMode::NoCore;
        }
        if (Name == "BuildingBuiltin")
        {
            return sema::BootstrapMode::BuildingBuiltin;
        }
        if (Name == "BuildingCore")
        {
            return sema::BootstrapMode::BuildingCore;
        }
        if (Name == "BuildingStdConcurrency")
        {
            return sema::BootstrapMode::BuildingStdConcurrency;
        }
        return std::nullopt;
    }

    std::string_view artifactKindName(CompanionArtifactKind Kind) noexcept
    {
        switch (Kind)
        {
        case CompanionArtifactKind::ObjectFile:
            return "ObjectFile";
        case CompanionArtifactKind::StaticArchive:
            return "StaticArchive";
        case CompanionArtifactKind::DynamicLibrary:
            return "DynamicLibrary";
        case CompanionArtifactKind::DebugInfo:
            return "DebugInfo";
        case CompanionArtifactKind::LlvmIr:
            return "LlvmIr";
        case CompanionArtifactKind::HirText:
            return "HirText";
        }
        return "ObjectFile";
    }

    std::string_view nativeProviderKindWireName(target::NativeProviderKind Kind) noexcept
    {
        return Kind == target::NativeProviderKind::Dylib ? "Dylib" : "Static";
    }

    std::optional<target::NativeProviderKind> parseNativeProviderKindWire(std::string_view Name) noexcept
    {
        if (Name == "Static" || Name == "static")
        {
            return target::NativeProviderKind::Static;
        }
        if (Name == "Dylib" || Name == "dylib")
        {
            return target::NativeProviderKind::Dylib;
        }
        return std::nullopt;
    }

    std::string_view moduleDepKindName(sema::ModuleDepKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::ModuleDepKind::ConservativeCandidate:
            return "ConservativeCandidate";
        case sema::ModuleDepKind::ExplicitImport:
            return "ExplicitImport";
        case sema::ModuleDepKind::ImplicitBuiltin:
            return "ImplicitBuiltin";
        case sema::ModuleDepKind::ImplicitCore:
            return "ImplicitCore";
        case sema::ModuleDepKind::DisambiguationProbe:
            return "DisambiguationProbe";
        }
        return "ExplicitImport";
    }

    std::optional<sema::ModuleDepKind> parseModuleDepKind(std::string_view Name) noexcept
    {
        if (Name == "ConservativeCandidate")
        {
            return sema::ModuleDepKind::ConservativeCandidate;
        }
        if (Name == "ExplicitImport")
        {
            return sema::ModuleDepKind::ExplicitImport;
        }
        if (Name == "ImplicitBuiltin")
        {
            return sema::ModuleDepKind::ImplicitBuiltin;
        }
        if (Name == "ImplicitCore")
        {
            return sema::ModuleDepKind::ImplicitCore;
        }
        if (Name == "DisambiguationProbe")
        {
            return sema::ModuleDepKind::DisambiguationProbe;
        }
        return std::nullopt;
    }

    std::string_view scopeKindName(sema::ScopeKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::ScopeKind::Prelude:
            return "Prelude";
        case sema::ScopeKind::ModuleRoot:
            return "ModuleRoot";
        case sema::ScopeKind::TemplateParams:
            return "TemplateParams";
        case sema::ScopeKind::BaseClause:
            return "BaseClause";
        case sema::ScopeKind::NominalBody:
            return "NominalBody";
        case sema::ScopeKind::InterfaceBody:
            return "InterfaceBody";
        case sema::ScopeKind::ExtendBody:
            return "ExtendBody";
        case sema::ScopeKind::ComptimeDeclForIter:
            return "ComptimeDeclForIter";
        case sema::ScopeKind::FuncParams:
            return "FuncParams";
        case sema::ScopeKind::LambdaParams:
            return "LambdaParams";
        case sema::ScopeKind::HeaderInit:
            return "HeaderInit";
        case sema::ScopeKind::LexicalBlock:
            return "LexicalBlock";
        case sema::ScopeKind::InstanceAuxiliary:
            return "InstanceAuxiliary";
        }
        return "LexicalBlock";
    }

    std::optional<sema::ScopeKind> parseScopeKind(std::string_view Name) noexcept
    {
        if (Name == "Prelude")
        {
            return sema::ScopeKind::Prelude;
        }
        if (Name == "ModuleRoot")
        {
            return sema::ScopeKind::ModuleRoot;
        }
        if (Name == "TemplateParams")
        {
            return sema::ScopeKind::TemplateParams;
        }
        if (Name == "BaseClause")
        {
            return sema::ScopeKind::BaseClause;
        }
        if (Name == "NominalBody")
        {
            return sema::ScopeKind::NominalBody;
        }
        if (Name == "InterfaceBody")
        {
            return sema::ScopeKind::InterfaceBody;
        }
        if (Name == "ExtendBody")
        {
            return sema::ScopeKind::ExtendBody;
        }
        if (Name == "ComptimeDeclForIter")
        {
            return sema::ScopeKind::ComptimeDeclForIter;
        }
        if (Name == "FuncParams")
        {
            return sema::ScopeKind::FuncParams;
        }
        if (Name == "LambdaParams")
        {
            return sema::ScopeKind::LambdaParams;
        }
        if (Name == "HeaderInit")
        {
            return sema::ScopeKind::HeaderInit;
        }
        if (Name == "LexicalBlock")
        {
            return sema::ScopeKind::LexicalBlock;
        }
        if (Name == "InstanceAuxiliary")
        {
            return sema::ScopeKind::InstanceAuxiliary;
        }
        return std::nullopt;
    }

    std::string_view semDeclKindName(sema::SemDeclKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_SEMA_DECL_KIND(Name, Spelling, ...) \
    case sema::SemDeclKind::Name:               \
        return Spelling;
#include "ink/sema/session/sem_decl_kind.def"
#undef INK_SEMA_DECL_KIND
        }
        return "Function";
    }

    std::optional<sema::SemDeclKind> parseSemDeclKind(std::string_view Name) noexcept
    {
#define INK_SEMA_DECL_KIND(Kind, Spelling, ...) \
    if (Name == Spelling)                       \
    {                                           \
        return sema::SemDeclKind::Kind;         \
    }
#include "ink/sema/session/sem_decl_kind.def"
#undef INK_SEMA_DECL_KIND
        return std::nullopt;
    }

    std::string_view visibilityWireName(frontend::ast::VisibilityKind Kind) noexcept
    {
        switch (Kind)
        {
        case frontend::ast::VisibilityKind::Default:
            return "Default";
        case frontend::ast::VisibilityKind::Public:
            return "Public";
        case frontend::ast::VisibilityKind::Private:
            return "Private";
        }
        return "Default";
    }

    std::optional<frontend::ast::VisibilityKind> parseVisibilityWire(std::string_view Name) noexcept
    {
        if (Name == "Default")
        {
            return frontend::ast::VisibilityKind::Default;
        }
        if (Name == "Public")
        {
            return frontend::ast::VisibilityKind::Public;
        }
        if (Name == "Private")
        {
            return frontend::ast::VisibilityKind::Private;
        }
        return std::nullopt;
    }

    std::string_view semTypeKindName(hir::SemTypeKind Kind) noexcept
    {
        switch (Kind)
        {
        case hir::SemTypeKind::Void:
            return "Void";
        case hir::SemTypeKind::Bool:
            return "Bool";
        case hir::SemTypeKind::Char:
            return "Char";
        case hir::SemTypeKind::Int:
            return "Int";
        case hir::SemTypeKind::UInt:
            return "UInt";
        case hir::SemTypeKind::ISize:
            return "ISize";
        case hir::SemTypeKind::USize:
            return "USize";
        case hir::SemTypeKind::Float32:
            return "Float32";
        case hir::SemTypeKind::Float64:
            return "Float64";
        case hir::SemTypeKind::ComptimeInt:
            return "ComptimeInt";
        case hir::SemTypeKind::ComptimeFloat:
            return "ComptimeFloat";
        case hir::SemTypeKind::UntypedNullptr:
            return "UntypedNullptr";
        case hir::SemTypeKind::String:
            return "String";
        case hir::SemTypeKind::MetaType:
            return "MetaType";
        case hir::SemTypeKind::CodeFragment:
            return "CodeFragment";
        case hir::SemTypeKind::Pointer:
            return "Pointer";
        case hir::SemTypeKind::Reference:
            return "Reference";
        case hir::SemTypeKind::Slice:
            return "Slice";
        case hir::SemTypeKind::Array:
            return "Array";
        case hir::SemTypeKind::Tuple:
            return "Tuple";
        case hir::SemTypeKind::Function:
            return "Function";
        case hir::SemTypeKind::Nominal:
            return "Nominal";
        case hir::SemTypeKind::NominalInstance:
            return "NominalInstance";
        case hir::SemTypeKind::Closure:
            return "Closure";
        case hir::SemTypeKind::Error:
            return "Error";
        }
        return "Error";
    }

    std::optional<hir::SemTypeKind> parseSemTypeKind(std::string_view Name) noexcept
    {
        static constexpr std::pair<std::string_view, hir::SemTypeKind> Table[] = {
            {"Void", hir::SemTypeKind::Void},
            {"Bool", hir::SemTypeKind::Bool},
            {"Char", hir::SemTypeKind::Char},
            {"Int", hir::SemTypeKind::Int},
            {"UInt", hir::SemTypeKind::UInt},
            {"ISize", hir::SemTypeKind::ISize},
            {"USize", hir::SemTypeKind::USize},
            {"Float32", hir::SemTypeKind::Float32},
            {"Float64", hir::SemTypeKind::Float64},
            {"ComptimeInt", hir::SemTypeKind::ComptimeInt},
            {"ComptimeFloat", hir::SemTypeKind::ComptimeFloat},
            {"UntypedNullptr", hir::SemTypeKind::UntypedNullptr},
            {"String", hir::SemTypeKind::String},
            {"MetaType", hir::SemTypeKind::MetaType},
            {"CodeFragment", hir::SemTypeKind::CodeFragment},
            {"Pointer", hir::SemTypeKind::Pointer},
            {"Reference", hir::SemTypeKind::Reference},
            {"Slice", hir::SemTypeKind::Slice},
            {"Array", hir::SemTypeKind::Array},
            {"Tuple", hir::SemTypeKind::Tuple},
            {"Function", hir::SemTypeKind::Function},
            {"Nominal", hir::SemTypeKind::Nominal},
            {"NominalInstance", hir::SemTypeKind::NominalInstance},
            {"Closure", hir::SemTypeKind::Closure},
            {"Error", hir::SemTypeKind::Error},
        };
        for (const auto& Entry : Table)
        {
            if (Entry.first == Name)
            {
                return Entry.second;
            }
        }
        return std::nullopt;
    }

    std::vector<std::string_view> typeFlagsNames(hir::TypeFlags Flags)
    {
        static constexpr std::pair<std::string_view, hir::TypeFlags> Table[] = {
            {"HasInteriorMutability", hir::TypeFlags::HasInteriorMutability},
            {"HasTrivialDrop", hir::TypeFlags::HasTrivialDrop},
            {"IsClass", hir::TypeFlags::IsClass},
            {"IsComptimeOnly", hir::TypeFlags::IsComptimeOnly},
            {"IsFfiSafe", hir::TypeFlags::IsFfiSafe},
            {"IsInterface", hir::TypeFlags::IsInterface},
            {"IsNonMovable", hir::TypeFlags::IsNonMovable},
            {"IsOpaqueFfi", hir::TypeFlags::IsOpaqueFfi},
            {"IsPlainUnion", hir::TypeFlags::IsPlainUnion},
            {"IsUnmanaged", hir::TypeFlags::IsUnmanaged},
        };
        std::vector<std::string_view> Out;
        for (const auto& Entry : Table)
        {
            if (hir::hasTypeFlag(Flags, Entry.second))
            {
                Out.push_back(Entry.first);
            }
        }
        return Out;
    }

    std::optional<hir::TypeFlags> parseTypeFlagName(std::string_view Name) noexcept
    {
        if (Name == "HasInteriorMutability")
        {
            return hir::TypeFlags::HasInteriorMutability;
        }
        if (Name == "HasTrivialDrop")
        {
            return hir::TypeFlags::HasTrivialDrop;
        }
        if (Name == "IsClass")
        {
            return hir::TypeFlags::IsClass;
        }
        if (Name == "IsComptimeOnly")
        {
            return hir::TypeFlags::IsComptimeOnly;
        }
        if (Name == "IsFfiSafe")
        {
            return hir::TypeFlags::IsFfiSafe;
        }
        if (Name == "IsInterface")
        {
            return hir::TypeFlags::IsInterface;
        }
        if (Name == "IsNonMovable")
        {
            return hir::TypeFlags::IsNonMovable;
        }
        if (Name == "IsOpaqueFfi")
        {
            return hir::TypeFlags::IsOpaqueFfi;
        }
        if (Name == "IsPlainUnion")
        {
            return hir::TypeFlags::IsPlainUnion;
        }
        if (Name == "IsUnmanaged")
        {
            return hir::TypeFlags::IsUnmanaged;
        }
        return std::nullopt;
    }

    std::string_view abiKindWireName(hir::AbiKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_ABI(Name, Display, Key, Target) \
    case hir::AbiKind::Name:                \
        return #Name;
#include "ink/hir/abi.def"
#undef INK_ABI
        }
        return "Ink";
    }

    std::optional<hir::AbiKind> parseAbiKindWire(std::string_view Name) noexcept
    {
#define INK_ABI(Kind, Display, Key, Target) \
    if (Name == #Kind)                      \
    {                                       \
        return hir::AbiKind::Kind;          \
    }
#include "ink/hir/abi.def"
#undef INK_ABI
        return std::nullopt;
    }

    std::string_view funcTypeSpellingName(frontend::ast::FuncTypeSpelling Spelling) noexcept
    {
        return Spelling == frontend::ast::FuncTypeSpelling::FuncPtr ? "FuncPtr" : "Func";
    }

    std::optional<frontend::ast::FuncTypeSpelling> parseFuncTypeSpelling(std::string_view Name) noexcept
    {
        if (Name == "Func")
        {
            return frontend::ast::FuncTypeSpelling::Func;
        }
        if (Name == "FuncPtr")
        {
            return frontend::ast::FuncTypeSpelling::FuncPtr;
        }
        return std::nullopt;
    }

    std::string_view codeSlotKindWireName(frontend::ast::CodeSlotKind Kind) noexcept
    {
        const auto Index = static_cast<std::size_t>(Kind);
        return Index < frontend::ast::CodeSlotKindCount ? frontend::ast::CodeSlotKindNames[Index] : "Expr";
    }

    std::optional<frontend::ast::CodeSlotKind> parseCodeSlotKindWire(std::string_view Name) noexcept
    {
        for (std::size_t I = 0U; I < frontend::ast::CodeSlotKindCount; ++I)
        {
            if (frontend::ast::CodeSlotKindNames[I] == Name)
            {
                return static_cast<frontend::ast::CodeSlotKind>(I);
            }
        }
        return std::nullopt;
    }

    std::string_view synthLifecycleTagWireName(hir::SynthLifecycleTag Tag) noexcept
    {
        switch (Tag)
        {
        case hir::SynthLifecycleTag::None:
            return "None";
        case hir::SynthLifecycleTag::DefaultCtor:
            return "DefaultCtor";
        case hir::SynthLifecycleTag::MemberwiseCopyCtor:
            return "MemberwiseCopyCtor";
        case hir::SynthLifecycleTag::MemberwiseCopyAssign:
            return "MemberwiseCopyAssign";
        case hir::SynthLifecycleTag::MemberwiseMoveAssign:
            return "MemberwiseMoveAssign";
        case hir::SynthLifecycleTag::DropInPlace:
            return "DropInPlace";
        case hir::SynthLifecycleTag::DynamicGlobalInit:
            return "DynamicGlobalInit";
        }
        return "None";
    }

    std::optional<hir::SynthLifecycleTag> parseSynthLifecycleTagWire(std::string_view Name) noexcept
    {
        if (Name == "None")
        {
            return hir::SynthLifecycleTag::None;
        }
        if (Name == "DefaultCtor")
        {
            return hir::SynthLifecycleTag::DefaultCtor;
        }
        if (Name == "MemberwiseCopyCtor")
        {
            return hir::SynthLifecycleTag::MemberwiseCopyCtor;
        }
        if (Name == "MemberwiseCopyAssign")
        {
            return hir::SynthLifecycleTag::MemberwiseCopyAssign;
        }
        if (Name == "MemberwiseMoveAssign")
        {
            return hir::SynthLifecycleTag::MemberwiseMoveAssign;
        }
        if (Name == "DropInPlace")
        {
            return hir::SynthLifecycleTag::DropInPlace;
        }
        if (Name == "DynamicGlobalInit")
        {
            return hir::SynthLifecycleTag::DynamicGlobalInit;
        }
        return std::nullopt;
    }

    std::string_view inlineHintWireName(hir::InlineHintKind Hint) noexcept
    {
        switch (Hint)
        {
        case hir::InlineHintKind::None:
            return "None";
        case hir::InlineHintKind::Hint:
            return "Hint";
        case hir::InlineHintKind::Always:
            return "Always";
        case hir::InlineHintKind::Never:
            return "Never";
        }
        return "None";
    }

    std::optional<hir::InlineHintKind> parseInlineHintWire(std::string_view Name) noexcept
    {
        if (Name == "None")
        {
            return hir::InlineHintKind::None;
        }
        if (Name == "Hint")
        {
            return hir::InlineHintKind::Hint;
        }
        if (Name == "Always")
        {
            return hir::InlineHintKind::Always;
        }
        if (Name == "Never")
        {
            return hir::InlineHintKind::Never;
        }
        return std::nullopt;
    }

    std::string_view globalInitKindName(hir::GlobalInitKind Kind) noexcept
    {
        switch (Kind)
        {
        case hir::GlobalInitKind::StaticMaterialized:
            return "StaticMaterialized";
        case hir::GlobalInitKind::DynamicRuntime:
            return "DynamicRuntime";
        case hir::GlobalInitKind::ExternImport:
            return "ExternImport";
        }
        return "StaticMaterialized";
    }

    std::optional<hir::GlobalInitKind> parseGlobalInitKind(std::string_view Name) noexcept
    {
        if (Name == "StaticMaterialized")
        {
            return hir::GlobalInitKind::StaticMaterialized;
        }
        if (Name == "DynamicRuntime")
        {
            return hir::GlobalInitKind::DynamicRuntime;
        }
        if (Name == "ExternImport")
        {
            return hir::GlobalInitKind::ExternImport;
        }
        return std::nullopt;
    }

    std::string_view machineLinkageKindName(sema::MachineLinkageKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::MachineLinkageKind::LocalInternal:
            return "LocalInternal";
        case sema::MachineLinkageKind::ExternalStrong:
            return "ExternalStrong";
        case sema::MachineLinkageKind::ExternalDecl:
            return "ExternalDecl";
        case sema::MachineLinkageKind::LinkOnceOdr:
            return "LinkOnceOdr";
        case sema::MachineLinkageKind::AvailableExternally:
            return "AvailableExternally";
        }
        return "LocalInternal";
    }

    std::optional<sema::MachineLinkageKind> parseMachineLinkageKind(std::string_view Name) noexcept
    {
        if (Name == "LocalInternal")
        {
            return sema::MachineLinkageKind::LocalInternal;
        }
        if (Name == "ExternalStrong")
        {
            return sema::MachineLinkageKind::ExternalStrong;
        }
        if (Name == "ExternalDecl")
        {
            return sema::MachineLinkageKind::ExternalDecl;
        }
        if (Name == "LinkOnceOdr")
        {
            return sema::MachineLinkageKind::LinkOnceOdr;
        }
        if (Name == "AvailableExternally")
        {
            return sema::MachineLinkageKind::AvailableExternally;
        }
        return std::nullopt;
    }

    std::string_view builtinAttrKindName(sema::BuiltinAttrKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::BuiltinAttrKind::None:
            return "None";
        case sema::BuiltinAttrKind::Abi:
            return "Abi";
        case sema::BuiltinAttrKind::Repr:
            return "Repr";
        case sema::BuiltinAttrKind::Packed:
            return "Packed";
        case sema::BuiltinAttrKind::Align:
            return "Align";
        case sema::BuiltinAttrKind::Tag:
            return "Tag";
        case sema::BuiltinAttrKind::LinkImport:
            return "LinkImport";
        case sema::BuiltinAttrKind::LinkExport:
            return "LinkExport";
        case sema::BuiltinAttrKind::Virtual:
            return "Virtual";
        case sema::BuiltinAttrKind::Override:
            return "Override";
        case sema::BuiltinAttrKind::Final:
            return "Final";
        case sema::BuiltinAttrKind::Reflect:
            return "Reflect";
        case sema::BuiltinAttrKind::Inline:
            return "Inline";
        case sema::BuiltinAttrKind::Cold:
            return "Cold";
        case sema::BuiltinAttrKind::NoReturn:
            return "NoReturn";
        case sema::BuiltinAttrKind::Deprecated:
            return "Deprecated";
        case sema::BuiltinAttrKind::Allow:
            return "Allow";
        case sema::BuiltinAttrKind::Init:
            return "Init";
        case sema::BuiltinAttrKind::GlobalAllocator:
            return "GlobalAllocator";
        case sema::BuiltinAttrKind::NonCopyable:
            return "NonCopyable";
        case sema::BuiltinAttrKind::NonMovable:
            return "NonMovable";
        case sema::BuiltinAttrKind::Mutable:
            return "Mutable";
        case sema::BuiltinAttrKind::Test:
            return "Test";
        case sema::BuiltinAttrKind::Count:
            break;
        }
        return "None";
    }

    std::optional<sema::BuiltinAttrKind> parseBuiltinAttrKind(std::string_view Name) noexcept
    {
        for (std::uint8_t I = 0U; I < static_cast<std::uint8_t>(sema::BuiltinAttrKind::Count); ++I)
        {
            const auto Kind = static_cast<sema::BuiltinAttrKind>(I);
            if (builtinAttrKindName(Kind) == Name)
            {
                return Kind;
            }
        }
        return std::nullopt;
    }

    std::string_view attrRetentionKindName(sema::AttrRetentionKind Kind) noexcept
    {
        return Kind == sema::AttrRetentionKind::Runtime ? "Runtime" : "Comptime";
    }

    std::optional<sema::AttrRetentionKind> parseAttrRetentionKind(std::string_view Name) noexcept
    {
        if (Name == "Comptime")
        {
            return sema::AttrRetentionKind::Comptime;
        }
        if (Name == "Runtime")
        {
            return sema::AttrRetentionKind::Runtime;
        }
        return std::nullopt;
    }

    std::string_view decoratorRoleKindName(sema::DecoratorRoleKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::DecoratorRoleKind::StaticValidate:
            return "StaticValidate";
        case sema::DecoratorRoleKind::Member:
            return "Member";
        case sema::DecoratorRoleKind::Augment:
            return "Augment";
        case sema::DecoratorRoleKind::TopLevel:
            return "TopLevel";
        case sema::DecoratorRoleKind::Wrap:
            return "Wrap";
        }
        return "StaticValidate";
    }

    std::optional<sema::DecoratorRoleKind> parseDecoratorRoleKind(std::string_view Name) noexcept
    {
        if (Name == "StaticValidate")
        {
            return sema::DecoratorRoleKind::StaticValidate;
        }
        if (Name == "Member")
        {
            return sema::DecoratorRoleKind::Member;
        }
        if (Name == "Augment")
        {
            return sema::DecoratorRoleKind::Augment;
        }
        if (Name == "TopLevel")
        {
            return sema::DecoratorRoleKind::TopLevel;
        }
        if (Name == "Wrap")
        {
            return sema::DecoratorRoleKind::Wrap;
        }
        return std::nullopt;
    }

    std::string_view wellKnownItemKindName(sema::WellKnownItemKind Kind) noexcept
    {
        static constexpr std::string_view Names[] = {
            "SliceType",
            "SliceDataField",
            "SliceCountField",
            "MutSliceType",
            "MutSliceDataField",
            "MutSliceCountField",
            "StringType",
            "StringDataField",
            "StringTaggedLenField",
            "OptionalType",
            "CodeKindEnum",
            "AttrRetentionEnum",
            "MetaTargetEnum",
            "DecoratorRoleEnum",
            "DeclScopeEnum",
            "TypeKindEnum",
            "TypeInfoStruct",
            "TemplateParamInfoStruct",
            "FieldInfoStruct",
            "MethodInfoStruct",
            "ParamInfoStruct",
            "VariantInfoStruct",
            "DiscriminantValueStruct",
            "AttrInfoStruct",
            "DeclInfoStruct",
            "FuncInfoStruct",
            "TypeDeclInfoStruct",
            "FuncDeclInfoStruct",
            "FieldDeclInfoStruct",
            "ParamDeclInfoStruct",
            "VariantDeclInfoStruct",
            "VarDeclInfoStruct",
            "WrapFuncInfoStruct",
            "TypeAugmentStruct",
            "InterfaceAugmentStruct",
            "FuncWrapStruct",
            "RuntimeTypeInfoStruct",
            "RuntimeFieldInfoStruct",
            "RuntimeMethodInfoStruct",
            "RuntimeVariantInfoStruct",
            "RuntimeTagInfoStruct",
            "TypeInfoSpecialForm",
            "DeclShapeSpecialForm",
            "IsUnmanagedSpecialForm",
            "IsMovableSpecialForm",
            "IsCopyConstructibleSpecialForm",
            "IsCopyAssignableSpecialForm",
            "IsMoveAssignableSpecialForm",
            "HasEqSpecialForm",
            "HasLtSpecialForm",
            "HasLeSpecialForm",
            "HasGtSpecialForm",
            "HasGeSpecialForm",
            "PackLenSpecialForm",
            "TypeOfSpecialForm",
            "CompileErrorSpecialForm",
            "CompileWarningSpecialForm",
            "MoveSpecialForm",
            "AddrOfSpecialForm",
            "PtrAddrSpecialForm",
            "PtrDataSpecialForm",
            "CastSpecialForm",
            "DynCastSpecialForm",
            "CheckCastSpecialForm",
            "ConstCastSpecialForm",
            "PtrCastSpecialForm",
            "BitCastSpecialForm",
            "RuntimeTypeInfoSpecialForm",
            "RuntimeTypeOfSpecialForm",
            "RuntimeSizeOfSpecialForm",
            "RuntimeAlignOfSpecialForm",
            "ReadFileFunc",
            "ReadFileBytesFunc",
            "AllocBufferFunc",
            "FreeBufferFunc",
            "RangeType",
            "RangeInclusiveType",
            "RangeFromType",
            "RangeToType",
            "RangeToInclusiveType",
            "RangeFullType",
            "SwapFunc",
            "AllocArrayDefaultFunc",
            "AllocArrayCopyFunc",
            "FreeArrayFunc",
            "SliceFromRawParts",
            "MutSliceFromRawParts",
            "AttrInfoAsRecordIntrinsic",
            "IndexUncheckedIntrinsic",
            "CharFromU32Intrinsic",
            "SwapIntrinsic",
            "DefaultInitElementIntrinsic",
            "CopyInitElementIntrinsic",
            "FloatToStringIntrinsic",
            "RawAllocArrayIntrinsic",
            "RawFreeArrayIntrinsic",
            "PtrByteOffsetIntrinsic",
            "PtrAlignUpIntrinsic",
            "AtomicOpIntrinsic",
            "MutexNativeIntrinsic",
            "TaskType",
            "TaskCtor",
            "MutexGuardType",
            "GeneratorType",
            "GeneratorCtor",
            "AsyncGeneratorType",
            "AsyncGeneratorCtor",
            "AsyncGeneratorNext",
            "MemoryOrderEnum",
            "TakeBufferElementIntrinsic",
            "MutexType",
            "MutexLock",
            "MutexTryLock",
            "AtomicType",
            "AtomicCompareExchangeOrder",
            "AtomicCompareExchangeOrders",
        };
        static_assert(std::size(Names) == static_cast<std::size_t>(sema::WellKnownItemKind::Count));
        const auto Index = static_cast<std::size_t>(Kind);
        return Index < std::size(Names) ? Names[Index] : "";
    }

    std::optional<sema::WellKnownItemKind> parseWellKnownItemKind(std::string_view Name) noexcept
    {
        for (std::size_t I = 0U; I < static_cast<std::size_t>(sema::WellKnownItemKind::Count); ++I)
        {
            const auto Kind = static_cast<sema::WellKnownItemKind>(I);
            if (wellKnownItemKindName(Kind) == Name)
            {
                return Kind;
            }
        }
        return std::nullopt;
    }

    std::string_view expansionPointKindName(sema::ExpansionPointKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::ExpansionPointKind::Splice:
            return "Splice";
        case sema::ExpansionPointKind::DecoratorGen:
            return "DecoratorGen";
        case sema::ExpansionPointKind::PackExpansion:
            return "PackExpansion";
        case sema::ExpansionPointKind::ComptimeForIter:
            return "ComptimeForIter";
        }
        return "Splice";
    }

    std::optional<sema::ExpansionPointKind> parseExpansionPointKind(std::string_view Name) noexcept
    {
        if (Name == "Splice")
        {
            return sema::ExpansionPointKind::Splice;
        }
        if (Name == "DecoratorGen")
        {
            return sema::ExpansionPointKind::DecoratorGen;
        }
        if (Name == "PackExpansion")
        {
            return sema::ExpansionPointKind::PackExpansion;
        }
        if (Name == "ComptimeForIter")
        {
            return sema::ExpansionPointKind::ComptimeForIter;
        }
        return std::nullopt;
    }

    std::string_view specialFragmentKindName(sema::SpecialFragmentKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::SpecialFragmentKind::Normal:
            return "Normal";
        case sema::SpecialFragmentKind::WrapOriginal:
            return "WrapOriginal";
        case sema::SpecialFragmentKind::WrapOriginalCall:
            return "WrapOriginalCall";
        case sema::SpecialFragmentKind::WrapArgExpr:
            return "WrapArgExpr";
        }
        return "Normal";
    }

    std::optional<sema::SpecialFragmentKind> parseSpecialFragmentKind(std::string_view Name) noexcept
    {
        if (Name == "Normal")
        {
            return sema::SpecialFragmentKind::Normal;
        }
        if (Name == "WrapOriginal")
        {
            return sema::SpecialFragmentKind::WrapOriginal;
        }
        if (Name == "WrapOriginalCall")
        {
            return sema::SpecialFragmentKind::WrapOriginalCall;
        }
        if (Name == "WrapArgExpr")
        {
            return sema::SpecialFragmentKind::WrapArgExpr;
        }
        return std::nullopt;
    }

    std::string_view queryKindName(sema::QueryKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_SEMA_QUERY(Name, Shape, Label) \
    case sema::QueryKind::Name:            \
        return #Name;
#include "ink/sema/session/query_kind.def"
#undef INK_SEMA_QUERY
        }
        return "DeclSignature";
    }

    std::optional<sema::QueryKind> parseQueryKind(std::string_view Name) noexcept
    {
#define INK_SEMA_QUERY(Kind, Shape, Label) \
    if (Name == #Kind)                     \
    {                                      \
        return sema::QueryKind::Kind;      \
    }
#include "ink/sema/session/query_kind.def"
#undef INK_SEMA_QUERY
        return std::nullopt;
    }

    std::string_view lookupProbeKindName(sema::LookupProbeKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::LookupProbeKind::Name:
            return "Name";
        case sema::LookupProbeKind::Wildcard:
            return "Wildcard";
        case sema::LookupProbeKind::Directory:
            return "Directory";
        case sema::LookupProbeKind::ExportName:
            return "ExportName";
        }
        return "Name";
    }

    std::optional<sema::LookupProbeKind> parseLookupProbeKind(std::string_view Name) noexcept
    {
        if (Name == "Name")
        {
            return sema::LookupProbeKind::Name;
        }
        if (Name == "Wildcard")
        {
            return sema::LookupProbeKind::Wildcard;
        }
        if (Name == "Directory")
        {
            return sema::LookupProbeKind::Directory;
        }
        if (Name == "ExportName")
        {
            return sema::LookupProbeKind::ExportName;
        }
        return std::nullopt;
    }

    std::string_view protocolOpKindName(sema::ProtocolOpKind Kind) noexcept
    {
        switch (Kind)
        {
        case sema::ProtocolOpKind::CopyConstructible:
            return "CopyConstructible";
        case sema::ProtocolOpKind::CopyAssignable:
            return "CopyAssignable";
        case sema::ProtocolOpKind::HasEq:
            return "HasEq";
        case sema::ProtocolOpKind::HasLt:
            return "HasLt";
        case sema::ProtocolOpKind::HasLe:
            return "HasLe";
        case sema::ProtocolOpKind::HasGt:
            return "HasGt";
        case sema::ProtocolOpKind::HasGe:
            return "HasGe";
        case sema::ProtocolOpKind::MoveAssignable:
            return "MoveAssignable";
        case sema::ProtocolOpKind::Count:
            break;
        }
        return "CopyConstructible";
    }

    std::optional<sema::ProtocolOpKind> parseProtocolOpKind(std::string_view Name) noexcept
    {
        for (std::uint8_t I = 0U; I < static_cast<std::uint8_t>(sema::ProtocolOpKind::Count); ++I)
        {
            const auto Kind = static_cast<sema::ProtocolOpKind>(I);
            if (protocolOpKindName(Kind) == Name)
            {
                return Kind;
            }
        }
        return std::nullopt;
    }

    std::string_view lintOverrideLevelName(core::LintOverrideLevel Level) noexcept
    {
        switch (Level)
        {
        case core::LintOverrideLevel::Allow:
            return "Allow";
        case core::LintOverrideLevel::Warn:
            return "Warn";
        case core::LintOverrideLevel::Deny:
            return "Deny";
        }
        return "Warn";
    }

    std::optional<core::LintOverrideLevel> parseLintOverrideLevel(std::string_view Name) noexcept
    {
        if (Name == "Allow")
        {
            return core::LintOverrideLevel::Allow;
        }
        if (Name == "Warn")
        {
            return core::LintOverrideLevel::Warn;
        }
        if (Name == "Deny")
        {
            return core::LintOverrideLevel::Deny;
        }
        return std::nullopt;
    }

    std::string_view debugInfoLevelName(codegen::DebugInfoLevel Level) noexcept
    {
        switch (Level)
        {
        case codegen::DebugInfoLevel::None:
            return "None";
        case codegen::DebugInfoLevel::LineTablesOnly:
            return "LineTablesOnly";
        case codegen::DebugInfoLevel::Full:
            return "Full";
        }
        return "None";
    }

    std::optional<codegen::DebugInfoLevel> parseDebugInfoLevel(std::string_view Name) noexcept
    {
        if (Name == "None")
        {
            return codegen::DebugInfoLevel::None;
        }
        if (Name == "LineTablesOnly")
        {
            return codegen::DebugInfoLevel::LineTablesOnly;
        }
        if (Name == "Full")
        {
            return codegen::DebugInfoLevel::Full;
        }
        return std::nullopt;
    }

    std::string_view optLevelName(codegen::CodeGenOptLevel Level) noexcept
    {
        switch (Level)
        {
        case codegen::CodeGenOptLevel::O0:
            return "O0";
        case codegen::CodeGenOptLevel::O1:
            return "O1";
        case codegen::CodeGenOptLevel::O2:
            return "O2";
        case codegen::CodeGenOptLevel::O3:
            return "O3";
        case codegen::CodeGenOptLevel::Os:
            return "Os";
        case codegen::CodeGenOptLevel::Oz:
            return "Oz";
        }
        return "O0";
    }

    std::string_view relocModelName(codegen::RelocModelKind Kind, const target::TargetContext& Target) noexcept
    {
        switch (Kind)
        {
        case codegen::RelocModelKind::Static:
            return "static";
        case codegen::RelocModelKind::PIC:
            return "pic";
        case codegen::RelocModelKind::DynamicNoPIC:
            return "dynamic-no-pic";
        case codegen::RelocModelKind::ROPI:
            return "ropi";
        case codegen::RelocModelKind::RWPI:
            return "rwpi";
        case codegen::RelocModelKind::ROPI_RWPI:
            return "ropi-rwpi";
        case codegen::RelocModelKind::Default:
            return (Target.os() == target::TargetOS::MacOS || Target.arch() == target::TargetArch::X86_64 || Target.arch() == target::TargetArch::AArch64 || Target.arch() == target::TargetArch::RiscV64) ? "pic" : "static";
        }
        return "pic";
    }

    std::string_view codeModelName(codegen::CodeModelKind Kind) noexcept
    {
        switch (Kind)
        {
        case codegen::CodeModelKind::Default:
            return "default";
        case codegen::CodeModelKind::Small:
            return "small";
        case codegen::CodeModelKind::Kernel:
            return "kernel";
        case codegen::CodeModelKind::Medium:
            return "medium";
        case codegen::CodeModelKind::Large:
            return "large";
        }
        return "default";
    }

    std::string_view staticExitGroupName(core::ProgramStaticExitDesc::Group Group) noexcept
    {
        switch (Group)
        {
        case core::ProgramStaticExitDesc::Group::Allocator:
            return "Allocator";
        case core::ProgramStaticExitDesc::Group::Global:
            return "Global";
        case core::ProgramStaticExitDesc::Group::InstanceGlobal:
            return "InstanceGlobal";
        case core::ProgramStaticExitDesc::Group::StaticField:
            return "StaticField";
        }
        return "Global";
    }

    std::optional<core::ProgramStaticExitDesc::Group> parseStaticExitGroup(std::string_view Name) noexcept
    {
        if (Name == "Allocator")
        {
            return core::ProgramStaticExitDesc::Group::Allocator;
        }
        if (Name == "Global")
        {
            return core::ProgramStaticExitDesc::Group::Global;
        }
        if (Name == "InstanceGlobal")
        {
            return core::ProgramStaticExitDesc::Group::InstanceGlobal;
        }
        if (Name == "StaticField")
        {
            return core::ProgramStaticExitDesc::Group::StaticField;
        }
        return std::nullopt;
    }

    std::string_view fileReadKindName(sema::FileReadKind Kind) noexcept
    {
        return Kind == sema::FileReadKind::RawBytes ? "RawBytes" : "Utf8Text";
    }

    std::optional<sema::FileReadKind> parseFileReadKind(std::string_view Name) noexcept
    {
        if (Name == "Utf8Text")
        {
            return sema::FileReadKind::Utf8Text;
        }
        if (Name == "RawBytes")
        {
            return sema::FileReadKind::RawBytes;
        }
        return std::nullopt;
    }

    std::string_view loweredParamRoleName(hir::LoweredParamRole Role) noexcept
    {
        switch (Role)
        {
        case hir::LoweredParamRole::SretPointer:
            return "SretPointer";
        case hir::LoweredParamRole::ClosureEnvPtr:
            return "ClosureEnvPtr";
        case hir::LoweredParamRole::DirectScalarOrPtr:
            return "DirectScalarOrPtr";
        case hir::LoweredParamRole::InRegPadding:
            return "InRegPadding";
        case hir::LoweredParamRole::IndirectByValPtr:
            return "IndirectByValPtr";
        case hir::LoweredParamRole::IndirectCallerCopyPtr:
            return "IndirectCallerCopyPtr";
        case hir::LoweredParamRole::IndirectOwnedParamPtr:
            return "IndirectOwnedParamPtr";
        case hir::LoweredParamRole::IndirectTransferParamPtr:
            return "IndirectTransferParamPtr";
        case hir::LoweredParamRole::DirectAggregate:
            return "DirectAggregate";
        case hir::LoweredParamRole::DirectInRegHvaAggregate:
            return "DirectInRegHvaAggregate";
        case hir::LoweredParamRole::ExpandedStackAggregate:
            return "ExpandedStackAggregate";
        }
        return "DirectScalarOrPtr";
    }

    std::optional<hir::LoweredParamRole> parseLoweredParamRole(std::string_view Name) noexcept
    {
        static constexpr std::pair<std::string_view, hir::LoweredParamRole> Table[] = {
            {"SretPointer", hir::LoweredParamRole::SretPointer},
            {"ClosureEnvPtr", hir::LoweredParamRole::ClosureEnvPtr},
            {"DirectScalarOrPtr", hir::LoweredParamRole::DirectScalarOrPtr},
            {"InRegPadding", hir::LoweredParamRole::InRegPadding},
            {"IndirectByValPtr", hir::LoweredParamRole::IndirectByValPtr},
            {"IndirectCallerCopyPtr", hir::LoweredParamRole::IndirectCallerCopyPtr},
            {"IndirectOwnedParamPtr", hir::LoweredParamRole::IndirectOwnedParamPtr},
            {"IndirectTransferParamPtr", hir::LoweredParamRole::IndirectTransferParamPtr},
            {"DirectAggregate", hir::LoweredParamRole::DirectAggregate},
            {"DirectInRegHvaAggregate", hir::LoweredParamRole::DirectInRegHvaAggregate},
            {"ExpandedStackAggregate", hir::LoweredParamRole::ExpandedStackAggregate},
        };
        for (const auto& Entry : Table)
        {
            if (Entry.first == Name)
            {
                return Entry.second;
            }
        }
        return std::nullopt;
    }

    std::string_view loweredReturnRoleName(hir::LoweredReturnRole Role) noexcept
    {
        switch (Role)
        {
        case hir::LoweredReturnRole::Void:
            return "Void";
        case hir::LoweredReturnRole::DirectScalarOrPtr:
            return "DirectScalarOrPtr";
        case hir::LoweredReturnRole::DirectAggregate:
            return "DirectAggregate";
        case hir::LoweredReturnRole::IndirectSret:
            return "IndirectSret";
        }
        return "Void";
    }

    std::optional<hir::LoweredReturnRole> parseLoweredReturnRole(std::string_view Name) noexcept
    {
        if (Name == "Void")
        {
            return hir::LoweredReturnRole::Void;
        }
        if (Name == "DirectScalarOrPtr")
        {
            return hir::LoweredReturnRole::DirectScalarOrPtr;
        }
        if (Name == "DirectAggregate")
        {
            return hir::LoweredReturnRole::DirectAggregate;
        }
        if (Name == "IndirectSret")
        {
            return hir::LoweredReturnRole::IndirectSret;
        }
        return std::nullopt;
    }

    std::string_view physicalTypeKindName(hir::PhysicalType::Kind Form) noexcept
    {
        switch (Form)
        {
        case hir::PhysicalType::Kind::Void:
            return "Void";
        case hir::PhysicalType::Kind::Integer:
            return "Integer";
        case hir::PhysicalType::Kind::Float:
            return "Float";
        case hir::PhysicalType::Kind::Pointer:
            return "Pointer";
        case hir::PhysicalType::Kind::Vector:
            return "Vector";
        case hir::PhysicalType::Kind::Array:
            return "Array";
        case hir::PhysicalType::Kind::Aggregate:
            return "Aggregate";
        case hir::PhysicalType::Kind::Storage:
            return "Storage";
        }
        return "Void";
    }

    std::optional<hir::PhysicalType::Kind> parsePhysicalTypeKind(std::string_view Name) noexcept
    {
        if (Name == "Void")
        {
            return hir::PhysicalType::Kind::Void;
        }
        if (Name == "Integer")
        {
            return hir::PhysicalType::Kind::Integer;
        }
        if (Name == "Float")
        {
            return hir::PhysicalType::Kind::Float;
        }
        if (Name == "Pointer")
        {
            return hir::PhysicalType::Kind::Pointer;
        }
        if (Name == "Vector")
        {
            return hir::PhysicalType::Kind::Vector;
        }
        if (Name == "Array")
        {
            return hir::PhysicalType::Kind::Array;
        }
        if (Name == "Aggregate")
        {
            return hir::PhysicalType::Kind::Aggregate;
        }
        if (Name == "Storage")
        {
            return hir::PhysicalType::Kind::Storage;
        }
        return std::nullopt;
    }

    std::string_view diagnosticRelatedKindName(core::DiagnosticRelatedKind Kind) noexcept
    {
        switch (Kind)
        {
        case core::DiagnosticRelatedKind::Unknown:
            return "Unknown";
        case core::DiagnosticRelatedKind::UnmatchedOpeningDelimiter:
            return "UnmatchedOpeningDelimiter";
        case core::DiagnosticRelatedKind::UnclosedPreprocessorDirective:
            return "UnclosedPreprocessorDirective";
        case core::DiagnosticRelatedKind::PreviousDeclaration:
            return "PreviousDeclaration";
        case core::DiagnosticRelatedKind::ConflictCandidate:
            return "ConflictCandidate";
        case core::DiagnosticRelatedKind::FirstMovedHere:
            return "FirstMovedHere";
        case core::DiagnosticRelatedKind::DeferBoundHere:
            return "DeferBoundHere";
        case core::DiagnosticRelatedKind::InstantiationSite:
            return "InstantiationSite";
        case core::DiagnosticRelatedKind::ExpansionOrigin:
            return "ExpansionOrigin";
        case core::DiagnosticRelatedKind::AllocationSite:
            return "AllocationSite";
        case core::DiagnosticRelatedKind::BorrowedHere:
            return "BorrowedHere";
        case core::DiagnosticRelatedKind::CycleEdge:
            return "CycleEdge";
        case core::DiagnosticRelatedKind::InheritedFrom:
            return "InheritedFrom";
        }
        return "Unknown";
    }

    std::optional<core::DiagnosticRelatedKind> parseDiagnosticRelatedKind(std::string_view Name) noexcept
    {
        for (std::uint8_t I = 0U; I <= static_cast<std::uint8_t>(core::DiagnosticRelatedKind::InheritedFrom); ++I)
        {
            const auto Kind = static_cast<core::DiagnosticRelatedKind>(I);
            if (diagnosticRelatedKindName(Kind) == Name)
            {
                return Kind;
            }
        }
        return std::nullopt;
    }

    std::optional<core::DiagnosticArgumentName> parseDiagnosticArgumentName(std::string_view Name) noexcept
    {
#define INK_DIAGNOSTIC_ARGUMENT_NAME(Item)         \
    if (Name == #Item)                             \
    {                                              \
        return core::DiagnosticArgumentName::Item; \
    }
#include "ink/core/diagnostic/diagnostic_argument_name.def"
#undef INK_DIAGNOSTIC_ARGUMENT_NAME
        return std::nullopt;
    }

    // ---- Physical Contract Encoding ----

    std::vector<std::uint8_t> encodeFunctionPhysicalContractBytes(const hir::PhysicalFuncAbi& Abi, const hir::TypeTable& Types, const hir::LayoutTable& Layouts, const sema::TypeKeyEncoder* KeyEncoder)
    {
        std::vector<WireField> Fields;
        Fields.push_back({"CallingConv", WireAtom::makeEnum(std::string(abiKindWireName(Abi.CallingConv)))});
        Fields.push_back({"IsCVariadic", WireAtom::makeBool(Abi.IsCVariadic)});
        std::vector<WireAtom> ParamMappings;
        ParamMappings.reserve(Abi.ParamMappings.size());
        for (const auto& Map : Abi.ParamMappings)
        {
            ParamMappings.push_back(encodePhysicalArgMappingAtom(Map));
        }
        Fields.push_back({"ParamMappings", WireAtom::makeSequence(std::move(ParamMappings))});

        std::vector<WireAtom> Params;
        Params.reserve(Abi.Params.size());
        for (const auto& P : Abi.Params)
        {
            std::vector<WireField> PF;
            PF.push_back({"ExplicitAlign", WireAtom::makeUnsigned(P.ExplicitAlign)});
            PF.push_back({"InReg", WireAtom::makeBool(P.InReg)});
            PF.push_back({"Role", WireAtom::makeEnum(std::string(loweredParamRoleName(P.Role)))});
            PF.push_back({"SignExt", WireAtom::makeBool(P.SignExt)});
            PF.push_back({"StorageType", encodeStorageTypeForContract(P.StorageType, Types, Layouts, KeyEncoder)});
            PF.push_back({"Type", encodePhysicalTypeAtom(P.Type, Types, Layouts, KeyEncoder)});
            PF.push_back({"ZeroExt", WireAtom::makeBool(P.ZeroExt)});
            Params.push_back(WireAtom::makeRecord(std::move(PF)));
        }
        Fields.push_back({"Params", WireAtom::makeSequence(std::move(Params))});
        if (Abi.ReceiverMapping)
        {
            Fields.push_back({"ReceiverMapping", encodePhysicalArgMappingAtom(*Abi.ReceiverMapping)});
        }
        else
        {
            Fields.push_back({"ReceiverMapping", WireAtom::makeNull()});
        }
        {
            std::vector<WireField> RetAttrs;
            RetAttrs.push_back({"SignExt", WireAtom::makeBool(Abi.ReturnAttrs.SignExt)});
            RetAttrs.push_back({"ZeroExt", WireAtom::makeBool(Abi.ReturnAttrs.ZeroExt)});
            Fields.push_back({"ReturnAttrs", WireAtom::makeRecord(std::move(RetAttrs))});
        }
        Fields.push_back({"ReturnRole", WireAtom::makeEnum(std::string(loweredReturnRoleName(Abi.ReturnRole)))});
        Fields.push_back({"ReturnType", encodePhysicalTypeAtom(Abi.ReturnType, Types, Layouts, KeyEncoder)});
        Fields.push_back({"Win32ParamStackBytes", WireAtom::makeUnsigned(Abi.Win32ParamStackBytes)});

        RecordPayloadWriter Out;
        auto DummyStr = [](std::string_view)
        {
            return LocalRef::null();
        };
        auto DummyBlob = [](std::span<const std::uint8_t>)
        {
            return LocalRef::null();
        };
        writeSortedFields(Out, std::move(Fields), DummyStr, DummyBlob);
        return Out.takeBytes();
    }

    std::vector<std::uint8_t> encodeDataPhysicalContractBytes(std::span<const std::uint8_t> TypeKey, const hir::TypeLayout* Layout, bool IsReadonly)
    {
        std::vector<WireField> StorageFields;
        if (Layout != nullptr)
        {
            StorageFields.push_back({"Layout", encodeLayoutForContract(*Layout, nullptr)});
        }
        else
        {
            StorageFields.push_back({"Layout", WireAtom::makeNull()});
        }
        StorageFields.push_back({"TypeKey", WireAtom::makeRawContractBytes(std::vector<std::uint8_t>(TypeKey.begin(), TypeKey.end()))});

        std::vector<WireField> Fields;
        Fields.push_back({"IsReadonly", WireAtom::makeBool(IsReadonly)});
        Fields.push_back({"StorageType", WireAtom::makeRecord(std::move(StorageFields))});

        RecordPayloadWriter Out;
        auto DummyStr = [](std::string_view)
        {
            return LocalRef::null();
        };
        auto DummyBlob = [](std::span<const std::uint8_t>)
        {
            return LocalRef::null();
        };
        writeSortedFields(Out, std::move(Fields), DummyStr, DummyBlob);
        return Out.takeBytes();
    }

    std::expected<void, MetaError> validatePhysicalContractBytes(std::span<const std::uint8_t> Bytes, bool IsFunction, std::string_view ArtifactPath)
    {
        // Accept canonical v3 TargetHelperTable::encodeHelperPhysicalContract records for compiler-support helpers.
        if (IsFunction && !Bytes.empty() && Bytes[0] == 0x03U)
        {
            RecordPayloadReader HelperIn(Bytes);
            std::uint8_t Ver = 0U;
            std::string Arch;
            std::string Os;
            std::string Order;
            std::uint8_t PtrWidth = 0U;
            std::string AbiEnv;
            std::string ProviderLib;
            std::string Category;
            std::string AbiKey;
            std::uint8_t IsData = 0U;
            std::string ResultScalar;
            std::uint64_t ParamCount = 0ULL;
            bool HelperOk = HelperIn.readU8(Ver) && Ver == 0x03U && HelperIn.readFramedString(Arch) && !Arch.empty() && HelperIn.readFramedString(Os) && !Os.empty() && HelperIn.readFramedString(Order) && !Order.empty() && HelperIn.readU8(PtrWidth) && (PtrWidth == 32U || PtrWidth == 64U) && HelperIn.readFramedString(AbiEnv) && HelperIn.readFramedString(ProviderLib) && !ProviderLib.empty() && HelperIn.readFramedString(Category) && !Category.empty() && HelperIn.readFramedString(AbiKey) && !AbiKey.empty() && HelperIn.readU8(IsData) && IsData <= 1U && HelperIn.readFramedString(ResultScalar) && !ResultScalar.empty() && HelperIn.readULEB128(ParamCount) && ParamCount <= 64ULL;
            for (std::uint64_t I = 0ULL; HelperOk && I < ParamCount; ++I)
            {
                std::string ParamScalar;
                HelperOk = HelperIn.readFramedString(ParamScalar) && !ParamScalar.empty();
            }
            if (HelperOk && HelperIn.atEnd())
            {
                return {};
            }
        }
        // Create an empty dummy reader solely for signature compatibility; physical contracts never contain section LocalRefs.
        RecordPayloadReader In(Bytes);
        std::uint32_t Count = 0U;
        if (!In.readULEB32(Count))
        {
            return std::unexpected(makeWireError(ArtifactPath, "truncated physical contract field table", MetaSectionKind::Symbols, 0U, In.cursor()));
        }
        // Lightweight structural check without requiring a live container reader.
        std::vector<std::string> FieldNames;
        InkMetaContainerWriter DummyWriter;
        auto DummySealed = DummyWriter.seal(0ULL, 0ULL);
        if (!DummySealed)
        {
            return std::unexpected(std::move(DummySealed.error()));
        }
        auto DummyReader = InkMetaContainerReader::openMemory(*DummySealed, 0ULL);
        if (!DummyReader)
        {
            return std::unexpected(std::move(DummyReader.error()));
        }
        RecordPayloadReader FullReader(Bytes);
        auto Fields = readSortedFields(FullReader, **DummyReader, ArtifactPath, MetaSectionKind::Symbols, 0U, true);
        if (!Fields || !FullReader.atEnd())
        {
            return std::unexpected(Fields ? makeWireError(ArtifactPath, "trailing bytes in PhysicalContract", MetaSectionKind::Symbols, 0U, FullReader.cursor()) : std::move(Fields.error()));
        }
        if (IsFunction)
        {
            const auto* Conv = findField(*Fields, "CallingConv");
            const auto* RetRole = findField(*Fields, "ReturnRole");
            const auto* Params = findField(*Fields, "Params");
            if (Conv == nullptr || Conv->Value.Tag != AtomTag::Enum || !parseAbiKindWire(Conv->Value.EnumOrStringVal) || RetRole == nullptr || RetRole->Value.Tag != AtomTag::Enum || !parseLoweredReturnRole(RetRole->Value.EnumOrStringVal) || Params == nullptr || Params->Value.Tag != AtomTag::Sequence)
            {
                return std::unexpected(makeWireError(ArtifactPath, "malformed function PhysicalContract fields", MetaSectionKind::Symbols, 0U));
            }
        }
        else
        {
            const auto* Readonly = findField(*Fields, "IsReadonly");
            const auto* Storage = findField(*Fields, "StorageType");
            if (Readonly == nullptr || Readonly->Value.Tag != AtomTag::Bool || Storage == nullptr || (Storage->Value.Tag != AtomTag::Record && Storage->Value.Tag != AtomTag::Null))
            {
                return std::unexpected(makeWireError(ArtifactPath, "malformed data PhysicalContract fields", MetaSectionKind::Symbols, 0U));
            }
        }
        return {};
    }

    // ---- HIR Eval Body Encoding & Decoding ----

    namespace
    {
        WireAtom encodePartialMoveStep(const hir::PartialMoveStep& Step)
        {
            std::vector<WireField> Fields;
            Fields.push_back({"ConstArrayIndex", WireAtom::makeUnsigned(Step.ConstArrayIndex)});
            Fields.push_back({"DynamicIndexSlot", Step.DynamicIndexSlot.valid() ? WireAtom::makeUnsigned(Step.DynamicIndexSlot.Index) : WireAtom::makeNull()});
            Fields.push_back({"FieldOrTupleOrdinal", WireAtom::makeUnsigned(Step.FieldOrTupleOrdinal)});
            Fields.push_back({"Kind", WireAtom::makeEnum(std::string(partialMoveStepKindName(Step.Kind)))});
            return WireAtom::makeRecord(std::move(Fields));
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

        WireAtom encodeAssignUpdate(const hir::AssignmentUpdate& Update, const HirEncodeCallbacks& Cb)
        {
            std::vector<WireField> Fields;
            std::vector<WireAtom> Elems;
            Elems.reserve(Update.Elements.size());
            for (const auto& Child : Update.Elements)
            {
                Elems.push_back(encodeAssignUpdate(Child, Cb));
            }
            Fields.push_back({"Elements", WireAtom::makeSequence(std::move(Elems))});
            Fields.push_back({"Kind", WireAtom::makeEnum(std::string(assignUpdateKindWireName(Update.Kind)))});
            Fields.push_back({"Method", encodeMethodRef(Update.Method, Cb)});
            return WireAtom::makeRecord(std::move(Fields));
        }

        std::expected<hir::AssignmentUpdate, MetaError> decodeAssignUpdate(const WireAtom& Atom, hir::HirArena& Arena, const HirDecodeCallbacks& Cb)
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
            std::vector<hir::AssignmentUpdate> Children;
            Children.reserve(ElemsF->Value.SequenceVal.size());
            for (const auto& ChildAtom : ElemsF->Value.SequenceVal)
            {
                auto Child = decodeAssignUpdate(ChildAtom, Arena, Cb);
                if (!Child)
                {
                    return std::unexpected(std::move(Child.error()));
                }
                Children.push_back(*Child);
            }
            hir::AssignmentUpdate Out;
            Out.Kind = *Kind;
            Out.Method = *Method;
            Out.Elements = Arena.copySlice<hir::AssignmentUpdate>(Children);
            return Out;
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
                                Fields.push_back({"IntrinsicSubOp", WireAtom::makeUnsigned(Intr->SubOp)});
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
                        Target.SubOp = static_cast<std::uint16_t>(SubOpF->Value.UnsignedVal);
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
                if (!Mode || !SrcCat || !Target || !Val || !Temps)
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

        // Verify CleanupScope parent chain has no cycles (3-state DFS).
        std::vector<std::uint8_t> VisitState(ScopeCount, 0U);
        for (std::uint32_t S = 0U; S < ScopeCount; ++S)
        {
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
        return Builder.finishDeserializedFunction(static_cast<const hir::HirBlockStmt*>(Stmts[RootBlockOrd]));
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
            // Assign canonical expression indices via deterministic post-order traversal using dummy callbacks.
            std::unordered_map<const void*, std::uint32_t> ExprOrder;
            HirEncodeCallbacks DummyCb;
            DummyCb.InternString = [](std::string_view)
            {
                return LocalRef{MetaSectionKind::Names, 0U};
            };
            DummyCb.InternBlob = [](std::span<const std::uint8_t>)
            {
                return LocalRef{MetaSectionKind::Names, 0U};
            };
            DummyCb.InternHirOrigin = [](core::SourceId, core::SourceRange, hir::HirOriginId)
            {
                return LocalRef{MetaSectionKind::Origins, 0U};
            };
            DummyCb.EncodeEntity = [&](hir::DefId Def)
            {
                WireEntityRef E;
                E.DepPackageOrdinal = 1U;
                E.StableDeclKey = KeyEncoder.encodeStableDeclKey(Def);
                return E;
            };
            DummyCb.EncodeType = [](hir::TypeId T)
            {
                return LocalRef{MetaSectionKind::Types, T.Index};
            };
            DummyCb.EncodeInstance = [](const hir::MonomorphKey*)
            {
                return LocalRef{MetaSectionKind::Types, 0U};
            };
            DummyCb.EncodeConstVal = [](hir::ConstValId C)
            {
                return LocalRef{MetaSectionKind::Values, C.Index};
            };
            DummyCb.EncodeQuoteTemplate = [](std::uint32_t Q)
            {
                return LocalRef{MetaSectionKind::Fragments, Q};
            };
            DummyCb.ModulePathOf = [&](std::uint32_t ModIdx)
            {
                const auto* Mod = Session.getModule(sema::ModuleId{ModIdx});
                return Mod ? std::string(Mod->canonicalPath()) : std::string{};
            };
            HirBodyEncoder CanonEnc(DummyCb, true);
            if (Body.RootBlock != nullptr)
            {
                (void)CanonEnc.encodeStmt(Body.RootBlock);
            }
            ExprOrder = CanonEnc.PtrToOrdinal;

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
                    Out.writeULEB32(C.Value.Slot.Index);
                }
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
                W.writeU8(static_cast<std::uint8_t>(V.ptrValue().Origin));
                W.writeULEB128(V.SliceLen);
                break;
            case sema::ComptimeValueKind::Pointer:
            case sema::ComptimeValueKind::FuncValue:
                W.writeU8(static_cast<std::uint8_t>(V.ptrValue().Origin));
                W.writeBool(V.ptrValue().isNull());
                if (V.ptrValue().TargetSymbolDef.valid())
                {
                    W.writeFramedBytes(KeyEncoder.encodeDeclPath(V.ptrValue().TargetSymbolDef, V.ptrValue().TargetInstance));
                }
                break;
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
        StrippedCb.EncodeQuoteTemplate = [](std::uint32_t Q)
        {
            return LocalRef{MetaSectionKind::Fragments, Q};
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
        Out.writeULEB32(static_cast<std::uint32_t>(BodyEnc.Nodes.size()));
        for (const auto& Node : BodyEnc.Nodes)
        {
            writeWireNode(Out, Node, StrippedCb.InternString, StrippedCb.InternBlob);
        }
        return Out.takeBytes();
    }
} // namespace ink::inkmeta::wire
