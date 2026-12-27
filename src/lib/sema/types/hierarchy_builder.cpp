#include "ink/sema/types/nominal_checker.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    namespace
    {
        using hir::SemTypeKind;
        using hir::TypeFlags;
        using hir::TypeId;

        bool isStrictClassSubclass(const SemaSession& Session, TypeId Derived, TypeId Base) noexcept
        {
            INK_RETURN_IF(!Derived.valid() || !Base.valid() || Derived == Base, false);
            TypeId Cursor = Derived;
            while (Cursor.valid())
            {
                const auto* Info = Session.layoutTable().findNominalInfo(Cursor);
                INK_RETURN_IF(!Info, false);
                Cursor = Info->DirectBaseType;
                INK_RETURN_IF(Cursor == Base, true);
            }
            return false;
        }

        bool isCovariantReturn(const SemaSession& Session, TypeId BaseRet, TypeId DerivedRet) noexcept
        {
            INK_RETURN_IF(BaseRet == DerivedRet, true);
            const auto& Table = Session.typeTable();
            INK_RETURN_IF(!Table.contains(BaseRet) || !Table.contains(DerivedRet), false);
            const auto& B = Table.get(BaseRet);
            const auto& D = Table.get(DerivedRet);
            if ((B.Kind == SemTypeKind::Pointer && D.Kind == SemTypeKind::Pointer) || (B.Kind == SemTypeKind::Reference && D.Kind == SemTypeKind::Reference))
            {
                INK_RETURN_IF(B.IsConstQual != D.IsConstQual, false);
                const auto& BElem = Table.get(B.ElementType);
                const auto& DElem = Table.get(D.ElementType);
                INK_RETURN_IF(!hir::hasTypeFlag(BElem.Flags, TypeFlags::IsClass) || !hir::hasTypeFlag(DElem.Flags, TypeFlags::IsClass), false);
                return isStrictClassSubclass(Session, D.ElementType, B.ElementType);
            }
            return false;
        }

        bool receiverMatches(const SemSignatureDetail& BaseSig, const SemSignatureDetail& DerivedSig) noexcept
        {
            return BaseSig.HasReceiver == DerivedSig.HasReceiver && BaseSig.ReceiverIsMutRef == DerivedSig.ReceiverIsMutRef && BaseSig.ReceiverIsConstRef == DerivedSig.ReceiverIsConstRef && BaseSig.ReceiverIsByValue == DerivedSig.ReceiverIsByValue;
        }

        bool paramsMatchExactly(const SemSignatureDetail& BaseSig, const SemSignatureDetail& DerivedSig) noexcept
        {
            INK_RETURN_IF(BaseSig.CanonicalSig.Abi != DerivedSig.CanonicalSig.Abi || BaseSig.CanonicalSig.IsCVariadic != DerivedSig.CanonicalSig.IsCVariadic, false);
            INK_RETURN_IF(BaseSig.Params.size() != DerivedSig.Params.size() || BaseSig.CanonicalSig.Params.size() != DerivedSig.CanonicalSig.Params.size(), false);
            for (std::size_t I = 0U; I < BaseSig.Params.size(); ++I)
            {
                const auto& BP = BaseSig.Params[I];
                const auto& DP = DerivedSig.Params[I];
                INK_RETURN_IF(BP.IsAnonymous != DP.IsAnonymous, false);
                INK_RETURN_IF(!BP.IsAnonymous && BP.Name != DP.Name, false);
                INK_RETURN_IF(BaseSig.CanonicalSig.Params[I].Type != DerivedSig.CanonicalSig.Params[I].Type, false);
            }
            return true;
        }

        // Detects signature-conflict shape ignoring receiver/label differences that are still illegal overrides/conflicts (e.g. changing label to `_` or changing pass-by-value vs ref).
        bool conflictsByPosition(const SemaSession& Session, const SemSignatureDetail& BaseSig, const SemSignatureDetail& DerivedSig) noexcept
        {
            INK_RETURN_IF(BaseSig.Params.size() != DerivedSig.Params.size(), false);
            for (std::size_t I = 0U; I < BaseSig.Params.size(); ++I)
            {
                const auto& BP = BaseSig.Params[I];
                const auto& DP = DerivedSig.Params[I];
                if (!BP.IsAnonymous && !DP.IsAnonymous && BP.Name != DP.Name)
                {
                    return false;
                }
                const TypeId BType = BaseSig.CanonicalSig.Params[I].Type;
                const TypeId DType = DerivedSig.CanonicalSig.Params[I].Type;
                const auto Unwrap = [&](TypeId T)
                {
                    const auto& Info = Session.typeTable().get(T);
                    return Info.Kind == SemTypeKind::Reference ? Info.ElementType : T;
                };
                if (Unwrap(BType) != Unwrap(DType))
                {
                    return false;
                }
            }
            return true;
        }

        bool checkOverrideDetails(SemaSession& Session, const SemDeclHeader& BaseHdr, const SemFunctionDetail& BaseFn, const SemDeclHeader& DerivedHdr, const SemFunctionDetail& DerivedFn, TypeId BaseOwnerType, bool RequireNoDefaults, bool RequirePublic)
        {
            const std::string_view MethodName = core::NamePool::instance().text(DerivedHdr.Name);
            bool Ok = true;
            if (RequirePublic && DerivedHdr.Visibility != frontend::ast::VisibilityKind::Public)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaOverrideSignatureMismatch>(DerivedHdr.Origin.Source, DerivedHdr.Origin.Span, MethodName, "overriding method must be 'public'");
                Ok = false;
            }
            if (DerivedFn.IsComptimeOnly && !BaseFn.IsComptimeOnly)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeOnlyOverride>(DerivedHdr.Origin.Source, DerivedHdr.Origin.Span, MethodName, formatTypeName(Session, BaseOwnerType));
                Ok = false;
            }
            if (BaseFn.IsNoReturn && !DerivedFn.IsNoReturn)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaOverrideNoreturnViolation>(DerivedHdr.Origin.Source, DerivedHdr.Origin.Span, MethodName);
                Ok = false;
            }
            if (RequireNoDefaults)
            {
                for (const SemParamDetail& Param : DerivedFn.Signature.Params)
                {
                    if (Param.DefaultAst != nullptr)
                    {
                        const std::string_view ParamName = Param.Name != core::NAME_None ? core::NamePool::instance().text(Param.Name) : "_";
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaOverrideDefaultArgForbidden>(DerivedHdr.Origin.Source, Param.Span, MethodName, ParamName);
                        Ok = false;
                    }
                }
            }
            if (!isCovariantReturn(Session, BaseFn.Signature.CanonicalSig.ReturnType, DerivedFn.Signature.CanonicalSig.ReturnType))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaOverrideReturnNotCovariant>(DerivedHdr.Origin.Source, DerivedHdr.Origin.Span, MethodName, formatTypeName(Session, DerivedFn.Signature.CanonicalSig.ReturnType), formatTypeName(Session, BaseFn.Signature.CanonicalSig.ReturnType));
                Ok = false;
            }
            static_cast<void>(BaseHdr);
            return Ok;
        }

        // BFS interface collector preserving direct declaration order and deduplicating diamond ancestors.
        std::vector<TypeId> collectAllInterfacesBfs(const SemaSession& Session, TypeId DirectBaseClass, std::span<const TypeId> DirectInterfaces)
        {
            std::vector<TypeId> Result;
            std::unordered_set<TypeId> Seen;
            std::deque<TypeId> Queue;

            if (DirectBaseClass.valid())
            {
                if (const auto* BaseHier = Session.findNominalHierarchy(DirectBaseClass))
                {
                    for (const TypeId Iface : BaseHier->AllInterfaces)
                    {
                        if (Seen.insert(Iface).second)
                        {
                            Result.push_back(Iface);
                        }
                    }
                }
            }
            for (const TypeId Direct : DirectInterfaces)
            {
                if (Seen.insert(Direct).second)
                {
                    Result.push_back(Direct);
                    Queue.push_back(Direct);
                }
            }
            while (!Queue.empty())
            {
                const TypeId Cur = Queue.front();
                Queue.pop_front();
                if (const auto* CurInfo = Session.layoutTable().findNominalInfo(Cur))
                {
                    for (const TypeId Parent : CurInfo->DirectParentInterfaces)
                    {
                        if (Seen.insert(Parent).second)
                        {
                            Result.push_back(Parent);
                            Queue.push_back(Parent);
                        }
                    }
                }
            }
            return Result;
        }

        bool isInterfaceAncestorOrSame(const SemaSession& Session, TypeId Sub, TypeId Ancestor) noexcept
        {
            INK_RETURN_IF(Sub == Ancestor, true);
            const auto* Hier = Session.findNominalHierarchy(Sub);
            INK_RETURN_IF(!Hier, false);
            return std::ranges::contains(Hier->AllInterfaces, Ancestor);
        }

        struct InterfaceMethodSlotMeta
        {
                InterfaceMethodIdentity Identity;
                const SemDeclHeader* Header = nullptr;
                const SemFunctionDetail* Detail = nullptr;
        };

        std::vector<InterfaceMethodSlotMeta> collectInterfaceOrderedSlots(const SemaSession& Session, TypeId IfaceType)
        {
            std::vector<InterfaceMethodSlotMeta> Slots;
            std::vector<TypeId> VisitOrder;
            VisitOrder.push_back(IfaceType);
            if (const auto* Hier = Session.findNominalHierarchy(IfaceType))
            {
                VisitOrder.insert(VisitOrder.end(), Hier->AllInterfaces.begin(), Hier->AllInterfaces.end());
            }

            for (const TypeId CurIface : VisitOrder)
            {
                const auto& CurVal = Session.typeTable().get(CurIface);
                const auto* Container = Session.findExpandedContainer(CurVal.NominalDef, nullptr);
                if (!Container)
                {
                    continue;
                }
                for (const hir::DefId Def : Container->OrderedDecls)
                {
                    const auto* Hdr = Session.findLoadedDeclHeader(Def);
                    const auto* Fn = Session.findFunctionDetail(Def);
                    if (!Hdr || !Fn || Hdr->Kind != SemDeclKind::Method)
                    {
                        continue;
                    }
                    const InterfaceMethodIdentity Id{CurIface, Def};
                    if (!std::ranges::any_of(Slots, [&](const InterfaceMethodSlotMeta& Existing)
                                             {
                                                 return Existing.Identity == Id;
                                             }))
                    {
                        Slots.push_back({Id, Hdr, Fn});
                    }
                }
            }
            return Slots;
        }
    } // namespace

    bool NominalChecker::checkHierarchies(std::span<const SemDeclHeader* const> Declarations)
    {
        std::vector<TypeId> TypesToBuild;
        std::unordered_map<TypeId, const SemDeclHeader*> HeaderByType;
        for (const auto* Header : Declarations)
        {
            if ((Header->Kind != SemDeclKind::Struct && Header->Kind != SemDeclKind::Class && Header->Kind != SemDeclKind::Union && Header->Kind != SemDeclKind::Enum && Header->Kind != SemDeclKind::Interface) || Header->IsOpaqueFfi)
            {
                continue;
            }
            const auto TypeOpt = Session.typeTable().findNominal(Header->Def);
            if (!TypeOpt || !Session.layoutTable().findNominalInfo(*TypeOpt))
            {
                continue;
            }
            TypesToBuild.push_back(*TypeOpt);
            HeaderByType[*TypeOpt] = Header;
        }

        // Order: interfaces parent-before-child first, then classes base-before-derived, then value types.
        std::vector<TypeId> Ordered;
        std::unordered_set<TypeId> Visited;
        const auto OrderVisit = [&](this auto&& Self, TypeId Type) -> void
        {
            if (!HeaderByType.contains(Type) || !Visited.insert(Type).second)
            {
                return;
            }
            if (const auto* Info = Session.layoutTable().findNominalInfo(Type))
            {
                if (Info->DirectBaseType.valid())
                {
                    Self(Info->DirectBaseType);
                }
                for (const TypeId Iface : Info->DirectParentInterfaces)
                {
                    Self(Iface);
                }
            }
            Ordered.push_back(Type);
        };
        for (const TypeId Type : TypesToBuild)
        {
            if (HeaderByType[Type]->Kind == SemDeclKind::Interface)
            {
                OrderVisit(Type);
            }
        }
        for (const TypeId Type : TypesToBuild)
        {
            OrderVisit(Type);
        }

        bool AllOk = true;
        for (const TypeId Type : Ordered)
        {
            const SemDeclHeader* OwnerHdr = HeaderByType[Type];
            const hir::NominalTypeInfo* Info = Session.layoutTable().findNominalInfo(Type);
            const ExpandedContainer* Container = Session.findExpandedContainer(OwnerHdr->Def, nullptr);
            if (!Info || !Container)
            {
                continue;
            }

            QueryGuard Guard(Session.queryEngine(), QueryKey::makeType(QueryKind::ClassOrInterfaceHierarchy, Type), OwnerHdr->Origin.Source, OwnerHdr->Origin.Span);
            if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
            {
                continue;
            }
            if (Guard.enterResult() != QueryEnterResult::Entered)
            {
                AllOk = false;
                continue;
            }

            NominalHierarchyInfo Hier;
            Hier.OwnerType = Type;
            Hier.DirectBaseClass = Info->DirectBaseType;
            Hier.DirectInterfaces.assign(Info->DirectParentInterfaces.begin(), Info->DirectParentInterfaces.end());
            Hier.AllInterfaces = collectAllInterfacesBfs(Session, Hier.DirectBaseClass, Hier.DirectInterfaces);

            bool TypeOk = true;
            std::unordered_set<hir::DefId, hir::DefIdHash> UsedOverrideDecls;

            // A) Interface hierarchy validation (default overrides, re-abstraction, unified declarations).
            if (OwnerHdr->Kind == SemDeclKind::Interface)
            {
                std::vector<InterfaceSlotBinding> SelfBindings;
                // First store partial hierarchy with AllInterfaces so collectInterfaceOrderedSlots works.
                Session.storeNominalHierarchy(Type, Hier);
                const auto Slots = collectInterfaceOrderedSlots(Session, Type);
                for (const auto& Slot : Slots)
                {
                    InterfaceSlotBinding Binding;
                    Binding.Requirement = Slot.Identity;
                    if (Slot.Detail->HasBody)
                    {
                        Binding.BoundImpl = hir::ResolvedMethodRef{Slot.Identity.MethodDef};
                        Binding.IsAdoptedDefault = true;
                        Binding.DefaultOriginInterface = Slot.Identity.DeclaringInterface;
                    }
                    SelfBindings.push_back(Binding);
                }
                // Check own methods against inherited parent interface methods for override / re-abstraction rules.
                for (const hir::DefId Def : Container->OrderedDecls)
                {
                    const auto* Hdr = Session.findLoadedDeclHeader(Def);
                    const auto* Fn = Session.findFunctionDetail(Def);
                    if (!Hdr || !Fn || Hdr->Kind != SemDeclKind::Method)
                    {
                        continue;
                    }
                    bool MatchedParent = false;
                    bool MatchedParentDefault = false;
                    for (const auto& Slot : Slots)
                    {
                        if (Slot.Identity.DeclaringInterface == Type)
                        {
                            continue;
                        }
                        if (Slot.Header->Name == Hdr->Name && receiverMatches(Slot.Detail->Signature, Fn->Signature) && paramsMatchExactly(Slot.Detail->Signature, Fn->Signature))
                        {
                            MatchedParent = true;
                            if (Slot.Detail->HasBody)
                            {
                                MatchedParentDefault = true;
                            }
                            TypeOk &= checkOverrideDetails(Session, *Slot.Header, *Slot.Detail, *Hdr, *Fn, Slot.Identity.DeclaringInterface, true, false);
                        }
                    }
                    if (Fn->HasBody)
                    {
                        if (MatchedParentDefault && !Fn->IsOverride)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaMissingOverrideAttr>(Hdr->Origin.Source, Hdr->Origin.Span, core::NamePool::instance().text(Hdr->Name));
                            TypeOk = false;
                        }
                        else if (!MatchedParentDefault && Fn->IsOverride)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpuriousOverrideAttr>(Hdr->Origin.Source, Hdr->Origin.Span, core::NamePool::instance().text(Hdr->Name));
                            TypeOk = false;
                        }
                    }
                    else if (Fn->IsOverride)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpuriousOverrideAttr>(Hdr->Origin.Source, Hdr->Origin.Span, core::NamePool::instance().text(Hdr->Name));
                        TypeOk = false;
                    }
                    static_cast<void>(MatchedParent);
                }
                Hier.InterfaceBindings[Type] = std::move(SelfBindings);
                Session.storeNominalHierarchy(Type, std::move(Hier));
                AllOk &= Guard.finish(TypeOk ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
                continue;
            }

            // B) Class virtual method table and base member conflict checks.
            if (OwnerHdr->Kind == SemDeclKind::Class)
            {
                if (Hier.DirectBaseClass.valid())
                {
                    if (const auto* BaseHier = Session.findNominalHierarchy(Hier.DirectBaseClass))
                    {
                        Hier.VirtualIntroDecls = BaseHier->VirtualIntroDecls;
                        Hier.MethodSlots = BaseHier->MethodSlots;
                    }
                }

                // Collect visible non-virtual & static base methods from the base chain for conflict detection (INK-S0517).
                struct BaseMethodEntry
                {
                        TypeId OwnerType;
                        const SemDeclHeader* Header;
                        const SemFunctionDetail* Detail;
                        bool IsVirtualSlot = false;
                };
                std::vector<BaseMethodEntry> BaseVisibleNonVirtual;
                std::unordered_set<hir::DefId, hir::DefIdHash> BaseVirtualDefs;
                for (const auto& Intro : Hier.VirtualIntroDecls)
                {
                    BaseVirtualDefs.insert(Intro.MethodDef);
                }
                for (const auto& Slot : Hier.MethodSlots)
                {
                    BaseVirtualDefs.insert(Slot.MethodDef);
                }
                for (TypeId Anc = Hier.DirectBaseClass; Anc.valid();)
                {
                    const auto* AncInfo = Session.layoutTable().findNominalInfo(Anc);
                    const auto* AncContainer = Session.findExpandedContainer(Session.typeTable().get(Anc).NominalDef, nullptr);
                    if (AncContainer)
                    {
                        for (const hir::DefId MDef : AncContainer->OrderedDecls)
                        {
                            const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                            const auto* MFn = Session.findFunctionDetail(MDef);
                            if (!MHdr || !MFn || MHdr->Kind != SemDeclKind::Method)
                            {
                                continue;
                            }
                            const bool Visible = MHdr->Visibility == frontend::ast::VisibilityKind::Public || MHdr->Def.ModuleIndex == OwnerHdr->Def.ModuleIndex;
                            if (Visible && !BaseVirtualDefs.contains(MDef))
                            {
                                BaseVisibleNonVirtual.push_back({Anc, MHdr, MFn, false});
                            }
                        }
                    }
                    Anc = AncInfo ? AncInfo->DirectBaseType : TypeId{};
                }

                for (const hir::DefId Def : Container->OrderedDecls)
                {
                    const auto* Hdr = Session.findLoadedDeclHeader(Def);
                    const auto* Fn = Session.findFunctionDetail(Def);
                    if (!Hdr || !Fn || Hdr->Kind != SemDeclKind::Method || Hdr->IsStatic || Hdr->IsTemplate)
                    {
                        continue;
                    }
                    const std::string_view MethodName = core::NamePool::instance().text(Hdr->Name);

                    // Check conflict with visible non-virtual or static base methods (INK-S0517).
                    for (const auto& BaseM : BaseVisibleNonVirtual)
                    {
                        if (BaseM.Header->Name != Hdr->Name)
                        {
                            continue;
                        }
                        if (BaseM.Header->IsStatic || (receiverMatches(BaseM.Detail->Signature, Fn->Signature) && paramsMatchExactly(BaseM.Detail->Signature, Fn->Signature)) || conflictsByPosition(Session, BaseM.Detail->Signature, Fn->Signature))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaBaseMemberSignatureConflict>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName, formatTypeName(Session, BaseM.OwnerType));
                            TypeOk = false;
                            break;
                        }
                    }

                    // Search inherited virtual slots for exact signature match.
                    std::optional<std::size_t> MatchedSlot;
                    bool MatchedWrongSigOverride = false;
                    for (std::size_t S = 0U; S < Hier.MethodSlots.size(); ++S)
                    {
                        const auto* BaseSlotHdr = Session.findLoadedDeclHeader(Hier.MethodSlots[S].MethodDef);
                        const auto* BaseSlotFn = Session.findFunctionDetail(Hier.MethodSlots[S].MethodDef);
                        if (!BaseSlotHdr || !BaseSlotFn || BaseSlotHdr->Name != Hdr->Name)
                        {
                            continue;
                        }
                        if (receiverMatches(BaseSlotFn->Signature, Fn->Signature) && paramsMatchExactly(BaseSlotFn->Signature, Fn->Signature))
                        {
                            MatchedSlot = S;
                            break;
                        }
                        if (Fn->IsOverride || conflictsByPosition(Session, BaseSlotFn->Signature, Fn->Signature))
                        {
                            MatchedWrongSigOverride = true;
                        }
                    }

                    if (MatchedSlot.has_value())
                    {
                        const std::size_t S = *MatchedSlot;
                        const auto* BaseSlotHdr = Session.findLoadedDeclHeader(Hier.MethodSlots[S].MethodDef);
                        const auto* BaseSlotFn = Session.findFunctionDetail(Hier.MethodSlots[S].MethodDef);
                        const TypeId BaseOwner = Session.typeTable().findNominal(BaseSlotHdr->OwnerDef).value_or(Hier.DirectBaseClass);
                        if (BaseSlotFn->IsFinal)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaOverrideFinalMethod>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName, formatTypeName(Session, BaseOwner));
                            TypeOk = false;
                        }
                        else if (!Fn->IsOverride)
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaMissingOverrideAttr>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName);
                            TypeOk = false;
                        }
                        else
                        {
                            UsedOverrideDecls.insert(Def);
                            TypeOk &= checkOverrideDetails(Session, *BaseSlotHdr, *BaseSlotFn, *Hdr, *Fn, BaseOwner, true, true);
                        }
                        Hier.MethodSlots[S] = hir::ResolvedMethodRef{Def};
                    }
                    else if (MatchedWrongSigOverride && Fn->IsOverride)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaOverrideSignatureMismatch>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName, "receiver, parameter types, or parameter labels do not match any base virtual method");
                        UsedOverrideDecls.insert(Def);
                        TypeOk = false;
                    }
                    else if (MatchedWrongSigOverride && !Fn->IsOverride)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaBaseMemberSignatureConflict>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName, formatTypeName(Session, Hier.DirectBaseClass));
                        TypeOk = false;
                    }
                    else if (Fn->IsVirtual)
                    {
                        Hier.VirtualIntroDecls.push_back(hir::ResolvedMethodRef{Def});
                        Hier.MethodSlots.push_back(hir::ResolvedMethodRef{Def});
                    }
                    else if (Fn->IsFinal && !Fn->IsOverride)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpuriousOverrideAttr>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName);
                        TypeOk = false;
                    }
                }

                hir::VTableLayout VTable;
                VTable.ClassType = Type;
                VTable.VirtualIntroDecls = Hier.VirtualIntroDecls;
                VTable.MethodSlots = Hier.MethodSlots;
                VTable.ImplementedInterfaces = Hier.AllInterfaces;
                Session.storeClassVTable(Type, VTable);
            }

            // C) Validate explicit interface implementations and bind all implemented interfaces.
            struct ExplicitImplEntry
            {
                    TypeId TargetInterface;
                    hir::DefId MethodDef;
                    const SemDeclHeader* Header;
                    const SemFunctionDetail* Detail;
                    hir::DefId TargetIfaceMethodDef;
            };
            std::vector<ExplicitImplEntry> ExplicitImpls;

            // Inherit explicit interface implementations from base class chain.
            if (Hier.DirectBaseClass.valid())
            {
                if (const auto* BaseHier = Session.findNominalHierarchy(Hier.DirectBaseClass))
                {
                    for (const auto& [IfaceTy, Bindings] : BaseHier->InterfaceBindings)
                    {
                        for (const auto& B : Bindings)
                        {
                            if (B.IsExplicitImpl && B.BoundImpl.valid())
                            {
                                const auto* H = Session.findLoadedDeclHeader(B.BoundImpl.MethodDef);
                                const auto* F = Session.findFunctionDetail(B.BoundImpl.MethodDef);
                                if (H && F)
                                {
                                    ExplicitImpls.push_back({B.Requirement.DeclaringInterface, B.BoundImpl.MethodDef, H, F, B.Requirement.MethodDef});
                                }
                            }
                        }
                    }
                }
            }

            // Register and validate this type's own explicit interface implementations.
            for (const hir::DefId Def : Container->OrderedDecls)
            {
                const auto* Hdr = Session.findLoadedDeclHeader(Def);
                const auto* Fn = Session.findFunctionDetail(Def);
                if (!Hdr || !Fn || Hdr->Kind != SemDeclKind::ExplicitInterfaceImplMethod)
                {
                    continue;
                }
                const std::string_view MethodName = core::NamePool::instance().text(Hdr->Name);
                const TypeId TargetIface = Fn->ExplicitInterfaceType;
                if (!TargetIface.valid() || !hir::hasTypeFlag(Session.typeTable().get(TargetIface).Flags, TypeFlags::IsInterface) || !std::ranges::contains(Hier.AllInterfaces, TargetIface))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaExplicitIfaceImplInvalidHost>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName, "target interface is not implemented by this type");
                    TypeOk = false;
                    continue;
                }
                if (!Fn->HasBody || Hdr->IsStatic || Fn->IsVirtual || Fn->IsFinal)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaExplicitIfaceImplInvalidHost>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName, "explicit interface implementation must be a non-static body method without #[virtual] or #[final]");
                    TypeOk = false;
                    continue;
                }
                // Match a method directly declared on TargetIface.
                const auto* IfaceContainer = Session.findExpandedContainer(Session.typeTable().get(TargetIface).NominalDef, nullptr);
                hir::DefId MatchedIfaceMethod;
                const SemDeclHeader* MatchedIfaceHdr = nullptr;
                const SemFunctionDetail* MatchedIfaceFn = nullptr;
                if (IfaceContainer)
                {
                    for (const hir::DefId IDef : IfaceContainer->OrderedDecls)
                    {
                        const auto* IHdr = Session.findLoadedDeclHeader(IDef);
                        const auto* IFn = Session.findFunctionDetail(IDef);
                        if (IHdr && IFn && IHdr->Kind == SemDeclKind::Method && IHdr->Name == Hdr->Name && receiverMatches(IFn->Signature, Fn->Signature) && paramsMatchExactly(IFn->Signature, Fn->Signature))
                        {
                            MatchedIfaceMethod = IDef;
                            MatchedIfaceHdr = IHdr;
                            MatchedIfaceFn = IFn;
                            break;
                        }
                    }
                }
                if (!MatchedIfaceMethod.valid())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaExplicitIfaceImplInvalidHost>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName, "no matching method directly declared on the specified interface");
                    TypeOk = false;
                    continue;
                }
                TypeOk &= checkOverrideDetails(Session, *MatchedIfaceHdr, *MatchedIfaceFn, *Hdr, *Fn, TargetIface, true, false);
                if (Fn->IsOverride)
                {
                    if (MatchedIfaceFn->HasBody)
                    {
                        UsedOverrideDecls.insert(Def);
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpuriousOverrideAttr>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName);
                        TypeOk = false;
                    }
                }
                // Check duplicate explicit impl on the same equivalence class.
                const bool Dup = std::ranges::any_of(ExplicitImpls, [&](const ExplicitImplEntry& Existing)
                                                     {
                                                         if (Existing.Header->Name != Hdr->Name || !receiverMatches(Existing.Detail->Signature, Fn->Signature) || !paramsMatchExactly(Existing.Detail->Signature, Fn->Signature))
                                                         {
                                                             return false;
                                                         }
                                                         return isInterfaceAncestorOrSame(Session, Existing.TargetInterface, TargetIface) || isInterfaceAncestorOrSame(Session, TargetIface, Existing.TargetInterface);
                                                     });
                if (Dup)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateExplicitIfaceImpl>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName, formatTypeName(Session, TargetIface));
                    TypeOk = false;
                    continue;
                }
                ExplicitImpls.push_back({TargetIface, Def, Hdr, Fn, MatchedIfaceMethod});
            }

            // Helper to find an ordinary public instance method on Type (or inherited class chain) matching a requirement.
            struct FoundOrdinaryMethod
            {
                    hir::DefId MethodDef;
                    const SemDeclHeader* Header = nullptr;
                    const SemFunctionDetail* Detail = nullptr;
                    bool IsDeclaredOnSelf = false;
                    bool IsClassVirtualSlot = false;
                    std::uint32_t ClassVTableSlot = std::numeric_limits<std::uint32_t>::max();
            };
            const auto FindOrdinaryImpl = [&](const SemDeclHeader& ReqHdr, const SemFunctionDetail& ReqFn) -> std::optional<FoundOrdinaryMethod>
            {
                for (TypeId Cur = Type; Cur.valid();)
                {
                    const auto* CurContainer = Session.findExpandedContainer(Session.typeTable().get(Cur).NominalDef, nullptr);
                    if (CurContainer)
                    {
                        for (const hir::DefId MDef : CurContainer->OrderedDecls)
                        {
                            const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                            const auto* MFn = Session.findFunctionDetail(MDef);
                            if (!MHdr || !MFn || MHdr->Kind != SemDeclKind::Method || MHdr->IsStatic || MHdr->IsTemplate)
                            {
                                continue;
                            }
                            if (MHdr->Visibility != frontend::ast::VisibilityKind::Public)
                            {
                                continue;
                            }
                            if (MHdr->Name == ReqHdr.Name && receiverMatches(ReqFn.Signature, MFn->Signature) && paramsMatchExactly(ReqFn.Signature, MFn->Signature))
                            {
                                FoundOrdinaryMethod Found{MDef, MHdr, MFn, Cur == Type};
                                // If this method corresponds to a class vtable slot, bind to the most-derived effective slot.
                                for (std::size_t S = 0U; S < Hier.MethodSlots.size(); ++S)
                                {
                                    if (Hier.MethodSlots[S].MethodDef == MDef || Hier.VirtualIntroDecls[S].MethodDef == MDef)
                                    {
                                        Found.IsClassVirtualSlot = true;
                                        Found.ClassVTableSlot = static_cast<std::uint32_t>(S);
                                        Found.MethodDef = Hier.MethodSlots[S].MethodDef;
                                        Found.Header = Session.findLoadedDeclHeader(Found.MethodDef);
                                        Found.Detail = Session.findFunctionDetail(Found.MethodDef);
                                        Found.IsDeclaredOnSelf = Found.Header && Found.Header->OwnerDef == OwnerHdr->Def;
                                        break;
                                    }
                                }
                                return Found;
                            }
                        }
                    }
                    const auto* CurInfo = Session.layoutTable().findNominalInfo(Cur);
                    Cur = CurInfo ? CurInfo->DirectBaseType : TypeId{};
                }
                return std::nullopt;
            };

            // Bind every implemented interface I in Hier.AllInterfaces.
            for (const TypeId IfaceType : Hier.AllInterfaces)
            {
                const auto Slots = collectInterfaceOrderedSlots(Session, IfaceType);
                std::vector<InterfaceSlotBinding> Bindings;
                std::vector<hir::InterfaceMethodSlotEntry> LayoutSlots;
                Bindings.reserve(Slots.size());
                LayoutSlots.reserve(Slots.size());

                for (const auto& Slot : Slots)
                {
                    InterfaceSlotBinding Binding;
                    Binding.Requirement = Slot.Identity;

                    // Compute all competing/dominating interface declarations for this method across Hier.AllInterfaces.
                    std::vector<InterfaceMethodSlotMeta> RelatedDecls;
                    for (const TypeId CandidateIface : Hier.AllInterfaces)
                    {
                        if (!isInterfaceAncestorOrSame(Session, CandidateIface, Slot.Identity.DeclaringInterface) && !isInterfaceAncestorOrSame(Session, Slot.Identity.DeclaringInterface, CandidateIface))
                        {
                            continue;
                        }
                        const auto* CandContainer = Session.findExpandedContainer(Session.typeTable().get(CandidateIface).NominalDef, nullptr);
                        if (!CandContainer)
                        {
                            continue;
                        }
                        for (const hir::DefId CandDef : CandContainer->OrderedDecls)
                        {
                            const auto* CandHdr = Session.findLoadedDeclHeader(CandDef);
                            const auto* CandFn = Session.findFunctionDetail(CandDef);
                            if (CandHdr && CandFn && CandHdr->Kind == SemDeclKind::Method && CandHdr->Name == Slot.Header->Name && receiverMatches(Slot.Detail->Signature, CandFn->Signature) && paramsMatchExactly(Slot.Detail->Signature, CandFn->Signature))
                            {
                                RelatedDecls.push_back({{CandidateIface, CandDef}, CandHdr, CandFn});
                            }
                        }
                    }
                    // Keep non-dominated declarations: A dominates B if A != B and A inherits from B.
                    std::vector<InterfaceMethodSlotMeta> MostSpecific;
                    for (const auto& Cand : RelatedDecls)
                    {
                        const bool Dominated = std::ranges::any_of(RelatedDecls, [&](const InterfaceMethodSlotMeta& Other)
                                                                   {
                                                                       return Other.Identity.DeclaringInterface != Cand.Identity.DeclaringInterface && isInterfaceAncestorOrSame(Session, Other.Identity.DeclaringInterface, Cand.Identity.DeclaringInterface);
                                                                   });
                        if (!Dominated)
                        {
                            MostSpecific.push_back(Cand);
                        }
                    }
                    const bool HasEffectiveDefault = std::ranges::any_of(MostSpecific, [](const InterfaceMethodSlotMeta& M)
                                                                         {
                                                                             return M.Detail->HasBody;
                                                                         });

                    // Priority 1: Explicit interface implementation matching this equivalence class.
                    const auto ExplicitIt = std::ranges::find_if(ExplicitImpls, [&](const ExplicitImplEntry& E)
                                                                 {
                                                                     if (E.Header->Name != Slot.Header->Name || !receiverMatches(Slot.Detail->Signature, E.Detail->Signature) || !paramsMatchExactly(Slot.Detail->Signature, E.Detail->Signature))
                                                                     {
                                                                         return false;
                                                                     }
                                                                     return isInterfaceAncestorOrSame(Session, E.TargetInterface, Slot.Identity.DeclaringInterface) || isInterfaceAncestorOrSame(Session, Slot.Identity.DeclaringInterface, E.TargetInterface);
                                                                 });
                    if (ExplicitIt != ExplicitImpls.end())
                    {
                        Binding.BoundImpl = hir::ResolvedMethodRef{ExplicitIt->MethodDef};
                        Binding.IsExplicitImpl = true;
                        Bindings.push_back(Binding);
                        LayoutSlots.push_back({Binding.BoundImpl, false, {}});
                        continue;
                    }

                    // Priority 2: Public ordinary instance method on Type (or base class).
                    if (const auto Ordinary = FindOrdinaryImpl(*Slot.Header, *Slot.Detail))
                    {
                        Binding.BoundImpl = hir::ResolvedMethodRef{Ordinary->MethodDef};
                        Binding.IsClassVirtualSlot = Ordinary->IsClassVirtualSlot;
                        Binding.ClassVTableSlot = Ordinary->ClassVTableSlot;
                        if (Ordinary->IsDeclaredOnSelf)
                        {
                            if (HasEffectiveDefault && !Ordinary->Detail->IsOverride && !UsedOverrideDecls.contains(Ordinary->MethodDef))
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaMissingOverrideAttr>(Ordinary->Header->Origin.Source, Ordinary->Header->Origin.Span, core::NamePool::instance().text(Ordinary->Header->Name));
                                TypeOk = false;
                            }
                            if (HasEffectiveDefault && Ordinary->Detail->IsOverride)
                            {
                                UsedOverrideDecls.insert(Ordinary->MethodDef);
                            }
                            TypeOk &= checkOverrideDetails(Session, *Slot.Header, *Slot.Detail, *Ordinary->Header, *Ordinary->Detail, Slot.Identity.DeclaringInterface, HasEffectiveDefault, true);
                        }
                        Bindings.push_back(Binding);
                        LayoutSlots.push_back({Binding.BoundImpl, false, {}});
                        continue;
                    }

                    // Priority 3: Interface default adoption (must have a unique non-dominated default and no competing
                    // non-dominated default or abstract across ALL implemented interfaces!).
                    std::vector<InterfaceMethodSlotMeta> AllMatchingDecls;
                    for (const TypeId CandidateIface : Hier.AllInterfaces)
                    {
                        const auto* CandContainer = Session.findExpandedContainer(Session.typeTable().get(CandidateIface).NominalDef, nullptr);
                        if (!CandContainer)
                        {
                            continue;
                        }
                        for (const hir::DefId CandDef : CandContainer->OrderedDecls)
                        {
                            const auto* CandHdr = Session.findLoadedDeclHeader(CandDef);
                            const auto* CandFn = Session.findFunctionDetail(CandDef);
                            if (CandHdr && CandFn && CandHdr->Kind == SemDeclKind::Method && CandHdr->Name == Slot.Header->Name && receiverMatches(Slot.Detail->Signature, CandFn->Signature) && paramsMatchExactly(Slot.Detail->Signature, CandFn->Signature))
                            {
                                AllMatchingDecls.push_back({{CandidateIface, CandDef}, CandHdr, CandFn});
                            }
                        }
                    }
                    std::vector<InterfaceMethodSlotMeta> MostSpecificAll;
                    for (const auto& Cand : AllMatchingDecls)
                    {
                        const bool Dominated = std::ranges::any_of(AllMatchingDecls, [&](const InterfaceMethodSlotMeta& Other)
                                                                   {
                                                                       return Other.Identity.DeclaringInterface != Cand.Identity.DeclaringInterface && isInterfaceAncestorOrSame(Session, Other.Identity.DeclaringInterface, Cand.Identity.DeclaringInterface);
                                                                   });
                        if (!Dominated)
                        {
                            MostSpecificAll.push_back(Cand);
                        }
                    }
                    const bool AnyEffectiveDefault = std::ranges::any_of(MostSpecificAll, [](const InterfaceMethodSlotMeta& M)
                                                                         {
                                                                             return M.Detail->HasBody;
                                                                         });
                    if (MostSpecificAll.size() == 1U && MostSpecificAll.front().Detail->HasBody)
                    {
                        const auto& Chosen = MostSpecificAll.front();
                        Binding.BoundImpl = hir::ResolvedMethodRef{Chosen.Identity.MethodDef};
                        Binding.IsAdoptedDefault = true;
                        Binding.DefaultOriginInterface = Chosen.Identity.DeclaringInterface;
                        Bindings.push_back(Binding);
                        LayoutSlots.push_back({Binding.BoundImpl, true, Chosen.Identity.DeclaringInterface});
                        continue;
                    }
                    if (AnyEffectiveDefault && MostSpecificAll.size() > 1U)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaInterfaceDefaultAmbiguous>(OwnerHdr->Origin.Source, OwnerHdr->Origin.Span, core::NamePool::instance().text(Slot.Header->Name), formatTypeName(Session, Type));
                        TypeOk = false;
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaInterfaceMethodUnimplemented>(OwnerHdr->Origin.Source, OwnerHdr->Origin.Span, formatTypeName(Session, Type), core::NamePool::instance().text(Slot.Header->Name), formatTypeName(Session, Slot.Identity.DeclaringInterface));
                        TypeOk = false;
                    }
                    Bindings.push_back(Binding);
                    LayoutSlots.push_back({});
                }

                const auto* IfaceInfo = Session.layoutTable().findNominalInfo(IfaceType);
                hir::InterfaceTableLayout ITable;
                ITable.ImplType = Type;
                ITable.InterfaceType = IfaceType;
                if (IfaceInfo)
                {
                    ITable.DirectParentInterfaces = IfaceInfo->DirectParentInterfaces;
                }
                ITable.MethodImplSlots = LayoutSlots;
                Session.storeInterfaceTable(Type, IfaceType, ITable);
                Hier.InterfaceBindings[IfaceType] = std::move(Bindings);
            }

            // Check that no #[override] on this type was spurious (matched neither a base virtual nor an interface default).
            for (const hir::DefId Def : Container->OrderedDecls)
            {
                const auto* Hdr = Session.findLoadedDeclHeader(Def);
                const auto* Fn = Session.findFunctionDetail(Def);
                if (Hdr && Fn && Hdr->Kind == SemDeclKind::Method && Fn->IsOverride && !UsedOverrideDecls.contains(Def))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpuriousOverrideAttr>(Hdr->Origin.Source, Hdr->Origin.Span, core::NamePool::instance().text(Hdr->Name));
                    TypeOk = false;
                }
            }

            Session.storeNominalHierarchy(Type, std::move(Hier));
            AllOk &= Guard.finish(TypeOk ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
        }
        return AllOk;
    }
} // namespace ink::sema
