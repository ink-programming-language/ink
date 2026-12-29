#ifndef INK_SEMA_CHECK_ITERATION_METHODS_H
#define INK_SEMA_CHECK_ITERATION_METHODS_H

#include "ink/core/name/name_pool.h"
#include "ink/sema/session/sema_session.h"

namespace ink::sema
{
    // Only methods of the bound optional declaration with signatures for this
    // concrete receiver can implement the iteration protocol. An imported
    // declaration need not have a source container in this compilation.
    struct IterationMethods
    {
            hir::ResolvedMethodRef Empty;
            hir::ResolvedMethodRef Value;
            hir::ResolvedMethodRef HasValue;
            hir::ResolvedMethodRef Take;
            hir::ResolvedMethodRef Borrow;
    };

    inline IterationMethods findIterationMethods(SemaSession& Session, hir::TypeId Optional, core::SourceId Source, core::SourceRange Span)
    {
        auto& Types = Session.typeTable();
        const auto& Type = Types.get(Optional);
        const auto* Key = Type.InstanceKey;
        if (!Key || Key->TemplateDef != Type.NominalDef || Session.wellKnownItems().identify(Type.NominalDef) != WellKnownItemKind::OptionalType || Key->CanonicalArgs.size() != 1U || !Key->CanonicalArgs.front().isType())
        {
            return {};
        }
        const auto Item = Key->CanonicalArgs.front().typeArg();
        const auto Mut = Types.internReference(Optional, hir::Qualifier::Mut);
        const auto Const = Types.internReference(Optional, hir::Qualifier::Const);
        IterationMethods Methods;
        std::vector<hir::DefId> CandidateDefs;
        if (const auto* Cont = Session.findExpandedContainer(Type.NominalDef, Key))
        {
            CandidateDefs.assign(Cont->OrderedDecls.begin(), Cont->OrderedDecls.end());
        }
        else
        {
            for (const auto& Header : Session.declHeadersInModule(ModuleId{Type.NominalDef.ModuleIndex}))
            {
                if (Header.OwnerDef == Type.NominalDef)
                {
                    CandidateDefs.push_back(Header.Def);
                }
            }
        }
        for (const hir::DefId MemberDef : CandidateDefs)
        {
            const auto* HeaderPtr = Session.findLoadedDeclHeader(MemberDef);
            if (!HeaderPtr)
            {
                continue;
            }
            const auto& Header = *HeaderPtr;
            if (Header.OwnerDef != Type.NominalDef || Header.IsStatic || Header.IsAsync || Header.IsGenerator || Header.IsComptime || Header.Visibility != frontend::ast::VisibilityKind::Public || (Header.Kind != SemDeclKind::Method && Header.Kind != SemDeclKind::Constructor))
            {
                continue;
            }
            const auto Name = core::NamePool::instance().text(Header.Name);
            if (Header.Kind != SemDeclKind::Constructor && Name != "hasValue" && Name != "take" && Name != "value")
            {
                continue;
            }
            const auto* Detail = Session.readFunctionSignature(Header.Def, Source, Span, Key);
            if (!Detail || !Detail->Signature.HasReceiver || Detail->IsComptimeOnly || Detail->IsAbstract || Detail->IsNoReturn)
            {
                continue;
            }
            const auto& Sig = Detail->Signature.CanonicalSig;
            if (Sig.Abi != hir::AbiKind::Ink || Sig.IsCVariadic || Sig.Params.size() != Detail->Signature.Params.size() || Detail->Signature.ReceiverIsMutRef != (Sig.ReceiverType == Mut) || Detail->Signature.ReceiverIsConstRef != (Sig.ReceiverType == Const))
            {
                continue;
            }
            const hir::ResolvedMethodRef Method{Header.Def, Key};
            // An imported table with two definitions of the same required
            // operation is invalid, regardless of declaration order.
            hir::ResolvedMethodRef* Selected = nullptr;
            if (Header.Kind == SemDeclKind::Constructor && Sig.ReceiverType == Mut && Sig.ReturnType == Types.builtinVoid())
            {
                if (Sig.Params.empty())
                {
                    Selected = &Methods.Empty;
                }
                else if (Sig.Params.size() == 1U && Sig.Params.front().Type == Item)
                {
                    const auto& Param = Detail->Signature.Params.front();
                    if (Param.Type == Item && !Param.IsPack && !Param.IsForward && !Param.DefaultAst)
                    {
                        Selected = &Methods.Value;
                    }
                }
            }
            else if (Header.Kind == SemDeclKind::Method && Name == "hasValue" && Sig.ReceiverType == Const && Sig.ReturnType == Types.builtinBool() && Sig.Params.empty())
            {
                Selected = &Methods.HasValue;
            }
            else if (Header.Kind == SemDeclKind::Method && Name == "take" && Sig.ReceiverType == Mut && Sig.ReturnType == Item && Sig.Params.empty())
            {
                Selected = &Methods.Take;
            }
            else if (Header.Kind == SemDeclKind::Method && Name == "value" && Sig.ReceiverType == Const && Sig.ReturnType == Types.internReference(Item, hir::Qualifier::Const) && Sig.Params.empty())
            {
                Selected = &Methods.Borrow;
            }
            if (Selected)
            {
                if (Selected->valid())
                {
                    return {};
                }
                *Selected = Method;
            }
        }
        return Methods;
    }
} // namespace ink::sema

#endif
