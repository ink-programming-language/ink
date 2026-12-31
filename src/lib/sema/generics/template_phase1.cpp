#include "ink/sema/generics/template_phase1.h"

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/builtin_names.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/resolve/extend_registry.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/resolve/qualified_path_util.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/resolve/operator_protocol.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/type_display.h"
#include "ink/sema/session/well_known_items.h"
#include "ink/sema/types/type_resolver.h"

#include <algorithm>
#include <string>
#include <unordered_set>

namespace ink::sema
{
    namespace
    {
        namespace ast = frontend::ast;

        bool isRuntimeReflectHandleName(std::string_view Name) noexcept
        {
            for (const auto& Entry : BuiltinSourceDecls)
            {
                if (WellKnownItems::isRuntimeReflectHandleKind(Entry.Kind) && Entry.Name == Name)
                {
                    return true;
                }
            }
            return false;
        }

        bool isValidValueGenericParamTypeImpl(const SemaSession& Session, hir::TypeId Type, std::unordered_map<std::uint32_t, std::uint8_t>& VisitState)
        {
            INK_RETURN_IF(!Type.valid() || !Session.typeTable().contains(Type), false);
            if (const auto It = VisitState.find(Type.Index); It != VisitState.end())
            {
                return It->second == 2U;
            }
            VisitState.emplace(Type.Index, std::uint8_t{1U});

            const auto Finish = [&](bool Result) noexcept -> bool
            {
                VisitState[Type.Index] = Result ? std::uint8_t{2U} : std::uint8_t{3U};
                return Result;
            };

            const auto& Info = Session.typeTable().get(Type);
            switch (Info.Kind)
            {
            case hir::SemTypeKind::Bool:
            case hir::SemTypeKind::Char:
            case hir::SemTypeKind::Int:
            case hir::SemTypeKind::UInt:
            case hir::SemTypeKind::ISize:
            case hir::SemTypeKind::USize:
            case hir::SemTypeKind::String:
            case hir::SemTypeKind::MetaType:
                return Finish(true);
            case hir::SemTypeKind::Array:
                return Finish(isValidValueGenericParamTypeImpl(Session, Info.ElementType, VisitState));
            case hir::SemTypeKind::Tuple:
                for (const hir::TypeId Elem : Info.TupleElements)
                {
                    INK_RETURN_IF(!isValidValueGenericParamTypeImpl(Session, Elem, VisitState), Finish(false));
                }
                return Finish(true);
            case hir::SemTypeKind::Nominal:
            case hir::SemTypeKind::NominalInstance:
                {
                    if (hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsClass | hir::TypeFlags::IsOpaqueFfi | hir::TypeFlags::IsNonMovable | hir::TypeFlags::HasInteriorMutability))
                    {
                        return Finish(false);
                    }
                    const SemDeclHeader* Header = Info.NominalDef.valid() ? Session.findLoadedDeclHeader(Info.NominalDef) : nullptr;
                    INK_RETURN_IF(Header == nullptr, Finish(false));
                    if (Header->Kind == SemDeclKind::Enum)
                    {
                        return Finish(true);
                    }
                    INK_RETURN_IF(Header->Kind != SemDeclKind::Struct, Finish(false));
                    if (const auto Wk = Session.wellKnownItems().identify(Info.NominalDef); Wk.has_value() && WellKnownItems::isRuntimeReflectHandleKind(*Wk))
                    {
                        return Finish(false);
                    }
                    if (Header->Name != core::NAME_None && isRuntimeReflectHandleName(core::NamePool::instance().text(Header->Name)))
                    {
                        const ModuleInterface* Mod = Session.getModule(ModuleId{Header->Def.ModuleIndex});
                        if (Mod != nullptr && Mod->canonicalPath() == BuiltinModulePath)
                        {
                            return Finish(false);
                        }
                    }
                    const hir::NominalTypeInfo* NomInfo = Session.layoutTable().findNominalInfo(Type);
                    if (NomInfo == nullptr)
                    {
                        return Finish(false);
                    }
                    if (NomInfo->HasUserCopyCtor || NomInfo->HasUserDeinit)
                    {
                        return Finish(false);
                    }
                    for (const auto& Field : NomInfo->Fields)
                    {
                        INK_RETURN_IF(Field.IsRef || Field.IsMutableAttr, Finish(false));
                        INK_RETURN_IF(!isValidValueGenericParamTypeImpl(Session, Field.FieldType, VisitState), Finish(false));
                    }
                    return Finish(true);
                }
            default:
                return Finish(false);
            }
        }

        const ast::TemplateHeader* templateHeaderOf(const ast::Decl* AstDecl) noexcept
        {
            const auto* Modifiers = ast::declModifiers(AstDecl);
            return Modifiers != nullptr ? Modifiers->Template : nullptr;
        }

        bool hasDependentExtendComputation(const ast::TypeNode* Node, const std::unordered_set<core::Name>& TemplateNames, std::string& OutReason)
        {
            INK_RETURN_IF(Node == nullptr, false);
            switch (Node->getKind())
            {
            case ast::TypeKind::Pointer:
                return hasDependentExtendComputation(ast::cast<ast::PointerType>(Node)->Inner, TemplateNames, OutReason);
            case ast::TypeKind::Reference:
                return hasDependentExtendComputation(ast::cast<ast::ReferenceType>(Node)->Inner, TemplateNames, OutReason);
            case ast::TypeKind::Paren:
                if (exprMentionsAnyName(ast::cast<ast::ParenType>(Node)->Inner, TemplateNames))
                {
                    OutReason = "parenthesized dependent type expression";
                    return true;
                }
                return false;
            case ast::TypeKind::Named:
                {
                    const auto* Named = ast::cast<ast::NamedType>(Node);
                    if (Named->Segments.size() > 1U && Named->Segments[0].name() != nullptr && Named->Segments[0].name()->isIdentifier() && TemplateNames.contains(Named->Segments[0].name()->identifier()))
                    {
                        OutReason = "associated member type on template parameter";
                        return true;
                    }
                    for (const auto& Seg : Named->Segments)
                    {
                        for (const auto& Suffix : Seg.Suffixes)
                        {
                            if (Suffix.packIndex() != nullptr)
                            {
                                OutReason = "pack indexing in extend target";
                                return true;
                            }
                            if (const auto* Args = Suffix.genericArgs())
                            {
                                for (const auto& Arg : *Args)
                                {
                                    const ast::Expr* Val = Arg.Value;
                                    while (const auto* P = ast::dynCast<ast::ParenExpr>(Val))
                                    {
                                        Val = P->Inner;
                                    }
                                    if (Val == nullptr)
                                    {
                                        continue;
                                    }
                                    if (ast::isa<ast::BinaryExpr>(Val) || ast::isa<ast::CallExpr>(Val) || ast::isa<ast::IfExpr>(Val) || ast::isa<ast::PackIndexExpr>(Val))
                                    {
                                        if (exprMentionsAnyName(Val, TemplateNames))
                                        {
                                            OutReason = "computed dependent generic argument";
                                            return true;
                                        }
                                    }
                                }
                            }
                        }
                    }
                    return false;
                }
            case ast::TypeKind::Func:
                {
                    const auto* Fn = ast::cast<ast::FuncType>(Node);
                    for (const auto& Param : Fn->Params)
                    {
                        INK_RETURN_IF(hasDependentExtendComputation(Param.Type, TemplateNames, OutReason), true);
                    }
                    return hasDependentExtendComputation(Fn->ReturnType, TemplateNames, OutReason);
                }
            default:
                return false;
            }
        }

        bool isBuiltinOrSpecialName(const SemaSession& Session, core::Name Name) noexcept
        {
            const std::string_view Text = core::NamePool::instance().text(Name);
            INK_RETURN_IF(Text == "Self" || Text == "self", true);
            INK_RETURN_IF(Session.typeTable().lookupBuiltin(Text).valid(), true);
            INK_RETURN_IF(builtinConstructor(Text).has_value(), true);
            return findSpecialForm(Text) != nullptr;
        }

        bool scopeHasDependentBaseOrPendingFlat(const SemaSession& Session, ScopeId Scope, core::Name Name) noexcept
        {
            for (ScopeId Cursor = Scope; Cursor.valid(); Cursor = Session.nameResolver().scope(Cursor).Parent)
            {
                const auto& Node = Session.nameResolver().scope(Cursor);
                if (Node.HasDependentBaseOrTarget)
                {
                    return true;
                }
                for (const auto& Mask : Node.PendingExpansions)
                {
                    if (Mask.WaitForInstantiation && (Mask.HasWildcardSpliceOrDynamic || Mask.KnownStaticNames.contains(Name)))
                    {
                        return true;
                    }
                }
            }
            return false;
        }

        hir::TypeId knownBuiltinType(SemaSession& Session, const ast::TypeNode* Type)
        {
            const auto* Named = ast::dynCast<ast::NamedType>(Type);
            INK_RETURN_IF(!Named || Named->Segments.size() != 1U || !Named->Segments.front().Suffixes.empty(), hir::TypeId{});
            const auto* Name = Named->Segments.front().name();
            INK_RETURN_IF(!Name || !Name->isIdentifier(), hir::TypeId{});
            return Session.typeTable().lookupBuiltin(core::NamePool::instance().text(Name->identifier()));
        }

        hir::TypeId checkIndependentExpression(SemaSession& Session, const SemaServices& Services, const ast::Expr* Expr, ScopeId Scope, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, hir::TypeId Expected = {})
        {
            INK_RETURN_IF(!Expr || !Services.CheckExpressionType || Session.queryEngine().hasPendingExpansionWait() || exprMentionsAnyName(Expr, DependentNames), hir::TypeId{});
            std::unordered_set<core::Name> Unresolved;
            for (ScopeId Current = Scope; Current.valid(); Current = Session.nameResolver().scope(Current).Parent)
            {
                const auto& Lexical = Session.nameResolver().scope(Current);
                for (const auto& [Name, Entries] : Lexical.Symbols)
                {
                    if (!Entries.empty() && !Entries.back().Def.valid() && !Entries.back().Local.Type.valid())
                    {
                        Unresolved.insert(Name);
                    }
                }
                for (const auto& Pending : Lexical.PendingExpansions)
                {
                    INK_RETURN_IF(Pending.HasWildcardSpliceOrDynamic, hir::TypeId{});
                    Unresolved.insert(Pending.KnownStaticNames.begin(), Pending.KnownStaticNames.end());
                }
                if (Lexical.ActiveSkeleton || Lexical.Kind == ScopeKind::TemplateParams)
                {
                    break;
                }
            }
            INK_RETURN_IF(exprMentionsAnyName(Expr, Unresolved), hir::TypeId{});
            return Services.CheckExpressionType(Expr, Scope, Source, Expected);
        }

