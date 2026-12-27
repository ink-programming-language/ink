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

        bool parametersConflict(const SemSignatureDetail& Left, const SemSignatureDetail& Right, const hir::TypeTable& Types)
        {
            INK_RETURN_IF((Left.ReceiverIsMutRef && Right.ReceiverIsConstRef) || (Left.ReceiverIsConstRef && Right.ReceiverIsMutRef), false);
            const auto Match = [&Types](const SemParamDetail& L, const SemParamDetail& R)
            {
                // Only two explicit labels can distinguish otherwise identical parameters.
                const bool BothLabeled = !L.IsAnonymous && !L.IsPack && !R.IsAnonymous && !R.IsPack;
                return (!BothLabeled || L.Name == R.Name) && stripRefForOverload(L.Type, Types) == stripRefForOverload(R.Type, Types);
            };
            return std::ranges::equal(Left.Params, Right.Params, Match);
        }

        std::pair<core::SourceId, core::SourceRange> diagnosticSiteForEntry(const ScopeBindingEntry& Entry, const SemDeclHeader& Header) noexcept
        {
            INK_RETURN_IF(Entry.IsImported && Entry.ImportSource.valid(), {Entry.ImportSource, Entry.ImportSpan});
            return {Header.Origin.Source, Header.Origin.Span};
        }
    } // namespace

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
                const SemFunctionDetail* LeftFn = Session.findFunctionDetail(Entries[I].Def);
                if (LeftFn == nullptr || hasErrorParamType(*LeftFn, ErrorType))
                {
                    continue;
                }

                for (std::size_t J = I + 1U; J < Entries.size(); ++J)
                {
                    if (Entries[I].Def == Entries[J].Def)
                    {
                        continue;
                    }
                    if (Root.Kind == ScopeKind::ModuleRoot && !Session.hygieneTable().sameExpansionContext(Entries[I].Hygiene, Entries[J].Hygiene))
                    {
                        continue;
                    }
                    const SemDeclHeader* RightHdr = Session.findLoadedDeclHeader(Entries[J].Def);
                    if (RightHdr == nullptr)
                    {
                        continue;
                    }
                    const SemFunctionDetail* RightFn = Session.findFunctionDetail(Entries[J].Def);
                    if (RightFn == nullptr || hasErrorParamType(*RightFn, ErrorType))
                    {
                        continue;
                    }
                    if (LeftHdr->isInitHook() || RightHdr->isInitHook() || parametersConflict(LeftFn->Signature, RightFn->Signature, Session.typeTable()))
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
