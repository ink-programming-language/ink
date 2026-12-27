#include "ink/toolchain/inspect/hir_snapshot.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/hir_visitor.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/types/type_key_encoder.h"

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <unordered_map>

namespace ink::toolchain::inspect
{
    namespace
    {
        std::string bytesToHex(std::span<const std::uint8_t> Bytes)
        {
            static constexpr char Hex[] = "0123456789abcdef";
            std::string Out;
            Out.reserve(Bytes.size() * 2U);
            for (const std::uint8_t B : Bytes)
            {
                Out.push_back(Hex[(B >> 4U) & 0xFU]);
                Out.push_back(Hex[B & 0xFU]);
            }
            return Out;
        }

        class SnapshotBuilder final
        {
            public:
                SnapshotBuilder(const sema::SemaSession& Session, const HirSnapshotOptions& Options)
                    : Session(Session),
                      Options(Options),
                      Encoder(const_cast<sema::SemaSession&>(Session))
                {
                }

                std::string stableDeclKey(hir::DefId Def, const hir::MonomorphKey* Instance)
                {
                    if (!Def.valid())
                    {
                        return "<none>";
                    }
                    if (Options.ResolveDeclKey)
                    {
                        if (std::string Custom = Options.ResolveDeclKey(Def, Instance); !Custom.empty())
                        {
                            return Custom;
                        }
                    }
                    // Build canonical chain from module package + canonical path + owner chain + name + stable disambiguator + instance args.
                    std::ostringstream Out;
                    if (const auto* Mod = Session.getModule(sema::ModuleId{Def.ModuleIndex}))
                    {
                        Out << Mod->packageName() << "::" << Mod->canonicalPath() << "::";
                    }
                    std::vector<hir::DefId> Chain;
                    hir::DefId Cur = Def;
                    for (std::size_t Depth = 0U; Depth < 32U && Cur.valid(); ++Depth)
                    {
                        const auto* Hdr = Session.findLoadedDeclHeader(Cur);
                        if (Hdr == nullptr || Hdr->Kind == sema::SemDeclKind::Module)
                        {
                            break;
                        }
                        Chain.push_back(Cur);
                        if (!Hdr->OwnerDef.valid() || Hdr->OwnerDef == Cur)
                        {
                            break;
                        }
                        Cur = Hdr->OwnerDef;
                    }
                    std::reverse(Chain.begin(), Chain.end());
                    for (std::size_t I = 0U; I < Chain.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            Out << ".";
                        }
                        const auto* Hdr = Session.findLoadedDeclHeader(Chain[I]);
                        if (Hdr != nullptr && Hdr->Name != core::NAME_None)
                        {
                            Out << core::NamePool::instance().text(Hdr->Name);
                        }
                        else
                        {
                            Out << "<anon>";
                        }
                        if (Hdr != nullptr && (Hdr->Kind == sema::SemDeclKind::Function || Hdr->Kind == sema::SemDeclKind::Method || Hdr->Kind == sema::SemDeclKind::Constructor || Hdr->Kind == sema::SemDeclKind::ExplicitInterfaceImplMethod))
                        {
                            if (const auto* Fn = Session.findFunctionDetail(Chain[I], Chain[I] == Def ? Instance : nullptr))
                            {
                                Out << "(";
                                for (std::size_t P = 0U; P < Fn->Signature.CanonicalSig.Params.size(); ++P)
                                {
                                    if (P > 0U)
                                    {
                                        Out << ",";
                                    }
                                    Out << stableTypeKey(Fn->Signature.CanonicalSig.Params[P].Type);
                                }
                                Out << ")->" << stableTypeKey(Fn->Signature.CanonicalSig.ReturnType);
                            }
                        }
                    }
                    if (Instance != nullptr)
                    {
                        Out << "[" << stableInstanceKey(Instance) << "]";
                    }
                    return Out.str();
                }

                std::string stableInstanceKey(const hir::MonomorphKey* Key)
                {
                    if (Key == nullptr)
                    {
                        return "";
                    }
                    std::ostringstream Out;
                    for (std::size_t I = 0U; I < Key->CanonicalArgs.size(); ++I)
                    {
                        if (I > 0U)
                        {
                            Out << ",";
                        }
                        const auto& Arg = Key->CanonicalArgs[I];
                        if (Arg.isType())
                        {
                            Out << stableTypeKey(Arg.typeArg());
                        }
                        else if (Arg.isValue())
                        {
                            Out << stableConstVal(Arg.valueArg());
                        }
                    }
                    return Out.str();
                }

