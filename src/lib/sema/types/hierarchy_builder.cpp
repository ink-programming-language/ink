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
                const auto* Container = Session.findExpandedContainer(CurVal.NominalDef, CurVal.InstanceKey);
                if (!Container)
                {
                    continue;
                }
                for (const hir::DefId Def : Container->OrderedDecls)
                {
                    const auto* Hdr = Session.findLoadedDeclHeader(Def);
                    const auto* Fn = Session.findFunctionDetail(Def, CurVal.InstanceKey);
                    if (!Hdr || !Fn || Hdr->Kind != SemDeclKind::Method)
                    {
                        continue;
                    }
                    // VisitOrder already contains each declaring interface exactly once.
                    Slots.push_back({{CurIface, Def}, Hdr, Fn});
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
        const auto OrderVisit = [&, &Session = Session](this auto&& Self, TypeId Type) -> void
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
            AllOk &= checkSingleHierarchy(Type);
        }
        return AllOk;
    }

    bool NominalChecker::checkSingleHierarchy(TypeId Type)
    {
        const auto& TypeInfoVal = Session.typeTable().get(Type);
        const hir::MonomorphKey* TypeInst = TypeInfoVal.InstanceKey;
        const SemDeclHeader* OwnerHdr = TypeInfoVal.NominalDef.valid() ? Session.findLoadedDeclHeader(TypeInfoVal.NominalDef) : nullptr;
        const hir::NominalTypeInfo* Info = Session.layoutTable().findNominalInfo(Type);
        const ExpandedContainer* Container = OwnerHdr ? Session.findExpandedContainer(OwnerHdr->Def, TypeInst) : nullptr;
        INK_RETURN_IF(!OwnerHdr || !Info || !Container, true);

        QueryGuard Guard(Session.queryEngine(), QueryKey::makeType(QueryKind::ClassOrInterfaceHierarchy, Type), OwnerHdr->Origin.Source, OwnerHdr->Origin.Span);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            return true;
        }
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return false;
        }

        // Generic signatures may require a concrete parent before the SCC-wide hierarchy pass.
        const auto EnsureParent = [&](TypeId Parent)
        {
            INK_RETURN_IF(!Parent.valid() || Session.findNominalHierarchy(Parent), true);
            const auto& ParentType = Session.typeTable().get(Parent);
            const auto* Members = Session.findExpandedContainer(ParentType.NominalDef, ParentType.InstanceKey);
            INK_RETURN_IF(!Members || !Session.layoutTable().findNominalInfo(Parent), false);
            for (const auto Member : Members->OrderedDecls)
            {
                const auto* Hdr = Session.findLoadedDeclHeader(Member);
                if (Hdr && !Hdr->IsTemplate && (Hdr->Kind == SemDeclKind::Method || Hdr->Kind == SemDeclKind::ExplicitInterfaceImplMethod) && !Session.findFunctionDetail(Member, ParentType.InstanceKey))
                {
                    INK_RETURN_IF(!Types.resolveFuncSignature(Member, ParentType.InstanceKey, Members->ContainerScope), false);
                }
            }
            return checkSingleHierarchy(Parent);
        };
        if (!EnsureParent(Info->DirectBaseType) || !std::ranges::all_of(Info->DirectParentInterfaces, EnsureParent))
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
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
            Session.storeNominalHierarchy(Type, Hier);
            const auto Slots = collectInterfaceOrderedSlots(Session, Type);
            for (const auto& Slot : Slots)
            {
                InterfaceSlotBinding Binding;
                Binding.Requirement = Slot.Identity;
                if (Slot.Detail->HasBody)
                {
                    Binding.BoundImpl = Slot.Identity.method(Session.typeTable());
                    Binding.IsAdoptedDefault = true;
                    Binding.DefaultOriginInterface = Slot.Identity.DeclaringInterface;
                }
                SelfBindings.push_back(Binding);
            }
            for (const hir::DefId Def : Container->OrderedDecls)
            {
                const auto* Hdr = Session.findLoadedDeclHeader(Def);
                const auto* Fn = Session.findFunctionDetail(Def, TypeInst);
                if (!Hdr || !Fn || Hdr->Kind != SemDeclKind::Method)
                {
                    continue;
                }
                bool MatchedParentDefault = false;
                for (const auto& Slot : Slots)
                {
                    if (Slot.Identity.DeclaringInterface == Type)
                    {
                        continue;
                    }
                    if (Slot.Header->Name == Hdr->Name && receiverMatches(Slot.Detail->Signature, Fn->Signature) && paramsMatchExactly(Slot.Detail->Signature, Fn->Signature))
                    {
                        if (Slot.Detail->HasBody)
                        {
                            const bool Dominated = std::ranges::any_of(Slots, [&](const auto& Other)
                                                                       {
                                                                           const auto Declaring = Other.Identity.DeclaringInterface;
                                                                           return Declaring != Type && Declaring != Slot.Identity.DeclaringInterface && Other.Header->Name == Hdr->Name && receiverMatches(Other.Detail->Signature, Fn->Signature) && paramsMatchExactly(Other.Detail->Signature, Fn->Signature) && isInterfaceAncestorOrSame(Session, Declaring, Slot.Identity.DeclaringInterface);
                                                                       });
                            MatchedParentDefault |= !Dominated;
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
            }
            Hier.InterfaceBindings[Type] = std::move(SelfBindings);
            Session.storeNominalHierarchy(Type, std::move(Hier));
            return Guard.finish(TypeOk ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
        }

        std::unordered_set<hir::DefId, hir::DefIdHash> ReportedMissingOverride;
        const auto ReportMissingOverrideOnce = [&](const SemDeclHeader& Decl)
        {
            if (ReportedMissingOverride.insert(Decl.Def).second)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaMissingOverrideAttr>(Decl.Origin.Source, Decl.Origin.Span, core::NamePool::instance().text(Decl.Name));
            }
            TypeOk = false;
        };
        const auto IsExemptBaseConflictProtocol = [](std::string_view MethodName) noexcept
        {
            return MethodName == "__copy__" || MethodName == "__assign__" || MethodName == "__move_assign__" || MethodName == "__cast_from__";
        };
        // Explicit implementations and lifecycle methods do not introduce ordinary names.
        struct VisibleMember
        {
                const SemDeclHeader* Header;
                const SemFunctionDetail* Detail;
        };
        std::unordered_map<core::Name, std::vector<VisibleMember>> Visible;
        const auto IsOrdinary = [](SemDeclKind Kind)
        {
            return Kind == SemDeclKind::Field || Kind == SemDeclKind::StaticField || Kind == SemDeclKind::TypeAlias || Kind == SemDeclKind::Method || Kind == SemDeclKind::EnumVariant;
        };
        const auto ReportConflict = [&](const SemDeclHeader& Member, const SemDeclHeader& Other)
        {
            const core::DiagnosticRelatedInformation Previous{core::DiagnosticRelatedKind::PreviousDeclaration, Other.Origin.Source, Other.Origin.Span, {}};
            Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(Member.Origin.Source, Member.Origin.Span, std::span(&Previous, 1U), core::NamePool::instance().text(Member.Name));
            TypeOk = false;
        };
        if (Hier.DirectBaseClass.valid() || !Hier.AllInterfaces.empty())
        {
            for (const auto Def : Container->OrderedDecls)
            {
                const auto* Header = Session.findLoadedDeclHeader(Def);
                if (Header && IsOrdinary(Header->Kind))
                {
                    Visible[Header->Name].push_back({Header, Session.findFunctionDetail(Def, TypeInst)});
                }
            }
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
                const auto& AncVal = Session.typeTable().get(Anc);
                const auto* AncInfo = Session.layoutTable().findNominalInfo(Anc);
                const auto* AncContainer = Session.findExpandedContainer(AncVal.NominalDef, AncVal.InstanceKey);
                if (AncContainer)
                {
                    for (const hir::DefId MDef : AncContainer->OrderedDecls)
                    {
                        const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                        const auto* MFn = Session.findFunctionDetail(MDef, AncVal.InstanceKey);
                        if (!MHdr || !IsOrdinary(MHdr->Kind) || (MHdr->Visibility != frontend::ast::VisibilityKind::Public && MHdr->Def.ModuleIndex != OwnerHdr->Def.ModuleIndex))
                        {
                            continue;
                        }
                        auto& Members = Visible[MHdr->Name];
                        for (const auto& Derived : Members)
                        {
                            if (Derived.Header->OwnerDef == OwnerHdr->Def && (Derived.Header->Kind != SemDeclKind::Method || MHdr->Kind != SemDeclKind::Method))
                            {
                                ReportConflict(*Derived.Header, *MHdr);
                                break;
                            }
                        }
                        Members.push_back({MHdr, MFn});
                        if (MHdr->Kind == SemDeclKind::Method && MFn && !BaseVirtualDefs.contains(MDef) && !IsExemptBaseConflictProtocol(core::NamePool::instance().text(MHdr->Name)))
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
                const auto* Fn = Session.findFunctionDetail(Def, TypeInst);
                if (!Hdr || !Fn || Hdr->Kind != SemDeclKind::Method || Hdr->IsTemplate)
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
                    if (OverloadCoexistenceChecker::parametersConflict(BaseM.Detail->Signature, Fn->Signature, Session.typeTable()))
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
                    const auto* BaseSlotFn = Session.findFunctionDetail(Hier.MethodSlots[S].MethodDef, Hier.MethodSlots[S].InstanceKey);
                    if (!BaseSlotHdr || !BaseSlotFn || BaseSlotHdr->Name != Hdr->Name)
                    {
                        continue;
                    }
                    if (receiverMatches(BaseSlotFn->Signature, Fn->Signature) && paramsMatchExactly(BaseSlotFn->Signature, Fn->Signature))
                    {
                        MatchedSlot = S;
                        break;
                    }
                    if (Fn->IsOverride || OverloadCoexistenceChecker::parametersConflict(BaseSlotFn->Signature, Fn->Signature, Session.typeTable()))
                    {
                        MatchedWrongSigOverride = true;
                    }
                }

                if (MatchedSlot.has_value())
                {
                    const std::size_t S = *MatchedSlot;
                    const auto* BaseSlotHdr = Session.findLoadedDeclHeader(Hier.MethodSlots[S].MethodDef);
                    const auto* BaseSlotFn = Session.findFunctionDetail(Hier.MethodSlots[S].MethodDef, Hier.MethodSlots[S].InstanceKey);
                    const TypeId BaseOwner = Session.typeTable().findNominal(BaseSlotHdr->OwnerDef, Hier.MethodSlots[S].InstanceKey).value_or(Hier.DirectBaseClass);
                    if (BaseSlotFn->IsFinal)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaOverrideFinalMethod>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName, formatTypeName(Session, BaseOwner));
                        TypeOk = false;
                    }
                    else if (!Fn->IsOverride)
                    {
                        ReportMissingOverrideOnce(*Hdr);
                    }
                    else
                    {
                        UsedOverrideDecls.insert(Def);
                        TypeOk &= checkOverrideDetails(Session, *BaseSlotHdr, *BaseSlotFn, *Hdr, *Fn, BaseOwner, true, true);
                    }
                    Hier.MethodSlots[S] = hir::ResolvedMethodRef{Def, TypeInst};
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
                    Hier.VirtualIntroDecls.push_back(hir::ResolvedMethodRef{Def, TypeInst});
                    Hier.MethodSlots.push_back(hir::ResolvedMethodRef{Def, TypeInst});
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

        // Group same-signature declarations once. Connectivity through a shared parent
        // controls implementation identity, but lookup and ABI still keep separate slots.
        struct ExplicitImplEntry
        {
                hir::ResolvedMethodRef Method;
                const SemDeclHeader* Header;
                const SemFunctionDetail* Detail;
        };
        struct RequirementSet
        {
                std::vector<InterfaceMethodSlotMeta> Methods;
                std::vector<InterfaceMethodSlotMeta> MostSpecific;
                std::unordered_map<TypeId, TypeId> Family;
                std::unordered_map<TypeId, ExplicitImplEntry> ExplicitImpls;
                bool CheckedAdoption = false;

                bool hasDefault(TypeId Interface) const
                {
                    const auto Root = Family.find(Interface)->second;
                    return std::ranges::any_of(MostSpecific, [&](const auto& Method)
                                               {
                                                   return Method.Detail->HasBody && Family.find(Method.Identity.DeclaringInterface)->second == Root;
                                               });
                }
        };
        std::unordered_map<core::Name, std::vector<RequirementSet>> Requirements;
        std::unordered_map<TypeId, std::vector<InterfaceMethodSlotMeta>> OrderedSlots;
        const auto Matches = [](const RequirementSet& Set, const SemFunctionDetail& Fn)
        {
            const auto& Sig = Set.Methods.front().Detail->Signature;
            return receiverMatches(Sig, Fn.Signature) && paramsMatchExactly(Sig, Fn.Signature);
        };
        for (const auto Iface : Hier.AllInterfaces)
        {
            auto& Slots = OrderedSlots[Iface];
            Slots = collectInterfaceOrderedSlots(Session, Iface);
            for (const auto& Slot : Slots)
            {
                if (Slot.Identity.DeclaringInterface != Iface)
                {
                    continue;
                }
                auto& Sets = Requirements[Slot.Header->Name];
                auto It = std::ranges::find_if(Sets, [&](const auto& Set)
                                               {
                                                   return Matches(Set, *Slot.Detail);
                                               });
                auto& Set = It == Sets.end() ? Sets.emplace_back() : *It;
                Set.Methods.push_back(Slot);
                Set.Family.emplace(Iface, Iface);
            }
        }
        for (auto& [Name, Sets] : Requirements)
        {
            for (auto& Set : Sets)
            {
                for (const auto& Method : Set.Methods)
                {
                    const auto Current = Method.Identity.DeclaringInterface;
                    bool Dominated = false;
                    for (const auto& Other : Set.Methods)
                    {
                        const auto Child = Other.Identity.DeclaringInterface;
                        if (Child == Current || !isInterfaceAncestorOrSame(Session, Child, Current))
                        {
                            continue;
                        }
                        Dominated = true;
                        const auto Previous = Set.Family.find(Child)->second;
                        const auto Root = Set.Family.find(Current)->second;
                        if (Root != Previous)
                        {
                            for (auto& [Interface, Family] : Set.Family)
                            {
                                if (Family == Previous)
                                {
                                    Family = Root;
                                }
                            }
                        }
                    }
                    if (!Dominated)
                    {
                        Set.MostSpecific.push_back(Method);
                    }
                }
            }
        }
        const auto FindSet = [&](const SemDeclHeader& Hdr, const SemFunctionDetail& Fn) -> RequirementSet&
        {
            auto& Sets = Requirements.find(Hdr.Name)->second;
            return *std::ranges::find_if(Sets, [&](const auto& Set)
                                         {
                                             return Matches(Set, Fn);
                                         });
        };

        // Re-register every inherited binding in the newly unified family.
        const auto RegisterExplicit = [&](RequirementSet& Set, TypeId Target, ExplicitImplEntry Entry)
        {
            const auto [It, Added] = Set.ExplicitImpls.try_emplace(Set.Family.at(Target), Entry);
            if (!Added && It->second.Method != Entry.Method)
            {
                const auto& Previous = It->second.Header->Origin;
                const core::DiagnosticRelatedInformation Note{core::DiagnosticRelatedKind::PreviousDeclaration, Previous.Source, Previous.Span, {}};
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateExplicitIfaceImpl>(Entry.Header->Origin.Source, Entry.Header->Origin.Span, std::span(&Note, 1U), core::NamePool::instance().text(Entry.Header->Name), formatTypeName(Session, Target));
                TypeOk = false;
            }
        };

        // Inherit explicit interface implementations from base class chain.
        if (Hier.DirectBaseClass.valid())
        {
            if (const auto* BaseHier = Session.findNominalHierarchy(Hier.DirectBaseClass))
            {
                for (const auto Iface : BaseHier->AllInterfaces)
                {
                    const auto It = BaseHier->InterfaceBindings.find(Iface);
                    if (It == BaseHier->InterfaceBindings.end())
                    {
                        continue;
                    }
                    for (const auto& B : It->second)
                    {
                        if (B.IsExplicitImpl && B.BoundImpl.valid())
                        {
                            const auto* H = Session.findLoadedDeclHeader(B.BoundImpl.MethodDef);
                            const auto* F = Session.findFunctionDetail(B.BoundImpl.MethodDef, B.BoundImpl.InstanceKey);
                            if (H && F)
                            {
                                RegisterExplicit(FindSet(*H, *F), B.Requirement.DeclaringInterface, {B.BoundImpl, H, F});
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
            const auto* Fn = Session.findFunctionDetail(Def, TypeInst);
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
            const auto& TargetIfaceVal = Session.typeTable().get(TargetIface);
            const auto* IfaceContainer = Session.findExpandedContainer(TargetIfaceVal.NominalDef, TargetIfaceVal.InstanceKey);
            hir::DefId MatchedIfaceMethod;
            const SemDeclHeader* MatchedIfaceHdr = nullptr;
            const SemFunctionDetail* MatchedIfaceFn = nullptr;
            if (IfaceContainer)
            {
                for (const hir::DefId IDef : IfaceContainer->OrderedDecls)
                {
                    const auto* IHdr = Session.findLoadedDeclHeader(IDef);
                    const auto* IFn = Session.findFunctionDetail(IDef, TargetIfaceVal.InstanceKey);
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
            auto& Set = FindSet(*MatchedIfaceHdr, *MatchedIfaceFn);
            const bool ReplacesDefault = Set.hasDefault(TargetIface);
            if (ReplacesDefault != Fn->IsOverride)
            {
                if (ReplacesDefault)
                {
                    ReportMissingOverrideOnce(*Hdr);
                }
                else
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpuriousOverrideAttr>(Hdr->Origin.Source, Hdr->Origin.Span, MethodName);
                    TypeOk = false;
                }
            }
            RegisterExplicit(Set, TargetIface, {{Def, TypeInst}, Hdr, Fn});
        }

        // Helper to find an ordinary public instance method on Type (or inherited class chain) matching a requirement.
        struct FoundOrdinaryMethod
        {
                hir::ResolvedMethodRef Method;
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
                const auto& CurVal = Session.typeTable().get(Cur);
                const auto* CurContainer = Session.findExpandedContainer(CurVal.NominalDef, CurVal.InstanceKey);
                if (CurContainer)
                {
                    for (const hir::DefId MDef : CurContainer->OrderedDecls)
                    {
                        const auto* MHdr = Session.findLoadedDeclHeader(MDef);
                        const auto* MFn = Session.findFunctionDetail(MDef, CurVal.InstanceKey);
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
                            FoundOrdinaryMethod Found{{MDef, CurVal.InstanceKey}, MHdr, MFn, Cur == Type};
                            // If this method corresponds to a class vtable slot, bind to the most-derived effective slot.
                            for (std::size_t S = 0U; S < Hier.MethodSlots.size(); ++S)
                            {
                                if (Hier.MethodSlots[S].MethodDef == MDef || Hier.VirtualIntroDecls[S].MethodDef == MDef)
                                {
                                    Found.IsClassVirtualSlot = true;
                                    Found.ClassVTableSlot = static_cast<std::uint32_t>(S);
                                    Found.Method = Hier.MethodSlots[S];
                                    Found.Header = Session.findLoadedDeclHeader(Found.Method.MethodDef);
                                    Found.Detail = Session.findFunctionDetail(Found.Method.MethodDef, Hier.MethodSlots[S].InstanceKey);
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
            const auto& Slots = OrderedSlots.find(IfaceType)->second;
            std::vector<InterfaceSlotBinding> Bindings;
            std::vector<hir::InterfaceMethodSlotEntry> LayoutSlots;
            Bindings.reserve(Slots.size());
            LayoutSlots.reserve(Slots.size());

            for (const auto& Slot : Slots)
            {
                InterfaceSlotBinding Binding;
                Binding.Requirement = Slot.Identity;

                auto& Set = FindSet(*Slot.Header, *Slot.Detail);
                const bool HasEffectiveDefault = Set.hasDefault(Slot.Identity.DeclaringInterface);

                // Priority 1: Explicit interface implementation matching this equivalence class.
                const auto Explicit = Set.ExplicitImpls.find(Set.Family.at(Slot.Identity.DeclaringInterface));
                if (Explicit != Set.ExplicitImpls.end())
                {
                    const auto* ExplicitIt = &Explicit->second;
                    Binding.BoundImpl = ExplicitIt->Method;
                    if (Slot.Identity.DeclaringInterface == IfaceType)
                    {
                        TypeOk &= checkOverrideDetails(Session, *Slot.Header, *Slot.Detail, *ExplicitIt->Header, *ExplicitIt->Detail, IfaceType, true, false);
                    }
                    Binding.IsExplicitImpl = true;
                    Bindings.push_back(Binding);
                    LayoutSlots.push_back({Binding.BoundImpl, false, {}});
                    continue;
                }

                // Priority 2: Public ordinary instance method on Type (or base class).
                if (const auto Ordinary = FindOrdinaryImpl(*Slot.Header, *Slot.Detail))
                {
                    Binding.BoundImpl = Ordinary->Method;
                    Binding.IsClassVirtualSlot = Ordinary->IsClassVirtualSlot;
                    Binding.ClassVTableSlot = Ordinary->ClassVTableSlot;
                    if (Ordinary->IsDeclaredOnSelf && Slot.Identity.DeclaringInterface == IfaceType)
                    {
                        if (HasEffectiveDefault && !Ordinary->Detail->IsOverride && !UsedOverrideDecls.contains(Ordinary->Method.MethodDef))
                        {
                            ReportMissingOverrideOnce(*Ordinary->Header);
                        }
                        if (HasEffectiveDefault && Ordinary->Detail->IsOverride)
                        {
                            UsedOverrideDecls.insert(Ordinary->Method.MethodDef);
                        }
                    }
                    if (Slot.Identity.DeclaringInterface == IfaceType)
                    {
                        TypeOk &= checkOverrideDetails(Session, *Slot.Header, *Slot.Detail, *Ordinary->Header, *Ordinary->Detail, Slot.Identity.DeclaringInterface, HasEffectiveDefault && Ordinary->IsDeclaredOnSelf, true);
                    }
                    Bindings.push_back(Binding);
                    LayoutSlots.push_back({Binding.BoundImpl, false, {}});
                    continue;
                }

                // Priority 3: Interface default adoption (exclude equivalence classes already bound via Priority 1 explicit impls!).
                std::vector<InterfaceMethodSlotMeta> UnboundMostSpecific;
                UnboundMostSpecific.reserve(Set.MostSpecific.size());
                for (const auto& M : Set.MostSpecific)
                {
                    const auto FamIt = Set.Family.find(M.Identity.DeclaringInterface);
                    if (FamIt == Set.Family.end() || !Set.ExplicitImpls.contains(FamIt->second))
                    {
                        UnboundMostSpecific.push_back(M);
                    }
                }
                const auto& MostSpecificAll = UnboundMostSpecific;
                const bool AnyEffectiveDefault = std::ranges::any_of(MostSpecificAll, [](const InterfaceMethodSlotMeta& M)
                                                                     {
                                                                         return M.Detail->HasBody;
                                                                     });
                if (MostSpecificAll.size() == 1U && MostSpecificAll.front().Detail->HasBody)
                {
                    const auto& Chosen = MostSpecificAll.front();
                    if (!Set.CheckedAdoption)
                    {
                        Set.CheckedAdoption = true;
                        if (const auto It = Visible.find(Chosen.Header->Name); It != Visible.end())
                        {
                            for (const auto& Member : It->second)
                            {
                                if (Member.Header->Kind != SemDeclKind::Method || (Member.Detail && OverloadCoexistenceChecker::parametersConflict(Member.Detail->Signature, Chosen.Detail->Signature, Session.typeTable())))
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDeclaration>(Member.Header->Origin.Source, Member.Header->Origin.Span, core::NamePool::instance().text(Chosen.Header->Name));
                                    TypeOk = false;
                                    break;
                                }
                            }
                        }
                    }
                    Binding.BoundImpl = Chosen.Identity.method(Session.typeTable());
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
            const auto* Fn = Session.findFunctionDetail(Def, TypeInst);
            if (Hdr && Fn && Hdr->Kind == SemDeclKind::Method && Fn->IsOverride && !UsedOverrideDecls.contains(Def))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpuriousOverrideAttr>(Hdr->Origin.Source, Hdr->Origin.Span, core::NamePool::instance().text(Hdr->Name));
                TypeOk = false;
            }
        }

        Session.storeNominalHierarchy(Type, std::move(Hier));
        return Guard.finish(TypeOk ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
    }
} // namespace ink::sema
