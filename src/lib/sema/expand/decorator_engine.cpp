#include "ink/sema/expand/decorator_engine.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/expand/quote_splice_engine.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace ink::sema
{
    namespace
    {
        struct ScopedActiveStageView
        {
                SemaSession& Session;
                hir::DefId TargetDecl;
                const hir::MonomorphKey* InstanceKey = nullptr;

                ScopedActiveStageView(SemaSession& Session, hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, StageViewId ViewId)
                    : Session(Session),
                      TargetDecl(TargetDecl),
                      InstanceKey(InstanceKey)
                {
                    Session.pushActiveStageView(TargetDecl, InstanceKey, ViewId);
                }

                ~ScopedActiveStageView()
                {
                    Session.popActiveStageView(TargetDecl, InstanceKey);
                }
        };

        std::uint64_t targetBitForDeclHeader(const SemDeclHeader& Hdr, DeclContainerKind OwnerKind) noexcept
        {
            const bool IsLocal = OwnerKind == DeclContainerKind::LocalBlock;
            const bool IsIface = OwnerKind == DeclContainerKind::InterfaceBody;
            const bool IsMember = OwnerKind == DeclContainerKind::StructBody || OwnerKind == DeclContainerKind::ClassBody || OwnerKind == DeclContainerKind::UnionBody || OwnerKind == DeclContainerKind::EnumBody || OwnerKind == DeclContainerKind::ExtendBody;
            switch (Hdr.Kind)
            {
            case SemDeclKind::Struct:
                return IsLocal ? MetaTargetBit::LocalType : (IsMember ? MetaTargetBit::MemberType : MetaTargetBit::Struct);
            case SemDeclKind::Class:
                return IsLocal ? MetaTargetBit::LocalType : (IsMember ? MetaTargetBit::MemberType : MetaTargetBit::Class);
            case SemDeclKind::Union:
                return IsLocal ? MetaTargetBit::LocalType : (IsMember ? MetaTargetBit::MemberType : MetaTargetBit::Union);
            case SemDeclKind::Enum:
                return IsLocal ? MetaTargetBit::LocalType : (IsMember ? MetaTargetBit::MemberType : MetaTargetBit::Enum);
            case SemDeclKind::Interface:
                return IsLocal ? MetaTargetBit::LocalType : (IsMember ? MetaTargetBit::MemberType : MetaTargetBit::Interface);
            case SemDeclKind::TypeAlias:
                return IsLocal ? MetaTargetBit::LocalTypeAlias : (IsMember ? MetaTargetBit::MemberTypeAlias : MetaTargetBit::TypeAlias);
            case SemDeclKind::Extend:
                return MetaTargetBit::Extend;
            case SemDeclKind::Attribute:
                return MetaTargetBit::Attribute;
            case SemDeclKind::Decorator:
                return MetaTargetBit::Decorator;
            case SemDeclKind::GlobalVar:
                return MetaTargetBit::TopLevelVar;
            case SemDeclKind::LocalVar:
                return MetaTargetBit::LocalVar;
            case SemDeclKind::Function:
                return IsLocal ? MetaTargetBit::LocalFunc : MetaTargetBit::TopLevelFunc;
            case SemDeclKind::Field:
            case SemDeclKind::StaticField:
                return MetaTargetBit::Field;
            case SemDeclKind::Method:
            case SemDeclKind::Constructor:
            case SemDeclKind::InitHookMethod:
            case SemDeclKind::DeinitMethod:
            case SemDeclKind::ExplicitInterfaceImplMethod:
                return IsIface ? MetaTargetBit::InterfaceFunc : MetaTargetBit::MemberFunc;
            case SemDeclKind::EnumVariant:
                return MetaTargetBit::EnumCase;
            default:
                return 0U;
            }
        }

        AttributeScope scopeKindForContainer(DeclContainerKind Kind) noexcept
        {
            switch (Kind)
            {
            case DeclContainerKind::ModuleTopLevel:
                return AttributeScope::TopLevel;
            case DeclContainerKind::LocalBlock:
                return AttributeScope::Local;
            default:
                return AttributeScope::Member;
            }
        }

        std::string_view roleName(DecoratorRoleKind Role) noexcept
        {
            switch (Role)
            {
            case DecoratorRoleKind::StaticValidate:
                return "StaticValidate";
            case DecoratorRoleKind::Member:
                return "Member";
            case DecoratorRoleKind::Augment:
                return "Augment";
            case DecoratorRoleKind::TopLevel:
                return "TopLevel";
            case DecoratorRoleKind::Wrap:
                return "Wrap";
            }
            return "StaticValidate";
        }

        bool isLifecycleForbiddenForWrap(core::Name Name) noexcept
        {
            const std::string_view Text = core::NamePool::instance().text(Name);
            return Text == "__construct__" || Text == "__init__" || Text == "__deinit__";
        }

        bool isOuterOnlyBuiltinAttrName(std::string_view Name) noexcept
        {
            return Name == "test" || Name == "init" || Name == "linkExport" || Name == "linkImport" || Name == "virtual" || Name == "override" || Name == "final" || Name == "deprecated";
        }

        std::optional<hir::DefId> resolveDecoratorMetaPath(SemaSession& Session, const frontend::ast::MetaPath& Path, ScopeId Scope, core::SourceId Source)
        {
            INK_RETURN_IF(Path.Segments.empty(), std::nullopt);
            const std::uint32_t UseOrder = Session.nameResolver().scope(Scope).CurrentOrder;
            if (Path.Segments.size() == 1U)
            {
                const core::Name Name = Path.Segments.front().isIdentifier() ? Path.Segments.front().identifier() : core::NAME_None;
                const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Scope, Name, {}, UseOrder));
                INK_RETURN_IF(!Lookup, std::nullopt);
                if (Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
                {
                    Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, Scope, Name, {}, Source, Path.Span);
                    return std::nullopt;
                }
                if (Lookup->Kind != LookupOutcomeKind::Decls || Lookup->Decls.empty())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Path.Span, core::NamePool::instance().text(Name));
                    return std::nullopt;
                }
                const hir::DefId Def = Lookup->Decls.front();
                const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Def);
                if (Hdr == nullptr || Hdr->Kind != SemDeclKind::Decorator)
                {
                    if (Hdr != nullptr && Hdr->Kind == SemDeclKind::TypeAlias)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaPathNotCanonical>(Source, Path.Span, core::NamePool::instance().text(Name));
                    }
                    else
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Path.Span, core::NamePool::instance().text(Name));
                    }
                    return std::nullopt;
                }
                return Def;
            }
            std::vector<core::Name> Segs;
            Segs.reserve(Path.Segments.size());
            for (const auto& S : Path.Segments)
            {
                Segs.push_back(S.isIdentifier() ? S.identifier() : core::NAME_None);
            }
            const auto Qual = Session.unwrapModuleLoad(Session.nameResolver().resolveQualifiedPath(Scope, Segs, {}, UseOrder, Source, Path.Span));
            INK_RETURN_IF(!Qual, std::nullopt);
            if (Qual->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
            {
                const core::Name Blocked = Qual->FailedSegmentIndex < Segs.size() ? Segs[Qual->FailedSegmentIndex] : Segs.back();
                Session.queryEngine().recordExpansionWait(Qual->PendingProducers, Scope, Blocked, {}, Source, Path.Span, Qual->TargetModule);
                return std::nullopt;
            }
            if (Qual->Kind != LookupOutcomeKind::Decls || Qual->Decls.empty() || Qual->ConsumedSegments != Segs.size())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Path.Span, core::NamePool::instance().text(Segs.back()));
                return std::nullopt;
            }
            const hir::DefId Def = Qual->Decls.front();
            const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(Def);
            if (Hdr == nullptr || Hdr->Kind != SemDeclKind::Decorator)
            {
                if (Hdr != nullptr && Hdr->Kind == SemDeclKind::TypeAlias)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMetaPathNotCanonical>(Source, Path.Span, core::NamePool::instance().text(Segs.back()));
                }
                else
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Path.Span, core::NamePool::instance().text(Segs.back()));
                }
                return std::nullopt;
            }
            return Def;
        }

        void applyMetaTargetOrdinal(std::uint64_t Ord, DecoratorRoleKind Role, AttributeTargetMasks& Masks, bool& OutHadForbidden, bool& OutHadCompositeSide, bool& OutHadInterfaceSide) noexcept
        {
            using namespace MetaTargetBit;
            switch (Ord)
            {
            case 0U:
                Masks[0] |= Struct;
                Masks[1] |= MemberType;
                Masks[2] |= LocalType;
                OutHadCompositeSide = true;
                break;
            case 1U:
                Masks[0] |= Class;
                Masks[1] |= MemberType;
                Masks[2] |= LocalType;
                OutHadCompositeSide = true;
                break;
            case 2U:
                Masks[0] |= Union;
                Masks[1] |= MemberType;
                Masks[2] |= LocalType;
                OutHadCompositeSide = true;
                break;
            case 3U:
                Masks[0] |= Enum;
                Masks[1] |= MemberType;
                Masks[2] |= LocalType;
                OutHadCompositeSide = true;
                break;
            case 4U:
                Masks[0] |= Interface;
                Masks[1] |= MemberType;
                Masks[2] |= LocalType;
                OutHadInterfaceSide = true;
                break;
            case 5U:
                Masks[0] |= TypeAlias;
                Masks[1] |= MemberTypeAlias;
                Masks[2] |= LocalTypeAlias;
                break;
            case 6U:
                Masks[0] |= Extend;
                OutHadCompositeSide = true;
                break;
            case 7U:
                Masks[0] |= Attribute;
                break;
            case 8U:  // Decorator
            case 21U: // FuncType
                OutHadForbidden = true;
                break;
            case 9U:
                Masks[0] |= TopLevelVar;
                break;
            case 10U:
                Masks[0] |= TopLevelFunc;
                break;
            case 11U:
                Masks[1] |= Field;
                OutHadCompositeSide = true;
                break;
            case 12U:
                Masks[1] |= MemberFunc;
                OutHadCompositeSide = true;
                break;
            case 13U:
                Masks[1] |= InterfaceFunc;
                OutHadInterfaceSide = true;
                break;
            case 14U:
                Masks[2] |= LocalFunc;
                break;
            case 15U:
                Masks[1] |= EnumCase;
                OutHadCompositeSide = true;
                break;
            case 16U:
                Masks[1] |= MemberType;
                OutHadCompositeSide = true;
                break;
            case 17U:
                Masks[1] |= MemberTypeAlias;
                OutHadCompositeSide = true;
                break;
            case 18U:
                Masks[2] |= LocalType;
                OutHadCompositeSide = true;
                break;
            case 19U:
                Masks[2] |= LocalTypeAlias;
                break;
            case 20U:
                Masks[0] |= Import;
                break;
            case 22U:
                Masks[2] |= Lambda;
                break;
            case 23U: // FuncBody
                if (Role != DecoratorRoleKind::Wrap)
                {
                    OutHadForbidden = true;
                }
                else
                {
                    Masks[0] |= TopLevelFunc;
                    Masks[1] |= MemberFunc | InterfaceFunc;
                    Masks[2] |= LocalFunc;
                }
                break;
            case 24U: // TopLevelDecl
                Masks[0] |= TopLevelDecl;
                break;
            case 25U: // TypeMember
                Masks[1] |= TypeMember;
                OutHadCompositeSide = true;
                break;
            case 26U: // InterfaceMember
                Masks[1] |= InterfaceMember;
                OutHadInterfaceSide = true;
                break;
            case 27U: // AnyFunc
                Masks[0] |= TopLevelFunc;
                Masks[1] |= MemberFunc | InterfaceFunc;
                Masks[2] |= LocalFunc;
                break;
            case 28U: // LocalDecl
                Masks[2] |= LocalDecl;
                break;
            default:
                OutHadForbidden = true;
                break;
            }
        }

        bool exprReferencesTemplateParam(const frontend::ast::Expr* Expr, const std::unordered_map<core::Name, bool>& TParamNames)
        {
            INK_RETURN_IF(Expr == nullptr || TParamNames.empty(), false);
            switch (Expr->getKind())
            {
            case frontend::ast::ExprKind::Identifier:
                return TParamNames.contains(frontend::ast::cast<frontend::ast::IdentifierExpr>(Expr)->Name);
            case frontend::ast::ExprKind::Paren:
                return exprReferencesTemplateParam(frontend::ast::cast<frontend::ast::ParenExpr>(Expr)->Inner, TParamNames);
            case frontend::ast::ExprKind::Unary:
                return exprReferencesTemplateParam(frontend::ast::cast<frontend::ast::UnaryExpr>(Expr)->Operand, TParamNames);
            case frontend::ast::ExprKind::Binary:
                {
                    const auto* B = frontend::ast::cast<frontend::ast::BinaryExpr>(Expr);
                    return exprReferencesTemplateParam(B->Left, TParamNames) || exprReferencesTemplateParam(B->Right, TParamNames);
                }
            case frontend::ast::ExprKind::Call:
                {
                    const auto* C = frontend::ast::cast<frontend::ast::CallExpr>(Expr);
                    if (exprReferencesTemplateParam(C->Callee, TParamNames))
                    {
                        return true;
                    }
                    for (const auto& A : C->Args)
                    {
                        if (exprReferencesTemplateParam(A.Value, TParamNames))
                        {
                            return true;
                        }
                    }
                    return false;
                }
            case frontend::ast::ExprKind::MemberAccess:
                return exprReferencesTemplateParam(frontend::ast::cast<frontend::ast::MemberAccessExpr>(Expr)->Base, TParamNames);
            case frontend::ast::ExprKind::SubscriptOrGeneric:
                {
                    const auto* S = frontend::ast::cast<frontend::ast::SubscriptOrGenericExpr>(Expr);
                    if (exprReferencesTemplateParam(S->Target, TParamNames))
                    {
                        return true;
                    }
                    for (const auto& A : S->Args)
                    {
                        if (exprReferencesTemplateParam(A.Value, TParamNames))
                        {
                            return true;
                        }
                    }
                    return false;
                }
            case frontend::ast::ExprKind::ArrayLiteral:
                for (const auto& It : frontend::ast::cast<frontend::ast::ArrayLiteralExpr>(Expr)->Elements)
                {
                    if (exprReferencesTemplateParam(It.Value, TParamNames))
                    {
                        return true;
                    }
                }
                return false;
            case frontend::ast::ExprKind::Tuple:
                for (const auto& It : frontend::ast::cast<frontend::ast::TupleExpr>(Expr)->Elements)
                {
                    if (exprReferencesTemplateParam(It.Value, TParamNames))
                    {
                        return true;
                    }
                }
                return false;
            case frontend::ast::ExprKind::Quote:
                // Quote bodies are unevaluated code fragments; only immediate interpolations depend on outer scope.
                return false;
            default:
                return false;
            }
        }
    } // namespace

    DecoratorEngine::DecoratorEngine(SemaSession& Session) noexcept
        : Session(Session)
    {
    }

    void DecoratorEngine::setHooks(DecoratorEngineHooks NewHooks) noexcept
    {
        Hooks = std::move(NewHooks);
    }

    const DecoratorDef* DecoratorEngine::findDecoratorDef(hir::DefId DecoDeclDef) const noexcept
    {
        return Session.findDecoratorDef(DecoDeclDef);
    }

    std::expected<const DecoratorDef*, ModuleLoadError> DecoratorEngine::getDecoratorDef(hir::DefId DecoDeclDef)
    {
        return Session.getDecoratorDef(DecoDeclDef);
    }

    bool DecoratorEngine::registerDecoratorDecl(hir::DefId DecoDeclDef, const frontend::ast::DecoratorDecl& AstDecl, ScopeId Scope)
    {
        const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(DecoDeclDef);
        const core::SourceId Source = Hdr ? Hdr->Origin.Source : core::SourceId{};
        const core::SourceRange Span = AstDecl.getSourceRange();
        const std::string DecoName = Hdr && Hdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(Hdr->Name)) : std::string("<decorator>");

        const QueryKey Key = QueryKey::makeDecl(QueryKind::DecoratorDefRegister, DecoDeclDef);
        QueryGuard Guard(Session.queryEngine(), Key, Source, Span);
        if (Guard.enterResult() == QueryEnterResult::CacheHitCompleted)
        {
            return true;
        }
        if (Guard.enterResult() != QueryEnterResult::Entered)
        {
            return false;
        }

        const auto& Items = Session.wellKnownItems();
        auto& Types = Session.typeTable();
        const auto LookupWellKnownType = [&](WellKnownItemKind WK) -> hir::TypeId
        {
            if (const auto D = Items.tryGet(WK))
            {
                return Types.findNominal(*D).value_or(Types.internNominal(*D, hir::TypeFlags::None));
            }
            return hir::TypeId{};
        };

        const hir::TypeId MetaTargetTy = LookupWellKnownType(WellKnownItemKind::MetaTargetEnum);
        const hir::TypeId DeclScopeTy = LookupWellKnownType(WellKnownItemKind::DeclScopeEnum);
        const hir::TypeId DecoRoleTy = LookupWellKnownType(WellKnownItemKind::DecoratorRoleEnum);

        DecoratorDef Def;
        Def.DecoratorDefId = DecoDeclDef;
        Def.IsTemplate = AstDecl.modifiers().Template != nullptr;
        Def.AstDecl = &AstDecl;

        bool Ok = true;
        if (AstDecl.Body == nullptr)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Span, DecoName, "decorator", "decorator declaration must have a body");
            Ok = false;
        }

        // 1. Parse role first so target validation knows whether FuncBody / interface side is legal.
        bool SeenRole = false;
        bool SeenTarget = false;
        bool SeenScope = false;
        std::array<bool, 3> AllowedScopes = {true, true, true};
        std::vector<std::uint64_t> RawTargetOrdinals;

        for (const frontend::ast::MetaOption& Opt : AstDecl.Options)
        {
            const std::string_view KeyText = core::NamePool::instance().text(Opt.Key);
            if (KeyText == "role")
            {
                if (SeenRole)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Opt.KeySpan, DecoName, "role", "duplicate 'role' option");
                    Ok = false;
                    continue;
                }
                SeenRole = true;
                if (Opt.Value == nullptr || !DecoRoleTy.valid() || !Hooks.EvalConstant)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Opt.Span, DecoName, "role", "expected DecoratorRole value");
                    Ok = false;
                    continue;
                }
                const auto Val = Hooks.EvalConstant(Opt.Value, DecoRoleTy, Scope, Source);
                if (!Val)
                {
                    Ok = false;
                    continue;
                }
                const auto Ord = Session.constValPool().get(*Val).intValue().tryGetUInt64();
                if (!Ord || *Ord > 3U)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Opt.Span, DecoName, "role", "invalid DecoratorRole value");
                    Ok = false;
                    continue;
                }
                Def.Role = static_cast<DecoratorRoleKind>(*Ord + 1U);
            }
        }

        const auto EvalEnumListOption = [&](const frontend::ast::MetaOption& Opt, hir::TypeId EnumTy, std::string_view OptName, std::vector<std::uint64_t>& OutOrds) -> bool
        {
            if (Opt.Value == nullptr || !EnumTy.valid() || !Hooks.EvalConstant)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Opt.Span, DecoName, roleName(Def.Role), "invalid '" + std::string(OptName) + "' option");
                return false;
            }
            if (const auto* Arr = frontend::ast::dynCast<frontend::ast::ArrayLiteralExpr>(Opt.Value))
            {
                if (Arr->Elements.empty())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Opt.Span, DecoName, roleName(Def.Role), "'" + std::string(OptName) + "' list cannot be empty");
                    return false;
                }
                for (const auto& Elem : Arr->Elements)
                {
                    const auto V = Hooks.EvalConstant(Elem.Value, EnumTy, Scope, Source);
                    if (!V)
                    {
                        return false;
                    }
                    const auto O = Session.constValPool().get(*V).intValue().tryGetUInt64();
                    if (!O)
                    {
                        return false;
                    }
                    OutOrds.push_back(*O);
                }
                return true;
            }
            const auto V = Hooks.EvalConstant(Opt.Value, EnumTy, Scope, Source);
            if (!V)
            {
                return false;
            }
            const auto O = Session.constValPool().get(*V).intValue().tryGetUInt64();
            if (!O)
            {
                return false;
            }
            OutOrds.push_back(*O);
            return true;
        };

        for (const frontend::ast::MetaOption& Opt : AstDecl.Options)
        {
            const std::string_view KeyText = core::NamePool::instance().text(Opt.Key);
            if (KeyText == "role")
            {
                continue;
            }
            if (KeyText == "target")
            {
                if (SeenTarget)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Opt.KeySpan, DecoName, roleName(Def.Role), "duplicate 'target' option");
                    Ok = false;
                    continue;
                }
                SeenTarget = true;
                Ok &= EvalEnumListOption(Opt, MetaTargetTy, "target", RawTargetOrdinals);
            }
            else if (KeyText == "scope")
            {
                if (SeenScope)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Opt.KeySpan, DecoName, roleName(Def.Role), "duplicate 'scope' option");
                    Ok = false;
                    continue;
                }
                SeenScope = true;
                AllowedScopes = {false, false, false};
                std::vector<std::uint64_t> ScopeOrds;
                if (EvalEnumListOption(Opt, DeclScopeTy, "scope", ScopeOrds))
                {
                    for (const std::uint64_t O : ScopeOrds)
                    {
                        if (O < 3U)
                        {
                            AllowedScopes[static_cast<std::size_t>(O)] = true;
                        }
                        else
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Opt.Span, DecoName, roleName(Def.Role), "invalid DeclScope value");
                            Ok = false;
                        }
                    }
                }
                else
                {
                    Ok = false;
                }
            }
            else
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Opt.KeySpan, DecoName, roleName(Def.Role), "unknown decorator option '" + std::string(KeyText) + "'");
                Ok = false;
            }
        }

        if (!SeenTarget)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Span, DecoName, roleName(Def.Role), "decorator requires a 'target' option");
            Ok = false;
        }

        AttributeTargetMasks RawMasks{};
        bool HadForbidden = false;
        bool HadCompositeSide = false;
        bool HadInterfaceSide = false;
        for (const std::uint64_t Ord : RawTargetOrdinals)
        {
            applyMetaTargetOrdinal(Ord, Def.Role, RawMasks, HadForbidden, HadCompositeSide, HadInterfaceSide);
        }
        if (HadForbidden)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Span, DecoName, roleName(Def.Role), "forbidden MetaTarget for this decorator role");
            Ok = false;
        }
        if ((Def.Role == DecoratorRoleKind::Member || Def.Role == DecoratorRoleKind::Augment) && HadCompositeSide && HadInterfaceSide)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Span, DecoName, roleName(Def.Role), "cannot mix composite-type and interface targets");
            Ok = false;
        }
        Def.IsInterfaceSideMember = HadInterfaceSide && !HadCompositeSide;

        for (std::size_t S = 0U; S < 3U; ++S)
        {
            Def.TargetMaskByScope[S] = AllowedScopes[S] ? RawMasks[S] : 0U;
        }
        if (Def.Role == DecoratorRoleKind::TopLevel)
        {
            if (Def.TargetMaskByScope[2] != 0U && Def.TargetMaskByScope[0] == 0U && Def.TargetMaskByScope[1] == 0U)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Span, DecoName, roleName(Def.Role), "TopLevel decorator cannot target only local declarations");
                Ok = false;
            }
        }
        if (Ok && Def.TargetMaskByScope[0] == 0U && Def.TargetMaskByScope[1] == 0U && Def.TargetMaskByScope[2] == 0U)
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Span, DecoName, roleName(Def.Role), "target and scope have an empty intersection");
            Ok = false;
        }

        // 2. Resolve parameter list and return type (creating template skeleton if generic).
        ScopeId SigScope = Scope;
        if (Def.IsTemplate)
        {
            const auto LoadedSkel = Session.unwrapModuleLoad(Session.getTemplateSkeleton(DecoDeclDef));
            if (LoadedSkel && *LoadedSkel != nullptr)
            {
                SigScope = (*LoadedSkel)->TemplateParamScope;
            }
        }

        SemFunctionDetail FnDet;
        FnDet.HasBody = AstDecl.Body != nullptr;
        FnDet.IsComptimeOnly = true;
        FnDet.Signature.ReturnTypeSyntax = AstDecl.ReturnType;
        std::vector<hir::SemFuncParam> CanonicalParams;
        if (AstDecl.Params.HasCVariadic || AstDecl.Params.Params.empty())
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Span, DecoName, roleName(Def.Role), "decorator must have an explicit first target parameter and no C variadic");
            Ok = false;
        }
        else
        {
            for (std::size_t I = 0U; I < AstDecl.Params.Params.size(); ++I)
            {
                const auto& PItem = AstDecl.Params.Params[I];
                const auto* NP = PItem.normal();
                if (NP == nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, PItem.Span, DecoName, roleName(Def.Role), "decorator parameters cannot contain splices");
                    Ok = false;
                    continue;
                }
                if (I == 0U && (NP->IsPack || NP->IsForward || NP->DefaultValue != nullptr))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, PItem.Span, DecoName, roleName(Def.Role), "decorator first parameter cannot be a pack, forward, or have a default value");
                    Ok = false;
                }
                hir::TypeId PTy = Hooks.ResolveType ? Hooks.ResolveType(NP->Type, SigScope, true) : hir::TypeId{};
                if (!PTy.valid() || PTy == Types.builtinError())
                {
                    Ok = false;
                    PTy = Types.builtinError();
                }
                SemParamDetail PD;
                PD.Name = NP->Name.isIdentifier() ? NP->Name.identifier() : core::NAME_None;
                PD.IsAnonymous = NP->Name.isDiscard();
                PD.IsPack = NP->IsPack;
                PD.IsForward = NP->IsForward;
                PD.Type = PTy;
                PD.TypeSyntax = NP->Type;
                PD.DefaultAst = NP->DefaultValue;
                PD.DefinitionScope = SigScope;
                PD.Span = PItem.Span;
                FnDet.Signature.Params.push_back(PD);
                CanonicalParams.push_back(hir::SemFuncParam{PTy});
                if (I == 0U)
                {
                    Def.FirstParamType = PTy;
                }
            }
        }
        FnDet.Signature.CanonicalSig.Params = Session.hirArena().copySlice(std::span<const hir::SemFuncParam>(CanonicalParams));

        if (AstDecl.ReturnType != nullptr && Hooks.ResolveType)
        {
            Def.ReturnType = Hooks.ResolveType(AstDecl.ReturnType, SigScope, true);
        }
        else
        {
            Def.ReturnType = Types.builtinVoid();
        }
        if (!Def.ReturnType.valid() || Def.ReturnType == Types.builtinError())
        {
            Ok = false;
        }
        FnDet.Signature.CanonicalSig.ReturnType = Def.ReturnType.valid() ? Def.ReturnType : Types.builtinVoid();

        // 3. Validate first parameter type and return type against DecoratorRole.
        if (Ok)
        {
            const hir::TypeId DeclInfoTy = LookupWellKnownType(WellKnownItemKind::DeclInfoStruct);
            const hir::TypeId TypeDeclTy = LookupWellKnownType(WellKnownItemKind::TypeDeclInfoStruct);
            const hir::TypeId FuncDeclTy = LookupWellKnownType(WellKnownItemKind::FuncDeclInfoStruct);
            const hir::TypeId FieldDeclTy = LookupWellKnownType(WellKnownItemKind::FieldDeclInfoStruct);
            const hir::TypeId VarDeclTy = LookupWellKnownType(WellKnownItemKind::VarDeclInfoStruct);
            const hir::TypeId WrapInfoTy = LookupWellKnownType(WellKnownItemKind::WrapFuncInfoStruct);
            const hir::TypeId TypeInfoTy = LookupWellKnownType(WellKnownItemKind::TypeInfoStruct);
            const hir::TypeId FuncInfoTy = LookupWellKnownType(WellKnownItemKind::FuncInfoStruct);
            const hir::TypeId FieldInfoTy = LookupWellKnownType(WellKnownItemKind::FieldInfoStruct);
            const hir::TypeId TypeAugTy = LookupWellKnownType(WellKnownItemKind::TypeAugmentStruct);
            const hir::TypeId IfaceAugTy = LookupWellKnownType(WellKnownItemKind::InterfaceAugmentStruct);
            const hir::TypeId FuncWrapTy = LookupWellKnownType(WellKnownItemKind::FuncWrapStruct);

            const bool FirstOk = [&]() -> bool
            {
                if (Def.Role == DecoratorRoleKind::Wrap)
                {
                    return Def.FirstParamType == WrapInfoTy;
                }
                if (Def.FirstParamType == DeclInfoTy)
                {
                    return true;
                }
                if (Def.Role == DecoratorRoleKind::StaticValidate)
                {
                    return Def.FirstParamType == TypeInfoTy || Def.FirstParamType == FuncInfoTy || Def.FirstParamType == FieldInfoTy;
                }
                return Def.FirstParamType == TypeDeclTy || Def.FirstParamType == FuncDeclTy || Def.FirstParamType == FieldDeclTy || Def.FirstParamType == VarDeclTy;
            }();
            if (!FirstOk)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Span, DecoName, roleName(Def.Role), "first parameter type '" + formatTypeName(Session, Def.FirstParamType) + "' is not valid for this role");
                Ok = false;
            }

            const bool RetOk = [&]() -> bool
            {
                switch (Def.Role)
                {
                case DecoratorRoleKind::StaticValidate:
                    return Def.ReturnType == Types.builtinVoid();
                case DecoratorRoleKind::Member:
                    return Def.ReturnType == Types.builtinCodeFragment(Def.IsInterfaceSideMember ? frontend::ast::CodeSlotKind::InterfaceMember : frontend::ast::CodeSlotKind::TypeMember);
                case DecoratorRoleKind::Augment:
                    return Def.ReturnType == (Def.IsInterfaceSideMember ? IfaceAugTy : TypeAugTy);
                case DecoratorRoleKind::TopLevel:
                    return Def.ReturnType == Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Decl);
                case DecoratorRoleKind::Wrap:
                    return Def.ReturnType == Types.builtinCodeFragment(frontend::ast::CodeSlotKind::Stmt) || Def.ReturnType == FuncWrapTy;
                }
                return false;
            }();
            if (!RetOk)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorSignatureInvalid>(Source, Span, DecoName, roleName(Def.Role), "return type '" + formatTypeName(Session, Def.ReturnType) + "' does not match decorator role");
                Ok = false;
            }
        }

        if (!Ok)
        {
            static_cast<void>(Guard.finish(QueryOutcome::Failure));
            return false;
        }

        Session.storeFunctionDetail(DecoDeclDef, std::move(FnDet));
        Session.registerDecoratorDef(DecoDeclDef, std::move(Def));
        return Guard.finish(QueryOutcome::Success) == QueryStatus::Completed;
    }

    hir::DefId DecoratorEngine::createWrapOriginalImpl(hir::DefId WrapperDef, const frontend::ast::FuncDecl& CurrentAst, const frontend::ast::BlockStmt* CurrentBody, std::uint32_t LayerOrdinal)
    {
        const SemDeclHeader* WrapHdr = Session.findLoadedDeclHeader(WrapperDef);
        INK_CHECK(WrapHdr != nullptr);
        const ModuleId Mod{WrapperDef.ModuleIndex};

        // Strip outer-only attributes (linkExport, virtual, override, final, init, test, deprecated) and explicit interface qualifier.
        std::vector<frontend::ast::Attribute> KeptAttrs;
        for (const auto& A : CurrentAst.modifiers().Attributes)
        {
            std::vector<frontend::ast::AttrItem> KeptItems;
            for (const auto& Item : A.Items)
            {
                const std::string_view ShortName = !Item.Path.Segments.empty() && Item.Path.Segments.back().isIdentifier() ? core::NamePool::instance().text(Item.Path.Segments.back().identifier()) : std::string_view{};
                if (!isOuterOnlyBuiltinAttrName(ShortName))
                {
                    KeptItems.push_back(Item);
                }
            }
            if (!KeptItems.empty())
            {
                KeptAttrs.push_back(frontend::ast::Attribute{Session.syntheticAstContext().copySpan(KeptItems), A.Span});
            }
        }

        auto* ModCopy = Session.syntheticAstContext().make<frontend::ast::DeclModifiers>(CurrentAst.modifiers());
        ModCopy->Visibility = frontend::ast::VisibilityKind::Default;
        ModCopy->Attributes = Session.syntheticAstContext().copySpan(KeptAttrs);
        ModCopy->Decorators = {};

        const std::string BaseName = WrapHdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(WrapHdr->Name)) : std::string("fn");
        const core::Name OrigName = core::NamePool::instance().intern("__wrap_orig_" + BaseName + "_" + std::to_string(LayerOrdinal));
        const frontend::ast::FuncDecl* SynthAst = Session.syntheticAstContext().make<frontend::ast::FuncDecl>(CurrentAst.Slot, ModCopy, nullptr, frontend::ast::DeclName::makeIdentifier(OrigName, CurrentAst.Name.Span), CurrentAst.Receiver, CurrentAst.Params, CurrentAst.ReturnType, CurrentBody, CurrentAst.Introducer, CurrentAst.getSourceRange());

        SemDeclHeader OrigHdr;
        OrigHdr.OwnerDef = WrapHdr->OwnerDef;
        OrigHdr.LexicalScope = WrapHdr->LexicalScope;
        OrigHdr.InheritedAllowLintMask = WrapHdr->InheritedAllowLintMask;
        OrigHdr.Kind = WrapHdr->Kind == SemDeclKind::ExplicitInterfaceImplMethod ? SemDeclKind::Method : WrapHdr->Kind;
        OrigHdr.Name = OrigName;
        OrigHdr.Visibility = frontend::ast::VisibilityKind::Default;
        OrigHdr.IsStatic = WrapHdr->IsStatic;
        OrigHdr.IsComptime = WrapHdr->IsComptime;
        OrigHdr.IsAsync = WrapHdr->IsAsync;
        OrigHdr.IsGenerator = WrapHdr->IsGenerator;
        OrigHdr.IsTemplate = WrapHdr->IsTemplate;
        OrigHdr.IsSynthesized = true;
        OrigHdr.IsWrapOriginalImpl = true;
        OrigHdr.ExpandedOrder = WrapHdr->ExpandedOrder;
        OrigHdr.Hygiene = WrapHdr->Hygiene;
        OrigHdr.BodyHygiene = WrapHdr->BodyHygiene;
        OrigHdr.Origin = WrapHdr->Origin;
        OrigHdr.AstDecl = SynthAst;
        // Propagate non-outer-only applied attrs (e.g. #[noreturn]).
        std::vector<AppliedAttribute> KeptApplied;
        for (const AppliedAttribute& AA : WrapHdr->AppliedAttrs)
        {
            if (AA.BuiltinKind != BuiltinAttrKind::Test && AA.BuiltinKind != BuiltinAttrKind::Init && AA.BuiltinKind != BuiltinAttrKind::LinkExport && AA.BuiltinKind != BuiltinAttrKind::LinkImport && AA.BuiltinKind != BuiltinAttrKind::Virtual && AA.BuiltinKind != BuiltinAttrKind::Override && AA.BuiltinKind != BuiltinAttrKind::Final && AA.BuiltinKind != BuiltinAttrKind::Deprecated)
            {
                KeptApplied.push_back(AA);
            }
        }
        OrigHdr.AppliedAttrs = Session.hirArena().copySlice(std::span<const AppliedAttribute>(KeptApplied));
        if (WrapHdr->DecodedAttrs != nullptr)
        {
            DeclAttrSummary OrigSummary = *WrapHdr->DecodedAttrs;
            OrigSummary.IsVirtual = false;
            OrigSummary.IsOverride = false;
            OrigSummary.IsFinal = false;
            OrigSummary.IsLinkExport = false;
            OrigSummary.IsLinkImport = false;
            OrigSummary.IsInitHook = false;
            OrigSummary.IsUnitTest = false;
            OrigSummary.IsDeprecated = false;
            OrigSummary.DeprecatedMessage.clear();
            OrigSummary.ExplicitLinkSymbol.reset();
            OrigHdr.DecodedAttrs = Session.storeDeclAttrSummary(std::move(OrigSummary));
        }

        const hir::DefId OrigDef = Session.allocateDefId(Mod, std::move(OrigHdr));
        // If wrapper is generic, build an independent TemplateSkeleton for OrigDef on demand.
        if (WrapHdr->IsTemplate)
        {
            static_cast<void>(Session.getTemplateSkeleton(OrigDef));
        }
        return OrigDef;
    }

    StageViewRecord DecoratorEngine::captureStageView(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const ExpandedContainer* Container) const
    {
        StageViewRecord View;
        View.TargetDecl = TargetDecl;
        View.InstanceKey = InstanceKey;
        View.IsFrozen = true;
        if (Container != nullptr)
        {
            View.SnapshotBases = Container->ExpandedBases;
            for (const hir::DefId MDef : Container->OrderedDecls)
            {
                const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MDef);
                if (MHdr == nullptr || MHdr->IsWrapOriginalImpl)
                {
                    continue;
                }
                if (MHdr->Kind == SemDeclKind::Field || MHdr->Kind == SemDeclKind::StaticField)
                {
                    View.SnapshotFields.push_back(MDef);
                }
                else if (MHdr->Kind == SemDeclKind::EnumVariant)
                {
                    View.SnapshotVariants.push_back(MDef);
                }
                else if (MHdr->Kind == SemDeclKind::Method || MHdr->Kind == SemDeclKind::Constructor || MHdr->Kind == SemDeclKind::InitHookMethod || MHdr->Kind == SemDeclKind::DeinitMethod || MHdr->Kind == SemDeclKind::ExplicitInterfaceImplMethod)
                {
                    View.SnapshotMethods.push_back(MDef);
                }
            }
        }
        if (const SemDeclHeader* Hdr = Session.findLoadedDeclHeader(TargetDecl))
        {
            if (InstanceKey != nullptr)
            {
                if (const auto* IA = Session.findInstantiatedAttrs(TargetDecl, InstanceKey); IA != nullptr && !IA->AppliedAttrs.empty())
                {
                    View.SnapshotAttrs.assign(IA->AppliedAttrs.begin(), IA->AppliedAttrs.end());
                }
            }
            if (View.SnapshotAttrs.empty())
            {
                View.SnapshotAttrs.assign(Hdr->AppliedAttrs.begin(), Hdr->AppliedAttrs.end());
            }
        }
        return View;
    }

    bool DecoratorEngine::evalDecoratorCallArgs(const DecoratorDef& Def, const SemFunctionDetail& FnDetail, const frontend::ast::Decorator& Deco, ScopeId LookupScope, core::SourceId Source, bool TargetIsTemplateDef, const hir::MonomorphKey* ActiveHostInstance, std::vector<ComptimeValue>& OutExtraArgs)
    {
        const std::size_t ExtraParamCount = FnDetail.Signature.Params.size() > 1U ? FnDetail.Signature.Params.size() - 1U : 0U;
        OutExtraArgs.clear();
        OutExtraArgs.resize(ExtraParamCount);
        std::vector<bool> Bound(ExtraParamCount, false);

        std::unordered_map<core::Name, bool> TargetTParamNames;
        if (TargetIsTemplateDef && ActiveHostInstance == nullptr)
        {
            for (ScopeId Cur = LookupScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
            {
                const auto& Node = Session.nameResolver().scope(Cur);
                if (Node.Kind == ScopeKind::TemplateParams)
                {
                    for (const auto& [N, _] : Node.Symbols)
                    {
                        TargetTParamNames[N] = true;
                    }
                    for (const auto& [N, _] : Node.BoundTemplateArgs)
                    {
                        TargetTParamNames[N] = true;
                    }
                }
            }
        }

        const SemDeclHeader* DecoHdr = Session.findLoadedDeclHeader(Def.DecoratorDefId);
        const std::string DecoName = DecoHdr && DecoHdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(DecoHdr->Name)) : std::string("<decorator>");

        if (Deco.Args.has_value())
        {
            std::size_t NextPos = 0U;
            bool SeenNamed = false;
            for (const frontend::ast::Argument& Arg : *Deco.Args)
            {
                if (TargetIsTemplateDef && ActiveHostInstance == nullptr && exprReferencesTemplateParam(Arg.Value, TargetTParamNames))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateDefDecoratorDependentArg>(Source, Arg.Span, DecoName);
                    return false;
                }
                std::size_t TargetIdx = ExtraParamCount;
                if (Arg.Label.has_value() && Arg.Label->isIdentifier())
                {
                    SeenNamed = true;
                    const core::Name LabelName = Arg.Label->identifier();
                    for (std::size_t P = 0U; P < ExtraParamCount; ++P)
                    {
                        if (FnDetail.Signature.Params[P + 1U].Name == LabelName)
                        {
                            TargetIdx = P;
                            break;
                        }
                    }
                    if (TargetIdx >= ExtraParamCount)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, Arg.Span, DecoName, "unknown named decorator argument");
                        return false;
                    }
                }
                else
                {
                    if (SeenNamed || NextPos >= ExtraParamCount)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, Arg.Span, DecoName, "too many or misplaced positional decorator arguments");
                        return false;
                    }
                    TargetIdx = NextPos++;
                }
                if (Bound[TargetIdx])
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, Arg.Span, DecoName, "duplicate decorator argument");
                    return false;
                }
                const hir::TypeId ExpectedTy = FnDetail.Signature.Params[TargetIdx + 1U].Type;
                const auto ValId = Hooks.EvalConstant ? Hooks.EvalConstant(Arg.Value, ExpectedTy, LookupScope, Source) : std::nullopt;
                INK_RETURN_IF(!ValId, false);
                OutExtraArgs[TargetIdx] = Session.constValPool().get(*ValId);
                Bound[TargetIdx] = true;
            }
        }

        for (std::size_t P = 0U; P < ExtraParamCount; ++P)
        {
            if (Bound[P])
            {
                continue;
            }
            const SemParamDetail& Param = FnDetail.Signature.Params[P + 1U];
            if (Param.DefaultAst == nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaNoMatchingOverload>(Source, Deco.Span, DecoName, "missing required decorator argument");
                return false;
            }
            const core::SourceId DefSrc = DecoHdr ? DecoHdr->Origin.Source : Source;
            const auto ValId = Hooks.EvalConstant ? Hooks.EvalConstant(Param.DefaultAst, Param.Type, Param.DefinitionScope.valid() ? Param.DefinitionScope : LookupScope, DefSrc) : std::nullopt;
            INK_RETURN_IF(!ValId, false);
            OutExtraArgs[P] = Session.constValPool().get(*ValId);
            Bound[P] = true;
        }
        return true;
    }

    bool DecoratorEngine::applyExpansionDecorators(hir::DefId TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Decorator> Decorators, bool TargetIsTemplateDef, bool TargetIsInsideLocalType, DeclContainerKind OwnerContainerKind, const hir::MonomorphKey* ActiveHostInstance, ModuleId RequestorModule, ExpandedContainer& OwnerContainer, ExpandedContainer* SelfBodyContainer, DecoratorExpansionOutput& OutOutput)
    {
        INK_RETURN_IF(Decorators.empty(), true);
        SemDeclHeader* TargetHdr = Session.getMutableDeclHeader(TargetDecl);
        INK_RETURN_IF(TargetHdr == nullptr, false);

        const core::SourceId Source = TargetHdr->Origin.Source;
        const ModuleId OwnerMod{TargetDecl.ModuleIndex};
        const std::uint64_t TargetBit = targetBitForDeclHeader(*TargetHdr, OwnerContainerKind);
        const AttributeScope AttrScope = scopeKindForContainer(OwnerContainerKind);
        const std::size_t ScopeIdx = static_cast<std::size_t>(AttrScope);
        const bool IsTargetLocalOrNestedLocal = TargetIsInsideLocalType || AttrScope == AttributeScope::Local;
        const bool TargetIsInterface = TargetHdr->Kind == SemDeclKind::Interface;
        const bool TargetReceivingContainerIsInterface = SelfBodyContainer != nullptr ? (SelfBodyContainer->Kind == DeclContainerKind::InterfaceBody) : (OwnerContainerKind == DeclContainerKind::InterfaceBody);
        const std::string TargetDesc = TargetHdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(TargetHdr->Name)) : std::string("<decl>");

        std::vector<StaticValidationItem> DeferredValidations;
        bool AllOk = true;
        std::uint32_t WrapLayerCounter = 0U;

        // Apply decorators inner-to-outer (reverse AST array order).
        for (std::size_t Rev = Decorators.size(); Rev > 0U; --Rev)
        {
            const std::size_t Idx = Rev - 1U;
            const frontend::ast::Decorator& Deco = Decorators[Idx];
            const auto DecoDefId = resolveDecoratorMetaPath(Session, Deco.Path, LookupScope, Source);
            if (!DecoDefId)
            {
                if (Session.queryEngine().hasPendingExpansionWait())
                {
                    return false;
                }
                AllOk = false;
                continue;
            }
            const auto LoadedDef = Session.unwrapModuleLoad(getDecoratorDef(*DecoDefId));
            if (!LoadedDef || *LoadedDef == nullptr)
            {
                AllOk = false;
                continue;
            }
            const DecoratorDef& Def = **LoadedDef;
            const SemDeclHeader* DecoHdr = Session.findLoadedDeclHeader(Def.DecoratorDefId);
            const std::string DecoName = DecoHdr && DecoHdr->Name != core::NAME_None ? std::string(core::NamePool::instance().text(DecoHdr->Name)) : std::string("<decorator>");

            // Check target & scope mask match.
            const bool MaskMatch = (Def.TargetMaskByScope[ScopeIdx] & TargetBit) != 0U;
            if (!MaskMatch)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorTargetOrScopeMismatch>(Source, Deco.Span, DecoName, TargetDesc);
                AllOk = false;
                continue;
            }

            // Static validation decorators defer execution to Phase 4 in expansion order.
            if (Def.Role == DecoratorRoleKind::StaticValidate)
            {
                StaticValidationItem ValItem;
                ValItem.DecoratorAst = &Deco;
                ValItem.TargetDeclDef = TargetDecl;
                ValItem.DecoratorOrdinal = static_cast<std::uint32_t>(Idx);
                ValItem.LexicalScope = LookupScope;
                ValItem.Hygiene = TargetHdr->Hygiene;
                ValItem.InheritedAllowLintMask = Session.lintScopes().currentEffectiveMask();
                ValItem.ExpansionChain = TargetHdr->Origin.ExpansionChain;
                DeferredValidations.push_back(ValItem);
                continue;
            }

            // Opaque FFI types cannot receive Member / Augment decorators.
            if ((Def.Role == DecoratorRoleKind::Member || Def.Role == DecoratorRoleKind::Augment) && TargetHdr->IsOpaqueFfi)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorTargetOrScopeMismatch>(Source, Deco.Span, DecoName, "opaque FFI type '" + TargetDesc + "'");
                AllOk = false;
                continue;
            }
            // Member / Augment must match actual receiving container side (composite vs interface).
            if (Def.Role == DecoratorRoleKind::Member || Def.Role == DecoratorRoleKind::Augment)
            {
                const bool TargetIsInterfaceSide = SelfBodyContainer != nullptr ? TargetIsInterface : TargetReceivingContainerIsInterface;
                if (Def.IsInterfaceSideMember != TargetIsInterfaceSide)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorTargetOrScopeMismatch>(Source, Deco.Span, DecoName, TargetIsInterfaceSide ? "interface '" + TargetDesc + "'" : "composite type '" + TargetDesc + "'");
                    AllOk = false;
                    continue;
                }
            }
            // TopLevel role forbidden on local decls or members of local types.
            if (Def.Role == DecoratorRoleKind::TopLevel && IsTargetLocalOrNestedLocal)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorTopLevelBoundary>(Source, Deco.Span, DecoName, "TopLevel decorator cannot be applied to a local declaration or local-type member");
                AllOk = false;
                continue;
            }

            // Wrap target check: must be a function/method with a body, not __construct__/__init__/__deinit__.
            const frontend::ast::FuncDecl* WrapFnAst = nullptr;
            if (Def.Role == DecoratorRoleKind::Wrap)
            {
                WrapFnAst = TargetHdr->AstDecl ? frontend::ast::dynCast<frontend::ast::FuncDecl>(TargetHdr->AstDecl) : nullptr;
                const frontend::ast::BlockStmt* CurBody = TargetHdr->ReplacedWrapBody != nullptr ? TargetHdr->ReplacedWrapBody : (WrapFnAst ? WrapFnAst->Body : nullptr);
                if (WrapFnAst == nullptr || CurBody == nullptr || isLifecycleForbiddenForWrap(TargetHdr->Name))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaWrapDecoratorInvalidTarget>(Source, Deco.Span, DecoName, TargetDesc);
                    AllOk = false;
                    continue;
                }
            }

            // Resolve generic decorator instance if generic.
            const hir::MonomorphKey* DecoInstKey = nullptr;
            if (Def.IsTemplate)
            {
                if (TargetIsTemplateDef && ActiveHostInstance == nullptr && Deco.Path.GenericArgs.has_value())
                {
                    std::unordered_map<core::Name, bool> TargetTParamNames;
                    for (ScopeId Cur = LookupScope; Cur.valid(); Cur = Session.nameResolver().scope(Cur).Parent)
                    {
                        const auto& Node = Session.nameResolver().scope(Cur);
                        if (Node.Kind == ScopeKind::TemplateParams)
                        {
                            for (const auto& [N, _] : Node.Symbols)
                            {
                                TargetTParamNames[N] = true;
                            }
                        }
                    }
                    bool Dep = false;
                    for (const auto& GA : *Deco.Path.GenericArgs)
                    {
                        if (exprReferencesTemplateParam(GA.Value, TargetTParamNames))
                        {
                            Dep = true;
                            break;
                        }
                    }
                    if (Dep)
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateDefDecoratorDependentArg>(Source, Deco.Span, DecoName);
                        AllOk = false;
                        continue;
                    }
                }
                DecoInstKey = Hooks.DeduceGenericDecorator ? Hooks.DeduceGenericDecorator(Def.DecoratorDefId, Deco, LookupScope, Source) : nullptr;
                if (DecoInstKey == nullptr)
                {
                    AllOk = false;
                    continue;
                }
            }

            const SemFunctionDetail* DecoFnDetail = Session.findFunctionDetail(Def.DecoratorDefId, DecoInstKey);
            if (DecoFnDetail == nullptr)
            {
                DecoFnDetail = Session.findFunctionDetail(Def.DecoratorDefId, nullptr);
            }
            if (DecoFnDetail == nullptr)
            {
                AllOk = false;
                continue;
            }

            // Evaluate extra decorator arguments before invoking body.
            std::vector<ComptimeValue> ExtraArgs;
            if (!evalDecoratorCallArgs(Def, *DecoFnDetail, Deco, LookupScope, Source, TargetIsTemplateDef, ActiveHostInstance, ExtraArgs))
            {
                AllOk = false;
                continue;
            }

            const hir::HirFuncBody* DecoBody = Hooks.LowerDecoratorBody ? Hooks.LowerDecoratorBody(Def.DecoratorDefId, DecoInstKey, Source, Deco.Span) : nullptr;
            if (DecoBody == nullptr || !Hooks.InvokeDecoratorBody)
            {
                AllOk = false;
                continue;
            }

            // Capture immutable stage view right before this decorator runs.
            StageViewRecord View = captureStageView(TargetDecl, ActiveHostInstance, SelfBodyContainer != nullptr ? SelfBodyContainer : &OwnerContainer);
            const StageViewId ViewId = Session.registerStageView(View);
            const StageViewRecord* StoredView = Session.findStageView(ViewId);
            const ScopedActiveStageView ViewGuard(Session, TargetDecl, ActiveHostInstance, ViewId);

            // Build first argument according to Def.Role & Def.FirstParamType.
            ComptimeValue FirstArg;
            hir::DefId WrapOrigDef;
            if (Def.Role == DecoratorRoleKind::Wrap)
            {
                const frontend::ast::BlockStmt* CurBody = TargetHdr->ReplacedWrapBody != nullptr ? TargetHdr->ReplacedWrapBody : WrapFnAst->Body;
                WrapOrigDef = createWrapOriginalImpl(TargetDecl, *WrapFnAst, CurBody, ++WrapLayerCounter);
            }
            if (!Hooks.BuildExpansionFirstArg || !Hooks.BuildExpansionFirstArg(TargetDecl, ActiveHostInstance, ViewId, StoredView ? StoredView : &View, Def.Role, WrapOrigDef, WrapFnAst, Def.FirstParamType, Source, Deco.Span, FirstArg))
            {
                AllOk = false;
                continue;
            }

            std::vector<ComptimeValue> CallArgs;
            CallArgs.reserve(1U + ExtraArgs.size());
            CallArgs.push_back(std::move(FirstArg));
            for (ComptimeValue& A : ExtraArgs)
            {
                CallArgs.push_back(std::move(A));
            }

            ComptimeValue RetValStorage;
            if (!Hooks.InvokeDecoratorBody(DecoBody, CallArgs, Source, Deco.Span, &RetValStorage))
            {
                AllOk = false;
                continue;
            }
            const ComptimeValue* RetVal = &RetValStorage;

            QuoteSpliceEngine SpliceEngine(Session);
            const HygieneId SiteHyg = TargetHdr->Hygiene.valid() ? TargetHdr->Hygiene : Session.hygieneTable().rootHygieneForModule(OwnerMod);
            const ExpansionPoint OriginPt{ExpansionPointKind::DecoratorGen, OwnerMod, Deco.AtTokenOrdinal, static_cast<std::uint32_t>(Idx)};
            std::vector<ExpansionPoint> ChildChain(TargetHdr->Origin.ExpansionChain.begin(), TargetHdr->Origin.ExpansionChain.end());
            ChildChain.push_back(OriginPt);
            const std::span<const ExpansionPoint> InternedChain = Session.hirArena().copySlice(std::span<const ExpansionPoint>(ChildChain));

            DecoratorGeneratedBatch Batch;
            Batch.OriginPoint = OriginPt;
            Batch.ParentExpansionChain = TargetHdr->Origin.ExpansionChain;

            const auto IsFragmentNonEmpty = [&](CodeFragmentId FragId) -> bool
            {
                const CodeFragmentRecord* Rec = SpliceEngine.getFragment(FragId);
                return Rec != nullptr && !Rec->Tokens.empty();
            };

            const auto SpliceTopLevelDeclFrag = [&](CodeFragmentId FragId) -> bool
            {
                if (!IsFragmentNonEmpty(FragId))
                {
                    return true;
                }
                if (IsTargetLocalOrNestedLocal)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDecoratorTopLevelBoundary>(Source, Deco.Span, DecoName, "decorator on local declaration or local-type member cannot emit non-empty topLevel fragment");
                    return false;
                }
                auto Spliced = SpliceEngine.spliceFragment(FragId, frontend::ast::CodeSlotKind::Decl, SiteHyg, OwnerMod, Deco.AtTokenOrdinal, Source, Deco.Span);
                if (!Spliced)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                    return false;
                }
                if (!Batch.BatchHygiene.valid())
                {
                    Batch.BatchHygiene = Spliced->AppliedHygiene;
                }
                for (const frontend::ast::Decl* D : Spliced->Slot.Decls)
                {
                    Batch.AddedTopLevelDecls.push_back(D);
                }
                return true;
            };

            if (Def.Role == DecoratorRoleKind::Member)
            {
                const CodeFragmentId FragId{RetVal->BlobOrFragmentId};
                const auto SlotKind = Def.IsInterfaceSideMember ? frontend::ast::CodeSlotKind::InterfaceMember : frontend::ast::CodeSlotKind::TypeMember;
                auto Spliced = SpliceEngine.spliceFragment(FragId, SlotKind, SiteHyg, OwnerMod, Deco.AtTokenOrdinal, Source, Deco.Span);
                if (!Spliced)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                    AllOk = false;
                    continue;
                }
                Batch.BatchHygiene = Spliced->AppliedHygiene;
                ExpandedContainer& TargetCont = SelfBodyContainer != nullptr ? *SelfBodyContainer : OwnerContainer;
                for (const frontend::ast::Decl* D : Spliced->Slot.Decls)
                {
                    Batch.AddedMembers.push_back(D);
                }
                if (!Batch.AddedMembers.empty() && Hooks.ExpandGeneratedMembers)
                {
                    AllOk &= Hooks.ExpandGeneratedMembers(TargetCont, TargetCont.ContainerScope, Batch.AddedMembers, Batch.BatchHygiene, InternedChain);
                }
            }
            else if (Def.Role == DecoratorRoleKind::Augment)
            {
                // TypeAugment / InterfaceAugment fields: [0]=bases, [1]=members, [2]=topLevel.
                if (RetVal->Kind != ComptimeValueKind::Aggregate || RetVal->Elements.size() < 3U)
                {
                    AllOk = false;
                    continue;
                }
                const CodeFragmentId BasesFrag{RetVal->Elements[0].BlobOrFragmentId};
                const CodeFragmentId MembersFrag{RetVal->Elements[1].BlobOrFragmentId};
                const CodeFragmentId TopLevelFrag{RetVal->Elements[2].BlobOrFragmentId};
                ExpandedContainer& TargetCont = SelfBodyContainer != nullptr ? *SelfBodyContainer : OwnerContainer;

                if (IsFragmentNonEmpty(BasesFrag))
                {
                    auto SBases = SpliceEngine.spliceFragment(BasesFrag, frontend::ast::CodeSlotKind::Base, SiteHyg, OwnerMod, Deco.AtTokenOrdinal, Source, Deco.Span);
                    if (!SBases)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(SBases.error()));
                        AllOk = false;
                        continue;
                    }
                    Batch.BatchHygiene = SBases->AppliedHygiene;
                    for (const auto& BI : SBases->Slot.BaseItems)
                    {
                        if (const auto* BT = BI.base())
                        {
                            ExpandedBaseItem EBI{BT, SBases->AppliedHygiene, InternedChain};
                            TargetCont.ExpandedBases.push_back(EBI);
                            Batch.AddedBases.push_back(EBI);
                        }
                    }
                }
                if (IsFragmentNonEmpty(MembersFrag))
                {
                    const auto SlotKind = Def.IsInterfaceSideMember ? frontend::ast::CodeSlotKind::InterfaceMember : frontend::ast::CodeSlotKind::TypeMember;
                    auto SMembers = SpliceEngine.spliceFragment(MembersFrag, SlotKind, SiteHyg, OwnerMod, Deco.AtTokenOrdinal, Source, Deco.Span);
                    if (!SMembers)
                    {
                        Session.diagEmitter().emitErrorDiagnostic(std::move(SMembers.error()));
                        AllOk = false;
                        continue;
                    }
                    if (!Batch.BatchHygiene.valid())
                    {
                        Batch.BatchHygiene = SMembers->AppliedHygiene;
                    }
                    for (const frontend::ast::Decl* D : SMembers->Slot.Decls)
                    {
                        Batch.AddedMembers.push_back(D);
                    }
                    if (!Batch.AddedMembers.empty() && Hooks.ExpandGeneratedMembers)
                    {
                        AllOk &= Hooks.ExpandGeneratedMembers(TargetCont, TargetCont.ContainerScope, Batch.AddedMembers, SMembers->AppliedHygiene, InternedChain);
                    }
                }
                AllOk &= SpliceTopLevelDeclFrag(TopLevelFrag);
            }
            else if (Def.Role == DecoratorRoleKind::TopLevel)
            {
                const CodeFragmentId FragId{RetVal->BlobOrFragmentId};
                AllOk &= SpliceTopLevelDeclFrag(FragId);
            }
            else if (Def.Role == DecoratorRoleKind::Wrap)
            {
                CodeFragmentId BodyFrag;
                CodeFragmentId TopLevelFrag;
                if (RetVal->Kind == ComptimeValueKind::CodeFragment)
                {
                    BodyFrag = CodeFragmentId{RetVal->BlobOrFragmentId};
                }
                else if (RetVal->Kind == ComptimeValueKind::Aggregate && RetVal->Elements.size() >= 2U)
                {
                    BodyFrag = CodeFragmentId{RetVal->Elements[0].BlobOrFragmentId};
                    TopLevelFrag = CodeFragmentId{RetVal->Elements[1].BlobOrFragmentId};
                }
                else
                {
                    AllOk = false;
                    continue;
                }
                auto SBody = SpliceEngine.spliceFragment(BodyFrag, frontend::ast::CodeSlotKind::Stmt, SiteHyg, OwnerMod, Deco.AtTokenOrdinal, Source, Deco.Span);
                if (!SBody)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(SBody.error()));
                    AllOk = false;
                    continue;
                }
                Batch.BatchHygiene = SBody->AppliedHygiene;
                const auto* NewBlock = Session.syntheticAstContext().make<frontend::ast::BlockStmt>(Session.syntheticAstContext().copySpan(SBody->Slot.Statements), Deco.Span);
                // Per meta-decorator-slots: when wrapping a generator, clear IsGenerator & IsAsync on the outer wrapper
                // before applying outer layers or type-checking the replacement body.
                if (TargetHdr->IsGenerator)
                {
                    TargetHdr->IsGenerator = false;
                    TargetHdr->IsAsync = false;
                }
                TargetHdr->ReplacedWrapBody = NewBlock;
                TargetHdr->BodyHygiene = SBody->AppliedHygiene;
                OutOutput.ReplacedWrapBody = NewBlock;
                OutOutput.WrapBodyHygiene = SBody->AppliedHygiene;
                OutOutput.LoweredOriginalImplChain.push_back(WrapOrigDef);
                if (TopLevelFrag.valid())
                {
                    AllOk &= SpliceTopLevelDeclFrag(TopLevelFrag);
                }
            }

            if (!Batch.AddedTopLevelDecls.empty())
            {
                if (ActiveHostInstance != nullptr)
                {
                    const hir::DefId HostDef = TargetHdr->OwnerDef.valid() && Session.findLoadedDeclHeader(TargetHdr->OwnerDef) && Session.findLoadedDeclHeader(TargetHdr->OwnerDef)->Kind != SemDeclKind::Module ? TargetHdr->OwnerDef : TargetDecl;
                    InstanceOutputPlan& Plan = Session.instanceOutputRegistry().internPlan(ActiveHostInstance, OwnerMod, HostDef);
                    if (!Plan.AuxiliaryScope.valid())
                    {
                        const SourceModuleProvider* SrcMod = Session.getSourceModule(OwnerMod);
                        const ScopeId ParentScope = SrcMod ? SrcMod->rootScope() : LookupScope;
                        Plan.AuxiliaryScope = Session.nameResolver().createScope(ParentScope, OwnerMod, ScopeKind::InstanceAuxiliary, HostDef);
                    }
                    Plan.OrderedBatches.push_back(Batch);
                    if (Hooks.EnqueueInstanceOutput)
                    {
                        Hooks.EnqueueInstanceOutput(ActiveHostInstance, Plan.Generation, RequestorModule);
                    }
                }
                else
                {
                    OutOutput.Batches.push_back(std::move(Batch));
                }
            }
        }

        // Enqueue deferred static validation decorators in inner-to-outer order (already ordered by loop).
        for (const StaticValidationItem& Item : DeferredValidations)
        {
            OwnerContainer.ValidationItems.push_back(Session.allocateValidationItem(Item));
        }

        // Record wrap layer chain & depths (1..N from outermost original to innermost original).
        if (!OutOutput.LoweredOriginalImplChain.empty())
        {
            const std::size_t TotalLayers = OutOutput.LoweredOriginalImplChain.size();
            for (std::size_t I = 0U; I < TotalLayers; ++I)
            {
                const std::uint32_t Depth = static_cast<std::uint32_t>(TotalLayers - I);
                Session.setWrapLayerDepth(OutOutput.LoweredOriginalImplChain[I], Depth);
            }
            Session.recordLoweredOriginalImplChain(TargetDecl, OutOutput.LoweredOriginalImplChain);
        }

        return AllOk;
    }

    bool DecoratorEngine::runStaticValidationDecorator(const StaticValidationItem& Item, const hir::MonomorphKey* ActiveInstance)
    {
        INK_RETURN_IF(Item.DecoratorAst == nullptr || !Item.TargetDeclDef.valid(), true);
        const SemDeclHeader* TargetHdr = Session.findLoadedDeclHeader(Item.TargetDeclDef);
        INK_RETURN_IF(TargetHdr == nullptr, false);
        // Uninstantiated generic template definitions defer static validation to each concrete instantiation.
        if (TargetHdr->IsTemplate && ActiveInstance == nullptr)
        {
            return true;
        }
        const core::SourceId Source = TargetHdr->Origin.Source;
        const frontend::ast::Decorator& Deco = *Item.DecoratorAst;
        const LintSnapshotGuard LintGuard(Session.lintScopes(), Item.InheritedAllowLintMask);

        const auto DecoDefId = resolveDecoratorMetaPath(Session, Deco.Path, Item.LexicalScope, Source);
        INK_RETURN_IF(!DecoDefId, false);
        const auto LoadedDef = Session.unwrapModuleLoad(getDecoratorDef(*DecoDefId));
        INK_RETURN_IF(!LoadedDef || *LoadedDef == nullptr, false);
        const DecoratorDef& Def = **LoadedDef;

        const hir::MonomorphKey* DecoInstKey = nullptr;
        if (Def.IsTemplate)
        {
            DecoInstKey = Hooks.DeduceGenericDecorator ? Hooks.DeduceGenericDecorator(Def.DecoratorDefId, Deco, Item.LexicalScope, Source) : nullptr;
            INK_RETURN_IF(DecoInstKey == nullptr, false);
        }
        const SemFunctionDetail* DecoFnDetail = Session.findFunctionDetail(Def.DecoratorDefId, DecoInstKey);
        if (DecoFnDetail == nullptr)
        {
            DecoFnDetail = Session.findFunctionDetail(Def.DecoratorDefId, nullptr);
        }
        INK_RETURN_IF(DecoFnDetail == nullptr, false);

        std::vector<ComptimeValue> ExtraArgs;
        INK_RETURN_IF(!evalDecoratorCallArgs(Def, *DecoFnDetail, Deco, Item.LexicalScope, Source, false, ActiveInstance, ExtraArgs), false);

        const hir::HirFuncBody* DecoBody = Hooks.LowerDecoratorBody ? Hooks.LowerDecoratorBody(Def.DecoratorDefId, DecoInstKey, Source, Deco.Span) : nullptr;
        INK_RETURN_IF(DecoBody == nullptr || !Hooks.InvokeDecoratorBody, false);

        ComptimeValue FirstArg;
        INK_RETURN_IF(!Hooks.BuildValidationFirstArg || !Hooks.BuildValidationFirstArg(Item.TargetDeclDef, ActiveInstance, Def.FirstParamType, Source, Deco.Span, FirstArg), false);

        std::vector<ComptimeValue> CallArgs;
        CallArgs.reserve(1U + ExtraArgs.size());
        CallArgs.push_back(std::move(FirstArg));
        for (ComptimeValue& A : ExtraArgs)
        {
            CallArgs.push_back(std::move(A));
        }
        return Hooks.InvokeDecoratorBody(DecoBody, CallArgs, Source, Deco.Span, nullptr);
    }
} // namespace ink::sema
