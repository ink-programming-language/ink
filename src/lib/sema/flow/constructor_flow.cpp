#include "ink/sema/flow/flow_analyzer.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"

namespace ink::sema
{
    bool FlowAnalyzer::verifyNoDelegationCycle(std::span<const hir::DefId> Declarations)
    {
        // Each constructor (including instantiated generic constructors) has at
        // most one outgoing delegation edge. Memoize complete paths and keep a
        // separate index for the active path only.
        std::vector<InstantiatedDeclKey> Roots;
        Roots.reserve(Declarations.size());
        for (const auto Def : Declarations)
        {
            const auto* Header = Session.findLoadedDeclHeader(Def);
            if (Header && Header->Kind == SemDeclKind::Constructor)
            {
                Roots.push_back(InstantiatedDeclKey{Def, nullptr});
            }
        }
        for (const auto& Key : Session.allCtorDelegationKeys())
        {
            const auto* Header = Session.findLoadedDeclHeader(Key.Def);
            if (Header && Header->Kind == SemDeclKind::Constructor)
            {
                Roots.push_back(Key);
            }
        }

        const std::uint32_t MaxGenericDepth = Session.context().limits().TemplateMaxInstantiationDepth;
        std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> Complete;
        bool Ok = true;
        for (const auto& RootKey : Roots)
        {
            const auto* Header = Session.findLoadedDeclHeader(RootKey.Def);
            if (!Header || Header->Kind != SemDeclKind::Constructor)
            {
                continue;
            }
            InstantiatedDeclKey Current = RootKey;
            std::vector<InstantiatedDeclKey> Path;
            std::unordered_map<InstantiatedDeclKey, std::size_t, InstantiatedDeclKeyHash> Active;
            std::uint32_t GenericDelegationSteps = 0U;
            while (!Complete.contains(Current))
            {
                const auto [It, Fresh] = Active.emplace(Current, Path.size());
                if (!Fresh)
                {
                    std::string Cycle;
                    for (std::size_t I = It->second; I <= Path.size(); ++I)
                    {
                        const auto& Key = I == Path.size() ? Current : Path[I];
                        const auto* Fn = Session.findFunctionDetail(Key.Def, Key.Instance);
                        Cycle += Cycle.empty() ? "__construct__(" : " -> __construct__(";
                        if (Fn)
                        {
                            const auto Params = Fn->Signature.CanonicalSig.Params;
                            for (std::size_t P = 0; P < Params.size(); ++P)
                            {
                                if (P != 0)
                                {
                                    Cycle += ", ";
                                }
                                Cycle += formatTypeName(Session, Params[P].Type);
                            }
                        }
                        Cycle += ")";
                    }
                    const auto* Owner = Session.findLoadedDeclHeader(Header->OwnerDef);
                    const auto* Last = Session.findLoadedDeclHeader(Path.back().Def);
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorDelegationCycle>(Last->Origin.Source, Last->Origin.Span, core::NamePool::instance().text(Owner->Name), Cycle);
                    Ok = false;
                    break;
                }
                if (Current.Instance != nullptr)
                {
                    ++GenericDelegationSteps;
                    if (GenericDelegationSteps > MaxGenericDepth)
                    {
                        const auto* CurHdr = Session.findLoadedDeclHeader(Current.Def);
                        const core::SourceId ErrSrc = CurHdr ? CurHdr->Origin.Source : Header->Origin.Source;
                        const core::SourceRange ErrSpan = CurHdr ? CurHdr->Origin.Span : Header->Origin.Span;
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateInstantiationDepthExceeded>(ErrSrc, ErrSpan, static_cast<std::uint64_t>(MaxGenericDepth));
                        Ok = false;
                        break;
                    }
                }
                Path.push_back(Current);
                const auto* Target = Session.findCtorDelegationTarget(Current);
                if (!Target || !*Target)
                {
                    break;
                }
                Current = **Target;
            }
            Complete.insert(Path.begin(), Path.end());
        }
        return Ok;
    }

    bool FlowAnalyzer::isConstructorSelf(const hir::HirExpr* Expr) const
    {
        INK_RETURN_IF(!ConstructorSelf.valid() || !Expr, false);
        const auto* Deref = hir::dynCast<hir::HirDerefExpr>(Expr);
        INK_RETURN_IF(!Deref, false);
        const hir::HirExpr* Ptr = Deref->PtrExpr;
        if (const auto* Cast = hir::dynCast<hir::HirCastExpr>(Ptr); Cast && Cast->CastKind == hir::HirCastKind::ClassPtrOrRefUpcast)
        {
            Ptr = Cast->Operand;
        }
        const auto* Slot = hir::dynCast<hir::HirSlotRefExpr>(Ptr);
        return Slot && Slot->Slot == ConstructorSelf;
    }