        void collectFlatBlockDeclaredNames(const ast::DeclSpliceBranch& Branch, std::unordered_set<core::Name>& OutNames, bool& OutHasWildcard)
        {
            if (Branch.isSpliceDecl())
            {
                OutHasWildcard = true;
                return;
            }
            for (const ast::Decl* D : Branch.decls())
            {
                if (D == nullptr)
                {
                    continue;
                }
                if (const auto* Var = ast::dynCast<ast::VarDecl>(D))
                {
                    for (const auto& B : Var->Bindings)
                    {
                        if (B.Target != nullptr && B.Target->name() != nullptr)
                        {
                            if (B.Target->name()->isIdentifier())
                            {
                                OutNames.insert(B.Target->name()->identifier());
                            }
                            else if (B.Target->name()->isDynamicIdent())
                            {
                                OutHasWildcard = true;
                            }
                        }
                    }
                }
                else if (const auto* Fn = ast::dynCast<ast::FuncDecl>(D))
                {
                    if (Fn->Name.isIdentifier())
                    {
                        OutNames.insert(Fn->Name.identifier());
                    }
                    else
                    {
                        OutHasWildcard = true;
                    }
                }
                else if (const auto* Comp = ast::dynCast<ast::CompositeTypeDecl>(D))
                {
                    if (Comp->Name.isIdentifier())
                    {
                        OutNames.insert(Comp->Name.identifier());
                    }
                    else
                    {
                        OutHasWildcard = true;
                    }
                }
                else if (const auto* Alias = ast::dynCast<ast::TypeAliasDecl>(D))
                {
                    if (Alias->Name.isIdentifier())
                    {
                        OutNames.insert(Alias->Name.identifier());
                    }
                    else
                    {
                        OutHasWildcard = true;
                    }
                }
                else if (const auto* IfD = ast::dynCast<ast::ComptimeDeclIf>(D))
                {
                    collectFlatBlockDeclaredNames(IfD->ThenBranch, OutNames, OutHasWildcard);
                    for (const auto& Elif : IfD->ElifBranches)
                    {
                        collectFlatBlockDeclaredNames(Elif.Branch, OutNames, OutHasWildcard);
                    }
                    if (IfD->ElseBranch)
                    {
                        collectFlatBlockDeclaredNames(*IfD->ElseBranch, OutNames, OutHasWildcard);
                    }
                }
                else if (const auto* ForD = ast::dynCast<ast::ComptimeDeclFor>(D))
                {
                    collectFlatBlockDeclaredNames(ForD->Body, OutNames, OutHasWildcard);
                }
                else if (ast::isa<ast::SpliceDecl>(D))
                {
                    OutHasWildcard = true;
                }
            }
        }

        void collectFlatStmtDeclaredNames(const ast::Stmt* Stmt, std::unordered_set<core::Name>& OutNames, bool& OutHasWildcard)
        {
            INK_RETURN_IF(Stmt == nullptr, );
            if (const auto* DeclS = ast::dynCast<ast::DeclStmt>(Stmt))
            {
                const ast::Decl* D = DeclS->Declaration;
                if (D != nullptr)
                {
                    const ast::Decl* One[] = {D};
                    collectFlatBlockDeclaredNames(ast::DeclSpliceBranch{std::span<const ast::Decl* const>(One), D->getSourceRange()}, OutNames, OutHasWildcard);
                }
            }
            else if (const auto* SpliceB = ast::dynCast<ast::SpliceBlockStmt>(Stmt))
            {
                for (const ast::Stmt* S : SpliceB->Statements)
                {
                    collectFlatStmtDeclaredNames(S, OutNames, OutHasWildcard);
                }
            }
        }

        // Retention must not bind, diagnose or evaluate a discarded branch.
        void collectDelayedReferences(const ast::ComptimeStmtBranch& Branch, Phase1BindingTable& Table)
        {
            auto& Names = Table.UnboundReferences;
            if (Branch.spliceDecl())
            {
                Names.push_back(core::NAME_None);
                return;
            }
            const auto Statements = Branch.block() ? Branch.block()->Statements : Branch.spliceBlock()->Statements;
            for (const auto* Stmt : Statements)
            {
                if (const auto* Return = ast::dynCast<ast::ReturnStmt>(Stmt))
                {
                    collectUnboundReferences(Return->Value, Names);
                }
                else if (const auto* Expr = ast::dynCast<ast::ExprStmt>(Stmt))
                {
                    collectUnboundReferences(Expr->Expression, Names);
                }
                else if (const auto* Decl = ast::dynCast<ast::DeclStmt>(Stmt); Decl && ast::dynCast<ast::VarDecl>(Decl->Declaration))
                {
                    for (const auto& Var : ast::cast<ast::VarDecl>(Decl->Declaration)->Bindings)
                    {
                        collectUnboundReferences(Var.Init, Names);
                    }
                }
                else
                {
                    Names.push_back(core::NAME_None);
                }
            }
        }

