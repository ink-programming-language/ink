#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include <algorithm>
#include <array>
#include <string>

namespace ink::sema
{
    namespace
    {
        hir::TypeId stripRefForOverload(hir::TypeId Type, const hir::TypeTable& Types) noexcept
        {
            INK_RETURN_IF(!Type.valid(), Type);
            const hir::SemType& Info = Types.get(Type);
            return Info.Kind == hir::SemTypeKind::Reference ? Info.ElementType : Type;
        }

        bool hasErrorParamType(const SemFunctionDetail& Fn, hir::TypeId ErrorType) noexcept
        {
            const auto IsError = [ErrorType](const SemParamDetail& Param)
            {
                return !Param.Type.valid() || Param.Type == ErrorType;
            };
            return std::ranges::any_of(Fn.Signature.Params, IsError);
        }

        std::pair<core::SourceId, core::SourceRange> diagnosticSiteForEntry(const ScopeBindingEntry& Entry, const SemDeclHeader& Header) noexcept
        {
            INK_RETURN_IF(Entry.IsImported && Entry.ImportSource.valid(), {Entry.ImportSource, Entry.ImportSpan});
            return {Header.Origin.Source, Header.Origin.Span};
        }
        bool templateParamsConflict(const TemplateSkeleton& Left, const TemplateSkeleton& Right, const SemaSession& Session)
        {
            INK_RETURN_IF(Left.Params.size() != Right.Params.size(), false);
            for (std::size_t I = 0U; I < Left.Params.size(); ++I)
            {
                if (Left.Params[I].IsTypeParam != Right.Params[I].IsTypeParam || Left.Params[I].IsPack != Right.Params[I].IsPack)
                {
                    return false;
                }
            }
            const auto* LFn = frontend::ast::dynCast<frontend::ast::FuncDecl>(Left.AstDecl);
            const auto* RFn = frontend::ast::dynCast<frontend::ast::FuncDecl>(Right.AstDecl);
            INK_RETURN_IF(!LFn || !RFn, false);
            if (LFn->Receiver.has_value() != RFn->Receiver.has_value())
            {
                return false;
            }
            if (LFn->Receiver && RFn->Receiver)
            {
                const bool LMut = LFn->Receiver->Modifier == frontend::ast::RefModifierKind::Ref;
                const bool LConst = LFn->Receiver->Modifier == frontend::ast::RefModifierKind::ConstRef;
                const bool RMut = RFn->Receiver->Modifier == frontend::ast::RefModifierKind::Ref;
                const bool RConst = RFn->Receiver->Modifier == frontend::ast::RefModifierKind::ConstRef;
                INK_RETURN_IF((LMut && RConst) || (LConst && RMut), false);
            }
            INK_RETURN_IF(LFn->Params.Params.size() != RFn->Params.Params.size(), false);
            // Build alpha-renaming maps for template parameters.
            std::unordered_map<core::Name, std::size_t> LIndex;
            std::unordered_map<core::Name, std::size_t> RIndex;
            for (std::size_t I = 0U; I < Left.Params.size(); ++I)
            {
                LIndex[Left.Params[I].Name] = I;
                RIndex[Right.Params[I].Name] = I;
            }
            const auto SameTypeSyntax = [&](auto&& Self, const frontend::ast::TypeNode* A, const frontend::ast::TypeNode* B) -> bool
            {
                if (A == nullptr || B == nullptr)
                {
                    return A == B;
                }
                if (A->getKind() == frontend::ast::TypeKind::Reference)
                {
                    A = frontend::ast::cast<frontend::ast::ReferenceType>(A)->Inner;
                }
                if (B->getKind() == frontend::ast::TypeKind::Reference)
                {
                    B = frontend::ast::cast<frontend::ast::ReferenceType>(B)->Inner;
                }
                INK_RETURN_IF(A->getKind() != B->getKind(), false);
                switch (A->getKind())
                {
                case frontend::ast::TypeKind::Named:
                    {
                        const auto* NA = frontend::ast::cast<frontend::ast::NamedType>(A);
                        const auto* NB = frontend::ast::cast<frontend::ast::NamedType>(B);
                        INK_RETURN_IF(NA->Segments.size() != NB->Segments.size(), false);
                        if (NA->Segments.size() == 1U && NA->Segments[0].Suffixes.empty() && NB->Segments[0].Suffixes.empty() && NA->Segments[0].name() && NA->Segments[0].name()->isIdentifier() && NB->Segments[0].name() && NB->Segments[0].name()->isIdentifier())
                        {
                            const auto LA = LIndex.find(NA->Segments[0].name()->identifier());
                            const auto RB = RIndex.find(NB->Segments[0].name()->identifier());
                            if (LA != LIndex.end() || RB != RIndex.end())
                            {
                                return LA != LIndex.end() && RB != RIndex.end() && LA->second == RB->second;
                            }
                            return NA->Segments[0].name()->identifier() == NB->Segments[0].name()->identifier();
                        }
                        for (std::size_t S = 0U; S < NA->Segments.size(); ++S)
                        {
                            if (!NA->Segments[S].name() || !NB->Segments[S].name() || !NA->Segments[S].name()->isIdentifier() || !NB->Segments[S].name()->isIdentifier() || NA->Segments[S].name()->identifier() != NB->Segments[S].name()->identifier() || NA->Segments[S].Suffixes.size() != NB->Segments[S].Suffixes.size())
                            {
                                return false;
                            }
                        }
                        return true;
                    }
                case frontend::ast::TypeKind::Pointer:
                    {
                        const auto* PA = frontend::ast::cast<frontend::ast::PointerType>(A);
                        const auto* PB = frontend::ast::cast<frontend::ast::PointerType>(B);
                        return PA->IsConst == PB->IsConst && Self(Self, PA->Inner, PB->Inner);
                    }
                default:
                    return true;
                }
            };
            for (std::size_t P = 0U; P < LFn->Params.Params.size(); ++P)
            {
                const auto* LA = LFn->Params.Params[P].normal();
                const auto* RB = RFn->Params.Params[P].normal();
                INK_RETURN_IF(!LA || !RB, false);
                INK_RETURN_IF(LA->IsPack != RB->IsPack, false);
                const bool BothLabeled = !LA->Name.isDiscard() && LA->Name.isIdentifier() && !LA->IsPack && !RB->Name.isDiscard() && RB->Name.isIdentifier() && !RB->IsPack;
                INK_RETURN_IF(BothLabeled && LA->Name.identifier() != RB->Name.identifier(), false);
                INK_RETURN_IF(!SameTypeSyntax(SameTypeSyntax, LA->Type, RB->Type), false);
            }
            static_cast<void>(Session);
            // Two conflicting unconstrained templates cannot coexist; if either declares a where clause, defer disambiguation to instantiation/overload resolution.
            return Left.WhereAst == nullptr && Right.WhereAst == nullptr;
        }
    } // namespace