    void FlowAnalyzer::verifyConstructorExit(const FlowState& State, core::SourceRange Span)
    {
        INK_RETURN_IF(State.IsDiverged || !ConstructorSelf.valid());
        const auto* Fields = Session.layoutTable().findNominalInfo(ConstructedType);
        for (std::size_t I = 0; I < State.ConstructorFields.size(); ++I)
        {
            if (State.ConstructorFields[I] != SlotState::Initialized)
            {
                const auto Name = core::NamePool::instance().text(Fields->Fields[I].Name);
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorMissingFieldInit>(Body->header().Source, Span, Name, formatTypeName(Session, ConstructedType));
                HadError = true;
            }
        }
    }

    bool FlowAnalyzer::analyzeFieldInit(const hir::HirAssignStmt& Assign, FlowState& State, bool EmitDiags)
    {
        INK_RETURN_IF(!Assign.Target, false);
        // Follow writable projections only. A conditional need not designate
        // one fixed path for either arm to write a field of the receiver.
        const auto ReceiverField = [&, &Analyzer = *this](this auto&& Find, const hir::HirExpr* Part) -> const hir::HirFieldAccessExpr*
        {
            if (const auto* Member = hir::dynCast<hir::HirFieldAccessExpr>(Part))
            {
                return Analyzer.isConstructorSelf(Member->Base) ? Member : Find(Member->Base);
            }
            if (const auto* Tuple = hir::dynCast<hir::HirTupleElementExpr>(Part))
            {
                return Find(Tuple->Base);
            }
            if (const auto* Index = hir::dynCast<hir::HirArrayOrSliceIndexExpr>(Part); Index && Analyzer.Session.typeTable().get(Index->Base->type()).Kind == hir::SemTypeKind::Array)
            {
                return Find(Index->Base);
            }
            if (const auto* Choice = hir::dynCast<hir::HirConditionalExpr>(Part))
            {
                const auto* Then = Find(Choice->ThenExpr);
                return Then ? Then : Find(Choice->ElseExpr);
            }
            if (const auto* Block = hir::dynCast<hir::HirStmtExpr>(Part); Block && Block->ResultExpr)
            {
                return Find(Block->ResultExpr);
            }
            return nullptr;
        };
        const auto* Field = ReceiverField(Assign.Target);
        INK_RETURN_IF(Field && !DeferBoundaries.empty(), false);
        if (!Field)
        {
            // Only a direct field write can initialize self. A resolved address
            // still names the same inline field, but never initializes it.
            INK_RETURN_IF(!EmitDiags, false);
            const auto Path = resolveFixedPlace(Assign.Target);
            INK_RETURN_IF(!Path || Path->Slot != ConstructorSelf || Path->Components.empty(), false);
            const auto Index = Path->Components.front();
            const auto* Info = Session.layoutTable().findNominalInfo(ConstructedType);
            INK_RETURN_IF(Index < Info->DirectFieldStartIndex || Index >= Info->Fields.size(), false);
            const auto Name = core::NamePool::instance().text(Info->Fields[Index].Name);
            if (!DeferBoundaries.empty())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorStage1SelfEscape>(Assign.source(), Assign.Target->span());
            }
            else if (!Assign.isCompoundAssign() && Path->Components.size() == 1U && State.ConstructorFields[Index] != SlotState::Uninitialized)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorFieldDuplicateInit>(Assign.source(), Assign.Target->span(), Name);
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorSliceFieldPartialInit>(Assign.source(), Assign.Target->span(), Name);
            }
            HadError = true;
            return false;
        }
        // The right hand side still sees the old state. In particular x = x
        // cannot initialize an uninitialized field by reading its own storage.
        analyzeExpr(Assign.Value, State, EmitDiags);
        INK_RETURN_IF(State.IsDiverged, true);
        const auto Index = Field->FieldIndex;
        const auto* OwnerInfo = Session.layoutTable().findNominalInfo(ConstructedType);
        auto& Status = State.ConstructorFields[Index];
        const bool Partial = Field != Assign.Target || Assign.isCompoundAssign();
        if (EmitDiags)
        {
            ReachedAssigns.insert(&Assign);
            const auto Name = core::NamePool::instance().text(OwnerInfo->Fields[Index].Name);
            if (Index < OwnerInfo->DirectFieldStartIndex)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorStage1SelfEscape>(Assign.source(), Assign.Target->span());
                HadError = true;
            }
            else if (Partial)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorSliceFieldPartialInit>(Assign.source(), Assign.Target->span(), Name);
                HadError = true;
            }
            else if (Status != SlotState::Uninitialized)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorFieldDuplicateInit>(Assign.source(), Assign.Target->span(), Name);
                HadError = true;
            }
            planAssignment(Assign, hir::AssignmentMode::FirstOrRebuildInit);
        }
        if (!Partial)
        {
            Status = SlotState::Initialized;
        }
        return true;
    }
} // namespace ink::sema