        void collectFlatComptimeBranchNames(const ast::ComptimeStmtBranch& Branch, std::unordered_set<core::Name>& OutNames, bool& OutHasWildcard)
        {
            if (const auto* SpliceB = Branch.spliceBlock())
            {
                collectFlatStmtDeclaredNames(SpliceB, OutNames, OutHasWildcard);
            }
            else if (Branch.spliceDecl() != nullptr)
            {
                OutHasWildcard = true;
            }
        }
    } // namespace

    TemplatePhase1Checker::TemplatePhase1Checker(SemaSession& Session, TypeResolver& Types, const SemaServices& Services)
        : Session(Session),
          Types(Types),
          Services(Services)
    {
    }

    const TemplateSkeleton* TemplatePhase1Checker::findSkeleton(hir::DefId TemplateDef) const noexcept
    {
        return Session.findTemplateSkeleton(TemplateDef);
    }

    bool TemplatePhase1Checker::isValidValueGenericParamType(const SemaSession& Session, hir::TypeId Type)
    {
        std::unordered_map<std::uint32_t, std::uint8_t> VisitState;
        return isValidValueGenericParamTypeImpl(Session, Type, VisitState);
    }

    bool TemplatePhase1Checker::checkParamListForTemplate(SemaSession& Session, const ast::ParamList& Params, bool IsGenericFunc, bool IsMethodOfGenericType, core::SourceId Source, core::SourceRange DeclSpan)
    {
        static_cast<void>(IsMethodOfGenericType);
        bool Ok = true;
        bool SeenPack = false;
        std::unordered_set<core::Name> SeenNames;
        for (const ast::Param& ParamNode : Params.Params)
        {
            const auto* Normal = ParamNode.normal();
            if (Normal == nullptr)
            {
                continue;
            }
            if (Normal->IsPack)
            {
                if (SeenPack)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaMultipleFunctionParamPacks>(Source, ParamNode.Span);
                    Ok = false;
                }
                SeenPack = true;
                if (Params.HasCVariadic)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUnsupportedCVariadic>(Source, Params.VariadicSpan, "Ink");
                    Ok = false;
                }
            }
            else if (SeenPack && Normal->Name.isDiscard() && Normal->DefaultValue == nullptr)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaRequiredAnonymousParamAfterPack>(Source, ParamNode.Span);
                Ok = false;
            }

            if (Normal->IsForward)
            {
                const bool ValidContext = IsGenericFunc;
                const bool IsRefType = Normal->Type != nullptr && ast::isa<ast::ReferenceType>(Normal->Type);
                if (!ValidContext || !Normal->Name.isIdentifier() || IsRefType)
                {
                    const std::string_view PName = Normal->Name.isIdentifier() ? core::NamePool::instance().text(Normal->Name.identifier()) : "_";
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidForwardParam>(Source, ParamNode.Span, PName);
                    Ok = false;
                }
            }

            if (Normal->Name.isIdentifier())
            {
                const core::Name Name = Normal->Name.identifier();
                if (!SeenNames.insert(Name).second)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDeclaration>(Source, Normal->Name.Span, core::NamePool::instance().text(Name));
                    Ok = false;
                }
            }
        }
        static_cast<void>(DeclSpan);
        return Ok;
    }

    void TemplatePhase1Checker::collectDeducibleParamNamesFromExpr(const ast::Expr* Expr, std::unordered_set<core::Name>& OutNames) const
    {
        INK_RETURN_IF(Expr == nullptr, );
        while (const auto* P = ast::dynCast<ast::ParenExpr>(Expr))
        {
            Expr = P->Inner;
        }
        INK_RETURN_IF(Expr == nullptr, );
        if (const auto* Id = ast::dynCast<ast::IdentifierExpr>(Expr))
        {
            OutNames.insert(Id->Name);
        }
        else if (const auto* Sub = ast::dynCast<ast::SubscriptOrGenericExpr>(Expr))
        {
            collectDeducibleParamNamesFromExpr(Sub->Target, OutNames);
            for (const auto& Arg : Sub->Args)
            {
                collectDeducibleParamNamesFromExpr(Arg.Value, OutNames);
            }
        }
        else if (const auto* Unary = ast::dynCast<ast::UnaryExpr>(Expr))
        {
            if (Unary->Op == ast::UnaryOpKind::Deref || Unary->Op == ast::UnaryOpKind::ConstPointer || Unary->Op == ast::UnaryOpKind::AddressOf || Unary->Op == ast::UnaryOpKind::ConstReference)
            {
                collectDeducibleParamNamesFromExpr(Unary->Operand, OutNames);
            }
        }
        else if (const auto* FuncE = ast::dynCast<ast::FuncTypeExpr>(Expr))
        {
            collectDeducibleParamNames(FuncE->Type, OutNames);
        }
    }

    void TemplatePhase1Checker::collectDeducibleParamNames(const ast::TypeNode* Node, std::unordered_set<core::Name>& OutNames) const
    {
        INK_RETURN_IF(Node == nullptr, );
        switch (Node->getKind())
        {
        case ast::TypeKind::Pointer:
            collectDeducibleParamNames(ast::cast<ast::PointerType>(Node)->Inner, OutNames);
            break;
        case ast::TypeKind::Reference:
            collectDeducibleParamNames(ast::cast<ast::ReferenceType>(Node)->Inner, OutNames);
            break;
        case ast::TypeKind::Named:
            {
                const auto* Named = ast::cast<ast::NamedType>(Node);
                if (Named->Segments.size() == 1U && Named->Segments[0].Suffixes.empty() && Named->Segments[0].name() != nullptr && Named->Segments[0].name()->isIdentifier())
                {
                    OutNames.insert(Named->Segments[0].name()->identifier());
                    return;
                }
                for (const auto& Seg : Named->Segments)
                {
                    for (const auto& Suffix : Seg.Suffixes)
                    {
                        if (const auto* Args = Suffix.genericArgs())
                        {
                            // Count unexpanded packs in this flat arg list; if >1, none of those pack args are deducible at this level.
                            std::size_t PackExpansionCount = 0U;
                            for (const auto& Arg : *Args)
                            {
                                if (Arg.IsPackExpansion)
                                {
                                    ++PackExpansionCount;
                                }
                            }
                            if (PackExpansionCount <= 1U)
                            {
                                for (const auto& Arg : *Args)
                                {
                                    collectDeducibleParamNamesFromExpr(Arg.Value, OutNames);
                                }
                            }
                        }
                    }
                }
                break;
            }
        case ast::TypeKind::Func:
            {
                const auto* Fn = ast::cast<ast::FuncType>(Node);
                std::size_t PackExpansionCount = 0U;
                for (const auto& Param : Fn->Params)
                {
                    if (Param.IsPackExpansion)
                    {
                        ++PackExpansionCount;
                    }
                }
                if (PackExpansionCount <= 1U)
                {
                    for (const auto& Param : Fn->Params)
                    {
                        collectDeducibleParamNames(Param.Type, OutNames);
                    }
                }
                collectDeducibleParamNames(Fn->ReturnType, OutNames);
                break;
            }
        case ast::TypeKind::Paren:
        case ast::TypeKind::Error:
            break;
        }
    }

    bool TemplatePhase1Checker::checkTemplateHeader(const ast::TemplateHeader& Header, hir::DefId TemplateDef, ScopeId DefScope, ScopeId ParamScope, core::SourceId Source, std::vector<TemplateParamDesc>& OutParams, Phase1BindingTable& Bindings, std::uint64_t InheritedLintMask)
    {
        bool Ok = true;
        if (Header.Params.empty())
        {
            Session.diagEmitter().reportError<core::DiagnosticKind::SemaEmptyTemplateParams>(Source, Header.Span);
            return false;
        }

        const auto& Names = core::NamePool::instance();
        std::unordered_set<core::Name> ThisHeaderNames;
        std::unordered_set<core::Name> AllDependentNames;
        for (ScopeId Cursor = DefScope; Cursor.valid(); Cursor = Session.nameResolver().scope(Cursor).Parent)
        {
            const auto& Node = Session.nameResolver().scope(Cursor);
            if (Node.Kind == ScopeKind::TemplateParams)
            {
                for (const auto& [PName, Entries] : Node.Symbols)
                {
                    AllDependentNames.insert(PName);
                }
                for (const auto& [PName, Arg] : Node.BoundTemplateArgs)
                {
                    AllDependentNames.insert(PName);
                }
            }
        }

        bool SeenPack = false;
        // Expand any TemplateParam splices inline first (rejecting self-dependent template headers with INK-S0609).
        std::vector<ast::TemplateParam> EffectiveParams;
        EffectiveParams.reserve(Header.Params.size());
        std::unordered_set<core::Name> SeenNamesForSelfCheck;
        for (const ast::TemplateParam& RawParam : Header.Params)
        {
            if (const auto* Normal = RawParam.normal())
            {
                if (Normal->Name.isIdentifier())
                {
                    SeenNamesForSelfCheck.insert(Normal->Name.identifier());
                }
                EffectiveParams.push_back(RawParam);
                continue;
            }
            const auto* Splice = RawParam.splice();
            if (Splice == nullptr || Splice->Splice == nullptr)
            {
                continue;
            }
            if (Splice->Splice->Inner != nullptr && exprMentionsAnyName(Splice->Splice->Inner, SeenNamesForSelfCheck))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSelfDependentTemplateHeader>(Source, RawParam.Span);
                Ok = false;
                continue;
            }
            std::optional<hir::ConstValId> ValId;
            if (Splice->Splice->Substitution.isBound())
            {
                ValId = Session.findBoundSplicePayload(Splice->Splice->Substitution, false);
            }
            else if (Splice->Splice->Inner != nullptr)
            {
                const hir::TypeId ExpTy = Splice->IsPackExpansion ? hir::TypeId{} : Session.typeTable().builtinCodeFragment(ast::CodeSlotKind::TemplateParam);
                ValId = Services.Evaluate(Splice->Splice->Inner, ExpTy, DefScope, Source, nullptr);
            }
            if (!ValId.has_value())
            {
                Ok = false;
                continue;
            }
            const ComptimeValue& Val = Session.constValPool().get(*ValId);
            const ModuleId OwnerMod = Session.nameResolver().scope(DefScope).OwnerModule;
            const HygieneId SiteHyg = Session.hygieneTable().rootHygieneForModule(OwnerMod);
            if (Splice->IsPackExpansion)
            {
                if (!Services.SpliceCodeSequence)
                {
                    Ok = false;
                    continue;
                }
                auto Spliced = Services.SpliceCodeSequence(*ValId, ast::CodeSlotKind::TemplateParam, SiteHyg, OwnerMod, Splice->Splice->DollarTokenOrdinal, Source, RawParam.Span);
                if (!Spliced)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                    Ok = false;
                    continue;
                }
                for (const auto& One : *Spliced)
                {
                    for (const auto& SubP : One.Slot.TemplateParams)
                    {
                        EffectiveParams.push_back(SubP);
                    }
                }
            }
            else
            {
                if (Val.Kind != ComptimeValueKind::CodeFragment)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaSpliceKindMismatch>(Source, RawParam.Span, "TemplateParam", formatTypeName(Session, Val.Type));
                    Ok = false;
                    continue;
                }
                if (!Services.SpliceCodeFragment)
                {
                    Ok = false;
                    continue;
                }
                auto Spliced = Services.SpliceCodeFragment(CodeFragmentId{Val.BlobOrFragmentId}, ast::CodeSlotKind::TemplateParam, SiteHyg, OwnerMod, Splice->Splice->DollarTokenOrdinal, Source, RawParam.Span);
                if (!Spliced)
                {
                    Session.diagEmitter().emitErrorDiagnostic(std::move(Spliced.error()));
                    Ok = false;
                    continue;
                }
                for (const auto& SubP : Spliced->Slot.TemplateParams)
                {
                    EffectiveParams.push_back(SubP);
                }
            }
        }

        for (std::size_t I = 0U; I < EffectiveParams.size(); ++I)
        {
            const ast::TemplateParam& ParamNode = EffectiveParams[I];
            const auto* Normal = ParamNode.normal();
            if (Normal == nullptr)
            {
                continue;
            }

            if (!Normal->Name.isIdentifier())
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaSelfDependentTemplateHeader>(Source, ParamNode.Span);
                Ok = false;
                continue;
            }

            const core::Name ParamName = Normal->Name.identifier();
            const std::string_view ParamNameStr = Names.text(ParamName);

            if (Session.nameResolver().isOuterTemplateParamName(DefScope, ParamName))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateParamShadowed>(Source, Normal->Name.Span, ParamNameStr);
                Ok = false;
            }
            if (!ThisHeaderNames.insert(ParamName).second)
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaDuplicateDeclaration>(Source, Normal->Name.Span, ParamNameStr);
                Ok = false;
            }

            if (Normal->IsPack)
            {
                if (SeenPack)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplatePackConstraint>(Source, ParamNode.Span, ParamNameStr, "at most one template parameter pack is permitted");
                    Ok = false;
                }
                if (I + 1U != EffectiveParams.size())
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplatePackConstraint>(Source, ParamNode.Span, ParamNameStr, "template parameter pack must be the last parameter");
                    Ok = false;
                }
                if (Normal->DefaultValue != nullptr)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplatePackConstraint>(Source, ParamNode.Span, ParamNameStr, "template parameter pack cannot have a default argument");
                    Ok = false;
                }
                SeenPack = true;
            }

            TemplateParamDesc Desc;
            Desc.Name = ParamName;
            Desc.IsPack = Normal->IsPack;
            Desc.HasDefault = Normal->DefaultValue != nullptr;
            Desc.ValueParamTypeAst = Normal->Type;
            Desc.DefaultArgAst = Normal->DefaultValue;
            Desc.Span = ParamNode.Span;

            const bool TypeMentionsThisLayer = typeMentionsAnyName(Normal->Type, ThisHeaderNames);
            const bool TypeMentionsAnyDep = typeMentionsAnyName(Normal->Type, AllDependentNames);
            if (TypeMentionsThisLayer)
            {
                // Per gen-two-phase: annotation depending on an earlier param of THIS template header is ALWAYS a value param.
                Desc.IsTypeParam = false;
                Desc.TypeIsDependent = true;
            }
            else if (TypeMentionsAnyDep)
            {
                // Depends on an outer uninstantiated template param.
                Desc.IsTypeParam = false;
                Desc.TypeIsDependent = true;
            }
            else if (Normal->Type != nullptr)
            {
                const hir::TypeId ResolvedAnn = Types.resolveTypeNode(Normal->Type, DefScope, {}, TypePositionKind::GeneralTypeExpr, nullptr, true);
                if (ResolvedAnn == Session.typeTable().builtinError())
                {
                    Ok = false;
                }
                else if (ResolvedAnn == Session.typeTable().builtinMetaType())
                {
                    Desc.IsTypeParam = true;
                    Desc.ResolvedValueParamType = ResolvedAnn;
                }
                else
                {
                    Desc.IsTypeParam = false;
                    Desc.ResolvedValueParamType = ResolvedAnn;
                    if (!isValidValueGenericParamType(Session, ResolvedAnn))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaInvalidValueGenericType>(Source, Normal->Type->getSourceRange(), formatTypeName(Session, ResolvedAnn));
                        Ok = false;
                    }
                }
            }
            else
            {
                Desc.IsTypeParam = true;
            }

            // Record default argument in its OWN independent SyntaxRoot starting at AstNodeOrdinal 0.
            if (Normal->DefaultValue != nullptr)
            {
                const SyntaxRootId DefaultRootId{static_cast<std::uint32_t>(Bindings.Roots.size())};
                SyntaxRootRecord RootRec;
                RootRec.Id = DefaultRootId;
                RootRec.Source = Source;
                RootRec.Span = Normal->DefaultValue->getSourceRange();
                RootRec.InheritedAllowLintMask = InheritedLintMask;
                Bindings.Roots.push_back(std::move(RootRec));

                std::uint32_t DefaultOrdinal = 0U;
                walkExprForPhase1Bindings(Normal->DefaultValue, ParamScope, DefaultRootId, AllDependentNames, Source, Bindings, DefaultOrdinal, Desc.IsTypeParam);
                Bindings.Roots[DefaultRootId.Index].NodeCount = DefaultOrdinal;
                Desc.DefaultArgSyntaxRoot = DefaultRootId;
            }

            AllDependentNames.insert(ParamName);

            ScopeBindingEntry ParamEntry;
            ParamEntry.Def = TemplateDef;
            ParamEntry.IsTemplateParam = true;
            ParamEntry.TemplateParamIndex = static_cast<std::uint32_t>(I);
            Session.nameResolver().scope(ParamScope).Symbols[ParamName].push_back(ParamEntry);

            OutParams.push_back(std::move(Desc));
        }

        return Ok;
    }

    void TemplatePhase1Checker::walkTypeForPhase1Bindings(const ast::TypeNode* Node, ScopeId Scope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal)
    {
        INK_RETURN_IF(Node == nullptr, );
        switch (Node->getKind())
        {
        case ast::TypeKind::Pointer:
            walkTypeForPhase1Bindings(ast::cast<ast::PointerType>(Node)->Inner, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
            break;
        case ast::TypeKind::Reference:
            walkTypeForPhase1Bindings(ast::cast<ast::ReferenceType>(Node)->Inner, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
            break;
        case ast::TypeKind::Named:
            {
                const auto* Named = ast::cast<ast::NamedType>(Node);
                const std::uint32_t Ordinal = NextOrdinal++;
                if (!Named->Segments.empty() && Named->Segments[0].name() != nullptr && Named->Segments[0].name()->isIdentifier())
                {
                    const core::Name Head = Named->Segments[0].name()->identifier();
                    const core::SourceRange HeadSpan = Named->Segments[0].name()->Span;
                    if (!DependentNames.contains(Head) && !isBuiltinOrSpecialName(Session, Head))
                    {
                        const auto& UseScope = Session.nameResolver().scope(Scope);
                        if (scopeHasDependentBaseOrPendingFlat(Session, Scope, Head))
                        {
                            Phase1Binding Binding;
                            Binding.SyntaxRoot = SyntaxRoot;
                            Binding.AstNodeOrdinal = Ordinal;
                            Binding.Span = HeadSpan;
                            Binding.Kind = Phase1BindingKind::DeferredLookup;
                            Binding.DeferredName = Head;
                            Binding.LexicalScope = Scope;
                            Binding.UseOrder = UseScope.CurrentOrder;
                            OutBindings.AstNodeIndex.emplace(Named, std::pair{SyntaxRoot, Ordinal});
                            OutBindings.Entries.push_back(std::move(Binding));
                        }
                        else
                        {
                            const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Scope, Head, {}, UseScope.CurrentOrder));
                            if (Lookup)
                            {
                                if (Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
                                {
                                    Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, Scope, Head, {}, Source, HeadSpan);
                                }
                                else if (Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
                                {
                                    Phase1Binding Binding;
                                    Binding.SyntaxRoot = SyntaxRoot;
                                    Binding.AstNodeOrdinal = Ordinal;
                                    Binding.Span = HeadSpan;
                                    Binding.LexicalScope = Scope;
                                    Binding.UseOrder = UseScope.CurrentOrder;
                                    if (Lookup->Decls.size() == 1U)
                                    {
                                        Binding.Kind = Phase1BindingKind::ResolvedEntity;
                                        Binding.ResolvedDef = Lookup->Decls.front();
                                    }
                                    else
                                    {
                                        Binding.Kind = Phase1BindingKind::CandidateSet;
                                        Binding.Candidates = Lookup->Decls;
                                    }
                                    OutBindings.AstNodeIndex.emplace(Named, std::pair{SyntaxRoot, Ordinal});
                                    OutBindings.Entries.push_back(std::move(Binding));
                                }
                                else if (Lookup->Kind == LookupOutcomeKind::NotFound)
                                {
                                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, HeadSpan, core::NamePool::instance().text(Head));
                                }
                            }
                        }
                    }
                }
                for (const auto& Seg : Named->Segments)
                {
                    for (const auto& Suffix : Seg.Suffixes)
                    {
                        if (const auto* Idx = Suffix.packIndex())
                        {
                            walkExprForPhase1Bindings(Idx, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                        }
                        else if (const auto* Args = Suffix.genericArgs())
                        {
                            for (const auto& Arg : *Args)
                            {
                                walkExprForPhase1Bindings(Arg.Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                            }
                        }
                    }
                }
                break;
            }
        case ast::TypeKind::Func:
            {
                const auto* Fn = ast::cast<ast::FuncType>(Node);
                for (const auto& Param : Fn->Params)
                {
                    walkTypeForPhase1Bindings(Param.Type, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                }
                walkTypeForPhase1Bindings(Fn->ReturnType, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                break;
            }
        case ast::TypeKind::Paren:
            walkExprForPhase1Bindings(ast::cast<ast::ParenType>(Node)->Inner, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, true);
            break;
        case ast::TypeKind::Error:
            break;
        }
    }

    hir::TypeId TemplatePhase1Checker::walkExprForPhase1Bindings(const ast::Expr* Expr, ScopeId Scope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal, bool IsTypeContext, std::optional<hir::TypeId> Expected)
    {
        INK_RETURN_IF(Expr == nullptr, hir::TypeId{});
        bool IsBoundCall = false;
        switch (Expr->getKind())
        {
        case ast::ExprKind::Identifier:
            {
                const auto* Id = ast::cast<ast::IdentifierExpr>(Expr);
                const std::uint32_t Ordinal = NextOrdinal++;
                if (DependentNames.contains(Id->Name) || isBuiltinOrSpecialName(Session, Id->Name))
                {
                    return {};
                }
                const auto& UseScope = Session.nameResolver().scope(Scope);
                if (scopeHasDependentBaseOrPendingFlat(Session, Scope, Id->Name))
                {
                    Phase1Binding Binding;
                    Binding.SyntaxRoot = SyntaxRoot;
                    Binding.AstNodeOrdinal = Ordinal;
                    Binding.Span = Id->getSourceRange();
                    Binding.Kind = Phase1BindingKind::DeferredLookup;
                    Binding.DeferredName = Id->Name;
                    Binding.LexicalScope = Scope;
                    Binding.UseOrder = UseScope.CurrentOrder;
                    OutBindings.AstNodeIndex.emplace(Id, std::pair{SyntaxRoot, Ordinal});
                    OutBindings.Entries.push_back(std::move(Binding));
                    return {};
                }
                const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Scope, Id->Name, {}, UseScope.CurrentOrder));
                INK_RETURN_IF(!Lookup, hir::TypeId{});
                if (Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
                {
                    Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, Scope, Id->Name, {}, Source, Id->getSourceRange());
                    return {};
                }
                if (Lookup->Kind == LookupOutcomeKind::Decls && !Lookup->Decls.empty())
                {
                    Phase1Binding Binding;
                    Binding.SyntaxRoot = SyntaxRoot;
                    Binding.AstNodeOrdinal = Ordinal;
                    Binding.Span = Id->getSourceRange();
                    Binding.LexicalScope = Scope;
                    Binding.UseOrder = UseScope.CurrentOrder;
                    const SemDeclHeader* FirstHdr = Session.findLoadedDeclHeader(Lookup->Decls.front());
                    const bool IsCallableOverload = Lookup->Decls.size() > 1U || (FirstHdr != nullptr && (FirstHdr->Kind == SemDeclKind::Function || FirstHdr->Kind == SemDeclKind::Method));
                    if (IsCallableOverload && !IsTypeContext)
                    {
                        Binding.Kind = Phase1BindingKind::CandidateSet;
                        Binding.Candidates = Lookup->Decls;
                    }
                    else
                    {
                        Binding.Kind = Phase1BindingKind::ResolvedEntity;
                        Binding.ResolvedDef = Lookup->Decls.front();
                    }
                    OutBindings.AstNodeIndex.emplace(Id, std::pair{SyntaxRoot, Ordinal});
                    OutBindings.Entries.push_back(std::move(Binding));
                }
                else if (Lookup->Kind == LookupOutcomeKind::NotFound)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaUndefinedSymbol>(Source, Id->getSourceRange(), core::NamePool::instance().text(Id->Name));
                }
                break;
            }
        case ast::ExprKind::Paren:
            return walkExprForPhase1Bindings(ast::cast<ast::ParenExpr>(Expr)->Inner, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, IsTypeContext, Expected);
        case ast::ExprKind::Unary:
            walkExprForPhase1Bindings(ast::cast<ast::UnaryExpr>(Expr)->Operand, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, IsTypeContext);
            break;
        case ast::ExprKind::Await:
            walkExprForPhase1Bindings(ast::cast<ast::AwaitExpr>(Expr)->Operand, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            break;
        case ast::ExprKind::Binary:
            {
                const auto* Bin = ast::cast<ast::BinaryExpr>(Expr);
                walkExprForPhase1Bindings(Bin->Left, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                walkExprForPhase1Bindings(Bin->Right, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                break;
            }
        case ast::ExprKind::Range:
            {
                const auto* Rng = ast::cast<ast::RangeExpr>(Expr);
                walkExprForPhase1Bindings(Rng->Start, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                walkExprForPhase1Bindings(Rng->End, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                break;
            }
        case ast::ExprKind::TypeTest:
            {
                const auto* Test = ast::cast<ast::TypeTestExpr>(Expr);
                walkExprForPhase1Bindings(Test->Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                walkTypeForPhase1Bindings(Test->TargetType, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                break;
            }
        case ast::ExprKind::Call:
            {
                const auto* Call = ast::cast<ast::CallExpr>(Expr);
                const auto First = OutBindings.Entries.size();
                walkExprForPhase1Bindings(Call->Callee, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                IsBoundCall = ast::dynCast<ast::IdentifierExpr>(Call->Callee) && First < OutBindings.Entries.size() && OutBindings.Entries[First].Kind == Phase1BindingKind::CandidateSet;
                for (const auto& Arg : Call->Args)
                {
                    walkExprForPhase1Bindings(Arg.Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
                break;
            }
        case ast::ExprKind::SubscriptOrGeneric:
            {
                const auto* Sub = ast::cast<ast::SubscriptOrGenericExpr>(Expr);
                walkExprForPhase1Bindings(Sub->Target, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, IsTypeContext);
                for (const auto& Arg : Sub->Args)
                {
                    walkExprForPhase1Bindings(Arg.Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
                break;
            }
        case ast::ExprKind::PackIndex:
            {
                const auto* Idx = ast::cast<ast::PackIndexExpr>(Expr);
                walkExprForPhase1Bindings(Idx->Target, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, IsTypeContext);
                walkExprForPhase1Bindings(Idx->Index, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                break;
            }
        case ast::ExprKind::MemberAccess:
            {
                const auto& Member = ast::cast<ast::MemberAccessExpr>(Expr)->Member;
                OutBindings.UnboundReferences.push_back(Member.isIdentifier() ? Member.identifier() : core::NAME_None);
            }
            walkExprForPhase1Bindings(ast::cast<ast::MemberAccessExpr>(Expr)->Base, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            break;
        case ast::ExprKind::Tuple:
            for (const auto& Elem : ast::cast<ast::TupleExpr>(Expr)->Elements)
            {
                walkExprForPhase1Bindings(Elem.Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            }
            break;
        case ast::ExprKind::ArrayLiteral:
            for (const auto& Elem : ast::cast<ast::ArrayLiteralExpr>(Expr)->Elements)
            {
                walkExprForPhase1Bindings(Elem.Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            }
            break;
        case ast::ExprKind::ArrayRepeat:
            {
                const auto* Rep = ast::cast<ast::ArrayRepeatExpr>(Expr);
                walkExprForPhase1Bindings(Rep->Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                walkExprForPhase1Bindings(Rep->Count, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                break;
            }
        case ast::ExprKind::MapLiteral:
            for (const auto& Entry : ast::cast<ast::MapLiteralExpr>(Expr)->Entries)
            {
                if (const auto* Kv = Entry.keyValue())
                {
                    walkExprForPhase1Bindings(Kv->Key, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    walkExprForPhase1Bindings(Kv->Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
                else if (const auto* Sp = Entry.spread())
                {
                    walkExprForPhase1Bindings(Sp->Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
            }
            break;
        case ast::ExprKind::If:
            {
                const auto* IfE = ast::cast<ast::IfExpr>(Expr);
                walkExprForPhase1Bindings(IfE->Condition, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                // Per gen-two-phase: never bind or check comptime branches at the definition site.
                if (IfE->IsComptime)
                {
                    collectUnboundReferences(IfE, OutBindings.UnboundReferences);
                }
                if (!IfE->IsComptime)
                {
                    walkExprForPhase1Bindings(IfE->ThenExpr, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
                for (const auto& Elif : IfE->ElifBranches)
                {
                    walkExprForPhase1Bindings(Elif.Condition, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    if (!IfE->IsComptime)
                    {
                        walkExprForPhase1Bindings(Elif.ThenExpr, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    }
                }
                if (!IfE->IsComptime)
                {
                    walkExprForPhase1Bindings(IfE->ElseExpr, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
                break;
            }
        case ast::ExprKind::Forward:
            walkExprForPhase1Bindings(ast::cast<ast::ForwardExpr>(Expr)->Inner, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            break;
        case ast::ExprKind::Comptime:
            walkExprForPhase1Bindings(ast::cast<ast::ComptimeExpr>(Expr)->Inner, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            break;
        case ast::ExprKind::FuncType:
            walkTypeForPhase1Bindings(ast::cast<ast::FuncTypeExpr>(Expr)->Type, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
            break;
        case ast::ExprKind::New:
            {
                const auto* NewE = ast::cast<ast::NewExpr>(Expr);
                walkExprForPhase1Bindings(NewE->Placement, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                walkTypeForPhase1Bindings(NewE->TargetType, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                for (const auto& Arg : NewE->Args)
                {
                    walkExprForPhase1Bindings(Arg.Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
                break;
            }
        case ast::ExprKind::Lambda:
            {
                const auto* Lam = ast::cast<ast::LambdaExpr>(Expr);
                const ModuleId OwnerMod = Session.nameResolver().scope(Scope).OwnerModule;
                const ScopeId Captures = Session.nameResolver().createScope(Scope, OwnerMod, ScopeKind::LambdaParams);
                if (Lam->Captures)
                {
                    for (const auto& Capture : *Lam->Captures)
                    {
                        walkExprForPhase1Bindings(Capture.Init, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                        if (!Capture.IsSelf && Capture.Name.isIdentifier())
                        {
                            Session.nameResolver().scope(Captures).Symbols[Capture.Name.identifier()].push_back(ScopeBindingEntry{.IsValueBinding = true});
                        }
                    }
                }
                const ScopeId LamScope = Session.nameResolver().createScope(Captures, OwnerMod, ScopeKind::LexicalBlock);
                for (const auto& Param : Lam->Params)
                {
                    if (const auto* Normal = Param.normal())
                    {
                        walkTypeForPhase1Bindings(Normal->Type, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                        walkExprForPhase1Bindings(Normal->DefaultValue, Captures, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                        if (Normal->Name.isIdentifier())
                        {
                            const core::Name PName = Normal->Name.identifier();
                            if (Session.nameResolver().isOuterTemplateParamName(Scope, PName))
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateParamShadowed>(Source, Normal->Name.Span, core::NamePool::instance().text(PName));
                            }
                            Session.nameResolver().scope(LamScope).Symbols[PName].push_back(ScopeBindingEntry{.IsValueBinding = true});
                        }
                    }
                }
                walkTypeForPhase1Bindings(Lam->ReturnType, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                if (Lam->exprBody() != nullptr)
                {
                    walkExprForPhase1Bindings(Lam->exprBody(), LamScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
                else if (Lam->blockBody() != nullptr)
                {
                    walkStmtForPhase1Bindings(Lam->blockBody(), LamScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                }
                break;
            }
        default:
            break;
        }

        // Resolve the call category through the recorded binding. A nominal
        // constructor may still be awaiting expansion at definition time.
        INK_RETURN_IF(IsTypeContext, hir::TypeId{});
        switch (Expr->getKind())
        {
        case ast::ExprKind::IntegerLiteral:
        case ast::ExprKind::FloatLiteral:
        case ast::ExprKind::StringLiteral:
        case ast::ExprKind::CharLiteral:
        case ast::ExprKind::BoolLiteral:
        case ast::ExprKind::Identifier:
            INK_RETURN_IF(!Expected, hir::TypeId{});
            break;
        case ast::ExprKind::Binary:
        case ast::ExprKind::Unary:
            break;
        default:
            INK_RETURN_IF(!IsBoundCall, hir::TypeId{});
            break;
        }
        return checkIndependentExpression(Session, Services, Expr, Scope, DependentNames, Source, Expected.value_or(hir::TypeId{}));
    }

    void TemplatePhase1Checker::walkStmtForPhase1Bindings(const ast::Stmt* Stmt, ScopeId Scope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal, hir::TypeId ReturnType)
    {
        INK_RETURN_IF(Stmt == nullptr, );
        const ModuleId OwnerMod = Session.nameResolver().scope(Scope).OwnerModule;
        const auto BindName = [&](ScopeId LocalScope, const auto& Name, DefinitionLocal Local, bool Value)
        {
            INK_RETURN_IF(!Name.isIdentifier(), );
            const auto Identifier = Name.identifier();
            auto& Resolver = Session.nameResolver();
            if (Resolver.isOuterTemplateParamName(LocalScope, Identifier))
            {
                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateParamShadowed>(Source, Name.Span, core::NamePool::instance().text(Identifier));
            }
            auto& Layer = Resolver.scope(LocalScope);
            Layer.Symbols[Identifier].push_back({.VisibleFromOrder = Layer.CurrentOrder, .IsValueBinding = Value, .Local = Local});
        };
        const auto BindTarget = [&](this auto&& Self, ScopeId LocalScope, const ast::BindingTarget* Target, DefinitionLocal Local) -> void
        {
            INK_RETURN_IF(!Target, );
            if (const auto* Name = Target->name())
            {
                BindName(LocalScope, *Name, Local, true);
                return;
            }
            for (const auto& Item : Target->elements())
            {
                if (const auto* Rest = Item.rest(); Rest && Rest->Name)
                {
                    BindName(LocalScope, *Rest->Name, {}, true);
                }
                else
                {
                    Self(LocalScope, Item.subTarget(), DefinitionLocal{});
                }
            }
        };
        const auto CheckValue = [&](const ast::Expr* Expr, ScopeId LocalScope, hir::TypeId Expected)
        {
            return walkExprForPhase1Bindings(Expr, LocalScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false, Expected);
        };
        const auto CheckVariables = [&](ScopeId LocalScope, const ast::VarDecl& Var)
        {
            for (const auto& B : Var.Bindings)
            {
                walkTypeForPhase1Bindings(B.Type, LocalScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                auto Type = knownBuiltinType(Session, B.Type);
                const auto Inferred = CheckValue(B.Init, LocalScope, Type);
                if (!B.Type && Inferred != Session.typeTable().builtinError())
                {
                    Type = Inferred;
                }
                BindTarget(LocalScope, B.Target, {Type, Var.Mutability != ast::MutabilityKind::Var});
            }
        };
        const auto CheckInit = [&](const ast::StmtInit& Init, ScopeId LocalScope)
        {
            if (const auto* Var = ast::dynCast<ast::VarDecl>(Init.decl()))
            {
                CheckVariables(LocalScope, *Var);
            }
            for (const auto* Child : Init.stmts())
            {
                walkStmtForPhase1Bindings(Child, LocalScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
            }
        };
        const auto CheckCondition = [&](const ast::Expr* Expr, ScopeId LocalScope)
        {
            static_cast<void>(CheckValue(Expr, LocalScope, Session.typeTable().builtinBool()));
        };
        const auto CheckLoopHeader = [&](const ast::ForHeader& Header)
        {
            const ScopeId LoopScope = Session.nameResolver().createScope(Scope, OwnerMod, ScopeKind::HeaderInit);
            if (const auto* ForIn = Header.forIn())
            {
                walkExprForPhase1Bindings(ForIn->Iterable, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                walkTypeForPhase1Bindings(ForIn->Type, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                BindTarget(LoopScope, ForIn->Target, {knownBuiltinType(Session, ForIn->Type)});
            }
            else if (const auto* Classic = Header.classic())
            {
                CheckInit(Classic->Init, LoopScope);
                CheckCondition(Classic->Condition, LoopScope);
                for (const ast::Stmt* Step : Classic->StepStmts)
                {
                    walkStmtForPhase1Bindings(Step, LoopScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
                }
            }
            return LoopScope;
        };
        switch (Stmt->getKind())
        {
        case ast::StmtKind::Block:
            {
                const auto* Block = ast::cast<ast::BlockStmt>(Stmt);
                const ScopeId BlockScope = Session.nameResolver().createScope(Scope, OwnerMod, ScopeKind::LexicalBlock);
                std::uint32_t StmtOrder = 0U;
                for (const ast::Stmt* Child : Block->Statements)
                {
                    Session.nameResolver().scope(BlockScope).CurrentOrder = StmtOrder++;
                    walkStmtForPhase1Bindings(Child, BlockScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
                }
                break;
            }
        case ast::StmtKind::Decl:
            {
                const auto* Decl = ast::cast<ast::DeclStmt>(Stmt)->Declaration;
                if (const auto* Var = ast::dynCast<ast::VarDecl>(Decl))
                {
                    CheckVariables(Scope, *Var);
                }
                else if (const auto* Fn = ast::dynCast<ast::FuncDecl>(Decl))
                {
                    BindName(Scope, Fn->Name, {}, false);
                    walkAstForPhase1Bindings({}, Decl, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                }
                else if (const auto* Type = ast::dynCast<ast::CompositeTypeDecl>(Decl))
                {
                    BindName(Scope, Type->Name, {}, false);
                }
                else if (const auto* Alias = ast::dynCast<ast::TypeAliasDecl>(Decl))
                {
                    walkExprForPhase1Bindings(Alias->AliasedExpr, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, true);
                    BindName(Scope, Alias->Name, {}, false);
                }
                break;
            }
        case ast::StmtKind::ComptimeBlock:
            walkStmtForPhase1Bindings(ast::cast<ast::ComptimeBlockStmt>(Stmt)->Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
            break;
        case ast::StmtKind::Expr:
            walkExprForPhase1Bindings(ast::cast<ast::ExprStmt>(Stmt)->Expression, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            break;
        case ast::StmtKind::Assign:
            {
                const auto* Asgn = ast::cast<ast::AssignStmt>(Stmt);
                walkExprForPhase1Bindings(Asgn->Target, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                walkExprForPhase1Bindings(Asgn->Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                break;
            }
        case ast::StmtKind::Return:
            if (ReturnType.valid())
            {
                static_cast<void>(CheckValue(ast::cast<ast::ReturnStmt>(Stmt)->Value, Scope, ReturnType));
            }
            else
            {
                walkExprForPhase1Bindings(ast::cast<ast::ReturnStmt>(Stmt)->Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            }
            break;
        case ast::StmtKind::Yield:
            walkExprForPhase1Bindings(ast::cast<ast::YieldStmt>(Stmt)->Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            break;
        case ast::StmtKind::If:
            {
                const auto* IfS = ast::cast<ast::IfStmt>(Stmt);
                ScopeId HeaderScope = Scope;
                const auto CheckBranch = [&](const ast::InitExprHeader& Header, const ast::BlockStmt* Block)
                {
                    if (!Header.Init.empty())
                    {
                        HeaderScope = Session.nameResolver().createScope(HeaderScope, OwnerMod, ScopeKind::HeaderInit);
                        CheckInit(Header.Init, HeaderScope);
                    }
                    CheckCondition(Header.Condition, HeaderScope);
                    walkStmtForPhase1Bindings(Block, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
                };
                CheckBranch(IfS->Header, IfS->ThenBlock);
                for (const auto& Elif : IfS->ElifBranches)
                {
                    CheckBranch(Elif.Header, Elif.ThenBlock);
                }
                walkStmtForPhase1Bindings(IfS->ElseBlock, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
                break;
            }
        case ast::StmtKind::ComptimeIf:
            {
                const auto* CIf = ast::cast<ast::ComptimeIfStmt>(Stmt);
                collectDelayedReferences(CIf->ThenBranch, OutBindings);
                for (const auto& Elif : CIf->ElifBranches)
                {
                    collectDelayedReferences(Elif.Branch, OutBindings);
                }
                if (CIf->ElseBranch)
                {
                    collectDelayedReferences(*CIf->ElseBranch, OutBindings);
                }
                // Check all conditions, NEVER walk inside comptime branch bodies!
                CheckCondition(CIf->Condition, Scope);
                for (const auto& Elif : CIf->ElifBranches)
                {
                    CheckCondition(Elif.Condition, Scope);
                }
                // Record flat-splice pending names so subsequent statements defer lookup!
                PendingExpansionMask Mask;
                Mask.WaitForInstantiation = true;
                Mask.VisibleFromOrder = Session.nameResolver().scope(Scope).CurrentOrder;
                collectFlatComptimeBranchNames(CIf->ThenBranch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                for (const auto& Elif : CIf->ElifBranches)
                {
                    collectFlatComptimeBranchNames(Elif.Branch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                }
                if (CIf->ElseBranch.has_value())
                {
                    collectFlatComptimeBranchNames(*CIf->ElseBranch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                }
                if (!Mask.KnownStaticNames.empty() || Mask.HasWildcardSpliceOrDynamic)
                {
                    Session.nameResolver().registerPendingExpansion(Scope, std::move(Mask));
                }
                break;
            }
        case ast::StmtKind::ComptimeFor:
            {
                const auto* CFor = ast::cast<ast::ComptimeForStmt>(Stmt);
                static_cast<void>(CheckLoopHeader(CFor->Header));
                collectDelayedReferences(CFor->Body, OutBindings);
                if (CFor->Body.spliceBlock() != nullptr || CFor->Body.spliceDecl() != nullptr)
                {
                    PendingExpansionMask Mask;
                    Mask.WaitForInstantiation = true;
                    Mask.VisibleFromOrder = Session.nameResolver().scope(Scope).CurrentOrder;
                    collectFlatComptimeBranchNames(CFor->Body, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                    if (!Mask.KnownStaticNames.empty() || Mask.HasWildcardSpliceOrDynamic)
                    {
                        Session.nameResolver().registerPendingExpansion(Scope, std::move(Mask));
                    }
                }
                break;
            }
        case ast::StmtKind::While:
            {
                const auto* W = ast::cast<ast::WhileStmt>(Stmt);
                CheckCondition(W->Condition, Scope);
                walkStmtForPhase1Bindings(W->Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
                break;
            }
        case ast::StmtKind::DoWhile:
            {
                const auto* DW = ast::cast<ast::DoWhileStmt>(Stmt);
                walkStmtForPhase1Bindings(DW->Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
                CheckCondition(DW->Condition, Scope);
                break;
            }
        case ast::StmtKind::For:
            {
                const auto* F = ast::cast<ast::ForStmt>(Stmt);
                const auto LoopScope = CheckLoopHeader(F->Header);
                walkStmtForPhase1Bindings(F->Body, LoopScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
                break;
            }
        case ast::StmtKind::Defer:
            walkStmtForPhase1Bindings(ast::cast<ast::DeferStmt>(Stmt)->Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
            break;
        case ast::StmtKind::Labeled:
            walkStmtForPhase1Bindings(ast::cast<ast::LabeledStmt>(Stmt)->Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
            break;
        case ast::StmtKind::Switch:
            {
                const auto* Sw = ast::cast<ast::SwitchStmt>(Stmt);
                const auto HeaderScope = Session.nameResolver().createScope(Scope, OwnerMod, ScopeKind::HeaderInit);
                CheckInit(Sw->Header.Init, HeaderScope);
                walkExprForPhase1Bindings(Sw->Header.Condition, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                for (const auto& Arm : Sw->Arms)
                {
                    for (const ast::Expr* P : Arm.CaseItems)
                    {
                        walkExprForPhase1Bindings(P, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    }
                    walkStmtForPhase1Bindings(Arm.Body, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, ReturnType);
                }
                break;
            }
        default:
            break;
        }
    }

    void TemplatePhase1Checker::walkAstForPhase1Bindings(hir::DefId SignatureOwner, const ast::Decl* AstDecl, ScopeId BodyScope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal)
    {
        INK_RETURN_IF(AstDecl == nullptr, );
        const VisibilityChecker Visibility(Session);
        const bool CheckSignature = SignatureOwner.valid() && Visibility.isPublic(SignatureOwner);
        // Check only bindings contributed by signature syntax. Do not evaluate predicates,
        // or include the helper types of a function body or default expression.
        const auto CheckBindings = [&](std::size_t First)
        {
            INK_RETURN_IF(!CheckSignature, );
            for (auto I = First; I < OutBindings.Entries.size(); ++I)
            {
                const auto& Bound = OutBindings.Entries[I];
                if (Bound.Kind != Phase1BindingKind::ResolvedEntity || !Bound.ResolvedDef.valid())
                {
                    continue;
                }
                const auto* Resolved = Session.findLoadedDeclHeader(Bound.ResolvedDef);
                if (Resolved && Resolved->Kind == SemDeclKind::TypeAlias && !Resolved->IsTemplate)
                {
                    const auto Type = Types.resolveTypeAlias(Bound.ResolvedDef, nullptr, Source, Bound.Span);
                    OutBindings.HasInvalidPublicSignature |= !Visibility.checkPublicType({SignatureOwner, nullptr}, Type, Source, Bound.Span);
                }
                else
                {
                    OutBindings.HasInvalidPublicSignature |= !Visibility.checkPublicNominal(SignatureOwner, Bound.ResolvedDef, Source, Bound.Span);
                }
            }
        };
        const auto* Header = templateHeaderOf(AstDecl);
        if (Header != nullptr && Header->Where != nullptr)
        {
            for (const auto& Item : Header->Where->Items)
            {
                const auto First = OutBindings.Entries.size();
                walkExprForPhase1Bindings(Item.Predicate, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                CheckBindings(First);
                // Per gen-two-phase: static check non-dependent where predicate type is bool without evaluating.
                if (Item.Predicate != nullptr && !exprMentionsAnyName(Item.Predicate, DependentNames))
                {
                    if (!ast::dynCast<ast::SpliceExpr>(Item.Predicate) && Services.CheckExpressionType && !Session.queryEngine().hasPendingExpansionWait())
                    {
                        const auto Actual = Services.CheckExpressionType(Item.Predicate, BodyScope, Source, {});
                        if (Actual != Session.typeTable().builtinError() && Actual != Session.typeTable().builtinBool())
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaWhereConstraintNotBool>(Source, Item.Predicate->getSourceRange(), formatTypeName(Session, Actual));
                        }
                    }
                }
            }
        }

        if (const auto* Fn = ast::dynCast<ast::FuncDecl>(AstDecl))
        {
            const ModuleId OwnerMod = Session.nameResolver().scope(BodyScope).OwnerModule;
            const ScopeId FnParamScope = Session.nameResolver().createScope(BodyScope, OwnerMod, ScopeKind::FuncParams);
            for (const auto& Param : Fn->Params.Params)
            {
                if (const auto* Normal = Param.normal())
                {
                    const auto First = OutBindings.Entries.size();
                    walkTypeForPhase1Bindings(Normal->Type, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                    CheckBindings(First);
                    walkExprForPhase1Bindings(Normal->DefaultValue, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    if (Normal->Name.isIdentifier())
                    {
                        const core::Name PName = Normal->Name.identifier();
                        if (Session.nameResolver().isOuterTemplateParamName(BodyScope, PName))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateParamShadowed>(Source, Normal->Name.Span, core::NamePool::instance().text(PName));
                        }
                        const auto Type = Normal->IsPack || Normal->IsForward ? hir::TypeId{} : knownBuiltinType(Session, Normal->Type);
                        Session.nameResolver().scope(FnParamScope).Symbols[PName].push_back(ScopeBindingEntry{.IsValueBinding = true, .Local = {Type}});
                    }
                }
            }
            const auto First = OutBindings.Entries.size();
            walkTypeForPhase1Bindings(Fn->ReturnType, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
            CheckBindings(First);
            walkStmtForPhase1Bindings(Fn->Body, FnParamScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, knownBuiltinType(Session, Fn->ReturnType));
        }
        else if (const auto* Alias = ast::dynCast<ast::TypeAliasDecl>(AstDecl))
        {
            const auto First = OutBindings.Entries.size();
            walkExprForPhase1Bindings(Alias->AliasedExpr, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, true);
            CheckBindings(First);
        }
        else if (const auto* Comp = ast::dynCast<ast::CompositeTypeDecl>(AstDecl))
        {
            const ModuleId OwnerMod = Session.nameResolver().scope(BodyScope).OwnerModule;
            const ScopeId MemberScope = Session.nameResolver().createScope(BodyScope, OwnerMod, ScopeKind::NominalBody);
            for (const auto& Base : Comp->Bases)
            {
                if (const auto* B = Base.base())
                {
                    if (typeMentionsAnyName(B->Type, DependentNames))
                    {
                        Session.nameResolver().scope(MemberScope).HasDependentBaseOrTarget = true;
                    }
                    const auto First = OutBindings.Entries.size();
                    walkTypeForPhase1Bindings(B->Type, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                    CheckBindings(First);
                }
            }
            if (Comp->Members)
            {
                for (const ast::Decl* M : *Comp->Members)
                {
                    if (M == nullptr)
                    {
                        continue;
                    }
                    if (const auto* CIf = ast::dynCast<ast::ComptimeDeclIf>(M))
                    {
                        walkExprForPhase1Bindings(CIf->Condition, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                        if (CIf->Condition != nullptr && !exprMentionsAnyName(CIf->Condition, DependentNames))
                        {
                            static_cast<void>(Services.Evaluate(CIf->Condition, Session.typeTable().builtinBool(), MemberScope, Source, nullptr));
                        }
                        PendingExpansionMask Mask;
                        Mask.WaitForInstantiation = true;
                        collectFlatBlockDeclaredNames(CIf->ThenBranch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                        for (const auto& Elif : CIf->ElifBranches)
                        {
                            walkExprForPhase1Bindings(Elif.Condition, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                            if (Elif.Condition != nullptr && !exprMentionsAnyName(Elif.Condition, DependentNames))
                            {
                                static_cast<void>(Services.Evaluate(Elif.Condition, Session.typeTable().builtinBool(), MemberScope, Source, nullptr));
                            }
                            collectFlatBlockDeclaredNames(Elif.Branch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                        }
                        if (CIf->ElseBranch)
                        {
                            collectFlatBlockDeclaredNames(*CIf->ElseBranch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                        }
                        if (!Mask.KnownStaticNames.empty() || Mask.HasWildcardSpliceOrDynamic)
                        {
                            Session.nameResolver().registerPendingExpansion(MemberScope, std::move(Mask));
                        }
                    }
                    else if (const auto* CFor = ast::dynCast<ast::ComptimeDeclFor>(M))
                    {
                        if (const auto* InHdr = CFor->Header.forIn())
                        {
                            walkTypeForPhase1Bindings(InHdr->Type, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                            walkExprForPhase1Bindings(InHdr->Iterable, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                        }
                        else if (const auto* Classic = CFor->Header.classic())
                        {
                            if (const auto* InitDecl = Classic->Init.decl())
                            {
                                if (const auto* InitVar = ast::dynCast<ast::VarDecl>(InitDecl))
                                {
                                    for (const auto& B : InitVar->Bindings)
                                    {
                                        walkTypeForPhase1Bindings(B.Type, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                                        walkExprForPhase1Bindings(B.Init, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                                    }
                                }
                            }
                            walkExprForPhase1Bindings(Classic->Condition, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                            for (const ast::Stmt* StepStmt : Classic->StepStmts)
                            {
                                walkStmtForPhase1Bindings(StepStmt, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                            }
                        }
                        PendingExpansionMask Mask;
                        Mask.WaitForInstantiation = true;
                        collectFlatBlockDeclaredNames(CFor->Body, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                        if (!Mask.KnownStaticNames.empty() || Mask.HasWildcardSpliceOrDynamic)
                        {
                            Session.nameResolver().registerPendingExpansion(MemberScope, std::move(Mask));
                        }
                    }
                    else if (const auto* Var = ast::dynCast<ast::VarDecl>(M))
                    {
                        for (const auto& B : Var->Bindings)
                        {
                            if (B.Target != nullptr && B.Target->name() != nullptr && B.Target->name()->isIdentifier())
                            {
                                Session.nameResolver().scope(MemberScope).Symbols[B.Target->name()->identifier()].push_back(ScopeBindingEntry{.IsValueBinding = true});
                            }
                        }
                    }
                    else if (const auto* MemberFn = ast::dynCast<ast::FuncDecl>(M))
                    {
                        if (MemberFn->Name.isIdentifier())
                        {
                            Session.nameResolver().scope(MemberScope).Symbols[MemberFn->Name.identifier()].push_back(ScopeBindingEntry{});
                        }
                    }
                    else if (const auto* NestedAlias = ast::dynCast<ast::TypeAliasDecl>(M))
                    {
                        if (NestedAlias->Name.isIdentifier())
                        {
                            Session.nameResolver().scope(MemberScope).Symbols[NestedAlias->Name.identifier()].push_back(ScopeBindingEntry{});
                        }
                    }
                }
                for (const ast::Decl* M : *Comp->Members)
                {
                    if (const auto* Var = ast::dynCast<ast::VarDecl>(M))
                    {
                        for (const auto& B : Var->Bindings)
                        {
                            const auto First = OutBindings.Entries.size();
                            walkTypeForPhase1Bindings(B.Type, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                            if (Var->modifiers().Visibility == ast::VisibilityKind::Public)
                            {
                                CheckBindings(First);
                            }
                            walkExprForPhase1Bindings(B.Init, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                        }
                    }
                    else if (const auto* MemberFn = ast::dynCast<ast::FuncDecl>(M))
                    {
                        if (MemberFn->modifiers().Template == nullptr)
                        {
                            walkAstForPhase1Bindings(MemberFn->modifiers().Visibility == ast::VisibilityKind::Public ? SignatureOwner : hir::DefId{}, MemberFn, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                        }
                    }
                    else if (const auto* NestedAlias = ast::dynCast<ast::TypeAliasDecl>(M))
                    {
                        if (NestedAlias->modifiers().Template == nullptr)
                        {
                            const auto First = OutBindings.Entries.size();
                            walkExprForPhase1Bindings(NestedAlias->AliasedExpr, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, true);
                            if (NestedAlias->modifiers().Visibility == ast::VisibilityKind::Public)
                            {
                                CheckBindings(First);
                            }
                        }
                    }
                }
            }
        }
        else if (const auto* Interface = ast::dynCast<ast::InterfaceDecl>(AstDecl))
        {
            const auto First = OutBindings.Entries.size();
            for (const auto& Item : Interface->Bases)
            {
                if (const auto* Base = Item.base())
                {
                    walkTypeForPhase1Bindings(Base->Type, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                }
            }
            CheckBindings(First);
            for (const auto* Member : Interface->Members)
            {
                if (const auto* Method = ast::dynCast<ast::FuncDecl>(Member); Method && !Method->modifiers().Template)
                {
                    walkAstForPhase1Bindings(SignatureOwner, Method, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                }
            }
        }
        else if (const auto* Ext = ast::dynCast<ast::ExtendDecl>(AstDecl))
        {
            const ModuleId OwnerMod = Session.nameResolver().scope(BodyScope).OwnerModule;
            const ScopeId MemberScope = Session.nameResolver().createScope(BodyScope, OwnerMod, ScopeKind::ExtendBody);
            Session.nameResolver().scope(MemberScope).HasDependentBaseOrTarget = true;
            walkTypeForPhase1Bindings(Ext->TargetType, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
            for (const ast::Decl* M : Ext->Members)
            {
                if (M == nullptr)
                {
                    continue;
                }
                if (const auto* CIf = ast::dynCast<ast::ComptimeDeclIf>(M))
                {
                    walkExprForPhase1Bindings(CIf->Condition, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    if (CIf->Condition != nullptr && !exprMentionsAnyName(CIf->Condition, DependentNames))
                    {
                        static_cast<void>(Services.Evaluate(CIf->Condition, Session.typeTable().builtinBool(), MemberScope, Source, nullptr));
                    }
                    PendingExpansionMask Mask;
                    Mask.WaitForInstantiation = true;
                    collectFlatBlockDeclaredNames(CIf->ThenBranch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                    for (const auto& Elif : CIf->ElifBranches)
                    {
                        walkExprForPhase1Bindings(Elif.Condition, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                        if (Elif.Condition != nullptr && !exprMentionsAnyName(Elif.Condition, DependentNames))
                        {
                            static_cast<void>(Services.Evaluate(Elif.Condition, Session.typeTable().builtinBool(), MemberScope, Source, nullptr));
                        }
                        collectFlatBlockDeclaredNames(Elif.Branch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                    }
                    if (CIf->ElseBranch)
                    {
                        collectFlatBlockDeclaredNames(*CIf->ElseBranch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                    }
                    if (!Mask.KnownStaticNames.empty() || Mask.HasWildcardSpliceOrDynamic)
                    {
                        Session.nameResolver().registerPendingExpansion(MemberScope, std::move(Mask));
                    }
                }
                else if (const auto* CFor = ast::dynCast<ast::ComptimeDeclFor>(M))
                {
                    if (const auto* InHdr = CFor->Header.forIn())
                    {
                        walkTypeForPhase1Bindings(InHdr->Type, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                        walkExprForPhase1Bindings(InHdr->Iterable, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    }
                    PendingExpansionMask Mask;
                    Mask.WaitForInstantiation = true;
                    collectFlatBlockDeclaredNames(CFor->Body, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                    if (!Mask.KnownStaticNames.empty() || Mask.HasWildcardSpliceOrDynamic)
                    {
                        Session.nameResolver().registerPendingExpansion(MemberScope, std::move(Mask));
                    }
                }
                else if (const auto* Var = ast::dynCast<ast::VarDecl>(M))
                {
                    for (const auto& B : Var->Bindings)
                    {
                        if (B.Target != nullptr && B.Target->name() != nullptr && B.Target->name()->isIdentifier())
                        {
                            Session.nameResolver().scope(MemberScope).Symbols[B.Target->name()->identifier()].push_back(ScopeBindingEntry{.IsValueBinding = true});
                        }
                    }
                }
                else if (const auto* ExtFn = ast::dynCast<ast::FuncDecl>(M))
                {
                    if (ExtFn->Name.isIdentifier())
                    {
                        Session.nameResolver().scope(MemberScope).Symbols[ExtFn->Name.identifier()].push_back(ScopeBindingEntry{});
                    }
                }
                else if (const auto* NestedAlias = ast::dynCast<ast::TypeAliasDecl>(M))
                {
                    if (NestedAlias->Name.isIdentifier())
                    {
                        Session.nameResolver().scope(MemberScope).Symbols[NestedAlias->Name.identifier()].push_back(ScopeBindingEntry{});
                    }
                }
            }
            for (const ast::Decl* M : Ext->Members)
            {
                if (const auto* ExtFn = ast::dynCast<ast::FuncDecl>(M); ExtFn != nullptr && ExtFn->modifiers().Template == nullptr)
                {
                    walkAstForPhase1Bindings(ExtFn->modifiers().Visibility == ast::VisibilityKind::Public ? SignatureOwner : hir::DefId{}, ExtFn, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                }
                else if (const auto* Var = ast::dynCast<ast::VarDecl>(M))
                {
                    for (const auto& B : Var->Bindings)
                    {
                        const auto First = OutBindings.Entries.size();
                        walkTypeForPhase1Bindings(B.Type, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                        if (Var->modifiers().Visibility == ast::VisibilityKind::Public)
                        {
                            CheckBindings(First);
                        }
                        walkExprForPhase1Bindings(B.Init, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    }
                }
                else if (const auto* NestedAlias = ast::dynCast<ast::TypeAliasDecl>(M); NestedAlias != nullptr && NestedAlias->modifiers().Template == nullptr)
                {
                    const auto First = OutBindings.Entries.size();
                    walkExprForPhase1Bindings(NestedAlias->AliasedExpr, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, true);
                    if (NestedAlias->modifiers().Visibility == ast::VisibilityKind::Public)
                    {
                        CheckBindings(First);
                    }
                }
            }
        }

        if (SyntaxRoot.Index < OutBindings.Roots.size())
        {
            OutBindings.Roots[SyntaxRoot.Index].NodeCount = std::max(OutBindings.Roots[SyntaxRoot.Index].NodeCount, NextOrdinal);
        }
    }

    const TemplateSkeleton* TemplatePhase1Checker::checkTemplateDefinition(hir::DefId TemplateDef, const ast::Decl* AstDecl, ScopeId DefScope)
    {
        if (const TemplateSkeleton* Existing = findSkeleton(TemplateDef))
        {
            return Existing;
        }
        const SemDeclHeader* DeclHdr = Session.findLoadedDeclHeader(TemplateDef);
        const ast::TemplateHeader* Header = templateHeaderOf(AstDecl);
        INK_RETURN_IF(DeclHdr == nullptr || Header == nullptr, nullptr);

        const ModuleId OwnerMod{TemplateDef.ModuleIndex};
        const core::SourceId Source = DeclHdr->Origin.Source;
        const LintSnapshotGuard Lint(Session.lintScopes(), DeclHdr->InheritedAllowLintMask);

        TemplateSkeleton Skeleton;
        Skeleton.TemplateDef = TemplateDef;
        Skeleton.OriginModule = OwnerMod;
        Skeleton.DefinitionScope = DefScope;
        Skeleton.TemplateParamScope = Session.nameResolver().createScope(DefScope, OwnerMod, ScopeKind::TemplateParams, TemplateDef);
        Skeleton.WhereAst = Header->Where;
        Skeleton.AstDecl = AstDecl;

        // Reserve SyntaxRootId{0} for the primary template AST body.
        SyntaxRootRecord BodyRoot;
        BodyRoot.Id = SyntaxRootId{0U};
        BodyRoot.Source = Source;
        BodyRoot.Span = AstDecl->getSourceRange();
        BodyRoot.InheritedAllowLintMask = DeclHdr->InheritedAllowLintMask;
        Skeleton.Phase1Bindings.Roots.push_back(std::move(BodyRoot));

        static_cast<void>(checkTemplateHeader(*Header, TemplateDef, DefScope, Skeleton.TemplateParamScope, Source, Skeleton.Params, Skeleton.Phase1Bindings, DeclHdr->InheritedAllowLintMask));

        std::unordered_set<core::Name> AllDependentNames;
        AllDependentNames.insert(core::NamePool::instance().intern("self"));
        AllDependentNames.insert(core::NamePool::instance().intern("Self"));
        for (const auto& Param : Skeleton.Params)
        {
            AllDependentNames.insert(Param.Name);
        }
        for (ScopeId Cursor = Skeleton.TemplateParamScope; Cursor.valid(); Cursor = Session.nameResolver().scope(Cursor).Parent)
        {
            const auto& Node = Session.nameResolver().scope(Cursor);
            if (Node.Kind == ScopeKind::TemplateParams)
            {
                for (const auto& [PName, Entries] : Node.Symbols)
                {
                    AllDependentNames.insert(PName);
                }
            }
        }

        // Deducers and the phase-one body walker consume the same expanded
        // signature. Keep the original AST for deferred segments at instantiation.
        if (const auto* Fn = ast::dynCast<ast::FuncDecl>(AstDecl))
        {
            INK_RETURN_IF(!Types.expandParameterSyntax(*DeclHdr, nullptr, Skeleton.TemplateParamScope, Skeleton.SignatureSyntax), nullptr);
            if (const auto* Syntax = Skeleton.SignatureSyntax)
            {
                auto* Expanded = Session.syntheticAstContext().make<ast::FuncDecl>(*Fn);
                Expanded->Params.Params = Syntax->FlattenedParams;
                Expanded->Params.HasCVariadic = Syntax->HasCVariadic;
                Skeleton.AstDecl = AstDecl = Expanded;
            }
        }

        // Declaration-kind specific Phase 1 checks.
        if (const auto* Fn = ast::dynCast<ast::FuncDecl>(AstDecl))
        {
            static_cast<void>(checkParamListForTemplate(Session, Fn->Params, true, false, Source, Fn->getSourceRange()));
            if (DeclHdr->Kind == SemDeclKind::Constructor)
            {
                std::unordered_set<core::Name> Deducible;
                for (const auto& P : Fn->Params.Params)
                {
                    if (const auto* Normal = P.normal())
                    {
                        collectDeducibleParamNames(Normal->Type, Deducible);
                    }
                }
                for (const auto& TParam : Skeleton.Params)
                {
                    if (!TParam.HasDefault && !Deducible.contains(TParam.Name))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaCtorTemplateParamNotDeducible>(Source, TParam.Span, core::NamePool::instance().text(TParam.Name));
                    }
                }
            }
        }
        else if (const auto* Ext = ast::dynCast<ast::ExtendDecl>(AstDecl))
        {
            // Check extend-template-params (INK-S0570..S0573).
            std::unordered_set<core::Name> ThisParams;
            for (const auto& TParam : Skeleton.Params)
            {
                ThisParams.insert(TParam.Name);
                if (TParam.HasDefault)
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendDefaultTemplateParam>(Source, TParam.Span);
                }
            }
            if (Ext->TargetType != nullptr)
            {
                std::string BadReason;
                if (hasDependentExtendComputation(Ext->TargetType, ThisParams, BadReason))
                {
                    Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendDependentTargetExpr>(Source, Ext->TargetType->getSourceRange(), BadReason);
                }
                std::unordered_set<core::Name> Deducible;
                collectDeducibleParamNames(Ext->TargetType, Deducible);
                for (const auto& TParam : Skeleton.Params)
                {
                    if (!Deducible.contains(TParam.Name))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaExtendParamNotDeducible>(Source, TParam.Span, core::NamePool::instance().text(TParam.Name));
                    }
                }
            }
        }

        // Check static comptime const missing init & non-template member param lists inside generic containers.
        auto CheckMemberList = [&](std::span<const ast::Decl* const> Members)
        {
            for (const ast::Decl* Member : Members)
            {
                if (Member == nullptr)
                {
                    continue;
                }
                if (const auto* Var = ast::dynCast<ast::VarDecl>(Member))
                {
                    if (Var->modifiers().IsStatic && Var->modifiers().IsComptime && Var->Mutability == ast::MutabilityKind::Const)
                    {
                        for (const auto& B : Var->Bindings)
                        {
                            if (B.Init == nullptr && B.Target != nullptr && B.Target->name() != nullptr && B.Target->name()->isIdentifier())
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaComptimeConstMissingInit>(Source, B.Span, core::NamePool::instance().text(B.Target->name()->identifier()));
                            }
                        }
                    }
                }
                else if (const auto* MemberFn = ast::dynCast<ast::FuncDecl>(Member))
                {
                    if (MemberFn->modifiers().Template == nullptr)
                    {
                        static_cast<void>(checkParamListForTemplate(Session, MemberFn->Params, false, true, Source, MemberFn->getSourceRange()));
                    }
                }
            }
        };

        if (const auto* Comp = ast::dynCast<ast::CompositeTypeDecl>(AstDecl); Comp != nullptr && Comp->Members)
        {
            CheckMemberList(*Comp->Members);
        }
        else if (const auto* Iface = ast::dynCast<ast::InterfaceDecl>(AstDecl))
        {
            CheckMemberList(Iface->Members);
        }
        else if (const auto* Ext = ast::dynCast<ast::ExtendDecl>(AstDecl))
        {
            CheckMemberList(Ext->Members);
        }

        // Collect KnownDeductibleMembers from already-preregistered static member container if present.
        if (const ExpandedContainer* StaticMembers = Session.findExpandedContainer(TemplateDef, nullptr))
        {
            for (const hir::DefId MemberDef : StaticMembers->OrderedDecls)
            {
                const SemDeclHeader* MHdr = Session.findLoadedDeclHeader(MemberDef);
                if (MHdr != nullptr && (MHdr->Kind == SemDeclKind::Constructor || MHdr->Kind == SemDeclKind::Method))
                {
                    Skeleton.KnownDeductibleMembers.push_back(MemberDef);
                }
            }
        }

        // Walk primary template body in SyntaxRoot 0 for Phase 1 bindings and non-dependent checks.
        std::uint32_t BodyOrdinal = 0U;
        walkAstForPhase1Bindings(TemplateDef, AstDecl, Skeleton.TemplateParamScope, SyntaxRootId{0U}, AllDependentNames, Source, Skeleton.Phase1Bindings, BodyOrdinal);
        if (Session.queryEngine().hasPendingExpansionWait())
        {
            return nullptr;
        }

        // Snapshot visible extensions at definition module.
        if (const auto Visible = Session.unwrapModuleLoad(Session.extendRegistry().visibleExtensionsFor(OwnerMod, std::nullopt)))
        {
            Skeleton.VisibleExtensionsAtDef = *Visible;
        }

        Session.storeTemplateSkeleton(TemplateDef, std::move(Skeleton));
        const TemplateSkeleton* Stored = Session.findTemplateSkeleton(TemplateDef);
        if (Stored != nullptr)
        {
            if (Stored->SignatureSyntax)
            {
                Session.getMutableDeclHeader(TemplateDef)->SignatureSyntax = Stored->SignatureSyntax;
            }
            if (const ExpandedContainer* StaticMembers = Session.findExpandedContainer(TemplateDef, nullptr))
            {
                Session.nameResolver().scope(StaticMembers->ContainerScope).Parent = Stored->TemplateParamScope;
            }
        }
        return Stored;
    }
} // namespace ink::sema
