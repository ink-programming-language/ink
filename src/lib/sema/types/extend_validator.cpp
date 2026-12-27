#include "ink/sema/types/nominal_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <array>
#include <string>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    namespace
    {
        hir::TypeId stripRefForConflict(hir::TypeId Type, const hir::TypeTable& Types) noexcept
        {
            INK_RETURN_IF(!Type.valid(), Type);
            const hir::SemType& Info = Types.get(Type);
            return Info.Kind == hir::SemTypeKind::Reference ? Info.ElementType : Type;
        }

        bool hasErrorParam(const SemFunctionDetail& Fn, hir::TypeId ErrorType) noexcept
        {
            return std::ranges::any_of(Fn.Signature.Params, [ErrorType](const SemParamDetail& Param)
                                       {
                                           return !Param.Type.valid() || Param.Type == ErrorType;
                                       });
        }

        bool extendSignaturesConflict(const SemSignatureDetail& Left, const SemSignatureDetail& Right, const hir::TypeTable& Types)
        {
            INK_RETURN_IF((Left.ReceiverIsMutRef && Right.ReceiverIsConstRef) || (Left.ReceiverIsConstRef && Right.ReceiverIsMutRef), false);
            const auto Match = [&Types](const SemParamDetail& L, const SemParamDetail& R)
            {
                const bool BothLabeled = !L.IsAnonymous && !L.IsPack && !R.IsAnonymous && !R.IsPack;
                return (!BothLabeled || L.Name == R.Name) && stripRefForConflict(L.Type, Types) == stripRefForConflict(R.Type, Types);
            };
            return std::ranges::equal(Left.Params, Right.Params, Match);
        }

        bool conflictsWithPointerBuiltin(const SemaSession& Session, const SemDeclHeader& Member, const SemFunctionDetail* Fn)
        {
            const std::string_view Name = core::NamePool::instance().text(Member.Name);
            if (Name != "addr" && Name != "add" && Name != "fromAddr")
            {
                return false;
            }
            if (Member.Kind != SemDeclKind::Method)
            {
                return true;
            }
            if (!Fn)
            {
                return false;
            }
            const auto& Sig = Fn->Signature;
            const auto& Types = Session.typeTable();
            if (Name == "addr")
            {
                return Sig.Params.empty();
            }
            if (Name == "add")
            {
                if (Sig.Params.size() != 1U)
                {
                    return false;
                }
                const auto& P = Sig.Params.front();
                const bool LabelOk = P.IsAnonymous || P.Name == core::NamePool::instance().intern("delta");
                return LabelOk && stripRefForConflict(P.Type, Types) == Types.builtinSizeInt(hir::Signedness::Signed);
            }
            if (Name == "fromAddr")
            {
                if (Sig.Params.size() != 1U)
                {
                    return false;
                }
                const auto& P = Sig.Params.front();
                const bool LabelOk = P.IsAnonymous || P.Name == core::NamePool::instance().intern("addr");
                return LabelOk && stripRefForConflict(P.Type, Types) == Types.builtinSizeInt(hir::Signedness::Unsigned);
            }
            return false;
        }
    } // namespace

    bool NominalChecker::validateExtensions(std::span<const SemDeclHeader* const> Declarations)
    {
        bool AllOk = true;
        const hir::TypeId ErrorType = Session.typeTable().builtinError();
        TypeKeyEncoder Encoder(Session);

        for (const SemDeclHeader* Header : Declarations)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            if (Header == nullptr || Header->Kind != SemDeclKind::Extend || Header->AstDecl == nullptr || Header->AstDecl->getKind() != frontend::ast::DeclKind::Extend)
            {
                continue;
            }
            if (Header->IsTemplate)
            {
                const auto* ExtAst = frontend::ast::cast<frontend::ast::ExtendDecl>(Header->AstDecl);
                ValidatedExtend Record;
                Record.ExtendDef = Header->Def;
                Record.IsGenericExtend = true;
                Record.Template = Session.findTemplateSkeleton(Header->Def);
                Record.TargetPattern = ExtAst->TargetType;
                Session.storeValidatedExtend(Header->Def, std::move(Record));
                continue;
            }
            const QueryKey Key = QueryKey::makeDecl(QueryKind::ExtendValidate, Header->Def);
            QueryGuard Guard(Session.queryEngine(), Key, Header->Origin.Source, Header->Origin.Span);
            if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
            {
                continue;
            }
            if (Guard.enterResult() != QueryEnterResult::Entered)
            {
                AllOk = false;
                continue;
            }

            const auto* ExtAst = frontend::ast::cast<frontend::ast::ExtendDecl>(Header->AstDecl);
            const hir::TypeId Target = Types.resolveTypeNode(ExtAst->TargetType, Header->LexicalScope, Header->Hygiene, TypePositionKind::GeneralTypeExpr, nullptr, false);
            if (!Target.valid() || Target == ErrorType)
            {
                AllOk &= Guard.finish(QueryOutcome::Failure) == QueryStatus::Completed;
                continue;
            }

            const auto& TargetInfo = Session.typeTable().get(Target);
            const char* InvalidReason = nullptr;
            if (TargetInfo.Kind == hir::SemTypeKind::Void)
            {
                InvalidReason = "'void' cannot be extended";
            }
            else if (TargetInfo.Kind == hir::SemTypeKind::Reference)
            {
                InvalidReason = "reference types cannot be extended at top level";
            }
            else if (hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::IsInterface))
            {
                InvalidReason = "bare interfaces cannot be extended";
            }
            else if (TargetInfo.Kind == hir::SemTypeKind::Pointer && TargetInfo.ElementType.valid() && hir::hasTypeFlag(Session.typeTable().get(TargetInfo.ElementType).Flags, hir::TypeFlags::IsInterface))
            {
                InvalidReason = "interface pointers cannot be extended";
            }
            else if (hir::hasTypeFlag(TargetInfo.Flags, hir::TypeFlags::IsComptimeOnly))
            {
                InvalidReason = "compile-time-only types cannot be extended";
            }

            if (InvalidReason != nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendInvalidTarget>(Header->Origin.Source, ExtAst->TargetType ? ExtAst->TargetType->getSourceRange() : Header->Origin.Span, formatTypeName(Session, Target), InvalidReason);
                AllOk = false;
                static_cast<void>(Guard.finish(QueryOutcome::Failure));
                continue;
            }

            ValidatedExtend Record;
            Record.ExtendDef = Header->Def;
            Record.ConcreteTargetType = Target;
            Record.IsGenericExtend = false;
            Record.StructuralTargetKey = Encoder.encodeAndCacheType(Target).Bytes;
            Session.storeValidatedExtend(Header->Def, std::move(Record));

            bool AliasOk = true;
            if (const ExpandedContainer* Members = Session.findExpandedContainer(Header->Def, nullptr))
            {
                Session.nameResolver().scope(Members->ContainerScope).BoundSelfType = Target;
                for (const hir::DefId MemberDef : Members->OrderedDecls)
                {
                    if (const auto* MemberHdr = Session.findLoadedDeclHeader(MemberDef); MemberHdr != nullptr && MemberHdr->Kind == SemDeclKind::TypeAlias)
                    {
                        const hir::TypeId Resolved = Types.resolveTypeAlias(MemberDef, nullptr, MemberHdr->Origin.Source, MemberHdr->Origin.Span);
                        AliasOk &= Resolved != ErrorType;
                    }
                }
            }

            const bool Completed = Guard.finish(AliasOk ? QueryOutcome::Success : QueryOutcome::Failure) == QueryStatus::Completed;
            AllOk &= AliasOk && Completed;
        }
        return AllOk;
    }

    bool NominalChecker::checkExtensionConflicts(std::span<const ModuleId> Modules, std::span<const SemDeclHeader* const> Declarations)
    {
        bool AllOk = true;
        const hir::TypeId ErrorType = Session.typeTable().builtinError();
        VisibilityChecker Visibility(Session);

        auto EmitConflict = [&](const SemDeclHeader& Member, hir::TypeId TargetType, const SemDeclHeader* Prior = nullptr)
        {
            const std::string NameStr(core::NamePool::instance().text(Member.Name));
            const std::string TargetStr = formatTypeName(Session, TargetType);
            if (Prior != nullptr)
            {
                const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, Prior->Origin.Source, Prior->Origin.Span, {}}};
                Session.diagEmitter().emitError<core::DiagnosticKind::SemaExtendMemberConflict>(Member.Origin.Source, Member.Origin.Span, Notes, NameStr, TargetStr);
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendMemberConflict>(Member.Origin.Source, Member.Origin.Span, NameStr, TargetStr);
            }
            AllOk = false;
        };

        // 1. Check each extension member against visible primary / inherited / adopted-default members and pointer builtins.
        for (const SemDeclHeader* ExtHdr : Declarations)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            if (ExtHdr == nullptr || ExtHdr->Kind != SemDeclKind::Extend || ExtHdr->IsTemplate)
            {
                continue;
            }
            const ValidatedExtend* Valid = Session.findValidatedExtend(ExtHdr->Def);
            const ExpandedContainer* ExtMembers = Session.findExpandedContainer(ExtHdr->Def, nullptr);
            if (Valid == nullptr || !Valid->ConcreteTargetType.valid() || ExtMembers == nullptr)
            {
                continue;
            }

            const hir::TypeId Target = Valid->ConcreteTargetType;
            const auto& TargetInfo = Session.typeTable().get(Target);
            VisibilityAccessContext Access{.FromModule = ModuleId{ExtHdr->Def.ModuleIndex}};
            const auto* BaseHier = Session.findNominalHierarchy(Target);

            for (const hir::DefId MemberDef : ExtMembers->OrderedDecls)
            {
                const SemDeclHeader* Member = Session.findLoadedDeclHeader(MemberDef);
                if (Member == nullptr || Member->Name == core::NAME_None)
                {
                    continue;
                }
                const SemFunctionDetail* MemberFn = Member->Kind == SemDeclKind::Method ? Session.findFunctionDetail(MemberDef) : nullptr;
                if (Member->Kind == SemDeclKind::Method && (MemberFn == nullptr || hasErrorParam(*MemberFn, ErrorType)))
                {
                    continue;
                }

                if (TargetInfo.Kind == hir::SemTypeKind::Pointer && conflictsWithPointerBuiltin(Session, *Member, MemberFn))
                {
                    EmitConflict(*Member, Target);
                    continue;
                }

                bool Reported = false;
                for (hir::TypeId Cur = Target; Cur.valid() && !Reported;)
                {
                    const hir::DefId CurDef = Session.typeTable().get(Cur).NominalDef;
                    const ExpandedContainer* Primary = CurDef.valid() ? Session.findExpandedContainer(CurDef, nullptr) : nullptr;
                    if (Primary != nullptr)
                    {
                        const auto& Syms = Session.nameResolver().scope(Primary->ContainerScope).Symbols;
                        if (const auto It = Syms.find(Member->Name); It != Syms.end())
                        {
                            for (const auto& Entry : It->second)
                            {
                                const SemDeclHeader* Existing = Session.findLoadedDeclHeader(Entry.Def);
                                if (Existing == nullptr || !Visibility.canAccess(Entry.Def, Access))
                                {
                                    continue;
                                }
                                if (Member->Kind != SemDeclKind::Method || Existing->Kind != SemDeclKind::Method)
                                {
                                    EmitConflict(*Member, Target, Existing);
                                    Reported = true;
                                    break;
                                }
                                const SemFunctionDetail* ExistingFn = Session.findFunctionDetail(Entry.Def);
                                if (ExistingFn != nullptr && !hasErrorParam(*ExistingFn, ErrorType) && extendSignaturesConflict(MemberFn->Signature, ExistingFn->Signature, Session.typeTable()))
                                {
                                    EmitConflict(*Member, Target, Existing);
                                    Reported = true;
                                    break;
                                }
                            }
                        }
                    }
                    const auto* CurInfo = Session.layoutTable().findNominalInfo(Cur);
                    Cur = CurInfo ? CurInfo->DirectBaseType : hir::TypeId{};
                }

                if (!Reported && BaseHier != nullptr)
                {
                    for (const hir::TypeId IfaceType : BaseHier->AllInterfaces)
                    {
                        const auto BindIt = BaseHier->InterfaceBindings.find(IfaceType);
                        if (BindIt == BaseHier->InterfaceBindings.end())
                        {
                            continue;
                        }
                        for (const auto& Slot : BindIt->second)
                        {
                            if (!Slot.IsAdoptedDefault || !Slot.BoundImpl.valid())
                            {
                                continue;
                            }
                            const SemDeclHeader* DefaultHdr = Session.findLoadedDeclHeader(Slot.BoundImpl.MethodDef);
                            if (DefaultHdr == nullptr || DefaultHdr->Name != Member->Name)
                            {
                                continue;
                            }
                            if (Member->Kind != SemDeclKind::Method)
                            {
                                EmitConflict(*Member, Target, DefaultHdr);
                                Reported = true;
                                break;
                            }
                            const SemFunctionDetail* DefaultFn = Session.findFunctionDetail(Slot.BoundImpl.MethodDef);
                            if (DefaultFn != nullptr && !hasErrorParam(*DefaultFn, ErrorType) && extendSignaturesConflict(MemberFn->Signature, DefaultFn->Signature, Session.typeTable()))
                            {
                                EmitConflict(*Member, Target, DefaultHdr);
                                Reported = true;
                                break;
                            }
                        }
                        if (Reported)
                        {
                            break;
                        }
                    }
                }
            }
        }

        // 2. Check same-module extensions with equivalent normalized targets for member conflicts.
        for (const ModuleId ModId : Modules)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            const auto Owned = Session.extendRegistry().ownedExtensionsOf(ModId);
            for (std::size_t I = 0U; I < Owned.size(); ++I)
            {
                const ValidatedExtend* LeftValid = Session.findValidatedExtend(Owned[I]);
                const ExpandedContainer* LeftMembers = Session.findExpandedContainer(Owned[I], nullptr);
                if (LeftValid == nullptr || LeftValid->IsGenericExtend || !LeftValid->ConcreteTargetType.valid() || LeftMembers == nullptr)
                {
                    continue;
                }
                for (std::size_t J = I + 1U; J < Owned.size(); ++J)
                {
                    const ValidatedExtend* RightValid = Session.findValidatedExtend(Owned[J]);
                    const ExpandedContainer* RightMembers = Session.findExpandedContainer(Owned[J], nullptr);
                    if (RightValid == nullptr || RightValid->IsGenericExtend || RightValid->ConcreteTargetType != LeftValid->ConcreteTargetType || RightMembers == nullptr)
                    {
                        continue;
                    }
                    for (const hir::DefId RightDef : RightMembers->OrderedDecls)
                    {
                        const SemDeclHeader* RightHdr = Session.findLoadedDeclHeader(RightDef);
                        if (RightHdr == nullptr || RightHdr->Name == core::NAME_None)
                        {
                            continue;
                        }
                        const SemFunctionDetail* RightFn = RightHdr->Kind == SemDeclKind::Method ? Session.findFunctionDetail(RightDef) : nullptr;
                        if (RightHdr->Kind == SemDeclKind::Method && (RightFn == nullptr || hasErrorParam(*RightFn, ErrorType)))
                        {
                            continue;
                        }
                        for (const hir::DefId LeftDef : LeftMembers->OrderedDecls)
                        {
                            const SemDeclHeader* LeftHdr = Session.findLoadedDeclHeader(LeftDef);
                            if (LeftHdr == nullptr || LeftHdr->Name != RightHdr->Name)
                            {
                                continue;
                            }
                            if (LeftHdr->Kind != SemDeclKind::Method || RightHdr->Kind != SemDeclKind::Method)
                            {
                                EmitConflict(*RightHdr, RightValid->ConcreteTargetType, LeftHdr);
                                break;
                            }
                            const SemFunctionDetail* LeftFn = Session.findFunctionDetail(LeftDef);
                            if (LeftFn != nullptr && !hasErrorParam(*LeftFn, ErrorType) && extendSignaturesConflict(LeftFn->Signature, RightFn->Signature, Session.typeTable()))
                            {
                                EmitConflict(*RightHdr, RightValid->ConcreteTargetType, LeftHdr);
                                break;
                            }
                        }
                    }
                }
            }
        }

        return AllOk;
    }
} // namespace ink::sema