                std::string stableTypeKey(hir::TypeId Type)
                {
                    if (!Type.valid())
                    {
                        return "<invalid>";
                    }
                    const auto& Info = Session.typeTable().get(Type);
                    switch (Info.Kind)
                    {
                    case hir::SemTypeKind::Nominal:
                        return "nom(" + stableDeclKey(Info.NominalDef, nullptr) + ")";
                    case hir::SemTypeKind::NominalInstance:
                        return "inst(" + stableDeclKey(Info.NominalDef, Info.InstanceKey) + ")";
                    case hir::SemTypeKind::Pointer:
                        return std::string(Info.IsConstQual ? "*const " : "*") + stableTypeKey(Info.ElementType);
                    case hir::SemTypeKind::Reference:
                        return std::string(Info.IsConstQual ? "&const " : "&") + stableTypeKey(Info.ElementType);
                    case hir::SemTypeKind::Slice:
                        return std::string(Info.IsConstQual ? "slice[" : "mut_slice[") + stableTypeKey(Info.ElementType) + "]";
                    case hir::SemTypeKind::Array:
                        return "[" + std::to_string(Info.ArrayCount) + "]" + stableTypeKey(Info.ElementType);
                    case hir::SemTypeKind::Tuple:
                        {
                            std::ostringstream Out;
                            Out << "tuple[";
                            for (std::size_t I = 0U; I < Info.TupleElements.size(); ++I)
                            {
                                if (I > 0U)
                                {
                                    Out << ",";
                                }
                                Out << stableTypeKey(Info.TupleElements[I]);
                            }
                            Out << "]";
                            return Out.str();
                        }
                    case hir::SemTypeKind::Function:
                        {
                            if (Info.FuncSig == nullptr)
                            {
                                return "func()";
                            }
                            std::ostringstream Out;
                            Out << (hir::isSingleSlotFunction(*Info.FuncSig) ? "func_ptr(" : "func(");
                            for (std::size_t I = 0U; I < Info.FuncSig->Params.size(); ++I)
                            {
                                if (I > 0U)
                                {
                                    Out << ",";
                                }
                                Out << stableTypeKey(Info.FuncSig->Params[I].Type);
                            }
                            Out << ")->" << stableTypeKey(Info.FuncSig->ReturnType);
                            return Out.str();
                        }
                    default:
                        return bytesToHex(Encoder.encodeType(Type).Bytes);
                    }
                }

                std::string stableOrigin(core::SourceId Source, core::SourceRange Span, hir::HirOriginId OrigId)
                {
                    if (!Options.IncludeOrigins)
                    {
                        return "";
                    }
                    std::ostringstream Out;
                    Out << " @";
                    if (Options.NormalizeSource && Source.valid())
                    {
                        Out << Options.NormalizeSource(Source);
                    }
                    else if (Source.valid())
                    {
                        if (const auto Buf = const_cast<sema::SemaSession&>(Session).context().sourceManager().findSource(Source))
                        {
                            // Use basename segment when no normalizer is supplied.
                            const std::string_view Full = Buf->name();
                            const auto Slash = Full.find_last_of("/\\");
                            Out << (Slash == std::string_view::npos ? Full : Full.substr(Slash + 1U));
                        }
                    }
                    Out << "[" << (Span.getBegin().isValid() ? Span.getBegin().getByteOffset() : 0U) << ".." << (Span.getEnd().isValid() ? Span.getEnd().getByteOffset() : 0U) << "]";
                    hir::HirOriginId CurOrig = OrigId;
                    std::size_t Depth = 0U;
                    while (const auto* Orig = Session.findHirOrigin(CurOrig))
                    {
                        if (Orig->ExpansionKind.has_value())
                        {
                            Out << (Depth == 0U ? "#exp(" : "->");
                            if (const auto* Mod = Session.getModule(Orig->OriginModule))
                            {
                                Out << Mod->canonicalPath();
                            }
                            Out << ":" << Orig->PrePruneTokenOrdinal << ":" << Orig->OutputOrdinal;
                            ++Depth;
                        }
                        if (!Orig->Parent.has_value() || Depth >= 16U)
                        {
                            break;
                        }
                        CurOrig = *Orig->Parent;
                    }
                    if (Depth > 0U)
                    {
                        Out << ")";
                    }
                    return Out.str();
                }

                std::string stableConstVal(hir::ConstValId Id)
                {
                    if (!Id.valid())
                    {
                        return "<invalid_const>";
                    }
                    const auto& Val = Session.constValPool().get(Id);
                    return stableComptimeValue(Val);
                }

