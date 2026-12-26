#include "ink/sema/resolve/visibility_checker.h"

#include "ink/core/name/name_pool.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

namespace ink::sema
{
    VisibilityChecker::VisibilityChecker(SemaSession& Session)
        : Session(Session)
    {
    }

    bool VisibilityChecker::canAccess(hir::DefId TargetDecl, const VisibilityAccessContext& Access) const noexcept
    {
        if (Access.IgnoreForDeinit)
        {
            return true;
        }
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        if (Header == nullptr)
        {
            return false;
        }
        const ModuleId TargetModule{TargetDecl.ModuleIndex};
        if (Access.IsComptimeDefinitionSiteAccess && Access.DefinitionSiteOriginModule == TargetModule && Header->IsComptime)
        {
            return true;
        }
        if (Access.FromModule == TargetModule)
        {
            return true;
        }
        return Header->Visibility == frontend::ast::VisibilityKind::Public;
    }

    bool VisibilityChecker::checkAccessOrDiagnose(hir::DefId TargetDecl, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan) const
    {
        if (!Access.IgnoreForDeinit)
        {
            const auto HeaderRes = Session.unwrapModuleLoad(Session.getDeclHeader(TargetDecl));
            if (!HeaderRes)
            {
                return false;
            }
        }
        if (canAccess(TargetDecl, Access))
        {
            return true;
        }
        if (Session.firstModuleLoadFailure() != nullptr)
        {
            return false;
        }
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        const std::string SymName = Header != nullptr ? std::string(core::NamePool::instance().text(Header->Name)) : std::string("<unknown>");
        const ModuleInterface* Mod = Session.getModule(ModuleId{TargetDecl.ModuleIndex});
        const std::string ModName = Mod != nullptr ? std::string(Mod->canonicalPath()) : std::string("<module>");
        static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaPrivateAccessViolation>(UseSource, UseSpan, {}, SymName, ModName));
        return false;
    }

    bool VisibilityChecker::checkPublicSignatureConsistency(InstantiatedDeclKey Decl) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(Decl.Def);
        if (Header == nullptr || Header->Visibility != frontend::ast::VisibilityKind::Public)
        {
            return true;
        }
        auto CheckType = [&](auto&& Self, hir::TypeId Type, core::SourceId Source, core::SourceRange Span) -> bool
        {
            if (!Type.valid())
            {
                return true;
            }
            const hir::SemType& Entry = Session.typeTable().get(Type);
            switch (Entry.Kind)
            {
            case hir::SemTypeKind::Pointer:
            case hir::SemTypeKind::Reference:
            case hir::SemTypeKind::Slice:
            case hir::SemTypeKind::Array:
                return Self(Self, Entry.ElementType, Source, Span);
            case hir::SemTypeKind::Tuple:
                {
                    bool Ok = true;
                    for (hir::TypeId Elem : Entry.TupleElements)
                    {
                        Ok = Self(Self, Elem, Source, Span) && Ok;
                    }
                    return Ok;
                }
            case hir::SemTypeKind::Function:
                if (Entry.FuncSig != nullptr)
                {
                    bool Ok = Self(Self, Entry.FuncSig->ReturnType, Source, Span);
                    for (const hir::SemFuncParam& Param : Entry.FuncSig->Params)
                    {
                        Ok = Self(Self, Param.Type, Source, Span) && Ok;
                    }
                    return Ok;
                }
                return true;
            case hir::SemTypeKind::Nominal:
            case hir::SemTypeKind::NominalInstance:
                {
                    bool Ok = true;
                    if (const SemDeclHeader* TypeHeader = Session.findLoadedDeclHeader(Entry.NominalDef))
                    {
                        if (TypeHeader->Visibility != frontend::ast::VisibilityKind::Public && TypeHeader->Def.ModuleIndex == Header->Def.ModuleIndex)
                        {
                            const std::string DeclName(core::NamePool::instance().text(Header->Name));
                            const std::string TypeName(core::NamePool::instance().text(TypeHeader->Name));
                            const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, TypeHeader->Origin.Source, TypeHeader->Origin.Span, {}}};
                            static_cast<void>(Session.diagEmitter().emitError<core::DiagnosticKind::SemaPrivateTypeInPublicSignature>(Source, Span, Notes, DeclName, TypeName));
                            Ok = false;
                        }
                    }
                    if (Entry.Kind == hir::SemTypeKind::NominalInstance && Entry.InstanceKey != nullptr)
                    {
                        auto CheckArg = [&](auto&& ArgSelf, const hir::GenericArg& Arg) -> bool
                        {
                            if (Arg.kind() == hir::GenericArgKind::Type)
                            {
                                return Self(Self, Arg.typeArg(), Source, Span);
                            }
                            if (Arg.kind() == hir::GenericArgKind::Pack)
                            {
                                bool PackOk = true;
                                for (const hir::GenericArg& Elem : Arg.packElements())
                                {
                                    PackOk = ArgSelf(ArgSelf, Elem) && PackOk;
                                }
                                return PackOk;
                            }
                            return true;
                        };
                        for (const hir::MonomorphKey* Frame = Entry.InstanceKey; Frame != nullptr; Frame = Frame->ParentInstance)
                        {
                            for (const hir::GenericArg& Arg : Frame->CanonicalArgs)
                            {
                                Ok = CheckArg(CheckArg, Arg) && Ok;
                            }
                        }
                    }
                    return Ok;
                }
            default:
                return true;
            }
        };

        if (const SemFunctionDetail* Fn = Session.findFunctionDetail(Decl.Def, Decl.Instance))
        {
            bool Ok = CheckType(CheckType, Fn->Signature.CanonicalSig.ReturnType, Header->Origin.Source, Header->Origin.Span);
            for (const hir::SemFuncParam& Param : Fn->Signature.CanonicalSig.Params)
            {
                Ok = CheckType(CheckType, Param.Type, Header->Origin.Source, Header->Origin.Span) && Ok;
            }
            return Ok;
        }
        if (const SemVarDetail* Var = Session.findVarDetail(Decl.Def, Decl.Instance))
        {
            return CheckType(CheckType, Var->Type, Header->Origin.Source, Header->Origin.Span);
        }
        if (Header->Kind == SemDeclKind::TypeAlias)
        {
            const auto Alias = Session.unwrapModuleLoad(Session.getTypeAliasDetail(Decl.Def, Decl.Instance));
            if (!Alias)
            {
                return false;
            }
            if (*Alias != nullptr)
            {
                return CheckType(CheckType, (*Alias)->ResolvedTargetType, Header->Origin.Source, Header->Origin.Span);
            }
        }
        return true;
    }

} // namespace ink::sema
