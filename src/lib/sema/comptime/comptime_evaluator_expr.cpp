#include "ink/sema/comptime/comptime_evaluator.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/unicode.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/scalar_ops.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <bit>
#include "ink/core/support/float_text.h"
#include <cmath>
#include <limits>
#include <string>
#include <utility>

namespace ink::sema
{
    namespace
    {
        template <core::DiagnosticKind Kind, typename... Args>
        core::Diagnostic makeDiag(core::SourceId Source, core::SourceRange Span, Args&&... Arguments)
        {
            return core::makeDiagnosticBuilder<Kind>(Span, std::forward<Args>(Arguments)...).source(Source).build();
        }

        template <typename T>
        ExpansionResult<T> failDiag(core::Diagnostic Diag)
        {
            return std::unexpected(std::variant<core::Diagnostic, PendingExpansionWait>{std::move(Diag)});
        }

        template <typename T>
        ExpansionResult<T> propagateError(std::variant<core::Diagnostic, PendingExpansionWait> Err)
        {
            return std::unexpected(std::move(Err));
        }

        std::string declNameText(const SemaSession& Session, hir::DefId Def)
        {
            if (const auto* Hdr = Session.findLoadedDeclHeader(Def); Hdr && Hdr->Name != core::NAME_None)
            {
                return std::string(core::NamePool::instance().text(Hdr->Name));
            }
            return "<symbol>";
        }

        ConstPtrVal toConstPtr(const ComptimeValue& Val)
        {
            switch (Val.Kind)
            {
            case ComptimeValueKind::NullPtr:
                return ConstPtrVal::makeNull(true);
            case ComptimeValueKind::Pointer:
            case ComptimeValueKind::FuncValue:
                return Val.PtrPayload;
            case ComptimeValueKind::StaticGlobalAddr:
                {
                    const auto Addr = Val.globalAddrValue();
                    ConstPtrVal Out;
                    Out.Origin = PtrOriginKind::StaticGlobal;
                    Out.TargetSymbolDef = Addr.GlobalDef;
                    Out.TargetInstance = Addr.HostInstance;
                    Out.Position.ByteOffset = Addr.ByteOffset;
                    Out.IsReadonly = true;
                    return Out;
                }
            case ComptimeValueKind::FuncSym:
                {
                    const auto Sym = Val.funcSymValue();
                    ConstPtrVal Out;
                    Out.Origin = PtrOriginKind::FunctionSym;
                    Out.TargetSymbolDef = Sym.FuncDef;
                    Out.TargetInstance = Sym.InstanceKey;
                    Out.IsReadonly = true;
                    return Out;
                }
            case ComptimeValueKind::ClosureEntry:
                {
                    ConstPtrVal Out;
                    Out.Origin = PtrOriginKind::FunctionSym;
                    Out.ClosureEntry = Val.closureEntryValue();
                    Out.IsReadonly = true;
                    return Out;
                }
            default:
                return ConstPtrVal::makeNull(true);
            }
        }
    } // namespace

    std::expected<std::optional<bool>, core::Diagnostic> ComptimeEvaluator::comparePointers(hir::HirBinaryOpKind Op, const ConstPtrVal& Left, const ConstPtrVal& Right, core::SourceId Source, core::SourceRange Span) const
    {
        const bool IsEqOp = Op == hir::HirBinaryOpKind::Eq || Op == hir::HirBinaryOpKind::Ne;
        const auto ApplyEq = [Op](bool Equal) -> std::optional<bool>
        {
            return Op == hir::HirBinaryOpKind::Eq ? Equal : !Equal;
        };

        if (Left.isNull() || Right.isNull())
        {
            if (IsEqOp)
            {
                return ApplyEq(Left.isNull() && Right.isNull());
            }
            if (Left.isNull() && Right.isNull())
            {
                return Op == hir::HirBinaryOpKind::Le || Op == hir::HirBinaryOpKind::Ge;
            }
            return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeInvalidPtrCompare>(Source, Span, "cannot order null pointer against non-null pointer"));
        }

