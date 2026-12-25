#include "ink/sema/types/type_resolver.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include <array>
#include <string>

namespace ink::sema
{
    namespace
    {
        hir::TypeId stripRefForOverload(hir::TypeId Type, const hir::TypeTable& Types) noexcept
        {
            if (!Type.valid())
            {
                return Type;
            }
            const hir::SemType& Info = Types.get(Type);
            if (Info.Kind == hir::SemTypeKind::Reference)
            {
                return Info.ElementType;
            }
            return Type;
        }

        bool hasErrorParamType(const SemFunctionDetail& Fn, hir::TypeId ErrorType) noexcept
        {
            for (const SemParamDetail& Param : Fn.Signature.Params)
            {
                if (!Param.Type.valid() || Param.Type == ErrorType)
                {
                    return true;
                }
            }
            return false;
        }

        std::pair<core::SourceId, core::SourceRange> diagnosticSiteForEntry(const ScopeBindingEntry& Entry, const SemDeclHeader& Header) noexcept
        {
            if (Entry.IsImported && Entry.ImportSource.valid())
            {
                return {Entry.ImportSource, Entry.ImportSpan};
            }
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
        if (SrcMod == nullptr || !SrcMod->rootScope().valid())
        {
            return true;
        }

        bool AllOk = true;
        const hir::TypeId ErrorType = Session.typeTable().builtinError();
        const LexicalScopeNode& Root = Session.nameResolver().scope(SrcMod->rootScope());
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
                if (LeftHdr == nullptr || LeftHdr->Kind != SemDeclKind::Function)
                {
                    continue;
                }
                const SemFunctionDetail* LeftFn = Session.findFunctionDetail(Entries[I].Def);
                if (LeftFn == nullptr || hasErrorParamType(*LeftFn, ErrorType))
                {
                    continue;
                }
                const bool LeftIsInit = LeftHdr->DecodedAttrs != nullptr && LeftHdr->DecodedAttrs->IsInitHook;

                for (std::size_t J = I + 1U; J < Entries.size(); ++J)
                {
                    if (Entries[I].Def == Entries[J].Def)
                    {
                        continue;
                    }
                    if (!Session.hygieneTable().sameExpansionContext(Entries[I].Hygiene, Entries[J].Hygiene))
                    {
                        continue;
                    }
                    const SemDeclHeader* RightHdr = Session.findLoadedDeclHeader(Entries[J].Def);
                    if (RightHdr == nullptr || RightHdr->Kind != SemDeclKind::Function)
                    {
                        continue;
                    }
                    const SemFunctionDetail* RightFn = Session.findFunctionDetail(Entries[J].Def);
                    if (RightFn == nullptr || hasErrorParamType(*RightFn, ErrorType))
                    {
                        continue;
                    }
                    const bool RightIsInit = RightHdr->DecodedAttrs != nullptr && RightHdr->DecodedAttrs->IsInitHook;

                    bool Conflict = false;
                    if (LeftIsInit || RightIsInit)
                    {
                        Conflict = true;
                    }
                    else if (LeftFn->Signature.Params.size() == RightFn->Signature.Params.size())
                    {
                        bool SameParams = true;
                        for (std::size_t P = 0; P < LeftFn->Signature.Params.size(); ++P)
                        {
                            const SemParamDetail& LP = LeftFn->Signature.Params[P];
                            const SemParamDetail& RP = RightFn->Signature.Params[P];
                            const hir::TypeId LTy = stripRefForOverload(LP.Type, Session.typeTable());
                            const hir::TypeId RTy = stripRefForOverload(RP.Type, Session.typeTable());
                            if (LTy != RTy)
                            {
                                SameParams = false;
                                break;
                            }
                            const bool LHasLabel = !LP.IsAnonymous && !LP.IsPack;
                            const bool RHasLabel = !RP.IsAnonymous && !RP.IsPack;
                            if (LHasLabel && RHasLabel && LP.Name != RP.Name)
                            {
                                SameParams = false;
                                break;
                            }
                        }
                        if (SameParams)
                        {
                            Conflict = true;
                        }
                    }

                    if (Conflict)
                    {
                        const auto [LeftSrc, LeftSpan] = diagnosticSiteForEntry(Entries[I], *LeftHdr);
                        const auto [RightSrc, RightSpan] = diagnosticSiteForEntry(Entries[J], *RightHdr);
                        const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, LeftSrc, LeftSpan, {}}};
                        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaDuplicateDeclaration>(RightSrc, RightSpan, Notes, NameStr));
                        AllOk = false;
                    }
                }
            }
        }
        return AllOk;
    }

    bool OverloadCoexistenceChecker::checkNominalOverloads(hir::TypeId NominalType)
    {
        static_cast<void>(NominalType);
        return true;
    }
} // namespace ink::sema