    bool OverloadCoexistenceChecker::parametersConflict(const SemSignatureDetail& Left, const SemSignatureDetail& Right, const hir::TypeTable& Types)
    {
        INK_RETURN_IF((Left.ReceiverIsMutRef && Right.ReceiverIsConstRef) || (Left.ReceiverIsConstRef && Right.ReceiverIsMutRef), false);
        std::span<const SemParamDetail> L = Left.Params;
        std::span<const SemParamDetail> R = Right.Params;
        if (Left.HasReceiver != Right.HasReceiver)
        {
            auto& StaticParams = Left.HasReceiver ? R : L;
            const auto& Method = Left.HasReceiver ? Left : Right;
            INK_RETURN_IF(StaticParams.empty() || stripRefForOverload(StaticParams.front().Type, Types) != stripRefForOverload(Method.CanonicalSig.ReceiverType, Types), false);
            StaticParams = StaticParams.subspan(1U);
        }
        return std::ranges::equal(L, R, [&Types](const SemParamDetail& A, const SemParamDetail& B)
                                  {
                                      const bool BothLabeled = !A.IsAnonymous && !A.IsPack && !B.IsAnonymous && !B.IsPack;
                                      return (!BothLabeled || A.Name == B.Name) && stripRefForOverload(A.Type, Types) == stripRefForOverload(B.Type, Types);
                                  });
    }