                std::string stableComptimeValue(const sema::ComptimeValue& Val)
                {
                    std::ostringstream Out;
                    Out << stableTypeKey(Val.Type) << ":";
                    switch (Val.Kind)
                    {
                    case sema::ComptimeValueKind::Void:
                        Out << "void";
                        break;
                    case sema::ComptimeValueKind::Bool:
                        Out << (Val.boolValue() ? "true" : "false");
                        break;
                    case sema::ComptimeValueKind::Char:
                        Out << "char(" << static_cast<std::uint32_t>(Val.charValue()) << ")";
                        break;
                    case sema::ComptimeValueKind::SignedInt:
                        Out << Val.intValue().toDecimalString(true);
                        break;
                    case sema::ComptimeValueKind::UnsignedInt:
                        Out << Val.intValue().toDecimalString(false);
                        break;
                    case sema::ComptimeValueKind::Float32:
                        Out << "f32bits(0x" << std::hex << Val.float32Bits() << std::dec << ")";
                        break;
                    case sema::ComptimeValueKind::Float64:
                        Out << "f64bits(0x" << std::hex << Val.float64Bits() << std::dec << ")";
                        break;
                    case sema::ComptimeValueKind::String:
                        Out << "\"" << Val.stringValue() << "\"";
                        break;
                    case sema::ComptimeValueKind::NullPtr:
                        Out << "nullptr";
                        break;
                    case sema::ComptimeValueKind::MetaType:
                        Out << "type(" << stableTypeKey(Val.metaTypeValue()) << ")";
                        break;
                    case sema::ComptimeValueKind::RuntimeTypeInfoVal:
                        Out << "rt_type(" << stableTypeKey(Val.metaTypeValue()) << ")";
                        break;
                    case sema::ComptimeValueKind::FuncSym:
                        {
                            const auto Sym = Val.funcSymValue();
                            Out << "fn(" << stableDeclKey(Sym.FuncDef, Sym.InstanceKey) << ")";
                            break;
                        }
                    case sema::ComptimeValueKind::StaticGlobalAddr:
                        {
                            const auto G = Val.globalAddrValue();
                            Out << "global(" << stableDeclKey(G.GlobalDef, G.HostInstance) << "+" << G.ByteOffset << ")";
                            break;
                        }
                    case sema::ComptimeValueKind::Aggregate:
                        {
                            Out << (Val.IsArrayRepeat ? "repeat{" : "{");
                            for (std::size_t I = 0U; I < Val.Elements.size(); ++I)
                            {
                                if (I > 0U)
                                {
                                    Out << ",";
                                }
                                Out << stableComptimeValue(Val.Elements[I]);
                            }
                            Out << "}";
                            break;
                        }
                    case sema::ComptimeValueKind::Union:
                        {
                            Out << "union#" << Val.ActiveUnionFieldIndex << "{";
                            if (!Val.Elements.empty())
                            {
                                Out << stableComptimeValue(Val.Elements.front());
                            }
                            Out << "}";
                            break;
                        }
                    case sema::ComptimeValueKind::Pointer:
                        {
                            const auto& P = Val.ptrValue();
                            if (P.Origin == sema::PtrOriginKind::AttrRecordSlot)
                            {
                                const auto SharedId = AttrSlotRemap.emplace(P.AllocOrBlobId, AttrSlotRemap.size()).first->second;
                                Out << "attr_slot#" << SharedId;
                            }
                            else if (P.Origin == sema::PtrOriginKind::ReadonlySequence || P.Origin == sema::PtrOriginKind::ComptimeReadonlyCopy)
                            {
                                const auto SharedId = ReadonlySlotRemap.emplace(P.AllocOrBlobId, ReadonlySlotRemap.size()).first->second;
                                Out << "ro_slot#" << SharedId;
                            }
                            else
                            {
                                Out << "ptr(" << static_cast<int>(P.Origin) << "," << stableDeclKey(P.TargetSymbolDef, P.TargetInstance) << ")";
                            }
                            break;
                        }
                    default:
                        Out << "kind#" << static_cast<int>(Val.Kind);
                        break;
                    }
                    if (Val.HiddenAttrRecordSlotId != sema::ComptimeValue::InvalidIndex)
                    {
                        const auto SharedId = AttrSlotRemap.emplace(Val.HiddenAttrRecordSlotId, AttrSlotRemap.size()).first->second;
                        Out << "[attr_slot#" << SharedId << "]";
                    }
                    return Out.str();
                }

                HirFunctionSnapshot captureFunctionBody(const hir::HirFuncBody& Body)
                {
                    SlotRemap.clear();
                    ScopeRemap.clear();
                    FlagRemap.clear();
                    SuspendRemap.clear();
                    TargetRemap.clear();
                    ExprLinkRemap.clear();

                    HirFunctionSnapshot Snap;
                    Snap.CanonicalKey = stableDeclKey(Body.OwnerDef, Body.InstanceKey);
                    Snap.WrapLayerDepth = Body.WrapLayerDepth;
                    Snap.SynthTag = Body.SynthTag;

                    std::ostringstream Header;
                    Header << "func " << Snap.CanonicalKey << " wrap=" << Body.WrapLayerDepth << " synth=" << hir::synthLifecycleTagName(Body.SynthTag) << " abi=" << hir::describeAbi(Body.Signature.Abi).DisplayName << " noreturn=" << (Body.IsNoReturn ? "1" : "0") << " ret=" << stableTypeKey(Body.Signature.ReturnType);
                    if (Body.Signature.ReceiverType.valid())
                    {
                        Header << " recv=" << stableTypeKey(Body.Signature.ReceiverType);
                    }
                    if (Body.ParamCleanupScope.valid())
                    {
                        Header << " param_scope=" << remapScope(Body.ParamCleanupScope);
                    }
                    Snap.Lines.push_back(Header.str());

                    for (const auto& Slot : Body.LocalSlots)
                    {
                        std::ostringstream L;
                        L << "slot " << remapSlot(Slot.Id) << " kind=" << hir::slotKindName(Slot.Kind) << " mut=" << (Slot.IsMutable ? "1" : "0") << " type=" << stableTypeKey(Slot.Type);
                        if (Slot.DropFlag.valid())
                        {
                            L << " flag=" << remapFlag(Slot.DropFlag);
                        }
                        Snap.Lines.push_back(L.str());
                    }

                    for (const auto& Scope : Body.CleanupScopes)
                    {
                        std::ostringstream L;
                        L << "scope " << remapScope(Scope.Id);
                        if (Scope.Parent.valid())
                        {
                            L << " parent=" << remapScope(Scope.Parent);
                        }
                        L << " loop=" << (Scope.IsLoopBodyScope ? "1" : "0") << " defer_boundary=" << (Scope.IsDeferBoundary ? "1" : "0") << " actions=" << Scope.Actions.size();
                        Snap.Lines.push_back(L.str());
                        for (std::size_t I = 0U; I < Scope.Actions.size(); ++I)
                        {
                            const auto& Act = Scope.Actions[I];
                            std::ostringstream A;
                            A << "  action#" << I << " ";
                            switch (Act.Kind)
                            {
                            case hir::CleanupActionKind::DropSlotUnconditional:
                                A << "drop " << remapSlot(Act.TargetSlot);
                                break;
                            case hir::CleanupActionKind::DropSlotIfFlagged:
                                A << "drop_if " << remapFlag(Act.ConditionFlag) << " " << remapSlot(Act.TargetSlot);
                                break;
                            case hir::CleanupActionKind::DropSlotWithPartialExclusion:
                                A << "drop_partial " << remapSlot(Act.TargetSlot) << " excl=" << Act.PartialMoveExclusions.size();
                                break;
                            case hir::CleanupActionKind::DeferStmtBlock:
                                A << "defer";
                                break;
                            case hir::CleanupActionKind::Inactive:
                                A << "inactive";
                                break;
                            }
                            Snap.Lines.push_back(A.str());
                            if (Act.Kind == hir::CleanupActionKind::DeferStmtBlock && Act.DeferBody != nullptr)
                            {
                                emitStmt(Act.DeferBody, "    ", Snap.Lines);
                            }
                        }
                    }

                    if (Body.CoroutinePlan != nullptr)
                    {
                        const auto& Coro = *Body.CoroutinePlan;
                        std::ostringstream C;
                        C << "coro kind=" << static_cast<int>(Coro.Kind) << " result=" << stableTypeKey(Coro.BodyResultType) << " elem=" << stableTypeKey(Coro.ElementType) << " handle_ctor=" << stableDeclKey(Coro.HandleCtor.MethodDef, Coro.HandleCtor.InstanceKey) << " suspends=" << Coro.SuspendPoints.size();
                        Snap.Lines.push_back(C.str());
                        for (std::size_t SpIdx = 0U; SpIdx < Coro.SuspendPoints.size(); ++SpIdx)
                        {
                            const auto& Sp = Coro.SuspendPoints[SpIdx];
                            std::ostringstream S;
                            S << "  suspend " << remapSuspend(static_cast<std::uint32_t>(SpIdx)) << " reachable=" << (Sp.IsReachable ? "1" : "0") << " live=" << Sp.LiveSlots.size() << " cleanups=" << Sp.Cleanup.size();
                            Snap.Lines.push_back(S.str());
                        }
                    }

                    if (Body.RootBlock != nullptr)
                    {
                        emitStmt(Body.RootBlock, "", Snap.Lines);
                    }
                    return Snap;
                }

