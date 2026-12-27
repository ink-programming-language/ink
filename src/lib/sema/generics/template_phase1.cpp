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
            return Name == "RuntimeTypeInfo" || Name == "RuntimeFieldInfo" || Name == "RuntimeMethodInfo" || Name == "RuntimeVariantInfo" || Name == "RuntimeAttrInfo";
        }

        bool isValidValueGenericParamTypeImpl(const SemaSession& Session, hir::TypeId Type, std::unordered_set<std::uint32_t>& Visited)
        {
            INK_RETURN_IF(!Type.valid() || !Session.typeTable().contains(Type), false);
            INK_RETURN_IF(!Visited.insert(Type.Index).second, false);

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
                return true;
            case hir::SemTypeKind::Array:
                return isValidValueGenericParamTypeImpl(Session, Info.ElementType, Visited);
            case hir::SemTypeKind::Tuple:
                for (const hir::TypeId Elem : Info.TupleElements)
                {
                    INK_RETURN_IF(!isValidValueGenericParamTypeImpl(Session, Elem, Visited), false);
                }
                return true;
            case hir::SemTypeKind::Nominal:
            case hir::SemTypeKind::NominalInstance:
                {
                    if (hir::hasTypeFlag(Info.Flags, hir::TypeFlags::IsInterface | hir::TypeFlags::IsClass | hir::TypeFlags::IsOpaqueFfi | hir::TypeFlags::IsNonMovable | hir::TypeFlags::HasInteriorMutability))
                    {
                        return false;
                    }
                    const SemDeclHeader* Header = Info.NominalDef.valid() ? Session.findLoadedDeclHeader(Info.NominalDef) : nullptr;
                    INK_RETURN_IF(Header == nullptr, false);
                    if (Header->Kind == SemDeclKind::Enum)
                    {
                        return true;
                    }
                    INK_RETURN_IF(Header->Kind != SemDeclKind::Struct, false);
                    if (const auto Wk = Session.wellKnownItems().identify(Info.NominalDef); Wk.has_value())
                    {
                        if (*Wk == WellKnownItemKind::RuntimeTypeInfoStruct || *Wk == WellKnownItemKind::RuntimeFieldInfoStruct || *Wk == WellKnownItemKind::RuntimeMethodInfoStruct || *Wk == WellKnownItemKind::RuntimeVariantInfoStruct || *Wk == WellKnownItemKind::RuntimeTagInfoStruct)
                        {
                            return false;
                        }
                    }
                    if (Header->Name != core::NAME_None && isRuntimeReflectHandleName(core::NamePool::instance().text(Header->Name)))
                    {
                        const ModuleInterface* Mod = Session.getModule(ModuleId{Header->Def.ModuleIndex});
                        if (Mod != nullptr && Mod->canonicalPath() == BuiltinModulePath)
                        {
                            return false;
                        }
                    }
                    const hir::NominalTypeInfo* NomInfo = Session.layoutTable().findNominalInfo(Type);
                    if (NomInfo == nullptr)
                    {
                        return false;
                    }
                    if (NomInfo->HasUserCopyCtor || NomInfo->HasUserDeinit)
                    {
                        return false;
                    }
                    for (const auto& Field : NomInfo->Fields)
                    {
                        INK_RETURN_IF(Field.IsRef || Field.IsMutableAttr, false);
                        INK_RETURN_IF(!isValidValueGenericParamTypeImpl(Session, Field.FieldType, Visited), false);
                    }
                    return true;
                }
            default:
                return false;
            }
        }

        const ast::TemplateHeader* templateHeaderOf(const ast::Decl* AstDecl) noexcept
        {
            INK_RETURN_IF(AstDecl == nullptr, nullptr);
            switch (AstDecl->getKind())
            {
            case ast::DeclKind::Func:
                return ast::cast<ast::FuncDecl>(AstDecl)->modifiers().Template;
            case ast::DeclKind::CompositeType:
                return ast::cast<ast::CompositeTypeDecl>(AstDecl)->modifiers().Template;
            case ast::DeclKind::Interface:
                return ast::cast<ast::InterfaceDecl>(AstDecl)->modifiers().Template;
            case ast::DeclKind::TypeAlias:
                return ast::cast<ast::TypeAliasDecl>(AstDecl)->modifiers().Template;
            case ast::DeclKind::Extend:
                return ast::cast<ast::ExtendDecl>(AstDecl)->modifiers().Template;
            case ast::DeclKind::Attribute:
                return ast::cast<ast::AttributeDecl>(AstDecl)->modifiers().Template;
            case ast::DeclKind::Decorator:
                return ast::cast<ast::DecoratorDecl>(AstDecl)->modifiers().Template;
            default:
                return nullptr;
            }
        }

        bool exprMentionsAnyName(const ast::Expr* Expr, const std::unordered_set<core::Name>& Names);
        bool typeMentionsAnyName(const ast::TypeNode* Node, const std::unordered_set<core::Name>& Names);

        bool exprMentionsAnyName(const ast::Expr* Expr, const std::unordered_set<core::Name>& Names)
        {
            INK_RETURN_IF(Expr == nullptr || Names.empty(), false);
            switch (Expr->getKind())
            {
            case ast::ExprKind::Identifier:
                return Names.contains(ast::cast<ast::IdentifierExpr>(Expr)->Name);
            case ast::ExprKind::Paren:
                return exprMentionsAnyName(ast::cast<ast::ParenExpr>(Expr)->Inner, Names);
            case ast::ExprKind::Unary:
                return exprMentionsAnyName(ast::cast<ast::UnaryExpr>(Expr)->Operand, Names);
            case ast::ExprKind::Await:
                return exprMentionsAnyName(ast::cast<ast::AwaitExpr>(Expr)->Operand, Names);
            case ast::ExprKind::Binary:
                {
                    const auto* Bin = ast::cast<ast::BinaryExpr>(Expr);
                    return exprMentionsAnyName(Bin->Left, Names) || exprMentionsAnyName(Bin->Right, Names);
                }
            case ast::ExprKind::Range:
                {
                    const auto* Rng = ast::cast<ast::RangeExpr>(Expr);
                    return exprMentionsAnyName(Rng->Start, Names) || exprMentionsAnyName(Rng->End, Names);
                }
            case ast::ExprKind::TypeTest:
                {
                    const auto* Test = ast::cast<ast::TypeTestExpr>(Expr);
                    return exprMentionsAnyName(Test->Value, Names) || typeMentionsAnyName(Test->TargetType, Names);
                }
            case ast::ExprKind::Call:
                {
                    const auto* Call = ast::cast<ast::CallExpr>(Expr);
                    INK_RETURN_IF(exprMentionsAnyName(Call->Callee, Names), true);
                    for (const auto& Arg : Call->Args)
                    {
                        INK_RETURN_IF(exprMentionsAnyName(Arg.Value, Names), true);
                    }
                    return false;
                }
            case ast::ExprKind::SubscriptOrGeneric:
                {
                    const auto* Sub = ast::cast<ast::SubscriptOrGenericExpr>(Expr);
                    INK_RETURN_IF(exprMentionsAnyName(Sub->Target, Names), true);
                    for (const auto& Arg : Sub->Args)
                    {
                        INK_RETURN_IF(exprMentionsAnyName(Arg.Value, Names), true);
                    }
                    return false;
                }
            case ast::ExprKind::PackIndex:
                {
                    const auto* Idx = ast::cast<ast::PackIndexExpr>(Expr);
                    return exprMentionsAnyName(Idx->Target, Names) || exprMentionsAnyName(Idx->Index, Names);
                }
            case ast::ExprKind::MemberAccess:
                return exprMentionsAnyName(ast::cast<ast::MemberAccessExpr>(Expr)->Base, Names);
            case ast::ExprKind::Tuple:
                for (const auto& Elem : ast::cast<ast::TupleExpr>(Expr)->Elements)
                {
                    INK_RETURN_IF(exprMentionsAnyName(Elem.Value, Names), true);
                }
                return false;
            case ast::ExprKind::ArrayLiteral:
                for (const auto& Elem : ast::cast<ast::ArrayLiteralExpr>(Expr)->Elements)
                {
                    INK_RETURN_IF(exprMentionsAnyName(Elem.Value, Names), true);
                }
                return false;
            case ast::ExprKind::ArrayRepeat:
                {
                    const auto* Rep = ast::cast<ast::ArrayRepeatExpr>(Expr);
                    return exprMentionsAnyName(Rep->Value, Names) || exprMentionsAnyName(Rep->Count, Names);
                }
            case ast::ExprKind::If:
                {
                    const auto* IfE = ast::cast<ast::IfExpr>(Expr);
                    INK_RETURN_IF(exprMentionsAnyName(IfE->Condition, Names) || exprMentionsAnyName(IfE->ThenExpr, Names) || exprMentionsAnyName(IfE->ElseExpr, Names), true);
                    for (const auto& Elif : IfE->ElifBranches)
                    {
                        INK_RETURN_IF(exprMentionsAnyName(Elif.Condition, Names) || exprMentionsAnyName(Elif.ThenExpr, Names), true);
                    }
                    return false;
                }
            case ast::ExprKind::Forward:
                return exprMentionsAnyName(ast::cast<ast::ForwardExpr>(Expr)->Inner, Names);
            case ast::ExprKind::Comptime:
                return exprMentionsAnyName(ast::cast<ast::ComptimeExpr>(Expr)->Inner, Names);
            case ast::ExprKind::FuncType:
                return typeMentionsAnyName(ast::cast<ast::FuncTypeExpr>(Expr)->Type, Names);
            case ast::ExprKind::New:
                {
                    const auto* NewE = ast::cast<ast::NewExpr>(Expr);
                    INK_RETURN_IF(exprMentionsAnyName(NewE->Placement, Names) || typeMentionsAnyName(NewE->TargetType, Names), true);
                    for (const auto& Arg : NewE->Args)
                    {
                        INK_RETURN_IF(exprMentionsAnyName(Arg.Value, Names), true);
                    }
                    return false;
                }
            default:
                return false;
            }
        }

        bool typeMentionsAnyName(const ast::TypeNode* Node, const std::unordered_set<core::Name>& Names)
        {
            INK_RETURN_IF(Node == nullptr || Names.empty(), false);
            switch (Node->getKind())
            {
            case ast::TypeKind::Pointer:
                return typeMentionsAnyName(ast::cast<ast::PointerType>(Node)->Inner, Names);
            case ast::TypeKind::Reference:
                return typeMentionsAnyName(ast::cast<ast::ReferenceType>(Node)->Inner, Names);
            case ast::TypeKind::Named:
                {
                    const auto* Named = ast::cast<ast::NamedType>(Node);
                    for (std::size_t I = 0U; I < Named->Segments.size(); ++I)
                    {
                        const auto& Seg = Named->Segments[I];
                        if (I == 0U && Seg.name() != nullptr && Seg.name()->isIdentifier() && Names.contains(Seg.name()->identifier()))
                        {
                            return true;
                        }
                        for (const auto& Suffix : Seg.Suffixes)
                        {
                            if (const auto* Idx = Suffix.packIndex(); Idx != nullptr && exprMentionsAnyName(Idx, Names))
                            {
                                return true;
                            }
                            if (const auto* Args = Suffix.genericArgs())
                            {
                                for (const auto& Arg : *Args)
                                {
                                    INK_RETURN_IF(exprMentionsAnyName(Arg.Value, Names), true);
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
                        INK_RETURN_IF(typeMentionsAnyName(Param.Type, Names), true);
                    }
                    return typeMentionsAnyName(Fn->ReturnType, Names);
                }
            case ast::TypeKind::Paren:
                return exprMentionsAnyName(ast::cast<ast::ParenType>(Node)->Inner, Names);
            case ast::TypeKind::Error:
                return false;
            }
            return false;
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
            INK_RETURN_IF(Text == "Self" || Text == "self" || Text == "packLen" || Text == "typeInfo" || Text == "runtimeTypeInfo" || Text == "runtimeTypeOf" || Text == "runtimeSizeOf" || Text == "runtimeAlignOf", true);
            INK_RETURN_IF(Session.typeTable().lookupBuiltin(Text).valid(), true);
            INK_RETURN_IF(builtinConstructor(Text).has_value(), true);
            for (const auto& Form : SpecialForms)
            {
                INK_RETURN_IF(Form.Name == Text, true);
            }
            return false;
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
        std::unordered_set<std::uint32_t> Visited;
        return isValidValueGenericParamTypeImpl(Session, Type, Visited);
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
                if (const CodeSubstitutionSlot* Slot = Session.findCodeSubstitution(Splice->Splice->Substitution.Owner, Splice->Splice->Substitution.Index); Slot != nullptr && Slot->CapturedPayload.valid())
                {
                    ValId = Slot->CapturedPayload;
                }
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

    void TemplatePhase1Checker::walkExprForPhase1Bindings(const ast::Expr* Expr, ScopeId Scope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal, bool IsTypeContext)
    {
        INK_RETURN_IF(Expr == nullptr, );
        switch (Expr->getKind())
        {
        case ast::ExprKind::Identifier:
            {
                const auto* Id = ast::cast<ast::IdentifierExpr>(Expr);
                const std::uint32_t Ordinal = NextOrdinal++;
                if (DependentNames.contains(Id->Name) || isBuiltinOrSpecialName(Session, Id->Name))
                {
                    return;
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
                    return;
                }
                const auto Lookup = Session.unwrapModuleLoad(Session.nameResolver().lookupUnqualified(Scope, Id->Name, {}, UseScope.CurrentOrder));
                INK_RETURN_IF(!Lookup, );
                if (Lookup->Kind == LookupOutcomeKind::DependsOnPendingExpansion)
                {
                    Session.queryEngine().recordExpansionWait(Lookup->PendingProducers, Scope, Id->Name, {}, Source, Id->getSourceRange());
                    return;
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
            walkExprForPhase1Bindings(ast::cast<ast::ParenExpr>(Expr)->Inner, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, IsTypeContext);
            break;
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
                walkExprForPhase1Bindings(Call->Callee, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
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
                // Per gen-two-phase: never walk inside comptime if branch bodies at def-site!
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
                const ScopeId LamScope = Session.nameResolver().createScope(Scope, OwnerMod, ScopeKind::LambdaParams);
                for (const auto& Param : Lam->Params)
                {
                    if (const auto* Normal = Param.normal())
                    {
                        walkTypeForPhase1Bindings(Normal->Type, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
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
    }

    void TemplatePhase1Checker::walkStmtForPhase1Bindings(const ast::Stmt* Stmt, ScopeId Scope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal)
    {
        INK_RETURN_IF(Stmt == nullptr, );
        const ModuleId OwnerMod = Session.nameResolver().scope(Scope).OwnerModule;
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
                    walkStmtForPhase1Bindings(Child, BlockScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                }
                break;
            }
        case ast::StmtKind::Decl:
            {
                const auto* DeclS = ast::cast<ast::DeclStmt>(Stmt);
                if (const auto* Var = ast::dynCast<ast::VarDecl>(DeclS->Declaration))
                {
                    for (const auto& B : Var->Bindings)
                    {
                        walkTypeForPhase1Bindings(B.Type, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                        walkExprForPhase1Bindings(B.Init, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                        if (B.Target != nullptr && B.Target->name() != nullptr && B.Target->name()->isIdentifier())
                        {
                            const core::Name VName = B.Target->name()->identifier();
                            if (Session.nameResolver().isOuterTemplateParamName(Scope, VName))
                            {
                                Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateParamShadowed>(Source, B.Target->name()->Span, core::NamePool::instance().text(VName));
                            }
                            ScopeBindingEntry Entry;
                            Entry.IsValueBinding = true;
                            Entry.VisibleFromOrder = Session.nameResolver().scope(Scope).CurrentOrder;
                            Session.nameResolver().scope(Scope).Symbols[VName].push_back(Entry);
                        }
                    }
                }
                break;
            }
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
            walkExprForPhase1Bindings(ast::cast<ast::ReturnStmt>(Stmt)->Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            break;
        case ast::StmtKind::Yield:
            walkExprForPhase1Bindings(ast::cast<ast::YieldStmt>(Stmt)->Value, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
            break;
        case ast::StmtKind::If:
            {
                const auto* IfS = ast::cast<ast::IfStmt>(Stmt);
                const ScopeId HeaderScope = Session.nameResolver().createScope(Scope, OwnerMod, ScopeKind::HeaderInit);
                if (IfS->Header.Init.decl() != nullptr)
                {
                    if (const auto* Var = ast::dynCast<ast::VarDecl>(IfS->Header.Init.decl()))
                    {
                        for (const auto& B : Var->Bindings)
                        {
                            walkTypeForPhase1Bindings(B.Type, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                            walkExprForPhase1Bindings(B.Init, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                            if (B.Target != nullptr && B.Target->name() != nullptr && B.Target->name()->isIdentifier())
                            {
                                Session.nameResolver().scope(HeaderScope).Symbols[B.Target->name()->identifier()].push_back(ScopeBindingEntry{.IsValueBinding = true});
                            }
                        }
                    }
                }
                walkExprForPhase1Bindings(IfS->Header.Condition, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                walkStmtForPhase1Bindings(IfS->ThenBlock, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                for (const auto& Elif : IfS->ElifBranches)
                {
                    walkExprForPhase1Bindings(Elif.Header.Condition, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    walkStmtForPhase1Bindings(Elif.ThenBlock, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                }
                walkStmtForPhase1Bindings(IfS->ElseBlock, HeaderScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                break;
            }
        case ast::StmtKind::ComptimeIf:
            {
                const auto* CIf = ast::cast<ast::ComptimeIfStmt>(Stmt);
                // Check all conditions, NEVER walk inside comptime branch bodies!
                walkExprForPhase1Bindings(CIf->Condition, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                for (const auto& Elif : CIf->ElifBranches)
                {
                    walkExprForPhase1Bindings(Elif.Condition, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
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
                if (const auto* ForIn = CFor->Header.forIn())
                {
                    walkExprForPhase1Bindings(ForIn->Iterable, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
                else if (const auto* Classic = CFor->Header.classic())
                {
                    walkExprForPhase1Bindings(Classic->Condition, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                }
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
                walkExprForPhase1Bindings(W->Condition, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                walkStmtForPhase1Bindings(W->Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                break;
            }
        case ast::StmtKind::DoWhile:
            {
                const auto* DW = ast::cast<ast::DoWhileStmt>(Stmt);
                walkStmtForPhase1Bindings(DW->Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                walkExprForPhase1Bindings(DW->Condition, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                break;
            }
        case ast::StmtKind::For:
            {
                const auto* F = ast::cast<ast::ForStmt>(Stmt);
                const ScopeId LoopScope = Session.nameResolver().createScope(Scope, OwnerMod, ScopeKind::HeaderInit);
                if (const auto* ForIn = F->Header.forIn())
                {
                    walkExprForPhase1Bindings(ForIn->Iterable, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    if (ForIn->Target != nullptr && ForIn->Target->name() != nullptr && ForIn->Target->name()->isIdentifier())
                    {
                        Session.nameResolver().scope(LoopScope).Symbols[ForIn->Target->name()->identifier()].push_back(ScopeBindingEntry{.IsValueBinding = true});
                    }
                }
                else if (const auto* Classic = F->Header.classic())
                {
                    if (Classic->Init.decl() != nullptr)
                    {
                        if (const auto* Var = ast::dynCast<ast::VarDecl>(Classic->Init.decl()))
                        {
                            for (const auto& B : Var->Bindings)
                            {
                                walkExprForPhase1Bindings(B.Init, LoopScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                                if (B.Target != nullptr && B.Target->name() != nullptr && B.Target->name()->isIdentifier())
                                {
                                    Session.nameResolver().scope(LoopScope).Symbols[B.Target->name()->identifier()].push_back(ScopeBindingEntry{.IsValueBinding = true});
                                }
                            }
                        }
                    }
                    walkExprForPhase1Bindings(Classic->Condition, LoopScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    for (const ast::Stmt* Step : Classic->StepStmts)
                    {
                        walkStmtForPhase1Bindings(Step, LoopScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                    }
                }
                walkStmtForPhase1Bindings(F->Body, LoopScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                break;
            }
        case ast::StmtKind::Defer:
            walkStmtForPhase1Bindings(ast::cast<ast::DeferStmt>(Stmt)->Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
            break;
        case ast::StmtKind::Labeled:
            walkStmtForPhase1Bindings(ast::cast<ast::LabeledStmt>(Stmt)->Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
            break;
        case ast::StmtKind::Switch:
            {
                const auto* Sw = ast::cast<ast::SwitchStmt>(Stmt);
                walkExprForPhase1Bindings(Sw->Header.Condition, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                for (const auto& Arm : Sw->Arms)
                {
                    for (const ast::Expr* P : Arm.CaseItems)
                    {
                        walkExprForPhase1Bindings(P, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    }
                    walkStmtForPhase1Bindings(Arm.Body, Scope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                }
                break;
            }
        default:
            break;
        }
    }

    void TemplatePhase1Checker::walkAstForPhase1Bindings(const ast::Decl* AstDecl, ScopeId BodyScope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal)
    {
        INK_RETURN_IF(AstDecl == nullptr, );
        const auto* Header = templateHeaderOf(AstDecl);
        if (Header != nullptr && Header->Where != nullptr)
        {
            for (const auto& Item : Header->Where->Items)
            {
                walkExprForPhase1Bindings(Item.Predicate, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                // Per gen-two-phase: static check non-dependent where predicate type is bool without evaluating.
                if (Item.Predicate != nullptr && !exprMentionsAnyName(Item.Predicate, DependentNames))
                {
                    const auto BoolType = Session.typeTable().builtinBool();
                    if (const auto* IntLit = ast::dynCast<ast::IntegerLiteralExpr>(Item.Predicate))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaWhereConstraintNotBool>(Source, IntLit->getSourceRange(), "comptime_int");
                    }
                    else if (const auto* FltLit = ast::dynCast<ast::FloatLiteralExpr>(Item.Predicate))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaWhereConstraintNotBool>(Source, FltLit->getSourceRange(), "comptime_float");
                    }
                    else if (const auto* StrLit = ast::dynCast<ast::StringLiteralExpr>(Item.Predicate))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaWhereConstraintNotBool>(Source, StrLit->getSourceRange(), "string");
                    }
                    else if (const auto* CharLit = ast::dynCast<ast::CharLiteralExpr>(Item.Predicate))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaWhereConstraintNotBool>(Source, CharLit->getSourceRange(), "char");
                    }
                    else if (const auto* NullLit = ast::dynCast<ast::NullptrLiteralExpr>(Item.Predicate))
                    {
                        Session.diagEmitter().reportError<core::DiagnosticKind::SemaWhereConstraintNotBool>(Source, NullLit->getSourceRange(), "nullptr");
                    }
                    static_cast<void>(BoolType);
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
                    walkTypeForPhase1Bindings(Normal->Type, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                    walkExprForPhase1Bindings(Normal->DefaultValue, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                    if (Normal->Name.isIdentifier())
                    {
                        const core::Name PName = Normal->Name.identifier();
                        if (Session.nameResolver().isOuterTemplateParamName(BodyScope, PName))
                        {
                            Session.diagEmitter().reportError<core::DiagnosticKind::SemaTemplateParamShadowed>(Source, Normal->Name.Span, core::NamePool::instance().text(PName));
                        }
                        Session.nameResolver().scope(FnParamScope).Symbols[PName].push_back(ScopeBindingEntry{.IsValueBinding = true});
                    }
                }
            }
            walkTypeForPhase1Bindings(Fn->ReturnType, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
            walkStmtForPhase1Bindings(Fn->Body, FnParamScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
        }
        else if (const auto* Alias = ast::dynCast<ast::TypeAliasDecl>(AstDecl))
        {
            walkExprForPhase1Bindings(Alias->AliasedExpr, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, true);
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
                    walkTypeForPhase1Bindings(B->Type, BodyScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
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
                        PendingExpansionMask Mask;
                        Mask.WaitForInstantiation = true;
                        collectFlatBlockDeclaredNames(CIf->ThenBranch, Mask.KnownStaticNames, Mask.HasWildcardSpliceOrDynamic);
                        for (const auto& Elif : CIf->ElifBranches)
                        {
                            walkExprForPhase1Bindings(Elif.Condition, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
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
                            walkTypeForPhase1Bindings(B.Type, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                            walkExprForPhase1Bindings(B.Init, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, false);
                        }
                    }
                    else if (const auto* MemberFn = ast::dynCast<ast::FuncDecl>(M))
                    {
                        if (MemberFn->modifiers().Template == nullptr)
                        {
                            walkAstForPhase1Bindings(MemberFn, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
                        }
                    }
                    else if (const auto* NestedAlias = ast::dynCast<ast::TypeAliasDecl>(M))
                    {
                        if (NestedAlias->modifiers().Template == nullptr)
                        {
                            walkExprForPhase1Bindings(NestedAlias->AliasedExpr, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal, true);
                        }
                    }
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
                if (const auto* ExtFn = ast::dynCast<ast::FuncDecl>(M); ExtFn != nullptr && ExtFn->modifiers().Template == nullptr)
                {
                    walkAstForPhase1Bindings(ExtFn, MemberScope, SyntaxRoot, DependentNames, Source, OutBindings, NextOrdinal);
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
        walkAstForPhase1Bindings(AstDecl, Skeleton.TemplateParamScope, SyntaxRootId{0U}, AllDependentNames, Source, Skeleton.Phase1Bindings, BodyOrdinal);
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
            if (const ExpandedContainer* StaticMembers = Session.findExpandedContainer(TemplateDef, nullptr))
            {
                Session.nameResolver().scope(StaticMembers->ContainerScope).Parent = Stored->TemplateParamScope;
            }
        }
        return Stored;
    }
} // namespace ink::sema