    OverloadCoexistenceChecker::OverloadCoexistenceChecker(SemaSession& Session)
        : Session(Session)
    {
    }

    bool OverloadCoexistenceChecker::checkModuleOverloads(ModuleId Module)
    {
        const SourceModuleProvider* SrcMod = Session.getSourceModule(Module);
        INK_RETURN_IF(SrcMod == nullptr || !SrcMod->rootScope().valid(), true);

        return checkScopeOverloads(SrcMod->rootScope());
    }

    bool OverloadCoexistenceChecker::checkScopeOverloads(ScopeId Scope)
    {
        bool AllOk = true;
        const hir::TypeId ErrorType = Session.typeTable().builtinError();
        const LexicalScopeNode& Root = Session.nameResolver().scope(Scope);
        for (const auto& [Name, Entries] : Root.Symbols)
        {
            if (Entries.size() <= 1U)
            {
                continue;
            }
            const std::string NameStr(core::NamePool::instance().text(Name));
            for (std::size_t I = 0; I < Entries.size(); ++I)
            {
                const SemDeclHeader* LeftHdr = Session.findLoadedDeclHeader(Entries[I].Def);
                if (LeftHdr == nullptr)
                {
                    continue;
                }
                const SemFunctionDetail* LeftFn = LeftHdr->IsTemplate ? nullptr : Session.findFunctionDetail(Entries[I].Def);
                const TemplateSkeleton* LeftSkel = LeftHdr->IsTemplate ? Session.findTemplateSkeleton(Entries[I].Def) : nullptr;
                if (LeftHdr->IsTemplate ? LeftSkel == nullptr : (LeftFn == nullptr || hasErrorParamType(*LeftFn, ErrorType)))
                {
                    continue;
                }

                for (std::size_t J = I + 1U; J < Entries.size(); ++J)
                {
                    if (Entries[I].Def == Entries[J].Def)
                    {
                        continue;
                    }
                    if ((Root.Kind == ScopeKind::ModuleRoot || Root.Kind == ScopeKind::InstanceAuxiliary) && !Session.hygieneTable().sameExpansionContext(Entries[I].Hygiene, Entries[J].Hygiene))
                    {
                        continue;
                    }
                    const SemDeclHeader* RightHdr = Session.findLoadedDeclHeader(Entries[J].Def);
                    if (RightHdr == nullptr)
                    {
                        continue;
                    }
                    const bool LeftTpl = LeftHdr->IsTemplate;
                    const bool RightTpl = RightHdr->IsTemplate;
                    if (LeftTpl != RightTpl)
                    {
                        continue;
                    }
                    bool Conflict = false;
                    if (LeftTpl)
                    {
                        const TemplateSkeleton* RightSkel = Session.findTemplateSkeleton(Entries[J].Def);
                        if (RightSkel == nullptr)
                        {
                            continue;
                        }
                        Conflict = templateParamsConflict(*LeftSkel, *RightSkel, Session);
                    }
                    else
                    {
                        const SemFunctionDetail* RightFn = Session.findFunctionDetail(Entries[J].Def);
                        if (RightFn == nullptr || hasErrorParamType(*RightFn, ErrorType))
                        {
                            continue;
                        }
                        Conflict = LeftHdr->isInitHook() || RightHdr->isInitHook() || parametersConflict(LeftFn->Signature, RightFn->Signature, Session.typeTable());
                    }
                    if (Conflict)
                    {
                        const auto [LeftSrc, LeftSpan] = diagnosticSiteForEntry(Entries[I], *LeftHdr);
                        const auto [RightSrc, RightSpan] = diagnosticSiteForEntry(Entries[J], *RightHdr);
                        const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, LeftSrc, LeftSpan, {}}};
                        Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(RightSrc, RightSpan, Notes, NameStr);
                        AllOk = false;
                    }
                }
            }
        }
        return AllOk;
    }
} // namespace ink::sema