            private:
                std::string remapSlot(hir::LocalSlotId Id)
                {
                    if (!Id.valid())
                    {
                        return "%_";
                    }
                    const auto N = SlotRemap.emplace(Id.Index, SlotRemap.size()).first->second;
                    return "%" + std::to_string(N);
                }

                std::string remapScope(hir::CleanupScopeId Id)
                {
                    if (!Id.valid())
                    {
                        return "s_";
                    }
                    const auto N = ScopeRemap.emplace(Id.Index, ScopeRemap.size()).first->second;
                    return "s" + std::to_string(N);
                }

                std::string remapFlag(hir::DropFlagId Id)
                {
                    if (!Id.valid())
                    {
                        return "f_";
                    }
                    const auto N = FlagRemap.emplace(Id.Index, FlagRemap.size()).first->second;
                    return "f" + std::to_string(N);
                }

                std::string remapSuspend(std::uint32_t Id)
                {
                    const auto N = SuspendRemap.emplace(Id, SuspendRemap.size()).first->second;
                    return "sp" + std::to_string(N);
                }

                std::string remapTarget(std::uint32_t Id)
                {
                    if (Id == 0U)
                    {
                        return "t0";
                    }
                    const auto N = TargetRemap.emplace(Id, TargetRemap.size() + 1U).first->second;
                    return "t" + std::to_string(N);
                }

