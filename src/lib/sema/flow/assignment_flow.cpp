#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

#include <deque>
#include <vector>

namespace ink::sema
{
    namespace
    {
        using hir::AssignmentUpdate;
        using hir::AssignmentUpdateKind;
        using hir::SemTypeKind;

        // Keep each sibling list stable until patchAssignStmt has recursively
        // copied the selected operations into the arena.
        struct UpdateTree
        {
                const SemaSession& Session;
                std::deque<std::vector<AssignmentUpdate>> Children;

                AssignmentUpdate build(hir::TypeId Type, bool Move)
                {
                    const auto& Value = Session.typeTable().get(Type);
                    const auto* Info = Session.layoutTable().findNominalInfo(Type);
                    if (Info)
                    {
                        INK_RETURN_IF(Move && Info->MoveAssign.valid(), (AssignmentUpdate{AssignmentUpdateKind::MoveAssign, Info->MoveAssign}));
                        INK_RETURN_IF(Info->CopyAssign.valid(), (AssignmentUpdate{AssignmentUpdateKind::CopyAssign, Info->CopyAssign}));
                    }
                    const auto* Layout = Session.layoutTable().findLayout(Type);
                    const bool Record = (Value.Kind == SemTypeKind::Nominal || Value.Kind == SemTypeKind::NominalInstance) && Info && !Info->EnumTagType.valid() && !Info->IsUnion && (!Layout || !Layout->IsUnion);
                    if (Value.Kind == SemTypeKind::Array || Value.Kind == SemTypeKind::Tuple || Record)
                    {
                        auto& Items = Children.emplace_back();
                        if (Value.Kind == SemTypeKind::Array)
                        {
                            Items.push_back(build(Value.ElementType, Move));
                        }
                        else if (Value.Kind == SemTypeKind::Tuple)
                        {
                            for (const auto Element : Value.TupleElements)
                            {
                                Items.push_back(build(Element, Move));
                            }
                        }
                        else
                        {
                            if (Info->DirectBaseType.valid())
                            {
                                Items.push_back(build(Info->DirectBaseType, Move));
                            }
                            for (const auto& Field : Info->Fields.subspan(Info->DirectFieldStartIndex))
                            {
                                Items.push_back(build(Field.FieldType, Move));
                            }
                        }
                        return {AssignmentUpdateKind::Elementwise, {}, Items};
                    }
                    if (!hir::hasTypeFlag(Value.Flags, hir::TypeFlags::HasTrivialDrop))
                    {
                        return {Move ? AssignmentUpdateKind::BuiltinMove : AssignmentUpdateKind::BuiltinCopy};
                    }
                    return {AssignmentUpdateKind::TrivialBitwiseStore};
                }
        };
    } // namespace

    void FlowAnalyzer::planAssignment(const hir::HirAssignStmt& Assign, hir::AssignmentMode Mode, hir::DropFlagId TargetFlag, bool NeedsOwnedSlot)
    {
        const auto Type = Assign.Target->type();
        const auto& Value = Session.typeTable().get(Type);
        const auto* Info = Session.layoutTable().findNominalInfo(Type);
        const bool Move = Assign.isCompoundAssign() || Assign.Value->category() == hir::PlaceCategory::Rvalue;
        const bool HasInit = Mode != hir::AssignmentMode::Update;
        const bool HasUpdate = Mode != hir::AssignmentMode::FirstOrRebuildInit;
        const bool NeedsProtocol = Info || Value.Kind == SemTypeKind::Array || Value.Kind == SemTypeKind::Tuple || Value.Kind == SemTypeKind::Function || Value.Kind == SemTypeKind::Closure;
        const auto Require = [&](ProtocolOpKind Op)
        {
            INK_RETURN_IF(!NeedsProtocol, true);
            INK_CHECK(QueryProtocol);
            const auto Result = QueryProtocol(Op, Type, Assign.source(), Assign.span());
            INK_RETURN_IF(Result && *Result, true);
            HadError = true;
            INK_RETURN_IF(!Result, false);
            const auto Name = formatTypeName(Session, Type);
            if (Op == ProtocolOpKind::CopyConstructible)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNotCopyConstructible>(Assign.source(), Assign.span(), Name);
            }
            else if (Op == ProtocolOpKind::CopyAssignable)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNotCopyAssignable>(Assign.source(), Assign.span(), Name);
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNotMoveAssignable>(Assign.source(), Assign.span(), Name, "no accessible move assignment or copy fallback");
            }
            return false;
        };

        hir::AssignmentPlan Plan;
        Plan.TargetDropFlag = TargetFlag;
        if (HasInit)
        {
            const bool Copy = !Move && (NeedsProtocol || !hir::hasTypeFlag(Value.Flags, hir::TypeFlags::HasTrivialDrop));
            INK_RETURN_IF(Copy && !Require(ProtocolOpKind::CopyConstructible));
            Plan.Init = Copy ? hir::AssignmentInitKind::Copy : hir::AssignmentInitKind::Direct;
            if (Copy && Info)
            {
                Plan.CopyCtorMethod = Info->CopyCtor;
            }
        }
        UpdateTree Tree{Session};
        if (HasUpdate)
        {
            INK_RETURN_IF(!Require(Move ? ProtocolOpKind::MoveAssignable : ProtocolOpKind::CopyAssignable));
            Plan.Update = Tree.build(Type, Move);
            if (Assign.Target->isUnalignedPacked() && Plan.Update.Kind == AssignmentUpdateKind::TrivialBitwiseStore)
            {
                Plan.Update.Kind = AssignmentUpdateKind::UnalignedPackedScalarOp;
            }
        }

        // Assignment protocols borrow their source object. The complete
        // right-hand value remains alive until statement cleanup, including
        // when a move assignment falls back to a copy assignment.
        const auto Kind = Plan.Update.Kind;
        const bool BorrowsSource = Kind == AssignmentUpdateKind::MoveAssign || Kind == AssignmentUpdateKind::CopyAssign || Kind == AssignmentUpdateKind::Elementwise;
        std::vector<hir::StmtTemporaryCleanup> Temps;
        // A new plain union starts zeroed. An initializer may still read the
        // old object, including through an alias or a conditional expression.
        const auto* Layout = HasUpdate && Info ? Session.layoutTable().findLayout(Type) : nullptr;
        const bool ReplacesUnion = (Info && Info->IsUnion) || (Layout && Layout->IsUnion);
        if (Move && !Assign.BorrowsOwnedSubobject && (NeedsOwnedSlot || BorrowsSource || ReplacesUnion))
        {
            Plan.OwnedSourceSlot = Body->allocateAssignmentTemporary(Assign);
            if (!hir::hasTypeFlag(Value.Flags, hir::TypeFlags::HasTrivialDrop))
            {
                const auto Flag = HasInit ? Body->allocateDropFlagForSlot(Plan.OwnedSourceSlot) : hir::DropFlagId{};
                Temps.push_back({Plan.OwnedSourceSlot, Flag});
            }
        }
        Temps.insert(Temps.end(), Assign.StmtTemporaries.begin(), Assign.StmtTemporaries.end());
        Body->patchAssignStmt(&Assign, Mode, Plan, Temps);
    }
} // namespace ink::sema
