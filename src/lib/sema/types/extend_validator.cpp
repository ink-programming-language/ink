#include "ink/sema/types/nominal_checker.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/operator_protocol.h"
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
#include <unordered_map>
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

    namespace
    {
        void emitExtendConflict(SemaSession& Session, const SemDeclHeader& Member, hir::TypeId TargetType, const SemDeclHeader* Prior = nullptr)
        {
            const auto NameStr = core::NamePool::instance().text(Member.Name);
            const auto TargetStr = formatTypeName(Session, TargetType);
            std::vector<core::DiagnosticRelatedInformation> Notes;
            if (Prior)
            {
                Notes.push_back({core::DiagnosticRelatedKind::PreviousDeclaration, Prior->Origin.Source, Prior->Origin.Span, {}});
            }
            Session.diagEmitter().emitError<core::DiagnosticKind::SemaExtendMemberConflict>(Member.Origin.Source, Member.Origin.Span, Notes, NameStr, TargetStr);
        }
    } // namespace

    bool NominalChecker::checkExtensionMembers(const ExpandedContainer& Members, hir::TypeId Target)
    {
        bool AllOk = true;
        const auto ErrorType = Session.typeTable().builtinError();
        VisibilityChecker Visibility(Session);
        const auto EmitConflict = [&](const SemDeclHeader& Member, hir::TypeId TargetType, const SemDeclHeader* Prior = nullptr)
        {
            emitExtendConflict(Session, Member, TargetType, Prior);
            AllOk = false;
        };
        const auto& TargetInfo = Session.typeTable().get(Target);
        VisibilityAccessContext Access{.FromModule = ModuleId{Members.ContainerDef.ModuleIndex}};
        const auto* BaseHier = Session.findNominalHierarchy(Target);

        for (const hir::DefId MemberDef : Members.OrderedDecls)
        {
            const SemDeclHeader* Member = Session.findLoadedDeclHeader(MemberDef);
            if (Member == nullptr || Member->Name == core::NAME_None)
            {
                continue;
            }
            if (Member->Kind == SemDeclKind::Method && !Member->IsTemplate)
            {
                const auto NameText = core::NamePool::instance().text(Member->Name);
                const auto ProtoMethod = findProtocolMethod(NameText);
                if (TargetInfo.NominalDef.valid())
                {
                    if (const auto* OwnerHdr = Session.findLoadedDeclHeader(TargetInfo.NominalDef); OwnerHdr && OwnerHdr->Kind == SemDeclKind::Enum && ProtoMethod == ProtocolMethod::Equal)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaEnumEqProtocolForbidden>(Member->Origin.Source, Member->Origin.Span, core::NamePool::instance().text(OwnerHdr->Name));
                        AllOk = false;
                        continue;
                    }
                }
            }
            const SemFunctionDetail* MemberFn = Member->Kind == SemDeclKind::Method ? Session.findFunctionDetail(MemberDef, Members.InstanceKey) : nullptr;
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
                const ExpandedContainer* Primary = CurDef.valid() ? Session.findExpandedContainer(CurDef, Session.typeTable().get(Cur).InstanceKey) : nullptr;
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
                            const SemFunctionDetail* ExistingFn = Session.findFunctionDetail(Entry.Def, Session.typeTable().get(Cur).InstanceKey);
                            if (ExistingFn != nullptr && !hasErrorParam(*ExistingFn, ErrorType) && OverloadCoexistenceChecker::parametersConflict(MemberFn->Signature, ExistingFn->Signature, Session.typeTable()))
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
                        const SemFunctionDetail* DefaultFn = Session.findFunctionDetail(Slot.BoundImpl.MethodDef, Slot.BoundImpl.InstanceKey);
                        if (DefaultFn != nullptr && !hasErrorParam(*DefaultFn, ErrorType) && OverloadCoexistenceChecker::parametersConflict(MemberFn->Signature, DefaultFn->Signature, Session.typeTable()))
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

        return AllOk;
    }

    bool NominalChecker::checkExtensionConflicts(std::span<const ModuleId> Modules, std::span<const SemDeclHeader* const> Declarations)
    {
        bool AllOk = true;
        const auto ErrorType = Session.typeTable().builtinError();
        for (const auto* Header : Declarations)
        {
            INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
            if (!Header || Header->Kind != SemDeclKind::Extend || Header->IsTemplate)
            {
                continue;
            }
            const auto* Target = Session.findValidatedExtend(Header->Def);
            const auto* Members = Session.findExpandedContainer(Header->Def, nullptr);
            if (Target && Target->ConcreteTargetType.valid() && Members)
            {
                AllOk &= checkExtensionMembers(*Members, Target->ConcreteTargetType);
            }
        }
        // Each target/name bucket holds only earlier declarations in source order.
        for (const auto Mod : Modules)
        {
            std::unordered_map<hir::TypeId, std::unordered_map<core::Name, std::vector<const SemDeclHeader*>>> Buckets;
            for (const auto Def : Session.extendRegistry().ownedExtensionsOf(Mod))
            {
                INK_RETURN_IF(Session.options().Cancel.isCancelled(), false);
                const auto* Ext = Session.findValidatedExtend(Def);
                if (!Ext || Ext->IsGenericExtend || !Ext->ConcreteTargetType.valid())
                {
                    continue;
                }
                const auto* Members = Session.findExpandedContainer(Def, nullptr);
                if (!Members)
                {
                    continue;
                }
                auto& ByName = Buckets[Ext->ConcreteTargetType];
                for (const auto MemberDef : Members->OrderedDecls)
                {
                    const auto* Header = Session.findLoadedDeclHeader(MemberDef);
                    if (!Header || Header->Name == core::NAME_None)
                    {
                        continue;
                    }
                    const auto* Fn = Session.findFunctionDetail(MemberDef);
                    if (Header->Kind == SemDeclKind::Method && (!Fn || hasErrorParam(*Fn, ErrorType)))
                    {
                        continue;
                    }
                    auto& Earlier = ByName[Header->Name];
                    for (const auto* Prior : Earlier)
                    {
                        if (Prior->OwnerDef == Header->OwnerDef)
                        {
                            continue;
                        }
                        const auto* Other = Session.findFunctionDetail(Prior->Def);
                        if (Header->Kind != SemDeclKind::Method || Prior->Kind != SemDeclKind::Method || (Other && OverloadCoexistenceChecker::parametersConflict(Other->Signature, Fn->Signature, Session.typeTable())))
                        {
                            emitExtendConflict(Session, *Header, Ext->ConcreteTargetType, Prior);
                            AllOk = false;
                            break;
                        }
                    }
                    Earlier.push_back(Header);
                }
            }
        }
        // Also reject conflicting generic extensions targeting the same canonical target pattern in a module.
        for (const auto Mod : Modules)
        {
            struct GenericExtendKey
            {
                    std::string PatternKey;
                    const SemDeclHeader* Header = nullptr;
                    const ValidatedExtend* Valid = nullptr;
            };
            std::vector<GenericExtendKey> GenericExtends;
            for (const auto Def : Session.extendRegistry().ownedExtensionsOf(Mod))
            {
                const auto* Ext = Session.findValidatedExtend(Def);
                if (!Ext || !Ext->IsGenericExtend || !Ext->Template || !Ext->TargetPattern)
                {
                    continue;
                }
                const auto* ExtHdr = Session.findLoadedDeclHeader(Def);
                if (!ExtHdr)
                {
                    continue;
                }
                std::string KeyStr;
                if (Ext->TargetPattern->getKind() == frontend::ast::TypeKind::Pointer)
                {
                    const auto* Ptr = frontend::ast::cast<frontend::ast::PointerType>(Ext->TargetPattern);
                    KeyStr = Ptr->IsConst ? "*const <T>" : "*<T>";
                }
                else if (Ext->TargetPattern->getKind() == frontend::ast::TypeKind::Named)
                {
                    const auto* Named = frontend::ast::cast<frontend::ast::NamedType>(Ext->TargetPattern);
                    for (const auto& Seg : Named->Segments)
                    {
                        if (!KeyStr.empty())
                        {
                            KeyStr += ".";
                        }
                        if (Seg.name() && Seg.name()->isIdentifier())
                        {
                            KeyStr += core::NamePool::instance().text(Seg.name()->identifier());
                        }
                        if (!Seg.Suffixes.empty() && Seg.Suffixes[0].genericArgs())
                        {
                            KeyStr += "[" + std::to_string(Seg.Suffixes[0].genericArgs()->size()) + "]";
                        }
                    }
                }
                if (!KeyStr.empty())
                {
                    GenericExtends.push_back({std::move(KeyStr), ExtHdr, Ext});
                }
            }
            for (std::size_t I = 0U; I < GenericExtends.size(); ++I)
            {
                for (std::size_t J = I + 1U; J < GenericExtends.size(); ++J)
                {
                    if (GenericExtends[I].PatternKey != GenericExtends[J].PatternKey)
                    {
                        continue;
                    }
                    if (GenericExtends[I].Valid->Template->WhereAst != nullptr && GenericExtends[J].Valid->Template->WhereAst != nullptr)
                    {
                        continue;
                    }
                    const auto* AstA = frontend::ast::dynCast<frontend::ast::ExtendDecl>(GenericExtends[I].Header->AstDecl);
                    const auto* AstB = frontend::ast::dynCast<frontend::ast::ExtendDecl>(GenericExtends[J].Header->AstDecl);
                    if (!AstA || !AstB)
                    {
                        continue;
                    }
                    for (const auto* MA : AstA->Members)
                    {
                        const auto* FA = frontend::ast::dynCast<frontend::ast::FuncDecl>(MA);
                        if (!FA || !FA->Name.isIdentifier())
                        {
                            continue;
                        }
                        for (const auto* MB : AstB->Members)
                        {
                            const auto* FB = frontend::ast::dynCast<frontend::ast::FuncDecl>(MB);
                            if (!FB || !FB->Name.isIdentifier() || FA->Name.identifier() != FB->Name.identifier())
                            {
                                continue;
                            }
                            if (FA->Params.Params.size() == FB->Params.Params.size() && FA->Receiver.has_value() == FB->Receiver.has_value())
                            {
                                const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, GenericExtends[I].Header->Origin.Source, FA->getSourceRange(), {}}};
                                Session.diagEmitter().emitError<core::DiagnosticKind::SemaExtendMemberConflict>(GenericExtends[J].Header->Origin.Source, FB->getSourceRange(), Notes, core::NamePool::instance().text(FB->Name.identifier()), GenericExtends[J].PatternKey);
                                AllOk = false;
                            }
                        }
                    }
                }
            }
        }
        return AllOk;
    }
} // namespace ink::sema