                std::string formatExpr(const hir::HirExpr* Expr)
                {
                    if (Expr == nullptr)
                    {
                        return "<null>";
                    }
                    std::ostringstream Out;
                    switch (Expr->kind())
                    {
                    case hir::HirExprKind::ConstVal:
                        Out << "const(" << stableConstVal(hir::cast<hir::HirConstValExpr>(Expr)->Value) << ")";
                        break;
                    case hir::HirExprKind::SlotRef:
                        Out << remapSlot(hir::cast<hir::HirSlotRefExpr>(Expr)->Slot);
                        break;
                    case hir::HirExprKind::GlobalRef:
                        {
                            const auto& G = *hir::cast<hir::HirGlobalRefExpr>(Expr);
                            Out << "global(" << stableDeclKey(G.GlobalDef, G.HostInstance) << ")";
                            break;
                        }
                    case hir::HirExprKind::FuncRef:
                        {
                            const auto& F = *hir::cast<hir::HirFuncRefExpr>(Expr);
                            Out << "func(" << stableDeclKey(F.FuncDef, F.InstanceKey) << ")";
                            break;
                        }
                    case hir::HirExprKind::FieldAccess:
                        {
                            const auto& F = *hir::cast<hir::HirFieldAccessExpr>(Expr);
                            Out << "field(" << formatExpr(F.Base) << ", #" << F.FieldIndex << ")";
                            break;
                        }
                    case hir::HirExprKind::TupleElement:
                        {
                            const auto& T = *hir::cast<hir::HirTupleElementExpr>(Expr);
                            Out << "tuple(" << formatExpr(T.Base) << ", #" << T.ElementIndex << ")";
                            break;
                        }
                    case hir::HirExprKind::ArrayOrSliceIndex:
                        {
                            const auto& A = *hir::cast<hir::HirArrayOrSliceIndexExpr>(Expr);
                            Out << "index(" << formatExpr(A.Base) << ", " << formatExpr(A.IndexExpr) << ", unchecked=" << (A.Unchecked ? "1" : "0") << ")";
                            break;
                        }
                    case hir::HirExprKind::SliceRange:
                        {
                            const auto& S = *hir::cast<hir::HirSliceRangeExpr>(Expr);
                            Out << "slice(" << formatExpr(S.Base) << ", " << formatExpr(S.StartExpr) << ", " << formatExpr(S.EndExpr) << ", incl=" << (S.Inclusive ? "1" : "0") << ")";
                            break;
                        }
                    case hir::HirExprKind::Deref:
                        Out << "deref(" << formatExpr(hir::cast<hir::HirDerefExpr>(Expr)->PtrExpr) << ")";
                        break;
                    case hir::HirExprKind::BindRef:
                        {
                            const auto& B = *hir::cast<hir::HirBindRefExpr>(Expr);
                            Out << (B.IsConstRef ? "ref_const(" : "ref_mut(") << formatExpr(B.TargetPlace) << ")";
                            break;
                        }
                    case hir::HirExprKind::AddressOf:
                        {
                            const auto& A = *hir::cast<hir::HirAddressOfExpr>(Expr);
                            Out << "addr(" << formatExpr(A.PlaceExpr) << ", union=" << (A.IsDirectUnionFieldAddr ? "1" : "0") << ")";
                            break;
                        }
                    case hir::HirExprKind::MoveSlot:
                        Out << "move_slot(" << remapSlot(hir::cast<hir::HirMoveSlotExpr>(Expr)->Slot) << ")";
                        break;
                    case hir::HirExprKind::MovePlace:
                        Out << "move_place(" << formatExpr(hir::cast<hir::HirMovePlaceExpr>(Expr)->PlaceExpr) << ")";
                        break;
                    case hir::HirExprKind::ExplicitDeinit:
                        Out << "deinit(" << formatExpr(hir::cast<hir::HirExplicitDeinitExpr>(Expr)->PlaceExpr) << ")";
                        break;
                    case hir::HirExprKind::UnaryArith:
                        {
                            const auto& U = *hir::cast<hir::HirUnaryArithExpr>(Expr);
                            Out << "unary(" << hir::unaryOpName(U.Op) << ", " << formatExpr(U.Operand) << ")";
                            break;
                        }
                    case hir::HirExprKind::BinaryArith:
                        {
                            const auto& B = *hir::cast<hir::HirBinaryArithExpr>(Expr);
                            Out << "binary(" << hir::binaryOpName(B.Op) << ", " << formatExpr(B.Lhs) << ", " << formatExpr(B.Rhs) << ")";
                            break;
                        }
                    case hir::HirExprKind::ShortCircuitLogical:
                        {
                            const auto& L = *hir::cast<hir::HirShortCircuitLogicalExpr>(Expr);
                            Out << (L.Op == hir::HirLogicalOpKind::And ? "and(" : "or(") << formatExpr(L.Lhs) << ", " << formatExpr(L.Rhs) << ")";
                            break;
                        }
                    case hir::HirExprKind::Cast:
                        {
                            const auto& C = *hir::cast<hir::HirCastExpr>(Expr);
                            Out << "cast(" << hir::castKindName(C.CastKind) << ", " << formatExpr(C.Operand) << " -> " << stableTypeKey(C.type()) << ")";
                            break;
                        }
                    case hir::HirExprKind::CheckCast:
                        Out << "check_cast(" << formatExpr(hir::cast<hir::HirCheckCastExpr>(Expr)->Operand) << " -> " << stableTypeKey(Expr->type()) << ")";
                        break;
                    case hir::HirExprKind::Call:
                        {
                            const auto& C = *hir::cast<hir::HirCallExpr>(Expr);
                            Out << "call(";
                            if (const auto* Direct = C.directTarget())
                            {
                                Out << "direct:" << stableDeclKey(Direct->Callee, Direct->Instance);
                                if (Direct->Receiver != nullptr)
                                {
                                    Out << " recv=" << formatExpr(Direct->Receiver);
                                }
                            }
                            else if (const auto* Virt = C.virtualTarget())
                            {
                                Out << "virt:" << Virt->SlotIndex;
                                if (Virt->InterfaceType)
                                {
                                    Out << " iface=" << stableTypeKey(*Virt->InterfaceType);
                                }
                                Out << " recv=" << formatExpr(Virt->Receiver);
                            }
                            else if (const auto* Ind = C.indirectTarget())
                            {
                                Out << "indirect:" << static_cast<int>(Ind->Kind) << " " << formatExpr(Ind->Callee);
                            }
                            else if (const auto* Intr = C.intrinsicTarget())
                            {
                                Out << "intrinsic:" << hir::intrinsicKindName(Intr->Kind) << "#" << Intr->SubOp << " ty=" << stableTypeKey(Intr->TargetType);
                                if (Intr->DirectCallee.valid())
                                {
                                    Out << " callee=" << stableDeclKey(Intr->DirectCallee, Intr->CalleeInstance);
                                }
                            }
                            Out << " args=[";
                            for (std::size_t I = 0U; I < C.OrderedEvalArgs.size(); ++I)
                            {
                                if (I > 0U)
                                {
                                    Out << ", ";
                                }
                                Out << formatExpr(C.OrderedEvalArgs[I]);
                            }
                            Out << "] map=[";
                            for (std::size_t I = 0U; I < C.ParamToEvalOrderMap.size(); ++I)
                            {
                                if (I > 0U)
                                {
                                    Out << ",";
                                }
                                Out << C.ParamToEvalOrderMap[I];
                            }
                            Out << "]";
                            if (C.SretDestination.isSlot())
                            {
                                Out << " sret=" << remapSlot(C.SretDestination.slotId());
                            }
                            Out << ")";
                            break;
                        }
                    case hir::HirExprKind::Construct:
                        {
                            const auto& C = *hir::cast<hir::HirConstructExpr>(Expr);
                            Out << "construct(ty=" << stableTypeKey(C.Plan.ConstructedType) << " init=" << static_cast<int>(C.Plan.InitKind) << " ctor=" << stableDeclKey(C.Plan.SelectedCtorOrCopy.MethodDef, C.Plan.SelectedCtorOrCopy.InstanceKey) << " args=[";
                            for (std::size_t I = 0U; I < C.OrderedEvalArgs.size(); ++I)
                            {
                                if (I > 0U)
                                {
                                    Out << ", ";
                                }
                                Out << formatExpr(C.OrderedEvalArgs[I]);
                            }
                            Out << "])";
                            break;
                        }
                    case hir::HirExprKind::HeapNew:
                        {
                            const auto& N = *hir::cast<hir::HirHeapNewExpr>(Expr);
                            Out << "new(ty=" << stableTypeKey(N.Plan.ConstructedType) << " args=" << N.OrderedEvalArgs.size() << ")";
                            break;
                        }
                    case hir::HirExprKind::PlacementNew:
                        {
                            const auto& N = *hir::cast<hir::HirPlacementNewExpr>(Expr);
                            Out << "placement_new(addr=" << formatExpr(N.PlacementAddress) << " ty=" << stableTypeKey(N.Plan.ConstructedType) << ")";
                            break;
                        }
                    case hir::HirExprKind::HeapDelete:
                        Out << "delete(" << formatExpr(hir::cast<hir::HirHeapDeleteExpr>(Expr)->PtrExpr) << ")";
                        break;
                    case hir::HirExprKind::Conditional:
                        {
                            const auto& C = *hir::cast<hir::HirConditionalExpr>(Expr);
                            Out << "cond(" << formatExpr(C.Cond) << " ? " << formatExpr(C.ThenExpr) << " : " << formatExpr(C.ElseExpr) << ")";
                            break;
                        }
                    case hir::HirExprKind::Await:
                        {
                            const auto& A = *hir::cast<hir::HirAwaitExpr>(Expr);
                            Out << "await(" << remapSuspend(A.SuspendId) << ", " << remapSlot(A.TaskSlot) << ", " << formatExpr(A.Operand) << ")";
                            break;
                        }
                    case hir::HirExprKind::GeneratorNext:
                        {
                            const auto& G = *hir::cast<hir::HirGeneratorNextExpr>(Expr);
                            Out << "gen_next(" << remapSlot(G.SelfSlot) << ", " << stableDeclKey(G.TaskCtor.MethodDef, G.TaskCtor.InstanceKey) << ")";
                            break;
                        }
                    case hir::HirExprKind::Trap:
                        Out << "trap(" << hir::trapKindName(hir::cast<hir::HirTrapExpr>(Expr)->TrapKind) << ")";
                        break;
                    default:
                        Out << "expr#" << static_cast<int>(Expr->kind()) << ":" << stableTypeKey(Expr->type());
                        break;
                    }
                    Out << stableOrigin(Expr->source(), Expr->span(), Expr->origin());
                    return Out.str();
                }

