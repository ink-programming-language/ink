#include "ink/sema/resolve/visibility_checker.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

namespace ink::sema
{
    namespace
    {
        // Returns the first non-public declaration along the declaration's owner chain,
        // or nullptr if the declaration is externally accessible from other modules.
        const SemDeclHeader* findPrivateBoundary(const SemaSession& Session, hir::DefId DeclDef) noexcept
        {
            hir::DefId Cursor = DeclDef;
            while (Cursor.valid())
            {
                const SemDeclHeader* Header = Session.findLoadedDeclHeader(Cursor);
                INK_RETURN_IF(Header == nullptr || Header->Kind == SemDeclKind::Module, nullptr);
                if (Header->Kind == SemDeclKind::Extend)
                {
                    const ValidatedExtend* Ext = Session.findValidatedExtend(Cursor);
                    INK_RETURN_IF(Ext == nullptr || !Ext->ConcreteTargetType.valid(), nullptr);
                    const auto& Target = Session.typeTable().get(Ext->ConcreteTargetType);
                    if (Target.NominalDef.valid())
                    {
                        return findPrivateBoundary(Session, Target.NominalDef);
                    }
                    return nullptr;
                }
                if (Header->Visibility != frontend::ast::VisibilityKind::Public)
                {
                    return Header;
                }
                if (!Header->OwnerDef.valid() || Header->OwnerDef == Cursor)
                {
                    break;
                }
                Cursor = Header->OwnerDef;
            }
            return nullptr;
        }
    } // namespace

    VisibilityChecker::VisibilityChecker(SemaSession& Session)
        : Session(Session)
    {
    }

    bool VisibilityChecker::canAccess(hir::DefId TargetDecl, const VisibilityAccessContext& Access) const noexcept
    {
        INK_RETURN_IF(Access.IgnoreForDeinit, true);
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        INK_RETURN_IF(Header == nullptr, false);
        const ModuleId TargetModule{TargetDecl.ModuleIndex};
        INK_RETURN_IF(Access.IsComptimeDefinitionSiteAccess && Access.DefinitionSiteOriginModule == TargetModule && Header->IsComptime, true);
        INK_RETURN_IF(Access.FromModule == TargetModule, true);
        return Header->Visibility == frontend::ast::VisibilityKind::Public;
    }

    bool VisibilityChecker::checkAccessOrDiagnose(hir::DefId TargetDecl, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan) const
    {
        if (!Access.IgnoreForDeinit)
        {
            const auto HeaderRes = Session.unwrapModuleLoad(Session.getDeclHeader(TargetDecl));
            INK_RETURN_IF(!HeaderRes, false);
        }
        INK_RETURN_IF(canAccess(TargetDecl, Access), true);
        INK_RETURN_IF(Session.firstModuleLoadFailure() != nullptr, false);
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(TargetDecl);
        const std::string SymName = Header != nullptr ? std::string(core::NamePool::instance().text(Header->Name)) : std::string("<unknown>");
        const ModuleInterface* Mod = Session.getModule(ModuleId{TargetDecl.ModuleIndex});
        const std::string ModName = Mod != nullptr ? std::string(Mod->canonicalPath()) : std::string("<module>");
        Session.diagEmitter().reportError<core::DiagnosticKind::SemaPrivateAccessViolation>(UseSource, UseSpan, SymName, ModName);
        return false;
    }

    bool VisibilityChecker::checkPublicSignatureConsistency(InstantiatedDeclKey Decl) const
    {
        const SemDeclHeader* Header = Session.findLoadedDeclHeader(Decl.Def);
        INK_RETURN_IF(Header == nullptr || findPrivateBoundary(Session, Decl.Def) != nullptr, true);
        auto CheckType = [&](auto&& Self, hir::TypeId Type, core::SourceId Source, core::SourceRange Span) -> bool
        {
            INK_RETURN_IF(!Type.valid(), true);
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
                    if (Entry.FuncSig->ReceiverType.valid())
                    {
                        Ok = Self(Self, Entry.FuncSig->ReceiverType, Source, Span) && Ok;
                    }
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
                    if (const SemDeclHeader* PrivateDecl = findPrivateBoundary(Session, Entry.NominalDef))
                    {
                        if (PrivateDecl->Def.ModuleIndex == Header->Def.ModuleIndex)
                        {
                            const SemDeclHeader* TypeHeader = Session.findLoadedDeclHeader(Entry.NominalDef);
                            const std::string DeclName(core::NamePool::instance().text(Header->Name));
                            const std::string TypeName(core::NamePool::instance().text(TypeHeader != nullptr ? TypeHeader->Name : PrivateDecl->Name));
                            const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, PrivateDecl->Origin.Source, PrivateDecl->Origin.Span, {}}};
                            Session.diagEmitter().emitError<core::DiagnosticKind::SemaPrivateTypeInPublicSignature>(Source, Span, Notes, DeclName, TypeName);
                            Ok = false;
                        }
                    }
                    if (Entry.Kind == hir::SemTypeKind::NominalInstance && Entry.InstanceKey != nullptr)
                    {
                        auto CheckArg = [&](auto&& ArgSelf, const hir::GenericArg& Arg) -> bool
                        {
                            INK_RETURN_IF(Arg.kind() == hir::GenericArgKind::Type, Self(Self, Arg.typeArg(), Source, Span));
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
            INK_RETURN_IF(!Alias, false);
            INK_RETURN_IF(*Alias != nullptr, CheckType(CheckType, (*Alias)->ResolvedTargetType, Header->Origin.Source, Header->Origin.Span));
        }
        if (Header->Kind == SemDeclKind::Struct || Header->Kind == SemDeclKind::Class || Header->Kind == SemDeclKind::Union || Header->Kind == SemDeclKind::Enum || Header->Kind == SemDeclKind::Interface)
        {
            if (const auto NominalType = Session.typeTable().findNominal(Decl.Def, Decl.Instance))
            {
                if (const auto* Info = Session.layoutTable().findNominalInfo(*NominalType))
                {
                    bool Ok = true;
                    if (Info->DirectBaseType.valid())
                    {
                        Ok = CheckType(CheckType, Info->DirectBaseType, Header->Origin.Source, Header->Origin.Span) && Ok;
                    }
                    for (const hir::TypeId ParentIface : Info->DirectParentInterfaces)
                    {
                        Ok = CheckType(CheckType, ParentIface, Header->Origin.Source, Header->Origin.Span) && Ok;
                    }
                    if (Info->EnumTagType.valid())
                    {
                        Ok = CheckType(CheckType, Info->EnumTagType, Header->Origin.Source, Header->Origin.Span) && Ok;
                    }
                    return Ok;
                }
            }
        }
        return true;
    }

} // namespace ink::sema