        // Readonly copies of comptime consts have no compile-time pointer identity against any non-null pointer.
        if (Left.Origin == PtrOriginKind::ComptimeReadonlyCopy || Right.Origin == PtrOriginKind::ComptimeReadonlyCopy)
        {
            return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeInvalidPtrCompare>(Source, Span, "readonly copy has no stable compile-time address identity"));
        }

        // StaticGlobal / FunctionSym comparison.
        if (Left.Origin == PtrOriginKind::FunctionSym && Right.Origin == PtrOriginKind::FunctionSym)
        {
            if (!IsEqOp)
            {
                return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeInvalidPtrCompare>(Source, Span, "ordering comparison on function pointers is forbidden"));
            }
            if (Left.ClosureEntry || Right.ClosureEntry)
            {
                return ApplyEq(Left.ClosureEntry == Right.ClosureEntry && !Left.TargetSymbolDef.valid() && !Right.TargetSymbolDef.valid());
            }
            if (!canCompareExternalSymbols(Session, Left.TargetSymbolDef, Right.TargetSymbolDef, Source, Span))
            {
                return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeInvalidPtrCompare>(Source, Span, "external link symbols may alias at link time"));
            }
            return ApplyEq(Left.TargetSymbolDef == Right.TargetSymbolDef && Left.TargetInstance == Right.TargetInstance);
        }

        if (Left.Origin == PtrOriginKind::StaticGlobal && Right.Origin == PtrOriginKind::StaticGlobal)
        {
            if (!canCompareExternalSymbols(Session, Left.TargetSymbolDef, Right.TargetSymbolDef, Source, Span))
            {
                return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeInvalidPtrCompare>(Source, Span, "external or comptime-const static addresses cannot be compared at compile time"));
            }
            const bool SameSymbol = Left.TargetSymbolDef == Right.TargetSymbolDef && Left.TargetInstance == Right.TargetInstance;
            if (!SameSymbol)
            {
                if (!IsEqOp)
                {
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeInvalidPtrCompare>(Source, Span, "cannot order pointers to distinct static objects"));
                }
                return ApplyEq(false);
            }
            const auto LOff = Left.Position.ByteOffset;
            const auto ROff = Right.Position.ByteOffset;
            switch (Op)
            {
            case hir::HirBinaryOpKind::Eq:
                return LOff == ROff;
            case hir::HirBinaryOpKind::Ne:
                return LOff != ROff;
            case hir::HirBinaryOpKind::Lt:
                return LOff < ROff;
            case hir::HirBinaryOpKind::Le:
                return LOff <= ROff;
            case hir::HirBinaryOpKind::Gt:
                return LOff > ROff;
            case hir::HirBinaryOpKind::Ge:
                return LOff >= ROff;
            default:
                return std::nullopt;
            }
        }

        // Same allocation / readonly sequence / readonly bytes / attr slot.
        const bool SameBacking = Left.Origin == Right.Origin && Left.AllocOrBlobId == Right.AllocOrBlobId;
        if (!SameBacking)
        {
            if (!IsEqOp)
            {
                return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeInvalidPtrCompare>(Source, Span, "cannot order pointers from distinct allocations"));
            }
            // Different non-static allocations are provably distinct; static-vs-non-static are also distinct.
            return ApplyEq(false);
        }

        const auto& L = Left.Position;
        const auto& R = Right.Position;
        const auto Depth = L.domainDepth();
        if (L.UsesLogicalSlot != R.UsesLogicalSlot || Depth != R.domainDepth() || L.ByteDomainType != R.ByteDomainType || (Depth && L.SlotIndex != R.SlotIndex) || L.LogicalArrayLength != R.LogicalArrayLength || !std::equal(L.SubobjectPath.begin(), L.SubobjectPath.begin() + Depth, R.SubobjectPath.begin()))
        {
            if (IsEqOp)
            {
                return ApplyEq(false);
            }
            return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeInvalidPtrCompare>(Source, Span, "cannot order pointers from distinct addressing ranges"));
        }
        const auto LKey = L.offsetInDomain();
        const auto RKey = R.offsetInDomain();
        switch (Op)
        {
        case hir::HirBinaryOpKind::Eq:
            return LKey == RKey;
        case hir::HirBinaryOpKind::Ne:
            return LKey != RKey;
        case hir::HirBinaryOpKind::Lt:
            return LKey < RKey;
        case hir::HirBinaryOpKind::Le:
            return LKey <= RKey;
        case hir::HirBinaryOpKind::Gt:
            return LKey > RKey;
        case hir::HirBinaryOpKind::Ge:
            return LKey >= RKey;
        default:
            return std::nullopt;
        }
    }

    std::expected<bool, core::Diagnostic> ComptimeEvaluator::compareValuesEqual(const ComptimeValue& Left, const ComptimeValue& Right, core::SourceId Source, core::SourceRange Span) const
    {
        if (Left.Kind == ComptimeValueKind::Bool && Right.Kind == ComptimeValueKind::Bool)
        {
            return Left.boolValue() == Right.boolValue();
        }
        if (Left.Kind == ComptimeValueKind::Char && Right.Kind == ComptimeValueKind::Char)
        {
            return Left.charValue() == Right.charValue();
        }
        if ((Left.Kind == ComptimeValueKind::SignedInt || Left.Kind == ComptimeValueKind::UnsignedInt) && Left.Kind == Right.Kind)
        {
            return Left.intValue() == Right.intValue();
        }
        if ((Left.Kind == ComptimeValueKind::Float32 && Right.Kind == ComptimeValueKind::Float32) || (Left.Kind == ComptimeValueKind::Float64 && Right.Kind == ComptimeValueKind::Float64))
        {
            const auto BoolTy = Session.typeTable().builtinBool();
            const auto Eq = applyFloatBinaryOp(hir::HirBinaryOpKind::Eq, BoolTy, BoolTy, Left, Right);
            return Eq.has_value() && Eq->boolValue();
        }
        if (Left.Kind == ComptimeValueKind::String && Right.Kind == ComptimeValueKind::String)
        {
            std::string LStr;
            std::string RStr;
            if (auto Err = materializeStringBytes(Left, LStr, Source, Span))
            {
                return std::unexpected(*Err);
            }
            if (auto Err = materializeStringBytes(Right, RStr, Source, Span))
            {
                return std::unexpected(*Err);
            }
            return LStr == RStr;
        }
        if (Left.Kind == ComptimeValueKind::MetaType && Right.Kind == ComptimeValueKind::MetaType)
        {
            return Left.metaTypeValue() == Right.metaTypeValue();
        }
        if (Left.Kind == ComptimeValueKind::NullPtr || Left.Kind == ComptimeValueKind::Pointer || Left.Kind == ComptimeValueKind::StaticGlobalAddr || Left.Kind == ComptimeValueKind::FuncSym || Left.Kind == ComptimeValueKind::ClosureEntry || Right.Kind == ComptimeValueKind::NullPtr || Right.Kind == ComptimeValueKind::Pointer)
        {
            auto Res = comparePointers(hir::HirBinaryOpKind::Eq, toConstPtr(Left), toConstPtr(Right), Source, Span);
            if (!Res)
            {
                return std::unexpected(Res.error());
            }
            return Res->value_or(false);
        }
        if (Left.Kind == ComptimeValueKind::Aggregate && Right.Kind == ComptimeValueKind::Aggregate)
        {
            const auto& Ty = Session.typeTable().get(Left.Type);
            const std::uint64_t Count = Ty.Kind == hir::SemTypeKind::Array ? Ty.ArrayCount : static_cast<std::uint64_t>(Left.Elements.size());
            for (std::uint64_t I = 0U; I < Count; ++I)
            {
                const auto* LE = Left.projectedElement(I);
                const auto* RE = Right.projectedElement(I);
                if (!LE || !RE)
                {
                    return false;
                }
                auto Eq = compareValuesEqual(*LE, *RE, Source, Span);
                if (!Eq)
                {
                    return Eq;
                }
                if (!*Eq)
                {
                    return false;
                }
            }
            return true;
        }
        return false;
    }

    std::expected<ConstPtrVal, core::Diagnostic> ComptimeEvaluator::evalPlace(std::size_t FrameIdx, const hir::HirExpr* Expr, bool AllowUninitUnionLeaf)
    {
        if (!Expr)
        {
            return std::unexpected(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>({}, {}, "ComptimeEvaluator::evalPlace", "null place expression"));
        }
        const auto Src = Expr->source();
        const auto Spn = Expr->span();

        switch (Expr->kind())
        {
        case hir::HirExprKind::SlotRef:
            {
                const auto& Ref = *hir::cast<hir::HirSlotRefExpr>(Expr);
                const auto* Body = CallStack[FrameIdx].Function;
                const auto& SlotMeta = Body->LocalSlots[Ref.Slot.Index];
                if (SlotMeta.Kind == hir::LocalSlotKind::SretTarget)
                {
                    if (!CallStack[FrameIdx].SretDestination)
                    {
                        return std::unexpected(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Src, Spn, "evalPlace", "missing SretDestination"));
                    }
                    return *CallStack[FrameIdx].SretDestination;
                }
                auto AllocId = CallStack[FrameIdx].LocalSlotAllocIds[Ref.Slot.Index];
                if (AllocId == ComptimeValue::InvalidIndex)
                {
                    if (SlotMeta.Kind == hir::LocalSlotKind::OuterComptimeVar)
                    {
                        if (const auto It = PersistentComptimeVarAllocIds.find(SlotMeta.OuterComptimeVarKey); It != PersistentComptimeVarAllocIds.end())
                        {
                            AllocId = It->second;
                            CallStack[FrameIdx].LocalSlotAllocIds[Ref.Slot.Index] = AllocId;
                        }
                    }
                    if (AllocId == ComptimeValue::InvalidIndex)
                    {
                        AllocId = Ledger.allocateLocalSlot(SlotMeta.Type, false, Src, Spn);
                        CallStack[FrameIdx].LocalSlotAllocIds[Ref.Slot.Index] = AllocId;
                        CallStack[FrameIdx].OwnsLocalAllocation[Ref.Slot.Index] = true;
                    }
                }
                return Ledger.makeRootPtr(AllocId, !SlotMeta.IsMutable && !SlotMeta.IsReferenceBinding);
            }

        case hir::HirExprKind::GlobalRef:
            {
                const auto& Global = *hir::cast<hir::HirGlobalRefExpr>(Expr);
                const auto* Hdr = Session.findLoadedDeclHeader(Global.GlobalDef);
                ConstPtrVal Ptr;
                Ptr.Origin = (Hdr && Hdr->IsComptime) ? PtrOriginKind::ComptimeReadonlyCopy : PtrOriginKind::StaticGlobal;
                Ptr.TargetSymbolDef = Global.GlobalDef;
                Ptr.TargetInstance = Global.HostInstance;
                Ptr.IsReadonly = Global.category() != hir::PlaceCategory::MutablePlace;
                if (Ptr.Origin == PtrOriginKind::ComptimeReadonlyCopy)
                {
                    const InstantiatedDeclKey CopyKey{Global.GlobalDef, Global.HostInstance};
                    if (const auto It = ComptimeReadonlyCopySlots.find(CopyKey); It != ComptimeReadonlyCopySlots.end())
                    {
                        Ptr.AllocOrBlobId = It->second;
                    }
                    else
                    {
                        auto ValId = Session.findComptimeConstVal(Global.GlobalDef, Global.HostInstance);
                        if (!ValId && Hooks.DemandComptimeConst)
                        {
                            ValId = Hooks.DemandComptimeConst(Global.GlobalDef, Global.HostInstance, Src, Spn);
                        }
                        if (!ValId)
                        {
                            return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Src, Spn));
                        }
                        const ComptimeValue& CopyVal = Session.constValPool().get(*ValId);
                        ComptimeReadonlySlot Slot;
                        Slot.ElementType = CopyVal.Type;
                        Slot.Elements.push_back(CopyVal);
                        Slot.LogicalLength = 1U;
                        const std::uint32_t SlotId = Session.constValPool().internReadonlySlot(std::move(Slot));
                        ComptimeReadonlyCopySlots.emplace(CopyKey, SlotId);
                        Ptr.AllocOrBlobId = SlotId;
                    }
                }
                return Ptr;
            }

        case hir::HirExprKind::FieldAccess:
            {
                const auto& Field = *hir::cast<hir::HirFieldAccessExpr>(Expr);
                auto Base = evalPlace(FrameIdx, Field.Base, false);
                if (!Base)
                {
                    return Base;
                }
                // Check #[mutable] field through const value at compile time (INK-S0915).
                const auto* Info = Session.layoutTable().findNominalInfo(Field.Base->type());
                if (Info && Field.FieldIndex < Info->Fields.size() && Info->Fields[Field.FieldIndex].IsMutableAttr && Base->IsReadonly && Field.category() == hir::PlaceCategory::MutablePlace)
                {
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeReadonlyMutation>(Src, Spn));
                }
                return Ledger.projectField(*Base, Field.Base->type(), Field.FieldIndex, Field.type(), Field.category() == hir::PlaceCategory::ConstPlace, AllowUninitUnionLeaf, Src, Spn);
            }

        case hir::HirExprKind::TupleElement:
            {
                const auto& Tuple = *hir::cast<hir::HirTupleElementExpr>(Expr);
                auto Base = evalPlace(FrameIdx, Tuple.Base, false);
                if (!Base)
                {
                    return Base;
                }
                return Ledger.projectTupleElement(*Base, Tuple.Base->type(), Tuple.ElementIndex, Tuple.type(), Tuple.category() == hir::PlaceCategory::ConstPlace, Src, Spn);
            }

        case hir::HirExprKind::ArrayOrSliceIndex:
            {
                const auto& Sub = *hir::cast<hir::HirArrayOrSliceIndexExpr>(Expr);
                const auto& BaseInfo = Session.typeTable().get(Sub.Base->type());
                const bool IsSlice = BaseInfo.Kind == hir::SemTypeKind::Slice;
                ConstPtrVal BasePtr;
                std::uint64_t BoundLen = 0U;
                if (IsSlice)
                {
                    auto SliceVal = evalValueInFrame(FrameIdx, Sub.Base);
                    if (!SliceVal)
                    {
                        if (auto* Diag = std::get_if<core::Diagnostic>(&SliceVal.error()))
                        {
                            return std::unexpected(*Diag);
                        }
                        return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "pending slice"));
                    }
                    if (SliceVal->Kind == ComptimeValueKind::SliceView)
                    {
                        BasePtr = SliceVal->PtrPayload;
                        BoundLen = SliceVal->SliceLen;
                    }
                    else if (SliceVal->Kind == ComptimeValueKind::StaticGlobalSlice)
                    {
                        const auto S = SliceVal->globalSliceValue();
                        BasePtr.Origin = PtrOriginKind::StaticGlobal;
                        BasePtr.TargetSymbolDef = S.GlobalDef;
                        BasePtr.TargetInstance = S.HostInstance;
                        BasePtr.Position.SlotIndex = S.Offset;
                        BasePtr.Position.ByteOffset = S.Offset * Ledger.byteSizeOfType(BaseInfo.ElementType).value_or(0U);
                        BasePtr.IsReadonly = BaseInfo.IsConstQual;
                        BoundLen = S.Length;
                    }
                }
                else
                {
                    auto Place = evalPlace(FrameIdx, Sub.Base, false);
                    if (!Place)
                    {
                        return Place;
                    }
                    BasePtr = std::move(*Place);
                    BoundLen = BaseInfo.ArrayCount;
                }
                auto IndexVal = evalValueInFrame(FrameIdx, Sub.IndexExpr);
                if (!IndexVal)
                {
                    if (auto* Diag = std::get_if<core::Diagnostic>(&IndexVal.error()))
                    {
                        return std::unexpected(*Diag);
                    }
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "pending index"));
                }
                const auto Idx = IndexVal->intValue().tryGetUInt64();
                if (!Idx || *Idx >= BoundLen)
                {
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeIndexOutOfBounds>(Src, Spn, Idx ? std::to_string(*Idx) : "<overflow>", BoundLen));
                }
                if (IsSlice && BasePtr.Origin == PtrOriginKind::StaticGlobal)
                {
                    const std::uint64_t ElemStride = Ledger.byteSizeOfType(BaseInfo.ElementType).value_or(0U);
                    const std::uint64_t AbsIdx = BasePtr.Position.SlotIndex + *Idx;
                    BasePtr.Position.SlotIndex = 0U;
                    BasePtr.Position.SubobjectPath.push_back(AbsIdx);
                    BasePtr.Position.ByteOffset = AbsIdx * ElemStride;
                    BasePtr.IsReadonly = BasePtr.IsReadonly || Sub.category() == hir::PlaceCategory::ConstPlace;
                    return BasePtr;
                }
                return Ledger.projectIndex(BasePtr, Sub.Base->type(), *Idx, BoundLen, IsSlice, Sub.category() == hir::PlaceCategory::ConstPlace, Src, Spn);
            }

        case hir::HirExprKind::Deref:
            {
                const auto& Deref = *hir::cast<hir::HirDerefExpr>(Expr);
                auto PtrVal = evalValueInFrame(FrameIdx, Deref.PtrExpr);
                if (!PtrVal)
                {
                    if (auto* Diag = std::get_if<core::Diagnostic>(&PtrVal.error()))
                    {
                        return std::unexpected(*Diag);
                    }
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "pending pointer"));
                }
                ConstPtrVal Ptr = toConstPtr(*PtrVal);
                if (Ptr.isNull() || Ptr.Position.IsRawOffset)
                {
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Src, Spn));
                }
                if (const auto Err = Ledger.validateBorrowChain(Ptr, Src, Spn))
                {
                    return std::unexpected(*Err);
                }
                return Ptr;
            }

        case hir::HirExprKind::Conditional:
            {
                const auto& Cond = *hir::cast<hir::HirConditionalExpr>(Expr);
                auto C = evalValueInFrame(FrameIdx, Cond.Cond);
                if (!C)
                {
                    if (auto* Diag = std::get_if<core::Diagnostic>(&C.error()))
                    {
                        return std::unexpected(*Diag);
                    }
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "pending cond"));
                }
                auto Selected = evalPlace(FrameIdx, C->boolValue() ? Cond.ThenExpr : Cond.ElseExpr, AllowUninitUnionLeaf);
                if (Selected && Cond.category() == hir::PlaceCategory::ConstPlace)
                {
                    Selected->IsReadonly = true;
                }
                return Selected;
            }

        case hir::HirExprKind::StmtExpr:
            {
                const auto& StmtE = *hir::cast<hir::HirStmtExpr>(Expr);
                std::optional<ConstPtrVal> OutPlace;
                auto EvalTail = [&]() -> std::optional<std::variant<core::Diagnostic, PendingExpansionWait>>
                {
                    auto Res = evalPlace(FrameIdx, StmtE.ResultExpr, AllowUninitUnionLeaf);
                    if (!Res)
                    {
                        return std::variant<core::Diagnostic, PendingExpansionWait>{std::move(Res.error())};
                    }
                    OutPlace = std::move(*Res);
                    return std::nullopt;
                };
                auto Sig = executeBlock(FrameIdx, StmtE.Block, EvalTail);
                if (!Sig)
                {
                    if (auto* Diag = std::get_if<core::Diagnostic>(&Sig.error()))
                    {
                        return std::unexpected(*Diag);
                    }
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "pending stmt expr"));
                }
                if (!OutPlace)
                {
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Src, Spn, "evalPlace", "missing StmtExpr place"));
                }
                return std::move(*OutPlace);
            }

        case hir::HirExprKind::ConstVal:
            {
                const auto& ConstE = *hir::cast<hir::HirConstValExpr>(Expr);
                const auto& Val = Session.constValPool().get(ConstE.Value);
                const auto AllocId = Ledger.allocateLocalSlot(ConstE.type(), true, Src, Spn);
                auto* Blk = Ledger.findMutableBlock(AllocId);
                Blk->IsReadonly = false;
                static_cast<void>(Ledger.writeAt(Ledger.makeRootPtr(AllocId, false), Val, false, Src, Spn));
                Blk->IsReadonly = true;
                return Ledger.makeRootPtr(AllocId, true);
            }

        default:
            {
                // Materialize rvalue expression into a temporary local slot so projections/borrows work uniformly.
                const auto AllocId = Ledger.allocateLocalSlot(Expr->type(), false, Src, Spn);
                ConstPtrVal TempPtr = Ledger.makeRootPtr(AllocId, false);
                auto ValRes = evalExprInFrame(FrameIdx, Expr, TempPtr);
                if (!ValRes)
                {
                    static_cast<void>(Ledger.releaseLocalSlot(AllocId, Src, Spn));
                    if (auto* Diag = std::get_if<core::Diagnostic>(&ValRes.error()))
                    {
                        return std::unexpected(*Diag);
                    }
                    return std::unexpected(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "pending place"));
                }
                if (auto* Direct = std::get_if<ComptimeValue>(&*ValRes))
                {
                    if (auto Err = Ledger.writeAt(TempPtr, std::move(*Direct), false, Src, Spn))
                    {
                        return std::unexpected(*Err);
                    }
                }
                TempPtr.IsReadonly = Expr->category() == hir::PlaceCategory::ConstPlace;
                return TempPtr;
            }
        }
    }

    ExpansionResult<ComptimeValue> ComptimeEvaluator::evalValueInFrame(std::size_t FrameIdx, const hir::HirExpr* Expr)
    {
        auto Res = evalExprInFrame(FrameIdx, Expr, std::monostate{});
        if (!Res)
        {
            return propagateError<ComptimeValue>(std::move(Res.error()));
        }
        if (auto* Direct = std::get_if<ComptimeValue>(&*Res))
        {
            return std::move(*Direct);
        }
        if (auto* InitDest = std::get_if<InitializedDestination>(&*Res))
        {
            auto Read = Ledger.readAt(InitDest->Address, Expr->type(), Session.constValPool(), Expr->source(), Expr->span());
            if (!Read)
            {
                return failDiag<ComptimeValue>(Read.error());
            }
            return std::move(*Read);
        }
        return ComptimeValue::makeVoid(Expr ? Expr->type() : Session.typeTable().builtinVoid());
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalExprInFrame(std::size_t FrameIdx, const hir::HirExpr* Expr, EvalDestination Destination)
    {
        if (!Expr)
        {
            return EvalResult{std::monostate{}};
        }
        const auto Src = Expr->source();
        const auto Spn = Expr->span();
        if (auto Err = stepAndCheckBudget(Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }

        const auto WriteToDestOrReturn = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };

        switch (Expr->kind())
        {
        case hir::HirExprKind::ConstVal:
            {
                const auto& ConstE = *hir::cast<hir::HirConstValExpr>(Expr);
                return WriteToDestOrReturn(Session.constValPool().get(ConstE.Value));
            }

        case hir::HirExprKind::SlotRef:
        case hir::HirExprKind::FieldAccess:
        case hir::HirExprKind::TupleElement:
        case hir::HirExprKind::ArrayOrSliceIndex:
        case hir::HirExprKind::Deref:
            return evalPlaceReadExpr(FrameIdx, Expr, Destination);

        case hir::HirExprKind::GlobalRef:
            {
                const auto& Global = *hir::cast<hir::HirGlobalRefExpr>(Expr);
                const auto* Hdr = Session.findLoadedDeclHeader(Global.GlobalDef);
                if (Hdr && Hdr->IsComptime)
                {
                    auto ValId = Session.findComptimeConstVal(Global.GlobalDef, Global.HostInstance);
                    if (!ValId && Hooks.DemandComptimeConst)
                    {
                        ValId = Hooks.DemandComptimeConst(Global.GlobalDef, Global.HostInstance, Src, Spn);
                    }
                    if (!ValId)
                    {
                        return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Src, Spn));
                    }
                    return WriteToDestOrReturn(Session.constValPool().get(*ValId));
                }
                const auto* Attrs = Session.readDecodedHeaderAttrs(Global.GlobalDef, Src, Spn);
                if (Attrs && Attrs->IsLinkImport)
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeLinkImportAccess>(Src, Spn, declNameText(Session, Global.GlobalDef)));
                }
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeDisallowedGlobalOrRuntimeVarRead>(Src, Spn, declNameText(Session, Global.GlobalDef)));
            }

        case hir::HirExprKind::FuncRef:
            {
                const auto& Fn = *hir::cast<hir::HirFuncRefExpr>(Expr);
                return WriteToDestOrReturn(ComptimeValue::makeFuncSym(Fn.type(), Fn.FuncDef, Fn.InstanceKey));
            }

        case hir::HirExprKind::SliceRange:
            return evalSliceRangeExpr(FrameIdx, *hir::cast<hir::HirSliceRangeExpr>(Expr), Destination);

        case hir::HirExprKind::BindRef:
            {
                const auto& Bind = *hir::cast<hir::HirBindRefExpr>(Expr);
                auto Place = evalPlace(FrameIdx, Bind.TargetPlace, false);
                if (!Place)
                {
                    return failDiag<EvalResult>(Place.error());
                }
                if (!Bind.IsConstRef)
                {
                    if (auto Err = Ledger.checkMutableAccess(*Place, Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                    if (auto Err = checkOriginalSlotAccess(CallStack[FrameIdx], *Place, Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                }
                Place->IsReadonly = Bind.IsConstRef || Place->IsReadonly;
                return WriteToDestOrReturn(ComptimeValue::makePointer(Bind.type(), std::move(*Place)));
            }

        case hir::HirExprKind::AddressOf:
            {
                const auto& Addr = *hir::cast<hir::HirAddressOfExpr>(Expr);
                auto Place = evalPlace(FrameIdx, Addr.PlaceExpr, Addr.IsDirectUnionFieldAddr);
                if (!Place)
                {
                    return failDiag<EvalResult>(Place.error());
                }
                const auto& PtrTy = Session.typeTable().get(Addr.type());
                if (!PtrTy.IsConstQual)
                {
                    if (auto Err = Ledger.checkMutableAccess(*Place, Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                    if (auto Err = checkOriginalSlotAccess(CallStack[FrameIdx], *Place, Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                }
                Place->IsReadonly = PtrTy.IsConstQual || Place->IsReadonly;
                return WriteToDestOrReturn(ComptimeValue::makePointer(Addr.type(), std::move(*Place)));
            }

        case hir::HirExprKind::MoveSlot:
            return evalMoveSlotExpr(FrameIdx, *hir::cast<hir::HirMoveSlotExpr>(Expr), Destination);

        case hir::HirExprKind::MovePlace:
            return evalMovePlaceExpr(FrameIdx, *hir::cast<hir::HirMovePlaceExpr>(Expr), Destination);

        case hir::HirExprKind::ExplicitDeinit:
            {
                const auto& Deinit = *hir::cast<hir::HirExplicitDeinitExpr>(Expr);
                auto Place = evalPlace(FrameIdx, Deinit.PlaceExpr, false);
                if (!Place)
                {
                    return failDiag<EvalResult>(Place.error());
                }
                if (auto Err = checkOriginalSlotAccess(CallStack[FrameIdx], *Place, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                if (auto Err = runDropInPlace(FrameIdx, *Place, Deinit.PlaceExpr->type(), true, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{std::monostate{}};
            }

        case hir::HirExprKind::UnaryArith:
            {
                auto Res = evalUnaryOp(FrameIdx, *hir::cast<hir::HirUnaryArithExpr>(Expr));
                if (!Res)
                {
                    return propagateError<EvalResult>(std::move(Res.error()));
                }
                return WriteToDestOrReturn(std::move(*Res));
            }

        case hir::HirExprKind::BinaryArith:
            {
                auto Res = evalBinaryOp(FrameIdx, *hir::cast<hir::HirBinaryArithExpr>(Expr));
                if (!Res)
                {
                    return propagateError<EvalResult>(std::move(Res.error()));
                }
                return WriteToDestOrReturn(std::move(*Res));
            }

        case hir::HirExprKind::ShortCircuitLogical:
            {
                const auto& Logic = *hir::cast<hir::HirShortCircuitLogicalExpr>(Expr);
                auto Lhs = evalValueInFrame(FrameIdx, Logic.Lhs);
                if (!Lhs)
                {
                    return propagateError<EvalResult>(std::move(Lhs.error()));
                }
                if (Logic.Op == hir::HirLogicalOpKind::And && !Lhs->boolValue())
                {
                    return WriteToDestOrReturn(ComptimeValue::makeBool(Logic.type(), false));
                }
                if (Logic.Op == hir::HirLogicalOpKind::Or && Lhs->boolValue())
                {
                    return WriteToDestOrReturn(ComptimeValue::makeBool(Logic.type(), true));
                }
                auto Rhs = evalValueInFrame(FrameIdx, Logic.Rhs);
                if (!Rhs)
                {
                    return propagateError<EvalResult>(std::move(Rhs.error()));
                }
                return WriteToDestOrReturn(ComptimeValue::makeBool(Logic.type(), Rhs->boolValue()));
            }

        case hir::HirExprKind::Cast:
            return evalCastExpr(FrameIdx, *hir::cast<hir::HirCastExpr>(Expr), std::move(Destination));

        case hir::HirExprKind::CheckCast:
            {
                const auto& Check = *hir::cast<hir::HirCheckCastExpr>(Expr);
                auto Val = evalValueInFrame(FrameIdx, Check.Operand);
                if (!Val)
                {
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                const auto& DstTy = Session.typeTable().get(Check.type());
                if (DstTy.Kind == hir::SemTypeKind::Pointer)
                {
                    ConstPtrVal Ptr = toConstPtr(*Val);
                    if (Ptr.isNull())
                    {
                        return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeCheckCastFailed>(Src, Spn, "pointer is null"));
                    }
                    if (const auto Dyn = Ledger.dynamicClassTypeAt(Ptr); Dyn && hir::hasTypeFlag(Session.typeTable().get(DstTy.ElementType).Flags, hir::TypeFlags::IsClass))
                    {
                        if (!Session.isDerivedOrSameClass(*Dyn, DstTy.ElementType))
                        {
                            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeCheckCastFailed>(Src, Spn, "dynamic class type does not match target"));
                        }
                    }
                    Ptr.StaticClassViewType = hir::hasTypeFlag(Session.typeTable().get(DstTy.ElementType).Flags, hir::TypeFlags::IsClass) ? DstTy.ElementType : hir::TypeId{};
                    return WriteToDestOrReturn(ComptimeValue::makePointer(Check.type(), std::move(Ptr)));
                }
                return WriteToDestOrReturn(std::move(*Val));
            }

        case hir::HirExprKind::Call:
            return evalCallExpr(FrameIdx, *hir::cast<hir::HirCallExpr>(Expr), std::move(Destination));

        case hir::HirExprKind::Construct:
            return evalConstructExpr(FrameIdx, *hir::cast<hir::HirConstructExpr>(Expr), std::move(Destination));

        case hir::HirExprKind::HeapNew:
            return evalHeapNewExpr(FrameIdx, *hir::cast<hir::HirHeapNewExpr>(Expr), Destination);

        case hir::HirExprKind::PlacementNew:
            return evalPlacementNewExpr(FrameIdx, *hir::cast<hir::HirPlacementNewExpr>(Expr), Destination);

        case hir::HirExprKind::HeapDelete:
            return evalHeapDeleteExpr(FrameIdx, *hir::cast<hir::HirHeapDeleteExpr>(Expr));

        case hir::HirExprKind::MakeClosure:
            {
                const auto& Make = *hir::cast<hir::HirMakeClosureExpr>(Expr);
                std::vector<ComptimeValue> Captures;
                Captures.reserve(Make.CaptureInits.size());
                for (const hir::HirExpr* Cap : Make.CaptureInits)
                {
                    auto CapVal = evalValueInFrame(FrameIdx, Cap);
                    if (!CapVal)
                    {
                        return propagateError<EvalResult>(std::move(CapVal.error()));
                    }
                    Captures.push_back(std::move(*CapVal));
                }
                return WriteToDestOrReturn(ComptimeValue::makeAggregate(Make.type(), std::move(Captures)));
            }

        case hir::HirExprKind::CompileDiag:
            {
                const auto& DiagE = *hir::cast<hir::HirCompileDiagExpr>(Expr);
                auto MsgVal = evalValueInFrame(FrameIdx, DiagE.MessageExpr);
                if (!MsgVal)
                {
                    return propagateError<EvalResult>(std::move(MsgVal.error()));
                }
                std::string Msg;
                if (auto Err = materializeStringBytes(*MsgVal, Msg, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                if (DiagE.IsWarning)
                {
                    Session.diagEmitter().reportWarning<core::DiagnosticKind::SemaUserCompileWarning>(Src, Spn, Msg);
                    return EvalResult{ComptimeValue::makeVoid(Session.typeTable().builtinVoid())};
                }
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaUserCompileError>(Src, Spn, Msg));
            }

        case hir::HirExprKind::ComptimeTypeQuery:
            return evalComptimeTypeQueryExpr(FrameIdx, *hir::cast<hir::HirComptimeTypeQueryExpr>(Expr), Destination);

        case hir::HirExprKind::MetaTypeIs:
            {
                const auto& Is = *hir::cast<hir::HirMetaTypeIsExpr>(Expr);
                auto L = evalValueInFrame(FrameIdx, Is.LhsTypeExpr);
                if (!L)
                {
                    return propagateError<EvalResult>(std::move(L.error()));
                }
                auto R = evalValueInFrame(FrameIdx, Is.RhsTypeExpr);
                if (!R)
                {
                    return propagateError<EvalResult>(std::move(R.error()));
                }
                const hir::TypeId LT = L->metaTypeValue();
                const hir::TypeId RT = R->metaTypeValue();
                const bool Match = LT == RT || Session.isDerivedOrSameClass(LT, RT) || Session.implementsInterface(LT, RT);
                return WriteToDestOrReturn(ComptimeValue::makeBool(Is.type(), Match));
            }

        case hir::HirExprKind::ConstructMetaType:
            {
                const auto& Meta = *hir::cast<hir::HirConstructMetaTypeExpr>(Expr);
                std::vector<ComptimeValue> Operands;
                Operands.reserve(Meta.TypeOrValueOperands.size());
                for (const auto* OpExpr : Meta.TypeOrValueOperands)
                {
                    auto Val = evalValueInFrame(FrameIdx, OpExpr);
                    if (!Val)
                    {
                        return propagateError<EvalResult>(std::move(Val.error()));
                    }
                    Operands.push_back(std::move(*Val));
                }
                if (Hooks.ConstructMetaType)
                {
                    auto Ty = Hooks.ConstructMetaType(Meta, Operands, Src, Spn);
                    if (!Ty)
                    {
                        return propagateError<EvalResult>(std::move(Ty.error()));
                    }
                    return WriteToDestOrReturn(ComptimeValue::makeMetaType(Meta.type(), *Ty));
                }
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "construct meta type"));
            }

        case hir::HirExprKind::EvalQuote:
            {
                const auto& Quote = *hir::cast<hir::HirEvalQuoteExpr>(Expr);
                if (!Hooks.EvalQuote)
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "evaluate quote expression"));
                }
                const auto EvalArg = [&](std::size_t ArgIdx) -> ExpansionResult<ComptimeValue>
                {
                    return evalValueInFrame(FrameIdx, Quote.OrderedArgs[ArgIdx].Expr);
                };
                const auto ReadSlice = [&](const ComptimeValue& SliceVal, hir::TypeId ElemTy, core::SourceId ReadSrc, core::SourceRange ReadSpn) -> std::expected<std::vector<ComptimeValue>, core::Diagnostic>
                {
                    std::vector<ComptimeValue> Elems;
                    Elems.reserve(static_cast<std::size_t>(SliceVal.SliceLen));
                    for (std::uint64_t I = 0U; I < SliceVal.SliceLen; ++I)
                    {
                        auto ElemPtr = Ledger.projectIndex(SliceVal.PtrPayload, SliceVal.Type, I, SliceVal.SliceLen, true, true, ReadSrc, ReadSpn);
                        if (!ElemPtr)
                        {
                            return std::unexpected(std::move(ElemPtr.error()));
                        }
                        auto Read = Ledger.readAt(*ElemPtr, ElemTy, Session.constValPool(), ReadSrc, ReadSpn);
                        if (!Read)
                        {
                            return std::unexpected(std::move(Read.error()));
                        }
                        Elems.push_back(std::move(*Read));
                    }
                    return Elems;
                };
                auto QuoteVal = Hooks.EvalQuote(Quote, EvalArg, ReadSlice, Src, Spn);
                if (!QuoteVal)
                {
                    return propagateError<EvalResult>(std::move(QuoteVal.error()));
                }
                return WriteToDestOrReturn(std::move(*QuoteVal));
            }

        case hir::HirExprKind::DynamicReflectQuery:
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaRuntimeReflectInComptime>(Src, Spn, "runtimeReflect"));

        case hir::HirExprKind::Conditional:
            {
                const auto& Cond = *hir::cast<hir::HirConditionalExpr>(Expr);
                auto C = evalValueInFrame(FrameIdx, Cond.Cond);
                if (!C)
                {
                    return propagateError<EvalResult>(std::move(C.error()));
                }
                return evalExprInFrame(FrameIdx, C->boolValue() ? Cond.ThenExpr : Cond.ElseExpr, std::move(Destination));
            }

        case hir::HirExprKind::StmtExpr:
            {
                const auto& StmtE = *hir::cast<hir::HirStmtExpr>(Expr);
                EvalResult OutResult{std::monostate{}};
                auto EvalTail = [&]() -> std::optional<std::variant<core::Diagnostic, PendingExpansionWait>>
                {
                    auto Res = evalExprInFrame(FrameIdx, StmtE.ResultExpr, std::move(Destination));
                    if (!Res)
                    {
                        return std::move(Res.error());
                    }
                    OutResult = std::move(*Res);
                    return std::nullopt;
                };
                auto Sig = executeBlock(FrameIdx, StmtE.Block, EvalTail);
                if (!Sig)
                {
                    return propagateError<EvalResult>(std::move(Sig.error()));
                }
                return OutResult;
            }

        case hir::HirExprKind::Await:
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "await"));

        case hir::HirExprKind::GeneratorNext:
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "generator.next"));

        case hir::HirExprKind::Trap:
            {
                const auto& Trap = *hir::cast<hir::HirTrapExpr>(Expr);
                switch (Trap.TrapKind)
                {
                case hir::HirTrapKind::DivideByZero:
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeIntDivByZero>(Src, Spn));
                case hir::HirTrapKind::BoundsCheck:
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeIndexOutOfBounds>(Src, Spn, "?", 0U));
                case hir::HirTrapKind::NullDeref:
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Src, Spn));
                case hir::HirTrapKind::NullFuncCall:
                case hir::HirTrapKind::NullFuncPtrToFunc:
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeNullFuncPtr>(Src, Spn));
                case hir::HirTrapKind::FromRawPartsNull:
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeFromRawPartsNull>(Src, Spn, 1U));
                case hir::HirTrapKind::CheckCastFailed:
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeCheckCastFailed>(Src, Spn, "checkCast failed"));
                case hir::HirTrapKind::NegativeShift:
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaNegativeShift>(Src, Spn, "<negative>", formatTypeName(Session, Trap.type())));
                case hir::HirTrapKind::OutOfMemory:
                case hir::HirTrapKind::CapacityOverflow:
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeHeapBytesExceeded>(Src, Spn, Ledger.maxHeapBytes()));
                default:
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, hir::trapKindName(Trap.TrapKind)));
                }
            }
        }
        return EvalResult{std::monostate{}};
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalPlaceReadExpr(std::size_t FrameIdx, const hir::HirExpr* Expr, const EvalDestination& Destination)
    {
        const auto Src = Expr->source();
        const auto Spn = Expr->span();
        const auto WriteToDestOrReturn = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };
        auto Place = evalPlace(FrameIdx, Expr, false);
        if (!Place)
        {
            return failDiag<EvalResult>(Place.error());
        }
        if (Place->Origin == PtrOriginKind::StaticGlobal || Place->Origin == PtrOriginKind::ComptimeReadonlyCopy)
        {
            const auto* Hdr = Session.findLoadedDeclHeader(Place->TargetSymbolDef);
            if (Hdr && Hdr->IsComptime)
            {
                auto ValId = Session.findComptimeConstVal(Place->TargetSymbolDef, Place->TargetInstance);
                if (!ValId && Hooks.DemandComptimeConst)
                {
                    ValId = Hooks.DemandComptimeConst(Place->TargetSymbolDef, Place->TargetInstance, Src, Spn);
                }
                if (!ValId)
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Src, Spn));
                }
                const ComptimeValue* Cur = &Session.constValPool().get(*ValId);
                if (Cur->Kind == ComptimeValueKind::Aggregate && Session.typeTable().get(Cur->Type).Kind == hir::SemTypeKind::Array && (Place->Position.SlotIndex != 0U || (Place->Position.SubobjectPath.empty() && Cur->Type != Expr->type())))
                {
                    Cur = Cur->projectedElement(Place->Position.SlotIndex);
                    if (!Cur)
                    {
                        return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Src, Spn));
                    }
                }
                for (const std::uint64_t Step : Place->Position.SubobjectPath)
                {
                    if (Cur->Kind == ComptimeValueKind::Aggregate)
                    {
                        Cur = Cur->projectedElement(Step);
                    }
                    else if (Cur->Kind == ComptimeValueKind::Union && Cur->ActiveUnionFieldIndex == Step && !Cur->Elements.empty())
                    {
                        Cur = &Cur->Elements.front();
                    }
                    else
                    {
                        Cur = nullptr;
                    }
                    if (!Cur)
                    {
                        return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInactiveUnionField>(Src, Spn, "field#" + std::to_string(Step)));
                    }
                }
                return WriteToDestOrReturn(*Cur);
            }
            const auto* Attrs = Session.readDecodedHeaderAttrs(Place->TargetSymbolDef, Src, Spn);
            if (Attrs && Attrs->IsLinkImport)
            {
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeLinkImportAccess>(Src, Spn, declNameText(Session, Place->TargetSymbolDef)));
            }
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeDisallowedGlobalOrRuntimeVarRead>(Src, Spn, declNameText(Session, Place->TargetSymbolDef)));
        }
        auto Val = Ledger.readAt(*Place, Expr->type(), Session.constValPool(), Src, Spn);
        if (!Val)
        {
            return failDiag<EvalResult>(Val.error());
        }
        return WriteToDestOrReturn(std::move(*Val));
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalSliceRangeExpr(std::size_t FrameIdx, const hir::HirSliceRangeExpr& SliceE, const EvalDestination& Destination)
    {
        const auto Src = SliceE.source();
        const auto Spn = SliceE.span();
        const auto WriteToDestOrReturn = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };
        const auto& BaseInfo = Session.typeTable().get(SliceE.Base->type());
        const bool BaseIsSlice = BaseInfo.Kind == hir::SemTypeKind::Slice;
        ConstPtrVal BasePtr;
        std::uint64_t BaseLen = 0U;
        if (BaseIsSlice)
        {
            auto SVal = evalValueInFrame(FrameIdx, SliceE.Base);
            if (!SVal)
            {
                return propagateError<EvalResult>(std::move(SVal.error()));
            }
            if (SVal->Kind == ComptimeValueKind::SliceView)
            {
                BasePtr = SVal->PtrPayload;
                BaseLen = SVal->SliceLen;
            }
            else if (SVal->Kind == ComptimeValueKind::StaticGlobalSlice)
            {
                const auto S = SVal->globalSliceValue();
                BasePtr.Origin = PtrOriginKind::StaticGlobal;
                BasePtr.TargetSymbolDef = S.GlobalDef;
                BasePtr.TargetInstance = S.HostInstance;
                BasePtr.Position.SlotIndex = S.Offset;
                BasePtr.Position.ByteOffset = S.Offset * Ledger.byteSizeOfType(BaseInfo.ElementType).value_or(0U);
                BasePtr.IsReadonly = BaseInfo.IsConstQual;
                BaseLen = S.Length;
            }
        }
        else
        {
            auto Place = evalPlace(FrameIdx, SliceE.Base, false);
            if (!Place)
            {
                return failDiag<EvalResult>(Place.error());
            }
            BasePtr = std::move(*Place);
            BaseLen = BaseInfo.ArrayCount;
        }

        std::uint64_t Start = 0U;
        std::uint64_t End = BaseLen;
        if (SliceE.StartExpr)
        {
            auto SV = evalValueInFrame(FrameIdx, SliceE.StartExpr);
            if (!SV)
            {
                return propagateError<EvalResult>(std::move(SV.error()));
            }
            Start = SV->intValue().tryGetUInt64().value_or(UINT64_MAX);
        }
        if (SliceE.EndExpr)
        {
            auto EV = evalValueInFrame(FrameIdx, SliceE.EndExpr);
            if (!EV)
            {
                return propagateError<EvalResult>(std::move(EV.error()));
            }
            End = EV->intValue().tryGetUInt64().value_or(UINT64_MAX);
            if (SliceE.Inclusive)
            {
                if (End == UINT64_MAX)
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInvalidSliceRange>(Src, Spn, BaseLen));
                }
                ++End;
            }
        }
        if (Start > End || End > BaseLen)
        {
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInvalidSliceRange>(Src, Spn, BaseLen));
        }
        const std::uint64_t Len = End - Start;
        if (Len == 0U)
        {
            return WriteToDestOrReturn(ComptimeValue::makeSliceView(SliceE.type(), ConstPtrVal::makeNull(Session.typeTable().get(SliceE.type()).IsConstQual), 0U));
        }
        auto SubBase = Ledger.projectIndex(BasePtr, SliceE.Base->type(), Start, BaseLen, BaseIsSlice, Session.typeTable().get(SliceE.type()).IsConstQual, Src, Spn);
        if (!SubBase)
        {
            return failDiag<EvalResult>(SubBase.error());
        }
        return WriteToDestOrReturn(ComptimeValue::makeSliceView(SliceE.type(), std::move(*SubBase), Len));
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalMoveSlotExpr(std::size_t FrameIdx, const hir::HirMoveSlotExpr& Move, const EvalDestination& Destination)
    {
        const auto Src = Move.source();
        const auto Spn = Move.span();
        const auto WriteToDestOrReturn = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };
        const auto AllocId = CallStack[FrameIdx].LocalSlotAllocIds[Move.Slot.Index];
        if (AllocId == ComptimeValue::InvalidIndex)
        {
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Src, Spn));
        }
        ConstPtrVal SrcPtr = Ledger.makeRootPtr(AllocId, false);
        hir::TypeId CurType = CallStack[FrameIdx].Function->LocalSlots[Move.Slot.Index].Type;
        for (const auto& Step : Move.PartialMovePath)
        {
            if (Step.Kind == hir::PartialMoveStepKind::FieldOrTuple)
            {
                const auto& Info = Session.typeTable().get(CurType);
                const hir::TypeId NextTy = Info.Kind == hir::SemTypeKind::Tuple ? Info.TupleElements[Step.FieldOrTupleOrdinal] : Session.layoutTable().findNominalInfo(CurType)->Fields[Step.FieldOrTupleOrdinal].FieldType;
                auto Next = Ledger.projectField(SrcPtr, CurType, Step.FieldOrTupleOrdinal, NextTy, false, false, Src, Spn);
                if (!Next)
                {
                    return failDiag<EvalResult>(Next.error());
                }
                SrcPtr = std::move(*Next);
                CurType = NextTy;
            }
            else
            {
                const std::uint64_t Idx = Step.ConstArrayIndex;
                const auto& Info = Session.typeTable().get(CurType);
                auto Next = Ledger.projectIndex(SrcPtr, CurType, Idx, Info.ArrayCount, false, false, Src, Spn);
                if (!Next)
                {
                    return failDiag<EvalResult>(Next.error());
                }
                SrcPtr = std::move(*Next);
                CurType = Info.ElementType;
            }
        }
        if (auto Err = checkProtectedAssignmentTargets(SrcPtr, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        auto Val = Ledger.readAt(SrcPtr, Move.type(), Session.constValPool(), Src, Spn);
        if (!Val)
        {
            return failDiag<EvalResult>(Val.error());
        }
        if (auto Err = Ledger.markSlotDeinited(SrcPtr, SlotEndKind::MoveSlot, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        if (Move.PartialMovePath.empty())
        {
            CallStack[FrameIdx].CleanupObligations[Move.Slot.Index] = 0U;
            const auto& SlotMeta = CallStack[FrameIdx].Function->LocalSlots[Move.Slot.Index];
            if (SlotMeta.DropFlag.valid() && SlotMeta.DropFlag.Index < CallStack[FrameIdx].DropFlags.size())
            {
                CallStack[FrameIdx].DropFlags[SlotMeta.DropFlag.Index] = 0U;
            }
        }
        return WriteToDestOrReturn(std::move(*Val));
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalMovePlaceExpr(std::size_t FrameIdx, const hir::HirMovePlaceExpr& MoveP, const EvalDestination& Destination)
    {
        const auto Src = MoveP.source();
        const auto Spn = MoveP.span();
        const auto WriteToDestOrReturn = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };
        auto Place = evalPlace(FrameIdx, MoveP.PlaceExpr, false);
        if (!Place)
        {
            return failDiag<EvalResult>(Place.error());
        }
        if (Place->Origin == PtrOriginKind::StaticGlobal)
        {
            const auto* Attrs = Session.readDecodedHeaderAttrs(Place->TargetSymbolDef, Src, Spn);
            if (Attrs && Attrs->IsLinkImport)
            {
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeLinkImportAccess>(Src, Spn, declNameText(Session, Place->TargetSymbolDef)));
            }
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeMoveFromStaticStorage>(Src, Spn, declNameText(Session, Place->TargetSymbolDef)));
        }
        if (auto Err = Ledger.checkMutableAccess(*Place, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        if (auto Err = checkOriginalSlotAccess(CallStack[FrameIdx], *Place, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        if (auto Err = checkProtectedAssignmentTargets(*Place, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        auto Val = Ledger.readAt(*Place, MoveP.type(), Session.constValPool(), Src, Spn);
        if (!Val)
        {
            return failDiag<EvalResult>(Val.error());
        }
        // Check exact dynamic class type when moving out of a polymorphic class place.
        if (Val->DynamicClassType.valid() && Val->DynamicClassType != MoveP.type())
        {
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Src, Spn, formatTypeName(Session, MoveP.type())));
        }
        if (auto Err = Ledger.markSlotDeinited(*Place, SlotEndKind::MovePlace, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        return WriteToDestOrReturn(std::move(*Val));
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalHeapNewExpr(std::size_t FrameIdx, const hir::HirHeapNewExpr& New, const EvalDestination& Destination)
    {
        const auto Src = New.source();
        const auto Spn = New.span();
        const auto WriteToDestOrReturn = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };
        const hir::TypeId ObjType = New.Plan.ConstructedType;
        auto Alloc = Ledger.allocateHeapBlock(ComptimeAllocKind::SingleObject, ObjType, 1U, Src, Spn);
        if (!Alloc)
        {
            return failDiag<EvalResult>(Alloc.error());
        }
        ConstPtrVal ObjPtr = Ledger.makeRootPtr(*Alloc, false);
        hir::HirArena Scratch;
        hir::HirBuilder Builder(Scratch, Session.typeTable());
        static_cast<void>(Builder.beginFunction(hir::HirFunctionHeader{.Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .Source = Src, .Span = Spn}));
        const auto* SyntheticCtor = Builder.buildConstruct(New.Plan, hir::HirDestination::none(), New.OrderedEvalArgs, New.ParamToEvalOrderMap, Spn);
        auto Built = evalConstructExpr(FrameIdx, *hir::cast<hir::HirConstructExpr>(SyntheticCtor), ObjPtr);
        if (!Built)
        {
            static_cast<void>(Ledger.freeHeapBlock(*Alloc, ComptimeAllocKind::SingleObject, Src, Spn));
            return Built;
        }
        if (auto* Direct = std::get_if<ComptimeValue>(&*Built))
        {
            static_cast<void>(Ledger.writeAt(ObjPtr, std::move(*Direct), false, Src, Spn));
        }
        return WriteToDestOrReturn(ComptimeValue::makePointer(New.type(), ObjPtr));
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalPlacementNewExpr(std::size_t FrameIdx, const hir::HirPlacementNewExpr& PlaceNew, const EvalDestination& Destination)
    {
        const auto Src = PlaceNew.source();
        const auto Spn = PlaceNew.span();
        const auto WriteToDestOrReturn = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };
        auto AddrVal = evalValueInFrame(FrameIdx, PlaceNew.PlacementAddress);
        if (!AddrVal)
        {
            return propagateError<EvalResult>(std::move(AddrVal.error()));
        }
        ConstPtrVal TargetPtr = toConstPtr(*AddrVal);
        if (TargetPtr.isNull() || TargetPtr.Position.IsRawOffset)
        {
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Src, Spn));
        }
        if (auto Err = Ledger.validateBorrowChain(TargetPtr, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        if (auto Err = Ledger.checkMutableAccess(TargetPtr, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        if (auto Err = checkOriginalSlotAccess(CallStack[FrameIdx], TargetPtr, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        if (auto Err = checkProtectedAssignmentTargets(TargetPtr, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        // Check overwrite precondition before constructing in place.
        if (Ledger.isSlotInitialized(TargetPtr) && !hir::hasTypeFlag(Session.typeTable().get(PlaceNew.Plan.ConstructedType).Flags, hir::TypeFlags::HasTrivialDrop))
        {
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInvalidOverwrite>(Src, Spn, formatTypeName(Session, PlaceNew.Plan.ConstructedType)));
        }
        // Only activate a union leaf when construction needs an address. A scalar
        // initializer can still read the previous value before committing its write.
        const bool DirectScalar = PlaceNew.Plan.InitKind == hir::ConstructInitKind::DirectValueInit && Ledger.isScalarType(PlaceNew.Plan.ConstructedType);
        if (!DirectScalar)
        {
            if (auto Err = Ledger.preparePlacementTarget(TargetPtr, PlaceNew.Plan.ConstructedType, PlaceNew.IsDirectUnionFieldAddr, Src, Spn))
            {
                return failDiag<EvalResult>(*Err);
            }
        }
        hir::HirArena Scratch;
        hir::HirBuilder Builder(Scratch, Session.typeTable());
        static_cast<void>(Builder.beginFunction(hir::HirFunctionHeader{.Signature = hir::SemFuncSig{.ReturnType = Session.typeTable().builtinVoid()}, .Source = Src, .Span = Spn}));
        const auto* SyntheticCtor = Builder.buildConstruct(PlaceNew.Plan, hir::HirDestination::none(), PlaceNew.OrderedEvalArgs, PlaceNew.ParamToEvalOrderMap, Spn);
        auto Built = evalConstructExpr(FrameIdx, *hir::cast<hir::HirConstructExpr>(SyntheticCtor), DirectScalar ? EvalDestination{} : EvalDestination{TargetPtr});
        INK_RETURN_IF(!Built, Built);
        if (auto* Direct = std::get_if<ComptimeValue>(&*Built))
        {
            if (auto Err = Ledger.writeAtPlacement(TargetPtr, std::move(*Direct), PlaceNew.IsDirectUnionFieldAddr, Src, Spn))
            {
                return failDiag<EvalResult>(*Err);
            }
        }
        return WriteToDestOrReturn(ComptimeValue::makePointer(PlaceNew.type(), TargetPtr));
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalHeapDeleteExpr(std::size_t FrameIdx, const hir::HirHeapDeleteExpr& Del)
    {
        const auto Src = Del.source();
        const auto Spn = Del.span();
        auto PtrVal = evalValueInFrame(FrameIdx, Del.PtrExpr);
        if (!PtrVal)
        {
            return propagateError<EvalResult>(std::move(PtrVal.error()));
        }
        ConstPtrVal Ptr = toConstPtr(*PtrVal);
        if (Ptr.isNull())
        {
            return EvalResult{std::monostate{}};
        }
        if (Ptr.Origin != PtrOriginKind::ComptimeHeap || Ptr.Position.SlotIndex != 0U || !Ptr.Position.SubobjectPath.empty() || Ptr.Position.ByteOffset != 0U)
        {
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInvalidHeapFree>(Src, Spn));
        }
        if (auto Err = Ledger.validateBorrowChain(Ptr, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        if (auto Err = checkProtectedAssignmentTargets(Ptr, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        const auto* Block = Ledger.findBlock(Ptr.AllocOrBlobId);
        if (!Block || Block->AllocKind != ComptimeAllocKind::SingleObject)
        {
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInvalidHeapFree>(Src, Spn));
        }
        const hir::TypeId ObjType = Block->ElementType;
        if (Ledger.isSlotInitialized(Ptr))
        {
            if (auto Err = runDropInPlace(FrameIdx, Ptr, ObjType, true, Src, Spn))
            {
                return failDiag<EvalResult>(*Err);
            }
        }
        if (auto Err = Ledger.freeHeapBlock(Ptr.AllocOrBlobId, ComptimeAllocKind::SingleObject, Src, Spn))
        {
            return failDiag<EvalResult>(*Err);
        }
        return EvalResult{std::monostate{}};
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalComptimeTypeQueryExpr(std::size_t FrameIdx, const hir::HirComptimeTypeQueryExpr& Query, const EvalDestination& Destination)
    {
        const auto Src = Query.source();
        const auto Spn = Query.span();
        const auto WriteToDestOrReturn = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };
        auto TyVal = evalValueInFrame(FrameIdx, Query.TypeExpr);
        if (!TyVal)
        {
            return propagateError<EvalResult>(std::move(TyVal.error()));
        }
        const hir::TypeId TargetType = TyVal->metaTypeValue();
        const auto& T = Session.typeTable().get(TargetType);
        const auto BoolTy = Session.typeTable().builtinBool();
        switch (Query.QueryKind)
        {
        case hir::ComptimeTypeQueryKind::TypeInfo:
            if (Hooks.BuildReflectTypeInfo)
            {
                auto Built = Hooks.BuildReflectTypeInfo(TargetType, Src, Spn);
                if (!Built)
                {
                    return propagateError<EvalResult>(std::move(Built.error()));
                }
                return WriteToDestOrReturn(std::move(*Built));
            }
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "typeInfo"));
        case hir::ComptimeTypeQueryKind::DeclShape:
            if (Hooks.BuildDeclShape)
            {
                auto Built = Hooks.BuildDeclShape(TargetType, Src, Spn);
                if (!Built)
                {
                    return propagateError<EvalResult>(std::move(Built.error()));
                }
                return WriteToDestOrReturn(std::move(*Built));
            }
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaDeclShapeInvalidType>(Src, Spn, formatTypeName(Session, TargetType)));
        case hir::ComptimeTypeQueryKind::RuntimeTypeInfo:
            if (!Session.typeHasReflectMetadata(TargetType))
            {
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaRuntimeTypeInfoMissingReflect>(Src, Spn, formatTypeName(Session, TargetType)));
            }
            return WriteToDestOrReturn(ComptimeValue::makeRuntimeTypeInfo(Query.type(), TargetType));
        case hir::ComptimeTypeQueryKind::IsUnmanaged:
            return WriteToDestOrReturn(ComptimeValue::makeBool(BoolTy, hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsUnmanaged)));
        case hir::ComptimeTypeQueryKind::IsMovable:
            return WriteToDestOrReturn(ComptimeValue::makeBool(BoolTy, T.Kind != hir::SemTypeKind::Void && T.Kind != hir::SemTypeKind::Reference && !hir::hasTypeFlag(T.Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsOpaqueFfi | hir::TypeFlags::IsNonMovable)));
        default:
            {
                ProtocolOpKind Op = ProtocolOpKind::CopyConstructible;
                switch (Query.QueryKind)
                {
                case hir::ComptimeTypeQueryKind::IsCopyConstructible:
                    Op = ProtocolOpKind::CopyConstructible;
                    break;
                case hir::ComptimeTypeQueryKind::IsCopyAssignable:
                    Op = ProtocolOpKind::CopyAssignable;
                    break;
                case hir::ComptimeTypeQueryKind::IsMoveAssignable:
                    Op = ProtocolOpKind::MoveAssignable;
                    break;
                case hir::ComptimeTypeQueryKind::HasEq:
                    Op = ProtocolOpKind::HasEq;
                    break;
                case hir::ComptimeTypeQueryKind::HasLt:
                    Op = ProtocolOpKind::HasLt;
                    break;
                case hir::ComptimeTypeQueryKind::HasLe:
                    Op = ProtocolOpKind::HasLe;
                    break;
                case hir::ComptimeTypeQueryKind::HasGt:
                    Op = ProtocolOpKind::HasGt;
                    break;
                case hir::ComptimeTypeQueryKind::HasGe:
                    Op = ProtocolOpKind::HasGe;
                    break;
                default:
                    break;
                }
                if (Hooks.QueryProtocol)
                {
                    const ModuleId FromMod{Query.QueryingModuleIndex};
                    const ModuleId TplMod = Query.TemplateDefModuleIndex ? ModuleId{*Query.TemplateDefModuleIndex} : ModuleId{};
                    if (const auto Ans = Hooks.QueryProtocol(Op, TargetType, FromMod, TplMod, Src, Spn))
                    {
                        return WriteToDestOrReturn(ComptimeValue::makeBool(BoolTy, *Ans));
                    }
                }
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "protocol query"));
            }
        }
    }

    ExpansionResult<ComptimeValue> ComptimeEvaluator::evalUnaryOp(std::size_t FrameIdx, const hir::HirUnaryArithExpr& Un)
    {
        auto Op = evalValueInFrame(FrameIdx, Un.Operand);
        if (!Op)
        {
            return Op;
        }
        if (auto Result = applyUnaryScalarOp(Session.typeTable(), Un.Op, Un.type(), *Op))
        {
            return std::move(*Result);
        }
        return failDiag<ComptimeValue>(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Un.source(), Un.span(), "evalUnaryOp", "unsupported unary operand"));
    }

    ExpansionResult<ComptimeValue> ComptimeEvaluator::evalBinaryOp(std::size_t FrameIdx, const hir::HirBinaryArithExpr& Bin)
    {
        const auto Src = Bin.source();
        const auto Spn = Bin.span();

        // String / aggregate place semantics: save LHS place before evaluating RHS so mutations to LHS are observed on reload.
        std::optional<ConstPtrVal> SavedLhsPlace;
        ComptimeValue LhsVal;
        const bool SavePlace = Bin.Lhs->category() != hir::PlaceCategory::Rvalue && (Bin.Lhs->type() == Session.typeTable().builtinString() || Session.typeTable().get(Bin.Lhs->type()).Kind == hir::SemTypeKind::Array || Session.typeTable().get(Bin.Lhs->type()).Kind == hir::SemTypeKind::Tuple);
        if (SavePlace)
        {
            auto Place = evalPlace(FrameIdx, Bin.Lhs, false);
            if (!Place)
            {
                return failDiag<ComptimeValue>(Place.error());
            }
            SavedLhsPlace = std::move(*Place);
        }
        else
        {
            auto L = evalValueInFrame(FrameIdx, Bin.Lhs);
            if (!L)
            {
                return L;
            }
            LhsVal = std::move(*L);
        }

        auto R = evalValueInFrame(FrameIdx, Bin.Rhs);
        if (!R)
        {
            return R;
        }
        if (SavedLhsPlace)
        {
            auto Reload = Ledger.readAt(*SavedLhsPlace, Bin.Lhs->type(), Session.constValPool(), Src, Spn);
            if (!Reload)
            {
                return failDiag<ComptimeValue>(Reload.error());
            }
            LhsVal = std::move(*Reload);
        }

        return applyBinaryOp(Bin.Op, Bin.type(), LhsVal, *R, Src, Spn);
    }

    ExpansionResult<ComptimeValue> ComptimeEvaluator::applyBinaryOp(hir::HirBinaryOpKind Op, hir::TypeId ResultType, const ComptimeValue& LhsVal, const ComptimeValue& RhsVal, core::SourceId Src, core::SourceRange Spn)
    {
        const auto& LTy = Session.typeTable().get(LhsVal.Type);
        const auto BoolTy = Session.typeTable().builtinBool();

        // Strings.
        if (LTy.Kind == hir::SemTypeKind::String)
        {
            std::string LStr;
            std::string RStr;
            if (auto Err = materializeStringBytes(LhsVal, LStr, Src, Spn))
            {
                return failDiag<ComptimeValue>(*Err);
            }
            if (auto Err = materializeStringBytes(RhsVal, RStr, Src, Spn))
            {
                return failDiag<ComptimeValue>(*Err);
            }
            if (Op == hir::HirBinaryOpKind::Add)
            {
                const std::uint64_t MaxSigned = Session.target().maximumSignedPointerSizeValue();
                if (LStr.size() > MaxSigned || RStr.size() > MaxSigned - LStr.size())
                {
                    return failDiag<ComptimeValue>(makeDiag<core::DiagnosticKind::SemaComptimeHeapBytesExceeded>(Src, Spn, Ledger.maxHeapBytes()));
                }
                const std::string Combined = LStr + RStr;
                if (Combined.empty())
                {
                    return ComptimeValue::makeString(ResultType, "");
                }
                auto Alloc = Ledger.allocateDynamicString(Combined, Src, Spn);
                if (!Alloc)
                {
                    return failDiag<ComptimeValue>(Alloc.error());
                }
                return ComptimeValue::makeDynamicString(ResultType, *Alloc);
            }
            if (const auto Res = evalHirOrdering(Op, LStr <=> RStr))
            {
                return ComptimeValue::makeBool(BoolTy, *Res);
            }
        }

        // MetaType and RuntimeTypeInfo handle == / !=.
        if (LTy.Kind == hir::SemTypeKind::MetaType || LhsVal.Kind == ComptimeValueKind::RuntimeTypeInfoVal)
        {
            const bool Eq = LhsVal.metaTypeValue() == RhsVal.metaTypeValue();
            return ComptimeValue::makeBool(BoolTy, Op == hir::HirBinaryOpKind::Eq ? Eq : !Eq);
        }

        // Pointer / Function comparisons.
        if (LTy.Kind == hir::SemTypeKind::Pointer || LTy.Kind == hir::SemTypeKind::Function)
        {
            auto Cmp = comparePointers(Op, toConstPtr(LhsVal), toConstPtr(RhsVal), Src, Spn);
            if (!Cmp)
            {
                return failDiag<ComptimeValue>(Cmp.error());
            }
            return ComptimeValue::makeBool(BoolTy, Cmp->value_or(false));
        }

        // Integers & Enums.
        const bool IsEnum = (LTy.Kind == hir::SemTypeKind::Nominal || LTy.Kind == hir::SemTypeKind::NominalInstance) && Session.layoutTable().findNominalInfo(LhsVal.Type) && Session.layoutTable().findNominalInfo(LhsVal.Type)->EnumTagType.valid();
        if (hir::isIntegerType(LTy) || IsEnum)
        {
            const bool Signed = IsEnum ? (LhsVal.Kind == ComptimeValueKind::SignedInt) : hir::isSignedIntegerType(LTy);
            const bool RhsSigned = hir::isSignedIntegerType(Session.typeTable().get(RhsVal.Type));
            auto Res = applyIntegerBinaryOp(Op, ResultType, BoolTy, Signed, LhsVal, RhsVal, RhsSigned);
            if (Res.Error == IntegerBinaryOpError::NegativeShift)
            {
                return failDiag<ComptimeValue>(makeDiag<core::DiagnosticKind::SemaNegativeShift>(Src, Spn, RhsVal.intValue().toDecimalString(true), formatTypeName(Session, LhsVal.Type)));
            }
            if (Res.Error == IntegerBinaryOpError::DivideByZero)
            {
                return failDiag<ComptimeValue>(makeDiag<core::DiagnosticKind::SemaComptimeIntDivByZero>(Src, Spn));
            }
            if (!Res.Value)
            {
                return failDiag<ComptimeValue>(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Src, Spn, "evalBinaryOp", "integer op failed"));
            }
            return std::move(*Res.Value);
        }

        // IEEE-754 Floating-point arithmetic via shared scalar_ops.
        if (LTy.Kind == hir::SemTypeKind::Float32 || LTy.Kind == hir::SemTypeKind::Float64)
        {
            if (auto Result = applyFloatBinaryOp(Op, ResultType, BoolTy, LhsVal, RhsVal))
            {
                return std::move(*Result);
            }
        }

        // Bool / Char / Structural equality.
        if (LTy.Kind == hir::SemTypeKind::Char)
        {
            if (const auto Res = evalHirOrdering(Op, LhsVal.charValue() <=> RhsVal.charValue()))
            {
                return ComptimeValue::makeBool(BoolTy, *Res);
            }
        }

        if (Op == hir::HirBinaryOpKind::Eq || Op == hir::HirBinaryOpKind::Ne)
        {
            auto Eq = compareValuesEqual(LhsVal, RhsVal, Src, Spn);
            if (!Eq)
            {
                return failDiag<ComptimeValue>(Eq.error());
            }
            return ComptimeValue::makeBool(BoolTy, Op == hir::HirBinaryOpKind::Eq ? *Eq : !*Eq);
        }
        return failDiag<ComptimeValue>(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Src, Spn, "evalBinaryOp", "unsupported binary operation"));
    }

    std::expected<ComptimeValue, core::Diagnostic> ComptimeEvaluator::arraySliceView(const ConstPtrVal& Place, hir::TypeId ArrayType, hir::TypeId SliceType, core::SourceId Src, core::SourceRange Spn)
    {
        const auto Length = Session.typeTable().get(ArrayType).ArrayCount;
        const bool Readonly = Session.typeTable().get(SliceType).IsConstQual;
        if (Length == 0U)
        {
            return ComptimeValue::makeSliceView(SliceType, ConstPtrVal::makeNull(Readonly), 0U);
        }
        auto First = Ledger.projectIndex(Place, ArrayType, 0U, Length, false, Readonly, Src, Spn);
        INK_RETURN_IF(!First, std::unexpected(First.error()));
        return ComptimeValue::makeSliceView(SliceType, std::move(*First), Length);
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalCastExpr(std::size_t FrameIdx, const hir::HirCastExpr& Cast, EvalDestination Destination)
    {
        const auto Src = Cast.source();
        const auto Spn = Cast.span();
        const auto& SrcTy = Session.typeTable().get(Cast.Operand->type());
        const auto& DstTy = Session.typeTable().get(Cast.type());

        const auto Finish = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };

        switch (Cast.CastKind)
        {
        case hir::HirCastKind::PtrToAddr:
        case hir::HirCastKind::AddrToPtr:
        case hir::HirCastKind::ExtractPtrData:
        case hir::HirCastKind::PtrBitCast:
        case hir::HirCastKind::ExplicitConstCast:
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, hir::castKindName(Cast.CastKind)));

        case hir::HirCastKind::ArrayToSliceView:
            {
                auto Place = evalPlace(FrameIdx, Cast.Operand, false);
                if (!Place)
                {
                    return failDiag<EvalResult>(Place.error());
                }
                auto View = arraySliceView(*Place, Cast.Operand->type(), Cast.type(), Src, Spn);
                INK_RETURN_IF(!View, failDiag<EvalResult>(View.error()));
                return Finish(std::move(*View));
            }

        case hir::HirCastKind::MakeInterfaceFatPtr:
            {
                auto Val = evalValueInFrame(FrameIdx, Cast.Operand);
                if (!Val)
                {
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                ConstPtrVal Ptr = toConstPtr(*Val);
                if (Ptr.isNull())
                {
                    return Finish(ComptimeValue::makeNullPtr(Cast.type()));
                }
                const hir::TypeId ImplType = SrcTy.ElementType;
                const hir::TypeId IfaceType = DstTy.ElementType;
                auto View = Ledger.bindInterfaceView(Ptr, ImplType, IfaceType, DstTy.IsConstQual, Src, Spn);
                if (!View)
                {
                    return failDiag<EvalResult>(View.error());
                }
                return Finish(ComptimeValue::makePointer(Cast.type(), std::move(*View)));
            }

        case hir::HirCastKind::ParentInterfaceUpcast:
            {
                auto Val = evalValueInFrame(FrameIdx, Cast.Operand);
                if (!Val)
                {
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                ConstPtrVal Ptr = toConstPtr(*Val);
                if (Ptr.isNull())
                {
                    return Finish(ComptimeValue::makeNullPtr(Cast.type()));
                }
                Ptr.TargetInterfaceType = DstTy.ElementType;
                Ptr.IsReadonly = Ptr.IsReadonly || DstTy.IsConstQual;
                return Finish(ComptimeValue::makePointer(Cast.type(), std::move(Ptr)));
            }

        case hir::HirCastKind::ClassPtrOrRefUpcast:
            {
                auto Val = evalValueInFrame(FrameIdx, Cast.Operand);
                if (!Val)
                {
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                ConstPtrVal Ptr = toConstPtr(*Val);
                if (Ptr.isNull())
                {
                    return Finish(ComptimeValue::makeNullPtr(Cast.type()));
                }
                Ptr.StaticClassViewType = DstTy.ElementType;
                Ptr.IsReadonly = Ptr.IsReadonly || DstTy.IsConstQual;
                return Finish(ComptimeValue::makePointer(Cast.type(), std::move(Ptr)));
            }

        case hir::HirCastKind::ClassValueSliceCopy:
            {
                auto Place = evalPlace(FrameIdx, Cast.Operand, false);
                if (!Place)
                {
                    return failDiag<EvalResult>(Place.error());
                }
                ConstPtrVal To;
                if (const auto* Dest = std::get_if<ConstPtrVal>(&Destination))
                {
                    To = *Dest;
                }
                else
                {
                    To = Ledger.makeRootPtr(Ledger.allocateLocalSlot(Cast.type(), false, Src, Spn), false);
                }
                if (auto Err = runCopyValue(FrameIdx, *Place, To, Cast.type(), false, ComptimeValue::InvalidIndex, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{To}};
            }

        case hir::HirCastKind::DynamicTypeTestIs:
        case hir::HirCastKind::DynamicCastPtr:
            {
                auto Val = evalValueInFrame(FrameIdx, Cast.Operand);
                if (!Val)
                {
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                hir::TypeId DynamicTy = Cast.Operand->type();
                ConstPtrVal Ptr;
                if (SrcTy.Kind == hir::SemTypeKind::Pointer || SrcTy.Kind == hir::SemTypeKind::Reference)
                {
                    Ptr = toConstPtr(*Val);
                    if (Ptr.isNull())
                    {
                        if (Cast.CastKind == hir::HirCastKind::DynamicTypeTestIs)
                        {
                            return Finish(ComptimeValue::makeBool(Cast.type(), false));
                        }
                        return Finish(ComptimeValue::makeNullPtr(Cast.type()));
                    }
                    if (const auto Err = Ledger.validateBorrowChain(Ptr, Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                    DynamicTy = Ledger.dynamicClassTypeAt(Ptr).value_or(Ptr.InterfaceImplType.valid() ? Ptr.InterfaceImplType : SrcTy.ElementType);
                }
                else if (Val->DynamicClassType.valid())
                {
                    DynamicTy = Val->DynamicClassType;
                }
                const hir::TypeId Goal = Cast.CastKind == hir::HirCastKind::DynamicTypeTestIs ? Cast.TestedTargetType : DstTy.ElementType;
                const bool Matches = DynamicTy == Goal || Session.isDerivedOrSameClass(DynamicTy, Goal) || Session.implementsInterface(DynamicTy, Goal);
                if (Cast.CastKind == hir::HirCastKind::DynamicTypeTestIs)
                {
                    return Finish(ComptimeValue::makeBool(Cast.type(), Matches));
                }
                if (!Matches)
                {
                    return Finish(ComptimeValue::makeNullPtr(Cast.type()));
                }
                if (hir::hasTypeFlag(Session.typeTable().get(Goal).Flags, hir::TypeFlags::IsInterface))
                {
                    auto View = Ledger.bindInterfaceView(Ptr, DynamicTy, Goal, DstTy.IsConstQual, Src, Spn);
                    if (!View)
                    {
                        return failDiag<EvalResult>(View.error());
                    }
                    return Finish(ComptimeValue::makePointer(Cast.type(), std::move(*View)));
                }
                Ptr.TargetInterfaceType = {};
                Ptr.StaticClassViewType = Goal;
                Ptr.IsReadonly = Ptr.IsReadonly || DstTy.IsConstQual;
                return Finish(ComptimeValue::makePointer(Cast.type(), std::move(Ptr)));
            }

        case hir::HirCastKind::EraseClosureToFuncValue:
            {
                const auto ClosureTy = Cast.Operand->type();
                ConstPtrVal Entry;
                Entry.Origin = PtrOriginKind::FunctionSym;
                Entry.ClosureEntry = ComptimeClosureEntry{ClosureTy, Cast.type()};
                const auto Storage = Session.layoutTable().closureStorageMode(ClosureTy);
                if (Storage == hir::ClosureStorageMode::ZeroCapture)
                {
                    auto Source = evalValueInFrame(FrameIdx, Cast.Operand);
                    INK_RETURN_IF(!Source, propagateError<EvalResult>(std::move(Source.error())));
                    return Finish(ComptimeValue::makeFuncValue(Cast.type(), Entry));
                }
                const bool Inline = Storage == hir::ClosureStorageMode::Inline;
                std::uint32_t Id;
                if (Inline)
                {
                    Id = Ledger.allocateLocalSlot(ClosureTy, false, Src, Spn);
                }
                else
                {
                    auto Alloc = Ledger.allocateHeapBlock(ComptimeAllocKind::ClosureEnv, ClosureTy, 1U, Src, Spn);
                    INK_RETURN_IF(!Alloc, failDiag<EvalResult>(Alloc.error()));
                    Id = *Alloc;
                }
                const auto EnvPtr = Ledger.makeRootPtr(Id, false);
                auto Init = initializeValue(FrameIdx, Cast.Operand, EnvPtr, Src, Spn);
                if (!Init)
                {
                    if (Inline)
                    {
                        static_cast<void>(Ledger.releaseLocalSlot(Id, Src, Spn));
                    }
                    else
                    {
                        static_cast<void>(Ledger.freeHeapBlock(Id, ComptimeAllocKind::ClosureEnv, Src, Spn));
                    }
                    return Init;
                }
                if (Inline)
                {
                    auto Env = Ledger.readAt(EnvPtr, ClosureTy, Session.constValPool(), Src, Spn);
                    static_cast<void>(Ledger.releaseLocalSlot(Id, Src, Spn));
                    INK_RETURN_IF(!Env, failDiag<EvalResult>(Env.error()));
                    return Finish(ComptimeValue::makeFuncValue(Cast.type(), Entry, ConstPtrVal::makeNull(true), std::make_shared<ComptimeValue>(std::move(*Env))));
                }
                return Finish(ComptimeValue::makeFuncValue(Cast.type(), Entry, EnvPtr));
            }

        case hir::HirCastKind::ClosureToFuncPtr:
            {
                auto Closure = evalValueInFrame(FrameIdx, Cast.Operand);
                INK_RETURN_IF(!Closure, propagateError<EvalResult>(std::move(Closure.error())));
                return Finish(ComptimeValue::makeClosureEntry(Cast.type(), Cast.Operand->type(), Cast.type()));
            }

        case hir::HirCastKind::FuncNameToFuncValue:
        case hir::HirCastKind::FuncPtrToFuncValue:
            {
                auto Val = evalValueInFrame(FrameIdx, Cast.Operand);
                if (!Val)
                {
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                ConstPtrVal Entry = toConstPtr(*Val);
                if (Cast.CastKind == hir::HirCastKind::FuncPtrToFuncValue && Entry.isNull())
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeNullFuncPtr>(Src, Spn));
                }
                return Finish(ComptimeValue::makeFuncValue(Cast.type(), std::move(Entry)));
            }

        case hir::HirCastKind::ImplicitAddConst:
            {
                auto Val = evalValueInFrame(FrameIdx, Cast.Operand);
                if (!Val)
                {
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                if (Val->Kind == ComptimeValueKind::NullPtr)
                {
                    return Finish(ComptimeValue::makeNullPtr(Cast.type()));
                }
                if (Val->Kind == ComptimeValueKind::Pointer)
                {
                    Val->Type = Cast.type();
                    Val->PtrPayload.IsReadonly = true;
                    return Finish(std::move(*Val));
                }
                if (Val->Kind == ComptimeValueKind::SliceView)
                {
                    Val->Type = Cast.type();
                    Val->PtrPayload.IsReadonly = true;
                    return Finish(std::move(*Val));
                }
                if (Val->Kind == ComptimeValueKind::StaticGlobalAddr)
                {
                    const auto A = Val->globalAddrValue();
                    return Finish(ComptimeValue::makeGlobalAddr(Cast.type(), A.GlobalDef, A.HostInstance, A.ByteOffset));
                }
                if (Val->Kind == ComptimeValueKind::StaticGlobalSlice)
                {
                    const auto S = Val->globalSliceValue();
                    return Finish(ComptimeValue::makeGlobalSlice(Cast.type(), S.GlobalDef, S.HostInstance, S.Length, S.Offset));
                }
                Val->Type = Cast.type();
                return Finish(std::move(*Val));
            }

        default:
            break;
        }

        // Scalar numeric / char / bool / enum / bitCast conversions.
        auto Val = evalValueInFrame(FrameIdx, Cast.Operand);
        if (!Val)
        {
            return propagateError<EvalResult>(std::move(Val.error()));
        }
        if (auto Converted = applyScalarCast(Session.typeTable(), Cast.CastKind, Cast.Operand->type(), Cast.type(), *Val))
        {
            return Finish(std::move(*Converted));
        }
        return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Src, Spn, "evalCastExpr", "unsupported cast"));
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::initializeValue(std::size_t FrameIdx, const hir::HirExpr* Arg, const ConstPtrVal& To, core::SourceId Src, core::SourceRange Spn)
    {
        if (Arg->category() != hir::PlaceCategory::Rvalue)
        {
            auto From = evalPlace(FrameIdx, Arg, false);
            INK_RETURN_IF(!From, failDiag<EvalResult>(From.error()));
            if (auto Err = runCopyValue(FrameIdx, *From, To, Arg->type(), false, ComptimeValue::InvalidIndex, Src, Spn))
            {
                return failDiag<EvalResult>(*Err);
            }
            return EvalResult{InitializedDestination{To}};
        }
        auto Val = evalExprInFrame(FrameIdx, Arg, To);
        INK_RETURN_IF(!Val, Val);
        if (auto* Direct = std::get_if<ComptimeValue>(&*Val))
        {
            if (auto Err = Ledger.writeAt(To, std::move(*Direct), false, Src, Spn))
            {
                return failDiag<EvalResult>(*Err);
            }
        }
        return EvalResult{InitializedDestination{To}};
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalConstructExpr(std::size_t FrameIdx, const hir::HirConstructExpr& Ctor, EvalDestination Destination)
    {
        const auto Src = Ctor.source();
        const auto Spn = Ctor.span();
        const hir::TypeId TargetType = Ctor.Plan.ConstructedType.valid() ? Ctor.Plan.ConstructedType : Ctor.type();
        const auto& TypeInfo = Session.typeTable().get(TargetType);

        // Resolve optional explicit destination (or slot from Ctor.Destination).
        std::optional<ConstPtrVal> DestPtr;
        if (const auto* ExplicitDest = std::get_if<ConstPtrVal>(&Destination))
        {
            DestPtr = *ExplicitDest;
        }
        else if (const auto* Pending = std::get_if<PendingAssignmentDestination>(&Destination))
        {
            if (Ctor.Plan.InitKind != hir::ConstructInitKind::UserConstructorCall && Ctor.Plan.InitKind != hir::ConstructInitKind::DirectValueInit)
            {
                DestPtr = selectAssignmentDestination(FrameIdx, *Pending);
            }
        }
        else if (Ctor.Destination.isSlot())
        {
            const auto SlotId = Ctor.Destination.slotId();
            auto AllocId = CallStack[FrameIdx].LocalSlotAllocIds[SlotId.Index];
            if (AllocId == ComptimeValue::InvalidIndex)
            {
                AllocId = Ledger.allocateLocalSlot(TargetType, false, Src, Spn);
                CallStack[FrameIdx].LocalSlotAllocIds[SlotId.Index] = AllocId;
                CallStack[FrameIdx].OwnsLocalAllocation[SlotId.Index] = true;
            }
            DestPtr = Ledger.makeRootPtr(AllocId, false);
        }
        else if (Ctor.Destination.isPlace())
        {
            auto P = evalPlace(FrameIdx, Ctor.Destination.placeExpr(), false);
            if (!P)
            {
                return failDiag<EvalResult>(P.error());
            }
            DestPtr = std::move(*P);
        }

        // Array construction (Elements / Repeat / ElementDefault) with exact [v; N] semantics!
        if (Ctor.Plan.InitKind == hir::ConstructInitKind::ArrayElementsOrRepeat)
        {
            const std::uint64_t Count = TypeInfo.ArrayCount;
            const hir::TypeId ElemType = TypeInfo.ElementType;
            std::optional<std::uint32_t> TempArrayAlloc;
            if (!DestPtr && Count > 0U && hir::requiresInPlaceStorage(Session.typeTable(), Session.layoutTable(), TargetType))
            {
                TempArrayAlloc = Ledger.allocateLocalSlot(TargetType, false, Src, Spn);
                DestPtr = Ledger.makeRootPtr(*TempArrayAlloc, false);
            }

            if (Ctor.ArrayMode == hir::ConstructArrayMode::Repeat)
            {
                const hir::HirExpr* SourceExpr = !Ctor.OrderedEvalArgs.empty() ? Ctor.OrderedEvalArgs.front() : nullptr;
                if (Count == 0U)
                {
                    // [sideEffect(); 0]: evaluate operand once; if rvalue, drop immediately!
                    if (SourceExpr)
                    {
                        if (SourceExpr->category() != hir::PlaceCategory::Rvalue)
                        {
                            auto P = evalPlace(FrameIdx, SourceExpr, false);
                            if (!P)
                            {
                                return failDiag<EvalResult>(P.error());
                            }
                        }
                        else
                        {
                            const auto TempAlloc = Ledger.allocateLocalSlot(ElemType, false, Src, Spn);
                            ConstPtrVal TempPtr = Ledger.makeRootPtr(TempAlloc, false);
                            auto Val = evalExprInFrame(FrameIdx, SourceExpr, TempPtr);
                            if (!Val)
                            {
                                static_cast<void>(Ledger.releaseLocalSlot(TempAlloc, Src, Spn));
                                return Val;
                            }
                            if (auto* Direct = std::get_if<ComptimeValue>(&*Val))
                            {
                                static_cast<void>(Ledger.writeAt(TempPtr, std::move(*Direct), false, Src, Spn));
                            }
                            if (Ledger.isSlotInitialized(TempPtr))
                            {
                                if (auto Err = runDropInPlace(FrameIdx, TempPtr, ElemType, true, Src, Spn))
                                {
                                    static_cast<void>(Ledger.releaseLocalSlot(TempAlloc, Src, Spn));
                                    return failDiag<EvalResult>(*Err);
                                }
                            }
                            static_cast<void>(Ledger.releaseLocalSlot(TempAlloc, Src, Spn));
                        }
                    }
                    ComptimeValue Empty = ComptimeValue::makeAggregate(TargetType, {});
                    if (DestPtr)
                    {
                        if (auto Err = Ledger.writeAt(*DestPtr, std::move(Empty), false, Src, Spn))
                        {
                            return failDiag<EvalResult>(*Err);
                        }
                        return EvalResult{InitializedDestination{*DestPtr}};
                    }
                    return EvalResult{std::move(Empty)};
                }

                if (Count == 1U && SourceExpr && SourceExpr->category() == hir::PlaceCategory::Rvalue)
                {
                    // Charge the single element write, even when no copy is needed.
                    if (auto Err = stepAndCheckBudget(Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                    if (DestPtr)
                    {
                        auto Elem0 = Ledger.projectIndex(*DestPtr, TargetType, 0U, Count, false, false, Src, Spn);
                        if (!Elem0)
                        {
                            return failDiag<EvalResult>(Elem0.error());
                        }
                        auto Val = evalExprInFrame(FrameIdx, SourceExpr, *Elem0);
                        if (!Val)
                        {
                            return Val;
                        }
                        if (auto* Direct = std::get_if<ComptimeValue>(&*Val))
                        {
                            if (auto Err = Ledger.writeAt(*Elem0, std::move(*Direct), false, Src, Spn))
                            {
                                return failDiag<EvalResult>(*Err);
                            }
                        }
                        return EvalResult{InitializedDestination{*DestPtr}};
                    }
                    auto Val = evalValueInFrame(FrameIdx, SourceExpr);
                    if (!Val)
                    {
                        return propagateError<EvalResult>(std::move(Val.error()));
                    }
                    return EvalResult{ComptimeValue::makeRepeatedArray(TargetType, std::move(*Val))};
                }

                // N >= 2 or lvalue N == 1: evaluate source once, copy N times (never moving on last copy), then drop rvalue temp.
                std::optional<std::uint32_t> RvalueTempAlloc;
                ConstPtrVal SrcPtr;
                if (SourceExpr->category() != hir::PlaceCategory::Rvalue)
                {
                    auto P = evalPlace(FrameIdx, SourceExpr, false);
                    if (!P)
                    {
                        return failDiag<EvalResult>(P.error());
                    }
                    SrcPtr = std::move(*P);
                }
                else
                {
                    RvalueTempAlloc = Ledger.allocateLocalSlot(ElemType, false, Src, Spn);
                    SrcPtr = Ledger.makeRootPtr(*RvalueTempAlloc, false);
                    auto Val = evalExprInFrame(FrameIdx, SourceExpr, SrcPtr);
                    if (!Val)
                    {
                        static_cast<void>(Ledger.releaseLocalSlot(*RvalueTempAlloc, Src, Spn));
                        return Val;
                    }
                    if (auto* Direct = std::get_if<ComptimeValue>(&*Val))
                    {
                        static_cast<void>(Ledger.writeAt(SrcPtr, std::move(*Direct), false, Src, Spn));
                    }
                }

                // Bulk step budget check for large trivial repeats; compact representation if no dest and trivial copy.
                const auto* ElemInfo = Session.layoutTable().findNominalInfo(ElemType);
                const bool TrivialCopy = (!ElemInfo || !ElemInfo->HasUserCopyCtor) && hir::hasTypeFlag(Session.typeTable().get(ElemType).Flags, hir::TypeFlags::HasTrivialDrop);
                if (!DestPtr && TrivialCopy && Count > 0U)
                {
                    if (auto Err = stepAndCheckBudget(Src, Spn, Count))
                    {
                        if (RvalueTempAlloc)
                        {
                            static_cast<void>(Ledger.releaseLocalSlot(*RvalueTempAlloc, Src, Spn));
                        }
                        return failDiag<EvalResult>(*Err);
                    }
                    auto ElemSnap = Ledger.readAt(SrcPtr, ElemType, Session.constValPool(), Src, Spn);
                    if (RvalueTempAlloc)
                    {
                        static_cast<void>(Ledger.releaseLocalSlot(*RvalueTempAlloc, Src, Spn));
                    }
                    if (!ElemSnap)
                    {
                        return failDiag<EvalResult>(ElemSnap.error());
                    }
                    return EvalResult{ComptimeValue::makeRepeatedArray(TargetType, std::move(*ElemSnap))};
                }

                std::vector<ComptimeValue> BuiltElems;
                if (!DestPtr)
                {
                    BuiltElems.reserve(static_cast<std::size_t>(Count));
                }
                for (std::uint64_t I = 0U; I < Count; ++I)
                {
                    if (DestPtr)
                    {
                        auto DstElem = Ledger.projectIndex(*DestPtr, TargetType, I, Count, false, false, Src, Spn);
                        if (!DstElem)
                        {
                            return failDiag<EvalResult>(DstElem.error());
                        }
                        if (auto Err = runCopyValue(FrameIdx, SrcPtr, *DstElem, ElemType, false, ComptimeValue::InvalidIndex, Src, Spn))
                        {
                            if (RvalueTempAlloc)
                            {
                                static_cast<void>(runDropInPlace(FrameIdx, SrcPtr, ElemType, true, Src, Spn));
                                static_cast<void>(Ledger.releaseLocalSlot(*RvalueTempAlloc, Src, Spn));
                            }
                            return failDiag<EvalResult>(*Err);
                        }
                    }
                    else
                    {
                        const auto SlotAlloc = Ledger.allocateLocalSlot(ElemType, false, Src, Spn);
                        ConstPtrVal SlotPtr = Ledger.makeRootPtr(SlotAlloc, false);
                        if (auto Err = runCopyValue(FrameIdx, SrcPtr, SlotPtr, ElemType, false, ComptimeValue::InvalidIndex, Src, Spn))
                        {
                            static_cast<void>(Ledger.releaseLocalSlot(SlotAlloc, Src, Spn));
                            return failDiag<EvalResult>(*Err);
                        }
                        auto Snap = Ledger.readAt(SlotPtr, ElemType, Session.constValPool(), Src, Spn);
                        static_cast<void>(Ledger.releaseLocalSlot(SlotAlloc, Src, Spn));
                        if (!Snap)
                        {
                            return failDiag<EvalResult>(Snap.error());
                        }
                        BuiltElems.push_back(std::move(*Snap));
                    }
                }
                if (RvalueTempAlloc)
                {
                    if (Ledger.isSlotInitialized(SrcPtr))
                    {
                        if (auto Err = runDropInPlace(FrameIdx, SrcPtr, ElemType, true, Src, Spn))
                        {
                            static_cast<void>(Ledger.releaseLocalSlot(*RvalueTempAlloc, Src, Spn));
                            return failDiag<EvalResult>(*Err);
                        }
                    }
                    static_cast<void>(Ledger.releaseLocalSlot(*RvalueTempAlloc, Src, Spn));
                }
                if (DestPtr)
                {
                    return EvalResult{InitializedDestination{*DestPtr}};
                }
                return EvalResult{ComptimeValue::makeAggregate(TargetType, std::move(BuiltElems))};
            }

            // Default initialization, individual elements and spreads all construct in the final element slots.
            if (!DestPtr)
            {
                DestPtr = Ledger.makeRootPtr(Ledger.allocateLocalSlot(TargetType, false, Src, Spn), false);
            }
            const bool Defaults = Ctor.ArrayMode == hir::ConstructArrayMode::ElementDefault;
            const std::uint64_t ItemCount = Defaults ? Count : Ctor.OrderedEvalArgs.size();
            for (std::uint64_t I = 0U; I < ItemCount; ++I)
            {
                const auto* Arg = Ctor.OrderedEvalArgs[Defaults ? 0U : I];
                const auto Part = Ctor.ArrayProjections.empty() ? hir::HirArrayProjection{I, 1U, false, std::nullopt} : Ctor.ArrayProjections[I];
                if (!Part.IsSpread)
                {
                    auto To = Ledger.projectIndex(*DestPtr, TargetType, Part.FirstElement, Count, false, false, Src, Spn);
                    INK_RETURN_IF(!To, failDiag<EvalResult>(To.error()));
                    auto Done = initializeValue(FrameIdx, Arg, *To, Src, Spn);
                    INK_RETURN_IF(!Done, Done);
                    continue;
                }

                auto From = evalPlace(FrameIdx, Arg, false);
                INK_RETURN_IF(!From, failDiag<EvalResult>(From.error()));
                const auto SourceElement = Session.typeTable().get(Arg->type()).ElementType;
                for (std::uint64_t J = 0U; J < Part.Length; ++J)
                {
                    auto Item = Ledger.projectIndex(*From, Arg->type(), J, Part.Length, false, false, Src, Spn);
                    INK_RETURN_IF(!Item, failDiag<EvalResult>(Item.error()));
                    auto To = Ledger.projectIndex(*DestPtr, TargetType, Part.FirstElement + J, Count, false, false, Src, Spn);
                    INK_RETURN_IF(!To, failDiag<EvalResult>(To.error()));
                    if (Arg->category() != hir::PlaceCategory::Rvalue && !Part.ElementCast)
                    {
                        if (auto Err = runCopyValue(FrameIdx, *Item, *To, ElemType, false, ComptimeValue::InvalidIndex, Src, Spn))
                        {
                            return failDiag<EvalResult>(*Err);
                        }
                        continue;
                    }
                    if (auto Err = stepAndCheckBudget(Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                    auto Value = Part.ElementCast == hir::HirCastKind::ArrayToSliceView ? arraySliceView(*Item, SourceElement, ElemType, Src, Spn) : Ledger.readAt(*Item, SourceElement, Session.constValPool(), Src, Spn);
                    INK_RETURN_IF(!Value, failDiag<EvalResult>(Value.error()));
                    Value->Type = ElemType;
                    if (auto Err = Ledger.writeAt(*To, std::move(*Value), false, Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                }
            }
            if (Count == 0U)
            {
                if (auto Err = Ledger.writeAt(*DestPtr, ComptimeValue::makeAggregate(TargetType, {}), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
            }
            return EvalResult{InitializedDestination{*DestPtr}};
        }

        std::vector<std::uint32_t> EvalToParam(Ctor.OrderedEvalArgs.size());
        if (!hir::invertArgumentMapping(Ctor.ParamToEvalOrderMap, EvalToParam))
        {
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Src, Spn, "evalConstructExpr", "invalid argument mapping"));
        }

        const auto CompleteConstruction = [&]() -> ExpansionResult<EvalResult>
        {
            if (Ctor.Plan.InstallTargetVptr || hir::hasTypeFlag(TypeInfo.Flags, hir::TypeFlags::IsClass))
            {
                static_cast<void>(Ledger.installClassVptr(*DestPtr, TargetType, Src, Spn));
            }
            for (const auto& Hook : Ctor.Plan.InitHooksToRun)
            {
                std::optional<core::Diagnostic> HookErr;
                const auto* HookBody = resolveAndCheckBody(Hook.MethodDef, Hook.InstanceKey, Src, Spn, HookErr);
                if (!HookBody)
                {
                    return failDiag<EvalResult>(HookErr.value_or(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, protocolName(ProtocolMethod::Init))));
                }
                std::vector<PreparedArgument> HookArgs;
                for (const auto& Slot : HookBody->LocalSlots)
                {
                    if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                    {
                        ConstPtrVal SelfRef = *DestPtr;
                        SelfRef.IsReadonly = false;
                        HookArgs.push_back(PreparedArgument{Slot.Id, SelfRef, false, ComptimeValue::InvalidIndex});
                        break;
                    }
                }
                auto HookRes = invokeFunction(HookBody, std::move(HookArgs), Src, Spn, std::nullopt);
                if (!HookRes)
                {
                    return HookRes;
                }
            }
            return EvalResult{InitializedDestination{*DestPtr}};
        };

        // User constructor call.
        if (Ctor.Plan.InitKind == hir::ConstructInitKind::UserConstructorCall)
        {
            std::optional<core::Diagnostic> BodyErr;
            const auto* Body = resolveAndCheckBody(Ctor.Plan.SelectedCtorOrCopy.MethodDef, Ctor.Plan.SelectedCtorOrCopy.InstanceKey, Src, Spn, BodyErr);
            if (!Body)
            {
                return failDiag<EvalResult>(BodyErr.value_or(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, protocolName(ProtocolMethod::Construct))));
            }
            std::vector<PreparedArgument> CtorArgs;
            std::vector<hir::LocalSlotId> ParamSlots;
            hir::LocalSlotId RecvSlot;
            for (const auto& Slot : Body->LocalSlots)
            {
                if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
                {
                    RecvSlot = Slot.Id;
                }
                else if (Slot.Kind == hir::LocalSlotKind::Param)
                {
                    ParamSlots.push_back(Slot.Id);
                }
            }
            for (std::size_t I = 0U; I < Ctor.OrderedEvalArgs.size(); ++I)
            {
                const std::uint32_t ParamIdx = EvalToParam[I];
                if (ParamIdx >= ParamSlots.size())
                {
                    continue;
                }
                const auto& ParamSlot = Body->LocalSlots[ParamSlots[ParamIdx].Index];
                if (ParamSlot.IsReferenceBinding)
                {
                    auto Val = evalValueInFrame(FrameIdx, Ctor.OrderedEvalArgs[I]);
                    if (!Val)
                    {
                        cleanupUncommittedArgs(CtorArgs);
                        return propagateError<EvalResult>(std::move(Val.error()));
                    }
                    CtorArgs.push_back(PreparedArgument{ParamSlot.Id, toConstPtr(*Val), false, ComptimeValue::InvalidIndex});
                }
                else
                {
                    const auto ArgAlloc = Ledger.allocateLocalSlot(ParamSlot.Type, false, Src, Spn);
                    ConstPtrVal ArgPtr = Ledger.makeRootPtr(ArgAlloc, false);
                    auto Val = evalExprInFrame(FrameIdx, Ctor.OrderedEvalArgs[I], ArgPtr);
                    if (!Val)
                    {
                        static_cast<void>(Ledger.releaseLocalSlot(ArgAlloc, Src, Spn));
                        cleanupUncommittedArgs(CtorArgs);
                        return Val;
                    }
                    if (auto* Direct = std::get_if<ComptimeValue>(&*Val))
                    {
                        static_cast<void>(Ledger.writeAt(ArgPtr, std::move(*Direct), false, Src, Spn));
                    }
                    CtorArgs.push_back(PreparedArgument{ParamSlot.Id, InitializedDestination{ArgPtr}, true, ArgAlloc});
                }
            }

            if (const auto* Pending = std::get_if<PendingAssignmentDestination>(&Destination))
            {
                DestPtr = selectAssignmentDestination(FrameIdx, *Pending);
            }
            if (!DestPtr)
            {
                DestPtr = Ledger.makeRootPtr(Ledger.allocateLocalSlot(TargetType, false, Src, Spn), false);
            }
            if (RecvSlot.valid())
            {
                ConstPtrVal SelfRef = *DestPtr;
                SelfRef.IsReadonly = false;
                CtorArgs.insert(CtorArgs.begin(), PreparedArgument{RecvSlot, SelfRef, false, ComptimeValue::InvalidIndex});
            }
            static_cast<void>(Ledger.setUnderStage1Construction(*DestPtr, true, Src, Spn));
            auto Res = invokeFunction(Body, std::move(CtorArgs), Src, Spn, std::nullopt);
            if (!Res)
            {
                return Res;
            }
            static_cast<void>(Ledger.setUnderStage1Construction(*DestPtr, false, Src, Spn));
            return CompleteConstruction();
        }

        // User copy constructor call or synthesized memberwise copy.
        if (Ctor.Plan.InitKind == hir::ConstructInitKind::UserCopyCtorCall || Ctor.Plan.InitKind == hir::ConstructInitKind::SynthesizedMemberwiseCopy)
        {
            const hir::HirExpr* SrcExpr = !Ctor.OrderedEvalArgs.empty() ? Ctor.OrderedEvalArgs.front() : nullptr;
            if (!SrcExpr)
            {
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaIceComptimeLedgerCorruption>(Src, Spn, "evalConstructExpr", "missing copy source"));
            }
            auto SrcPlace = evalPlace(FrameIdx, SrcExpr, false);
            if (!SrcPlace)
            {
                return failDiag<EvalResult>(SrcPlace.error());
            }
            if (!DestPtr)
            {
                const auto AllocId = Ledger.allocateLocalSlot(TargetType, false, Src, Spn);
                DestPtr = Ledger.makeRootPtr(AllocId, false);
            }
            const bool IsBase = Ctor.Plan.TargetKind == hir::ConstructTargetKind::BaseSubobject;
            if (auto Err = runCopyValue(FrameIdx, *SrcPlace, *DestPtr, TargetType, IsBase, DestPtr->AllocOrBlobId, Src, Spn))
            {
                return failDiag<EvalResult>(*Err);
            }
            return EvalResult{InitializedDestination{*DestPtr}};
        }

        // ActiveUnionField.
        if (Ctor.Plan.InitKind == hir::ConstructInitKind::ActiveUnionField)
        {
            const std::uint32_t ActiveIdx = Ctor.Plan.ActiveUnionFieldIndex;
            const auto* Info = Session.layoutTable().findNominalInfo(TargetType);
            const hir::TypeId FieldType = (Info && ActiveIdx < Info->Fields.size()) ? Info->Fields[ActiveIdx].FieldType : hir::TypeId{};
            if (!Ctor.OrderedEvalArgs.empty())
            {
                auto Val = evalValueInFrame(FrameIdx, Ctor.OrderedEvalArgs.front());
                if (!Val)
                {
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                ComptimeValue U = ComptimeValue::makeUnion(TargetType, ActiveIdx, std::move(*Val));
                if (DestPtr)
                {
                    if (auto Err = Ledger.writeAt(*DestPtr, std::move(U), false, Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                    return EvalResult{InitializedDestination{*DestPtr}};
                }
                return EvalResult{std::move(U)};
            }
            ComptimeValue U = ComptimeValue::makeUnion(TargetType, ActiveIdx, ComptimeValue::makeUninitialized(FieldType));
            if (DestPtr)
            {
                static_cast<void>(Ledger.writeAt(*DestPtr, std::move(U), false, Src, Spn));
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(U)};
        }

        // DirectValueInit.
        if (Ctor.Plan.InitKind == hir::ConstructInitKind::DirectValueInit && !Ctor.OrderedEvalArgs.empty())
        {
            return evalExprInFrame(FrameIdx, Ctor.OrderedEvalArgs.front(), DestPtr ? EvalDestination{*DestPtr} : std::move(Destination));
        }

        // AggregateFieldList (structs, tuples, classes without user ctor).
        if (!DestPtr && (!Ctor.Plan.InitHooksToRun.empty() || Ctor.Plan.InstallTargetVptr))
        {
            DestPtr = Ledger.makeRootPtr(Ledger.allocateLocalSlot(TargetType, false, Src, Spn), false);
        }
        const auto* Info = Session.layoutTable().findNominalInfo(TargetType);
        const std::size_t FieldCount = TypeInfo.Kind == hir::SemTypeKind::Tuple ? TypeInfo.TupleElements.size() : (Info ? Info->Fields.size() : Ctor.OrderedEvalArgs.size());
        if (DestPtr)
        {
            // Initialize target slot shell first so SelfNode fields observe final field addresses.
            std::vector<ComptimeValue> Placeholders;
            Placeholders.reserve(FieldCount);
            for (std::size_t I = 0U; I < FieldCount; ++I)
            {
                const hir::TypeId FT = TypeInfo.Kind == hir::SemTypeKind::Tuple ? TypeInfo.TupleElements[I] : (Info ? Info->Fields[I].FieldType : hir::TypeId{});
                Placeholders.push_back(ComptimeValue::makeUninitialized(FT));
            }
            ComptimeValue Shell = ComptimeValue::makeAggregate(TargetType, std::move(Placeholders));
            if (hir::hasTypeFlag(TypeInfo.Flags, hir::TypeFlags::IsClass))
            {
                Shell.DynamicClassType = TargetType;
            }
            if (auto Err = Ledger.writeAt(*DestPtr, std::move(Shell), false, Src, Spn))
            {
                return failDiag<EvalResult>(*Err);
            }
            for (std::size_t I = 0U; I < Ctor.OrderedEvalArgs.size(); ++I)
            {
                const std::uint32_t FieldIdx = EvalToParam[I];
                const hir::TypeId FT = TypeInfo.Kind == hir::SemTypeKind::Tuple ? TypeInfo.TupleElements[FieldIdx] : (Info && FieldIdx < Info->Fields.size() ? Info->Fields[FieldIdx].FieldType : Ctor.OrderedEvalArgs[I]->type());
                auto FieldPtr = Ledger.projectField(*DestPtr, TargetType, FieldIdx, FT, false, false, Src, Spn);
                if (!FieldPtr)
                {
                    return failDiag<EvalResult>(FieldPtr.error());
                }
                FieldPtr->IsReadonly = false;
                auto Val = evalExprInFrame(FrameIdx, Ctor.OrderedEvalArgs[I], *FieldPtr);
                if (!Val)
                {
                    return Val;
                }
                if (auto* Direct = std::get_if<ComptimeValue>(&*Val))
                {
                    if (auto Err = Ledger.writeAt(*FieldPtr, std::move(*Direct), false, Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                }
                if (Info && FieldIdx < Info->Fields.size() && Info->Fields[FieldIdx].IsConst)
                {
                    static_cast<void>(Ledger.setNodeReadonly(*FieldPtr, true, Src, Spn));
                }
            }
            Ledger.clearPendingOuterReady(DestPtr->AllocOrBlobId);
            return CompleteConstruction();
        }

        std::vector<ComptimeValue> Fields(FieldCount);
        for (std::size_t I = 0U; I < Ctor.OrderedEvalArgs.size(); ++I)
        {
            const std::uint32_t FieldIdx = EvalToParam[I];
            auto Val = evalValueInFrame(FrameIdx, Ctor.OrderedEvalArgs[I]);
            if (!Val)
            {
                return propagateError<EvalResult>(std::move(Val.error()));
            }
            if (FieldIdx < Fields.size())
            {
                Fields[FieldIdx] = std::move(*Val);
            }
        }
        ComptimeValue Agg = ComptimeValue::makeAggregate(TargetType, std::move(Fields));
        if (hir::hasTypeFlag(TypeInfo.Flags, hir::TypeFlags::IsClass))
        {
            Agg.DynamicClassType = TargetType;
        }
        return EvalResult{std::move(Agg)};
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalCallExpr(std::size_t FrameIdx, const hir::HirCallExpr& Call, EvalDestination Destination)
    {
        const auto Src = Call.source();
        const auto Spn = Call.span();

        if (const auto* Intrinsic = Call.intrinsicTarget())
        {
            return evalIntrinsicCall(FrameIdx, Call, *Intrinsic, std::move(Destination));
        }

        std::optional<ConstPtrVal> DestPtr;
        if (const auto* ExplicitDest = std::get_if<ConstPtrVal>(&Destination))
        {
            DestPtr = *ExplicitDest;
        }
        else if (!std::holds_alternative<PendingAssignmentDestination>(Destination) && Call.SretDestination.isSlot())
        {
            const auto SlotId = Call.SretDestination.slotId();
            auto AllocId = CallStack[FrameIdx].LocalSlotAllocIds[SlotId.Index];
            if (AllocId == ComptimeValue::InvalidIndex)
            {
                AllocId = Ledger.allocateLocalSlot(Call.type(), false, Src, Spn);
                CallStack[FrameIdx].LocalSlotAllocIds[SlotId.Index] = AllocId;
                CallStack[FrameIdx].OwnsLocalAllocation[SlotId.Index] = true;
            }
            DestPtr = Ledger.makeRootPtr(AllocId, false);
        }

        // Resolve callee / receiver in exact evaluation order.
        hir::DefId CalleeDef;
        const hir::MonomorphKey* CalleeInstance = nullptr;
        std::optional<ConstPtrVal> SavedReceiver;
        bool SavedReceiverOwned = false;
        std::optional<ConstPtrVal> SavedCalleePlace;
        std::optional<ComptimeValue> SavedSingleSlotPtr;
        std::optional<ComptimeValue> SavedClosureEnv;
        std::optional<ConstPtrVal> SavedClosureEnvPtr;
        std::shared_ptr<ComptimeValue> SavedInlineClosureEnvStorage;
        hir::TypeId SavedCalleePlaceType;

        if (const auto* Direct = Call.directTarget())
        {
            CalleeDef = Direct->Callee;
            CalleeInstance = Direct->Instance;
            if (Direct->Receiver)
            {
                auto RecvVal = evalValueInFrame(FrameIdx, Direct->Receiver);
                if (!RecvVal)
                {
                    return propagateError<EvalResult>(std::move(RecvVal.error()));
                }
                if (Session.typeTable().get(Direct->Receiver->type()).Kind == hir::SemTypeKind::Reference)
                {
                    SavedReceiver = toConstPtr(*RecvVal);
                }
                else
                {
                    const auto RecvAlloc = Ledger.allocateLocalSlot(Direct->Receiver->type(), false, Src, Spn);
                    ConstPtrVal RPtr = Ledger.makeRootPtr(RecvAlloc, false);
                    static_cast<void>(Ledger.writeAt(RPtr, std::move(*RecvVal), false, Src, Spn));
                    SavedReceiver = RPtr;
                    SavedReceiverOwned = true;
                }
            }
        }
        else if (const auto* Virt = Call.virtualTarget())
        {
            auto RecvVal = evalValueInFrame(FrameIdx, Virt->Receiver);
            if (!RecvVal)
            {
                return propagateError<EvalResult>(std::move(RecvVal.error()));
            }
            ConstPtrVal RecvPtr = toConstPtr(*RecvVal);
            if (auto Err = Ledger.validateBorrowChain(RecvPtr, Src, Spn))
            {
                return failDiag<EvalResult>(*Err);
            }
            SavedReceiver = RecvPtr;
            if (Virt->InterfaceType)
            {
                const hir::TypeId ImplTy = Ledger.dynamicClassTypeAt(RecvPtr).value_or(RecvPtr.InterfaceImplType);
                const auto* ITable = Session.layoutTable().findInterfaceTable(ImplTy, *Virt->InterfaceType);
                if (!ITable || Virt->SlotIndex >= ITable->MethodImplSlots.size())
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Src, Spn));
                }
                const auto& Entry = ITable->MethodImplSlots[Virt->SlotIndex].ImplMethod;
                CalleeDef = Entry.MethodDef;
                CalleeInstance = Entry.InstanceKey;
            }
            else
            {
                const hir::TypeId DynClass = Ledger.dynamicClassTypeAt(RecvPtr).value_or(Session.typeTable().get(Virt->Receiver->type()).ElementType);
                const auto* VTable = Session.layoutTable().findClassVTable(DynClass);
                if (!VTable || Virt->SlotIndex >= VTable->MethodSlots.size())
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeDanglingBorrow>(Src, Spn));
                }
                const auto& Entry = VTable->MethodSlots[Virt->SlotIndex];
                CalleeDef = Entry.MethodDef;
                CalleeInstance = Entry.InstanceKey;
            }
        }
        else if (const auto* Indirect = Call.indirectTarget())
        {
            if (Indirect->isSingleSlot())
            {
                // Single-slot func_ptr: capture entry before arguments, check null AFTER arguments.
                auto CalleeVal = evalValueInFrame(FrameIdx, Indirect->Callee);
                if (!CalleeVal)
                {
                    return propagateError<EvalResult>(std::move(CalleeVal.error()));
                }
                SavedSingleSlotPtr = std::move(*CalleeVal);
            }
            else if (Indirect->Callee->category() != hir::PlaceCategory::Rvalue && !Indirect->isExplicitCalleeMove())
            {
                // Two-slot Ink func: save callee place, reload entry+env AFTER argument binding!
                auto Place = evalPlace(FrameIdx, Indirect->Callee, false);
                if (!Place)
                {
                    return failDiag<EvalResult>(Place.error());
                }
                SavedCalleePlace = std::move(*Place);
            }
            else
            {
                auto CalleeVal = evalValueInFrame(FrameIdx, Indirect->Callee);
                if (!CalleeVal)
                {
                    return propagateError<EvalResult>(std::move(CalleeVal.error()));
                }
                SavedSingleSlotPtr = std::move(*CalleeVal);
            }
        }

        // Evaluate arguments in OrderedEvalArgs order into Owned/Ref prepared slots.
        std::vector<PreparedArgument> RawArgs;
        RawArgs.reserve(Call.OrderedEvalArgs.size());
        for (std::size_t I = 0U; I < Call.OrderedEvalArgs.size(); ++I)
        {
            const hir::HirExpr* ArgExpr = Call.OrderedEvalArgs[I];
            const auto& ArgTy = Session.typeTable().get(ArgExpr->type());
            if (ArgTy.Kind == hir::SemTypeKind::Reference)
            {
                auto Val = evalValueInFrame(FrameIdx, ArgExpr);
                if (!Val)
                {
                    cleanupUncommittedArgs(RawArgs);
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                RawArgs.push_back(PreparedArgument{{}, toConstPtr(*Val), false, ComptimeValue::InvalidIndex});
            }
            else
            {
                const auto ArgAlloc = Ledger.allocateLocalSlot(ArgExpr->type(), false, Src, Spn);
                ConstPtrVal ArgPtr = Ledger.makeRootPtr(ArgAlloc, false);
                auto Val = evalExprInFrame(FrameIdx, ArgExpr, ArgPtr);
                if (!Val)
                {
                    static_cast<void>(Ledger.releaseLocalSlot(ArgAlloc, Src, Spn));
                    cleanupUncommittedArgs(RawArgs);
                    return Val;
                }
                if (auto* Direct = std::get_if<ComptimeValue>(&*Val))
                {
                    static_cast<void>(Ledger.writeAt(ArgPtr, std::move(*Direct), false, Src, Spn));
                }
                RawArgs.push_back(PreparedArgument{{}, InitializedDestination{ArgPtr}, true, ArgAlloc});
            }
        }

        // Now resolve indirect callee entry (and check null func_ptr -> INK-S0929) AFTER arguments are bound.
        if (const auto* Indirect = Call.indirectTarget())
        {
            ComptimeValue CalleeVal;
            if (SavedCalleePlace)
            {
                SavedCalleePlaceType = Indirect->Callee->type();
                auto Reload = Ledger.readAt(*SavedCalleePlace, SavedCalleePlaceType, Session.constValPool(), Src, Spn);
                if (!Reload)
                {
                    cleanupUncommittedArgs(RawArgs);
                    return failDiag<EvalResult>(Reload.error());
                }
                CalleeVal = std::move(*Reload);
            }
            else if (SavedSingleSlotPtr)
            {
                CalleeVal = std::move(*SavedSingleSlotPtr);
            }
            const ConstPtrVal EntryPtr = toConstPtr(CalleeVal);
            if (EntryPtr.isNull())
            {
                cleanupUncommittedArgs(RawArgs);
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeNullFuncPtr>(Src, Spn));
            }
            if (EntryPtr.ClosureEntry)
            {
                const auto& ClosureTy = Session.typeTable().get(EntryPtr.ClosureEntry->ClosureType);
                CalleeDef = ClosureTy.NominalDef;
                CalleeInstance = ClosureTy.InstanceKey;
                if (CalleeVal.Kind == ComptimeValueKind::FuncValue)
                {
                    if (!CalleeVal.ClosureEnvPtr.isNull())
                    {
                        if (auto Err = Ledger.validateBorrowChain(CalleeVal.ClosureEnvPtr, Src, Spn))
                        {
                            cleanupUncommittedArgs(RawArgs);
                            return failDiag<EvalResult>(*Err);
                        }
                        SavedClosureEnvPtr = CalleeVal.ClosureEnvPtr;
                    }
                    else if (CalleeVal.InlineClosureEnv)
                    {
                        SavedClosureEnv = *CalleeVal.InlineClosureEnv;
                        SavedInlineClosureEnvStorage = CalleeVal.InlineClosureEnv;
                    }
                }
            }
            else if (EntryPtr.Origin == PtrOriginKind::FunctionSym)
            {
                CalleeDef = EntryPtr.TargetSymbolDef;
                CalleeInstance = EntryPtr.TargetInstance;
            }
            else
            {
                cleanupUncommittedArgs(RawArgs);
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeNullFuncPtr>(Src, Spn));
            }
        }

        // Handle std.builtin slice / mut_slice / string primary representation methods directly against
        // ComptimeValueKind::SliceView / String (including slices of comptime-only element types!).
        if (SavedReceiver && CalleeDef.valid())
        {
            if (const auto* CalleeHdr = Session.findLoadedDeclHeader(CalleeDef); CalleeHdr != nullptr && CalleeHdr->Kind == SemDeclKind::Method && CalleeHdr->OwnerDef.valid())
            {
                const auto OwnerWK = Session.wellKnownItems().identify(CalleeHdr->OwnerDef);
                if (const auto Op = WellKnownItems::identifyRepresentationMethod(Session, CalleeDef))
                {
                    const auto FinishBuiltinMethod = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
                    {
                        if (SavedReceiverOwned)
                        {
                            static_cast<void>(Ledger.releaseLocalSlot(SavedReceiver->AllocOrBlobId, Src, Spn));
                        }
                        if (DestPtr)
                        {
                            if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                            {
                                return failDiag<EvalResult>(*Err);
                            }
                            return EvalResult{InitializedDestination{*DestPtr}};
                        }
                        return EvalResult{std::move(Val)};
                    };
                    const hir::TypeId RecvType = Call.directTarget() && Call.directTarget()->Receiver ? (Session.typeTable().get(Call.directTarget()->Receiver->type()).Kind == hir::SemTypeKind::Reference ? Session.typeTable().get(Call.directTarget()->Receiver->type()).ElementType : Call.directTarget()->Receiver->type()) : hir::TypeId{};
                    auto RecvRead = Ledger.readAt(*SavedReceiver, RecvType, Session.constValPool(), Src, Spn);
                    if (!RecvRead)
                    {
                        if (SavedReceiverOwned)
                        {
                            static_cast<void>(Ledger.releaseLocalSlot(SavedReceiver->AllocOrBlobId, Src, Spn));
                        }
                        cleanupUncommittedArgs(RawArgs);
                        return failDiag<EvalResult>(RecvRead.error());
                    }
                    const auto USizeBits = static_cast<std::uint32_t>(Session.target().pointerWidth());
                    if ((OwnerWK == WellKnownItemKind::SliceType || OwnerWK == WellKnownItemKind::MutSliceType) && *Op == RepresentationMethod::Length)
                    {
                        std::uint64_t Len = 0U;
                        if (RecvRead->Kind == ComptimeValueKind::SliceView)
                        {
                            Len = RecvRead->SliceLen;
                        }
                        else if (RecvRead->Kind == ComptimeValueKind::StaticGlobalSlice)
                        {
                            Len = RecvRead->globalSliceValue().Length;
                        }
                        return FinishBuiltinMethod(ComptimeValue::makeUnsignedInt(Call.type(), *core::IntegerBits::fromUnsigned(USizeBits, Len)));
                    }
                    if ((OwnerWK == WellKnownItemKind::SliceType || OwnerWK == WellKnownItemKind::MutSliceType) && (*Op == RepresentationMethod::Pointer || *Op == RepresentationMethod::MutablePointer))
                    {
                        const bool WantConst = *Op == RepresentationMethod::Pointer;
                        if (RecvRead->Kind == ComptimeValueKind::SliceView)
                        {
                            if (RecvRead->SliceLen == 0U)
                            {
                                return FinishBuiltinMethod(ComptimeValue::makeNullPtr(Call.type()));
                            }
                            ConstPtrVal P = RecvRead->PtrPayload;
                            P.IsReadonly = WantConst || P.IsReadonly;
                            return FinishBuiltinMethod(ComptimeValue::makePointer(Call.type(), std::move(P)));
                        }
                        if (RecvRead->Kind == ComptimeValueKind::StaticGlobalSlice)
                        {
                            const auto S = RecvRead->globalSliceValue();
                            if (S.Length == 0U)
                            {
                                return FinishBuiltinMethod(ComptimeValue::makeNullPtr(Call.type()));
                            }
                            ConstPtrVal P;
                            P.Origin = PtrOriginKind::StaticGlobal;
                            P.TargetSymbolDef = S.GlobalDef;
                            P.TargetInstance = S.HostInstance;
                            P.Position.SlotIndex = S.Offset;
                            P.Position.ByteOffset = S.Offset * Ledger.byteSizeOfType(Session.typeTable().get(RecvType).ElementType).value_or(0U);
                            P.IsReadonly = WantConst;
                            return FinishBuiltinMethod(ComptimeValue::makePointer(Call.type(), std::move(P)));
                        }
                        return FinishBuiltinMethod(ComptimeValue::makeNullPtr(Call.type()));
                    }
                    if (OwnerWK == WellKnownItemKind::StringType && *Op == RepresentationMethod::Length)
                    {
                        std::string Bytes;
                        if (auto Err = materializeStringBytes(*RecvRead, Bytes, Src, Spn))
                        {
                            if (SavedReceiverOwned)
                            {
                                static_cast<void>(Ledger.releaseLocalSlot(SavedReceiver->AllocOrBlobId, Src, Spn));
                            }
                            cleanupUncommittedArgs(RawArgs);
                            return failDiag<EvalResult>(*Err);
                        }
                        return FinishBuiltinMethod(ComptimeValue::makeUnsignedInt(Call.type(), *core::IntegerBits::fromUnsigned(USizeBits, static_cast<std::uint64_t>(Bytes.size()))));
                    }
                    if (OwnerWK == WellKnownItemKind::StringType && *Op == RepresentationMethod::Bytes)
                    {
                        if (RecvRead->IsDynamicStringHeap && RecvRead->DynamicStringAllocId != ComptimeValue::InvalidIndex)
                        {
                            const auto* Blk = Ledger.findBlock(RecvRead->DynamicStringAllocId);
                            if (!Blk || Blk->Capacity == 0U)
                            {
                                return FinishBuiltinMethod(ComptimeValue::makeSliceView(Call.type(), ConstPtrVal::makeNull(true), 0U));
                            }
                            return FinishBuiltinMethod(ComptimeValue::makeSliceView(Call.type(), Ledger.makeRootPtr(RecvRead->DynamicStringAllocId, true), Blk->Capacity));
                        }
                        std::string Bytes;
                        if (auto Err = materializeStringBytes(*RecvRead, Bytes, Src, Spn))
                        {
                            if (SavedReceiverOwned)
                            {
                                static_cast<void>(Ledger.releaseLocalSlot(SavedReceiver->AllocOrBlobId, Src, Spn));
                            }
                            cleanupUncommittedArgs(RawArgs);
                            return failDiag<EvalResult>(*Err);
                        }
                        if (Bytes.empty())
                        {
                            return FinishBuiltinMethod(ComptimeValue::makeSliceView(Call.type(), ConstPtrVal::makeNull(true), 0U));
                        }
                        const auto BlobId = Session.constValPool().internReadonlyBytes(std::vector<std::uint8_t>(Bytes.begin(), Bytes.end()));
                        ConstPtrVal P;
                        P.Origin = PtrOriginKind::StaticReadonlyBytes;
                        P.AllocOrBlobId = BlobId;
                        P.IsReadonly = true;
                        return FinishBuiltinMethod(ComptimeValue::makeSliceView(Call.type(), std::move(P), static_cast<std::uint64_t>(Bytes.size())));
                    }
                }
            }
        }

        // Check callable eligibility BEFORE fetching/lowering the body!
        std::optional<core::Diagnostic> BodyErr;
        const auto* Body = resolveAndCheckBody(CalleeDef, CalleeInstance, Src, Spn, BodyErr);
        if (!Body)
        {
            cleanupUncommittedArgs(RawArgs);
            return failDiag<EvalResult>(BodyErr.value_or(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, declNameText(Session, CalleeDef))));
        }

        // Map evaluated arguments to target Body parameter slots.
        std::vector<hir::LocalSlotId> ParamSlots;
        hir::LocalSlotId RecvSlot;
        hir::LocalSlotId EnvSlot;
        for (const auto& Slot : Body->LocalSlots)
        {
            if (Slot.Kind == hir::LocalSlotKind::ReceiverSelf)
            {
                RecvSlot = Slot.Id;
            }
            else if (Slot.Kind == hir::LocalSlotKind::ClosureEnv)
            {
                EnvSlot = Slot.Id;
            }
            else if (Slot.Kind == hir::LocalSlotKind::Param)
            {
                ParamSlots.push_back(Slot.Id);
            }
        }

        std::vector<PreparedArgument> FinalArgs;
        if (RecvSlot.valid() && SavedReceiver)
        {
            const auto& RecvMeta = Body->LocalSlots[RecvSlot.Index];
            if (RecvMeta.IsReferenceBinding)
            {
                if (SavedReceiver->TargetInterfaceType.valid())
                {
                    // The caller validated the dynamic view before dispatch. A concrete
                    // implementation receives the underlying object, not that interface
                    // view on every field it projects from self.
                    const auto& ReceiverType = Session.typeTable().get(RecvMeta.Type);
                    const auto ObjectType = ReceiverType.Kind == hir::SemTypeKind::Reference ? ReceiverType.ElementType : RecvMeta.Type;
                    const auto& Object = Session.typeTable().get(ObjectType);
                    if (hir::hasTypeFlag(Object.Flags, hir::TypeFlags::IsInterface))
                    {
                        SavedReceiver->TargetInterfaceType = ObjectType;
                    }
                    else
                    {
                        SavedReceiver->TargetInterfaceType = {};
                        SavedReceiver->ExpectedInterfaceViewGeneration = 0U;
                        SavedReceiver->InterfaceImplType = {};
                        SavedReceiver->StaticClassViewType = hir::hasTypeFlag(Object.Flags, hir::TypeFlags::IsClass) ? ObjectType : hir::TypeId{};
                    }
                }
                FinalArgs.push_back(PreparedArgument{RecvSlot, *SavedReceiver, false, ComptimeValue::InvalidIndex});
            }
            else
            {
                FinalArgs.push_back(PreparedArgument{RecvSlot, InitializedDestination{*SavedReceiver}, true, SavedReceiver->AllocOrBlobId});
            }
        }
        std::optional<std::uint32_t> InlineEnvAllocId;
        hir::TypeId InlineEnvType;
        if (EnvSlot.valid())
        {
            if (SavedClosureEnvPtr)
            {
                FinalArgs.push_back(PreparedArgument{EnvSlot, InitializedDestination{*SavedClosureEnvPtr}, false, ComptimeValue::InvalidIndex});
            }
            else if (SavedClosureEnv)
            {
                if (SavedCalleePlace.has_value())
                {
                    InlineEnvType = SavedClosureEnv->Type;
                    const std::uint32_t AllocId = Ledger.allocateLocalSlot(InlineEnvType, false, Src, Spn);
                    ConstPtrVal EnvPtr = Ledger.makeRootPtr(AllocId, false);
                    if (auto Err = Ledger.writeAt(EnvPtr, std::move(*SavedClosureEnv), false, Src, Spn))
                    {
                        static_cast<void>(Ledger.releaseLocalSlot(AllocId, Src, Spn));
                        cleanupUncommittedArgs(RawArgs);
                        return failDiag<EvalResult>(*Err);
                    }
                    InlineEnvAllocId = AllocId;
                    FinalArgs.push_back(PreparedArgument{EnvSlot, InitializedDestination{EnvPtr}, false, ComptimeValue::InvalidIndex});
                }
                else
                {
                    FinalArgs.push_back(PreparedArgument{EnvSlot, std::move(*SavedClosureEnv), false, ComptimeValue::InvalidIndex});
                }
            }
            else if (SavedReceiver)
            {
                FinalArgs.push_back(PreparedArgument{EnvSlot, InitializedDestination{*SavedReceiver}, SavedReceiverOwned, SavedReceiverOwned ? SavedReceiver->AllocOrBlobId : ComptimeValue::InvalidIndex});
            }
        }
        for (std::size_t Param = 0; Param < Call.ParamToEvalOrderMap.size() && Param < ParamSlots.size(); ++Param)
        {
            auto& Argument = RawArgs[Call.ParamToEvalOrderMap[Param]];
            Argument.Parameter = ParamSlots[Param];
            FinalArgs.push_back(std::move(Argument));
        }

        if (const auto* Pending = std::get_if<PendingAssignmentDestination>(&Destination))
        {
            DestPtr = selectAssignmentDestination(FrameIdx, *Pending);
        }
        auto CallRes = invokeFunction(Body, std::move(FinalArgs), Src, Spn, DestPtr);
        if (InlineEnvAllocId.has_value())
        {
            const ConstPtrVal EnvPtr = Ledger.makeRootPtr(*InlineEnvAllocId, false);
            if (SavedCalleePlace.has_value())
            {
                if (auto UpdatedEnv = Ledger.readAt(EnvPtr, InlineEnvType, Session.constValPool(), Src, Spn))
                {
                    if (!SavedCalleePlace->IsReadonly && SavedCalleePlaceType.valid())
                    {
                        if (auto CurrentCallee = Ledger.readAt(*SavedCalleePlace, SavedCalleePlaceType, Session.constValPool(), Src, Spn); CurrentCallee && CurrentCallee->Kind == ComptimeValueKind::FuncValue)
                        {
                            CurrentCallee->InlineClosureEnv = std::make_shared<ComptimeValue>(std::move(*UpdatedEnv));
                            static_cast<void>(Ledger.writeAt(*SavedCalleePlace, std::move(*CurrentCallee), false, Src, Spn));
                        }
                    }
                    else if (SavedInlineClosureEnvStorage)
                    {
                        *SavedInlineClosureEnvStorage = std::move(*UpdatedEnv);
                    }
                }
            }
            static_cast<void>(Ledger.releaseLocalSlot(*InlineEnvAllocId, Src, Spn));
        }
        return CallRes;
    }

    ExpansionResult<EvalResult> ComptimeEvaluator::evalIntrinsicCall(std::size_t FrameIdx, const hir::HirCallExpr& Call, const hir::HirIntrinsicCallTarget& Intrinsic, EvalDestination Destination)
    {
        const auto Src = Call.source();
        const auto Spn = Call.span();

        const auto Finish = [&](ComptimeValue Val) -> ExpansionResult<EvalResult>
        {
            if (const auto* DestPtr = std::get_if<ConstPtrVal>(&Destination))
            {
                if (auto Err = Ledger.writeAt(*DestPtr, std::move(Val), false, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{InitializedDestination{*DestPtr}};
            }
            return EvalResult{std::move(Val)};
        };

        switch (Intrinsic.Kind)
        {
        case hir::HirIntrinsicKind::PtrByteOffset:
        case hir::HirIntrinsicKind::PtrAlignUp:
        case hir::HirIntrinsicKind::AtomicOp:
        case hir::HirIntrinsicKind::MutexOp:
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, hir::intrinsicKindName(Intrinsic.Kind)));

        case hir::HirIntrinsicKind::RuntimeReflectOp:
            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaRuntimeReflectInComptime>(Src, Spn, "runtimeReflect"));

        case hir::HirIntrinsicKind::PtrAdd:
            {
                auto BaseVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!BaseVal)
                {
                    return propagateError<EvalResult>(std::move(BaseVal.error()));
                }
                auto DeltaVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[1]);
                if (!DeltaVal)
                {
                    return propagateError<EvalResult>(std::move(DeltaVal.error()));
                }
                const auto Delta = DeltaVal->intValue().tryGetInt64();
                if (!Delta)
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimePtrOutOfBounds>(Src, Spn));
                }
                auto Stepped = Ledger.stepPointer(toConstPtr(*BaseVal), Intrinsic.TargetType, *Delta, Src, Spn, &Session.constValPool());
                if (!Stepped)
                {
                    return failDiag<EvalResult>(Stepped.error());
                }
                return Finish(ComptimeValue::makePointer(Call.type(), std::move(*Stepped)));
            }

        case hir::HirIntrinsicKind::SliceLength:
            {
                auto SliceVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!SliceVal)
                {
                    return propagateError<EvalResult>(std::move(SliceVal.error()));
                }
                std::uint64_t Len = 0U;
                if (SliceVal->Kind == ComptimeValueKind::SliceView)
                {
                    Len = SliceVal->SliceLen;
                }
                else if (SliceVal->Kind == ComptimeValueKind::StaticGlobalSlice)
                {
                    Len = SliceVal->globalSliceValue().Length;
                }
                const auto USizeBits = static_cast<std::uint32_t>(Session.target().pointerWidth());
                return Finish(ComptimeValue::makeUnsignedInt(Call.type(), *core::IntegerBits::fromUnsigned(USizeBits, Len)));
            }

        case hir::HirIntrinsicKind::SliceFromRawParts:
        case hir::HirIntrinsicKind::MutSliceFromRawParts:
            {
                auto Arg0 = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!Arg0)
                {
                    return propagateError<EvalResult>(std::move(Arg0.error()));
                }
                auto Arg1 = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[1]);
                if (!Arg1)
                {
                    return propagateError<EvalResult>(std::move(Arg1.error()));
                }
                const std::uint32_t PtrEvalIdx = Call.ParamToEvalOrderMap.size() == 2U ? Call.ParamToEvalOrderMap[0] : 0U;
                const std::uint32_t LenEvalIdx = Call.ParamToEvalOrderMap.size() == 2U ? Call.ParamToEvalOrderMap[1] : 1U;
                const ComptimeValue& PtrVal = PtrEvalIdx == 0U ? *Arg0 : *Arg1;
                const ComptimeValue& LenVal = LenEvalIdx == 0U ? *Arg0 : *Arg1;
                const std::uint64_t Len = LenVal.intValue().tryGetUInt64().value_or(UINT64_MAX);
                ConstPtrVal Base = toConstPtr(PtrVal);
                const bool IsConst = Intrinsic.Kind == hir::HirIntrinsicKind::SliceFromRawParts;
                if (Len == 0U)
                {
                    return Finish(ComptimeValue::makeSliceView(Call.type(), ConstPtrVal::makeNull(IsConst), 0U));
                }
                if (Base.isNull())
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeFromRawPartsNull>(Src, Spn, Len));
                }
                if (!IsConst && Base.IsReadonly)
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeFromRawPartsInvalid>(Src, Spn, "cannot form mut_slice from read-only pointer"));
                }
                const hir::TypeId ElemTy = Session.typeTable().get(Call.type()).ElementType;
                if (auto Err = Ledger.validateBorrowChain(Base, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                if (!Ledger.containsSliceRange(Base, ElemTy, Len, Src, Spn, Session.constValPool()))
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeFromRawPartsInvalid>(Src, Spn, "slice exceeds its addressing range or is misaligned"));
                }
                if (Base.Origin == PtrOriginKind::ComptimeLocal || Base.Origin == PtrOriginKind::ComptimeHeap)
                {
                    for (std::uint64_t I = 0U; I < Len; ++I)
                    {
                        auto ElemPtr = Ledger.projectIndex(Base, Call.type(), I, Len, true, IsConst, Src, Spn);
                        if (!ElemPtr || !Ledger.isSlotInitialized(*ElemPtr))
                        {
                            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Src, Spn));
                        }
                    }
                }
                Base.IsReadonly = IsConst || Base.IsReadonly;
                return Finish(ComptimeValue::makeSliceView(Call.type(), std::move(Base), Len));
            }

        case hir::HirIntrinsicKind::RawAlloc:
        case hir::HirIntrinsicKind::RawAllocArray:
            {
                auto CapVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!CapVal)
                {
                    return propagateError<EvalResult>(std::move(CapVal.error()));
                }
                const std::uint64_t Cap = CapVal->intValue().tryGetUInt64().value_or(UINT64_MAX);
                if (Cap == 0U)
                {
                    return Finish(ComptimeValue::makeSliceView(Call.type(), ConstPtrVal::makeNull(false), 0U));
                }
                const auto AllocKind = Intrinsic.Kind == hir::HirIntrinsicKind::RawAlloc ? ComptimeAllocKind::RawBuffer : ComptimeAllocKind::DynamicArray;
                auto Alloc = Ledger.allocateHeapBlock(AllocKind, Intrinsic.TargetType, Cap, Src, Spn);
                if (!Alloc)
                {
                    return failDiag<EvalResult>(Alloc.error());
                }
                ConstPtrVal Base = Ledger.makeRootPtr(*Alloc, false);
                return Finish(ComptimeValue::makeSliceView(Call.type(), std::move(Base), Cap));
            }

        case hir::HirIntrinsicKind::RawFree:
        case hir::HirIntrinsicKind::RawFreeArray:
            {
                auto SliceVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!SliceVal)
                {
                    return propagateError<EvalResult>(std::move(SliceVal.error()));
                }
                if (SliceVal->Kind == ComptimeValueKind::SliceView && SliceVal->SliceLen == 0U)
                {
                    return EvalResult{ComptimeValue::makeVoid(Session.typeTable().builtinVoid())};
                }
                if (SliceVal->Kind == ComptimeValueKind::StaticGlobalSlice && SliceVal->globalSliceValue().Length == 0U)
                {
                    return EvalResult{ComptimeValue::makeVoid(Session.typeTable().builtinVoid())};
                }
                if (SliceVal->Kind != ComptimeValueKind::SliceView || SliceVal->PtrPayload.Origin != PtrOriginKind::ComptimeHeap)
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInvalidHeapFree>(Src, Spn));
                }
                const auto& Base = SliceVal->PtrPayload;
                const auto* Blk = Ledger.findBlock(Base.AllocOrBlobId);
                if (!Blk || Base.Position.SlotIndex != 0U || !Base.Position.SubobjectPath.empty() || Base.Position.ByteOffset != 0U || Blk->Capacity != SliceVal->SliceLen)
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInvalidHeapFree>(Src, Spn));
                }
                const auto ExpectedKind = Intrinsic.Kind == hir::HirIntrinsicKind::RawFree ? ComptimeAllocKind::RawBuffer : ComptimeAllocKind::DynamicArray;
                if (auto Err = Ledger.freeHeapBlock(Base.AllocOrBlobId, ExpectedKind, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{ComptimeValue::makeVoid(Session.typeTable().builtinVoid())};
            }

        case hir::HirIntrinsicKind::TakeBufferElement:
            {
                auto BufVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!BufVal)
                {
                    return propagateError<EvalResult>(std::move(BufVal.error()));
                }
                auto IdxVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[1]);
                if (!IdxVal)
                {
                    return propagateError<EvalResult>(std::move(IdxVal.error()));
                }
                const std::uint64_t Idx = IdxVal->intValue().tryGetUInt64().value_or(UINT64_MAX);
                if (BufVal->Kind != ComptimeValueKind::SliceView)
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeInvalidBufferTake>(Src, Spn, "expected mutable buffer slice"));
                }
                auto Taken = Ledger.takeBufferElement(BufVal->PtrPayload, BufVal->SliceLen, Idx, Intrinsic.TargetType, Src, Spn);
                if (!Taken)
                {
                    return failDiag<EvalResult>(Taken.error());
                }
                return Finish(std::move(*Taken));
            }

        case hir::HirIntrinsicKind::Swap:
            {
                auto LeftVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!LeftVal)
                {
                    return propagateError<EvalResult>(std::move(LeftVal.error()));
                }
                auto RightVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[1]);
                if (!RightVal)
                {
                    return propagateError<EvalResult>(std::move(RightVal.error()));
                }
                const ConstPtrVal LP = toConstPtr(*LeftVal);
                const ConstPtrVal RP = toConstPtr(*RightVal);
                if (auto Err = checkOriginalSlotAccess(CallStack[FrameIdx], LP, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                if (auto Err = checkOriginalSlotAccess(CallStack[FrameIdx], RP, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                if (auto Err = Ledger.swapSlots(LP, RP, Intrinsic.TargetType, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                return EvalResult{ComptimeValue::makeVoid(Session.typeTable().builtinVoid())};
            }

        case hir::HirIntrinsicKind::IndexUnchecked:
            {
                auto BaseVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!BaseVal)
                {
                    return propagateError<EvalResult>(std::move(BaseVal.error()));
                }
                auto IdxVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[1]);
                if (!IdxVal)
                {
                    return propagateError<EvalResult>(std::move(IdxVal.error()));
                }
                const std::uint64_t Idx = IdxVal->intValue().tryGetUInt64().value_or(UINT64_MAX);
                if (BaseVal->Kind == ComptimeValueKind::SliceView || BaseVal->Kind == ComptimeValueKind::StaticGlobalSlice)
                {
                    const auto& RetTy = Session.typeTable().get(Call.type());
                    const bool ReturnRef = RetTy.Kind == hir::SemTypeKind::Reference;
                    ConstPtrVal ElemPtr;
                    if (BaseVal->Kind == ComptimeValueKind::SliceView)
                    {
                        const bool WantConst = ReturnRef ? RetTy.IsConstQual : BaseVal->PtrPayload.IsReadonly;
                        auto Proj = Ledger.projectIndex(BaseVal->PtrPayload, Call.OrderedEvalArgs[0]->type(), Idx, BaseVal->SliceLen, true, WantConst, Src, Spn);
                        if (!Proj)
                        {
                            return failDiag<EvalResult>(Proj.error());
                        }
                        if (!Ledger.isSlotInitialized(*Proj))
                        {
                            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeReadUninitializedSlot>(Src, Spn));
                        }
                        ElemPtr = std::move(*Proj);
                    }
                    else
                    {
                        const auto S = BaseVal->globalSliceValue();
                        if (Idx >= S.Length)
                        {
                            return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeIndexOutOfBounds>(Src, Spn, std::to_string(Idx), S.Length));
                        }
                        const auto& BaseInfo = Session.typeTable().get(Call.OrderedEvalArgs[0]->type());
                        const std::uint64_t ElemStride = Ledger.byteSizeOfType(BaseInfo.ElementType).value_or(0U);
                        const std::uint64_t AbsIdx = S.Offset + Idx;
                        ElemPtr.Origin = PtrOriginKind::StaticGlobal;
                        ElemPtr.TargetSymbolDef = S.GlobalDef;
                        ElemPtr.TargetInstance = S.HostInstance;
                        ElemPtr.Position.SlotIndex = 0U;
                        ElemPtr.Position.SubobjectPath.push_back(AbsIdx);
                        ElemPtr.Position.ByteOffset = AbsIdx * ElemStride;
                        ElemPtr.IsReadonly = ReturnRef ? RetTy.IsConstQual : BaseInfo.IsConstQual;
                    }
                    if (ReturnRef)
                    {
                        return Finish(ComptimeValue::makePointer(Call.type(), std::move(ElemPtr)));
                    }
                    auto Read = Ledger.readAt(ElemPtr, Call.type(), Session.constValPool(), Src, Spn);
                    if (!Read)
                    {
                        return failDiag<EvalResult>(Read.error());
                    }
                    return Finish(std::move(*Read));
                }
                return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeIndexOutOfBounds>(Src, Spn, std::to_string(Idx), 0U));
            }

        case hir::HirIntrinsicKind::CountOnes:
        case hir::HirIntrinsicKind::LeadingZeros:
        case hir::HirIntrinsicKind::TrailingZeros:
        case hir::HirIntrinsicKind::SwapBytes:
        case hir::HirIntrinsicKind::RotateLeft:
        case hir::HirIntrinsicKind::RotateRight:
            {
                auto Val = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!Val)
                {
                    return propagateError<EvalResult>(std::move(Val.error()));
                }
                const auto& Bits = Val->intValue();
                const std::uint32_t Width = Bits.bitWidth();
                const std::uint64_t Mask = Width >= 64U ? ~std::uint64_t{0U} : ((std::uint64_t{1U} << Width) - 1U);
                const std::uint64_t Raw = Bits.tryGetUInt64().value_or(0U) & Mask;
                if (Intrinsic.Kind == hir::HirIntrinsicKind::CountOnes)
                {
                    return Finish(ComptimeValue::makeUnsignedInt(Call.type(), *core::IntegerBits::fromUnsigned(32U, static_cast<std::uint64_t>(std::popcount(Raw)))));
                }
                if (Intrinsic.Kind == hir::HirIntrinsicKind::LeadingZeros)
                {
                    const std::uint32_t Lz = Raw == 0U ? Width : (static_cast<std::uint32_t>(std::countl_zero(Raw)) - (64U - Width));
                    return Finish(ComptimeValue::makeUnsignedInt(Call.type(), *core::IntegerBits::fromUnsigned(32U, Lz)));
                }
                if (Intrinsic.Kind == hir::HirIntrinsicKind::TrailingZeros)
                {
                    const std::uint32_t Tz = Raw == 0U ? Width : static_cast<std::uint32_t>(std::countr_zero(Raw));
                    return Finish(ComptimeValue::makeUnsignedInt(Call.type(), *core::IntegerBits::fromUnsigned(32U, Tz)));
                }
                const bool IsSigned = hir::isSignedIntegerType(Session.typeTable().get(Intrinsic.TargetType));
                std::uint64_t OutRaw = Raw;
                if (Intrinsic.Kind == hir::HirIntrinsicKind::SwapBytes)
                {
                    if (Width == 16U)
                    {
                        OutRaw = ((Raw & 0xFFU) << 8U) | ((Raw >> 8U) & 0xFFU);
                    }
                    else if (Width == 32U)
                    {
                        OutRaw = ((Raw & 0xFFULL) << 24U) | ((Raw & 0xFF00ULL) << 8U) | ((Raw >> 8U) & 0xFF00ULL) | ((Raw >> 24U) & 0xFFULL);
                    }
                    else if (Width == 64U)
                    {
                        OutRaw = ((Raw & 0x00000000000000FFULL) << 56U) | ((Raw & 0x000000000000FF00ULL) << 40U) | ((Raw & 0x0000000000FF0000ULL) << 24U) | ((Raw & 0x00000000FF000000ULL) << 8U) | ((Raw & 0x000000FF00000000ULL) >> 8U) | ((Raw & 0x0000FF0000000000ULL) >> 24U) | ((Raw & 0x00FF000000000000ULL) >> 40U) | ((Raw & 0xFF00000000000000ULL) >> 56U);
                    }
                }
                else
                {
                    auto ShiftVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[1]);
                    if (!ShiftVal)
                    {
                        return propagateError<EvalResult>(std::move(ShiftVal.error()));
                    }
                    const std::uint32_t S = static_cast<std::uint32_t>(ShiftVal->intValue().tryGetUInt64().value_or(0U)) % Width;
                    if (S != 0U)
                    {
                        if (Intrinsic.Kind == hir::HirIntrinsicKind::RotateLeft)
                        {
                            OutRaw = ((Raw << S) | (Raw >> (Width - S))) & Mask;
                        }
                        else
                        {
                            OutRaw = ((Raw >> S) | (Raw << (Width - S))) & Mask;
                        }
                    }
                }
                const auto OutBits = *core::IntegerBits::fromUnsigned(Width, OutRaw);
                return Finish(IsSigned ? ComptimeValue::makeSignedInt(Call.type(), OutBits) : ComptimeValue::makeUnsignedInt(Call.type(), OutBits));
            }

        case hir::HirIntrinsicKind::IsComptime:
            return Finish(ComptimeValue::makeBool(Call.type(), true));

        case hir::HirIntrinsicKind::OverflowAdd:
        case hir::HirIntrinsicKind::OverflowSub:
        case hir::HirIntrinsicKind::OverflowMul:
            {
                auto LhsVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!LhsVal)
                {
                    return propagateError<EvalResult>(std::move(LhsVal.error()));
                }
                auto RhsVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[1]);
                if (!RhsVal)
                {
                    return propagateError<EvalResult>(std::move(RhsVal.error()));
                }
                const auto& L = LhsVal->intValue();
                const auto& R = RhsVal->intValue();
                const bool IsSigned = hir::isSignedIntegerType(Session.typeTable().get(Intrinsic.TargetType));
                core::IntegerBits Wrapped;
                bool Overflow = false;
                if (Intrinsic.Kind == hir::HirIntrinsicKind::OverflowAdd)
                {
                    Wrapped = *L.wrappingAdd(R);
                    if (IsSigned)
                    {
                        Overflow = !L.checkedAddSigned(R).has_value();
                    }
                    else
                    {
                        Overflow = (*Wrapped.compareUnsigned(L) == std::strong_ordering::less);
                    }
                }
                else if (Intrinsic.Kind == hir::HirIntrinsicKind::OverflowSub)
                {
                    Wrapped = *L.wrappingSub(R);
                    if (IsSigned)
                    {
                        Overflow = !L.checkedSubSigned(R).has_value();
                    }
                    else
                    {
                        Overflow = (*L.compareUnsigned(R) == std::strong_ordering::less);
                    }
                }
                else
                {
                    Wrapped = *L.wrappingMul(R);
                    if (IsSigned)
                    {
                        Overflow = !L.checkedMulSigned(R).has_value();
                    }
                    else
                    {
                        const std::uint32_t WideW = L.bitWidth() * 2U;
                        const auto WL = *L.zeroExtend(WideW);
                        const auto WR = *R.zeroExtend(WideW);
                        const auto Prod = *WL.wrappingMul(WR);
                        Overflow = !Prod.fitsUnsigned(L.bitWidth());
                    }
                }
                ComptimeValue ElemVal = IsSigned ? ComptimeValue::makeSignedInt(Intrinsic.TargetType, Wrapped) : ComptimeValue::makeUnsignedInt(Intrinsic.TargetType, Wrapped);
                ComptimeValue BoolVal = ComptimeValue::makeBool(Session.typeTable().builtinBool(), Overflow);
                return Finish(ComptimeValue::makeAggregate(Call.type(), {std::move(ElemVal), std::move(BoolVal)}));
            }

        case hir::HirIntrinsicKind::CharFromU32:
            {
                auto CodeVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!CodeVal)
                {
                    return propagateError<EvalResult>(std::move(CodeVal.error()));
                }
                const auto Raw = static_cast<char32_t>(CodeVal->intValue().tryGetUInt64().value_or(0x110000U));
                const bool Valid = core::isUnicodeScalarValue(Raw);
                return Finish(ComptimeValue::makeOptional(Session, Call.type(), Valid ? std::optional{ComptimeValue::makeChar(Session.typeTable().builtinChar(), Raw)} : std::nullopt));
            }

        case hir::HirIntrinsicKind::StringFromUtf8:
            {
                auto SliceVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!SliceVal)
                {
                    return propagateError<EvalResult>(std::move(SliceVal.error()));
                }
                const hir::TypeId SliceTy = Call.OrderedEvalArgs[0]->type();
                const hir::TypeId U8Ty = Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned);
                std::uint64_t Len = 0U;
                ConstPtrVal BasePtr;
                if (SliceVal->Kind == ComptimeValueKind::SliceView)
                {
                    BasePtr = SliceVal->PtrPayload;
                    Len = SliceVal->SliceLen;
                }
                else if (SliceVal->Kind == ComptimeValueKind::StaticGlobalSlice)
                {
                    const auto S = SliceVal->globalSliceValue();
                    BasePtr.Origin = PtrOriginKind::StaticGlobal;
                    BasePtr.TargetSymbolDef = S.GlobalDef;
                    BasePtr.TargetInstance = S.HostInstance;
                    BasePtr.Position.SlotIndex = S.Offset;
                    BasePtr.Position.ByteOffset = S.Offset;
                    BasePtr.IsReadonly = true;
                    Len = S.Length;
                }
                else
                {
                    return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, "string_from_utf8"));
                }
                if (Len == 0U)
                {
                    return Finish(ComptimeValue::makeString(Call.type(), ""));
                }
                if (auto Err = stepAndCheckBudget(Src, Spn, Len))
                {
                    return failDiag<EvalResult>(*Err);
                }
                std::string Text;
                Text.reserve(static_cast<std::size_t>(Len));
                for (std::uint64_t I = 0U; I < Len; ++I)
                {
                    ConstPtrVal BytePtr;
                    if (BasePtr.Origin == PtrOriginKind::StaticGlobal)
                    {
                        BytePtr = BasePtr;
                        const std::uint64_t AbsIdx = BasePtr.Position.SlotIndex + I;
                        BytePtr.Position.SlotIndex = 0U;
                        BytePtr.Position.SubobjectPath.push_back(AbsIdx);
                        BytePtr.Position.ByteOffset = AbsIdx;
                    }
                    else
                    {
                        auto ElemPtr = Ledger.projectIndex(BasePtr, SliceTy, I, Len, true, true, Src, Spn);
                        if (!ElemPtr)
                        {
                            return failDiag<EvalResult>(ElemPtr.error());
                        }
                        BytePtr = std::move(*ElemPtr);
                    }
                    auto ByteVal = Ledger.readAt(BytePtr, U8Ty, Session.constValPool(), Src, Spn);
                    if (!ByteVal)
                    {
                        return failDiag<EvalResult>(ByteVal.error());
                    }
                    Text.push_back(static_cast<char>(ByteVal->intValue().tryGetUInt64().value_or(0U)));
                }
                auto Alloc = Ledger.allocateDynamicString(Text, Src, Spn);
                if (!Alloc)
                {
                    return failDiag<EvalResult>(Alloc.error());
                }
                return Finish(ComptimeValue::makeDynamicString(Call.type(), *Alloc));
            }

        case hir::HirIntrinsicKind::FloatToString:
            {
                auto FVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!FVal)
                {
                    return propagateError<EvalResult>(std::move(FVal.error()));
                }
                const std::string Text = FVal->Kind == ComptimeValueKind::Float32 ? core::formatFloat(FVal->float32Value()) : core::formatFloat(FVal->float64Value());
                auto Alloc = Ledger.allocateDynamicString(Text, Src, Spn);
                if (!Alloc)
                {
                    return failDiag<EvalResult>(Alloc.error());
                }
                return Finish(ComptimeValue::makeDynamicString(Call.type(), *Alloc));
            }

        case hir::HirIntrinsicKind::ReadFile:
        case hir::HirIntrinsicKind::ReadFileBytes:
            {
                auto PathVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!PathVal)
                {
                    return propagateError<EvalResult>(std::move(PathVal.error()));
                }
                std::string PathStr;
                if (auto Err = materializeStringBytes(*PathVal, PathStr, Src, Spn))
                {
                    return failDiag<EvalResult>(*Err);
                }
                const auto* Orig = Session.findHirOrigin(Call.origin());
                const ModuleId BaseMod = Orig && Orig->OriginModule.valid() ? Orig->OriginModule : (CallStack[FrameIdx].Function ? ModuleId{CallStack[FrameIdx].Function->OwnerDef.ModuleIndex} : ModuleId{0U});
                const auto& RootFrame = CallStack.front();
                const ModuleId ConsumingMod = RootFrame.Function && RootFrame.Function->OwnerDef.valid() ? ModuleId{RootFrame.Function->OwnerDef.ModuleIndex} : BaseMod;

                const auto BuildOptional = [&](std::optional<ComptimeValue> Payload) -> ExpansionResult<EvalResult>
                {
                    return Finish(ComptimeValue::makeOptional(Session, Call.type(), std::move(Payload)));
                };

                if (Intrinsic.Kind == hir::HirIntrinsicKind::ReadFile)
                {
                    auto Read = Session.sandboxFileReader().readUtf8File(PathStr, BaseMod, ConsumingMod, Src, Spn);
                    if (!Read)
                    {
                        return failDiag<EvalResult>(Read.error());
                    }
                    if (!Read->has_value())
                    {
                        return BuildOptional(std::nullopt);
                    }
                    const auto StrTy = Session.typeTable().builtinString();
                    if (auto Err = stepAndCheckBudget(Src, Spn, (*Read)->size()))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                    if ((*Read)->empty())
                    {
                        return BuildOptional(ComptimeValue::makeString(StrTy, ""));
                    }
                    auto Alloc = Ledger.allocateDynamicString(**Read, Src, Spn);
                    if (!Alloc)
                    {
                        return failDiag<EvalResult>(Alloc.error());
                    }
                    return BuildOptional(ComptimeValue::makeDynamicString(StrTy, *Alloc));
                }
                auto Blob = Session.sandboxFileReader().readRawBytesBlob(PathStr, BaseMod, ConsumingMod, Src, Spn);
                if (!Blob)
                {
                    return failDiag<EvalResult>(Blob.error());
                }
                if (!Blob->has_value())
                {
                    return BuildOptional(std::nullopt);
                }
                const auto SliceU8 = Session.typeTable().internSlice(Session.typeTable().builtinInt(8U, hir::Signedness::Unsigned), hir::Qualifier::Const);
                const auto Len = Session.constValPool().getReadonlyBytes(**Blob).size();
                if (auto Err = stepAndCheckBudget(Src, Spn, Len))
                {
                    return failDiag<EvalResult>(*Err);
                }
                ConstPtrVal Ptr;
                if (Len == 0U)
                {
                    Ptr = ConstPtrVal::makeNull(true);
                }
                else
                {
                    Ptr.Origin = PtrOriginKind::StaticReadonlyBytes;
                    Ptr.AllocOrBlobId = **Blob;
                    Ptr.IsReadonly = true;
                }
                return BuildOptional(ComptimeValue::makeSliceView(SliceU8, std::move(Ptr), static_cast<std::uint64_t>(Len)));
            }

        case hir::HirIntrinsicKind::AttrInfoAsRecord:
            {
                auto SelfVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!SelfVal)
                {
                    return propagateError<EvalResult>(std::move(SelfVal.error()));
                }
                ComptimeValue AttrObj = std::move(*SelfVal);
                if (const auto& SelfArgTy = Session.typeTable().get(Call.OrderedEvalArgs[0]->type()); SelfArgTy.Kind == hir::SemTypeKind::Reference)
                {
                    auto DerefVal = Ledger.readAt(toConstPtr(AttrObj), SelfArgTy.ElementType, Session.constValPool(), Src, Spn);
                    if (!DerefVal)
                    {
                        return failDiag<EvalResult>(DerefVal.error());
                    }
                    AttrObj = std::move(*DerefVal);
                }
                const std::uint32_t SlotId = AttrObj.HiddenAttrRecordSlotId;
                if (SlotId == ComptimeValue::InvalidIndex || SlotId >= Session.constValPool().attrRecordSlotCount())
                {
                    return Finish(ComptimeValue::makeNullPtr(Call.type()));
                }
                const auto& Record = Session.constValPool().getAttrRecordSlot(SlotId);
                const auto& DstPtrTy = Session.typeTable().get(Call.type());
                if (Record.Type != DstPtrTy.ElementType)
                {
                    return Finish(ComptimeValue::makeNullPtr(Call.type()));
                }
                ConstPtrVal Ptr;
                Ptr.Origin = PtrOriginKind::AttrRecordSlot;
                Ptr.AllocOrBlobId = SlotId;
                Ptr.IsReadonly = true;
                return Finish(ComptimeValue::makePointer(Call.type(), std::move(Ptr)));
            }

        case hir::HirIntrinsicKind::DefaultInitElement:
        case hir::HirIntrinsicKind::CopyInitElement:
            {
                auto TargetVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[0]);
                if (!TargetVal)
                {
                    return propagateError<EvalResult>(std::move(TargetVal.error()));
                }
                ConstPtrVal DstPtr = toConstPtr(*TargetVal);
                if (Intrinsic.Kind == hir::HirIntrinsicKind::CopyInitElement && Call.OrderedEvalArgs.size() >= 2U)
                {
                    auto SrcVal = evalValueInFrame(FrameIdx, Call.OrderedEvalArgs[1]);
                    if (!SrcVal)
                    {
                        return propagateError<EvalResult>(std::move(SrcVal.error()));
                    }
                    if (auto Err = runCopyValue(FrameIdx, toConstPtr(*SrcVal), DstPtr, Intrinsic.TargetType, false, ComptimeValue::InvalidIndex, Src, Spn))
                    {
                        return failDiag<EvalResult>(*Err);
                    }
                    return EvalResult{ComptimeValue::makeVoid(Session.typeTable().builtinVoid())};
                }
                if (Intrinsic.ElementInit)
                {
                    auto Built = evalExprInFrame(FrameIdx, Intrinsic.ElementInit, DstPtr);
                    if (!Built)
                    {
                        return Built;
                    }
                    if (auto* Direct = std::get_if<ComptimeValue>(&*Built))
                    {
                        if (auto Err = Ledger.writeAt(DstPtr, std::move(*Direct), false, Src, Spn))
                        {
                            return failDiag<EvalResult>(*Err);
                        }
                    }
                }
                return EvalResult{ComptimeValue::makeVoid(Session.typeTable().builtinVoid())};
            }

        case hir::HirIntrinsicKind::None:
            break;
        }
        return failDiag<EvalResult>(makeDiag<core::DiagnosticKind::SemaComptimeForbiddenOperation>(Src, Spn, hir::intrinsicKindName(Intrinsic.Kind)));
    }
} // namespace ink::sema