                void emitStmt(const hir::HirStmt* Stmt, const std::string& Indent, std::vector<std::string>& Out)
                {
                    if (Stmt == nullptr)
                    {
                        return;
                    }
                    const std::string Orig = stableOrigin(Stmt->source(), Stmt->span(), Stmt->origin());
                    switch (Stmt->kind())
                    {
                    case hir::HirStmtKind::Block:
                        {
                            const auto& B = *hir::cast<hir::HirBlockStmt>(Stmt);
                            Out.push_back(Indent + "block " + remapScope(B.Scope) + " target=" + remapTarget(B.BreakTargetId) + Orig);
                            for (const auto* Child : B.Statements)
                            {
                                emitStmt(Child, Indent + "  ", Out);
                            }
                            break;
                        }
                    case hir::HirStmtKind::SlotInit:
                        {
                            const auto& S = *hir::cast<hir::HirSlotInitStmt>(Stmt);
                            Out.push_back(Indent + "slot_init " + remapSlot(S.Slot) + " = " + formatExpr(S.InitValue) + " temps=" + std::to_string(S.StmtTemporaries.size()) + Orig);
                            break;
                        }
                    case hir::HirStmtKind::Assign:
                        {
                            const auto& S = *hir::cast<hir::HirAssignStmt>(Stmt);
                            std::ostringstream Line;
                            Line << Indent << "assign mode=" << hir::assignmentModeName(S.Mode) << " target=" << formatExpr(S.Target) << " value=" << formatExpr(S.Value) << " update_kind=" << static_cast<int>(S.Plan.Update.Kind);
                            if (S.Plan.Update.Method.MethodDef.valid())
                            {
                                Line << " method=" << stableDeclKey(S.Plan.Update.Method.MethodDef, S.Plan.Update.Method.InstanceKey);
                            }
                            if (S.CompoundOp.has_value())
                            {
                                Line << " compound=" << hir::binaryOpName(*S.CompoundOp);
                            }
                            Line << " temps=" << S.StmtTemporaries.size() << Orig;
                            Out.push_back(Line.str());
                            break;
                        }
                    case hir::HirStmtKind::Expr:
                        {
                            const auto& S = *hir::cast<hir::HirExprStmt>(Stmt);
                            Out.push_back(Indent + "expr " + formatExpr(S.Expr) + " temps=" + std::to_string(S.StmtTemporaries.size()) + Orig);
                            break;
                        }
                    case hir::HirStmtKind::SetDropFlag:
                        {
                            const auto& S = *hir::cast<hir::HirSetDropFlagStmt>(Stmt);
                            Out.push_back(Indent + "set_flag " + remapFlag(S.Flag) + " = " + (S.Value ? "1" : "0"));
                            break;
                        }
                    case hir::HirStmtKind::If:
                        {
                            const auto& S = *hir::cast<hir::HirIfStmt>(Stmt);
                            Out.push_back(Indent + "if " + formatExpr(S.Cond) + Orig);
                            emitStmt(S.ThenBlock, Indent + "  ", Out);
                            if (S.ElseBlock != nullptr)
                            {
                                Out.push_back(Indent + "else");
                                emitStmt(S.ElseBlock, Indent + "  ", Out);
                            }
                            break;
                        }
                    case hir::HirStmtKind::While:
                        {
                            const auto& S = *hir::cast<hir::HirWhileStmt>(Stmt);
                            Out.push_back(Indent + "while " + remapTarget(S.LoopTargetId) + " " + formatExpr(S.Cond) + Orig);
                            emitStmt(S.BodyBlock, Indent + "  ", Out);
                            break;
                        }
                    case hir::HirStmtKind::DoWhile:
                        {
                            const auto& S = *hir::cast<hir::HirDoWhileStmt>(Stmt);
                            Out.push_back(Indent + "do_while " + remapTarget(S.LoopTargetId) + " " + formatExpr(S.Cond) + Orig);
                            emitStmt(S.BodyBlock, Indent + "  ", Out);
                            break;
                        }
                    case hir::HirStmtKind::ForClassic:
                        {
                            const auto& S = *hir::cast<hir::HirForClassicStmt>(Stmt);
                            Out.push_back(Indent + "for " + remapTarget(S.LoopTargetId) + " scope=" + remapScope(S.InitScope) + " cond=" + formatExpr(S.Cond) + Orig);
                            for (const auto* Init : S.InitStmts)
                            {
                                emitStmt(Init, Indent + "  init ", Out);
                            }
                            emitStmt(S.BodyBlock, Indent + "  ", Out);
                            if (S.StepBlock != nullptr)
                            {
                                emitStmt(S.StepBlock, Indent + "  step ", Out);
                            }
                            break;
                        }
                    case hir::HirStmtKind::Switch:
                        {
                            const auto& S = *hir::cast<hir::HirSwitchStmt>(Stmt);
                            Out.push_back(Indent + "switch " + remapTarget(S.SwitchTargetId) + " " + formatExpr(S.Scrutinee) + Orig);
                            for (const auto& Arm : S.Arms)
                            {
                                Out.push_back(Indent + "  arm pats=" + std::to_string(Arm.Patterns.size()));
                                emitStmt(Arm.Body, Indent + "    ", Out);
                            }
                            if (S.DefaultBlock != nullptr)
                            {
                                Out.push_back(Indent + "  default");
                                emitStmt(S.DefaultBlock, Indent + "    ", Out);
                            }
                            break;
                        }
                    case hir::HirStmtKind::Return:
                        {
                            const auto& S = *hir::cast<hir::HirReturnStmt>(Stmt);
                            Out.push_back(Indent + "return from=" + remapScope(S.FromScope) + " " + formatExpr(S.Value) + Orig);
                            break;
                        }
                    case hir::HirStmtKind::Break:
                    case hir::HirStmtKind::Continue:
                        {
                            const auto& S = *hir::cast<hir::HirJumpStmt>(Stmt);
                            Out.push_back(Indent + std::string(Stmt->kind() == hir::HirStmtKind::Break ? "break " : "continue ") + remapScope(S.FromScope) + "->" + remapScope(S.TargetScope) + " " + remapTarget(S.TargetLoopOrSwitchId) + Orig);
                            break;
                        }
                    case hir::HirStmtKind::DeferReg:
                        {
                            const auto& S = *hir::cast<hir::HirDeferRegStmt>(Stmt);
                            Out.push_back(Indent + "defer_reg " + remapScope(S.Scope) + " action#" + std::to_string(S.ActionIndex));
                            break;
                        }
                    case hir::HirStmtKind::Yield:
                        {
                            const auto& S = *hir::cast<hir::HirYieldStmt>(Stmt);
                            Out.push_back(Indent + "yield " + remapSuspend(S.SuspendId) + " " + formatExpr(S.Value) + Orig);
                            break;
                        }
                    case hir::HirStmtKind::RollbackClassVptr:
                        {
                            const auto& S = *hir::cast<hir::HirRollbackClassVptrStmt>(Stmt);
                            Out.push_back(Indent + "rollback_vptr " + remapSlot(S.SelfSlot) + " " + stableTypeKey(S.TargetBaseClass));
                            break;
                        }
                    case hir::HirStmtKind::Unreachable:
                        Out.push_back(Indent + "unreachable" + Orig);
                        break;
                    }
                }

                const sema::SemaSession& Session;
                const HirSnapshotOptions& Options;
                sema::TypeKeyEncoder Encoder;
                std::unordered_map<std::uint32_t, std::size_t> SlotRemap;
                std::unordered_map<std::uint32_t, std::size_t> ScopeRemap;
                std::unordered_map<std::uint32_t, std::size_t> FlagRemap;
                std::unordered_map<std::uint32_t, std::size_t> SuspendRemap;
                std::unordered_map<std::uint32_t, std::size_t> TargetRemap;
                std::unordered_map<const hir::HirExpr*, std::size_t> ExprLinkRemap;
                std::unordered_map<std::uint32_t, std::size_t> AttrSlotRemap;
                std::unordered_map<std::uint32_t, std::size_t> ReadonlySlotRemap;
        };
    } // namespace

    HirCanonicalSnapshot HirSnapshotComparer::captureModule(const sema::SemaSession& Session, const hir::HirModule& Module, const HirSnapshotOptions& Options)
    {
        SnapshotBuilder Builder(Session, Options);
        HirCanonicalSnapshot Snap;
        Snap.PackageName = Session.options().CurrentPackageName;
        Snap.ModulePath = std::string(Module.canonicalPath());

        Snap.Functions.reserve(Module.functions().size());
        for (const hir::HirFuncBody* Body : Module.functions())
        {
            if (Body != nullptr)
            {
                Snap.Functions.push_back(Builder.captureFunctionBody(*Body));
            }
        }
        std::sort(Snap.Functions.begin(), Snap.Functions.end(), [](const HirFunctionSnapshot& A, const HirFunctionSnapshot& B)
                  {
                      if (A.CanonicalKey != B.CanonicalKey)
                      {
                          return A.CanonicalKey < B.CanonicalKey;
                      }
                      if (A.WrapLayerDepth != B.WrapLayerDepth)
                      {
                          return A.WrapLayerDepth < B.WrapLayerDepth;
                      }
                      return static_cast<std::uint8_t>(A.SynthTag) < static_cast<std::uint8_t>(B.SynthTag);
                  });

        for (const auto& G : Module.globals())
        {
            std::ostringstream Line;
            Line << "global " << Builder.stableDeclKey(G.GlobalDef, G.HostInstanceKey) << " kind=" << static_cast<int>(G.InitKind);
            if (G.MaterializedInit.valid())
            {
                Line << " val=" << Builder.stableConstVal(G.MaterializedInit);
            }
            Snap.GlobalInitLines.push_back(Line.str());
        }
        std::sort(Snap.GlobalInitLines.begin(), Snap.GlobalInitLines.end());

        for (const auto& Hook : Module.initHooks())
        {
            std::ostringstream Line;
            Line << "init_hook " << Builder.stableDeclKey(Hook.HookFuncDef, nullptr) << " prio=" << Hook.Priority;
            Snap.InitHookLines.push_back(Line.str());
        }
        return Snap;
    }

    HirCanonicalSnapshot HirSnapshotComparer::captureFunction(const sema::SemaSession& Session, const hir::HirFuncBody& Body, const HirSnapshotOptions& Options)
    {
        SnapshotBuilder Builder(Session, Options);
        HirCanonicalSnapshot Snap;
        Snap.PackageName = Session.options().CurrentPackageName;
        Snap.Functions.push_back(Builder.captureFunctionBody(Body));
        return Snap;
    }

    HirSnapshotDiff HirSnapshotComparer::compare(const HirCanonicalSnapshot& Left, const HirCanonicalSnapshot& Right)
    {
        if (Left.PackageName != Right.PackageName || Left.ModulePath != Right.ModulePath)
        {
            return HirSnapshotDiff{false, "<module>", "module.identity", Left.PackageName + "::" + Left.ModulePath, Right.PackageName + "::" + Right.ModulePath};
        }
        const std::size_t FnCount = std::min(Left.Functions.size(), Right.Functions.size());
        for (std::size_t I = 0U; I < FnCount; ++I)
        {
            const auto& LF = Left.Functions[I];
            const auto& RF = Right.Functions[I];
            if (LF.CanonicalKey != RF.CanonicalKey || LF.WrapLayerDepth != RF.WrapLayerDepth || LF.SynthTag != RF.SynthTag)
            {
                return HirSnapshotDiff{false, LF.CanonicalKey, "function[" + std::to_string(I) + "].header", LF.CanonicalKey, RF.CanonicalKey};
            }
            const std::size_t LineCount = std::min(LF.Lines.size(), RF.Lines.size());
            for (std::size_t J = 0U; J < LineCount; ++J)
            {
                if (LF.Lines[J] != RF.Lines[J])
                {
                    return HirSnapshotDiff{false, LF.CanonicalKey, "line[" + std::to_string(J) + "]", LF.Lines[J], RF.Lines[J]};
                }
            }
            if (LF.Lines.size() != RF.Lines.size())
            {
                return HirSnapshotDiff{false, LF.CanonicalKey, "line[" + std::to_string(LineCount) + "]", LineCount < LF.Lines.size() ? LF.Lines[LineCount] : "<eof>", LineCount < RF.Lines.size() ? RF.Lines[LineCount] : "<eof>"};
            }
        }
        if (Left.Functions.size() != Right.Functions.size())
        {
            return HirSnapshotDiff{false, "<module>", "functions.size", std::to_string(Left.Functions.size()), std::to_string(Right.Functions.size())};
        }
        if (Left.GlobalInitLines != Right.GlobalInitLines)
        {
            return HirSnapshotDiff{false, "<module>", "globals", std::to_string(Left.GlobalInitLines.size()), std::to_string(Right.GlobalInitLines.size())};
        }
        if (Left.InitHookLines != Right.InitHookLines)
        {
            return HirSnapshotDiff{false, "<module>", "init_hooks", std::to_string(Left.InitHookLines.size()), std::to_string(Right.InitHookLines.size())};
        }
        return HirSnapshotDiff{true, {}, {}, {}, {}};
    }
} // namespace ink::toolchain::inspect
